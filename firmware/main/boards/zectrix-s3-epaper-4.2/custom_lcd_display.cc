#include <stdio.h>
#include <cstring>
#include <algorithm>
#include <type_traits>
#include <vector>

#include <esp_attr.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_rom_crc.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "board.h"
#include "config.h"
#ifdef HAVE_LVGL
#include "esp_lvgl_port.h"
#endif
#include "settings.h"
#include "custom_lcd_display.h"
#include "ssd2683_fast_bw.h"
#include "ssd2683_fast_by_lut.h"
#include "rawdraw/rawdraw.h"
#include "rawdraw/framebuffer.h"
#include "common/sleep_manager.h"

LV_FONT_DECLARE(BUILTIN_TEXT_FONT);
LV_FONT_DECLARE(SourceHanSansSC_Medium_slim);
LV_FONT_DECLARE(font_zectrix_16_1);  // Icon font 16px (IcoMoon)
LV_FONT_DECLARE(font_zectrix_48_1);  // Icon font 48px (IcoMoon)
LV_FONT_DECLARE(weather_icons_16);   // Weather icons 16px (FontAwesome)
LV_FONT_DECLARE(weather_icons_48);   // Weather icons 48px (FontAwesome)

#define TAG "CustomLcdDisplay"
static constexpr uint32_t kDisplayKickMs = 1000;
// BUSY poll periods inside the application's low-power wait window: fast for
// the first second of a wait, slow after that (see read_busy()).
static constexpr uint32_t kLowPowerBusyFastPollMs = 50;
static constexpr uint32_t kLowPowerBusyPollMs = 500;
static constexpr int kFourColorSampleIntervalMs = 12000;
// The 12 s interval above was sized for the 23 s full-color waveform. A fast
// black/yellow refresh takes about 1.3 s, and throttling one by 12 s was what
// made a key press sit for several seconds before anything happened. The
// vendor's own spacing between RAM waveforms is enforced where they run.
static constexpr int kFourColorFastBwSampleIntervalMs = 500;
#if CONFIG_ZECTRIX_EPD_FAST_BW
static constexpr uint32_t kFastBwDeferredIdleFullMs =
    CONFIG_ZECTRIX_EPD_FAST_BW_IDLE_FULL_SECONDS * 1000U;
static constexpr uint32_t kFastBwQualityIdleFullMs =
    CONFIG_ZECTRIX_EPD_FAST_BW_QUALITY_FULL_SECONDS * 1000U;
static constexpr int64_t kFastByMinPeriodUs =
    static_cast<int64_t>(CONFIG_ZECTRIX_EPD_FAST_BY_MIN_PERIOD_MS) * 1000;
// The RAM waveform runs about 0.96 s. The vendor driver rejects anything at or
// above 1 s, because a waveform that long means the controller did not take
// the RAM table and is playing its 12-23 s OTP four-colour one instead. The
// hard limit leaves room for the 10 ms BUSY poll; past it the controller is
// stopped with a reset rather than left to run the wrong waveform.
static constexpr int64_t kFastByExpectedWaveformUs = 1000000;
static constexpr uint32_t kFastByWaveformLimitMs = 1500;
static constexpr uint32_t kFastByBusyAssertMs = 500;
static constexpr uint32_t kFastByControlBusyMs = 10000;
#endif

#ifndef EXAMPLE_LCD_WIDTH
#define EXAMPLE_LCD_WIDTH  400
#endif
#ifndef EXAMPLE_LCD_HEIGHT
#define EXAMPLE_LCD_HEIGHT 300
#endif

#ifdef HAVE_LVGL
#define BYTES_PER_PIXEL (LV_COLOR_FORMAT_GET_SIZE(LV_COLOR_FORMAT_RGB565))
#define BUFF_SIZE (EXAMPLE_LCD_WIDTH * EXAMPLE_LCD_HEIGHT * BYTES_PER_PIXEL)
#endif

#undef ESP_LOGI
#define ESP_LOGI(tag, fmt, ...) ((void)0)

// Full-colour windows run since the last whole-screen colour refresh. A frame
// that wakes for a reminder or a status change and sleeps again would
// otherwise start every count at zero and never reach the whole-screen
// refresh, so the count survives deep sleep. Any other reset forces a
// whole-screen baseline first, which clears it.
struct RetainedColorWindows {
    uint32_t magic;
    uint32_t count;
    uint32_t check;
};
static_assert(std::is_trivially_default_constructible_v<RetainedColorWindows>,
              "a default initializer would overwrite the retained copy on every boot");
RTC_NOINIT_ATTR static RetainedColorWindows s_color_windows;
static constexpr uint32_t kColorWindowsMagic = 0x4E345057;  // "N4PW"
#if CONFIG_ZECTRIX_EPD_FAST_BW
static constexpr uint32_t kColorWindowPercent = CONFIG_ZECTRIX_EPD_COLOR_WINDOW_PERCENT;
static constexpr uint32_t kColorWindowsMax = CONFIG_ZECTRIX_EPD_COLOR_WINDOW_MAX_IN_A_ROW;
#else
static constexpr uint32_t kColorWindowPercent = 0;
static constexpr uint32_t kColorWindowsMax = 1;
#endif

static uint32_t ColorWindowsInARow() {
    const auto &r = s_color_windows;
    return r.magic == kColorWindowsMagic && r.check == (r.count ^ kColorWindowsMagic) ? r.count : 0;
}

static void SetColorWindowsInARow(uint32_t count) {
    s_color_windows = {kColorWindowsMagic, count, count ^ kColorWindowsMagic};
}

// --------------------
// Rect helpers
// --------------------
static inline int rect_area(const Rect &r) {
    return (r.w > 0 && r.h > 0) ? (r.w * r.h) : 0;
}
static inline Rect rect_union(const Rect &a, const Rect &b) {
    if (rect_area(a) == 0) return b;
    if (rect_area(b) == 0) return a;
    int x1 = std::min(a.x, b.x);
    int y1 = std::min(a.y, b.y);
    int x2 = std::max(a.x + a.w, b.x + b.w);
    int y2 = std::max(a.y + a.h, b.y + b.h);
    return { x1, y1, x2 - x1, y2 - y1 };
}
static inline Rect clamp_rect(const Rect &r, int W, int H) {
    int x1 = std::max(0, r.x);
    int y1 = std::max(0, r.y);
    int x2 = std::min(W, r.x + r.w);
    int y2 = std::min(H, r.y + r.h);
    return { x1, y1, x2 - x1, y2 - y1 };
}
static inline Rect align_x8(const Rect &r) {
    Rect out = r;
    int x0 = (out.x / 8) * 8;
    int x1 = ((out.x + out.w + 7) / 8) * 8;
    out.x = x0;
    out.w = x1 - x0;
    return out;
}

// --------------------
// RGB565 -> BW/2bpp helpers
// --------------------
static inline bool rgb565_is_white(uint16_t c, uint8_t thr) {
    uint8_t r5 = (c >> 11) & 0x1F;
    uint8_t g6 = (c >> 5)  & 0x3F;
    uint8_t b5 = (c)       & 0x1F;

    uint8_t R = (uint8_t)((r5 * 255 + 15) / 31);
    uint8_t G = (uint8_t)((g6 * 255 + 31) / 63);
    uint8_t B = (uint8_t)((b5 * 255 + 15) / 31);

    uint16_t y = (uint16_t)((77 * R + 150 * G + 29 * B) >> 8);
    return y >= thr;
}

static inline uint8_t WhiteFillByte() {
    return 0x55;
}

static inline uint8_t Pack2bppRowTo1bppByte(const uint8_t* row_2bpp, int pixel_x) {
    uint8_t out = 0x00;
    for (int bit = 0; bit < 8; ++bit) {
        const int x = pixel_x + bit;
        const uint8_t packed = row_2bpp[x >> 2];
        const uint8_t shift = static_cast<uint8_t>(6 - ((x & 0x03) << 1));
        const uint8_t color = (packed >> shift) & 0x03;
        // 1bpp panel fallback: only WHITE remains white. BLACK, RED and
        // YELLOW become black so semantic emphasis stays visible.
        if (color == rawdraw::WHITE) {
            out |= static_cast<uint8_t>(1U << (7 - bit));
        }
    }
    return out;
}

static inline bool TickDeadlineReached(TickType_t now, TickType_t deadline) {
    return ssd2683_fast_bw::DeadlineReached(static_cast<uint32_t>(now),
                                            static_cast<uint32_t>(deadline));
}

// =======================================================
// LVGL flush callback (async) — only compiled when HAVE_LVGL
// =======================================================
#ifdef HAVE_LVGL
void CustomLcdDisplay::lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *color_p) {
    assert(disp && area && color_p);
    CustomLcdDisplay *driver = (CustomLcdDisplay *)lv_display_get_user_data(disp);
    assert(driver);

    if (driver->dirty_mutex) {
        xSemaphoreTake(driver->dirty_mutex, portMAX_DELAY);
    }
    const uint16_t *src = (const uint16_t *)color_p;

    int x1 = std::max(0, (int)area->x1);
    int y1 = std::max(0, (int)area->y1);
    int x2 = std::min(driver->Width - 1,  (int)area->x2);
    int y2 = std::min(driver->Height - 1, (int)area->y2);

    int w = x2 - x1 + 1;
    int h = y2 - y1 + 1;
    int src_w = (area->x2 - area->x1 + 1);

    //ESP_LOGI(TAG, "[FLUSH] LVGL area: x=%d-%d, y=%d-%d, w=%d, h=%d", x1, x2, y1, y2, w, h);

    // Convert RGB565 -> 2bpp into driver->buffer (current threshold mapping remains black/white)
    for (int yy = 0; yy < h; yy++) {
        int y = y1 + yy;
        const uint16_t *row = src + (yy + (y1 - area->y1)) * src_w + (x1 - area->x1);
        for (int xx = 0; xx < w; xx++) {
            int x = x1 + xx;
            bool white = rgb565_is_white(row[xx], driver->bw_threshold);
            rawdraw::set_pixel(driver->buffer, driver->Width, x, y, white ? rawdraw::WHITE : rawdraw::BLACK);
        }
    }

    // Merge dirty rect + notify refresh task
    Rect r = { x1, y1, w, h };
    r = clamp_rect(align_x8(r), driver->Width, driver->Height);
    if (rect_area(r) > 0) {
        driver->dirty = rect_union(driver->dirty, r);
        driver->pending = true;
        driver->refresh_in_progress = true;
        driver->UpdateDisplayBusyLocked();
        uint32_t kick_ms = kDisplayKickMs;
        if (driver->next_kick_ms_ > 0) {
            kick_ms = driver->next_kick_ms_;
            driver->next_kick_ms_ = 0;
        }
        sm_kick(kick_ms, "display_flush");
        //ESP_LOGI(TAG, "[FLUSH] Aligned rect: x=%d, y=%d, w=%d, h=%d", r.x, r.y, r.w, r.h);
        //ESP_LOGI(TAG, "[FLUSH] Merged dirty: x=%d, y=%d, w=%d, h=%d (area=%d)",
        //         driver->dirty.x, driver->dirty.y, driver->dirty.w, driver->dirty.h,
        //         rect_area(driver->dirty));

        if (driver->refresh_task) {
            xTaskNotifyGive(driver->refresh_task);
        }
    }

    if (driver->dirty_mutex) {
        xSemaphoreGive(driver->dirty_mutex);
    }

    lv_disp_flush_ready(disp);
}
#endif  // HAVE_LVGL

// =======================================================
// ctor/dtor
// =======================================================
CustomLcdDisplay::CustomLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                                   int width, int height, int offset_x, int offset_y,
                                   bool mirror_x, bool mirror_y, bool swap_xy, custom_lcd_spi_t _lcd_spi_data) :
    LcdDisplay(panel_io, panel, width, height),
    lcd_spi_data(_lcd_spi_data),
    Width(width), Height(height),
    panel_type_(static_cast<epd_panel_type_t>(_lcd_spi_data.panel_type)) {

    ESP_LOGI(TAG, "Initialize SPI, panel=%s",
             IsFourColorPanel() ? "4-color SSD2683" : "1bpp black/white");
    spi_port_init();
    spi_gpio_init();

#ifdef HAVE_LVGL
    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority   = 2;
    port_cfg.timer_period_ms = 50;
    lvgl_port_init(&port_cfg);

    lvgl_port_lock(0);
#endif

    buffer = (uint8_t *)heap_caps_malloc(lcd_spi_data.buffer_len, MALLOC_CAP_SPIRAM);
    assert(buffer);
    memset(buffer, WhiteFillByte(), lcd_spi_data.buffer_len);

    prev_buffer = (uint8_t *)heap_caps_malloc(lcd_spi_data.buffer_len, MALLOC_CAP_SPIRAM);
    assert(prev_buffer);
    memset(prev_buffer, WhiteFillByte(), lcd_spi_data.buffer_len);

    // tx_buf: dirty rect snapshot to avoid tearing during flush
    tx_buf = (uint8_t *)heap_caps_malloc(lcd_spi_data.buffer_len, MALLOC_CAP_SPIRAM);
    assert(tx_buf);
    memset(tx_buf, WhiteFillByte(), lcd_spi_data.buffer_len);

    if (IsFourColorPanel()) {
        const size_t mask_bytes = static_cast<size_t>(width) * height / 8;
        fast_by_glass_ = (uint8_t *)heap_caps_calloc(1, lcd_spi_data.buffer_len, MALLOC_CAP_SPIRAM);
        fast_by_state_ = (uint8_t *)heap_caps_calloc(1, mask_bytes, MALLOC_CAP_SPIRAM);
        fast_by_target_ = (uint8_t *)heap_caps_calloc(1, mask_bytes, MALLOC_CAP_SPIRAM);
        assert(fast_by_glass_ && fast_by_state_ && fast_by_target_);
    }

#ifdef HAVE_LVGL
    display_ = lv_display_create(width, height);
    lv_display_set_flush_cb(display_, lvgl_flush_cb);
    lv_display_set_user_data(display_, this);

    uint8_t *buffer_1 = (uint8_t *)heap_caps_malloc(BUFF_SIZE, MALLOC_CAP_SPIRAM);
    assert(buffer_1);
    lv_display_set_buffers(display_, buffer_1, NULL, BUFF_SIZE, LV_DISPLAY_RENDER_MODE_PARTIAL);
#endif

    bw_threshold       = 200;

    // async defaults
    sample_interval_ms = 300;
    last_sample_tick = 0;
    if (IsFourColorPanel()) {
        sample_interval_ms = kFourColorSampleIntervalMs;
#if CONFIG_ZECTRIX_EPD_FAST_BW
        sample_interval_ms = kFourColorFastBwSampleIntervalMs;
#endif
    }

#if CONFIG_ZECTRIX_EPD_4COLOR_BOOT_TEST_PATTERN
    ESP_LOGI(TAG, "EPD boot test pattern");
    EPD_Init();
    EPD_Clear();
    memcpy(prev_buffer, buffer, lcd_spi_data.buffer_len);
    if (IsFourColorPanel()) {
        EPD_DisplayFourColorTestPattern();
    } else {
        EPD_Display();
    }
    prev_buffer_synced = true;
#else
    // Do not erase and refresh the physical panel here. RawDraw renders the
    // real first frame immediately after board construction; letting that be
    // the first waveform removes one ~23 s full-color refresh from every wake.
    ESP_LOGI(TAG, "EPD physical boot refresh deferred until first UI frame");
    prev_buffer_synced = false;
#endif
    if (IsFourColorPanel()) {
        last_sample_tick = xTaskGetTickCount();
    }
    // start async refresh
    dirty_mutex = xSemaphoreCreateMutex();
    assert(dirty_mutex);
    start_refresh_task();

#ifdef HAVE_LVGL
    lvgl_port_unlock();

    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add display");
        return;
    }

    ESP_LOGI(TAG, "ui start");
    SetupUI();
