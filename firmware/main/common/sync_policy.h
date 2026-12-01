#pragma once
#include "planner.h"
#include <atomic>

namespace agenda {
// Legacy bindings use zero. Rebound Zectrix lists use the lower 30 bits;
// CalDAV and Dida set the upper bits to isolate their IDs.
inline std::atomic<uint32_t> reminder_scope{}, calendar_scope{}, settings_revision{};
inline std::atomic<bool> mirror_intervals{true}, delete_reminders{}, delete_events{};
inline std::atomic<int> reminder_days{-1}, event_days{-1}; // -1 = calendar month, 0 = keep
inline int Cutoff(int today, int days) {
    return days < 0 ? planner::AddMonths(today, -1) : days ? planner::AddDays(today, -days) : 0;
}
inline bool ExpiredAfter(const planner::Task& t, int today, int days) {
    const int cutoff = Cutoff(today, days);
    return cutoff && t.done && t.completed_date &&
           (days < 0 ? t.completed_date < cutoff : t.completed_date <= cutoff) &&
           (t.undated || !planner::IntersectsDates(t, days < 0 ? cutoff : today, 99991231));
}
inline bool Expired(const planner::Task& t, int today) {
    if (t.purge_hold) return false;
    if (t.calendar != planner::CalendarLink::None && t.cloud_id)
        return ExpiredAfter(t, today, reminder_days) && ExpiredAfter(t, today, event_days);
    return ExpiredAfter(t, today,
                        t.kind == planner::ItemKind::Calendar ? event_days.load() : reminder_days.load());
}
inline bool PurgeAllowed(const planner::Task& t, int today) {
    return !t.auto_purge ||
           (Expired(t, today) && (!t.cloud_id || (delete_reminders && t.task_scope == reminder_scope)) &&
            (t.calendar == planner::CalendarLink::None || (delete_events && t.cal_scope == calendar_scope)));
}
inline bool OfficialScope(uint32_t scope) { return scope < 0x40000000u; }
inline bool Visible(const planner::Task& t) {
    return (t.delivery == planner::Delivery::Local && t.calendar == planner::CalendarLink::None) ||
           (t.delivery != planner::Delivery::Local && t.task_scope == reminder_scope.load()) ||
           (t.calendar != planner::CalendarLink::None && t.cal_scope == calendar_scope.load());
}
} // namespace agenda
