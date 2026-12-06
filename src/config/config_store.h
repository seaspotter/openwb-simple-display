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

    // The config and revision it had at the same instant, read under one lock hold — NOT
    // the same as calling Get() and Revision() separately: a Save() landing in the gap
    // between those two calls would pair a stale config with the new revision, and a
    // caller that later submits that stale snapshot back via UpdateIfRevisionMatches
    // would then pass the revision check and silently overwrite the save that happened
    // in that gap. HandleGetConfig (api_routes.cpp) is exactly that caller.
    struct Snapshot {
        AppConfig config;
        uint32_t revision;
    };
    Snapshot GetWithRevision();

    // Replaces the in-memory config and persists it to NVS immediately. Both the cache
    // update and the NVS write happen under one continuous lock hold (see Lock()'s own
    // comment on why this is correct, not just "safe enough"). Returns whether the NVS
    // write actually succeeded — the in-memory cache is updated either way (nothing
    // safer to roll back to; see this function's own body), but a caller reporting
    // "saved" to a user (e.g. api_routes.cpp's config/backlight-freq handlers) needs to
    // know if that's actually true or if it'll be gone after the next reboot.
    bool Save(const AppConfig& config);

    // Copies Get(), applies `mutator`, saves — for a single-field change. The whole
    // read-modify-write-save sequence happens under ONE lock acquisition (via the
    // recursive mutex: Lock() here, then Get()/Save() each lock again from inside it,
    // which only nests rather than deadlocking or allowing another task in between).
    // Without that, two Update() calls on different fields from two tasks could each read
    // the same starting snapshot, and whichever Save() lands second would silently discard
    // the other task's change — not just a diagnostic nicety, a real way to lose a setting
    // (confirmed possible with the field-granular design: every Update() call rewrites the
    // *entire* struct, not just its own field). Returns Save()'s own result.
    template <typename Mutator>
    bool Update(Mutator mutator) {
        Lock();
        AppConfig updated = Get();
        mutator(updated);
        bool saved = Save(updated);
        Unlock();
        return saved;
    }

    // Bumped by every Save() (see Save()'s own comment: this tracks the in-memory cache,
    // which changes regardless of whether the NVS write itself succeeds). Lets a caller
    // that read Get() a while ago detect whether some *other* Save() has landed since,
    // without comparing every single field by hand — see UpdateIfRevisionMatches(), its
    // only real use so far.
    uint32_t Revision();

    enum class UpdateResult { kSuccess, kRevisionMismatch, kPersistFailed };

    // Same as Update(), but refuses outright — without ever calling `mutator` or touching
    // the stored config — if `expected_revision` doesn't match the current one. Exists for
    // the web UI's settings form: it loads the config once, a person can leave the page
    // open and editing for a while, and a second tab (or a completely unrelated change,
    // e.g. the on-device brightness slider) saving something in between means that first
    // tab's eventual save would otherwise silently overwrite it with its own stale
    // snapshot of every *other* field too — Update()'s whole-struct-replace design has no
    // way to tell "the user changed this" apart from "this is just whatever the form
    // loaded with". The check and the read-modify-write both happen under one continuous
    // lock hold (same reasoning as Update()'s own comment), or a second caller could pass
    // the revision check in the gap between it and the read it's supposedly guarding.
    template <typename Mutator>
    UpdateResult UpdateIfRevisionMatches(uint32_t expected_revision, Mutator mutator) {
        Lock();
        if (expected_revision != revision_) {
            Unlock();
            return UpdateResult::kRevisionMismatch;
        }
        AppConfig updated = Get();
        mutator(updated);
        bool saved = Save(updated);
        Unlock();
        return saved ? UpdateResult::kSuccess : UpdateResult::kPersistFailed;
    }

    // Runs `fn` with this store's own lock held for `fn`'s entire duration — lets a
    // caller coordinate some OTHER resource's state (e.g. AppState's pending-brightness
    // debounce flag) against a concurrent Save()/Update()/UpdateIfRevisionMatches so the
    // two can't interleave. Without this, a web settings save's "persist, then cancel the
    // pending on-device debounce" and NetTask's own "take the pending debounce, then
    // persist it" could each run their non-locked half in the gap the other leaves open,
    // so whichever's cancel/take lost that particular race would go on to apply a value
    // the other side had already superseded. Both call sites take this same lock (see
    // net_task.cpp and api_routes.cpp's HandlePostConfig) so only one of them is ever
    // mid-sequence at a time. The mutex is recursive, so `fn` can itself call
    // Get()/Save()/Update()/UpdateIfRevisionMatches without deadlocking against this
    // outer hold.
    template <typename Fn>
    void RunLocked(Fn fn) {
        Lock();
        fn();
        Unlock();
    }

    void ResetToDefaults();

    // Like ResetToDefaults(), but keeps WiFi credentials, the web UI PIN, and the
    // device name — what the web UI's "Einstellungen zurücksetzen" button calls, so it
    // can't lock the person out of the device or this page while resetting everything
    // else (MQTT broker, chargepoint IDs, display settings) back to defaults.
    void ResetSettingsPreservingConnection();

private:
    // Does the actual NVS read + migration and returns the result — deliberately free of
    // any lock or member access; callers do the actual flash I/O while already holding
    // the lock (see Lock()'s own comment on why that's correct here, unlike a spinlock).
    AppConfig LoadFromNvs();
    void Migrate(AppConfig& config, uint8_t from_version);

    // A real (recursive) mutex, not a critical section (portENTER_CRITICAL): Save() does
    // blocking NVS flash I/O, which a critical section — which disables the scheduler on
    // this core — must never wrap. Held across the ENTIRE body of Get()/Save(), including
    // the NVS write, not released in between: an earlier version released it before the
    // NVS write to avoid blocking other readers during flash I/O, but that let two
    // concurrent Save() calls finish their NVS writes in a different order than their
    // cache updates, so the persisted config on disk could end up reverted to the older
    // of the two after a reboot — settings (including the web UI PIN) silently reverting.
    // Config writes are rare, user-triggered events, not a hot path, so the brief
    // contention cost of holding the lock through the NVS write is the right trade here.
    // Recursive specifically so Update() can take it once for its whole read-modify-write
    // sequence while still calling the public Get()/Save() (which also lock) without
    // deadlocking against itself.
    void Lock();
    void Unlock();

    bool loaded_ = false;
    AppConfig cached_{};
    uint32_t revision_ = 0;

#ifdef UNIT_TEST
    // No FreeRTOS on host builds (see AppState's own PortMux for the same reasoning) and
    // native_test is single-threaded anyway, so Lock()/Unlock() are no-ops there.
#else
    // nullptr until a successful xSemaphoreCreateRecursiveMutex() in the constructor;
    // Lock()/Unlock() check for this and refuse rather than handing FreeRTOS a null handle
    // (undefined behavior) if that allocation ever failed.
    SemaphoreHandle_t mutex_ = nullptr;
#endif
};

// Process-wide instance, shared by the UI task and the net task.
ConfigStore& Store();

} // namespace config
