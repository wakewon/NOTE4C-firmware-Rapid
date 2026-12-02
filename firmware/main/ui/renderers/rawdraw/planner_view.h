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
                 const std::vector<const planner::Task*>* displayed_items = nullptr);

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
