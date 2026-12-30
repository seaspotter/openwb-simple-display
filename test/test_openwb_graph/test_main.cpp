#include <unity.h>

#include <cstring>

#include "openwb/openwb_graph_parse.h"

using openwb::GraphSample;
using openwb::graph::ParseDailyLogEntry;
using openwb::graph::ParseLiveSampleLine;

void setUp() {}
void tearDown() {}

void test_live_sample_line_parses_flat_kw_fields_into_watts() {
    const char* line =
        "{\"timestamp\":1735142400,\"time\":\"12:00:00\",\"grid\":-1.5,\"house-power\":0.3,"
        "\"charging-all\":7.36,\"pv-all\":3.24,\"bat-all-power\":-0.5,\"bat-all-soc\":58}";
    GraphSample out{};
    TEST_ASSERT_TRUE(ParseLiveSampleLine(line, strlen(line), out));
    TEST_ASSERT_EQUAL_UINT32(1735142400u, out.timestamp_s);
    TEST_ASSERT_EQUAL_FLOAT(3240.0f, out.pv_w);
    TEST_ASSERT_EQUAL_FLOAT(-1500.0f, out.grid_w);
    TEST_ASSERT_EQUAL_FLOAT(-500.0f, out.battery_w);
    TEST_ASSERT_EQUAL_FLOAT(7360.0f, out.chargepoint_w);
    TEST_ASSERT_EQUAL_FLOAT(300.0f, out.house_w);
    TEST_ASSERT_EQUAL_FLOAT(58.0f, out.battery_soc_pct); // 0-100, not *1000 like the power fields
}

void test_live_sample_line_reads_ev_soc_and_leaves_unreported_slots_as_no_vehicle() {
    const char* line = "{\"timestamp\":1735142400,\"ev0-soc\":77,\"ev2-soc\":40}";
    GraphSample out{};
    TEST_ASSERT_TRUE(ParseLiveSampleLine(line, strlen(line), out));
    TEST_ASSERT_EQUAL_FLOAT(77.0f, out.ev_soc_pct[0]);
    TEST_ASSERT_EQUAL_FLOAT(GraphSample::kNoVehicle, out.ev_soc_pct[1]);
    TEST_ASSERT_EQUAL_FLOAT(40.0f, out.ev_soc_pct[2]);
    TEST_ASSERT_EQUAL_FLOAT(GraphSample::kNoVehicle, out.ev_soc_pct[5]);
}

void test_live_sample_line_reads_a_byte_range_not_a_nul_terminated_string() {
    // Simulates a line sitting in the middle of a larger multi-line buffer — line_len
    // stops well short of the embedded next line, which must not leak into the parse.
    const char* buffer = "{\"timestamp\":111,\"pv-all\":1.0}\n{\"timestamp\":222,\"pv-all\":2.0}";
    GraphSample out{};
    TEST_ASSERT_TRUE(ParseLiveSampleLine(buffer, 31, out));
    TEST_ASSERT_EQUAL_UINT32(111u, out.timestamp_s);
    TEST_ASSERT_EQUAL_FLOAT(1000.0f, out.pv_w);
}

void test_live_sample_line_without_a_timestamp_is_rejected() {
    const char* line = "{\"pv-all\":1.0}";
    GraphSample out{};
    TEST_ASSERT_FALSE(ParseLiveSampleLine(line, strlen(line), out));
}

void test_live_sample_line_malformed_json_is_rejected() {
    const char* line = "-"; // the chunk's own "no data yet" placeholder
    GraphSample out{};
    TEST_ASSERT_FALSE(ParseLiveSampleLine(line, strlen(line), out));
}

void test_daily_log_entry_aggregates_pv_bat_cp_from_their_all_subobject() {
    const char* json =
        "{\"timestamp\":1735142400,"
        "\"pv\":{\"1\":{\"power_exported\":1.0},\"all\":{\"power_exported\":3.24}},"
        "\"bat\":{\"all\":{\"power_imported\":0.0,\"power_exported\":0.5,\"soc\":42}},"
        "\"cp\":{\"all\":{\"power_imported\":7.36}},"
        "\"hc\":{\"all\":{\"power_imported\":0.3}},"
        "\"consumer\":{\"6\":{\"power_imported\":0.1},\"all\":{\"power_imported\":0.1}},"
        "\"counter\":{}}";
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, json) == DeserializationError::Ok);
    GraphSample out{};
    TEST_ASSERT_TRUE(ParseDailyLogEntry(doc.as<JsonObjectConst>(), out));
    TEST_ASSERT_EQUAL_UINT32(1735142400u, out.timestamp_s);
    TEST_ASSERT_EQUAL_FLOAT(3240.0f, out.pv_w);   // "all", not the per-instance "1"
    TEST_ASSERT_EQUAL_FLOAT(-500.0f, out.battery_w); // imported(0) - exported(0.5) -> discharging
    TEST_ASSERT_EQUAL_FLOAT(7360.0f, out.chargepoint_w);
    TEST_ASSERT_EQUAL_FLOAT(300.0f, out.house_w);
    TEST_ASSERT_EQUAL_FLOAT(100.0f, out.consumer_w); // "all", not the per-instance "6"
    TEST_ASSERT_EQUAL_FLOAT(42.0f, out.battery_soc_pct);
}

