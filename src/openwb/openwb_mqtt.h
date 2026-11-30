// MQTT transport to openWB: subscribes to its `simpleAPI` mirror topics and updates
// state::AppState on every message. Writes publish a plain scalar to
// `openWB/simpleAPI/set/chargepoint/<id>/<param>`; openWB's own daemon does the
// charge_template merge server-side.
#pragma once

#include <cstdint>

#include "openwb_models.h"
#include "openwb_mqtt_topics.h" // HcFlag

namespace openwb {
namespace mqtt {

// Connects to the broker and subscribes. Call once from the net task after WiFi is up.
void Init();

// Pumps socket I/O and reconnect logic. Non-blocking; call every net-task tick.
void Loop();

// True once connected. Writes are otherwise fire-and-forget with no per-command ack.
bool IsConnected();

// One discovered extra counter ("Zähler") or consumer ("Verbraucher") beyond the grid
// root, for diagnostics only (see /api/debug's home_consumption_components) — mirrors
// openwb_mqtt.cpp's own internal ExtraComponent. `flag` resolves against
// GetRootHomeConsumptionFlag() via ExcludedFromHomeConsumption (openwb_mqtt_topics.h) to
// determine whether this component is excluded from home_consumption_w — if so, a counter
// is folded into meter_power_w and a consumer into consumer_power_w instead (the two
// types feed different totals, see RecomputeExtraCounterTotal/RecomputeExtraConsumerTotal
// in openwb_mqtt.cpp).
struct ExtraComponentDiag {
    uint8_t id = 0;
    float power_w = 0;
    bool power_valid = false; // false until this component's first get/power message arrives
    HcFlag flag = HcFlag::kAuto;
    bool excluded_from_home_consumption = false;
    // True if this node itself has children in openWB's hierarchy (a sub-distribution
    // counter, not a leaf meter) — when true, power_w likely double-counts those
    // children's contribution, since this project doesn't yet subtract them out the way
    // openWB's own "local_power" does server-side. See openwb_mqtt.cpp's
    // kHierarchyChildPrefix comment.
    bool has_nested_children = false;
};

uint8_t GetExtraCounterCount();
ExtraComponentDiag GetExtraCounter(uint8_t index); // index must be < GetExtraCounterCount()
uint8_t GetExtraConsumerCount();
ExtraComponentDiag GetExtraConsumer(uint8_t index); // index must be < GetExtraConsumerCount()
// The grid root's own home-consumption flag — resolves any child's "auto" flag.
HcFlag GetRootHomeConsumptionFlag();

void SetChargemode(uint8_t chargepoint_id, ChargeMode mode);
void SetChargecurrent(uint8_t chargepoint_id, float amps);
void SetChargepointLock(uint8_t chargepoint_id, bool locked);

// Per-mode settings popup — type is "none" | "soc" | "amount"; soc is 0-100 (percent),
// amount is 1-50 (kWh). See
// https://wiki.openwb.de/doku.php?id=openwb:vc:2.3.x:simpleapi#schreiboperationen_set-topics
void SetInstantLimitType(uint8_t chargepoint_id, const char* type);
void SetInstantLimitSoc(uint8_t chargepoint_id, float soc_percent);
void SetInstantLimitAmount(uint8_t chargepoint_id, float amount_kwh);
void SetPvLimitType(uint8_t chargepoint_id, const char* type);
void SetPvLimitSoc(uint8_t chargepoint_id, float soc_percent);
void SetPvLimitAmount(uint8_t chargepoint_id, float amount_kwh);
// openWB reports max_price_eco in ct/kWh but the write topic expects EUR/kWh.
void SetMaxPriceEcoCt(uint8_t chargepoint_id, float price_ct);

} // namespace mqtt
} // namespace openwb
