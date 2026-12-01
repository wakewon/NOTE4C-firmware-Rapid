#pragma once

#include <string_view>

#include "voice_provider.h"

namespace voice::contract {
constexpr size_t kMaxTranscriptBytes = 4096;
enum class ReopenResult { Other, Matched, Ambiguous };
ReopenResult ResolveReopen(std::string_view transcript, const std::vector<planner::Task>& tasks,
                           planner::Task& match);
bool ValidText(std::string_view text, size_t max_bytes);
bool ValidWav(const uint8_t* wav, size_t size);
std::string JsonString(std::string_view text);
bool ParseTranscript(const std::string& body, std::string& transcript);
// Additions only, as before completion was supported.
bool ParseTasksResponse(const std::string& body, std::vector<planner::Task>& tasks, std::string& error);
// listed: the tasks numbered 1..N in the request. "done" may only name those.
bool ParseIntentResponse(const std::string& body, const std::vector<planner::Task>& listed, Intent& intent,
                         std::string& error);
}  // namespace voice::contract
