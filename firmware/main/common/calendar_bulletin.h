#pragma once
#include <cstdint>
#include <string>

namespace bulletin {
constexpr int kPeriod = 30 * 60;
void InitRotation();
int RotationMinutes();
bool SetRotationMinutes(int minutes);
struct Message {
    std::string text;
    int64_t received = 0, expires = 0;
};
Message Current(int64_t now);
uint32_t Revision();
bool Publish(const std::string& text, int ttl_minutes, int64_t now);
inline int64_t RotationOrigin(const Message& live, int offset) {
    return live.text.empty() ? -int64_t(offset) * 60 : live.received;
}
// Only wake the panel when the visible item can change.
inline int64_t NextChange(int64_t now, int all_day, const Message& live, int offset = 0, int period = kPeriod) {
    if (now < 1577836800) return 0;
    const bool active = !live.text.empty();
    const auto origin = RotationOrigin(live, offset);
    const auto next = origin + ((now - origin) / period + 1) * period;
    int64_t boundary = all_day + int(active) > 1 ? next : 0;
    if (active && (!boundary || live.expires < boundary)) return live.expires;
    return boundary;
}
inline int Index(int64_t now, int count, const Message& live, int offset = 0, int period = kPeriod) {
    if (count <= 1) return 0;
    auto slot = (now - RotationOrigin(live, offset)) / period;
    return int(slot % count);
}
}  // namespace bulletin
