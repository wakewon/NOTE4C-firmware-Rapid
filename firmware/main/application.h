#ifndef _APPLICATION_H_
#define _APPLICATION_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "audio_service.h"
#include "device_state.h"

namespace reminder { struct Notice; }

namespace ui {
class RawDrawUiManager;
enum class RawDrawPageId;
struct RawDrawStatusBarData;
}

enum class NetworkEvent;
struct esp_pm_lock;  // esp_pm_lock_handle_t
struct tskTaskControlBlock;  // TaskHandle_t

enum class WifiPolicy { Off, OnDemand, Always };

class Application {
public:
    static Application& GetInstance() {
        static Application instance;
        return instance;
    }

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    // display_stall_recovery_boot: the runtime guard restarted the device.
    // user_restart_bounce: this is the deep-sleep bounce main.cc inserts after
    // a requested esp_restart(); it reports a timer wake but is not a
    // scheduled one.
    void Initialize(bool display_stall_recovery_boot = false,
                    bool user_restart_bounce = false);
    void Run();

    DeviceState GetDeviceState() const { return state_.load(std::memory_order_acquire); }
    bool SetDeviceState(DeviceState state);

    void Schedule(std::function<void()>&& callback);
    void PowerDownUnusedAudio();
    void ShowReminderNotice(reminder::Notice notice);
    void PlaySound(const std::string_view& sound);
    void PlaySound(const std::string_view& sound, int duration_ms);
    void MuteSound();
    void StopSound();
    bool CanEnterSleepMode() const;

    AudioService& GetAudioService();
    ui::RawDrawUiManager* GetRawDrawUiManager() { return rawdraw_ui_manager_.get(); }
    bool IsInputReady() const {
        return input_ready_.load(std::memory_order_acquire);
    }

    // Pushes battery/network state into the status bar and the settings
    // items, and -- with request_refresh, outside a button handler, when
    // something visible changed -- refreshes the page with the fast path.
    void UpdateStatusBarForUi(bool request_refresh = true);
    void OnSntpSynchronized();
    void NoticeVoiceNetworkWork() { voice_network_work_.store(true); }
    bool RequestVoiceConnection(int timeout_ms = 30000);
    enum class VoiceConnection { Ready, Unavailable, Timeout };
    VoiceConnection WaitForVoiceConnection(bool local_service, int timeout_ms);  // Voice workers only.

    // Cross-task request surface. Every one of these may be called from an
    // HTTP handler, a network event task or the button task; each only
    // publishes intent, and the app-task supervisor loop applies it. Nothing
    // outside the app task may drive the radio or the schedule directly.
    void RequestSlideshowIntervalChange(int minutes);
    void RequestWebServiceClose(uint32_t session, bool disable_wifi, bool sleep);
    void RequestWifiDisabled(const char* reason);
    void RequestManualSleep(bool disable_wifi = false);
    // Fixed UTC offset in minutes. The time itself only ever comes from SNTP
    // (and the RTC that keeps it across power cycles).
    bool RequestTimeZoneChange(int offset_minutes);

    enum class ButtonAction : uint8_t {
        UpClick,
        DownClick,
        BootClick,
        UpLongPress,
        DownLongPress,
        BootLongPress,
        WifiConfigCombo,
        BootReleased,
        BootDoubleClick,
        MenuConfirm,
    };
    // The only entry point for physical buttons. Called on the button task at
    // the moment of the event, which is where input readiness has to be
    // sampled (see the definition).
    void PostButtonAction(ButtonAction action, int64_t released_us = 0);
    bool MenuConfirmOnRelease() const;

private:
    Application();
    ~Application();

    // Why this boot happened, which decides what the first frame is and
    // whether the session is interactive. See Initialize().
    enum class BootKind : uint8_t {
        ColdBoot,       // power-on, USB/EN reset, or no usable retained state
        UserRestart,    // the settings restart, after main.cc's deep-sleep bounce
        ScheduledWake,  // RTC timer wake with a valid retained schedule
        ButtonWake,     // BOOT/DOWN EXT1 wake; the press is replayed
        ChargerWake,    // charger CHRG/FULL pin woke the device
        Recovery,       // panic, watchdog, brownout or stall-guard restart
    };

