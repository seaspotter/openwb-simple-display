#include "touch_driver.h"

#include <Arduino.h>
#include <esp_lcd_touch.h>
#include <lvgl.h>

#include "board_pins.h"
#include "gt911_diag.h"
#include "state/app_state.h"

namespace board {
namespace {

bool g_touch_event_hooked = false;
bool g_gt911_rescale_disabled = false;
lv_indev_read_cb_t g_original_read_cb = nullptr;

float g_scale_x = 1.0f;
float g_offset_x = 0.0f;
float g_scale_y = 1.0f;
float g_offset_y = 0.0f;

// While true, CalibratedReadCb leaves LVGL's own coordinate untouched (raw) instead of
// applying g_scale_*/g_offset_* — see touch_driver.h's comment on BeginTouchCalibration.
bool g_calibration_active = false;
bool g_raw_was_pressed = false;
bool g_raw_press_pending = false;
int32_t g_raw_x = 0;
int32_t g_raw_y = 0;

// On some units' GT911 panels, a physically continuous press occasionally reads back as
// momentarily released for a single scan (signal noise, not a real lift) — LVGL sees that
// as a full press-release-press and aborts whatever gesture/click was in progress,
// matching the reported "needs several taps before one goes through". Reads are at a
// 10ms period (see EnsureTouchEventHooked), so a few consecutive released reads are
// required before a release is trusted and passed on; the ~30ms this delays recognizing
// a real release by is imperceptible.
constexpr uint8_t kReleaseDebounceReads = 3;
uint8_t g_released_streak = 0;
bool g_have_debounced_point = false;
lv_point_t g_debounced_point{};

void OnIndevEvent(lv_event_t* /*e*/) {
    state::State().NoteTouch(millis());
}

// Wraps whatever read_cb esp32_smartdisplay registered for the GT911: records the
// controller's raw point unconditionally (for PollRawTouchPress), then either leaves the
// point untouched (calibration mode) or applies the saved linear transform (normal
// operation), clamped to the panel's resolution so an over/under-shooting calibration
// can't hand LVGL an out-of-bounds coordinate.
void CalibratedReadCb(lv_indev_t* indev, lv_indev_data_t* data) {
    if (g_original_read_cb != nullptr) g_original_read_cb(indev, data);

    // Debounce first, before anything else below sees the result — see
    // kReleaseDebounceReads's comment.
    if (data->state == LV_INDEV_STATE_PRESSED) {
        if (g_released_streak > 0) {
            // A new press already arrived while we were still debouncing what might
            // have been a false release — that proves the release was real (this is a
            // genuinely separate touch, not noise during one continuous hold), so
            // report that release now instead of silently stitching the two together
            // into what LVGL would see as one unbroken press (which swallows every
            // tap after the first in a quick multi-tap gesture). The controller's own
            // state is already PRESSED again, so the very next read reports the new
            // touch correctly on its own.
            data->state = LV_INDEV_STATE_RELEASED;
            data->point = g_debounced_point;
            g_released_streak = 0;
            g_have_debounced_point = false;
        } else {
            g_have_debounced_point = true;
            g_debounced_point = data->point;
        }
    } else if (g_have_debounced_point) {
        ++g_released_streak;
        if (g_released_streak < kReleaseDebounceReads) {
            data->state = LV_INDEV_STATE_PRESSED;
            data->point = g_debounced_point;
        } else {
            g_have_debounced_point = false;
        }
    }

    bool pressed = data->state == LV_INDEV_STATE_PRESSED;
    if (pressed) {
        g_raw_x = data->point.x;
        g_raw_y = data->point.y;
        if (!g_raw_was_pressed) g_raw_press_pending = true; // edge-triggered
    }
    g_raw_was_pressed = pressed;

    if (g_calibration_active || !pressed) return;

    int32_t x = static_cast<int32_t>(data->point.x * g_scale_x + g_offset_x);
    int32_t y = static_cast<int32_t>(data->point.y * g_scale_y + g_offset_y);
    // data->point here is still in the panel's native, pre-rotation coordinate space —
    // LVGL only applies the rotation swap afterward, once this callback returns — so this
    // clamps against the panel's fixed native resolution, not
    // lv_display_get_horizontal/vertical_resolution(), which for a 90/270 rotation would
    // already be swapped and clamp against the wrong axis.
    int32_t max_x = board::kLcdWidth - 1;
    int32_t max_y = board::kLcdHeight - 1;
    if (x < 0) x = 0;
    if (x > max_x) x = max_x;
    if (y < 0) y = 0;
    if (y > max_y) y = max_y;
    data->point.x = x;
    data->point.y = y;
}

void EnsureTouchEventHooked() {
    if (g_touch_event_hooked) return;
    for (lv_indev_t* indev = lv_indev_get_next(nullptr); indev != nullptr;
         indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_indev_add_event_cb(indev, OnIndevEvent, LV_EVENT_PRESSED, nullptr);
            lv_indev_add_event_cb(indev, OnIndevEvent, LV_EVENT_PRESSING, nullptr);
            // Default (LV_DEF_REFR_PERIOD, 33ms) samples touch noticeably slower than
            // our own 5ms render tick — tightening just this timer (not the shared
            // display-refresh one) makes a swipe start following the finger sooner.
            lv_timer_set_period(lv_indev_get_read_timer(indev), 10);

            // LV_INDEV_DEF_SCROLL_LIMIT (lv_conf.h) is only 3px — on a panel whose touch
            // readings are noisier than that while a finger is held still (reported,
            // concretely: small buttons needing several attempts to register while a
            // large swipe works fine every time), that's enough jitter alone to make
            // LVGL decide a tap is actually a drag/scroll and cancel click detection
            // partway through. A real swipe moves hundreds of pixels, so widening this
            // only costs the ability to start a drag from a near-motionless press —
            // nothing this UI relies on.
            lv_indev_set_scroll_limit(indev, 20);

            // Layers calibration on top of whatever esp32_smartdisplay registered,
            // without that library needing to know about it.
            g_original_read_cb = lv_indev_get_read_cb(indev);
            lv_indev_set_read_cb(indev, CalibratedReadCb);

            // On some units, the GT911 reports a bogus "native resolution" (a separate,
            // read-only area from its actual sensing config — see gt911_auto_scale.h)
            // that makes esp_touch_gt911.c install its own process_coordinates rescale:
            // raw_x * panel_width / reported_width, via integer division. That throws
            // away precision (raw_x can only land on one of panel_width/reported_width's
            // worth of distinct buckets afterward) before gt911_auto_scale.cpp's
            // compensating multiply ever sees it — the multiply corrects the average
            // position back, but can't recover what the integer divide already rounded
            // away. Clearing it here, in our own code rather than patching the vendored
            // file, means raw coordinates reach LVGL unmodified instead.
            //
            // Only safe to do when the chip's *actual* sensing output (X/Y_Output_Max —
            // writable config, not the bogus read-only resolution field above) already
            // matches the panel, confirmed per-unit via ReadGt911Diag() rather than
            // assumed: a unit whose real sensing area genuinely differs from the panel
            // still needs process_coordinates' correction (even if, on this chip
            // revision, it has to derive its ratio from the same bogus register — that's
            // this vendored library's problem to fix, not a regression this introduces).
            // Falls back to leaving the vendored correction in place — today's unchanged
            // behavior — if the diag read fails for any reason, rather than guessing.
            // config_read_ok, not read_ok: this only needs X/Y_Output_Max, from the
            // config-block read — read_ok would also require the separate resolution
            // read (irrelevant here) to have succeeded, needlessly leaving the vendored
            // correction active on nothing more than a transient failure of a read this
            // check doesn't even use.
            Gt911Diag diag = ReadGt911Diag();
            bool native_output_matches_panel =
                diag.config_read_ok && diag.x_output_max == kLcdWidth && diag.y_output_max == kLcdHeight;
            if (native_output_matches_panel) {
                esp_lcd_touch_handle_t touch_handle =
                    static_cast<esp_lcd_touch_handle_t>(lv_indev_get_user_data(indev));
                // Only report a rescale as having been "disabled" if one was actually
                // active to begin with — on a unit whose bogus resolution field never
                // mismatched the panel in the first place, esp_touch_gt911.c never
                // installed process_coordinates, so there's nothing here to remove and
                // nothing about this unit's coordinate space has ever changed. Setting
                // the flag anyway would make ApplyCalibrationOrAutoScale() wrongly
                // distrust that unit's perfectly valid saved calibration.
                if (touch_handle != nullptr && touch_handle->config.process_coordinates != nullptr) {
                    touch_handle->config.process_coordinates = nullptr;
                    g_gt911_rescale_disabled = true;
                }
            }
        }
    }
    g_touch_event_hooked = true;
}

} // namespace

