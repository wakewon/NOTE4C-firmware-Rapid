#include "common/management_session.h"
/**
 * @file rawdraw_ui_manager.cc
 * @brief RawDraw-based UI manager implementation
 */

#include "rawdraw_ui_manager.h"
// Include LVGL-containing header FIRST so font_engine.h detects LVGL types
#include "boards/zectrix-s3-epaper-4.2/custom_lcd_display.h"
#include "common/photo_storage.h"
#include "common/reminders.h"
#include "common/voice_memos.h"
#include "rawdraw/style.h"
#include "rawdraw/planner_font.h"
#include "rawdraw/rawdraw.h"
#include "rawdraw/theme.h"
#include "rawdraw/clock.h"
#include "rawdraw/layout_utils.h"
#include "rawdraw/components/voice_wakeup.h"
#include "rawdraw/font_engine.h"  // for fa_settings_16 font
#include "components/78__xiaozhi-fonts/include/fa_settings.h"  // for icon macros
#include "lvgl.h"
#include "settings.h"
#include "wifi_manager.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <string>
#include <ctime>

static const char* kTag = "RawDrawUiManager";
static constexpr const char* kRawDrawThemeNvsKey = "rawdraw_theme";
// Four-color e-paper cannot reliably partial-refresh the status bar in this
// driver path; even a one-minute clock change becomes a full 400x300 refresh
// and keeps the panel busy for 10s+. Keep the timer code in place, but leave
// it disabled for now. To restore minute-by-minute clock updates later, flip
// this to true after a safe status-bar-only refresh path exists.
static constexpr bool kEnableMinuteClockRefresh = false;
// The render task holds the framebuffer mutex only for a dirty-rect merge or a
// 30 KB snapshot, never across a waveform. Anything longer is a wedged task.
static constexpr uint32_t kFramebufferLockTimeoutMs = 500;
// How long a planner result line stays after the waveform that showed it. It
// is drawn with the 30 s recovery, so taking it down comes first and *is* the
// recovery.
static constexpr int64_t kTransientHoldUs = 10LL * 1000 * 1000;

// What the screen shows of the battery: 10 % steps. Each visible change is a
// waveform, and a slow colour panel has no use for 76 % against 75 %. Never 0
// while there is charge; protection works on the raw reading elsewhere.
static int BatteryStep(int level) {
    if (level < 0) return -1;
    if (level == 0) return 0;
    return std::clamp((level + 5) / 10 * 10, 10, 100);
}

namespace ui {

namespace {

std::string FitTextToWidth(const std::string& text, const lv_font_t* font, int max_width) {
    if (!font || max_width <= 0 || text.empty()) return "";
    if (rawdraw::MeasureTextWidth(text.c_str(), font) <= max_width) return text;

    static const std::string kEllipsis = "...";
    const int ellipsis_w = rawdraw::MeasureTextWidth(kEllipsis.c_str(), font);
    if (ellipsis_w >= max_width) return "";

    std::string fitted;
    const char* p = text.c_str();
    while (*p) {
        const char* start = p;
        uint32_t ch = utf8_next(&p);
        if (ch == 0) break;

        std::string next = fitted;
        next.append(start, p - start);
        next += kEllipsis;
        if (rawdraw::MeasureTextWidth(next.c_str(), font) > max_width) break;
        fitted.append(start, p - start);
    }

    if (fitted.empty()) return "";
    fitted += kEllipsis;
    return fitted;
}

int CurrentLocalMinuteKey() {
    time_t now = time(nullptr);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);
    return tm_buf.tm_year * 366 * 24 * 60 + tm_buf.tm_yday * 24 * 60 +
           tm_buf.tm_hour * 60 + tm_buf.tm_min;
}

int CurrentLocalDateKey() {
    time_t now = time(nullptr);
    struct tm tm_buf = {};
    localtime_r(&now, &tm_buf);
    return (tm_buf.tm_year + 1900) * 10000 +
           (tm_buf.tm_mon + 1) * 100 + tm_buf.tm_mday;
}

int64_t MsUntilNextMinuteBoundary() {
    time_t now = time(nullptr);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);
    const int seconds_to_next = 60 - tm_buf.tm_sec;
    return static_cast<int64_t>(std::max(1, seconds_to_next)) * 1000;
}

bool IsNavigationClick(const rawdraw::ButtonEvent& event) {
    return event.type == rawdraw::ButtonEvent::kUpClick ||
           event.type == rawdraw::ButtonEvent::kDownClick ||
           event.type == rawdraw::ButtonEvent::kBootClick ||
           event.type == rawdraw::ButtonEvent::kBootDoubleClick;
}

void DrawBatteryIcon(uint8_t* fb, int width, int x, int y, int level, bool vertical,
                     rawdraw::Color ink, rawdraw::Color alert) {
    level = std::max(0, std::min(100, level));
    const rawdraw::Color battery_color = level <= 15 ? alert : ink;
    if (vertical) {
        const int body_w = 9;
        const int body_h = 14;
        rawdraw::DrawRectBorder(fb, width, {x, y + 2, body_w, body_h}, 1, battery_color);
        rawdraw::DrawRect(fb, width, {x + 3, y, 3, 2}, battery_color);
        const int seg_h = 3;
        const int gap = 1;
        const int filled = level >= 90 ? 3 : (level >= 50 ? 2 : (level > 10 ? 1 : 0));
        for (int i = 0; i < 3; ++i) {
            if (i >= 3 - filled) {
                const int sy = y + 3 + i * (seg_h + gap);
                rawdraw::DrawRect(fb, width, {x + 2, sy, body_w - 4, seg_h}, battery_color);
            }
        }
    } else {
        const int body_w = 24;
        const int body_h = 12;
        rawdraw::DrawRectBorder(fb, width, {x, y, body_w, body_h}, 1, battery_color);
        rawdraw::DrawRect(fb, width, {x + body_w, y + 3, 2, 6}, battery_color);
        const int seg_w = 6;
        const int gap = 1;
        const int filled = level >= 90 ? 3 : (level >= 50 ? 2 : (level > 10 ? 1 : 0));
        for (int i = 0; i < filled; ++i) {
            const int sx = x + 2 + i * (seg_w + gap);
            rawdraw::DrawRect(fb, width, {sx, y + 2, seg_w, body_h - 4}, battery_color);
        }
    }
}

void DrawServerStatusMarker(uint8_t* fb, int width, int x, int center_y, bool server_connected,
                            bool wifi_connected, rawdraw::Color ink) {
    if (!fb || width <= 0) return;
    const rawdraw::Color success = ink;
    const rawdraw::Color warning = ink;
    if (server_connected) {
        // Draw the service-online marker as pixels instead of a font glyph.
        // This keeps the independent "*" visible on the 1bpp status bar even
        // when font baselines or partial refreshes shift by a pixel.
        rawdraw::DrawLine(fb, width, {x - 4, center_y}, {x + 4, center_y}, success);
        rawdraw::DrawLine(fb, width, {x, center_y - 4}, {x, center_y + 4}, success);
        rawdraw::DrawLine(fb, width, {x - 3, center_y - 3}, {x + 3, center_y + 3}, success);
        rawdraw::DrawLine(fb, width, {x - 3, center_y + 3}, {x + 3, center_y - 3}, success);
        return;
    }
    if (wifi_connected) {
        rawdraw::DrawRectBorder(fb, width, {x - 3, center_y - 3, 7, 7}, 1, warning);
    }
}

void DrawMiniTimeDigit(uint8_t* fb, int width, int x, int y, char digit, rawdraw::Color color) {
    if (digit < '0' || digit > '9') return;
    // Seven-segment bits: A B C D E F G.
    static constexpr uint8_t kSegments[10] = {
        0b1111110,  // 0
        0b0110000,  // 1
        0b1101101,  // 2
        0b1111001,  // 3
        0b0110011,  // 4
        0b1011011,  // 5
        0b1011111,  // 6
        0b1110000,  // 7
        0b1111111,  // 8
        0b1111011,  // 9
    };
    const uint8_t seg = kSegments[digit - '0'];
    if (seg & 0b1000000) rawdraw::DrawHLine(fb, width, y, x + 1, x + 4, color);       // A
    if (seg & 0b0100000) rawdraw::DrawVLine(fb, width, x + 5, y + 1, y + 4, color);   // B
    if (seg & 0b0010000) rawdraw::DrawVLine(fb, width, x + 5, y + 6, y + 9, color);   // C
    if (seg & 0b0001000) rawdraw::DrawHLine(fb, width, y + 10, x + 1, x + 4, color);  // D
    if (seg & 0b0000100) rawdraw::DrawVLine(fb, width, x, y + 6, y + 9, color);       // E
    if (seg & 0b0000010) rawdraw::DrawVLine(fb, width, x, y + 1, y + 4, color);       // F
    if (seg & 0b0000001) rawdraw::DrawHLine(fb, width, y + 5, x + 1, x + 4, color);   // G
}

int MiniTimeWidth(const char* text) {
    if (!text || std::strlen(text) < 5) return 32;
    return 32;  // "HH:MM": 4 digits * 6px + colon 2px + gaps.
}

[[maybe_unused]] void DrawMiniTimeText(uint8_t* fb, int width, int x, int y, const char* text, rawdraw::Color color) {
    if (!fb || !text || std::strlen(text) < 5) return;
    int cursor_x = x;
    for (int i = 0; i < 5; ++i) {
        if (text[i] == ':') {
            rawdraw::set_pixel(fb, width, cursor_x, y + 3, color);
            rawdraw::set_pixel(fb, width, cursor_x, y + 7, color);
            cursor_x += 4;
        } else if (text[i] == '-') {
            rawdraw::DrawHLine(fb, width, y + 5, cursor_x + 1, cursor_x + 4, color);
            cursor_x += 7;
        } else {
            DrawMiniTimeDigit(fb, width, cursor_x, y, text[i], color);
            cursor_x += 7;
        }
    }
}

}  // namespace

// ============================================================
// Page titles
// ============================================================

const char* RawDrawUiManager::GetPageTitle(RawDrawPageId page) {
    switch (page) {
        case RawDrawPageId::Chat:     return "对话";
        case RawDrawPageId::Ebook:    return "电子书";
        case RawDrawPageId::Wifi:     return "WiFi状态";
        case RawDrawPageId::Settings: return "设置";
        case RawDrawPageId::Gallery:  return "相册";
        case RawDrawPageId::Weather:  return "天气";
        case RawDrawPageId::News:     return "热点";
        case RawDrawPageId::WeatherDetail: return "天气详情";
        case RawDrawPageId::PhotoDetail: return "照片详情";
        case RawDrawPageId::LifeBar:  return "人生进度";
        case RawDrawPageId::Almanac:  return "老黄历";
        case RawDrawPageId::Log:      return "日志";
        case RawDrawPageId::YearProgress: return "年度进度";
        case RawDrawPageId::Calendar:   return "日历";
        case RawDrawPageId::VoiceMemos: return "语音备忘";
        case RawDrawPageId::FontDebug:  return "对齐测试";
        case RawDrawPageId::FontMetrics: return "字体指标";
        case RawDrawPageId::APTransfer:
            return WifiManager::GetInstance().IsConfigMode() ? "网络配网" : "网页管理";
        default:               return "未知";
    }
}

// ============================================================
// Construction / Destruction
// ============================================================

