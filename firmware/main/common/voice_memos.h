#pragma once

#include "common/planner.h"
#include <cstdint>
#include <string>
#include <vector>

namespace voice {
enum class Activity { Idle, Recording, Playing, Transcribing, Extracting, Speaking };

struct Memo {
    uint32_t id = 0;
    int64_t created = 0;
    int duration_ms = 0;
    std::string transcript;
};
struct MemoState {
    std::vector<Memo> memos;
    Activity activity = Activity::Idle;
    uint32_t active_id = 0;
    uint32_t draft_id = 0;
    planner::Task draft;
    std::string notice;
};
MemoState GetMemoState();
uint32_t MemoRevision();
bool MemoBusy();
bool StartRecording();
void StopAudio();
bool PlayMemo(uint32_t id);
bool TranscribeMemo(uint32_t id);
bool ExtractMemo(uint32_t id);
bool SpeakMemo(uint32_t id);
bool DeleteMemo(uint32_t id);
bool ConfirmDraft(uint32_t id);
void CancelDraft();
}  // namespace voice
