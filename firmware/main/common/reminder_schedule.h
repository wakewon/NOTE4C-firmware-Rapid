#pragma once
#include "planner.h"
#include <cstdint>
#include <string>

namespace reminder {
// Planner dates are local civil dates in the one fixed offset of time_zone.
constexpr int kHorizon = 24 * 3600;
constexpr int kGrace = 10 * 60;
constexpr int kCacheRetry = 6 * 3600;
constexpr size_t kCacheBytes = 512 * 1024;
constexpr size_t kCacheSlots = 12;
constexpr size_t kCacheSampleLimit = 30 * 8000;
int64_t StartEpoch(const planner::Task& task);
bool IsDue(const planner::Task& task, int64_t now);
bool InCacheWindow(const planner::Task& task, int64_t now);
std::string SpeechText(const planner::Task& task);
std::string CacheName(const planner::Task& task);
bool IsCacheName(const char* name);
uint8_t EncodeSample(int16_t pcm);
int16_t DecodeSample(uint8_t code);
}  // namespace reminder
