#pragma once

#include "config/app_config.h"

namespace board {

struct Gt911AutoScale {
    float scale_x = 1.0f;
    float scale_y = 1.0f;
};

// Fallback for when touch_driver.cpp's EnsureTouchEventHooked() (the preferred fix)
// can't clear GT911's rescale directly: reads the chip's reported "native" resolution
// and, if it doesn't match the panel, returns the scale factor that cancels
// esp32_smartdisplay's gt911_process_coordinates() integer-divide rescale. That rescale
// quantizes raw coordinates before this function ever runs, so it corrects the average
// position but not the lost precision.
// Returns {1.0, 1.0} (identity) if no correction is needed or possible.
Gt911AutoScale DetectGt911AutoScale();

// Applies cfg's saved manual calibration only if it was fitted in the same coordinate
// space this unit is currently in (touch_calibrated_rescale_disabled ==
// WasGt911RescaleDisabled()); a stale fit is treated like "never calibrated" rather than
// applied anyway. Otherwise falls back to DetectGt911AutoScale(). Called at boot and
// whenever the calibration wizard exits without saving a new result, so an aborted
// wizard run restores whichever source was active before it started.
void ApplyCalibrationOrAutoScale(const config::AppConfig& cfg);

} // namespace board
