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

IMMDevice* find_endpoint_matching(EDataFlow flow, const wchar_t* const* patterns, size_t nPat, LogFn log, const char* tag) {
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(en.put())))) {
        return nullptr;
    }
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, col.put()))) return nullptr;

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
            for (size_t k = 0; k < nPat; k++) {
                if (icontains_w(pv.pwszVal, patterns[k])) {
                    if (log) log("[WASAPI] Found %s endpoint: %ls\n", tag, pv.pwszVal);
                    match = true;
                    break;
                }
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

WAVEFORMATEX make_pcm48_stereo() {
    WAVEFORMATEX wfx{};
    wfx.wFormatTag      = WAVE_FORMAT_PCM;
    wfx.nChannels       = 2;
    wfx.nSamplesPerSec  = 48000;
    wfx.wBitsPerSample  = 16;
    wfx.nBlockAlign     = 4;
    wfx.nAvgBytesPerSec = 48000 * 4;
    return wfx;
}

} // namespace

void wasapi_capture_loop(const WasapiCaptureConfig& cfg) {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    DWORD taskIdx = 0;
    HANDLE hAvrt = AvSetMmThreadCharacteristicsA("Pro Audio", &taskIdx);
    auto notify = [&]() { if (cfg.onStatus) cfg.onStatus(cfg.statusCtx); };
    // Match only the primary VB-Cable (never Hi-Fi Cable Output, which would loop mic back to headphones).
    const wchar_t* const patterns[] = { L"VB-Audio Virtual Cable" };

    while (!cfg.stop->load(std::memory_order_relaxed)) {
        ComPtr<IMMDevice> dev;
        dev.p = find_endpoint_matching(eCapture, patterns, 1, cfg.log, "capture");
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
            WAVEFORMATEX wfx = make_pcm48_stereo();
            DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                          AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                          AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 40 * 10000, 0, &wfx, NULL);
            if (SUCCEEDED(hr)) hr = client->SetEventHandle(hEvent);
            if (SUCCEEDED(hr)) hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(cap.put()));
            if (SUCCEEDED(hr)) hr = client->Start();
        }

        if (FAILED(hr) || !cap) {
            if (cfg.log) cfg.log("[WASAPI] Capture init failed hr=0x%08lX\n", (unsigned long)hr);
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

void wasapi_mic_render_loop(const WasapiCaptureConfig& cfg) {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    DWORD taskIdx = 0;
    HANDLE hAvrt = AvSetMmThreadCharacteristicsA("Pro Audio", &taskIdx);
    auto notify = [&]() { if (cfg.onStatus) cfg.onStatus(cfg.statusCtx); };
    // Match the immutable adapter name so user-renamed endpoints still bind cleanly.
    const wchar_t* const patterns[] = { L"VB-Audio Hi-Fi Cable", L"CABLE-A Input", L"CABLE-B Input" };

    while (!cfg.stop->load(std::memory_order_relaxed)) {
        ComPtr<IMMDevice> dev;
        dev.p = find_endpoint_matching(eRender, patterns, 3, cfg.log, "mic render");
        if (!dev) {
            if (cfg.stats->micReady.exchange(false)) notify();
            Sleep(2000);
            continue;
        }

        ComPtr<IAudioClient> client;
        ComPtr<IAudioRenderClient> ren;
        HANDLE hEvent = CreateEventA(NULL, FALSE, FALSE, NULL);
        UINT32 bufFrames = 0;
        HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, reinterpret_cast<void**>(client.put()));

        if (SUCCEEDED(hr)) {
            WAVEFORMATEX wfx = make_pcm48_stereo();
            DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                          AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                          AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 40 * 10000, 0, &wfx, NULL);
            if (SUCCEEDED(hr)) hr = client->GetBufferSize(&bufFrames);
            if (SUCCEEDED(hr)) hr = client->SetEventHandle(hEvent);
            if (SUCCEEDED(hr)) hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(ren.put()));
            if (SUCCEEDED(hr)) {
                // Prime render buffer with silence before starting.
                BYTE* pData = nullptr;
                if (SUCCEEDED(ren->GetBuffer(bufFrames, &pData))) {
                    memset(pData, 0, bufFrames * 4);
                    ren->ReleaseBuffer(bufFrames, 0);
                }
                hr = client->Start();
            }
        }

        if (FAILED(hr) || !ren) {
            if (cfg.log) cfg.log("[WASAPI] Mic render init failed hr=0x%08lX\n", (unsigned long)hr);
            if (hEvent) CloseHandle(hEvent);
            cfg.stats->micReady.store(false);
            Sleep(2000);
            continue;
        }

        cfg.ring->drain();
        AdaptivePuller puller;
        cfg.stats->micReady.store(true);
        notify();
        if (cfg.log) cfg.log("[WASAPI] Mic render started (48000 Hz 16-bit stereo -> virtual mic cable)\n");

        while (!cfg.stop->load(std::memory_order_relaxed)) {
            DWORD w = WaitForSingleObject(hEvent, 100);
            if (w != WAIT_OBJECT_0 && w != WAIT_TIMEOUT) break;

            UINT32 pad = 0;
            hr = client->GetCurrentPadding(&pad);
            if (FAILED(hr)) break;
            UINT32 todo = (bufFrames > pad) ? (bufFrames - pad) : 0;
            if (todo == 0) continue;

            BYTE* pData = nullptr;
            hr = ren->GetBuffer(todo, &pData);
            if (FAILED(hr)) break;
            if (cfg.stats->usbConnected.load(std::memory_order_relaxed)) {
                puller.pull(*cfg.ring, reinterpret_cast<int16_t*>(pData), todo);
            } else {
                memset(pData, 0, todo * 4);
            }
            hr = ren->ReleaseBuffer(todo, 0);
            if (FAILED(hr)) break;
        }

        client->Stop();
        CloseHandle(hEvent);
        cfg.stats->micReady.store(false);
        notify();
        if (!cfg.stop->load()) Sleep(500);
    }

    if (hAvrt) AvRevertMmThreadCharacteristics(hAvrt);
    CoUninitialize();
}

