#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "planner.h"

namespace voice {

enum class VoiceApi { Transcribe, Chat, Speech };
constexpr int kLegacyCacheHours = 24;
constexpr bool ValidCacheHours(int hours) {
    return hours == 0 || hours == 1 || hours == 3 || hours == 6 ||
           hours == 12 || hours == 24 || hours == 48 || hours == 72;
}
struct ProviderConfig {
    std::string audio_base = "https://api.deepseek.com";
    std::string chat_base = "https://api.deepseek.com";
    std::string chat_model = "deepseek-flash";
    std::string audio_key;
    std::string chat_key;
    bool allow_lan_mock = false;
    int cache_hours = 0;
    bool full_urls = false;
    std::string tts_url, tts_key;
    bool openai_asr = false, openai_tts = false;
    std::string asr_model, tts_model, tts_voice;
    std::string Endpoint(VoiceApi api) const;
    const std::string& SpeechKey() const;
};

// What one dictation asks for: new items, or completing items that were
// listed in the request. Never both.
struct Intent {
    std::vector<planner::Task> add;
    std::vector<planner::Task> complete;  // copies of the listed tasks
};
constexpr size_t kMaxListedTasks = 20;

std::string ProviderOrigin(std::string_view url);
enum class KeyReuse { Independent, ChatForTranscription, TranscriptionForChat };
bool ResolveProviderKeys(ProviderConfig& next, const ProviderConfig* previous, KeyReuse reuse, std::string& error);
bool ValidateProviderConfig(const ProviderConfig& config, std::string& error);
// Views borrow text. Synthesize and play each chunk before requesting the next.
bool SplitSpeechText(std::string_view text, std::vector<std::string_view>& chunks);
// Blocking calls for the voice worker. No call mutates the planner store.
bool Transcribe(const ProviderConfig& config, const uint8_t* wav, size_t wav_size, std::string& text,
                std::string& error);
// open_tasks are the recording day's unfinished items, at most
// kMaxListedTasks, in the order they are numbered for the model.
bool ExtractIntent(const ProviderConfig& config, const std::string& transcript, int reference_date,
                   int reference_minutes, const std::vector<planner::Task>& open_tasks, Intent& intent,
                   std::string& error);
// A due alert has a shorter deadline than a background prefetch. Only transport
// failures and transient server responses are eligible for its one quick retry.
struct SpeechAttempt { int timeout_ms; bool retryable = false; };
bool Synthesize(const ProviderConfig& config, const std::string& text, std::vector<int16_t>& pcm16k,
                std::string& error, SpeechAttempt* attempt = nullptr);
}  // namespace voice
