#pragma once

#include <string_view>

#include "voice_provider.h"

namespace voice::contract {
constexpr size_t kMaxTranscriptBytes = 4096;
bool RequestsAddition(std::string_view transcript);
enum class ReopenResult { Other, Matched, Ambiguous };
ReopenResult ResolveReopen(std::string_view transcript, const std::vector<planner::Task>& tasks,
                           planner::Task& match);
// A recognized delete command never falls through to model-generated additions.
bool DeleteCommand(std::string_view transcript, std::string& name);
const planner::Task* UniqueDeleteTarget(std::string_view name, const std::vector<planner::Task>& tasks);
bool ValidText(std::string_view text, size_t max_bytes);
bool ValidWav(const uint8_t* wav, size_t size);
std::string TranscriptionPrefix(const ProviderConfig& cfg, const std::string& boundary);
std::string SpeechRequest(const ProviderConfig& cfg, const std::string& text);
std::string JsonString(std::string_view text);
bool ParseTranscript(const std::string& body, std::string& transcript);
// Additions only, as before completion was supported.
bool ParseTasksResponse(const std::string& body, std::vector<planner::Task>& tasks, std::string& error);
// listed: the tasks numbered 1..N in the request. "done" may only name those.
bool ParseIntentResponse(const std::string& body, const std::vector<planner::Task>& listed, Intent& intent,
                         std::string& error);
}  // namespace voice::contract
