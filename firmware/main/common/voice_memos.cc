#include "voice_memos.h"

#include "application.h"
#include "audio/audio_codec.h"
#include "boards/common/board.h"
#include "boards/zectrix-s3-epaper-4.2/FT/factory_test_service.h"
#include "reminders.h"
#include "outlook_sync.h"
#include "official_todos.h"
#include "time_zone.h"
#include "voice_provider.h"
#include "voice_contract.h"
#include "voice_input.h"
#include "voice_settings.h"
#include "voice_store.h"
#include "wifi_manager.h"

#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include <atomic>
#include <ctime>
#include <cstring>
#include <deque>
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
    if (!loaded && !busy.load() && state.notice.empty()) Notice("无法读取备忘存储");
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

struct Job {
    Memo memo;
    store::Buffer wav;
    size_t bytes = 0;
    int64_t captured_us = 0;
    bool legacy = false;
    bool retry = false;
    bool retryable = false;
    uint32_t provider_revision = 0;
    bool removed = false;
};

// One failed submission can be retried explicitly until the next capture
// or sleep. Never put new recordings or their transcripts in SPIFFS.
Job pending;
constexpr size_t kBufferLimit = 2;
std::deque<Job> queue;
uint32_t capture_id = 0, processing_id = 0;
bool processing = false;
Activity phase = Activity::Idle;
unsigned finished_count = 0, failed_count = 0;
std::string first_error;

void PublishActivity() {
    state.active_id = capture_id ? capture_id : processing_id;
    state.activity = capture_id ? Activity::Recording : phase;
    state.buffered = queue.size();
    busy.store(capture_id || processing);
    ++revision;
}

void SetActivity(Activity activity) {
    std::lock_guard lock(mutex);
    phase = activity;
    PublishActivity();
}

void ReleaseMicrophone() {
    if (recording_audio.exchange(false)) PowerDownAudio();
}

std::string Record(Job& job) {
    constexpr size_t limit = store::kMaxPcmBytes / sizeof(int16_t);
    constexpr size_t prefix = sizeof(store::WavHeader);
    job.wav = store::Allocate(prefix + store::kMaxPcmBytes);
    if (!job.wav) return "录音内存不足，请稍后再说";
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->input_enabled() || codec->output_enabled()) return "音频正在使用，请稍后重试";
    if (released.load()) return "录音太短，请再说一次";
    codec->EnableInput(true);
    size_t samples = 0;
    constexpr size_t block = 320;
    auto* pcm = reinterpret_cast<int16_t*>(job.wav.get() + prefix);
    bool ok = codec->input_enabled() && codec->ReadPcm(pcm, block);
    if (ok && !released.load() && reminder::PlayRecordingTone(*codec, true)) {
        // 麦克风和功放共用双工 I2S，丢弃提示音期间可能排入 RX DMA 的帧。
        for (int i = 0; ok && !released.load() && i < AUDIO_CODEC_DMA_DESC_NUM; ++i)
            ok = codec->ReadPcm(pcm, AUDIO_CODEC_DMA_FRAME_NUM);
    } else {
        // Without a cue, the first ~100 ms after powering the ES8311 can
        // still be at full scale. Let it settle before signaling readiness.
        for (int i = 1; ok && !released.load() && i < 6; ++i)
            ok = codec->ReadPcm(pcm, block);
    }
    const bool started = ok && !released.load();
    if (started) Board::GetInstance().FlashActivityLed();
    while (ok && samples < limit && !released.load()) {
        const auto n = std::min(block, limit-samples);
        ok = codec->ReadPcm(pcm + samples, n);
        if (ok) samples += n;
    }
    if (started) {
        Board::GetInstance().FlashActivityLed();
        // PCM 采集已结束，保留已打开的编解码器直到结束音播完。
        reminder::PlayRecordingTone(*codec, false);
    }
    codec->EnableInput(false);
    ReleaseMicrophone();
    if (!ok) return "麦克风读取失败";
    if (samples < store::kRate/10) return "录音太短，请再说一次";
    job.memo.duration_ms = samples * 1000 / store::kRate;
    const auto header = store::MakeWavHeader(samples * sizeof(int16_t));
    memcpy(job.wav.get(), header.data(), header.size());
    job.bytes = prefix + samples * sizeof(int16_t);
    store::TrimBuffer(job.wav, job.bytes);
    return {};
}