RawDrawUiManager::RawDrawUiManager(bool planner_home)
    : lcd_(nullptr)
    , width_(Style::kScreenWidth)
    , height_(Style::kScreenHeight)
    , home_page_(planner_home ? RawDrawPageId::Calendar : RawDrawPageId::Gallery)
    , current_page_(home_page_)
    , refresh_cb_(nullptr)
    , full_refresh_pending_(false)
    , clock_(rawdraw::kClockX, rawdraw::kClockY, &font_zectrix_16_1)
    , voice_wakeup_state_() {
    // Create renderers
    clock_.SetColor(rawdraw::ThemeManager::Get().Style(rawdraw::ThemeToken::Accent).fg);
    chat_renderer_ = std::make_unique<rawdraw::ChatRenderer>();
    ebook_renderer_ = std::make_unique<rawdraw::EbookRenderer>();
    wifi_renderer_ = std::make_unique<rawdraw::WifiRenderer>();
    settings_renderer_ = std::make_unique<rawdraw::SettingsRenderer>();
    photo_gallery_renderer_ = std::make_unique<rawdraw::PhotoGalleryRenderer>();
    photo_detail_renderer_ = std::make_unique<rawdraw::PhotoDetailRenderer>();
    weather_renderer_ = std::make_unique<rawdraw::WeatherRenderer>();
    weather_detail_renderer_ = std::make_unique<rawdraw::WeatherDetailRenderer>();
    news_renderer_ = std::make_unique<rawdraw::NewsRenderer>();
    lifebar_renderer_ = std::make_unique<rawdraw::LifeBarRenderer>();
    almanac_renderer_ = std::make_unique<rawdraw::AlmanacRenderer>();
    log_renderer_ = std::make_unique<rawdraw::LogRenderer>();
    yearprogress_renderer_ = std::make_unique<rawdraw::YearProgressRenderer>();
    calendar_renderer_ = std::make_unique<rawdraw::CalendarRenderer>();
    memo_renderer_ = std::make_unique<rawdraw::VoiceMemoRenderer>();
    font_debug_renderer_ = std::make_unique<rawdraw::FontDebugRenderer>();
    font_metrics_renderer_ = std::make_unique<rawdraw::FontMetricsRenderer>();
    ap_transfer_renderer_ = std::make_unique<rawdraw::ApTransferRenderer>();
    ap_transfer_server_ = std::make_unique<rawdraw::ApTransferServer>();
    ap_transfer_server_->SetHotspotPasswordCallback([this](const std::string& password) {
        ap_transfer_renderer_->SetHotspotPassword(password);
    });
    ap_transfer_server_->SetStateCallback(
        [this](rawdraw::ApTransferServer::ServerState state, const std::string& message) {
            if (!ap_transfer_renderer_) return;
            bool should_refresh = false;
            switch (state) {
                case rawdraw::ApTransferServer::kApStarted:
                    ap_transfer_renderer_->SetState(rawdraw::ApTransferRenderer::kWaitingForConnection, message);
                    should_refresh = true;
                    break;
                case rawdraw::ApTransferServer::kClientConnected:
                    ap_transfer_renderer_->SetState(rawdraw::ApTransferRenderer::kClientConnected, message);
                    break;
                case rawdraw::ApTransferServer::kReceivingImage:
                    // Uploads from the phone finish much faster than a
                    // four-color EPD refresh. Keep the existing screen until
                    // the final saved/error state so transient upload text
                    // cannot become stale on glass.
                    break;
                case rawdraw::ApTransferServer::kProcessingImage:
                    // Same as Receiving: this state is useful for logs, but
                    // not worth a slow panel refresh.
                    break;
                case rawdraw::ApTransferServer::kImageSaved:
                    ap_transfer_renderer_->SetState(rawdraw::ApTransferRenderer::kComplete, message);
                    should_refresh = true;
                    break;
                case rawdraw::ApTransferServer::kError:
                    ap_transfer_renderer_->SetState(rawdraw::ApTransferRenderer::kError, message);
                    should_refresh = true;
                    break;
                case rawdraw::ApTransferServer::kStopped:
                default:
                    // Whoever stopped the server either switches page next
                    // (StopApTransferMode) or is preparing sleep. A refresh
                    // queued here still saw the AP page as current and turned
                    // the fast exit into a ~20 s full-colour waveform.
                    ap_transfer_renderer_->SetState(rawdraw::ApTransferRenderer::kWaitingForConnection, message);
                    break;
            }
            if (should_refresh && current_page_ == RawDrawPageId::APTransfer) {
                // AP/HTTP handlers run on their own task. Queue the actual EPD
                // render for the main loop, and skip transient Receiving /
                // Processing states so a fast upload does not leave the panel
                // stuck showing an obsolete status. Someone is watching this
                // page for exactly these changes: fast path, full colour once
                // it settles.
                RequestActivePageRefresh(RefreshIntent::FastBwDeferredInteraction);
            }
        });
    ap_transfer_server_->SetImageReceivedCallback([this](const char* photo_id) {
        QueueGalleryStorageSync(photo_id);
    });
    ap_transfer_server_->SetSettingsChangedCallback([this](int slideshow_interval_minutes) {
        // Runs on an HTTP task. The application owns the interval: it holds
        // the NVS value, the settings-page label and the one slideshow
        // deadline, so hand the request over instead of updating a renderer
        // and a timer that the deep-sleep schedule would then disagree with.
        if (slideshow_interval_changed_cb_) {
            slideshow_interval_changed_cb_(slideshow_interval_minutes);
        }
    });
    ap_transfer_server_->SetPhotosChangedCallback([this]() {
        QueueGalleryStorageSync();
    });
    ap_transfer_server_->SetShowPhotoCallback([this](const std::string& photo_id) {
        return ShowPhotoById(photo_id);
    });

    // Initialize status bar defaults
    status_bar_data_.page_title = GetPageTitle(home_page_);
    status_bar_data_.wifi_connected = false;
    status_bar_data_.server_connected = false;
    status_bar_data_.battery_level = -1;
    status_bar_data_.battery_charging = false;
    status_bar_data_.battery_vertical = false;

    ESP_LOGI(kTag, "RawDraw UI Manager created (no LVGL)");
}

RawDrawUiManager::~RawDrawUiManager() {
    if (clock_refresh_timer_ != nullptr) {
        esp_timer_stop(clock_refresh_timer_);
        esp_timer_delete(clock_refresh_timer_);
        clock_refresh_timer_ = nullptr;
    }
    if (transient_refresh_timer_ != nullptr) {
        esp_timer_stop(transient_refresh_timer_);
        esp_timer_delete(transient_refresh_timer_);
        transient_refresh_timer_ = nullptr;
    }
    ESP_LOGI(kTag, "RawDraw UI Manager destroyed");
}

// ============================================================
// Initialization
// ============================================================

void RawDrawUiManager::Init(CustomLcdDisplay* lcd, RefreshCallback refresh_cb,
                            bool defer_initial_refresh) {
    if (!lcd) {
        ESP_LOGE(kTag, "LCD display pointer is null");
        return;
    }

    lcd_ = lcd;
    width_ = lcd_->GetFBWidth();
    height_ = lcd_->GetFBHeight();
    refresh_cb_ = refresh_cb;
    lcd_->SetOnRefreshIdle([this]() {
        input_refresh_locked_.store(false, std::memory_order_release);
        ESP_LOGI(kTag, "Display refresh idle; input unlocked");
    });

    {
        Settings settings("display", false);
        const std::string key = settings.GetString(kRawDrawThemeNvsKey, "industrial");
        rawdraw::ThemeManager::Get().SetThemeByKey(key.c_str());
        clock_.SetColor(rawdraw::ThemeManager::Get().Style(rawdraw::ThemeToken::Accent).fg);
    }

    // Initialize the current page renderer
    InitRenderer(current_page_);

    // Initialize voice wakeup overlay
    rawdraw::VoiceWakeupInit(&voice_wakeup_state_, &SourceHanSansSC_Regular_slim);
    last_clock_minute_key_ = CurrentLocalMinuteKey();

    if (kEnableMinuteClockRefresh && clock_refresh_timer_ == nullptr) {
        esp_timer_create_args_t timer_args = {};
        timer_args.callback = &RawDrawUiManager::OnClockRefreshTimer;
        timer_args.arg = this;
        timer_args.dispatch_method = ESP_TIMER_TASK;
        timer_args.name = "rawdraw_clock";
        esp_err_t ret = esp_timer_create(&timer_args, &clock_refresh_timer_);
        if (ret != ESP_OK) {
            ESP_LOGW(kTag, "Failed to create clock refresh timer: %s", esp_err_to_name(ret));
        }
    }
    ArmClockRefreshTimer();

    if (transient_refresh_timer_ == nullptr) {
        esp_timer_create_args_t timer_args = {};
        timer_args.callback = &RawDrawUiManager::OnTransientRefreshTimer;
        timer_args.arg = this;
        timer_args.dispatch_method = ESP_TIMER_TASK;
        timer_args.name = "rawdraw_transient";
        esp_err_t ret = esp_timer_create(&timer_args, &transient_refresh_timer_);
        if (ret != ESP_OK) {
            ESP_LOGW(kTag, "Failed to create transient refresh timer: %s", esp_err_to_name(ret));
        }
    }

    // A deferred boot draws nothing here. Every such boot either renders its
    // own first frame (the slideshow photo, a restored gallery, the replayed
    // wake key, the low-battery notice) or pushes nothing at all (a sync-only
    // wake, a quiet recovery). Rendering the default memory-card page anyway
    // loaded and scaled the selected photo -- about 0.7 s of every scheduled
    // wake -- only for the slideshow frame to be drawn over it. TriggerRefresh()
    // and RefreshRect() render the active page first should anything ever
    // request a refresh before a frame exists.
    auto* fb = lcd_->GetFramebuffer();
    if (fb && defer_initial_refresh) {
        ESP_LOGI(kTag, "Boot render deferred until a frame is requested");
    } else if (fb) {
        // Lock for thread safety
        auto* mutex = lcd_->GetMutex();
        if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);

        rawdraw::Clear(fb, width_, height_);
        RenderAll(fb, width_, height_);

        if (mutex) xSemaphoreGive(mutex);

        // A cold boot or a restart: someone just switched the frame on and
        // waits for a sign of life, and the Wi-Fi state changes a few seconds
        // later. Take the unknown glass over with the fast pair (~6 s rather
        // than 23 s), let the Wi-Fi update follow as one fast waveform, and
        // leave full colour to the idle recovery.
        // A desktop planner stays on glass. Paint its native four colours
        // once at boot instead of a takeover pair plus an idle recovery.
        TriggerRefresh(current_page_ == RawDrawPageId::Calendar ? RefreshIntent::FullColor
                                                               : RefreshIntent::FastBwDeferredInteraction);
    }

    ESP_LOGI(kTag, "RawDraw UI Manager initialized: %dx%d, page=%s",
             width_, height_, GetPageTitle(current_page_));
}

void RawDrawUiManager::PresentBootBaseline() {
    if (!lcd_) return;
    if (!RenderActivePageToFramebuffer()) return;
    RecordCurrentFrameAsDisplayed();
    ESP_LOGI(kTag, "[FULL_COLOR] request source=boot_baseline page=%s",
             GetPageTitle(current_page_));
    lcd_->RequestUrgentFullRefresh();
}

void RawDrawUiManager::MarkAllRenderersFullRefresh() {
    for (int i = 0; i < static_cast<int>(RawDrawPageId::Count); ++i) {
        auto* renderer = GetRendererForPage(static_cast<RawDrawPageId>(i));
        if (renderer) renderer->MarkFullRefresh();
    }
}

void RawDrawUiManager::SetRawDrawTheme(rawdraw::ThemeId theme_id) {
    rawdraw::ThemeManager::Get().SetTheme(theme_id);
    clock_.SetColor(rawdraw::ThemeManager::Get().Style(rawdraw::ThemeToken::Accent).fg);
    {
        Settings settings("display", true);
        settings.SetString(kRawDrawThemeNvsKey, rawdraw::ThemeManager::Key(theme_id));
    }
    MarkAllRenderersFullRefresh();
    full_refresh_pending_ = true;
    RefreshActivePage(RefreshIntent::FastBwDeferredInteraction);
}

rawdraw::ThemeId RawDrawUiManager::GetRawDrawTheme() const {
    return rawdraw::ThemeManager::Get().CurrentId();
}

// ============================================================
// Page switching
// ============================================================

void RawDrawUiManager::SetPlannerHome(bool enabled) {
    home_page_ = enabled ? RawDrawPageId::Calendar : RawDrawPageId::Gallery;
}

void RawDrawUiManager::SwitchPage(RawDrawPageId page) {
    if (page == current_page_) {
        return;  // No change
    }

    ESP_LOGI(kTag, "Switching page: %s -> %s",
             GetPageTitle(current_page_), GetPageTitle(page));

    // The overlay belongs to the page it was opened over.
    quick_switch_open_ = false;

    if (page == RawDrawPageId::VoiceMemos) {
        voice_return_page_ = current_page_ == RawDrawPageId::Calendar || current_page_ == RawDrawPageId::Gallery
            ? current_page_ : home_page_;
    }

    // Initialize the new page renderer
    InitRenderer(page);

    // Switch current page
    SetCurrentPageId(page);
    if (page == RawDrawPageId::Gallery) {
        // A photo becoming visible is a new dwell interval. Without resetting
        // here, returning to a fullscreen gallery inherits whatever fraction
        // of the old dwell happened to remain while another page was open.
        NotifySlideshowDwellReset();
    }
    if (page_switch_cb_) {
        page_switch_cb_(page);
    }

    // Update status bar title
    {
        std::lock_guard<std::mutex> lock(ui_state_mutex_);
        status_bar_data_.page_title = GetPageTitle(page);
    }
    // Full clear + re-render of the entire framebuffer
    auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
    if (fb) {
        auto* mutex = lcd_->GetMutex();
        if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);

        // Clear entire framebuffer to white
        rawdraw::Clear(fb, width_, height_);

        // Render everything
        RenderAll(fb, width_, height_);

        if (mutex) xSemaphoreGive(mutex);

        if (!TryDisplayCurrentPhotoRaw4Color()) {
            auto intent = RefreshIntent::FastBwDeferredInteraction;
            if (page == RawDrawPageId::Calendar) intent = RefreshIntent::FastBwQuality;
            if (page == RawDrawPageId::Settings) intent = RefreshIntent::FastBwMenuEntry;
            TriggerRefresh(intent);
        }
    }

    // Mark for full EPD refresh to clear ghosting
    full_refresh_pending_ = true;
}

void RawDrawUiManager::InitRenderer(RawDrawPageId page) {
    auto* renderer = GetRendererForPage(page);
    if (renderer) {
        renderer->Init(width_, height_);
        renderer->MarkFullRefresh();
    }
}

void RawDrawUiManager::SetCurrentPageWithoutRender(RawDrawPageId page) {
    if (page == current_page_) {
        return;
    }
    quick_switch_open_ = false;
    // Initialize the new page renderer
    InitRenderer(page);
    // Switch current page
    SetCurrentPageId(page);
    // Update status bar title
    {
        std::lock_guard<std::mutex> lock(ui_state_mutex_);
        status_bar_data_.page_title = GetPageTitle(page);
    }
}

rawdraw::PageRenderer* RawDrawUiManager::GetRendererForPage(RawDrawPageId page) const {
    switch (page) {
        case RawDrawPageId::Chat:     return chat_renderer_.get();
        case RawDrawPageId::Ebook:    return ebook_renderer_.get();
        case RawDrawPageId::Wifi:     return wifi_renderer_.get();
        case RawDrawPageId::Settings: return settings_renderer_.get();
        case RawDrawPageId::Gallery:  return photo_gallery_renderer_.get();
        case RawDrawPageId::Weather:  return weather_renderer_.get();
        case RawDrawPageId::News:     return news_renderer_.get();
        case RawDrawPageId::WeatherDetail: return weather_detail_renderer_.get();
        case RawDrawPageId::PhotoDetail: return photo_detail_renderer_.get();
        case RawDrawPageId::LifeBar:  return lifebar_renderer_.get();
        case RawDrawPageId::Almanac:  return almanac_renderer_.get();
        case RawDrawPageId::Log:      return log_renderer_.get();
        case RawDrawPageId::YearProgress: return yearprogress_renderer_.get();
        case RawDrawPageId::Calendar:   return calendar_renderer_.get();
        case RawDrawPageId::VoiceMemos: return memo_renderer_.get();
        case RawDrawPageId::FontDebug:  return font_debug_renderer_.get();
        case RawDrawPageId::FontMetrics: return font_metrics_renderer_.get();
        case RawDrawPageId::APTransfer: return ap_transfer_renderer_.get();
        default:               return nullptr;
    }
}

