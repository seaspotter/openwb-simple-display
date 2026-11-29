#include "config_store.h"

#include <algorithm>
#include <cstring>

#include "config_defaults.h"
#include "util/logging.h"

#ifndef UNIT_TEST
#include <Preferences.h>
#endif

#ifdef UNIT_TEST
#define LOCK() ((void)0)
#define UNLOCK() ((void)0)
#else
#define LOCK() xSemaphoreTake(mutex_, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(mutex_)
#endif

namespace config {
namespace {
constexpr char kTag[] = "config_store";
constexpr char kNamespace[] = "appcfg";
constexpr char kBlobKey[] = "cfg";
} // namespace

ConfigStore::ConfigStore() {
#ifndef UNIT_TEST
    mutex_ = xSemaphoreCreateMutex();
#endif
}

AppConfig ConfigStore::LoadFromNvs() {
    AppConfig loaded = DefaultConfig();

#ifndef UNIT_TEST
    Preferences prefs;
    if (prefs.begin(kNamespace, /*readOnly=*/true)) {
        size_t stored_size = prefs.getBytesLength(kBlobKey);
        if (stored_size > 0) {
            // AppConfig schema changes are append-only (new fields added at the end —
            // see kCurrentSchemaVersion's comment in app_config.h); reading only the
            // overlapping byte prefix preserves every existing field's value across a
            // firmware update that adds one, leaving just the new trailing field(s) at
            // their struct-default values. Previously any size change at all (i.e. any
            // OTA update that added a single field) silently discarded the entire saved
            // config — WiFi, MQTT, chargepoint IDs, PIN, everything — back to defaults.
            size_t copy_size = std::min(stored_size, sizeof(AppConfig));
            prefs.getBytes(kBlobKey, &loaded, copy_size);
            if (stored_size != sizeof(AppConfig)) {
                util::LogWarn(kTag, "stored config size differs from current schema, migrated by prefix");
            }
        }
        prefs.end();
    }
#endif

    if (loaded.schema_version != kCurrentSchemaVersion) {
        Migrate(loaded, loaded.schema_version);
    }

    // Defend against a corrupted/partially-written NVS blob that still happens to match
    // sizeof(AppConfig): clamp chargepoint_count so every consumer's fixed-size
    // chargepoint_ids[kMaxChargepoints] loop stays in bounds.
    if (loaded.chargepoint_count > AppConfig::kMaxChargepoints) {
        util::LogWarn(kTag, "stored chargepoint_count out of range, clamping");
        loaded.chargepoint_count = AppConfig::kMaxChargepoints;
    }

    return loaded;
}

void ConfigStore::Migrate(AppConfig& loaded_config, uint8_t from_version) {
    // Load()'s byte-prefix copy already carried every existing field forward correctly
    // for the common case (a pure field addition, which is the only kind of schema
    // change this project's convention allows — see kCurrentSchemaVersion's comment) —
    // this just updates the version stamp. Resetting to defaults here, as this used to
    // unconditionally do, would silently undo that prefix copy's whole point: it ran on
    // every schema bump (since schema_version is itself the first, always-copied field),
    // wiping WiFi/MQTT/PIN/chargepoint IDs on every firmware update that added a field —
    // confirmed as the actual behavior this exact release would have shipped with.
    // A genuinely incompatible change (a field reordered, resized, or removed, not just
    // appended) would need real handling added here instead of just the version bump.
    util::LogInfo(kTag, "config schema upgraded");

    // v8 appended touch_calibrated, which didn't exist in older stored blobs and so
    // landed at its struct default (false) even on a device that had already completed
    // the on-device calibration wizard under the old schema — its real touch_scale_*/
    // touch_offset_* survived the byte-prefix copy above, just not this new flag meant to
    // say so. Without this, lvgl_port.cpp's Init() would wrongly take the auto-scale
    // branch instead of trusting that already-saved manual calibration. Compared against
    // a fresh default AppConfig rather than hardcoded literals, so this stays correct if
    // those fields' defaults ever change. Can't perfectly distinguish "never calibrated"
    // from "calibrated, and it legitimately came out to identity" for pre-v8 data — no
    // flag was ever stored to tell the two apart — but a false negative here just means
    // that one upgrading unit falls back to the auto-scale check instead of trusting its
    // (identical) saved identity calibration, which is harmless.
    if (from_version < 8) {
        AppConfig defaults;
        bool already_calibrated = loaded_config.touch_scale_x != defaults.touch_scale_x ||
                                   loaded_config.touch_offset_x != defaults.touch_offset_x ||
                                   loaded_config.touch_scale_y != defaults.touch_scale_y ||
                                   loaded_config.touch_offset_y != defaults.touch_offset_y;
        if (already_calibrated) {
            loaded_config.touch_calibrated = true;
        }
    }

    loaded_config.schema_version = kCurrentSchemaVersion;
}

AppConfig ConfigStore::Get() {
    LOCK();
    bool need_load = !loaded_;
    UNLOCK();

    if (need_load) {
        // Done without the lock held: this hits NVS flash I/O, which could otherwise
        // starve every other task's Get()/Save() call for the duration.
        AppConfig loaded = LoadFromNvs();
        LOCK();
        // Double-checked: two tasks can both have seen need_load == true and both loaded
        // from NVS independently (redundant work, not a correctness problem on its own),
        // but only the first one to re-acquire the lock here should actually win —
        // otherwise a second Save() landing between the two loads could be clobbered by
        // the second, stale load clobbering it back.
        if (!loaded_) {
            cached_ = loaded;
            loaded_ = true;
        }
        UNLOCK();
    }

    LOCK();
    AppConfig copy = cached_;
    UNLOCK();
    return copy;
}

void ConfigStore::Save(const AppConfig& new_config) {
    AppConfig to_store = new_config;
    to_store.schema_version = kCurrentSchemaVersion;

    LOCK();
    cached_ = to_store;
    loaded_ = true;
    UNLOCK();

    // NVS write happens outside the lock, from `to_store` (a local copy independent of
    // `cached_`) — so a concurrent Get() never blocks on flash I/O, and never sees a
    // half-written `cached_` either, since that assignment above already completed.
#ifndef UNIT_TEST
    Preferences prefs;
    if (prefs.begin(kNamespace, /*readOnly=*/false)) {
        prefs.putBytes(kBlobKey, &to_store, sizeof(AppConfig));
        prefs.end();
    } else {
        util::LogError(kTag, "failed to open NVS namespace for write");
    }
#endif
}

void ConfigStore::ResetToDefaults() { Save(DefaultConfig()); }

void ConfigStore::ResetSettingsPreservingConnection() {
    AppConfig current = Get();
    AppConfig fresh = DefaultConfig();
    // strlcpy, not strcpy: `current` may have come from a corrupted/stale NVS blob that
    // Load() couldn't fully validate (see the chargepoint_count clamp above) and isn't
    // guaranteed to be null-terminated within its fixed size.
    strlcpy(fresh.wifi_ssid, current.wifi_ssid, sizeof(fresh.wifi_ssid));
    strlcpy(fresh.wifi_password, current.wifi_password, sizeof(fresh.wifi_password));
    strlcpy(fresh.web_ui_pin, current.web_ui_pin, sizeof(fresh.web_ui_pin));
    strlcpy(fresh.device_name, current.device_name, sizeof(fresh.device_name));
    Save(fresh);
}

ConfigStore& Store() {
    static ConfigStore instance;
    return instance;
}

} // namespace config
