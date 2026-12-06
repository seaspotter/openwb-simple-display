// Advent/Christmas season window + candle count for the status screen's seasonal
// decorations (see ui/widgets/christmas_decor.h). Pure date math, no RTC access, so it's
// native-testable the same way sun_times.h is.
#pragma once

namespace util {

struct AdventInfo {
    // True from the 1st Advent Sunday through December 27th inclusive (mirrors the
    // window evcc-garage-display's own seasonal-decoration feature settled on — long
    // enough to cover the twelve days of Christmas, short enough to be gone well before
    // New Year).
    bool active = false;
    // 1-4 while `active`: the number of Advent Sundays that have passed (1st Advent
    // week = 1, ..., 4th Advent week onward = 4). Stays at 4 from Christmas Day through
    // the end of the season, matching a real Advent wreath's four candles all lit.
    int candle_count = 0;
};

// `year`/`month`/`day` is today's local civil date (see lvgl_port.cpp's existing
// localtime_r pattern — tm_year + 1900 / tm_mon + 1 / tm_mday).
AdventInfo GetAdventInfo(int year, int month, int day);

} // namespace util