std::string Process(Job& job, std::string& saved_notice, std::vector<planner::Task>& added,
                    bool& completed) {
    auto& memo = job.memo;
    // If power was lost between committing the tasks and unlinking the
    // request, cleanup on retry needs neither network access nor another model call.
    std::vector<planner::Task> tasks;
    if (!planner::ReadTasks(tasks)) return "日程存储不可用，请重试";
    const bool already_added = std::any_of(tasks.begin(), tasks.end(), [&](const planner::Task& task) {
        return task.source_memo == memo.id;
    });
    if (already_added || planner::MemoRecorded(memo.id)) {
        for (const auto& task : tasks) if (task.source_memo == memo.id) added.push_back(task);
        saved_notice = "事项已在日程中";
    } else {
        // Older firmware saved both text and WAV. Migrate them on explicit retry.
        if (job.legacy && !memo.transcript.empty() && !store::RetainTranscript(memo, memo.transcript))
            return "转写保存失败，请重试";
        ProviderConfig config;
        std::string error;
        const bool replay = job.legacy || job.retry;
        bool clear_audio = false;
        if (!replay && job.wav) {
            constexpr auto prefix = sizeof(store::WavHeader);
            static_assert(store::kRate == 16000);
            auto* pcm = reinterpret_cast<int16_t*>(job.wav.get() + prefix);
            auto levels = input::Prepare({pcm, (job.bytes - prefix) / sizeof(int16_t)});
            ESP_LOGI("VoiceMemo", "capture ms=%d floor=%d active=%d gain=%d edits=%d",
                     memo.duration_ms, levels.floor, levels.active, levels.gain, levels.ClearForEdits());
            if (!levels.Usable()) return "声音太小或噪声过大，请靠近再说";
            clear_audio = levels.ClearForEdits();
        }
        bool provider_ready = false;
        auto connect = [&] {
            if (provider_ready) return true;
            const auto config_revision = ProviderConfigRevision();
            if (!LoadProviderConfig(config, error)) {
                if (error.empty()) error = "请先配置语音服务";
                return false;
            }
            if (config_revision != ProviderConfigRevision() ||
                (job.retry && job.provider_revision != config_revision)) {
                error = "语音服务已变更，请重新录音";
                return false;
            }
            job.provider_revision = config_revision;
            SetActivity(Activity::Connecting);
            if (Application::GetInstance().WaitForVoiceConnection(config.allow_lan_mock, 30000) != Application::VoiceConnection::Ready) {
                job.retryable = true;
                error = "Wi-Fi 未连接，请检查网络后再试";
                return false;
            }
            provider_ready = true;
            return true;
        };
        if (memo.transcript.empty()) {
            if (!connect()) return error;
            SetActivity(Activity::Transcribing);
            if (job.legacy && !store::LoadAudio(memo, job.wav, job.bytes)) return "无法读取原有录音";
            std::string text;
            if (!Transcribe(config, job.wav.get(), job.bytes, text, error)) {
                job.retryable = true;
                return error.empty() ? "转写失败" : "转写失败 · " + error;
            }
            job.wav.reset();
            if (job.legacy && !store::RetainTranscript(memo, text)) return "转写保存失败，请重试";
            memo.transcript = std::move(text);
        }

        // Match commands against a fresh snapshot after the network round trip.
        uint32_t current_revision;
        if (!planner::ReadTasks(tasks, &current_revision)) return "日程存储不可用，请重试";
        if (!connect()) return error;
        SetActivity(Activity::Extracting);
        // A replay may refer to a completely different task list. Enforce
        // the same limit for local commands and model-selected completions.
        const bool addition = contract::RequestsAddition(memo.transcript);
        const char* blocked = replay ? "重试仅可新增，修改原事项请重新录音" :
            !clear_audio ? "声音不清，未修改原事项，请靠近再说" :
            addition ? "新增和修改请分开说，原事项未改动" : nullptr;
        std::string name;
        if (contract::DeleteCommand(memo.transcript, name)) {
            if (blocked) return blocked;
            uint32_t calendar_revision;
            if (!outlook::AppendCached(tasks, calendar_revision, time_zone::OffsetMinutes()))
                return "日历读取失败，请再试";
            const auto* match = contract::UniqueDeleteTarget(name, tasks);
            if (!match) return "请说出要删除事项的唯一完整标题";
            if (match->kind == planner::ItemKind::Todo && match->calendar == planner::CalendarLink::Linked &&
                match->cloud_id)
                return "待办已关联日历，请在网页选择要删除的副本";
            if (match->calendar == planner::CalendarLink::Sending || match->delivery == planner::Delivery::Sending)
                return "事项正在同步，请稍后再说";
            if (planner::Revision() != current_revision || outlook::Revision() != calendar_revision)
                return "事项已变化，请核对后再说";
            if (!match->cal_scope && !match->event_key.empty()) {
                const auto key = official::JobId(Board::GetInstance().GetUuid(), memo.id);
                const auto command = "{\"op\":\"delete\",\"job\":" + contract::JsonString(key) +
                    ",\"id\":" + contract::JsonString(match->event_key) + ",\"etag\":" + contract::JsonString(match->event_version) + "}";
                if (!outlook::Submit(command, error)) return error;
            } else if (planner::ChangeTask(planner::Operation::Remove, *match, current_revision) != planner::Result::Saved) {
                return "事项已变化或无法删除，请核对";
            }
            job.removed = true;
            added.push_back(*match);
            saved_notice = "已提交删除 · " + match->title;
            return {};
        }
        planner::Task target;
        const auto command = contract::ResolveReopen(memo.transcript, tasks, target);
        if (command == contract::ReopenResult::Ambiguous) return "请说出要恢复的唯一事项名称";
        if (command == contract::ReopenResult::Matched) {
            if (blocked) return blocked;
            const bool was_done = target.done;
            target.done = false;
            const auto result = planner::ChangeTask(planner::Operation::Check, target, current_revision);
            if (result != planner::Result::Saved) return "事项有变化，请重新核对";
            saved_notice = (was_done ? "已恢复未完成 · " : "原已是未完成 · ") + target.title;
            completed = true;
            added.push_back(std::move(target));
            return "";
        }
        struct tm local{};
        time_t recorded = memo.created;
        if (!recorded && !job.legacy && LocalDate(time(nullptr)))
            recorded = time(nullptr) - (esp_timer_get_time() - job.captured_us) / 1000000;
        const int date = LocalDate(recorded);
        if (!date || !localtime_r(&recorded, &local)) return "录音时未校时，请校时后再说";
        // The model may also be told that something on this day is done. It
        // sees the day's unfinished items, numbered, and may only name those.
        std::vector<planner::Task> open;
        if (!blocked) {
            for (const auto* task : planner::TasksOnDate(tasks, date)) {
                if (task->kind != planner::ItemKind::Holiday && !task->done && open.size() < kMaxListedTasks)
                    open.push_back(*task);
            }
        }
        Intent intent;
        if (!ExtractIntent(config, memo.transcript, date, local.tm_hour * 60 + local.tm_min, open, intent, error)) {
            job.retryable = true;
            return error.empty() ? "日程解析失败，请重新录制" : "日程解析失败 · " + error;
        }
        if (!intent.complete.empty()) {
            if (blocked) return blocked;
            const auto result = planner::CompleteTasks(intent.complete);
            if (result == planner::Result::Missing || result == planner::Result::Conflict)
                return "待办已在别处修改，请重试";
            if (result != planner::Result::Saved) return "待办保存失败，请重试";
            saved_notice = intent.complete.size() == 1
                ? "已完成 · " + intent.complete.front().title
                : "已完成 " + std::to_string(intent.complete.size()) + " 项待办";
            added = std::move(intent.complete);
            for (auto& task : added) task.done = true;
            completed = true;
        } else {
            const auto result = planner::AddMemoTasks(memo.id, intent.add);
            if (result != planner::Result::Saved)
                return result == planner::Result::Full ? "日程已满，清理后重试" : "事项写入失败，请重试";
            const auto calendars = std::count_if(intent.add.begin(), intent.add.end(), [](const auto &t) {
                return t.kind == planner::ItemKind::Calendar;
            });
            saved_notice = "已存 " + std::to_string(intent.add.size() - calendars) + " 待办 " +
                           std::to_string(calendars) + " 日程";
            added = std::move(intent.add);
        }
    }
    return {};
}

