#include "common/management_session.h"
#include <cassert>
#include <cstdio>
#include <cstdint>

uint32_t esp_random() { static uint32_t next = 10; return ++next; }
void esp_fill_random(void* data, size_t size) {
    auto* bytes = static_cast<uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) bytes[i] = static_cast<uint8_t>(esp_random());
}
int main() {
    using namespace management;
    assert(!Active() && !Authorized("") && Unlock("00000000").empty());
    Open();
    const auto code = ScreenCode();
    assert(Active() && code.size() == 8);
    const std::string token = Unlock(code);
    assert(token.size() == 32);
    const auto cookie = "note4c_session=" + token;
    assert(Authorized("other=1; " + cookie) && !Authorized(cookie + "1"));
    Close();
    assert(!Active() && !Authorized(cookie) && ScreenCode().empty());
    Open();
    assert(ScreenCode() != code && !Authorized(cookie) && Unlock(code).empty());
    for (int i = 0; i < 10; ++i) assert(Unlock("wrong").empty());
    assert(Unlock(ScreenCode()).empty());
    Open();
    assert(Unlock(ScreenCode()) != token && !Authorized(cookie));
    puts("Management session, rotation, cookie scope and revocation passed.");
}
