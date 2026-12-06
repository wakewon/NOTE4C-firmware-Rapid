/**
 * @file rawdraw_ui_manager.h
 * @brief RawDraw-based UI manager (no LVGL dependency)
 *
 * Manages rawdraw page renderers, status bar drawing, page switching,
 * and button event routing. Renders directly to the 1bpp framebuffer.
 */

#ifndef RAWDRAW_UI_MANAGER_H
#define RAWDRAW_UI_MANAGER_H

// Include LVGL header FIRST so font_engine.h detects LVGL types and skips redefining them
#include "boards/zectrix-s3-epaper-4.2/custom_lcd_display.h"

#include "ui/renderers/rawdraw/page_renderer.h"
#include "ui/renderers/rawdraw/chat_renderer.h"
#include "ui/renderers/rawdraw/settings_renderer.h"
#include "ui/renderers/rawdraw/ebook_renderer.h"
#include "ui/renderers/rawdraw/wifi_renderer.h"
#include "ui/renderers/rawdraw/photo_gallery.h"
#include "ui/renderers/rawdraw/photo_detail_renderer.h"
#include "ui/renderers/rawdraw/weather_renderer.h"
#include "ui/renderers/rawdraw/weather_detail_renderer.h"
#include "ui/renderers/rawdraw/news_renderer.h"
#include "ui/renderers/rawdraw/lifebar_renderer.h"
#include "ui/renderers/rawdraw/almanac_renderer.h"
#include "ui/renderers/rawdraw/log_renderer.h"
#include "ui/renderers/rawdraw/yearprogress_renderer.h"
#include "ui/renderers/rawdraw/font_debug_renderer.h"
#include "ui/renderers/rawdraw/font_metrics_renderer.h"
#include "ui/renderers/rawdraw/calendar_renderer.h"
#include "ui/renderers/rawdraw/voice_memo_renderer.h"
#include "ui/renderers/rawdraw/ap_transfer_renderer.h"
#include "ui/renderers/rawdraw/ap_transfer_server.h"
#include "rawdraw/rawdraw.h"
#include "rawdraw/theme.h"
#include "rawdraw/style.h"
#include "rawdraw/framebuffer.h"
#include "rawdraw/clock.h"
#include "rawdraw/components/voice_wakeup.h"

#include <memory>
#include <string>
#include <functional>
#include <cstdint>
#include <array>
#include <atomic>
#include <vector>
#include <mutex>

// Forward declaration
class CustomLcdDisplay;

