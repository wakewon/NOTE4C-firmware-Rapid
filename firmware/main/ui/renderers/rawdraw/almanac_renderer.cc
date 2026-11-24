/**
 * @file almanac_renderer.cc
 * @brief Almanac page renderer - displays lunar date, solar terms, and almanac info
 *
 * Uses Calendar::ToLunarDate() for lunar calendar conversion (2000-2050).
 * Shows: today's Gregorian date, lunar date, solar term, weekday, and
 * traditional almanac info (yiji - auspicious/inauspicious activities).
 */

#include "almanac_renderer.h"
#include "rawdraw/rawdraw.h"
#include "rawdraw/style.h"
#include "rawdraw/layout_utils.h"  // FIX: 使用 InkCenteredTextTopYInBox 替代 line_height 居中
#include "rawdraw/components/calendar.h"
#include "rawdraw/theme.h"
#include <algorithm>
#include <cstring>
#include <ctime>
#include <cstdio>

// External font references
extern const lv_font_t SourceHanSansSC_Regular_slim;
extern const lv_font_t SourceHanSansSC_Medium_slim;
extern const lv_font_t weather_icons_48;

// Weekday characters (matches calendar.cc)
static const char* kWeekdayFull[] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};

// Simplified yiji (宜忌) based on lunar day patterns
// This is a traditional approximation, not a full almanac calculation
static const char* kYiTable[][4] = {
    {"祭祀", "祈福", "出行", "动土"},
    {"嫁娶", "纳采", "订盟", "出行"},
    {"开市", "交易", "立券", "纳财"},
    {"破土", "启钻", "安葬", "修坟"},
    {"修造", "动土", "起基", "定磉"},
    {"安床", "开市", "交易", "立券"},
    {"祭祀", "沐浴", "扫舍", "修造"},
    {"祈福", "求嗣", "出行", "解除"},
    {"嫁娶", "祭祀", "祈福", "出行"},
    {"开市", "立券", "交易", "纳财"},
};
static const char* kJiTable[][3] = {
    {"破土", "安葬", "启钻"},
    {"开仓", "出货财", "纳粟"},
    {"词讼", "争执", "诽谤"},
    {"嫁娶", "出行", "祈福"},
    {"安床", "移徙", "入宅"},
    {"祭祀", "修造", "动土"},
    {"开市", "纳财", "交易"},
    {"出行", "解除", "拆卸"},
    {"破土", "启钻", "安葬"},
    {"纳采", "订盟", "嫁娶"},
};

namespace rawdraw {

AlmanacRenderer::AlmanacRenderer()
    : font_(&SourceHanSansSC_Regular_slim)
    , title_font_(&SourceHanSansSC_Medium_slim)
    , icon_font_(&weather_icons_48) {
}

AlmanacRenderer::~AlmanacRenderer() = default;

void AlmanacRenderer::Init(int width, int height) {
    width_ = width;
    height_ = height;
    needs_full_refresh_ = true;
    RefreshData();
}

void AlmanacRenderer::RefreshData() {
    time_t now = time(nullptr);
    localtime_r(&now, &tm_);

    year_ = tm_.tm_year + 1900;
    month_ = tm_.tm_mon + 1;
    day_ = tm_.tm_mday;
    UpdateDateFields();
    showing_today_ = true;
}

void AlmanacRenderer::UpdateDateFields() {
    day_ = std::min(day_, Calendar::DaysInMonth(year_, month_));
    weekday_ = Calendar::WeekdayOfDate(year_, month_, day_);
    lunar_ = Calendar::ToLunarDate(year_, month_, day_);
    solar_term_ = Calendar::GetSolarTerm(year_, month_, day_);
    yi_ = lunar_.lunar_day ? kYiTable[(lunar_.lunar_day - 1) % 10] : nullptr;
    ji_ = lunar_.lunar_day ? kJiTable[lunar_.lunar_day % 10] : nullptr;
}

PersistentDisplayDependencies
AlmanacRenderer::GetPersistentDisplayDependencies() const {
    return showing_today_
        ? PersistentDependencyMask(PersistentDisplayDependency::PageDate)
        : PersistentDependencyMask(PersistentDisplayDependency::None);
}

void AlmanacRenderer::RefreshPersistentDisplayData(
    PersistentDisplayDependencies dependencies) {
    if ((dependencies & PersistentDependencyMask(
             PersistentDisplayDependency::PageDate)) != 0) {
        RefreshData();
    }
}

void AlmanacRenderer::Render(uint8_t* fb, int width, int height) {
    if (!fb) return;

    const int content_top = Style::kStatusBarHeight + kTitleBarH + Style::kSpacingXS;
    int y = content_top + Style::kSpacingMD;
    const auto& theme = ThemeManager::Get();
    const Color text = theme.ColorFor(ThemeToken::TextPrimary);
    const Color secondary = theme.ColorFor(ThemeToken::TextSecondary);
    const Color accent = theme.ColorFor(ThemeToken::Accent);
    const Color danger = theme.ColorFor(ThemeToken::Danger);
    const Color border = theme.ColorFor(ThemeToken::Border);

    // === Title bar ===
    DrawTitleBar(fb, width);

    // === Large lunar year name + date ===
    // e.g. "丙午年 三月初八"
    char lunar_full[32];
    if (lunar_.lunar_month > 0 && lunar_.lunar_day > 0) {
        snprintf(lunar_full, sizeof(lunar_full), "%s年 %s%s%s",
                 Calendar::GetLunarYearName(lunar_.lunar_year), lunar_.is_leap_month ? "闰" : "",
                 Calendar::GetLunarMonthName(lunar_.lunar_month), Calendar::GetLunarDayName(lunar_.lunar_day));
    } else {
        snprintf(lunar_full, sizeof(lunar_full), "暂无农历数据");
    }

    // Draw centered
    int lunar_w = MeasureTextWidth(lunar_full, title_font_);
    int lunar_x = (width - lunar_w) / 2;
    DrawText(fb, width, lunar_x, y, lunar_full, title_font_, accent);
    y += title_font_->line_height + Style::kSpacingMD;

    // === Gregorian date ===
    char greg_buf[64];
    snprintf(greg_buf, sizeof(greg_buf), "公历 %d年%d月%d日 %s",
             year_, month_, day_, kWeekdayFull[weekday_]);
    int greg_w = MeasureTextWidth(greg_buf, font_);
    int greg_x = (width - greg_w) / 2;
    DrawText(fb, width, greg_x, y, greg_buf, font_, secondary);
    y += font_->line_height + Style::kSpacingMD;

    // === Solar term (if today) ===
    if (solar_term_) {
        char st_buf[32];
        snprintf(st_buf, sizeof(st_buf), "【%s】", solar_term_);
        int st_w = MeasureTextWidth(st_buf, title_font_);
        int st_x = (width - st_w) / 2;
        DrawText(fb, width, st_x, y, st_buf, title_font_, accent);
        y += title_font_->line_height + Style::kSpacingMD;
    }

    // === Divider ===
    DrawHLine(fb, width, y, Style::kSpacingLG, width - Style::kSpacingLG, border);
    y += Style::kSpacingSM;

    if (!yi_ || !ji_) {
        needs_full_refresh_ = false;
        return;
    }

    // === 宜 (auspicious) section ===
    DrawText(fb, width, Style::kSpacingLG, y, "宜", title_font_, accent);
    int yi_label_w = MeasureTextWidth("宜", title_font_);
    int yi_start = Style::kSpacingLG + yi_label_w + Style::kSpacingSM;
    int yi_y = y;
    for (int i = 0; i < 4; i++) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%s", yi_[i]);
        DrawText(fb, width, yi_start + i * 60, yi_y, buf, font_, text);
    }
    y += font_->line_height + Style::kSpacingMD;

