// NVS-backed persistence for AppConfig, shared by the captive portal, the UI task, and
// the web UI (itself running on yet another task, under ESPAsyncWebServer/AsyncTCP) —
// three real FreeRTOS tasks touching the same in-memory config concurrently.
#pragma once

#include "app_config.h"

#ifndef UNIT_TEST
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#endif

namespace config {

class ConfigStore {
public:
    ConfigStore();

    // Loads from NVS on first call, migrating if the stored schema_version is stale.
    // Returns a snapshot by value — safe to read from any task. A plain `const AppConfig&`
    // member, as this used to return, aliased the shared in-memory copy directly: Save()
    // overwrites that same memory with a non-atomic struct assignment, so any task reading
    // fields off a previously-taken reference while a save landed on another task could
    // see a torn mix of old and new field values. Every existing call site already binds
    // this to `const AppConfig& cfg = ...` or reads one field off the temporary — both
    // patterns work unchanged with a by-value return (the temporary's lifetime extends to
    // the reference, or ends the same statement either way), so this needed no caller
    // changes.
    AppConfig Get();

    // Replaces the in-memory config and persists it to NVS immediately.
    void Save(const AppConfig& config);

    // Copies Get(), applies `mutator`, saves — for a single-field change.
    template <typename Mutator>
    void Update(Mutator mutator) {
        AppConfig updated = Get();
        mutator(updated);
        Save(updated);
    }

    void ResetToDefaults();

    // Like ResetToDefaults(), but keeps WiFi credentials, the web UI PIN, and the
    // device name — what the web UI's "Einstellungen zurücksetzen" button calls, so it
    // can't lock the person out of the device or this page while resetting everything
    // else (MQTT broker, chargepoint IDs, display settings) back to defaults.
    void ResetSettingsPreservingConnection();

private:
    // Does the actual NVS read + migration and returns the result — deliberately free of
    // any lock or member access, since it does blocking flash I/O that must never run
    // inside a critical section, and must never be called while mutex_ is held.
    AppConfig LoadFromNvs();
    void Migrate(AppConfig& config, uint8_t from_version);

    bool loaded_ = false;
    AppConfig cached_{};

#ifdef UNIT_TEST
    // No FreeRTOS on host builds (see AppState's own PortMux for the same reasoning) and
    // native_test is single-threaded anyway, so there's nothing to actually lock.
#else
    // A real mutex, not a critical section (portENTER_CRITICAL): Save() does blocking NVS
    // flash I/O, which a critical section (which disables the scheduler) must never wrap.
    SemaphoreHandle_t mutex_;
#endif
};

// Process-wide instance, shared by the UI task and the net task.
ConfigStore& Store();

} // namespace config