namespace ui {

/**
 * @brief Page identifiers for the rawdraw UI
 *
 * Only pages with rawdraw renderers are included here.
 * Separate from ui::PageId to avoid conflict with LVGL UiManager.
 */
enum class RawDrawPageId {
    Chat = 0,
    Ebook = 2,
    Wifi = 3,
    Settings = 4,
    Gallery = 5,
    Weather = 6,
    News = 7,
    WeatherDetail = 8,
    PhotoDetail = 9,
    LifeBar = 10,
    Almanac = 11,
    Log = 12,
    YearProgress = 13,
    Calendar = 14,
    FontDebug = 15,
    FontMetrics = 16,
    APTransfer = 17,
    VoiceMemos = 18,
    Count,
};

/**
 * @brief Status bar data for rawdraw rendering
 */
struct RawDrawStatusBarData {
    std::string page_title;
    std::string central_text;  // Overrides page_title when non-empty (e.g. "录音中...", "file.txt 1/3")
    bool wifi_connected = false;
    bool server_connected = false;
    bool bluetooth_enabled = false;
    int battery_level = -1;       // -1 = unknown
    bool battery_charging = false;
    bool battery_vertical = false;
    std::string date_format;      // "" = default (M月D日), "iso" = yyyy-mm-dd, "hidden" = hide date
    std::string server_date;      // date from WSS (yyyy-mm-dd), fallback for RTC
    std::string server_weekday;   // weekday from WSS (周一~周日)
    // Decided by the application: low battery (with hysteresis, never on
    // external power) and a failed connection while Wi-Fi is switched on.
    bool battery_alert = false;
    bool network_alert = false;
};

enum PersistentAlert : uint8_t {
    kAlertBatteryLow = 1u << 0,
    kAlertNetwork = 1u << 1,
};

/**
 * @brief Refresh callback type
 *
 * Called after RenderAll to trigger EPD update.
 * The caller (typically CustomLcdDisplay) provides this callback
 * to handle the actual EPD refresh timing.
 */
enum class RefreshIntent {
    FullColor,
    // Default fast path for content such as photos: recover color after 10 s.
    FastBwQuality,
    // Menus/cursors can remain monochrome longer: recover color after 30 s.
    FastBwDeferredInteraction,
    // Establish a readable two-ink menu when entering from native color.
    FastBwMenuEntry,
    FastBwPlannerFocus,
};

enum class PersistentRestoreKind : uint8_t {
    None = 0,
    Gallery = 1,
    Planner = 2,
};

struct PersistentDisplayContract {
    rawdraw::PersistentDisplayDependencies visible_dependencies = 0;
    rawdraw::PersistentDisplayDependencies wake_dependencies = 0;
    PersistentRestoreKind restore_kind = PersistentRestoreKind::None;
    bool restorable = false;
};

struct PersistentDisplaySnapshot {
    int64_t board_deadline = 0;
    int date_key = -1;
    int minute_key = -1;
    int battery_level = -1;
    bool wifi_connected = false;
    bool server_connected = false;
    bool battery_charging = false;
    uint8_t alerts = 0;  // PersistentAlert bits; fits the former padding byte
};

struct PersistentDisplayMetadata {
    PersistentDisplayContract contract;
    PersistentDisplaySnapshot snapshot;
};

struct PersistentFramePreparation {
    rawdraw::PersistentDisplayDependencies changed_dependencies = 0;
    rawdraw::PersistentDisplayDependencies visible_changes = 0;
    bool framebuffer_changed = false;
    bool refresh_requested = false;
};

using RefreshCallback =
    std::function<void(const rawdraw::Rect& dirty_rect, RefreshIntent intent)>;
using PageSwitchCallback = std::function<void(RawDrawPageId page)>;

/**
 * @brief RawDraw UI Manager
 *
 * Central UI manager that:
 * - Owns all rawdraw page renderers
 * - Manages page switching with full framebuffer clear + re-render
 * - Routes button events to the active page renderer
 * - Draws the status bar + active page content
 * - Provides data update methods for each page
 *
 * Unlike the LVGL UiManager, this operates directly on the 1bpp framebuffer.
 * No LVGL objects, no tabview, no display driver — just raw pixels.
 */
class RawDrawUiManager {
public:
    explicit RawDrawUiManager(bool planner_home);
    void SetPlannerHome(bool enabled);
    void SetDesktopActionCallback(std::function<bool(RawDrawPageId)> callback) { desktop_action_cb_ = std::move(callback); }
    RawDrawPageId HomePage() const { return home_page_; }
    ~RawDrawUiManager();

    /**
     * @brief Initialize the UI manager
     *
     * @param lcd Pointer to CustomLcdDisplay for framebuffer access
     * @param refresh_cb Optional callback to trigger EPD refresh after rendering
     */
    void Init(CustomLcdDisplay* lcd, RefreshCallback refresh_cb = nullptr,
              bool defer_initial_refresh = false);
    void SetPageSwitchCallback(PageSwitchCallback callback) { page_switch_cb_ = std::move(callback); }

    /**
     * @brief Switch to a different page
     *
     * Clears the entire framebuffer and re-renders the new page.
     *
     * @param page Target page ID
     */
    void SwitchPage(RawDrawPageId page);

    /**
     * @brief Set current page without rendering
     *
     * Updates page state (current_page_, title, renderer init) but
     * does NOT clear framebuffer or trigger refresh. Use when the
     * caller will handle rendering in a single pass.
     *
     * @param page Target page ID
     */
    void SetCurrentPageWithoutRender(RawDrawPageId page);

    /**
     * @brief Get the current active page
     */
    RawDrawPageId GetCurrentPage() const { return current_page_; }
    bool IsDisplayRefreshPending() const;
    bool WaitingInputPulse(int64_t now);

