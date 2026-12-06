#include "advent.h"

namespace util {
namespace {

// Howard Hinnant's days_from_civil: days since 1970-01-01 for a proleptic Gregorian
// civil date, pure integer arithmetic, no calendar library needed. `m` is 1-12.
long DaysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    int yoe = static_cast<int>(y - era * 400);              // [0, 399]
    int doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1; // [0, 365]
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;          // [0, 146096]
    return era * 146097 + doe - 719468;
}

} // namespace

AdventInfo GetAdventInfo(int year, int month, int day) {
    long today = DaysFromCivil(year, month, day);
    long dec24 = DaysFromCivil(year, 12, 24);

    // 1970-01-01 (day 0) was a Thursday; weekday 0 == Sunday.
    long dec24_weekday = ((dec24 % 7) + 7 + 4) % 7;
    long fourth_advent = dec24 - dec24_weekday; // the Sunday on/before Dec 24th
    long first_advent = fourth_advent - 21;
    long season_end = DaysFromCivil(year, 12, 27);

    AdventInfo info;
    if (today < first_advent || today > season_end) return info;

    info.active = true;
    int week = static_cast<int>((today - first_advent) / 7) + 1;
    info.candle_count = week > 4 ? 4 : week;
    return info;
}

} // namespace util