rawdraw::PageRenderer* RawDrawUiManager::GetActiveRenderer() const {
    return GetRendererForPage(current_page_);
}

bool RawDrawUiManager::IsInteractivePage(RawDrawPageId page) {
    return page == RawDrawPageId::Settings || page == RawDrawPageId::APTransfer ||
           page == RawDrawPageId::Wifi;
}

void RawDrawUiManager::SetCurrentPageId(RawDrawPageId page) {
    if (current_page_ == RawDrawPageId::APTransfer && page != current_page_) management::Close();
    current_page_ = page;
    // Menus and service pages are what the black/yellow fast refresh redraws,
    // so they are drawn on yellow paper; photos keep the runtime theme. Every
    // assignment of current_page_ goes through here so a page can never be
    // drawn on the other page's palette.
    rawdraw::ThemeManager::Get().SetSurface(IsInteractivePage(page)
                                                ? rawdraw::ThemeSurface::Interactive
                                                : rawdraw::ThemeSurface::Display);
}

bool RawDrawUiManager::HasGlobalChrome() const {
    const bool gallery_fullscreen =
        current_page_ == RawDrawPageId::Gallery &&
        photo_gallery_renderer_ && photo_gallery_renderer_->IsFullscreenMode();
    const bool ebook_portrait_reader =
        current_page_ == RawDrawPageId::Ebook &&
        ebook_renderer_ && ebook_renderer_->IsPortraitReader();
    // Every page reachable from the desktop menu draws its own header, with
    // the battery and alerts in the same place on each. The status bar is
    // left to pages nothing opens any more.
    (void)gallery_fullscreen;
    return current_page_ != RawDrawPageId::Calendar && current_page_ != RawDrawPageId::VoiceMemos &&
           current_page_ != RawDrawPageId::Settings && current_page_ != RawDrawPageId::Gallery &&
           current_page_ != RawDrawPageId::APTransfer && !ebook_portrait_reader;
}

PersistentDisplayContract RawDrawUiManager::GetCurrentPersistentDisplayContract() const {
    PersistentDisplayContract contract;
    if (quick_switch_open_) return contract;
    if (HasGlobalChrome()) {
        contract.visible_dependencies =
            rawdraw::PersistentDisplayDependency::Wifi |
            rawdraw::PersistentDisplayDependency::Server |
            rawdraw::PersistentDisplayDependency::Battery |
            rawdraw::PersistentDisplayDependency::Time;
        std::lock_guard<std::mutex> lock(ui_state_mutex_);
        if (status_bar_data_.date_format != "hidden") {
            contract.visible_dependencies |= rawdraw::PersistentDependencyMask(
                rawdraw::PersistentDisplayDependency::Date);
        }
    }
    if (auto* renderer = GetActiveRenderer()) {
        contract.visible_dependencies |= renderer->GetPersistentDisplayDependencies();
    }

    const bool gallery_restorable =
        current_page_ == RawDrawPageId::Gallery && photo_gallery_renderer_ &&
        !photo_gallery_renderer_->IsDeleteDialogOpen() && !quick_switch_open_ &&
        !rawdraw::VoiceWakeupIsVisible(&voice_wakeup_state_);
    const bool planner_restorable = current_page_ == RawDrawPageId::Calendar &&
        !quick_switch_open_ && !rawdraw::VoiceWakeupIsVisible(&voice_wakeup_state_);
    if (gallery_restorable || planner_restorable) {
        contract.restorable = true;
        contract.restore_kind = planner_restorable ? PersistentRestoreKind::Planner : PersistentRestoreKind::Gallery;
        contract.wake_dependencies = contract.visible_dependencies &
            (rawdraw::PersistentDependencyMask(
                 rawdraw::PersistentDisplayDependency::Date) |
             rawdraw::PersistentDependencyMask(
                 rawdraw::PersistentDisplayDependency::PageDate));
    }
    return contract;
}

PersistentDisplaySnapshot RawDrawUiManager::CapturePersistentSnapshot() const {
    PersistentDisplaySnapshot snapshot;
    snapshot.date_key = CurrentLocalDateKey();
    snapshot.minute_key = CurrentLocalMinuteKey();
    std::lock_guard<std::mutex> lock(ui_state_mutex_);
    snapshot.battery_level = BatteryStep(status_bar_data_.battery_level);
    snapshot.wifi_connected = status_bar_data_.wifi_connected;
    snapshot.server_connected = status_bar_data_.server_connected;
    snapshot.battery_charging = status_bar_data_.battery_charging;
    snapshot.alerts = (status_bar_data_.battery_alert ? kAlertBatteryLow : 0) |
                      (status_bar_data_.network_alert ? kAlertNetwork : 0);
    return snapshot;
}

void RawDrawUiManager::RecordCurrentFrameAsDisplayed() {
    displayed_metadata_.contract = GetCurrentPersistentDisplayContract();
    displayed_metadata_.snapshot = CapturePersistentSnapshot();
    // A render may straddle midnight. Timestamp its pixels with the date
    // sampled before drawing, so rollover gets a chance to reconcile them.
    displayed_metadata_.snapshot.date_key = framebuffer_date_key_;
    if(current_page_==RawDrawPageId::Calendar)
        displayed_metadata_.snapshot.board_deadline=calendar_renderer_->BoardDeadline();
    current_state_matches_display_ = true;
}

PersistentDisplayMetadata RawDrawUiManager::GetDisplayedPersistentMetadata() const {
    return displayed_metadata_;
}

rawdraw::PersistentDisplayDependencies
RawDrawUiManager::GetVisiblePersistentChanges() const {
    return GetPersistentChanges() &
           displayed_metadata_.contract.visible_dependencies;
}

void RawDrawUiManager::AdoptRetainedPersistentMetadata(
    const PersistentDisplayMetadata& metadata) {
    displayed_metadata_ = metadata;
    current_state_matches_display_ = false;
}

rawdraw::PersistentDisplayDependencies RawDrawUiManager::GetPersistentChanges() const {
    const PersistentDisplaySnapshot current = CapturePersistentSnapshot();
    const auto& displayed = displayed_metadata_.snapshot;
    rawdraw::PersistentDisplayDependencies changed = 0;
    if (current.wifi_connected != displayed.wifi_connected) {
        changed |= rawdraw::PersistentDependencyMask(
            rawdraw::PersistentDisplayDependency::Wifi);
    }
    if (current.server_connected != displayed.server_connected) {
        changed |= rawdraw::PersistentDependencyMask(
            rawdraw::PersistentDisplayDependency::Server);
    }
    if (current.battery_level != displayed.battery_level ||
        current.battery_charging != displayed.battery_charging) {
        changed |= rawdraw::PersistentDependencyMask(
            rawdraw::PersistentDisplayDependency::Battery);
    }
    if (current.alerts != displayed.alerts) {
        changed |= rawdraw::PersistentDependencyMask(
            rawdraw::PersistentDisplayDependency::Alerts);
    }
    if (current.date_key != displayed.date_key) {
        changed |= rawdraw::PersistentDependencyMask(
            rawdraw::PersistentDisplayDependency::Date);
        changed |= rawdraw::PersistentDependencyMask(
            rawdraw::PersistentDisplayDependency::PageDate);
    }
    // HH:MM is opportunistic: it is redrawn with another legitimate change,
    // but it never initiates a panel update or timer wake by itself.
    return changed;
}

const char* RawDrawUiManager::DescribePersistentDependencies(
    rawdraw::PersistentDisplayDependencies dependencies,
    char* buffer, size_t buffer_size) {
    if (!buffer || buffer_size == 0) return "";
    buffer[0] = '\0';
    struct Entry {
        rawdraw::PersistentDisplayDependency dependency;
        const char* name;
    };
    static constexpr Entry kEntries[] = {
        {rawdraw::PersistentDisplayDependency::Wifi, "wifi"},
        {rawdraw::PersistentDisplayDependency::Server, "server"},
        {rawdraw::PersistentDisplayDependency::Battery, "battery"},
        {rawdraw::PersistentDisplayDependency::Date, "date"},
        {rawdraw::PersistentDisplayDependency::Time, "time"},
        {rawdraw::PersistentDisplayDependency::PageDate, "page_date"},
        {rawdraw::PersistentDisplayDependency::Alerts, "alerts"},
    };
    size_t used = 0;
    for (const auto& entry : kEntries) {
        if ((dependencies & rawdraw::PersistentDependencyMask(entry.dependency)) == 0) {
            continue;
        }
        const int written = snprintf(buffer + used, buffer_size - used, "%s%s",
                                     used == 0 ? "" : "|", entry.name);
        if (written < 0 || static_cast<size_t>(written) >= buffer_size - used) {
            buffer[buffer_size - 1] = '\0';
            return buffer;
        }
        used += static_cast<size_t>(written);
    }
    if (used == 0) snprintf(buffer, buffer_size, "none");
    return buffer;
}

bool RawDrawUiManager::RenderActivePageToFramebuffer() {
    auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
    if (!fb) return false;
    // Bounded because this also runs on the sleep path. The render task only
    // holds this mutex for short bursts, so a timeout means it is wedged --
    // and blocking there would trade a clean deep sleep for a stalled main
    // task and a runtime-guard restart.
    menu_frame_active_.store((quick_switch_open_ || current_page_ == RawDrawPageId::Settings) &&
                             reminder_lines_.empty(), std::memory_order_release);
    if (!lcd_->LockFramebuffer(kFramebufferLockTimeoutMs)) {
        if (quick_switch_open_ || current_page_ == RawDrawPageId::Settings) {
            RequestActivePageRefresh(RefreshIntent::FastBwDeferredInteraction);
        }
        ESP_LOGW(kTag, "Framebuffer busy for %ums; active page not re-rendered",
                 static_cast<unsigned>(kFramebufferLockTimeoutMs));
        return false;
    }
    rawdraw::Clear(fb, width_, height_);
    RenderAll(fb, width_, height_);
    lcd_->UnlockFramebuffer();
    return true;
}

PersistentFramePreparation RawDrawUiManager::PreparePersistentFrame() {
    PersistentFramePreparation result;
    result.changed_dependencies = GetPersistentChanges();
    result.visible_changes = result.changed_dependencies &
                             displayed_metadata_.contract.visible_dependencies;
    if (result.visible_changes == 0) return result;
    if (!current_state_matches_display_) {
        ESP_LOGW(kTag,
                 "Persistent frame is not reconstructible in this wake; glass left untouched");
        return result;
    }

    if (auto* renderer = GetActiveRenderer()) {
        renderer->RefreshPersistentDisplayData(result.visible_changes);
    }
    if (!RenderActivePageToFramebuffer()) {
        ESP_LOGW(kTag,
                 "Persistent frame could not be rendered; glass left untouched");
        return result;
    }
    result.framebuffer_changed = lcd_ && lcd_->FramebufferDiffersFromLastRefresh();
    if (result.framebuffer_changed) {
        TriggerRefresh(RefreshIntent::FullColor);
        result.refresh_requested = true;
    } else {
        RecordCurrentFrameAsDisplayed();
    }
    return result;
}

bool RawDrawUiManager::PrepareRetainedDisplayInvalidation(
    int retained_index, bool retained_fullscreen) {
    const bool prepared = displayed_metadata_.contract.restore_kind == PersistentRestoreKind::Planner
        ? RestoreHomeState(retained_index, retained_fullscreen, true)
        : PrepareRetainedGalleryFrame(retained_index, retained_fullscreen);
    if (prepared) {
        ESP_LOGI(kTag,
                 "Retained persistent frame rebuilt for scheduled invalidation");
    }
    return prepared;
}

bool RawDrawUiManager::PrepareRetainedGalleryFrame(
    int retained_index, bool retained_fullscreen) {
    if (!displayed_metadata_.contract.restorable ||
        displayed_metadata_.contract.restore_kind != PersistentRestoreKind::Gallery) {
        ESP_LOGW(kTag, "Retained gallery display cannot be reconstructed");
        displayed_metadata_.contract.restorable = false;
        displayed_metadata_.contract.wake_dependencies = 0;
        return false;
    }
    return RestoreRetainedGalleryState(retained_index, retained_fullscreen, true);
}

bool RawDrawUiManager::RestoreHomeState(int photo_index, bool fullscreen, bool refresh) {
    if (home_page_ == RawDrawPageId::Gallery) {
        return RestoreRetainedGalleryState(photo_index, fullscreen, refresh);
    }
    SetCurrentPageWithoutRender(home_page_);
    calendar_renderer_->ReturnToToday();
    if (!RenderActivePageToFramebuffer()) return false;
    current_state_matches_display_ = true;
    if (refresh) TriggerRefresh(RefreshIntent::FullColor);
    return true;
}

// The caller decides whether the retained selection describes what should be
// shown; this only rebuilds it.
bool RawDrawUiManager::RestoreRetainedGalleryState(int retained_index,
                                                   bool retained_fullscreen,
                                                   bool refresh) {
    if (!photo_gallery_renderer_) {
        return false;
    }
    SetCurrentPageId(RawDrawPageId::Gallery);
    photo_gallery_renderer_->SetSelectedIndex(retained_index);
    if (retained_fullscreen && !photo_gallery_renderer_->EnterFullscreenMode()) {
        ESP_LOGW(kTag, "Could not restore retained fullscreen photo");
        displayed_metadata_.contract.restorable = false;
        displayed_metadata_.contract.wake_dependencies = 0;
        return false;
    }
    current_state_matches_display_ = true;
    {
        std::lock_guard<std::mutex> lock(ui_state_mutex_);
        status_bar_data_.page_title = GetPageTitle(current_page_);
    }
    if (refresh) {
        RefreshActivePage(RefreshIntent::FullColor);
    } else {
        // The glass already shows this frame (a charger wake, or a scheduled
        // wake that turned interactive). Rebuild the framebuffer so the next
        // input acts on what is visible, without spending a 20 s waveform on
        // identical pixels.
        RenderActivePageToFramebuffer();
    }
    return true;
}