#else
    ESP_LOGI(TAG, "Rawdraw mode: EPD initialized without LVGL");
#endif
}

CustomLcdDisplay::~CustomLcdDisplay() {
    stop_refresh_task();
    if (dirty_mutex) {
        vSemaphoreDelete(dirty_mutex);
        dirty_mutex = nullptr;
    }
    // 如需释放 buffer/prev_buffer/tx_buf 可在此处补充
}

// =======================================================
// Async refresh task
// =======================================================

// 差异分析结果
struct FrameDiffResult {
    size_t diff_bits;                // 差异bit总数
    float diff_ratio;                // 差异比例 (diff_bits / total_bits)
};

// 统一的差异分析函数（仅统计差异字节比例）
static FrameDiffResult analyze_frame_diff(
    const uint8_t* prev_buffer,
    const uint8_t* tx_buf,
    int width,
    int height
) {
    FrameDiffResult result = {};
    result.diff_bits = 0;
    result.diff_ratio = 0.0f;

    if (!prev_buffer || !tx_buf || width <= 0 || height <= 0) {
        return result;
    }

    // RawDraw always keeps a 2bpp semantic framebuffer, including when a
    // 1bpp panel is selected and down-converted before transmission.
    const int bytes_per_row = (width * 2 + 7) >> 3;
    const size_t total_bytes = bytes_per_row * height;
    const size_t total_bits = total_bytes * 8;

    // 逐行扫描，统计差异bit数
    for (int y = 0; y < height; ++y) {
        const uint8_t* prow = prev_buffer + y * bytes_per_row;
        const uint8_t* crow = tx_buf + y * bytes_per_row;
        for (int xb = 0; xb < bytes_per_row; ++xb) {
            uint8_t x = (uint8_t)(prow[xb] ^ crow[xb]);
            if (x != 0) {
                result.diff_bits += (size_t)__builtin_popcount((unsigned)x);
            }
        }
    }

    result.diff_ratio = (total_bits > 0) ? (float)result.diff_bits / (float)total_bits : 0.0f;

    return result;
}

void CustomLcdDisplay::start_refresh_task() {
    if (refresh_task) return;
    xTaskCreatePinnedToCore(refresh_task_entry, "epd_refresh", 4096, this, 3, &refresh_task, 1);
}

void CustomLcdDisplay::stop_refresh_task() {
    if (!refresh_task) return;
    TaskHandle_t t = refresh_task;
    refresh_task = nullptr;
    vTaskDelete(t);
}

void CustomLcdDisplay::UpdateDisplayBusyLocked() {
    const bool busy = pending || urgent_refresh || force_full_refresh_ ||
                      fast_bw_refresh_requested_ || idle_full_refresh_pending_ ||
                      refresh_in_progress;
    refresh_pending_snapshot_.store(busy, std::memory_order_release);
    PublishRecoveryDebtLocked();
    sm_set_busy(SleepBusySrc::Display, busy);
}

void CustomLcdDisplay::PublishRecoveryDebtLocked() {
    full_color_recovery_snapshot_.store(IsFourColorPanel() && fast_bw_since_full_,
                                        std::memory_order_release);
}

bool CustomLcdDisplay::CheckRefreshIdleLocked() {
    const bool busy = pending || urgent_refresh || force_full_refresh_ ||
                      fast_bw_refresh_requested_ || idle_full_refresh_pending_ ||
                      refresh_in_progress;
    if (busy) {
        refresh_busy_seen_ = true;
        return false;
    }
    if (!refresh_busy_seen_) {
        return false;
    }
    refresh_busy_seen_ = false;
    return true;
}

bool CustomLcdDisplay::IsRefreshPending() const {
    return refresh_pending_snapshot_.load(std::memory_order_acquire);
}

bool CustomLcdDisplay::NeedsFullColorRecovery() const {
    return full_color_recovery_snapshot_.load(std::memory_order_acquire);
}

