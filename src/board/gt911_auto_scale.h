// Automatically cancels esp32_smartdisplay's own GT911 coordinate rescale when it's
// actively making touch coordinates wrong for this unit — see gt911_auto_scale.cpp for
// the full story. Applied only as a fallback default when no one has run the on-device
// 2-point calibration wizard yet (AppConfig::touch_calibrated still false) — a saved
// manual calibration always takes priority, since it also corrects for real per-unit
// physical digitizer alignment, which this can't know about.
#pragma once

#include "config/app_config.h"

namespace board {

struct Gt911AutoScale {
    float scale_x = 1.0f;
    float scale_y = 1.0f;
};

// Reads the GT911's own reported "native" resolution (GT911_PRODUCT_ID_REG, a separate,
// read-only area from the chip's actual touch-sensing config) and, if it doesn't match
// the panel's real size, returns the scale factor that exactly cancels
// esp32_smartdisplay's own internal rescale for that mismatch.
//
// Confirmed live, on one misconfigured unit of this exact board: the chip's *actual*
// sensing output already matches the panel correctly (its writable X/Y_Output_Max config
// fields read 480x480, same as a known-good unit) — but a stale/incorrect value in this
// separate read-only area (1085x600 on that unit) makes esp_touch_gt911.c's
// gt911_read_info() think it needs to rescale, and gt911_process_coordinates() then
// "corrects" an already-correct coordinate, shrinking it by roughly panel/reported
// (≈480/1085 on X). Multiplying its output back up by reported/panel exactly cancels
// that, recovering the original (correct) raw value. The resulting formula generalizes
// to any future unit reporting a different wrong resolution, not just this one pair of
// numbers — it was cross-checked against this unit's own manually-calibrated, working
// scale (2.33/1.27 found empirically vs. 1085/480≈2.26 and 600/480=1.25 computed here;
// the small remaining gap, plus that calibration's non-zero offset, is this specific
// unit's real physical alignment — exactly what the 2-point wizard remains for).
//
// Returns {1.0, 1.0} (identity, a no-op) if the resolution already matches, or if the
// read fails for any reason.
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
