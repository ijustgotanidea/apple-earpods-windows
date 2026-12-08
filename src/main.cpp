#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "audio_sync.h"
#include "usb_audio.h"
#include "wasapi_capture.h"
#include "ui.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

struct App {
    StereoRing ring;
    StereoRing micRing;
    BridgeStats stats;
    std::atomic<bool> stop{false};
    bool console = false;
    UiHandle* ui = nullptr;
};

static std::atomic<bool>* g_ctrlStop = nullptr;

void console_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

DWORD WINAPI capture_entry(LPVOID arg) {
    auto* app = static_cast<App*>(arg);
    wasapi_capture_loop({ &app->ring, &app->stats, &app->stop, ui_notify_status, app->ui, app->console ? console_log : nullptr });
    return 0;
}

DWORD WINAPI mic_render_entry(LPVOID arg) {
    auto* app = static_cast<App*>(arg);
    wasapi_mic_render_loop({ &app->micRing, &app->stats, &app->stop, ui_notify_status, app->ui, app->console ? console_log : nullptr });
    return 0;
}

DWORD WINAPI usb_entry(LPVOID arg) {
    auto* app = static_cast<App*>(arg);
    usb_bridge_loop({ 0.0, &app->ring, &app->micRing, &app->stats, &app->stop, ui_notify_status, app->ui, app->console ? console_log : nullptr });
    return 0;
}

BOOL WINAPI ctrl_handler(DWORD) {
    if (g_ctrlStop) g_ctrlStop->store(true);
    return TRUE;
}

int run_self_test() {
    // 1. Drift tests (+100 ppm and -100 ppm over 5s each)
    const double ppms[] = { +100.0, -100.0 };
    for (double ppm : ppms) {
        StereoRing r;
        AdaptivePuller p;
        int16_t in[48 * 2], out[50 * 2];
        double acc = 0.0, rate = 48.0 * (1.0 + ppm * 1e-6);
        for (int ms = 0; ms < 5000; ms++) {
            for (int i = 0; i < 48; i++) {
                int16_t v = static_cast<int16_t>((ms * 48 + i) & 0x3FFF);
                in[i * 2] = v; in[i * 2 + 1] = -v;
            }
            r.push(in, 48);
            acc += rate;
            uint32_t pullN = static_cast<uint32_t>(acc);
            acc -= pullN;
            p.pull(r, out, pullN);
        }
        uint32_t fill = r.available();
        if (p.underruns != 0 || fill < 600 || fill > 1400) {
            fprintf(stderr, "FAIL (drift %+.0f ppm): underruns=%llu fill=%u\n",
                    ppm, (unsigned long long)p.underruns, fill);
            return 1;
        }
    }

    // 2. SPSC overflow must never corrupt rd or exceed CAP
    {
        StereoRing r;
        int16_t zeros[1024 * 2]{};
        for (int i = 0; i < 20; i++) r.push(zeros, 1024);
        if (r.available() != StereoRing::CAP || r.rd.load() != 0 || r.overflows.load() == 0) {
            fprintf(stderr, "FAIL (overflow)\n");
            return 1;
        }
        r.drain();
        if (r.available() != 0) { fprintf(stderr, "FAIL (drain)\n"); return 1; }
    }

    // 3. FbQueue wrap-around, DAC volume Q8 clamping, and ChimeGen bounds
    {
        FbQueue q;
        for (uint16_t i = 0; i < 100; i++) q.push(i);
        if (q.pop_or(0) != 100 - FbQueue::CAP) { fprintf(stderr, "FAIL (FbQueue)\n"); return 1; }
        if (clamp_vol_q8(5.0) != 0 || clamp_vol_q8(-100.0) != -76 * 256 || clamp_vol_q8(-15.0) != -15 * 256) {
            fprintf(stderr, "FAIL (clamp_vol_q8)\n");
            return 1;
        }
        ChimeGen c;
        c.start(587.33, 880.0);
        int16_t buf[48 * 2]{};
        int peak = 0;
        for (int ms = 0; ms < 250; ms++) {
            memset(buf, 0, sizeof(buf));
            c.mix(buf, 48);
            for (int16_t s : buf) if (abs(s) > peak) peak = abs(s);
        }
        if (c.active() || peak < 3000 || peak > 5000) {
            fprintf(stderr, "FAIL (ChimeGen): active=%d peak=%d\n", c.active(), peak);
            return 1;
        }
    }

    printf("SELF-TEST PASSED (drift +-100ppm, SPSC overflow/drain, FbQueue, vol clamp, chime)\n");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    App app;
    int runSeconds = 0;
    bool toneTest = false;
    bool startHidden = false;
    double volDb = 0.0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--self-test") == 0)      return run_self_test();
        if (strcmp(argv[i], "--rename-devices") == 0) return wasapi_rename_devices(false, console_log);
        if (strcmp(argv[i], "--reset-names") == 0)    return wasapi_rename_devices(true,  console_log);
        if (strcmp(argv[i], "--tone-test") == 0)      { toneTest = true; app.console = true; }
        if (strcmp(argv[i], "--console") == 0)   app.console = true;
        if (strcmp(argv[i], "--minimized") == 0) startHidden = true;
        if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            app.console = true;
            runSeconds = atoi(argv[++i]);
        }
        if (strcmp(argv[i], "--vol") == 0 && i + 1 < argc) {
            volDb = atof(argv[++i]);
        }
    }

    app.stats.hwVolQ8.store(clamp_vol_q8(volDb), std::memory_order_relaxed);

    if (!usb_load_winusb()) {
        if (app.console) fprintf(stderr, "Failed to load winusb.dll\n");
        return 1;
    }

    if (toneTest) {
        double v = (volDb == 0.0) ? -15.0 : volDb;
        return usb_run_tone_test(v, console_log);
    }

    HANDLE hMutex = CreateMutexA(NULL, TRUE, "Local\\AppleEarPodsBridgeMutex");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Bring existing panel to front if user launches the exe again.
        HWND existing = FindWindowA("AppleEarPodsBridgeWnd", NULL);
        if (existing) { ShowWindow(existing, SW_SHOW); SetForegroundWindow(existing); }
        return 0;
    }

    if (app.console) {
        g_ctrlStop = &app.stop;
        SetConsoleCtrlHandler(ctrl_handler, TRUE);
    } else {
        app.ui = ui_create(&app.stats, &app.stop, startHidden);
    }

    HANDLE hCap = CreateThread(NULL, 0, capture_entry,    &app, 0, NULL);
    HANDLE hMic = CreateThread(NULL, 0, mic_render_entry, &app, 0, NULL);
    HANDLE hUsb = CreateThread(NULL, 0, usb_entry,        &app, 0, NULL);

    if (app.console) {
        DWORD start = GetTickCount();
        while (!app.stop.load()) {
            Sleep(100);
            if (runSeconds > 0 && static_cast<int>((GetTickCount() - start) / 1000) >= runSeconds) {
                app.stop.store(true);
            }
        }
    } else {
        ui_run_loop(app.ui);
        ui_destroy(app.ui);
    }

    app.stop.store(true);
    WaitForSingleObject(hUsb, 3000);
    WaitForSingleObject(hCap, 3000);
    WaitForSingleObject(hMic, 3000);
    CloseHandle(hUsb);
    CloseHandle(hCap);
    CloseHandle(hMic);
    CloseHandle(hMutex);
    return 0;
}
