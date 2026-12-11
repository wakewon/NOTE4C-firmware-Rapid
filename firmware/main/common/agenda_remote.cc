#include "agenda_protocol.h"
#include "official_todos.h"
#include "sync_policy.h"
#include <cJSON.h>
#include <algorithm>
#include <cstdio>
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
    // A free account keeps one instant: the end of a range lives in the notes,
    // where a phone shows it and a user may change it.
    if (!t.end_date) official::ReadSpan(Str(obj, "content"), t);
    return planner::ValidTask(t);
}
// Set when a range came back as its due point: this account keeps no ranges
// although the settings say it does. Saving the settings tries again.
std::atomic<uint32_t> ranges_refused{UINT32_MAX};
bool DidaRanges() { return dida_ranges && ranges_refused != settings_revision; }
std::string DidaBody(const Task& t, const std::string& project, const std::string& id, int offset,
                     const Resource* old, const std::string& local_key, bool ranges) {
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
        const int zone = t.minutes < 0 ? 0 : offset;
        const auto start = Utc(t.date, std::max(t.minutes, 0), zone, true);
        // Without the membership a range is sent as its start, when it should
        // remind, and its end as a line of notes (official::WithSpan).
        const auto due = ranges && t.end_date
            ? Utc(t.minutes < 0 ? planner::AddDays(t.end_date, -1) : t.end_date, std::max(t.end_minutes, 0), zone, true)
            : start;
        if (!str("startDate", start) || !str("dueDate", due)) return {};
        // Dida notifies only through `reminders`, and its API adds none, so a
        // task the device created never alerted the phone. Give it the app's
        // own "on time" default, relative to the start; the end point earlier
        // firmware left gets it when it is moved. A user's reminders stay.
        const auto* listed = Get(j.get(), "reminders");
        if (t.minutes >= 0 && (!old || planner::DidaDueOnly(t, old->task)) &&
            (!cJSON_IsArray(listed) || !cJSON_GetArraySize(listed))) {
            cJSON_DeleteItemFromObjectCaseSensitive(j.get(), "reminders");
            auto* reminders = cJSON_AddArrayToObject(j.get(), "reminders");
            if (!reminders || !cJSON_AddItemToArray(reminders, cJSON_CreateString("TRIGGER:PT0S"))) return {};
        }
    }
    const auto notes = Str(j.get(), "content");
    const auto with_span = official::WithSpan(notes, old ? &old->task : nullptr, t, !ranges);
    if (with_span != notes && !str("content", with_span)) return {};
    return Print(j.get());
}
using Write =
    std::function<bool(Task&, const Resource*, std::string&, std::string&, std::string&, bool&)>;
