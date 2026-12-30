// JD9365 (800x1280 MIPI-DSI) panel bring-up and LVGL display registration, for the
// Guition JC8012P4A1C-I-W-Y. Same public API as src/board/display_driver.h (the
// ESP32-S3/ST7701S board) so src/ui/lvgl_port.cpp needs no board-specific code.
#pragma once

#include <lvgl.h>

namespace board {

// Initializes the JD9365 panel (MIPI-DSI) and GSL3680 touch, allocates frame buffers, and
// registers an LVGL display driver backed by them. Must be called after lv_init(). Returns
// the created display, or nullptr on failure.
lv_display_t* InitDisplay();

// Backlight brightness, 0-100. Safe to call at any time after InitDisplay().
void SetBacklight(uint8_t percent);

// The ST7701S board's LEDC-based PWM frequency knob has no equivalent here — this panel's
// backlight is driven by chipguy_JC8012P4A1C_board's MP3202 boost-converter dimming, not a
// bare LEDC PWM pin. Kept as a no-op (returns 0) so shared callers (api_routes.cpp) don't
// need board-specific branches; see board_pins.h for the actual hardware.
uint32_t SetBacklightFrequency(uint32_t hz);
uint32_t DefaultBacklightFrequencyHz();

} // namespace board
