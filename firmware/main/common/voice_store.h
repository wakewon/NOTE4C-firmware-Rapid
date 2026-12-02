#pragma once
#include "voice_memos.h"
#include <algorithm>
#include <array>
#include <memory>

namespace voice::store {
constexpr int kRate = 16000;
constexpr int kSeconds = 30;
constexpr unsigned kMaxMemos = 12;
constexpr size_t kMaxPcmBytes = kRate * kSeconds * sizeof(int16_t);
// Allow for filesystem overhead and enough space to publish the transcript
// before removing its source recording.
inline size_t RecordingBudget(size_t total, size_t used) {
    const size_t reserve = std::max<size_t>(total / 8, 192 * 1024) + 44;
    return used < total && total - used > reserve ? total - used - reserve : 0;
}
// Budgets exclude the 44-byte WAV header reserved above.
size_t FullRecordingBudget();
size_t RecordingPcmLimit(size_t budget);
struct FreeBuffer { void operator()(uint8_t* p) const; };
using Buffer = std::unique_ptr<uint8_t, FreeBuffer>;
Buffer Allocate(size_t bytes);
using WavHeader = std::array<uint8_t, 44>;
WavHeader MakeWavHeader(uint32_t pcm_bytes);
void TrimBuffer(Buffer& buffer, size_t bytes);
bool List(std::vector<Memo>& memos);
bool SaveAudio(const Memo& memo, const uint8_t* pcm, size_t bytes, size_t raw_budget = kMaxPcmBytes);
bool LoadAudio(const Memo& memo, Buffer& wav, size_t& bytes);
bool RetainTranscript(const Memo& memo, const std::string& text);
bool Remove(const Memo& memo);
}  // namespace voice::store
