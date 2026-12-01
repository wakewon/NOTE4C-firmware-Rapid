#include "reminders.h"

#include "application.h"
#include "settings.h"
#include "audio/audio_codec.h"
#include "boards/common/board.h"
#include "reminder_cache.h"
#include "recording_cue.h"
#include "ui/rawdraw_ui_manager.h"
#include "voice_memos.h"
#include "voice_provider.h"
#include "voice_settings.h"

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

namespace reminder {
namespace {
constexpr char kTag[] = "Reminders";
constexpr int64_t kFirstValidEpoch = 1577836800;  // 2020-01-01
RTC_DATA_ATTR int64_t retry_after = 0;
// If flash temporarily cannot commit the delivered flag, the RTC record still
// suppresses replay across deep sleep. The planner remains authoritative.
struct UncommittedAlert { uint32_t id; uint32_t minute; };
RTC_DATA_ATTR UncommittedAlert uncommitted[planner::kMaxTasks]{};
RTC_DATA_ATTR int64_t retry_marks_after = 0;
bool permit_connected_retry = false;
// How long a due notice stays readable once its waveform has finished.
constexpr int64_t kNoticeHoldUs = 12LL * 1000000;
bool loaded = false;
uint32_t version = 0;
std::vector<planner::Task> tasks;
cache::Catalog catalog;
std::vector<std::string> candidates;
std::vector<std::string> screen_lines;
int64_t screen_until_us = 0;
std::atomic<bool> playing{false}, fetching{false}, catalog_changed{true}, showing{false};
std::atomic<bool> batch_complete{false};
int64_t next_tick_us = 0;
uint32_t config_revision = 0;
bool checked_config = false;
int64_t window_checked_at = 0, window_changes_at = 0;
bool has_provider = false, mock_provider = false;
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

UncommittedAlert* FindUncommitted(const planner::Task& task) {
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
    for (const auto& t : tasks) {
        if (t.done || t.reminded || !IsDue(t,now)) continue;
        if (auto* record = FindUncommitted(t)) {
            retry_marks_after = now + 60;
            if (planner::MarkReminded(t) == planner::Result::Saved) *record = {};
            break;
        }
    }
}
bool HasAudioProvider(voice::ProviderConfig& cfg) {
    std::string error;
    return voice::LoadProviderConfig(cfg,error) && cfg.cache_reminders && (cfg.allow_lan_mock || !cfg.audio_key.empty());
}
void CheckConfig() {
    const auto revision = voice::ProviderConfigRevision();
    if (checked_config && revision == config_revision) return;
    if (checked_config) {
        // An explicitly replaced or cleared provider invalidates generated audio.
        // On an ordinary boot retain the offline cache for the same saved config.
        catalog = cache::Reconcile({});
        permit_connected_retry = true;
    }
    config_revision = revision;
    checked_config = true;
    voice::ProviderConfig cfg;
    has_provider = HasAudioProvider(cfg);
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
    if (playing.load()) {
        if (changed) catalog_changed.store(true);
        return;  // Keep the due clip until its reader has opened it.
    }
    const bool files_changed = catalog_changed.exchange(false);
    if (!changed && !files_changed && now >= window_checked_at && now < window_changes_at) return;
    window_checked_at = now;
    window_changes_at = std::numeric_limits<int64_t>::max();
    std::vector<std::string> wanted;
    for (const auto& t : tasks) {
        if (Mode(t) != Sound::Voice || !has_provider || t.done || t.reminded || t.minutes < 0) continue;
        const auto start = StartEpoch(t);
        if (start < now - kGrace) continue;
        if (start > now + kHorizon) {
            window_changes_at = std::min(window_changes_at,start-kHorizon);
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
    if (esp_spiffs_info("assets", &total, &used) != ESP_OK || total <= used) return 0;
    size_t reserve = std::max<size_t>(1024 * 1024, total / 8);
    return total - used > reserve ? total - used - reserve : 0;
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
            if (esp_timer_get_time() >= deadline || FreeBudget() < 4096) break;
            const auto permission_version = voice::ProviderConfigRevision();
            voice::ProviderConfig cfg;
            if (!HasAudioProvider(cfg)) break;
            std::vector<planner::Task> latest;
            if (!planner::ReadReminderTasks(latest)) break;
            const auto name = CacheName(task);
            const auto still_current = [&](const planner::Task& t) {
                return Mode(t) == Sound::Voice && t.id == task.id && InCacheWindow(t,time(nullptr)) && CacheName(t) == name;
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
            if (!cache::Save(batch->order, name, pcm, FreeBudget())) break;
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
        if (Mode(task) != Sound::Voice || !InCacheWindow(task,now)) continue;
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

void ApplyVolume(AudioCodec& codec) {
    const int percent = volume.load();
    if (codec.output_volume() != percent) codec.SetOutputVolume(percent);
}

bool Output(const std::vector<uint8_t>& clip) {
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->input_enabled() || codec->output_enabled()) return false;
    // Applied when the output is enabled. The codec persists it, so only
    // write when the setting actually differs.
    ApplyVolume(*codec);
    codec->EnableOutput(true);
    bool ok = codec->output_enabled();
    std::array<int16_t,320> block{};
    // Two short pitched notes when no synthesized audio is available. Keep it
    // procedural so a full filesystem and a disconnected radio still work.
    const size_t length = clip.empty() ? voice::cue::kAlertSamples : clip.size()*2;
    for (size_t pos = 0; ok && pos < length;) {
        const size_t count = std::min(block.size(), length-pos);
        for (size_t j=0; j<count; ++j) {
            size_t i = pos+j;
            if (clip.empty()) {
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
    Sound sound;
};
void Deliver(void* pointer) {
    const bool audible = static_cast<Delivery*>(pointer)->sound != Sound::Silent;
    {
        std::unique_ptr<Delivery> job(static_cast<Delivery*>(pointer));
        const auto* task = &job->task;
        std::vector<uint8_t> clip;
        voice::ProviderConfig config;
        if (job->sound == Sound::Voice && HasAudioProvider(config)) cache::Load(CacheName(*task), clip);
        // Claim the exact still-live occurrence durably immediately before the
        // two side effects. A reset must not replay a notification in a loop.
        const auto result = Mode(*task) != Sound::Off && IsDue(*task,time(nullptr)) ? planner::MarkReminded(*task) : planner::Result::Invalid;
        if (result == planner::Result::Saved || result == planner::Result::StorageError) {
            if (result == planner::Result::StorageError) {
                Application::GetInstance().Schedule([missed = *task]{ RememberUncommitted(missed); });
                ESP_LOGW(kTag, "Reminder delivered with RTC deduplication; flash write deferred");
            }
            char when[16];
            snprintf(when, sizeof(when), "%02d:%02d  ", task->minutes / 60, task->minutes % 60);
            const std::string line = std::string(when) + task->title;
            Application::GetInstance().Schedule([line] {
                screen_lines.insert(screen_lines.begin(), line);
                if (screen_lines.size() > planner::kMaxTasks) screen_lines.pop_back();
                showing.store(true);
                screen_until_us = esp_timer_get_time() + kNoticeHoldUs;
                Application::GetInstance().ShowReminderNotice(screen_lines);
            });
            const bool sound = audible && Output(clip);
            ESP_LOGI(kTag, "Delivered id=%lu mode=%d cached=%d audio=%d", static_cast<unsigned long>(task->id),
                     static_cast<int>(job->sound), !clip.empty(), sound);
        }
    }
    if (audible) voice::ReleaseReminderAudio();
    playing.store(false);
    vTaskDelete(nullptr);
}
void PlayPreview(void*) {
    Output({});
    voice::ReleaseReminderAudio();
    playing.store(false);
    vTaskDelete(nullptr);
}
bool Missing() {
    for (const auto& t : tasks) {
        if (InCacheWindow(t, time(nullptr))) {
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
    // The notice counts from the end of the waveform that shows it: delivered
    // during a 23 s colour refresh it would otherwise be dismissed seconds
    // after it finally appeared.
    if (screen_until_us && display && display->IsDisplayRefreshPending()) {
        screen_until_us = std::max(screen_until_us, us + kNoticeHoldUs);
    }
    if (screen_until_us && voice::RecordingAudioActive()) {
        DismissNotice(true);
    } else if (screen_until_us && us >= screen_until_us &&
               (!display || !display->IsDisplayRefreshPending())) {
        DismissNotice(false);
    }
    CheckConfig();
    const auto now = int64_t(time(nullptr));
    if (now < kFirstValidEpoch) return;
    LoadPlan(now);
    if (!loaded) return;
    if (!playing.load()) {
        RetryMarks(now);
        for (const auto& t : tasks) {
            if (!IsDue(t,now) || FindUncommitted(t)) continue;
            const auto sound = Mode(t);
            if (sound == Sound::Off) continue;
            // A silent notice does not need the speaker, so a recording in
            // progress does not hold it back.
            const bool audible = sound != Sound::Silent;
            if (audible && !voice::TryClaimReminderAudio()) break;
            auto* job = new (std::nothrow) Delivery{t, sound};
            playing.store(true);
            if (!job || xTaskCreate(Deliver, "reminder_due", 8192, job, 4, nullptr) != pdPASS) {
                delete job;
                playing.store(false);
                if (audible) voice::ReleaseReminderAudio();
            }
            break;
        }
    }
    if (!candidates.empty()) CheckConfig();
    const bool connected = station_connected || (mock_provider && local_service);
    if (connected && has_provider && VoiceMode() && !fetching.load() &&
        (RetryDue(now) || permit_connected_retry) && Missing())
        StartCache(now);
}
void LoadSettings() {
    Settings settings(kNamespace, false);
    const int mode = settings.GetInt("sound", static_cast<int>(Sound::Voice));
    if (mode >= 0 && mode <= static_cast<int>(Sound::Off)) sound_mode.store(static_cast<uint8_t>(mode));
    const int cal = settings.GetInt("calendar_sound",sound_mode.load());
    calendar_mode.store(cal >= 0 && cal <= int(Sound::Off) ? cal : sound_mode.load());
    const int percent = settings.GetInt("volume", 70);
    if (ValidVolume(percent)) volume.store(percent);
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
    if (GetSound() >= Sound::Silent || codec.output_enabled()) return false;
    ApplyVolume(codec);
    codec.EnableOutput(true);
    if (!codec.output_enabled()) return false;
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

bool Preview(bool calendar) {
    if (GetSound(calendar) >= Sound::Silent || playing.load() || !voice::TryClaimReminderAudio()) return false;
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
    screen_until_us = 0;
    showing.store(false);
    screen_lines.clear();
    if (auto* ui = Application::GetInstance().GetRawDrawUiManager()) ui->SetReminderNotice({}, by_key);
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
bool Busy() { return fetching.load() || playing.load() || showing.load(); }

bool WantsCacheConnection() {
    const auto now = int64_t(time(nullptr));
    if (!VoiceMode() || now < kFirstValidEpoch || !RetryDue(now)) return false;
    LoadPlan(now);
    if (!loaded || candidates.empty() || !Missing()) return false;
    CheckConfig();
    return has_provider && !mock_provider;
}
void NoteConnectionAttempt() {
    retry_after = time(nullptr) + kCacheRetry;
    permit_connected_retry = true;
}

int NextWakeSeconds(bool wifi_enabled) {
    const int64_t now = time(nullptr);
    if (now < kFirstValidEpoch) return 0;
    LoadPlan(now);
    if (!loaded) return 60; // a transient storage error should not silence the next alarm
    int64_t next = std::numeric_limits<int64_t>::max();
    if (wifi_enabled && !tasks.empty()) CheckConfig();
    for (const auto& t : tasks) {
        const auto when = StartEpoch(t);
        if (Mode(t) == Sound::Off || t.done || t.reminded || !when || when < now-kGrace || FindUncommitted(t)) continue;
        next = std::min(next, std::max(now+1, when));
        if (!wifi_enabled || !has_provider || mock_provider || Mode(t) != Sound::Voice || when <= now) continue;
        const auto start_window = when - kHorizon;
        if (start_window <= now) {
            const auto name = CacheName(t);
            if (std::find(candidates.begin(), candidates.end(), name) == candidates.end() ||
                cache::Has(catalog, name)) continue;
        }
        auto cache_at = std::max(now+1, start_window);
        if (!RetryDue(now)) cache_at = std::max(cache_at,retry_after);
        next = std::min(next, cache_at);
    }
    if (next == std::numeric_limits<int64_t>::max()) return 0;
    return static_cast<int>(std::min<int64_t>(next-now,std::numeric_limits<int>::max()));
}
}  // namespace reminder