bool RawDrawUiManager::IsDisplayRefreshPending() const {
    return lcd_ != nullptr && lcd_->IsRefreshPending();
}

void RawDrawUiManager::RefreshActivePage(RefreshIntent intent) {
    if (!RenderActivePageToFramebuffer()) {
        // The old framebuffer would be pushed and recorded as displayed. On a
        // timer wake that is Init()'s default page, not the requested frame.
        if (intent == RefreshIntent::FastBwMenuEntry) RequestActivePageRefresh(intent);
        ESP_LOGW(kTag, "Refresh skipped: active page could not be rendered");
        return;
    }

    if (!TryDisplayCurrentPhotoRaw4Color()) {
        TriggerRefresh(intent);
    }
}

void RawDrawUiManager::RefreshActivePageRect(const rawdraw::Rect& rect,
                                             RefreshIntent intent) {
    auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
    if (!fb) return;

    auto* mutex = lcd_->GetMutex();
    if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);
    rawdraw::Clear(fb, width_, height_);
    RenderAll(fb, width_, height_);
    if (mutex) xSemaphoreGive(mutex);

    RefreshRect(rect, intent);
}

bool RawDrawUiManager::TryDisplayCurrentPhotoRaw4Color() {
    // The direct raw 2bpp photo path can leave this four-color panel busy for
    // minutes on real hardware, which blocks the normal RawDraw refresh queue
    // and makes page switching appear frozen. Photo renderers already preserve
    // BLACK/WHITE/RED/YELLOW pixels in the shared framebuffer, so keep photos
    // on the standard UI refresh path until the panel mode switch is proven
    // safe.
    static constexpr bool kEnableDirectRawPhotoRefresh = false;
    if (!kEnableDirectRawPhotoRefresh) {
        return false;
    }

    if (!lcd_) return false;

    const uint8_t* data = nullptr;
    uint32_t size = 0;
    int photo_width = 0;
    int photo_height = 0;

    if (current_page_ == RawDrawPageId::Gallery && photo_gallery_renderer_ &&
        photo_gallery_renderer_->IsFullscreenMode() &&
        !photo_gallery_renderer_->IsDeleteDialogOpen() &&
        photo_gallery_renderer_->IsCurrentPhotoBwry2bpp()) {
        data = photo_gallery_renderer_->GetCurrentPhotoData();
        size = photo_gallery_renderer_->GetCurrentPhotoSize();
        photo_width = photo_gallery_renderer_->GetCurrentPhotoWidth();
        photo_height = photo_gallery_renderer_->GetCurrentPhotoHeight();
    } else if (current_page_ == RawDrawPageId::PhotoDetail && photo_detail_renderer_ &&
               !photo_detail_renderer_->IsMetadataOpen() &&
               photo_detail_renderer_->IsCurrentPhotoBwry2bpp()) {
        data = photo_detail_renderer_->GetCurrentPhotoData();
        size = photo_detail_renderer_->GetCurrentPhotoSize();
        photo_width = photo_detail_renderer_->GetCurrentPhotoWidth();
        photo_height = photo_detail_renderer_->GetCurrentPhotoHeight();
    }

    if (!data || size == 0 || photo_width <= 0 || photo_height <= 0) {
        return false;
    }

    const bool shown = lcd_->DisplayRaw4ColorImage(data, size, photo_width, photo_height);
    ESP_LOGI(kTag, "raw 4-color photo display: shown=%d size=%lu %dx%d page=%s",
             shown ? 1 : 0,
             static_cast<unsigned long>(size),
             photo_width,
             photo_height,
             GetPageTitle(current_page_));
    return shown;
}

void RawDrawUiManager::StartApTransferMode(bool force_hotspot) {
    if (!management::Active() || !ap_transfer_server_ || !ap_transfer_renderer_) return;
    auto& wifi = WifiManager::GetInstance();
    const std::string station_ip = wifi.IsConnected() ? wifi.GetIpAddress() : "";
    const bool use_lan = !force_hotspot && !station_ip.empty() && station_ip != "0.0.0.0";
    if (!use_lan && IsLanHttpServerRunning()) {
        ap_transfer_server_->Stop();
        }

    // Already on the page (it was waiting for Wi-Fi): the new content is a
    // page update, drawn like any other on this page -- fast, colour later.
    const bool repaint = current_page_ == RawDrawPageId::APTransfer;
    if (use_lan) {
        ap_transfer_renderer_->SetInstructionContent("网页管理", wifi.GetSsid(), "",
            "http://" + station_ip + "/", "相册传图  /  日程待办", true);
        SwitchPage(RawDrawPageId::APTransfer);
        if (repaint) RequestActivePageRefresh(RefreshIntent::FastBwDeferredInteraction);
        if (!ap_transfer_server_->StartLan(station_ip)) {
            ap_transfer_renderer_->SetState(rawdraw::ApTransferRenderer::kError, "局域网服务启动失败");
            RequestActivePageRefresh(RefreshIntent::FastBwDeferredInteraction);
            return;
        }
    } else {
        if (!IsApTransferModeRunning()) ap_transfer_renderer_->UseDefaultTransferInstructions();
        SwitchPage(RawDrawPageId::APTransfer);
        if (repaint) RequestActivePageRefresh(RefreshIntent::FastBwDeferredInteraction);
        ap_transfer_server_->Start();
    }
}

void RawDrawUiManager::ShowWebManagementConnecting() {
    if (!ap_transfer_renderer_) return;
    ap_transfer_renderer_->SetInstructionContent("网页管理", WifiManager::GetInstance().GetSsid(), "", "", "", true);
    ap_transfer_renderer_->SetState(rawdraw::ApTransferRenderer::kConnecting);
    if (current_page_ == RawDrawPageId::APTransfer) {
        RefreshActivePage(RefreshIntent::FastBwDeferredInteraction);
    } else {
        SwitchPage(RawDrawPageId::APTransfer);
    }
}

void RawDrawUiManager::StopApTransferMode(bool return_home) {
    management::Close();
    if (ap_transfer_server_) {
        ap_transfer_server_->Stop();
    }
    if (return_home) SwitchPage(home_page_);
}

bool RawDrawUiManager::StopWebServiceSession(uint32_t session) {
    if (!ap_transfer_server_ || ap_transfer_server_->SessionId() != session) return false;
    if (IsHttpServerRunning()) {
        ap_transfer_server_->Stop();
    } else if (!persistent_sleep_preparing_) {
        return false;
    }
    return true;
}

void RawDrawUiManager::ShowWifiConfigPage(const std::string& ssid,
                                          const std::string& password,
                                          const std::string& url) {
    management::Close();
    if (ap_transfer_renderer_) {
        ap_transfer_renderer_->SetInstructionContent("网络配网",
                                                     ssid.empty() ? "ZecTrix" : ssid,
                                                     password,
                                                     url.empty() ? "http://192.168.4.1" : url,
                                                     "连接热点后打开页面配置 WiFi");
        ap_transfer_renderer_->SetState(rawdraw::ApTransferRenderer::kWaitingForConnection,
                                        "192.168.4.1");
    }
    SwitchPage(RawDrawPageId::APTransfer);
}

void RawDrawUiManager::StopLanHttpServer() {
    if (ap_transfer_server_ && ap_transfer_server_->IsLanMode()) {
        ap_transfer_server_->Stop();
        if (current_page_ == RawDrawPageId::APTransfer) SwitchPage(home_page_);
    }
}

void RawDrawUiManager::BeginPersistentSleepPreparation() {
    persistent_sleep_preparing_ = true;
    active_page_refresh_pending_.store(false, std::memory_order_release);
    active_page_full_refresh_pending_.store(false, std::memory_order_release);
    transient_refresh_pending_.store(false, std::memory_order_release);
}

void RawDrawUiManager::StopHttpServicesForSleep() {
    if (ap_transfer_server_ && ap_transfer_server_->IsRunning()) {
        // Do not use StopApTransferMode(): its interactive behavior switches
        // to Gallery and would replace the intentionally persistent page.
        ap_transfer_server_->Stop();
    }
}

// ============================================================
// Input handling
// ============================================================

bool RawDrawUiManager::CanStartVoiceCapture() const {
    return !quick_switch_open_ && (current_page_ == RawDrawPageId::Calendar ||
           current_page_ == RawDrawPageId::VoiceMemos ||
           (current_page_ == RawDrawPageId::Gallery && !photo_gallery_renderer_->IsDeleteDialogOpen()));
}

bool RawDrawUiManager::WaitingInputPulse(int64_t now) {
    constexpr int64_t threshold = 1500000;
    auto input = wait_input_us_.load();
    if (!input || now - input < threshold || !wait_input_us_.compare_exchange_strong(input, 0)) return false;
    return lcd_ && lcd_->FrameWaitingToStart(input);
}

bool RawDrawUiManager::HandleInput(const rawdraw::ButtonEvent& event) {
    const auto input = esp_timer_get_time();
    const bool handled = DispatchInput(event);
    const bool menu = current_page_ == RawDrawPageId::Settings || quick_switch_open_ ||
                      current_page_ == RawDrawPageId::APTransfer;
    // Only signal a still-queued menu change, once after the last press in a burst.
    wait_input_us_ = handled && menu && lcd_ && lcd_->FrameWaitingToStart(input) ? input : 0;
    return handled;
}
bool RawDrawUiManager::DispatchInput(const rawdraw::ButtonEvent& event) {
    if (event.type == rawdraw::ButtonEvent::kBootDoubleClick &&
        (current_page_ != RawDrawPageId::Calendar || quick_switch_open_ || !reminder_lines_.empty())) return false;
    if (!reminder_lines_.empty()) {
        if (event.type == rawdraw::ButtonEvent::kDownClick || event.type == rawdraw::ButtonEvent::kUpClick) {
            if (reminder_lines_.size() > 1) {
                {
                    std::lock_guard lock(ui_state_mutex_);
                    const size_t count = reminder_lines_.size();
                    reminder_index_ = (reminder_index_ + (event.type == rawdraw::ButtonEvent::kDownClick ? 1 : count - 1)) % count;
                }
                RefreshActivePage(RefreshIntent::FastBwDeferredInteraction);
            }
            return true;
        }
        reminder::DismissNotice(true);
        // BOOT and 长按上 only put the notice away; other keys also act on
        // the page beneath it.
        if (event.type == rawdraw::ButtonEvent::kBootClick ||
            event.type == rawdraw::ButtonEvent::kUpLongPress) return true;
    }
    const bool navigation_click = IsNavigationClick(event);
    const bool queue_input_during_refresh = lcd_ && lcd_->AllowsInputDuringRefresh();
    if (navigation_click && !queue_input_during_refresh &&
        input_refresh_locked_.load(std::memory_order_acquire)) {
        ESP_LOGI(kTag, "Navigation click ignored until current refresh completes: type=%d", event.type);
        return true;
    }

    if (HandleDesktopMenuInput(event)) return true;

    // 长按上 leaves a service page like any other page; BOOT long press is the
    // older gesture and still works.
    if ((event.type == rawdraw::ButtonEvent::kBootLongPress ||
         event.type == rawdraw::ButtonEvent::kUpLongPress) &&
        current_page_ == RawDrawPageId::APTransfer) {
        StopApTransferMode();
        return true;
    }

    auto* renderer = GetActiveRenderer();
    if (!renderer) {
        return false;
    }

    const bool gallery_fullscreen_before =
        current_page_ == RawDrawPageId::Gallery && photo_gallery_renderer_ &&
        photo_gallery_renderer_->IsFullscreenMode();
    const bool gallery_dialog_before =
        gallery_fullscreen_before && photo_gallery_renderer_->IsDeleteDialogOpen();

    // Route event to active page renderer
    const auto previous_page = current_page_;
    bool handled = renderer->HandleInput(event);
    if (current_page_ == RawDrawPageId::VoiceMemos) {
        int date = 0;
        switch (memo_renderer_->TakeExit(&date)) {
            case rawdraw::VoiceMemoRenderer::Exit::Back:
                SwitchPage(voice_return_page_);
                return true;
            case rawdraw::VoiceMemoRenderer::Exit::Planner:
                SwitchToPlannerAt(date, {}, false);
                return true;
            case rawdraw::VoiceMemoRenderer::Exit::None:
                break;
        }
    }
    // The gallery has no level to back out of: 长按上 returns to the planner
    // when that is the standby desktop, as from any other page's top level.
    if (!handled && event.type == rawdraw::ButtonEvent::kUpLongPress &&
        (current_page_ == RawDrawPageId::Settings ||
         (current_page_ == RawDrawPageId::Gallery && home_page_ != RawDrawPageId::Gallery))) {
        SwitchPage(home_page_);
        return true;
    }
    // A Settings action may have already rendered a new page or the menu.
    if (current_page_ != previous_page || quick_switch_open_) return true;

    if (handled) {
        if (current_page_ == RawDrawPageId::Gallery && navigation_click) {
            // Manual UP/DN selection and BOOT fullscreen transitions start a
            // fresh dwell interval.
            NotifySlideshowDwellReset();
        }
        if (navigation_click && !queue_input_during_refresh) {
            input_refresh_locked_.store(true, std::memory_order_release);
        }
        // Re-render the framebuffer with updated state
        auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
        if (fb) {
            auto* mutex = lcd_->GetMutex();
            if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);

            // Clear and re-render everything
            rawdraw::Clear(fb, width_, height_);
            RenderAll(fb, width_, height_);

            if (mutex) xSemaphoreGive(mutex);

            if (!TryDisplayCurrentPhotoRaw4Color()) {
                const bool gallery_fullscreen_after =
                    current_page_ == RawDrawPageId::Gallery &&
                    photo_gallery_renderer_->IsFullscreenMode();
                const bool gallery_dialog_after =
                    gallery_fullscreen_after &&
                    photo_gallery_renderer_->IsDeleteDialogOpen();
                const bool photo_quality_operation =
                    (gallery_fullscreen_before || gallery_fullscreen_after) &&
                    !gallery_dialog_before && !gallery_dialog_after;
                const bool planner_selection = current_page_ == RawDrawPageId::Calendar &&
                                               !calendar_renderer_->BrowsingDates();
                TriggerRefresh((photo_quality_operation || planner_selection)
                    ? RefreshIntent::FastBwQuality
                    : RefreshIntent::FastBwDeferredInteraction);
            }
        }
    }

    return handled;
}

