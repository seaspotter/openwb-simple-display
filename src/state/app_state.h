// Shared model between the net task (writer) and the UI task (reader).
#pragma once

#include <cstddef>
#include <cstdint>

#ifndef UNIT_TEST
#include <freertos/FreeRTOS.h>
#endif

#include "openwb/openwb_models.h"

namespace state {

#ifdef UNIT_TEST
using PortMux = int; // no FreeRTOS on host builds; the lock degrades to a no-op
#else
using PortMux = portMUX_TYPE;
#endif

// Result of the most recent touch-triggered command, polled by the UI via a queue.
struct CommandResult {
    uint8_t chargepoint_id = 0;
    bool success = false;
    char message[96] = "";
};

class AppState {
public:
    void SetChargepointStatus(uint8_t index, const openwb::ChargepointStatus& status);
    openwb::ChargepointStatus GetChargepointStatus(uint8_t index) const;

    void SetGlobalStatus(const openwb::GlobalStatus& status);
    openwb::GlobalStatus GetGlobalStatus() const;

    void NoteTouch(uint32_t now_ms);
    uint32_t LastTouchMillis() const;

    // Written by the UI task (lvgl_port.cpp's LvglTask) once per render tick — read by
    // the net task to confirm the UI task is actually alive and ticking before cancelling
    // the bootloader's pending rollback (see ota_manager.cpp's MarkAppValidAfterSuccessfulBoot
    // and net_task.cpp's own comment on why MQTT connecting alone was never enough: a
    // display that's rendered fine the whole time, but whose backlight hardware simply
    // never turns on, is not something this (or any other software-only) heartbeat can
    // catch — that failure mode needs its own, separate class of fix. What this DOES catch
    // is a genuinely hung or crashed UI task, which MQTT connecting says nothing about.
    void NoteUiHeartbeat(uint32_t now_ms);
    uint32_t LastUiHeartbeatMillis() const;

    // Gates automatic OTA installs.
    bool AnyChargepointCharging() const;

    void SetMqttConnected(bool connected);
    bool IsMqttConnected() const;

    // Counts ARDUINO_EVENT_WIFI_STA_DISCONNECTED since boot (net_task.cpp registers the
    // listener once station mode is actually up, so AP-mode/portal churn during first-boot
    // provisioning never counts) — surfaced in /api/debug as a quick signal for "is this
    // unit's WiFi flaky" without needing a router's own client log.
    void IncrementWifiDisconnectCount();
    uint32_t GetWifiDisconnectCount() const;

    // Live mirror of lvgl_port.cpp's own dimmed/not-dimmed decision (screen_timeout_s and/or
    // the sleep schedule) — the UI task is the only thing that knows this moment-to-moment;
    // /api/debug can't recompute it without duplicating that logic.
    void SetBacklightDimmed(bool dimmed);
    bool IsBacklightDimmed() const;

    // Drives the UI task's boot -> provisioning/status screen transition (see
    // lvgl_port.cpp); written by the net task, read by the UI task.
    void SetProvisioningActive(bool active);
    bool IsProvisioningActive() const;
    void SetNetworkReady(bool ready);
    bool IsNetworkReady() const;

    // Shown alongside the mDNS hostname on first-boot setup (screen_setup_needed.cpp)
    // and the "no chargepoint data" hint (screen_status.cpp) — .local doesn't resolve on
    // every network/client, so the raw IP is a useful fallback.
    void SetIpAddress(const char* ip);
    void GetIpAddress(char* out, size_t out_size) const;

    // Lets the web UI (net task) ask the UI task to show the on-device touch-calibration
    // wizard (see screen_touch_calibration.cpp) — consume-once, like
    // TryTakePendingBrightnessSave, so a request isn't acted on twice.
    void RequestTouchCalibration();
    bool TakeTouchCalibrationRequest();

    // An NVS commit briefly halts *both* cores, not just the one that issued it — ESP32
    // disables cache access for the other core too while flash is being written, since
    // both cores fetch instructions through the same flash cache. Moving the write to
    // the net task doesn't dodge that, so this also debounces: the net task only
    // actually commits once debounce_ms has passed since the last call with no newer
    // one superseding it, landing the (still real, but now decoupled) stall well after
    // the user's finger — and usually attention — has left the slider.
    void SetPendingBrightnessSave(uint8_t percent, uint32_t now_ms);
    bool TryTakePendingBrightnessSave(uint32_t now_ms, uint32_t debounce_ms, uint8_t* out_percent);
    // Called wherever brightness is persisted by a path OTHER than this debounce (the web
    // UI's /api/config writes it immediately, synchronously) — without this, an on-device
    // slider touch from moments earlier could still be sitting in its debounce window and
    // land after the web write, overwriting it in NVS with the older on-device value.
    void CancelPendingBrightnessSave();

    static constexpr uint8_t kMaxDiscoveredChargepoints = 8;