    /**
     * @brief Get the active page renderer (may be null)
     */
    rawdraw::PageRenderer* GetActiveRenderer() const;

    /**
     * @brief Handle a button event
     *
     * Routes the event to the active page renderer's HandleInput().
     * If the renderer handles it, marks the framebuffer dirty and
     * requests a refresh.
     *
     * @param event Button event
     * @return true if the event was consumed
     */
    bool HandleInput(const rawdraw::ButtonEvent& event);

    // The menu takes precedence over the page it covers.
    bool CanStartVoiceCapture() const;
    bool MenuFrameActive() const { return menu_frame_active_.load(std::memory_order_acquire); }
    bool IsQuickSwitchOpen() const { return quick_switch_open_; }
    bool IsApTransferRunning() const {
        return ap_transfer_server_ && ap_transfer_server_->IsRunning();
    }
    bool IsApTransferModeRunning() const {
        return ap_transfer_server_ && ap_transfer_server_->IsRunning() && ap_transfer_server_->IsApMode();
    }
    bool IsLanHttpServerRunning() const {
        return ap_transfer_server_ && ap_transfer_server_->IsRunning() && ap_transfer_server_->IsLanMode();
    }
    bool IsHttpServerRunning() const {
        return ap_transfer_server_ && ap_transfer_server_->IsRunning();
    }
    void StartApTransferMode(bool force_hotspot = false);
    void StopApTransferMode(bool return_home = true);
    // The web-management page while Wi-Fi is being joined for it.
    void ShowWebManagementConnecting();
    bool StopWebServiceSession(uint32_t session);
    void ShowWifiConfigPage(const std::string& ssid,
                            const std::string& password,
                            const std::string& url);
    void StopLanHttpServer();

    /**
     * @brief Render everything to the framebuffer
     *
     * Draws the status bar at the top, then calls the active page
     * renderer's Render() for the content area.
     *
     * @param fb Framebuffer pointer (1bpp)
     * @param width Framebuffer width
     * @param height Framebuffer height
     */
    void RenderAll(uint8_t* fb, int width, int height);

    /**
     * @brief Update the status bar data
     *
     * Does NOT trigger a render — call RenderAll() or HandleInput()
     * to display the changes.
     */
    // Returns whether any rendered field actually changed. Callers that only
    // push state (network events, periodic polls) use this to avoid ordering a
    // refresh for a frame that would come out pixel-identical.
    bool UpdateStatusBar(const RawDrawStatusBarData& data);

    PersistentDisplayContract GetCurrentPersistentDisplayContract() const;
    PersistentDisplayMetadata GetDisplayedPersistentMetadata() const;
    rawdraw::PersistentDisplayDependencies GetVisiblePersistentChanges() const;
    void AdoptRetainedPersistentMetadata(const PersistentDisplayMetadata& metadata);
    bool PrepareRetainedGalleryFrame(int retained_index,
                                     bool retained_fullscreen, bool refresh);
    // Rebuilds the retained gallery state (selection + fullscreen) as the
    // current page. With refresh=false only the framebuffer is redrawn, for
    // wakes where the glass is known to still show that frame.
    bool RestoreRetainedGalleryState(int retained_index, bool retained_fullscreen,
                                     bool refresh);
    // Renders the current page and requests the boot full-colour baseline.
    void PresentBootBaseline();
    bool RestoreHomeState(int photo_index, bool fullscreen, bool refresh);
    // True once this boot has rebuilt (or drawn) the state that the glass
    // shows. False after AdoptRetainedPersistentMetadata() until a Prepare*/
    // Restore* call reconstructs it.
    bool DisplayedStateReconstructed() const { return current_state_matches_display_; }
    // esp_timer time of the last HTTP connection to the local server, or 0.
    int64_t GetHttpLastActivityUs() const;
    bool PrepareRetainedDisplayInvalidation(int retained_index,
                                            bool retained_fullscreen);
    PersistentFramePreparation PreparePersistentFrame();
    void BeginPersistentSleepPreparation();
    void StopHttpServicesForSleep();
    static const char* DescribePersistentDependencies(
        rawdraw::PersistentDisplayDependencies dependencies,
        char* buffer, size_t buffer_size);

