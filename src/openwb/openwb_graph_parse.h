// Pure parsing for the JC8012P4A1C's power-history graph — no PubSubClient/WiFi
// dependency, so it's unit-testable on the host (test/test_openwb_graph), same split as
// openwb_mqtt_topics.h. Two different wire formats decode into the same GraphSample
// shape: the "live" feed's flat per-sample JSON lines (openWB/graph/alllivevaluesJsonN,
// written by helpermodules/graph.py::pub_graph_data) and the "Heute" day log's nested
// per-component entries (openWB/log/daily/<date>, written by
// helpermodules/measurement_logging/process_log.py::get_daily_log) — confirmed directly
// against both of openWB's own Python sources, not guessed from the quartz frontend alone
// (though its HistoryChart.vue/useDailyLog.ts/useLiveView.ts composables cross-check the
// same field names/signs independently).
#pragma once

#include <cstddef>
#include <cstdio>

#include <ArduinoJson.h>

#include "openwb_models.h"

namespace openwb {
namespace graph {

// One line of an alllivevaluesJsonN chunk's payload — a flat JSON object, already in kW
// ("pv-all" is pre-negated server-side the same way our own ParseGlobalTopic negates the
// raw simpleAPI pv topic, so its sign already matches GlobalStatus::pv_power_w with no
// extra handling here). `line`/`line_len` need not be NUL-terminated — this reads a byte
// range straight out of the MQTT receive buffer. Returns false for anything unparseable
// or missing a timestamp (a blank line, or the chunk's own "-" placeholder for "no data
// yet", which callers split out before reaching here).
inline bool ParseLiveSampleLine(const char* line, size_t line_len, GraphSample& out) {
    JsonDocument doc;
    if (deserializeJson(doc, line, line_len) != DeserializationError::Ok) return false;
    uint32_t timestamp_s = doc["timestamp"] | 0u;
    if (timestamp_s == 0) return false;
    out.timestamp_s = timestamp_s;
    out.pv_w = (doc["pv-all"] | 0.0f) * 1000.0f;
    out.grid_w = (doc["grid"] | 0.0f) * 1000.0f;
    out.battery_w = (doc["bat-all-power"] | 0.0f) * 1000.0f;
    out.chargepoint_w = (doc["charging-all"] | 0.0f) * 1000.0f;
    out.house_w = (doc["house-power"] | 0.0f) * 1000.0f;
    out.consumer_w = (doc["consumer-all"] | 0.0f) * 1000.0f;
    out.battery_soc_pct = doc["bat-all-soc"] | 0.0f; // already 0-100, no kW-style conversion

    for (uint8_t i = 0; i < GraphSample::kMaxVehicles; ++i) {
        char key[10]; // "ev5-soc\0" — longest of these, 8 bytes, plus slack
        snprintf(key, sizeof(key), "ev%u-soc", i);
        JsonVariantConst v = doc[key];
        out.ev_soc_pct[i] = v.isNull() ? GraphSample::kNoVehicle : v.as<float>();
    }
    return true;
}

// One entry of the day log's "entries" array — already parsed as far as the entry object
// itself (the caller owns the whole-day JsonDocument; this just reads one sub-object out
// of it, no re-parsing). Nested per-component groups, not the live feed's flat keys:
//   pv/bat/cp each carry their own combined "all" sub-object (power_exported/_imported,
//   kW) — matches quartz's useDailyLog.ts::buildCategory, called with mode 'export' for
//   pv (so power_exported directly — positive while generating, same convention as
//   ParseLiveSampleLine/GlobalStatus), 'net' for bat (imported-exported, positive =
//   charging), 'import' for cp (power_imported only; chargepoints never export).
//   grid has no "all" key of its own — it's the sum, across every entry in "counter",
//   of (imported-exported) for whichever counter(s) carry "grid": true (matches quartz's
//   gridNetPower) — usually just the one grid root counter, but summed generically in
//   case an install's topology ever has more than one.
inline bool ParseDailyLogEntry(JsonObjectConst entry, GraphSample& out) {
    uint32_t timestamp_s = entry["timestamp"] | 0u;
    if (timestamp_s == 0) return false;
    out.timestamp_s = timestamp_s;

    JsonObjectConst pv_all = entry["pv"]["all"].as<JsonObjectConst>();
    out.pv_w = (pv_all["power_exported"] | 0.0f) * 1000.0f;

    JsonObjectConst bat_all = entry["bat"]["all"].as<JsonObjectConst>();
    out.battery_w = ((bat_all["power_imported"] | 0.0f) - (bat_all["power_exported"] | 0.0f)) * 1000.0f;

    JsonObjectConst cp_all = entry["cp"]["all"].as<JsonObjectConst>();
    out.chargepoint_w = (cp_all["power_imported"] | 0.0f) * 1000.0f;

    float grid_w = 0;
    for (JsonPairConst counter : entry["counter"].as<JsonObjectConst>()) {
        JsonObjectConst c = counter.value().as<JsonObjectConst>();
        if (c["grid"] | false) {
            grid_w += ((c["power_imported"] | 0.0f) - (c["power_exported"] | 0.0f)) * 1000.0f;
        }
    }
    out.grid_w = grid_w;

    // "hc" (home consumption) carries its own "all" aggregate directly, same shape as
    // pv/bat/cp — matches quartz's house.all (flowValue(entry.hc?.all, 'import')).
    JsonObjectConst hc_all = entry["hc"]["all"].as<JsonObjectConst>();
    out.house_w = (hc_all["power_imported"] | 0.0f) * 1000.0f;

    // consumer.all is every consumer instance's import summed server-side, same shape as
    // pv/bat/cp's "all" — quartz instead sums only non-home-consumption instances itself
    // (excluding ones already counted in house_w above, via per-device config this project
    // doesn't fetch), so this can double-count against house_w for an install that has one
    // configured that way. See GraphSample::consumer_w.
    JsonObjectConst consumer_all = entry["consumer"]["all"].as<JsonObjectConst>();
    out.consumer_w = (consumer_all["power_imported"] | 0.0f) * 1000.0f;

    out.battery_soc_pct = bat_all["soc"] | 0.0f;

    // "ev": {"ev0": {"soc": ...}, "ev1": {...}, ...} — same ev0..ev5 numbering as the live
    // feed's flat "ev{N}-soc" keys (see ParseLiveSampleLine), just nested here instead.
    // openWB's own source leaves "soc" as JSON null (not merely absent) for an EV with no
    // soc_module configured — JsonVariantConst::isNull() catches both cases.
    JsonObjectConst ev = entry["ev"].as<JsonObjectConst>();
    for (uint8_t i = 0; i < GraphSample::kMaxVehicles; ++i) {
        char key[5]; // "ev5\0"
        snprintf(key, sizeof(key), "ev%u", i);
        JsonVariantConst soc = ev[key]["soc"];
        out.ev_soc_pct[i] = soc.isNull() ? GraphSample::kNoVehicle : soc.as<float>();
    }
    return true;
}

} // namespace graph
} // namespace openwb
