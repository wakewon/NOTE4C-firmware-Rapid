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
std::atomic<bool> busy{false}, stop_audio{false};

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
    while (ok && samples < limit && !stop_audio.load()) {
        const auto n = std::min(block, limit-samples);
        ok = codec->ReadPcm(reinterpret_cast<int16_t*>(buffer.get())+samples,n);
        if (ok) samples += n;
    }
    codec->EnableInput(false);
    if (!ok) return "麦克风读取失败";
    if (samples < store::kRate/10) return "录音太短，未保存";
    memo.duration_ms = samples*1000/store::kRate;
    if (!store::SaveAudio(memo,buffer.get(),samples*2)) return "保存失败，请检查可用空间";
    return {};
}
std::string Playback(const int16_t* pcm, size_t size) {
    if (stop_audio.load()) return {};
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->input_enabled() || codec->output_enabled()) return "音频正在使用，请稍后重试";
    codec->EnableOutput(true);
    bool ok = codec->output_enabled();
    size_t sent = 0;
    while (ok && sent<size && !stop_audio.load()) {
        const int count = std::min<size_t>(320,size-sent);
        ok = codec->WritePcm(pcm+sent,count);
        sent += count;
    }
    // The final samples may still be in the I2S DMA descriptors.
    if (ok && !stop_audio.load()) vTaskDelay(pdMS_TO_TICKS(100));
    codec->EnableOutput(false);
    return ok ? "" : "扬声器播放失败";
}
std::string CloudAction(Activity action, Memo& memo, planner::Task& draft) {
    ProviderConfig config;
    std::string error;
    if (!LoadProviderConfig(config,error)) return error.empty() ? "请先配置语音服务" : error;
    if (!config.allow_lan_mock && !WifiManager::GetInstance().IsConnected()) return "请先在设置中连接 Wi-Fi";
    if (action == Activity::Transcribing) {
        store::Buffer wav;
        size_t bytes = 0;
        if (!store::LoadAudio(memo,wav,bytes)) return "无法读取录音";
        if (!Transcribe(config,wav.get(),bytes,memo.transcript,error)) return error.empty() ? "转写失败" : error;
        if (!store::SaveTranscript(memo,memo.transcript)) return "转写未能保存";
    } else if (action == Activity::Extracting) {
        const int date = LocalDate(memo.created);
        if (!date) return "录音时未校时，请手动新建待办";
        if (!ExtractTask(config,memo.transcript,date,draft,error)) return error.empty() ? "未生成明确的待办" : error;
    } else {
        std::vector<std::string_view> phrases;
        if (!SplitSpeechText(memo.transcript,phrases)) return "朗读文本无效";
        for (const auto phrase : phrases) {
            if (stop_audio.load()) break;
            std::vector<int16_t> pcm;
            if (!Synthesize(config,std::string(phrase),pcm,error)) return error.empty() ? "语音合成失败" : error;
            if (pcm.empty()) return "没有可播报的音频";
            error = Playback(pcm.data(),pcm.size());
            if (!error.empty()) return error;
        }
    }
    return {};
}

void Work(void*) {
    // Run the work in a function scope that releases its C++ objects before
    // deleting the FreeRTOS task (vTaskDelete does not unwind C++ locals).
    [] {
        Activity action;
        Memo memo;
        {
            std::lock_guard lock(mutex);
            action = state.activity;
            if (action == Activity::Recording) {
                memo.id = state.active_id;
                const auto now = time(nullptr);
                memo.created = LocalDate(now) ? now : 0;
            } else {
                memo = *Find(state.active_id);
            }
        }
        planner::Task draft;
        std::string error;
        if (action == Activity::Recording) {
            error = Record(memo);
        } else if (action == Activity::Playing) {
            store::Buffer wav;
            size_t bytes = 0;
            if (!store::LoadAudio(memo,wav,bytes)) error = "无法读取录音";
            else error = Playback(reinterpret_cast<const int16_t*>(wav.get()+44),(bytes-44)/2);
        } else {
            error = CloudAction(action,memo,draft);
        }
        std::lock_guard lock(mutex);
        if (!error.empty()) Notice(error);
        else if (action == Activity::Recording) {
            state.memos.insert(state.memos.begin(),std::move(memo));
            Notice("录音已保存");
        } else if (action == Activity::Transcribing) {
            Find(memo.id)->transcript = std::move(memo.transcript);
            Notice("转写已保存");
        } else if (action == Activity::Extracting) {
            state.draft_id = memo.id;
            state.draft = std::move(draft);
            Notice("请核对日期、时间和标题");
        } else {
            Notice(stop_audio.load() ? "已停止播放" : "播放结束");
        }
        state.activity = Activity::Idle;
        state.active_id = 0;
        busy.store(false);
    }();
    Application::GetInstance().Schedule([] { Application::GetInstance().PowerDownUnusedAudio(); });
    vTaskDelete(nullptr);
}

