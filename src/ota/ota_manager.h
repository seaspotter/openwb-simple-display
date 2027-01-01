// Fetches the OTA manifest, compares versions, and performs a signature- and
// sha256-verified download+flash to the inactive OTA partition.
#pragma once

namespace ota {

struct UpdateCheckResult {
    bool success = false;
    bool update_available = false;
    char current_version[16] = "";
    char latest_version[16] = "";
    char message[96] = "";
};

// If auto_triggered is true and ShouldAttemptAutomaticInstall() is false, skips the
// fetch entirely. on_wait_tick, if given, is called periodically (from the CALLING
// task) while waiting on the fetch — only safe to pass something that touches
// single-task-owned state belonging to that same caller (e.g. net_task.cpp passing
// openwb::mqtt::Loop, since net_task is MQTT's sole owner); leave null otherwise.
//
// Blocks the calling task for the whole fetch (up to ~1 minute on a slow link) — fine
// from net_task's own thread, but never call this directly from a web-server request
// handler: reproduced live, that trapped the AsyncTCP library's own request-handling
// task long enough that its own watchdog subscription rebooted the whole device before
// the check ever finished. See StartUpdateCheck() for the handler-safe equivalent.
UpdateCheckResult CheckForUpdate(bool auto_triggered, void (*on_wait_tick)() = nullptr);

// Result of the most recent CheckForUpdate() call, or false if none has run yet.
bool IsUpdateAvailable();

// Hands a manual (auto_triggered=false) CheckForUpdate() off to its own task, the same
// way StartInstall() already does for the download+flash — a no-op if one is already
// running. Call this, not CheckForUpdate() directly, from any web-server request
// handler; poll IsUpdateCheckInProgress()/GetLastCheckResult() for the outcome.
void StartUpdateCheck();

bool IsUpdateCheckInProgress();

// Result of the check kicked off by the most recent StartUpdateCheck() call. success is
// false (with an empty message) while one is still running, or before the first one.
UpdateCheckResult GetLastCheckResult();

struct InstallResult {
    // true once the download+flash has been handed off to its own task — NOT that the
    // install finished. The caller must poll InstallProgressPercent()/
    // InstallFailureReason() for the outcome, since the real work runs asynchronously
    // (a full firmware download+flash blocking the calling task — the UI task, or the
    // web server's request-handling task — for tens of seconds was the actual cause of
    // a report where an on-device "install" appeared to do nothing: the task either
    // froze long enough to be mistaken for a hang, or a reset during the still-pending
    // download left the OTA slot never committed, so the device just kept booting the
    // old firmware).
    bool started = false;
    char reason[64] = ""; // only set when started == false (a precondition failed)
};

// Validates preconditions synchronously (fast, no network) and, if they pass, hands the
// actual download+verify+flash+restart off to a dedicated task. force=false refuses
// while a chargepoint is charging.
InstallResult StartInstall(bool force);

// 0-100 while the async install is running; -1 if none is running.
int InstallProgressPercent();

// Non-empty if the most recent async install attempt failed (cleared at the start of
// the next StartInstall() call). Empty while one is still running or none has failed.
const char* InstallFailureReason();

// Cancels the bootloader's pending rollback once the boot is confirmed healthy.
// Idempotent. If never called, an unexpected reboot reverts to the previous OTA slot.
void MarkAppValidAfterSuccessfulBoot();

// What's in each OTA slot right now — for the diagnose log, not used by OTA logic itself
// (which reads this straight from esp_ota_ops.h where it actually needs to act on it).
struct OtaPartitionDiag {
    char running_label[17] = "";
    char running_state[16] = ""; // "valid" | "pending_verify" | ... — see ResetReasonToString's
                                  // sibling in api_routes.cpp for the matching string table
    char running_build_date[32] = ""; // "<date> <time>" from the embedded app descriptor

    bool other_present = false;   // false only if the partition table has no second OTA slot
    char other_label[17] = "";
    // false while an install is in progress (see GetOtaPartitionDiag's own comment on why
    // reading the slot's contents isn't safe then) — distinct from other_image_valid being
    // false because the slot really doesn't hold a bootable image: check this first.
    bool other_inspected = false;
    bool other_image_valid = false; // app descriptor magic word checks out - a real, bootable image
    char other_build_date[32] = "";
    char other_state[16] = "";
};

OtaPartitionDiag GetOtaPartitionDiag();

} // namespace ota