void SetTouchRotation(uint16_t rotation_degrees) {
    lv_display_t* disp = lv_display_get_default();
    if (disp == nullptr) return;

    lv_display_rotation_t rotation = LV_DISPLAY_ROTATION_0;
    switch (rotation_degrees) {
        case 90: rotation = LV_DISPLAY_ROTATION_90; break;
        case 180: rotation = LV_DISPLAY_ROTATION_180; break;
        case 270: rotation = LV_DISPLAY_ROTATION_270; break;
        default: rotation = LV_DISPLAY_ROTATION_0; break;
    }
    lv_display_set_rotation(disp, rotation);
    EnsureTouchEventHooked();
}

void ApplyTouchCalibration(float scale_x, float offset_x, float scale_y, float offset_y) {
    g_scale_x = scale_x;
    g_offset_x = offset_x;
    g_scale_y = scale_y;
    g_offset_y = offset_y;
}

void BeginTouchCalibration() {
    g_calibration_active = true;
    // Assumed already pressed, not released: whatever triggered calibration (an
    // on-device button tap) may still physically be down for another read or two, and
    // without this, that same continuous touch would read as a fresh press-edge the
    // instant g_calibration_active flips, registering the button's own location as the
    // first calibration target before the person has even seen the calibration screen.
    // Requiring an actual release first means only a deliberate, later tap counts.
    g_raw_was_pressed = true;
    g_raw_press_pending = false;
}

void EndTouchCalibration() { g_calibration_active = false; }

bool PollRawTouchPress(int32_t* out_x, int32_t* out_y) {
    if (!g_raw_press_pending) return false;
    g_raw_press_pending = false;
    *out_x = g_raw_x;
    *out_y = g_raw_y;
    return true;
}

bool WasGt911RescaleDisabled() { return g_gt911_rescale_disabled; }

} // namespace board
