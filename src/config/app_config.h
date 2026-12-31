// Persistent device settings, shared by the captive portal and the web UI via
// config::Store().
#pragma once

#include <cstdint>

#include "app_config_build.h"

namespace config {

// Bump on any field add/remove/retype — purely informational now: config_store.cpp's
// Load() reads the overlapping byte prefix regardless, so a field add/remove still
// requires fields to only ever be appended at the end of this struct, never reordered
// or resized, or older devices' saved bytes would land in the wrong field on upgrade.
// v9: added touch_calibrated_rescale_disabled and backlight_pwm_hz — informational only
// for both (their defaults are correct for every pre-v9 stored config already, so no
// Migrate() logic is needed for either), kept purely so a future field addition can tell
// whether a stored config predates these two from the version number alone.
// v10: added chargepoint_ids_extra (raised the effective chargepoint cap from 4 to 6) —
// also informational only/no Migrate() needed: a pre-v10 blob simply lands on this new
// field's struct default ({0, 0}, meaning "unused"), which is exactly correct since a
// pre-v10 device never had more than 4 configured anyway. chargepoint_ids itself keeps
// its original size/position — see GetChargepointId/SetChargepointId's own comment for
// why this was appended as a second array instead of just growing chargepoint_ids[4] in
// place (that would have silently corrupted every already-deployed device's saved config
// on its next OTA).
// v11: added seasonal_decorations_enabled. Unlike v9/v10, this one DOES need explicit
// Migrate() handling (see config_store.cpp): chargepoint_ids_extra (v10's last field)
// happened to end at an offset the compiler was already padding up to a 4-byte boundary
// for (the struct contains floats/uint32_t), so sizeof(AppConfig) didn't actually grow —
// this field landed inside what used to be that trailing padding, not past the old
// blob's stored size. The byte-prefix copy can't tell "never stored" apart from "old
// padding, value unspecified" in that case, so a pre-v11 blob's padding byte (observed
// as 0 in practice) silently overrode this field's struct default instead of leaving it
// alone — confirmed on a real upgraded device before Migrate() grew this explicit fix.
// v12: added graph_consumption_below_zero. Same padding situation as v11 (confirmed with
// sizeof(AppConfig): still 504 bytes, one spare padding byte left after v11's bool used
// the first one) — needs the same explicit Migrate() handling even though its own default
// (false) happens to already match the stale padding byte's observed value.
inline constexpr uint8_t kCurrentSchemaVersion = 12;

enum class DarkModeSchedule : uint8_t {
    kManual = 0,       // "Darstellung" dropdown is the only thing that sets dark_mode
    kTimeRange = 1,    // schedule_dark_start_* / schedule_light_start_*
    kSunriseSunset = 2, // calculated daily (see util/sun_times.h); fixed middle-of-Germany location
};

struct AppConfig {
    uint8_t schema_version = kCurrentSchemaVersion;

    char wifi_ssid[33] = "";
    char wifi_password[65] = "";

    char mqtt_host[64] = "";
    uint16_t mqtt_port = 1883;
    char mqtt_username[33] = ""; // empty = anonymous connect
    char mqtt_password[65] = "";
    bool mqtt_use_tls = false;
    bool mqtt_validate_cert = false; // broker's TLS cert is typically self-signed

    // Local web UI HTTP Basic Auth; empty = disabled. Set only via POST /api/webui/pin.
    // No recovery if forgotten short of reflashing with "Erase device".
    char web_ui_pin[17] = "";

    // kMaxChargepoints is the logical cap (6); chargepoint_ids itself stays sized/
    // positioned exactly as it always was (a field resize here, unlike an append, would
    // misalign every field after it when an already-deployed device's saved config is
    // read back in — see config_store.cpp's LoadFromNvs comment). The extra 2 slots live
    // in chargepoint_ids_extra, appended at the very end of this struct — go through
    // GetChargepointId/SetChargepointId below rather than indexing either array directly.
    static constexpr uint8_t kMaxChargepoints = 6;
    uint8_t chargepoint_ids[4] = {1, 0, 0, 0};
    uint8_t chargepoint_count = 1;

    uint8_t brightness_pct = 80;
    uint16_t screen_timeout_s = 0; // seconds of inactivity before dimming off; 0 = never
    uint16_t rotation = 0;           // degrees: 0/90/180/270
    bool dark_mode = false;
    // Unused — flow bars are always shown now. Kept in place rather than removed: see
    // kCurrentSchemaVersion's comment above on why fields must only ever be appended.
    bool show_flow_chart = true;

    // Automatically flips dark_mode on a schedule, live, no reboot needed — see
    // util/sun_times.h and ui/lvgl_port.cpp's periodic check. Manual (0) leaves dark_mode
    // solely under the "Darstellung" dropdown above.
    uint8_t dark_mode_schedule = static_cast<uint8_t>(DarkModeSchedule::kManual);
    uint8_t schedule_dark_start_hour = 22;
    uint8_t schedule_dark_start_min = 0;
    uint8_t schedule_light_start_hour = 7;
    uint8_t schedule_light_start_min = 0;

    bool ota_auto_check = true; // background checks only notify, unless ota_auto_install too
    char ota_manifest_url[128] = DEFAULT_OTA_MANIFEST_URL;
    uint32_t ota_check_interval_s = 21600;

    char device_name[32] = PROJECT_NAME;

