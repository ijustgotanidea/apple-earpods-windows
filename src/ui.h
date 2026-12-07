#pragma once

#include "usb_audio.h"
#include <atomic>

struct UiHandle;

bool startup_is_enabled();
bool startup_set_enabled(bool enable);

UiHandle* ui_create(BridgeStats* stats, std::atomic<bool>* stop, bool startHidden);
void      ui_notify_status(void* uiHandle);
void      ui_run_loop(UiHandle* ui);
void      ui_destroy(UiHandle* ui);