    /**
     * @brief Get current status bar data (non-const copy)
     */
    RawDrawStatusBarData GetStatusBarData() const {
        std::lock_guard<std::mutex> lock(ui_state_mutex_);
        return status_bar_data_;
    }
    uint8_t CurrentAlerts() const { return CapturePersistentSnapshot().alerts; }

    // ============================================================
    // Page data update methods
    // ============================================================

    /**
     * @brief Add a chat message to the chat page
     */
    void AddChatMessage(const std::string& text, rawdraw::ChatRole role);

    /**
     * @brief Clear all chat messages
     */
    void ClearChat();

    /**
     * @brief Begin streaming text to chat page
     */
    void BeginChatStream();

    /**
     * @brief Append streaming text chunk to chat page
     */
    bool AppendChatText(const char* chunk);

    /**
     * @brief End streaming text on chat page
     */
    void EndChatStream();

    /**
     * @brief Show/hide status bubble on chat page
     */
    void ShowChatStatus(const std::string& status, rawdraw::ChatRole role);
    void HideChatStatus();

    /**
     * @brief Set listening state on chat page
     */
    void SetChatListening(bool listening);

    /**
     * @brief Set bottom status text on chat page
     */
    void SetChatBottomStatus(const std::string& status);

    /**
     * @brief Set settings page items
     */
    void SetSettingsItems(const std::vector<rawdraw::SettingsItemDef>& items);

    /**
     * @brief Update a settings item value
     */
    void UpdateSettingsItem(int index, const std::string& value);

    /**
     * @brief Update a settings item checkbox state
     */
    void UpdateSettingsChecked(int index, bool checked);

    /**
     * @brief Switch and persist the global RawDraw theme.
     */
    void SetRawDrawTheme(rawdraw::ThemeId theme_id);
    rawdraw::ThemeId GetRawDrawTheme() const;

    /**
     * @brief Update WiFi status page data
     */
    void UpdateWifiStatus(const rawdraw::WifiStatus& status);

    /**
     * @brief Get WiFi status
     */
    rawdraw::WifiStatus GetWifiStatus() const;

    /**
     * @brief Set WiFi blinking animation state
     */
    void SetWifiBlinking(bool blinking);

    /**
     * @brief Toggle lifebar page visibility (controlled via settings)
     */
    void SetLifeBarVisible(bool visible);
    bool IsLifeBarVisible() const;

    // ============================================================
    // Page renderer access (for advanced usage)
    // ============================================================

    rawdraw::ChatRenderer* GetChatRenderer() { return chat_renderer_.get(); }
    rawdraw::EbookRenderer* GetEbookRenderer() { return ebook_renderer_.get(); }
    rawdraw::WifiRenderer* GetWifiRenderer() { return wifi_renderer_.get(); }
    rawdraw::SettingsRenderer* GetSettingsRenderer() { return settings_renderer_.get(); }
    rawdraw::PhotoGalleryRenderer* GetPhotoGalleryRenderer() { return photo_gallery_renderer_.get(); }
    rawdraw::PhotoDetailRenderer* GetPhotoDetailRenderer() { return photo_detail_renderer_.get(); }
    rawdraw::WeatherRenderer* GetWeatherRenderer() { return weather_renderer_.get(); }
    rawdraw::WeatherDetailRenderer* GetWeatherDetailRenderer() { return weather_detail_renderer_.get(); }
    rawdraw::NewsRenderer* GetNewsRenderer() { return news_renderer_.get(); }
    rawdraw::LifeBarRenderer* GetLifeBarRenderer() { return lifebar_renderer_.get(); }
    rawdraw::AlmanacRenderer* GetAlmanacRenderer() { return almanac_renderer_.get(); }
    rawdraw::LogRenderer* GetLogRenderer() { return log_renderer_.get(); }
    rawdraw::YearProgressRenderer* GetYearProgressRenderer() { return yearprogress_renderer_.get(); }
    rawdraw::CalendarRenderer* GetCalendarRenderer() { return calendar_renderer_.get(); }
    rawdraw::FontDebugRenderer* GetFontDebugRenderer() { return font_debug_renderer_.get(); }
    rawdraw::FontMetricsRenderer* GetFontMetricsRenderer() { return font_metrics_renderer_.get(); }
    rawdraw::ApTransferRenderer* GetApTransferRenderer() { return ap_transfer_renderer_.get(); }

