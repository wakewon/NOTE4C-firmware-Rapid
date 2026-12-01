#include "agenda_protocol.h"
#include "official_todos.h"
#include "sync_policy.h"
#include <cJSON.h>
#include <algorithm>
#include <memory>
#include <set>

namespace agenda {
namespace {
using planner::CalendarLink;
using planner::Delivery;
using planner::Task;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
Json Parse(const std::string& s) { return Json(cJSON_ParseWithOpts(s.c_str(), nullptr, true), cJSON_Delete); }
const cJSON* Get(const cJSON* j, const char* k) { return cJSON_GetObjectItemCaseSensitive(j, k); }
std::string Str(const cJSON* j, const char* k) {
    auto v = Get(j, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}
std::string Print(cJSON* j) {
    std::unique_ptr<char, decltype(&cJSON_free)> s(cJSON_PrintUnformatted(j), cJSON_free);
    return s ? s.get() : "";
}
bool OK(const Reply& r) { return r.status >= 200 && r.status < 300; }
bool DatesEqual(const Task& a, const Task& b) {
    return a.undated == b.undated && (a.undated || (a.date == b.date && a.minutes == b.minutes)) &&
           a.end_date == b.end_date && a.end_minutes == b.end_minutes;
}
bool TokenId(const std::string& id) {
    return !id.empty() && id.size() <= 128 && std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '-' || c == '_';
    });
}
bool DidaResource(const cJSON* obj, const std::string& project, int today, int offset, Resource& r) {
    r.key = Str(obj, "id");
    if (!TokenId(r.key) || Str(obj, "projectId") != project) return false;
    auto tags = Get(obj, "tags");
    if (cJSON_IsArray(tags))
        for (auto tag = tags->child; tag; tag = tag->next) {
            if (!cJSON_IsString(tag)) continue;
            const std::string_view label(tag->valuestring);
            if (label.size() == 31 && label.starts_with("note4c-") &&
                label.substr(7).find_first_not_of("0123456789abcdef") == label.npos)
                r.creation_marker = label.substr(7); // Recovery for an outstanding older create.
        }
    r.document = Print(const_cast<cJSON*>(obj));
    r.version = Str(obj, "etag");
    auto& t = r.task;
    t.title = planner::DisplayTitle(Str(obj, "title"));
    const auto status = Get(obj, "status");
    if (!cJSON_IsNumber(status)) return false;
    t.done = status->valueint != 0;
    r.safe_to_edit = Str(obj, "repeatFlag").empty() && status->valueint >= 0;
    auto start = Str(obj, "startDate"), end = Str(obj, "dueDate");
    bool day = cJSON_IsTrue(Get(obj, "isAllDay"));
    t.undated = start.empty() && end.empty();
    t.date = today;
    if (start.empty()) start = end;
    if (!start.empty() && !Stamp(start, day, offset, t.date, t.minutes)) return false;
    if (!end.empty() && end != start) {
        if (!Stamp(end, day, offset, t.end_date, t.end_minutes)) return false;
        if (day) {
            t.end_date = planner::AddDays(t.end_date, 1);
            t.end_minutes = 0;
        } else if (t.end_date == t.date && t.end_minutes == t.minutes) {
            t.end_date = 0;
            t.end_minutes = -1;
        }
    }
    if (t.done) {
        int m;
        if (!Stamp(Str(obj, "completedTime"), false, offset, t.completed_date, m)) t.completed_date = today;
    }
    return planner::ValidTask(t);
}
std::string DidaBody(const Task& t, const std::string& project, const std::string& id, int offset,
                     const Resource* old, const std::string& local_key) {
    Json j = old ? Parse(old->document) : Json(cJSON_CreateObject(), cJSON_Delete);
    if (!j) return {};
    if (auto tags = cJSON_GetObjectItemCaseSensitive(j.get(), "tags"); old && cJSON_IsArray(tags)) {
        // Only retire this installation's exact legacy marker on an ordinary edit.
        // Keep user labels, including other labels beginning with "note4c-".
        const auto marker = "note4c-" + local_key;
        for (int i = cJSON_GetArraySize(tags) - 1; i >= 0; --i) {
            auto tag = cJSON_GetArrayItem(tags, i);
            if (cJSON_IsString(tag) && marker == tag->valuestring) cJSON_DeleteItemFromArray(tags, i);
        }
    }
    if (!old || ((t.changes & planner::kDoneChanged) && t.done != old->task.done)) {
        cJSON_DeleteItemFromObjectCaseSensitive(j.get(), "status");
        if (!cJSON_AddNumberToObject(j.get(), "status", t.done ? 2 : 0)) return {};
        cJSON_DeleteItemFromObjectCaseSensitive(j.get(), "completedTime");
    }
    auto str = [&](const char* k, const std::string& v) {
        cJSON_DeleteItemFromObjectCaseSensitive(j.get(), k);
        return cJSON_AddStringToObject(j.get(), k, v.c_str()) != nullptr;
    };
    if (!old && (!str("projectId", project) || !str("id", id))) return {};
    if ((!old || ((t.changes & planner::kTitleMask) && t.title != old->task.title)) && !str("title", t.title))
        return {};
    if (old && (!(t.changes & planner::kScheduleMask) || DatesEqual(t, old->task))) return Print(j.get());
    for (auto key : {"isAllDay", "startDate", "dueDate"})
        cJSON_DeleteItemFromObjectCaseSensitive(j.get(), key);
    if (!cJSON_AddBoolToObject(j.get(), "isAllDay", t.minutes < 0)) return {};
    if (t.undated) {
        if (!cJSON_AddNullToObject(j.get(), "startDate") || !cJSON_AddNullToObject(j.get(), "dueDate"))
            return {};
    } else {
        int zone = t.minutes < 0 ? 0 : offset;
        if (!str("startDate", Utc(t.date, std::max(t.minutes, 0), zone, true)) ||
            !str("dueDate",
                 Utc(t.end_date ? (t.minutes < 0 ? planner::AddDays(t.end_date, -1) : t.end_date) : t.date,
                     std::max(t.end_date ? t.end_minutes : t.minutes, 0), zone, true)))
            return {};
    }
    return Print(j.get());
}
using Write =
    std::function<bool(const Task&, const Resource*, const std::string&, std::string&, std::string&)>;
bool Tasks(std::vector<Resource>& resources, uint32_t scope, int today, bool mirror_new, bool complete,
           const std::function<std::string(const Task&)>& key_for, const Write& write, std::string& msg) {
    std::vector<Task> local, download;
    if (!planner::ReadSyncRows(local)) return false;
    std::erase_if(local, [&](const Task& t) { return t.task_scope != scope; });
    // Copied legacy tags must never let an ambiguous receipt bind an unrelated task.
    for (const auto& pending : local) {
        if (!pending.remote_key.empty() || pending.delivery != Delivery::Sending) continue;
        const auto key = key_for(pending);
        if (std::count_if(resources.begin(), resources.end(), [&](const Resource& r) {
                return r.key == key || r.creation_marker == key;
            }) > 1) {
            msg = "多条远端待办有相同创建回执，请核对";
            return false;
        }
    }
    std::set<uint32_t> ids;
    for (auto& r : resources) {
        auto& t = r.task;
        t.cloud_id = KeyNumber(r.key);
        t.remote_key = r.key;
        t.remote_version = r.version;
        t.task_scope = scope;
        if (!ids.insert(t.cloud_id).second) {
            msg = "资源标识重复，保留缓存";
            return false;
        }
        bool pending = std::any_of(local.begin(), local.end(), [&](const Task& l) {
            return (l.delivery == Delivery::Create || l.delivery == Delivery::Sending) &&
                   (key_for(l) == r.key || key_for(l) == r.creation_marker);
        });
        if (!pending) download.push_back(t);
    }
    if (!planner::ImportOfficial(download, today, scope, mirror_new, complete) ||
        !planner::ReadSyncRows(local)) {
        msg = "清单已满或版本冲突";
        return false;
    }
    bool conflict = false;
    for (auto t : local) {
        if (t.task_scope != scope || t.delivery == Delivery::Local || t.delivery == Delivery::Clean) continue;
        if (t.auto_purge && !PurgeAllowed(t, today)) {
            planner::CancelPurge(t);
            continue;
        }
        auto key = t.remote_key.empty() ? key_for(t) : t.remote_key;
        auto found = std::find_if(resources.begin(), resources.end(), [&](const Resource& r) {
            return r.key == key || (t.remote_key.empty() && r.creation_marker == key);
        });
        if (found != resources.end()) key = found->key;
        const Resource* old = found == resources.end() ? nullptr : &*found;
        if (!old && !complete) {
            conflict = true;
            continue;
        }
        const bool same =
            old && old->task.done == t.done && old->task.title == t.title && DatesEqual(t, old->task);
        if (t.delivery == Delivery::Edit && same) {
            if (!planner::StoreSyncResult(t, Delivery::Clean, t.cloud_id, key, old->version)) return false;
            continue;
        }
        if (old && (!old->safe_to_edit || (!t.remote_version.empty() && t.remote_version != old->version)) &&
            (t.delivery != Delivery::Edit || !old->safe_to_edit || (t.changes != planner::kDoneChanged))) {
            if (t.auto_purge) planner::CancelPurge(t);
            conflict = true;
            continue;
        }
        if (t.delivery == Delivery::Remove && t.auto_purge && old &&
            (!old->task.done || old->task.title != t.title || !DatesEqual(old->task, t))) {
            planner::CancelPurge(t);
            conflict = true;
            continue;
        }
        std::string version;
        if (t.delivery == Delivery::Create || t.delivery == Delivery::Sending) {
            if ((scope & 0x80000000u) && t.delivery == Delivery::Sending && !old) {
                msg = "滴答创建回执待核对，可在网页确认后重试";
                return false;
            }
            if (t.delivery == Delivery::Create && old) {
                msg = "远端标识已存在，待核对";
                return false;
            }
            if (t.delivery == Delivery::Create) {
                if (!planner::StoreSyncResult(t, Delivery::Sending)) return false;
                t.delivery = Delivery::Sending;
            }
            if (!old && !write(t, nullptr, key, version, msg)) return false;
            if (!planner::StoreSyncResult(t, Delivery::Edit, KeyNumber(key), key,
                                          old ? old->version : version))
                return false;
        } else {
            if (t.delivery != Delivery::Remove && !old) {
                msg = "远端事项已变动，保留本机修改";
                return false;
            }
            if (old && !write(t, old, key, version, msg)) return false;
            if (!planner::StoreSyncResult(t,
                                          t.delivery == Delivery::Remove ? Delivery::Remove : Delivery::Clean,
                                          t.cloud_id, key, version))
                return false;
        }
    }
    if (conflict) msg = "部分事项有冲突，已保留两端";
    return true;
}
} // namespace
bool SyncDida(const std::string& project, uint32_t scope, const std::string& install, int today, int offset,
              const Transport& http, std::string& msg, bool mirror_new) {
    constexpr auto base = "https://api.dida365.com/open/v1";
    if (!TokenId(project)) return false;
    auto req = [&](const char* m, const std::string& path, const std::string& body = {}) {
        auto r = http(m, base + path, body, "", "");
        if (!OK(r)) msg = "滴答清单 HTTP " + std::to_string(r.status);
        return r;
    };
    auto active = req("GET", "/project/" + project + "/data");
    if (!OK(active)) return false;
    auto j = Parse(active.body);
    if (Str(Get(j.get(), "project"), "id") != project) {
        msg = "滴答项目不匹配";
        return false;
    }
    std::vector<Resource> rs;
    auto append = [&](const cJSON* arr) {
        if (!cJSON_IsArray(arr)) return false;
        for (auto n = arr->child; n; n = n->next) {
            Resource r;
            if (!DidaResource(n, project, today, offset, r)) return false;
            rs.push_back(std::move(r));
        }
        return true;
    };
    if (!append(Get(j.get(), "tasks"))) return false;
    j.reset();
    active.body.clear();

    // Limit the completion query to the retention window. Older bound IDs
    // still receive an individual read before an absence can remove a row.
    int start = Cutoff(today, reminder_days);
    int calendar_start = Cutoff(today, event_days);
    if (mirror_intervals) start = std::min(start, calendar_start);
    std::string filter = "{\"projectIds\":[\"" + project + "\"]";
    if (start) filter += ",\"startDate\":\"" + Utc(planner::AddDays(start, -1), 0, offset, true) + "\"";
    auto completed = req("POST", "/task/completed", filter + "}");
    if (!OK(completed)) return false;
    auto dones = Parse(completed.body);
    if (!cJSON_IsArray(dones.get()) || cJSON_GetArraySize(dones.get()) >= 200) {
        msg = "已完成清单不完整，保留缓存";
        return false;
    }
    if (!append(dones.get())) return false;
    dones.reset();
    std::vector<Task> tracked;
    if (!planner::ReadSyncRows(tracked)) return false;
    for (const auto& t : tracked) {
        if (t.task_scope != scope || t.remote_key.empty() || !t.cloud_id ||
            std::any_of(rs.begin(), rs.end(), [&](const Resource& r) { return r.key == t.remote_key; }))
            continue;
        auto latest =
            http("GET", std::string(base) + "/project/" + project + "/task/" + t.remote_key, "", "", "");
        if (latest.status == 404) continue;
        auto obj = Parse(latest.body);
        Resource r;
        if (!OK(latest) || !DidaResource(obj.get(), project, today, offset, r) || r.key != t.remote_key) {
            msg = "已绑定任务状态待核对，保留缓存";
            return false;
        }
        rs.push_back(std::move(r));
    }
    auto key = [&](const Task& t) {
        auto id = official::JobId(install, t.id);
        return id.substr(8);
    };
    auto write = [&](const Task& t, const Resource* old, const std::string& id, std::string& version,
                     std::string& detail) {
        auto taskpath = "/project/" + project + "/task/" + id;
        if (t.delivery == Delivery::Remove) {
            if (t.auto_purge) {
                auto latest = req("GET", taskpath);
                if (latest.status == 404) return true;
                if (!OK(latest)) return false;
                auto j = Parse(latest.body);
                Resource checked;
                if (!DidaResource(j.get(), project, today, offset, checked) || checked.key != id ||
                    !checked.task.done || !checked.safe_to_edit || checked.task.title != t.title ||
                    !DatesEqual(t, checked.task) || !old || old->version.empty() ||
                    checked.version != old->version) {
                    planner::CancelPurge(t);
                    detail = "滴答事项已改动，保留云端";
                    return false;
                }
            }
            auto r = req("DELETE", taskpath);
            return OK(r) || r.status == 404;
        }
        // Batch updates accept the Task status (including reopening) and return a result per ID.
        Task wanted = t;
        if (old && t.changes == planner::kDoneChanged) {
            wanted = old->task;
            wanted.done = t.done;
        }
        auto body = DidaBody(t, project, id, offset, old, key(t));
        if (body.empty()) return false;
        auto r =
            req("POST", "/task/batch", "{\"" + std::string(old ? "update" : "add") + "\":[" + body + "]}");
        if (!OK(r)) return false;
        auto result = Parse(r.body);
        version = Str(Get(result.get(), "id2etag"), id.c_str());
        if (version.empty() || Get(Get(result.get(), "id2error"), id.c_str())) {
            detail = "滴答未确认写入，已保留本机记录";
            return false;
        }
        auto check = req("GET", taskpath);
        if (!OK(check)) return false;
        auto record = Parse(check.body);
        Resource v;
        if (!DidaResource(record.get(), project, today, offset, v) || v.key != id ||
            v.task.done != wanted.done || v.task.title != wanted.title || !DatesEqual(v.task, wanted)) {
            detail = "滴答状态未确认，请核对";
            return false;
        }
        version = v.version;
        return true;
    };
    if (!Tasks(rs, scope, today, mirror_new, true, key, write, msg)) return false;
    if (msg.empty()) msg = "滴答清单已同步";
    return true;
}
bool SyncDav(const Credentials& cfg, bool event, uint32_t scope, const std::string& install, int today,
             int offset, const Transport& http, std::string& msg, bool mirror_new) {
    const auto& url = cfg.collection;
    const std::string opener = "xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\"";
    const std::string comp = event ? "VEVENT" : "VTODO";
    std::vector<DavEntry> entries;
    auto cap =
        http("PROPFIND", url,
             "<d:propfind " + opener +
                 "><d:prop><d:resourcetype/><c:supported-calendar-component-set/></d:prop></d:propfind>",
             "Depth", "0");
    if (cap.status != 207 || !DavResponse(cap.body, entries) || entries.size() != 1 || !entries[0].calendar ||
        (entries[0].components && !(event ? entries[0].event : entries[0].todo))) {
        msg = "请核对集合地址、授权和 " + comp + " 支持";
        return false;
    }
    const auto from = Utc(planner::AddDays(today, -8), 0, offset),
               until = Utc(planner::AddMonths(today, 2), 0, offset);
    std::string range = "start=\"" + from + "\" end=\"" + until + "\"";
    std::string data =
        event ? "<c:calendar-data><c:expand " + range + "/></c:calendar-data>" : "<c:calendar-data/>";
    auto res = http("REPORT", url,
                    "<c:calendar-query " + opener + "><d:prop><d:getetag/>" + data +
                        "</d:prop><c:filter><c:comp-filter name=\"VCALENDAR\"><c:comp-filter name=\"" + comp +
                        "\">" + (event ? "<c:time-range " + range + "/>" : "") +
                        "</c:comp-filter></c:comp-filter></c:filter></c:calendar-query>",
                    "Depth", "1");
    if (res.status != 207 || !DavResponse(res.body, entries)) {
        msg = "CalDAV 列表不完整 HTTP " + std::to_string(res.status);
        return false;
    }
    std::vector<Resource> rows;
    int skipped = 0;
    for (auto& e : entries) {
        e.href = ChildUrl(url, e.href);
        if (e.href.empty() || e.data.empty() || e.version.empty() ||
            !CalendarResource(e, event, today, offset, rows, skipped)) {
            msg = "CalDAV 资源不完整";
            return false;
        }
    }
    auto key = [&](const Task& t) { return url + "note4c-" + official::JobId(install, t.id) + ".ics"; };
    auto write = [&](const Task& t, const Resource* old, const std::string& id, std::string& version,
                     std::string& detail) {
        if (ChildUrl(url, id) != id) return false;
        bool del = t.delivery == Delivery::Remove || t.calendar == CalendarLink::Remove;
        Task desired = t;
        if (old && !event && t.changes == planner::kDoneChanged) {
            desired = old->task;
            desired.done = t.done;
            desired.completed_date = t.completed_date;
        }
        auto body = del ? std::string{}
                        : CalendarDocument(desired, event, "note4c-" + official::JobId(install, t.id), offset,
                                           old ? old->document : "");
        if (!del && old && !event && t.changes == planner::kDoneChanged)
            body = CalendarCompletion(old->document, t.done, t.completed_date ? t.completed_date : today,
                                      offset);
        auto r = http(del ? "DELETE" : "PUT", id, body, old ? "If-Match" : "If-None-Match",
                      old ? old->version : "*");
        if (!OK(r)) {
            detail = "CalDAV 写入待核对 HTTP " + std::to_string(r.status);
            return false;
        }
        version = r.etag;
        return true;
    };
    if (!event) {
        // Partial decoding must never imply remote deletion.

        if (!Tasks(rows, scope, today, mirror_new, !skipped, key, write, msg)) return false;
    } else {
        std::vector<Task> local, projected;
        if (!planner::ReadSyncRows(local)) return false;
        for (auto& r : rows) {
            r.task.event_key = r.key;
            r.task.event_version = r.safe_to_edit ? r.version : "";
            projected.push_back(r.task);
        }
        for (auto t : local) {
            if (t.cal_scope != scope) continue;
            if (t.calendar == CalendarLink::Edit || t.calendar == CalendarLink::Remove) {
                if (t.auto_purge && !PurgeAllowed(t, today)) {
                    planner::CancelPurge(t);
                    continue;
                }
                if (t.calendar == CalendarLink::Remove && !planner::CalendarPurgeReady(t)) continue;
                // Expanded calendarView data cannot safely be written back. GET the original object.
                auto current = http("GET", t.event_key, "", "", "");
                if (current.status == 404 && t.calendar == CalendarLink::Remove) {
                    if (!planner::CalendarDeleted(t.event_key, scope)) return false;
                    std::erase_if(projected, [&](const Task& p) { return p.event_key == t.event_key; });
                    continue;
                }
                std::vector<Resource> originals;
                int ignored = 0;
                if (current.status != 200 || current.etag.empty() || current.etag != t.event_version ||
                    !CalendarResource({t.event_key, current.etag, current.body}, true, today, offset,
                                      originals, ignored) ||
                    originals.size() != 1 || !originals.front().safe_to_edit) {
                    if (t.auto_purge) planner::CancelPurge(t);
                    msg = "日历版本已变化，两端均保留";
                    return false;
                }
                auto& record = originals.front();
                std::string version;
                if (!write(t, &record, t.event_key, version, msg)) return false;
                std::erase_if(projected, [&](const Task& p) { return p.event_key == t.event_key; });
                if (t.calendar == CalendarLink::Edit) {
                    if (!planner::UpdateCalendarLink(t, CalendarLink::Linked, t.event_key)) return false;
                    t.event_version = version;
                    projected.push_back(t);
                } else if (!planner::CalendarDeleted(t.event_key, scope))
                    return false;
                continue;
            }
            if (t.calendar != CalendarLink::Create && t.calendar != CalendarLink::Sending) continue;
            auto id = key(t);
            auto found = std::find_if(rows.begin(), rows.end(), [&](auto& r) { return r.key == id; });
            if (t.calendar == CalendarLink::Create) {
                if (found != rows.end() || !planner::UpdateCalendarLink(t, CalendarLink::Sending))
                    return false;
                t.calendar = CalendarLink::Sending;
            }
            std::string v;
            if (found == rows.end()) {
                auto r = http("GET", id, "", "", "");
                if (r.status != 404) {
                    if (!OK(r) ||
                        r.body.find("UID:note4c-" + official::JobId(install, t.id)) == r.body.npos) {
                        msg = "日历回执待核对";
                        return false;
                    }
                } else if (!write(t, nullptr, id, v, msg))
                    return false;
                auto copy = t;
                copy.event_key = id;
                projected.push_back(std::move(copy));
            }
            if (!planner::UpdateCalendarLink(t, CalendarLink::Linked, id)) return false;
        }
        if (!planner::ReconcileCalendar(projected, planner::AddDays(today, -8), scope, !skipped))
            return false;
    }
    if (msg.empty()) msg = skipped ? "CalDAV 已同步，部分日程格式暂不支持" : "CalDAV 已同步";
    return true;
}
} // namespace agenda
