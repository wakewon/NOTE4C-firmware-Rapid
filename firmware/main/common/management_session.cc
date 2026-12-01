#include "management_session.h"
#include <esp_random.h>
#include <cstdio>
#include <mutex>
#include <string_view>

namespace management {
namespace {
std::mutex mutex;
std::string code, token, previous_code;
unsigned failures = 0;
}
void Open() {
    std::lock_guard lock(mutex);
    char digits[9];
    do {
        snprintf(digits, sizeof(digits), "%08lu", static_cast<unsigned long>(esp_random() % 100000000));
    } while (previous_code == digits);
    previous_code = code = digits;
    unsigned char random[16];
    esp_fill_random(random, sizeof(random));
    token.clear();
    for (auto byte : random) {
        constexpr char hex[] = "0123456789abcdef";
        token += hex[byte >> 4];
        token += hex[byte & 15];
    }
    failures = 0;
}
void Close() {
    std::lock_guard lock(mutex);
    code.clear();
    token.clear();
}
bool Active() { std::lock_guard lock(mutex); return !code.empty(); }
std::string ScreenCode() { std::lock_guard lock(mutex); return code; }
std::string Unlock(const std::string& input) {
    std::lock_guard lock(mutex);
    if (code.empty() || failures >= 10) return {};
    if (input != code) { ++failures; return {}; }
    failures = 0;
    return token;
}
bool Authorized(const std::string& cookie) {
    std::lock_guard lock(mutex);
    if (token.empty()) return false;
    std::string_view pairs(cookie);
    while (!pairs.empty()) {
        const auto end = pairs.find(';');
        auto pair = pairs.substr(0, end);
        while (pair.starts_with(' ')) pair.remove_prefix(1);
        if (pair.starts_with("note4c_session=") && pair.substr(15) == token) return true;
        if (end == pairs.npos) break;
        pairs.remove_prefix(end + 1);
    }
    return false;
}
}