bool Tasks(std::vector<Resource>& resources, uint32_t scope, int today, bool mirror_new, bool complete,
           const std::function<std::string(const Task&)>& key_for, const Write& write, std::string& msg) {
    const bool dida = (scope & 0x80000000u) != 0;
    std::vector<Task> local, download;
    if (!planner::ReadSyncRows(local)) return false;
    std::erase_if(local, [&](const Task& t) { return t.task_scope != scope; });
    std::set<uint32_t> ambiguous;
    // Copied legacy tags must never let an ambiguous receipt bind an unrelated task.
    for (const auto& pending : local) {
        if (pending.cloud_id || pending.delivery != Delivery::Sending) continue;
        const auto key = key_for(pending);
        if (std::count_if(resources.begin(), resources.end(), [&](const Resource& r) {
                return r.key == key || r.creation_marker == key;
            }) > 1) {
            ambiguous.insert(pending.id);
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
            return !ambiguous.contains(l.id) && ((l.delivery == Delivery::Create && !(l.migration_sides & planner::CopyReminders)) ||
                    l.delivery == Delivery::Sending) &&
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
    std::string first_rejection;
    unsigned review_count = 0;
    for (auto t : local) {
        if (t.task_scope != scope || t.delivery == Delivery::Local || t.delivery == Delivery::Clean ||
            DeferredMigration(t)) continue;
        if (ambiguous.contains(t.id)) {
            ++review_count;
            continue;
        }
        if (t.auto_purge && !PurgeAllowed(t, today)) {
            planner::CancelPurge(t);
            continue;
        }
        auto key = t.remote_key.empty() ? key_for(t) : t.remote_key;
        auto found = std::find_if(resources.begin(), resources.end(), [&](const Resource& r) {
            return r.key == key || (!t.cloud_id && r.creation_marker == key);
        });
        if (found != resources.end()) key = found->key;
        const Resource* old = found == resources.end() ? nullptr : &*found;
        if (!complete && (!old || t.delivery == Delivery::Remove)) {
            conflict = true;
            continue;
        }
        const bool same =
            old && old->task.done == t.done && old->task.title == t.title && DatesEqual(t, old->task);
        if (t.delivery == Delivery::Edit && same) {
            if (!planner::StoreSyncResult(t, Delivery::Clean, t.cloud_id, key, old->version)) return false;
            continue;
        }
        if (old && !(t.delivery == Delivery::Sending && same) &&
            (!old->safe_to_edit || (!t.remote_version.empty() && t.remote_version != old->version)) &&
            (t.delivery != Delivery::Edit || !old->safe_to_edit || (t.changes != planner::kDoneChanged))) {
            if (t.auto_purge) planner::CancelPurge(t);
            else if (t.delivery == Delivery::Remove &&
                     !planner::StoreSyncResult(t, Delivery::Clean, t.cloud_id, key, old->version)) return false;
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
        bool row_rejected = false;
        if (t.delivery == Delivery::Create || t.delivery == Delivery::Sending) {
            // Dida can replace the submitted ID. A missing client ID never proves
            // that the previous POST failed. Other rows can still be delivered.
            if (dida && t.delivery == Delivery::Sending && !old) {
                if (t.cloud_id) first_rejection = "滴答已返回编号，联网后自动复查";
                else ++review_count;
                continue;
            }
            if (t.delivery == Delivery::Create && old) {
                msg = "远端标识已存在，待核对";
                return false;
            }
            if (t.delivery == Delivery::Create) {
                const auto receipt = (scope & 0x80000000u) ? key : std::string{};
                if (!planner::StoreSyncResult(t, Delivery::Sending, 0, receipt)) return false;
                t.changes = 0;
                t.remote_key = receipt;
                t.delivery = Delivery::Sending;
            }
            if (!old && !write(t, nullptr, key, version, msg, row_rejected)) {
                if (!row_rejected) return false;
                if (first_rejection.empty()) first_rejection = msg;
                continue;
            }
            const auto state = (same || (!old && dida)) ? Delivery::Clean : Delivery::Edit;
            if (!planner::StoreSyncResult(t, state, KeyNumber(key), key,
                                          old ? old->version : version))
                return false;
        } else {
            if (t.delivery != Delivery::Remove && !old) {
                msg = "远端事项已变动，保留本机修改";
                return false;
            }
            if (old && !write(t, old, key, version, msg, row_rejected)) {
                if (!row_rejected) return false;
                if (first_rejection.empty()) first_rejection = msg;
                continue;
            }
            if (!planner::StoreSyncResult(t,
                                          t.delivery == Delivery::Remove ? Delivery::Remove : Delivery::Clean,
                                          t.cloud_id, key, version))
                return false;
        }
    }
    if (!first_rejection.empty()) { msg = first_rejection; return false; }
    if (review_count) msg = std::to_string(review_count) + " 项滴答回执缺失，可在待办编辑核对";
    else if (conflict) msg = "部分事项有冲突，已保留两端";
    return true;
}
} // namespace
bool SyncDida(const std::string& project, uint32_t scope, const std::string& install, int today, int offset,
              const Transport& http, std::string& msg, bool mirror_new) {
    constexpr auto base = "https://api.dida365.com/open/v1";
    if (!TokenId(project) || official::JobId(install, 1).empty()) {
        msg = "滴答清单或设备编号无效";
        return false;
    }
    auto req = [&](const char* m, const std::string& path, const std::string& body = {}) {
        auto r = http(m, base + path, body, "", "");
        if (!OK(r)) msg = !r.status ? "滴答网络中断，联网后自动重试" :
            r.status == 401 ? "滴答令牌无效，请更新同步设置" :
            r.status == 403 ? "滴答拒绝访问，请检查清单权限" :
            r.status == 429 ? "滴答请求受限，稍后自动重试" : "滴答清单 HTTP " + std::to_string(r.status);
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
    if (!append(Get(j.get(), "tasks"))) { msg = "滴答清单数据不完整，保留本机记录"; return false; }
    j.reset();
    active.body.clear();

    // Completed history is never imported as new work. Read by stable ID only when a
    // known row has disappeared from the active project or a create is awaiting its receipt.
    auto legacy_key = [&](const Task& t) { return official::JobId(install, t.id).substr(8); };
    auto key = [&](const Task& t) {
        if (!t.remote_key.empty()) return t.remote_key;
        auto id = legacy_key(t);
        if ((t.detached_sides & planner::CopyReminders) && t.delivery == Delivery::Create) {
            // The old project may still own the original device-generated ID.
            char prefix[9];
            snprintf(prefix, sizeof(prefix), "%08lx", static_cast<unsigned long>(KeyNumber(install + "/" + project)));
            id.replace(0, 8, prefix);
        }
        return id;
    };
    std::vector<Task> tracked;
    if (!planner::ReadSyncRows(tracked)) return false;
    for (const auto& t : tracked) {
        if (t.task_scope != scope) continue;
        const bool awaiting = t.delivery == Delivery::Sending && !t.cloud_id;
        if (!awaiting && (t.remote_key.empty() || !t.cloud_id)) continue;
        const auto id = awaiting ? key(t) : t.remote_key;
        if (std::any_of(rs.begin(), rs.end(), [&](const Resource& r) {
                return r.key == id || (awaiting && r.creation_marker == id);
            })) continue;
        auto latest = req("GET", "/project/" + project + "/task/" + id);
        if (latest.status == 404 || latest.status == 410) continue;
        if (!OK(latest)) return false;
        auto obj = Parse(latest.body);
        Resource r;
        if (!DidaResource(obj.get(), project, today, offset, r) || r.key != id) {
            msg = "滴答任务详情不完整，保留本机记录";
            return false;
        }
        // Soft-deleted tasks can still answer the detail GET with 200 and
        // their former open status. Only the complete active list asserts
        // membership. A completed detail is useful for a known binding.
        if (r.task.done || t.delivery == Delivery::Sending) rs.push_back(std::move(r));
    }
    bool collapsed = false, refused = false, ranges = DidaRanges();
    for (auto& r : rs) {
        auto bound = std::find_if(tracked.begin(), tracked.end(), [&](const Task& t) {
            return t.task_scope == scope && t.cloud_id && t.remote_key == r.key;
        });
        if (bound == tracked.end() || !planner::DidaCollapsed(*bound, r.task)) continue;
        collapsed = true;
        if (bound->delivery == Delivery::Edit && (bound->changes & planner::kScheduleMask)) continue;
        // Earlier firmware sent the whole range and Dida kept its end; with the
        // membership the start point becomes the range. The write below sends
        // an open copy once.
        const bool start_point = planner::DidaStartPoint(*bound, r.task);
        if (!bound->done && !r.task.done && (!start_point || ranges) &&
            planner::ResendSchedule(*bound, r.version))
            continue;
        // Keep the interval on this known row when Dida holds just its point.
        // If the user moves that point in Dida, the new schedule is imported normally.
        r.task.date = bound->date;
        r.task.minutes = bound->minutes;
        r.task.end_date = bound->end_date;
        r.task.end_minutes = bound->end_minutes;
    }
    // A range the store may reattach by its details (planner::MatchDetached):
    // a create whose receipt was lost, returning under an ID Dida chose, or a
    // row detached from this list by a provider switch. Dida holds it as its
    // start point, so give the one unambiguous copy the row's interval; the
    // exact match then keeps it, where it used to import a second, shorter item.
    auto unbound = [&](const Resource& r) {
        return std::none_of(tracked.begin(), tracked.end(), [&](const Task& t) {
            return t.task_scope == scope && t.cloud_id && t.remote_key == r.key;
        });
    };
    auto awaiting = [&](const Task& t) {
        if (t.task_scope == scope && t.delivery == Delivery::Sending && !t.cloud_id) return true;
        if ((t.detached_sides & planner::CopyReminders) && t.delivery == Delivery::Local) return true;
        return (t.migration_sides & planner::CopyReminders) && t.delivery == Delivery::Create && t.task_scope == scope;
    };
    auto copy_of = [](const Task& t, const Resource& r) {
        return r.task.title == t.title && r.task.done == t.done && planner::DidaStartPoint(t, r.task);
    };
    for (const auto& t : tracked) {
        if (!awaiting(t)) continue;
        Resource* match = nullptr;
        int copies = 0;
        for (auto& r : rs)
            if (unbound(r) && copy_of(t, r)) {
                match = &r;
                ++copies;
            }
        if (copies != 1 || std::count_if(tracked.begin(), tracked.end(), [&](const Task& other) {
                return awaiting(other) && copy_of(other, *match);
            }) != 1) continue;
        match->task.end_date = t.end_date;
        match->task.end_minutes = t.end_minutes;
    }
    msg.clear(); // A missing ID is an expected outcome of the detail lookup.
    auto write = [&](Task& t, const Resource* old, std::string& id, std::string& version,
                     std::string& detail, bool& row_rejected) {
        auto taskpath = "/project/" + project + "/task/" + id;
        if (t.delivery == Delivery::Remove) {
            {
                auto latest = req("GET", taskpath);
                if (latest.status == 404) return true;
                if (!OK(latest)) return false;
                auto j = Parse(latest.body);
                Resource checked;
                if (!DidaResource(j.get(), project, today, offset, checked) || checked.key != id ||
                    (t.auto_purge && !checked.task.done) || checked.task.done != t.done || !checked.safe_to_edit || checked.task.title != t.title ||
                    (!DatesEqual(t, checked.task) && !planner::DidaCollapsed(t, checked.task)) || !old || old->version.empty() ||
                    checked.version != old->version) {
                    if (t.auto_purge) planner::CancelPurge(t);
                    else if (!planner::StoreSyncResult(t, Delivery::Clean, t.cloud_id, id, checked.version)) return false;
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
        auto body = DidaBody(t, project, id, offset, old, legacy_key(t), ranges);
        if (body.empty()) return false;
        auto r =
            req("POST", "/task/batch", "{\"" + std::string(old ? "update" : "add") + "\":[" + body + "]}");
        if (!OK(r)) {
            if (!old && (r.status == 400 || r.status == 401 || r.status == 403 || r.status == 429))
                planner::StoreSyncResult(t, Delivery::Create, 0, id); // Explicit refusal before acceptance.
            return false;
        }
        auto result = Parse(r.body);
        const auto* accepted = Get(result.get(), "id2etag");
        const auto* errors = Get(result.get(), "id2error");
        const auto* rejected = cJSON_IsObject(errors) ? errors->child : nullptr;
        const std::string code = cJSON_IsString(rejected) ? rejected->valuestring : "";
        const auto* ack = cJSON_IsObject(accepted) ? accepted->child : nullptr;
        // We submit exactly one task per request. The service owns the ID on
        // creation. Updates and EXISTED recovery must refer to our exact ID.
        if (ack && !ack->next && !rejected && cJSON_IsString(ack) && ack->string &&
            TokenId(ack->string) && (!old || id == ack->string)) {
            version = ack->valuestring;
            if (!old && !version.empty()) {
                id = ack->string;
                const auto cloud_id = KeyNumber(id);
                if (!planner::StoreSyncResult(t, Delivery::Sending, cloud_id, id, version)) {
                    detail = "本机事项已变更，联网后自动复查";
                    return false;
                }
                t.cloud_id = cloud_id;
                t.remote_key = id;
                t.remote_version = version;
                t.changes = 0;
                taskpath = "/project/" + project + "/task/" + id;
            }
        }
        if (rejected && code != "EXISTED") {
            row_rejected = true;
            if (!old && !ack && !rejected->next && (code == "EXCEED_QUOTA" || code == "NO_PROJECT_PERMISSION" ||
                code == "NO_TEAM_PERMISSION")) planner::StoreSyncResult(t, Delivery::Create, 0, id);
            if (code == "DELETED") detail = "滴答已删除该编号，已保留本机事项";
            else if (code == "EXCEED_QUOTA") detail = "滴答清单已达容量上限";
            else if (code == "NO_PROJECT_PERMISSION" || code == "NO_TEAM_PERMISSION") detail = "滴答拒绝写入，请检查清单权限";
            else if (code == "NOT_EXISTED" || code == "PROJECT_MOVE_ERROR") detail = "滴答事项已移动或不存在";
            else detail = "滴答拒绝此项写入，其他事项继续同步";
            return false;
        }
        if (version.empty() && !(code == "EXISTED" && rejected && !rejected->next &&
                                 rejected->string && id == rejected->string && !ack)) {
            row_rejected = true;
            detail = "滴答写入回执不完整，联网后自动复查";
            return false;
        }
        auto check = req("GET", taskpath);
        if (!OK(check)) {
            if (check.status == 404 || check.status == 410) {
                row_rejected = true;
                detail = code == "EXISTED" ? "滴答编号存在但不在本清单，其他事项继续同步" : "滴答写入后暂未查到，联网后自动复查";
            }
            return false;
        }
        auto record = Parse(check.body);
        Resource v;
        if (!DidaResource(record.get(), project, today, offset, v) || v.key != id || v.task.title != wanted.title) {
            row_rejected = true;
            detail = "滴答读回的事项不一致，请核对标题";
            return false;
        }
        if (ranges && !DatesEqual(v.task, wanted) && planner::DidaDueOnly(wanted, v.task)) {
            // The account kept only the end: no membership after all. Move this
            // copy to its start now and send the others that way until the
            // settings are saved again.
            ranges_refused = settings_revision.load();
            ranges = false;
            refused = true;
            Task start = t;
            start.changes = planner::kScheduleChanged;
            auto again = DidaBody(start, project, id, offset, &v, legacy_key(t), false);
            if (again.empty()) return false;
            auto moved = req("POST", "/task/batch", "{\"update\":[" + again + "]}");
            auto receipt = Parse(moved.body);
            const auto* etags = Get(receipt.get(), "id2etag");
            const auto* moved_ack = cJSON_IsObject(etags) ? etags->child : nullptr;
            if (!OK(moved) || !moved_ack || !moved_ack->string || id != moved_ack->string) return false;
            check = req("GET", taskpath);
            if (!OK(check)) return false;
            record = Parse(check.body);
            v = {};
            if (!DidaResource(record.get(), project, today, offset, v) || v.key != id || v.task.title != wanted.title) {
                row_rejected = true;
                detail = "滴答读回的事项不一致，请核对标题";
                return false;
            }
        }
        const bool point = planner::DidaStartPoint(wanted, v.task);
        if (!DatesEqual(v.task, wanted) && !point) {
            row_rejected = true;
            detail = "滴答返回的时间不一致，已保留本机修改";
            return false;
        }
        collapsed |= point;
        // The real create endpoint accepts status=2 but returns an open task.
        // Complete only the verified new object. A lost response resumes by ID.
        if (!old && t.done && !v.task.done) {
            auto completed = req("POST", taskpath + "/complete");
            if (!OK(completed)) return false;
            auto readback = req("GET", taskpath);
            if (!OK(readback)) return false;
            auto doc = Parse(readback.body);
            Resource verified;
            if (!DidaResource(doc.get(), project, today, offset, verified) || verified.key != id ||
                verified.task.title != wanted.title ||
                (!DatesEqual(verified.task, wanted) && !planner::DidaStartPoint(wanted, verified.task))) {
                row_rejected = true;
                detail = "滴答完成状态读回不一致，已保留本机记录";
                return false;
            }
            v = std::move(verified);
        }
        if (v.task.done != wanted.done) {
            row_rejected = true;
            detail = "滴答完成状态尚未更新，联网后复查";
            return false;
        }
        if (!v.version.empty()) version = v.version;
        return true;
    };
    if (!Tasks(rs, scope, today, mirror_new, true, key, write, msg)) return false;
    if (msg.empty())
        msg = refused     ? "滴答未保存时间段（需会员），已按开始时刻同步"
              : collapsed ? "滴答已同步，时间段按开始时刻保存"
                          : "滴答清单已同步";
    return true;
}
bool SyncDav(const Credentials& cfg, bool event, uint32_t scope, const std::string& install, int today, int offset,
             const Transport& http, std::string& msg, bool mirror_new, const std::vector<DavCalendar>& calendars) {
    if (official::JobId(install, 1).empty()) {
        msg = "设备标识暂不可用";
        return false;
    }
    std::vector<DavCalendar> sources = event ? calendars : std::vector<DavCalendar>{};
    if (sources.empty()) sources.push_back({cfg.collection, {}, 1, true});
    const auto destination =
        std::find_if(sources.begin(), sources.end(), [](const auto& c) { return c.destination; });
    const std::string url = destination == sources.end() ? "" : destination->url;
    auto owner = [&](const std::string& key) {
        return std::find_if(sources.begin(), sources.end(), [&](const auto& c) {
            const auto resource = key.substr(0, key.find('#'));
            return c.role && !resource.empty() && ChildUrl(c.url, resource) == resource;
        });
    };
    const std::string opener = "xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\"";
    const std::string comp = event ? "VEVENT" : "VTODO";
    bool needs_destination = false;
    std::vector<Resource> rows;
    int skipped = 0;
    for (auto& source : sources) {
        if (!source.role) continue;
        const auto& url = source.url;
        std::vector<DavEntry> entries;
        auto cap = http(
            "PROPFIND", url,
            "<d:propfind " + opener +
                "><d:prop><d:resourcetype/><d:current-user-privilege-set/><c:supported-calendar-component-set/></d:prop></d:propfind>",
            "Depth", "0");
        if (cap.status != 207 || !DavResponse(cap.body, entries) || entries.size() != 1 || !entries[0].calendar ||
            (entries[0].components && !(event ? entries[0].event : entries[0].todo))) {
            msg = "请核对集合地址、授权和 " + comp + " 支持";
            return false;
        }
        if (entries[0].privileges) source.can_create = entries[0].bind;
        const auto from = Utc(today, 0, offset), until = Utc(planner::AddMonths(today, 2), 0, offset);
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
        for (auto& e : entries) {
            e.href = ChildUrl(url, e.href);
            const size_t before = rows.size();
            if (e.href.empty() || e.data.empty() || e.version.empty() ||
                !CalendarResource(e, event, today, offset, rows, skipped)) {
                msg = "CalDAV 资源不完整";
                return false;
            }
            if (rows.size() > planner::kMaxTasks && event) {
                msg = "日历超出本机容量";
                return false;
            }
            for (size_t i = before; event && i < rows.size(); ++i) {
                auto& task = rows[i].task;
                if (!calendars.empty())
                    task.kind = source.role == 3 ? planner::ItemKind::Holiday : planner::ItemKind::Calendar;
                if (task.kind != planner::ItemKind::Holiday && source.role == 4)
                    task.delivery = planner::Delivery::Create;
            }
        }
    }
    auto uid = [&](const Task& t) {
        return (event ? "note4c-event-" : "note4c-") + official::JobId(install, t.id);
    };
    auto key = [&](const Task& t) { return url + uid(t) + ".ics"; };
    auto write = [&](const Task& t, const Resource* old, const std::string& id, std::string& version,
                     std::string& detail, const bool& = false) {
        auto collection = owner(id);
        if (collection == sources.end()) return false;
        if (!old && !collection->can_create) {
            detail = "服务器禁止在此集合中新建事项";
            return false;
        }
        const bool del = event ? t.calendar == CalendarLink::Remove : t.delivery == Delivery::Remove;
        Task desired = t;
        if (old && !event && t.changes == planner::kDoneChanged) {
            desired = old->task;
            desired.done = t.done;
            desired.completed_date = t.completed_date;
        }
        auto body =
            del ? std::string{} : CalendarDocument(desired, event, uid(t), offset, old ? old->document : "");
        if (!del && old && !event && t.changes == planner::kDoneChanged)
            body = CalendarCompletion(old->document, t.done, t.completed_date ? t.completed_date : today, offset);
        auto r =
            http(del ? "DELETE" : "PUT", id, body, old ? "If-Match" : "If-None-Match", old ? old->version : "*");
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
        const int minute = planner::LocalMinute();
        if (!planner::ReadSyncRows(local)) return false;
        for (auto& r : rows) {
            if (planner::CalendarEnded(r.task, today, minute) &&
                (r.task.kind == planner::ItemKind::Holiday ||
                 std::none_of(local.begin(), local.end(), [&](const Task& t) {
                     return t.cal_scope == scope && t.event_key == r.key && !t.auto_purge &&
                            !agenda::Expired(t, today);
                 })))
                continue;
            r.task.event_key = r.key;
            r.task.event_version = r.safe_to_edit ? r.version : "";
            projected.push_back(r.task);
        }
        if ((!skipped && !planner::MatchCalendarCopies(projected, scope)) || !planner::ReadSyncRows(local))
            return false;
        // A draft created on this device already owns its calendar and reminder bindings.
        for (auto& e : projected) {
            const auto c = owner(e.event_key);
            if (c == sources.end()) continue;
            for (const auto& t : local) {
                if (t.cal_scope == scope && !t.event_key.empty() && t.event_key == e.event_key &&
                    e.event_key == c->url + uid(t) + ".ics") {
                    e.id = t.id;
                    break;
                }
            }
        }
        static size_t history_cursor = 0;
        const auto first = local.empty() ? 0 : history_cursor % local.size();
        history_cursor += 3;
        for (size_t i = 0; i < local.size(); ++i) {
            auto t = local[i];
            if (t.cal_scope != scope || (skipped && t.calendar == CalendarLink::Remove)) continue;
            const auto source = owner(t.event_key);
            if (source == sources.end() && !t.event_key.empty()) continue;
            if (source != sources.end() && source->role == 3 &&
                (t.calendar == CalendarLink::Remove || t.calendar == CalendarLink::Edit))
                continue;
            if (!skipped && t.calendar == CalendarLink::Linked &&
                (t.cloud_id || planner::Overdue(t, today, minute)) && source != sources.end() &&
                std::none_of(projected.begin(), projected.end(),
                             [&](const Task& e) { return e.event_key == t.event_key; })) {
                // A time-range REPORT also omits moved events. Only a resource read can confirm deletion.
                const auto fragment = t.event_key.find('#');
                const bool late = planner::Overdue(t, today, minute);
                auto keep = [&] {
                    Task e{0, t.date, t.minutes, t.title, false, 0, t.end_date, t.end_minutes};
                    e.kind = source->role == 3 ? planner::ItemKind::Holiday : planner::ItemKind::Calendar;
                    e.event_key = t.event_key;
                    e.event_version = t.event_version;
                    if (source->role == 4) e.delivery = Delivery::Create;
                    projected.push_back(std::move(e));
                };
                if (late && (i + local.size() - first) % local.size() >= 3) {
                    keep();
                    continue;
                }
                const auto r = http("GET", t.event_key.substr(0, fragment), "", "", "");
                if (r.status == 404 || r.status == 410) {
                    if (!planner::CalendarDeleted(t.event_key, scope)) return false;
                } else if (r.status == 200 && late && fragment != std::string::npos) {
                    keep();  // The series still exists. An expanded instance is read-only.
                } else if (r.status == 200 && late) {
                    std::vector<Resource> originals;
                    int ignored = 0;
                    if (!CalendarResource({t.event_key, r.etag, r.body}, true, today, offset, originals, ignored))
                        return false;
                    if (originals.size() == 1 && !ignored) {
                        auto event = std::move(originals.front().task);
                        event.event_key = t.event_key;
                        event.event_version = originals.front().safe_to_edit ? r.etag : "";
                        if (source->role == 3)
                            event.kind = planner::ItemKind::Holiday;
                        else if (source->role == 4)
                            event.delivery = Delivery::Create;
                        projected.push_back(std::move(event));
                    } else if (ignored) {
                        keep();
                    }
                } else if (r.status != 200) {
                    msg = "CalDAV 日程核对失败，保留已有清单";
                    return false;
                }
            }
            if (t.calendar == CalendarLink::Edit || t.calendar == CalendarLink::Remove) {
                if (t.auto_purge && !PurgeAllowed(t, today)) {
                    planner::CancelPurge(t);
                    continue;
                }
                if (t.calendar == CalendarLink::Remove && !planner::CalendarPurgeReady(t)) continue;
                // Expanded calendarView data cannot safely be written back. GET the original object.
                auto current = http("GET", t.event_key, "", "", "");
                if (current.status == 404 || current.status == 410) {
                    if (!planner::CalendarDeleted(t.event_key, scope)) return false;
                    std::erase_if(projected, [&](const Task& p) { return p.event_key == t.event_key; });
                    continue;
                }
                std::vector<Resource> originals;
                int ignored = 0;
                if (current.status != 200 || current.etag.empty() || current.etag != t.event_version ||
                    !CalendarResource({t.event_key, current.etag, current.body}, true, today, offset, originals,
                                      ignored) ||
                    originals.size() != 1 || !originals.front().safe_to_edit) {
                    if (t.auto_purge)
                        planner::CancelPurge(t);
                    else if (t.calendar == CalendarLink::Remove && current.status == 200 &&
                             !planner::UpdateCalendarLink(t, CalendarLink::Linked, t.event_key))
                        return false;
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
            if (t.event_key.empty() && (url.empty() || !destination->can_create)) {
                needs_destination = true;
                msg = "请在网页选择可新建日程的写入日历";
                continue;
            }
            auto id = t.event_key.empty() ? key(t) : t.event_key;
            auto expected_uid = uid(t);
            if (t.calendar == CalendarLink::Sending && t.event_key.empty()) {
                // An interrupted older create used the same filename as the VTODO in a mixed collection.
                const auto legacy_uid = "note4c-" + official::JobId(install, t.id);
                const auto legacy = url + legacy_uid + ".ics";
                auto r = http("GET", legacy, "", "", "");
                if (r.status != 404 && r.status != 410) {
                    std::vector<Resource> prior;
                    int ignored = 0;
                    if (!OK(r) || !CalendarResource({legacy, r.etag, r.body}, true, today, offset, prior, ignored))
                        return false;
                    if (prior.size() == 1 && prior.front().uid == legacy_uid) {
                        id = legacy;
                        expected_uid = legacy_uid;
                    } else if (r.body.find("BEGIN:VTODO") == r.body.npos) {
                        msg = "旧日历创建回执待核对";
                        return false;
                    }
                }
            }
            auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& r) { return r.key == id; });
            if (t.calendar == CalendarLink::Create) {
                if (found != rows.end() || !planner::UpdateCalendarLink(t, CalendarLink::Sending, id))
                    return false;
                t.calendar = CalendarLink::Sending;
                t.event_key = id;
            }
            if (found != rows.end() && found->uid != expected_uid) return false;
            std::string v;
            if (found == rows.end()) {
                auto r = http("GET", id, "", "", "");
                if (r.status != 404 && r.status != 410) {
                    std::vector<Resource> observed;
                    int ignored = 0;
                    if (!OK(r) ||
                        !CalendarResource({id, r.etag, r.body}, true, today, offset, observed, ignored) ||
                        observed.size() != 1 || observed.front().uid != expected_uid) {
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
        if (!planner::ReconcileCalendar(projected, planner::AddDays(today, -8), scope, !skipped,
                                        !calendars.empty(),
                                        [&](const auto& k) { return owner(k) != sources.end(); }))
            return false;
    }
    if (needs_destination) return false;
    if (msg.empty()) msg = skipped ? "CalDAV 已同步，部分日程格式暂不支持" : "CalDAV 已同步";
    return true;
}
} // namespace agenda