bool CustomLcdDisplay::LockFramebuffer(uint32_t timeout_ms) {
    if (!dirty_mutex) return true;
    return xSemaphoreTake(dirty_mutex, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void CustomLcdDisplay::UnlockFramebuffer() {
    if (dirty_mutex) {
        xSemaphoreGive(dirty_mutex);
    }
}

bool CustomLcdDisplay::FramebufferDiffersFromLastRefresh(uint32_t timeout_ms) {
    if (!LockFramebuffer(timeout_ms)) {
        // The mutex is only held for short bursts (a dirty-rect merge or the
        // 30 KB tx_buf snapshot), never across a waveform, so failing here
        // means the render task is in trouble. Report a difference: one extra
        // full-color refresh is cheap, and the caller stays non-blocking.
        ESP_LOGW(TAG,
                 "[REFRESH] framebuffer compare timed out after %ums; assuming changed",
                 (unsigned)timeout_ms);
        return true;
    }
    const bool differs = !prev_buffer_synced || prev_buffer == nullptr ||
                         buffer == nullptr ||
                         memcmp(buffer, prev_buffer, lcd_spi_data.buffer_len) != 0;
    UnlockFramebuffer();
    return differs;
}

namespace {
// 0 is reserved for "unknown".
uint32_t GlassFrameCrc(const uint8_t* frame, size_t length) {
    const uint32_t crc = esp_rom_crc32_le(0, frame, length);
    return crc != 0 ? crc : 1;
}
}  // namespace

void CustomLcdDisplay::SeedGlassFrameCrc(uint32_t crc) {
    glass_frame_crc_.store(crc, std::memory_order_release);
}

uint32_t CustomLcdDisplay::SettledGlassFrameCrc() const {
    // A fast waveform leaves its black/yellow approximation on the glass; the
    // CRC names the semantic frame, which the glass shows only once the
    // full-colour recovery has run.
    if (full_color_recovery_snapshot_.load(std::memory_order_acquire)) return 0;
    return glass_frame_crc_.load(std::memory_order_acquire);
}

bool CustomLcdDisplay::AdoptFramebufferIfOnGlass(uint32_t timeout_ms) {
    if (!buffer || !prev_buffer) return false;
    if (!LockFramebuffer(timeout_ms)) return false;
    const size_t n = lcd_spi_data.buffer_len;
    bool on_glass = false;
    const bool idle = !pending && !urgent_refresh && !force_full_refresh_ &&
                      !fast_bw_refresh_requested_ && !idle_full_refresh_pending_ &&
                      !refresh_in_progress && !sending_frame_;
    if (idle && prev_buffer_synced) {
        on_glass = memcmp(buffer, prev_buffer, n) == 0;
    } else if (idle) {
        const uint32_t glass = glass_frame_crc_.load(std::memory_order_acquire);
        on_glass = glass != 0 && GlassFrameCrc(buffer, n) == glass;
        if (on_glass) {
            memcpy(prev_buffer, buffer, n);
            prev_buffer_synced = true;
            AdoptGlassFrameAsFastStateLocked(buffer);
        }
    }
    UnlockFramebuffer();
    return on_glass;
}

// Compare the actual completed glass image with the requested image. A pending
// idle colour recovery alone does not hide a menu which is already readable.
bool CustomLcdDisplay::FrameWaitingToStart(int64_t input_us) {
    if (!IsRefreshPending()) return false;
    if (!LockFramebuffer(10)) return false;
    const auto* last = sending_frame_ ? tx_buf : prev_buffer;
    const bool waiting = last_snapshot_us_ < input_us && buffer && ((!sending_frame_ && !prev_buffer_synced) || !last ||
                         memcmp(buffer, last, lcd_spi_data.buffer_len) != 0);
    UnlockFramebuffer();
    return waiting;
}

int64_t CustomLcdDisplay::ColorFrameStartedAt(uint32_t frame) {
    if (!frame || !LockFramebuffer(0)) return 0;
    const auto started = color_clock_.Started(frame);
    UnlockFramebuffer();
    return started;
}

bool CustomLcdDisplay::FrameWasVisibleAt(int64_t release_us) {
    if (!LockFramebuffer(10)) return false;
    const auto n = lcd_spi_data.buffer_len;
    const bool visible = buffer && prev_buffer && prev_buffer_synced && !sending_frame_ &&
                         frame_visible_since_us_ <= release_us && !memcmp(buffer, prev_buffer, n);
    UnlockFramebuffer();
    return visible;
}

void CustomLcdDisplay::CommitWaveformLocked() {
    const auto n = lcd_spi_data.buffer_len;
    frame_visible_since_us_ = esp_timer_get_time();
    memcpy(prev_buffer, tx_buf, n);
    prev_buffer_synced = true;
    glass_frame_crc_.store(GlassFrameCrc(prev_buffer, n), std::memory_order_release);
}

bool CustomLcdDisplay::AllowsInputDuringRefresh() const {
#if CONFIG_ZECTRIX_EPD_FAST_BW
    return IsFourColorPanel();
#else
    return false;
#endif
}

void CustomLcdDisplay::RequestUrgentRefresh() {
#if CONFIG_ZECTRIX_EPD_FAST_BW
    if (IsFourColorPanel()) {
        RequestFastBwRefresh();
        return;
    }
#endif
    if (dirty_mutex) {
        xSemaphoreTake(dirty_mutex, portMAX_DELAY);
    }
    urgent_refresh = true;
    refresh_in_progress = true;
    const uint32_t default_kick_ms = IsFourColorPanel() ? (uint32_t)sample_interval_ms : kDisplayKickMs;
    const uint32_t kick_ms = (next_kick_ms_ > 0) ? next_kick_ms_ : default_kick_ms;
    next_kick_ms_ = 0;
    UpdateDisplayBusyLocked();
    if (dirty_mutex) {
        xSemaphoreGive(dirty_mutex);
    }
    sm_kick(kick_ms, "display_urgent");
    if (refresh_task) {
        xTaskNotifyGive(refresh_task);
    }
}

static const char* RecoveryLabel(ssd2683_fast_bw::RecoveryMode mode) {
    using Mode = ssd2683_fast_bw::RecoveryMode;
    if (mode == Mode::PlannerFocus) return "planner";
    return mode == Mode::DeferredInteraction ? "deferred" : "quality";
}

void CustomLcdDisplay::ArmIdleFullRefreshLocked(
    TickType_t now, ssd2683_fast_bw::RecoveryMode recovery_mode) {
#if CONFIG_ZECTRIX_EPD_FAST_BW
    fast_bw_recovery_mode_ = recovery_mode;
    idle_full_refresh_deadline_ = static_cast<TickType_t>(
        ssd2683_fast_bw::RecoveryDeadlineFromCompletion(
            static_cast<uint32_t>(now), recovery_mode,
            static_cast<uint32_t>(pdMS_TO_TICKS(kFastBwQualityIdleFullMs)),
            static_cast<uint32_t>(pdMS_TO_TICKS(kFastBwDeferredIdleFullMs))));
    // A focused planner frame has its own UI deadline and must be rendered again before recovery.
    idle_full_refresh_armed_ = recovery_mode != ssd2683_fast_bw::RecoveryMode::PlannerFocus;
    idle_full_refresh_pending_ = false;
#else
    (void)now;
    (void)recovery_mode;
#endif
}

void CustomLcdDisplay::CompleteFastBwRefreshLocked(TickType_t completed_at) {
#if CONFIG_ZECTRIX_EPD_FAST_BW
    fast_bw_since_full_ = true;
    PublishRecoveryDebtLocked();
    // RequestFastBwRefresh() tentatively resets the idle clock as soon as the
    // user acts. Rebase it here so a long complete B/W balance waveform does
    // not consume the entire 10/30 s dwell while BUSY is asserted.
    ArmIdleFullRefreshLocked(completed_at, fast_bw_recovery_mode_);
    ESP_LOGI(TAG, "[FULL_COLOR] recovery after FAST_BW: %s",
             idle_full_refresh_armed_ ? "timer armed" : "waiting for planner to settle");
#else
    (void)completed_at;
#endif
}

void CustomLcdDisplay::CompleteFullColorRefreshLocked() {
    fast_bw_since_full_ = false;
    PublishRecoveryDebtLocked();
    // A standard waveform clears every kind of FAST_BW debt. Drop both an
    // armed deadline and a callback that became pending while the controller
    // was busy; a later queued FAST_BW request will establish a fresh one when
    // it actually completes. The caller makes the new frame the fast
    // refresh's starting state (AdoptFullColorFrameAsFastState()).
    idle_full_refresh_armed_ = false;
    idle_full_refresh_pending_ = false;
}

void CustomLcdDisplay::RequestFastBwRefresh(
    ssd2683_fast_bw::RecoveryMode recovery_mode, ssd2683_fast_bw::MenuFrame menu, bool preflash) {
#if !CONFIG_ZECTRIX_EPD_FAST_BW
    RequestUrgentRefresh();
    return;
#else
    if (!IsFourColorPanel()) {
        // Keep the API usable for the alternate monochrome build without
        // arming a color-recovery timer that panel does not need.
        if (dirty_mutex) {
            xSemaphoreTake(dirty_mutex, portMAX_DELAY);
        }
        urgent_refresh = true;
        refresh_in_progress = true;
        UpdateDisplayBusyLocked();
        if (dirty_mutex) {
            xSemaphoreGive(dirty_mutex);
        }
        sm_kick(kDisplayKickMs, "display_fast_bw_fallback");
        if (refresh_task) {
            xTaskNotifyGive(refresh_task);
        }
        return;
    }

    if (dirty_mutex) {
        xSemaphoreTake(dirty_mutex, portMAX_DELAY);
    }
    urgent_refresh = true;
    fast_bw_refresh_requested_ = true;
    if (menu == ssd2683_fast_bw::MenuFrame::Outside) {
        menu_refresh_window_ = {};
    } else {
        menu_refresh_window_.Note(esp_timer_get_time());
    }
    // Sticky until the snapshot: a status update queued behind a page change
    // shares its frame, and must not cancel the preflash that frame needs.
    if (menu == ssd2683_fast_bw::MenuFrame::Entry || preflash) preflash_requested_ = true;
    refresh_in_progress = true;
    ArmIdleFullRefreshLocked(xTaskGetTickCount(), recovery_mode);
    const uint32_t kick_ms = (next_kick_ms_ > 0) ? next_kick_ms_ : kFourColorSampleIntervalMs;
    next_kick_ms_ = 0;
    UpdateDisplayBusyLocked();
    if (dirty_mutex) {
        xSemaphoreGive(dirty_mutex);
    }
    sm_kick(kick_ms, "display_fast_bw");
    if (refresh_task) {
        xTaskNotifyGive(refresh_task);
    }
#endif
}

void CustomLcdDisplay::RequestUrgentFullRefresh() {
    if (dirty_mutex) {
        xSemaphoreTake(dirty_mutex, portMAX_DELAY);
    }
    urgent_refresh = true;
    force_full_refresh_ = true;
    menu_refresh_window_ = {};
    fast_bw_refresh_requested_ = false;
    idle_full_refresh_pending_ = false;
    idle_full_refresh_armed_ = false;
    refresh_in_progress = true;
    const uint32_t default_kick_ms = IsFourColorPanel() ? (uint32_t)sample_interval_ms : kDisplayKickMs;
    const uint32_t kick_ms = (next_kick_ms_ > 0) ? next_kick_ms_ : default_kick_ms;
    next_kick_ms_ = 0;
    UpdateDisplayBusyLocked();
    if (dirty_mutex) {
        xSemaphoreGive(dirty_mutex);
    }
    sm_kick(kick_ms, "display_urgent");
    if (refresh_task) {
        xTaskNotifyGive(refresh_task);
    }
}

void CustomLcdDisplay::SetOnRefreshIdle(std::function<void()> cb) {
    if (dirty_mutex) {
        xSemaphoreTake(dirty_mutex, portMAX_DELAY);
    }
    on_refresh_idle_ = std::move(cb);
    if (dirty_mutex) {
        xSemaphoreGive(dirty_mutex);
    }
}

void CustomLcdDisplay::SetNextKickMs(uint32_t kick_ms) {
    if (dirty_mutex) {
        xSemaphoreTake(dirty_mutex, portMAX_DELAY);
    }
    next_kick_ms_ = kick_ms;
    if (dirty_mutex) {
        xSemaphoreGive(dirty_mutex);
    }
}

void CustomLcdDisplay::refresh_task_entry(void *arg) {
    CustomLcdDisplay *d = (CustomLcdDisplay *)arg;
    d->refresh_task_loop();
}

void CustomLcdDisplay::refresh_task_loop() {
    int partial_since_full = 0;
    int tiny_diff_streak = 0;
    size_t tiny_diff_accum_bits = 0;
    TickType_t tiny_diff_first_tick = 0;

    uint32_t stat_refresh = 0;
    uint32_t stat_full = 0;
    uint32_t stat_partial = 0;
    uint32_t stat_fast_bw = 0;
    uint32_t stat_idle_full = 0;
    uint32_t stat_urgent = 0;
    uint32_t stat_skip_throttle = 0;
    uint32_t stat_skip_nodiff = 0;
    uint32_t stat_skip_redundant_full = 0;
    uint32_t stat_skip_tiny = 0;
    uint32_t stat_tiny_forced = 0;
    TickType_t last_stat_tick = 0;

    const TickType_t kDebounceTicks = IsFourColorPanel() ? pdMS_TO_TICKS(3000) : pdMS_TO_TICKS(50);
    const TickType_t kUrgentDebounceTicks = pdMS_TO_TICKS(30);
    const float kMinDiffBitRatio = 0.001f;  // 0.1%
    const float kForceFullDiffRatio = 0.30f;  // 30%
    const int kTinyMaxStreak = 4;
    const size_t kTinyMaxAccumBits = 64 * 8;
    const TickType_t kTinyMaxHoldTicks = pdMS_TO_TICKS(1200);
    const TickType_t kStatPeriodTicks = pdMS_TO_TICKS(3000);

    auto maybe_log_stats = [&](TickType_t now_tick) {
        if (last_stat_tick == 0) {
            last_stat_tick = now_tick;
            return;
        }
        if ((now_tick - last_stat_tick) >= kStatPeriodTicks) {
            ESP_LOGI(TAG,
                     "[REFRESH] Stat 3s: refresh=%u (full=%u, partial=%u, fast_bw=%u, idle_full=%u, urgent=%u), "
                     "skip(throttle=%u, nodiff=%u, redundant_full=%u, tiny=%u, tiny_forced=%u)",
                     (unsigned)stat_refresh, (unsigned)stat_full, (unsigned)stat_partial,
                     (unsigned)stat_fast_bw, (unsigned)stat_idle_full,
                     (unsigned)stat_urgent, (unsigned)stat_skip_throttle,
                     (unsigned)stat_skip_nodiff, (unsigned)stat_skip_redundant_full,
                     (unsigned)stat_skip_tiny,
                     (unsigned)stat_tiny_forced);
            last_stat_tick = now_tick;
        }
    };

    while (true) {
        bool urgent = false;
        bool force_full = false;
        bool fast_bw = false;
        bool idle_full = false;
        bool preflash = false;
        Rect r = {0, 0, 0, 0};

        xSemaphoreTake(dirty_mutex, portMAX_DELAY);
        const TickType_t now = xTaskGetTickCount();
        TickType_t next_work_wait = portMAX_DELAY;
#if CONFIG_ZECTRIX_EPD_FAST_BW
        if (IsFourColorPanel() && idle_full_refresh_armed_) {
            if (TickDeadlineReached(now, idle_full_refresh_deadline_)) {
                idle_full_refresh_armed_ = false;
                idle_full_refresh_pending_ = fast_bw_since_full_;
            } else {
                next_work_wait = idle_full_refresh_deadline_ - now;
            }
        }
#endif
        if (urgent_refresh) {
            urgent = true;
            urgent_refresh = false;
        }
        if (force_full_refresh_) {
            force_full = true;
            force_full_refresh_ = false;
        }
        if (fast_bw_refresh_requested_) {
            fast_bw = true;
            fast_bw_refresh_requested_ = false;
        }
        if (idle_full_refresh_pending_) {
            idle_full = true;
            idle_full_refresh_pending_ = false;
        }
        if (force_full || idle_full) {
            // An already-due explicit/recovery FULL_COLOR wins this harvest.
            // A later button event can still cancel it before the snapshot or
            // enqueue another FAST_BW update after controller work has begun.
            fast_bw = false;
        }
        if (pending && rect_area(dirty) > 0) {
            r = dirty;
            dirty = {0, 0, 0, 0};
            pending = false;
            ESP_LOGI(TAG, "[REFRESH] Got dirty rect: x=%d, y=%d, w=%d, h=%d, area=%d",
                     r.x, r.y, r.w, r.h, rect_area(r));
        }
        const bool has_work =
            urgent || force_full || idle_full || fast_bw || rect_area(r) > 0;
        if (has_work) {
            refresh_in_progress = true;
        }
        UpdateDisplayBusyLocked();
        (void)CheckRefreshIdleLocked();
        xSemaphoreGive(dirty_mutex);

        // Only an explicit request may start a waveform. This loop used to fall
        // through the throttle below with nothing requested, sit out the 3 s
        // debounce, and refresh whatever the framebuffer differed by from
        // prev_buffer. At boot that is the deferred default page, so every
        // wake ran an unrequested "boot_baseline" full refresh ~3.5 s in --
        // with refresh_in_progress never set, IsRefreshPending() reported
        // idle throughout. A scheduled wake that only synced the clock then
        // committed deep sleep mid-waveform and left the memory-card page
        // half drawn over the photo until the next slideshow wake; a real
        // request arriving during that debounce waited out the 3 s and then
        // ran as a second full refresh.
        if (!has_work) {
            // All dirty producers notify after publishing work. A notification
            // between unlocking and blocking remains pending. The only event
            // with no producer is the fast-waveform colour recovery deadline.
            ulTaskNotifyTake(pdTRUE, next_work_wait);
            continue;
        }

        // Sample work no faster than this interval. ``last_sample_tick`` is
        // also rebased after an actual waveform completes, so background work
        // cannot start back-to-back merely because the preceding waveform was
        // longer than the sampling interval.
        TickType_t min_ticks = pdMS_TO_TICKS(sample_interval_ms);
        // force_full and idle_full must be exempt, exactly as they are in the
        // debounce below. Their pending flags were already consumed into the
        // locals above, so throttling one here discarded it permanently: the
        // recovery refresh was left both unarmed and unpending, and no
        // full-color refresh happened again until the next key press re-armed
        // the timer.
        if (!urgent && !force_full && !idle_full) {
            TickType_t elapsed = (last_sample_tick == 0) ? min_ticks : (now - last_sample_tick);
            if (elapsed < min_ticks) {
                stat_skip_throttle++;
                maybe_log_stats(now);
                // Work was harvested from the shared flags above.  Put it back
                // before waiting; dropping the local request here used to lose
                // its refresh intent and could leave refresh_in_progress stuck
                // true with no notification capable of completing it.
                xSemaphoreTake(dirty_mutex, portMAX_DELAY);
                if (rect_area(r) > 0) {
                    dirty = rect_union(dirty, r);
                    pending = true;
                }
                urgent_refresh = urgent_refresh || urgent;
                force_full_refresh_ = force_full_refresh_ || force_full;
                fast_bw_refresh_requested_ = fast_bw_refresh_requested_ || fast_bw;
                idle_full_refresh_pending_ = idle_full_refresh_pending_ || idle_full;
                refresh_in_progress = false;
                UpdateDisplayBusyLocked();
                xSemaphoreGive(dirty_mutex);
                // Avoid spinning when notifications arrive too frequently.
                TickType_t wait_ticks = min_ticks - elapsed;
                ulTaskNotifyTake(pdTRUE, wait_ticks);
                continue;
            }
        }

        // debounce merge
        TickType_t debounce_ticks = (urgent || force_full || idle_full)
            ? kUrgentDebounceTicks : kDebounceTicks;
        // One blocking delay coalesces the entire burst. A 5 ms wait at the
        // board's 100 Hz tick rate is zero ticks and busy-spins for up to 3 s.
        vTaskDelay(debounce_ticks);
        // Keep the framebuffer live until the panel can take the next image. Rapid
        // menu navigation during the hardware cooldown then costs one update.
        if (fast_bw) WaitForFastBySlot();
        xSemaphoreTake(dirty_mutex, portMAX_DELAY);
        while ((fast_bw || fast_bw_refresh_requested_) && !force_full && !force_full_refresh_) {
            const auto remaining = menu_refresh_window_.deadline - esp_timer_get_time();
            if (remaining <= 0) break;
            const TickType_t ticks = 1 + (remaining - 1) / (portTICK_PERIOD_MS * 1000);
            xSemaphoreGive(dirty_mutex);
            ulTaskNotifyTake(pdTRUE, ticks);
            xSemaphoreTake(dirty_mutex, portMAX_DELAY);
        }
        menu_refresh_window_ = {};
        if (force_full_refresh_) {
            force_full = true;
            fast_bw = idle_full = false;
            force_full_refresh_ = false;
            urgent_refresh = false;
        }
        if (pending && rect_area(dirty) > 0) {
            r = rect_union(r, dirty);
            dirty = {0, 0, 0, 0};
            pending = false;
        }
#if CONFIG_ZECTRIX_EPD_FAST_BW
        // A user operation that lands just as the idle timer expires cancels
        // the not-yet-snapshotted recovery refresh and restarts FAST_BW. Once
        // controller work begins the waveform is intentionally not interrupted.
        if (!force_full && fast_bw_refresh_requested_) {
            idle_full = false;
            fast_bw = true;
            fast_bw_refresh_requested_ = false;
            urgent_refresh = false;
            urgent = true;
        }
#endif
        // The snapshot includes all cursor movements received during the cooldown.
        // A subsequent key can request another frame without erasing this entry intent.
        preflash = preflash_requested_;
        preflash_requested_ = false;
        sending_frame_ = true;
        const auto color_frame = color_clock_.Frame();
        last_snapshot_us_ = esp_timer_get_time();
        memcpy(tx_buf, buffer, lcd_spi_data.buffer_len);
        xSemaphoreGive(dirty_mutex);
        last_sample_tick = xTaskGetTickCount();

        // 统一差异分析：仅统计差异比例
        FrameDiffResult result = analyze_frame_diff(prev_buffer, tx_buf, Width, Height);

        if ((force_full || idle_full) &&
            !ssd2683_fast_bw::FullColorHasWork(
                IsFourColorPanel(), prev_buffer_synced,
                result.diff_bits > 0, fast_bw_since_full_)) {
            ESP_LOGI(TAG,
                     "[FULL_COLOR] skip redundant request: previous refresh already full-color and framebuffer unchanged");
            force_full = false;
            idle_full = false;
            stat_skip_redundant_full++;
        }

        // 快速退出：没有任何变化
        if (result.diff_bits == 0 && !force_full && !idle_full && !preflash) {
            tiny_diff_streak = 0;
            tiny_diff_accum_bits = 0;
            tiny_diff_first_tick = 0;
            stat_skip_nodiff++;
            maybe_log_stats(last_sample_tick);
            bool fire_idle_cb = false;
            xSemaphoreTake(dirty_mutex, portMAX_DELAY);
            // Identical pixels already on native-colour glass need no extra waveform.
            if (prev_buffer_synced && !fast_bw_since_full_) color_clock_.Presented(color_frame, last_snapshot_us_);
            sending_frame_ = false;
            refresh_in_progress = false;
            UpdateDisplayBusyLocked();
            fire_idle_cb = CheckRefreshIdleLocked();
            xSemaphoreGive(dirty_mutex);
            if (fire_idle_cb && on_refresh_idle_) {
                on_refresh_idle_();
            }
            vTaskDelay(1);
            continue;
        }

        // 可选：过滤超小差异（防止抗锯齿/边界振荡导致的无意义刷新）
        // 注意：不立即同步 prev_buffer，避免累计误差；达到阈值后再强制刷新
        if (!urgent && !force_full && !idle_full &&
            result.diff_ratio < kMinDiffBitRatio) {
            if (tiny_diff_streak == 0) {
                tiny_diff_first_tick = last_sample_tick;
            }
            tiny_diff_streak++;
            tiny_diff_accum_bits += result.diff_bits;

            bool force_due = (tiny_diff_streak >= kTinyMaxStreak) ||
                             (tiny_diff_accum_bits >= kTinyMaxAccumBits) ||
                             (last_sample_tick - tiny_diff_first_tick >= kTinyMaxHoldTicks);
            if (!force_due) {
                ESP_LOGI(TAG,
                         "[REFRESH] Diff too small (bits=%.2f%%), "
                         "skip to reduce flicker (streak=%d, accum=%ub)",
                         result.diff_ratio * 100.0f,
                         tiny_diff_streak, (unsigned)tiny_diff_accum_bits);
                stat_skip_tiny++;
                maybe_log_stats(last_sample_tick);
                // Keep the dirty work explicit while accumulating tiny changes.
                // Previously the retry depended on refresh_in_progress staying
                // true after all actual work flags had been consumed, which was
                // both fragile and indistinguishable from a genuine stall.
                xSemaphoreTake(dirty_mutex, portMAX_DELAY);
                if (rect_area(r) > 0) {
                    dirty = rect_union(dirty, r);
                    pending = true;
                }
                urgent_refresh = urgent_refresh || urgent;
                fast_bw_refresh_requested_ = fast_bw_refresh_requested_ || fast_bw;
                sending_frame_ = false;
                refresh_in_progress = false;
                UpdateDisplayBusyLocked();
                xSemaphoreGive(dirty_mutex);
                vTaskDelay(1);
                continue;
            }
            stat_tiny_forced++;
        } else {
            tiny_diff_streak = 0;
            tiny_diff_accum_bits = 0;
            tiny_diff_first_tick = 0;
        }

        const size_t total_bytes = lcd_spi_data.buffer_len;
        const size_t total_bits = total_bytes * 8;
        ESP_LOGI(TAG, "[STRATEGY] Diff analysis: bits=%u/%u (%.2f%%)",
                 (unsigned)result.diff_bits, (unsigned)total_bits, result.diff_ratio * 100.0f);

        // Decide FULL vs PARTIAL. Unknown glass (the first frame of a boot)
        // used to force full colour; an explicit fast request now takes it
        // over with the fast pair instead -- a cold boot or a key that woke
        // the frame is answered in ~6 s, and the idle recovery follows.
        bool should_full = !prev_buffer ||
                           (!prev_buffer_synced && !(IsFourColorPanel() && fast_bw));
        bool fast_bw_promoted = false;
        if (!should_full && (force_full || idle_full)) {
            should_full = true;
        }
        if (!should_full && IsFourColorPanel() && !fast_bw) {
#if CONFIG_ZECTRIX_EPD_FAST_BW
            // The fast_bw flag is consumed at the top of the loop, but that
            // iteration can still bail out before refreshing (no diff yet, or
            // a diff below the tiny-diff threshold) while the framebuffer
            // change arrives one iteration later as a plain dirty rect. Such a
            // refresh used to fall through to the 23 s full-color waveform,
            // which is why interactive updates were still slow. Color recovery
            // is owned by the idle timer, so promote it to FAST_BW instead and
            // re-arm that timer.
            fast_bw = true;
            fast_bw_promoted = true;
            xSemaphoreTake(dirty_mutex, portMAX_DELAY);
            ArmIdleFullRefreshLocked(xTaskGetTickCount(), fast_bw_recovery_mode_);
            xSemaphoreGive(dirty_mutex);
#else
            should_full = true;
#endif
        }
        if (!should_full && !(IsFourColorPanel() && fast_bw) &&
            result.diff_ratio >= kForceFullDiffRatio) {
            should_full = true;
            ESP_LOGI(TAG, "[STRATEGY] diff_ratio>=30%% -> FULL");
        }
        if (!should_full && partial_since_full >= 10) {
            should_full = true;
        }

        stat_refresh++;
        if (urgent) {
            stat_urgent++;
        }

        // esp_timer, not the tick count: tickless idle drops the fraction of
        // a tick on every light-sleep period, and over a 23 s waveform in the
        // low-power window that under-reported it by about two seconds.
        const int64_t refresh_started_us = esp_timer_get_time();
        auto refresh_elapsed_ms = [refresh_started_us]() {
            return static_cast<unsigned>((esp_timer_get_time() - refresh_started_us) / 1000);
        };
        if (should_full) {
            stat_full++;
            if (idle_full) {
                stat_idle_full++;
            }
            const char* full_reason = "strategy";
            if (!prev_buffer_synced || !prev_buffer) {
                full_reason = "boot_baseline";
            } else if (idle_full) {
                full_reason = "fast_bw_idle_recovery";
            } else if (force_full) {
                full_reason = "explicit_request";
            } else if (result.diff_ratio >= kForceFullDiffRatio) {
                full_reason = "large_frame_diff";
            } else if (partial_since_full >= 10) {
                full_reason = "partial_refresh_limit";
            }
            using ssd2683_fast_bw::ColorPlan;
            auto color_plan = ColorPlan::Screen;
            auto window = ssd2683_fast_bw::WholeScreen(Width, Height);
            const uint32_t screen_pixels = static_cast<uint32_t>(Width) * Height;
            const uint32_t windows_in_a_row = ColorWindowsInARow();
#if CONFIG_ZECTRIX_EPD_FAST_BW
            if (IsFourColorPanel() && prev_buffer && prev_buffer_synced) {
                // Outside fast_debt_, fast_by_glass_ is the native colour on
                // the glass, so the debt plus whatever the new frame changes
                // there is all a colour waveform has to cover.
                const bool glass_known = fast_by_cache_valid_.load(std::memory_order_acquire);
                const auto region = glass_known
                    ? ssd2683_fast_bw::WindowUnion(
                          fast_debt_, ssd2683_fast_bw::DiffWindow(fast_by_glass_, tx_buf, Width, Height))
                    : window;
                color_plan = ssd2683_fast_bw::PlanColorRefresh(
                    glass_known, region, screen_pixels, kColorWindowPercent, windows_in_a_row,
                    kColorWindowsMax);
                window = region;
            }
#endif
            const unsigned window_permille =
                static_cast<unsigned>(static_cast<uint64_t>(window.Pixels()) * 1000U / screen_pixels);
            if (color_plan == ColorPlan::Skip) {
                ESP_LOGW(TAG, "[FULL_COLOR] skip reason=%s: the glass already shows the frame in colour",
                         full_reason);
            } else if (color_plan == ColorPlan::Window) {
                ESP_LOGW(TAG, "[FULL_COLOR] start reason=%s window x=%d y=%d w=%d h=%d (%u.%u%%) %u/%u",
                         full_reason, window.x0, window.y0, window.x1 - window.x0 + 1,
                         window.y1 - window.y0 + 1, window_permille / 10, window_permille % 10,
                         static_cast<unsigned>(windows_in_a_row + 1),
                         static_cast<unsigned>(kColorWindowsMax));
                EPD_Init();
                EPD_DisplayWindow(window);
                SetColorWindowsInARow(windows_in_a_row + 1);
            } else {
                ESP_LOGW(TAG, "[FULL_COLOR] start reason=%s screen (changes cover %u.%u%%, windows in a row %u)",
                         full_reason, window_permille / 10, window_permille % 10,
                         static_cast<unsigned>(windows_in_a_row));
                EPD_Init();
                EPD_Display();
                SetColorWindowsInARow(0);
            }

            partial_since_full = 0;
            xSemaphoreTake(dirty_mutex, portMAX_DELAY);
            CommitWaveformLocked();
            CompleteFullColorRefreshLocked();
            color_clock_.Presented(color_frame, refresh_started_us);
            xSemaphoreGive(dirty_mutex);
            AdoptFullColorFrameAsFastState();
            ESP_LOGW(TAG, "[FULL_COLOR] complete in %u ms; fast cache adopted",
                     refresh_elapsed_ms());
        } else if (IsFourColorPanel() && fast_bw) {
            stat_fast_bw++;
            const char *plan = "none";
            uint32_t changed_pixels = 0;
            const bool fast_ok = RunFastByRefresh(&plan, &changed_pixels, preflash);
            if (fast_ok) {
                const TickType_t fast_bw_completed = xTaskGetTickCount();
                xSemaphoreTake(dirty_mutex, portMAX_DELAY);
                CommitWaveformLocked();
                CompleteFastBwRefreshLocked(fast_bw_completed);
                xSemaphoreGive(dirty_mutex);
                // One line per interactive refresh, at WARN like the
                // [FULL_COLOR] lines, because INFO is compiled out here.
                ESP_LOGW(TAG,
                         "[FAST_BY] complete plan=%s changed=%u px waveform=%u ms total=%u ms "
                         "source=%s recovery=%s",
                         plan, static_cast<unsigned>(changed_pixels),
                         static_cast<unsigned>(fast_by_last_waveform_ms_),
                         refresh_elapsed_ms(),
                         fast_bw_promoted ? "promoted_dirty_rect" : "requested",
                         RecoveryLabel(fast_bw_recovery_mode_));
            } else {
                // The glass is in an unknown, possibly half-driven state.
                // Leave prev_buffer alone and put a full-colour refresh in
                // front of everything; as fast debt it cannot be skipped as
                // redundant, and the sleep path sees the debt as well.
                xSemaphoreTake(dirty_mutex, portMAX_DELAY);
                prev_buffer_synced = false;
                glass_frame_crc_.store(0, std::memory_order_release);
                fast_bw_since_full_ = true;
                force_full_refresh_ = true;
                urgent_refresh = true;
                idle_full_refresh_armed_ = false;
                PublishRecoveryDebtLocked();
                xSemaphoreGive(dirty_mutex);
                ESP_LOGE(TAG,
                         "[FAST_BY] failed plan=%s after %u ms; forcing a full-color refresh",
                         plan, refresh_elapsed_ms());
            }
        } else {
            stat_partial++;
            ESP_LOGI(TAG, "[REFRESH] Performing PARTIAL refresh");
            EPD_Init();
            EPD_DisplayPart();
            xSemaphoreTake(dirty_mutex, portMAX_DELAY);
            CommitWaveformLocked();
            xSemaphoreGive(dirty_mutex);
            partial_since_full++;
        }
        // Minimum refresh spacing is measured from the previous waveform's
        // completion. Measuring from its start lets any long waveform consume
        // the whole interval and makes the next background refresh immediate.
        last_sample_tick = xTaskGetTickCount();
        xSemaphoreTake(dirty_mutex, portMAX_DELAY);
        sending_frame_ = false;
        refresh_in_progress = false;
        UpdateDisplayBusyLocked();
        bool fire_idle_cb = CheckRefreshIdleLocked();
        xSemaphoreGive(dirty_mutex);
        if (fire_idle_cb && on_refresh_idle_) {
            on_refresh_idle_();
        }
        tiny_diff_streak = 0;
        tiny_diff_accum_bits = 0;
        tiny_diff_first_tick = 0;
        maybe_log_stats(xTaskGetTickCount());
    }
}

// =======================================================
// GPIO/SPI init
// =======================================================
// ESP-IDF's light-sleep GPIO workaround (ESP_SLEEP_GPIO_RESET_WORKAROUND)
// isolates every pad while the chip light-sleeps: output off, pulls off. For
// the panel lines that means RST and CS float for the length of the waveform
// the controller is still running, and a reset or a stray chip select there
// corrupts the refresh. Keep these pads on their normal configuration; the
// supply pin is already held by the power BSP.
static void KeepPinDrivenInLightSleep(int pin) {
    if (pin >= 0) {
        gpio_sleep_sel_dis(static_cast<gpio_num_t>(pin));
    }
}

void CustomLcdDisplay::spi_gpio_init() {
    int rst  = lcd_spi_data.rst;
    int cs   = lcd_spi_data.cs;
    int dc   = lcd_spi_data.dc;
    int busy = lcd_spi_data.busy;

    // A previous deep-sleep cycle left the panel lines parked and held.
    // Release those per-pin holds before reconfiguring the bus.
    for (int pin : {rst, dc, cs}) gpio_hold_dis(static_cast<gpio_num_t>(pin));
    gpio_config_t gpio_conf = {};
    gpio_conf.intr_type     = GPIO_INTR_DISABLE;
    gpio_conf.mode          = GPIO_MODE_OUTPUT;
    gpio_conf.pin_bit_mask  = (0x1ULL << rst) | (0x1ULL << dc) | (0x1ULL << cs);
    gpio_conf.pull_down_en  = GPIO_PULLDOWN_DISABLE;
    // No internal pull-ups on panel lines: the supply is cut between
    // waveforms, and a pull-up there back-powers the controller through its
    // ESD diodes or, against a line held low, draws ~70 uA all through deep
    // sleep. The lines are driven whenever the panel is powered.
    gpio_conf.pull_up_en    = GPIO_PULLUP_DISABLE;
    ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_config(&gpio_conf));

    // BUSY has no external pull-up; EPD_PowerOn() gives it one while the
    // panel can drive it.
    gpio_conf.mode         = GPIO_MODE_INPUT;
    gpio_conf.pin_bit_mask = (0x1ULL << busy);
    ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_config(&gpio_conf));

    KeepPinDrivenInLightSleep(rst);
    KeepPinDrivenInLightSleep(cs);
    KeepPinDrivenInLightSleep(dc);
    // The supply remains off until a waveform is requested. Park now as
    // well: a wake that draws nothing must not sleep again with MOSI or SCK
    // left to the SPI peripheral's idle level.
    ParkPanelPins();
}