// ============================================================
// Rendering
// ============================================================

void RawDrawUiManager::RenderAll(uint8_t* fb, int width, int height) {
    menu_frame_active_.store((quick_switch_open_ || current_page_ == RawDrawPageId::Settings) &&
                                   reminder_lines_.empty(), std::memory_order_release);
    if (!fb) {
        ESP_LOGW(kTag, "RenderAll called with null framebuffer");
        return;
    }
    framebuffer_date_key_ = CurrentLocalDateKey();
    std::lock_guard<std::mutex> lock(ui_state_mutex_);
    const rawdraw::DeviceIndicators indicators{BatteryStep(status_bar_data_.battery_level),
                                               status_bar_data_.battery_charging,
                                               status_bar_data_.battery_alert,
                                               status_bar_data_.network_alert};
    calendar_renderer_->SetIndicators(indicators);
    memo_renderer_->SetIndicators(indicators);
    settings_renderer_->SetIndicators(indicators);
    photo_gallery_renderer_->SetIndicators(indicators);
    ap_transfer_renderer_->SetIndicators(indicators);
    if (!reminder_lines_.empty()) {
        const auto* font = &planner_pixel_16;
        rawdraw::Clear(fb, width, height);
        rawdraw::DrawRect(fb, width, {0, 0, width, 46}, rawdraw::RED);
        rawdraw::DrawText(fb, width, 16, 15, "到期提醒", font, rawdraw::WHITE, height);
        const auto count = std::to_string(reminder_index_ + 1) + " / " + std::to_string(reminder_lines_.size());
        rawdraw::DrawText(fb, width, width - 72, 15, count.c_str(), font, rawdraw::WHITE, height);
        const auto& notice = reminder_lines_[reminder_index_];
        // The first five ASCII columns hold HH:MM. Keep the complete UTF-8
        // title legible even when the speaker is playing the offline chime.
        const auto time_label = notice.substr(0,5);
        rawdraw::DrawRect(fb, width, {0, 46, width, 39}, rawdraw::YELLOW);
        rawdraw::DrawText(fb, width, 16, 57, time_label.c_str(), font, rawdraw::BLACK, height);
        int y = 111;
        const char* begin = notice.c_str() + std::min<size_t>(7,notice.size());
        const char* next = begin;
        int line_width = 0;
        while (*next) {
            const char* ch = next;
            const auto code = utf8_next(&next);
            lv_font_glyph_dsc_t glyph{};
            const int advance = lv_font_get_glyph_dsc(font, &glyph, code, 0) ? glyph.adv_w : 16;
            if (line_width && line_width + advance > width - 40) {
                rawdraw::DrawText(fb, width, 20, y, std::string(begin,ch).c_str(), font, rawdraw::BLACK, height);
                y += 27;
                begin = ch;
                line_width = 0;
            }
            line_width += advance;
        }
        rawdraw::DrawText(fb, width, 20, y, begin, font, rawdraw::BLACK, height);
        if (reminder_lines_.size() > 1) {
            rawdraw::DrawFooterHints(fb, width, height, {{"上下", "切换提醒"}, {"BOOT", "收起"}, {"长按上", "收起"}});
        } else {
            rawdraw::DrawFooterHints(fb, width, height, {{"BOOT", "收起"}, {"长按上", "收起"}});
        }
        framebuffer_holds_page_ = true;
        return;
    }
    if (quick_switch_open_) {
        if (help_page_ >= 0) {
            rawdraw::DrawKeyHelp(fb, width, height, help_page_, indicators);
        } else {
            rawdraw::DrawDesktopMenu(fb, width, height, desktop_cursor_, home_page_ == RawDrawPageId::Calendar,
                                     IsHttpServerRunning(), desktop_save_failed_, indicators);
        }
        framebuffer_holds_page_ = true;
        return;
    }
    const bool ebook_portrait_reader =
        current_page_ == RawDrawPageId::Ebook &&
        ebook_renderer_ &&
        ebook_renderer_->IsPortraitReader();

    // Update central_text based on current page state
    status_bar_data_.central_text.clear();
    if (current_page_ == RawDrawPageId::Ebook && ebook_renderer_ && !ebook_portrait_reader) {
        if (ebook_renderer_->IsReaderMode()) {
            status_bar_data_.central_text = ebook_renderer_->GetReaderFilename()
                + "  " + std::to_string(ebook_renderer_->GetCurrentPage() + 1)
                + "/" + std::to_string(ebook_renderer_->GetTotalPages());
        }
    }
    // Draw the active page content in the content area
    auto* renderer = GetActiveRenderer();
    if (renderer) {
        renderer->Render(fb, width, height);
    }

    // Match the original firmware: fullscreen gallery is completely
    // chrome-free, including no battery overlay. Battery remains available on
    // every page which has the normal status bar.
    if (HasGlobalChrome()) {
        // Status bar is drawn after page content so page renderers cannot
        // accidentally paint into the top menu area.
        DrawStatusBar(fb, width, height);

        // Draw the global shell frame last so it wraps the whole 400x300 panel,
        // including the top menu bar. Page renderers should not draw their own
        // outer frames; this single frame keeps the Macintosh-style window edge
        // consistent across all pages.
        DrawGlobalPageFrame(fb, width, height);
    }

    // Draw voice wakeup overlay if active
    if (rawdraw::VoiceWakeupIsVisible(&voice_wakeup_state_)) {
        rawdraw::VoiceWakeupDraw(fb, width, height, &voice_wakeup_state_);
    }

    framebuffer_holds_page_ = true;
}

// Every refresh path draws its frame before asking for a waveform; a deferred
// Init() relies on that. Should a path ever ask first, render the active page
// rather than push the blank boot framebuffer onto the glass.
bool RawDrawUiManager::EnsureFramebufferHoldsPage() {
    if (framebuffer_holds_page_) {
        return true;
    }
    ESP_LOGW(kTag, "Refresh requested before any frame was rendered; rendering %s first",
             GetPageTitle(current_page_));
    return RenderActivePageToFramebuffer();
}

void RawDrawUiManager::DrawGlobalPageFrame(uint8_t* fb, int width, int height) {
    if (!fb || width <= 4 || height <= 4) return;
    // Interactive pages are flat yellow paper edge to edge; the window frame
    // belongs to the display pages' original style.
    if (rawdraw::ThemeManager::Get().Surface() == rawdraw::ThemeSurface::Interactive) return;
    const auto border = rawdraw::ThemeManager::Get().Style(rawdraw::ThemeToken::Border);
    rawdraw::DrawRoundRectBorder(fb, width, height, {1, 1, width - 2, height - 2},
                                 Style::kBorderRadiusMD, border.border_width, border.border);
}

void RawDrawUiManager::DrawStatusBar(uint8_t* fb, int width, int height) {
    using namespace rawdraw;

    int bar_height = Style::kStatusBarHeight;
    int padding = Style::kStatusBarPadding;
    const lv_font_t* title_font = &SourceHanSansSC_Regular_slim;
    const auto& theme = ThemeManager::Get();
    // The bar has its own palette: black on white on display pages, yellow on
    // black on interactive ones. Every glyph and icon in it uses the bar ink,
    // and only the alert marks (Wi-Fi off, low battery) use the alert ink.
    const PaintStyle bar_style = theme.StatusBar();
    const PaintStyle bg_style = MakePaint(bar_style.fg, bar_style.bg, bar_style.fg);
    const PaintStyle text_style = bg_style;
    const PaintStyle border_style = theme.Style(ThemeToken::Border);
    const Color bar_ink = bar_style.fg;
    const Color alert_ink = bar_style.border;

    DrawStyledRect(fb, width, {0, 0, width, bar_height}, bg_style);
    DrawRect(fb, width, {1, bar_height - Style::kShellDividerThickness,
                         width - 2, Style::kShellDividerThickness}, border_style.border);

    const int center_y = bar_height / 2;
    const int sig_bar_w = 3;
    const int sig_bar_gap = 2;
    const int sig_bar_heights[] = {6, 9, 12, 15};
    const int wifi_group_w = 4 * sig_bar_w + 3 * sig_bar_gap;
    int x = padding + 3;

    if (status_bar_data_.wifi_connected) {
        for (int i = 0; i < 4; ++i) {
            int bx = x + i * (sig_bar_w + sig_bar_gap);
            int by = center_y + 7 - sig_bar_heights[i];
            DrawRect(fb, width, {bx, by, sig_bar_w, sig_bar_heights[i]}, bar_ink);
        }
    } else {
        for (int i = 0; i < 4; ++i) {
            int bx = x + i * (sig_bar_w + sig_bar_gap);
            int by = center_y + 7 - sig_bar_heights[i];
            DrawRectBorder(fb, width, {bx, by, sig_bar_w, sig_bar_heights[i]}, 1, text_style.fg);
        }
        int slash_x1 = x;
        int slash_y1 = center_y - 6;
        int slash_x2 = x + wifi_group_w;
        int slash_y2 = center_y + 7;
        DrawLine(fb, width, {slash_x1, slash_y1}, {slash_x2, slash_y2}, alert_ink);
    }

    const int marker_x = x + wifi_group_w + 10;
    DrawServerStatusMarker(fb, width, marker_x, center_y, status_bar_data_.server_connected,
                           status_bar_data_.wifi_connected, bar_ink);
    int left_content_x = marker_x + 14;
    if (status_bar_data_.bluetooth_enabled) {
        const char* bt_icon = FA_SETTINGS_BLUETOOTH;
        const int bt_y = InkCenteredTextTopY(&fa_settings_16, bt_icon, center_y, 0);
        DrawStyledText(fb, width, left_content_x, bt_y, bt_icon, &fa_settings_16, text_style, height);
        left_content_x += MeasureTextWidth(bt_icon, &fa_settings_16) + 8;
    }

    // Date + weekday on left side, after server marker (skip if "hidden")
    std::string date_str;
    const bool hide_date = status_bar_data_.date_format == "hidden";
    if (!hide_date) {
        if (!status_bar_data_.server_date.empty()) {
            if (status_bar_data_.date_format == "iso") {
                date_str = status_bar_data_.server_date;
            } else {
                int y = 0, m = 0, d = 0;
                sscanf(status_bar_data_.server_date.c_str(), "%d-%d-%d", &y, &m, &d);
                date_str = std::to_string(m) + "月" + std::to_string(d) + "日";
            }
            if (!status_bar_data_.server_weekday.empty()) {
                date_str += " " + status_bar_data_.server_weekday;
            }
        } else {
            date_str = rawdraw::Clock::GetDateString(status_bar_data_.date_format.empty() ? nullptr : status_bar_data_.date_format.c_str());
        }
    }
    const int date_x = left_content_x;
    const int date_w = hide_date ? 0 : MeasureTextWidth(date_str.c_str(), title_font);
    if (!hide_date) {
        DrawStyledText(fb, width, date_x,
                       InkCenteredTextTopY(title_font, date_str.c_str(), center_y, 0),
                       date_str.c_str(), title_font, text_style, height);
    }
    const int left_safe = date_x + date_w + 8;

    const char* time_str = rawdraw::Clock::GetTimeString();
    if (time_str == nullptr || time_str[0] == '\0') {
        time_str = "--:--";
    }

    const int battery_slot_w = 30;
    int right_x = width - padding;
    if (status_bar_data_.battery_level >= 0) {
        const int battery_h = status_bar_data_.battery_vertical ? 16 : 12;
        const int battery_w = status_bar_data_.battery_vertical ? 9 : 26;
        const int battery_x = width - padding - battery_slot_w + (battery_slot_w - battery_w);
        const int battery_y = center_y - battery_h / 2;
        DrawBatteryIcon(fb, width, battery_x, battery_y, BatteryStep(status_bar_data_.battery_level),
                        status_bar_data_.battery_vertical, bar_ink, alert_ink);
        right_x = battery_x - 8;
    }

    // The clock keeps its slot but is not drawn. Minute refreshes are off
    // (kEnableMinuteClockRefresh), so a visible time would be stale from the
    // first minute on; it used to be drawn in the accent token's white text
    // colour, which made it invisible on the white bar anyway.
    const int clock_w = MiniTimeWidth(time_str);
    right_x = right_x - clock_w - 6;

    const char* title = !status_bar_data_.central_text.empty()
        ? status_bar_data_.central_text.c_str()
        : status_bar_data_.page_title.c_str();
    const int right_safe = std::max(left_safe + 40, right_x - 2);
    const char* title_icon = current_page_ == RawDrawPageId::Gallery ? FA_SETTINGS_IMAGE :
                             current_page_ == RawDrawPageId::Settings ? FA_SETTINGS_GEAR : nullptr;
    const int title_icon_gap = (title_icon && title_icon[0] != '\0') ? 5 : 0;
    const int title_icon_w = (title_icon && title_icon[0] != '\0')
        ? MeasureTextWidth(title_icon, &fa_settings_16) : 0;
    const int title_max_w = std::max(44, right_safe - left_safe);
    const int text_max_w = std::max(20, title_max_w - title_icon_w - title_icon_gap);
    std::string display_title = FitTextToWidth(title, title_font, text_max_w);
    int title_text_w = MeasureTextWidth(display_title.c_str(), title_font);
    int title_w = title_icon_w + title_icon_gap + title_text_w;
    int title_x = (width - title_w) / 2;
    if (title_x < left_safe) title_x = left_safe;
    if (title_x + title_w > right_safe) title_x = std::max(left_safe, right_safe - title_w);
    const int title_y = rawdraw::InkCenteredTextTopYInBox(title_font, display_title.c_str(),
                                                         0, bar_height, 0);
    static std::string s_last_logged_title_layout;
    const std::string title_layout_key = display_title + "@" + std::to_string(title_x) +
        "," + std::to_string(title_y) + "/" + std::to_string(title_max_w);
    if (s_last_logged_title_layout != title_layout_key) {
        s_last_logged_title_layout = title_layout_key;
        ESP_LOGI(kTag, "statusbar title raw='%s' central='%s' display='%s' x=%d y=%d max_w=%d left_safe=%d right_safe=%d",
                 status_bar_data_.page_title.c_str(),
                 status_bar_data_.central_text.c_str(),
                 display_title.c_str(),
                 title_x,
                 title_y,
                 title_max_w,
                 left_safe,
                 right_safe);
    }
    int title_text_x = title_x;
    if (title_icon_w > 0) {
        const int icon_y = rawdraw::InkCenteredTextTopYInBox(&fa_settings_16, title_icon, 0, bar_height, 0);
        DrawStyledText(fb, width, title_x, icon_y, title_icon, &fa_settings_16, text_style, height);
        title_text_x += title_icon_w + title_icon_gap;
    }
    DrawStyledText(fb, width, title_text_x, title_y, display_title.c_str(), title_font, text_style);
}