    std::atomic<DeviceState> state_{kDeviceStateUnknown};
    std::atomic<bool> wifi_connected_{false};
    std::atomic<bool> voice_network_work_{false};
    std::atomic<WifiPolicy> wifi_policy_{WifiPolicy::Off};
    bool WifiEnabled() const { return wifi_policy_.load() != WifiPolicy::Off; }
    bool KeepWifiOn() const { return wifi_policy_.load() == WifiPolicy::Always && !battery_critical_ && !quiet_recovery_; }
    int64_t wifi_retry_after_us_ = 0;
    std::atomic<bool> input_ready_{false};
    // True while a scheduled (timer) wake is still able to turn interactive:
    // a press during it promotes the session instead of being dropped.
    std::atomic<bool> scheduled_wake_accepts_input_{false};
    AudioService audio_service_;
    std::mutex audio_lifecycle_mutex_;
    std::unique_ptr<ui::RawDrawUiManager> rawdraw_ui_manager_;
    BootKind boot_kind_ = BootKind::ColdBoot;
    bool audio_started_ = false;
    bool network_initialized_ = false;
    bool scheduler_timer_wake_ = false;
    bool slideshow_due_ = false;
    bool slideshow_refresh_requested_ = false;
    bool display_invalidation_due_ = false;
    bool display_invalidation_refresh_requested_ = false;
    bool network_sync_pending_ = false;
    uint32_t scheduled_network_jobs_pending_ = 0;
    static constexpr uint32_t kScheduledNetworkJobCalendar = 1u << 2;
    static constexpr uint32_t kScheduledNetworkJobTimeSync = 1u << 0;
    static constexpr uint32_t kScheduledNetworkJobReminderCache = 1u << 1;
    std::atomic<bool> manual_sleep_requested_{false};
    std::atomic<bool> sntp_sync_pending_{false};
    std::atomic<bool> wifi_disable_requested_{false};
    // Merged on the app task after the HTTP handler has replied.
    struct {
        uint32_t session = 0;
        int64_t deadline_us = 0;
        bool disable_wifi = false;
        bool sleep = false;
    } pending_web_close_;
    // -1 means "no request". Written by cross-task requesters, consumed once
    // by the app task.
    std::atomic<int> requested_slideshow_interval_{-1};
    static constexpr int kNoTimeZoneRequest = -100000;
    std::atomic<int> requested_time_zone_{kNoTimeZoneRequest};
    bool planner_home_ = true;
    int slideshow_interval_minutes_ = 0;
    int network_sync_interval_minutes_ = 0;
    int64_t network_sync_deadline_us_ = 0;
    int64_t wifi_connect_deadline_us_ = 0;
    int64_t interactive_idle_since_us_ = 0;
    int64_t external_power_probe_deadline_us_ = 0;
    int64_t display_freshness_probe_deadline_us_ = 0;
    // esp_timer time of the last physical button action (or of the start of
    // the interactive session). Drives the awake slideshow's return from idle
    // pages and the local-service idle timeout.
    int64_t last_input_us_ = 0;
    // Settings "重启" needs a second press inside this window.
    int64_t restart_confirm_deadline_us_ = 0;
    bool restart_requested_ = false;
    int64_t restart_requested_at_us_ = 0;
    bool external_power_present_ = false;
    // Battery protection (see kCriticalBatteryPercent).
    bool battery_critical_ = false;
    // Too many consecutive unexpected resets: paint nothing, start no radio.
    bool quiet_recovery_ = false;
    int battery_level_at_boot_ = -1;
    // Header marks on the pages without a status bar. The battery one has
    // hysteresis so a reading that wobbles at the threshold does not redraw
    // the planner on every wake; the network one is retained across sleep
    // (s_retained_schedule.network_failed).
    bool battery_alert_ = false;
    bool network_session_connected_ = false;
    // Wi-Fi is joined on demand. These open what asked for it once the
    // connection is up (or, for web management, the hotspot if it is not).
    bool web_management_waiting_wifi_ = false;
    void OpenServicesWaitingForWifi(bool interactive);
    // Wi-Fi linger: see PumpNetworkLinger().
    int64_t network_release_at_us_ = 0;
    int64_t network_linger_us_ = 20LL * 1000 * 1000;
    int64_t sntp_wait_started_us_ = 0;
    bool NetworkInUse(int64_t now_us) const;
    void PumpNetworkLinger(int64_t now_us);
    bool VoiceProviderReady() const;
    void ApplyAlerts(ui::RawDrawStatusBarData& data, int level, bool charging, bool discharging);
    void SetNetworkFailed(bool failed);

    // Power management. awake_lock_ forbids auto light sleep and is held at
    // all times except inside the low-power wait window: a scheduled wake on
    // battery, waiting out its waveform with nothing else to do.
    esp_pm_lock* awake_lock_ = nullptr;
    bool low_power_wait_active_ = false;
    int64_t low_power_wait_started_us_ = 0;
    void InitializePowerManagement();
    void UpdateLowPowerWait(bool display_busy);
    void EndLowPowerWait(const char* reason);