void CustomLcdDisplay::ParkPanelPins() {
    const int mosi = lcd_spi_data.mosi, scl = lcd_spi_data.scl;
    const int pins[] = {lcd_spi_data.rst, lcd_spi_data.dc, lcd_spi_data.cs, mosi, scl};
    for (int pin : pins) gpio_hold_dis(static_cast<gpio_num_t>(pin));
    if (!panel_pins_parked_) {
        // MOSI and SCK leave the SPI peripheral for plain GPIO outputs; an
        // idle SPI line can rest high.
        gpio_config_t park = {};
        park.intr_type    = GPIO_INTR_DISABLE;
        park.mode         = GPIO_MODE_OUTPUT;
        park.pin_bit_mask = (0x1ULL << mosi) | (0x1ULL << scl);
        park.pull_down_en = GPIO_PULLDOWN_DISABLE;
        park.pull_up_en   = GPIO_PULLUP_DISABLE;
        ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_config(&park));
        panel_pins_parked_ = true;
    }
    // Held, so the levels survive light sleep and, with the commit's
    // gpio_deep_sleep_hold_en(), deep sleep.
    for (int pin : pins) {
        gpio_set_level(static_cast<gpio_num_t>(pin), 0);
        gpio_hold_en(static_cast<gpio_num_t>(pin));
    }
    gpio_pullup_dis(static_cast<gpio_num_t>(lcd_spi_data.busy));
}

