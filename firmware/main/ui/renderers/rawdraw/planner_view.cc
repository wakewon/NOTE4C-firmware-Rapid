#include "planner_view.h"

#include "rawdraw/components/calendar.h"
#include "rawdraw/rawdraw.h"
#include "rawdraw/planner_font.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

namespace rawdraw {
namespace {

const auto* const kBody = &planner_pixel_16;
constexpr const char* kWeekdays[] = {"一", "二", "三", "四", "五", "六", "日"};
constexpr int kMargin = 8;
constexpr int kFooterY = 272;
using Tasks = std::vector<planner::Task>;

struct Paper {
    uint8_t* fb;
    int w;
    int h;

    void Fill(int x, int y, int width, int height, Color color) const {
        if (width <= 0 || height <= 0) return;
        // Most paper and ink blocks align to packed 4-pixel bytes.
        if (((x | width) & 3) == 0 && x >= 0 && x + width <= w && y >= 0 && y + height <= h) {
            for (int row = y; row < y + height; ++row) {
                std::memset(fb + (row * w + x) / 4, 0x55 * int(color), width / 4);
            }
        } else {
            DrawRect(fb, w, {x, y, width, height}, color);
        }
    }
    void Rule(int x1, int x2, int y, Color ink = BLACK) const {
        DrawHLine(fb, w, y, x1, x2, ink);
    }
    void Text(int x, int y, const std::string& s,
              const lv_font_t* font = kBody, Color ink = BLACK) const {
        DrawText(fb, w, x, y, s.c_str(), font, ink, h);
    }
    void Right(int right, int y, const std::string& s, Color ink = BLACK) const {
        Text(right - MeasureTextWidth(s.c_str(), kBody), y, s, kBody, ink);
    }
};

std::string TwoDigits(int n) {
    char buf[4];
    snprintf(buf, sizeof(buf), "%02d", n % 100);
    return buf;
}

std::string TimeLabel(int minutes) {
    if (minutes < 0) return "全天";
    return TwoDigits(minutes / 60) + ":" + TwoDigits(minutes % 60);
}

std::string MonthDay(int date) {
    return TwoDigits(date / 100 % 100) + "." + TwoDigits(date % 100);
}

std::string When(const planner::Task& task, int viewed_day) {
    if (!task.end_date) return TimeLabel(task.minutes);
    if (task.date == task.end_date) return TimeLabel(task.minutes) + "–" + TimeLabel(task.end_minutes);
    if (viewed_day == task.date) return TimeLabel(task.minutes) + " 起 · 跨天";
    if (viewed_day == task.end_date) return "续至 " + TimeLabel(task.end_minutes);
    return "跨天 · 进行中";
}

const char* LineEnd(const char* p, int max_width) {
    int width = 0;
    while (*p) {
        const char* start = p;
        const uint32_t ch = utf8_next(&p);
        lv_font_glyph_dsc_t glyph{};
        width += lv_font_get_glyph_dsc(kBody, &glyph, ch, 0) ? glyph.adv_w : kBody->line_height / 2;
        if (width > max_width) return start;
    }
    return p;
}

// Reserve the ellipsis before cutting, and advance only by entire UTF-8 glyphs.
std::string Fit(const std::string& s, int max_width) {
    if (MeasureTextWidth(s.c_str(), kBody) <= max_width) return s;
    return std::string(s.c_str(), LineEnd(s.c_str(), max_width - MeasureTextWidth("…", kBody))) + "…";
}

// Original 9×14 display numerals. Every edge lands on a panel pixel;
// the same letterforms print at two sizes in the date and period banners.
constexpr uint16_t kDisplayDigits[][14] = {
    {0x07c, 0x0fe, 0x1c7, 0x183, 0x183, 0x183, 0x183, 0x183, 0x183, 0x183, 0x183, 0x1c7, 0x0fe, 0x07c},  // 0
    {0x018, 0x038, 0x078, 0x0f8, 0x058, 0x018, 0x018, 0x018, 0x018, 0x018, 0x018, 0x018, 0x0fe, 0x0fe},  // 1
    {0x07c, 0x0fe, 0x1c7, 0x183, 0x003, 0x007, 0x00e, 0x01c, 0x038, 0x070, 0x0e0, 0x1c0, 0x1ff, 0x1ff},  // 2
    {0x07c, 0x0fe, 0x1c7, 0x003, 0x003, 0x007, 0x03e, 0x03e, 0x007, 0x003, 0x003, 0x1c7, 0x0fe, 0x07c},  // 3
    {0x00e, 0x00e, 0x01e, 0x03e, 0x036, 0x066, 0x0e6, 0x0c6, 0x186, 0x1ff, 0x1ff, 0x006, 0x006, 0x006},  // 4
    {0x1fe, 0x1fe, 0x180, 0x180, 0x180, 0x1fc, 0x1fe, 0x007, 0x003, 0x003, 0x003, 0x1c7, 0x0fe, 0x07c},  // 5
    {0x03c, 0x07c, 0x0e0, 0x0c0, 0x1c0, 0x180, 0x1f8, 0x1fe, 0x1c7, 0x183, 0x183, 0x1c7, 0x0fe, 0x07c},  // 6
    {0x1ff, 0x1ff, 0x003, 0x007, 0x006, 0x00e, 0x00c, 0x01c, 0x018, 0x038, 0x030, 0x070, 0x060, 0x060},  // 7
    {0x07c, 0x0fe, 0x1c7, 0x183, 0x183, 0x0c6, 0x07c, 0x0fe, 0x1c7, 0x183, 0x183, 0x1c7, 0x0fe, 0x07c},  // 8
    {0x07c, 0x0fe, 0x1c7, 0x183, 0x183, 0x1c7, 0x0ff, 0x07f, 0x003, 0x007, 0x006, 0x00e, 0x07c, 0x078},  // 9
};

void LargeNumerals(const Paper& p, int x, int y, int value, int scale, Color ink) {
    for (int digit : {value / 10, value % 10}) {
        const auto& lines = kDisplayDigits[digit];
        for (int row = 0; row < 14; ++row) {
            for (int col = 0; col < 9; ++col) {
                if (lines[row] & (1 << (8 - col))) {
                    p.Fill(x + col * scale, y + row * scale, scale, scale, ink);
                }
            }
        }
        x += 10 * scale;
    }
}

// A 2× impression of three native 16-pixel CJK glyphs is the masthead.
void Wordmark(const Paper& p) {
    int x = 46;
    const char* label = "日程簿";
    while (*label) {
        lv_font_glyph_dsc_t glyph{};
        if (!lv_font_get_glyph_dsc(kBody, &glyph, utf8_next(&label), 0)) continue;
        const auto* bitmap = rawdraw_get_glyph_bitmap(&glyph);
        if (bitmap) {
            const int row_bits = glyph.stride ? glyph.stride * 8 : glyph.box_w;
            for (int row = 0; row < glyph.box_h; ++row) {
                for (int col = 0; col < glyph.box_w; ++col) {
                    const int bit = row * row_bits + col;
                    if (bitmap[bit / 8] & (0x80 >> (bit % 8))) p.Fill(x + col * 2, 4 + row * 2, 2, 2, WHITE);
                }
            }
        }
        x += glyph.adv_w * 2;
        lv_font_glyph_release_draw_data(&glyph);
    }
}

struct Entries {
    std::vector<const planner::Task*> items;

