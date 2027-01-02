#pragma once

#include <cstring>

#include "openwb/openwb_models.h"
#include "state/app_state.h"

namespace sim {

inline void SeedFakeState() {
    openwb::GlobalStatus global{};
    global.valid = true;
    global.pv_power_w = 3240;
    global.grid_power_w = -850;
    global.battery_power_w = 410;
    global.consumer_power_w = 620;
    global.home_consumption_w = 870;
    global.meter_power_w = 43;
    global.battery_soc_percent = 72;
    state::State().SetGlobalStatus(global);

    openwb::ChargepointStatus cp0{};
    cp0.id = 1;
    cp0.valid = true;
    cp0.plugged = true;
    cp0.charging = true;
    cp0.power_w = 7360;
    std::strncpy(cp0.chargemode, "pv_charging", sizeof(cp0.chargemode) - 1);
    cp0.soc_percent = 58;
    std::strncpy(cp0.connected_vehicle_name, "Model 3", sizeof(cp0.connected_vehicle_name) - 1);
    cp0.connected_vehicle_id = 1;
    cp0.connected_vehicle_id_known = true;
    cp0.phases_in_use = 3;
    cp0.evse_current_a = 16;
    std::strncpy(cp0.name, "MQTT-Ladepunkt 3", sizeof(cp0.name) - 1);
    cp0.energy_charged_wh = 2400;
    std::strncpy(cp0.pv_limit_type, "soc", sizeof(cp0.pv_limit_type) - 1);
    cp0.pv_limit_soc = 80;
    std::strncpy(cp0.state_str,
                 "Fahrzeug lädt. Der aktuelle Strompreis liegt über dem maximalen Strompreis. "
                 "Lädt mit Überschuss.",
                 sizeof(cp0.state_str) - 1);
    state::State().SetChargepointStatus(0, cp0);

    openwb::ChargepointStatus cp1{};
    cp1.id = 2;
    cp1.valid = true;
    std::strncpy(cp1.state_str, "Keine Ladung, da kein Auto angesteckt ist.", sizeof(cp1.state_str) - 1);
    std::strncpy(cp1.chargemode, "stop", sizeof(cp1.chargemode) - 1);
    std::strncpy(cp1.name, "MQTT-Ladepunkt 4", sizeof(cp1.name) - 1);
    state::State().SetChargepointStatus(1, cp1);

    openwb::DiscoveredVehicle vehicles[3]{};
    vehicles[0].id = 0;
    std::strncpy(vehicles[0].name, "Standardfahrzeug", sizeof(vehicles[0].name) - 1);
    vehicles[1].id = 1;
    std::strncpy(vehicles[1].name, "Model 3", sizeof(vehicles[1].name) - 1);
    // Exercises the manual-SoC editor (cp0 above is "connected" to this vehicle) —
    // a real Model 3 would of course have its own API-based SoC, but this is only fake
    // seed data for the screenshot tool, not a claim about any real vehicle.
    vehicles[1].soc_is_manual = true;
    vehicles[2].id = 2;
    std::strncpy(vehicles[2].name, "ID.4", sizeof(vehicles[2].name) - 1);
    state::State().SetDiscoveredVehicles(vehicles, 3);
}

// Screenshot tool only — switches chargepoint 0's mode (and seeds that mode's popup
// fields) so the settings popup screenshot for each mode has realistic content.
inline void SetFakeChargepointMode(const char* chargemode) {
    openwb::ChargepointStatus cp = state::State().GetChargepointStatus(0);
    std::strncpy(cp.chargemode, chargemode, sizeof(cp.chargemode) - 1);
    cp.chargemode[sizeof(cp.chargemode) - 1] = '\0';
    if (std::strcmp(chargemode, "instant_charging") == 0) {
        cp.instant_current_a = 16;
        std::strncpy(cp.instant_limit_type, "soc", sizeof(cp.instant_limit_type) - 1);
        cp.instant_limit_soc = 80;
    } else if (std::strcmp(chargemode, "eco_charging") == 0) {
        cp.max_price_eco_ct = 27.5f;
    }
    state::State().SetChargepointStatus(0, cp);
}

} // namespace sim