void CustomLcdDisplay::ReleasePanelPins() {
    for (int pin : {lcd_spi_data.rst, lcd_spi_data.dc, lcd_spi_data.cs, lcd_spi_data.mosi, lcd_spi_data.scl})
        gpio_hold_dis(static_cast<gpio_num_t>(pin));
    if (panel_pins_parked_) {
        spi_port_init();  // Frees and re-creates the bus, routing MOSI/SCK back.
        panel_pins_parked_ = false;
    }
}

void CustomLcdDisplay::spi_port_init() {
    int              mosi     = lcd_spi_data.mosi;
    int              scl      = lcd_spi_data.scl;
    int              spi_host = lcd_spi_data.spi_host;

    if (spi && spi_bus_inited) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(spi_bus_remove_device(spi));
        spi = nullptr;
    }
    if (spi_bus_inited) {
        esp_err_t free_ret = spi_bus_free((spi_host_device_t)spi_host);
        if (free_ret != ESP_OK && free_ret != ESP_ERR_INVALID_STATE) {
            ESP_ERROR_CHECK(free_ret);
        }
        spi_bus_inited = false;
    }

    spi_bus_config_t buscfg = {};
    buscfg.miso_io_num      = -1;
    buscfg.mosi_io_num      = mosi;
    buscfg.sclk_io_num      = scl;
    buscfg.quadwp_io_num    = -1;
    buscfg.quadhd_io_num    = -1;
    buscfg.max_transfer_sz  = lcd_spi_data.buffer_len;

    spi_device_interface_config_t devcfg = {};
    devcfg.spics_io_num                  = -1;
    devcfg.clock_speed_hz                = 40 * 1000 * 1000;
    devcfg.mode                          = 0;
    devcfg.queue_size                    = 7;

    ESP_ERROR_CHECK(spi_bus_initialize((spi_host_device_t)spi_host, &buscfg, SPI_DMA_CH_AUTO));
    ESP_ERROR_CHECK(spi_bus_add_device((spi_host_device_t)spi_host, &devcfg, &spi));
    spi_bus_inited = true;
    KeepPinDrivenInLightSleep(mosi);
    KeepPinDrivenInLightSleep(scl);
}

void CustomLcdDisplay::spi_port_rx_init() {
    int              miso     = lcd_spi_data.mosi;
    int              scl      = lcd_spi_data.scl;
    int              spi_host = lcd_spi_data.spi_host;

    if (spi && spi_bus_inited) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(spi_bus_remove_device(spi));
        spi = nullptr;
    }
    if (spi_bus_inited) {
        esp_err_t free_ret = spi_bus_free((spi_host_device_t)spi_host);
        if (free_ret != ESP_OK && free_ret != ESP_ERR_INVALID_STATE) {
            ESP_ERROR_CHECK(free_ret);
        }
        spi_bus_inited = false;
    }

    spi_bus_config_t buscfg = {};
    buscfg.miso_io_num      = miso;
    buscfg.mosi_io_num      = -1;
    buscfg.sclk_io_num      = scl;
    buscfg.quadwp_io_num    = -1;
    buscfg.quadhd_io_num    = -1;
    buscfg.max_transfer_sz  = lcd_spi_data.buffer_len;

    spi_device_interface_config_t devcfg = {};
    devcfg.spics_io_num                  = -1;
    // Reads are far slower than writes on this controller. The first MTP dump
    // taken at 8 MHz came back as recognisable data corrupted by bit slips
    // (the same byte sequence repeated with flipped bits and a byte-phase
    // shift), so the read clock is now a separate, much lower setting.
    devcfg.clock_speed_hz                = CONFIG_ZECTRIX_EPD_READ_CLOCK_HZ;
    devcfg.mode                          = 0;
    devcfg.queue_size                    = 7;

    ESP_ERROR_CHECK(spi_bus_initialize((spi_host_device_t)spi_host, &buscfg, SPI_DMA_CH_AUTO));
    ESP_ERROR_CHECK(spi_bus_add_device((spi_host_device_t)spi_host, &devcfg, &spi));
    spi_bus_inited = true;
}

void CustomLcdDisplay::read_busy() {
    int busy = lcd_spi_data.busy;
    const TickType_t start = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(IsFourColorPanel() ? 120000 : 30000);
    TickType_t last_log = start;

    while (gpio_get_level((gpio_num_t)busy) == 0) {
        const TickType_t now = xTaskGetTickCount();
        if ((now - last_log) >= pdMS_TO_TICKS(5000)) {
            ESP_LOGW(TAG, "EPD busy wait: %u ms", (unsigned)((now - start) * portTICK_PERIOD_MS));
            last_log = now;
        }
        if ((now - start) >= timeout) {
            ESP_LOGE(TAG, "EPD busy timeout after %u ms, continuing",
                     (unsigned)((now - start) * portTICK_PERIOD_MS));
            break;
        }
        // One tick, not pdMS_TO_TICKS of something below the tick period.
        // FREERTOS_HZ is 100 here, so pdMS_TO_TICKS(5) rounds to 0 and
        // vTaskDelay(0) returns without yielding, turning this into a busy
        // spin that starved IDLE and tripped the task watchdog.
        //
        // In the low-power window a 10 ms poll would keep the chip awake for
        // the whole ~23 s waveform: auto light sleep needs every task blocked
        // for at least FREERTOS_IDLE_TIME_BEFORE_SLEEP ticks. The short busy
        // phases (reset, power on, power off) still get a fast poll so each is
        // not stretched to half a second; noticing the end of the waveform up
        // to one slow poll late costs nothing.
        TickType_t poll = 1;
        if (low_power_busy_wait_.load(std::memory_order_acquire)) {
            poll = pdMS_TO_TICKS((now - start) < pdMS_TO_TICKS(1000)
                                     ? kLowPowerBusyFastPollMs
                                     : kLowPowerBusyPollMs);
        }
        vTaskDelay(poll);
    }
}

bool CustomLcdDisplay::read_busy_until(uint32_t timeout_ms) {
    const int busy = lcd_spi_data.busy;
    // esp_timer, not ticks: tickless idle runs the tick count slow across
    // light-sleep periods, which would stretch the limit.
    const int64_t start_us = esp_timer_get_time();
    const int64_t limit_us = static_cast<int64_t>(timeout_ms) * 1000;

    while (gpio_get_level((gpio_num_t)busy) == 0) {
        const int64_t elapsed_us = esp_timer_get_time() - start_us;
        if (elapsed_us >= limit_us) {
            return false;
        }
        // Same policy as read_busy(): one tick normally, and inside the
        // low-power window a poll long enough for auto light sleep.
        TickType_t poll = 1;
        if (low_power_busy_wait_.load(std::memory_order_acquire)) {
            poll = pdMS_TO_TICKS(elapsed_us < 1000000 ? kLowPowerBusyFastPollMs
                                                      : kLowPowerBusyPollMs);
        }
        vTaskDelay(poll);
    }
    return true;
}

// =======================================================
// SPI wrappers
// =======================================================
void CustomLcdDisplay::SPI_SendByte(uint8_t data) {
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length    = 8;
    t.tx_buffer = &data;
    esp_err_t ret = spi_device_polling_transmit(spi, &t);
    assert(ret == ESP_OK);
}

uint8_t CustomLcdDisplay::SPI_RecvByte() {
    uint8_t rx = 0;

    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length    = 8;        // 接收 8 bit
    t.rx_buffer = &rx;     // 只接收，不发送

    esp_err_t ret = spi_device_polling_transmit(spi, &t);
    assert(ret == ESP_OK);

    return rx;
}


uint8_t CustomLcdDisplay::EPD_RecvData() {
    unsigned char data = 0;
    spi_port_rx_init();
    set_dc_1();
    set_cs_0();
    data = SPI_RecvByte();
    set_cs_1();
    spi_port_init();

    return data;
}

void CustomLcdDisplay::EPD_ReadBytes(uint8_t *buf, size_t len) {
    if (buf == nullptr || len == 0) {
        return;
    }

    // Note4C uses the SSD2683 SDIN pin bidirectionally. Switch the ESP32 SPI
    // bus to input only after the read command has been latched, then keep CS
    // asserted for the complete sequential response.
    spi_port_rx_init();
    set_dc_1();
    set_cs_0();
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = 8 * len;
    t.rx_buffer = buf;
    esp_err_t ret = spi_device_polling_transmit(spi, &t);
    set_cs_1();
    assert(ret == ESP_OK);
    spi_port_init();
}

void CustomLcdDisplay::EPD_SendData(uint8_t data) {
    set_dc_1();
    set_cs_0();
    SPI_SendByte(data);
    set_cs_1();
}

void CustomLcdDisplay::EPD_SendCommand(uint8_t command) {
    set_dc_0();
    set_cs_0();
    SPI_SendByte(command);
    set_cs_1();
}

void CustomLcdDisplay::writeBytes(uint8_t *buf, int len) {
    set_dc_1();
    set_cs_0();
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length    = 8 * len;
    t.tx_buffer = buf;
    esp_err_t ret = spi_device_polling_transmit(spi, &t);
    assert(ret == ESP_OK);
    set_cs_1();
}

void CustomLcdDisplay::writeBytes(const uint8_t *buf, int len) {
    set_dc_1();
    set_cs_0();
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length    = 8 * len;
    t.tx_buffer = buf;
    esp_err_t ret = spi_device_polling_transmit(spi, &t);
    assert(ret == ESP_OK);
    set_cs_1();
}

void CustomLcdDisplay::EPD_TurnOnDisplay() {
    EPD_SendCommand(0x04); //power on
    read_busy();
    if (IsFourColorPanel()) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    EPD_SendCommand(0x12);  // Display Refresh
    EPD_SendData(0x00);                
    if (IsFourColorPanel()) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    read_busy(); 

    EPD_SendCommand(0x02);  // Power OFF
    EPD_SendData(0x00);                  
    read_busy(); 
    if (IsFourColorPanel()) {
        vTaskDelay(pdMS_TO_TICKS(20));
        EPD_SendCommand(0x07);  // Deep sleep, same as vendor enterdeepsleep()
        EPD_SendData(0xA5);
    }
    EPD_PowerOff();
}


void CustomLcdDisplay::EPD_PowerOn() {
    ReleasePanelPins();
    gpio_hold_dis((gpio_num_t)lcd_spi_data.power);
    gpio_set_level((gpio_num_t)lcd_spi_data.power, 1);
    gpio_hold_en((gpio_num_t)lcd_spi_data.power);
    gpio_pullup_en(static_cast<gpio_num_t>(lcd_spi_data.busy));
    // Idle bus levels once the controller is supplied. Reset stays asserted
    // until the init sequence pulses it.
    set_cs_1();
    set_dc_1();
}

void CustomLcdDisplay::EPD_PowerOff(){
    // Drive every line low before cutting 3V3_EPD, so nothing feeds the
    // unpowered controller.
    ParkPanelPins();
    gpio_hold_dis((gpio_num_t)lcd_spi_data.power);
    gpio_set_level((gpio_num_t)lcd_spi_data.power, 0);
    gpio_hold_en((gpio_num_t)lcd_spi_data.power);
    
}

// =======================================================
// Init
// =======================================================
void CustomLcdDisplay::EPD_Init() {
    EPD_PowerOn();
    vTaskDelay(pdMS_TO_TICKS(10));
    set_rst_1();
    vTaskDelay(pdMS_TO_TICKS(10));
    set_rst_0();
    vTaskDelay(pdMS_TO_TICKS(20));
    set_rst_1();
    vTaskDelay(pdMS_TO_TICKS(10));

    read_busy();

    if (IsFourColorPanel()) {
        EPD_SendCommand(0xE9);
        EPD_SendData(0x01);
        return;
    }

    //ssd2683 init for otp
    EPD_SendCommand(0x00);
    EPD_SendData(0x2F);
    EPD_SendData(0x2E);

    EPD_SendCommand(0xE9);
    EPD_SendData(0x01);
    read_busy();
}

