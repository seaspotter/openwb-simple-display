// Host-only stand-ins for the board::/net::/ota:: functions the UI calls, so
// sim_screenshot/sim_interactive can link without ESP-only dependencies.
#include <cstdint>
#include <cstdio>

#include "board/display_driver.h"
#include "board/gt911_auto_scale.h"
#include "board/touch_driver.h"
#include "net/net_task.h"
#include "net/wifi_manager.h"
#include "ota/ota_manager.h"

namespace board {

void SetBacklight(uint8_t percent) {
    std::printf("[sim] backlight -> %u%%\n", percent);
}

uint32_t SetBacklightFrequency(uint32_t hz) {
    std::printf("[sim] backlight freq -> %u Hz\n", hz);
    return hz;
}

uint32_t DefaultBacklightFrequencyHz() { return 2000; }

// Real touch calibration has no equivalent input source on a host build (sim_interactive's
// mouse-as-touch goes through LVGL's own SDL indev, not this project's GT911 wrapper), so
// these are no-ops — screen_touch_calibration.cpp still renders its first step fine for
// the screenshot tool; it just never receives a (simulated) tap.
void SetTouchRotation(uint16_t /*rotation_degrees*/) {}
void ApplyTouchCalibration(float /*scale_x*/, float /*offset_x*/, float /*scale_y*/, float /*offset_y*/) {}
void BeginTouchCalibration() {}
void EndTouchCalibration() {}
bool PollRawTouchPress(int32_t* /*out_x*/, int32_t* /*out_y*/) { return false; }
void ApplyCalibrationOrAutoScale(const config::AppConfig& /*cfg*/) {}
bool WasGt911RescaleDisabled() { return false; }

} // namespace board

namespace net {

bool EnqueueCommand(const CommandRequest& request) {
    const char* type_name = "?";
    switch (request.type) {
        case CommandType::kSetChargemode: type_name = "setChargemode"; break;
        case CommandType::kSetChargecurrent: type_name = "setChargecurrent"; break;
        case CommandType::kSetChargepointLock: type_name = "setChargepointLock"; break;
        case CommandType::kSetInstantLimitType: type_name = "setInstantLimitType"; break;
        case CommandType::kSetInstantLimitSoc: type_name = "setInstantLimitSoc"; break;
        case CommandType::kSetInstantLimitAmount: type_name = "setInstantLimitAmount"; break;
        case CommandType::kSetPvLimitType: type_name = "setPvLimitType"; break;
        case CommandType::kSetPvLimitSoc: type_name = "setPvLimitSoc"; break;
        case CommandType::kSetPvLimitAmount: type_name = "setPvLimitAmount"; break;
        case CommandType::kSetMaxPriceEco: type_name = "setMaxPriceEco"; break;
        case CommandType::kSetVehicle: type_name = "setVehicle"; break;
        case CommandType::kSetManualSoc: type_name = "setManualSoc"; break;
    }
    std::printf("[sim] command: %s cp=%u\n", type_name, request.chargepoint_id);
    return true;
}

bool TryGetCommandResult(state::CommandResult& /*out_result*/) {
    return false;
}

void ResetAndReprovision() {
    std::printf("[sim] ResetAndReprovision() called (no-op in simulator)\n");
}

} // namespace net

namespace ota {

bool IsUpdateAvailable() { return false; }

UpdateCheckResult CheckForUpdate(bool /*auto_triggered*/, void (*/*on_wait_tick*/)()) {
    UpdateCheckResult result;
    result.success = true;
    snprintf(result.current_version, sizeof(result.current_version), "0.0.0-sim");
    snprintf(result.latest_version, sizeof(result.latest_version), "0.0.0-sim");
    result.update_available = false;
    std::printf("[sim] ota::CheckForUpdate() called (no-op in simulator)\n");
    return result;
}

void StartUpdateCheck() {
    std::printf("[sim] ota::StartUpdateCheck() called (no-op in simulator)\n");
}

bool IsUpdateCheckInProgress() { return false; }

UpdateCheckResult GetLastCheckResult() { return CheckForUpdate(false, nullptr); }

InstallResult StartInstall(bool /*force*/) {
    InstallResult result;
    snprintf(result.reason, sizeof(result.reason), "nicht unterstützt im Simulator");
    std::printf("[sim] ota::StartInstall() called (no-op in simulator)\n");
    return result;
}

int InstallProgressPercent() { return -1; }

const char* InstallFailureReason() { return ""; }

} // namespace ota
