#include "ssid_manager.h"
#include "wifi_manager.h"
#include "wifi_credentials.h"
#include <cstring>

#include <algorithm>
#include <esp_log.h>
#include <nvs_flash.h>

#define TAG "SsidManager"
#define NVS_NAMESPACE "wifi"
#define MAX_WIFI_SSID_COUNT 10

SsidManager::SsidManager() { loaded_ = LoadFromNvs(); }

SsidManager::~SsidManager() {}

namespace {
constexpr char kPending[] = "list_pending";
struct Record {
    char ssid[33];
    char password[65];
};
static void InvalidateCaches() {
    WifiManager::GetInstance().ClearFastReconnectCache("ssid_changed");
    WifiManager::GetInstance().ClearIpFastCache("ssid_changed");
}

// Old firmware reads individual keys. Keep the complete new list in NVS
// until every legacy pair has been updated, including erasure of removed keys.
bool PublishPairs(nvs_handle_t h, const std::vector<SsidItem>& list) {
    auto erase = [&](const char* k) {
        const auto rc = nvs_erase_key(h, k);
        return rc == ESP_OK || rc == ESP_ERR_NVS_NOT_FOUND;
    };
    for (size_t i = 0; i < MAX_WIFI_SSID_COUNT; ++i) {
        const auto suffix = i ? std::to_string(i) : std::string{};
        const auto ssid = "ssid" + suffix, password = "password" + suffix;
        if (i < list.size()) {
            if (nvs_set_str(h, ssid.c_str(), list[i].ssid.c_str()) != ESP_OK ||
                nvs_set_str(h, password.c_str(), list[i].password.c_str()) != ESP_OK)
                return false;
        } else if (!erase(ssid.c_str()) || !erase(password.c_str()))
            return false;
    }
    return nvs_commit(h) == ESP_OK && erase(kPending) && nvs_commit(h) == ESP_OK;
}
}  // namespace

bool SsidManager::Clear() {
    {
        std::lock_guard lock(mutex_);
        if (!loaded_ && !(loaded_ = LoadFromNvs())) return false;
        if (!Store({})) return false;
    }
    InvalidateCaches();
    return true;
}

bool SsidManager::LoadFromNvs() {
    std::vector<SsidItem> list;

    // Load ssid and password from NVS from namespace "wifi"
    // ssid, ssid1, ssid2, ... ssid9
    // password, password1, password2, ... password9
    nvs_handle_t nvs_handle;
    auto ret = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs_handle);
    if (ret == ESP_OK) {
        uint8_t pending[1 + MAX_WIFI_SSID_COUNT * sizeof(Record)];
        size_t bytes = sizeof(pending);
        const auto read = nvs_get_blob(nvs_handle, kPending, pending, &bytes);
        if (read != ESP_ERR_NVS_NOT_FOUND) {
            nvs_close(nvs_handle);
            if (read != ESP_OK || !bytes || pending[0] > MAX_WIFI_SSID_COUNT ||
                bytes != 1 + pending[0] * sizeof(Record))
                return false;
            for (unsigned i = 0; i < pending[0]; ++i) {
                Record r;
                memcpy(&r, pending + 1 + i * sizeof(r), sizeof(r));
                if (!memchr(r.ssid, 0, sizeof(r.ssid)) || !memchr(r.password, 0, sizeof(r.password)))
                    return false;
                list.push_back({r.ssid, r.password});
            }
            ssid_list_ = std::move(list);
            if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs_handle) == ESP_OK) {
                PublishPairs(nvs_handle, ssid_list_);
                nvs_close(nvs_handle);
            }
            return true;
        }
        for (int i = 0; i < MAX_WIFI_SSID_COUNT; i++) {
            std::string ssid_key = "ssid";
            if (i > 0) {
                ssid_key += std::to_string(i);
            }
            std::string password_key = "password";
            if (i > 0) {
                password_key += std::to_string(i);
            }

            char ssid[33];
            char password[65];
            size_t length = sizeof(ssid);
            ret = nvs_get_str(nvs_handle, ssid_key.c_str(), ssid, &length);
            if (ret == ESP_ERR_NVS_NOT_FOUND) continue;
            if (ret == ESP_OK) {
                length = sizeof(password);
                ret = nvs_get_str(nvs_handle, password_key.c_str(), password, &length);
            }
            if (ret != ESP_OK) {
                nvs_close(nvs_handle);
                return false;
            }
            list.push_back({ssid, password});
        }
        nvs_close(nvs_handle);
    } else if (ret != ESP_ERR_NVS_NOT_FOUND) {
        return false;
    }
    ssid_list_ = std::move(list);

    // 编译时预设WiFi：NVS为空时自动添加
