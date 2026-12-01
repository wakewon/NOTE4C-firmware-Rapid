#include "common/official_todos.h"
#include <cassert>
#include <cJSON.h>
#include <memory>
#include <cstdio>
#include <filesystem>
#include <unistd.h>
#include <sys/wait.h>

using namespace planner;
using official::Response;

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--reopen") {
        std::vector<Task> after_boot;
        assert(ReadSyncRows(after_boot) && after_boot.size() == 2);
        assert(after_boot[1].delivery == Delivery::Sending && after_boot[1].undated);
        return 0;
    }
    // Exercise both generations of receipts, plus a normal acknowledged create.
    const bool legacy = argc == 2 && std::string_view(argv[1]) == "--legacy";
    const bool acknowledge = argc == 2 && std::string_view(argv[1]) == "--ack";
    if (argc == 1) {
        for (auto scenario : {"--legacy", "--ack"}) {
            const auto child = fork();
            assert(child >= 0);
            if (!child) { execl(argv[0], argv[0], scenario, nullptr); _exit(1); }
            int status;
            assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
        }
    }
    const auto binary = std::filesystem::absolute(argv[0]);
    char temp[] = "/tmp/note4c-official-XXXXXX";
    assert(mkdtemp(temp) && chdir(temp) == 0);
    const std::string installation = "12345678-1234-1234-1234-123456789abc";
    const std::string device = "00:00:00:00:00:01";
    std::string remote, message;
    bool owned = true, bad = false, done = false;
    int posts = 0, toggles = 0;
    std::string dateFields, description, receipt;
    using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
    auto quoted = [](const std::string& value) {
        Json str(cJSON_CreateString(value.c_str()), cJSON_Delete);
        std::unique_ptr<char, decltype(&cJSON_free)> raw(cJSON_PrintUnformatted(str.get()), cJSON_free);
        return std::string(raw.get());
    };
    auto row = [&] {
        return "{\"id\":51,\"title\":" + quoted(remote) + ",\"deviceId\":\"" + device +
               "\",\"description\":" + quoted(description) + ",\"completed\":" +
               (done ? "true" : "false") + dateFields + "}";
    };
    auto ok = [](const std::string &data) { return Response{200, R"({"code":0,"data":)" + data + "}"}; };
    auto request = [&](std::string method, std::string path, std::string body) -> Response {
        if (path == "/devices")
            return ok(owned ? "[{\"deviceId\":\"" + device + "\"}]" : "[]");
        if (method == "GET") {
            assert(path == "/todos?deviceId=00%3A00%3A00%3A00%3A00%3A01");
            if (bad)
                return ok("[{}]");
            return ok(remote.empty() ? "[]" : "[" + row() + "]");
        }
        Json payload(cJSON_Parse(body.c_str()), cJSON_Delete);
        if (method == "POST") {
            ++posts;
            remote = cJSON_GetStringValue(cJSON_GetObjectItem(payload.get(), "title"));
            receipt = cJSON_GetStringValue(cJSON_GetObjectItem(payload.get(), "description"));
            assert(remote == "test fixture" && receipt.starts_with("[NOTE4C-"));
            description = receipt;
            if (legacy) { remote = receipt; description.clear(); }
            auto reply = ok(row());
            if (!description.empty()) description += '\n';
            description += "用户备注";
            return acknowledge ? reply : Response{};
        }
        if (method == "PUT" && path == "/todos/51/complete") {
            ++toggles;
            done = !done;
            return {}; // Toggle must also survive losing its response.
        }
        assert(path == "/todos/51");
        if (method == "PUT") {
            if (auto* note = cJSON_GetStringValue(cJSON_GetObjectItem(payload.get(), "description"))) {
                description = note;
            }
            if (auto* title = cJSON_GetStringValue(cJSON_GetObjectItem(payload.get(), "title"))) {
                assert(legacy && std::string(title) == "test fixture");
                remote = title;
            }
            if (body.find("2026-12-04") != std::string::npos)
                dateFields = R"(,"dueDate":"2026-12-04")";
            if (auto* time = cJSON_GetStringValue(cJSON_GetObjectItem(payload.get(), "dueTime")))
                dateFields += ",\"dueTime\":" + quoted(time);
        } else {
            assert(method == "DELETE");
            remote.clear();
        }
        return ok("null");
    };
    auto sync = [&] { return official::Synchronize(device, installation, 20261201, request, message); };
    auto rows = [] {
        std::vector<Task> tasks;
        assert(ReadSyncRows(tasks));
        return tasks;
    };
    auto add = [](Task t) { assert(ChangeTask(Operation::Add, t, Revision()) == Result::Saved); };
    Task local{0, 20261201, -1, "old local task"};
    add(local);
    Task task{0, 20261201, -1, "test fixture"};
    task.undated = true;
    assert(RouteNew(task, "auto"));
    add(task);
    owned = false;
    assert(!sync() && posts == 0 && rows().size() == 2);
    owned = true;
    assert(sync() == acknowledge && posts == 1);
    if (!acknowledge) {
        assert(rows()[1].delivery == Delivery::Sending);
        const auto child = fork();
        assert(child >= 0);
        if (!child) {
            execl(binary.c_str(), binary.c_str(), "--reopen", nullptr);
            _exit(1);
        }
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    } else {
        assert(rows()[1].delivery == Delivery::Edit && rows()[1].cloud_id == 51);
    }
    assert(sync() && rows().size() == 2 && posts == 1 && remote == "test fixture");
    assert(description == "用户备注");
    task = rows()[1];
    assert(task.cloud_id == 51 && task.delivery == Delivery::Clean);
    assert(SetDone(task.id, true));
    assert(!sync() && done && toggles == 1);
    assert(sync() && done && toggles == 1 && rows()[1].delivery == Delivery::Clean);
    const auto revision = Revision();
    bad = true;
    assert(!sync() && Revision() == revision);
    bad = false;
    done = false;
    remote = "cloud edit";
    assert(sync());
    assert(rows()[1].id == task.id && !rows()[1].done && rows()[1].title == remote);
    // Offline rescheduling must preserve an independent cloud rename and its full-length original title.
    auto rescheduled = rows()[1];
    rescheduled.undated = false;
    rescheduled.date = 20261204;
    assert(ChangeTask(Operation::Edit, rescheduled, Revision()) == Result::Saved);
    remote = std::string(150, 'x');
    assert(sync() && rows()[1].date == 20261204 && rows()[1].title == DisplayTitle(remote));
    assert(remote.size() == 150 && sync() && !rows()[1].undated);
    auto span = rows()[1];
    span.minutes = 600;
    span.end_date = span.date;
    span.end_minutes = 720;
    assert(ChangeTask(Operation::Edit, span, Revision()) == Result::Saved && sync());
    assert(description == "用户备注\n2026-12-04 10:00 – 2026-12-04 12:00");
    description = "用户备注\n[NOTE4C] 2026-12-04 10:00 – 2026-12-04 12:00";
    assert(sync() && rows()[1].end_minutes == 720);
    span = rows()[1];
    span.end_minutes = 780;
    assert(ChangeTask(Operation::Edit, span, Revision()) == Result::Saved && sync());
    assert(description == "用户备注\n2026-12-04 10:00 – 2026-12-04 13:00");
    // A queued deletion must not discard an edit made on the phone after the last sync.
    assert(ChangeTask(Operation::Remove, task, Revision()) == Result::Saved);
    remote = "phone edit during delete";
    assert(!sync() && !remote.empty());
    assert(sync() && rows()[1].title == remote);
    auto offline = rows()[1];
    offline.title = "offline rename";
    assert(ChangeTask(Operation::Edit, offline, Revision()) == Result::Saved);
    remote = "second phone rename";
    assert(!sync() && remote == "second phone rename" && rows()[1].title == "offline rename");
    offline.title = remote; // Accept the remote title and reconcile the pending edit.
    assert(ChangeTask(Operation::Edit, offline, Revision()) == Result::Saved && sync());
    assert(ChangeTask(Operation::Remove, task, Revision()) == Result::Saved);
    assert(sync() && remote.empty() && rows().size() == 1 && rows()[0].delivery == Delivery::Local);
    Task calendar{0, 20261202, 600, "meeting", false, 0, 20261202, 630};
    assert(RouteNew(calendar, "auto") && calendar.kind == ItemKind::Calendar);
    Task second{0, 20261202, 690, "call"};
    assert(RouteNew(second, "todo"));
    assert(AddMemoTasks(83, {calendar, second}) == Result::Saved);
    for (auto t : rows())
        if (t.kind == ItemKind::Calendar) {
            assert(UpdateCalendarLink(t, CalendarLink::Sending));
            t.calendar = CalendarLink::Sending;
            assert(UpdateCalendarLink(t, CalendarLink::Linked, "fixture-occurrence"));
            t.event_key = "fixture-occurrence";
            t.calendar = CalendarLink::Linked;
            t.title = "changed meeting";
            t.minutes = 610;
            assert(ReconcileCalendar({t}));
            std::vector<Task> reminders;
            assert(ReadReminderTasks(reminders));
            assert(std::any_of(reminders.begin(), reminders.end(),
                               [&](const Task &r) { return r.id == t.id && r.minutes == 610; }));
            assert(ReconcileCalendar({}) && ReadReminderTasks(reminders));
            assert(
                std::none_of(reminders.begin(), reminders.end(), [&](const Task &r) { return r.id == t.id; }));
            assert(MemoRecorded(83));
        }
    Task due{0,20261105,-1,"overdue fused fixture"};
    assert(RouteNew(due,"todo"));
    add(due);
    auto records = rows();
    due = *std::find_if(records.begin(),records.end(),[&](const auto& t){return t.title == due.title;});
    assert(UpdateCalendarLink(due,CalendarLink::Linked,"stable-all-day"));
    Task occurrence = due;
    occurrence.event_key = "stable-all-day";
    occurrence.kind = ItemKind::Calendar;
    occurrence.end_date = 20261106;
    occurrence.end_minutes = 0;
    assert(ReconcileCalendar({occurrence}));
    const auto unchanged = Revision();
    assert(ReconcileCalendar({occurrence}) && Revision() == unchanged);
    assert(ReconcileCalendar({},20261120));
    std::vector<Task> visible;
    assert(ReadTasks(visible));
    auto match = [&](const Task& t){return t.id == due.id;};
    auto saved = std::find_if(visible.begin(),visible.end(),match);
    assert(saved != visible.end() && saved->kind == ItemKind::Todo && !saved->end_date);
    assert(!CheckCalendarEvent(occurrence,true,Revision()-1));
    assert(CheckCalendarEvent(occurrence,true,Revision()));
    assert(ReadTasks(visible));
    assert(std::find_if(visible.begin(),visible.end(),match)->done);
    occurrence.kind = ItemKind::Holiday;
    assert(ReconcileCalendar({occurrence}) && ReadTasks(visible));
    assert(std::none_of(visible.begin(),visible.end(),match));
    assert(CalendarDeleted(occurrence.event_key));
    records = rows();
    // The user removed the calendar copy while its reminder was still queued for upload.
    const auto retained = std::find_if(records.begin(), records.end(), match);
    assert(retained != records.end() && retained->done && retained->calendar == CalendarLink::None &&
           retained->delivery == Delivery::Create && !retained->outside_calendar);

    Task imported{0, 20261212, 600, "subscription policy", false, 0, 20261212, 645};
    imported.kind = ItemKind::Calendar;
    imported.event_key = "subscription-policy-event";
    auto project = [&] { assert(ReconcileCalendar({imported}, 0, 0, true, true)); };
    auto eventRow = [&] {
        const auto all = rows();
        auto it = std::find_if(all.begin(), all.end(), [&](const Task& t) { return t.event_key == imported.event_key; });
        assert(it != all.end());
        return *it;
    };
    project();
    assert(CheckCalendarEvent(imported, true, Revision()));
    project();
    assert(eventRow().done && eventRow().delivery == Delivery::Local);
    assert(SetDone(eventRow().id, false) && eventRow().delivery == Delivery::Local);
    imported.delivery = Delivery::Create;
    project();
    assert(eventRow().delivery == Delivery::Create);
    assert(StoreSyncResult(eventRow(), Delivery::Clean, 933, "standalone", "v1"));
    imported.delivery = Delivery::Local;
    project();
    assert(!eventRow().cloud_id && eventRow().delivery == Delivery::Local);
    assert(SetDone(eventRow().id, true));
    auto after = rows();
    assert(std::any_of(after.begin(), after.end(), [](const Task& t) {
        return t.cloud_id == 933 && !t.done && t.calendar == CalendarLink::None && t.delivery == Delivery::Clean;
    }));
    imported.kind = ItemKind::Holiday; project();
    assert(eventRow().outside_calendar);
    imported.kind = ItemKind::Calendar; imported.delivery = Delivery::Create; project();
    assert(eventRow().cloud_id == 933 && eventRow().delivery == Delivery::Clean && !eventRow().done);
    assert(chdir("/") == 0);
    std::filesystem::remove_all(temp);
    puts("Official sync, recovery and calendar reminder checks passed.");
}
