#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "wasapi_capture.h"
#include "audio_sync.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <avrt.h>

#include <cwctype>
#include <cstring>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

namespace {

template <typename T>
struct ComPtr {
    T* p = nullptr;
    ~ComPtr() { reset(); }
    void reset() { if (p) { p->Release(); p = nullptr; } }
    T** put() { reset(); return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

bool icontains_w(const wchar_t* hay, const wchar_t* needle) {
    size_t n = wcslen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && towlower(hay[i]) == towlower(needle[i])) i++;
        if (i == n) return true;
    }
    return false;
}

IMMDevice* find_vbcable_capture(LogFn log) {
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(en.put())))) {
        return nullptr;
    }
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, col.put()))) return nullptr;

    UINT cnt = 0;
    col->GetCount(&cnt);
    for (UINT i = 0; i < cnt; i++) {
        ComPtr<IMMDevice> cand;
        if (FAILED(col->Item(i, cand.put()))) continue;
        ComPtr<IPropertyStore> ps;
        if (FAILED(cand->OpenPropertyStore(STGM_READ, ps.put()))) continue;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        bool match = false;
        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
            if (icontains_w(pv.pwszVal, L"CABLE Output") || icontains_w(pv.pwszVal, L"VB-Audio")) {
                if (log) log("[WASAPI] Found capture endpoint: %ls\n", pv.pwszVal);
                match = true;
            }
        }
        PropVariantClear(&pv);
        if (match) {
            IMMDevice* out = cand.p;
            cand.p = nullptr;
            return out;
        }
    }
    return nullptr;
}

} // namespace

void wasapi_capture_loop(const WasapiCaptureConfig& cfg) {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    DWORD taskIdx = 0;
    HANDLE hAvrt = AvSetMmThreadCharacteristicsA("Pro Audio", &taskIdx);
    auto notify = [&]() { if (cfg.onStatus) cfg.onStatus(cfg.statusCtx); };

    while (!cfg.stop->load(std::memory_order_relaxed)) {
        ComPtr<IMMDevice> dev;
        dev.p = find_vbcable_capture(cfg.log);
        if (!dev) {
            if (cfg.stats->audioReady.exchange(false)) notify();
            if (cfg.log) cfg.log("[WASAPI] Waiting for 'CABLE Output (VB-Audio Virtual Cable)'...\n");
            Sleep(1000);
            continue;
        }

        ComPtr<IAudioClient> client;
        ComPtr<IAudioCaptureClient> cap;
        HANDLE hEvent = CreateEventA(NULL, FALSE, FALSE, NULL);
        HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, reinterpret_cast<void**>(client.put()));

        if (SUCCEEDED(hr)) {
            WAVEFORMATEX wfx{};
            wfx.wFormatTag      = WAVE_FORMAT_PCM;
            wfx.nChannels       = 2;
            wfx.nSamplesPerSec  = 48000;
            wfx.wBitsPerSample  = 16;
            wfx.nBlockAlign     = 4;
            wfx.nAvgBytesPerSec = 48000 * 4;

            DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                          AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                          AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 40 * 10000, 0, &wfx, NULL);
            if (SUCCEEDED(hr)) hr = client->SetEventHandle(hEvent);
            if (SUCCEEDED(hr)) hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(cap.put()));
            if (SUCCEEDED(hr)) hr = client->Start();
        }

        if (FAILED(hr) || !cap) {
            if (cfg.log) cfg.log("[WASAPI] Init failed hr=0x%08lX\n", (unsigned long)hr);
            if (hEvent) CloseHandle(hEvent);
            cfg.stats->audioReady.store(false);
            Sleep(1000);
            continue;
        }

        cfg.stats->audioReady.store(true);
        notify();
        if (cfg.log) cfg.log("[WASAPI] Capture started (48000 Hz 16-bit stereo)\n");

        while (!cfg.stop->load(std::memory_order_relaxed)) {
            DWORD w = WaitForSingleObject(hEvent, 100);
            if (w != WAIT_OBJECT_0 && w != WAIT_TIMEOUT) break;

            UINT32 pktLen = 0;
            hr = cap->GetNextPacketSize(&pktLen);
            if (FAILED(hr)) break;
            while (pktLen > 0) {
                BYTE* pData = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = cap->GetBuffer(&pData, &frames, &flags, NULL, NULL);
                if (FAILED(hr)) break;
                if (frames > 0) {
                    const int16_t* src = (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                                             ? nullptr
                                             : reinterpret_cast<const int16_t*>(pData);
                    cfg.ring->push(src, frames);
                }
                cap->ReleaseBuffer(frames);
                hr = cap->GetNextPacketSize(&pktLen);
                if (FAILED(hr)) break;
            }
            if (FAILED(hr)) break;
        }

        client->Stop();
        CloseHandle(hEvent);
        cfg.stats->audioReady.store(false);
        notify();
        if (!cfg.stop->load()) Sleep(500);
    }

    if (hAvrt) AvRevertMmThreadCharacteristics(hAvrt);
    CoUninitialize();
}