bool RawDrawUiManager::HandleDesktopMenuInput(const rawdraw::ButtonEvent& event) {
    using Item = rawdraw::DesktopMenuItem;
    using Key = rawdraw::ButtonEvent;
    constexpr RawDrawPageId pages[] = {RawDrawPageId::Calendar, RawDrawPageId::Gallery,
                                       RawDrawPageId::APTransfer, RawDrawPageId::Settings, RawDrawPageId::VoiceMemos};
    static_assert(std::size(pages) == static_cast<size_t>(Item::Help));
    const bool was_open = quick_switch_open_;
    const bool was_help = help_page_ >= 0;
    if (!was_open) {
        if (event.type != Key::kDownLongPress && event.type != Key::kUpDoubleClick) return false;
        const auto it = std::find(std::begin(pages), std::end(pages), current_page_);
        desktop_cursor_ = it == std::end(pages) ? Item::Planner : static_cast<Item>(it - pages);
        if (current_page_ == RawDrawPageId::APTransfer && management::Active()) StopApTransferMode(true);
        quick_switch_open_ = true;
        help_page_ = -1;
        desktop_save_failed_ = false;
    } else if (help_page_ >= 0) {
        if (event.type == Key::kUpClick || event.type == Key::kDownClick) {
            const int step = event.type == Key::kUpClick ? -1 : 1;
            help_page_ = (help_page_ + step + rawdraw::kHelpPageCount) % rawdraw::kHelpPageCount;
        } else if (event.type == Key::kBootClick || event.type == Key::kUpLongPress ||
                   event.type == Key::kDownLongPress) {
            help_page_ = -1;
        } else {
            return true;
        }
    } else if (event.type == Key::kBootClick && desktop_cursor_ == Item::Help) {
        help_page_ = 0;
    } else if (event.type == Key::kBootClick) {
        const auto target = pages[static_cast<int>(desktop_cursor_)];
        const auto previous = current_page_;
        quick_switch_open_ = false;
        desktop_save_failed_ = desktop_action_cb_ && !desktop_action_cb_(target);
        if (desktop_save_failed_) quick_switch_open_ = true;
        // Choosing the visible page also dismisses the menu. SwitchPage only
        // repaints a page transition, so do it here for a same-page selection.
        if (current_page_ != previous) return true;
    } else if (event.type == Key::kUpClick || event.type == Key::kDownClick) {
        desktop_save_failed_ = false;
        desktop_cursor_ = rawdraw::MoveDesktopCursor(desktop_cursor_, event.type == Key::kUpClick ? -1 : 1);
    } else if (event.type == Key::kDownLongPress || event.type == Key::kUpLongPress ||
               event.type == Key::kBootLongPress || event.type == Key::kUpDoubleClick) {
        quick_switch_open_ = false;
    } else {
        return true;
    }
    const bool menu_entry = (!was_open && quick_switch_open_) ||
                            (was_help && help_page_ < 0 && quick_switch_open_) ||
                            (!quick_switch_open_ && current_page_ == RawDrawPageId::Settings);
    RefreshActivePage(menu_entry ? RefreshIntent::FastBwMenuEntry : RefreshIntent::FastBwDeferredInteraction);
    return true;
}

void RawDrawUiManager::RefreshRect(const rawdraw::Rect& rect, RefreshIntent intent) {
    if (!lcd_ || !refresh_cb_) return;
    if (!EnsureFramebufferHoldsPage()) return;
    rawdraw::Rect refresh_rect = rawdraw::align_x8(rawdraw::clamp_rect(
        {rect.x - 4, rect.y - 4, rect.w + 12, rect.h + 12}, width_, height_));
    auto* mutex = lcd_->GetMutex();
    if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);
    if (mutex) {
        xSemaphoreGive(mutex);
        mutex = nullptr;
    }
    displayed_metadata_.contract = GetCurrentPersistentDisplayContract();
    current_state_matches_display_ = true;
    refresh_cb_(refresh_rect, intent);
}

// ============================================================
// Refresh
// ============================================================

void RawDrawUiManager::TriggerRefresh(RefreshIntent intent) {
    if (!lcd_) return;
    if (!EnsureFramebufferHoldsPage()) return;

    // No framebuffer lock here. Nothing below touches the pixels, and an
    // unbounded wait on the render task's mutex is reachable from the sleep
    // path, where a wedged render task must not also stall the main task.
    rawdraw::Rect full_rect = {0, 0, width_, height_};
    full_rect = rawdraw::align_x8(full_rect);

    if (refresh_cb_) {
        RecordCurrentFrameAsDisplayed();
        if (intent == RefreshIntent::FullColor) {
            ESP_LOGI(kTag, "[FULL_COLOR] request page=%s caller=%p",
                     GetPageTitle(current_page_), __builtin_return_address(0));
        }
        refresh_cb_(full_rect, intent);
    }

    if (full_refresh_pending_) {
        full_refresh_pending_ = false;
        // The refresh callback should handle full vs partial refresh
        // based on the urgent flag or other state
    }
}

void RawDrawUiManager::RequestFullRefresh() {
    full_refresh_pending_ = true;
}

void RawDrawUiManager::RequestActivePageRefresh(RefreshIntent intent) {
    if (persistent_sleep_preparing_) {
        ESP_LOGI(kTag,
                 "Persistent sleep preparation: logical update retained, async refresh suppressed");
        return;
    }
    if (intent == RefreshIntent::FullColor) {
        ESP_LOGI(kTag, "[FULL_COLOR] queued page=%s caller=%p",
                 GetPageTitle(current_page_), __builtin_return_address(0));
        active_page_full_refresh_pending_.store(true, std::memory_order_release);
    } else {
        int previous = active_page_fast_refresh_intent_.load(std::memory_order_relaxed);
        while (previous != static_cast<int>(RefreshIntent::FastBwMenuEntry) &&
               !active_page_fast_refresh_intent_.compare_exchange_weak(previous, static_cast<int>(intent))) {
            // compare_exchange reloads the pending intent on contention.
        }
    }
    active_page_refresh_pending_.store(true, std::memory_order_release);
}

bool RawDrawUiManager::ShowPhotoById(const std::string& photo_id) {
    if (!photo_gallery_renderer_ || photo_id.empty()) {
        return false;
    }
    PhotoInfo info = {};
    if (photo_get_by_id(photo_id.c_str(), &info) != 0) {
        ESP_LOGW(kTag, "ShowPhotoById failed: id=%s not found", photo_id.c_str());
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(gallery_storage_sync_mutex_);
        gallery_preferred_photo_id_ = photo_id;
        gallery_show_photo_id_ = photo_id;
    }
    gallery_storage_sync_pending_.store(true, std::memory_order_release);
    // The HTTP task only validates and queues the request. Renderer state and
    // its cached image buffer are exclusively mutated by the UI loop.
    ESP_LOGI(kTag, "Queued HTTP photo show on UI task: id=%s", photo_id.c_str());
    return true;
}

void RawDrawUiManager::NotifySlideshowDwellReset() {
    if (slideshow_dwell_reset_cb_) {
        slideshow_dwell_reset_cb_();
    }
}

bool RawDrawUiManager::PrepareGallerySlideshowFrame(int retained_index, bool advance,
                                                    bool retained_fullscreen) {
    if (!photo_gallery_renderer_ || photo_gallery_renderer_->GetPhotoCount() <= 0) {
        return false;
    }
    const int count = photo_gallery_renderer_->GetPhotoCount();
    if (advance && retained_fullscreen && count == 1) {
        // A one-photo album: the glass already shows exactly this frame, and
        // repainting it every interval only spent a 20 s waveform per wake.
        ESP_LOGI(kTag, "Slideshow has nothing to advance to; frame left as is");
        return false;
    }
    SetCurrentPageId(RawDrawPageId::Gallery);
    current_state_matches_display_ = true;
    // Select the photo to show before entering fullscreen. Entering on the
    // retained photo loaded it from SPIFFS -- a name scan plus a 30 KB read,
    // about 0.4 s -- only for the advance to load the next one over it.
    const int retained = std::max(0, std::min(retained_index, count - 1));
    photo_gallery_renderer_->SetSelectedIndex(advance ? (retained + 1) % count : retained);
    if (!photo_gallery_renderer_->EnterFullscreenMode()) {
        return false;
    }
    if (advance && retained_fullscreen &&
        photo_gallery_renderer_->GetSelectedIndex() == retained) {
        // Every other photo turned out unreadable; the frame on glass stands.
        ESP_LOGI(kTag, "Slideshow has nothing to advance to; frame left as is");
        return false;
    }
    if (advance) {
        photo_gallery_renderer_->MarkFullRefresh();
        ESP_LOGI(kTag, "Slideshow next photo: %d/%d",
                 photo_gallery_renderer_->GetSelectedIndex() + 1, count);
    }
    {
        std::lock_guard<std::mutex> lock(ui_state_mutex_);
        status_bar_data_.page_title = GetPageTitle(current_page_);
    }
    RefreshActivePage(RefreshIntent::FullColor);
    return true;
}

bool RawDrawUiManager::PrepareGalleryInteractiveWakeFrame(
    int retained_index, bool retained_fullscreen,
    const rawdraw::ButtonEvent& wake_event) {
    if (!photo_gallery_renderer_) {
        return false;
    }
    SetCurrentPageId(RawDrawPageId::Gallery);
    current_state_matches_display_ = true;
    photo_gallery_renderer_->SetSelectedIndex(retained_index);
    if (retained_fullscreen &&
        !photo_gallery_renderer_->EnterFullscreenMode()) {
        ESP_LOGW(kTag, "Could not restore retained fullscreen photo");
    }

    // Apply the wake key to the state which was actually visible before
    // sleeping, then draw the result once. This avoids first drawing the
    // default gallery and then making the wake key appear to merely repaint
    // the same photo. The press is answered with the fast takeover (the glass
    // state did not survive deep sleep) rather than 23 s of full colour; the
    // idle recovery repaints the photo properly 10 s later.
    const bool handled = photo_gallery_renderer_->HandleInput(wake_event);
    {
        std::lock_guard<std::mutex> lock(ui_state_mutex_);
        status_bar_data_.page_title = GetPageTitle(current_page_);
    }
    RefreshActivePage(RefreshIntent::FastBwQuality);
    NotifySlideshowDwellReset();
    ESP_LOGI(kTag,
             "Interactive wake frame: selected=%d retained_fullscreen=%d key=%d handled=%d",
             photo_gallery_renderer_->GetSelectedIndex(),
             retained_fullscreen ? 1 : 0, static_cast<int>(wake_event.type),
             handled ? 1 : 0);
    return true;
}

int RawDrawUiManager::GetGallerySelectedIndex() const {
    return photo_gallery_renderer_ && photo_gallery_renderer_->GetPhotoCount() > 0
        ? photo_gallery_renderer_->GetSelectedIndex() : -1;
}

bool RawDrawUiManager::IsGalleryFullscreen() const {
    return photo_gallery_renderer_ &&
           photo_gallery_renderer_->IsFullscreenMode();
}

void RawDrawUiManager::QueueGalleryStorageSync(const char* preferred_photo_id) {
    if (preferred_photo_id && preferred_photo_id[0] != '\0') {
        std::lock_guard<std::mutex> lock(gallery_storage_sync_mutex_);
        gallery_preferred_photo_id_ = preferred_photo_id;
    }
    // HTTP handlers run outside the UI loop. Only publish immutable intent
    // here; renderer vectors and cached photo buffers are updated by
    // PumpClockRefresh() on the UI task.
    gallery_storage_sync_pending_.store(true, std::memory_order_release);
}

