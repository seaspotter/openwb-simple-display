// Historical: used to cancel esp32_smartdisplay's own GT911 coordinate rescale when it
// was actively making touch coordinates wrong for some units — see
// DetectGt911AutoScale()'s comment for why that's no longer needed. Kept as an identity
// no-op (rather than removed) so ApplyCalibrationOrAutoScale()'s fallback branch below
// still has something to call; a saved manual calibration always takes priority anyway,
// since it also corrects for real per-unit physical digitizer alignment, which this
// never could.
#pragma once

#include "config/app_config.h"

namespace board {

struct Gt911AutoScale {
    float scale_x = 1.0f;
    float scale_y = 1.0f;
};

// Used to read the GT911's own reported "native" resolution (a separate, read-only area
// from the chip's actual touch-sensing config) and, on units where it didn't match the
// panel, return the scale factor that cancelled esp32_smartdisplay's own
// gt911_process_coordinates() rescale for that mismatch.
//
// That rescale turned out to be the actual root cause of reduced touch precision, not a
// fix for it: on the one unit this was built against, the chip's *actual* sensing output
// already matched the panel (its writable X/Y_Output_Max config fields read 480x480) —
// only that separate, unrelated read-only area was wrong (1085x600). But
// gt911_process_coordinates() used it as an integer-divide scale (raw * 480 / 1085)
// *before* this function's compensating multiply ever ran, which throws away precision
// (collapsing raw_x's 480 possible values down to ~212 distinct buckets) that
// multiplying back up afterward can't recover — it corrects the average position, not
// the quantization. touch_driver.cpp now clears process_coordinates directly on the
// touch handle instead, so raw coordinates reach LVGL unmodified and there's nothing
// left here to compensate for.
//
// Always returns {1.0, 1.0} (identity).
Gt911AutoScale DetectGt911AutoScale();

// Applies cfg's saved manual calibration if it has one (touch_calibrated), or otherwise
// falls back to DetectGt911AutoScale() above. The one place this branch is decided —
// called both at boot (lvgl_port.cpp's Init()) and whenever the calibration wizard exits
// without having just saved a new result (screen_touch_calibration.cpp's
// ReturnToStatus()), so an aborted/timed-out wizard run restores whichever of the two
// was actually active before it started, instead of unconditionally re-applying
// touch_scale_*/touch_offset_* (which are meaningless identity defaults on a device
// that's never run the wizard).
void ApplyCalibrationOrAutoScale(const config::AppConfig& cfg);

} // namespace board
