#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

class AudioCodec;

namespace reminder {
struct Notice {
    std::string title;
    bool calendar;
    int date, minutes;
    int end_date, end_minutes;
};

constexpr int kDefaultHoldSeconds = 120;
inline constexpr std::array kTimedHoldSeconds{10, 30, 60, 120, 180, 300, 600};
constexpr bool ValidHoldSeconds(int seconds) {
    return seconds == 0 || std::find(kTimedHoldSeconds.begin(), kTimedHoldSeconds.end(), seconds) != kTimedHoldSeconds.end();
}
constexpr int NextHoldSeconds(int seconds) {
    for (int preset : kTimedHoldSeconds)
        if (preset > seconds) return preset;
    return 0;  // After the longest duration comes manual dismissal.
}
constexpr int HoldSecondsFromStorage(int seconds) {
    if (ValidHoldSeconds(seconds)) return seconds;
    // Previous firmware offered half-minute steps through five minutes.
    // Round a retired preset up so an upgrade never cuts a reminder short.
    if (seconds > 0 && seconds <= 300 && seconds % 30 == 0) return NextHoldSeconds(seconds);
    return kDefaultHoldSeconds;
}
constexpr bool NoticeExpired(int64_t color_started_us, int64_t now_us, int seconds) {
    return seconds > 0 && color_started_us > 0 && now_us - color_started_us >= int64_t(seconds) * 1000000;
}
int HoldSeconds();
bool SetHoldSeconds(int seconds);
// How a due reminder is announced. The on-screen notice is shown in every mode.
// Voice uses a cached clip or requests speech at delivery time, with chime fallback.
enum class Sound : uint8_t { Voice = 0, Chime = 1, Silent = 2, Off = 3 };
constexpr bool SharedCuesEnabled(Sound todo, Sound calendar) {
    return todo < Sound::Silent || calendar < Sound::Silent;
}
constexpr int kVolumeLevels[] = {40, 70, 100};

// Call these from the application task after SPIFFS has been mounted.
void LoadSettings();  // NVS -> mode and volume; once at boot
Sound GetSound(bool calendar = false);
void SetSound(Sound sound, bool calendar = false);    // persisted
int GetVolume();               // speaker percentage
void SetVolume(int percent);   // persisted; one of kVolumeLevels
// Plays a volume sample when either reminder category uses sound and the speaker is free.
bool Preview();
// 录音任务持有音频设备期间同步播放，返回是否启用过功放，以便清理麦克风队列。
bool PlayRecordingTone(AudioCodec& codec, bool start);
void Tick(bool station_connected, bool local_service);
int NextWakeSeconds();
bool WantsCacheConnection();
void NoteConnectionAttempt();
bool CacheBusy();
bool WorkBusy();  // audio and cache work, excluding time spent reading the screen
bool Busy();
// True while a timed reminder falls due within `seconds`. A timer wake can come
// a few seconds early (the RTC RC clock drifts against the PCF8563 the system
// clock is read from); staying up beats another sleep and boot.
bool DueWithin(int seconds);
// by_key: someone pressed a key and waits for the page; otherwise the notice
// timed out and leaves with the colour refresh the page owes anyway.
void DismissNotice(bool by_key = false);
// The local offset changed: every reminder instant has to be recomputed.
void InvalidateSchedule();
}  // namespace reminder