bool RawDrawUiManager::AdvanceGallerySlideshow(bool return_to_slideshow) {
    if (quick_switch_open_ || !photo_gallery_renderer_ || photo_gallery_renderer_->GetPhotoCount() <= 0) {
        return false;
    }
    const bool on_fullscreen_gallery =
        current_page_ == RawDrawPageId::Gallery &&
        photo_gallery_renderer_->IsFullscreenMode();
    if (!on_fullscreen_gallery) {
        // A deep-sleep wake always lands in the fullscreen slideshow, but an
        // awake session (USB power keeps the device awake) used to advance
        // only if fullscreen was already showing. After a cold boot, which
        // starts in memory-card mode, or after a visit to Settings, the
        // frame then stayed on that page indefinitely. The caller decides
        // that the user has been idle long enough to take the page back.
        //
        // Never take it from a page that owns a running mode: AP transfer
        // and the Wi-Fi config page describe a live service, and a dialog or
        // overlay is waiting for an answer.
        if (!return_to_slideshow || current_page_ == RawDrawPageId::APTransfer ||
            current_page_ == RawDrawPageId::VoiceMemos ||
            photo_gallery_renderer_->IsDeleteDialogOpen() ||
            rawdraw::VoiceWakeupIsVisible(&voice_wakeup_state_)) {
            return false;
        }
        if (current_page_ != RawDrawPageId::Gallery) {
            SetCurrentPageWithoutRender(RawDrawPageId::Gallery);
            if (page_switch_cb_) {
                page_switch_cb_(RawDrawPageId::Gallery);
            }
        }
        if (!photo_gallery_renderer_->EnterFullscreenMode()) {
            return false;
        }
    }
    if (photo_gallery_renderer_->IsDeleteDialogOpen()) {
        return false;
    }
    if (!photo_gallery_renderer_->SelectNext(true) && on_fullscreen_gallery) {
        return false;
    }
    ESP_LOGI(kTag, "Gallery fullscreen slideshow advanced: photo=%d returned=%d",
             photo_gallery_renderer_->GetSelectedIndex(),
             on_fullscreen_gallery ? 0 : 1);
    RefreshActivePage(RefreshIntent::FullColor);
    return true;
}

bool RawDrawUiManager::ReturnToHomeForSleep() {
    if (current_page_ == RawDrawPageId::APTransfer && IsHttpServerRunning()) return false;
    const bool dismiss_menu = quick_switch_open_;
    quick_switch_open_ = false;
    if (current_page_ == home_page_) {
        if (home_page_ == RawDrawPageId::Calendar) {
            // A wake that never drew the planner leaves the retained frame
            // alone. Its renderer has not read the store, so its revision lags
            // the reminder module's read on every timer wake, and taking that
            // for a change repainted the planner in full colour before each
            // sleep (and, on an early wake, just before the reminder itself).
            const bool moved = calendar_renderer_->ReturnToToday();
            const bool edited = current_state_matches_display_ && calendar_renderer_->TasksChanged();
            if (!dismiss_menu && !moved && !edited) return false;
            if (!RenderActivePageToFramebuffer()) return false;
            if (!dismiss_menu && !lcd_->FramebufferDiffersFromLastRefresh()) {
                // Only the revision moved (a delivered reminder's flag): any
                // colour debt is settled by the sleep path itself.
                RecordCurrentFrameAsDisplayed();
                return false;
            }
            TriggerRefresh(RefreshIntent::FullColor);
            return true;
        }
        if (!dismiss_menu) return false;
    } else {
        SetCurrentPageWithoutRender(home_page_);
        if (page_switch_cb_) page_switch_cb_(home_page_);
    }
    RefreshActivePage(RefreshIntent::FullColor);
    return true;
}

void RawDrawUiManager::SetReminderNotice(const std::vector<std::string>& lines, bool by_key) {
    {
        std::lock_guard lock(ui_state_mutex_);
        if (lines.empty() && reminder_lines_.empty()) return;
        reminder_lines_ = lines;
        reminder_index_ = 0;
    }
    // Shown with the 30 s recovery, so the timed dismissal (16 s) comes first
    // and pays that recovery with the page underneath: on a reminder wake that
    // is the inverse/restore pair and one colour waveform, where it used to
    // be a pair, a fast dismissal and then the colour waveform.
    if (!lines.empty() || by_key) RefreshActivePage(RefreshIntent::FastBwDeferredInteraction);
    else EndTransientRefresh();
}

bool RawDrawUiManager::ShowLowBatteryNotice(int battery_level) {
    auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
    if (!fb || !refresh_cb_) return false;
    if (!lcd_->LockFramebuffer(kFramebufferLockTimeoutMs)) {
        ESP_LOGW(kTag, "Framebuffer busy; low-battery notice not drawn");
        return false;
    }
    using rawdraw::BLACK;
    using rawdraw::RED;
    using rawdraw::WHITE;
    using rawdraw::YELLOW;
    const lv_font_t* font = &planner_pixel_16;
    auto fill = [&](int x, int y, int w, int h, rawdraw::Color c) { rawdraw::DrawRect(fb, width_, {x, y, w, h}, c); };
    auto text = [&](int x, int y, const char* value, rawdraw::Color c) {
        rawdraw::DrawText(fb, width_, x, y, value, font, c, height_);
    };
    auto centered = [&](int y, const char* value, rawdraw::Color c) {
        text((width_ - rawdraw::MeasureTextWidth(value, font)) / 2, y, value, c);
    };
    rawdraw::SetFramebufferHeightHint(height_);
    memset(fb, 0x55, (width_ + 3) / 4 * height_);

    // The planner family's look: a black header, a large pixel battery with a
    // red sliver of charge, and a black footer saying what brings it back.
    fill(0, 0, width_, 40, BLACK);
    char title[32];
    if (battery_level >= 0) snprintf(title, sizeof(title), "电量不足  %d%%", battery_level);
    else snprintf(title, sizeof(title), "电量不足");
    text(16, 12, title, WHITE);
    const int bx = 104, by = 70, bw = 176, bh = 84;
    rawdraw::DrawRectBorder(fb, width_, {bx, by, bw, bh}, 6, BLACK);
    fill(bx + bw, by + 24, 12, bh - 48, BLACK);
    fill(bx + 12, by + 12, 20, bh - 24, RED);
    centered(180, "请连接充电器", BLACK);
    centered(206, home_page_ == RawDrawPageId::Calendar ? "充电后恢复日程" : "充电后恢复相册轮播", BLACK);
    fill(0, rawdraw::kFooterTop, width_, height_ - rawdraw::kFooterTop, BLACK);
    centered(rawdraw::kFooterTop + 6, "接上充电器或按键即可唤醒", YELLOW);
    lcd_->UnlockFramebuffer();

    // The glass no longer shows the page state, and nothing on it depends on
    // the date: no midnight wake, and no restore on the next wake.
    displayed_metadata_.contract = PersistentDisplayContract{};
    displayed_metadata_.snapshot = CapturePersistentSnapshot();
    current_state_matches_display_ = false;
    ESP_LOGW(kTag, "[FULL_COLOR] low-battery notice level=%d", battery_level);
    rawdraw::Rect full_rect = {0, 0, width_, height_};
    refresh_cb_(rawdraw::align_x8(full_rect), RefreshIntent::FullColor);
    return true;
}

int64_t RawDrawUiManager::GetHttpLastActivityUs() const {
    return ap_transfer_server_ ? ap_transfer_server_->LastActivityUs() : 0;
}

// ============================================================
// Status bar updates
// ============================================================

bool RawDrawUiManager::UpdateStatusBar(const RawDrawStatusBarData& data) {
    std::lock_guard<std::mutex> lock(ui_state_mutex_);
    const bool changed = status_bar_data_.wifi_connected != data.wifi_connected ||
                         status_bar_data_.server_connected != data.server_connected ||
                         status_bar_data_.bluetooth_enabled != data.bluetooth_enabled ||
                         BatteryStep(status_bar_data_.battery_level) != BatteryStep(data.battery_level) ||
                         status_bar_data_.battery_charging != data.battery_charging ||
                         status_bar_data_.battery_vertical != data.battery_vertical ||
                         status_bar_data_.page_title != data.page_title ||
                         status_bar_data_.central_text != data.central_text ||
                         status_bar_data_.date_format != data.date_format ||
                         status_bar_data_.server_date != data.server_date ||
                         status_bar_data_.server_weekday != data.server_weekday ||
                         status_bar_data_.battery_alert != data.battery_alert ||
                         status_bar_data_.network_alert != data.network_alert;
    if (!data.page_title.empty()) {
        status_bar_data_.page_title = data.page_title;
    }
    status_bar_data_.central_text = data.central_text;
    status_bar_data_.wifi_connected = data.wifi_connected;
    status_bar_data_.server_connected = data.server_connected;
    status_bar_data_.bluetooth_enabled = data.bluetooth_enabled;
    status_bar_data_.battery_level = data.battery_level;
    status_bar_data_.battery_charging = data.battery_charging;
    status_bar_data_.battery_vertical = data.battery_vertical;
    status_bar_data_.date_format = data.date_format;
    status_bar_data_.server_date = data.server_date;
    status_bar_data_.server_weekday = data.server_weekday;
    status_bar_data_.battery_alert = data.battery_alert;
    status_bar_data_.network_alert = data.network_alert;
    if (changed) {
        ESP_LOGI(kTag, "statusbar update wifi=%d server=%d bt=%d battery=%d vertical=%d title='%s' central='%s'",
                 status_bar_data_.wifi_connected ? 1 : 0,
                 status_bar_data_.server_connected ? 1 : 0,
                 status_bar_data_.bluetooth_enabled ? 1 : 0,
                 status_bar_data_.battery_level,
                 status_bar_data_.battery_vertical ? 1 : 0,
                 status_bar_data_.page_title.c_str(),
                 status_bar_data_.central_text.c_str());
    }
    return changed;
}

void RawDrawUiManager::ArmClockRefreshTimer() {
    if (!kEnableMinuteClockRefresh) {
        if (clock_refresh_timer_ != nullptr) {
            esp_timer_stop(clock_refresh_timer_);
        }
        return;
    }
    if (clock_refresh_timer_ == nullptr) {
        return;
    }
    esp_timer_stop(clock_refresh_timer_);
    const int64_t delay_ms = MsUntilNextMinuteBoundary();
    esp_err_t ret = esp_timer_start_once(clock_refresh_timer_, delay_ms * 1000);
    if (ret != ESP_OK) {
        ESP_LOGW(kTag, "Failed to arm clock refresh timer: %s", esp_err_to_name(ret));
    }
}

void RawDrawUiManager::ArmTransientRefreshTimer(int delay_ms) {
    if (transient_refresh_timer_ == nullptr) return;
    esp_timer_stop(transient_refresh_timer_);
    const int ms = std::max(1, delay_ms);
    esp_err_t ret = esp_timer_start_once(transient_refresh_timer_, static_cast<int64_t>(ms) * 1000);
    if (ret != ESP_OK) {
        ESP_LOGW(kTag, "Failed to arm transient refresh timer: %s", esp_err_to_name(ret));
    }
}

void RawDrawUiManager::OnClockRefreshTimer(void* arg) {
    auto* self = static_cast<RawDrawUiManager*>(arg);
    if (self != nullptr) {
        self->clock_refresh_pending_.store(true, std::memory_order_release);
    }
}

void RawDrawUiManager::OnTransientRefreshTimer(void* arg) {
    auto* self = static_cast<RawDrawUiManager*>(arg);
    if (self != nullptr) {
        self->transient_refresh_pending_.store(true, std::memory_order_release);
    }
}

void RawDrawUiManager::PumpVoiceResult() {
    const bool busy = voice::MemoWorkerBusy();
    const bool finished = voice_worker_was_busy_ && !busy;
    voice_worker_was_busy_ = busy;
    if (!finished || quick_switch_open_ || !reminder_lines_.empty()) return;
    const auto state = voice::GetMemoState();
    const bool success = state.last_saved_memo != 0 && !state.added.empty();
    const int date = success && !state.completed && !state.added.front().undated ? state.added.front().date : 0;
    if (current_page_ == RawDrawPageId::VoiceMemos) {
        // Spoken on the planner and waited for: the planner, showing the day
        // the memo changed, is the confirmation. A failure stays here, where
        // the memo can be retried.
        if (success && voice_return_page_ == RawDrawPageId::Calendar) {
            SwitchToPlannerAt(date, state.notice, false);
        }
    } else if (current_page_ == RawDrawPageId::Calendar && !state.notice.empty()) {
        // Left the voice page while it worked: report on the planner instead.
        if (success) calendar_renderer_->ShowResult(date, state.notice, false);
        else calendar_renderer_->ShowResult(-1, "语音：" + state.notice, true);
        RefreshActivePage(RefreshIntent::FastBwDeferredInteraction);
        transient_pending_ = true;
        transient_end_us_ = 0;
    }
}

void RawDrawUiManager::SwitchToPlannerAt(int date, const std::string& notice, bool is_error) {
    SetCurrentPageWithoutRender(RawDrawPageId::Calendar);
    calendar_renderer_->ShowResult(date, notice, is_error);
    if (page_switch_cb_) page_switch_cb_(RawDrawPageId::Calendar);
    RefreshActivePage(notice.empty() ? RefreshIntent::FastBwQuality
                                     : RefreshIntent::FastBwDeferredInteraction);
    transient_pending_ = !notice.empty();
    transient_end_us_ = 0;
}

void RawDrawUiManager::EndTransientRefresh() {
    // The fast waveform that showed the message left a colour recovery owed;
    // paying it now with the message gone is one waveform instead of two.
    // Without that debt (the message was drawn in full colour), a fast
    // waveform removes it.
    const bool recovery_owed = lcd_ && lcd_->NeedsFullColorRecovery();
    RefreshActivePage(recovery_owed ? RefreshIntent::FullColor : RefreshIntent::FastBwQuality);
}

void RawDrawUiManager::PumpTransient() {
    if (!transient_pending_) return;
    if (current_page_ != RawDrawPageId::Calendar || quick_switch_open_ ||
        !reminder_lines_.empty() || !calendar_renderer_->HasResult()) {
        // A key, a page change or an overlay already took it off the glass.
        transient_pending_ = false;
        return;
    }
    if (!lcd_ || lcd_->IsRefreshPending()) return;
    const int64_t now = esp_timer_get_time();
    if (transient_end_us_ == 0) {
        transient_end_us_ = now + kTransientHoldUs;
        return;
    }
    if (now < transient_end_us_) return;
    transient_pending_ = false;
    calendar_renderer_->ClearResult();
    EndTransientRefresh();
}

