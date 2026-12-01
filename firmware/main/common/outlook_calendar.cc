#include "outlook_calendar.h"
#include <cJSON.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <tuple>

namespace outlook {
namespace {
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
constexpr char graph[] = "https://graph.microsoft.com/v1.0/";
const char* Str(const cJSON* obj, const char* key) {
    auto v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

std::string Escape(const std::string& s) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out += c;
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

bool HolidayCalendar(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
    for (auto word : {"birthday", "生日", "誕生日", "纪念日", "紀念日", "anniversar", "holiday", "节日", "節日", "假日", "假期", "节假", "節假"})
        if (name.find(word) != name.npos) return true;
    return false;
}

std::string IsoDate(int date) {
    char s[16];
    snprintf(s, sizeof(s), "%04d-%02d-%02d", date / 10000, date / 100 % 100, date % 100);
    return s;
}

bool ParseStamp(const char* s, int& date, int& minute, bool round_end) {
    if (strlen(s) < 19 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':')
        return false;
    int y, m, d, h, n, sec;
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &m, &d, &h, &n, &sec) != 6 || h < 0 || h > 23 || n < 0 ||
        n > 59 || sec < 0 || sec > 59)
        return false;
    date = y * 10000 + m * 100 + d;
    minute = h * 60 + n;
    if (round_end && (sec || (s[19] == '.' && strspn(s + 20, "0") < strspn(s + 20, "0123456789")))) {
        if (++minute == 1440) {
            minute = 0;
            date = planner::AddDays(date, 1);
        }
    }
    return planner::ValidDate(date);
}

bool Stamp(const cJSON* row, const char* key, int& date, int& minute, bool round_end) {
    return ParseStamp(Str(cJSON_GetObjectItemCaseSensitive(row, key), "dateTime"), date, minute, round_end);
}

bool Valid(const Event& e) {
    if (e.key.empty() || e.key.size() > 1024 || !planner::ValidDate(e.end) || e.end_minute < 0 ||
        e.end_minute >= 1440 || (e.all_day && (e.minute || e.end_minute)) ||
        std::tie(e.end, e.end_minute) < std::tie(e.start, e.minute) || (e.all_day && e.end == e.start))
        return false;
    return planner::ValidTask({0, e.start, e.minute, e.title}) && e.minute >= 0;
}

bool EachPage(const GetPage& get, std::string url, const std::function<bool(const cJSON*)>& visit) {
    for (int page = 0; page < 128 && url.starts_with(graph); ++page) {
        auto data = get(url, "UTC");
        Json obj(cJSON_ParseWithOpts(data.c_str(), nullptr, true), cJSON_Delete);
        const auto* rows = cJSON_GetObjectItemCaseSensitive(obj.get(), "value");
        if (!cJSON_IsArray(rows)) return false;
        for (auto row = rows->child; row; row = row->next)
            if (!visit(row)) return false;
        auto next = cJSON_GetObjectItemCaseSensitive(obj.get(), "@odata.nextLink");
        if (!next) return true;
        if (!cJSON_IsString(next) || url == next->valuestring) return false;
        url = next->valuestring;
    }
    return false;
}

void Shift(int& date, int& minute, int offset) {
    minute += offset;
    if (minute < 0) {
        date = planner::AddDays(date, -1);
        minute += 1440;
    } else if (minute >= 1440) {
        date = planner::AddDays(date, 1);
        minute -= 1440;
    }
}
int LastLocalDay(const Event& e, int offset) {
    int date = e.end, minute = e.end_minute;
    if (!e.all_day) Shift(date, minute, offset);
    if (minute == 0 && (e.start != e.end || e.minute != e.end_minute))
        return planner::AddDays(date, -1);
    return date;
}
}  // namespace

bool CompletedExpired(const Event& e, int cutoff, int offset) {
    return e.done && !e.labels.empty() && e.completed_date && e.completed_date < cutoff &&
           LastLocalDay(e, offset) < cutoff;
}

