#pragma once
#include "voice_memos.h"
#include <memory>

namespace voice::store {
constexpr int kRate = 16000;
constexpr int kSeconds = 30;
constexpr unsigned kMaxMemos = 12;
struct FreeBuffer { void operator()(uint8_t* p) const; };
using Buffer = std::unique_ptr<uint8_t, FreeBuffer>;
Buffer Allocate(size_t bytes);
bool List(std::vector<Memo>& memos);
bool SaveAudio(const Memo& memo, const uint8_t* pcm, size_t bytes);
bool LoadAudio(const Memo& memo, Buffer& wav, size_t& bytes);
bool RetainTranscript(const Memo& memo, const std::string& text);
bool Remove(const Memo& memo);
}  // namespace voice::store
