#include "official_todos.h"
#include <cJSON.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <memory>

namespace official {
namespace {
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
using planner::Delivery;
using planner::Task;
const cJSON *Field(const cJSON *o, const char *k) { return cJSON_GetObjectItemCaseSensitive(o, k); }
std::string Text(const cJSON *o, const char *k) {
    auto *v = Field(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}
Json Result(const Response &response) {
    Json obj(cJSON_ParseWithOpts(response.body.c_str(), nullptr, true), cJSON_Delete);
    const auto *code = Field(obj.get(), "code");
    if (response.status < 200 || response.status >= 300 || !cJSON_IsNumber(code) || code->valuedouble != 0)
        obj.reset();
    return obj;
}
bool SameDevice(std::string a, std::string b) {
    auto lower = [](unsigned char c) { return std::tolower(c); };
    std::transform(a.begin(), a.end(), a.begin(), lower);
    std::transform(b.begin(), b.end(), b.begin(), lower);
    return !a.empty() && a == b;
}
bool Date(const std::string &s, int &day) {
    int y, m, d;
    if (s.size() != 10 || s[4] != '-' || s[7] != '-' || sscanf(s.c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3)
        return false;
    day = y * 10000 + m * 100 + d;
    return planner::ValidDate(day);
}
bool Parse(const cJSON *row, int today, Task &t) {
    const auto *id = Field(row, "id");
    const auto *done = Field(row, "completed");
    if (!cJSON_IsNumber(id) || !(id->valuedouble >= 1 && id->valuedouble <= UINT32_MAX) ||
        uint32_t(id->valuedouble) != id->valuedouble || !cJSON_IsBool(done))
        return false;
    t.cloud_id = uint32_t(id->valuedouble);
    if (!cJSON_IsString(Field(row, "title"))) return false;
    t.title = planner::DisplayTitle(Text(row, "title"));
    t.done = cJSON_IsTrue(done);
    for (const auto* key : {"dueDate", "dueTime"}) {
        const auto* v = Field(row,key);
        if (v && !cJSON_IsNull(v) && !cJSON_IsString(v)) return false;
    }
    auto date = Text(row, "dueDate"), time = Text(row, "dueTime");
    t.undated = date.empty();
    t.date = today;
    if (!date.empty() && !Date(date, t.date)) return false;
    if (!time.empty() && !t.undated) {
        int h, m;
        if ((time.size() != 5 && !(time.size() == 8 && time.substr(5) == ":00")) || time[2] != ':' ||
            sscanf(time.c_str(), "%2d:%2d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59)
            return false;
        t.minutes = h * 60 + m;
    }
    if (t.done) {
        t.completed_date = today;
        auto *update = Field(row, "updateDate");
        if (cJSON_IsNumber(update)) {
            double epoch = update->valuedouble;
            if (epoch > 1000000000000.) epoch /= 1000.;
            if (epoch >= 1577836800 && epoch < 4102444800.) {
                const time_t ts = static_cast<time_t>(epoch);
                struct tm local{};
                if (localtime_r(&ts, &local))
                    t.completed_date = std::min(today, (local.tm_year + 1900) * 10000 +
                                                           (local.tm_mon + 1) * 100 + local.tm_mday);
            }
        }
        if (t.undated) t.date = t.completed_date;
    }
    t.delivery = Delivery::Clean;
    return planner::ValidTask(t);
}
std::string Payload(const Task& t, const std::string& device, const std::string& title,
                    bool schedule = true) {
    Json o(cJSON_CreateObject(), cJSON_Delete);
    char date[24], time[24];
    snprintf(date, sizeof(date), "%04d-%02d-%02d", t.date / 10000, t.date / 100 % 100, t.date % 100);
    snprintf(time, sizeof(time), "%02d:%02d", t.minutes / 60, t.minutes % 60);
    if (!o || (!title.empty() && !cJSON_AddStringToObject(o.get(), "title", title.c_str())) ||
        (!device.empty() && !cJSON_AddStringToObject(o.get(), "deviceId", device.c_str())) ||
        (schedule && !cJSON_AddStringToObject(o.get(), "dueDate", t.undated ? "" : date)) ||
        (schedule && !(t.minutes < 0 ? cJSON_AddNullToObject(o.get(), "dueTime")
                                     : cJSON_AddStringToObject(o.get(), "dueTime", time))))
        return {};
    if (schedule && t.calendar != planner::CalendarLink::None) {
        char span[96];
        if (t.end_date && t.minutes >= 0)
            snprintf(span, sizeof(span), "%s %s – %04d-%02d-%02d %02d:%02d", date, time, t.end_date / 10000,
                     t.end_date / 100 % 100, t.end_date % 100, t.end_minutes / 60, t.end_minutes % 60);
        else if (t.end_date && t.end_date > planner::AddDays(t.date, 1))
            snprintf(span, sizeof(span), "全天 %s – %08d", date, planner::AddDays(t.end_date, -1));
        else
            snprintf(span, sizeof(span), "全天 %s", date);
        if (!cJSON_AddStringToObject(o.get(), "description", span)) return {};
    }
    std::unique_ptr<char, decltype(&cJSON_free)> s(cJSON_PrintUnformatted(o.get()), cJSON_free);
    return s ? s.get() : "";
}
} // namespace
std::string JobId(const std::string &installation, uint32_t id) {
    std::string prefix;
    for (char c : installation)
        if (std::isxdigit(static_cast<unsigned char>(c))) prefix += std::tolower(c);
    if (prefix.size() != 32) return {};
    char suffix[9];
    snprintf(suffix, sizeof(suffix), "%08lx", static_cast<unsigned long>(id));
    return prefix.substr(0, 24) + suffix;
}

bool Synchronize(const std::string &device, const std::string &installation, int today, const Request &req,
                 std::string &message) {
    message = "官方待办读取失败";
    if (!planner::ValidDate(today) || device.empty() || JobId(installation, 1).empty()) return false;
    auto devices = Result(req("GET", "/devices", {}));
    auto *list = Field(devices.get(), "data");
    bool owned = false;
    if (cJSON_IsArray(list))
        for (auto *r = list->child; r; r = r->next)
            owned |= SameDevice(Text(r, "deviceId"), device);
    if (!owned) {
        message = "请核对官方待办密钥和设备 ID";
        return false;
    }
    std::string encoded = device;
    for (size_t i = 0; (i = encoded.find(':', i)) != encoded.npos; i += 3)
        encoded.replace(i, 1, "%3A");
    auto snapshot = Result(req("GET", "/todos?deviceId=" + encoded, {}));
    list = Field(snapshot.get(), "data");
    if (!cJSON_IsArray(list)) return false;
    std::vector<Task> local, remote;
    if (!planner::ReadSyncRows(local)) return false;
    for (auto *r = list->child; r; r = r->next) {
        Task t;
        if (!SameDevice(Text(r, "deviceId"), device) || !Parse(r, today, t) ||
            std::any_of(remote.begin(), remote.end(),
                        [&](const Task &v) { return v.cloud_id == t.cloud_id; })) {
            message = "官方列表数据不完整，已保留缓存";
            return false;
        }
        remote.push_back(std::move(t));
    }
    // Stage a unique title only during create. A lost POST response can be reconciled by
    // this marker without merging unrelated same-title tasks or replaying the POST.
    auto marker = [&](const Task& t) { return "[NOTE4C-" + JobId(installation, t.id) + "]"; };
    auto visible = remote;
    std::erase_if(visible, [&](const Task& t) {
        return std::any_of(local.begin(), local.end(), [&](const Task& l) {
            return (l.delivery == Delivery::Sending || l.delivery == Delivery::Create ||
                    (l.delivery == Delivery::Remove && !l.cloud_id)) &&
                   t.title == marker(l);
        });
    });
    if (!planner::ImportOfficial(visible, today)) {
        message = "官方待办缓存已满或无法写入";
        return false;
    }
    if (!planner::ReadSyncRows(local)) return false;
    // The service can retain a previous dueTime after accepting an all-day update.
    // Report that discrepancy without queuing endless writes or a local alarm.
    bool retained_time = std::any_of(local.begin(), local.end(), [&](const Task& t) {
        return t.calendar == planner::CalendarLink::Linked && !t.outside_calendar && t.minutes < 0 &&
               t.cloud_id &&
               std::any_of(
                   remote.begin(), remote.end(),
                   [&](const Task& r) { return t.cloud_id == r.cloud_id && r.minutes >= 0; });
    });
    int writes = 0;
    bool ambiguous = false, missing = false;
    for (auto t : local) {
        if (t.delivery == Delivery::Local || t.delivery == Delivery::Clean) continue;
        if (writes >= 4) {
            message = "官方待办继续同步";
            return true;
        }
        const auto tag = marker(t);
        if (t.delivery == Delivery::Create || t.delivery == Delivery::Sending) {
            auto it =
                std::find_if(remote.begin(), remote.end(), [&](const Task& r) { return r.title == tag; });
            uint32_t id = 0;
            if (it != remote.end())
                id = it->cloud_id;
            else if (t.delivery == Delivery::Sending) {
                ambiguous = true;
                continue;
            } else {
                const auto payload = Payload(t, device, tag);
                if (payload.empty() || !planner::StoreSyncResult(t, Delivery::Sending)) return false;
                t.delivery = Delivery::Sending;
                auto reply = req("POST", "/todos", payload);
                auto saved = Result(reply);
                Task created;
                auto* row = Field(saved.get(), "data");
                if (!SameDevice(Text(row, "deviceId"), device) || !Parse(row, today, created) ||
                    created.title != tag) {
                    message = "创建结果待核对";
                    return false;
                }
                id = created.cloud_id;
            }
            if (!planner::StoreSyncResult(t, Delivery::Edit, id)) return false;
            t.cloud_id = id;
            t.delivery = Delivery::Edit;
            t.changes = planner::kDetailsChanged | planner::kDoneChanged;
            if (it == remote.end()) {
                Task created = t;
                created.done = false;
                created.title = tag;
                remote.push_back(created);
            }
        }
        auto found = std::find_if(remote.begin(), remote.end(),
                                  [&](const Task& r) { return r.cloud_id == t.cloud_id; });
        // A delete can race the first POST. Its durable marker identifies the companion.
        if (t.delivery == Delivery::Remove && !t.cloud_id)
            found = std::find_if(remote.begin(), remote.end(), [&](const Task& r) { return r.title == tag; });
        const auto path = "/todos/" + std::to_string(found == remote.end() ? t.cloud_id : found->cloud_id);
        if (t.delivery == Delivery::Remove) {
            if (found != remote.end() && !Result(req("DELETE", path, {}))) return false;
            if (!planner::StoreSyncResult(t, Delivery::Remove)) return false;
        } else if (t.delivery == Delivery::Edit) {
            if (found == remote.end()) {
                missing = true;
                continue;
            }
            const bool rename = (t.changes & planner::kTitleMask) && t.title != found->title;
            const bool schedule = (t.changes & planner::kScheduleMask) &&
                                  (t.undated != found->undated || (!t.undated && t.date != found->date) ||
                                   t.minutes != found->minutes);
            const bool write_span =
                t.calendar != planner::CalendarLink::None && (t.changes & planner::kScheduleMask);
            if (rename || schedule || write_span) {
                auto body = Payload(t, {}, rename ? t.title : "", schedule || write_span);
                if (body.empty() || !Result(req("PUT", path, body))) return false;
            }
            if ((t.changes & planner::kDoneChanged) && t.done != found->done &&
                !Result(req("PUT", path + "/complete", {})))
                return false;
            if (!planner::StoreSyncResult(t, Delivery::Clean, t.cloud_id)) return false;
        }
        ++writes;
    }
    message = missing         ? "云端待办已删除，请移除本地记录"
              : ambiguous     ? "创建结果待核对，请在网页处理"
              : retained_time ? "已同步，官方仍保留原时刻"
                              : "官方待办已同步";
    return true;
}
} // namespace official