void BeginBurst() {
    pending = {};
    if (busy.load()) return;
    finished_count = failed_count = 0;
    first_error.clear();
    state.last_saved_memo = 0;
    state.added.clear();
    state.notice.clear();
    state.completed = false;
    state.removed = false;
}

void Report(const std::string& error, const std::string& success) {
    ++finished_count;
    if (!error.empty()) {
        if (failed_count == 0) first_error = error;
        ++failed_count;
    }
    if (failed_count) {
        state.last_saved_memo = 0;
        state.added.clear();
        Notice(finished_count == 1 ? first_error :
               std::to_string(finished_count) + " 条中 " + std::to_string(failed_count) + " 条失败：" + first_error);
    } else {
        Notice(finished_count == 1 ? success : "已处理 " + std::to_string(finished_count) + " 条语音");
    }
}

void Work(void*) {
    for (;;) {
        Job job;
        {
            std::lock_guard lock(mutex);
            if (queue.empty()) {
                processing = false;
                processing_id = 0;
                phase = Activity::Idle;
                PublishActivity();
                break;
            }
            job = std::move(queue.front());
            queue.pop_front();
            processing_id = job.memo.id;
            phase = Activity::Connecting;
            PublishActivity();
        }
        std::string notice, error;
        std::vector<planner::Task> added;
        bool completed = false;
        try {
            error = Process(job, notice, added, completed);
            if (error.empty() && job.legacy && !store::Remove(job.memo))
                error = "事项已处理，原有备忘清理失败";
        } catch (const std::bad_alloc&) {
            error = "处理内存不足，请稍后再试";
        }
        ESP_LOGI("VoiceMemo", "source=%s result=%s",
                 job.legacy ? "legacy" : job.retry ? "retry" : "live",
                 !error.empty() ? "failed" : job.removed ? "delete" : !completed ? "add" :
                 !added.empty() && added.front().done ? "complete" : "reopen");
        Application::GetInstance().NoticeVoiceNetworkWork();
        std::lock_guard lock(mutex);
        if (job.legacy) loaded = false;  // Reload the durable transcript or removal.
        if (error.empty()) {
            state.added = std::move(added);
            state.completed = completed;
            state.removed = job.removed;
            state.last_saved_memo = job.memo.id;
        } else if (job.retryable && !job.legacy && !job.retry && !finished_count && !capture_id && queue.empty()) {
            pending = std::move(job);
        }
        Report(error, notice);
    }
    vTaskDelete(nullptr);
}