void RawDrawUiManager::PumpClockRefresh() {
    PumpVoiceResult();
    PumpTransient();
    bool gallery_page_changed = false;
    // An upload or deletion over HTTP changes the visible gallery while
    // someone is using the web page: show it now, recover the colours after.
    RefreshIntent gallery_refresh_intent = RefreshIntent::FastBwQuality;
    if (gallery_storage_sync_pending_.exchange(false, std::memory_order_acq_rel)) {
        std::string preferred_id;
        std::string show_id;
        {
            std::lock_guard<std::mutex> lock(gallery_storage_sync_mutex_);
            preferred_id.swap(gallery_preferred_photo_id_);
            show_id.swap(gallery_show_photo_id_);
        }
        if (photo_gallery_renderer_) {
            photo_gallery_renderer_->RefreshPhotoList(
                preferred_id.empty() ? nullptr : preferred_id.c_str());
        }
        if (photo_detail_renderer_) {
            photo_detail_renderer_->RefreshPhotoList();
        }
        gallery_page_changed = current_page_ == RawDrawPageId::Gallery ||
                               current_page_ == RawDrawPageId::PhotoDetail;
        if (!show_id.empty() && photo_gallery_renderer_) {
            if (current_page_ != RawDrawPageId::Gallery) {
                SetCurrentPageWithoutRender(RawDrawPageId::Gallery);
                if (page_switch_cb_) {
                    page_switch_cb_(RawDrawPageId::Gallery);
                }
                // Even if the photo below turns out to be unreadable, the
                // page changed and the glass must follow it.
                gallery_page_changed = true;
            }
            if (photo_gallery_renderer_->SetSelectedById(show_id.c_str()) &&
                photo_gallery_renderer_->EnterFullscreenMode()) {
                gallery_page_changed = true;
                ESP_LOGI(kTag, "Show photo fullscreen from HTTP: id=%s", show_id.c_str());
            } else {
                ESP_LOGW(kTag, "Queued photo disappeared or became unreadable: id=%s",
                         show_id.c_str());
            }
        }
        if (current_page_ == RawDrawPageId::Gallery) {
            // A newly uploaded photo or deletion fallback starts a fresh dwell.
            NotifySlideshowDwellReset();
        }
    }
    // Both wait while an overlay is up or a waveform is still running: a
    // delivered reminder bumps the planner's revision in the same tick that
    // queues its notice, and comparing against the frame before that notice
    // re-requested the refresh with the 10 s recovery, which then ran before
    // the notice's own dismissal. They are picked up on a later tick.
    const bool page_settled = !quick_switch_open_ && reminder_lines_.empty() &&
                              lcd_ && !lcd_->IsRefreshPending();
    const bool date_mode_expired = current_page_ == RawDrawPageId::Calendar && !quick_switch_open_ &&
                                   reminder_lines_.empty() && calendar_renderer_->DateModeExpired();
    const bool voice_changed = page_settled && current_page_ == RawDrawPageId::VoiceMemos &&
                               memo_renderer_->Changed();
    const bool planner_visible=current_page_==RawDrawPageId::Calendar && !quick_switch_open_ && reminder_lines_.empty();
    const bool bulletin_changed=planner_visible && calendar_renderer_->BulletinChanged();
    const auto board_due=displayed_metadata_.snapshot.board_deadline;
    const bool board_turn=page_settled && planner_visible && board_due>0 && time(nullptr)>=board_due;
    const bool planner_changed = page_settled && current_page_ == RawDrawPageId::Calendar &&
        current_state_matches_display_ && calendar_renderer_->TasksChanged();
    const bool page_pending =
        active_page_refresh_pending_.exchange(false, std::memory_order_acq_rel);
    RefreshIntent page_intent = RefreshIntent::FastBwDeferredInteraction;
    if (page_pending) {
        const bool full_pending =
            active_page_full_refresh_pending_.exchange(false,
                                                       std::memory_order_acq_rel);
        if (full_pending) {
            page_intent = RefreshIntent::FullColor;
            active_page_fast_refresh_intent_.store(
                static_cast<int>(RefreshIntent::FastBwDeferredInteraction),
                std::memory_order_release);
        } else {
            page_intent = static_cast<RefreshIntent>(
                active_page_fast_refresh_intent_.exchange(
                    static_cast<int>(RefreshIntent::FastBwDeferredInteraction),
                    std::memory_order_acq_rel));
        }
    }
    const bool transient_pending = transient_refresh_pending_.exchange(false, std::memory_order_acq_rel);
    if (page_pending || transient_pending || gallery_page_changed) {
        const RefreshIntent intent = transient_pending
            ? RefreshIntent::FullColor
            : (page_pending ? page_intent : gallery_refresh_intent);
        RefreshActivePage(intent);
    } else if ((bulletin_changed || board_turn || planner_changed || voice_changed || date_mode_expired) && RenderActivePageToFramebuffer()) {
        // A phone may have edited a different week or month. Only power the
        // panel when the visible pixels actually changed. Voice progress
        // takes the 30 s recovery: a memo's steps span more than 10 s, and a
        // quality recovery then ran a 23 s colour waveform in the middle.
        if (lcd_->FramebufferDiffersFromLastRefresh()) {
            TriggerRefresh((bulletin_changed || voice_changed) ? RefreshIntent::FastBwDeferredInteraction
                           : board_turn ? RefreshIntent::FullColor : RefreshIntent::FastBwQuality);
        } else {
            RecordCurrentFrameAsDisplayed();
        }
    }

    if (!kEnableMinuteClockRefresh) {
        clock_refresh_pending_.store(false, std::memory_order_release);
        return;
    }

    if (!clock_refresh_pending_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    const int minute_key = CurrentLocalMinuteKey();
    if (minute_key == last_clock_minute_key_) {
        ArmClockRefreshTimer();
        return;
    }

    auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
    if (fb != nullptr) {
        auto* mutex = lcd_->GetMutex();
        if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);
        // Do NOT Clear() the whole buffer — redraw directly over existing pixels.
        // Only the status bar (clock) region changes each minute, so analyze_frame_diff
        // will see a small diff_ratio and trigger partial refresh (EPD_DisplayPart)
        // instead of a full refresh (EPD_Display) that causes visible flashing.
        RenderAll(fb, width_, height_);
        if (mutex) xSemaphoreGive(mutex);
        TriggerRefresh(RefreshIntent::FullColor);
    }

    last_clock_minute_key_ = minute_key;
    ArmClockRefreshTimer();
}

// ============================================================
// Chat page data updates
// ============================================================

void RawDrawUiManager::AddChatMessage(const std::string& text, rawdraw::ChatRole role) {
    if (chat_renderer_) {
        chat_renderer_->AddMessage(text, role);
        chat_renderer_->MarkFullRefresh();

        if (current_page_ == RawDrawPageId::Chat) {
            RequestActivePageRefresh();
        }
    }
}

void RawDrawUiManager::ClearChat() {
    if (chat_renderer_) {
        chat_renderer_->Clear();
        chat_renderer_->MarkFullRefresh();
    }
}

void RawDrawUiManager::BeginChatStream() {
    if (chat_renderer_) {
        chat_renderer_->BeginStream();
        chat_renderer_->MarkFullRefresh();

        if (current_page_ == RawDrawPageId::Chat) {
            RequestActivePageRefresh();
        }
    }
}

bool RawDrawUiManager::AppendChatText(const char* chunk) {
    if (!chat_renderer_ || !chunk) return false;

    bool appended = chat_renderer_->AppendText(chunk);
    if (appended && current_page_ == RawDrawPageId::Chat) {
        chat_renderer_->MarkFullRefresh();
        RequestActivePageRefresh();
    }
    return appended;
}

void RawDrawUiManager::EndChatStream() {
    if (chat_renderer_) {
        chat_renderer_->EndStream();
        chat_renderer_->MarkFullRefresh();

        if (current_page_ == RawDrawPageId::Chat) {
            RequestActivePageRefresh();
        }
    }
}

void RawDrawUiManager::ShowChatStatus(const std::string& status, rawdraw::ChatRole role) {
    if (chat_renderer_) {
        chat_renderer_->ShowStatus(status, role);
        chat_renderer_->MarkFullRefresh();
        if (current_page_ == RawDrawPageId::Chat) {
            RequestActivePageRefresh();
        }
    }
}

void RawDrawUiManager::HideChatStatus() {
    if (chat_renderer_) {
        chat_renderer_->HideStatus();
        chat_renderer_->MarkFullRefresh();
        if (current_page_ == RawDrawPageId::Chat) {
            RequestActivePageRefresh();
        }
    }
}

void RawDrawUiManager::SetChatListening(bool listening) {
    if (chat_renderer_) {
        chat_renderer_->SetListening(listening);
        chat_renderer_->MarkFullRefresh();

        if (current_page_ == RawDrawPageId::Chat) {
            RequestActivePageRefresh();
        }
    }
}

void RawDrawUiManager::SetChatBottomStatus(const std::string& status) {
    if (chat_renderer_) {
        chat_renderer_->SetBottomStatus(status);
        chat_renderer_->MarkFullRefresh();

        if (current_page_ == RawDrawPageId::Chat) {
            RequestActivePageRefresh();
        }
    }
}

// ============================================================
// Settings page data updates
// ============================================================

void RawDrawUiManager::SetSettingsItems(const std::vector<rawdraw::SettingsItemDef>& items) {
    if (settings_renderer_) {
        settings_renderer_->SetItems(items);
        settings_renderer_->MarkFullRefresh();

        if (current_page_ == RawDrawPageId::Settings) {
            auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
            if (fb) {
                auto* mutex = lcd_->GetMutex();
                if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);

                rawdraw::Clear(fb, width_, height_);
                RenderAll(fb, width_, height_);

                if (mutex) xSemaphoreGive(mutex);

                TriggerRefresh(RefreshIntent::FullColor);
            }
        }
    }
}

void RawDrawUiManager::UpdateSettingsItem(int index, const std::string& value) {
    if (settings_renderer_) {
        settings_renderer_->UpdateItem(index, value);
        settings_renderer_->MarkFullRefresh();
    }
}

void RawDrawUiManager::UpdateSettingsChecked(int index, bool checked) {
    if (settings_renderer_) {
        settings_renderer_->UpdateChecked(index, checked);
        settings_renderer_->MarkFullRefresh();
    }
}

// ============================================================
// WiFi page data updates
// ============================================================

void RawDrawUiManager::UpdateWifiStatus(const rawdraw::WifiStatus& status) {
    if (wifi_renderer_) {
        wifi_renderer_->Update(status);
        wifi_renderer_->MarkFullRefresh();

        // Also update status bar WiFi indicator
        {
            std::lock_guard<std::mutex> lock(ui_state_mutex_);
            status_bar_data_.wifi_connected = (status.state == rawdraw::WifiState::Connected);
            status_bar_data_.server_connected = status.server_connected;
        }

        if (current_page_ == RawDrawPageId::Wifi) {
            auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
            if (fb) {
                auto* mutex = lcd_->GetMutex();
                if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);

                rawdraw::Clear(fb, width_, height_);
                RenderAll(fb, width_, height_);

                if (mutex) xSemaphoreGive(mutex);

                TriggerRefresh(RefreshIntent::FastBwDeferredInteraction);
            }
        }
    }
}

rawdraw::WifiStatus RawDrawUiManager::GetWifiStatus() const {
    if (wifi_renderer_) {
        return wifi_renderer_->GetStatus();
    }
    return {};
}

void RawDrawUiManager::SetWifiBlinking(bool blinking) {
    if (wifi_renderer_) {
        wifi_renderer_->SetBlinking(blinking);
        wifi_renderer_->MarkFullRefresh();
    }
}

// ============================================================
// LifeBar visibility toggle
// ============================================================

void RawDrawUiManager::SetLifeBarVisible(bool visible) {
    if (lifebar_renderer_) {
        lifebar_renderer_->SetVisible(visible);
        lifebar_renderer_->MarkFullRefresh();

        // If currently on the LifeBar page, re-render
        if (current_page_ == RawDrawPageId::LifeBar) {
            auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
            if (fb) {
                auto* mutex = lcd_->GetMutex();
                if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);
                rawdraw::Clear(fb, width_, height_);
                RenderAll(fb, width_, height_);
                if (mutex) xSemaphoreGive(mutex);
                TriggerRefresh(RefreshIntent::FullColor);
            }
        }
    }
}

bool RawDrawUiManager::IsLifeBarVisible() const {
    if (lifebar_renderer_) {
        return lifebar_renderer_->IsVisible();
    }
    return true;
}

// ============================================================
// Clock and voice wakeup integration
// ============================================================

void RawDrawUiManager::VoiceWakeupTick() {
    int64_t now = esp_timer_get_time();
    rawdraw::VoiceWakeupTick(&voice_wakeup_state_, now);
}

void RawDrawUiManager::VoiceWakeupTrigger(bool network_available) {
    if (network_available) {
        rawdraw::VoiceWakeupStartRecording(&voice_wakeup_state_);
    } else {
        rawdraw::VoiceWakeupShowOffline(&voice_wakeup_state_);
    }

    // Render the overlay
    auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
    if (fb) {
        auto* mutex = lcd_->GetMutex();
        if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);

        RenderAll(fb, width_, height_);

        if (mutex) xSemaphoreGive(mutex);

        TriggerRefresh(RefreshIntent::FullColor);
    }
}

void RawDrawUiManager::VoiceWakeupDone() {
    rawdraw::VoiceWakeupDone(&voice_wakeup_state_);

    auto* fb = lcd_ ? lcd_->GetFramebuffer() : nullptr;
    if (fb) {
        auto* mutex = lcd_->GetMutex();
        if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);

        RenderAll(fb, width_, height_);

        if (mutex) xSemaphoreGive(mutex);

        TriggerRefresh(RefreshIntent::FullColor);
    }
}

bool RawDrawUiManager::VoiceWakeupIsActive() const {
    return rawdraw::VoiceWakeupIsVisible(&voice_wakeup_state_);
}

}  // namespace ui