void test_daily_log_entry_sums_only_counters_flagged_grid() {
    const char* json =
        "{\"timestamp\":1735142400,"
        "\"counter\":{"
        "\"1\":{\"power_imported\":2.0,\"power_exported\":0.5,\"grid\":true},"
        "\"2\":{\"power_imported\":1.0,\"power_exported\":0.0,\"grid\":false}"
        "}}";
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, json) == DeserializationError::Ok);
    GraphSample out{};
    TEST_ASSERT_TRUE(ParseDailyLogEntry(doc.as<JsonObjectConst>(), out));
    TEST_ASSERT_EQUAL_FLOAT(1500.0f, out.grid_w); // only counter 1 counted: (2.0-0.5)*1000
}

void test_daily_log_entry_missing_groups_default_to_zero_not_a_crash() {
    const char* json = "{\"timestamp\":1735142400}";
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, json) == DeserializationError::Ok);
    GraphSample out{};
    TEST_ASSERT_TRUE(ParseDailyLogEntry(doc.as<JsonObjectConst>(), out));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, out.pv_w);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, out.battery_w);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, out.chargepoint_w);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, out.grid_w);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, out.house_w);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, out.consumer_w);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, out.battery_soc_pct);
}

void test_daily_log_entry_reads_ev_soc_treating_null_as_no_vehicle() {
    // openWB's own process_log.py leaves "soc" as JSON null, not simply absent, for an EV
    // with no soc_module configured (see e.g. its 'ev': {'ev0': {'soc': None}} example).
    const char* json =
        "{\"timestamp\":1735142400,"
        "\"ev\":{\"ev0\":{\"soc\":77},\"ev1\":{\"soc\":null}}}";
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, json) == DeserializationError::Ok);
    GraphSample out{};
    TEST_ASSERT_TRUE(ParseDailyLogEntry(doc.as<JsonObjectConst>(), out));
    TEST_ASSERT_EQUAL_FLOAT(77.0f, out.ev_soc_pct[0]);
    TEST_ASSERT_EQUAL_FLOAT(GraphSample::kNoVehicle, out.ev_soc_pct[1]);
    TEST_ASSERT_EQUAL_FLOAT(GraphSample::kNoVehicle, out.ev_soc_pct[2]); // not present at all
}

void test_daily_log_entry_without_a_timestamp_is_rejected() {
    const char* json = "{\"pv\":{\"all\":{\"power_exported\":1.0}}}";
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, json) == DeserializationError::Ok);
    GraphSample out{};
    TEST_ASSERT_FALSE(ParseDailyLogEntry(doc.as<JsonObjectConst>(), out));
}

int main(int /*argc*/, char** /*argv*/) {
    UNITY_BEGIN();
    RUN_TEST(test_live_sample_line_parses_flat_kw_fields_into_watts);
    RUN_TEST(test_live_sample_line_reads_ev_soc_and_leaves_unreported_slots_as_no_vehicle);
    RUN_TEST(test_live_sample_line_reads_a_byte_range_not_a_nul_terminated_string);
    RUN_TEST(test_live_sample_line_without_a_timestamp_is_rejected);
    RUN_TEST(test_live_sample_line_malformed_json_is_rejected);
    RUN_TEST(test_daily_log_entry_aggregates_pv_bat_cp_from_their_all_subobject);
    RUN_TEST(test_daily_log_entry_sums_only_counters_flagged_grid);
    RUN_TEST(test_daily_log_entry_missing_groups_default_to_zero_not_a_crash);
    RUN_TEST(test_daily_log_entry_reads_ev_soc_treating_null_as_no_vehicle);
    RUN_TEST(test_daily_log_entry_without_a_timestamp_is_rejected);
    return UNITY_END();
}