void CustomLcdDisplay::BuildFastByMask(const uint8_t *semantic, uint8_t *mask) const {
    const size_t mask_bytes = static_cast<size_t>(Width) * Height / 8;
    for (size_t i = 0; i < mask_bytes; ++i) {
        mask[i] = static_cast<uint8_t>(
            ssd2683_fast_bw::SemanticByteToBlackNibble(semantic[i * 2]) |
            (ssd2683_fast_bw::SemanticByteToBlackNibble(semantic[i * 2 + 1]) >> 4));
    }
}

bool CustomLcdDisplay::EPD_InitFastBy() {
#if !CONFIG_ZECTRIX_EPD_FAST_BW
    return false;
#else
    // Register sequence of the vendor epaper_refresh_demo Init(lut). PSR
    // B[7] (LUT_EN) makes the controller take the waveform written with 0x20
    // instead of auto-loading its OTP one; 0x20 is absent from the public
    // SSD2683 Rev 0.20 command table but is what the vendor driver uses. The
    // table goes to volatile controller RAM only: a reset or a power cut
    // forgets it, so it is reloaded before every waveform, and the MTP
    // programming commands (0x90/0x91/0xA2) are never issued.
    const uint8_t *lut = ssd2683_fast_by::kLut;
    EPD_PowerOn();
    vTaskDelay(pdMS_TO_TICKS(20));
    set_rst_0();
    vTaskDelay(pdMS_TO_TICKS(20));
    set_rst_1();
    vTaskDelay(pdMS_TO_TICKS(100));
    if (!read_busy_until(kFastByControlBusyMs)) {
        ESP_LOGE(TAG, "[FAST_BY] controller did not leave reset");
        return false;
    }

    EPD_SendCommand(0x00);  // PSR: LUT_EN=1, waveform from RAM
    EPD_SendData(0x2F);
    EPD_SendData(0xA9);
    EPD_SendCommand(0x01);  // PWR: VCOM calibration carried by the table
    EPD_SendData(0x07);
    for (int i = 0; i < 5; ++i) {
        EPD_SendData(lut[i]);
    }
    EPD_SendCommand(0x30);  // PLL
    EPD_SendData(lut[6]);
    EPD_SendCommand(0x82);  // VDCS
    EPD_SendData(lut[5]);
    EPD_SendCommand(0x06);  // BTST
    EPD_SendData(0x0F);
    EPD_SendData(0x8B);
    EPD_SendData(0x9C);
    EPD_SendData(0xA5);
    EPD_SendCommand(0xE7);
    EPD_SendData(0xA5);
    EPD_SendCommand(0x50);  // CDI: floating border in black/yellow mode
    EPD_SendData(0x97);
    EPD_SendCommand(0x61);  // TRES: 400x300
    EPD_SendData(static_cast<uint8_t>((Width >> 8) & 0x03));
    EPD_SendData(static_cast<uint8_t>(Width & 0xFF));
    EPD_SendData(static_cast<uint8_t>((Height >> 8) & 0x03));
    EPD_SendData(static_cast<uint8_t>(Height & 0xFF));
    EPD_SendCommand(0x62);
    EPD_SendData(0x62);
    EPD_SendData(0x51);
    EPD_SendCommand(0x65);  // GSST
    EPD_SendData(0x00);
    EPD_SendData(0x00);
    EPD_SendData(0x00);
    EPD_SendData(0x00);
    EPD_SendCommand(0xE9);
    EPD_SendData(0x01);
    EPD_SendCommand(0x20);  // RAM waveform, header included
    writeBytes(lut, static_cast<int>(sizeof(ssd2683_fast_by::kLut)));
    return true;
#endif
}

void CustomLcdDisplay::EPD_AbortFastBy() {
    // POF is queued behind a running refresh, so it cannot stop one. Reset
    // stops the driver where it stands; it stays asserted while the supply is
    // off so nothing is driven into an unpowered chip. Both init paths power
    // up and pulse reset themselves.
    set_rst_0();
    vTaskDelay(pdMS_TO_TICKS(20));
    EPD_PowerOff();
}

// The controller requires the same minimum spacing for both halves of an inverse/restore pair.
void CustomLcdDisplay::WaitForFastBySlot() {
#if CONFIG_ZECTRIX_EPD_FAST_BW
    if (fast_by_last_start_us_ != 0) {
        const int64_t wait_us =
            kFastByMinPeriodUs - (esp_timer_get_time() - fast_by_last_start_us_);
        if (wait_us > 0) {
            const TickType_t ticks = pdMS_TO_TICKS((wait_us + 999) / 1000);
            vTaskDelay(ticks > 0 ? ticks : 1);
        }
    }
#endif
}

bool CustomLcdDisplay::EPD_RunFastByWaveform(const uint8_t *old_mask, const uint8_t *new_mask,
                                             const char *step) {
#if !CONFIG_ZECTRIX_EPD_FAST_BW
    (void)old_mask;
    (void)new_mask;
    (void)step;
    return false;
#else
    WaitForFastBySlot();
    fast_by_last_start_us_ = esp_timer_get_time();

    if (!EPD_InitFastBy()) {
        EPD_AbortFastBy();
        return false;
    }

    const int mask_row_bytes = Width / 8;
    const int frame_row_bytes = (Width * 2 + 7) >> 3;
    std::vector<uint8_t> line(frame_row_bytes);
    EPD_SendCommand(0x10);  // DTM: one transition code per pixel
    for (int y = 0; y < Height; ++y) {
        const uint8_t *old_row = old_mask + y * mask_row_bytes;
        const uint8_t *new_row = new_mask + y * mask_row_bytes;
        for (int xb = 0; xb < mask_row_bytes; ++xb) {
            const uint8_t old_bits = old_row[xb];
            const uint8_t new_bits = new_row[xb];
            line[xb * 2] = ssd2683_fast_bw::EncodeTransitionByte(
                old_bits & 0xF0, new_bits & 0xF0);
            line[xb * 2 + 1] = ssd2683_fast_bw::EncodeTransitionByte(
                static_cast<uint8_t>(old_bits << 4), static_cast<uint8_t>(new_bits << 4));
        }
        writeBytes(line.data(), frame_row_bytes);
        if ((y % 100) == 99) {
            vTaskDelay(1);
        }
    }

    const uint16_t x1 = static_cast<uint16_t>(Width - 1);
    const uint16_t y1 = static_cast<uint16_t>(Height - 1);
    EPD_SendCommand(0x83);  // PTLW: full-screen window, as the vendor driver
    EPD_SendData(0x00);
    EPD_SendData(0x00);
    EPD_SendData(static_cast<uint8_t>(x1 >> 8));
    EPD_SendData(static_cast<uint8_t>(x1 & 0xFF));
    EPD_SendData(0x00);
    EPD_SendData(0x00);
    EPD_SendData(static_cast<uint8_t>(y1 >> 8));
    EPD_SendData(static_cast<uint8_t>(y1 & 0xFF));
    EPD_SendData(0x01);

    EPD_SendCommand(0x04);  // PON
    vTaskDelay(pdMS_TO_TICKS(10));
    if (!read_busy_until(kFastByControlBusyMs)) {
        ESP_LOGE(TAG, "[FAST_BY] %s: power-on timed out", step);
        EPD_AbortFastBy();
        return false;
    }

    EPD_SendCommand(0x12);  // DRF
    EPD_SendData(0x00);
    const int64_t waveform_started = esp_timer_get_time();
    // BUSY must assert before it can mean "done"; the vendor driver checks
    // both edges. The waveform holds it low for ~1 s, so a tick poll cannot
    // miss the assertion.
    while (gpio_get_level(static_cast<gpio_num_t>(lcd_spi_data.busy)) != 0) {
        if (esp_timer_get_time() - waveform_started > kFastByBusyAssertMs * 1000LL) {
            ESP_LOGE(TAG, "[FAST_BY] %s: BUSY never asserted", step);
            EPD_AbortFastBy();
            return false;
        }
        vTaskDelay(1);
    }
    if (!read_busy_until(kFastByWaveformLimitMs)) {
        ESP_LOGE(TAG, "[FAST_BY] %s: waveform exceeded %u ms; RAM table not taken?",
                 step, static_cast<unsigned>(kFastByWaveformLimitMs));
        EPD_AbortFastBy();
        return false;
    }
    const int64_t waveform_us = esp_timer_get_time() - waveform_started;
    if (waveform_us >= kFastByExpectedWaveformUs) {
        ESP_LOGW(TAG, "[FAST_BY] %s: waveform took %u ms, expected about 960",
                 step, static_cast<unsigned>(waveform_us / 1000));
    }

    EPD_SendCommand(0x02);  // POF
    EPD_SendData(0x00);
    vTaskDelay(pdMS_TO_TICKS(20));
    if (!read_busy_until(kFastByControlBusyMs)) {
        ESP_LOGE(TAG, "[FAST_BY] %s: power-off timed out", step);
        EPD_AbortFastBy();
        return false;
    }
    EPD_SendCommand(0x07);  // DSLP
    EPD_SendData(0xA5);
    vTaskDelay(pdMS_TO_TICKS(20));
    EPD_PowerOff();

    fast_by_last_waveform_ms_ = static_cast<uint32_t>(waveform_us / 1000);
    return true;
#endif
}

void CustomLcdDisplay::AdoptFullColorFrameAsFastState() {
#if CONFIG_ZECTRIX_EPD_FAST_BW
    if (!IsFourColorPanel()) return;
    // The glass now shows exactly this frame, in all four colours. The next
    // fast update plans every pixel from it (PlanFastByPixel): what does not
    // change holds -- natively drawn white, red and the deeper native yellow
    // included -- so a small update after a full-colour refresh is one
    // waveform over the changed pixels, never a takeover of the whole frame.
    memcpy(fast_by_glass_, tx_buf, lcd_spi_data.buffer_len);
    fast_debt_ = {};
    fast_by_singles_since_pair_ = 0;
    fast_by_cache_valid_.store(true, std::memory_order_release);
#endif
}

void CustomLcdDisplay::AdoptGlassFrameAsFastStateLocked(const uint8_t* frame) {
#if CONFIG_ZECTRIX_EPD_FAST_BW
    if (!IsFourColorPanel() || !frame || !fast_by_glass_) return;
    // A deep-sleep wake whose rebuilt frame matches the CRC the commit left:
    // that CRC is recorded only with no fast debt, so the glass shows exactly
    // this frame in native colour. Without this, the first fast update of
    // every wake was a ~5.5 s takeover pair for unknown glass, where a
    // differential single over the changed pixels takes ~1.5 s.
    memcpy(fast_by_glass_, frame, lcd_spi_data.buffer_len);
    fast_debt_ = {};
    fast_by_singles_since_pair_ = 0;
    fast_by_cache_valid_.store(true, std::memory_order_release);
    ESP_LOGW(TAG, "[FAST_BY] retained frame is on glass; fast cache adopted");
#else
    (void)frame;
#endif
}

