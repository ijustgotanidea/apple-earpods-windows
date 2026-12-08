#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "usb_audio.h"
#include "audio_sync.h"

#include <windows.h>
#include <setupapi.h>
#include <avrt.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

typedef PVOID WINUSB_INTERFACE_HANDLE;
typedef PVOID WINUSB_ISOCH_BUFFER_HANDLE;

#pragma pack(push, 1)
struct WINUSB_SETUP_PACKET {
    UCHAR  RequestType;
    UCHAR  Request;
    USHORT Value;
    USHORT Index;
    USHORT Length;
};

struct USBD_ISO_PACKET_DESCRIPTOR {
    ULONG Offset;
    ULONG Length;
    ULONG Status;
};
#pragma pack(pop)

using PFN_Init    = BOOL (WINAPI *)(HANDLE, WINUSB_INTERFACE_HANDLE*);
using PFN_Free    = BOOL (WINAPI *)(WINUSB_INTERFACE_HANDLE);
using PFN_Assoc   = BOOL (WINAPI *)(WINUSB_INTERFACE_HANDLE, UCHAR, WINUSB_INTERFACE_HANDLE*);
using PFN_SetAlt  = BOOL (WINAPI *)(WINUSB_INTERFACE_HANDLE, UCHAR);
using PFN_Ctrl    = BOOL (WINAPI *)(WINUSB_INTERFACE_HANDLE, WINUSB_SETUP_PACKET, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
using PFN_RegIso  = BOOL (WINAPI *)(WINUSB_INTERFACE_HANDLE, UCHAR, PUCHAR, ULONG, WINUSB_ISOCH_BUFFER_HANDLE*);
using PFN_Unreg   = BOOL (WINAPI *)(WINUSB_ISOCH_BUFFER_HANDLE);
using PFN_WrIso   = BOOL (WINAPI *)(WINUSB_ISOCH_BUFFER_HANDLE, ULONG, ULONG, BOOL, LPOVERLAPPED);
using PFN_RdIso   = BOOL (WINAPI *)(WINUSB_ISOCH_BUFFER_HANDLE, ULONG, ULONG, BOOL, ULONG, USBD_ISO_PACKET_DESCRIPTOR*, LPOVERLAPPED);
using PFN_GetOv   = BOOL (WINAPI *)(WINUSB_INTERFACE_HANDLE, LPOVERLAPPED, PULONG, BOOL);

struct WinUsbApi {
    PFN_Init   Initialize = nullptr;
    PFN_Free   Free = nullptr;
    PFN_Assoc  GetAssociatedInterface = nullptr;
    PFN_SetAlt SetCurrentAlternateSetting = nullptr;
    PFN_Ctrl   ControlTransfer = nullptr;
    PFN_RegIso RegisterIsochBuffer = nullptr;
    PFN_Unreg  UnregisterIsochBuffer = nullptr;
    PFN_WrIso  WriteIsochPipeAsap = nullptr;
    PFN_RdIso  ReadIsochPipeAsap = nullptr;
    PFN_GetOv  GetOverlappedResult = nullptr;
} g_usb;

constexpr int N_OUT = 16;
constexpr int OUT_SLOT_BYTES = 208; // up to 52 stereo 16-bit frames
constexpr int N_IN = 8;
constexpr int IN_PKTS = 4;
constexpr int IN_PKT_BYTES = 512;

bool icontains(const char* hay, const char* needle) {
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == n) return true;
    }
    return false;
}

