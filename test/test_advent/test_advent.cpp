#include <unity.h>

#include "util/advent.h"

using util::AdventInfo;
using util::GetAdventInfo;

void setUp() {}
void tearDown() {}

// Real-world Advent Sundays (verified against `date -d`), used as anchors below:
// 2023: Dec 3rd (Dec 24th itself is a Sunday -> 4th Advent). 2026: Nov 29th.

void test_before_season_is_inactive() {
    AdventInfo info = GetAdventInfo(2026, 11, 1);
    TEST_ASSERT_FALSE(info.active);
    TEST_ASSERT_EQUAL_INT(0, info.candle_count);
}

void test_day_before_first_advent_is_inactive() {
    AdventInfo info = GetAdventInfo(2026, 11, 28);
    TEST_ASSERT_FALSE(info.active);
}

void test_first_advent_sunday_is_one_candle() {
    AdventInfo info = GetAdventInfo(2026, 11, 29);
    TEST_ASSERT_TRUE(info.active);
    TEST_ASSERT_EQUAL_INT(1, info.candle_count);
}

void test_midweek_within_first_advent_week_is_still_one_candle() {
    AdventInfo info = GetAdventInfo(2026, 12, 3);
    TEST_ASSERT_TRUE(info.active);
    TEST_ASSERT_EQUAL_INT(1, info.candle_count);
}

void test_second_third_fourth_advent_weeks_step_up() {
    TEST_ASSERT_EQUAL_INT(2, GetAdventInfo(2026, 12, 6).candle_count);  // 2nd Advent
    TEST_ASSERT_EQUAL_INT(3, GetAdventInfo(2026, 12, 13).candle_count); // 3rd Advent
    TEST_ASSERT_EQUAL_INT(4, GetAdventInfo(2026, 12, 20).candle_count); // 4th Advent
}

void test_christmas_through_season_end_stays_at_four_candles() {
    TEST_ASSERT_EQUAL_INT(4, GetAdventInfo(2026, 12, 24).candle_count);
    TEST_ASSERT_EQUAL_INT(4, GetAdventInfo(2026, 12, 25).candle_count);
    AdventInfo last_day = GetAdventInfo(2026, 12, 27);
    TEST_ASSERT_TRUE(last_day.active);
    TEST_ASSERT_EQUAL_INT(4, last_day.candle_count);
}

void test_day_after_season_end_is_inactive() {
    AdventInfo info = GetAdventInfo(2026, 12, 28);
    TEST_ASSERT_FALSE(info.active);
}

// 2023: Dec 24th is itself a Sunday, so the 4th Advent Sunday and Dec 24th coincide —
// an edge case the generic "Sunday on/before Dec 24th" formula should still handle.
void test_year_where_fourth_advent_falls_on_christmas_eve() {
    TEST_ASSERT_EQUAL_INT(1, GetAdventInfo(2023, 12, 3).candle_count);
    TEST_ASSERT_EQUAL_INT(4, GetAdventInfo(2023, 12, 24).candle_count);
    TEST_ASSERT_FALSE(GetAdventInfo(2023, 12, 2).active);
}

int main(int /*argc*/, char** /*argv*/) {
    UNITY_BEGIN();
    RUN_TEST(test_before_season_is_inactive);
    RUN_TEST(test_day_before_first_advent_is_inactive);
    RUN_TEST(test_first_advent_sunday_is_one_candle);
    RUN_TEST(test_midweek_within_first_advent_week_is_still_one_candle);
    RUN_TEST(test_second_third_fourth_advent_weeks_step_up);
    RUN_TEST(test_christmas_through_season_end_stays_at_four_candles);
    RUN_TEST(test_day_after_season_end_is_inactive);
    RUN_TEST(test_year_where_fourth_advent_falls_on_christmas_eve);
    return UNITY_END();
}