    // Replaces the whole discovered-chargepoint list each call — openwb_mqtt.cpp keeps
    // its own working copy and pushes a full snapshot here, same pattern as
    // ChargepointStatus/GlobalStatus, rather than mutating this shared copy piecemeal.
    void SetDiscoveredChargepoints(const openwb::DiscoveredChargepoint* list, uint8_t count);
    // Copies up to min(count, max_count) entries into `out`; returns how many were copied.
    uint8_t GetDiscoveredChargepoints(openwb::DiscoveredChargepoint* out, uint8_t max_count) const;

#ifdef ARDUINO_ESP32P4_DEV
    // JC8012P4A1C-only power-history graph (screen_status.cpp's landscape layout) — the
    // fixed-size buffers below cost real RAM (~21KB) the ESP32-S3 board would never use,
    // so unlike every other landscape-only feature in this codebase (which is plain
    // runtime-gated, same binary either way), this one is compiled out entirely on that
    // board. See openwb_mqtt.cpp/openwb_graph_parse.h for where the data comes from.
    static constexpr uint16_t kLiveGraphChunkCount = 16;
    static constexpr uint16_t kLiveGraphChunkSize = 50; // matches openWB's own graphing.sh
    static constexpr uint16_t kLiveGraphCapacity = kLiveGraphChunkCount * kLiveGraphChunkSize;
    static constexpr uint16_t kDayGraphCapacity = 288; // a full day at openWB's 5-minute cadence

    // Replaces one chunk's worth of samples wholesale (chunk_index 0..kLiveGraphChunkCount-1,
    // oldest chunk first) — matches how openWB itself republishes each
    // openWB/graph/alllivevaluesJsonN topic as a full replace, not an incremental append.
    // count 0 marks the chunk as currently empty (the "-" placeholder for "not populated
    // yet"), which GetLiveGraphSamples then skips.
    void SetLiveGraphChunk(uint8_t chunk_index, const openwb::GraphSample* samples, uint8_t count);
    // Compacts all populated chunks into one oldest-to-newest run, skipping gaps. Returns
    // how many were copied (<= kLiveGraphCapacity).
    uint16_t GetLiveGraphSamples(openwb::GraphSample* out, uint16_t max_count) const;

    // Marks a getDailyLog request as in flight — IsDayGraphLoading() until
    // SetDayGraphSamples answers. No request/response correlation beyond that single-
    // in-flight assumption (see openwb_mqtt.cpp::RequestDailyLog) — the caller is
    // expected to track which date it asked for itself, same as it decides when to ask.
    void SetDayGraphRequested();
    // Whole-day replace, once the reply to a request arrives.
    void SetDayGraphSamples(const char* date_yyyymmdd, const openwb::GraphSample* samples, uint16_t count);
    uint16_t GetDayGraphSamples(openwb::GraphSample* out, uint16_t max_count) const;
    bool IsDayGraphLoading() const;
    // The date GetDayGraphSamples' current contents actually belong to ("" until the
    // first reply ever arrives) — lets the UI tell "showing today" from "showing
    // yesterday" without keeping its own separate copy of this.
    void GetDayGraphDate(char* out, size_t out_size) const;

    // Real vehicle names ("openWB/vehicle/{id}/name", retained) for the graph legend —
    // without this it falls back to generic "Fahrzeug N" labels. id matches the ev{id}-soc
    // index used throughout GraphSample/openwb_graph_parse.h directly (both are openWB's
    // own 0-based vehicle id).
    void SetVehicleName(uint8_t id, const char* name);
    // "" if never received for this id.
    void GetVehicleName(uint8_t id, char* out, size_t out_size) const;
#endif

private:
#ifdef UNIT_TEST
    mutable PortMux lock_ = 0;
#else
    mutable PortMux lock_ = portMUX_INITIALIZER_UNLOCKED;
#endif

    static constexpr uint8_t kMaxChargepoints = 6; // matches AppConfig::kMaxChargepoints
    openwb::ChargepointStatus chargepoints_[kMaxChargepoints]{};
    openwb::GlobalStatus global_{};
    uint32_t last_touch_ms_ = 0;
    uint32_t last_ui_heartbeat_ms_ = 0;
    bool mqtt_connected_ = false;
    uint32_t wifi_disconnect_count_ = 0;
    bool backlight_dimmed_ = false;
    bool provisioning_active_ = false;
    bool network_ready_ = false;
    char ip_address_[16] = "";
    bool touch_calibration_requested_ = false;
    bool brightness_save_pending_ = false;
    uint8_t pending_brightness_percent_ = 0;
    uint32_t pending_brightness_set_ms_ = 0;

    openwb::DiscoveredChargepoint discovered_chargepoints_[kMaxDiscoveredChargepoints]{};
    uint8_t discovered_chargepoint_count_ = 0;

#ifdef ARDUINO_ESP32P4_DEV
    openwb::GraphSample live_graph_[kLiveGraphCapacity]{};
    uint8_t live_graph_chunk_filled_[kLiveGraphChunkCount]{}; // how many of each chunk's 50 slots are real

    openwb::GraphSample day_graph_[kDayGraphCapacity]{};
    uint16_t day_graph_count_ = 0;
    char day_graph_date_[9] = ""; // "YYYYMMDD" the buffer above actually holds, "" until the first reply
    bool day_graph_loading_ = false;

    char vehicle_names_[openwb::GraphSample::kMaxVehicles][24]{};
#endif
};

// Process-wide instance, shared by the net task and the UI task.
AppState& State();

} // namespace state
