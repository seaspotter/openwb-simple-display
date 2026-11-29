// Home screen: single chargepoint full-screen, or a swipeable pager with a persistent
// status bar + flow panel when multiple chargepoints are configured.
#pragma once

#include <cstdint>

#include <lvgl.h>

namespace screens {

void ShowStatusScreen(uint8_t chargepoint_count);

// Stops the status screen's own periodic refresh timer, if one is running. Needed by
// anything that deletes the active status screen without going through ShowStatusScreen
// itself (which otherwise handles this internally before swapping in a new one) —
// screen_touch_calibration.cpp, specifically: without this, the timer keeps firing every
// kRefreshIntervalMs against the now-freed chargepoint card widgets, a use-after-free
// that reliably crashes the device within one tick of leaving the status screen.
void StopRefreshTimer();

// Screenshot/documentation tool only (see src/sim/screenshot_main.cpp) — the first
// chargepoint card on the currently-shown status screen, or nullptr if none exists yet.
lv_obj_t* DebugGetFirstChargepointCard();

// Screenshot/documentation tool only — opens the same on-device actions menu a
// long-press on the status bar's background panel does, without needing to simulate the
// gesture itself.
void DebugOpenActionsMenu();

} // namespace screens
