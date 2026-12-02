#include "reminders.h"

#include "application.h"
#include "settings.h"
#include "audio/audio_codec.h"
#include "boards/common/board.h"
#include "reminder_cache.h"
#include "display_stall_guard.h"
#include "recording_cue.h"
#include "ui/rawdraw_ui_manager.h"
#include "voice_memos.h"
#include "voice_provider.h"
#include "voice_settings.h"
#include "voice_store.h"

#include <esp_attr.h>
#include <esp_log.h>
#include <esp_spiffs.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <ctime>
#include <limits>
#include <memory>
#include <mutex>
#include <span>

namespace reminder {
namespace {
constexpr char kTag[] = "Reminders";
constexpr int64_t kFirstValidEpoch = 1577836800;  // 2020-01-01
RTC_DATA_ATTR int64_t retry_after = 0;
// If flash temporarily cannot commit the delivered flag, the RTC record still
// suppresses replay across deep sleep. The planner remains authoritative.
struct Occurrence { uint32_t id; uint32_t minute; };
RTC_DATA_ATTR Occurrence uncommitted[planner::kMaxTasks]{};
RTC_DATA_ATTR int64_t retry_marks_after = 0;
bool permit_connected_retry = false;
std::atomic<int> hold_seconds{kDefaultHoldSeconds};
std::mutex hold_mutex;
bool loaded = false;
uint32_t version = 0;
std::vector<planner::Task> tasks;
cache::Catalog catalog;
std::vector<std::string> candidates;
std::vector<Occurrence> pending_audio;  // Application task only. Pixels never wait for the speaker.
std::atomic<bool> audio_queued{false};
std::atomic<bool> playing{false}, fetching{false}, catalog_changed{true}, showing{false};
std::atomic<bool> batch_complete{false};
std::atomic<uint32_t> dismissal{0};
int64_t next_tick_us = 0;
uint32_t config_revision = 0;
bool checked_config = false;
int64_t window_checked_at = 0, window_changes_at = 0;
bool has_provider = false, mock_provider = false;
int cache_hours = 0;
std::string speech_endpoint;
bool previous_station = false, previous_local = false;
std::atomic<uint8_t> sound_mode{static_cast<uint8_t>(Sound::Voice)};
std::atomic<uint8_t> calendar_mode{static_cast<uint8_t>(Sound::Voice)};
std::atomic<int> volume{70};
constexpr char kNamespace[] = "reminder";

Sound Mode(const planner::Task& task) { return GetSound(task.kind == planner::ItemKind::Calendar); }
bool VoiceMode() { return GetSound() == Sound::Voice || GetSound(true) == Sound::Voice; }
bool ValidVolume(int percent) {
    return std::find(std::begin(kVolumeLevels), std::end(kVolumeLevels), percent) != std::end(kVolumeLevels);
}

Occurrence* FindUncommitted(const planner::Task& task) {
    const auto minute = static_cast<uint32_t>(StartEpoch(task) / 60);
    for (auto& entry : uncommitted)
        if (entry.id == task.id && entry.minute == minute) return &entry;
    return nullptr;
}
void RememberUncommitted(const planner::Task& task) {
    if (FindUncommitted(task)) return;
    auto* slot = std::min_element(std::begin(uncommitted), std::end(uncommitted),
            [](const auto& a, const auto& b){ return a.minute < b.minute; });
    *slot = {task.id,static_cast<uint32_t>(StartEpoch(task)/60)};
    retry_marks_after = time(nullptr) + 60;
}
void RetryMarks(int64_t now) {
    if (!retry_marks_after || (retry_marks_after > now && retry_marks_after <= now+60)) return;
    retry_marks_after = 0;
    for (auto& t : tasks) {
        if (t.done || t.reminded || !IsDue(t,now)) continue;
        if (auto* record = FindUncommitted(t)) {
            retry_marks_after = now + 60;
            if (planner::MarkReminded(t) == planner::Result::Saved) {
                t.reminded = true;
                *record = {};
            }
            break;
        }
    }
}
bool HasAudioProvider(voice::ProviderConfig& cfg) {
    std::string error;
    return voice::LoadProviderConfig(cfg, error) && !cfg.Endpoint(voice::VoiceApi::Speech).empty() &&
           (cfg.allow_lan_mock || !cfg.SpeechKey().empty());
}
void CheckConfig() {
    const auto revision = voice::ProviderConfigRevision();
    if (checked_config && revision == config_revision) return;
    voice::ProviderConfig cfg;
    has_provider = HasAudioProvider(cfg) && cfg.cache_hours > 0;
    const auto endpoint = has_provider ? cfg.Endpoint(voice::VoiceApi::Speech) : std::string{};
    if (!has_provider || (checked_config && endpoint != speech_endpoint))
        catalog = cache::Reconcile({});
    // A shorter window reuses clips that still qualify; LoadPlan prunes the rest.
    if (checked_config) permit_connected_retry = true;
    config_revision = revision;
    checked_config = true;
    speech_endpoint = endpoint;
    cache_hours = has_provider ? cfg.cache_hours : 0;
    mock_provider = has_provider && cfg.allow_lan_mock;
    window_changes_at = 0;
    catalog_changed.store(true);
}
void LoadPlan(int64_t now) {
    if (batch_complete.exchange(false)) retry_after = 0;
    const bool had_snapshot = loaded;
    const bool changed = !loaded || planner::Revision() != version;
    if (changed) {
        if (!planner::ReadReminderTasks(tasks, &version)) {
            loaded = false;
            return;
        }
        loaded = true;
    }
    CheckConfig();
    if (playing.load() || !pending_audio.empty()) {
        if (changed) catalog_changed.store(true);
        return;  // Keep the due clip until its reader has opened it.
    }
    const bool files_changed = catalog_changed.exchange(false);
    if (!changed && !files_changed && now >= window_checked_at && now < window_changes_at) return;
    window_checked_at = now;
    window_changes_at = std::numeric_limits<int64_t>::max();
    const int horizon = cache_hours * 3600;
    std::vector<std::string> wanted;
    for (const auto& t : tasks) {
        if (Mode(t) != Sound::Voice || !has_provider || t.done || t.reminded || t.minutes < 0) continue;
        const auto start = StartEpoch(t);
        if (start < now - kGrace) continue;
        if (start > now + horizon) {
            window_changes_at = std::min(window_changes_at,start-horizon);
            break; // The planner snapshot is in chronological order.
        }
        wanted.push_back(CacheName(t));
        window_changes_at = std::min(window_changes_at,start+kGrace+1);
        if (wanted.size() == kCacheSlots) break;
    }
    if (wanted != candidates || files_changed || changed) {
        // New items entered the window. Online, they can be prefetched without
        // waiting for the next radio wake. Existing failures retain their backoff.
        for (const auto& name : wanted)
            if (had_snapshot && std::find(candidates.begin(), candidates.end(), name) == candidates.end())
                permit_connected_retry = true;
        candidates = std::move(wanted);
        catalog = cache::Reconcile(candidates);
    }
}
size_t FreeBudget() {
    size_t total = 0, used = 0;
    if (voice::MemoWorkerBusy() || esp_spiffs_info("assets", &total, &used) != ESP_OK) return 0;
    // Keep the SPIFFS headroom for planner writes and legacy transcripts. Live recordings use RAM.
    return voice::store::RecordingBudget(total, used);
}
struct Batch {
    std::vector<planner::Task> jobs;
    std::vector<std::string> order;
};
void Fetch(void* pointer) {
    try {
        std::unique_ptr<Batch> batch(static_cast<Batch*>(pointer));
        const auto deadline = esp_timer_get_time() + 60LL * 1000000;
        size_t completed = 0;
        for (const auto& task : batch->jobs) {
            if (esp_timer_get_time() >= deadline || playing.load() || FreeBudget() < 4096) break;
            const auto permission_version = voice::ProviderConfigRevision();
            voice::ProviderConfig cfg;
            if (!HasAudioProvider(cfg) || !cfg.cache_hours) break;
            std::vector<planner::Task> latest;
            if (!planner::ReadReminderTasks(latest)) break;
            const auto name = CacheName(task);
            const auto still_current = [&](const planner::Task& t) {
                return Mode(t) == Sound::Voice && t.id == task.id && InCacheWindow(t,time(nullptr),cfg.cache_hours) && CacheName(t) == name;
            };
            if (std::none_of(latest.begin(), latest.end(), still_current)) { ++completed; continue; }
            std::vector<int16_t> pcm;
            std::string error;
            if (!voice::Synthesize(cfg, SpeechText(task), pcm, error)) {
                ESP_LOGW(kTag, "Reminder synthesis unavailable; batch deferred");
                break;
            }
            if (permission_version != voice::ProviderConfigRevision()) break;
            if (!planner::ReadReminderTasks(latest)) break;
            if (std::none_of(latest.begin(), latest.end(), still_current)) { ++completed; continue; }
            if (voice::MemoWorkerBusy() || !cache::Save(batch->order, name, pcm, FreeBudget())) break;
            if (permission_version != voice::ProviderConfigRevision()) {
                // The app may have already cleaned the directory while the old request was finishing.
                cache::Discard(name);
                break;
            }
            ++completed;
            ESP_LOGI(kTag, "Cached synthesized reminder id=%lu", static_cast<unsigned long>(task.id));
        }
        batch_complete.store(completed == batch->jobs.size());
    } catch (const std::bad_alloc&) {
        ESP_LOGW(kTag, "Insufficient memory to cache synthesized audio");
    }
    catalog_changed.store(true);
    fetching.store(false);
    vTaskDelete(nullptr);
}
void StartCache(int64_t now) {
    auto batch = std::make_unique<Batch>();
    batch->order = candidates;
    for (const auto& task : tasks) {
        if (Mode(task) != Sound::Voice || !InCacheWindow(task,now,cache_hours)) continue;
        const auto name = CacheName(task);
        if (!cache::Has(catalog, name) && std::find(candidates.begin(), candidates.end(), name) != candidates.end())
            batch->jobs.push_back(task);
    }
    permit_connected_retry = false;
    if (batch->jobs.empty()) return;
    retry_after = now + kCacheRetry;
    if (FreeBudget() < 4096) return;
    fetching.store(true);
    auto* raw = batch.release();
    if (xTaskCreate(Fetch, "reminder_cache", 12*1024, raw, 3, nullptr) != pdPASS) {
        delete raw;
        fetching.store(false);
    }
}

bool StartSpeaker(AudioCodec& codec) {
    codec.EnableOutput(true);
    if (!codec.output_enabled()) return false;
    const int percent = volume.load();
    // During recording the duplex codec is already open. Apply the hardware gain
    // with output enabled, then let the board amplifier settle before the first sample.
    if (codec.output_volume() != percent) codec.SetOutputVolume(percent);
    constexpr int kAmplifierStartupMs = 250;
    vTaskDelay(pdMS_TO_TICKS(kAmplifierStartupMs));
    return true;
}

bool Output(std::span<const uint8_t> clip = {}, std::span<const int16_t> speech = {}) {
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->input_enabled() || codec->output_enabled()) return false;
    if (!StartSpeaker(*codec)) return false;
    bool ok = true;
    std::array<int16_t,320> block{};
    // Two short pitched notes when no synthesized audio is available. Keep it
    // procedural so a full filesystem and a disconnected radio still work.
    const size_t length = !speech.empty() ? speech.size() : !clip.empty() ? clip.size()*2 : voice::cue::kAlertSamples;
    for (size_t pos = 0; ok && pos < length;) {
        const size_t count = std::min(block.size(), length-pos);
        for (size_t j=0; j<count; ++j) {
            size_t i = pos+j;
            if (!speech.empty()) {
                block[j] = speech[i];
            } else if (clip.empty()) {
                block[j] = voice::cue::AlertSample(i);
            } else {
                block[j] = DecodeSample(clip[i/2]);
            }
        }
        ok = codec->WritePcm(block.data(), count);
        pos += count;
    }
    if (ok) vTaskDelay(pdMS_TO_TICKS(100));
    codec->EnableOutput(false);
    return ok;
}
struct Delivery {
    planner::Task task;
    uint32_t dismissal_at_start;
};
// Network time is shared between association, synthesis and at most one retry.
constexpr int kDueNetworkMs = 12000;
constexpr int kDueJoinMs = 6500;
constexpr int kDueRequestMs = 5000;
int RemainingMs(int64_t deadline) {
    return static_cast<int>(std::max<int64_t>(0, deadline - esp_timer_get_time()) / 1000);
}

bool StillCurrent(const planner::Task& target) {
    std::vector<planner::Task> latest;
    if (!planner::ReadReminderTasks(latest)) return true;  // A read failure must not mute an accepted alarm.
    return std::any_of(latest.begin(), latest.end(), [&](const auto& row) {
        return row.id == target.id && !row.done && row.kind == target.kind && row.date == target.date &&
               row.minutes == target.minutes && row.title == target.title && row.end_date == target.end_date &&
               row.end_minutes == target.end_minutes;
    });
}

bool GetDueSpeech(const planner::Task& task, uint32_t initial_dismissal,
                  std::vector<uint8_t>& clip, std::vector<int16_t>& speech) {
    voice::ProviderConfig config;
    const auto revision = voice::ProviderConfigRevision();
    if (!HasAudioProvider(config)) return false;
    auto wanted = [&] {
        return Mode(task) == Sound::Voice && dismissal.load() == initial_dismissal &&
               voice::ProviderConfigRevision() == revision;
    };
    const auto name = CacheName(task);
    if (config.cache_hours && cache::Load(name, clip)) return wanted();

    const auto deadline = esp_timer_get_time() + int64_t(kDueNetworkMs) * 1000;
    for (int i = 0; i < 2 && wanted() && RemainingMs(deadline) > 0; ++i) {
        auto connection = Application::GetInstance().WaitForVoiceConnection(
            config.allow_lan_mock, std::min(kDueJoinMs, RemainingMs(deadline)));
        if (connection == Application::VoiceConnection::Unavailable || !wanted()) break;
        if (connection == Application::VoiceConnection::Ready) {
            Application::GetInstance().NoticeVoiceNetworkWork();
            // A prefetch already in flight at the deadline may have finished during DHCP.
            if (config.cache_hours && cache::Load(name, clip)) return wanted();
            voice::SpeechAttempt attempt{std::min(kDueRequestMs, RemainingMs(deadline))};
            if (attempt.timeout_ms <= 0 || !StillCurrent(task)) break;
            std::string error;
            if (voice::Synthesize(config, SpeechText(task), speech, error, &attempt))
                return wanted() && RemainingMs(deadline) > 0;
            if (!attempt.retryable) break;
        }
        if (i == 0 && RemainingMs(deadline) > 300) vTaskDelay(pdMS_TO_TICKS(250));
        else break;
    }
    return false;
}

void Deliver(void* pointer) {
    {
        std::unique_ptr<Delivery> job(static_cast<Delivery*>(pointer));
        const auto& task = job->task;
        const auto initial_dismissal = job->dismissal_at_start;
        std::vector<uint8_t> clip;
        std::vector<int16_t> speech;
        bool spoken = false, current = true, played = false;
        const auto permission_revision = voice::ProviderConfigRevision();
        try {
            if (Mode(task) == Sound::Voice)
                spoken = GetDueSpeech(task, initial_dismissal, clip, speech);
        } catch (const std::bad_alloc&) {
            ESP_LOGW(kTag, "Insufficient memory for spoken reminder");
        }
        while (voice::RecordingAudioActive() && dismissal.load() == initial_dismissal && Mode(task) < Sound::Silent)
            vTaskDelay(pdMS_TO_TICKS(50));
        try {
            current = StillCurrent(task);
        } catch (const std::bad_alloc&) {
            ESP_LOGW(kTag, "Insufficient memory to recheck due reminder");
        }
        if (current && dismissal.load() == initial_dismissal && Mode(task) < Sound::Silent) {
            if (spoken && Mode(task) == Sound::Voice && voice::ProviderConfigRevision() == permission_revision)
                played = Output(clip, speech);
            if (!played) played = Output();
        }
        ESP_LOGI(kTag, "Delivered id=%lu audio=%d", static_cast<unsigned long>(task.id), played);
        voice::ReleaseReminderAudio();
    }
    playing.store(false);
    vTaskDelete(nullptr);
}

void StartQueuedAudio() {
    while (!playing.load() && !pending_audio.empty()) {
        const auto pending = pending_audio.front();
        auto t = std::find_if(tasks.begin(), tasks.end(), [&](const auto& row) {
            return row.id == pending.id && !row.done && Mode(row) < Sound::Silent &&
                   StartEpoch(row) / 60 == pending.minute;
        });
        if (t != tasks.end()) {
            if (!voice::TryClaimReminderAudio(true)) break;
            auto* job = new (std::nothrow) Delivery{*t, dismissal.load()};
            playing.store(true);
            if (!job || xTaskCreate(Deliver, "reminder_due", 16 * 1024, job, 4, nullptr) != pdPASS) {
                delete job;
                playing.store(false);
                voice::ReleaseReminderAudio();
                break;
            }
        }
        pending_audio.erase(pending_audio.begin());
    }
    audio_queued.store(!pending_audio.empty());
}
void PlayPreview(void*) {
    Output({});
    voice::ReleaseReminderAudio();
    playing.store(false);
    vTaskDelete(nullptr);
}
bool Missing() {
    for (const auto& t : tasks) {
        if (InCacheWindow(t, time(nullptr), cache_hours)) {
            auto name = CacheName(t);
            if (std::find(candidates.begin(), candidates.end(), name) != candidates.end() &&
                !cache::Has(catalog, name)) return true;
        }
    }
    return false;
}
bool RetryDue(int64_t now) { return retry_after <= now || retry_after > now + kCacheRetry; }
}  // namespace

