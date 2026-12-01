#include "reminder_schedule.h"

#include "time_zone.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace reminder {
int64_t StartEpoch(const planner::Task& task) {
    if (!planner::ValidDate(task.date) || task.minutes < 0 || task.minutes >= 1440) return 0;
    using namespace std::chrono;
    auto ymd = year{task.date / 10000} / unsigned(task.date / 100 % 100) / unsigned(task.date % 100);
    return duration_cast<seconds>(sys_days{ymd}.time_since_epoch()).count() + task.minutes * 60 -
           int64_t(time_zone::OffsetMinutes()) * 60;
}

bool IsDue(const planner::Task& task, int64_t now) {
    const auto when = StartEpoch(task);
    return !task.done && !task.reminded && when > 0 && when <= now && when >= now - kGrace;
}
bool InCacheWindow(const planner::Task& task, int64_t now, int hours) {
    const auto when = StartEpoch(task);
    return !task.done && !task.reminded && when > now && when <= now + hours * 3600;
}
std::string SpeechText(const planner::Task& task) {
    char prefix[65];
    snprintf(prefix, sizeof(prefix), "%s，%d点%02d分，", (task.kind == planner::ItemKind::Calendar || (task.delivery == planner::Delivery::Local && task.end_date && task.calendar == planner::CalendarLink::None)) ? "日程开始" : "待办提醒",
             task.minutes / 60, task.minutes % 60);
    return std::string(prefix) + task.title;
}
std::string CacheName(const planner::Task& task) {
    // A reschedule or title change creates a new immutable cache identity.
    // Hash the speech as well as the instant so a later phrasing change expires old audio.
    uint64_t hash = 14695981039346656037ULL;
    const std::string text = std::to_string(task.date) + "/" + SpeechText(task);
    for (unsigned char c : text) hash = (hash ^ c) * 1099511628211ULL;
    char name[31];
    snprintf(name, sizeof(name), "rm%08lx-%016llx.g7", static_cast<unsigned long>(task.id),
             static_cast<unsigned long long>(hash));
    return name;
}
bool IsCacheName(const char* name) {
    if (!name || strlen(name) != 30 || name[0] != 'r' || name[1] != 'm' || name[10] != '-' ||
        strcmp(name + 27, ".g7")) return false;
    for (int i = 2; i < 27; ++i) {
        if (i == 10) continue;
        if (!(name[i] >= '0' && name[i] <= '9') && !(name[i] >= 'a' && name[i] <= 'f')) return false;
    }
    return true;
}

// G.711 mu-law. Store one byte per 8 kHz sample and decode only as the speaker needs it.
uint8_t EncodeSample(int16_t pcm) {
    const int magnitude = std::min(std::abs(int(pcm)), 32635) + 132;
    int exponent = 7;
    for (int bit = 0x4000; exponent && !(magnitude & bit); bit >>= 1) --exponent;
    return static_cast<uint8_t>(~((pcm < 0 ? 0x80 : 0) | (exponent << 4) |
                                  ((magnitude >> (exponent + 3)) & 15)));
}
int16_t DecodeSample(uint8_t code) {
    const unsigned v = static_cast<uint8_t>(~code);
    const int magnitude = ((int(v & 15) * 8 + 132) << ((v >> 4) & 7)) - 132;
    return static_cast<int16_t>(v & 0x80 ? -magnitude : magnitude);
}
}  // namespace reminder
