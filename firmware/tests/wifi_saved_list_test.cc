#include <cassert>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "nvs_flash.h"
// Construct a fresh manager to simulate each reboot.
#define private public
#include "ssid_manager.h"
#undef private
using Bytes = std::vector<char>;
static std::map<std::string, Bytes> disk;
static bool stop_legacy = false, refuse_stage = false, refuse_read = false;
int nvs_get_blob(nvs_handle_t, const char* key, void* dst, size_t* n) {
    if (refuse_read) return ESP_FAIL;
    auto it = disk.find(key);
    if (it == disk.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (*n < it->second.size()) return ESP_ERR_NVS_INVALID_LENGTH;
    *n = it->second.size();
    memcpy(dst, it->second.data(), *n);
    return ESP_OK;
}
int nvs_set_blob(nvs_handle_t, const char* key, const void* data, size_t n) {
    if (refuse_stage) return ESP_FAIL;
    auto p = static_cast<const char*>(data);
    disk[key] = Bytes(p, p + n);
    return ESP_OK;
}
int nvs_get_str(nvs_handle_t h, const char* key, char* dst, size_t* n) {
    return nvs_get_blob(h, key, dst, n);
}
int nvs_set_str(nvs_handle_t h, const char* key, const char* data) {
    if (stop_legacy && !strcmp(key, "password")) return ESP_FAIL;
    return nvs_set_blob(h, key, data, strlen(data) + 1);
}
int nvs_erase_key(nvs_handle_t, const char* key) {
    disk.erase(key);
    return ESP_OK;
}
int main() {
    assert(nvs_set_str(1, "ssid", "Office & lab") == ESP_OK && nvs_set_str(1, "password", "") == ESP_OK);
    SsidManager initial;
    assert(initial.GetSsidList().at(0).ssid == "Office & lab");
    refuse_read = true;
    SsidManager unreadable;
    assert(!unreadable.AddSsid("Temporary", "") && !unreadable.RemoveSsid("Office & lab"));
    refuse_read = false;
    assert(unreadable.SetDefaultSsid("Office & lab") && unreadable.GetSsidList().size() == 1);
    stop_legacy = true;
    assert(initial.AddSsid("Second", "abcdefgh") && disk.contains("list_pending"));
    stop_legacy = false;
    SsidManager reopened;
    auto list = reopened.GetSsidList();
    assert(list.size() == 2 && list[0].password == "abcdefgh" && list[1].password.empty());
    assert(!disk.contains("list_pending"));
    refuse_stage = true;
    assert(!reopened.RemoveSsid("Second"));
    refuse_stage = false;
    assert(reopened.GetSsidList().size() == 2);
    assert(reopened.SetDefaultSsid("Office & lab") && reopened.RemoveSsid("Second"));
    SsidManager legacy;
    assert(legacy.GetSsidList().size() == 1 && legacy.GetSsidList()[0].ssid == "Office & lab");
    std::thread reader([&] {
        for (int i = 0; i < 100; ++i) assert(!reopened.GetSsidList().empty());
    });
    for (int i = 0; i < 20; ++i) {
        assert(reopened.AddSsid("Temp", ""));
        assert(reopened.RemoveSsid("Temp"));
    }
    reader.join();
    assert(reopened.Clear());
    SsidManager empty;
    assert(empty.GetSsidList().empty());
    puts("Wi-Fi list migration, publication, recovery, failed writes and concurrent snapshots passed.");
}
