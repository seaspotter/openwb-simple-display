#include "ota_manager.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <Update.h>
#include <WiFiClientSecure.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <freertos/semphr.h>

#include "app_config_build.h"
#include "config/config_store.h"
#include "ota_gate.h"
#include "ota_manifest.h"
#include "ota_signing_pubkey.h"
#include "state/app_state.h"
#include "third_party/ed25519/ed25519.h"
#include "util/logging.h"

// Mozilla CA root bundle, linked in via CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y.
extern const uint8_t x509_crt_imported_bundle_bin_start[] asm(
    "_binary_x509_crt_bundle_start");
extern const uint8_t x509_crt_imported_bundle_bin_end[] asm(
    "_binary_x509_crt_bundle_end");

namespace ota {
namespace {
constexpr char kTag[] = "ota_manager";

Manifest g_last_manifest;
bool g_have_manifest = false;
int g_install_progress = -1;
bool g_update_available = false;
bool g_install_in_progress = false;
char g_install_failure_reason[64] = "";

portMUX_TYPE g_check_mux = portMUX_INITIALIZER_UNLOCKED;
bool g_check_in_progress = false;
UpdateCheckResult g_last_check_result;

// These one-shot tasks' 12KB stacks are a large, single contiguous allocation against
// this chip's scarce steady-state free internal heap (~20KB on the S3) — reproduced
// live: StartUpdateCheck() sometimes failed outright ("Prüf-Task konnte nicht gestartet
// werden") purely from fragmentation, with total free bytes looking sufficient on
// paper. PSRAM is otherwise idle on both boards, so each stack buffer is allocated
// there once and reused for every later call (the TCB stays in internal RAM, as
// FreeRTOS requires, but it's only a couple hundred bytes) — only one instance of any
// of these three tasks ever runs at a time, so there's nothing to free between calls.
TaskHandle_t CreateOneShotTaskWithPsramStack(TaskFunction_t task_body, const char* name, void* arg,
                                              BaseType_t core, StackType_t** stack_buf, StaticTask_t* tcb,
                                              uint32_t stack_bytes) {
    if (*stack_buf == nullptr) {
        *stack_buf = static_cast<StackType_t*>(heap_caps_malloc(stack_bytes, MALLOC_CAP_SPIRAM));
        if (*stack_buf == nullptr) return nullptr;
    }
    return xTaskCreateStaticPinnedToCore(task_body, name, stack_bytes, arg, 1, *stack_buf, tcb, core);
}

void ApplyCaCertBundle(WiFiClientSecure& client) {
    client.setCACertBundle(x509_crt_imported_bundle_bin_start,
                            x509_crt_imported_bundle_bin_end - x509_crt_imported_bundle_bin_start);
}

// Lexicographic/numeric compare of "x.y.z" version strings. Good enough for this
// project's own tagged releases; not a general semver range comparator.
int CompareVersions(const char* a, const char* b) {
    int a_parts[3] = {0, 0, 0};
    int b_parts[3] = {0, 0, 0};
    sscanf(a, "%d.%d.%d", &a_parts[0], &a_parts[1], &a_parts[2]);
    sscanf(b, "%d.%d.%d", &b_parts[0], &b_parts[1], &b_parts[2]);
    for (int i = 0; i < 3; ++i) {
        if (a_parts[i] != b_parts[i]) return a_parts[i] < b_parts[i] ? -1 : 1;
    }
    return 0;
}

// Bounds every blocking phase of the fetch explicitly, rather than relying on whatever
// HTTPClient/WiFiClientSecure default to — those defaults aren't guaranteed tight enough
// on their own (this is what makes FetchManifest's own wait below boundable at all).
constexpr uint32_t kFetchTimeoutSeconds = 15;

bool FetchManifestBlocking(const char* url, Manifest& out) {
    WiFiClientSecure client;
    ApplyCaCertBundle(client);
    client.setHandshakeTimeout(kFetchTimeoutSeconds);

    HTTPClient http;
    http.setConnectTimeout(kFetchTimeoutSeconds * 1000);
    http.setTimeout(kFetchTimeoutSeconds * 1000);
    if (!http.begin(client, url)) return false;

    int status = http.GET();
    if (status != HTTP_CODE_OK) {
        util::LogWarn(kTag, "manifest fetch failed");
        http.end();
        return false;
    }

    String body = http.getString();
    http.end();

    JsonDocument doc;
    if (deserializeJson(doc, body)) {
        util::LogWarn(kTag, "manifest JSON parse error");
        return false;
    }

    return ParseManifestJson(doc, out);
}

// Heap-allocated and refcounted rather than living on FetchManifest's own stack frame:
// its wait below is bounded (see kFetchTimeoutSeconds), so a caller that gives up must be
// able to walk away while the worker task is still running and still writing into this —
// a stack frame that already returned would make that a use-after-return. Whichever side
// (the worker finishing, or the caller timing out) drops the last reference is the one
// that actually frees it; see Release() below. A genuine hang past the worker's own
// client-level timeouts would leak one ~300-byte block, not corrupt anything.
struct FetchManifestTaskArgs {
    char url[160];
    Manifest out{};
    bool success = false;
    SemaphoreHandle_t done = nullptr;
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    int refcount = 2; // the worker task and FetchManifest's own caller
};

void ReleaseFetchManifestTaskArgs(FetchManifestTaskArgs* args) {
    portENTER_CRITICAL(&args->mux);
    int remaining = --args->refcount;
    portEXIT_CRITICAL(&args->mux);
    if (remaining == 0) {
        vSemaphoreDelete(args->done);
        delete args;
    }
}

void FetchManifestTaskBody(void* arg) {
    auto* args = static_cast<FetchManifestTaskArgs*>(arg);
    args->success = FetchManifestBlocking(args->url, args->out);
    xSemaphoreGive(args->done);
    ReleaseFetchManifestTaskArgs(args);
    vTaskDelete(nullptr);
}

// The TLS handshake (mbedTLS certificate-chain verification, RSA/ECC math) is
// CPU-bound for long enough, under a weak WiFi link's retries, to starve core 0's own
// watchdog-monitored idle task — reproduced live (task_wdt reset, twice in a row, right
// after pressing "Auf Update prüfen"). Unlike InstallTaskBody (which already yields
// between downloaded chunks — see its own comment — but stays pinned to core 0 for the
// flash-write side), this fetch has no chunks to yield between: the handshake itself is
// one unbroken blocking call. Moving it to core 1 sidesteps the problem entirely, since
// this project's sdkconfig only watches core 0's idle task
// (CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1 is not set) — the calling task just blocks on
// a semaphore, which is a genuine FreeRTOS wait and doesn't itself risk starving anything.
bool FetchManifest(const char* url, Manifest& out, void (*on_wait_tick)()) {
    auto* args = new FetchManifestTaskArgs();
    strlcpy(args->url, url, sizeof(args->url));
    args->done = xSemaphoreCreateBinary();
    if (args->done == nullptr) {
        delete args;
        return false;
    }

    static StackType_t* s_manifest_stack = nullptr;
    static StaticTask_t s_manifest_tcb;
    if (CreateOneShotTaskWithPsramStack(FetchManifestTaskBody, "ota_check", args, 1, &s_manifest_stack,
                                         &s_manifest_tcb, 12288) == nullptr) {
        vSemaphoreDelete(args->done);
        delete args;
        return false;
    }

    // The worker's three blocking phases (TCP connect, TLS handshake, GET/response read —
    // see FetchManifestBlocking) each get their own kFetchTimeoutSeconds cap but run
    // sequentially, so the worker can legitimately take their full sum on a slow link, not
    // just one kFetchTimeoutSeconds (pr_agent caught this: the wait here used to cover
    // only one phase, so a legitimately-slow-but-still-succeeding fetch could get reported
    // as "timed out" while the worker kept running — and a user retrying in response would
    // start a second TLS context alongside the still-live first one). ×3 for the phases,
    // plus a comfortable margin past that, so this expiring at all means something inside
    // the TLS stack itself hung past its own timeout setting.
    // Polled in short slices (rather than one long xSemaphoreTake) so on_wait_tick gets a
    // chance to run throughout — net_task.cpp passes its own openwb::mqtt::Loop here, since
    // this wait would otherwise starve MQTT's keepalive for the same minutes-long stretch.
    uint32_t wait_start_ms = millis();
    constexpr uint32_t kWaitBudgetMs = (kFetchTimeoutSeconds * 3 + 15) * 1000UL;
    bool got_result = false;
    while (millis() - wait_start_ms < kWaitBudgetMs) {
        if (xSemaphoreTake(args->done, pdMS_TO_TICKS(100)) == pdTRUE) {
            got_result = true;
            break;
        }
        if (on_wait_tick) on_wait_tick();
    }
    bool success = false;
    if (got_result) {
        success = args->success;
        out = args->out;
    } else {
        util::LogWarn(kTag, "manifest fetch task timed out");
    }
    ReleaseFetchManifestTaskArgs(args);
    return success;
}

// Runs CheckForUpdate() itself on its own task — see StartUpdateCheck(). g_check_mux
// guards g_last_check_result/g_check_in_progress: this task, the caller claiming the
// flag, and a poller reading the result all run on different tasks (possibly different
// cores), so a plain bool/struct read-modify-write could race.
void UpdateCheckTaskBody(void* /*param*/) {
    UpdateCheckResult result = CheckForUpdate(/*auto_triggered=*/false);
    portENTER_CRITICAL(&g_check_mux);
    g_last_check_result = result;
    g_check_in_progress = false;
    portEXIT_CRITICAL(&g_check_mux);
    vTaskDelete(nullptr);
}

bool HexToBytes(const char* hex, uint8_t* out, size_t out_len) {
    if (strlen(hex) != out_len * 2) return false;
    for (size_t i = 0; i < out_len; ++i) {
        unsigned int byte;
        if (sscanf(hex + i * 2, "%2x", &byte) != 1) return false;
        out[i] = static_cast<uint8_t>(byte);
    }
    return true;
}

} // namespace

UpdateCheckResult CheckForUpdate(bool auto_triggered, void (*on_wait_tick)()) {
    UpdateCheckResult result;
    strlcpy(result.current_version, FW_VERSION, sizeof(result.current_version));

    if (auto_triggered && !ShouldAttemptAutomaticInstall()) {
        strlcpy(result.message, "übersprungen: Ladevorgang aktiv oder kürzlich berührt", sizeof(result.message));
        return result;
    }

    const config::AppConfig& cfg = config::Store().Get();
    Manifest manifest;
    if (!FetchManifest(cfg.ota_manifest_url, manifest, on_wait_tick)) {
        strlcpy(result.message, "Manifest konnte nicht abgerufen werden", sizeof(result.message));
        return result;
    }

    g_last_manifest = manifest;
    g_have_manifest = true;

    result.success = true;
    strlcpy(result.latest_version, manifest.latest_version, sizeof(result.latest_version));
    result.update_available = CompareVersions(manifest.latest_version, FW_VERSION) > 0;
    g_update_available = result.update_available;
    return result;
}

void StartUpdateCheck() {
    // Claim the flag under the lock, not just check-then-set unlocked — two POSTs
    // landing close together (e.g. a double-tap) could otherwise both see "not running"
    // and both spawn a task.
    portENTER_CRITICAL(&g_check_mux);
    bool already_running = g_check_in_progress;
    if (!already_running) g_check_in_progress = true;
    portEXIT_CRITICAL(&g_check_mux);
    if (already_running) return;

    static StackType_t* s_check_stack = nullptr;
    static StaticTask_t s_check_tcb;
    if (CreateOneShotTaskWithPsramStack(UpdateCheckTaskBody, "ota_check_req", nullptr, 1, &s_check_stack,
                                         &s_check_tcb, 12288) == nullptr) {
        portENTER_CRITICAL(&g_check_mux);
        g_check_in_progress = false;
        // Reset fully, not just the message — otherwise a stale success/update_available
        // from an earlier real check would survive alongside this failure's message, and
        // GetLastCheckResult()'s caller only checks success before trusting the rest.
        g_last_check_result = UpdateCheckResult();
        strlcpy(g_last_check_result.message, "Prüf-Task konnte nicht gestartet werden",
                sizeof(g_last_check_result.message));
        portEXIT_CRITICAL(&g_check_mux);
    }
}

bool IsUpdateCheckInProgress() {
    portENTER_CRITICAL(&g_check_mux);
    bool in_progress = g_check_in_progress;
    portEXIT_CRITICAL(&g_check_mux);
    return in_progress;
}

UpdateCheckResult GetLastCheckResult() {
    portENTER_CRITICAL(&g_check_mux);
    UpdateCheckResult result = g_last_check_result;
    portEXIT_CRITICAL(&g_check_mux);
    return result;
}

// Downloads one artifact (app binary or filesystem image), verifies its sha256 and
// Ed25519 signature against the actual downloaded bytes, and flashes it via `command`/
// `label` (see Update::begin()). `baseline`/`total` let the caller report progress
// across more than one artifact in a single 0-100 scale (see InstallTaskBody). Returns
// false and fills `error` on any failure; never calls Update.end(true) on a verification
// failure, so a bad download can't leave a partially-written partition marked bootable.
bool DownloadVerifyAndFlash(const char* url, const char* sha256_hex, const char* signature_hex, int command,
                             const char* label, uint32_t baseline, uint32_t total, char* error,
                             size_t error_size) {
    WiFiClientSecure client;
    ApplyCaCertBundle(client);

    HTTPClient http;
    if (!http.begin(client, url)) {
        strlcpy(error, "Download konnte nicht gestartet werden", error_size);
        return false;
    }

    int status = http.GET();
    if (status != HTTP_CODE_OK) {
        http.end();
        strlcpy(error, "HTTP-Fehler beim Download", error_size);
        return false;
    }

    int content_length = http.getSize();
    if (!Update.begin(content_length > 0 ? content_length : UPDATE_SIZE_UNKNOWN, command, -1, LOW, label)) {
        http.end();
        strlcpy(error, "nicht genug Platz auf der Zielpartition", error_size);
        return false;
    }

    uint8_t expected_sha256[32];
    bool have_expected_hash = HexToBytes(sha256_hex, expected_sha256, 32);
    if (!have_expected_hash) {
        util::LogWarn(kTag, "manifest sha256 missing/malformed — signature check below still applies");
    }

    uint8_t expected_signature[64];
    bool have_expected_signature = HexToBytes(signature_hex, expected_signature, 64);
    if (!have_expected_signature) {
        // Refused outright, not just logged — otherwise signing could be bypassed by
        // simply omitting the field.
        http.end();
        Update.abort();
        strlcpy(error, "Manifest enthält keine gültige Signatur", error_size);
        return false;
    }

    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, /*is224=*/0);