    // ============================================================
    // Display dimensions
    // ============================================================

    int GetWidth() const { return width_; }
    int GetHeight() const { return height_; }

    /**
     * @brief Request a full EPD refresh (for clearing ghosting)
     * Only sets a flag — does NOT actually push fb to EPD.
     * Use TriggerRefresh() for immediate EPD update.
     */
    void RequestFullRefresh();

    /**
     * @brief Queue a re-render of the current page on the main/UI loop.
     *
     * Use this from callbacks that may run outside LanMicApp::Run().
     */
    void RequestActivePageRefresh(
        RefreshIntent intent = RefreshIntent::FullColor);
    // Slideshow timing is not owned here. Application owns one deadline that
    // survives deep sleep and drives both the awake and the wake-up advance;
    // this class only performs the advance and reports the events that should
    // restart the dwell.
    //
    // `dwell_reset` fires whenever a user action makes a new photo visible;
    // `interval_changed` carries a new interval requested over HTTP, which the
    // application must validate, persist and re-arm. Both are invoked on the
    // UI task.
    void SetSlideshowDwellResetCallback(std::function<void()> callback) {
        slideshow_dwell_reset_cb_ = std::move(callback);
    }
    void SetSlideshowIntervalChangedCallback(std::function<void(int)> callback) {
        slideshow_interval_changed_cb_ = std::move(callback);
    }
    // An idle gallery card can enter fullscreen. Other pages and overlays own their screen.
    bool AdvanceGallerySlideshow(bool allow_fullscreen);
    // retained_fullscreen: the glass shows retained_index fullscreen, so a
    // slideshow with nothing to advance to leaves it alone.
    bool PrepareGallerySlideshowFrame(int retained_index, bool advance,
                                      bool retained_fullscreen = false);
    // Before deep sleep: leave a non-gallery page (Settings, a stopped
    // service page) for the gallery and queue its full-colour frame.
    bool ReturnToHomeForSleep();
    // Replaces the frame with a "battery low, please charge" notice and
    // queues its full-colour refresh. The page state is left untouched, so a
    // later wake can rebuild the gallery from the retained selection.
    bool ShowLowBatteryNotice(int battery_level);
    // Empty lines clear it: with a fast refresh after a key (by_key), else in
    // the colour refresh the page owes (see EndTransientRefresh()).
    void AddReminderNotice(reminder::Notice notice);
    void ClearReminderNotice(bool by_key);
    bool HasReminderNotice() const { return !reminders_.empty(); }
    int64_t ReminderColorStartedAt() const;
    bool PrepareGalleryInteractiveWakeFrame(
        int retained_index, bool retained_fullscreen,
        const rawdraw::ButtonEvent& wake_event);
    int GetGallerySelectedIndex() const;
    bool IsGalleryFullscreen() const;
    bool ShowPhotoById(const std::string& photo_id);

    /**
     * @brief Trigger EPD refresh immediately
     *
     * Marks entire framebuffer dirty and calls refresh_cb_ to push
     * fb content to the EPD. This is the method that actually makes
     * pixels appear on the screen.
     *
     * @param intent Automatic state changes use FullColor. FastBwQuality is
     *               the default interactive mode; menus explicitly opt into
     *               FastBwDeferredInteraction.
     */
    void TriggerRefresh(RefreshIntent intent = RefreshIntent::FullColor);
    bool TryDisplayCurrentPhotoRaw4Color();

    /**
     * @brief Get page title for a given RawDrawPageId
     */
    static const char* GetPageTitle(RawDrawPageId page);

    // ============================================================
    // Clock and voice wakeup integration
    // ============================================================

    /**
     * @brief Tick voice wakeup state machine (call from main loop)
     */
    void VoiceWakeupTick();

    /**
     * @brief Trigger voice recording (called on BOOT long-press)
     */
    void VoiceWakeupTrigger(bool network_available);

