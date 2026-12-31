#include "net_task.h"

#include <Arduino.h>
#include <WiFi.h>

#include "config/config_store.h"
#include "ota/ota_gate.h"
#include "ota/ota_manager.h"
#include "openwb/openwb_mqtt.h"
#include "state/app_state.h"
#include "time_sync.h"
#include "util/logging.h"
#include "web/web_server.h"
#include "wifi_manager.h"

namespace net {
namespace {

constexpr char kTag[] = "net_task";

QueueHandle_t g_command_queue = nullptr;
QueueHandle_t g_result_queue = nullptr;
TaskHandle_t g_task_handle = nullptr;

// See AppState::SetPendingBrightnessSave — lands the NVS commit (which briefly halts
// both cores, not just this one) well after the user's finger has left the slider.
constexpr uint32_t kBrightnessSaveDebounceMs = 1500;

// How long a newly-installed image runs before MarkAppValidAfterSuccessfulBoot() is
// even considered, beyond just MQTT connecting — MQTT alone connects within ~2 seconds
// of boot, which is nowhere near long enough to catch a crash that takes longer than
// that to manifest (confirmed: a real backlight-PWM regression watchdog-reset this
// project's own hardware anywhere from ~2 to ~22+ seconds into boot, well after MQTT
// had already connected and this code had already cancelled the rollback). Holding off
// this long gives the ESP-IDF bootloader's own pending-verify-image protection — which
// automatically reverts to the previous slot if the chip resets again before this is
// ever called — a real window to catch a crash-looping update, instead of this code
// disarming that protection within the first couple of seconds regardless.
constexpr uint32_t kMinUptimeBeforeMarkValidMs = 60000;
// How long the UI task's heartbeat may go without actually advancing before it no longer
// counts as "alive" — catches a hung (not crashed) UI task, which a watchdog reset and
// MQTT connecting both say nothing about. This is about observed progress, not raw
// recency: see last_ui_heartbeat_change_ms's own comment for why a task that ticked once
// and then froze could otherwise still look "fresh" to a single point-in-time check.
// Several multiples of LvglTask's own 5ms tick interval, not razor-thin, since this is
// sampled on net_task's own loop cadence, not synchronized with the UI task's.
constexpr uint32_t kUiHeartbeatFreshnessMs = 2000;

// MQTT writes are fire-and-forget; the only failure detectable here is no broker connection.
state::CommandResult ExecuteCommand(const CommandRequest& req) {
    state::CommandResult result;
    result.chargepoint_id = req.chargepoint_id;

    if (!openwb::mqtt::IsConnected()) {
        result.success = false;
        strlcpy(result.message, "MQTT nicht verbunden", sizeof(result.message));
        return result;
    }

    switch (req.type) {
        case CommandType::kSetChargemode:
            openwb::mqtt::SetChargemode(req.chargepoint_id, req.mode);
            break;
        case CommandType::kSetChargecurrent:
            openwb::mqtt::SetChargecurrent(req.chargepoint_id, req.amps);
            break;
        case CommandType::kSetChargepointLock:
            openwb::mqtt::SetChargepointLock(req.chargepoint_id, req.locked);
            break;
        case CommandType::kSetInstantLimitType:
            openwb::mqtt::SetInstantLimitType(req.chargepoint_id, req.limit_type);
            break;
        case CommandType::kSetInstantLimitSoc:
            openwb::mqtt::SetInstantLimitSoc(req.chargepoint_id, req.value);
            break;
        case CommandType::kSetInstantLimitAmount:
            openwb::mqtt::SetInstantLimitAmount(req.chargepoint_id, req.value);
            break;
        case CommandType::kSetPvLimitType:
            openwb::mqtt::SetPvLimitType(req.chargepoint_id, req.limit_type);
            break;
        case CommandType::kSetPvLimitSoc:
            openwb::mqtt::SetPvLimitSoc(req.chargepoint_id, req.value);
            break;
        case CommandType::kSetPvLimitAmount:
            openwb::mqtt::SetPvLimitAmount(req.chargepoint_id, req.value);
            break;
        case CommandType::kSetMaxPriceEco:
            openwb::mqtt::SetMaxPriceEcoCt(req.chargepoint_id, req.value);
            break;
        case CommandType::kRequestDailyLog:
            openwb::mqtt::RequestDailyLog(req.date_yyyymmdd);
            break;
    }
    result.success = true;
    return result;
}

void NetTask(void* /*param*/) {
    net::Provision(); // blocks until provisioned on first boot
#ifdef ARDUINO_ESP32P4_DEV
    // Investigating this board's weak link (RSSI measured ~8dB worse than the
    // 4848S040C's native radio, same spot, same AP — see openwb_mqtt.cpp's Connect()
    // comment on the MQTT reconnect storms that RSSI drives) — esp_wifi_set_max_tx_power
    // is one of the calls esp_wifi_remote transparently proxies to the ESP32-C6 over
    // ESP-Hosted (WiFiGenericClass::setTxPower calls it directly; no board-specific RPC
    // needed here). Request the C6's own maximum rather than trust whatever its default
    // happens to be. Note this only affects our *transmit* power (uplink) — it cannot
    // improve the RSSI we measure, which is how well we hear the AP (downlink, governed
    // by the AP's own TX power and the C6's antenna/receiver) — but weak uplink ACKs
    // reaching the AP could independently be contributing to the same drops, so it's
    // worth ruling out even though it won't move the RSSI number itself.
    //
    // Tried moving this (and setSleep below) to before Provision()'s first connection
    // attempt, hoping to speed up that slowest/least-reliable connect too — reproduced
    // live that doing so broke autoConnect() outright ("AutoConnect: FAILED for 5520 ms",
    // falling back to the setup portal) instead of just speeding it up. Left here, after
    // Provision() returns, where it's proven stable all along.
    WiFi.setTxPower(WIFI_POWER_19_5dBm);

    // Modem-sleep power save (the default) lets the C6 doze its radio between DTIM
    // beacons and only wake to drain buffered frames — on a plain WiFi radio that's a
    // few tens of ms of added latency, but relayed over ESP-Hosted's SDIO link to the P4
    // it stacks with that link's own scheduling jitter, plausibly turning what would be a
    // brief stall into the multi-second command round-trips observed (chargemode taps
    // taking 8-10s to show an effect). This doesn't change RSSI/range, only how promptly
    // the radio is listening — worth it here since this board is always mains-powered.
    WiFi.setSleep(false);
#endif
    state::State().SetIpAddress(WiFi.localIP().toString().c_str());
    state::State().SetNetworkReady(true); // tells the UI task to leave the boot screen

    // Registered only after Provision() returns — the portal's own AP-mode churn during
    // first-boot setup isn't a real "WiFi dropped" event and would otherwise inflate this.
    WiFi.onEvent([](WiFiEvent_t) { state::State().IncrementWifiDisconnectCount(); },
                 ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

    time_sync::Init();
    web::InitServer();
    openwb::mqtt::Init();

    uint32_t last_ota_check_ms = 0;
    bool app_marked_valid = false;
    // Tracks whether the UI task's heartbeat is actually ADVANCING, not just whether its
    // last-seen value happens to be recent — see kUiHeartbeatFreshnessMs's own comment
    // for why a single point-in-time "is it fresh" snapshot can't tell a live task from
    // one that hung right after its last tick (this loop could easily sample within that
    // same freshness window and see a falsely-reassuring "fresh" value). Updated every
    // iteration below, independent of whether a mark-valid attempt happens this cycle, so
    // by the time kMinUptimeBeforeMarkValidMs elapses there's already a real history of
    // genuine progress (or the lack of it) to check, not a single first-ever sample.
    uint32_t last_seen_ui_heartbeat_ms = 0;
    uint32_t last_ui_heartbeat_change_ms = 0;

    for (;;) {
        const config::AppConfig& cfg = config::Store().Get();

        openwb::mqtt::Loop();

        // Sampled after the call above, not before: openwb::mqtt::Loop() can block for
        // real time during a reconnect attempt, and using a `now` captured before that
        // block to judge the UI heartbeat's freshness would be comparing it against a
        // clock that's already stale by however long the block took.
        uint32_t now = millis();

        uint32_t ui_heartbeat = state::State().LastUiHeartbeatMillis();
        if (ui_heartbeat != last_seen_ui_heartbeat_ms) {
            last_seen_ui_heartbeat_ms = ui_heartbeat;
            last_ui_heartbeat_change_ms = now;
        }

        // The UI task can't call openwb::mqtt::IsConnected() directly (ESP-only).
        state::State().SetMqttConnected(openwb::mqtt::IsConnected());

#ifdef ARDUINO_ESP32P4_DEV
        // Confirmed upstream ESP-Hosted bug (espressif/esp-hosted-mcu#197 and related): the
        // SDIO transport can wedge while the socket still reports connected, with no API to
        // detect that from here — a reboot is the only thing reporters confirm clears it.
        constexpr uint32_t kLinkWedgeRestartMs = 90000;
        if (openwb::mqtt::IsConnected() && openwb::mqtt::MillisSinceLastMessage() > kLinkWedgeRestartMs) {
            util::LogError(kTag, "link wedge watchdog: no MQTT data in 90s, restarting");
            ESP.restart();
        }
#endif

        // Confirms the boot is healthy, cancelling the bootloader's pending rollback —
        // gated on more than just "MQTT connected" (see kMinUptimeBeforeMarkValidMs's own
        // comment for why that alone isn't enough): a minimum uptime, so a crash that
        // takes longer than MQTT's ~2-second connect time still gets a real chance to
        // fail before this runs, and real, observed progress from the UI task's
        // heartbeat (not just a recent-looking value), so a hung — not necessarily
        // crashed — renderer doesn't get silently counted as a healthy boot either.
        if (!app_marked_valid && openwb::mqtt::IsConnected() && now >= kMinUptimeBeforeMarkValidMs &&
            now - last_ui_heartbeat_change_ms < kUiHeartbeatFreshnessMs) {
            ota::MarkAppValidAfterSuccessfulBoot();
            app_marked_valid = true;
        }

        if (cfg.ota_auto_check && now - last_ota_check_ms >= cfg.ota_check_interval_s * 1000UL) {
            if (ota::ShouldAttemptAutomaticInstall()) {
                ota::UpdateCheckResult check = ota::CheckForUpdate(/*auto_triggered=*/true, openwb::mqtt::Loop);
                // Re-read, not the `cfg` snapshot from the top of this loop iteration: the
                // check above is a real network round-trip (seconds), long enough for
                // someone to have just turned auto-install off from the web UI — using the
                // stale snapshot here would install anyway, against what they just asked.
                // Re-checked here, not just before the check above: StartInstall()
                // itself only re-checks charging state (correct for a manual install,
                // where tapping "install" is itself a touch — see its own comment), not
                // touch recency, so a touch during the check's network round-trip
                // wouldn't otherwise block an automatic install as the UI/docs promise.
                if (config::Store().Get().ota_auto_install && check.success && check.update_available &&
                    ota::ShouldAttemptAutomaticInstall()) {
                    ota::StartInstall(/*force=*/false);
                }
            }
            last_ota_check_ms = now;
        }

        CommandRequest req;
        if (xQueueReceive(g_command_queue, &req, 0) == pdTRUE) {
            state::CommandResult result = ExecuteCommand(req);
            xQueueSend(g_result_queue, &result, 0);
        }

        // Taking the pending flag and applying it both happen under ConfigStore's own
        // lock (see RunLocked's own comment) so this can't interleave with a web
        // settings save's "persist, then cancel the pending flag" — whichever of the two
        // acquires this lock first runs to completion (including, for the web side, its
        // own cancel call) before the other can even check the flag.
        config::Store().RunLocked([&] {
            uint8_t pending_brightness;
            if (state::State().TryTakePendingBrightnessSave(now, kBrightnessSaveDebounceMs,
                                                              &pending_brightness)) {
                config::Store().Update([pending_brightness](config::AppConfig& c) {
                    c.brightness_pct = pending_brightness;
                });
            }
        });

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

// Deletes and nulls out whichever of the two queues actually got created, called on
// every Init() failure path below. Without this, a queue that was created but then never
// fed by a running NetTask would leave EnqueueCommand()'s own null-check passing - it
// would accept a command into a queue nothing will ever drain, reporting success for a
// request that's actually silently lost - and the FreeRTOS allocation behind it would sit
// reserved out of the heap for the rest of boot either way.
void CleanUpQueues() {
    if (g_command_queue != nullptr) {
        vQueueDelete(g_command_queue);
        g_command_queue = nullptr;
    }
    if (g_result_queue != nullptr) {
        vQueueDelete(g_result_queue);
        g_result_queue = nullptr;
    }
}

} // namespace

void Init() {
    g_command_queue = xQueueCreate(8, sizeof(CommandRequest));
    g_result_queue = xQueueCreate(8, sizeof(state::CommandResult));
    if (g_command_queue == nullptr || g_result_queue == nullptr) {
        // NetTask's own loop body calls xQueueReceive/xQueueSend on these unconditionally
        // with no null check, which is undefined behavior on a null handle - so the task
        // must not start at all if either queue failed, rather than starting and
        // immediately hitting that.
        util::LogError(kTag, "command/result queue creation failed (out of memory?), net task not started");
        CleanUpQueues();
        return;
    }

    if (xTaskCreatePinnedToCore(NetTask, "net", 8192, nullptr, 1, &g_task_handle, 0) != pdPASS) {
        util::LogError(kTag, "net task creation failed (out of memory?)");
        CleanUpQueues();
    }
}

bool EnqueueCommand(const CommandRequest& request) {
    if (g_command_queue == nullptr) return false;
    return xQueueSend(g_command_queue, &request, 0) == pdTRUE;
}

bool TryGetCommandResult(state::CommandResult& out_result) {
    if (g_result_queue == nullptr) return false;
    return xQueueReceive(g_result_queue, &out_result, 0) == pdTRUE;
}

} // namespace net