std::string EncodeSubscriptions(const Subscriptions& subs) {
    Json root(cJSON_CreateObject(), cJSON_Delete);
    auto* rows = cJSON_AddArrayToObject(root.get(), "sources");
    if (!rows || !cJSON_AddNumberToObject(root.get(), "months", subs.months) ||
        !cJSON_AddBoolToObject(root.get(), "chosen", subs.chosen))
        return {};
    for (const auto& s : subs.sources) {
        Json row(cJSON_CreateObject(), cJSON_Delete);
        if (!row || !cJSON_AddStringToObject(row.get(), "id", s.id.c_str()) ||
            !cJSON_AddStringToObject(row.get(), "name", s.name.c_str()) ||
            !cJSON_AddNumberToObject(row.get(), "role", s.role) ||
            !cJSON_AddBoolToObject(row.get(), "writable", s.writable) ||
            !cJSON_AddBoolToObject(row.get(), "primary", s.primary) || !cJSON_AddItemToArray(rows, row.get()))
            return {};
        row.release();
    }
    std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(root.get()), cJSON_free);
    return text ? text.get() : "";
}
bool DecodeSubscriptions(const std::string& data, Subscriptions& subs) {
    Json root(cJSON_ParseWithOpts(data.c_str(), nullptr, true), cJSON_Delete);
    const auto* months = cJSON_GetObjectItemCaseSensitive(root.get(), "months");
    const auto* rows = cJSON_GetObjectItemCaseSensitive(root.get(), "sources");
    if (!cJSON_IsNumber(months) || months->valueint != months->valuedouble || months->valueint < 1 ||
        months->valueint > 12 || !cJSON_IsArray(rows) || cJSON_GetArraySize(rows) > 64)
        return false;
    Subscriptions next{
        months->valueint, cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root.get(), "chosen")) != 0, {}};
    for (auto row = rows->child; row; row = row->next) {
        const auto* role = cJSON_GetObjectItemCaseSensitive(row, "role");
        if (!cJSON_IsNumber(role) || role->valueint != role->valuedouble || role->valueint < 0 ||
            role->valueint > 4)
            return false;
        Source s{Str(row, "id"), Str(row, "name"), role->valueint,
                 cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row, "writable")) != 0,
                 cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row, "primary")) != 0};
        if (s.id.empty() || s.id.size() > 1024 ||
            std::any_of(next.sources.begin(), next.sources.end(),
                        [&](const Source& prev) { return prev.id == s.id; }))
            return false;
        next.sources.push_back(std::move(s));
    }
    subs = std::move(next);
    return true;
}
bool SelectSubscriptions(const std::string& data, Subscriptions& subs) {
    Subscriptions requested;
    if (!DecodeSubscriptions(data, requested) || requested.sources.size() != subs.sources.size())
        return false;
    auto next = subs;
    for (auto& s : next.sources) {
        auto it = std::find_if(requested.sources.begin(), requested.sources.end(),
                               [&](const auto& v) { return v.id == s.id; });
        if (it == requested.sources.end() || (it->role == 2 && !s.writable)) return false;
        s.role = it->role;
    }
    Json command(cJSON_Parse(data.c_str()), cJSON_Delete);
    const bool reset = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(command.get(), "reset"));
    if (reset)
        for (auto& s : next.sources) s.role = 1;
    next.months = reset ? 1 : requested.months;
    next.chosen = !reset;
    subs = std::move(next);
    return true;
}
bool Fetch(const GetPage& get, int today, Events& result, std::string& error, Subscriptions* subs,
           int offset, const Events& previous) {
    error.clear();
    Events staged;
    const auto from = planner::AddDays(today, -8),
               until = planner::AddDays(planner::AddMonths(today, subs ? subs->months : 1), 2);
    if (!from || !until) {
        error = "请先联网校时";
        return false;
    }
    const int cutoff = planner::AddMonths(today, -1);
    int checklist_from = cutoff;
    // A recently completed, long overdue task can age out of calendarView by
    // schedule while its completion is still in retention. Reconcile it with
    // Graph on each refresh so deletes, moves and subscription changes still win.
    for (const auto& e : previous) {
        if (e.done && !e.labels.empty() && (!e.completed_date || e.completed_date >= cutoff))
            checklist_from = std::min(checklist_from, LastLocalDay(e, offset));
    }
    checklist_from = planner::AddDays(checklist_from, -1);
    std::vector<Source> calendars;
    bool ok =
        EachPage(get, std::string(graph) + "me/calendars?$select=id,name,canEdit,isDefaultCalendar&$top=16",
                 [&](const cJSON* row) {
                     Source s{Str(row, "id"), Str(row, "name")};
                     if (s.id.empty() || s.id.size() > 1024 || calendars.size() >= 64) return false;
                     s.writable = !HolidayCalendar(s.name) &&
                                  cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row, "canEdit"));
                     s.primary = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row, "isDefaultCalendar"));
                     if (subs && subs->chosen) {
                         auto it = std::find_if(subs->sources.begin(), subs->sources.end(),
                                                [&](const Source& v) { return s.id == v.id; });
                         s.role = it == subs->sources.end() ? 0 : it->role;
                         if (!s.writable && s.role == 2) s.role = 1;
                     }
                     calendars.push_back(std::move(s));
                     return true;
                 });
    for (const auto& source : calendars) {
        const auto& id = source.id;
        const bool holiday = HolidayCalendar(source.name), writable = source.writable;
        if (!source.role) continue;
        if (!ok) break;
        const std::string base = std::string(graph) + "me/calendars/" + Escape(id);
        const auto query =
            "/calendarView?startDateTime=" + IsoDate(source.role == 2 ? checklist_from : from) +
            "T00:00:00Z&endDateTime=" + IsoDate(until) +
            "T00:00:00Z&$top=16&$select=id,subject,start,end,isAllDay,isCancelled,"
            "originalStartTimeZone,isOrganizer,changeKey,categories,lastModifiedDateTime,transactionId";
        ok = EachPage(get, base + query, [&](const cJSON* row) {
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row, "isCancelled"))) return true;
            const auto flag = cJSON_GetObjectItemCaseSensitive(row, "isAllDay");
            Event e;
            e.transaction = Str(row, "transactionId");
            e.key = Str(row, "id");
            e.title = planner::DisplayTitle(Str(row, "subject"));
            e.all_day = cJSON_IsTrue(flag);
            e.holiday = holiday && e.all_day;
            e.reference = holiday || source.role == 3;
            const auto* categories = cJSON_GetObjectItemCaseSensitive(row, "categories");
            if (cJSON_IsArray(categories)) {
                for (auto c = categories->child; c; c = c->next)
                    if (cJSON_IsString(c) && std::string_view(c->valuestring) == "NOTE4C Reference")
                        e.reference = true;
            }
            e.mirror = !e.reference && source.role == 4;
            if (writable && !holiday && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row, "isOrganizer"))) {
                e.etag = Str(row, "@odata.etag");
                const std::string change = Str(row, "changeKey");
                if (e.etag.empty() && !change.empty()) e.etag = "W/\"" + change + "\"";
            }
            if (source.role == 2 && !e.reference && !e.etag.empty()) {
                auto* cats = cJSON_GetObjectItemCaseSensitive(row, "categories");
                if (!cJSON_IsArray(cats)) return false;
                std::unique_ptr<char, decltype(&cJSON_free)> labels(cJSON_PrintUnformatted(cats), cJSON_free);
                if (!labels) return false;
                e.labels = labels.get();
                for (auto c = cats->child; c; c = c->next)
                    if (cJSON_IsString(c) && std::string_view(c->valuestring) == "NOTE4C Done") e.done = true;
            }
            if (!cJSON_IsBool(flag) || !Stamp(row, "start", e.start, e.minute, false) ||
                !Stamp(row, "end", e.end, e.end_minute, !e.all_day))
                return false;
            if (e.all_day && (e.minute || e.end_minute)) {
                // Graph can project local midnight into the preceding UTC day.
                // Ask Exchange to resolve its original zone (including DST).
                std::string zone = Str(row, "originalStartTimeZone");
                if (zone.empty() || zone.size() > 128 || zone.find_first_of("\r\n\"\\") != zone.npos)
                    return false;
                auto data = get(base + "/events/" + Escape(e.key) + "?$select=start,end", zone);
                Json original(cJSON_Parse(data.c_str()), cJSON_Delete);
                if (!Stamp(original.get(), "start", e.start, e.minute, false) ||
                    !Stamp(original.get(), "end", e.end, e.end_minute, false))
                    return false;
            }
            if (!Valid(e)) return false;
            if (e.done) {
                const auto old = std::find_if(previous.begin(), previous.end(), [&](const Event& v) {
                    return v.key == e.key;
                });
                if (old != previous.end() && old->done && old->completed_date) {
                    e.completed_date = old->completed_date;
                } else {
                    // Graph calendar categories have no per-category modification timestamp.
                    int date = 0, minute = 0;
                    const char* modified = Str(row, "lastModifiedDateTime");
                    if (ParseStamp(modified, date, minute, false) && std::string_view(modified).ends_with('Z')) {
                        Shift(date, minute, offset);
                        e.completed_date = std::min(date, today);
                    } else {
                        e.completed_date = today;
                    }
                }
            }
            if (source.role == 2 && LastLocalDay(e, offset) < cutoff &&
                (!e.done || CompletedExpired(e, cutoff, offset))) return true;
            const auto it = std::find_if(staged.begin(), staged.end(),
                                         [&](const auto& prev) { return e.key == prev.key; });
            if (it != staged.end())
                *it = std::move(e);
            else if (staged.size() < kMaxEvents)
                staged.push_back(std::move(e));
            else {
                error = "超过256项";
                return false;
            }
            return true;
        });
    }
    if (!ok) {
        if (error.empty()) error = "日历读取失败";
        return false;
    }
    std::sort(staged.begin(), staged.end(), [](const Event& a, const Event& b) { return a.key < b.key; });
    if (subs) subs->sources = std::move(calendars);
    result = std::move(staged);
    return true;
}

