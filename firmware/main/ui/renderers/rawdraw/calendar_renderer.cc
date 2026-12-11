#include "calendar_renderer.h"
#include "settings.h"
#include "common/outlook_sync.h"
#include "common/time_zone.h"
#include "common/almanac.h"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <esp_timer.h>

namespace rawdraw {
namespace {
constexpr int64_t kInteractionUs = 20LL * 1000 * 1000;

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

// Read once from NVS; -2 = not read yet. The settings item only offers
// kNextDayChoices, but any minute of the day is honoured.
std::atomic<int> next_day_from{-2};
bool ValidNextDayMinute(int minute) { return minute == -1 || (minute >= 0 && minute < 24 * 60); }
}  // namespace

int NextDayFromMinute() {
    int minute = next_day_from.load();
    if (minute == -2) {
        minute = Settings("display", false).GetInt("next_day_min", kNextDayDefault);
        if (!ValidNextDayMinute(minute)) minute = kNextDayDefault;
        next_day_from.store(minute);
    }
    return minute;
}

bool SetNextDayFromMinute(int minute) {
    if (!ValidNextDayMinute(minute)) return false;
    Settings("display", true).SetInt("next_day_min", minute);
    next_day_from.store(minute);
    return true;
}

void CalendarRenderer::Init(int width, int height) {
    width_ = width;
    height_ = height;
    ReturnToToday();
    page_change_ = false;
    const int stored = Settings("display", false).GetInt("planner_view", 0);
    view_ = stored >= 0 && stored <= static_cast<int>(PlannerView::Month)
        ? static_cast<PlannerView>(stored) : PlannerView::Day;
}

bool CalendarRenderer::ReturnToToday(bool keep_checked_positions) {
    const bool moved = browse_date_ != 0;
    browse_date_ = 0;
    page_change_ |= moved;
    return EndInteraction(keep_checked_positions) || moved;
}

bool CalendarRenderer::EndInteraction(bool keep_checked_positions) {
    const bool changed = Interacting() || selected_.id != 0 || save_failed_ || !result_notice_.empty();
    const int shown = browse_date_ ? browse_date_ : Today();
    if ((!keep_checked_positions || held_day_ != shown) && !held_rows_.empty()) {
        held_rows_.clear();
        completion_refresh_ = true;
    }
    browsing_calendar_ = false;
    interaction_until_us_ = held_rows_.empty() ? 0 : esp_timer_get_time() + kInteractionUs;
    selected_ = {};
    save_failed_ = false;
    result_notice_.clear();
    result_moved_view_ = false;
    return changed;
}

void CalendarRenderer::ShowDate(int date) {
    browse_date_ = planner::ValidDate(date) && date != Today() ? date : 0;
}

void CalendarRenderer::ShowResult(int date, const std::string& notice, bool is_error) {
    browsing_calendar_ = false;
    interaction_until_us_ = 0;
    selected_ = {};
    if (!held_rows_.empty()) {
        held_rows_.clear();
        completion_refresh_ = true;
    }
    if (date >= 0) {
        if (!result_moved_view_) result_return_date_ = browse_date_;
        const int today = Today();
        browse_date_ = planner::ValidDate(date) && date != today ? date : 0;
        result_moved_view_ = browse_date_ != result_return_date_;
        page_change_ |= result_moved_view_;
    }
    if (browse_date_ && notice.empty()) interaction_until_us_ = esp_timer_get_time() + kInteractionUs;
    save_failed_ = false;
    result_notice_ = notice;
    result_is_error_ = is_error;
}

void CalendarRenderer::ClearResult() {
    result_notice_.clear();
    if (result_moved_view_) browse_date_ = result_return_date_;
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
        if (previous_revision != calendar_revision_ && selected_.event_key.empty() &&
            !selected_.linked && selected_.kind != planner::ItemKind::Todo)
            selected_ = {};
    }
    almanac_revision_=almanac::Revision();
    loaded_ = true;
}

void CalendarRenderer::Render(uint8_t* fb, int width, int height) {
    if (!fb) return;
    if (InteractionExpired()) EndInteraction();
    LoadTasks();
    const int today = Today();
    const int date = browse_date_ ? browse_date_ : today;
    const auto items = DisplayedItems(date, today);
    const int cursor = !BrowsingDates() && !read_failed_ ? SelectedIndex(items) : -1;
    if (cursor < 0) selected_ = {};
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
    next_day_deadline_ = 0;
    // Today's page changes by itself when the next day appears under it;
    // BoardDeadline() carries that instant to the awake redraw and the wake.
    if (const int from = NextDayFromMinute(); view_ == PlannerView::Day && today && date == today && from >= 0) {
        struct tm local{};
        if (localtime_r(&now, &local)) {
            const int64_t into_day = local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec;
            if (into_day < from * 60) next_day_deadline_ = now + from * 60 - into_day;
        }
    }
    const int minute = CurrentMinute();
    NextDaySection next_day;
    next_day.date = NextDayShown(date, today, minute);
    if (next_day.date) next_day.items = NextDayItems(next_day.date, tasks_, today, minute);
    if (view_ == PlannerView::Day) {
        if (date == today) board.live = bulletin::Current(now);
        int count = std::count_if(items.begin(), items.end(), [](const auto* t) {
            return t->kind == planner::ItemKind::Holiday;
        });
        if (!count) count = NextAnniversaries(tasks_, date).size();
        board_deadline_ = bulletin::NextChange(now, count, board.live, calendar_offset_, board.period);
    }
    DrawPlanner(fb, width, height, view_, date, today, tasks_, cursor, notice, failure || result_is_error_,
                indicators_, BrowsingDates(), board, &items, next_day);
    needs_full_refresh_ = false;
}

