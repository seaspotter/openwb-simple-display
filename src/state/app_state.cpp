#include "app_state.h"

#include <cstring>

#ifdef UNIT_TEST
#define LOCK(x) ((void)(x))
#define UNLOCK(x) ((void)(x))
#else
#define LOCK(x) portENTER_CRITICAL(x)
#define UNLOCK(x) portEXIT_CRITICAL(x)
#endif

namespace state {

void AppState::SetChargepointStatus(uint8_t index, const openwb::ChargepointStatus& status) {
    if (index >= kMaxChargepoints) return;
    LOCK(&lock_);
    chargepoints_[index] = status;
    UNLOCK(&lock_);
}

openwb::ChargepointStatus AppState::GetChargepointStatus(uint8_t index) const {
    openwb::ChargepointStatus copy{};
    if (index >= kMaxChargepoints) return copy;
    LOCK(&lock_);
    copy = chargepoints_[index];
    UNLOCK(&lock_);
    return copy;
}

void AppState::SetGlobalStatus(const openwb::GlobalStatus& status) {
    LOCK(&lock_);
    global_ = status;
    UNLOCK(&lock_);
}

openwb::GlobalStatus AppState::GetGlobalStatus() const {
    LOCK(&lock_);
    openwb::GlobalStatus copy = global_;
    UNLOCK(&lock_);
    return copy;
}

void AppState::NoteTouch(uint32_t now_ms) {
    LOCK(&lock_);
    last_touch_ms_ = now_ms;
    UNLOCK(&lock_);
}

uint32_t AppState::LastTouchMillis() const {
    LOCK(&lock_);
    uint32_t copy = last_touch_ms_;
    UNLOCK(&lock_);
    return copy;
}

void AppState::NoteUiHeartbeat(uint32_t now_ms) {
    LOCK(&lock_);
    last_ui_heartbeat_ms_ = now_ms;
    UNLOCK(&lock_);
}

uint32_t AppState::LastUiHeartbeatMillis() const {
    LOCK(&lock_);
    uint32_t copy = last_ui_heartbeat_ms_;
    UNLOCK(&lock_);
    return copy;
}

void AppState::SetMqttConnected(bool connected) {
    LOCK(&lock_);
    mqtt_connected_ = connected;
    UNLOCK(&lock_);
}

bool AppState::IsMqttConnected() const {
    LOCK(&lock_);
    bool copy = mqtt_connected_;
    UNLOCK(&lock_);
    return copy;
}

void AppState::IncrementWifiDisconnectCount() {
    LOCK(&lock_);
    wifi_disconnect_count_++;
    UNLOCK(&lock_);
}

uint32_t AppState::GetWifiDisconnectCount() const {
    LOCK(&lock_);
    uint32_t copy = wifi_disconnect_count_;
    UNLOCK(&lock_);
    return copy;
}

void AppState::SetBacklightDimmed(bool dimmed) {
    LOCK(&lock_);
    backlight_dimmed_ = dimmed;
    UNLOCK(&lock_);
}

bool AppState::IsBacklightDimmed() const {
    LOCK(&lock_);
    bool copy = backlight_dimmed_;
    UNLOCK(&lock_);
    return copy;
}

void AppState::SetProvisioningActive(bool active) {
    LOCK(&lock_);
    provisioning_active_ = active;
    UNLOCK(&lock_);
}

bool AppState::IsProvisioningActive() const {
    LOCK(&lock_);
    bool copy = provisioning_active_;
    UNLOCK(&lock_);
    return copy;
}

void AppState::SetNetworkReady(bool ready) {
    LOCK(&lock_);
    network_ready_ = ready;
    UNLOCK(&lock_);
}

bool AppState::IsNetworkReady() const {
    LOCK(&lock_);
    bool copy = network_ready_;
    UNLOCK(&lock_);
    return copy;
}

void AppState::SetIpAddress(const char* ip) {
    LOCK(&lock_);
    strncpy(ip_address_, ip, sizeof(ip_address_) - 1);
    ip_address_[sizeof(ip_address_) - 1] = '\0';
    UNLOCK(&lock_);
}

void AppState::GetIpAddress(char* out, size_t out_size) const {
    LOCK(&lock_);
    strncpy(out, ip_address_, out_size - 1);
    out[out_size - 1] = '\0';
    UNLOCK(&lock_);
}

void AppState::RequestTouchCalibration() {
    LOCK(&lock_);
    touch_calibration_requested_ = true;
    UNLOCK(&lock_);
}

bool AppState::TakeTouchCalibrationRequest() {
    LOCK(&lock_);
    bool requested = touch_calibration_requested_;
    touch_calibration_requested_ = false;
    UNLOCK(&lock_);
    return requested;
}

void AppState::SetPendingBrightnessSave(uint8_t percent, uint32_t now_ms) {
    LOCK(&lock_);
    pending_brightness_percent_ = percent;
    pending_brightness_set_ms_ = now_ms;
    brightness_save_pending_ = true;
    UNLOCK(&lock_);
}

bool AppState::TryTakePendingBrightnessSave(uint32_t now_ms, uint32_t debounce_ms, uint8_t* out_percent) {
    LOCK(&lock_);
    bool ready = brightness_save_pending_ && (now_ms - pending_brightness_set_ms_ >= debounce_ms);
    if (ready) {
        *out_percent = pending_brightness_percent_;
        brightness_save_pending_ = false;
    }
    UNLOCK(&lock_);
    return ready;
}

void AppState::CancelPendingBrightnessSave() {
    LOCK(&lock_);
    brightness_save_pending_ = false;
    UNLOCK(&lock_);
}

void AppState::SetDiscoveredChargepoints(const openwb::DiscoveredChargepoint* list, uint8_t count) {
    if (count > kMaxDiscoveredChargepoints) count = kMaxDiscoveredChargepoints;
    LOCK(&lock_);
    for (uint8_t i = 0; i < count; ++i) discovered_chargepoints_[i] = list[i];
    discovered_chargepoint_count_ = count;
    UNLOCK(&lock_);
}

uint8_t AppState::GetDiscoveredChargepoints(openwb::DiscoveredChargepoint* out, uint8_t max_count) const {
    LOCK(&lock_);
    uint8_t count = discovered_chargepoint_count_ < max_count ? discovered_chargepoint_count_ : max_count;
    for (uint8_t i = 0; i < count; ++i) out[i] = discovered_chargepoints_[i];
    UNLOCK(&lock_);
    return count;
}

bool AppState::AnyChargepointCharging() const {
    LOCK(&lock_);
    bool any = false;
    for (const auto& cp : chargepoints_) {
        if (cp.valid && cp.charging) {
            any = true;
            break;
        }
    }
    UNLOCK(&lock_);
    return any;
}

#ifdef ARDUINO_ESP32P4_DEV
void AppState::SetLiveGraphChunk(uint8_t chunk_index, const openwb::GraphSample* samples, uint8_t count) {
    if (chunk_index >= kLiveGraphChunkCount) return;
    if (count > kLiveGraphChunkSize) count = kLiveGraphChunkSize;
    LOCK(&lock_);
    openwb::GraphSample* slot = &live_graph_[chunk_index * kLiveGraphChunkSize];
    for (uint8_t i = 0; i < count; ++i) slot[i] = samples[i];
    live_graph_chunk_filled_[chunk_index] = count;
    UNLOCK(&lock_);
}

uint16_t AppState::GetLiveGraphSamples(openwb::GraphSample* out, uint16_t max_count) const {
    LOCK(&lock_);
    uint16_t written = 0;
    for (uint16_t chunk = 0; chunk < kLiveGraphChunkCount && written < max_count; ++chunk) {
        uint8_t filled = live_graph_chunk_filled_[chunk];
        const openwb::GraphSample* slot = &live_graph_[chunk * kLiveGraphChunkSize];
        for (uint8_t i = 0; i < filled && written < max_count; ++i) out[written++] = slot[i];
    }
    UNLOCK(&lock_);
    return written;
}

void AppState::SetDayGraphRequested() {
    LOCK(&lock_);
    day_graph_loading_ = true;
    UNLOCK(&lock_);
}

void AppState::SetDayGraphSamples(const char* date_yyyymmdd, const openwb::GraphSample* samples, uint16_t count) {
    if (count > kDayGraphCapacity) count = kDayGraphCapacity;
    LOCK(&lock_);
    for (uint16_t i = 0; i < count; ++i) day_graph_[i] = samples[i];
    day_graph_count_ = count;
    strncpy(day_graph_date_, date_yyyymmdd, sizeof(day_graph_date_) - 1);
    day_graph_date_[sizeof(day_graph_date_) - 1] = '\0';
    day_graph_loading_ = false;
    UNLOCK(&lock_);
}

uint16_t AppState::GetDayGraphSamples(openwb::GraphSample* out, uint16_t max_count) const {
    LOCK(&lock_);
    uint16_t count = day_graph_count_ < max_count ? day_graph_count_ : max_count;
    for (uint16_t i = 0; i < count; ++i) out[i] = day_graph_[i];
    UNLOCK(&lock_);
    return count;
}

bool AppState::IsDayGraphLoading() const {
    LOCK(&lock_);
    bool loading = day_graph_loading_;
    UNLOCK(&lock_);
    return loading;
}

void AppState::GetDayGraphDate(char* out, size_t out_size) const {
    LOCK(&lock_);
    strncpy(out, day_graph_date_, out_size - 1);
    out[out_size - 1] = '\0';
    UNLOCK(&lock_);
}

void AppState::SetVehicleName(uint8_t id, const char* name) {
    if (id >= openwb::GraphSample::kMaxVehicles) return;
    LOCK(&lock_);
    strncpy(vehicle_names_[id], name, sizeof(vehicle_names_[id]) - 1);
    vehicle_names_[id][sizeof(vehicle_names_[id]) - 1] = '\0';
    UNLOCK(&lock_);
}

void AppState::GetVehicleName(uint8_t id, char* out, size_t out_size) const {
    if (id >= openwb::GraphSample::kMaxVehicles) {
        out[0] = '\0';
        return;
    }
    LOCK(&lock_);
    strncpy(out, vehicle_names_[id], out_size - 1);
    out[out_size - 1] = '\0';
    UNLOCK(&lock_);
}
#endif

AppState& State() {
    static AppState instance;
    return instance;
}

} // namespace state