    enum class SleepPhase {
        Awake,
        WaitingForDisplay,
        ReadyToCommit,
    };
    SleepPhase sleep_phase_ = SleepPhase::Awake;
    const char* pending_sleep_reason_ = nullptr;
    std::mutex scheduled_callbacks_mutex_;
    std::vector<std::function<void()>> scheduled_callbacks_;
    // The task running Run(); Schedule() notifies it so a callback does not
    // wait out the loop period.
    std::atomic<tskTaskControlBlock*> main_task_{nullptr};

    // Slideshow / network-sync schedule. One owner (this class), one deadline
    // per job, expressed in the RTC microsecond counter so a single absolute
    // value stays correct across deep sleep, an early GPIO wake and a long
    // awake session alike.
    void ResetSlideshowDeadline();
    void ResetNetworkSyncDeadline();
    void NormalizeScheduleDeadlines();
    void ApplySlideshowInterval(int minutes);
    void ApplyTimeZone(int offset_minutes);
    bool IsSlideshowDue() const;
    int SecondsUntilSlideshow() const;
    int SecondsUntilNetworkSync() const;
    void PumpSlideshowSchedule();

    void EnsureNetworkInitialized();
    void ApplyPendingWifiDisableRequest();
    void DisableWifiAndPersist(const char* reason);
    void StartInteractiveWifiAttempt(int64_t deadline_us = 0);
    void RequestOutlookSync(bool audit = false);
    void StartScheduledNetworkSync();
    void CheckScheduledJobsOnConnection();
    void CompleteScheduledNetworkJob(uint32_t job);
    void FinishScheduledNetworkSession(const char* reason);
    void EnterLowPowerSleep(const char* reason);
    void CommitLowPowerSleep();
    void EnterScheduledSleep();
    void EnterManualSleep();
    void NoteButtonActivity();
    int64_t InteractiveWindowUs() const;
    void EnterWifiConfigMode();
    // Leaves the Wi-Fi config hotspot for the desktop; false if it is not up.
    bool ExitWifiConfigPortal(const char* trigger);
    bool ActivateDesktopItem(ui::RawDrawPageId page);
    void OnUpClick();
    void OnDownClick();
    void OnUpLongPress();
    void OnDownLongPress();
    void OnWifiConfigComboLongPress();
    void OnBootClick(bool double_click, int64_t released_us);
    void OnBootLongPress(uint32_t releases);
    std::atomic<uint32_t> boot_release_count_{0};
    void DispatchButtonAction(ButtonAction action, uint32_t releases, int64_t released_us);
    void HandleInputDuringScheduledWake(ButtonAction action, uint32_t releases, int64_t released_us);
    void PromoteScheduledWakeToInteractive(const char* reason);
    void StopIdleLocalServices(int64_t idle_us);
    void ApplyPendingWebServiceClose();
    void StopConfigApIfRunning();
    void OnRestartItemActivated();
    void UpdateBatteryProtection(int level, bool external_power);
    void ShowLowBatteryNoticeBeforeSleep();
    void DrainScheduledCallbacks();
    void HandleNetworkEvent(NetworkEvent event, const std::string& data);
    void HandleSntpSynchronized();

    // Held for the duration of a button handler. Every path reachable from one
    // ends by rendering the resulting state and refreshing it with the menu's
    // FAST_BW intent, so anything that runs underneath must not also queue a
    // background redraw -- that would repaint identical content a second time,
    // and RequestActivePageRefresh() escalates it to FULL_COLOR, preempting the
    // FAST_BW the handler chose.
    //
    // A flag rather than a parameter because the suppressed callers are not
    // the handler itself but everything it reaches: NoteButtonActivity() and
    // the settings-item callbacks all fold a fresh battery/Wi-Fi sample into
    // the frame through UpdateStatusBarForUi(), several levels down from the
    // On*Click() that will repaint on its way out. Those pushes see genuine
    // state changes, so comparing values cannot filter them out.
    //
    // (Board network events used to add a second, harder case by arriving
    // *inside* a handler: WifiManager::StopStation() raises
    // WifiEvent::Disconnected synchronously. They are now routed through
    // Schedule() and drained on a later tick, so only the direct callers above
    // remain.)
    class InputScope {
    public:
        explicit InputScope(Application& app) : app_(app) {
            app_.input_scope_depth_.fetch_add(1, std::memory_order_acq_rel);
        }
        ~InputScope() { app_.input_scope_depth_.fetch_sub(1, std::memory_order_acq_rel); }
        InputScope(const InputScope&) = delete;
        InputScope& operator=(const InputScope&) = delete;

    private:
        Application& app_;
    };

    bool InInputScope() const {
        return input_scope_depth_.load(std::memory_order_acquire) > 0;
    }

    std::atomic<int> input_scope_depth_{0};
};

#endif  // _APPLICATION_H_