#ifdef CONFIG_DEFAULT_WIFI_SSID
    if (ssid_list_.empty() && CONFIG_DEFAULT_WIFI_SSID[0] != '\0') {
        ESP_LOGI(TAG, "No saved WiFi, using preset SSID: %s", CONFIG_DEFAULT_WIFI_SSID);
        ssid_list_.push_back({CONFIG_DEFAULT_WIFI_SSID, CONFIG_DEFAULT_WIFI_PASSWORD});
    }
#endif
    return true;
}

bool SsidManager::Store(const std::vector<SsidItem>& next) {
    uint8_t pending[1 + MAX_WIFI_SSID_COUNT * sizeof(Record)];
    if (next.size() > MAX_WIFI_SSID_COUNT) return false;
    pending[0] = static_cast<uint8_t>(next.size());
    for (size_t i = 0; i < next.size(); ++i) {
        Record r{};
        if (strlcpy(r.ssid, next[i].ssid.c_str(), sizeof(r.ssid)) >= sizeof(r.ssid) ||
            strlcpy(r.password, next[i].password.c_str(), sizeof(r.password)) >= sizeof(r.password))
            return false;
        memcpy(pending + 1 + i * sizeof(r), &r, sizeof(r));
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool saved = nvs_set_blob(h, kPending, pending, 1 + next.size() * sizeof(Record)) == ESP_OK &&
                       nvs_commit(h) == ESP_OK;
    if (saved) {
        ssid_list_ = next;
        if (!PublishPairs(h, next)) ESP_LOGW(TAG, "Wi-Fi list saved, legacy index update pending");
    }
    nvs_close(h);
    return saved;
}

bool SsidManager::AddSsid(const std::string& ssid, const std::string& password) {
    if (!wifi_credentials::Valid(ssid, password)) return false;
    {
        std::lock_guard lock(mutex_);
        if (!loaded_ && !(loaded_ = LoadFromNvs())) return false;
        auto next = ssid_list_;
        auto it = std::find_if(next.begin(), next.end(), [&](const auto& v) { return v.ssid == ssid; });
        if (it != next.end()) {
            if (it->password == password) return true;
            it->password = password;
        } else {
            if (next.size() >= MAX_WIFI_SSID_COUNT) next.pop_back();
            next.insert(next.begin(), {ssid, password});
        }
        if (!Store(next)) return false;
    }
    InvalidateCaches();
    return true;
}

bool SsidManager::RemoveSsid(const std::string& ssid) {
    {
        std::lock_guard lock(mutex_);
        if (!loaded_ && !(loaded_ = LoadFromNvs())) return false;
        auto next = ssid_list_;
        auto it = std::find_if(next.begin(), next.end(), [&](const auto& v) { return v.ssid == ssid; });
        if (it == next.end()) return true;
        next.erase(it);
        if (!Store(next)) return false;
    }
    InvalidateCaches();
    return true;
}

bool SsidManager::SetDefaultSsid(const std::string& ssid) {
    {
        std::lock_guard lock(mutex_);
        if (!loaded_ && !(loaded_ = LoadFromNvs())) return false;
        auto next = ssid_list_;
        auto it = std::find_if(next.begin(), next.end(), [&](const auto& v) { return v.ssid == ssid; });
        if (it == next.end()) return false;
        if (it == next.begin()) return true;
        std::rotate(next.begin(), it, it + 1);
        if (!Store(next)) return false;
    }
    InvalidateCaches();
    return true;
}

bool SsidManager::RemoveSsid(int index) {
    const auto snapshot = GetSsidList();
    return index >= 0 && size_t(index) < snapshot.size() && RemoveSsid(snapshot[index].ssid);
}

bool SsidManager::SetDefaultSsid(int index) {
    const auto snapshot = GetSsidList();
    return index >= 0 && size_t(index) < snapshot.size() && SetDefaultSsid(snapshot[index].ssid);
}