    auto* stream = http.getStreamPtr(); // type name differs across arduino-esp32 versions
    uint8_t buf[4096];
    int written_total = 0;

    while (http.connected() && (content_length < 0 || written_total < content_length)) {
        size_t available = stream->available();
        if (available == 0) {
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        size_t chunk = std::min(available, sizeof(buf));
        size_t read_bytes = stream->readBytes(buf, chunk);
        if (read_bytes == 0) break;

        size_t written = Update.write(buf, read_bytes);
        if (written != read_bytes) {
            Update.abort();
            http.end();
            mbedtls_sha256_free(&sha_ctx);
            strlcpy(error, "Flash-Schreibfehler beim Download", error_size);
            return false;
        }
        mbedtls_sha256_update(&sha_ctx, buf, read_bytes);
        written_total += read_bytes;

        if (total > 0) {
            g_install_progress = static_cast<int>(((baseline + written_total) * 100) / total);
        }
        // This task's own stand-in for yielding during a tight run of back-to-back
        // available chunks, which could otherwise starve this task's watchdog feeding
        // (see InstallTaskBody's own comment — running off the caller's task already
        // solved the UI/web-server-blocking half of that problem).
        taskYIELD();
    }
    http.end();

    uint8_t actual_sha256[32];
    mbedtls_sha256_finish(&sha_ctx, actual_sha256);
    mbedtls_sha256_free(&sha_ctx);

    // Checked separately from the signature below for a clearer error on plain corruption.
    bool hash_ok = !have_expected_hash || (memcmp(actual_sha256, expected_sha256, 32) == 0);
    if (!hash_ok) {
        Update.abort();
        strlcpy(error, "sha256 stimmt nicht überein", error_size);
        return false;
    }

    // Verified against the actual downloaded digest, not the manifest's own claimed
    // sha256 — catches a tampered binary even if that field was forged to match it.
    bool signature_ok =
        ed25519_verify(expected_signature, actual_sha256, sizeof(actual_sha256), kOtaSigningPublicKey) != 0;
    if (!signature_ok) {
        Update.abort();
        strlcpy(error, "Signaturprüfung fehlgeschlagen", error_size);
        return false;
    }

    if (!Update.end(true)) {
        strlcpy(error, "Flash-Schreibvorgang wurde nicht korrekt abgeschlossen", error_size);
        return false;
    }
    return true;
}

// Runs on its own dedicated task (see StartInstall) — never on the caller's task.
// Downloading ~1.6MB and writing it to flash takes anywhere from several seconds to
// over a minute depending on WiFi throughput; running that inline on the calling task
// (the UI task for an on-device install, the web server's request-handling task for a
// web-triggered one) blocked rendering/networking for the whole operation and, worse,
// left a real window where a reset before Update.end() committed the new boot partition
// would silently leave the device on its old firmware with no error shown — the
// confirmed cause of a report where neither of two prior releases ever actually landed
// despite "Installation läuft" being shown.
void InstallTaskBody(void* /*param*/) {
    auto fail = [](const char* reason) {
        strlcpy(g_install_failure_reason, reason, sizeof(g_install_failure_reason));
        util::LogError(kTag, reason);
        g_install_progress = -1;
        g_install_in_progress = false;
        vTaskDelete(nullptr); // unreachable past this point
    };

    bool have_filesystem = g_last_manifest.filesystem_url[0] != '\0';
    uint32_t total_bytes = g_last_manifest.firmware_size_bytes +
                            (have_filesystem ? g_last_manifest.filesystem_size_bytes : 0);
    g_install_progress = 0;

    char error[96] = "";
    if (!DownloadVerifyAndFlash(g_last_manifest.firmware_url, g_last_manifest.firmware_sha256,
                                 g_last_manifest.firmware_signature, U_FLASH, nullptr,
                                 /*baseline=*/0, total_bytes, error, sizeof(error))) {
        fail(error);
        return;
    }

    // Best-effort, not fatal: the app partition is already flashed and verified at this
    // point, so the device will still boot and function (MQTT, display, touch) even if
    // the web UI's static assets end up stale — better than refusing a working firmware
    // update over a filesystem-image problem. Without this step at all, though, an OTA
    // update would *never* update the web UI (see ota_manifest.h's header comment).
    if (have_filesystem) {
        // Unmounted first: writing raw partition bytes underneath an actively-mounted
        // LittleFS (the web server reads from it on every request) risks a corrupted
        // read mid-write; nothing remounts it since this always ends in a reboot anyway.
        LittleFS.end();
        if (!DownloadVerifyAndFlash(g_last_manifest.filesystem_url, g_last_manifest.filesystem_sha256,
                                     g_last_manifest.filesystem_signature, U_SPIFFS, "littlefs",
                                     g_last_manifest.firmware_size_bytes, total_bytes, error, sizeof(error))) {
            util::LogWarn(kTag, "filesystem image update failed, continuing with new firmware anyway");
            util::LogWarn(kTag, error);
        }
    }

    g_install_progress = 100;
    util::LogInfo(kTag, "install verified and flashed, restarting");
    delay(500);
    ESP.restart();
    // unreachable
}

InstallResult StartInstall(bool force) {
    InstallResult result;

    // StartInstall can be reached from the UI task, the web-config server, and an
    // automatic net_task check; without this guard two concurrent calls could both
    // reach Update.begin()/write()/end() against the same OTA partition.
    if (g_install_in_progress) {
        strlcpy(result.reason, "Installation läuft bereits", sizeof(result.reason));
        return result;
    }

    if (!g_have_manifest) {
        strlcpy(result.reason, "noch kein Manifest abgerufen; zuerst auf Update prüfen", sizeof(result.reason));
        return result;
    }
    if (CompareVersions(FW_VERSION, g_last_manifest.min_supported_version) < 0) {
        strlcpy(result.reason, "Firmware zu alt für dieses Update; bitte manuell per USB neu flashen",
                sizeof(result.reason));
        return result;
    }
    // Intentionally NOT ShouldAttemptAutomaticInstall() here — that also refuses within
    // ~5 minutes of any touch, which is exactly what just happened to reach this button
    // (tapping "Installieren" is itself a touch). That idle check only makes sense for
    // the automatic background check in net_task.cpp, not for an explicit manual
    // install — using it here meant a manual install always reported "charging_active"
    // on the first attempt even with nothing charging, forcing the force-confirm path
    // every single time.
    if (!force && state::State().AnyChargepointCharging()) {
        strlcpy(result.reason, "charging_active", sizeof(result.reason));
        return result;
    }

    g_install_failure_reason[0] = '\0';
    g_install_progress = 0;
    g_install_in_progress = true;

    static StackType_t* s_install_stack = nullptr;
    static StaticTask_t s_install_tcb;
    TaskHandle_t created = CreateOneShotTaskWithPsramStack(InstallTaskBody, "ota_install", nullptr, 0,
                                                            &s_install_stack, &s_install_tcb, 12288);
    if (created == nullptr) {
        g_install_in_progress = false;
        g_install_progress = -1;
        strlcpy(result.reason, "Installations-Task konnte nicht gestartet werden", sizeof(result.reason));
        return result;
    }

    result.started = true;
    return result;
}

int InstallProgressPercent() { return g_install_progress; }

const char* InstallFailureReason() { return g_install_failure_reason; }

bool IsUpdateAvailable() { return g_update_available; }

void MarkAppValidAfterSuccessfulBoot() {
    static bool already_marked = false;
    if (already_marked) return;

    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        already_marked = true;
        util::LogInfo(kTag, "app marked valid, rollback cancelled");
    } else {
        util::LogWarn(kTag, "failed to mark app valid");
    }
}

