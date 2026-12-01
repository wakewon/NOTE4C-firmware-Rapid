#pragma once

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

void NoteNoticeNavigation();
// How a due reminder is announced. The on-screen notice is shown in every mode.
// Voice plays the synthesized clip when one is cached and the chime otherwise;
// only Voice fetches clips, so the other two never wake the radio for audio.
enum class Sound : uint8_t { Voice = 0, Chime = 1, Silent = 2, Off = 3 };
constexpr int kVolumeLevels[] = {40, 70, 100};

// Call these from the application task after SPIFFS has been mounted.
void LoadSettings();  // NVS -> mode and volume; once at boot
Sound GetSound(bool calendar = false);
void SetSound(Sound sound, bool calendar = false);    // persisted
int GetVolume();               // speaker percentage
void SetVolume(int percent);   // persisted; one of kVolumeLevels
// Plays the chime once at the current volume, as a sample for the settings
// page. Returns false if the speaker is in use or the mode is Silent.
bool Preview(bool calendar = false);
// 录音任务持有音频设备期间同步播放，返回是否启用过功放，以便清理麦克风队列。
bool PlayRecordingTone(AudioCodec& codec, bool start);
void Tick(bool station_connected, bool local_service);
int NextWakeSeconds();
bool WantsCacheConnection();
void NoteConnectionAttempt();
bool CacheBusy();
void ReleaseCacheForRecording();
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
