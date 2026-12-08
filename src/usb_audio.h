#pragma once

#include <atomic>
#include <cstdint>

struct StereoRing;

struct BridgeStats {
    std::atomic<bool> usbConnected{false};
    std::atomic<bool> audioReady{false};
    std::atomic<bool> micReady{false};
    std::atomic<uint64_t> outPkts{0};
    std::atomic<uint64_t> outErrs{0};
    std::atomic<uint64_t> underruns{0};
    std::atomic<uint64_t> micPkts{0};
    std::atomic<uint32_t> ringFill{0};
    std::atomic<int16_t> hwVolQ8{0}; // 1/256 dB, clamped [-76*256 .. 0]
    std::atomic<bool> volDirty{false};
};

inline int16_t clamp_vol_q8(double db) {
    int v = static_cast<int>(db * 256.0 + (db >= 0.0 ? 0.5 : -0.5));
    if (v < -76 * 256) v = -76 * 256;
    if (v > 0) v = 0;
    return static_cast<int16_t>(v);
}

using StatusNotifyFn = void (*)(void* ctx);
using LogFn          = void (*)(const char* fmt, ...);

struct UsbBridgeConfig {
    double hwVolDb = 0.0;
    StereoRing* ring = nullptr;
    StereoRing* micRing = nullptr;
    BridgeStats* stats = nullptr;
    std::atomic<bool>* stop = nullptr;
    StatusNotifyFn onStatus = nullptr;
    void* statusCtx = nullptr;
    LogFn log = nullptr;
};

bool usb_load_winusb();
void usb_bridge_loop(const UsbBridgeConfig& cfg);
int  usb_run_tone_test(double volDb, LogFn log);