std::string EventUrl(const std::string& id, const std::string& calendar) {
    if (!calendar.empty()) return std::string(graph) + "me/calendars/" + Escape(calendar) + "/events";
    const auto base = std::string(graph) + "me/events";
    return id.empty() ? base : base + "/" + Escape(id);
}

bool PrepareMutation(const std::string& json, const Events& cache, int offset, Mutation& out,
                     std::string& error) {
    Json input(cJSON_ParseWithOpts(json.c_str(), nullptr, true), cJSON_Delete);
    auto number = [&](const char* key) {
        const auto* v = cJSON_GetObjectItemCaseSensitive(input.get(), key);
        return cJSON_IsNumber(v) && v->valueint == v->valuedouble ? v->valueint : -9999;
    };
    out = {Str(input.get(), "op"),
           Str(input.get(), "job"),
           Str(input.get(), "id"),
           Str(input.get(), "etag"),
           {}};
    error = "请求格式无效";
    if (out.job.size() != 32 || out.job.find_first_not_of("0123456789abcdef") != out.job.npos) return false;
    if ((out.op == "sync" || out.op == "subscriptions") && out.key.empty() && out.etag.empty()) {
        error.clear();
        return true;
    }
    out.calendar = Str(input.get(), "calendar");
    if (!out.calendar.empty() && out.op != "create") return false;
    const Event* old = nullptr;
    if (out.op == "create") {
        if (!out.key.empty() || !out.etag.empty()) return false;
    } else if (out.op == "update" || out.op == "delete" || out.op == "check") {
        auto it = std::find_if(cache.begin(), cache.end(), [&](const Event& e) { return e.key == out.key; });
        if (it == cache.end() || it->holiday || it->etag.empty() || it->etag != out.etag ||
            out.etag.find_first_of("\r\n") != out.etag.npos) {
            error = "日程已更改或为只读，请刷新";
            return false;
        }
        old = &*it;
        if (out.op == "check") {
            auto desired = cJSON_GetObjectItemCaseSensitive(input.get(), "done");
            Json cats(cJSON_Parse(old->labels.c_str()), cJSON_Delete);
            if (!cJSON_IsBool(desired) || !cJSON_IsArray(cats.get())) return false;
            for (int i = cJSON_GetArraySize(cats.get()) - 1; i >= 0; --i) {
                auto c = cJSON_GetArrayItem(cats.get(), i);
                if (cJSON_IsString(c) && std::string_view(c->valuestring) == "NOTE4C Done")
                    cJSON_DeleteItemFromArray(cats.get(), i);
            }
            if (cJSON_IsTrue(desired) && !cJSON_AddItemToArray(cats.get(), cJSON_CreateString("NOTE4C Done")))
                return false;
            std::unique_ptr<char, decltype(&cJSON_free)> list(cJSON_PrintUnformatted(cats.get()), cJSON_free);
            if (!list) return false;
            out.payload = std::string("{\"categories\":") + list.get() + "}";
            error.clear();
            return true;
        }
        if (out.op == "delete") {
            error.clear();
            return true;
        }
    } else
        return false;
    const int kind = number("type");
    if (number("offset") != offset) {
        error = "设备时区已更改，请刷新";
        return false;
    }
    Event e{"draft",
            Str(input.get(), "title"),
            number("start"),
            number("m"),
            number("end"),
            number("n"),
            kind == 1,
            false,
            {}};
    if ((kind != 0 && kind != 1) || !Valid(e) ||
        std::tie(e.start, e.minute) >= std::tie(e.end, e.end_minute)) {
        error = "请检查标题和起止时间";
        return false;
    }
    if (!e.all_day) {
        Shift(e.start, e.minute, -offset);
        Shift(e.end, e.end_minute, -offset);
    }
    if (!Valid(e)) return false;
    Json body(cJSON_CreateObject(), cJSON_Delete);
    if (!body) return false;
    if (!old && !cJSON_AddStringToObject(body.get(), "transactionId", out.job.c_str())) return false;
    if ((!old || e.title != old->title) && !cJSON_AddStringToObject(body.get(), "subject", e.title.c_str()))
        return false;
    if (!old || std::tie(e.start, e.minute, e.end, e.end_minute, e.all_day) !=
                    std::tie(old->start, old->minute, old->end, old->end_minute, old->all_day)) {
        if (!cJSON_AddBoolToObject(body.get(), "isAllDay", e.all_day)) return false;
        auto stamp = [&](const char* key, int d, int m) {
            auto* obj = cJSON_AddObjectToObject(body.get(), key);
            char hour[32];
            snprintf(hour, sizeof(hour), "T%02d:%02d:00", m / 60, m % 60);
            return obj && cJSON_AddStringToObject(obj, "dateTime", (IsoDate(d) + hour).c_str()) &&
                   cJSON_AddStringToObject(obj, "timeZone", "UTC");
        };
        if (!stamp("start", e.start, e.minute) || !stamp("end", e.end, e.end_minute)) return false;
    }
    std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(body.get()), cJSON_free);
    if (!text) return false;
    out.payload = text.get();
    error.clear();
    return true;
}
std::string Encode(const Events& events) {
    Json rows(cJSON_CreateArray(), cJSON_Delete);
    if (!rows) return {};
    for (const auto& e : events) {
        Json row(cJSON_CreateObject(), cJSON_Delete);
        if (!row || !cJSON_AddStringToObject(row.get(), "id", e.key.c_str()) ||
            !cJSON_AddStringToObject(row.get(), "title", e.title.c_str()) ||
            (!e.transaction.empty() &&
             !cJSON_AddStringToObject(row.get(), "transaction", e.transaction.c_str())) ||
            (e.reference && !cJSON_AddTrueToObject(row.get(),"reference")) ||
            (e.mirror && !cJSON_AddTrueToObject(row.get(),"mirror")) ||
            !cJSON_AddStringToObject(row.get(), "etag", e.etag.c_str()) ||
            !cJSON_AddStringToObject(row.get(), "labels", e.labels.c_str()) ||
            !cJSON_AddBoolToObject(row.get(), "done", e.done) ||
            (e.completed_date && !cJSON_AddNumberToObject(row.get(), "completed_date", e.completed_date)) ||
            !cJSON_AddNumberToObject(row.get(), "start", e.start) ||
            !cJSON_AddNumberToObject(row.get(), "m", e.minute) ||
            !cJSON_AddNumberToObject(row.get(), "end", e.end) ||
            !cJSON_AddNumberToObject(row.get(), "n", e.end_minute) ||
            !cJSON_AddNumberToObject(row.get(), "type", e.holiday ? 2 : int(e.all_day)) ||
            !cJSON_AddItemToArray(rows.get(), row.get()))
            return {};
        row.release();
    }
    std::unique_ptr<char, decltype(&cJSON_free)> data(cJSON_PrintUnformatted(rows.get()), cJSON_free);
    return data ? data.get() : "";
}