    // === 忌 (inauspicious) section ===
    DrawText(fb, width, Style::kSpacingLG, y, "忌", title_font_, danger);
    int ji_label_w = MeasureTextWidth("忌", title_font_);
    int ji_start = Style::kSpacingLG + ji_label_w + Style::kSpacingSM;
    int ji_y = y;
    for (int i = 0; i < 3; i++) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%s", ji_[i]);
        DrawText(fb, width, ji_start + i * 60, ji_y, buf, font_, text);
    }

    needs_full_refresh_ = false;
}

void AlmanacRenderer::DrawTitleBar(uint8_t* fb, int width) {
    const auto& theme = ThemeManager::Get();
    const PaintStyle bar_style = theme.Style(ThemeToken::BackgroundSecondary);
    const Color text = theme.ColorFor(ThemeToken::TextPrimary);
    const Color border = theme.ColorFor(ThemeToken::Border);
    const int title_y_start = Style::kStatusBarHeight;
    const int title_bar_h = kTitleBarH;

    // Background
    DrawStyledRect(fb, width, {0, title_y_start, width, title_bar_h}, bar_style);

    // Top divider (2px)
    DrawHLine(fb, width, title_y_start, 0, width, border);
    DrawHLine(fb, width, title_y_start + 1, 0, width, border);

    // Bottom divider (2px)
    const int line_y = title_y_start + title_bar_h - 2;
    DrawHLine(fb, width, line_y, 0, width, border);
    DrawHLine(fb, width, line_y + 1, 0, width, border);

    // FIX: 改用 InkCenteredTextTopYInBox，避免 line_height 居中导致中文偏上
    // 参见 wiki/projects/notellm-baseline-alignment.md
    int title_text_y = InkCenteredTextTopYInBox(font_, "老黄历", title_y_start, title_bar_h, 1);
    DrawText(fb, width, Style::kSpacingLG, title_text_y, "老黄历", font_, text);
}

bool AlmanacRenderer::HandleInput(const ButtonEvent& event) {
    switch (event.type) {
        case ButtonEvent::kUpClick:
        case ButtonEvent::kDownClick:
            // Navigate months (UP=prev, DOWN=next)
            if (event.type == ButtonEvent::kUpClick) {
                month_--;
                if (month_ < 1) { month_ = 12; year_--; }
            } else {
                month_++;
                if (month_ > 12) { month_ = 1; year_++; }
            }
            UpdateDateFields();
            showing_today_ = false;
            needs_full_refresh_ = true;
            return true;

        case ButtonEvent::kBootLongPress:
            // Jump to today
            RefreshData();
            needs_full_refresh_ = true;
            return true;

        default:
            break;
    }
    return false;
}

}  // namespace rawdraw
