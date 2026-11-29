#include "gt911_auto_scale.h"

#include <cstdint>

#include <Arduino.h>

#include "board_pins.h"
#include "gt911_diag.h"
#include "touch_driver.h"

namespace board {

Gt911AutoScale DetectGt911AutoScale() {
    Gt911AutoScale result;

    // touch_driver.cpp's EnsureTouchEventHooked() already cleared
    // esp_lcd_touch_config_t::process_coordinates for this unit (confirmed, via
    // ReadGt911Diag(), that its actual sensing output matches the panel) — nothing left
    // to compensate for, and compensating anyway would reintroduce the exact precision
    // bug this was built to fix. See gt911_auto_scale.h for the full history.
    if (WasGt911RescaleDisabled()) return result;

    // Falls through here only on a unit where that check didn't hold (diag read failed,
    // or the chip's real sensing output genuinely doesn't match the panel) — the
    // vendored process_coordinates rescale is still active for it, so compute the same
    // compensating ratio as before, from the same (possibly-bogus, but that's the
    // vendored library's own basis, not something to second-guess here) resolution
    // field it itself keys off of.
    Gt911Diag diag = ReadGt911Diag();
    if (!diag.read_ok || diag.reported_resolution_x == 0 || diag.reported_resolution_y == 0 ||
        (diag.reported_resolution_x == kLcdWidth && diag.reported_resolution_y == kLcdHeight)) {
        return result; // nothing to correct — identity, the common case for every other unit
    }

    result.scale_x = static_cast<float>(diag.reported_resolution_x) / static_cast<float>(kLcdWidth);
    result.scale_y = static_cast<float>(diag.reported_resolution_y) / static_cast<float>(kLcdHeight);
    log_w("[gt911_auto_scale] reported=%ux%u panel=%dx%d -> scale_x=%.4f scale_y=%.4f",
          diag.reported_resolution_x, diag.reported_resolution_y, kLcdWidth, kLcdHeight, result.scale_x,
          result.scale_y);
    return result;
}

void ApplyCalibrationOrAutoScale(const config::AppConfig& cfg) {
    if (cfg.touch_calibrated) {
        ApplyTouchCalibration(cfg.touch_scale_x, cfg.touch_offset_x, cfg.touch_scale_y, cfg.touch_offset_y);
    } else {
        Gt911AutoScale auto_scale = DetectGt911AutoScale();
        ApplyTouchCalibration(auto_scale.scale_x, 0.0f, auto_scale.scale_y, 0.0f);
    }
}

} // namespace board