bool CustomLcdDisplay::RunFastByRefresh(const char **plan_name, uint32_t *changed_pixels, bool preflash_requested) {
#if !CONFIG_ZECTRIX_EPD_FAST_BW
    *plan_name = "disabled";
    *changed_pixels = 0;
    return false;
#else
    const size_t mask_bytes = static_cast<size_t>(Width) * Height / 8;
    BuildFastByMask(tx_buf, fast_by_target_);
    const bool cache_valid = fast_by_cache_valid_.load(std::memory_order_acquire);
    uint32_t changed = 0;
    uint8_t glass_colors = 0;
    if (cache_valid) {
        // Old labels for a single waveform, pixel by pixel from the exact
        // glass colour. Eight pixels per mask byte, four per semantic byte.
        for (size_t i = 0; i < mask_bytes; ++i) {
            uint8_t old_bits = 0;
            for (int half = 0; half < 2; ++half) {
                const uint8_t glass = fast_by_glass_[i * 2 + half];
                glass_colors |= glass;
                const uint8_t next = tx_buf[i * 2 + half];
                for (int px = 0; px < 4; ++px) {
                    const int shift = 6 - px * 2;
                    const auto step = ssd2683_fast_bw::PlanFastByPixel(
                        static_cast<uint8_t>((glass >> shift) & 0x03),
                        static_cast<uint8_t>((next >> shift) & 0x03));
                    if (step.old_black) {
                        old_bits |= static_cast<uint8_t>(0x80U >> (half * 4 + px));
                    }
                    changed += step.driven ? 1U : 0U;
                }
            }
            fast_by_state_[i] = old_bits;
        }
    } else {
        // Unknown glass (boot, or a failed waveform): the pair below drives
        // every pixel, so the labels only have to be a consistent guess. The
        // last requested frame is the best one there is.
        BuildFastByMask(prev_buffer, fast_by_state_);
        changed = static_cast<uint32_t>(Width) * Height;
    }
    *changed_pixels = changed;
    fast_by_last_waveform_ms_ = 0;

    // The low bit of each 2bpp pixel identifies native red or white. A normal
    // single waveform holds unchanged pixels, including lettering in those
    // inks: after a page change the old page's white paper and red marks stay
    // native around the new page's fast yellow and black, and the old text
    // shows as pale fast yellow on white. A frame identical to the glass needs
    // nothing at all.
    const bool preflash = changed > 0 &&
                          ssd2683_fast_bw::NeedsPreflash(preflash_requested, cache_valid, glass_colors);
    const auto plan = preflash ? ssd2683_fast_bw::FastByPlan::InverseRestore : ssd2683_fast_bw::PlanFastByUpdate(
        cache_valid, changed, static_cast<uint32_t>(Width) * Height,
        CONFIG_ZECTRIX_EPD_FAST_BY_PAGE_CHANGE_PERCENT,
        fast_by_singles_since_pair_, CONFIG_ZECTRIX_EPD_FAST_BY_CLEANUP_INTERVAL);
    if (plan == ssd2683_fast_bw::FastByPlan::InverseRestore && cache_valid) {
        // A pair starts from the black/yellow reduction of the glass, like
        // the vendor driver's.
        BuildFastByMask(fast_by_glass_, fast_by_state_);
    }
    // Colour debt: a single drives or holds only pixels whose glass colour
    // differs from the frame, and each of them is left in black/yellow --
    // including a native yellow held under new white. A pair drives them all.
    if (plan == ssd2683_fast_bw::FastByPlan::InverseRestore) {
        fast_debt_ = ssd2683_fast_bw::WholeScreen(Width, Height);
    } else {
        fast_debt_ = ssd2683_fast_bw::WindowUnion(
            fast_debt_, ssd2683_fast_bw::DiffWindow(fast_by_glass_, tx_buf, Width, Height));
    }
    bool ok = true;
    bool glass_is_target = false;
    switch (plan) {
        case ssd2683_fast_bw::FastByPlan::Skip:
            *plan_name = "skip";
            break;
        case ssd2683_fast_bw::FastByPlan::Single:
            *plan_name = "single";
            ok = EPD_RunFastByWaveform(fast_by_state_, fast_by_target_, "single");
            if (ok) {
                fast_by_singles_since_pair_++;
                // Driven pixels now show their fast colour; held ones keep
                // whatever they had.
                for (size_t i = 0; i < lcd_spi_data.buffer_len; ++i) {
                    const uint8_t glass = fast_by_glass_[i];
                    const uint8_t next = tx_buf[i];
                    uint8_t after = 0;
                    for (int px = 0; px < 4; ++px) {
                        const int shift = 6 - px * 2;
                        after |= static_cast<uint8_t>(
                            ssd2683_fast_bw::PlanFastByPixel(
                                static_cast<uint8_t>((glass >> shift) & 0x03),
                                static_cast<uint8_t>((next >> shift) & 0x03))
                                .glass_after << shift);
                    }
                    fast_by_glass_[i] = after;
                }
            }
            break;
        case ssd2683_fast_bw::FastByPlan::InverseRestore:
            *plan_name = preflash ? "preflash" : (cache_valid ? "inverse_restore" : "takeover_pair");
            // fast_by_target_ is reused as the inverted frame, then rebuilt.
            for (size_t i = 0; i < mask_bytes; ++i) {
                fast_by_target_[i] = static_cast<uint8_t>(~fast_by_target_[i]);
            }
            ok = EPD_RunFastByWaveform(fast_by_state_, fast_by_target_, "inverse");
            if (ok) {
                memcpy(fast_by_state_, fast_by_target_, mask_bytes);
                BuildFastByMask(tx_buf, fast_by_target_);
                ok = EPD_RunFastByWaveform(fast_by_state_, fast_by_target_, "restore");
            }
            if (ok) {
                fast_by_singles_since_pair_ = 0;
                glass_is_target = true;
            }
            break;
    }
    if (glass_is_target) {
        // Every pixel has been driven: the glass is the black/yellow
        // reduction of the frame.
        for (size_t i = 0; i < mask_bytes; ++i) {
            const uint8_t mask = fast_by_target_[i];
            for (int half = 0; half < 2; ++half) {
                uint8_t packed = 0;
                for (int px = 0; px < 4; ++px) {
                    const bool black = (mask & (0x80U >> (half * 4 + px))) != 0;
                    packed |= static_cast<uint8_t>((black ? 0x00 : 0x02) << (6 - px * 2));
                }
                fast_by_glass_[i * 2 + half] = packed;
            }
        }
    }
    fast_by_cache_valid_.store(ok, std::memory_order_release);
    return ok;
#endif
}

// =======================================================
// Framebuffer ops (full refresh)
// =======================================================
void CustomLcdDisplay::EPD_Clear() {
    memset(buffer, WhiteFillByte(), lcd_spi_data.buffer_len);
}

static inline void pack_1bpp_to_2683(uint8_t in, uint8_t& out0, uint8_t& out1)
{
    uint8_t b0 = 0, b1 = 0;

    for (uint8_t i = 0; i < 8; i++) {
        uint8_t bit = (in >> (7 - i)) & 0x01;

        if (i < 4) {
            b0 |= bit << (8 - 2 * (i + 1));   // i=0..3 -> shift 6,4,2,0
        } else {
            b1 |= bit << (14 - 2 * i);        // i=4..7 -> shift 6,4,2,0
        }
    }

    out0 = b0;
    out1 = b1;
}

static inline uint8_t ssd2683_solid_4color_byte(uint8_t two_bit_color)
{
    two_bit_color &= 0x03;
    return (two_bit_color << 6) | (two_bit_color << 4) | (two_bit_color << 2) | two_bit_color;
}

void CustomLcdDisplay::EPD_DisplayFourColorTestPattern() {
    const int bytes_per_row_out = (Width * 2 + 7) >> 3; // 400px 2bpp -> 100 bytes
    std::vector<uint8_t> line(bytes_per_row_out);

    EPD_SendCommand(0x10);   // DTM1 Write, same as vendor dis_img()
    read_busy();

    const uint8_t black = ssd2683_solid_4color_byte(0x00);
    const uint8_t white = ssd2683_solid_4color_byte(0x01);
    const uint8_t yellow = ssd2683_solid_4color_byte(0x02);
    const uint8_t red = ssd2683_solid_4color_byte(0x03);

    for (int y = 0; y < Height; y++) {
        for (int xb = 0; xb < bytes_per_row_out; xb++) {
            if (xb < bytes_per_row_out / 4) {
                line[xb] = black;
            } else if (xb < bytes_per_row_out / 2) {
                line[xb] = white;
            } else if (xb < (bytes_per_row_out * 3) / 4) {
                line[xb] = red;
            } else {
                line[xb] = yellow;
            }
        }
        writeBytes(line.data(), bytes_per_row_out);
    }

    EPD_TurnOnDisplay();
}

void CustomLcdDisplay::EPD_Display() {
    unsigned char temp1, tempvalue;

    const int bytes_per_row_1bpp = (Width + 7) >> 3;       // 400 -> 50
    const int bytes_per_row_2bpp = (Width * 2 + 7) >> 3;    // 400 -> 100

    // 行缓冲：四彩屏直接发送 2bpp 数据，黑白屏保留原有 1bpp->2683 转换
    std::vector<uint8_t> line(IsFourColorPanel() ? bytes_per_row_2bpp : bytes_per_row_1bpp * 2);

    if (IsFourColorPanel()) {
        EPD_SendCommand(0x10);   // DTM1 Write, same as vendor dis_img()
        read_busy();

        for (int y = 0; y < Height; y++) {
            const uint8_t* src = tx_buf + y * bytes_per_row_2bpp;
            writeBytes(src, bytes_per_row_2bpp);
            if ((y % 16) == 15) {
                vTaskDelay(1);
            }
        }

        EPD_TurnOnDisplay();
        return;
    }

    EPD_SendCommand(0x40);
    read_busy();

    temp1=EPD_RecvData(); 
    ESP_LOGI(TAG, "[EPD_Display]temp1 %d", temp1);
  
    if(temp1<=5)
      tempvalue=232;  // -24


    else if(temp1<=10)
      tempvalue=235;   // -21


    else if(temp1<=20)
      tempvalue=238;   // -18


    else if(temp1<=30)
      tempvalue=241;   // -15


    else if(temp1<=127)
      tempvalue=244;    // -12
    
    else
      tempvalue=232;

    EPD_SendCommand(0xE0); 
    EPD_SendData(0x02);
    EPD_SendCommand(0xE6);  
    EPD_SendData(tempvalue);
    
    EPD_SendCommand(0xA5);      
    read_busy();
    vTaskDelay(pdMS_TO_TICKS(10));
  
    EPD_SendCommand(0x10);

     for (int y = 0; y < Height; y++) {
        const uint8_t* src = tx_buf + y * bytes_per_row_2bpp;
        uint8_t* dst = line.data();

        for (int xb = 0; xb < bytes_per_row_1bpp; ++xb) {
            uint8_t o0, o1;
            pack_1bpp_to_2683(Pack2bppRowTo1bppByte(src, xb * 8), o0, o1);
            *dst++ = o0;
            *dst++ = o1;
        }

        // 一行一发：只做一次 SPI transaction
        writeBytes(line.data(), bytes_per_row_1bpp * 2);
        if (IsFourColorPanel() && (y % 16) == 15) {
            vTaskDelay(1);
        }
    }

    EPD_TurnOnDisplay();
}

void CustomLcdDisplay::EPD_DisplayWindow(const ssd2683_fast_bw::ColorWindow &win) {
    const int row_bytes = (Width * 2 + 7) >> 3;
    const uint16_t bounds[4] = {static_cast<uint16_t>(win.x0), static_cast<uint16_t>(win.x1),
                                static_cast<uint16_t>(win.y0), static_cast<uint16_t>(win.y1)};
    EPD_SendCommand(0x83);  // PTLW: HRST, HRED, VRST, VRED, PMODE
    for (const uint16_t bound : bounds) {
        EPD_SendData(static_cast<uint8_t>((bound >> 8) & 0x01));
        EPD_SendData(static_cast<uint8_t>(bound & 0xFF));
    }
    EPD_SendData(0x01);
    EPD_SendCommand(0x10);  // DTM: the window's pixels only
    read_busy();
    const int first_byte = win.x0 / 4;
    const int window_bytes = (win.x1 - win.x0 + 1) / 4;
    for (int y = win.y0; y <= win.y1; ++y) {
        writeBytes(tx_buf + y * row_bytes + first_byte, window_bytes);
        if ((y % 16) == 15) {
            vTaskDelay(1);
        }
    }
    EPD_TurnOnDisplay();
}

bool CustomLcdDisplay::DisplayRaw4ColorImage(const uint8_t* data, size_t len, int width, int height) {
    if (!IsFourColorPanel() || data == nullptr || width != Width || height != Height) {
        return false;
    }

    const int bytes_per_row = (Width * 2 + 7) >> 3;
    const size_t expected_len = static_cast<size_t>(bytes_per_row) * Height;
    if (len != expected_len) {
        ESP_LOGE(TAG, "Raw 4-color image size mismatch: got=%u expected=%u",
                 (unsigned)len, (unsigned)expected_len);
        return false;
    }

    if (dirty_mutex) {
        xSemaphoreTake(dirty_mutex, portMAX_DELAY);
        pending = false;
        urgent_refresh = false;
        force_full_refresh_ = false;
        fast_bw_refresh_requested_ = false;
        idle_full_refresh_pending_ = false;
        idle_full_refresh_armed_ = false;
        refresh_in_progress = false;
        dirty = {0, 0, 0, 0};
        UpdateDisplayBusyLocked();
        xSemaphoreGive(dirty_mutex);
    }

    // A full-colour image replaces whatever the black/yellow cache described,
    // and is not the framebuffer the glass CRC would describe.
    fast_by_cache_valid_.store(false, std::memory_order_release);
    glass_frame_crc_.store(0, std::memory_order_release);
    SetColorWindowsInARow(0);
    EPD_Init();
    EPD_SendCommand(0x10);   // DTM1 Write, raw SSD2683 2bpp stream
    read_busy();

    for (int y = 0; y < Height; ++y) {
        writeBytes(data + y * bytes_per_row, bytes_per_row);
        if ((y % 16) == 15) {
            vTaskDelay(1);
        }
    }

    EPD_TurnOnDisplay();
    return true;
}
#if 0
void bitInterleave(unsigned char bytes1, unsigned char bytes2) {
   
    unsigned short result=0;

    for (int i = 0; i < 8; i++) {
      
        result |= ((bytes1 >> (7 - i)) & 1) << (2 * (7-i)+1);
        result |= ((bytes2 >> (7 - i)) & 1) << (2 * (7-i));
       
        if(i == 3)
          EPD_SendData(result >> 8);
        
        //ESP_LOGI(TAG, "[bitInterleave] 0x%x",);
        if(i == 7)
          EPD_SendData(result);

        //ESP_LOGI(TAG, "[bitInterleave] 0x%x");
    }
}
#endif

#if 0
    //  prev_buffer / tx_buffer 是整屏 1bpp buffer，行优先：Height * bytes_per_row_1bpp
    // prev_buffer 对应旧图，tx_buffer 对应新图
    for (int i = 0; i < Height; i++) {
        const uint8_t* prev_row = prev_buffer + i * bytes_per_row_1bpp;
        const uint8_t* tx_row   = tx_buf   + i * bytes_per_row_1bpp;

        for (int j = 0; j < bytes_per_row_1bpp; j++) {
            uint8_t b1 = prev_row[j];
            uint8_t b2 = tx_row[j];

            // 等价 bitInterleave(b1, b2) 的 16-bit result（先发高字节再发低字节）
            uint16_t result = 0;
            for (int k = 0; k < 8; k++) {
                // 原代码：((bytes1 >> (7-k)) & 1) << (2*(7-k)+1)
                //         ((bytes2 >> (7-k)) & 1) << (2*(7-k))
                const int src_bit = 7 - k;
                const int dst_bit0 = 2 * src_bit;     // even: bytes2
                const int dst_bit1 = 2 * src_bit + 1; // odd : bytes1

                result |= ((uint16_t)((b1 >> src_bit) & 1u)) << dst_bit1;
                result |= ((uint16_t)((b2 >> src_bit) & 1u)) << dst_bit0;
            }

            // bitInterleave 在 i==3 时写高字节，在 i==7 时写低字节 -> 高字节先发
            line[2 * j + 0] = (uint8_t)(result >> 8);
            line[2 * j + 1] = (uint8_t)(result & 0xFF);
        }

        // 一行一发：只做一次 SPI transaction
        writeBytes(line.data(), bytes_per_row_out);
    }
#endif

