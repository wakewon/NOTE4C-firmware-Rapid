#include "boards/common/board.h"
#include "common/voice_contract.h"
#include "common/voice_store.h"
#include "freertos/task.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <unistd.h>

using planner::Task;
namespace {
constexpr auto phrase = "明天下午两点到三点半提醒我参加湖畔周刊的读书会";
std::string transcript;
bool fail_asr = false, fail_chat = false, request_done = false;
unsigned asr_calls = 0, chat_calls = 0, listed = 0;
uint32_t provider = 1;
Task original, unfinished;
}

uint32_t esp_random() { static uint32_t id = 100; return ++id; }
int64_t esp_timer_get_time() { return 1000000; }
bool AudioCodec::ReadPcm(int16_t* data, int count) {
    assert(enabled && count == 320);
    ++frames;
    for (int i = 0; i < count; ++i)
        data[i] = frames <= 6 ? -30000 : frames <= 16 ? 0 : (i % 40 < 20 ? amplitude : -amplitude);
    if (frames == 56) voice::FinishRecording();
    return true;
}
namespace reminder { bool PlayRecordingTone(AudioCodec&, bool) { return false; } }
namespace time_zone { int OffsetMinutes() { return 480; } }
namespace official { std::string JobId(const std::string&, uint32_t) { return {}; } }
namespace outlook {
bool AppendCached(std::vector<Task>&, uint32_t&, int) { std::abort(); }
bool Submit(const std::string&, std::string&) { std::abort(); }
uint32_t Revision() { return 0; }
}

namespace voice {
namespace store {
void FreeBuffer::operator()(uint8_t* p) const { free(p); }
Buffer Allocate(size_t n) { return Buffer(static_cast<uint8_t*>(malloc(n))); }
void TrimBuffer(Buffer&, size_t) {}
WavHeader MakeWavHeader(uint32_t) { return {}; }
bool List(std::vector<Memo>& rows) {
    rows = {{42, time(nullptr), 0, "把设计评审改回未完成"}};
    return true;
}
bool LoadAudio(const Memo&, Buffer&, size_t&) { std::abort(); }
bool RetainTranscript(const Memo& m, const std::string&) { assert(m.id == 42); return true; }
bool Remove(const Memo&) { std::abort(); }
}
uint32_t ProviderConfigRevision() { return provider; }
bool LoadProviderConfig(ProviderConfig&, std::string&) { return true; }
bool Transcribe(const ProviderConfig&, const uint8_t*, size_t size, std::string& text, std::string&) {
    ++asr_calls;
    assert(size == 44 + 16000 * 2);  // no startup transient
    if (fail_asr) return false;
    text = transcript;
    return true;
}
bool ExtractIntent(const ProviderConfig&, const std::string& text, int date, int,
                   const std::vector<Task>& open, Intent& intent, std::string&) {
    ++chat_calls;
    listed = open.size();
    assert(text == transcript && date == planner::Today());
    if (fail_chat) return false;
    if (request_done) intent.complete.push_back(unfinished);  // even a misbehaving provider cannot bypass the guard
    else {
        const int tomorrow = planner::AddDays(date, 1);
        intent.add.push_back({0, tomorrow, 840, "参加湖畔周刊的读书会", false, 0,
                              tomorrow, 930, false, planner::ItemKind::Calendar});
    }
    return true;
}
}

static voice::MemoState Speak(const std::string& words, int level = 2000) {
    transcript = words;
    Board::GetInstance().GetAudioCodec()->amplitude = level;
    assert(voice::StartRecording());
    RunWorker();
    RunWorker();
    assert(!voice::MemoWorkerBusy());
    return voice::GetMemoState();
}

int main() {
    using namespace voice;
    char dir[] = "/tmp/note4c-voice.XXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    const int day = planner::Today();
    assert(planner::AddMemoTasks(50, {{0, day, 540, "设计评审", false, 0, day, 600, false,
                                      planner::ItemKind::Calendar}, {0, day, 800, "提交报告"}})
           == planner::Result::Saved);
    std::vector<Task> tasks;
    assert(planner::ReadTasks(tasks) && tasks.size() == 2);
    assert(planner::SetDone(tasks[0].id, true));
    assert(planner::ReadTasks(tasks) && tasks[0].done);
    original = tasks[0];
    unfinished = tasks[1];
    auto rev = planner::Revision();

    assert(RetryMemo(42));  // old durable transcript
    RunWorker();
    assert(GetMemoState().notice.find("仅可新增") != std::string::npos);
    assert(!Speak("把设计评审改回未完成", 50).last_saved_memo);
    assert(!Speak("删除设计评审", 50).last_saved_memo);
    assert(!Speak(phrase, 0).retry_id && asr_calls == 2 && !chat_calls);
    request_done = true;
    assert(!Speak(phrase).last_saved_memo && !listed);
    assert(!Speak("提交报告做完了", 50).last_saved_memo && !listed);
    fail_chat = true;
    const auto retry_done = Speak("提交报告做完了");
    fail_chat = false;
    assert(listed == 1 && RetryMemo(retry_done.retry_id));
    RunWorker();
    assert(!listed && !GetMemoState().last_saved_memo && planner::Revision() == rev);
    request_done = false;
    for (const char* command : {"把设计评审改回未完成", "删除设计评审"}) {
        fail_asr = true;
        auto failed = Speak(command);
        assert(failed.retry_id && failed.memos.front().id == failed.retry_id && failed.memos.size() == 2);
        fail_asr = false;
        assert(RetryMemo(failed.retry_id));
        RunWorker();
        assert(!GetMemoState().retry_id && !RetryMemo(failed.retry_id));
    }
    fail_asr = true;
    auto stale = Speak(phrase);
    auto calls = asr_calls;
    ++provider;
    assert(RetryMemo(stale.retry_id));
    RunWorker();
    assert(asr_calls == calls && GetMemoState().notice.find("变更") != std::string::npos);
    stale = Speak(phrase);
    assert(DeleteMemo(stale.retry_id) && !RetryMemo(stale.retry_id));
    stale = Speak(phrase);
    fail_asr = false;
    fail_chat = true;
    auto failed = Speak(phrase);
    assert(failed.retry_id && failed.memos.front().transcript == phrase && !RetryMemo(stale.retry_id));
    assert(planner::Revision() == rev);

    fail_chat = false;
    calls = asr_calls;
    assert(RetryMemo(failed.retry_id));
    RunWorker();
    assert(!listed && calls == asr_calls && !GetMemoState().retry_id);
    assert(!RetryMemo(failed.retry_id));
    assert(planner::ReadTasks(tasks) && tasks.size() == 3 && tasks[0] == original && tasks[1] == unfinished);
    assert(tasks[2].source_memo == failed.retry_id && tasks[2].minutes == 840 && tasks[2].end_minutes == 930);
    assert(Speak("把设计评审改回未完成").completed);
    request_done = true;
    assert(Speak("提交报告做完了").completed && listed == 2);
    assert(planner::ReadTasks(tasks) && !tasks[0].done && tasks[1].done);
    assert(chdir("/") == 0);
    std::filesystem::remove_all(dir);
    puts("Voice worker retry, edit protection, scheduling and explicit completion passed.");
}
