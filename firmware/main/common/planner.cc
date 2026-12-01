#include "planner.h"
#include "sync_policy.h"

#include <algorithm>
#include <chrono>
#include <ctime>

namespace planner {
namespace {
using namespace std::chrono;

year_month_day Unpack(int date) {
    return year{date / 10000} / unsigned(date / 100 % 100) / unsigned(date % 100);
}

int Pack(year_month_day date) {
    return int(date.year()) * 10000 + int(unsigned(date.month())) * 100 + int(unsigned(date.day()));
}
}  // namespace

bool ValidDate(int date) {
    return date >= 10101 && date <= 99991231 && Unpack(date).ok();
}

int Today() {
    const time_t now = time(nullptr);
    struct tm local{};
    if (now < 1577836800 || !localtime_r(&now, &local)) return 0;
    return (local.tm_year + 1900) * 10000 + (local.tm_mon + 1) * 100 + local.tm_mday;
}

int LocalMinute() {
    const time_t now = time(nullptr);
    struct tm local{};
    return localtime_r(&now, &local) ? local.tm_hour * 60 + local.tm_min : 0;
}

bool CalendarEnded(const Task& t, int today, int minute) {
    if (!today || t.undated || !t.date) return false;
    if (!t.end_date && t.minutes < 0) return t.date < today;
    const int end = t.end_date ? t.end_date : t.date;
    return end < today || (end == today && (t.end_date ? t.end_minutes : t.minutes) <= minute);
}

int DaysInMonth(int year_value, int month_value) {
    if (year_value < 1 || year_value > 9999 || month_value < 1 || month_value > 12) return 0;
    return unsigned((year{year_value} / unsigned(month_value) / last).day());
}

int Weekday(int date) {
    if (!ValidDate(date)) return -1;
    return int(weekday{sys_days{Unpack(date)}}.iso_encoding()) - 1;
}

int DaysBetween(int from, int to) {
    return (sys_days{Unpack(to)} - sys_days{Unpack(from)}).count();
}

int AddDays(int date, int offset) {
    if (!ValidDate(date)) return 0;
    const int64_t count = sys_days{Unpack(date)}.time_since_epoch().count() + int64_t(offset);
    if (count < sys_days{year{1}/1/1}.time_since_epoch().count() ||
        count > sys_days{year{9999}/12/31}.time_since_epoch().count()) return 0;
    return Pack(year_month_day{sys_days{days{count}}});
}

int MondayOfWeek(int date) {
    return AddDays(date, -Weekday(date));
}

int AddMonths(int date, int offset) {
    if (!ValidDate(date)) return 0;
    const int64_t month_index = (date / 10000 - 1) * 12 + date / 100 % 100 - 1 + int64_t(offset);
    if (month_index < 0 || month_index >= 9999 * 12) return 0;
    const int year_value = int(month_index / 12) + 1;
    const int month_value = int(month_index % 12) + 1;
    return year_value * 10000 + month_value * 100 + std::min(date % 100, DaysInMonth(year_value, month_value));
}

std::string DisplayTitle(std::string s) {
    for (char& c : s)
        if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';
    if (s.find_first_not_of(' ') == s.npos) return "无标题";
    if (s.size() <= kMaxTitleBytes) return s;
    size_t n = kMaxTitleBytes - (sizeof("…") - 1);
    while ((static_cast<unsigned char>(s[n]) & 0xc0) == 0x80) --n;
    return s.substr(0, n) + "…";
}

bool NeedsCalendar(const Task& t) {
    return agenda::calendar_scope != agenda::kNoService && !t.undated &&
           (t.kind == ItemKind::Calendar || t.minutes < 0 || (t.end_date && agenda::mirror_intervals.load()));
}

bool Overdue(const Task& t, int today, int minute) {
    if (t.done || t.undated || !ValidDate(today)) return false;
    if (t.kind == ItemKind::Calendar) return CalendarEnded(t, today, minute);
    if (t.kind != ItemKind::Todo) return false;
    if (t.end_date) return t.end_date < today || (t.end_date == today && t.end_minutes <= minute);
    return t.date < today || (t.date == today && t.minutes >= 0 && t.minutes < minute);
}

bool RouteNew(Task &t, const std::string &type) {
    if (type != "auto" && type != "todo" && type != "calendar") return false;
    const bool calendar = type == "calendar" || (type == "auto" && t.end_date);
    if (calendar && (t.undated || (t.minutes >= 0 && !t.end_date))) return false;
    t.kind = calendar ? ItemKind::Calendar : ItemKind::Todo;
    t.task_scope = agenda::reminder_scope.load();
    t.cal_scope = agenda::calendar_scope.load();
    t.delivery = t.task_scope == agenda::kNoService ? Delivery::Local : Delivery::Create;
    const bool historical = !calendar && CalendarEnded(t, Today(), LocalMinute()) && !agenda::push_ended;
    if (t.done && !agenda::push_completed) t.delivery = Delivery::Local;
    t.calendar = NeedsCalendar(t) && !historical ? CalendarLink::Create : CalendarLink::None;
    return ValidTask(t);
}

bool ValidTask(const Task& task) {
    if (task.undated && (task.kind != ItemKind::Todo || task.minutes >= 0 || task.end_date)) return false;
    if (!ValidDate(task.date) || task.minutes < -1 || task.minutes >= 1440 ||
        task.title.empty() || task.title.size() > kMaxTitleBytes ||
        task.title.find_first_not_of(' ') == std::string::npos) return false;
    if (task.end_date == 0) {
        if (task.end_minutes != -1) return false;
    } else if (task.minutes == -1) {
        if (!ValidDate(task.end_date) || task.end_date <= task.date || task.end_minutes != 0) return false;
    } else if (!ValidDate(task.end_date) || task.minutes < 0 || task.end_minutes < 0 ||
               task.end_minutes >= 1440 || task.end_date < task.date ||
               (task.end_date == task.date && task.end_minutes <= task.minutes)) {
        return false;
    }

    // Keep the display's UTF-8 decoder on complete, printable scalar values.
    for (size_t i = 0; i < task.title.size();) {
        const unsigned char lead = task.title[i++];
        if (lead < 0x20 || lead == 0x7f) return false;
        if (lead < 0x80) continue;
        if (lead < 0xc2 || lead > 0xf4) return false;
        const size_t tail = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (i + tail > task.title.size()) return false;
        const unsigned char first = task.title[i];
        if ((lead == 0xe0 && first < 0xa0) || (lead == 0xed && first >= 0xa0) ||
            (lead == 0xf0 && first < 0x90) || (lead == 0xf4 && first >= 0x90)) return false;
        for (size_t end = i + tail; i < end; ++i) {
            if ((static_cast<unsigned char>(task.title[i]) & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

bool IntersectsDates(const Task& task, int first, int last) {
    if (first <= 0 || last < first || task.date > last) return false;
    return task.date >= first || task.end_date > first ||
           (task.end_date == first && task.end_minutes > 0);
}

std::vector<const Task*> TasksOnDate(const std::vector<Task>& tasks, int date) {
    std::vector<const Task*> day;
    for (const auto& task : tasks) {
        if (task.date > date) break;
        if (IntersectsDates(task, date, date)) day.push_back(&task);
    }
    // All-day items precede carryovers from the preceding night, then items
    // starting today retain their actual start-time and stable ID order.
    std::stable_partition(day.begin(), day.end(), [](const Task* t) { return t->minutes < 0; });
    return day;
}
}  // namespace planner