bool Start(Activity action, uint32_t id) {
    std::lock_guard lock(mutex);
    if (busy.load() || !Load()) return false;
    if (FactoryTestService::Instance().IsRunning()) { Notice("工厂自检正在使用音频"); return false; }
    if (action == Activity::Recording) {
        if (state.memos.size() >= store::kMaxMemos) { Notice("备忘已满，请先删除一条"); return false; }
        do { id = esp_random(); } while (!id || Find(id)!=state.memos.end());
    } else {
        const auto item = Find(id);
        if (item==state.memos.end()) { Notice("找不到这条录音"); return false; }
        if (action==Activity::Transcribing && !item->transcript.empty()) { Notice("已有转写文本"); return false; }
        if ((action==Activity::Extracting || action==Activity::Speaking) && item->transcript.empty()) {
            Notice("请先转写这条录音"); return false;
        }
    }
    // Listening to the source is part of reviewing a suggestion. Only a new
    // extraction supersedes it. A failed replacement cannot confirm stale text.
    if (action == Activity::Extracting) {
        state.draft_id = 0;
        state.draft = {};
    }
    state.activity = action;
    state.active_id = id;
    stop_audio.store(false);
    busy.store(true);
    Notice("");
    if (xTaskCreate(Work,"voice_memo",12*1024,nullptr,4,nullptr)==pdPASS) return true;
    busy.store(false);
    state.activity = Activity::Idle;
    state.active_id = 0;
    Notice("无法启动语音任务");
    return false;
}
}  // namespace

MemoState GetMemoState() { std::lock_guard lock(mutex); Load(); return state; }
uint32_t MemoRevision() { return revision.load(); }
bool MemoBusy() { return busy.load(); }
bool StartRecording() { return Start(Activity::Recording,0); }
bool PlayMemo(uint32_t id) { return Start(Activity::Playing,id); }
bool TranscribeMemo(uint32_t id) { return Start(Activity::Transcribing,id); }
bool ExtractMemo(uint32_t id) { return Start(Activity::Extracting,id); }
bool SpeakMemo(uint32_t id) { return Start(Activity::Speaking,id); }
void StopAudio() { stop_audio.store(true); }
void CancelDraft() {
    std::lock_guard lock(mutex);
    state.draft = {};
    state.draft_id = 0;
    Notice("");
}
bool DeleteMemo(uint32_t id) {
    std::lock_guard lock(mutex);
    if (busy.load() || !Load()) return false;
    auto it = Find(id);
    if (it == state.memos.end()) return false;
    if (!store::Remove(*it)) {
        loaded = false;
        Notice("删除失败，请重试"); return false;
    }
    state.memos.erase(it);
    if (state.draft_id == id) { state.draft_id=0; state.draft={}; }
    Notice("备忘已删除");
    return true;
}
bool ConfirmDraft(uint32_t id) {
    std::lock_guard lock(mutex);
    if (busy.load() || !id || state.draft_id!=id) return false;
    auto draft = state.draft;
    draft.source_memo = id;
    std::vector<planner::Task> existing;
    uint32_t version;
    if (!planner::ReadTasks(existing,&version)) { Notice("日程存储不可用"); return false; }
    const auto result = planner::ChangeTask(planner::Operation::Add,draft,version);
    if (result!=planner::Result::Saved) {
        Notice(result==planner::Result::Full ? "日程已满" : "保存失败，请重试"); return false;
    }
    state.draft_id = 0;
    state.draft = {};
    Notice("已加入日程");
    return true;
}
}  // namespace voice