// Called with mutex held. The worker only exists while there is a submission.
bool Enqueue(Job&& job) {
    try { queue.push_back(std::move(job)); }
    catch (const std::bad_alloc&) { return false; }
    if (!processing) {
        processing = true;
        phase = Activity::Connecting;
        if (xTaskCreate(Work, "voice_submit", 28 * 1024, nullptr, 4, nullptr) != pdPASS) {
            queue.pop_back();
            processing = false;
            phase = Activity::Idle;
            return false;
        }
    }
    PublishActivity();
    return true;
}

void Capture(void*) {
    {
        Job job;
        {
            std::lock_guard lock(mutex);
            job.memo.id = capture_id;
        }
        job.captured_us = esp_timer_get_time();
        const auto now = time(nullptr);
        job.memo.created = LocalDate(now) ? now : 0;
        std::string error;
        try {
            ProviderConfig cfg;
            if (LoadProviderConfig(cfg, error)) {
                // Start joining during dictation; a ready recording is submitted on release.
                if (!WifiManager::GetInstance().IsConnected()) Application::GetInstance().RequestVoiceConnection();
                error = Record(job);
            }
        } catch (const std::bad_alloc&) {
            error = "录音内存不足，请稍后再说";
        }
        ReleaseMicrophone();
        std::lock_guard lock(mutex);
        capture_id = 0;
        if (error.empty() && !Enqueue(std::move(job))) error = "无法提交语音，请再说一次";
        if (!error.empty()) Report(error, {});
        PublishActivity();
    }
    vTaskDelete(nullptr);
}
}  // namespace