namespace {
const char* OtaImgStateToString(esp_ota_img_states_t state) {
    switch (state) {
    case ESP_OTA_IMG_NEW: return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending_verify";
    case ESP_OTA_IMG_VALID: return "valid";
    case ESP_OTA_IMG_INVALID: return "invalid";
    case ESP_OTA_IMG_ABORTED: return "aborted";
    case ESP_OTA_IMG_UNDEFINED: return "undefined";
    default: return "unknown";
    }
}
} // namespace

OtaPartitionDiag GetOtaPartitionDiag() {
    OtaPartitionDiag diag;

    const esp_partition_t* running = esp_ota_get_running_partition();
    if (running != nullptr) {
        strlcpy(diag.running_label, running->label, sizeof(diag.running_label));
        esp_ota_img_states_t state;
        if (esp_ota_get_state_partition(running, &state) == ESP_OK) {
            strlcpy(diag.running_state, OtaImgStateToString(state), sizeof(diag.running_state));
        }
        esp_app_desc_t desc;
        if (esp_ota_get_partition_description(running, &desc) == ESP_OK) {
            // %.16s, not %s: desc.date/time are char[16], not guaranteed NUL-terminated by
            // the struct's own contract if a descriptor is ever corrupted — the precision
            // bounds the read to the field's actual size regardless.
            snprintf(diag.running_build_date, sizeof(diag.running_build_date), "%.16s %.16s", desc.date, desc.time);
        }
    }

    // Partition-table lookup only (no flash content read), so this part is safe to do
    // even during an active install — only the content reads below need to be skipped then.
    const esp_partition_t* other = esp_ota_get_next_update_partition(nullptr);
    if (other != nullptr && (running == nullptr || other->address != running->address)) {
        diag.other_present = true;
        strlcpy(diag.other_label, other->label, sizeof(diag.other_label));

        // Skipped during an active install: that's the one time this partition's contents
        // are actually being erased/rewritten on another task, and a descriptor read
        // caught mid-write could pass the magic-word check against a partial header and
        // falsely report a half-flashed slot as a valid image. Note this is still only a
        // header check, not a full content/CRC verification — esp_ota_ops.h's own flashing
        // path (not this diagnostic) is what actually guarantees a bad image won't boot.
        if (!g_install_in_progress) {
            // other_inspected reflects whether the descriptor READ succeeded, not whether
            // its magic word matched — otherwise a transient flash read error looks
            // identical to a genuinely empty/invalid slot in the diagnostics.
            esp_app_desc_t desc;
            bool magic_ok = false;
            if (esp_ota_get_partition_description(other, &desc) == ESP_OK) {
                diag.other_inspected = true;
                magic_ok = desc.magic_word == ESP_APP_DESC_MAGIC_WORD;
                if (magic_ok) {
                    snprintf(diag.other_build_date, sizeof(diag.other_build_date), "%.16s %.16s", desc.date, desc.time);
                }
            }

            esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
            bool have_state = esp_ota_get_state_partition(other, &state) == ESP_OK;
            if (have_state) {
                strlcpy(diag.other_state, OtaImgStateToString(state), sizeof(diag.other_state));
            }

            // A descriptor header surviving doesn't mean the bootloader will actually
            // accept this slot — a previously-flashed image that failed verification or
            // got rolled back keeps its (still intact) descriptor but is marked
            // INVALID/ABORTED, and would never actually be booted. All three checks have
            // to pass for "bootable" to mean what it says — failing closed (not "assume
            // fine") if the state lookup itself didn't succeed, since an unreadable state
            // is itself not something to call bootable.
            diag.other_image_valid =
                magic_ok && have_state && state != ESP_OTA_IMG_INVALID && state != ESP_OTA_IMG_ABORTED;
        }
    }

    return diag;
}

} // namespace ota
