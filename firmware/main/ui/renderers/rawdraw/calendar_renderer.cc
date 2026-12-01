#include "calendar_renderer.h"
#include "settings.h"
#include "common/outlook_sync.h"
#include "common/time_zone.h"
#include "common/almanac.h"

#include <algorithm>
#include <ctime>
#include <esp_timer.h>

namespace rawdraw {
namespace {
constexpr int64_t kDateModeUs = 20LL * 1000 * 1000;

int CurrentMinute() {
    time_t now = time(nullptr);
    struct tm local{};
    return localtime_r(&now,&local) ? local.tm_hour*60 + local.tm_min : -1;
}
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
    const bool changed = BrowsingDates() || browse_date_ != 0 || selected_id_ != 0 || save_failed_ || !result_notice_.empty();
    date_mode_until_us_ = 0;
    browse_date_ = 0;
    selected_id_ = 0;
    save_failed_ = false;
    result_notice_.clear();
    result_moved_view_ = false;
    return changed;
}

void CalendarRenderer::ShowResult(int date, const std::string& notice, bool is_error) {
    date_mode_until_us_ = 0;
    if (date >= 0) {
        const int today = Today();
        browse_date_ = planner::ValidDate(date) && date != today ? date : 0;
        selected_id_ = 0;
        result_moved_view_ = browse_date_ != 0;
    }
    save_failed_ = false;
    result_notice_ = notice;
    result_is_error_ = is_error;
}

void CalendarRenderer::ClearResult() {
    result_notice_.clear();
    if (result_moved_view_) browse_date_ = 0;
    result_moved_view_ = false;
}

bool CalendarRenderer::BulletinChanged() const {
    return view_ == PlannerView::Day && (!browse_date_ || browse_date_ == Today()) &&
           bulletin_revision_ != bulletin::Revision();
}

bool CalendarRenderer::TasksChanged() const {
    return almanac_revision_ != almanac::Revision() || revision_ != planner::Revision() ||
           calendar_revision_ != outlook::Revision() ||
           (loaded_ && (calendar_offset_ != time_zone::OffsetMinutes() || loaded_day_ != Today()));
}

void CalendarRenderer::LoadTasks() {
    if (loaded_ && !read_failed_ && !calendar_failed_ && !TasksChanged()) return;
    loaded_day_ = Today();
    read_failed_ = !planner::ReadTasks(tasks_, &revision_);
    if (!read_failed_) {
        const auto previous_revision = calendar_revision_;
        calendar_offset_ = time_zone::OffsetMinutes();
        calendar_failed_ = !outlook::AppendCached(tasks_, calendar_revision_, calendar_offset_);
        if (previous_revision != calendar_revision_ && selected_kind_ != planner::ItemKind::Todo)
            selected_id_ = 0;
    }
    almanac_revision_=almanac::Revision();
    loaded_ = true;
}

void CalendarRenderer::Render(uint8_t* fb, int width, int height) {
    if (!fb) return;
    if (DateModeExpired()) date_mode_until_us_ = 0;
    LoadTasks();
    const int today = Today();
    const int date = browse_date_ ? browse_date_ : today;
    const auto items = PlannerPeriodTasks(view_, date, tasks_, today, CurrentMinute());
    int cursor = -1;
    if (!BrowsingDates() && !read_failed_ && !items.empty()) {
        const auto item = std::find_if(items.begin(), items.end(), [this](const auto *task) {
            return task->id == selected_id_ && task->kind == selected_kind_ &&
                   (task->calendar != planner::CalendarLink::None) ==
                       selected_draft_;
        });
        cursor = item == items.end() ? 0 : static_cast<int>(item - items.begin());
        selected_id_ = items[cursor]->id;
        selected_kind_ = items[cursor]->kind;
        selected_draft_ = items[cursor]->calendar != planner::CalendarLink::None;
    } else if (items.empty()) {
        selected_id_ = 0;
    }
    const bool failure = read_failed_ || save_failed_ || calendar_failed_;
    const std::string notice = read_failed_       ? "无法读取待办"
                               : calendar_failed_ ? "无法读取日历缓存"
                               : save_failed_     ? "保存失败"
                                                  : result_notice_;
    const auto now = time(nullptr);
    const auto version = bulletin::Revision();
    if (version != bulletin_revision_) manual_board_until_ = 0;
    bulletin_revision_ = version;
    BoardFrame board{now, {}, now < manual_board_until_, calendar_offset_, bulletin::RotationMinutes() * 60};
    board_deadline_ = 0;
    if (view_ == PlannerView::Day) {
        if (date == today) board.live = bulletin::Current(now);
        int count = std::count_if(items.begin(), items.end(), [](const auto* t) {
            return t->kind == planner::ItemKind::Holiday;
        });
        if (!count) count = NextAnniversaries(tasks_, date).size();
        board_deadline_ = bulletin::NextChange(now, count, board.live, calendar_offset_, board.period);
    }
    DrawPlanner(fb, width, height, view_, date, today, tasks_, cursor, notice, failure || result_is_error_,
                indicators_, BrowsingDates(), board);
    needs_full_refresh_ = false;
}

PersistentDisplayDependencies CalendarRenderer::GetPersistentDisplayDependencies() const {
    return PersistentDisplayDependency::PageDate | PersistentDisplayDependency::Alerts;
}

bool CalendarRenderer::DateModeExpired() const {
    return BrowsingDates() && esp_timer_get_time() >= date_mode_until_us_;
}

bool CalendarRenderer::HandleInput(const ButtonEvent& event) {
    const int today = Today();
    const int date = browse_date_ ? browse_date_ : today;
    const auto key = event.type;
    const bool cleared = save_failed_ || !result_notice_.empty();
    save_failed_ = false;
    result_notice_.clear();
    result_moved_view_ = false;
    if (key == ButtonEvent::kUpLongPress) return ReturnToToday() || cleared;
    if (key == ButtonEvent::kBootDoubleClick) {
        date_mode_until_us_ = BrowsingDates() ? 0 : esp_timer_get_time() + kDateModeUs;
        return true;
    }
    if (key != ButtonEvent::kUpClick && key != ButtonEvent::kDownClick && key != ButtonEvent::kBootClick)
        return cleared;
    // 超时但界面尚未重绘时，先更新焦点，避免把切换视图的确认误作勾选。
    if (DateModeExpired()) return true;
    const int step = key == ButtonEvent::kUpClick ? -1 : 1;
    if (BrowsingDates()) {
        date_mode_until_us_ = esp_timer_get_time() + kDateModeUs;
        if (key == ButtonEvent::kBootClick) {
            view_ = view_ == PlannerView::Day ? PlannerView::Week :
                    view_ == PlannerView::Week ? PlannerView::Month : PlannerView::Day;
            Settings("display", true).SetInt("planner_view", static_cast<int>(view_));
        } else {
            const int next = view_ == PlannerView::Month ? planner::AddMonths(date, step) :
                             planner::AddDays(date, view_ == PlannerView::Week ? step * 7 : step);
            if (!next) return cleared;
            browse_date_ = next == today ? 0 : next;
        }
        selected_id_ = 0;
        return true;
    }

    LoadTasks();
    if (read_failed_) return true;
    const auto items = PlannerPeriodTasks(view_, date, tasks_, today, CurrentMinute());
    if (items.empty()) return cleared || selected_id_ != 0;
    const auto item = std::find_if(items.begin(), items.end(), [this](const auto *task) {
        return task->id == selected_id_ && task->kind == selected_kind_ &&
               (task->calendar != planner::CalendarLink::None) ==
                   selected_draft_;
    });
    // A phone can remove the displayed row. Redraw before acting on a replacement.
    if (item == items.end()) {
        if (!selected_id_ && key == ButtonEvent::kDownClick && items.size() > 1) {
            selected_kind_ = items[1]->kind;
            selected_draft_ =
                items[1]->calendar != planner::CalendarLink::None;
            selected_id_ = items[1]->id;
        }  // first DOWN on wake advances from the sleep selection
        return true;
    }
    if (key == ButtonEvent::kBootClick) {
        if ((*item)->kind == planner::ItemKind::Checklist) {
            const bool ok=outlook::RequestCheck((*item)->id,calendar_revision_,!(*item)->done);
            result_notice_=ok ? "已保存" : "设备正忙，请重试";
            result_is_error_=!ok;
            return true;
        }
        if ((*item)->kind == planner::ItemKind::Holiday) {
            result_notice_ = "日历事项可在网页管理中查看";
            result_is_error_ = false;
            return true;
        }
        const auto& t = **item;
        save_failed_ = !(t.kind == planner::ItemKind::Calendar && t.calendar == planner::CalendarLink::None && !t.event_key.empty()
                          ? outlook::CheckEvent(t.event_key,!t.done,0) : planner::SetDone(t.id,!t.done));
        if (!save_failed_ && !t.done && view_ == PlannerView::Day && date == today) selected_id_ = 0;
        return true;
    }
    manual_board_until_ = board_deadline_ ? board_deadline_ : time(nullptr) + bulletin::RotationMinutes() * 60;
    const int count = static_cast<int>(items.size());
    const auto* next = items[(static_cast<int>(item - items.begin()) + step + count) % count];
    selected_id_ = next->id;
    selected_kind_ = next->kind;
    selected_draft_ =
        next->calendar != planner::CalendarLink::None;
    return count > 1 || cleared;
}
}  // namespace rawdraw