void Tick(bool station_connected, bool local_service) {
    const auto us = esp_timer_get_time();
    if (us < next_tick_us && station_connected == previous_station && local_service == previous_local) return;
    previous_station = station_connected; previous_local = local_service;
    next_tick_us = us + 1000000;
    auto* display = Application::GetInstance().GetRawDrawUiManager();
    const auto started = showing.load() && display ? display->ReminderColorStartedAt() : 0;
    if (started) RuntimeGuardNoteReminderVisible(us);
    CheckConfig();
    const auto now = int64_t(time(nullptr));
    bool new_notice = false;
    if (now >= kFirstValidEpoch) LoadPlan(now);
    if (now >= kFirstValidEpoch && loaded) {
        RetryMarks(now);
        for (const auto& t : tasks) {
            if (!IsDue(t,now) || FindUncommitted(t)) continue;
            const auto sound = Mode(t);
            if (sound == Sound::Off) continue;
            const auto result = planner::MarkReminded(t);
            if (result != planner::Result::Saved && result != planner::Result::StorageError) continue;
            if (result == planner::Result::StorageError) RememberUncommitted(t);
            if (sound < Sound::Silent) {
                std::erase_if(pending_audio, [&](const auto& p) { return p.id == t.id; });
                pending_audio.push_back({t.id, static_cast<uint32_t>(StartEpoch(t) / 60)});
            }
            showing.store(true);
            Application::GetInstance().ShowReminderNotice({t.title, t.kind == planner::ItemKind::Calendar,
                                                          t.date, t.minutes, t.end_date, t.end_minutes});
            new_notice = true;
            break;
        }
        StartQueuedAudio();
    }
    if (!new_notice && NoticeExpired(started, us, HoldSeconds())) DismissNotice(false);
    if (!loaded || now < kFirstValidEpoch) return;
    if (!candidates.empty()) CheckConfig();
    const bool connected = station_connected || (mock_provider && local_service);
    if (connected && has_provider && VoiceMode() && !WorkBusy() && !voice::MemoWorkerBusy() &&
        (RetryDue(now) || permit_connected_retry) && Missing())
        StartCache(now);
}
void LoadSettings() {
    Settings settings(kNamespace, false);
    const int hold = settings.GetInt("hold_s", kDefaultHoldSeconds);
    hold_seconds.store(ValidHoldSeconds(hold) ? hold : kDefaultHoldSeconds);
    const int mode = settings.GetInt("sound", static_cast<int>(Sound::Voice));
    if (mode >= 0 && mode <= static_cast<int>(Sound::Off)) sound_mode.store(static_cast<uint8_t>(mode));
    const int cal = settings.GetInt("calendar_sound",sound_mode.load());
    calendar_mode.store(cal >= 0 && cal <= int(Sound::Off) ? cal : sound_mode.load());
    const int percent = settings.GetInt("volume", 70);
    if (ValidVolume(percent)) volume.store(percent);
}
int HoldSeconds() { return hold_seconds.load(); }
bool SetHoldSeconds(int seconds) {
    if (!ValidHoldSeconds(seconds)) return false;
    std::lock_guard lock(hold_mutex);
    if (seconds == HoldSeconds()) return true;
    nvs_handle_t handle;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool saved = nvs_set_i32(handle, "hold_s", seconds) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    if (saved) hold_seconds.store(seconds);
    return saved;
}
Sound GetSound(bool calendar) { return static_cast<Sound>((calendar ? calendar_mode : sound_mode).load()); }
void SetSound(Sound sound, bool calendar) {
    if (sound == GetSound(calendar)) return;
    (calendar ? calendar_mode : sound_mode).store(static_cast<uint8_t>(sound));
    Settings(kNamespace,true).SetInt(calendar ? "calendar_sound" : "sound",int(sound));
    InvalidateSchedule();
    // Turning voice back on may find clips to fetch at the next connection.
    if (sound == Sound::Voice) permit_connected_retry = true;
    ESP_LOGI(kTag, "Reminder sound mode %d", static_cast<int>(sound));
}
int GetVolume() { return volume.load(); }
void SetVolume(int percent) {
    if (!ValidVolume(percent) || percent == volume.load()) return;
    volume.store(percent);
    Settings(kNamespace, true).SetInt("volume", percent);
}
bool PlayRecordingTone(AudioCodec& codec, bool start) {
    if (!SharedCuesEnabled(GetSound(), GetSound(true)) || codec.output_enabled()) return false;
    if (!StartSpeaker(codec)) return false;
    constexpr size_t length = voice::cue::kSamples;
    std::array<int16_t, 160> block;
    bool ok = true;
    for (size_t pos = 0; ok && pos < length; pos += block.size()) {
        for (size_t j = 0; j < block.size(); ++j) {
            block[j] = voice::cue::Sample(pos + j, start);
        }
        ok = codec.WritePcm(block.data(), block.size());
    }
    if (!ok) ESP_LOGW(kTag, "Could not write recording cue");
    // 让 I2S 队列中的短音播完再关闭功放。
    vTaskDelay(pdMS_TO_TICKS(100));
    codec.EnableOutput(false);
    return true;
}

