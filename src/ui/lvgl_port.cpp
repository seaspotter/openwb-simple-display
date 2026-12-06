#include "lvgl_port.h"

#include <ctime>

#include <Arduino.h>
#include <lvgl.h>

#include "app_config_build.h"
#include "board/display_driver.h"
#include "board/gt911_auto_scale.h"
#include "board/touch_driver.h"
#include "config/config_store.h"
#include "net/wifi_manager.h"
#include "state/app_state.h"
#include "theme/theme_quartz.h"
#include "screens/screen_boot.h"
#include "screens/screen_ota_progress.h"
#include "screens/screen_provisioning.h"
#include "screens/screen_setup_needed.h"
#include "screens/screen_status.h"
#include "screens/screen_touch_calibration.h"
#include "util/logging.h"
#include "util/sun_times.h"
#include "widgets/christmas_decor.h"

namespace ui {
namespace {

constexpr char kTag[] = "lvgl_port";
constexpr uint32_t kTickIntervalMs = 5;
constexpr uint32_t kTimeoutCheckIntervalMs = 200;
constexpr uint32_t kScheduleCheckIntervalMs = 30000;
// How long the backlight stays on after a touch while inside a sleep-schedule window,
// independent of screen_timeout_s (which may be 0, "never", for daytime use — using it
// here too would mean a sleep schedule configured alongside an inactivity timeout of
// "never" could never actually re-darken after a touch, defeating the schedule).
constexpr uint32_t kScheduledSleepWakeGraceMs = 15000;
// Hardcoded on purpose, per the project's own choice — accurate enough for a day/light
// decision anywhere in Germany, without asking the person for their exact location.
constexpr double kMiddleGermanyLat = 51.1657;
constexpr double kMiddleGermanyLon = 10.4515;
TaskHandle_t g_task_handle = nullptr;
lv_display_t* g_display = nullptr;

enum class ScreenMode { kBoot, kProvisioning, kNeedsSetup, kStatus };

// Moves off the initial boot screen once the net task has news: either the captive
// portal is up (no saved WiFi) or normal operation has started (network_ready). Network
// readiness always wins — it means WiFi is up and the portal, if it ever showed, is done.
//
// Network-ready alone isn't enough to show real status, though: a freshly provisioned
// device has WiFi but no MQTT broker yet (the captive portal only ever collects WiFi
// credentials — see wifi_manager.cpp), so it'd otherwise land on an empty, unexplained
// status screen. kNeedsSetup points at the web UI instead; it clears only on the next
// reboot after the web UI's "Speichern & Neustart" sets a broker host, same as every
// other config change in this project.
void ApplyScreenTransition(ScreenMode* mode) {
    if (*mode == ScreenMode::kStatus || *mode == ScreenMode::kNeedsSetup) return;

    if (state::State().IsNetworkReady()) {
        const config::AppConfig& cfg = config::Store().Get();
        if (cfg.mqtt_host[0] == '\0') {
            *mode = ScreenMode::kNeedsSetup;
            char ip[16];
            state::State().GetIpAddress(ip, sizeof(ip));
            screens::ShowSetupNeededScreen(cfg.device_name, ip);
        } else {
            *mode = ScreenMode::kStatus;
            screens::ShowStatusScreen(cfg.chargepoint_count);
        }
        return;
    }

    if (*mode == ScreenMode::kBoot && state::State().IsProvisioningActive()) {
        *mode = ScreenMode::kProvisioning;
        String ap_ssid = String(config::Store().Get().device_name) + AP_SSID_SUFFIX;
        char ap_password[9];
        net::GetApPassword(ap_password, sizeof(ap_password));
        screens::ShowProvisioningScreen(ap_ssid.c_str(), ap_password);
    }
}

// True if `sleep_schedule_enabled` and the current local time falls inside
// [sleep_start, wake_start) — reuses the dark-mode schedule's own time-range test
// (util::IsDarkByTimeRange), since "is it within a wrapping evening-to-morning window" is
// exactly the same calculation either way, just against different config fields.
bool IsWithinSleepSchedule(const config::AppConfig& cfg) {
    if (!cfg.sleep_schedule_enabled) return false;

    // Equal start/end would otherwise mean "always dark" (see IsDarkByTimeRange) — fine
    // for the dark-mode schedule (just a theme), but for this one "dark" means the
    // backlight is off, and equal fields are exactly what app.js's parseTimeInput silently
    // saves if both time inputs get cleared. Treat that as an unset/degenerate schedule
    // instead of "always asleep", so a stray empty-field save can't brick the display.
    if (cfg.sleep_start_hour == cfg.wake_start_hour && cfg.sleep_start_min == cfg.wake_start_min) return false;

    time_t now_time = time(nullptr);
    struct tm local_tm;
    localtime_r(&now_time, &local_tm);
    if (local_tm.tm_year < 120) return false; // SNTP hasn't synced yet (default epoch)

    return util::IsDarkByTimeRange(local_tm.tm_hour, local_tm.tm_min, cfg.sleep_start_hour, cfg.sleep_start_min,
                                    cfg.wake_start_hour, cfg.wake_start_min);
}

// Two independent reasons the backlight can be off, combined with OR so neither setting
// disables the other: screen_timeout_s's plain inactivity timeout (unchanged from
// before), and a configured sleep schedule's own, shorter wake-grace timeout while inside
// its window. A touch always wins immediately either way — idle_ms resets to ~0 on every
// touch (see state::NoteTouch, called from the touch driver), which is below both
// thresholds the instant it happens.
//
// `in_sleep_window` is passed in rather than recomputed here: this runs every
// kTimeoutCheckIntervalMs (200ms) for responsive touch-driven dimming, but the sleep
// window only ever changes once a minute, so the caller refreshes it on the same
// kScheduleCheckIntervalMs (30s) cadence already used for the dark-mode schedule instead
// of doing a clock read+localtime_r 5x/second for no benefit.
// Reads/writes AppState's dimmed flag directly rather than a function-local one: a direct
// brightness change from the web UI also needs to flip this (see that call site's own
// comment), and a second, task-local copy of the same
// flag could only ever learn about that through this function's own edge-triggered check
// below — which never fires for a change made outside of it. One flag, one source of
// truth, read fresh every call instead of carried across calls by the caller.
void ApplyScreenTimeout(bool in_sleep_window) {
    const config::AppConfig& cfg = config::Store().Get();
    uint32_t idle_ms = millis() - state::State().LastTouchMillis();

    bool idle_timeout = cfg.screen_timeout_s != 0 && idle_ms >= cfg.screen_timeout_s * 1000UL;
    bool scheduled_sleep = in_sleep_window && idle_ms >= kScheduledSleepWakeGraceMs;
    bool should_be_dimmed = idle_timeout || scheduled_sleep;

    if (should_be_dimmed != state::State().IsBacklightDimmed()) {
        board::SetBacklight(should_be_dimmed ? 0 : cfg.brightness_pct);
        state::State().SetBacklightDimmed(should_be_dimmed);
    }
}

// Flips dark_mode live, no reboot, on whatever cadence the "Automatischer Wechsel"
// setting asks for — manual leaves dark_mode solely under the "Darstellung" dropdown.
// Only re-renders the active screen when it's the status screen; if the person happens
// to be in settings at the exact moment a transition fires, the new theme applies the
// next time the status screen is shown instead of interrupting them.
void ApplyDarkModeSchedule(ScreenMode screen_mode) {
    const config::AppConfig& cfg = config::Store().Get();
    auto schedule = static_cast<config::DarkModeSchedule>(cfg.dark_mode_schedule);
    if (schedule == config::DarkModeSchedule::kManual) return;

    time_t now_time = time(nullptr);
    struct tm local_tm;
    localtime_r(&now_time, &local_tm);
    // SNTP hasn't synced yet (default epoch) — don't act on a bogus "1970" clock.
    if (local_tm.tm_year < 120) return;

    bool should_be_dark;
    if (schedule == config::DarkModeSchedule::kTimeRange) {
        should_be_dark =
            util::IsDarkByTimeRange(local_tm.tm_hour, local_tm.tm_min, cfg.schedule_dark_start_hour,
                                     cfg.schedule_dark_start_min, cfg.schedule_light_start_hour,
                                     cfg.schedule_light_start_min);
    } else {
        // tm_gmtoff isn't available in this toolchain's libc by default, and this
        // project's timezone is hardcoded to Europe/Berlin anyway (see time_sync.cpp),
        // so tm_isdst alone unambiguously picks CET (+1) vs CEST (+2).
        double utc_offset_hours = local_tm.tm_isdst > 0 ? 2.0 : 1.0;
        should_be_dark = util::IsDarkBySunriseSunset(local_tm.tm_hour, local_tm.tm_min, local_tm.tm_yday + 1,
                                                      kMiddleGermanyLat, kMiddleGermanyLon, utc_offset_hours);
    }
    if (should_be_dark == cfg.dark_mode) return;

    config::Store().Update([should_be_dark](config::AppConfig& c) { c.dark_mode = should_be_dark; });
    theme::ApplyQuartzTheme(g_display, should_be_dark);
    if (screen_mode == ScreenMode::kStatus) {
        screens::ShowStatusScreen(config::Store().Get().chargepoint_count);
    }
}

// IsSeasonalDecorActive() depends on the current date, which isn't known yet the first
// time ShowStatusScreen() runs: network_ready flips (triggering ApplyScreenTransition's
// one-shot ShowStatusScreen() call) before time_sync::Init() even starts the async SNTP
// client (see net_task.cpp), and SNTP itself takes a few more seconds past that to
// actually complete — so the chargepoint cards/status bar almost always get built while
// the clock still reads the 1970 default, which IsSeasonalDecorActive() correctly treats
// as "not Advent" (see christmas_decor.cpp's TodaysAdventInfo). Decorations are added only
// once, at that creation time, so without this recheck they'd never appear until a reboot
// that happened to race the clock sync differently. Same 30s recheck-and-rebuild pattern
// as ApplyDarkModeSchedule, just keyed on the live Advent-window result instead of a
// persisted config field.
void ApplySeasonalDecorSchedule(ScreenMode screen_mode) {
    static bool last_known_active = false;
    bool active = widgets::IsSeasonalDecorActive();
    if (active == last_known_active) return;
    last_known_active = active;
    if (screen_mode == ScreenMode::kStatus) {
        screens::ShowStatusScreen(config::Store().Get().chargepoint_count);
    }
}

void LvglTask(void* /*param*/) {
    uint32_t last_tick = millis();
    uint32_t last_timeout_check = last_tick;
    uint32_t last_schedule_check = last_tick;
    bool in_sleep_window = false;
    ScreenMode screen_mode = ScreenMode::kBoot;
    for (;;) {
        uint32_t now = millis();
        lv_tick_inc(now - last_tick);
        last_tick = now;
        lv_timer_handler();
        // See AppState::NoteUiHeartbeat's comment — lets the net task confirm this task
        // is actually alive before cancelling the bootloader's pending rollback.
        state::State().NoteUiHeartbeat(now);

        if (now - last_timeout_check >= kTimeoutCheckIntervalMs) {
            last_timeout_check = now;
            ApplyScreenTimeout(in_sleep_window);
            ApplyScreenTransition(&screen_mode);
        }

        // Only once normal operation is actually showing — a request made before then
        // (boot/provisioning/needs-setup) would just be clobbered by ApplyScreenTransition
        // the moment it next runs, so it's simplest to only ever act on it from kStatus.
        if (screen_mode == ScreenMode::kStatus && state::State().TakeTouchCalibrationRequest()) {
            screens::ShowTouchCalibrationScreen();
        }

        // Same kStatus-only restriction as touch calibration above, for the same reason;
        // the function itself is a no-op unless an install is actually running, so it's
        // safe to just call every tick rather than tracking a separate "should we" flag.
        if (screen_mode == ScreenMode::kStatus) screens::ShowOtaProgressScreenIfInstalling();

        if (now - last_schedule_check >= kScheduleCheckIntervalMs) {
            last_schedule_check = now;
            in_sleep_window = IsWithinSleepSchedule(config::Store().Get());
            // A scheduled dark/light flip rebuilds the status screen when screen_mode is
            // kStatus — which stays true the whole time the touch-calibration wizard or
            // the OTA progress screen is up too, since nothing here tracks that
            // separately. Without this guard, a transition landing mid-calibration or
            // mid-install would delete that screen out from under its own still-running
            // timer (the same use-after-free class their own StopRefreshTimer calls
            // guard against in the other direction) — skipping it here just delays the
            // theme flip by at most one more 30s tick, which is inconsequential.
            if (!screens::IsTouchCalibrationActive() && !screens::IsOtaProgressActive()) {
                ApplyDarkModeSchedule(screen_mode);
                ApplySeasonalDecorSchedule(screen_mode);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(kTickIntervalMs));
    }
}

} // namespace

void Init() {
    lv_display_t* display = board::InitDisplay();
    if (display == nullptr) {
        util::LogError(kTag, "display init failed");
        return;
    }
    g_display = display;

    const config::AppConfig& cfg = config::Store().Get();
    board::SetTouchRotation(cfg.rotation);

    // A saved manual calibration (the on-device 2-point wizard) always wins — it also
    // corrects for this specific unit's real physical digitizer alignment, which the
    // auto-detected fallback can't know about. See gt911_auto_scale.h for the full story.
    board::ApplyCalibrationOrAutoScale(cfg);
    board::SetBacklight(cfg.brightness_pct);
    // 0 (the default) means "use the compiled-in PWM_FREQ_BCKL" — InitDisplay() above
    // already applied that at boot, so there's nothing to redo here. Only a saved
    // support override (see AppConfig::backlight_pwm_hz's comment) needs applying.
    if (cfg.backlight_pwm_hz != 0 && board::SetBacklightFrequency(cfg.backlight_pwm_hz) == 0) {
        // The saved override was rejected outright (e.g. a corrupted NVS value, or a
        // firmware change incompatible with it) — the backlight stays at whatever
        // InitDisplay() already applied (the compiled-in default), so this isn't a
        // functional failure, just a mismatch between what /api/debug reports as "the
        // override in effect" and what's actually driving the backlight right now.
        util::LogWarn(kTag, "saved backlight_pwm_hz override was rejected at boot, using compiled-in default");
    }
    state::State().NoteTouch(millis());

    theme::ApplyQuartzTheme(display, cfg.dark_mode);
    screens::ShowBootScreen();

    // Core 1 for UI; net_task runs on core 0 so network work never stalls rendering.
    // 8192 (the original size) turned out too small on real hardware: confirmed live via a
    // "Stack canary watchpoint triggered (lvgl)" panic, with a backtrace showing 9 levels of
    // nested lv_refr.c widget-tree redraw recursion stacked under a label's own
    // draw/buffer-allocation chain (lv_draw_label -> lv_draw_sw_label -> draw_letter ->
    // lv_draw_buf_create_ex -> malloc) - comfortably past 8KB together. Internal RAM has
    // generous headroom for this (125KB+ free on the device that panicked), so this is sized
    // with real margin rather than the next-exact fit.
    BaseType_t created =
        xTaskCreatePinnedToCore(LvglTask, "lvgl", 20480, nullptr, 2, &g_task_handle, 1);
    if (created != pdPASS) {
        // Left unchecked, this stranded the device on the boot screen forever with no
        // diagnostic at all. Restarting here was the first instinct, but ui::Init() runs
        // before net::Init() (see main.cpp) — restarting unconditionally would reboot-loop
        // on a persistent failure with no web UI, no debug log, no OTA path to ever reach.
        // Matching the same display-init-failure handling a few lines up instead: log and
        // let the boot sequence continue into net::Init() regardless, so a broken screen
        // doesn't also take down the device's only remaining recovery path.
        util::LogError(kTag, "LVGL task creation failed (out of memory?)");
    }
}

} // namespace ui