bool Decode(const std::string& data, Events& events) {
    Json rows(cJSON_ParseWithOpts(data.c_str(), nullptr, true), cJSON_Delete);
    if (!cJSON_IsArray(rows.get()) || cJSON_GetArraySize(rows.get()) > int(kMaxEvents)) return false;
    Events decoded;
    for (auto row = rows->child; row; row = row->next) {
        auto number = [&](const char* key) {
            auto v = cJSON_GetObjectItemCaseSensitive(row, key);
            return cJSON_IsNumber(v) && v->valueint == v->valuedouble ? v->valueint : -1;
        };
        auto type = number("type");
        Event e{Str(row, "id"), Str(row, "title"), number("start"), number("m"),     number("end"),
                number("n"),    type > 0,          type == 2,       Str(row, "etag")};
        e.transaction = Str(row, "transaction");
        e.reference = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row,"reference"));
        e.mirror = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row,"mirror"));
        e.labels = Str(row, "labels");
        e.done = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row, "done"));
        if (cJSON_GetObjectItemCaseSensitive(row, "completed_date")) {
            e.completed_date = number("completed_date");
            if (!e.done || !planner::ValidDate(e.completed_date)) return false;
        }
        if (type < 0 || type > 2 || !Valid(e)) return false;
        decoded.push_back(std::move(e));
    }
    events = std::move(decoded);
    return true;
}

void AppendToPlanner(const Events& events, int offset, std::vector<planner::Task>& tasks) {
    uint32_t id = 0;
    for (const auto& e : events) {
        planner::Task task{++id, e.start, e.minute, e.title, false, 0, e.end, e.end_minute};
        task.event_key = e.key;
        task.done = e.done;
        task.completed_date = e.completed_date;
        task.kind = !e.labels.empty() ? planner::ItemKind::Checklist
                    : (e.holiday || e.reference) ? planner::ItemKind::Holiday
                                      : planner::ItemKind::Calendar;
        if (e.all_day)
            task.minutes = -1;
        else {
            Shift(task.date, task.minutes, offset);
            Shift(task.end_date, task.end_minutes, offset);
            if (task.date == task.end_date && task.minutes == task.end_minutes) {
                task.end_date = 0;
                task.end_minutes = -1;
            }
        }
        tasks.push_back(std::move(task));
    }
    std::stable_sort(tasks.begin(), tasks.end(), [](const auto& a, const auto& b) {
        return std::tie(a.date, a.minutes, a.kind, a.id) < std::tie(b.date, b.minutes, b.kind, b.id);
    });
}
}  // namespace outlook
