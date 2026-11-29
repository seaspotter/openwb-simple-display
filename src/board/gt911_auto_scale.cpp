#include "gt911_auto_scale.h"

#include "touch_driver.h"

namespace board {

Gt911AutoScale DetectGt911AutoScale() {
    // Always identity now: touch_driver.cpp's EnsureTouchEventHooked() clears
    // esp_lcd_touch_config_t::process_coordinates directly on the touch handle, so the
    // vendored library never applies the lossy rescale this used to compensate for in
    // the first place — multiplying back by the same ratio corrected the average
    // position, but could never recover the precision an integer-divide rescale had
    // already thrown away. See gt911_auto_scale.h for the full history.
    return Gt911AutoScale{};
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
