#include "calendar_renderer.h"
#include "settings.h"

#include <algorithm>
#include <ctime>

namespace rawdraw {
namespace {
int Today() {
    time_t now = time(nullptr);
    struct tm local = {};
    if (!localtime_r(&now, &local) || local.tm_year < 120) return 0;
    int date = (1900 + local.tm_year) * 10000 + (1 + local.tm_mon) * 100 + local.tm_mday;
    return planner::ValidDate(date) ? date : 0;
}
}  // namespace

void CalendarRenderer::Init(int width, int height) {
    width_ = width;
    height_ = height;
    ReturnToToday();
    const int stored = Settings("display", false).GetInt("planner_view", 0);
    view_ = stored >= 0 && stored <= static_cast<int>(PlannerView::Month)
        ? static_cast<PlannerView>(stored) : PlannerView::Day;
}

bool CalendarRenderer::ReturnToToday() {
    const bool changed = browse_date_ != 0 || selected_id_ != 0 || save_failed_;
    browse_date_ = 0;
    selected_id_ = 0;
    save_failed_ = false;
    return changed;
}

bool CalendarRenderer::TasksChanged() const {
    return revision_ != planner::Revision();
}

void CalendarRenderer::LoadTasks() {
    if (loaded_ && !read_failed_ && !TasksChanged()) return;
    read_failed_ = !planner::ReadTasks(tasks_, &revision_);
    loaded_ = true;
}

void CalendarRenderer::Render(uint8_t* fb, int width, int height) {
    if (!fb) return;
    LoadTasks();
    const int today = Today();
    const int date = browse_date_ ? browse_date_ : today;
    int cursor = -1;
    int row = 0;
    for (const auto& task : tasks_) {
        if (task.date != date) continue;
        if (task.id == selected_id_) cursor = row;
        ++row;
    }
    if (cursor < 0) selected_id_ = 0;
    DrawPlanner(fb, width, height, view_, date, today, tasks_, cursor,
                read_failed_ ? "无法读取待办" : save_failed_ ? "保存失败" : "");
    needs_full_refresh_ = false;
}

PersistentDisplayDependencies CalendarRenderer::GetPersistentDisplayDependencies() const {
    return PersistentDependencyMask(PersistentDisplayDependency::PageDate);
}

bool CalendarRenderer::HandleInput(const ButtonEvent& event) {
    const int today = Today();
    const int date = browse_date_ ? browse_date_ : today;
    const auto key = event.type;
    save_failed_ = false;
    if (key == ButtonEvent::kUpLongPress && (selected_id_ || view_ != PlannerView::Day)) {
        if (selected_id_) {
            selected_id_ = 0;
            return true;
        }
        return ReturnToToday();
    }

    // Use the task ID that was on glass, even if a concurrent web edit
    // inserted a new row ahead of it. Never apply a press to its replacement.
    if (selected_id_ || key == ButtonEvent::kUpLongPress) {
        LoadTasks();
        if (read_failed_) return true;
        auto begin = std::lower_bound(tasks_.begin(), tasks_.end(), date,
            [](const auto& task, int value) { return task.date < value; });
        auto end = std::find_if(begin, tasks_.end(), [date](const auto& task) {
            return task.date != date;
        });
        if (key == ButtonEvent::kUpLongPress) {
            if (begin == end) return ReturnToToday();
            selected_id_ = begin->id;
            return true;
        }
        auto item = std::find_if(begin, end, [this](const auto& task) {
            return task.id == selected_id_;
        });
        if (item == end) { selected_id_ = 0; return true; }
        if (key == ButtonEvent::kBootClick) {
            save_failed_ = !planner::SetDone(item->id, !item->done);
        } else if (key == ButtonEvent::kUpClick) {
            selected_id_ = (item == begin ? end - 1 : item - 1)->id;
        } else if (key == ButtonEvent::kDownClick) {
            selected_id_ = (item + 1 == end ? begin : item + 1)->id;
        } else {
            return false;
        }
        return true;
    }

    if (key == ButtonEvent::kBootClick) {
        view_ = view_ == PlannerView::Day ? PlannerView::Week :
                view_ == PlannerView::Week ? PlannerView::Month : PlannerView::Day;
        Settings("display", true).SetInt("planner_view", static_cast<int>(view_));
        return true;
    }
    if (!date || (key != ButtonEvent::kUpClick && key != ButtonEvent::kDownClick)) return false;
    const int step = key == ButtonEvent::kUpClick ? -1 : 1;
    const int next = view_ == PlannerView::Month ? planner::AddMonths(date, step) :
                     planner::AddDays(date, view_ == PlannerView::Week ? step * 7 : step);
    if (!next) return false;
    browse_date_ = next == today ? 0 : next;
    return true;
}
}  // namespace rawdraw