    // Opt-in: if an ota_auto_check finds an update, install it right away instead of
    // only showing the status-bar icon. Still subject to the same idle/not-charging
    // gate as a manual install (ota_gate.cpp) — never installs while a chargepoint is
    // charging or the display was touched recently.
    bool ota_auto_install = false;

    // Backlight-off during a daily time window (e.g. overnight) — independent of, and
    // doesn't replace, screen_timeout_s's inactivity-based dimming above: both apply at
    // once (see ui/lvgl_port.cpp's ApplyScreenTimeout), so an inactivity timeout still
    // works during the day even if a sleep schedule is also configured, and vice versa.
    // A touch always wakes the backlight immediately, same as screen_timeout_s; within
    // the schedule window it goes back off again after a short fixed grace period
    // instead of waiting for screen_timeout_s, which may be 0 ("never") and would
    // otherwise defeat the whole point of a night schedule.
    bool sleep_schedule_enabled = false;
    uint8_t sleep_start_hour = 22;
    uint8_t sleep_start_min = 0;
    uint8_t wake_start_hour = 6;
    uint8_t wake_start_min = 0;

    // Linear correction applied to raw touch-controller coordinates, in the panel's own
    // native (pre-rotation) coordinate space: calibrated = raw * scale + offset, clamped
    // to the panel's resolution. Identity (1, 0) until the person runs the calibration
    // wizard (web UI only — see screen_touch_calibration.cpp), which corrects for a touch
    // digitizer that's physically bonded slightly offset (or,
    // less commonly, scaled) relative to the LCD panel beneath it — a per-unit assembly
    // tolerance, not something a single firmware default could account for.
    float touch_scale_x = 1.0f;
    float touch_offset_x = 0.0f;
    float touch_scale_y = 1.0f;
    float touch_offset_y = 0.0f;
    // True once the wizard has actually saved a result — distinguishes "never
    // calibrated" from "calibrated, and it legitimately came out to the identity
    // transform" (a perfectly-aligned digitizer with no GT911 resolution mismatch to
    // correct for), which touch_scale_*/touch_offset_* alone can't tell apart. Without
    // this, board::DetectGt911AutoScale's fallback (lvgl_port.cpp's Init()) would
    // silently override that legitimate, deliberate identity calibration.
    bool touch_calibrated = false;
    // board::WasGt911RescaleDisabled()'s value at the moment this calibration was saved
    // — the coordinate space touch_scale_*/touch_offset_* were fitted against. A fresh
    // config (this field left at its default, false) means "unknown / predates this
    // field", which ApplyCalibrationOrAutoScale() treats the same as "fitted against
    // the rescaled space" (the regime every unit, buggy or not, was actually in before
    // this field started being recorded) — see that function's own comment for why
    // comparing this against the CURRENT WasGt911RescaleDisabled() value, rather than
    // just checking the current value in isolation, is what actually tells a stale fit
    // apart from a still-valid one.
    bool touch_calibrated_rescale_disabled = false;

    // Backlight PWM switching frequency (Hz) — not exposed in the normal settings UI.
    // Support-only: a unit whose backlight driver can't handle the compiled-in default
    // (see lib/esp32_smartdisplay/include/esp32_smartdisplay.h's PWM_FREQ_BCKL comment
    // for why that default isn't safe for every unit) can be tried at other frequencies
    // live, without a firmware reflash, via POST /api/debug/backlight-freq — see
    // README.md's troubleshooting section. 0 means "use the compiled-in default",
    // the common case; only ever non-zero once a user has actually saved an override.
    uint32_t backlight_pwm_hz = 0;

    // The chargepoint_ids[4]-beyond slots (indices 4-5) — see kMaxChargepoints' own
    // comment for why this is a second array instead of chargepoint_ids simply being
    // made bigger. Appended at the very end of the struct, matching this file's own
    // append-only convention (kCurrentSchemaVersion's comment).
    uint8_t chargepoint_ids_extra[kMaxChargepoints - 4] = {0, 0};

    // Advent/Christmas corner decoration on each chargepoint card, a fairy-light strip
    // in the status bar, and a one-shot flyover when a chargepoint starts charging — see
    // ui/widgets/christmas_decor.h. Only ever visible within util::GetAdventInfo's season
    // window regardless of this flag; this just lets it be turned off entirely.
    bool seasonal_decorations_enabled = true;

    // Power-history graph layout: when true, consumption-side series (Ladepunkte,
    // Hausverbrauch, Verbraucher, and Speicher while charging) draw below the zero line
    // instead of above it, like quartz's own HistoryChart.vue "Quellen oben, Verbrauch
    // unten" option — sources (PV, Netz-Bezug) always stay above zero either way. See
    // widgets::SetPowerHistorySamples's own belowZero-style sign flip.
    bool graph_consumption_below_zero = false;
};

// chargepoint_ids/chargepoint_ids_extra together hold up to kMaxChargepoints ids, split
// across the two fields purely for migration safety (see kMaxChargepoints' own comment);
// every caller should go through these rather than indexing either array directly, so
// that split stays an implementation detail. `index` must be < kMaxChargepoints.
inline uint8_t GetChargepointId(const AppConfig& c, uint8_t index) {
    return index < 4 ? c.chargepoint_ids[index] : c.chargepoint_ids_extra[index - 4];
}
inline void SetChargepointId(AppConfig& c, uint8_t index, uint8_t id) {
    if (index < 4) {
        c.chargepoint_ids[index] = id;
    } else {
        c.chargepoint_ids_extra[index - 4] = id;
    }
}

} // namespace config