    /**
     * @brief Signal voice recording completed
     */
    void VoiceWakeupDone();

    /**
     * @brief Check if voice wakeup overlay is currently active
     */
    bool VoiceWakeupIsActive() const;

    /**
     * @brief Process pending minute-clock refresh requests from esp_timer
     *
     * The esp_timer callback only marks a pending flag. Actual framebuffer
     * rendering and EPD refresh happen here on the main/UI loop thread.
     */
    void PumpClockRefresh();

private:
    bool DispatchInput(const rawdraw::ButtonEvent& event);
    std::atomic<int64_t> wait_input_us_{0};
    static bool IsInteractivePage(RawDrawPageId page);
    void SetCurrentPageId(RawDrawPageId page);
    // Display state
    CustomLcdDisplay* lcd_ = nullptr;
    int width_ = 400;
    int height_ = 300;

    // Current page
    // Only SetCurrentPageId() assigns this: it also selects the theme surface.
    RawDrawPageId home_page_;
    RawDrawPageId current_page_ = RawDrawPageId::Gallery;

    // Status bar
    RawDrawStatusBarData status_bar_data_;
    mutable std::mutex ui_state_mutex_;

    // Page renderers (owned)
    std::unique_ptr<rawdraw::ChatRenderer> chat_renderer_;
    std::unique_ptr<rawdraw::EbookRenderer> ebook_renderer_;
    std::unique_ptr<rawdraw::WifiRenderer> wifi_renderer_;
    std::unique_ptr<rawdraw::SettingsRenderer> settings_renderer_;
    std::unique_ptr<rawdraw::PhotoGalleryRenderer> photo_gallery_renderer_;
    std::unique_ptr<rawdraw::PhotoDetailRenderer> photo_detail_renderer_;
    std::unique_ptr<rawdraw::WeatherRenderer> weather_renderer_;
    std::unique_ptr<rawdraw::WeatherDetailRenderer> weather_detail_renderer_;
    std::unique_ptr<rawdraw::NewsRenderer> news_renderer_;
    std::unique_ptr<rawdraw::LifeBarRenderer> lifebar_renderer_;
    std::unique_ptr<rawdraw::AlmanacRenderer> almanac_renderer_;
    std::unique_ptr<rawdraw::LogRenderer> log_renderer_;
    std::unique_ptr<rawdraw::YearProgressRenderer> yearprogress_renderer_;
    std::unique_ptr<rawdraw::CalendarRenderer> calendar_renderer_;
    std::unique_ptr<rawdraw::VoiceMemoRenderer> memo_renderer_;
    std::unique_ptr<rawdraw::FontDebugRenderer> font_debug_renderer_;
    std::unique_ptr<rawdraw::FontMetricsRenderer> font_metrics_renderer_;
    std::unique_ptr<rawdraw::ApTransferRenderer> ap_transfer_renderer_;
    std::unique_ptr<rawdraw::ApTransferServer> ap_transfer_server_;

    // Refresh callback (provided by CustomLcdDisplay)
    RefreshCallback refresh_cb_;
    PageSwitchCallback page_switch_cb_;
    std::function<bool(RawDrawPageId)> desktop_action_cb_;

    // Full refresh flag
    bool full_refresh_pending_ = false;

    // Clock component (persistent, drawn on every RenderAll)
    rawdraw::Clock clock_;
    esp_timer_handle_t clock_refresh_timer_ = nullptr;
    esp_timer_handle_t transient_refresh_timer_ = nullptr;
    std::atomic<bool> clock_refresh_pending_{false};
    std::atomic<bool> transient_refresh_pending_{false};
    std::atomic<bool> active_page_refresh_pending_{false};
    std::atomic<bool> active_page_full_refresh_pending_{false};
    std::atomic<int> active_page_fast_refresh_intent_{
        static_cast<int>(RefreshIntent::FastBwDeferredInteraction)};
    std::atomic<bool> gallery_storage_sync_pending_{false};
    std::atomic<bool> input_refresh_locked_{false};
    int last_clock_minute_key_ = -1;
    std::function<void()> slideshow_dwell_reset_cb_;
    std::function<void(int)> slideshow_interval_changed_cb_;
    bool persistent_sleep_preparing_ = false;
    bool current_state_matches_display_ = true;
    // Set by the first RenderAll() after boot. A deferred Init() renders
    // nothing, so until then the framebuffer is still the blank allocation.
    bool framebuffer_holds_page_ = false;
    int framebuffer_date_key_ = -1;
    PersistentDisplayMetadata displayed_metadata_{};
    std::mutex gallery_storage_sync_mutex_;
    std::string gallery_preferred_photo_id_;
    std::string gallery_show_photo_id_;

