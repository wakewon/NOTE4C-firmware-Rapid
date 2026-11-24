#include "voice_memos.h"

#include "application.h"
#include "audio/audio_codec.h"
#include "boards/common/board.h"
#include "boards/zectrix-s3-epaper-4.2/FT/factory_test_service.h"
#include "voice_provider.h"
#include "voice_settings.h"
#include "voice_store.h"
#include "wifi_manager.h"

#include <esp_random.h>
#include <esp_spiffs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include <atomic>
#include <ctime>
#include <mutex>

namespace voice {
namespace {
std::mutex mutex;
MemoState state;
bool loaded = false;
std::atomic<uint32_t> revision{1};
std::atomic<bool> busy{false}, recording_audio{false}, reminder_audio{false}, released{false};

void Notice(const std::string& text) {
    state.notice = text;
    ++revision;
}
bool Load() {
    if (loaded) return true;
    loaded = store::List(state.memos);
    // Snapshot reads can retry a transient failure. Publishing the same error
    // would itself schedule another render and another storage scan.
    if (!loaded && state.notice != "无法读取备忘存储") Notice("无法读取备忘存储");
    return loaded;
}
auto Find(uint32_t id) {
    return std::find_if(state.memos.begin(),state.memos.end(),[id](const Memo& m){ return m.id == id; });
}
int LocalDate(time_t t) {
    struct tm local{};
    if (t <= 0 || !localtime_r(&t,&local) || local.tm_year < 120 || local.tm_year > 199) return 0;
    return (local.tm_year+1900)*10000 + (local.tm_mon+1)*100 + local.tm_mday;
}
void PowerDownAudio() {
    Application::GetInstance().Schedule([] { Application::GetInstance().PowerDownUnusedAudio(); });
}

void SetActivity(Activity activity) {
    std::lock_guard lock(mutex);
    state.activity = activity;
    ++revision;
}

void ReleaseMicrophone() {
    if (recording_audio.exchange(false)) PowerDownAudio();
}

std::string Record(Memo& memo) {
    size_t total = 0, used = 0;
    if (esp_spiffs_info("assets",&total,&used)!=ESP_OK || total <= used) return "无法读取可用空间";
    const size_t reserve = std::max<size_t>(total/8,192*1024);
    if (total-used <= reserve + 2*store::kRate + 44) return "空间不足，请先清理相册或备忘";
    const size_t limit = std::min<size_t>(store::kRate*store::kSeconds,(total-used-reserve-44)/2);
    auto buffer = store::Allocate(limit*sizeof(int16_t));
    if (!buffer) return "录音内存不足";
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->input_enabled() || codec->output_enabled()) return "音频正在使用，请稍后重试";
    codec->EnableInput(true);
    size_t samples = 0;
    constexpr size_t block = 320;
    bool ok = codec->input_enabled();
    if (ok && !released.load()) Board::GetInstance().FlashActivityLed();
    while (ok && samples < limit && !released.load()) {
        const auto n = std::min(block, limit-samples);
        ok = codec->ReadPcm(reinterpret_cast<int16_t*>(buffer.get())+samples,n);
        if (ok) samples += n;
    }
    codec->EnableInput(false);
    ReleaseMicrophone();
    if (!ok) return "麦克风读取失败";
    if (samples < store::kRate/10) return "录音太短，未保存";
    SetActivity(Activity::Saving);
    memo.duration_ms = samples*1000/store::kRate;
    if (!store::SaveAudio(memo,buffer.get(),samples*2)) return "保存失败，请检查可用空间";
    return {};
}
bool Connected(const ProviderConfig& config) {
    if (config.allow_lan_mock || WifiManager::GetInstance().IsConnected()) return true;
    SetActivity(Activity::Connecting);
    if (!Application::GetInstance().RequestVoiceConnection()) return false;
    for (int i = 0; i < 40; ++i) {
        vTaskDelay(pdMS_TO_TICKS(250));
        if (WifiManager::GetInstance().IsConnected()) return true;
    }
    return false;
}

std::string Process(Memo& memo, std::string& saved_notice, std::vector<planner::Task>& added) {
    // If power was lost between committing the tasks and unlinking the
    // request, cleanup on retry needs neither network access nor another model call.
    std::vector<planner::Task> tasks;
    if (!planner::ReadTasks(tasks)) return "日程存储不可用，请重试";
    const bool already_added = std::any_of(tasks.begin(), tasks.end(), [&](const planner::Task& task) {
        return task.source_memo == memo.id;
    });
    if (already_added) {
        for (const auto& task : tasks) if (task.source_memo == memo.id) added.push_back(task);
        saved_notice = "事项已在日程中";
    } else {
        // Older firmware saved both text and WAV. Migrate these only upon
        // explicit processing, just like queued recordings created offline.
        if (!memo.transcript.empty() && !store::RetainTranscript(memo, memo.transcript))
            return "转写保存失败，请重试";
        ProviderConfig config;
        std::string error;
        if (!LoadProviderConfig(config, error)) return error.empty() ? "请先配置语音服务" : error;
        if (!Connected(config)) return "已暂存，联网后选择重试";
        if (memo.transcript.empty()) {
            SetActivity(Activity::Transcribing);
            store::Buffer wav;
            size_t bytes = 0;
            if (!store::LoadAudio(memo, wav, bytes)) return "无法读取暂存录音";
            std::string text;
            if (!Transcribe(config, wav.get(), bytes, text, error)) return error.empty() ? "转写失败" : error;
            if (!store::RetainTranscript(memo, text)) return "转写保存失败，请重试";
            memo.transcript = std::move(text);
        }

        SetActivity(Activity::Extracting);
        struct tm local{};
        time_t recorded = memo.created;
        const int date = LocalDate(recorded);
        if (!date || !localtime_r(&recorded, &local)) return "录音时未校时，可查看文字后手动添加";
        tasks.clear();
        if (!ExtractTasks(config, memo.transcript, date, tasks, error, local.tm_hour * 60 + local.tm_min))
            return error.empty() ? "时间不明确，请重新录制或手动添加" : error;
        const auto result = planner::AddMemoTasks(memo.id, tasks);
        if (result != planner::Result::Saved)
            return result == planner::Result::Full ? "日程已满，清理后重试" : "事项写入失败，请重试";
        saved_notice = tasks.size() == 1 ? "已加入日程 · " + tasks.front().title
                                      : "已加入日程 · 共 " + std::to_string(tasks.size()) + " 项";
        added = std::move(tasks);
    }
    return store::Remove(memo) ? "" : "事项已保存，暂存清理待重试";
}

void Work(void*) {
    [] {
        Memo memo;
        bool recording;
        {
            std::lock_guard lock(mutex);
            recording = state.activity == Activity::Recording;
            if (recording) {
                memo.id = state.active_id;
                const auto now = time(nullptr);
                memo.created = LocalDate(now) ? now : 0;
            } else {
                memo = *Find(state.active_id);
            }
        }

        std::string error;
        if (recording) {
            error = Record(memo);
            ReleaseMicrophone();  // Also release if setup failed before opening the codec.
            if (error.empty()) {
                std::lock_guard lock(mutex);
                state.memos.insert(state.memos.begin(), memo);
                state.activity = Activity::Transcribing;
                ++revision;
            }
        }
        std::string saved_notice;
        std::vector<planner::Task> added;
        if (error.empty()) error = Process(memo, saved_notice, added);
        std::lock_guard lock(mutex);
        auto item = Find(memo.id);
        if (item != state.memos.end()) {
            if (error.empty()) state.memos.erase(item);
            else {
                item->transcript = std::move(memo.transcript);
                // Reconcile a published .req if source unlink failed partway.
                loaded = false;
            }
        }
        if (!added.empty()) {
            state.added = std::move(added);
            state.last_saved_memo = memo.id;
        }
        state.activity = Activity::Idle;
        state.active_id = 0;
        Notice(error.empty() ? saved_notice : error);
        busy.store(false);
    }();  // Destroy PSRAM buffers, tasks and strings before deleting the FreeRTOS task.
    vTaskDelete(nullptr);
}

bool Start(bool recording, uint32_t id) {
    std::lock_guard lock(mutex);
    if (busy.load() || !Load()) return false;
    if (FactoryTestService::Instance().IsRunning()) { Notice("工厂自检正在使用音频"); return false; }
    if (recording) {
        if (reminder_audio.load()) { Notice("正在播放提醒，播完后再按住录音"); return false; }
        if (state.memos.size() >= store::kMaxMemos) { Notice("待处理已满，请先处理或删除"); return false; }
        std::vector<planner::Task> tasks;
        if (!planner::ReadTasks(tasks)) { Notice("日程存储不可用，请重试"); return false; }
        // A deleted recording can still own a live task. Reusing its ID
        // would make a genuinely new dictation look like a committed retry.
        do { id = esp_random(); }
        while (!id || Find(id) != state.memos.end() ||
               std::any_of(tasks.begin(), tasks.end(), [id](const planner::Task& t) { return t.source_memo == id; }));
        recording_audio.store(true);
        released.store(false);
    } else if (Find(id) == state.memos.end()) {
        Notice("找不到这条暂存");
        return false;
    }
    state.activity = recording ? Activity::Recording : Activity::Extracting;
    state.active_id = id;
    state.last_saved_memo = 0;
    state.added.clear();
    busy.store(true);
    Notice("");
    if (xTaskCreate(Work, "voice_memo", 12 * 1024, nullptr, 4, nullptr) == pdPASS) return true;
    busy.store(false);
    recording_audio.store(false);
    state.activity = Activity::Idle;
    state.active_id = 0;
    Notice("无法启动语音任务");
    return false;
}
}  // namespace

MemoState GetMemoState() { std::lock_guard lock(mutex); Load(); return state; }
uint32_t MemoRevision() { return revision.load(); }
bool MemoBusy() { return busy.load() || reminder_audio.load(); }
bool RecordingAudioActive() { return recording_audio.load(); }
bool AudioInUse() { return recording_audio.load() || reminder_audio.load(); }
bool StartRecording() { return Start(true, 0); }
void FinishRecording() { released.store(true); }
bool RetryMemo(uint32_t id) { return Start(false, id); }

bool TryClaimReminderAudio() {
    std::lock_guard lock(mutex);
    if (AudioInUse() || FactoryTestService::Instance().IsRunning()) return false;
    reminder_audio.store(true);
    return true;
}
void ReleaseReminderAudio() {
    reminder_audio.store(false);
    PowerDownAudio();
}

bool DeleteMemo(uint32_t id) {
    std::lock_guard lock(mutex);
    if (busy.load() || !Load()) return false;
    auto it = Find(id);
    if (it == state.memos.end()) return false;
    if (!store::Remove(*it)) {
        loaded = false;
        Notice("删除失败，请重试");
        return false;
    }
    state.memos.erase(it);
    Notice("暂存已删除");
    return true;
}
}  // namespace voice
