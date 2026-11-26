#pragma once

#include "common/planner.h"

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

// Every footer is one black band with the same key chips, so a key reads the
// same way on every page: 上下 move, BOOT confirms, 长按上 goes back,
// 长按下 opens the desktop menu, 按住 BOOT talks.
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

// Dates use YYYYMMDD. A zero date displays the clock setup screen. Tasks are
// sorted by the store. A nonnegative selection indexes the viewed day's tasks.
// A notice replaces the key hints: an error ("!") or a result (a tick).
void DrawPlanner(uint8_t* fb, int width, int height, PlannerView view,
                 int date, int today, const std::vector<planner::Task>& tasks,
                 int selected_task = -1, const std::string& notice = {},
                 bool notice_is_error = true, const DeviceIndicators& indicators = {});

enum class DesktopMenuItem { Planner, Gallery, Web, Settings, Voice };
constexpr int kDesktopMenuCount = 5;
constexpr DesktopMenuItem MoveDesktopCursor(DesktopMenuItem from, int direction) {
    return static_cast<DesktopMenuItem>((static_cast<int>(from) + direction + kDesktopMenuCount) % kDesktopMenuCount);
}
void DrawDesktopMenu(uint8_t* fb, int width, int height, DesktopMenuItem cursor,
                     bool planner_home, bool web_running, bool save_failed = false,
                     const DeviceIndicators& indicators = {});

}  // namespace rawdraw