    // Voice wakeup overlay state
    rawdraw::VoiceWakeupState voice_wakeup_state_;

    std::vector<reminder::Notice> reminders_;
    size_t reminder_index_ = 0;
    uint32_t reminder_frame_ = 0;
    void SelectReminderLocked(size_t index);

    // Global quick switch overlay
    std::atomic<bool> menu_frame_active_{false};
    bool quick_switch_open_ = false;
    bool desktop_save_failed_ = false;
    int help_page_ = -1;
    rawdraw::DesktopMenuItem desktop_cursor_ = rawdraw::DesktopMenuItem::Planner;

    // Internal helpers
    rawdraw::PageRenderer* GetRendererForPage(RawDrawPageId page) const;
    void InitRenderer(RawDrawPageId page);
    void RefreshActivePage(RefreshIntent intent = RefreshIntent::FullColor);
    void RefreshActivePageRect(
        const rawdraw::Rect& rect,
        RefreshIntent intent = RefreshIntent::FullColor);
    void DrawStatusBar(uint8_t* fb, int width, int height);
    void ArmClockRefreshTimer();
    void ArmTransientRefreshTimer(int delay_ms = 2000);
    static void OnClockRefreshTimer(void* arg);
    static void OnTransientRefreshTimer(void* arg);
    void NotifySlideshowDwellReset();
    void QueueGalleryStorageSync(const char* preferred_photo_id = nullptr);
    void DrawGlobalPageFrame(uint8_t* fb, int width, int height);
    bool HandleDesktopMenuInput(const rawdraw::ButtonEvent& event);
    // The voice page returns to the page it was opened from (the planner or
    // the photo it covered); from anywhere else, to the standby desktop.
    RawDrawPageId voice_return_page_ = RawDrawPageId::Calendar;
    bool voice_worker_was_busy_ = false;
    void PumpVoiceResult();
    // The planner's result line is a transient: shown with a fast waveform,
    // removed kTransientHoldUs after that waveform finished, by the colour
    // refresh the page owes anyway (it replaces the idle recovery), so the
    // message costs no waveform of its own. A key press removes it earlier
    // with the key's own fast refresh.
    bool transient_pending_ = false;
    int64_t transient_end_us_ = 0;  // 0 until the waveform showing it ends
    void PumpTransient();
    void EndTransientRefresh();
    // date: the day to show (0 = today, negative = keep the current view).
    void SwitchToPlannerAt(int date, const std::string& notice, bool is_error);
    void RefreshRect(const rawdraw::Rect& rect,
                     RefreshIntent intent = RefreshIntent::FullColor);
    void MarkAllRenderersFullRefresh();
    PersistentDisplaySnapshot CapturePersistentSnapshot() const;
    rawdraw::PersistentDisplayDependencies GetPersistentChanges() const;
    void RecordCurrentFrameAsDisplayed();
    // After a rebuild without a waveform: if the framebuffer is what the glass
    // shows (CustomLcdDisplay::AdoptFramebufferIfOnGlass()), record it as the
    // displayed frame. Returns whether it was.
    bool AdoptFrameIfOnGlass();
    // Returns false if the framebuffer mutex could not be acquired in time.
    // Sleep-critical callers must treat that as "frame not prepared" rather
    // than waiting.
    bool RenderActivePageToFramebuffer();
    // False only if nothing was rendered yet and rendering now failed.
    bool EnsureFramebufferHoldsPage();
    bool HasGlobalChrome() const;
};

}  // namespace ui

#endif  // RAWDRAW_UI_MANAGER_H
