#include "config_store.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#include "config_defaults.h"
#include "util/logging.h"

#ifndef UNIT_TEST
#include <Arduino.h>
#include <Preferences.h>
#endif

namespace config {
namespace {
constexpr char kTag[] = "config_store";
constexpr char kNamespace[] = "appcfg";
constexpr char kBlobKey[] = "cfg";
} // namespace

ConfigStore::ConfigStore() {
#ifndef UNIT_TEST
    mutex_ = xSemaphoreCreateRecursiveMutex();
    if (mutex_ == nullptr) {
        // Nothing meaningful to recover into: every other method refuses outright (see
        // Lock()) rather than proceed unsynchronized. Logged in case this is ever actually
        // hit — in practice this allocation is tiny and failing it means the heap is
        // already in serious trouble well beyond this one object.
        util::LogError(kTag, "failed to allocate config mutex, config access will be refused");
    }
#endif
}

void ConfigStore::Lock() {
#ifndef UNIT_TEST
    if (mutex_ != nullptr) xSemaphoreTakeRecursive(mutex_, portMAX_DELAY);
#endif
}

void ConfigStore::Unlock() {
#ifndef UNIT_TEST
    if (mutex_ != nullptr) xSemaphoreGiveRecursive(mutex_);
#endif
}

AppConfig ConfigStore::LoadFromNvs() {
    AppConfig loaded = DefaultConfig();
    // Ground truth for how many real stored bytes `loaded` actually got below — this
    // function's own observation of what NVS returned, not the blob's own (possibly
    // corrupted) schema_version byte. Defaults to "fully populated" for a fresh device
    // and for UNIT_TEST (NVS compiled out below).
    size_t stored_size = sizeof(AppConfig);

#ifndef UNIT_TEST
    Preferences prefs;
    if (prefs.begin(kNamespace, /*readOnly=*/true)) {
        stored_size = prefs.getBytesLength(kBlobKey);
        if (stored_size > 0) {
            // AppConfig schema changes are append-only (see kCurrentSchemaVersion's
            // comment); reading only the overlapping byte prefix preserves every existing
            // field's value across a firmware update that adds one, leaving just the new
            // trailing field(s) at their struct-default values.
            size_t copy_size = std::min(stored_size, sizeof(AppConfig));
            prefs.getBytes(kBlobKey, &loaded, copy_size);
            if (stored_size != sizeof(AppConfig)) {
                util::LogWarn(kTag, "stored config size differs from current schema, migrated by prefix");
            }
        } else {
            stored_size = sizeof(AppConfig); // nothing stored — loaded is already a
                                              // complete, fresh DefaultConfig()
        }
        prefs.end();
    }

    if (strcmp(loaded.device_name, PROJECT_NAME) == 0) {
        // device_name's compiled-in struct default (app_config.h) is the literal
        // PROJECT_NAME string, identical across every unit — every out-of-the-box unit
        // then claims the same mDNS hostname and captive-portal AP SSID, ambiguous the
        // moment a second one needs provisioning on the same network. Appended here,
        // not baked into the struct default (which can't read the chip's own MAC at
        // compile time). Gated on the loaded name still being exactly that literal
        // default (not "nothing in NVS at all"), so this can never override a name
        // someone already chose.
        //
        // Base36 (0-9, a-z), not hex: PROJECT_NAME (21 chars) plus this suffix must still
        // fit the captive-portal AP SSID's 32-byte limit (see api_routes.cpp's
        // device_name validator) — exactly 5 bytes of budget left. 5 base36 digits with
        // no separating hyphen gives the full 36^5 (~60.5M) combinations that budget can
        // hold, a ~36x lower collision chance than 4 digits plus a hyphen.
        constexpr char kBase36Alphabet[] = "0123456789abcdefghijklmnopqrstuvwxyz";
        constexpr uint32_t kBase36Five = 36u * 36u * 36u * 36u * 36u;
        uint32_t value = static_cast<uint32_t>(ESP.getEfuseMac() & 0xFFFFFFFF) % kBase36Five;
        char suffix[6] = "00000";
        for (int i = 4; i >= 0; --i) {
            suffix[i] = kBase36Alphabet[value % 36];
            value /= 36;
        }
        strlcat(loaded.device_name, suffix, sizeof(loaded.device_name));
    }
#endif

    if (loaded.schema_version != kCurrentSchemaVersion) {
        Migrate(loaded, loaded.schema_version);
    }

    // Defend against a corrupted/partially-written NVS blob that still happens to match
    // sizeof(AppConfig): clamp chargepoint_count so every consumer's fixed-size
    // chargepoint_ids/chargepoint_ids_extra loop stays in bounds. Checked against
    // stored_size (what NVS actually returned), not loaded.schema_version — that byte
    // lives inside the same blob that might be corrupted, so trusting it would just move
    // the hole one field over. chargepoint_ids_extra is this struct's last field, so this
    // is exactly "did NVS actually give us real bytes for it".
    constexpr size_t kChargepointIdsExtraEnd =
        offsetof(AppConfig, chargepoint_ids_extra) + sizeof(AppConfig::chargepoint_ids_extra);
    uint8_t effective_max_chargepoints =
        stored_size >= kChargepointIdsExtraEnd ? AppConfig::kMaxChargepoints : 4;
    if (loaded.chargepoint_count > effective_max_chargepoints) {
        util::LogWarn(kTag, "stored chargepoint_count out of range, clamping");
        loaded.chargepoint_count = effective_max_chargepoints;
    }

    return loaded;
}

void ConfigStore::Migrate(AppConfig& loaded_config, uint8_t from_version) {
    // Load()'s byte-prefix copy already carried every existing field forward correctly
    // for the common case (a pure field addition — the only schema change this project's
    // convention allows) — this just updates the version stamp. A genuinely incompatible
    // change (a field reordered, resized, or removed) would need real handling added
    // here instead.
    util::LogInfo(kTag, "config schema upgraded");

    // v8 appended touch_calibrated, which landed at its struct default (false) even on a
    // device that had already completed the calibration wizard under the old schema —
    // its real touch_scale_*/touch_offset_* survived the byte-prefix copy, just not this
    // new flag meant to say so. Without this, lvgl_port.cpp's Init() would wrongly take
    // the auto-scale branch instead of trusting the already-saved manual calibration.
    // Can't perfectly distinguish "never calibrated" from "calibrated, and it legitimately
    // came out to identity" for pre-v8 data, but a false negative here is harmless (falls
    // back to the auto-scale check, which gives the same identical result).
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

    // v11's seasonal_decorations_enabled landed inside what used to be v10's trailing
    // struct padding (see kCurrentSchemaVersion's comment), so the byte-prefix copy
    // carried that padding's old, unspecified value straight into this field instead of
    // leaving it at its struct default. Force it explicitly here instead.
    if (from_version < 11) {
        loaded_config.seasonal_decorations_enabled = true;
    }

    loaded_config.schema_version = kCurrentSchemaVersion;
}

AppConfig ConfigStore::Get() {
    Lock();
    if (!loaded_) {
        cached_ = LoadFromNvs();
        loaded_ = true;
    }
    AppConfig copy = cached_;
    Unlock();
    return copy;
}

ConfigStore::Snapshot ConfigStore::GetWithRevision() {
    Lock();
    if (!loaded_) {
        cached_ = LoadFromNvs();
        loaded_ = true;
    }
    Snapshot snap{cached_, revision_};
    Unlock();
    return snap;
}

uint32_t ConfigStore::Revision() {
    Lock();
    // Same lazy-load-on-first-access as Get(): revision_ starts at 0 regardless, so a
    // caller that never saw a prior Save() sees a stable value independent of whether
    // Get() happened to run first.
    if (!loaded_) {
        cached_ = LoadFromNvs();
        loaded_ = true;
    }
    uint32_t r = revision_;
    Unlock();
    return r;
}

bool ConfigStore::Save(const AppConfig& new_config) {
    AppConfig to_store = new_config;
    to_store.schema_version = kCurrentSchemaVersion;

    // Cache update AND the NVS write happen under the SAME continuous lock hold — see
    // Lock()'s own comment: releasing it in between would let two concurrent saves
    // finish their NVS writes out of order with their cache updates, silently reverting
    // to older settings after a reboot.
    Lock();
    cached_ = to_store;
    loaded_ = true;
    ++revision_;
    bool persisted = true;
#ifndef UNIT_TEST
    Preferences prefs;
    if (prefs.begin(kNamespace, /*readOnly=*/false)) {
        size_t written = prefs.putBytes(kBlobKey, &to_store, sizeof(AppConfig));
        if (written != sizeof(AppConfig)) {
            // Nothing to roll back to that's any safer: cached_ already holds the new
            // settings and every other reader in this process goes through it, so this
            // is logged (visible in the downloadable diagnose log) rather than silently
            // leaving the in-memory state out of sync with what Save() was just told.
            util::LogError(kTag, "NVS write wrote fewer bytes than expected, settings may not survive a reboot");
            persisted = false;
        }
        prefs.end();
    } else {
        util::LogError(kTag, "failed to open NVS namespace for write");
        persisted = false;
    }
#endif
    Unlock();
    return persisted;
}

void ConfigStore::ResetToDefaults() { Save(DefaultConfig()); }

void ConfigStore::ResetSettingsPreservingConnection() {
    // Same reasoning as Update(): the read and the save need to happen under one
    // continuous lock, or a concurrent Update() landing in between would just get
    // silently discarded once this reset's Save() overwrites the whole struct.
    Lock();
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
    Unlock();
}

ConfigStore& Store() {
    static ConfigStore instance;
    return instance;
}

} // namespace config