MemoState GetMemoState() {
    std::lock_guard lock(mutex);
    Load();
    auto snapshot = state;
    if (pending.memo.id) {
        snapshot.retry_id = pending.memo.id;
        snapshot.memos.insert(snapshot.memos.begin(), pending.memo);
    }
    return snapshot;
}
uint32_t MemoRevision() { return revision.load(); }
bool MemoBusy() { return busy.load() || reminder_audio.load(); }
bool MemoWorkerBusy() { return busy.load(); }
bool RecordingAudioActive() { return recording_audio.load(); }
bool AudioInUse() { return recording_audio.load() || reminder_audio.load(); }

bool StartRecording() {
    std::lock_guard lock(mutex);
    if (capture_id) return false;
    if (reminder_audio.load() || FactoryTestService::Instance().IsRunning()) {
        Notice("音频正在使用，请稍后再说");
        return false;
    }
    if (queue.size() >= kBufferLimit) { Notice("录音缓冲已满，请等一条处理完成"); return false; }
    uint32_t id;
    do { id = esp_random(); }
    while (!id || id == pending.memo.id || id == processing_id || Find(id) != state.memos.end() || planner::MemoRecorded(id) ||
           std::any_of(queue.begin(), queue.end(), [id](const Job& job) { return job.memo.id == id; }));
    BeginBurst();
    capture_id = id;
    recording_audio.store(true);
    released.store(false);
    PublishActivity();
    if (xTaskCreate(Capture, "voice_capture", 8192, nullptr, 4, nullptr) == pdPASS) return true;
    capture_id = 0;
    recording_audio.store(false);
    PublishActivity();
    Report("无法启动录音", {});
    return false;
}
void FinishRecording() { released.store(true); }

bool RetryMemo(uint32_t id) {
    std::lock_guard lock(mutex);
    if (busy.load() || !id) return false;
    Job job;
    if (id == pending.memo.id) {
        job = std::move(pending);
        job.retry = true;
    } else {
        if (!Load()) return false;
        auto item = Find(id);
        if (item == state.memos.end()) { Notice("找不到这条备忘"); return false; }
        job.memo = *item;
        job.legacy = true;
    }
    BeginBurst();
    if (Enqueue(std::move(job))) return true;
    Report("无法提交语音，请重试", {});
    return false;
}

bool TryClaimReminderAudio(bool after_recording) {
    std::lock_guard lock(mutex);
    if (reminder_audio.load() || (!after_recording && recording_audio.load()) || FactoryTestService::Instance().IsRunning()) return false;
    reminder_audio.store(true);
    return true;
}
void ReleaseReminderAudio() {
    reminder_audio.store(false);
    PowerDownAudio();
}

bool DeleteMemo(uint32_t id) {
    std::lock_guard lock(mutex);
    if (busy.load() || !id) return false;
    if (id == pending.memo.id) {
        pending = {};
        Notice("已丢弃本次录音");
        return true;
    }
    if (!Load()) return false;
    auto it = Find(id);
    if (it == state.memos.end()) return false;
    if (!store::Remove(*it)) {
        loaded = false;
        Notice("删除失败，请重试");
        return false;
    }
    state.memos.erase(it);
    Notice("备忘已删除");
    return true;
}
}  // namespace voice
