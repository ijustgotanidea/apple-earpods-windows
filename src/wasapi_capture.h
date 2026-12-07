#pragma once

#include "usb_audio.h"

struct WasapiCaptureConfig {
    StereoRing* ring = nullptr;
    BridgeStats* stats = nullptr;
    std::atomic<bool>* stop = nullptr;
    StatusNotifyFn onStatus = nullptr;
    void* statusCtx = nullptr;
    LogFn log = nullptr;
};

void wasapi_capture_loop(const WasapiCaptureConfig& cfg);
