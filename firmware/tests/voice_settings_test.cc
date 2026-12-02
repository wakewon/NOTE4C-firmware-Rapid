// Exercise the exact NVS layouts written by earlier releases.
#include "common/voice_settings.h"
#include <nvs.h>
#include <cassert>
#include <cstdio>
#include <vector>

static std::vector<uint8_t> blob;
int nvs_get_blob(nvs_handle_t, const char*, void* out, size_t* size) {
    if (blob.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (*size < blob.size()) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(out, blob.data(), blob.size());
    *size = blob.size();
    return ESP_OK;
}
int nvs_set_blob(nvs_handle_t, const char*, const void* value, size_t size) {
    auto bytes = static_cast<const uint8_t*>(value);
    blob.assign(bytes, bytes + size);
    return ESP_OK;
}
int nvs_erase_key(nvs_handle_t, const char*) {
    blob.clear();
    return ESP_OK;
}

struct LegacyCore {
    uint32_t version, flags;
    char audio[241], chat[241], model[97], audio_key[513], chat_key[513];
};
struct LegacyFull {
    LegacyCore core;
    char speech[241], speech_key[513];
};

int main() {
    using namespace voice;
    ProviderConfig config;
    std::string error;
    assert(ReadProviderConfig(config, error) == ConfigState::Missing);
    for (uint32_t version = 1; version <= 4; ++version) {
        LegacyFull old{{version, 0, "https://audio.example.org", "https://chat.example.org", "model",
                        "fixture-a", "fixture-b"}, "", ""};
        if (version >= 2) old.core.flags |= 2;
        if (version >= 3) {
            old.core.flags |= 4;
            strcat(old.core.audio, "/custom?ver=1");
            strcat(old.core.chat, "/other");
            strcpy(old.speech, "https://speech.example.org/synth");
            strcpy(old.speech_key, "fixture-c");
        }
        if (version == 4) old.core.flags = 4 | (72 << 8);
        nvs_set_blob(1, "provider", &old, version >= 3 ? sizeof(old) : sizeof(old.core));
        assert(LoadProviderConfig(config, error));
        assert(!config.openai_asr && !config.openai_tts && config.full_urls == (version >= 3));
        assert(config.cache_hours == (version == 1 ? 0 : version == 4 ? 72 : 24));
        assert(config.audio_base == old.core.audio && config.chat_base == old.core.chat);
        assert(config.chat_model == "model" && config.tts_url == old.speech);
        assert(config.audio_key == old.core.audio_key && config.chat_key == old.core.chat_key);
        assert(config.tts_key == old.speech_key);
    }
    config.openai_asr = true;
    config.asr_model = "whisper-1";
    config.tts_model = "tts-1";
    config.tts_voice = "alloy";
    for (bool enable : {false, true}) {
        config.openai_tts = enable;
        assert(SaveProviderConfig(config, error));
        ProviderConfig read;
        assert(LoadProviderConfig(read, error) && read.openai_asr && read.openai_tts == enable);
        assert(read.asr_model == config.asr_model && read.tts_model == config.tts_model && read.tts_voice == config.tts_voice);
        assert(read.audio_key == config.audio_key && read.chat_key == config.chat_key && read.SpeechKey() == config.tts_key);
        assert(read.cache_hours == 72 && read.full_urls);
        for (VoiceApi api : {VoiceApi::Transcribe, VoiceApi::Chat, VoiceApi::Speech})
            assert(read.Endpoint(api) == config.Endpoint(api));
    }
    blob.pop_back();
    assert(ReadProviderConfig(config, error) == ConfigState::Error);
    assert(ClearProviderConfig(error) && ReadProviderConfig(config, error) == ConfigState::Missing);
    puts("Voice NVS v1-v4 migration, v5 mixed protocols, endpoints and key preservation passed.");
}
