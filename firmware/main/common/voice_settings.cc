#include "common/voice_settings.h"

#include <nvs.h>

#include <cstring>
#include <mutex>

namespace voice {
namespace {
constexpr char kNamespace[] = "voice_api";
constexpr char kKey[] = "provider";
constexpr uint32_t kVersion = 1;
std::mutex store_mutex;

// One NVS blob is replaced as a unit, so a reset cannot mix keys and hosts.
struct StoredConfig {
    uint32_t version;
    uint32_t mock;
    char audio_base[241];
    char chat_base[241];
    char chat_model[97];
    char audio_key[513];
    char chat_key[513];
};

template <size_t N>
bool StoreText(char (&out)[N], const std::string& value) {
    if (value.size() >= N || value.find('\0') != std::string::npos) return false;
    memcpy(out, value.c_str(), value.size() + 1);
    return true;
}

template <size_t N>
bool ReadText(const char (&in)[N], std::string& value) {
    const size_t len = strnlen(in, N);
    if (len == N) return false;
    value.assign(in, len);
    return true;
}
}  // namespace

ConfigState ReadProviderConfig(ProviderConfig& config, std::string& error) {
    std::lock_guard<std::mutex> lock(store_mutex);
    config = {};
    error.clear();
    nvs_handle_t handle;
    esp_err_t result = nvs_open(kNamespace, NVS_READONLY, &handle);
    StoredConfig data{};
    size_t size = sizeof(data);
    if (result == ESP_OK) {
        result = nvs_get_blob(handle, kKey, &data, &size);
        nvs_close(handle);
    }
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        error = "请先在设备热点配置语音服务";
        return ConfigState::Missing;
    }
    ProviderConfig saved;
    saved.allow_lan_mock = data.mock == 1;
    if (result != ESP_OK || size != sizeof(data) || data.version != kVersion || data.mock > 1 ||
        !ReadText(data.audio_base, saved.audio_base) || !ReadText(data.chat_base, saved.chat_base) ||
        !ReadText(data.chat_model, saved.chat_model) || !ReadText(data.audio_key, saved.audio_key) ||
        !ReadText(data.chat_key, saved.chat_key) || !ValidateProviderConfig(saved, error)) {
        error = "设备中的语音配置读取失败";
        return ConfigState::Error;
    }
    config = std::move(saved);
    return ConfigState::Ready;
}

bool LoadProviderConfig(ProviderConfig& config, std::string& error) {
    return ReadProviderConfig(config, error) == ConfigState::Ready;
}

bool SaveProviderConfig(const ProviderConfig& config, std::string& error) {
    if (!ValidateProviderConfig(config, error)) return false;
    StoredConfig data{};
    data.version = kVersion;
    data.mock = config.allow_lan_mock ? 1 : 0;
    if (!StoreText(data.audio_base, config.audio_base) || !StoreText(data.chat_base, config.chat_base) ||
        !StoreText(data.chat_model, config.chat_model) || !StoreText(data.audio_key, config.audio_key) ||
        !StoreText(data.chat_key, config.chat_key)) {
        error = "地址、模型或密钥超过长度限制";
        return false;
    }
    std::lock_guard<std::mutex> lock(store_mutex);
    nvs_handle_t handle;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, kKey, &data, sizeof(data));
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK) {
        error = "语音配置未能保存到设备";
        return false;
    }
    error.clear();
    return true;
}

bool ClearProviderConfig(std::string& error) {
    std::lock_guard<std::mutex> lock(store_mutex);
    nvs_handle_t handle;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_erase_key(handle, kKey);
        if (result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK) {
        error = "语音配置未能清除";
        return false;
    }
    error.clear();
    return true;
}

}  // namespace voice