bool find_apple_winusb_path(char* out, size_t outSz) {
    HDEVINFO usbDevs = SetupDiGetClassDevsA(NULL, "USB", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (usbDevs == INVALID_HANDLE_VALUE) return false;

    SP_DEVINFO_DATA did{};
    did.cbSize = sizeof(did);
    char inst[512];
    bool found = false;

    for (DWORD idx = 0; SetupDiEnumDeviceInfo(usbDevs, idx, &did); idx++) {
        if (!SetupDiGetDeviceInstanceIdA(usbDevs, &did, inst, sizeof(inst), NULL)) continue;
        if (!icontains(inst, "VID_05AC&PID_1710&MI_00")) continue;

        HKEY hk = SetupDiOpenDevRegKey(usbDevs, &did, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (hk == INVALID_HANDLE_VALUE) continue;
        char guidStr[128]{};
        DWORD sz = sizeof(guidStr), typ = 0;
        bool hasGuid = (RegQueryValueExA(hk, "DeviceInterfaceGUIDs", NULL, &typ, (LPBYTE)guidStr, &sz) == ERROR_SUCCESS) ||
                       (RegQueryValueExA(hk, "DeviceInterfaceGUID",  NULL, &typ, (LPBYTE)guidStr, &sz) == ERROR_SUCCESS);
        RegCloseKey(hk);
        if (!hasGuid) continue;

        unsigned long d1; unsigned int d2, d3, b[8];
        if (sscanf(guidStr, "{%8lx-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x}",
                   &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &b[6], &b[7]) != 11) continue;
        GUID g{ d1, (USHORT)d2, (USHORT)d3, { (BYTE)b[0],(BYTE)b[1],(BYTE)b[2],(BYTE)b[3],(BYTE)b[4],(BYTE)b[5],(BYTE)b[6],(BYTE)b[7] } };

        HDEVINFO ifDevs = SetupDiGetClassDevsA(&g, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (ifDevs == INVALID_HANDLE_VALUE) continue;
        SP_DEVICE_INTERFACE_DATA ifd{};
        ifd.cbSize = sizeof(ifd);
        for (DWORD j = 0; SetupDiEnumDeviceInterfaces(ifDevs, NULL, &g, j, &ifd); j++) {
            BYTE buf[1024];
            auto det = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_A>(buf);
            det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
            if (SetupDiGetDeviceInterfaceDetailA(ifDevs, &ifd, det, sizeof(buf), NULL, NULL) &&
                icontains(det->DevicePath, "vid_05ac") && icontains(det->DevicePath, "pid_1710")) {
                snprintf(out, outSz, "%s", det->DevicePath);
                found = true;
                break;
            }
        }
        SetupDiDestroyDeviceInfoList(ifDevs);
        if (found) break;
    }
    SetupDiDestroyDeviceInfoList(usbDevs);
    return found;
}

bool ctrl_xfer(WINUSB_INTERFACE_HANDLE h, UCHAR rt, UCHAR req, USHORT val, USHORT idx, void* buf, USHORT len) {
    WINUSB_SETUP_PACKET sp{ rt, req, val, idx, len };
    ULONG xfer = 0;
    return g_usb.ControlTransfer(h, sp, reinterpret_cast<PUCHAR>(buf), len, &xfer, NULL) != FALSE;
}

// RAII session owning one open Apple 05AC:1710 WinUSB connection + isochronous buffers.
struct AppleUsbSession {
    HANDLE hDev = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE hIf0 = nullptr, hIf1 = nullptr, hIf2 = nullptr;
    WINUSB_ISOCH_BUFFER_HANDLE hOutIso = nullptr, hInIso = nullptr;
    uint8_t* outMem = nullptr;
    uint8_t* inMem  = nullptr;
    OVERLAPPED outOv[N_OUT]{};
    OVERLAPPED inOv[N_IN]{};
    bool outPending[N_OUT]{};
    bool inPending[N_IN]{};
    USBD_ISO_PACKET_DESCRIPTOR inDesc[N_IN][IN_PKTS]{};

    bool open(double hwVolDb, char* outPath, size_t pathSz) {
        if (!find_apple_winusb_path(outPath, pathSz)) return false;
        hDev = CreateFileA(outPath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
        if (hDev == INVALID_HANDLE_VALUE) return false;
        if (!g_usb.Initialize(hDev, &hIf0)) { close(); return false; }

        // UAC2 setup: Clock 7 = 48 kHz, FU 2 unmuted at hwVolDb, FU 5 mic unmuted, FU 9 sidetone muted.
        uint32_t rate = 48000;
        uint8_t mute0 = 0, mute1 = 1;
        int16_t volQ8 = clamp_vol_q8(hwVolDb);

        ctrl_xfer(hIf0, 0x21, 0x01, 0x0100, 0x0700, &rate, 4);
        ctrl_xfer(hIf0, 0x21, 0x01, 0x0100, 0x0200, &mute0, 1);
        ctrl_xfer(hIf0, 0x21, 0x01, 0x0100, 0x0500, &mute0, 1);
        ctrl_xfer(hIf0, 0x21, 0x01, 0x0100, 0x0900, &mute1, 1);
        ctrl_xfer(hIf0, 0x21, 0x01, 0x0200, 0x0200, &volQ8, 2);

        outMem = static_cast<uint8_t*>(calloc(N_OUT, OUT_SLOT_BYTES));
        inMem  = static_cast<uint8_t*>(calloc(N_IN, IN_PKTS * IN_PKT_BYTES));
        if (!outMem || !inMem) { close(); return false; }

        bool ok = g_usb.GetAssociatedInterface(hIf0, 0, &hIf1) &&
                  g_usb.GetAssociatedInterface(hIf0, 1, &hIf2) &&
                  g_usb.SetCurrentAlternateSetting(hIf1, 1) &&
                  g_usb.SetCurrentAlternateSetting(hIf2, 1) &&
                  g_usb.RegisterIsochBuffer(hIf1, 0x01, outMem, N_OUT * OUT_SLOT_BYTES, &hOutIso) &&
                  g_usb.RegisterIsochBuffer(hIf2, 0x81, inMem,  N_IN * IN_PKTS * IN_PKT_BYTES, &hInIso);
        if (!ok) { close(); return false; }

        for (int i = 0; i < N_OUT; i++) outOv[i].hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        for (int i = 0; i < N_IN;  i++) inOv[i].hEvent  = CreateEventA(NULL, TRUE, FALSE, NULL);
        return true;
    }

    void prime_in() {
        for (int i = 0; i < N_IN; i++) {
            BOOL ok = g_usb.ReadIsochPipeAsap(hInIso, i * IN_PKTS * IN_PKT_BYTES,
                                              IN_PKTS * IN_PKT_BYTES, (i > 0),
                                              IN_PKTS, inDesc[i], &inOv[i]);
            inPending[i] = ok || (GetLastError() == ERROR_IO_PENDING);
        }
    }

    // Drain completed IN packets: push implicit feedback counts, optionally forward mic PCM and track peak.
    void harvest_in(FbQueue& fbq, StereoRing* micRing, std::atomic<uint64_t>* micPkts,
                    int* micPeak, int* inPktsOk, int* inBytesTotal) {
        int16_t stereoTmp[64 * 2];
        for (int k = 0; k < N_IN; k++) {
            if (!inPending[k] || WaitForSingleObject(inOv[k].hEvent, 0) != WAIT_OBJECT_0) continue;
            ULONG xfer = 0;
            if (g_usb.GetOverlappedResult(hIf2, &inOv[k], &xfer, FALSE)) {
                for (int p = 0; p < IN_PKTS; p++) {
                    if (inDesc[k][p].Status == 0 && inDesc[k][p].Length >= 80 && inDesc[k][p].Length <= 112) {
                        uint16_t nSamp = static_cast<uint16_t>(inDesc[k][p].Length / 2);
                        if (nSamp >= 46 && nSamp <= 50) fbq.push(nSamp);
                        if (inPktsOk)     (*inPktsOk)++;
                        if (inBytesTotal) (*inBytesTotal) += inDesc[k][p].Length;
                        auto* s = reinterpret_cast<const int16_t*>(inMem + k * IN_PKTS * IN_PKT_BYTES + inDesc[k][p].Offset);
                        if (micRing && nSamp <= 64) {
                            for (uint16_t n = 0; n < nSamp; n++) {
                                stereoTmp[n * 2] = stereoTmp[n * 2 + 1] = s[n];
                            }
                            micRing->push(stereoTmp, nSamp);
                            if (micPkts) micPkts->fetch_add(1, std::memory_order_relaxed);
                        }
                        if (micPeak) {
                            for (uint16_t n = 0; n < nSamp; n++) {
                                int a = abs(static_cast<int>(s[n]));
                                if (a > *micPeak) *micPeak = a;
                            }
                        }
                    }
                }
            }
            ResetEvent(inOv[k].hEvent);
            BOOL ok = g_usb.ReadIsochPipeAsap(hInIso, k * IN_PKTS * IN_PKT_BYTES,
                                              IN_PKTS * IN_PKT_BYTES, TRUE,
                                              IN_PKTS, inDesc[k], &inOv[k]);
            inPending[k] = ok || (GetLastError() == ERROR_IO_PENDING);
        }
    }

    void close() {
        // Cancel and drain EVERY pending IRP before releasing events/buffers (prevents UAF on unplug/exit).
        if (hDev != INVALID_HANDLE_VALUE) {
            CancelIoEx(hDev, NULL);
            ULONG xfer = 0;
            for (int i = 0; i < N_OUT; i++) {
                if (outPending[i] && hIf1) g_usb.GetOverlappedResult(hIf1, &outOv[i], &xfer, TRUE);
                outPending[i] = false;
                if (outOv[i].hEvent) { CloseHandle(outOv[i].hEvent); outOv[i].hEvent = NULL; }
            }
            for (int i = 0; i < N_IN; i++) {
                if (inPending[i] && hIf2) g_usb.GetOverlappedResult(hIf2, &inOv[i], &xfer, TRUE);
                inPending[i] = false;
                if (inOv[i].hEvent) { CloseHandle(inOv[i].hEvent); inOv[i].hEvent = NULL; }
            }
        }
        if (hOutIso) { g_usb.UnregisterIsochBuffer(hOutIso); hOutIso = nullptr; }
        if (hInIso)  { g_usb.UnregisterIsochBuffer(hInIso);  hInIso  = nullptr; }
        if (hIf1)    { g_usb.SetCurrentAlternateSetting(hIf1, 0); g_usb.Free(hIf1); hIf1 = nullptr; }
        if (hIf2)    { g_usb.SetCurrentAlternateSetting(hIf2, 0); g_usb.Free(hIf2); hIf2 = nullptr; }
        if (hIf0)    { g_usb.Free(hIf0); hIf0 = nullptr; }
        if (hDev != INVALID_HANDLE_VALUE) { CloseHandle(hDev); hDev = INVALID_HANDLE_VALUE; }
        free(outMem); outMem = nullptr;
        free(inMem);  inMem  = nullptr;
    }

    ~AppleUsbSession() { close(); }
};

} // namespace

bool usb_load_winusb() {
    HMODULE m = LoadLibraryA("winusb.dll");
    if (!m) return false;
#define LOAD(field, fn) g_usb.field = reinterpret_cast<decltype(g_usb.field)>(reinterpret_cast<void*>(GetProcAddress(m, #fn))); if (!g_usb.field) return false;
    LOAD(Initialize,                 WinUsb_Initialize);
    LOAD(Free,                       WinUsb_Free);
    LOAD(GetAssociatedInterface,     WinUsb_GetAssociatedInterface);
    LOAD(SetCurrentAlternateSetting, WinUsb_SetCurrentAlternateSetting);
    LOAD(ControlTransfer,            WinUsb_ControlTransfer);
    LOAD(RegisterIsochBuffer,        WinUsb_RegisterIsochBuffer);
    LOAD(UnregisterIsochBuffer,      WinUsb_UnregisterIsochBuffer);
    LOAD(WriteIsochPipeAsap,         WinUsb_WriteIsochPipeAsap);
    LOAD(ReadIsochPipeAsap,          WinUsb_ReadIsochPipeAsap);
    LOAD(GetOverlappedResult,        WinUsb_GetOverlappedResult);
#undef LOAD
    return true;
}

void usb_bridge_loop(const UsbBridgeConfig& cfg) {
    DWORD taskIdx = 0;
    HANDLE hAvrt = AvSetMmThreadCharacteristicsA("Pro Audio", &taskIdx);
    auto notify = [&]() { if (cfg.onStatus) cfg.onStatus(cfg.statusCtx); };

    while (!cfg.stop->load(std::memory_order_relaxed)) {
        AppleUsbSession usb;
        char path[512];
        double curVolDb = cfg.stats->hwVolQ8.load(std::memory_order_relaxed) / 256.0;
        if (!usb.open(curVolDb, path, sizeof(path))) {
            if (cfg.stats->usbConnected.exchange(false)) notify();
            Sleep(1000);
            continue;
        }
        cfg.stats->volDirty.store(false, std::memory_order_relaxed);

        cfg.stats->usbConnected.store(true);
        notify();
        if (cfg.log) cfg.log("[USB] Apple EarPods connected (48 kHz 16-bit stereo, HW vol %.1f dB)\n", curVolDb);

        usb.prime_in();
        AdaptivePuller puller;
        FbQueue fbq;
        ChimeGen chime;
        chime.start(587.33, 880.0); // Soft ascending connect chime (D5 -> A5)
        cfg.ring->drain();

        uint64_t frameIdx = 0;
        int consecErrs = 0;
        bool stoppingChime = false;
        int stopTail = N_OUT;
        DWORD lastLog = GetTickCount();

        while (true) {
            if (cfg.stop->load(std::memory_order_relaxed)) {
                if (!stoppingChime) {
                    stoppingChime = true;
                    chime.start(659.25, 440.0); // Soft descending shutdown chime (E5 -> A4)
                } else if (!chime.active() && --stopTail <= 0) {
                    break;
                }
            }

            int slot = static_cast<int>(frameIdx % N_OUT);
            if (usb.outPending[slot]) {
                ULONG xfer = 0;
                if (!g_usb.GetOverlappedResult(usb.hIf1, &usb.outOv[slot], &xfer, TRUE)) {
                    DWORD e = GetLastError();
                    cfg.stats->outErrs.fetch_add(1, std::memory_order_relaxed);
                    if (e == ERROR_DEVICE_NOT_CONNECTED || e == ERROR_GEN_FAILURE || ++consecErrs > 30) {
                        if (cfg.log) cfg.log("[USB] Disconnected/stalled (err=%lu), reconnecting...\n", e);
                        break;
                    }
                } else {
                    consecErrs = 0;
                }
                usb.outPending[slot] = false;
                ResetEvent(usb.outOv[slot].hEvent);
            }

            usb.harvest_in(fbq, cfg.stats->micReady.load(std::memory_order_relaxed) ? cfg.micRing : nullptr,
                           &cfg.stats->micPkts, nullptr, nullptr, nullptr);

            if (cfg.stats->volDirty.exchange(false, std::memory_order_relaxed)) {
                int16_t v = cfg.stats->hwVolQ8.load(std::memory_order_relaxed);
                ctrl_xfer(usb.hIf0, 0x21, 0x01, 0x0200, 0x0200, &v, 2);
            }

            uint16_t nSamples = fbq.pop_or(48);
            auto* pcm = reinterpret_cast<int16_t*>(usb.outMem + slot * OUT_SLOT_BYTES);
            if (stoppingChime) {
                memset(pcm, 0, nSamples * 4);
            } else {
                puller.pull(*cfg.ring, pcm, nSamples);
            }
            chime.mix(pcm, nSamples);

            BOOL ok = g_usb.WriteIsochPipeAsap(usb.hOutIso, slot * OUT_SLOT_BYTES, nSamples * 4, (frameIdx > 0), &usb.outOv[slot]);
            if (!ok && GetLastError() != ERROR_IO_PENDING) {
                DWORD e = GetLastError();
                cfg.stats->outErrs.fetch_add(1, std::memory_order_relaxed);
                if (e == ERROR_DEVICE_NOT_CONNECTED || ++consecErrs > 30) break;
                ok = g_usb.WriteIsochPipeAsap(usb.hOutIso, slot * OUT_SLOT_BYTES, nSamples * 4, FALSE, &usb.outOv[slot]);
            }
            usb.outPending[slot] = ok || (GetLastError() == ERROR_IO_PENDING);

            frameIdx++;
            cfg.stats->outPkts.fetch_add(1, std::memory_order_relaxed);
            cfg.stats->underruns.store(puller.underruns, std::memory_order_relaxed);
            cfg.stats->ringFill.store(cfg.ring->available(), std::memory_order_relaxed);

            DWORD now = GetTickCount();
            if (cfg.log && now - lastLog >= 2000) {
                cfg.log("[STAT] out=%llu errs=%llu fill=%u (%.1f ms) underruns=%llu | mic=%llu\n",
                        (unsigned long long)cfg.stats->outPkts.load(),
                        (unsigned long long)cfg.stats->outErrs.load(),
                        cfg.stats->ringFill.load(), cfg.stats->ringFill.load() / 48.0,
                        (unsigned long long)cfg.stats->underruns.load(),
                        (unsigned long long)cfg.stats->micPkts.load());
                lastLog = now;
            }
        }

        usb.close();
        cfg.stats->usbConnected.store(false);
        notify();
        if (!cfg.stop->load()) Sleep(500);
    }

    if (hAvrt) AvRevertMmThreadCharacteristics(hAvrt);
}

int usb_run_tone_test(double volDb, LogFn log) {
    AppleUsbSession usb;
    char path[512];
    if (!usb.open(volDb, path, sizeof(path))) {
        if (log) log("WinUSB device VID_05AC&PID_1710&MI_00 not found (check Zadig on Interface 0).\n");
        return 1;
    }
    if (log) log("Opened %s (HW vol %.1f dB). Playing 2.5s 3-note chime...\n", path, volDb);

    usb.prime_in();
    FbQueue fbq;
    const double freqs[3] = { 440.0, 554.37, 659.25 };
    double phase = 0.0;
    int errs = 0, inPktsOk = 0, inBytes = 0, micPeak = 0;

    for (int f = 0; f < 2500; f++) {
        int slot = f % N_OUT;
        if (usb.outPending[slot]) {
            ULONG xfer = 0;
            if (!g_usb.GetOverlappedResult(usb.hIf1, &usb.outOv[slot], &xfer, TRUE)) errs++;
            usb.outPending[slot] = false;
            ResetEvent(usb.outOv[slot].hEvent);
        }
        usb.harvest_in(fbq, nullptr, nullptr, &micPeak, &inPktsOk, &inBytes);

        uint16_t nSamp = fbq.pop_or(48);
        double freq = freqs[(f * 3) / 2500];
        auto* pcm = reinterpret_cast<int16_t*>(usb.outMem + slot * OUT_SLOT_BYTES);
        for (uint16_t s = 0; s < nSamp; s++) {
            int16_t v = static_cast<int16_t>(sin(phase) * 10000.0);
            pcm[s * 2] = pcm[s * 2 + 1] = v;
            phase += 2.0 * 3.14159265358979323846 * freq / 48000.0;
            if (phase >= 2.0 * 3.14159265358979323846) phase -= 2.0 * 3.14159265358979323846;
        }
        BOOL ok = g_usb.WriteIsochPipeAsap(usb.hOutIso, slot * OUT_SLOT_BYTES, nSamp * 4, (f > 0), &usb.outOv[slot]);
        if (!ok && GetLastError() != ERROR_IO_PENDING) errs++;
        usb.outPending[slot] = ok || (GetLastError() == ERROR_IO_PENDING);
    }

    usb.close();
    if (log) log("Tone test done: errs=%d | IN pkts=%d avgBytes/ms=%.1f micPeak=%d\n",
                 errs, inPktsOk, inPktsOk ? (double)inBytes / inPktsOk : 0.0, micPeak);
    return errs == 0 ? 0 : 1;
}
