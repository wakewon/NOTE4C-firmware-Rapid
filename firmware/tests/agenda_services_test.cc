#include "common/agenda_protocol.h"
#include "common/sync_policy.h"
#include "common/official_todos.h"
#include <cJSON.h>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <unistd.h>

using namespace planner;
using namespace agenda;
namespace {
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
const char* field(const cJSON* j, const char* key) {
    auto v = cJSON_GetObjectItemCaseSensitive(j, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}
void DavSubscriptions() {
    const std::string root = "https://dav.example.org/";
    std::vector<DavCalendar> sources{{root + "work/", "Work", 4, true},
                                     {root + "club/", "Club", 1, false},
                                     {root + "dates/", "Dates", 3, false},
                                     {root + "skip/", "Skip", 0, false}};
    const uint32_t scope = 0x40000901;
    agenda::calendar_scope = scope;
    agenda::reminder_scope = 91;
    const int today = planner::Today();
    const auto day = std::to_string(planner::AddDays(today, 2)), end = std::to_string(planner::AddDays(today, 3));
    bool fail = false;
    std::string created_url;
    bool allow_write = true;
    auto http = [&](const std::string& method, const std::string& url, const std::string&, const std::string&,
                    const std::string&) -> Reply {
        const auto name = url.substr(root.size(), url.find('/', root.size()) - root.size());
        if (method == "GET" && url.find("/note4c-event-") != url.npos) return {404, {}, {}};
        if (method == "PUT") {
            assert(name == "work" && allow_write);
            created_url = url;
            return {201, {}, "v2"};
        }
        assert(name == "work" || name == "club" || name == "dates");
        const std::string
            begin = R"(<d:multistatus xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav"><d:response>)",
            finish = "<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response></d:multistatus>";
        if (method == "PROPFIND")
            return {
                207,
                begin + "<d:href>/" + name +
                    "/</d:href><d:propstat><d:prop><d:resourcetype><c:calendar/></d:resourcetype>" +
                    (allow_write
                         ? ""
                         : "<d:current-user-privilege-set><d:privilege><d:read/></d:privilege></d:current-user-privilege-set>") +
                    "</d:prop>" + finish,
                {}};
        assert(method == "REPORT");
        if (name == "dates" && fail) return {503, {}, {}};
        const auto data = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:same\r\nSUMMARY:" + name +
                          "\r\nDTSTART;VALUE=DATE:" + day + "\r\nDTEND;VALUE=DATE:" + end +
                          "\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
        return {207,
                begin + "<d:href>/" + name +
                    "/same.ics</d:href><d:propstat><d:prop><d:getetag>v1</d:getetag><c:calendar-data>" + data +
                    "</c:calendar-data></d:prop>" + finish,
                {}};
    };
    std::string msg;
    Credentials cfg{root, "example", "example"};
    for (bool event : {false, true}) {
        assert(!SyncDav(cfg, event, scope, "", today, 0, {}, msg, true, sources));
        assert(msg == "设备标识暂不可用");
    }
    msg.clear();
    assert(SyncDav(cfg, true, scope, "0123456789abcdef0123456789abcdef", today, 0, http, msg, true, sources));
    std::vector<Task> rows;
    assert(ReadSyncRows(rows));
    auto item = [&](const char* title) -> Task {
        auto it = std::find_if(rows.begin(), rows.end(),
                               [&](const auto& t) { return t.cal_scope == scope && t.title == title; });
        assert(it != rows.end());
        return *it;
    };
    assert(item("work").delivery == Delivery::Create && item("club").delivery == Delivery::Local);
    assert(item("dates").kind == ItemKind::Holiday && item("work").event_key != item("club").event_key);
    assert(StoreSyncResult(item("work"), Delivery::Clean, 73, "linked-task", "v1"));
    const auto revision = Revision();
    fail = true;
    assert(!SyncDav(cfg, true, scope, "0123456789abcdef0123456789abcdef", today, 0, http, msg, true, sources));
    assert(Revision() == revision);
    fail = false;
    sources[0].role = 1;
    sources[1].role = 3;
    sources[2].role = 0;
    assert(SyncDav(cfg, true, scope, "0123456789abcdef0123456789abcdef", today, 0, http, msg, true, sources));
    assert(ReadSyncRows(rows) && item("club").kind == ItemKind::Holiday);
    assert(item("work").cal_scope == scope && item("work").delivery == Delivery::Local);
    assert(std::any_of(rows.begin(), rows.end(), [](const auto& t) {
        return t.cloud_id == 73 && t.kind == ItemKind::Todo && t.calendar == CalendarLink::None;
    }));
    // A pending draft still gets sent after its scheduled interval has ended.
    const int yesterday = AddDays(today, -1);
    Task draft{0, yesterday, 1200, "late draft", false, 0, yesterday, 1380};
    agenda::push_ended = false;
    assert(RouteNew(draft, "calendar") && draft.calendar == CalendarLink::Create);
    assert(ChangeTask(Operation::Add, draft, Revision()) == Result::Saved);
    allow_write = false;
    msg.clear();
    assert(!SyncDav(cfg, true, scope, "0123456789abcdef0123456789abcdef", today, 0, http, msg, true, sources));
    assert(created_url.empty() && msg.find("可新建") != msg.npos);
    allow_write = true;
    msg.clear();
    assert(SyncDav(cfg, true, scope, "0123456789abcdef0123456789abcdef", today, 0, http, msg, true, sources));
    assert(created_url.starts_with(root + "work/note4c-event-") && ReadSyncRows(rows) &&
           item("late draft").event_key == created_url);
    assert(item("late draft").calendar == CalendarLink::Linked && Overdue(item("late draft"), today, 0));
}
void Codec() {
    int d, m;
    assert(Stamp("2026-12-01T22:15:00.000-0500", false, 480, d, m) && d == 20261202 && m == 675);
    assert(!Stamp("20261201T241000Z", false, 480, d, m));
    assert(!Stamp("20261201T101500junk", false, 480, d, m));
    assert(ChildUrl("https://host/a/", "/a/ok.ics") == "https://host/a/ok.ics");
    assert(ChildUrl("https://host/a/", "https://elsewhere/a/ok.ics").empty());
    assert(ChildUrl("https://host/a/", "/a/%2e%2e").empty());
    std::vector<DavEntry> entries;
    const auto capability =
        R"(<D:multistatus xmlns:D="DAV:" xmlns:C="urn:ietf:params:xml:ns:caldav"><D:response><D:href>/c/</D:href><D:propstat><D:prop><D:resourcetype><C:calendar/></D:resourcetype><C:supported-calendar-component-set><C:comp name="VEVENT"/></C:supported-calendar-component-set></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>)";
    assert(DavResponse(capability, entries) && entries.size() == 1 && entries[0].calendar &&
           entries[0].event && !entries[0].todo);
    const std::string discovery = R"(<d:multistatus xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav"><d:response><d:href>/</d:href><d:propstat><d:prop><c:calendar-home-set><d:href>/one/</d:href><d:href>/two/</d:href></c:calendar-home-set><d:current-user-privilege-set><d:privilege><d:read/></d:privilege></d:current-user-privilege-set></d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response></d:multistatus>)";
    assert(DavResponse(discovery,entries) && entries[0].homes.size()==2 && entries[0].privileges && !entries[0].bind);
    auto writable=discovery;
    writable.replace(writable.find("<d:read/>"),9,"<d:bind/>");
    assert(DavResponse(writable,entries) && entries[0].bind);
    std::string doc =
        "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VTODO\r\nUID:fixture\r\nSUMMARY:买牛\\,奶\r\nDUE;VALUE=DATE:"
        "20261201\r\nCATEGORIES:work\r\nX-KEEP:private extension\r\nEND:VTODO\r\nEND:VCALENDAR\r\n";
    std::vector<Resource> rows;
    int skipped = 0;
    assert(CalendarResource({"/fixture", "etag", doc}, false, 20261201, 480, rows, skipped) &&
           rows.size() == 1);
    assert(rows.front().task.title == "买牛,奶" && rows.front().task.minutes == -1 &&
           !rows.front().task.undated);
    auto changed = CalendarCompletion(doc, true, 20261201, 480);
    assert(changed.find("STATUS:COMPLETED") != changed.npos &&
           changed.find("X-KEEP:private extension") != changed.npos);
    assert(changed.find("DUE;VALUE=DATE:20261201") != changed.npos);
    assert(changed.find("CATEGORIES:work\r\n") != changed.npos);
    for (bool event : {false, true}) {
        Task timed{1, 20261201, 600, "Calendar title", false, 0, 20261201, 630};
        auto body = CalendarDocument(timed, event, "fixture-uid", 480);
        assert(body.find("UID:fixture-uid\r\n") != body.npos && body.find("CATEGORIES:") == body.npos);
    }
}
void Dida() {
    std::string project = "synthetic";
    const std::string install = "0123456789abcdef0123456789abcdef";
    std::string record, id, etag, msg;
    int writes = 0, version = 0;
    bool drop_before_create = true, lookup_unavailable = false;
    std::string first_attempt, last_proposal;
    bool lose_receipt = true, fail_detail_after_ack = false;
    auto open = [&] { return !record.empty() && record.find("\"status\":0") != record.npos; };
    Transport api = [&](auto& method, auto& url, auto& body, auto&, auto&) -> Reply {
        const std::string base = "https://api.dida365.com/open/v1";
        assert(url.starts_with(base));
        auto path = url.substr(base.size());
        if (path == "/project/" + project + "/data")
            return {
                200, "{\"project\":{\"id\":\"" + project + "\"},\"tasks\":[" + (open() ? record : "") + "]}", {}};
        assert(path != "/task/completed"); // No bulk scan of the account's completed history.
        if (path == "/task/batch") {
            Json j(cJSON_Parse(body.c_str()), cJSON_Delete);
            bool create = cJSON_HasObjectItem(j.get(), "add");
            auto row = cJSON_GetArrayItem(cJSON_GetObjectItem(j.get(), create ? "add" : "update"), 0);
            assert(row);
            assert(field(row, "projectId") == project);
            std::string requested = field(row, "id");
            assert(requested.size() == 24);
            if (create && drop_before_create) {
                drop_before_create = false;
                first_attempt = requested;
                return {}; // Request never arrived.
            }
            if (create && !first_attempt.empty()) { assert(requested == first_attempt); first_attempt.clear(); }
            if (create) {
                assert(record.empty() && !cJSON_HasObjectItem(row, "tags"));
                last_proposal = requested;
                id = project == "synthetic" ? "1234567890abcdef00000001" : "1234567890abcdef00000002";
                assert(id != requested);
                cJSON_ReplaceItemInObject(row, "id", cJSON_CreateString(id.c_str()));
            }
            else {
                assert(requested == id);
                auto tags = cJSON_GetObjectItem(row, "tags");
                assert(cJSON_GetArraySize(tags) == 2);
                assert(std::string(cJSON_GetArrayItem(tags, 0)->valuestring) == "工作");
                assert(std::string(cJSON_GetArrayItem(tags, 1)->valuestring) == "note4c-personal");
            }
            etag = "v" + std::to_string(++version);
            cJSON_DeleteItemFromObject(row, "etag");
            cJSON_AddStringToObject(row, "etag", etag.c_str());
            std::unique_ptr<char, decltype(&cJSON_free)> raw(cJSON_PrintUnformatted(row), cJSON_free);
            record = raw.get();
            ++writes;
            if (create && lose_receipt) return {}; // The task exists under a server-assigned ID.
            if (create && fail_detail_after_ack) lookup_unavailable = true;
            return {200, "{\"id2etag\":{\"" + id + "\":\"" + etag + "\"},\"id2error\":{}}", {}};
        }
        assert(path.starts_with("/project/" + project + "/task/"));
        if (lookup_unavailable) return {503, {}, {}};
        if (id.empty() || path != "/project/" + project + "/task/" + id) return {404, {}, {}};
        if (method == "DELETE") {
            assert(!record.empty());
            record.clear();
            return {200, "", {}};
        }
        return record.empty() ? Reply{404, {}, {}} : Reply{200, record, {}};
    };
    reminder_scope = 0x80000001;
    calendar_scope = 0;
    mirror_intervals = false;
    Task task{0, 20261201, 600, "协议验证", false, 0, 20261201, 660};
    assert(RouteNew(task, "todo") && task.calendar == CalendarLink::None);
    task.migration_sides = CopyReminders;
    assert(ChangeTask(Operation::Add, task, Revision()) == Result::Saved);
    auto sync = [&] {
        msg.clear();
        assert(SyncDida(project, reminder_scope, install, 20261201, 480, api, msg, true));
    };
    auto read = [&] {
        std::vector<Task> r;
        assert(ReadTasks(r));
        return r;
    };
    assert(SetDone(read().front().id, true));
    sync();
    assert(writes == 0 && record.empty());
    assert(SetDone(read().front().id, false)); // An unsent migration becomes eligible on reopen.
    assert(!SyncDida(project, reminder_scope, install, 20261201, 480, api, msg, true));
    assert(writes == 0 && record.empty() && read().front().delivery == Delivery::Sending);
    lookup_unavailable = true;
    assert(!SyncDida(project, reminder_scope, install, 20261201, 480, api, msg, true));
    assert(writes == 0 && record.empty()); // A failed GET is never permission to resend.
    lookup_unavailable = false;
    sync();
    assert(msg.find("核对") != msg.npos);
    assert(writes == 0 && record.empty()); // A 404 under the client ID is not proof that a POST failed.
    assert(ChangeTask(Operation::Retry, read().front(), Revision()) == Result::Saved);
    assert(!SyncDida(project, reminder_scope, install, 20261201, 480, api, msg, true));
    assert(writes == 1 && !record.empty());
    sync(); // Recover the lost receipt with the single exact match in the complete project.
    sync();
    assert(writes == 1 && read().size() == 1);
    auto original = read().front();
    assert(original.end_minutes == 660 && original.remote_key == id);
    record.insert(1, "\"tags\":[\"工作\",\"note4c-" + last_proposal + "\",\"note4c-personal\"],");
    sync();
    assert(writes == 1); // A read alone never edits the user's old tasks.
    assert(SetDone(original.id, true));
    sync();
    assert(!open());
    assert(SetDone(original.id, false));
    sync();
    assert(open());
    // A copied Dida task must get a separate ID in a different project, even if
    // both projects belong to the same account. Recover the lost create acknowledgement.
    const auto first_id = id, first_record = record;
    project = "second";
    record.clear();
    assert(ResetProviderBindings(CopyReminders));
    reminder_scope = 0x80000002;
    MigrationCounts migration;
    assert(CopyExisting(true, false, migration) == Result::Saved && migration.reminders == 1);
    lose_receipt = false;
    fail_detail_after_ack = true;
    assert(!SyncDida(project, reminder_scope, install, 20261201, 480, api, msg, true));
    assert(id != first_id && read().front().remote_key == id && read().front().cloud_id != 0);
    lookup_unavailable = false;
    sync();
    sync();
    assert(read().size() == 1 && read().front().remote_key == id);
    const int before_return = writes;
    assert(ResetProviderBindings(CopyReminders));
    reminder_scope = 0x80000001;
    project = "synthetic";
    record = first_record;
    id = first_id;
    sync();
    assert(writes == before_return && read().size() == 1 && read().front().remote_key == first_id);
    // Switch accounts, explicitly copy once, and switch back without a second write to Dida.
    reminder_scope = 7;
    assert(read().empty());
    MigrationCounts copied;
    assert(CopyExisting(true, false, copied) == Result::Saved && copied.reminders == 1 && !copied.events);
    auto copy = read();
    assert(copy.size() == 1 && copy[0].task_scope == 7 && copy[0].cloud_id == 0);
    auto after = Revision();
    assert(CopyExisting(true, false, copied) == Result::Saved && !copied.reminders && after == Revision());
    reminder_scope = 0x80000001;
    sync();
    assert(read().size() == 1 && read()[0].id == original.id);
    // Local-only retention never sends DELETE. The next full download must not resurrect the record.
    assert(SetDone(original.id, true));
    sync();
    std::vector<Task> rows;
    assert(ReadSyncRows(rows));
    auto r = std::find_if(rows.begin(), rows.end(), [&](auto& t) { return t.id == original.id; });
    assert(r != rows.end());
    const int future = AddDays(r->completed_date, 45);
    reminder_days = 7;
    delete_reminders = false;
    assert(MaintainCompleted(future) == Result::Saved && !record.empty());
    assert(SyncDida(project, reminder_scope, install, future, 480, api, msg, true));
    assert(!record.empty());
    assert(ReadSyncRows(rows) && std::none_of(rows.begin(), rows.end(),
                                              [&](const Task& t) { return t.task_scope == reminder_scope; }));
    // The remote user reopens the archived item. The same ID becomes visible again.
    auto pos = record.find("\"status\":2");
    assert(pos != record.npos);
    record.replace(pos, 10, "\"status\":0");
    assert(SyncDida(project, reminder_scope, install, future, 480, api, msg, true));
    assert(read().size() == 1 && !read()[0].done);
    assert(SetDone(read()[0].id, true));
    sync();
    delete_reminders = true;
    assert(MaintainCompleted(future) == Result::Saved);
    assert(SyncDida(project, reminder_scope, install, future, 480, api, msg, true));
    assert(record.empty());
}
void DidaMissingReceiptDoesNotBlock() {
    const auto scope = 0x80006102u;
    reminder_scope = scope;
    const std::string project = "receipt-test-project";
    Task missing{0, 20261201, 600, "缺回执的测试事项", true, 0, 20261201, 660};
    missing.task_scope = scope;
    missing.delivery = Delivery::Sending;
    missing.remote_key = "client-unknown";
    assert(ChangeTask(Operation::Add, missing, Revision()) == Result::Saved);
    Task fresh{0, 20261201, -1, "后续测试事项", false};
    fresh.undated = true;
    fresh.task_scope = scope;
    fresh.delivery = Delivery::Create;
    assert(ChangeTask(Operation::Add, fresh, Revision()) == Result::Saved);
    const std::string base = "https://api.dida365.com/open/v1", created_id = "assigned-id";
    auto candidate = [&](std::string id) {
        return "{\"id\":\"" + id + "\",\"projectId\":\"" + project +
               "\",\"title\":\"缺回执的测试事项\",\"status\":0,\"etag\":\"v1\",\"dueDate\":\"2026-12-01T03:00:00+0000\"}";
    };
    const auto created = "{\"id\":\"" + created_id + "\",\"projectId\":\"" + project +
                         "\",\"title\":\"后续测试事项\",\"status\":0,\"etag\":\"v1\"}";
    int posts = 0;
    Transport api = [&](auto& method, auto& url, auto& body, auto&, auto&) -> Reply {
        if (url == base + "/project/" + project + "/data")
            return {200, "{\"project\":{\"id\":\"" + project + "\"},\"tasks\":[" +
                candidate("copy-a") + "," + candidate("copy-b") + (posts ? "," + created : "") + "]}", {}};
        if (method == "POST") {
            assert(url == base + "/task/batch" && body.find("后续测试事项") != body.npos && ++posts == 1);
            return {200, "{\"id2etag\":{\"assigned-id\":\"v1\"},\"id2error\":{}}", {}};
        }
        if (url.ends_with("/assigned-id")) return {200, created, {}};
        assert(url.ends_with("/client-unknown"));
        return {404, {}, {}};
    };
    std::string msg;
    for (int i = 0; i < 2; ++i) {
        msg.clear();
        assert(SyncDida(project, scope, "00112233445566778899aabbccddeeff", 20261201, 480, api, msg, false));
        assert(posts == 1 && msg.find("核对") != msg.npos);
    }
    std::vector<Task> rows;
    assert(ReadTasks(rows));
    auto find = [&](auto f) {
        auto it = std::find_if(rows.begin(), rows.end(), f);
        assert(it != rows.end());
        return *it;
    };
    const auto pending = find([](const Task& t) { return t.remote_key == "client-unknown"; });
    const auto copy = find([](const Task& t) { return t.remote_key == "copy-a"; });
    const auto other = find([](const Task& t) { return t.remote_key == "assigned-id"; });
    assert(!CanAttachDidaReceipt(pending, other) && CanAttachDidaReceipt(pending, copy));
    uint32_t conflict = 0;
    auto seen = Revision();
    // An unrelated change while the user chooses a copy is harmless.
    Task unrelated{0, 20261201, -1, "其他事项", false};
    assert(ChangeTask(Operation::Add, unrelated, seen) == Result::Saved);
    assert(AttachReminderReceipt(pending.id, other.id, seen) == Result::Conflict);
    assert(ApplyTaskBatch({{Operation::Retry, pending.id}}, seen, conflict) == Result::Conflict);
    // A conflict on the second selection must roll back the first.
    assert(ApplyTaskBatch({{Operation::Check, other.id, 0, true},
                           {Operation::Retry, pending.id, other.id}}, seen, conflict) == Result::Conflict);
    assert(ReadTasks(rows));
    assert(!find([&](const Task& t) { return t.id == other.id; }).done);
    assert(ApplyTaskBatch({{Operation::Check, other.id, 0, true},
                           {Operation::Retry, pending.id, copy.id}}, seen, conflict) == Result::Saved);
    assert(ApplyTaskBatch({{Operation::Remove, other.id}}, seen, conflict) == Result::Conflict && conflict == other.id);
    assert(ReadTasks(rows));
    auto linked = find([&](const Task& t) { return t.id == pending.id; });
    assert(linked.remote_key == "copy-a" && linked.done && linked.end_minutes == 660 &&
           linked.delivery == Delivery::Edit && linked.changes == (kScheduleChanged | kDoneChanged));
    assert(find([](const Task& t) { return t.remote_key == "copy-b"; }).delivery == Delivery::Clean);
    assert(posts == 1);
}
void DidaRangeAsStartPoint() {
    reminder_scope = 0x80006a03u;
    const std::string project = "duration";
    const auto project_url = "https://api.dida365.com/open/v1/project/" + project;
    const auto task_url = project_url + "/task/real-id";
    Task t{0, 20261203, 540, "区间回读测试", true, 0, 20261203, 600};
    t.task_scope = reminder_scope;
    t.delivery = Delivery::Create;
    push_completed = true;
    assert(ChangeTask(Operation::Add, t, Revision()) == Result::Saved);
    bool created = false, completed = false, removed = false;
    std::string point, notes, etag = "v1";
    auto record = [&] { return "{\"id\":\"real-id\",\"projectId\":\"duration\",\"title\":\"区间回读测试\","
        "\"etag\":\"" + etag + "\",\"status\":" + std::to_string(completed ? 2 : 0) +
        ",\"startDate\":\"" + point + "\",\"dueDate\":\"" + point + "\",\"content\":\"" + notes + "\"}"; };
    Transport api = [&](auto& method, auto& url, auto& body, auto&, auto&) -> Reply {
        if (url == project_url + "/data") return {200, "{\"project\":{\"id\":\"duration\"},\"tasks\":[" +
            (created && !completed && !removed ? record() : "") + "]}", {}};
        if (url.ends_with("/task/batch")) {
            assert(!created && body.find("\"add\"") != body.npos);
            Json j(cJSON_Parse(body.c_str()), cJSON_Delete);
            auto row = cJSON_GetArrayItem(cJSON_GetObjectItem(j.get(), "add"), 0);
            // 09:00 local: the start, where the reminder belongs, never 10:00.
            assert(std::string(field(row, "startDate")) == "2026-12-03T01:00:00+0000");
            assert(std::string(field(row, "dueDate")) == "2026-12-03T01:00:00+0000");
            auto reminders = cJSON_GetObjectItem(row, "reminders");
            assert(cJSON_GetArraySize(reminders) == 1 &&
                   std::string(cJSON_GetArrayItem(reminders, 0)->valuestring) == "TRIGGER:PT0S");
            // The end goes to the notes, in the official service's syntax.
            assert(std::string(field(row, "content")) == "2026-12-03 09:00 – 2026-12-03 10:00");
            notes = field(row, "content");
            point = field(row, "dueDate"); // Like the real service: one instant, at dueDate.
            created = true;
            return {200, R"({"id2etag":{"real-id":"v1"},"id2error":{}})", {}};
        }
        if (url == task_url + "/complete") {
            assert(method == "POST" && created && !completed);
            completed = true;
            return {200, "", {}};
        }
        assert(method == "GET" && url == task_url && created);
        return {200, record(), {}}; // Dida can still serve a soft-deleted object.
    };
    auto sync = [&] {
        std::string msg;
        assert(SyncDida(project, reminder_scope, "00112233445566778899aabbccddeeff", 20261202, 480, api, msg, false));
        return msg;
    };
    auto bound = [&] {
        std::vector<Task> rows;
        assert(ReadSyncRows(rows));
        for (const auto& row : rows) if (row.task_scope == reminder_scope) return row;
        return Task{};
    };
    assert(sync() == "滴答清单已同步"); // The notes carry the end: the range reads back whole.
    assert(completed && bound().delivery == Delivery::Clean && bound().remote_key == "real-id");
    sync();
    assert(bound().done && bound().minutes == 540 && bound().end_minutes == 600);
    completed = false;
    sync();
    assert(!bound().done && bound().minutes == 540 && bound().end_minutes == 600);
    // The end changed in the notes on a phone, under the user's own text.
    notes = "带上投影仪\\n2026-12-03 09:00 – 2026-12-03 11:30";
    etag = "v2";
    sync();
    assert(bound().minutes == 540 && bound().end_date == 20261203 && bound().end_minutes == 690);
    point = "2026-12-04T03:00:00+0000"; // Moved on the phone: the old line no longer applies.
    sync();
    assert(bound().date == 20261204 && bound().minutes == 660 && !bound().end_date);
    removed = true;
    sync();
    assert(!bound().id);
    push_completed = false;
}
void DidaLegacyEndPointMovesToStart() {
    // Earlier firmware sent the whole range, and Dida kept only its end.
    reminder_scope = 0x80006a04u;
    const std::string project = "legacy";
    const auto project_url = "https://api.dida365.com/open/v1/project/" + project;
    Task t{0, 20261212, 840, "开线上会议", false, 0, 20261212, 1030};
    t.task_scope = reminder_scope;
    t.delivery = Delivery::Create;
    assert(ChangeTask(Operation::Add, t, Revision()) == Result::Saved);
    auto bound = [&] {
        std::vector<Task> rows;
        assert(ReadSyncRows(rows));
        for (const auto& row : rows) if (row.task_scope == reminder_scope) return row;
        return Task{};
    };
    assert(StoreSyncResult(bound(), Delivery::Clean, KeyNumber("legacy-id"), "legacy-id", "v1"));
    // Retitled on the phone since: the move must not undo that.
    std::string title = "改过的标题", start = "2026-12-12T09:10:00.000+0000", etag = "v2", notes = "会议链接见群";
    auto record = [&] { return "{\"id\":\"legacy-id\",\"projectId\":\"legacy\",\"title\":\"" + title +
        "\",\"etag\":\"" + etag + "\",\"status\":0,\"isAllDay\":false,\"timeZone\":\"Asia/Shanghai\","
        "\"startDate\":\"" + start + "\",\"dueDate\":\"" + start + "\",\"content\":\"" + notes + "\"}"; };
    int writes = 0;
    Transport api = [&](auto& method, auto& url, auto& body, auto&, auto&) -> Reply {
        if (url == project_url + "/data")
            return {200, "{\"project\":{\"id\":\"legacy\"},\"tasks\":[" + record() + "]}", {}};
        if (url.ends_with("/task/batch")) {
            Json j(cJSON_Parse(body.c_str()), cJSON_Delete);
            auto row = cJSON_GetArrayItem(cJSON_GetObjectItem(j.get(), "update"), 0);
            assert(row && std::string(field(row, "title")) == title);
            assert(std::string(field(row, "startDate")) == "2026-12-12T06:00:00+0000");
            assert(std::string(field(row, "dueDate")) == "2026-12-12T06:00:00+0000");
            assert(cJSON_GetArraySize(cJSON_GetObjectItem(row, "reminders")) == 1); // As if made by the app.
            assert(std::string(field(row, "content")) == "会议链接见群\n2026-12-12 14:00 – 2026-12-12 17:10");
            notes = "会议链接见群\\n2026-12-12 14:00 – 2026-12-12 17:10";
            start = "2026-12-12T06:00:00.000+0000";
            etag = "v" + std::to_string(3 + writes++);
            return {200, "{\"id2etag\":{\"legacy-id\":\"" + etag + "\"},\"id2error\":{}}", {}};
        }
        assert(method == "GET" && url == project_url + "/task/legacy-id");
        return {200, record(), {}};
    };
    for (int i = 0; i < 2; ++i) {
        std::string msg;
        assert(SyncDida(project, reminder_scope, "00112233445566778899aabbccddeeff", 20261211, 480, api, msg, false));
        assert(writes == 1);
        const auto row = bound();
        assert(row.delivery == Delivery::Clean && row.title == title && row.remote_version == etag);
        assert(row.date == 20261212 && row.minutes == 840 && row.end_date == 20261212 && row.end_minutes == 1030);
    }
}
void DidaMembership(bool member) {
    // With the option on, a member's account keeps the range; a free account
    // keeps only dueDate, and the copy is moved to its start at once.
    reminder_scope = member ? 0x80006a05u : 0x80006a06u;
    const std::string project = member ? "member" : "free";
    const std::string base = "https://api.dida365.com/open/v1", project_url = base + "/project/" + project;
    dida_ranges = true;
    ++settings_revision;
    Task t{0, 20261212, 540, "会员区间", false, 0, 20261212, 720};
    t.task_scope = reminder_scope;
    t.delivery = Delivery::Create;
    assert(ChangeTask(Operation::Add, t, Revision()) == Result::Saved);
    std::string record, start, due;
    int version = 0, writes = 0;
    Transport api = [&](auto& method, auto& url, auto& body, auto&, auto&) -> Reply {
        if (url == project_url + "/data")
            return {200, "{\"project\":{\"id\":\"" + project + "\"},\"tasks\":[" + record + "]}", {}};
        if (url.ends_with("/task/batch")) {
            Json j(cJSON_Parse(body.c_str()), cJSON_Delete);
            auto rows = cJSON_GetObjectItem(j.get(), "add");
            if (!rows) rows = cJSON_GetObjectItem(j.get(), "update");
            Json row(cJSON_Duplicate(cJSON_GetArrayItem(rows, 0), true), cJSON_Delete);
            start = field(row.get(), "startDate");
            due = field(row.get(), "dueDate");
            if (!member) start = due;
            cJSON_ReplaceItemInObject(row.get(), "id", cJSON_CreateString("member-id"));
            cJSON_ReplaceItemInObject(row.get(), "startDate", cJSON_CreateString(start.c_str()));
            const auto etag = "m" + std::to_string(++version);
            cJSON_DeleteItemFromObject(row.get(), "etag");
            cJSON_AddStringToObject(row.get(), "etag", etag.c_str());
            std::unique_ptr<char, decltype(&cJSON_free)> raw(cJSON_PrintUnformatted(row.get()), cJSON_free);
            record = raw.get();
            ++writes;
            return {200, "{\"id2etag\":{\"member-id\":\"" + etag + "\"},\"id2error\":{}}", {}};
        }
        assert(method == "GET" && url == project_url + "/task/member-id" && !record.empty());
        return {200, record, {}};
    };
    auto sync = [&] {
        std::string msg;
        assert(SyncDida(project, reminder_scope, "00112233445566778899aabbccddeeff", 20261211, 480, api, msg, false));
        return msg;
    };
    auto bound = [&] {
        std::vector<Task> rows;
        assert(ReadSyncRows(rows));
        for (const auto& row : rows) if (row.task_scope == reminder_scope) return row;
        return Task{};
    };
    auto msg = sync();
    assert(bound().delivery == Delivery::Clean && bound().minutes == 540 && bound().end_minutes == 720);
    assert(record.find("TRIGGER:PT0S") != record.npos);
    if (member) {
        assert(writes == 1 && start == "2026-12-12T01:00:00+0000" && due == "2026-12-12T04:00:00+0000");
        assert(msg == "滴答清单已同步");
        // A copy kept as its start while the option was off becomes the range.
        start = due = "2026-12-12T01:00:00+0000";
        record = "{\"id\":\"member-id\",\"projectId\":\"member\",\"title\":\"会员区间\",\"etag\":\"old\","
                 "\"status\":0,\"startDate\":\"" + start + "\",\"dueDate\":\"" + due + "\"}";
        sync();
        assert(writes == 2 && due == "2026-12-12T04:00:00+0000" && bound().remote_version == "m2");
    } else {
        // The range came back as 12:00; the copy now sits at 09:00, and later
        // syncs do not try again until the settings are saved.
        assert(writes == 2 && start == "2026-12-12T01:00:00+0000" && due == start);
        assert(msg.find("需会员") != msg.npos);
        sync();
        assert(writes == 2);
    }
    sync();
    assert(writes == (member ? 2 : 2) && bound().end_minutes == 720);
    dida_ranges = false;
    ++settings_revision;
}
void LinkedCleanup() {
    push_ended = true;
    reminder_scope = 117;
    calendar_scope = 239;
    mirror_intervals = true;
    reminder_days = 3;
    event_days = 14;
    delete_reminders = true;
    delete_events = false;
    Task task{0, 20200102, 600, "双端清理测试", false, 0, 20200102, 660};
    assert(RouteNew(task, "todo") && task.calendar == CalendarLink::Create);
    assert(ChangeTask(Operation::Add, task, Revision()) == Result::Saved);
    auto row = [&] {
        std::vector<Task> rows;
        assert(ReadSyncRows(rows));
        auto it = std::find_if(rows.begin(), rows.end(), [&](const Task& t) { return t.task_scope == 117; });
        assert(it != rows.end());
        return *it;
    };
    assert(UpdateCalendarLink(row(), CalendarLink::Linked, "calendar-key"));
    assert(StoreSyncResult(row(), Delivery::Clean, 42, "reminder-key", "version1"));
    assert(SetDone(row().id, true));
    assert(StoreSyncResult(row(), Delivery::Clean, 42, "reminder-key", "version1"));
    Task remote = row();
    int date = remote.completed_date;
    assert(MaintainCompleted(AddDays(date, 15)) == Result::Saved);
    assert(!row().auto_purge && row().calendar == CalendarLink::Linked);
    delete_events = true;
    assert(MaintainCompleted(AddDays(date, 4)) == Result::Saved && !row().auto_purge);
    assert(MaintainCompleted(AddDays(date, 15)) == Result::Saved);
    assert(row().auto_purge && !CalendarPurgeReady(row()));
    assert(ImportOfficial({remote}, date, reminder_scope) && CalendarPurgeReady(row()));
    remote.remote_version = "version2";
    assert(ImportOfficial({remote}, date, reminder_scope));
    assert(row().purge_hold && !row().auto_purge && row().calendar == CalendarLink::Linked);
    assert(MaintainCompleted(AddDays(date, 30)) == Result::Saved && !row().auto_purge);
}
void ReboundOfficialList() {
    const std::string list = "00:00:00:00:00:22", install = "abcdef123456abcdef123456abcdef12";
    constexpr uint32_t first = 220, second = 221;
    calendar_scope = 0;
    mirror_intervals = false;
    delete_reminders = false;
    delete_events = false;
    std::string detail;
    official::Request api = [&](const std::string& method, const std::string& path,
                                const std::string&) -> official::Response {
        assert(method == "GET");
        std::string data;
        if (path == "/devices")
            data = "[{\"deviceId\":\"" + list + "\"}]";
        else {
            assert(path.ends_with("22"));
            const auto title = reminder_scope == first ? "旧账号" : "新账号";
            data = "[{\"id\":22,\"completed\":false,\"title\":\"" + std::string(title) +
                   "\",\"dueDate\":\"2026-12-01\",\"dueTime\":\"12:00\",\"description\":\"原有笔记\\n[NOTE4C]"
                   " 2026-12-01 12:00 – 2026-12-01 13:00\",\"deviceId\":\"" +
                   list + "\"}]";
        }
        return {200, "{\"code\":0,\"data\":" + data + "}"};
    };
    for (auto scope : {first, second}) {
        reminder_scope = scope;
        assert(official::Synchronize(list, install, 20261201, api, detail));
    }
    std::vector<Task> rows;
    assert(ReadSyncRows(rows));
    for (auto scope : {first, second}) {
        auto it = std::find_if(rows.begin(), rows.end(),
                               [&](const auto& t) { return t.task_scope == scope && t.cloud_id == 22; });
        assert(it != rows.end() && it->title == (scope == first ? "旧账号" : "新账号") &&
               it->end_minutes == 780 && it->calendar == CalendarLink::None);
    }
}
} // namespace
int main() {
    SyncBackoff retry;
    constexpr int64_t now = 1700000000;
    int64_t next = now;
    for (int delay : {900, 1800, 3600, 7200, 14400, 21600, 21600}) {
        const int64_t last = next;
        next = retry.Fail(last);
        assert(next == last + delay && !retry.Due(next - 1, next, 5) && retry.Due(next, next, 5));
    }
    assert(retry.Due(now, 0, 30)); // A manual request can shorten the local delay.
    retry = {};
    assert(retry.Due(now, now + 7200, 30)); // A reduced normal interval takes effect.

    char dir[] = "/tmp/note4c-protocol-test-XXXXXX";
    assert(mkdtemp(dir) && !chdir(dir));
    Codec();
    Dida();
    DidaMissingReceiptDoesNotBlock();
    DidaRangeAsStartPoint();
    DidaLegacyEndPointMovesToStart();
    DidaMembership(true);
    DidaMembership(false);
    LinkedCleanup();
    ReboundOfficialList();
    DavSubscriptions();
    assert(!chdir("/"));
    std::filesystem::remove_all(dir);
    puts("CalDAV codecs, versioned Dida writes, account isolation, migration and local retention passed.");
}
