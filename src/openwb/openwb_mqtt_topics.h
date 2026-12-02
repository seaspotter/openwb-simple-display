// Pure topic/payload parsing for the MQTT backend — no PubSubClient/WiFi dependency, so
// it's unit-testable on the host (test/test_openwb_mqtt).
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <ArduinoJson.h>

#include "openwb_models.h"

namespace openwb {
namespace mqtt {

inline void CopyString(char* dst, size_t dst_size, const char* src) { snprintf(dst, dst_size, "%s", src); }

// openWB writes Python's str(bool) ("True"/"False"), not JSON/lowercase.
inline bool ParseBool(const char* payload) {
    return strcmp(payload, "True") == 0 || strcmp(payload, "true") == 0 || strcmp(payload, "1") == 0;
}

// openWB's CounterMode enum (control/counter.py), as published in
// config/is_home_consumption_{counter,consumer} — confirmed against that source directly.
// "auto_home_consumption" inherits the parent's effective flag; for a direct child of the
// grid root (the only depth this project resolves — see openwb_mqtt.cpp), that parent is
// always the root itself.
enum class HcFlag : uint8_t { kAuto, kHome, kNotHome };

inline HcFlag ParseHcFlag(const char* payload) {
    if (strcmp(payload, "home_consumption") == 0) return HcFlag::kHome;
    if (strcmp(payload, "no_home_consumption") == 0) return HcFlag::kNotHome;
    return HcFlag::kAuto; // "auto_home_consumption", or not yet received
}

// Resolves a child's own flag against the grid root's effective flag (root_flag's own
// "auto" hardcodes to home consumption, matching openWB's own calculation — there's no
// grandparent for the root to inherit from) and reports whether the result is NOT home
// consumption — i.e. whether this child's power belongs in Verbraucher/Zähler rather than
// already being counted inside openWB's own home_consumption total.
inline bool ExcludedFromHomeConsumption(HcFlag own_flag, HcFlag root_flag) {
    bool root_is_home_consumption = root_flag != HcFlag::kNotHome;
    if (own_flag == HcFlag::kAuto) return !root_is_home_consumption;
    return own_flag == HcFlag::kNotHome;
}

// Parses one field of `openWB/simpleAPI/chargepoint/<id>/<suffix>`. Returns false for
// an unrecognized suffix (expected — the caller subscribes with a wildcard).
inline bool ParseChargepointField(const char* suffix, const char* payload, ChargepointStatus& out) {
    if (strcmp(suffix, "power") == 0) {
        out.power_w = static_cast<float>(atof(payload));
    } else if (strcmp(suffix, "plug_state") == 0) {
        out.plugged = ParseBool(payload);
    } else if (strcmp(suffix, "charge_state") == 0) {
        out.charging = ParseBool(payload);
    } else if (strcmp(suffix, "state_str") == 0) {
        CopyString(out.state_str, sizeof(out.state_str), payload);
    } else if (strcmp(suffix, "fault_str") == 0) {
        CopyString(out.fault_str, sizeof(out.fault_str), payload);
    } else if (strcmp(suffix, "fault_state") == 0) {
        out.fault_state = static_cast<uint8_t>(atoi(payload));
    } else if (strcmp(suffix, "chargemode") == 0) {
        CopyString(out.chargemode, sizeof(out.chargemode), payload);
    } else if (strcmp(suffix, "soc/soc") == 0) {
        out.soc_percent = static_cast<float>(atof(payload));
    } else if (strcmp(suffix, "soc/range_charged") == 0) {
        // Not "soc/range" (the vehicle's absolute total range, e.g. 153 km) — quartz's
        // "+X km" is the range gained since plugged in, confirmed live via
        // openWB/chargepoint/<id>/set/log's own "range_charged" field (same shape as
        // "imported_since_plugged" for energy).
        out.range_km = static_cast<float>(atof(payload));
    } else if (strcmp(suffix, "vehicle_name") == 0) {
        CopyString(out.connected_vehicle_name, sizeof(out.connected_vehicle_name), payload);
    } else if (strcmp(suffix, "phases_in_use") == 0) {
        out.phases_in_use = static_cast<uint8_t>(atoi(payload));
    } else if (strcmp(suffix, "evse_current") == 0) {
        out.evse_current_a = static_cast<float>(atof(payload));
    } else if (strcmp(suffix, "manual_lock") == 0) {
        out.locked = ParseBool(payload);
    } else if (strcmp(suffix, "config/name") == 0) {
        CopyString(out.name, sizeof(out.name), payload);
    } else if (strcmp(suffix, "instant_charging_limit") == 0) {
        CopyString(out.instant_limit_type, sizeof(out.instant_limit_type), payload);
    } else if (strcmp(suffix, "instant_charging_limit_soc") == 0) {
        out.instant_limit_soc = static_cast<float>(atof(payload));
    } else if (strcmp(suffix, "instant_charging_limit_amount") == 0) {
        out.instant_limit_amount_kwh = static_cast<float>(atof(payload));
    } else if (strcmp(suffix, "pv_charging_limit") == 0) {
        CopyString(out.pv_limit_type, sizeof(out.pv_limit_type), payload);
    } else if (strcmp(suffix, "pv_charging_limit_soc") == 0) {
        out.pv_limit_soc = static_cast<float>(atof(payload));
    } else if (strcmp(suffix, "pv_charging_limit_amount") == 0) {
        out.pv_limit_amount_kwh = static_cast<float>(atof(payload));
    } else if (strcmp(suffix, "max_price_eco") == 0) {
        out.max_price_eco_ct = static_cast<float>(atof(payload));
    } else {
        return false;
    }
    return true;
}

// `openWB/chargepoint/<id>/set/log`'s payload is a JSON object, unlike every other
// topic here. Only `imported_since_plugged` ("Geladen") is extracted.
inline void ParseLogPayload(const char* payload, ChargepointStatus& out) {
    JsonDocument doc;
    if (deserializeJson(doc, payload) == DeserializationError::Ok) {
        out.energy_charged_wh = doc["imported_since_plugged"] | 0.0f;
    }
}

// Parses one of the global (non-chargepoint) topics this project subscribes to.
inline bool ParseGlobalTopic(const char* topic, const char* payload, GlobalStatus& out) {
    if (strcmp(topic, "openWB/simpleAPI/pv/total/get/power") == 0) {
        out.pv_power_w = -static_cast<float>(atof(payload)); // negative while generating,
        // same raw sign convention as the underlying per-component topics this is summed
        // from — simpleAPI's total aggregation doesn't transform it
    } else if (strcmp(topic, "openWB/bat/get/power") == 0) {
        out.battery_power_w = static_cast<float>(atof(payload));
    } else if (strcmp(topic, "openWB/bat/get/soc") == 0) {
        out.battery_soc_percent = static_cast<float>(atof(payload));
    } else if (strcmp(topic, "openWB/simpleAPI/counter/set/home_consumption") == 0) {
        out.home_consumption_w = static_cast<float>(atof(payload));
    } else if (strcmp(topic, "openWB/simpleAPI/counter/get/power") == 0) {
        out.grid_power_w = static_cast<float>(atof(payload)); // assumes lowest id is the grid root
    } else if (strcmp(topic, "openWB/system/security/user_management_active") == 0) {
        out.openwb_user_management_active = ParseBool(payload);
    } else if (strcmp(topic, "openWB/general/allow_unencrypted_access") == 0) {
        out.openwb_allow_unencrypted_access = ParseBool(payload);
    } else {
        return false;
    }
    return true;
}

// Depth cap for the counter/consumer/chargepoint hierarchy walk in openwb_mqtt.cpp —
// matches _expand_value_to_topics's own 1-based list encoding (confirmed directly against
// openWB's simpleAPI_mqtt.py), bounded here to a depth real installs don't come close to.
// Previously this project only ever looked at depth 1 (direct children of the grid root);
// a real user's consumers turned out to be wired behind a sub-distribution counter one
// level deeper, which only openWB's own server-side calculation
// (control/counter_all/counter_all.py::_calc_home_consumption_from_counter) ever saw —
// invisible to this device's diagnostics or totals, with no error on either side (a
// subscription that matches nothing looks identical to a broker that's just quiet).
// Previously 4 — still comfortably deeper than any real install seen so far (deepest
// confirmed live: 2), raised anyway since a path array slot costs one byte and the whole
// point of this constant is to not be the thing that silently drops a node again.
constexpr uint8_t kMaxHierarchyDepth = 8;

// Parses the part of a hierarchy topic after ".../children/" — e.g. "2/id" (a direct
// child) or "2/children/1/type" (a grandchild) — into the 1-based index at each nesting
// level (`path[0..*path_len)`, up to kMaxHierarchyDepth deep) and the trailing field name
// ("id" or "type"; anything else is still returned so the caller can decide whether to
// ignore it). Returns false for anything that doesn't match this shape — deeper than
// kMaxHierarchyDepth, or a malformed topic — so the caller can log it instead of silently
// reproducing the exact kind of undiagnosable gap this was built to close.
inline bool ParseHierarchyChildPath(const char* suffix, uint8_t* path, uint8_t* path_len, char* field,
                                      size_t field_size) {
    *path_len = 0;
    const char* p = suffix;
    for (;;) {
        char* end = nullptr;
        long index = strtol(p, &end, 10);
        if (end == p || *end != '/' || index <= 0 || index > 255) return false;
        if (*path_len >= kMaxHierarchyDepth) return false;
        path[*path_len] = static_cast<uint8_t>(index);
        ++*path_len;
        p = end + 1;
        const char* slash = strchr(p, '/');
        if (slash == nullptr) {
            CopyString(field, field_size, p);
            return true;
        }
        if (static_cast<size_t>(slash - p) != 8 || strncmp(p, "children", 8) != 0) return false;
        p = slash + 1;
    }
}

} // namespace mqtt
} // namespace openwb
