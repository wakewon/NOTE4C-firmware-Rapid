#include "common/voice_settings.h"

#include <nvs.h>

#include <atomic>
#include <cstring>
#include <mutex>

namespace voice {
namespace {
constexpr char kNamespace[] = "voice_api";
constexpr char kKey[] = "provider";
constexpr uint32_t kVersion = 5;
constexpr uint32_t kMockFlag = 1;
constexpr uint32_t kCacheRemindersFlag = 2;
std::atomic<uint32_t> revision{1};
std::mutex store_mutex;

// One NVS blob is replaced as a unit, so a reset cannot mix keys and hosts.
struct LegacyConfig {
    uint32_t version;
    uint32_t flags;  // Version 1 used this word for a 0/1 mock flag.
    char audio_base[241];
    char chat_base[241];
    char chat_model[97];
    char audio_key[513];
    char chat_key[513];
};

struct StoredConfig {
    LegacyConfig core;
    char tts_url[241];
    char tts_key[513];
    char asr_model[97], tts_model[97], tts_voice[97];
};
constexpr uint32_t kFullUrlsFlag = 4, kOpenAiAsr = 8, kOpenAiTts = 16;
constexpr size_t kOldFullSize = (offsetof(StoredConfig, asr_model) + alignof(StoredConfig) - 1)
                              / alignof(StoredConfig) * alignof(StoredConfig);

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

uint32_t ProviderConfigRevision() { return revision.load(); }

ConfigState ReadProviderConfig(ProviderConfig& config, std::string& error) {
    std::lock_guard<std::mutex> lock(store_mutex);
    config = {};
    error.clear();
    nvs_handle_t handle;
    esp_err_t result = nvs_open(kNamespace, NVS_READONLY, &handle);
    StoredConfig stored{};
    auto& data = stored.core;
    size_t size = sizeof(stored);
    if (result == ESP_OK) {
        result = nvs_get_blob(handle, kKey, &stored, &size);
        nvs_close(handle);
    }
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        error = "请在网页管理配置语音服务";
        return ConfigState::Missing;
    }
    ProviderConfig saved;
    saved.allow_lan_mock = (data.flags & kMockFlag) != 0;
    // Version 4 stores the selected hours in the upper bits of the original
    // flags word. The credentials and blob size stay compatible with v3.
    saved.cache_hours = data.version >= 4 ? static_cast<int>(data.flags >> 8) :
            (data.version >= 2 && (data.flags & kCacheRemindersFlag) ? kLegacyCacheHours : 0);
    saved.full_urls = data.version >= 3 && (data.flags & kFullUrlsFlag);
    saved.openai_asr = data.version == kVersion && (data.flags & kOpenAiAsr);
    saved.openai_tts = data.version == kVersion && (data.flags & kOpenAiTts);
    const bool known_format = (data.version == 1 && data.flags <= 1) ||
                              (data.version == 2 && data.flags <= (kMockFlag | kCacheRemindersFlag)) ||
                              (data.version == 3 && data.flags <= (kMockFlag | kCacheRemindersFlag | kFullUrlsFlag)) ||
                              (data.version == 4 && (data.flags & 0xff & ~(kMockFlag | kFullUrlsFlag)) == 0) ||
                              (data.version == kVersion && (data.flags & 0xff & ~(kMockFlag | kFullUrlsFlag | kOpenAiAsr | kOpenAiTts)) == 0);
    if (result != ESP_OK || size != (data.version == kVersion ? sizeof(stored) : data.version >= 3 ? kOldFullSize : sizeof(data)) || !known_format ||
        (data.version == kVersion && (!ReadText(stored.asr_model, saved.asr_model) ||
         !ReadText(stored.tts_model, saved.tts_model) || !ReadText(stored.tts_voice, saved.tts_voice))) ||
        !ReadText(stored.tts_url, saved.tts_url) || !ReadText(stored.tts_key, saved.tts_key) ||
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
    StoredConfig stored{};
    auto& data = stored.core;
    data.version = kVersion;
    data.flags = (config.openai_asr ? kOpenAiAsr : 0) | (config.openai_tts ? kOpenAiTts : 0) | (config.allow_lan_mock ? kMockFlag : 0) |
                 (static_cast<uint32_t>(config.cache_hours) << 8) | (config.full_urls ? kFullUrlsFlag : 0);
    if (!StoreText(stored.asr_model, config.asr_model) || !StoreText(stored.tts_model, config.tts_model) ||
        !StoreText(stored.tts_voice, config.tts_voice) || !StoreText(stored.tts_url, config.tts_url) || !StoreText(stored.tts_key, config.tts_key) ||
        !StoreText(data.audio_base, config.audio_base) || !StoreText(data.chat_base, config.chat_base) ||
        !StoreText(data.chat_model, config.chat_model) || !StoreText(data.audio_key, config.audio_key) ||
        !StoreText(data.chat_key, config.chat_key)) {
        error = "地址、模型或密钥超过长度限制";
        return false;
    }
    std::lock_guard<std::mutex> lock(store_mutex);
    nvs_handle_t handle;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, kKey, &stored, sizeof(stored));
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK) {
        error = "语音配置未能保存到设备";
        return false;
    }
    ++revision;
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
    ++revision;
    error.clear();
    return true;
}

}  // namespace voice
