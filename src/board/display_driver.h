// ST7701S 480x480 panel bring-up and LVGL display registration.
#pragma once

#include <lvgl.h>

namespace board {

// Initializes the ST7701S panel (3-wire SPI init sequence + RGB/DPI data interface),
// allocates its frame buffer(s), and registers an LVGL display driver backed by them.
// Must be called after lv_init(). Returns the created display, or nullptr on failure.
lv_display_t* InitDisplay();

// Backlight brightness, 0-100. Safe to call at any time after InitDisplay().
void SetBacklight(uint8_t percent);

// Changes the backlight PWM's switching frequency live, without a reboot — support-only,
// see AppConfig::backlight_pwm_hz's comment for why this exists and README.md's
// troubleshooting section for how it's reached. Returns the frequency actually applied
// (may differ slightly from the request — LEDC's timer divider isn't continuous), or 0
// if hz couldn't be configured at all (e.g. it and the current bit depth together don't
// fit any valid divider). Safe to call at any time after InitDisplay().
uint32_t SetBacklightFrequency(uint32_t hz);

// The compiled-in PWM_FREQ_BCKL — what InitDisplay() already applied at boot, and what
// HandleBacklightFreq() (api_routes.cpp) reverts to when a request clears a saved
// override (hz: 0) rather than setting a new one.
uint32_t DefaultBacklightFrequencyHz();

} // namespace board