// Windows internal IPolicyConfig (used by mmsys.cpl to edit endpoint properties via AudioEndpointBuilder).
// Must stay at global scope (not anonymous namespace) so GCC -O2 does not devirtualize pure COM slots.
// shortcut: undocumented COM vtable (stable Win7..Win11 24H2); update IID/vtable if Microsoft changes AudioSes.
struct IPolicyConfig : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, struct DeviceShareMode*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, struct DeviceShareMode*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, BOOL, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, BOOL, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};

namespace {

static const CLSID CLSID_PolicyConfigClient = { 0x870af99c, 0x171d, 0x4f9e, { 0xaf,0x0d,0xe6,0x3d,0xf4,0x0c,0x2b,0xc9 } };
static const IID   IID_IPolicyConfig        = { 0xf8679f50, 0x850a, 0x41cf, { 0x9c,0x72,0x43,0x0f,0x29,0x02,0x90,0xc8 } };

bool rename_one(IMMDeviceEnumerator* en, IPolicyConfig* pc, EDataFlow flow,
                const wchar_t* matchAdapter, const wchar_t* excludeSub,
                const wchar_t* newName, LogFn log, HRESULT& outHr) {
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, col.put()))) return false;
    UINT cnt = 0;
    col->GetCount(&cnt);
    for (UINT i = 0; i < cnt; i++) {
        ComPtr<IMMDevice> dev;
        if (FAILED(col->Item(i, dev.put()))) continue;
        ComPtr<IPropertyStore> ps;
        if (FAILED(dev->OpenPropertyStore(STGM_READ, ps.put()))) continue;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        bool hit = false;
        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
            hit = icontains_w(pv.pwszVal, matchAdapter) && (!excludeSub || !icontains_w(pv.pwszVal, excludeSub));
        }
        PropVariantClear(&pv);
        if (!hit) continue;

        LPWSTR devId = nullptr;
        if (FAILED(dev->GetId(&devId)) || !devId) continue;
        wchar_t nameBuf[128]{};
        wcsncpy(nameBuf, newName, 127);
        PROPVARIANT nv;
        PropVariantInit(&nv);
        nv.vt = VT_LPWSTR;
        nv.pwszVal = nameBuf;
        outHr = pc->SetPropertyValue(devId, FALSE, PKEY_Device_DeviceDesc, &nv);
        if (log) log("[RENAME] %ls -> '%ls' (hr=0x%08lX)\n", devId, newName, (unsigned long)outHr);
        CoTaskMemFree(devId);
        return SUCCEEDED(outHr);
    }
    return false;
}

} // namespace

int wasapi_rename_devices(bool restoreDefaults, LogFn log) {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int rc = 1;
    {
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IPolicyConfig> pc;
        HRESULT hr1 = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                                       __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(en.put()));
        HRESULT hr2 = CoCreateInstance(CLSID_PolicyConfigClient, NULL, CLSCTX_ALL,
                                       IID_IPolicyConfig, reinterpret_cast<void**>(pc.put()));
        if (SUCCEEDED(hr1) && SUCCEEDED(hr2)) {
            HRESULT hrA = S_OK, hrB = S_OK;
            bool okA = rename_one(en.p, pc.p, eRender,  L"VB-Audio Virtual Cable", L"16ch",
                                  restoreDefaults ? L"CABLE Input" : L"Apple EarPods", log, hrA);
            bool okB = rename_one(en.p, pc.p, eCapture, L"VB-Audio Hi-Fi Cable", nullptr,
                                  restoreDefaults ? L"Hi-Fi Cable Output" : L"Apple EarPods Mic", log, hrB);
            if (okA || okB) rc = 0;
            else if (hrA == E_ACCESSDENIED || hrB == E_ACCESSDENIED) rc = 5;
        } else if (log) {
            log("[RENAME] COM init failed hr1=0x%08lX hr2=0x%08lX\n", (unsigned long)hr1, (unsigned long)hr2);
        }
    }
    CoUninitialize();
    return rc;
}
