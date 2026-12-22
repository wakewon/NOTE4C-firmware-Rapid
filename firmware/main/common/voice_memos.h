#pragma once

#include "common/planner.h"
#include <cstdint>
#include <string>
#include <vector>

namespace voice {
enum class Activity { Idle, Recording, Connecting, Transcribing, Extracting };

struct Memo {
    uint32_t id = 0;
    int64_t created = 0;
    int duration_ms = 0;
    std::string transcript;
};
struct MemoState {
    std::vector<Memo> memos;
    uint32_t retry_id = 0;  // If present, the first row is this session's failed request.
    Activity activity = Activity::Idle;
    uint32_t active_id = 0;
    size_t buffered = 0;  // Live recordings waiting behind the current request, in RAM only.
    std::string notice;
    uint32_t last_saved_memo = 0;
    std::vector<planner::Task> added;  // Most recent committed batch shown on the screen.
    bool removed = false;
    bool completed = false;            // `added` lists items whose completion state was requested.
};
MemoState GetMemoState();
uint32_t MemoRevision();
bool MemoBusy();
// Only the recording/transcription worker, not a reminder on the speaker.
bool MemoWorkerBusy();
bool AudioInUse();
bool RecordingAudioActive();
bool StartRecording();
// Physical release is consumed immediately, even during display refresh or boot.
void FinishRecording();
bool RetryMemo(uint32_t id);
bool DeleteMemo(uint32_t id);
bool TryClaimReminderAudio(bool after_recording = false);
void ReleaseReminderAudio();
}  // namespace voice