bool Preview() {
    if (!SharedCuesEnabled(GetSound(), GetSound(true)) || playing.load() || !voice::TryClaimReminderAudio()) return false;
    playing.store(true);
    if (xTaskCreate(PlayPreview, "reminder_demo", 4096, nullptr, 4, nullptr) == pdPASS) return true;
    playing.store(false);
    voice::ReleaseReminderAudio();
    return false;
}
void InvalidateSchedule() {
    window_changes_at = 0;
    catalog_changed.store(true);
}
void DismissNotice(bool by_key) {
    if (showing.exchange(false) && by_key) {
        ++dismissal;
        pending_audio.clear();
        audio_queued.store(false);
    }
    if (auto* ui = Application::GetInstance().GetRawDrawUiManager()) ui->ClearReminderNotice(by_key);
}
bool DueWithin(int seconds) {
    const int64_t now = time(nullptr);
    if (now < kFirstValidEpoch || !loaded) return false;
    return std::any_of(tasks.begin(), tasks.end(), [&](const planner::Task& t) {
        const auto when = StartEpoch(t);
        return Mode(t) != Sound::Off && !t.done && !t.reminded && when > now && when <= now + seconds && !FindUncommitted(t);
    });
}
bool CacheBusy() { return fetching.load(); }
bool WorkBusy() { return fetching.load() || playing.load() || audio_queued.load(); }
bool Busy() { return WorkBusy() || showing.load(); }

bool WantsCacheConnection() {
    const auto now = int64_t(time(nullptr));
    if (!VoiceMode() || now < kFirstValidEpoch || !RetryDue(now)) return false;
    LoadPlan(now);
    if (!loaded || candidates.empty() || !Missing() || FreeBudget() < 4096) return false;
    CheckConfig();
    return has_provider && !mock_provider;
}
void NoteConnectionAttempt() {
    retry_after = time(nullptr) + kCacheRetry;
    permit_connected_retry = true;
}

int NextWakeSeconds() {
    const int64_t now = time(nullptr);
    if (now < kFirstValidEpoch) return 0;
    LoadPlan(now);
    if (!loaded) return 60; // a transient storage error should not silence the next alarm
    int64_t next = std::numeric_limits<int64_t>::max();
    for (const auto& t : tasks) {
        const auto when = StartEpoch(t);
        if (Mode(t) == Sound::Off || t.done || t.reminded || !when || when < now-kGrace || FindUncommitted(t)) continue;
        next = std::min(next, std::max(now+1, when));
    }
    if (next == std::numeric_limits<int64_t>::max()) return 0;
    return static_cast<int>(std::min<int64_t>(next-now,std::numeric_limits<int>::max()));
}
}  // namespace reminder
