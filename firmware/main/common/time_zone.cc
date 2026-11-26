#include "time_zone.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace time_zone {
namespace {
std::atomic<int> offset{kDefaultOffsetMinutes};
}

int OffsetMinutes() { return offset.load(std::memory_order_acquire); }

void Apply(int minutes) {
    if (!ValidOffset(minutes)) minutes = kDefaultOffsetMinutes;
    // POSIX counts west of UTC as positive, so UTC+08:00 is "UTC-8".
    const int west = -minutes;
    char tz[24];
    snprintf(tz, sizeof(tz), "UTC%c%d:%02d", west < 0 ? '-' : '+', std::abs(west) / 60,
             std::abs(west) % 60);
    setenv("TZ", tz, 1);
    tzset();
    offset.store(minutes, std::memory_order_release);
}

std::string Label(int minutes) {
    char label[16];
    snprintf(label, sizeof(label), "UTC%c%02d:%02d", minutes < 0 ? '-' : '+', std::abs(minutes) / 60,
             std::abs(minutes) % 60);
    return label;
}
}  // namespace time_zone