PersistentDisplayDependencies CalendarRenderer::GetPersistentDisplayDependencies() const {
    return PersistentDisplayDependency::PageDate | PersistentDisplayDependency::Alerts;
}

bool CalendarRenderer::RowKey::Matches(const planner::Task& t) const {
    if (!event_key.empty())
        return t.event_key == event_key && (kind == planner::ItemKind::Holiday) == (t.kind == planner::ItemKind::Holiday);
    return id && t.id == id && t.kind == kind &&
           (kind == planner::ItemKind::Todo || (t.calendar != planner::CalendarLink::None) == linked);
}

int CalendarRenderer::NextDayShown(int date, int today, int minute) const {
    const int from = NextDayFromMinute();
    if (view_ != PlannerView::Day || !today || date != today || from < 0 || minute < from) return 0;
    return planner::AddDays(today, 1);
}

std::vector<const planner::Task*> CalendarRenderer::DisplayedItems(int date, int today) const {
    auto items = PlannerPeriodTasks(view_, date, tasks_, today, CurrentMinute());
    if (held_rows_.empty() || view_ != PlannerView::Day || date != held_day_) return items;
    // Keep only positions, never old task data. A sync can update or remove a
    // checked row between two button presses, or materialize a calendar row locally.
    std::erase_if(items, [&](const auto* t) {
        return std::any_of(held_rows_.begin(), held_rows_.end(), [&](const auto& h) { return h.key.Matches(*t); });
    });
    for (const auto& h : held_rows_) {
        auto it = std::find_if(tasks_.begin(), tasks_.end(), [&](const auto& t) { return h.key.Matches(t); });
        if (it != tasks_.end() && it->kind != planner::ItemKind::Holiday)
            items.insert(items.begin() + std::min<size_t>(h.index, items.size()), &*it);
    }
    return items;
}

int CalendarRenderer::SelectedIndex(const std::vector<const planner::Task*>& items) const {
    if (!selected_.id) return -1;
    const auto it = std::find_if(items.begin(), items.end(), [this](const auto* task) { return selected_.Matches(*task); });
    return it == items.end() ? -1 : static_cast<int>(it - items.begin());
}

void CalendarRenderer::Select(const planner::Task& item) {
    selected_ = {item.id, item.kind, item.calendar != planner::CalendarLink::None, item.event_key};
    manual_board_until_ = board_deadline_ ? board_deadline_ : time(nullptr) + bulletin::RotationMinutes() * 60;
}

bool CalendarRenderer::InteractionExpired() const {
    return Interacting() && esp_timer_get_time() >= interaction_until_us_;
}

bool CalendarRenderer::HandleInput(const ButtonEvent& event) {
    const bool expired = InteractionExpired() && EndInteraction(true);
    const int today = Today();
    const int date = browse_date_ ? browse_date_ : today;
    const auto key = event.type;
    const bool cleared = expired || save_failed_ || !result_notice_.empty();
    save_failed_ = false;
    result_notice_.clear();
    result_moved_view_ = false;
    if (key == ButtonEvent::kUpLongPress) return ReturnToToday(true) || cleared;
    if (key == ButtonEvent::kBootDoubleClick) {
        browsing_calendar_ = !browsing_calendar_;
        selected_ = {};
        interaction_until_us_ = browsing_calendar_ || browse_date_ || !held_rows_.empty() ? esp_timer_get_time() + kInteractionUs : 0;
        return true;
    }
    if (key != ButtonEvent::kUpClick && key != ButtonEvent::kDownClick && key != ButtonEvent::kBootClick)
        return cleared;
    const int step = key == ButtonEvent::kUpClick ? -1 : 1;
    if (BrowsingDates()) {
        interaction_until_us_ = esp_timer_get_time() + kInteractionUs;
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
        page_change_ = true;
        selected_ = {};
        held_rows_.clear();
        return true;
    }

    LoadTasks();
    if (read_failed_) return true;
    const auto items = DisplayedItems(date, today);
    if (items.empty()) {
        const bool had_selection = selected_.id != 0;
        selected_ = {};
        return cleared || had_selection;
    }
    const int count = static_cast<int>(items.size());
    const int cursor = SelectedIndex(items);
    interaction_until_us_ = esp_timer_get_time() + kInteractionUs;
    if (cursor < 0 || key != ButtonEvent::kBootClick) {
        // A confirmation with no visible target only focuses an item. This also
        // applies if a sync removed the selected row between rendering and input.
        const int index = cursor < 0 ? (step < 0 ? count - 1 : 0) : (cursor + step + count) % count;
        Select(*items[index]);
        return true;
    }
    const auto& t = *items[cursor];
    if (t.kind == planner::ItemKind::Holiday) {
        result_notice_ = "日历事项可在网页管理中查看";
        result_is_error_ = false;
        return true;
    }
    if (t.kind == planner::ItemKind::Checklist)
        save_failed_ = !outlook::RequestCheck(t.id, calendar_revision_, !t.done);
    else if (t.kind == planner::ItemKind::Calendar && t.calendar == planner::CalendarLink::None && !t.event_key.empty())
        save_failed_ = !outlook::CheckEvent(t.event_key, !t.done, 0);
    else
        save_failed_ = !planner::SetDone(t.id, !t.done);
    if (!save_failed_ && view_ == PlannerView::Day) {
        if (held_day_ != date) held_rows_.clear();
        held_day_ = date;
        if (std::none_of(held_rows_.begin(), held_rows_.end(), [&](const auto& h) { return h.key.Matches(t); })) {
            const auto place = std::lower_bound(held_rows_.begin(), held_rows_.end(), cursor,
                                                [](const auto& h, int i) { return h.index < i; });
            held_rows_.insert(place, {selected_, cursor});
        }
    }
    return true;
}
}  // namespace rawdraw
