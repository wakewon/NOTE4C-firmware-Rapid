#pragma once

#include "common/planner.h"

#include <cstdint>
#include <string>
#include <vector>

namespace rawdraw {

enum class PlannerView : uint8_t { Day, Week, Month };

// Dates use YYYYMMDD. A zero date displays the clock setup screen. Tasks are
// sorted by the store. A nonnegative selection indexes the viewed day's tasks.
void DrawPlanner(uint8_t* fb, int width, int height, PlannerView view,
                 int date, int today, const std::vector<planner::Task>& tasks,
                 int selected_task = -1, const std::string& notice = {});

enum class DesktopMenuItem { Planner, Gallery, Web, Settings, Voice };
constexpr int kDesktopMenuCount = 5;
constexpr DesktopMenuItem MoveDesktopCursor(DesktopMenuItem from, int direction) {
    return static_cast<DesktopMenuItem>((static_cast<int>(from) + direction + kDesktopMenuCount) % kDesktopMenuCount);
}
void DrawDesktopMenu(uint8_t* fb, int width, int height, DesktopMenuItem cursor,
                     bool planner_home, bool web_running, bool save_failed = false);

}  // namespace rawdraw
