#include "common/official_todos.h"
#include <cassert>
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
    const auto binary = std::filesystem::absolute(argv[0]);
    char temp[] = "/tmp/note4c-official-XXXXXX";
    assert(mkdtemp(temp) && chdir(temp) == 0);
    const std::string installation = "12345678-1234-1234-1234-123456789abc";
    const std::string device = "00:00:00:00:00:01";
    std::string remote, message;
    bool owned = true, bad = false, done = false;
    int posts = 0, toggles = 0;
    std::string dateFields;
    auto ok = [](const std::string &data) { return Response{200, R"({"code":0,"data":)" + data + "}"}; };
    auto request = [&](std::string method, std::string path, std::string body) -> Response {
        if (path == "/devices")
            return ok(owned ? "[{\"deviceId\":\"" + device + "\"}]" : "[]");
        if (method == "GET") {
            assert(path == "/todos?deviceId=00%3A00%3A00%3A00%3A00%3A01");
            if (bad)
                return ok("[{}]");
            return ok(remote.empty() ? "[]"
                                     : "[{\"id\":51,\"title\":\"" + remote + "\",\"deviceId\":\"" + device +
                                           "\",\"completed\":" + (done ? "true" : "false") + dateFields + "}]");
        }
        if (method == "POST") {
            ++posts;
            const auto first = body.find("[NOTE4C-");
            assert(first != std::string::npos);
            remote = body.substr(first, body.find(']', first) - first + 1);
            return {}; // Server committed the create, client lost the response.
        }
        if (method == "PUT" && path == "/todos/51/complete") {
            ++toggles;
            done = !done;
            return {}; // Toggle must also survive losing its response.
        }
        assert(path == "/todos/51");
        if (method == "PUT") {
            if (body.find("test fixture") != std::string::npos) {
                remote = "test fixture";
            } else {
                assert(body.find("title") == std::string::npos && body.find("2026-12-04") != std::string::npos);
                dateFields = R"(,"dueDate":"2026-12-04")";
            }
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
    assert(!sync() && posts == 1 && rows()[1].delivery == Delivery::Sending);
    const auto child = fork();
    assert(child >= 0);
    if (!child) {
        execl(binary.c_str(), binary.c_str(), "--reopen", nullptr);
        _exit(1);
    }
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(sync() && rows().size() == 2 && posts == 1 && remote == "test fixture");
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
    assert(std::none_of(records.begin(),records.end(),match));
    assert(chdir("/") == 0);
    std::filesystem::remove_all(temp);
    puts("Official sync, recovery and calendar reminder checks passed.");
}