    int Count() const { return static_cast<int>(items.size()); }
    int Open() const {
        return std::count_if(items.begin(), items.end(), [](const auto* task) { return !task->done; });
    }
};

Entries Between(const Tasks& tasks, int first, int last) {
    if (first == last) return {planner::TasksOnDate(tasks, first)};
    Entries entries;
    for (const auto& task : tasks) {
        if (planner::IntersectsDates(task, first, last)) entries.items.push_back(&task);
    }
    return entries;
}

void Check(const Paper& p, int x, int y, bool done, Color ink = BLACK, Color paper = WHITE) {
    if (!done) {
        DrawRectBorder(p.fb, p.w, {x, y, 13, 13}, 2, ink);
        return;
    }
    p.Fill(x, y, 13, 13, ink);
    for (int i = 0; i < 2; ++i) {
        DrawLine(p.fb, p.w, {x + 2, y + 5 + i}, {x + 5, y + 8 + i}, paper);
        DrawLine(p.fb, p.w, {x + 5, y + 8 + i}, {x + 10, y + 3 + i}, paper);
    }
}

// A battery outline 23 px wide including its tip, 12 px tall.
void BatteryGlyph(const Paper& p, int x, int y, Color outline, int fill_px, Color fill) {
    DrawRectBorder(p.fb, p.w, {x, y, 20, 12}, 2, outline);
    p.Fill(x + 20, y + 3, 3, 6, outline);
    if (fill_px > 0) p.Fill(x + 3, y + 3, std::min(fill_px, 14), 6, fill);
}

// Yellow chips, legible in both refreshes: the fast waveform turns the red
// marks black, which still reads as an empty cell and a struck-out signal.
constexpr int kBatteryChipW = 34;
constexpr int kNetworkChipW = 30;
constexpr int kChipGap = 4;

void BatteryAlertChip(const Paper& p, int x, int top) {
    p.Fill(x, top, kBatteryChipW, 24, YELLOW);
    BatteryGlyph(p, x + 5, top + 6, RED, 0, RED);
}

void NetworkAlertChip(const Paper& p, int x, int top) {
    p.Fill(x, top, kNetworkChipW, 24, YELLOW);
    for (int i = 0; i < 4; ++i) {
        const int bar = 4 + 3 * i;
        DrawRectBorder(p.fb, p.w, {x + 5 + i * 5, top + 19 - bar, 3, bar}, 1, BLACK);
    }
    for (int t = 0; t < 2; ++t) DrawLine(p.fb, p.w, {x + 4, top + 4 + t}, {x + 25, top + 19 + t}, RED);
}

int AlertsWidth(const DeviceIndicators& d) {
    int width = 0;
    if (d.battery_alert) width += kBatteryChipW;
    if (d.network_alert) width += (width ? kChipGap : 0) + kNetworkChipW;
    return width;
}

void Header(const Paper& p, PlannerView view, int date, const DeviceIndicators& indicators) {
    p.Fill(0, 0, p.w, 40, BLACK);
    // A two-ring tear-off sheet, drawn on the physical pixel grid.
    p.Fill(15, 12, 22, 20, YELLOW);
    p.Fill(15, 12, 22, 6, RED);
    p.Fill(19, 8, 3, 6, WHITE);
    p.Fill(29, 8, 3, 6, WHITE);
    p.Fill(20, 22, 11, 3, BLACK);
    Wordmark(p);
    if (date) {
        p.Fill(151, 12, 1, 16, WHITE);
        p.Text(162, 12, std::to_string(date / 10000), kBody, YELLOW);
    }

    // Between the year and the view tabs; empty while battery and Wi-Fi are fine.
    DrawHeaderAlerts(p.fb, p.w, p.h, 236, 8, indicators);

    constexpr const char* labels[] = {"日", "周", "月"};
    for (int i = 0; i < 3; ++i) {
        const int x = 278 + i * 36;
        const bool active = static_cast<int>(view) == i;
        if (active) p.Fill(x, 7, 32, 26, YELLOW);
        p.Text(x + 8, 12, labels[i], kBody, active ? BLACK : WHITE);
    }
}

void KeyHint(const Paper& p, int x, const char* key, const char* action) {
    const int key_width = MeasureTextWidth(key, kBody) + 8;
    p.Fill(x, kFooterY + 5, key_width, 18, YELLOW);
    p.Text(x + 4, kFooterY + 6, key);
    p.Text(x + key_width + 5, kFooterY + 6, action, kBody, WHITE);
}

void Footer(const Paper& p, PlannerView view, bool has_tasks, int selection,
            bool has_date, const std::string& notice, bool notice_is_error) {
    if (!notice.empty()) {
        p.Fill(0, kFooterY, p.w, p.h - kFooterY, BLACK);
        if (notice_is_error) {
            p.Fill(13, kFooterY + 5, 19, 18, RED);
            p.Text(18, kFooterY + 6, "!", kBody, WHITE);
        } else {
            p.Fill(13, kFooterY + 5, 19, 18, YELLOW);
            Check(p, 16, kFooterY + 8, true, BLACK, YELLOW);
        }
        p.Text(40, kFooterY + 6, Fit(notice, 345), kBody, WHITE);
        return;
    }
    if (!has_date) {
        DrawFooterHints(p.fb, p.w, p.h, {{"按住 BOOT", "说话"}, {"长按下", "菜单"}});
        return;
    }
    const bool editing = selection >= 0;
    const char* period = view == PlannerView::Day ? "翻日" : (view == PlannerView::Week ? "翻周" : "翻月");
    // 长按上 backs out of whatever is open; on a day with items and nothing
    // to back out of, it starts choosing one.
    DrawFooterHints(p.fb, p.w, p.h, {{"上下", editing ? "选项" : period},
                                     {"BOOT", editing ? "勾选" : "视图"},
                                     {"长按上", editing ? "返回" : (has_tasks && view == PlannerView::Day ? "选择" : "今天")},
                                     {"长按下", "菜单"}});
}

void Totals(const Paper& p, const Entries& entries, int x, int y, int width) {
    const int pending = entries.Open();
    const int half = width / 2;
    p.Fill(x, y, width, 34, YELLOW);
    p.Fill(x + half, y + 7, 1, 20, BLACK);
    p.Text(x + 8, y + 9, "待办");
    p.Right(x + half - 8, y + 9, std::to_string(pending));
    p.Text(x + half + 8, y + 9, "完成");
    p.Right(x + width - 8, y + 9, std::to_string(entries.Count() - pending));
}

void SheetIllustration(const Paper& p, int x, int y) {
    // A checklist with a dog-ear and two ticked lines. Its edges align even
    // when the brush strokes merge on a slow colour refresh.
    p.Fill(x + 7, y + 6, 54, 48, BLACK);
    p.Fill(x + 5, y + 4, 54, 47, YELLOW);
    p.Fill(x, y, 50, 45, BLACK);
    p.Fill(x + 2, y + 2, 46, 41, WHITE);
    p.Fill(x + 4, y + 4, 42, 7, RED);
    Check(p, x + 5, y + 15, true);
    p.Fill(x + 23, y + 18, 18, 2, BLACK);
    p.Fill(x + 23, y + 23, 11, 2, BLACK);
    p.Fill(x + 6, y + 33, 34, 2, BLACK);
}

void Day(const Paper& p, int date, int today, const Entries& day, const Tasks& tasks,
         int selection) {
    constexpr int list_x = 148;
    constexpr int right = 392;
    const int current = std::clamp(selection, -1, day.Count() - 1);
    const int month = date / 100 % 100;
    const int number = date % 100;
    const int completed = day.Count() - day.Open();
    p.Fill(kMargin, 48, 128, 216, RED);
    p.Text(18, 57, std::to_string(month) + " 月", kBody, WHITE);
    if (date == today) {
        p.Fill(84, 52, 44, 23, BLACK);
        p.Text(90, 55, "今天", kBody, YELLOW);
    }
    LargeNumerals(p, 24, 85, number, 5, WHITE);
    p.Fill(16, 165, 112, 28, YELLOW);
    p.Text(20, 171, std::string("星期") + kWeekdays[planner::Weekday(date)]);
    if (const char* term = Calendar::GetSolarTerm(date / 10000, month, number)) {
        p.Text(95, 172, term);
    }
    const auto lunar = Calendar::ToLunarDate(date / 10000, month, number);
    if (lunar.lunar_year) {
        const std::string label = std::string(lunar.is_leap_month ? "闰" : "")
            + Calendar::GetLunarMonthName(lunar.lunar_month) + Calendar::GetLunarDayName(lunar.lunar_day);
        p.Text(19, 201, label, kBody, WHITE);
    }
    p.Fill(kMargin, 228, 128, 36, BLACK);
    p.Text(18, 231, "完成", kBody, WHITE);
    p.Right(126, 231, std::to_string(completed) + "/" + std::to_string(day.Count()), YELLOW);
    DrawRectBorder(p.fb, p.w, {18, 251, 108, 6}, 1, WHITE);
    if (completed) p.Fill(20, 253, 104 * completed / day.Count(), 2, YELLOW);

    p.Fill(list_x, 48, right - list_x, 34, YELLOW);
    p.Fill(list_x + 8, 55, 4, 20, BLACK);
    p.Text(list_x + 19, 57, current >= 0 ? "任务详情" : "当日清单");
    const auto quantity = current >= 0 ? std::to_string(current + 1) + "/" + std::to_string(day.Count())
                                       : std::to_string(day.Count()) + " 项";
    p.Right(right - 8, 58, quantity);
    if (current >= 0) {
        const auto& task = *day.items[current];
        Check(p, list_x + 4, 101, task.done);
        p.Text(list_x + 25, 99, task.done ? "已完成" : "待办");
        p.Right(right - 6, 99, task.end_date ? "时段日程" : TimeLabel(task.minutes));
        p.Rule(list_x + 2, right - 3, 123);
        const char* cursor = task.title.c_str();
        const bool crosses_year = task.end_date && task.date / 10000 != task.end_date / 10000;
        if (crosses_year) {
            p.Text(list_x + 4, 128, "从 " + std::to_string(task.date / 10000) + "." +
                   MonthDay(task.date) + " " + TimeLabel(task.minutes));
            p.Text(list_x + 4, 147, "至 " + std::to_string(task.end_date / 10000) + "." +
                   MonthDay(task.end_date) + " " + TimeLabel(task.end_minutes));
        } else if (task.end_date) {
            p.Text(list_x + 4, 130, MonthDay(task.date) + " " + TimeLabel(task.minutes) +
                   "–" + MonthDay(task.end_date) + " " + TimeLabel(task.end_minutes));
        }
        const int title_y = crosses_year ? 172 : (task.end_date ? 154 : 136);
        for (int y = title_y; *cursor; y += crosses_year ? 18 : 22) {
            const char* end = LineEnd(cursor, right - list_x - 10);
            p.Text(list_x + 4, y, std::string(cursor, end));
            cursor = end;
        }
        return;
    }
    if (!day.Count()) {
        SheetIllustration(p, list_x + 7, 102);
        p.Text(list_x + 80, 117, "当天无待办");
        const auto next = std::find_if(tasks.begin(), tasks.end(), [date](const auto& task) {
            return task.date > date && !task.done;
        });
        p.Rule(list_x, right - 1, 176);
        if (next != tasks.end()) {
            p.Text(list_x + 4, 190, "下一项  " + std::to_string(next->date / 10000) + "/"
                    + TwoDigits(next->date / 100 % 100) + "/" + TwoDigits(next->date % 100));
            p.Text(list_x + 4, 219, Fit(next->title, right - list_x - 8));
        } else {
            p.Text(list_x + 4, 191, "按住 BOOT 说出安排");
            p.Text(list_x + 4, 218, "松开后整理为事项");
        }
        return;
    }
    for (int i = 0; i < std::min(5, day.Count()); ++i) {
        const auto& task = *day.items[i];
        const int y = 87 + i * 35;
        Check(p, list_x + 3, y + 2, task.done);
        p.Text(list_x + 23, y, When(task, date));
        p.Text(list_x + 23, y + 16, Fit(task.title, right - list_x - 26));
    }
}

// The weekly row has room for one interval and one reminder inside it.
std::pair<const planner::Task*, const planner::Task*> OverlapOnDay(const Entries& day, int date) {
    for (const auto* span : day.items) {
        if (!span->end_date || span->done) continue;
        for (const auto* point : day.items) {
            if (point->done || point->end_date || point->minutes < 0) continue;
            if ((span->date < date || point->minutes >= span->minutes) &&
                (span->end_date > date || point->minutes < span->end_minutes)) return {span, point};
        }
    }
    return {};
}

void Week(const Paper& p, int date, int today, const Tasks& tasks) {
    const int monday = planner::MondayOfWeek(date);
    const int week_end = planner::AddDays(monday, 6);
    const int sunday = week_end ? week_end : 99991231;
    p.Fill(kMargin, 48, 192, 34, RED);
    LargeNumerals(p, 12, 51, monday / 100 % 100, 2, WHITE);
    p.Fill(51, 76, 3, 3, WHITE);
    LargeNumerals(p, 56, 51, monday % 100, 2, WHITE);
    p.Fill(96, 63, 11, 2, WHITE);
    DrawLine(p.fb, p.w, {103, 60}, {107, 64}, WHITE);
    DrawLine(p.fb, p.w, {107, 64}, {103, 68}, WHITE);
    LargeNumerals(p, 111, 51, sunday / 100 % 100, 2, WHITE);
    p.Fill(150, 76, 3, 3, WHITE);
    LargeNumerals(p, 155, 51, sunday % 100, 2, WHITE);
    Totals(p, Between(tasks, monday, sunday), 200, 48, 192);

    constexpr int top = 89;
    constexpr int col = 112;
    constexpr int row_h = 25;
    p.Fill(kMargin, top, col - kMargin, row_h * 7, YELLOW);
    for (int index = 0; index < 7; ++index) {
        const int d = planner::AddDays(monday, index);
        if (!d) break;
        const auto day = Between(tasks, d, d);
        const int y = top + index * row_h;
        const bool is_today = d == today;
        const Color ink = is_today ? WHITE : BLACK;
        const Color paper = is_today ? RED : WHITE;
        if (is_today) p.Fill(kMargin, y, 384, row_h, RED);
        p.Text(15, y + 5, std::string("周") + kWeekdays[index], kBody, ink);
        p.Text(56, y + 5, MonthDay(d), kBody, ink);
        if (!day.Count()) {
            p.Fill(col + 9, y + 12, 14, 2, ink);
        } else {
            const auto [span, point] = OverlapOnDay(day, d);
            if (point) {
                // Show both the span and a distinct alarm within it in the
                // week's single 25-pixel row. Other entries retain their count.
                p.Fill(col + 5, y + 7, 3, 12, is_today ? YELLOW : RED);
                p.Text(col + 13, y + 5, Fit(span->title, 85), kBody, ink);
                p.Fill(col + 103, y + 5, 1, 16, ink);
                p.Text(col + 110, y + 5, TimeLabel(point->minutes), kBody, ink);
                const int extra = day.Count() - 2;
                const auto count = extra ? "+" + std::to_string(extra) : "";
                const int width = 387 - (col + 156) - MeasureTextWidth(count.c_str(), kBody) - 3;
                p.Text(col + 156, y + 5, Fit(point->title, width), kBody, ink);
                if (extra) p.Right(387, y + 5, count, ink);
            } else {
                auto first_open = std::find_if(day.items.begin(), day.items.end(), [](const auto* t) { return !t->done; });
                auto task = first_open == day.items.end() ? day.items.front() : *first_open;
                Check(p, col + 8, y + 6, task->done, ink, paper);
                const auto when = When(*task, d);
                p.Text(col + 28, y + 5, when, kBody, ink);
                const int extra = day.Count() - 1;
                const auto count = extra ? "+" + std::to_string(extra) : "";
                const int title_x = std::max(193, col + 34 + MeasureTextWidth(when.c_str(), kBody));
                const int title_width = 387 - title_x - MeasureTextWidth(count.c_str(), kBody) - 4;
                p.Text(title_x, y + 5, Fit(task->title, title_width), kBody, ink);
                if (extra) p.Right(387, y + 5, count, ink);
            }
        }
        if (index != 6) p.Rule(kMargin, 391, y + row_h - 1);
    }
}

void Month(const Paper& p, int date, int today, const Tasks& tasks) {
    const int month = date / 100 % 100;
    const int first = date - date % 100 + 1;
    const int offset = planner::Weekday(first);
    const int days = planner::DaysInMonth(date / 10000, month);
    const int rows = (offset + days + 6) / 7;
    p.Fill(kMargin, 48, 144, 34, RED);
    LargeNumerals(p, 17, 51, month, 2, WHITE);
    p.Text(62, 58, "月", kBody, WHITE);
    Totals(p, Between(tasks, first, first + days - 1), 152, 48, 240);

    constexpr int grid_w = 384;
    constexpr int header = 88;
    constexpr int top = 111;
    constexpr int bottom = 264;
    for (int col = 0; col < 7; ++col) {
        const int left = kMargin + col * grid_w / 7;
        const int width = (col + 1) * grid_w / 7 - col * grid_w / 7;
        p.Fill(left, header, width, top - header, col >= 5 ? RED : BLACK);
        p.Text(left + (width - 16) / 2, header + 4, kWeekdays[col], kBody, WHITE);
        if (col >= 5) p.Fill(left, top, width, bottom - top, YELLOW);
    }
    for (int number = 1; number <= days; ++number) {
        const int slot = offset + number - 1;
        const int col = slot % 7;
        const int row = slot / 7;
        const int x = kMargin + col * grid_w / 7;
        const int width = (col + 1) * grid_w / 7 - col * grid_w / 7;
        const int y = top + row * (bottom - top) / rows;
        const int height = (row + 1) * (bottom - top) / rows - row * (bottom - top) / rows;
        const int d = first + number - 1;
        const auto day = Between(tasks, d, d);
        const bool is_today = d == today;
        const Color ink = is_today ? WHITE : BLACK;
        if (is_today) p.Fill(x, y, width, height, RED);
        const int label_y = y + (height - 16) / 2;
        p.Text(x + 6, label_y, std::to_string(number), kBody, ink);
        const int pending = day.Open();
        if (pending) {
            const std::string count = std::to_string(pending);
            const int count_x = x + width - 4 - MeasureTextWidth(count.c_str(), kBody);
            p.Fill(count_x - 6, label_y + 6, 4, 4, is_today ? YELLOW : RED);
            p.Text(count_x, label_y, count, kBody, ink);
        } else if (day.Count()) {
            Check(p, x + width - 18, label_y + 2, true, ink, is_today ? RED : (col >= 5 ? YELLOW : WHITE));
        }
    }
    for (int row = 1; row <= rows; ++row) p.Rule(kMargin, 391, top + row * (bottom - top) / rows - 1);
}

void ClockSetup(const Paper& p) {
    p.Fill(kMargin, 48, 128, 216, RED);
    DrawCircle(p.fb, p.w, {72, 137}, 44, BLACK);
    DrawCircle(p.fb, p.w, {69, 134}, 42, YELLOW);
    DrawCircle(p.fb, p.w, {69, 134}, 34, WHITE);
    p.Fill(67, 103, 4, 7, BLACK);
    p.Fill(67, 158, 4, 7, BLACK);
    p.Fill(38, 132, 7, 4, BLACK);
    p.Fill(93, 132, 7, 4, BLACK);
    p.Fill(67, 113, 4, 22, BLACK);
    for (int dx = -1; dx <= 1; ++dx) DrawLine(p.fb, p.w, {69 + dx, 134}, {83 + dx, 144}, BLACK);
    DrawCircle(p.fb, p.w, {69, 134}, 4, RED);
    p.Fill(148, 48, 244, 34, YELLOW);
    p.Text(160, 57, "等待校时");
    p.Text(152, 115, "联网后自动校准时间。");
    p.Text(152, 145, "长按下键打开菜单，");
    p.Text(152, 171, "在设置中开启 Wi-Fi。");
}

}  // namespace

void DrawFooterHints(uint8_t* fb, int width, int height, const KeyHints& hints) {
    const Paper p{fb, width, height};
    p.Fill(0, kFooterY, width, height - kFooterY, BLACK);
    std::vector<int> widths;
    int total = 0;
    for (const auto& [key, action] : hints) {
        widths.push_back(MeasureTextWidth(key.c_str(), kBody) + 13 +
                         MeasureTextWidth(action.c_str(), kBody));
        total += widths.back();
    }
    const int count = static_cast<int>(hints.size());
    const int gap = count > 1 ? std::clamp((width - 20 - total) / (count - 1), 8, 40) : 0;
    int x = 10;
    for (int i = 0; i < count; ++i) {
        KeyHint(p, x, hints[i].first.c_str(), hints[i].second.c_str());
        x += widths[i] + gap;
    }
}

int DrawHeaderStatus(uint8_t* fb, int width, int height, int right, int top,
                     const DeviceIndicators& d) {
    const Paper p{fb, width, height};
    int x = right;
    if (d.battery_level >= 0) {
        if (d.battery_alert) {
            x -= kBatteryChipW;
            BatteryAlertChip(p, x, top);
        } else {
            x -= 23;
            const int level = std::clamp(d.battery_level, 0, 100);
            BatteryGlyph(p, x, top + 6, WHITE, std::max(level * 14 / 100, level ? 1 : 0), YELLOW);
        }
        const std::string label = (d.charging ? "充电 " : "") + std::to_string(d.battery_level) + "%";
        x -= MeasureTextWidth(label.c_str(), kBody) + 5;
        p.Text(x, top + 4, label, kBody, WHITE);
    }
    if (d.network_alert) {
        x -= kNetworkChipW + 8;
        NetworkAlertChip(p, x, top);
    }
    return x;
}

void DrawHeaderAlerts(uint8_t* fb, int width, int height, int center_x, int top,
                      const DeviceIndicators& d) {
    const int total = AlertsWidth(d);
    if (!total) return;
    const Paper p{fb, width, height};
    int x = center_x - total / 2;
    if (d.battery_alert) {
        BatteryAlertChip(p, x, top);
        x += kBatteryChipW + kChipGap;
    }
    if (d.network_alert) NetworkAlertChip(p, x, top);
}

void DrawPlanner(uint8_t* fb, int width, int height, PlannerView view, int date,
                 int today, const Tasks& tasks, int selected_task,
                 const std::string& notice, bool notice_is_error,
                 const DeviceIndicators& indicators) {
    if (!fb || width != 400 || height != 300) return;
    const Paper p{fb, width, height};
    SetFramebufferHeightHint(height);
    std::memset(fb, 0x55, (width + 3) / 4 * height);
    const bool valid = planner::ValidDate(date);
    Header(p, view, valid ? date : 0, indicators);
    const Entries day = Between(tasks, date, date);
    if (!valid) {
        ClockSetup(p);
    } else {
        switch (view) {
        case PlannerView::Day:
            Day(p, date, today, day, tasks, selected_task);
            break;
        case PlannerView::Week:
            Week(p, date, today, tasks);
            break;
        case PlannerView::Month:
            Month(p, date, today, tasks);
            break;
        }
    }
    Footer(p, view, day.Count() != 0, selected_task, valid, notice, notice_is_error);
}

void DrawDesktopMenu(uint8_t* fb, int width, int height, DesktopMenuItem cursor,
                     bool planner_home, bool web_running, bool save_failed,
                     const DeviceIndicators& indicators) {
    if (!fb || width != 400 || height != 300) return;
    const Paper p{fb, width, height};
    SetFramebufferHeightHint(height);
    std::memset(fb, 0x55, width * height / 4);
    p.Fill(0, 0, width, 48, BLACK);
    p.Fill(15, 12, 25, 24, YELLOW);
    for (int y : {18, 23, 28}) p.Fill(20, y, 15, 2, BLACK);
    p.Text(53, 17, "桌面菜单", kBody, WHITE);
    const char* standby = planner_home ? "待机显示  日程簿" : "待机显示  相册";
    p.Right(384, 17, standby, YELLOW);
    DrawHeaderStatus(fb, width, height, 384 - MeasureTextWidth(standby, kBody) - 14, 12, indicators);

    constexpr const char* labels[] = {"日程簿", "相册", "网页管理", "设置", "语音备忘"};
    constexpr const char* details[] = {"日 / 周 / 月", "照片与轮播", "日程与照片", "网络与提醒", "按住 BOOT 说话"};
    for (int i = 0; i < kDesktopMenuCount; ++i) {
        const auto item = static_cast<DesktopMenuItem>(i);
        const int y = 52 + i * 44;
        const bool selected = item == cursor;
        const Color ink = selected ? WHITE : BLACK;
        p.Fill(8, y, 384, 40, selected ? RED : WHITE);
        p.Fill(8, y, 42, 40, selected ? BLACK : YELLOW);
        if (selected) {
            for (int j = 0; j < 8; ++j) p.Fill(23 + j, y + 10 + j, 2, 19 - j * 2, YELLOW);
        }
        const bool home = item == (planner_home ? DesktopMenuItem::Planner : DesktopMenuItem::Gallery);
        p.Text(62, y + 12, labels[i], kBody, ink);
        if (home || (item == DesktopMenuItem::Web && web_running)) {
            const char* state = home ? "待机桌面" : "服务已开";
            p.Fill(142, y + 7, 76, 26, selected ? YELLOW : BLACK);
            p.Text(148, y + 12, state, kBody, selected ? BLACK : WHITE);
        }
        p.Right(382, y + 12, details[i], ink);
        if (!selected) p.Rule(52, 391, y + 39);
    }
    p.Fill(0, kFooterY, width, height - kFooterY, BLACK);
    if (save_failed) {
        p.Text(14, kFooterY + 6, "桌面未保存，短按 BOOT 重试", kBody, YELLOW);
        return;
    }
    DrawFooterHints(fb, width, height, {{"上下", "选择"}, {"BOOT", "打开"}, {"长按上", "返回"}});
}

}  // namespace rawdraw
