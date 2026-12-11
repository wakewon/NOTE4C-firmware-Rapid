#pragma once

#include "common/planner.h"
#include "common/reminders.h"
#include "rawdraw/rawdraw.h"
#include "common/calendar_bulletin.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace rawdraw {

// Device state shown in the headers of the pages that have no status bar.
// The alerts are decided by the application (with hysteresis on the battery)
// so a page only draws them.
struct DeviceIndicators {
    int battery_level = -1;  // -1 = unknown
    bool charging = false;
    bool battery_alert = false;  // low and not on external power
    bool network_alert = false;  // Wi-Fi is on but the last connection failed
};

// Key chips for the help page and time-sensitive notices.
using KeyHints = std::vector<std::pair<std::string, std::string>>;
constexpr int kFooterTop = 272;
void DrawFooterHints(uint8_t* fb, int width, int height, const KeyHints& hints);
// On a black header band, right-aligned at `right`, chips `top`..`top`+24:
// network alert, then the battery (a red empty cell on yellow when low).
// Returns the left edge of what was drawn.
int DrawHeaderStatus(uint8_t* fb, int width, int height, int right, int top,
                     const DeviceIndicators& indicators);
// Only the alerts, centred on `center_x`; nothing at all when all is well.
void DrawHeaderAlerts(uint8_t* fb, int width, int height, int center_x, int top,
                      const DeviceIndicators& indicators);

enum class PlannerView : uint8_t { Day, Week, Month };

// Offline date context, independent of tasks. The compact context band can
// later take a weather snapshot without changing the checklist's layout.
struct PlannerDayInfo {
    std::string lunar;
    std::string seasonal;
    bool occasion = false;
};
PlannerDayInfo DescribePlannerDay(int date);

std::vector<const planner::Task*> PlannerPeriodTasks(PlannerView view, int date,
                                                    const std::vector<planner::Task>& tasks, int today = 0, int minute = -1);

std::vector<const planner::Task*> NextAnniversaries(const std::vector<planner::Task>& tasks, int date);

// In the evening the day view of today also lists the next day's items under
// its own, past a plain rule, each marked 明 where a checkbox would be. They
// are only shown: the cursor stays on today's list, and the whole next day is
// a 翻日历 step away. A zero date means no section.
struct NextDaySection {
    int date = 0;
    std::vector<const planner::Task*> items;
};
// The next day's open items, all-day first and then by start time, without
// board entries or what is already on today's list (a range across midnight).
std::vector<const planner::Task*> NextDayItems(int next_date, const std::vector<planner::Task>& tasks,
                                               int today, int minute);

struct DaySplit {
    int today = 0;
    int next = 0;
    bool operator==(const DaySplit&) const = default;
};
// How many of `rows` go to today's list and to the next day's. At a glance the
// next day always keeps its first item, today's open items come next, then
// the rest of the next day (its morning first, the list being by time) and
// today's completed items only in what is left: an evening with much still
// open shows one item of tomorrow, a finished one as much of tomorrow as fits.
// With the cursor on today's list, that list is filled first.
constexpr DaySplit SplitDayRows(int rows, int today_open, int today_total, int next, bool cursor) {
    DaySplit s;
    auto give = [&](int& side, int want) {
        const int room = rows - s.today - s.next;
        const int add = want < room ? want : room;
        if (add > 0) side += add;
    };
    give(s.next, next < 1 ? next : 1);
    give(s.today, cursor ? today_total : today_open);
    give(s.next, next - s.next);
    give(s.today, today_total - s.today);
    return s;
}
static_assert(SplitDayRows(6, 7, 9, 3, false) == DaySplit{5, 1});  // much open: tomorrow's first only
static_assert(SplitDayRows(6, 2, 5, 3, false) == DaySplit{3, 3});  // completed give way to tomorrow
static_assert(SplitDayRows(6, 1, 5, 2, false) == DaySplit{4, 2});  // and fill what is left
static_assert(SplitDayRows(6, 0, 3, 7, false) == DaySplit{0, 6});  // all done: tomorrow takes it all
static_assert(SplitDayRows(6, 3, 3, 0, false) == DaySplit{3, 0});  // nothing tomorrow
static_assert(SplitDayRows(5, 4, 4, 2, false) == DaySplit{4, 1});  // under a notice
static_assert(SplitDayRows(6, 0, 4, 3, true) == DaySplit{4, 2});   // paging shows completed too
static_assert(SplitDayRows(6, 7, 9, 3, true) == DaySplit{5, 1});
static_assert(SplitDayRows(6, 0, 0, 9, true) == DaySplit{0, 6});

struct BoardFrame {
    int64_t now=0;
    bulletin::Message live;
    bool manual_focus=true;
    int offset_minutes=0;
    int period=bulletin::kPeriod;
};
// Dates use YYYYMMDD. A zero date displays the clock setup screen. Tasks are
// sorted by the store. A nonnegative selection indexes the items in the visible period.
// A temporary result or error reserves a band below the content.
void DrawPlanner(uint8_t* fb, int width, int height, PlannerView view,
                 int date, int today, const std::vector<planner::Task>& tasks,
                 int selected_task = -1, const std::string& notice = {},
                 bool notice_is_error = true, const DeviceIndicators& indicators = {},
                 bool browsing_dates = false, const BoardFrame& board = {},
                 const std::vector<const planner::Task*>* displayed_items = nullptr,
                 const NextDaySection& next_day = {});

void DrawDueReminder(uint8_t* fb, int width, int height, const reminder::Notice& notice,
                     size_t index, size_t count);

enum class DesktopMenuItem { Planner, Gallery, Web, Settings, Voice, Help };
constexpr int kDesktopMenuCount = static_cast<int>(DesktopMenuItem::Help) + 1;
constexpr int kHelpPageCount = 3;
void DrawKeyHelp(uint8_t* fb, int width, int height, int page, const DeviceIndicators& indicators);
constexpr DesktopMenuItem MoveDesktopCursor(DesktopMenuItem from, int direction) {
    return static_cast<DesktopMenuItem>((static_cast<int>(from) + direction + kDesktopMenuCount) % kDesktopMenuCount);
}
void DrawDesktopMenu(uint8_t* fb, int width, int height, DesktopMenuItem cursor,
                     bool planner_home, bool web_running, bool save_failed = false,
                     const DeviceIndicators& indicators = {});

}  // namespace rawdraw
