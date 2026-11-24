#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "planner.h"

namespace voice {

struct ProviderConfig {
    std::string audio_base = "https://api.deepseek.com";
    std::string chat_base = "https://api.deepseek.com";
    std::string chat_model = "deepseek-flash";
    std::string audio_key;
    std::string chat_key;
    bool allow_lan_mock = false;
    bool cache_reminders = true;
};

bool ValidateProviderConfig(const ProviderConfig& config, std::string& error);
// Views borrow text. Synthesize and play each chunk before requesting the next.
bool SplitSpeechText(std::string_view text, std::vector<std::string_view>& chunks);
// Blocking calls for the voice worker. No call mutates the planner store.
bool Transcribe(const ProviderConfig& config, const uint8_t* wav, size_t wav_size, std::string& text,
                std::string& error);
bool ExtractTasks(const ProviderConfig& config, const std::string& transcript, int reference_date,
                 std::vector<planner::Task>& tasks, std::string& error, int reference_minutes = -1);
bool Synthesize(const ProviderConfig& config, const std::string& text, std::vector<int16_t>& pcm16k,
                std::string& error);
}  // namespace voice
