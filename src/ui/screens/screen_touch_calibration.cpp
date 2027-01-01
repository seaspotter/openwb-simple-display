#include "screen_touch_calibration.h"

#include <lvgl.h>

#include "board/gt911_auto_scale.h"
#include "board/touch_driver.h"
#include "config/config_store.h"
#include "screen_ota_progress.h"
#include "screen_status.h"
#include "ui/theme/theme_colors.h"
#include "ui/theme/theme_quartz.h"

namespace screens {
namespace {

constexpr uint32_t kPollIntervalMs = 50;
constexpr uint32_t kStepTimeoutMs = 25000; // abort if nobody taps — don't strand the UI
constexpr uint32_t kDoneDisplayMs = 1500;
constexpr int32_t kDotSizePx = 28;

enum class Step : uint8_t { kWaitA, kWaitB, kDone };

lv_obj_t* g_instructions = nullptr;
lv_obj_t* g_dot = nullptr;
lv_timer_t* g_timer = nullptr;

int32_t g_target_ax = 0;
int32_t g_target_ay = 0;
int32_t g_target_bx = 0;
int32_t g_target_by = 0;
int32_t g_raw_ax = 0;
int32_t g_raw_ay = 0;
Step g_step = Step::kWaitA;
uint32_t g_step_started_ms = 0;
uint16_t g_original_rotation = 0;

void MoveDotTo(int32_t x, int32_t y) {
    lv_obj_set_pos(g_dot, x - kDotSizePx / 2, y - kDotSizePx / 2);
}

// Re-applies whatever's currently saved (including a result just written by this wizard)
// and restores the rotation that was active before calibration started — the wizard
// itself always runs at rotation 0 (see ShowTouchCalibrationScreen) regardless of what's
// configured, so raw taps line up 1:1 with the on-screen target pixels. Goes through the
// same saved-calibration-or-auto-scale branch as boot (see
// board::ApplyCalibrationOrAutoScale) rather than unconditionally re-applying
// touch_scale_*/touch_offset_*, since those are meaningless identity defaults on a
// device that's never completed the wizard — an aborted (timed-out or invalid-tap) run
// here must restore whichever of the two was actually active before it started.
void ReturnToStatus() {
    if (g_timer != nullptr) {
        lv_timer_del(g_timer);
        g_timer = nullptr;
    }
    board::EndTouchCalibration();
    board::SetTouchRotation(g_original_rotation);
    const config::AppConfig& cfg = config::Store().Get();
    board::ApplyCalibrationOrAutoScale(cfg);

    // ShowStatusScreen already deletes whatever screen was active (see screen_status.cpp)
    // — deleting the calibration screen again here would be a double-free.
    ShowStatusScreen(cfg.chargepoint_count);
}

void FinishWithRawPointB(int32_t raw_bx, int32_t raw_by) {
    int32_t raw_dx = raw_bx - g_raw_ax;
    int32_t raw_dy = raw_by - g_raw_ay;
    // Only guards against the two taps landing on (almost) the same raw point, which
    // would make the scale below blow up or divide by zero — not against a negative
    // delta. A touch controller mirrored on one axis relative to the panel is a real,
    // if less common, assembly fault, and the scale/offset formula below already handles
    // it correctly (dividing by a negative raw_d yields a negative scale, which is
    // exactly the correct inverted transform) — rejecting negative deltas outright would
    // make this wizard unable to ever calibrate exactly the kind of misaligned unit it
    // exists for.
    bool valid = (raw_dx > 10 || raw_dx < -10) && (raw_dy > 10 || raw_dy < -10);
    if (valid) {
        float scale_x = static_cast<float>(g_target_bx - g_target_ax) / static_cast<float>(raw_dx);
        float offset_x = static_cast<float>(g_target_ax) - static_cast<float>(g_raw_ax) * scale_x;
        float scale_y = static_cast<float>(g_target_by - g_target_ay) / static_cast<float>(raw_dy);
        float offset_y = static_cast<float>(g_target_ay) - static_cast<float>(g_raw_ay) * scale_y;

        config::Store().Update([=](config::AppConfig& c) {
            c.touch_scale_x = scale_x;
            c.touch_offset_x = offset_x;
            c.touch_scale_y = scale_y;
            c.touch_offset_y = offset_y;
            c.touch_calibrated = true;
            // Records which coordinate space this fit was just measured against — see
            // ApplyCalibrationOrAutoScale()'s comment for why a later boot needs this to
            // tell a still-valid fit apart from one made stale by a subsequent change.
            c.touch_calibrated_rescale_disabled = board::WasGt911RescaleDisabled();
        });
    }

    g_step = Step::kDone;
    g_step_started_ms = lv_tick_get();
    lv_obj_add_flag(g_dot, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(g_instructions, valid ? "Fertig - Kalibrierung gespeichert."
                                             : "Messung ungültig, nicht gespeichert.");
}

void PollTick(lv_timer_t* /*timer*/) {
    if (g_step == Step::kDone) {
        if (lv_tick_get() - g_step_started_ms >= kDoneDisplayMs) ReturnToStatus();
        return;
    }

    int32_t raw_x = 0;
    int32_t raw_y = 0;
    if (board::PollRawTouchPress(&raw_x, &raw_y)) {
        if (g_step == Step::kWaitA) {
            g_raw_ax = raw_x;
            g_raw_ay = raw_y;
            g_step = Step::kWaitB;
            g_step_started_ms = lv_tick_get();
            lv_label_set_text(g_instructions, "Touch-Kalibrierung\nSchritt 2 von 2: Auf den Punkt unten rechts tippen");
            MoveDotTo(g_target_bx, g_target_by);
        } else {
            FinishWithRawPointB(raw_x, raw_y);
        }
        return;
    }

    if (lv_tick_get() - g_step_started_ms >= kStepTimeoutMs) {
        g_step = Step::kDone;
        g_step_started_ms = lv_tick_get();
        lv_obj_add_flag(g_dot, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(g_instructions, "Abgebrochen - keine Berührung erkannt.");
    }
}

} // namespace

bool ShowTouchCalibrationScreen() {
    // Guards against a second trigger (e.g. a repeated web request) landing while the
    // wizard is already up — without this, it'd build and load a second calibration
    // screen without freeing the first, and leak the first's lv_timer too.
    if (g_timer != nullptr) return false;
    // A firmware install taking over the screen is a much rarer, more important event
    // than a touch-calibration request arriving at the same moment — deleting its screen
    // here would leave ITS OWN still-running poll timer pointed at freed widgets, the
    // same use-after-free class this function already guards against in the other
    // direction (see StopRefreshTimer() below).
    if (IsOtaProgressActive()) return false;

    // The status screen's own refresh timer keeps running in the background regardless
    // of which screen is currently active, and references its chargepoint card widgets
    // directly — deleting the status screen below without stopping it first is a
    // use-after-free that crashes the device on the timer's very next tick. ShowStatusScreen
    // normally handles this itself when it replaces an existing status screen; this is the
    // only other place anything deletes one.
    StopRefreshTimer();

    g_original_rotation = config::Store().Get().rotation;
    // Identity orientation for the duration of the wizard — our raw touch samples are in
    // the panel's native (pre-rotation) coordinate space (see touch_driver.cpp), so the
    // on-screen target pixels need to be in that same, un-rotated space to line up.
    board::SetTouchRotation(0);
    board::BeginTouchCalibration();

    // Whatever was showing (status, or settings if launched from its on-device button)
    // is never returned to as-is — the wizard always ends by rebuilding a fresh status
    // screen (ReturnToStatus) — so it's freed now rather than left dangling.
    lv_obj_t* previous_screen = lv_screen_active();

    lv_obj_t* screen = lv_obj_create(nullptr);
    lv_obj_add_style(screen, theme::ScreenStyle(), LV_PART_MAIN);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    int32_t w = lv_display_get_horizontal_resolution(lv_display_get_default());
    int32_t h = lv_display_get_vertical_resolution(lv_display_get_default());
    // Inset from the true corners: the extreme edge of a touch digitizer is often less
    // accurate (or a dead zone), and an inset target can't get clipped by its own dot.
    int32_t inset_x = w / 8;
    int32_t inset_y = h / 8;
    g_target_ax = inset_x;
    g_target_ay = inset_y;
    g_target_bx = w - 1 - inset_x;
    g_target_by = h - 1 - inset_y;

    g_instructions = lv_label_create(screen);
    lv_label_set_long_mode(g_instructions, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(g_instructions, lv_pct(80));
    lv_obj_set_style_text_align(g_instructions, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(g_instructions, LV_ALIGN_CENTER, 0, 0);
    lv_label_set_text(g_instructions, "Touch-Kalibrierung\nSchritt 1 von 2: Auf den Punkt oben links tippen");

    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    g_dot = lv_obj_create(screen);
    lv_obj_remove_flag(g_dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(g_dot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(g_dot, kDotSizePx, kDotSizePx);
    lv_obj_set_style_radius(g_dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_dot, colors.accent, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_dot, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(g_dot, 0, LV_PART_MAIN);
    MoveDotTo(g_target_ax, g_target_ay);

    g_step = Step::kWaitA;
    g_step_started_ms = lv_tick_get();
    g_timer = lv_timer_create(PollTick, kPollIntervalMs, nullptr);

    lv_screen_load(screen);
    if (previous_screen != nullptr && previous_screen != screen) lv_obj_del(previous_screen);
    return true;
}

bool IsTouchCalibrationActive() { return g_timer != nullptr; }

} // namespace screens
