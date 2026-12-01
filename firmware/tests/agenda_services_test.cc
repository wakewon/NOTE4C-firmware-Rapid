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
    const std::string project = "synthetic", install = "0123456789abcdef0123456789abcdef";
    std::string record, id, etag, msg;
    int writes = 0, version = 0;
    auto open = [&] { return !record.empty() && record.find("\"status\":0") != record.npos; };
    Transport api = [&](auto& method, auto& url, auto& body, auto&, auto&) -> Reply {
        const std::string base = "https://api.dida365.com/open/v1";
        assert(url.starts_with(base));
        auto path = url.substr(base.size());
        if (path == "/project/synthetic/data")
            return {
                200, "{\"project\":{\"id\":\"synthetic\"},\"tasks\":[" + (open() ? record : "") + "]}", {}};
        if (path == "/task/completed") return {200, "[" + (!open() ? record : "") + "]", {}};
        if (path == "/task/batch") {
            Json j(cJSON_Parse(body.c_str()), cJSON_Delete);
            bool create = cJSON_HasObjectItem(j.get(), "add");
            auto row = cJSON_GetArrayItem(cJSON_GetObjectItem(j.get(), create ? "add" : "update"), 0);
            assert(row);
            assert(field(row, "projectId") == project);
            id = field(row, "id");
            assert(id.size() == 24);
            if (create) assert(record.empty() && !cJSON_HasObjectItem(row, "tags"));
            else {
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
            if (create) return {}; // The task exists but the response never reached the device.
            return {200, "{\"id2etag\":{\"" + id + "\":\"" + etag + "\"},\"id2error\":{}}", {}};
        }
        assert(path == "/project/synthetic/task/" + id);
        if (method == "DELETE") {
            assert(!record.empty());
            record.clear();
            return {200, "", {}};
        }
        return {200, record, {}};
    };
    reminder_scope = 0x80000001;
    calendar_scope = 0;
    mirror_intervals = false;
    Task task{0, 20261201, 600, "协议验证", false, 0, 20261201, 660};
    assert(RouteNew(task, "todo") && task.calendar == CalendarLink::None);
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
    assert(!SyncDida(project, reminder_scope, install, 20261201, 480, api, msg, true));
    assert(writes == 1 && !record.empty());
    sync(); // Rebind by the submitted task ID without a label.
    sync();
    assert(writes == 1 && read().size() == 1);
    auto original = read().front();
    assert(original.end_minutes == 660 && original.remote_key == id);
    record.insert(1, "\"tags\":[\"工作\",\"note4c-" + id + "\",\"note4c-personal\"],");
    sync();
    assert(writes == 1); // A read alone never edits the user's old tasks.
    assert(SetDone(original.id, true));
    sync();
    assert(!open());
    assert(SetDone(original.id, false));
    sync();
    assert(open());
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
void LinkedCleanup() {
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
    char dir[] = "/tmp/note4c-protocol-test-XXXXXX";
    assert(mkdtemp(dir) && !chdir(dir));
    Codec();
    Dida();
    LinkedCleanup();
    ReboundOfficialList();
    assert(!chdir("/"));
    std::filesystem::remove_all(dir);
    puts("CalDAV codecs, versioned Dida writes, account isolation, migration and local retention passed.");
}
