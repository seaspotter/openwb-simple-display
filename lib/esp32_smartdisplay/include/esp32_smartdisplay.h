#ifndef ESP32_SMARTDISPLAY_H
#define ESP32_SMARTDISPLAY_H

#include <Arduino.h>
#include <lvgl.h>
#include <display/lv_display_private.h>
#include <misc/lv_timer_private.h>
#include <indev/lv_indev_private.h>

// Use last PWM_CHANNEL for backlight
#define PWM_CHANNEL_BCKL (SOC_LEDC_CHANNEL_NUM - 1)
// Raising this to 20kHz (hoping to reduce PWM noise coupling into the capacitive touch
// sensor) bricked a real unit's display entirely — backlight stayed black and the chip
// watchdog-reset intermittently, with networking/MQTT/web server unaffected. Most
// likely this unit's backlight driver circuitry can't keep up efficiency at higher
// switching frequencies: live-tested on that same unit across a range, backlight
// brightness degrades gradually rather than cutting off sharply — 400Hz-2kHz full
// brightness, 3kHz visibly dimmer, 5kHz clearly dim, 20kHz fully black. Settled on 2kHz
// (upstream default was 400Hz) for a comfortable margin below where degradation starts,
// while still meaningfully higher than the original in case there's a real touch-noise
// benefit that scales with frequency.
#define PWM_FREQ_BCKL 2000
#define PWM_BITS_BCKL 8
#define PWM_MAX_BCKL ((1 << PWM_BITS_BCKL) - 1)

// Exported functions
#ifdef __cplusplus
extern "C"
{
#endif
    // Structure to store the data from the three point calibration data
    typedef struct
    {
        bool valid;
        float alphaX;
        float betaX;
        float deltaX;
        float alphaY;
        float betaY;
        float deltaY;
    } touch_calibration_data_t;

    // Initialize the display and touch
    void smartdisplay_init();
#ifdef BOARD_HAS_TOUCH
    // Touch calibration
    extern touch_calibration_data_t touch_calibration_data;
    touch_calibration_data_t smartdisplay_compute_touch_calibration(const lv_point_t screen[3], const lv_point_t touch[3]);
#endif    
    // Set the brightness of the backlight display
    void smartdisplay_lcd_set_backlight(float duty); // [0, 1]
    // Set the adaptive brightness callback
    typedef float (*smartdisplay_lcd_adaptive_brightness_cb_t)();
    void smartdisplay_lcd_set_brightness_cb(smartdisplay_lcd_adaptive_brightness_cb_t cb, uint32_t interval);
#ifdef BOARD_HAS_CDS
    // Read CdS sensor and return a value for the screen brightness (to be used in smartdisplay_lcd_set_brightness_cb)
    float smartdisplay_lcd_adaptive_brightness_cds();
#endif    
#ifdef BOARD_HAS_RGB_LED
    void smartdisplay_led_set_rgb(bool r, bool g, bool b);
#endif
#ifdef __cplusplus
}
#endif

#endif