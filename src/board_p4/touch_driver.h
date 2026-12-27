// GSL3680 touch is initialized together with the display by board::InitDisplay() (via
// chipguy_JC8012P4A1C_display), which maps its native coordinates to the active rotation
// in hardware — unlike the ESP32-S3/GT911 board, this chip needs no rescale and no manual
// calibration. Same public API as src/board/touch_driver.h so shared UI code
// (screen_touch_calibration.cpp, api_routes.cpp) needs no board-specific branches; see
// touch_driver.cpp for what each function actually does (or doesn't) here.
#pragma once

#include <cstdint>

#include "config/app_config.h"

namespace board {

void SetTouchRotation(uint16_t rotation_degrees);
void ApplyTouchCalibration(float scale_x, float offset_x, float scale_y, float offset_y);
void BeginTouchCalibration();
void EndTouchCalibration();
bool PollRawTouchPress(int32_t* out_x, int32_t* out_y);
bool WasGt911RescaleDisabled();
void ApplyCalibrationOrAutoScale(const config::AppConfig& cfg);

// Two-finger gesture support (pinch/pan on the landscape power-history graph) — raw,
// untracked contacts, not the single finger LVGL's own indev follows for normal taps/
// drags (see gsl3680_touch::getTouches()). Already mapped to the active rotation/screen
// coordinates. Returns how many of out_x/out_y (each sized 2) were filled.
uint8_t PollTwoFingerContacts(int32_t out_x[2], int32_t out_y[2]);

} // namespace board
