#include "gt911_auto_scale.h"

#include <cstdint>

#include <Arduino.h>

#include "board_pins.h"
#include "gt911_diag.h"
#include "touch_driver.h"

namespace board {

Gt911AutoScale DetectGt911AutoScale() {
    Gt911AutoScale result;

    // touch_driver.cpp already cleared the vendored rescale for this unit — nothing left
    // to compensate for, and compensating anyway would reintroduce the precision loss
    // this function exists to avoid.
    if (WasGt911RescaleDisabled()) return result;

    // resolution_read_ok, not read_ok: the combined flag also covers an unrelated
    // config-block read this function doesn't use, which would wrongly skip compensation
    // on a transient failure of that other read.
    Gt911Diag diag = ReadGt911Diag();
    if (!diag.resolution_read_ok || diag.reported_resolution_x == 0 || diag.reported_resolution_y == 0 ||
        (diag.reported_resolution_x == kLcdWidth && diag.reported_resolution_y == kLcdHeight)) {
        return result; // identity — the common case
    }

    result.scale_x = static_cast<float>(diag.reported_resolution_x) / static_cast<float>(kLcdWidth);
    result.scale_y = static_cast<float>(diag.reported_resolution_y) / static_cast<float>(kLcdHeight);
    log_w("[gt911_auto_scale] reported=%ux%u panel=%dx%d -> scale_x=%.4f scale_y=%.4f",
          diag.reported_resolution_x, diag.reported_resolution_y, kLcdWidth, kLcdHeight, result.scale_x,
          result.scale_y);
    return result;
}

void ApplyCalibrationOrAutoScale(const config::AppConfig& cfg) {
    // touch_calibrated_rescale_disabled records WasGt911RescaleDisabled()'s value at fit
    // time; a mismatch against the current value means the unit's coordinate space
    // changed since (e.g. a firmware update), so the stale fit is distrusted in favor of
    // the auto-scale/identity check below. A config predating this field defaults to
    // false, i.e. "fitted against the rescaled space" — true for every unit before this
    // field existed.
    if (cfg.touch_calibrated && cfg.touch_calibrated_rescale_disabled == WasGt911RescaleDisabled()) {
        ApplyTouchCalibration(cfg.touch_scale_x, cfg.touch_offset_x, cfg.touch_scale_y, cfg.touch_offset_y);
    } else {
        Gt911AutoScale auto_scale = DetectGt911AutoScale();
        ApplyTouchCalibration(auto_scale.scale_x, 0.0f, auto_scale.scale_y, 0.0f);
    }
}

} // namespace board
