#include "screen_ota_progress.h"

#include <cstdio>

#include <lvgl.h>

#include "config/config_store.h"
#include "ota/ota_manager.h"
#include "screen_status.h"
#include "screen_touch_calibration.h"
#include "ui/theme/theme_colors.h"
#include "ui/theme/theme_quartz.h"

namespace screens {
namespace {

constexpr uint32_t kPollIntervalMs = 300;

lv_obj_t* g_title = nullptr;
lv_obj_t* g_bar = nullptr;
lv_obj_t* g_percent_label = nullptr;
lv_obj_t* g_back_btn = nullptr;
lv_timer_t* g_timer = nullptr;
// Set once the failure UI has been rendered, so PollTick can skip re-doing the identical
// work every tick instead of stopping g_timer outright — IsOtaProgressActive() needs to
// keep reporting true for as long as this screen is still genuinely showing (until the
// person taps "Zurück"), which stopping the timer itself would have broken.
bool g_failure_shown = false;

void ReturnToStatus() {
    if (g_timer != nullptr) {
        lv_timer_del(g_timer);
        g_timer = nullptr;
    }
    // ShowStatusScreen deletes whatever screen is active (this one) itself — see
    // screen_status.cpp.
    ShowStatusScreen(config::Store().Get().chargepoint_count);
}

void OnBackTapped(lv_event_t* /*e*/) { ReturnToStatus(); }

void PollTick(lv_timer_t* /*timer*/) {
    if (g_failure_shown) return; // already rendered; nothing left to do until "Zurück"

    int percent = ota::InstallProgressPercent();
    const char* failure = ota::InstallFailureReason();

    if (percent < 0 && failure[0] != '\0') {
        lv_label_set_text(g_title, "Update fehlgeschlagen");
        lv_obj_add_flag(g_bar, LV_OBJ_FLAG_HIDDEN);
        char msg[96];
        snprintf(msg, sizeof(msg), "%s", failure);
        lv_label_set_text(g_percent_label, msg);
        lv_obj_remove_flag(g_back_btn, LV_OBJ_FLAG_HIDDEN);
        // Stays here until the person taps "Zurück" (handled by OnBackTapped) — this is
        // the one piece of real, actionable information in the whole flow, not
        // something to auto-dismiss.
        g_failure_shown = true;
        return;
    }

    if (percent < 0) {
        // Nothing running (device likely just finished and is restarting, or the
        // install never actually started) — nothing left for this screen to show.
        ReturnToStatus();
        return;
    }

    lv_bar_set_value(g_bar, percent, LV_ANIM_OFF);
    char pct_text[16]; // percent is documented 0-100 by InstallProgressPercent(), but
                       // sized for any int value to avoid a truncation warning
    snprintf(pct_text, sizeof(pct_text), "%d %%", percent);
    lv_label_set_text(g_percent_label, pct_text);
    // Reaching 100% doesn't need any special handling here: ota_manager.cpp reboots the
    // device itself within ~500ms of that point, which ends this screen's life along
    // with everything else.
}

} // namespace

void ShowOtaProgressScreenIfInstalling() {
    if (g_timer != nullptr) return; // already showing
    if (ota::InstallProgressPercent() < 0) return; // nothing running
    // The install itself already started regardless (it runs on the net task, not this
    // one) — this just delays showing the progress screen until calibration finishes;
    // this function runs every tick, so it catches up immediately after. Deleting the
    // calibration screen here instead would leave its own still-running poll timer
    // pointed at freed widgets.
    if (IsTouchCalibrationActive()) return;

    // The status screen's own refresh timer keeps running in the background regardless
    // of which screen is active, referencing its chargepoint card widgets directly —
    // deleting it below without stopping this first is a use-after-free (see
    // screen_touch_calibration.cpp, which hit exactly this crash on real hardware).
    StopRefreshTimer();

    lv_obj_t* previous_screen = lv_screen_active();

    lv_obj_t* screen = lv_obj_create(nullptr);
    lv_obj_add_style(screen, theme::ScreenStyle(), LV_PART_MAIN);
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(screen, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(screen, 16, LV_PART_MAIN);
    lv_obj_set_style_pad_row(screen, 14, LV_PART_MAIN);

    g_title = lv_label_create(screen);
    lv_label_set_text(g_title, "Update wird installiert");

    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    g_bar = lv_bar_create(screen);
    lv_obj_set_size(g_bar, lv_pct(80), 20);
    lv_bar_set_range(g_bar, 0, 100);
    lv_bar_set_value(g_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(g_bar, colors.accent, LV_PART_INDICATOR);
    lv_obj_remove_flag(g_bar, LV_OBJ_FLAG_HIDDEN);

    g_percent_label = lv_label_create(screen);
    lv_label_set_text(g_percent_label, "0 %");
    lv_label_set_long_mode(g_percent_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(g_percent_label, lv_pct(90));
    lv_obj_set_style_text_align(g_percent_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    g_back_btn = lv_button_create(screen);
    lv_obj_add_style(g_back_btn, theme::FlatButtonStyle(), LV_PART_MAIN);
    lv_label_set_text(lv_label_create(g_back_btn), "Zurück");
    lv_obj_add_event_cb(g_back_btn, OnBackTapped, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(g_back_btn, LV_OBJ_FLAG_HIDDEN); // only shown on failure

    g_failure_shown = false;
    g_timer = lv_timer_create(PollTick, kPollIntervalMs, nullptr);

    lv_screen_load(screen);
    if (previous_screen != nullptr && previous_screen != screen) lv_obj_del(previous_screen);
}

bool IsOtaProgressActive() { return g_timer != nullptr; }

} // namespace screens
