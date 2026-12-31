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

// ms since any MQTT message was last actually received — see net_task.cpp's link-wedge
// watchdog, which uses this instead of IsConnected() to catch a socket that still thinks
// it's fine but has stopped actually delivering anything.
uint32_t MillisSinceLastMessage();

// One discovered extra counter ("Zähler") or consumer ("Verbraucher") anywhere in openWB's
// hierarchy below the grid root — not just a direct child of it — for diagnostics only
// (see /api/debug's home_consumption_components); mirrors openwb_mqtt.cpp's own internal
// ExtraComponent. `flag` is this node's own, possibly-"auto", setting; it is NOT what
// decides exclusion by itself — `excluded_from_home_consumption` is openwb_mqtt.cpp's
// separately-resolved verdict (ResolveEffectiveFlag), which walks the real ancestor chain
// up to the grid root rather than resolving "auto" straight against the root the way this
// project used to (only ever correct for a direct child, where the root IS the immediate
// parent). If excluded, a counter is folded into meter_power_w and a consumer into
// consumer_power_w instead (the two types feed different totals, see
// RecomputeExtraCounterTotal/RecomputeExtraConsumerTotal in openwb_mqtt.cpp).
struct ExtraComponentDiag {
    uint8_t id = 0;
    float power_w = 0;
    bool power_valid = false; // false until this component's first get/power message arrives
    HcFlag flag = HcFlag::kAuto;
    bool excluded_from_home_consumption = false;
    // True if, for a counter with children of its own, at least one child's power couldn't
    // be subtracted out (openWB's own "local_power" treatment — see
    // SumTrackedChildrenPower's comment in openwb_mqtt.cpp) — a discovered-but-not-
    // configured chargepoint child, or a child whose first get/power message hasn't
    // arrived yet. When true, power_w may still be inflated by that child's contribution.
    // Always false for a consumer (openWB never applies local_power to one).
    bool local_power_uncertain = false;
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

// JC8012P4A1C-only power-history graph's "Heute" (day) mode: issues openWB's getDailyLog
// command for `date_yyyymmdd` ("YYYYMMDD") and (re)subscribes this project to that date's
// reply topic first, so a fast answer isn't missed. The reply lands asynchronously in
// state::AppState's day graph buffer — see screen_status.cpp for how the UI polls it.
// A no-op on every other board (see openwb_mqtt.cpp's own kMqttBufferSize comment for
// why this feature is gated at all) — safe to call unconditionally from net_task.cpp,
// which is shared between boards.
void RequestDailyLog(const char* date_yyyymmdd);

} // namespace mqtt
} // namespace openwb