void CustomLcdDisplay::bitInterleave(unsigned char bytes1, unsigned char bytes2) {
   
    unsigned short result=0;
    

    
    for (int i = 0; i < 8; i++) {
      
        result |= ((bytes1 >> (7 - i)) & 1) << (2 * (7-i)+1);
        result |= ((bytes2 >> (7 - i)) & 1) << (2 * (7-i));
       
        if(i == 3)
          EPD_SendData(result >> 8);
     
        if(i == 7)
          EPD_SendData(result);
    }
}



void CustomLcdDisplay::WRITE_WHITE_TO_HLINE()
{
  unsigned int i,j,pcnt,pcnt1;
  
    EPD_SendCommand(0x10);   // DTM1 Write
    read_busy();
                
  pcnt = 0;
 
  for(i=0; i <300; i++)
  {
    for(j=0; j<50; j++)
    {    
        if(j < 25)
        bitInterleave(0xFF,0x00);
        else 
        bitInterleave(0xFF,0xFF);
    }        
  }
}

void CustomLcdDisplay::WRITE_HLINE_TO_VLINE()
{
  unsigned int i,j,pcnt,pcnt1;
    EPD_SendCommand(0x10);   // DTM1 Write
    read_busy();
                
  pcnt = 0;
 
  for(i=0; i <300; i++)
  {  
          for(j=0; j<50; j++)
          {
             if(i<150 && j < 25)
             {
               bitInterleave(0x00,0x00);
             }
             else if(i >=150 && j <25 )
             {
               bitInterleave(0x00,0xFF);
             }
             else if(i <150 && j>= 25)
             {
                bitInterleave(0xFF,0x00);
             }
             else
             {
                bitInterleave(0xFF,0xFF);
             }
          }    
  }
  
 

}


void CustomLcdDisplay::WRITE_VLINE_TO_HLINE()
{
  unsigned int i,j,pcnt,pcnt1;

    EPD_SendCommand(0x10);   // DTM1 Write
    read_busy();              
  pcnt = 0;
 
  for(i=0; i <300; i++)
  {
    
          for(j=0; j<50; j++)
          {
            
             if(i<150 && j < 25)
             {
               bitInterleave(0x00,0x00);
             }
             else if(i >= 150 && j < 25 )
             {
               bitInterleave(0xFF,0x00);
             }
             else if(i < 150 && j>= 25)
             {
                bitInterleave(0x00,0xFF);
             }
             else
             {
                bitInterleave(0xFF,0xFF);
             }
             
          
          }   
          
         
  }
  
 

}

void CustomLcdDisplay::EPD_DisplayPart() {
    const int bytes_per_row_1bpp = (Width + 7) >> 3;       // 400 -> 50
    const int bytes_per_row_2bpp = (Width * 2 + 7) >> 3;    // 400 -> 100
    const int bytes_per_row_out  = bytes_per_row_1bpp * 2; // 100

    std::vector<uint8_t> line(bytes_per_row_out);

    EPD_SendCommand(0x10);
    read_busy();

    //  prev_buffer / tx_buffer 是整屏 1bpp buffer，行优先：Height * bytes_per_row_1bpp
    // prev_buffer 对应旧图，tx_buffer 对应新图
    for (int i = 0; i < Height; i++) {
        const uint8_t* prev_row = prev_buffer + i * bytes_per_row_2bpp;
        const uint8_t* tx_row   = tx_buf   + i * bytes_per_row_2bpp;

        for (int j = 0; j < bytes_per_row_1bpp; j++) {
            uint8_t b1 = Pack2bppRowTo1bppByte(prev_row, j * 8);
            uint8_t b2 = Pack2bppRowTo1bppByte(tx_row, j * 8);

            // 等价 bitInterleave(b1, b2) 的 16-bit result（先发高字节再发低字节）
            uint16_t result = 0;
            for (int k = 0; k < 8; k++) {
                // 原代码：((bytes1 >> (7-k)) & 1) << (2*(7-k)+1)
                //         ((bytes2 >> (7-k)) & 1) << (2*(7-k))
                const int src_bit = 7 - k;
                const int dst_bit0 = 2 * src_bit;     // even: bytes2
                const int dst_bit1 = 2 * src_bit + 1; // odd : bytes1

                result |= ((uint16_t)((b1 >> src_bit) & 1u)) << dst_bit1;
                result |= ((uint16_t)((b2 >> src_bit) & 1u)) << dst_bit0;
            }

            // bitInterleave 在 i==3 时写高字节，在 i==7 时写低字节 -> 高字节先发
            line[2 * j + 0] = (uint8_t)(result >> 8);
            line[2 * j + 1] = (uint8_t)(result & 0xFF);
        }

        // 一行一发：只做一次 SPI transaction
        writeBytes(line.data(), bytes_per_row_out);
        if (IsFourColorPanel() && (i % 16) == 15) {
            vTaskDelay(1);
        }
    }

    EPD_TurnOnDisplay();
}


void CustomLcdDisplay::EPD_DrawColorPixel(uint16_t x, uint16_t y, uint8_t color) {
    if (x >= (uint16_t)Width || y >= (uint16_t)Height) return;

    uint16_t bytes_per_row = (Width + 7) >> 3;
    uint32_t index = (uint32_t)y * bytes_per_row + (uint32_t)(x >> 3);
    uint8_t  bit   = (uint8_t)(7 - (x & 0x07));
    uint8_t  mask  = (uint8_t)(1U << bit);

    if (color == DRIVER_COLOR_WHITE) buffer[index] |= mask;
    else                             buffer[index] &= (uint8_t)~mask;
}

// =======================================================
// 写入原始 1bpp 位图到帧缓冲区
// 输入格式: bit=1 表示黑色, bit=0 表示白色
// 帧缓冲格式: bit=1 表示白色, bit=0 表示黑色（需翻转）
// =======================================================
void CustomLcdDisplay::WriteRaw1bpp(int x, int y, int w, int h, const uint8_t* data, size_t len) {
    if (!data || !buffer || w <= 0 || h <= 0) return;

    const int src_bytes_per_row = (w + 7) >> 3;
    const size_t expected = (size_t)src_bytes_per_row * h;
    if (len < expected) {
        ESP_LOGW(TAG, "WriteRaw1bpp: data too short (%u < %u)", (unsigned)len, (unsigned)expected);
        return;
    }

    xSemaphoreTake(dirty_mutex, portMAX_DELAY);

    for (int row = 0; row < h; row++) {
        int dy = y + row;
        if (dy < 0 || dy >= Height) continue;
        const uint8_t* src_row = data + row * src_bytes_per_row;
        for (int col = 0; col < w; col++) {
            int dx = x + col;
            if (dx < 0 || dx >= Width) continue;
            // 读取源 bit（1=黑）
            bool black = (src_row[col >> 3] >> (7 - (col & 7))) & 1;
            rawdraw::set_pixel(buffer, Width, dx, dy, black ? rawdraw::BLACK : rawdraw::WHITE);
        }
    }

    // 标记脏区域并触发刷新
    Rect r = clamp_rect(align_x8({x, y, w, h}), Width, Height);
    if (rect_area(r) > 0) {
        dirty = rect_union(dirty, r);
        pending = true;
        refresh_in_progress = true;
        UpdateDisplayBusyLocked();
        sm_kick(kDisplayKickMs, "display_raw1bpp");
        if (refresh_task) {
            xTaskNotifyGive(refresh_task);
        }
    }

    xSemaphoreGive(dirty_mutex);
    ESP_LOGI(TAG, "WriteRaw1bpp: region x=%d y=%d w=%d h=%d, %u bytes", x, y, w, h, (unsigned)len);
}

// 对帧缓冲区的指定区域进行反色（XOR 操作）
void CustomLcdDisplay::InvertRegion(int x, int y, int w, int h) {
    if (!buffer || w <= 0 || h <= 0) return;

    xSemaphoreTake(dirty_mutex, portMAX_DELAY);

    for (int row = 0; row < h; row++) {
        int dy = y + row;
        if (dy < 0 || dy >= Height) continue;
        for (int col = 0; col < w; col++) {
            int dx = x + col;
            if (dx < 0 || dx >= Width) continue;
            const rawdraw::Color c = rawdraw::get_pixel(buffer, Width, dx, dy);
            rawdraw::set_pixel(buffer, Width, dx, dy,
                               c == rawdraw::WHITE ? rawdraw::BLACK : rawdraw::WHITE);
        }
    }

    // 标记脏区域并触发刷新
    Rect r = clamp_rect(align_x8({x, y, w, h}), Width, Height);
    if (rect_area(r) > 0) {
        dirty = rect_union(dirty, r);
        pending = true;
        refresh_in_progress = true;
        UpdateDisplayBusyLocked();
        sm_kick(kDisplayKickMs, "display_invert");
        if (refresh_task) {
            xTaskNotifyGive(refresh_task);
        }
    }

    xSemaphoreGive(dirty_mutex);
    ESP_LOGI(TAG, "InvertRegion: region x=%d y=%d w=%d h=%d", x, y, w, h);
}

// utf8_next() 已在 rawdraw/font_engine.h 中定义，此处不重复定义

// =======================================================
// 文本渲染：用 LVGL 字体 API 逐字符写入 1bpp 帧缓冲
// =======================================================
void CustomLcdDisplay::render_text_to_buffer(const char* text, int start_x, int start_y, const lv_font_t* font) {
    rawdraw::DrawText(buffer, Width, start_x, start_y, text, font, rawdraw::BLACK, Height);
}

void CustomLcdDisplay::DrawTexts(const std::vector<TextItem>& texts, bool clear) {
    xSemaphoreTake(dirty_mutex, portMAX_DELAY);

    if (clear) {
        memset(buffer, WhiteFillByte(), lcd_spi_data.buffer_len);
    }

    for (const auto& item : texts) {
        const lv_font_t* font = nullptr;
        const char* text = item.content.c_str();

        // 检查图标字体编码类型
        if (item.content.size() >= 3) {
            // FontAwesome 编码: \xef\x8x\xxx (U+F0XX)
            if (item.content[0] == '\xef' &&
                (item.content[1] & 0xF0) == 0x80) {  // 0x80-0x8F
                // FontAwesome 天气图标，使用 weather_icons 字体
                font = (item.size >= 40) ? &weather_icons_48 : &weather_icons_16;
            }
            // IcoMoon 编码: \xee\xa4\xxx (U+E9XX)
            else if (item.content[0] == '\xee' &&
                     item.content[1] == '\xa4') {
                // IcoMoon 图标，使用 font_zectrix 字体
                font = (item.size >= 40) ? &font_zectrix_48_1 : &font_zectrix_16_1;
            }
        }

        // 普通文本使用默认字体
        if (font == nullptr) {
            if (item.size >= 20) {
                font = &SourceHanSansSC_Medium_slim;
            } else {
                font = &BUILTIN_TEXT_FONT;
            }
        }
        render_text_to_buffer(text, item.x, item.y, font);
    }

    // 标记全屏脏区并触发刷新
    Rect r = clamp_rect(align_x8({0, 0, Width, Height}), Width, Height);
    dirty = rect_union(dirty, r);
    pending = true;
    refresh_in_progress = true;
    UpdateDisplayBusyLocked();
    sm_kick(kDisplayKickMs, "display_text");
    if (refresh_task) {
        xTaskNotifyGive(refresh_task);
    }

    xSemaphoreGive(dirty_mutex);
    ESP_LOGI(TAG, "DrawTexts: %zu items, clear=%d", texts.size(), (int)clear);
}

// ============================================================
// P0: Rawdraw-backed drawing helpers
// These draw directly on the 1bpp framebuffer using rawdraw APIs,
// with proper mutex and coalesced, non-urgent dirty-rect refresh.
// ============================================================

void CustomLcdDisplay::RawDrawRoundRect(int x, int y, int w, int h, int radius,
                                         bool filled, bool has_border) {
    if (!buffer || w <= 0 || h <= 0) return;

    rawdraw::Rect r = {x, y, w, h};
    rawdraw::Color fill = filled ? rawdraw::BLACK : rawdraw::WHITE;
    rawdraw::Color border = has_border ? rawdraw::BLACK : rawdraw::WHITE;
    int border_w = has_border ? 1 : 0;

    xSemaphoreTake(dirty_mutex, portMAX_DELAY);
    rawdraw::DrawRoundRect(buffer, Width, Height, r, radius, fill, border, border_w);
    Rect dr = clamp_rect(align_x8({x, y, w, h}), Width, Height);
    if (rect_area(dr) > 0) {
        dirty = rect_union(dirty, dr);
        pending = true;
        refresh_in_progress = true;
        UpdateDisplayBusyLocked();
        if (refresh_task) xTaskNotifyGive(refresh_task);
    }
    xSemaphoreGive(dirty_mutex);
}

void CustomLcdDisplay::RawDrawHLine(int y, int thickness) {
    if (!buffer || thickness <= 0) return;
    if (y < 0 || y >= Height) return;

    xSemaphoreTake(dirty_mutex, portMAX_DELAY);
    for (int t = 0; t < thickness; t++) {
        int yy = y + t;
        if (yy >= 0 && yy < Height) {
            rawdraw::DrawHLine(buffer, Width, yy, 0, Width - 1, rawdraw::BLACK);
        }
    }
    Rect dr = clamp_rect(align_x8({0, y, Width, thickness}), Width, Height);
    if (rect_area(dr) > 0) {
        dirty = rect_union(dirty, dr);
        pending = true;
        refresh_in_progress = true;
        UpdateDisplayBusyLocked();
        if (refresh_task) xTaskNotifyGive(refresh_task);
    }
    xSemaphoreGive(dirty_mutex);
}

void CustomLcdDisplay::RawInvertRegion(int x, int y, int w, int h) {
    if (!buffer || w <= 0 || h <= 0) return;

    xSemaphoreTake(dirty_mutex, portMAX_DELAY);
    rawdraw::InvertRegion(buffer, Width, {x, y, w, h});
    Rect dr = clamp_rect(align_x8({x, y, w, h}), Width, Height);
    if (rect_area(dr) > 0) {
        dirty = rect_union(dirty, dr);
        pending = true;
        refresh_in_progress = true;
        UpdateDisplayBusyLocked();
        if (refresh_task) xTaskNotifyGive(refresh_task);
    }
    xSemaphoreGive(dirty_mutex);
}
