#include "calendar_bulletin.h"
#include "planner.h"
#include <atomic>
#include <cstring>
#include <mutex>
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#include <nvs.h>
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
std::atomic<int> rotation_minutes{30};
std::atomic<uint32_t> revision{0};
}  // namespace
static bool ValidRotation(int m) { return m == 5 || m == 10 || m == 30 || m == 60 || m == 120; }
void InitRotation() {
#ifdef ESP_PLATFORM
    nvs_handle_t h;
    if (nvs_open("display", NVS_READONLY, &h) != ESP_OK) return;
    int32_t m;
    if (nvs_get_i32(h, "board_min", &m) == ESP_OK && ValidRotation(m)) rotation_minutes = m;
    nvs_close(h);
#endif
}
int RotationMinutes() { return rotation_minutes.load(); }
bool SetRotationMinutes(int m) {
    if (!ValidRotation(m)) return false;
    std::lock_guard lock(mutex);
    if (rotation_minutes == m) return true;
#ifdef ESP_PLATFORM
    nvs_handle_t h;
    if (nvs_open("display", NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_i32(h, "board_min", m) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (!ok) return false;
#endif
    rotation_minutes = m;
    ++revision;
    return true;
}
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
