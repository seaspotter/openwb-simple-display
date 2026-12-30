// GT911 touch is initialized together with the display by board::InitDisplay(); this
// module adds rotation-aware coordinate handling, touch-timestamp tracking, and a linear
// per-axis calibration (see screen_touch_calibration.cpp) layered on top of whatever
// esp32_smartdisplay's own driver reads.
#pragma once

#include <cstdint>

#include "config/app_config.h"

namespace board {

// Applies AppConfig::rotation to the registered input device. Call after InitDisplay().
void SetTouchRotation(uint16_t rotation_degrees);

// Applies a previously-saved calibration (see AppConfig::touch_scale_x etc.) to raw touch
// reads: calibrated = raw * scale + offset, in the panel's native (pre-rotation)
// coordinate space. Call once at boot, after SetTouchRotation.
void ApplyTouchCalibration(float scale_x, float offset_x, float scale_y, float offset_y);

// While calibration mode is active, raw (unscaled, pre-calibration) touch coordinates are
// both what's delivered to LVGL widgets (so a stale bad calibration can't make the
// calibration screen itself hard to use) and what PollRawTouchPress reports — the
// calibration screen only ever reads the latter, not normal LVGL click events, since it
// doesn't rely on hitting a particular widget.
void BeginTouchCalibration();
void EndTouchCalibration();

// Edge-triggered: true at most once per physical press, consuming it. Native
// touch-controller coordinates — not display/rotation-adjusted.
bool PollRawTouchPress(int32_t* out_x, int32_t* out_y);

// True once SetTouchRotation() has run (it always runs before
// ApplyCalibrationOrAutoScale(), at every call site) and found, via ReadGt911Diag(),
// that this unit's actual GT911 sensing output already matches the panel — in which case
// it cleared esp_lcd_touch_config_t::process_coordinates so esp32_smartdisplay's own
// rescale never runs. gt911_auto_scale.cpp checks this before computing its own
// compensating scale: with the rescale already disabled there's nothing left to
// compensate for, and applying one anyway would just reintroduce the precision bug this
// was built to fix.
bool WasGt911RescaleDisabled();

// Applies cfg's saved manual calibration if valid for this unit's current coordinate
// space, otherwise falls back to an auto-detected scale. See gt911_auto_scale.h (the
// GT911-specific implementation of this) for the full story; called from shared code
// (lvgl_port.cpp, screen_touch_calibration.cpp) through this board-agnostic header.
void ApplyCalibrationOrAutoScale(const config::AppConfig& cfg);

#ifdef ARDUINO_ESP32P4_DEV
// Two-finger gesture support (pinch/pan on the landscape power-history graph), P4 board
// only — declared here, not just in src/board_p4/touch_driver.h, because shared code's
// quoted #include "board/touch_driver.h" always resolves to this file regardless of
// which board env is building (GCC searches the including file's own directory before
// -I src; only board_p4/touch_driver.cpp's own sibling #include "touch_driver.h" ever
// finds board_p4/touch_driver.h instead). ARDUINO_ESP32P4_DEV keeps this declaration (and
// every shared call site using it) out of the GT911/S3 build, which has no such function
// and never calls it. See src/board_p4/touch_driver.h's copy of this comment for what it
// does; defined only in src/board_p4/touch_driver.cpp, which this file's own board
// (GT911/S3) build never compiles.
uint8_t PollTwoFingerContacts(int32_t out_x[2], int32_t out_y[2]);
#endif

} // namespace board
