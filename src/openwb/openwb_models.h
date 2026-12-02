// Typed results decoded from openWB's MQTT topics — see openwb_mqtt_topics.h.
#pragma once

#include <cstdint>

namespace openwb {

struct ChargepointStatus {
    uint8_t id = 0;
    bool valid = false;

    float power_w = 0;
    bool plugged = false;
    bool charging = false;
    // Real messages can be multi-sentence with a live countdown (e.g. "...in 19 Sek.") and
    // German umlauts, which cost 2 bytes each in UTF-8 — 96 silently truncated a message
    // mid-word ("...Lädt mit Übersc|huss." cut right at the boundary); sized with headroom.
    char state_str[192] = "";
    char fault_str[64] = "";
    uint8_t fault_state = 0;

    char chargemode[24] = ""; // "instant_charging" | "pv_charging" | "eco_charging" |
                               // "scheduled_charging" | "stop"
    float soc_percent = -1;   // -1 = unknown
    float range_km = -1;      // "Reichweite" — range gained since plugged in, not the
                               // vehicle's absolute total range; -1 = unknown
    char connected_vehicle_name[48] = "";

    uint8_t phases_in_use = 0;
    float evse_current_a = 0;
    bool locked = false;

    char name[48] = "";          // the chargepoint's own name, not the vehicle's
    float energy_charged_wh = 0; // "Geladen" — MQTT-only, not in simpleAPI

    // Per-mode settings editable from the settings popup — see
    // https://wiki.openwb.de/doku.php?id=openwb:vc:2.3.x:simpleapi#schreiboperationen_set-topics
    float instant_current_a = 0;         // "Ladestrom" target for Sofort (amps)
    char instant_limit_type[8] = "none"; // "none" | "soc" | "amount"
    float instant_limit_soc = 0;         // percent, 0-100
    float instant_limit_amount_kwh = 0;  // kWh, 1-50
    char pv_limit_type[8] = "none";      // "none" | "soc" | "amount"
    float pv_limit_soc = 0;
    float pv_limit_amount_kwh = 0;
    float max_price_eco_ct = 0; // ct/kWh — openWB reports this in ct, but the write topic
                                 // expects EUR (so ÷100 on write; see SetMaxPriceEcoCt)

    uint32_t last_update_ms = 0;
};

// A chargepoint openWB actually knows about, found via its component hierarchy topic
// (openwb_mqtt.cpp) — independent of what's currently configured in AppConfig, so the
// web UI can offer a real pick-list instead of free-text IDs that might not exist (the
// exact bug this was added to prevent: a typo'd/stale ID showing no data with no
// indication why).
struct DiscoveredChargepoint {
    uint8_t id = 0;
    char name[48] = ""; // empty until its config/name topic is actually received
};

struct GlobalStatus {
    bool valid = false;

    float pv_power_w = 0;
    float grid_power_w = 0;
    float battery_power_w = 0;
    float battery_soc_percent = -1;   // -1 = no battery configured
    // "Verbraucher"/"Zähler": sum of direct children of the grid root (counter id 1,
    // auto-discovered via openWB's own counter hierarchy topic, see openwb_mqtt.cpp) whose
    // home-consumption flag — their own explicit config/is_home_consumption_{consumer,
    // counter} value, or the grid root's own effective flag when theirs is "auto" — resolves
    // to NOT home consumption. A child resolving TO home consumption is already counted
    // inside home_consumption_w (openWB's own calculation includes it there), so it's
    // deliberately excluded here to avoid double-counting it against that total.
    float consumer_power_w = 0;       // "Verbraucher" (other switchable consumer devices)
    float home_consumption_w = 0;     // "Hausverbrauch" (unmeasured household base load)
    float meter_power_w = 0;          // "Zähler" (extra sub-meters beyond the grid root)

    // openWB/system/security/user_management_active, openWB/general/allow_unencrypted_access
    // — readable anonymously even with user management on. With it active, every
    // openWB/simpleAPI/# read AND the openWB/simpleAPI/set/# write path this project
    // relies on both need the broker user's role to be "full-access" (a narrower
    // per-chargepoint role isn't enough) — and a denied subscribe is acknowledged but
    // silently delivers nothing, so there's no MQTT-level error to detect that from.
    // This flag is the one thing we CAN detect: user management on with no mqtt_username
    // configured at all, surfaced as a web UI warning (see api_routes.cpp/app.js)
    // instead of just showing no data with no explanation.
    bool openwb_user_management_active = false;
    bool openwb_allow_unencrypted_access = true; // matches openWB's own default

    uint32_t last_update_ms = 0;
};

// kTarget only sets the mode via simpleAPI's `target` alias; the target SoC/time
// scheduling UI itself stays web-UI-only.
enum class ChargeMode { kInstant, kPv, kTarget, kEco, kStop };

inline const char* ChargeModeToApiValue(ChargeMode mode) {
    switch (mode) {
        case ChargeMode::kInstant: return "instant";
        case ChargeMode::kPv: return "pv";
        case ChargeMode::kTarget: return "target";
        case ChargeMode::kEco: return "eco";
        case ChargeMode::kStop: return "stop";
    }
    return "stop";
}

// Only "instant" (Sofort) takes a user-set fixed current; others compute it automatically.
inline bool ChargeModeHasManualCurrent(ChargeMode mode) { return mode == ChargeMode::kInstant; }

} // namespace openwb
