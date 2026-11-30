#include "calendar_bulletin.h"
#include "planner.h"
#include <atomic>
#include <cstring>
#include <mutex>
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#else
#define RTC_DATA_ATTR
#endif
namespace bulletin {
namespace {
struct Stored {
    int64_t received, expires;
    char text[planner::kMaxTitleBytes + 1];
};
RTC_DATA_ATTR Stored stored{};
std::mutex mutex;
std::atomic<uint32_t> revision{0};
}  // namespace
Message Current(int64_t now) {
    std::lock_guard lock(mutex);
    if (!stored.text[0] || now < stored.received || now >= stored.expires) return {};
    return {stored.text, stored.received, stored.expires};
}
uint32_t Revision() { return revision.load(); }
bool Publish(const std::string& text, int ttl, int64_t now) {
    if (ttl < 1 || ttl > 1440 || now < 1577836800 ||
        (!text.empty() &&
         (text.find_first_not_of(' ') == text.npos || !planner::ValidTask({1, 20200101, -1, text}))))
        return false;
    std::lock_guard lock(mutex);
    if (text.empty()) {
        if (!stored.text[0]) return true;
        stored = {};
    } else {
        if (text == stored.text && now >= stored.received && now < stored.expires &&
            stored.expires - stored.received == ttl * 60)
            return true;
        stored.received = now;
        stored.expires = now + ttl * 60;
        memcpy(stored.text, text.c_str(), text.size() + 1);
    }
    ++revision;
    return true;
}
}  // namespace bulletin
