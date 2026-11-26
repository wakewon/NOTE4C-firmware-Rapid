#pragma once

#include <string>

// The device keeps one fixed civil offset, chosen on the web page. There are
// no daylight-saving rules: planner dates are stored as local civil dates and
// a reminder fires at the same wall-clock minute in every season.
namespace time_zone {
constexpr int kDefaultOffsetMinutes = 8 * 60;

// UTC-12:00 to UTC+14:00 in quarter hours covers every offset in use.
constexpr bool ValidOffset(int minutes) {
    return minutes >= -12 * 60 && minutes <= 14 * 60 && minutes % 15 == 0;
}
int OffsetMinutes();
// Applies the offset to newlib's TZ (localtime/mktime) and to OffsetMinutes().
// It does not persist anything; the application owns the NVS key.
void Apply(int minutes);
std::string Label(int minutes);  // "UTC+08:00"
}  // namespace time_zone
