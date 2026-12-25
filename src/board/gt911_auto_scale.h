#pragma once

#include "config/app_config.h"

namespace board {

struct Gt911AutoScale {
    float scale_x = 1.0f;
    float scale_y = 1.0f;
};

// Reads the GT911's own reported "native" resolution (a separate, read-only area from
// the chip's actual touch-sensing config) and, on a unit where it doesn't match the
// panel, returns the scale factor that cancels esp32_smartdisplay's own
// gt911_process_coordinates() rescale for that mismatch — but only as a fallback. On
// most units that mismatch is itself the actual root cause of reduced touch precision,
// not something to compensate for: the chip's *actual* sensing output already matches
// the panel (its writable X/Y_Output_Max config fields), and only that separate,
// unrelated read-only area is wrong. gt911_process_coordinates() used it as an
// integer-divide scale (e.g. raw * 480 / 1085) *before* this function's compensating
// multiply ever ran, which throws away precision (collapsing raw_x's 480 possible values
// down to ~212 distinct buckets on one confirmed unit) that multiplying back up
// afterward can't recover — it corrects the average position, not the quantization.
// touch_driver.cpp's EnsureTouchEventHooked() checks X/Y_Output_Max itself and, when it
// matches the panel, clears process_coordinates directly on the touch handle instead —
// see WasGt911RescaleDisabled(). This function defers to that: returns identity
// immediately if it ran, and only falls through to the original
// read-the-resolution-field-and-compensate logic below for a unit where it didn't (the
// diag read failed, or that unit's real sensing output genuinely doesn't match the
// panel) — i.e. unchanged pre-fix behavior for that case, not a new assumption.
//
// Returns {1.0, 1.0} (identity) if no correction is needed or possible.
Gt911AutoScale DetectGt911AutoScale();

// board::ApplyCalibrationOrAutoScale() (declared in touch_driver.h, since shared code
// calls it through that board-agnostic header) is implemented in gt911_auto_scale.cpp:
// applies cfg's saved manual calibration if it has one (touch_calibrated) AND it was
// fitted against the same coordinate space this unit is currently in
// (touch_calibrated_rescale_disabled == WasGt911RescaleDisabled()) — a fit whose space
// has since changed (e.g. a firmware update that newly disabled a rescale which was
// active when the fit was saved) is distrusted the same as "never calibrated" rather
// than applied stale; one whose space hasn't changed stays trusted, including on every
// later boot after it was saved, not just the one it was saved on. Otherwise falls back
// to DetectGt911AutoScale() above. The one place this branch is decided — called
// both at boot (lvgl_port.cpp's Init()) and whenever the calibration wizard exits
// without having just saved a new result (screen_touch_calibration.cpp's
// ReturnToStatus()), so an aborted/timed-out wizard run restores whichever of the two
// was actually active before it started, instead of unconditionally re-applying
// touch_scale_*/touch_offset_* (which are meaningless identity defaults on a device
// that's never run the wizard).

} // namespace board
