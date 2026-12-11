#include <tuple>
#include "planner_view.h"
#include "common/almanac.h"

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
    if (task.minutes < 0) return {};
    if (task.done && viewed_day == task.completed_date && !planner::IntersectsDates(task, viewed_day, viewed_day))
        return {};
    if (!task.end_date) return TimeLabel(task.minutes);
    if (task.date == task.end_date) return TimeLabel(task.minutes) + "–" + TimeLabel(task.end_minutes);
    if (viewed_day == task.date) return TimeLabel(task.minutes) + " 起 · 跨天";
    if (viewed_day == task.end_date) return "续至 " + TimeLabel(task.end_minutes);
    return "跨天 · 进行中";
}

const char* LineEnd(const char* p, int max_width, const lv_font_t* font = kBody) {
    int width = 0;
    while (*p) {
        const char* start = p;
        const uint32_t ch = utf8_next(&p);
        lv_font_glyph_dsc_t glyph{};
        width += lv_font_get_glyph_dsc(font, &glyph, ch, 0) ? glyph.adv_w : font->line_height / 2;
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

void DisplayDigit(const Paper& p, int x, int y, int digit, int scale, Color ink) {
    const auto& lines = kDisplayDigits[digit];
    for (int row = 0; row < 14; ++row) {
        for (int col = 0; col < 9; ++col) {
            if (lines[row] & (1 << (8 - col)))
                p.Fill(x + col * scale, y + row * scale, scale, scale, ink);
        }
    }
}

void LargeNumerals(const Paper& p, int x, int y, int value, int scale, Color ink) {
    DisplayDigit(p, x, y, value / 10, scale, ink);
    DisplayDigit(p, x + 10 * scale, y, value % 10, scale, ink);
}

// Shared cell boundaries preserve the single-pixel strokes on the 24 px grid.
void ScaledText(const Paper& p, int x, int y, const char* label, Color ink,
                const lv_font_t* font, int size) {
    const int base = font->line_height;
    int advance = 0;
    while (*label) {
        lv_font_glyph_dsc_t glyph{};
        if (!lv_font_get_glyph_dsc(font, &glyph, utf8_next(&label), 0)) {
            advance += base / 2;
            continue;
        }
        const auto* bitmap = rawdraw_get_glyph_bitmap(&glyph);
        if (bitmap) {
            const int row_bits = glyph.stride ? glyph.stride * 8 : glyph.box_w;
            const int top = base - font->base_line - glyph.ofs_y - glyph.box_h;
            for (int row = 0; row < glyph.box_h; ++row) {
                for (int col = 0; col < glyph.box_w; ++col) {
                    const int bit = row * row_bits + col;
                    if (!(bitmap[bit / 8] & (0x80 >> (bit % 8)))) continue;
                    const int left = advance + glyph.ofs_x + col;
                    const int dx = left * size / base, dy = (top + row) * size / base;
                    p.Fill(x + dx, y + dy, (left + 1) * size / base - dx, (top + row + 1) * size / base - dy, ink);
                }
            }
        }
        advance += glyph.adv_w;
        lv_font_glyph_release_draw_data(&glyph);
    }
}


struct Entries {
    std::vector<const planner::Task*> items;

    int Count() const { return static_cast<int>(items.size()); }
    int TodoCount() const {
        return std::count_if(items.begin(), items.end(), [](const auto* t) {return t->kind != planner::ItemKind::Holiday;});
    }
    int Open() const {
        return std::count_if(items.begin(), items.end(), [](const auto* task) { return (task->kind != planner::ItemKind::Holiday) && !task->done; });
    }
};

bool UsesCompletionDay(const planner::Task& t) {
    return t.done && t.completed_date && (t.kind == planner::ItemKind::Todo || t.kind == planner::ItemKind::Checklist);
}

int DisplayDate(const planner::Task& t) {
    return UsesCompletionDay(t) ? t.completed_date : t.date;
}

Entries Between(const Tasks& tasks, int first, int last) {
    Entries entries;
    for (const auto& task : tasks) {
        const bool in_period = UsesCompletionDay(task) ? first <= task.completed_date && task.completed_date <= last
                                                       : planner::IntersectsDates(task, first, last);
        if (in_period) entries.items.push_back(&task);
    }
    if (first == last) std::stable_partition(entries.items.begin(), entries.items.end(), [](const auto* t) { return t->minutes < 0; });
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

void ItemMark(const Paper& p, int x, int y, const planner::Task& item, Color ink, Color paper) {
    if (item.kind != planner::ItemKind::Holiday) { Check(p, x, y, item.done, ink, paper); return; }
    DrawRectBorder(p.fb, p.w, {x, y+2, 13, 11}, 1, ink);
    p.Fill(x, y+2, 13, 3, ink);
    p.Fill(x+3, y, 2, 3, ink);
    p.Fill(x+8, y, 2, 3, ink);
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

void Header(const Paper& p, PlannerView view, int date, const DeviceIndicators& indicators, bool browsing_dates) {
    p.Fill(0, 0, p.w, 40, BLACK);
    // A two-ring tear-off sheet, drawn on the physical pixel grid.
    p.Fill(15, 12, 22, 20, YELLOW);
    p.Fill(15, 12, 22, 6, RED);
    p.Fill(19, 8, 3, 6, WHITE);
    p.Fill(29, 8, 3, 6, WHITE);
    p.Fill(20, 22, 11, 3, BLACK);
    ScaledText(p, 46, 8, browsing_dates ? "翻日历" : "日程簿", WHITE, kBody, 24);
    if (date) {
        p.Fill(128, 12, 1, 16, WHITE);
        p.Text(139, 12, std::to_string(date / 10000), kBody, YELLOW);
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

void Notice(const Paper& p, const std::string& notice, bool is_error) {
    if (!notice.empty()) {
        p.Fill(0, kFooterY, p.w, p.h - kFooterY, BLACK);
        if (is_error) {
            p.Fill(13, kFooterY + 5, 19, 18, RED);
            p.Text(18, kFooterY + 6, "!", kBody, WHITE);
        } else {
            p.Fill(13, kFooterY + 5, 19, 18, YELLOW);
            Check(p, 16, kFooterY + 8, true, BLACK, YELLOW);
        }
        p.Text(40, kFooterY + 6, Fit(notice, 345), kBody, WHITE);
    }
}

void Totals(const Paper& p, const Entries& entries, int x, int y, int width) {
    const int pending = entries.Open();
    const int half = width / 2;
    p.Fill(x, y, width, 34, YELLOW);
    p.Fill(x + half, y + 7, 1, 20, BLACK);
    p.Text(x + 8, y + 9, "待办");
    p.Right(x + half - 8, y + 9, std::to_string(pending));
    p.Text(x + half + 8, y + 9, "完成");
    p.Right(x + width - 8, y + 9, std::to_string(entries.TodoCount() - pending));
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

bool InDayBoard(const planner::Task& item) {
    return item.kind == planner::ItemKind::Holiday;
}

void Day(const Paper& p, int date, int today, const Entries& entries, const Tasks& tasks, int selection,
         int bottom, const BoardFrame& frame, int minute, const NextDaySection& next_day) {
    constexpr int x = 148, right = 392;
    Entries list, board;
    int pick = -1, focused_board = -1;
    for (int i = 0; i < entries.Count(); ++i) {
        const auto* item = entries.items[i];
        const bool info = InDayBoard(*item);
        auto& group = info ? board : list;
        if (i == selection) (info ? focused_board : pick) = group.Count();
        group.items.push_back(item);
    }
    const Entries ahead{next_day.items};
    const auto info = DescribePlannerDay(date);
    const auto official = almanac::Lookup(date);
    const int total = list.TodoCount(), completed = total - list.Open();
    constexpr int card_w = 128;
    const int progress_y = bottom - 34;
    const int context_y = progress_y - (official.leave.empty() ? 45 : 63);
    const int weekday_y = context_y - 23;
    p.Fill(kMargin, 48, card_w, context_y - 48, RED);
    p.Text(18, 56, std::to_string(date / 100 % 100) + " 月", kBody, WHITE);
    if (date == today) {
        p.Fill(84, 52, 44, 23, BLACK);
        p.Text(90, 55, "今天", kBody, YELLOW);
    }
    const int scale = std::clamp((weekday_y - 81) / 14, 4, 6);
    const int digit_y = 78 + (weekday_y - 78 - 14 * scale) / 2;
    LargeNumerals(p, kMargin + (card_w - 19 * scale) / 2, digit_y, date % 100, scale, WHITE);
    p.Text(48, weekday_y, std::string("星期") + kWeekdays[planner::Weekday(date)], kBody, WHITE);
    p.Fill(kMargin, context_y, card_w, progress_y - context_y, YELLOW);
    auto context_line = [&](int y, const std::string& text) {
        const auto label = Fit(text, card_w - 8);
        p.Text(kMargin + (card_w - MeasureTextWidth(label.c_str(), kBody)) / 2, y, label);
    };
    context_line(context_y + 4, info.lunar);
    context_line(context_y + 23, info.seasonal);
    if (!official.leave.empty()) context_line(context_y + 42, official.leave);
    p.Fill(kMargin, progress_y, card_w, 34, BLACK);
    p.Text(18, progress_y + 3, "完成", kBody, WHITE);
    p.Right(126, progress_y + 3, std::to_string(completed) + "/" + std::to_string(total), YELLOW);
    DrawRectBorder(p.fb, p.w, {18, progress_y + 22, 108, 6}, 1, WHITE);
    if (completed) p.Fill(20, progress_y + 24, 104 * completed / total, 2, YELLOW);

    const int count = list.Count();
    constexpr int top = 86, title_x = x + 23;
    const bool evening = next_day.date != 0;
    constexpr int row_h = 25;
    // The board is its band and one line, which ends level with the date card:
    // a second line for a long title left a blank strip under most entries.
    const int board_y = bottom - 44;
    const int space = board_y - 4 - top;
    // A chip at the right end of a section's last row counts what is below it.
    auto title_width = [&](const planner::Task& t, int viewed, int chip) {
        const auto clock = When(t, viewed);
        return right - title_x - 6 - (clock.empty() ? 0 : MeasureTextWidth(clock.c_str(), kBody) + 8)
               - (viewed == today && planner::Overdue(t, today, minute) ? 36 : 0) - (chip ? chip + 4 : 0);
    };
    auto title_lines = [&](const planner::Task& t, int viewed) {
        int lines = 1;
        const char* cursor = t.title.c_str();
        while (*cursor) {
            cursor = LineEnd(cursor, title_width(t, viewed, 0));
            if (*cursor) ++lines;
        }
        return lines;
    };
    // Rows [first, first + n) of `group` as seen on `viewed`, from `y`; the
    // focused one shows its whole title. Returns the y below them.
    auto draw_rows = [&](const Entries& group, int first, int n, int focus, int extra_lines, int viewed, int y,
                         int more) {
        for (int i = first; i < std::min(group.Count(), first + n); ++i) {
            const auto& item = *group.items[i];
            const bool focused = i == focus;
            const int lines = focused ? 1 + extra_lines : 1;
            const int h = row_h + 16 * (lines - 1);
            const bool late = viewed == today && planner::Overdue(item, today, minute);
            const auto chip_label = more > 0 && i + 1 == first + n ? "+" + std::to_string(more) : std::string();
            const int chip = chip_label.empty() ? 0 : MeasureTextWidth(chip_label.c_str(), kBody) + 8;
            const Color paper = focused ? BLACK : WHITE;
            const Color ink = focused ? WHITE : BLACK;
            p.Fill(x, y, right - x, h - 2, paper);
            if (viewed == date) {
                ItemMark(p, x + 4, y + 5, item, ink, paper);
            } else {
                // The next day's rows cannot be checked here: 明 instead of a box.
                p.Fill(x + 2, y + 3, 18, 18, YELLOW);
                p.Text(x + 3, y + 4, "明");
            }
            int left = title_x;
            if (late) {
                // A short dotted rail and a text label survive monochrome refresh.
                const Color accent = focused ? WHITE : RED;
                for (int dot = y + 3; dot < y + h - 3; dot += 4)
                    p.Fill(x, dot, 2, 2, accent);
                p.Text(left, y + 4, "逾期", kBody, accent);
                left += 36;
            }
            if (chip) {
                p.Fill(right - 4 - chip, y + 3, chip, 17, BLACK);
                p.Text(right - chip, y + 4, chip_label, kBody, YELLOW);
            }
            const auto clock = When(item, viewed);
            if (!clock.empty()) p.Right(right - 4 - (chip ? chip + 4 : 0), y + 4, clock, focused ? YELLOW : RED);
            const int width = title_width(item, viewed, chip);
            const char* title = item.title.c_str();
            for (int line = 0; line < lines; ++line) {
                const char* end = LineEnd(title, width);
                p.Text(left, y + 4 + 16 * line, line + 1 == lines ? Fit(title, width) : std::string(title, end), kBody,
                       ink);
                title = end;
            }
            y += h;
        }
        return y;
    };
    auto list_header = [&](const std::string& label) {
        p.Fill(x, 48, right - x, 34, YELLOW);
        p.Fill(x + 8, 55, 3, 20, BLACK);
        p.Text(x + 18, 57, "当日清单");
        p.Right(right - 8, 57, label);
    };
    auto empty_sheet = [&] {
        SheetIllustration(p, x + 7, top + 15);
        p.Text(x + 81, top + 21, "当天无待办");
        p.Text(x + 81, top + 45, "按住 BOOT 说话");
    };
    const auto position = [](int index, int total) {
        return std::to_string(index + 1) + "/" + std::to_string(total);
    };

    if (!evening) {
        list_header(pick < 0 ? std::to_string(count) + " 项" : position(pick, count));
        if (!count) empty_sheet();
        // Reserve room for the whole selected title before choosing its neighbours.
        const int focus_lines = pick >= 0 ? title_lines(*list.items[pick], date) : 1;
        const int extra_lines = std::min(focus_lines - 1, (space - row_h) / 16);
        const int visible = std::max(1, (space - 16 * extra_lines) / row_h);
        const int first = std::clamp(pick - visible / 2, 0, std::max(0, count - visible));
        draw_rows(list, first, visible, pick, extra_lines, date, top, 0);
    } else {
        // A plain rule parts the days: two pixels of ink with room around them.
        constexpr int rule_space = 6, sheet_h = 74;
        const int area = space - rule_space;
        const int ahead_count = ahead.Count();
        const int focus_lines = pick >= 0 ? title_lines(*list.items[pick], date) : 1;
        // The focused title may grow, but never past room for one more row.
        const int extra_lines = std::clamp(focus_lines - 1, 0, std::max(0, (area - 2 * row_h) / 16));
        const int fit = std::max(2, (area - 16 * extra_lines) / row_h);
        const auto split = SplitDayRows(fit, list.Open(), count, ahead_count, pick >= 0);
        list_header(pick >= 0                   ? position(pick, count)
                    : count && split.today == 0 ? std::string("已全部完成")
                                                : std::to_string(count) + " 项");
        int y = top;
        if (count) {
            const int first = pick >= 0 ? std::clamp(pick - split.today / 2, 0, std::max(0, count - split.today)) : 0;
            // Completed items are below the open ones and only shown in spare
            // room, so the chip counts the open items that did not fit.
            int open_below = 0;
            for (int i = first + split.today; pick < 0 && i < count; ++i) open_below += !list.items[i]->done;
            y = draw_rows(list, first, split.today, pick, extra_lines, date, y, open_below);
        } else if (!ahead_count && area >= sheet_h) {
            empty_sheet();
            y += sheet_h;
        } else if (fit - split.next >= 1) {
            p.Text(title_x, y + 4, "当天无待办");
            y += row_h;
        }
        // A free tomorrow is worth a row when there is one to spare.
        const bool free_day = !ahead_count && top + space - y >= rule_space + row_h;
        if (y > top && (ahead_count || free_day)) p.Fill(x, y + 2, right - x, 2, BLACK);
        if (y > top) y += rule_space;
        if (free_day) {
            p.Fill(x + 2, y + 3, 18, 18, YELLOW);
            p.Text(x + 3, y + 4, "明");
            p.Text(title_x, y + 4, "无待办");
        }
        draw_rows(ahead, 0, split.next, -1, 0, next_day.date, y, ahead_count - split.next);
    }

    const bool upcoming = board.items.empty();
    if (upcoming) board.items = NextAnniversaries(tasks, date);
    const bool live = !frame.live.text.empty();
    const int available = board.Count() + int(live);
    int index = bulletin::Index(frame.now, available, frame.live,frame.offset_minutes,frame.period);
    if (focused_board >= 0 && frame.manual_focus) index = focused_board + int(live);
    const bool show_live = live && index == 0;
    p.Fill(x, board_y, right - x, 22, BLACK);
    p.Text(x + 6, board_y + 3, show_live ? "实时资讯" : "纪念日与资讯", kBody, YELLOW);
    if (available > 1) p.Right(right - 6, board_y + 3, std::to_string(index + 1) + "/" + std::to_string(available), WHITE);
    std::string title;
    bool holiday = false;
    if (show_live)
        title = frame.live.text;
    else if (available) {
        const auto& item = *board.items[index - int(live)];
        title = upcoming ? "还有" + std::to_string(planner::DaysBetween(date, item.date)) + "天  " + item.title : item.title;
        holiday = item.kind == planner::ItemKind::Holiday;
    } else {
        title = "暂无纪念日";
    }
    const int text_x = x + (holiday ? 14 : 6);
    if (holiday) p.Fill(x + 5, board_y + 28, 4, 13, RED);
    if (focused_board >= 0 && frame.manual_focus && !show_live) p.Fill(x, board_y + 24, 3, 20, RED);
    p.Text(text_x, board_y + 26, Fit(title, right - text_x));
}

// The weekly row has room for one interval and one reminder inside it.
std::pair<const planner::Task*, const planner::Task*> OverlapOnDay(const Entries& day, int date) {
    for (const auto* span : day.items) {
        if (span->minutes < 0 || !span->end_date || span->done) continue;
        for (const auto* point : day.items) {
            if (point->done || point->end_date || point->minutes < 0) continue;
            if ((span->date < date || point->minutes >= span->minutes) &&
                (span->end_date > date || point->minutes < span->end_minutes)) return {span, point};
        }
    }
    return {};
}

void Week(const Paper& p, int date, int today, const Tasks& tasks, int bottom, const planner::Task* focus) {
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
    const int row_h = (bottom - top) / 7;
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
                ItemMark(p, col + 8, y + 6, *task, ink, paper);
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
        if (focus && d == std::max(monday, DisplayDate(*focus)))
            DrawRectBorder(p.fb, p.w, {kMargin, y, col - kMargin, row_h}, 2, ink);
        if (index != 6) p.Rule(kMargin, 391, y + row_h - 1);
    }
}

void Month(const Paper& p, int date, int today, const Tasks& tasks, int bottom, const planner::Task* focus) {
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
    for (int col = 0; col < 7; ++col) {
        const int left = kMargin + col * grid_w / 7;
        const int width = (col + 1) * grid_w / 7 - col * grid_w / 7;
        const bool weekend = col >= 5;
        p.Fill(left, header, width, top - header, weekend ? YELLOW : BLACK);
        p.Text(left + (width - 16) / 2, header + 4, kWeekdays[col], kBody, weekend ? BLACK : WHITE);
        for (int row = 1; row <= rows; ++row)
            p.Rule(left + 1, left + width - 2, top + row * (bottom - top) / rows - 1);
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
        const Color paper = is_today ? RED : WHITE;
        if (is_today) p.Fill(x + 1, y, width - 2, height - 1, paper);
        if (focus && d == std::max(first, DisplayDate(*focus)))
            DrawRectBorder(p.fb, p.w, {x + 1, y, width - 2, height - 1}, 1, ink);

        // Center in the usable cell above the horizontal separator. The
        // corner marker has the same footprint even in a six-week layout.
        const int digit_width = number < 10 ? 9 : 19;
        const int digit_x = x + (width - digit_width) / 2;
        const int digit_y = y + (height - 1 - 14) / 2;
        if (number < 10) DisplayDigit(p, digit_x, digit_y, number, 1, ink);
        else LargeNumerals(p, digit_x, digit_y, number, 1, ink);
        const int total = day.TodoCount();
        if (day.Count() > total) p.Fill(x + 4, digit_y + 3, 2, 8, is_today ? YELLOW : RED);

        const int open = day.Open();
        if (open) {
            const bool overflow = open > 9;
            const int badge_width = overflow ? 14 : 10;
            const int left = x + width - 3 - badge_width;
            const int badge_y = y + height - 17;
            const Color badge_ink = is_today ? BLACK : WHITE;
            p.Fill(left, badge_y, badge_width, 14, is_today ? YELLOW : BLACK);
            p.Text(left + 1, badge_y - 2, std::to_string(std::min(open, 9)), kBody, badge_ink);
            if (overflow) {
                p.Fill(left + 8, badge_y + 10, 5, 1, badge_ink);
                p.Fill(left + 10, badge_y + 8, 1, 5, badge_ink);
            }
        } else if (total) {
            const int left = x + width - 13;
            const int mark_y = y + height - 14;
            for (int dy = 0; dy < 2; ++dy) {
                DrawLine(p.fb, p.w, {left, mark_y + 3 + dy}, {left + 3, mark_y + 6 + dy}, ink);
                DrawLine(p.fb, p.w, {left + 3, mark_y + 6 + dy}, {left + 9, mark_y + dy}, ink);
            }
        }
    }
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

std::vector<const planner::Task*> NextAnniversaries(const std::vector<planner::Task>& tasks, int date) {
    std::vector<const planner::Task*> result;
    int nearest = 0;
    for (const auto& t : tasks) {
        if (!InDayBoard(t) || t.date <= date || (nearest && t.date > nearest)) continue;
        if (t.date != nearest) { nearest = t.date; result.clear(); }
        result.push_back(&t);
    }
    return result;
}

std::vector<const planner::Task*> NextDayItems(int next_date, const Tasks& tasks, int today, int minute) {
    auto rows = PlannerPeriodTasks(PlannerView::Day, next_date, tasks, today, minute);
    std::erase_if(rows, [&](const auto* t) {
        return InDayBoard(*t) || t->done || planner::IntersectsDates(*t, today, today);
    });
    // By the clock alone: the day list puts to-dos before calendar events, which
    // would hide an 08:30 meeting behind an afternoon to-do here. All-day items
    // (-1) still lead; ties keep the day list's order.
    std::stable_sort(rows.begin(), rows.end(), [](const auto* a, const auto* b) { return a->minutes < b->minutes; });
    return rows;
}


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

PlannerDayInfo DescribePlannerDay(int date) {
    PlannerDayInfo info;
    if (!planner::ValidDate(date)) return info;
    const int year = date / 10000, month = date / 100 % 100, day = date % 100;
    const auto lunar = Calendar::ToLunarDate(year, month, day);
    if (lunar.lunar_year) {
        info.lunar = std::string(lunar.is_leap_month ? "闰" : "")
            + Calendar::GetLunarMonthName(lunar.lunar_month) + Calendar::GetLunarDayName(lunar.lunar_day);
    }
    const auto published=almanac::Lookup(date);
    if (!published.lunar.empty()) info.lunar=published.lunar;
    // Festival names are civil/lunar dates, not a claim about official leave
    // or compensatory working days, which require a current holiday calendar.
    if (month == 1 && day == 1) info.seasonal = "元旦";
    else if (month == 5 && day == 1) info.seasonal = "劳动节";
    else if (month == 10 && day == 1) info.seasonal = "国庆节";
    else if (lunar.lunar_year && !lunar.is_leap_month) {
        const int festival = lunar.lunar_month * 100 + lunar.lunar_day;
        switch (festival) {
        case 101: info.seasonal = "春节"; break;
        case 115: info.seasonal = "元宵节"; break;
        case 505: info.seasonal = "端午节"; break;
        case 707: info.seasonal = "七夕"; break;
        case 815: info.seasonal = "中秋节"; break;
        case 909: info.seasonal = "重阳节"; break;
        case 1208: info.seasonal = "腊八节"; break;
        }
        if (lunar.lunar_month == 12 && lunar.lunar_day >= 29) {
            const int next = planner::AddDays(date, 1);
            const auto following = Calendar::ToLunarDate(next / 10000, next / 100 % 100, next % 100);
            if (following.lunar_month == 1 && following.lunar_day == 1) info.seasonal = "除夕";
        }
    }
    auto solar=[&](int d) -> std::string {
        const auto data=d==date?published:almanac::Lookup(d);
        if (data.published_terms) return data.term;
        const char* term=Calendar::GetSolarTerm(d/10000,d/100%100,d%100);return term?term:"";
    };
    if (auto term=solar(date); !term.empty()) {
        if (!info.seasonal.empty()) info.seasonal += " · ";
        info.seasonal += term;
    }
    info.occasion = !info.seasonal.empty();
    if (!info.occasion) {
        for (int ahead = 1; ahead <= 21; ++ahead) {
            const int next = planner::AddDays(date, ahead);
            if (!next) break;
            if (auto term=solar(next); !term.empty()) {
                info.seasonal = std::string(term) + " " + std::to_string(ahead) + "天后";
                break;
            }
        }
    }
    return info;
}

std::vector<const planner::Task*> PlannerPeriodTasks(PlannerView view, int date, const Tasks& tasks,
                                                     int today, int minute) {
    if (!planner::ValidDate(date)) return {};
    if (view == PlannerView::Day) {
        auto rows = Between(tasks, date, date).items;
        for (const auto& t : tasks) {
            const bool carried = date == today && t.date < date && planner::Overdue(t, today, minute);
            const bool checked_event = t.kind == planner::ItemKind::Calendar && t.done && t.completed_date == date;
            if ((carried || checked_event) && !planner::IntersectsDates(t, date, date)) rows.push_back(&t);
        }
        auto rank = [&](const planner::Task* t) {
            if (InDayBoard(*t)) return 5;
            if (t->done) return 4;
            if (date == today && planner::Overdue(*t, today, minute)) return 0;
            if (t->undated) return 3;
            return t->kind == planner::ItemKind::Calendar ? 2 : 1;
        };
        std::stable_sort(rows.begin(), rows.end(), [&](const auto* a, const auto* b) {
            if (a->done && b->done && !InDayBoard(*a) && !InDayBoard(*b) &&
                std::tie(a->completed_date, a->completion_order) != std::tie(b->completed_date, b->completion_order))
                return std::tie(a->completed_date, a->completion_order) > std::tie(b->completed_date, b->completion_order);
            return std::tuple(rank(a), a->date, a->minutes, a->id) <
                   std::tuple(rank(b), b->date, b->minutes, b->id);
        });
        return rows;
    }
    if (view == PlannerView::Week) {
        const int first = planner::MondayOfWeek(date);
        const int last = planner::AddDays(first, 6);
        return Between(tasks, first, last ? last : 99991231).items;
    }
    const int first = date - date % 100 + 1;
    return Between(tasks, first, first + planner::DaysInMonth(date / 10000, date / 100 % 100) - 1).items;
}

void DrawPlanner(uint8_t* fb, int width, int height, PlannerView view, int date,
                 int today, const Tasks& tasks, int selected_task,
                 const std::string& notice, bool notice_is_error,
                 const DeviceIndicators& indicators, bool browsing_dates,const BoardFrame& board,
                 const std::vector<const planner::Task*>* displayed_items, const NextDaySection& next_day) {
    if (!fb || width != 400 || height != 300) return;
    const Paper p{fb, width, height};
    SetFramebufferHeightHint(height);
    std::memset(fb, 0x55, (width + 3) / 4 * height);
    const bool valid = planner::ValidDate(date);
    int bottom = (notice.empty() ? height : kFooterY) - 6;
    Header(p, view, valid ? date : 0, indicators, browsing_dates);
    time_t now = board.now ? board.now : time(nullptr);
    struct tm local{};
    const int minute = localtime_r(&now,&local) ? local.tm_hour*60+local.tm_min : -1;
    const NextDaySection none;
    const auto& section = view == PlannerView::Day && date == today ? next_day : none;
    const Entries period{displayed_items ? *displayed_items : PlannerPeriodTasks(view, date, tasks, today, minute)};
    const auto* focus = selected_task >= 0 && selected_task < period.Count() ? period.items[selected_task] : nullptr;
    if (view != PlannerView::Day && focus) {
        p.Fill(kMargin, bottom - 26, 384, 26, BLACK);
        ItemMark(p, 14, bottom - 20, *focus, WHITE, BLACK);
        const int focus_date = DisplayDate(*focus);
        const bool show_time = focus->minutes >= 0 && planner::IntersectsDates(*focus, focus_date, focus_date);
        const auto label = MonthDay(focus_date) + " " + (show_time ? TimeLabel(focus->minutes) : "") + " ";
        const int title_x = 36 + MeasureTextWidth(label.c_str(), kBody);
        const auto pos = std::to_string(selected_task + 1) + "/" + std::to_string(period.Count());
        p.Text(36, bottom - 21, label, kBody, YELLOW);
        p.Text(title_x, bottom - 21, Fit(focus->title, 380 - title_x - MeasureTextWidth(pos.c_str(), kBody)), kBody, WHITE);
        p.Right(386, bottom - 21, pos, YELLOW);
        bottom -= 30;
    }
    if (!valid) {
        ClockSetup(p);
    } else {
        switch (view) {
        case PlannerView::Day:
            Day(p, date, today, period, tasks, selected_task, bottom, board, minute, section);
            break;
        case PlannerView::Week:
            Week(p, date, today, tasks, bottom, focus);
            break;
        case PlannerView::Month:
            Month(p, date, today, tasks, bottom, focus);
            break;
        }
    }
    Notice(p, notice, notice_is_error);
}

namespace {
void ModeIcon(const Paper& p, DesktopMenuItem item, int x, int y, Color ink, Color paper) {
    auto box = [&](int dx, int dy, int w, int h) { DrawRectBorder(p.fb, p.w, {x + dx, y + dy, w, h}, 2, ink); };
    switch (item) {
        case DesktopMenuItem::Planner:
            box(2, 4, 26, 23);
            p.Fill(x + 2, y + 10, 26, 2, ink);
            for (int dx : {8, 20}) p.Fill(x + dx, y + 1, 3, 6, ink);
            for (int dx : {7, 14, 21}) p.Fill(x + dx, y + 16, 3, 4, ink);
            break;
        case DesktopMenuItem::Gallery:
            box(0, 2, 30, 25);
            DrawCircle(p.fb, p.w, {x + 21, y + 9}, 3, ink);
            for (int i = 0; i < 14; ++i) p.Fill(x + 3 + i, y + 21 - std::min(i, 13 - i), 2, 3, ink);
            break;
        case DesktopMenuItem::Web:
            box(0, 3, 30, 23);
            p.Fill(x + 1, y + 9, 28, 2, ink);
            p.Fill(x + 5, y + 6, 3, 1, ink);
            p.Fill(x + 10, y + 6, 3, 1, ink);
            break;
        case DesktopMenuItem::Settings:
            for (int i = 0; i < 3; ++i) {
                const int yy = y + 5 + i * 9;
                p.Fill(x, yy, 29, 2, ink);
                p.Fill(x + (i == 1 ? 18 : 6), yy - 3, 6, 8, ink);
                p.Fill(x + (i == 1 ? 20 : 8), yy - 1, 2, 4, paper);
            }
            break;
        case DesktopMenuItem::Voice:
            for (int i = 0; i < 5; ++i) {
                constexpr int bars[] = {8, 18, 28, 14, 8};
                p.Fill(x + 1 + i * 6, y + (28 - bars[i]) / 2, 3, bars[i], ink);
            }
            break;
        case DesktopMenuItem::Help:
            DrawCircleBorder(p.fb, p.w, {x + 14, y + 14}, 13, 2, ink);
            p.Text(x + 11, y + 6, "?", kBody, ink);
            break;
    }
}
}  // namespace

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

    constexpr const char* labels[] = {"日程簿", "相册", "网页管理", "设置", "语音备忘", "按键帮助"};
    constexpr const char* details[] = {"日 / 周 / 月", "照片与轮播", "日程与照片", "网络与提醒", "按住 BOOT 说话", "操作说明"};
    static_assert(std::size(labels) == kDesktopMenuCount && std::size(details) == kDesktopMenuCount);
    for (int i = 0; i < kDesktopMenuCount; ++i) {
        const auto item = static_cast<DesktopMenuItem>(i);
        const int y = 52 + i * 36;
        const bool selected = item == cursor;
        const Color ink = BLACK;
        p.Fill(8, y, 42, 34, selected ? BLACK : YELLOW);
        ModeIcon(p, item, 14, y + 3, selected ? YELLOW : BLACK, selected ? BLACK : YELLOW);
        if (selected) {
            DrawRectBorder(fb, width, {50, y, 342, 34}, 2, BLACK);
            p.Fill(50, y, 5, 34, RED);
        }
        const bool home = item == (planner_home ? DesktopMenuItem::Planner : DesktopMenuItem::Gallery);
        p.Text(62, y + 9, labels[i], kBody, ink);
        if (home || (item == DesktopMenuItem::Web && web_running)) {
            const char* state = home ? "待机桌面" : "服务已开";
            p.Fill(142, y + 6, 76, 22, BLACK);
            p.Text(148, y + 9, state, kBody, YELLOW);
        }
        p.Right(382, y + 9, details[i], ink);
        if (!selected) p.Rule(52, 391, y + 33);
    }
    p.Fill(0, kFooterY, width, height - kFooterY, BLACK);
    if (save_failed) {
        p.Text(14, kFooterY + 6, "桌面未保存，短按 BOOT 重试", kBody, YELLOW);
        return;
    }
    DrawFooterHints(fb, width, height, {{"上下", "选择"}, {"BOOT", "打开"}, {"长按上", "返回"}});
}

void DrawDueReminder(uint8_t* fb, int width, int height, const reminder::Notice& notice,
                     size_t index, size_t count) {
    if (!fb || width != 400 || height != 300) return;
    const Paper p{fb, width, height};
    SetFramebufferHeightHint(height);
    p.Fill(0, 0, width, height, WHITE);
    p.Fill(0, 0, width, 40, BLACK);
    p.Fill(12, 11, 4, 18, YELLOW);
    p.Text(24, 12, "到期提醒", kBody, WHITE);
    if (count > 1) p.Right(width - 14, 12, std::to_string(index + 1) + " / " + std::to_string(count), YELLOW);

    const bool interval = notice.end_date > 0 && notice.end_minutes >= 0;
    const Color time_ink = notice.calendar ? BLACK : WHITE;
    p.Fill(0, 40, width, 82, notice.calendar ? YELLOW : RED);
    p.Text(16, 48, notice.calendar ? "日程开始" : interval ? "待办开始" : "待办提醒", kBody, time_ink);
    const int minute = std::clamp(notice.minutes, 0, 1439);
    LargeNumerals(p, 16, 74, minute / 60, 3, time_ink);
    p.Fill(79, 84, 4, 4, time_ink);
    p.Fill(79, 101, 4, 4, time_ink);
    LargeNumerals(p, 89, 74, minute % 60, 3, time_ink);
    if (planner::ValidDate(notice.date)) {
        p.Right(384, 68, std::to_string(notice.date / 10000) + "." + MonthDay(notice.date), time_ink);
        p.Right(384, 95, std::string("星期") + kWeekdays[planner::Weekday(notice.date)], time_ink);
    }

    // Use the already linked 24 px face at its native resolution. A title
    // containing an uncovered character uses the broader planner face throughout.
    const char* title = notice.title.c_str();
    const lv_font_t* title_font = &SourceHanSansSC_Medium_slim;
    for (const char* ch = title; *ch;) {
        lv_font_glyph_dsc_t glyph{};
        if (!lv_font_get_glyph_dsc(title_font, &glyph, utf8_next(&ch), 0) || glyph.is_placeholder) {
            title_font = kBody;
            break;
        }
    }
    for (const int size : {32, 24, 16}) {
        const auto* font = size == 16 ? kBody : title_font;
        const int width_units = 368 * font->line_height / size;
        const int lines = size == 32 ? 2 : size == 24 ? 3 : 4;
        const char* end = title;
        for (int n = 0; n < lines && *end; ++n) end = LineEnd(end, width_units, font);
        if (*end && size > 16) continue;
        for (int line = 0; *title && line < lines; ++line) {
            end = LineEnd(title, width_units, font);
            const std::string text(title, end);
            const int y = 132 + line * (size == 16 ? 19 : size + 2);
            if (size == font->line_height) p.Text(16, y, text, font, BLACK);
            else ScaledText(p, 16, y, text.c_str(), BLACK, font, size);
            title = end;
        }
        break;
    }
    if (interval) {
        std::string end;
        if (notice.end_date != notice.date) {
            if (notice.end_date / 10000 != notice.date / 10000) end = std::to_string(notice.end_date / 10000) + ".";
            end += MonthDay(notice.end_date) + " ";
        }
        p.Text(16, 212, "结束  " + end + TimeLabel(notice.end_minutes), kBody, RED);
    }
    p.Rule(16, 383, 239);
    p.Text(16, 248, "稍后自动收起，完成后可在清单勾选");
    if (count > 1) DrawFooterHints(fb, width, height, {{"上下", "切换"}, {"BOOT", "收起"}, {"长按上", "收起"}});
    else DrawFooterHints(fb, width, height, {{"BOOT", "收起"}, {"长按上", "收起"}});
}

void DrawKeyHelp(uint8_t* fb, int width, int height, int page, const DeviceIndicators& indicators) {
    struct HelpPage {
        const char* title;
        const char* lines[6];
    };
    static constexpr HelpPage pages[] = {
        {"日程簿", {"下键选首项，上键选末项", "选中后短按 BOOT 勾选或撤销",
                    "双击 BOOT 切换到翻日历，再双击退出", "翻日历时上下键翻日、周或月",
                    "翻日历时短按 BOOT 切换日、周、月", "长按上或静置 20 秒，回今天并取消选中"}},
        {"设置与桌面", {"设置页上下键切换标签", "短按 BOOT 进入该标签的选项",
                        "上下键选一项，短按 BOOT 执行", "长按上键逐级返回",
                        "长按下键打开桌面菜单", "同时长按上下键进入 Wi-Fi 配网"}},
        {"语音、相册与提醒", {"日程、相册、语音页可按住 BOOT 录音", "开始提示后说话，松手结束，最长 30 秒",
                              "仅屏显或关闭时看指示灯", "相册上下键翻图，短按 BOOT 切全屏",
                              "到期提醒用上下键切换，按 BOOT 收起", "网页管理可修改事项标题和时间"}},
    };
    static_assert(std::size(pages) == kHelpPageCount);
    const auto& help = pages[page];
    const Paper p{fb, width, height};
    SetFramebufferHeightHint(height);
    std::memset(fb, 0x55, (width + 3) / 4 * height);
    p.Fill(0, 0, width, 40, BLACK);
    p.Text(14, 12, "按键帮助", kBody, WHITE);
    DrawHeaderStatus(fb, width, height, width - 10, 8, indicators);
    p.Fill(8, 48, width - 16, 30, YELLOW);
    p.Text(18, 55, help.title);
    p.Right(width - 18, 55, std::to_string(page + 1) + " / " + std::to_string(kHelpPageCount));
    for (int i = 0; i < 6; ++i) p.Text(16, 90 + 29 * i, help.lines[i]);
    DrawFooterHints(fb, width, height, {{"上下", "翻页"}, {"BOOT", "返回菜单"}});
}

}  // namespace rawdraw
