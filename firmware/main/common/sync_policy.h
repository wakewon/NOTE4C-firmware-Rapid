#pragma once
#include "planner.h"
#include <algorithm>
#include <atomic>

namespace agenda {
// Legacy bindings use zero. Rebound Zectrix lists use the lower 30 bits;
// CalDAV and Dida set the upper bits to isolate their IDs.
constexpr uint32_t kNoService = 0xffffffffu; // Outside the three provider namespaces.
inline std::atomic<uint32_t> reminder_scope{}, calendar_scope{}, settings_revision{};
inline std::atomic<bool> push_completed{false}, push_ended{false};
inline std::atomic<bool> mirror_intervals{true}, delete_reminders{}, delete_events{};
// Time ranges are a Dida membership feature; a free account keeps only dueDate.
inline std::atomic<bool> dida_ranges{false};
inline std::atomic<int> reminder_interval{30}, calendar_interval{1440}; // minutes
inline constexpr bool DueAt(int64_t now, int64_t deadline, int minutes) {
    return now >= deadline || deadline - now > int64_t(minutes) * 60;
}
// Civil-time deadlines survive deep sleep. A long failure delay is valid even
// when the regular check interval is shorter.
// A request that fails in transit right after a connection (a slow first TLS
// handshake, DNS, a waking router) usually works seconds later, while the
// first backoff step is 15 minutes, and on demand Wi-Fi it only ends at the
// next scheduled session. So a transient failure first gets two quick tries
// in the same session; only then does the backoff count it. The counter is in
// ordinary RAM: every boot and every wake starts a session with both.
struct QuickRetry {
    static constexpr int64_t kDelays[] = {15, 45};  // seconds after a failure
    unsigned used = 0;
    // The delay of the next quick try, or 0 when they are spent (and the next
    // backoff attempt starts a fresh pair).
    constexpr int64_t Next() {
        if (used < std::size(kDelays)) return kDelays[used++];
        used = 0;
        return 0;
    }
};
static_assert([] {
    QuickRetry q;
    const int64_t a = q.Next(), b = q.Next(), c = q.Next(), d = q.Next();
    return a == 15 && b == 45 && c == 0 && d == 15;
}());

struct SyncBackoff {
    int64_t failed_at = 0;
    unsigned failures = 0;
    constexpr int64_t Fail(int64_t now) {
        failed_at = now;
        failures = std::min(6u, failures + 1);
        return now + std::min(21600u, 900u << (failures - 1));
    }
    constexpr bool Due(int64_t now, int64_t deadline, int minutes) const {
        return failed_at && now >= failed_at ? now >= deadline : DueAt(now, deadline, minutes);
    }
};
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
inline bool DeferredMigration(const planner::Task& t) {
    return t.done && !push_completed && !t.cloud_id && t.delivery == planner::Delivery::Create &&
           !(t.changes & planner::kDoneChanged);
}
inline bool Visible(const planner::Task& t) {
    return (t.delivery == planner::Delivery::Local && t.calendar == planner::CalendarLink::None) ||
           (t.delivery != planner::Delivery::Local && t.task_scope == reminder_scope.load()) ||
           (t.calendar != planner::CalendarLink::None && t.cal_scope == calendar_scope.load());
}
} // namespace agenda
