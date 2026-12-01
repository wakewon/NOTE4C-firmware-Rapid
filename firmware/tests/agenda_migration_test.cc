#include "common/planner.h"
#include "common/sync_policy.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <sys/wait.h>
#include <unistd.h>

using namespace planner;
namespace {
constexpr uint32_t old_tasks = 23, new_tasks = 24;
constexpr uint32_t old_events = 0x40000012, new_events = 0x40000013;
std::vector<Task> Rows() {
    std::vector<Task> rows;
    assert(ReadSyncRows(rows));
    return rows;
}
Task Find(const std::string& title, uint8_t sides) {
    auto rows = Rows();
    auto it = std::find_if(rows.begin(), rows.end(),
                           [&](const Task& t) { return t.title == title && t.migration_sides == sides; });
    assert(it != rows.end());
    return *it;
}
void Add(const Task& t) { assert(ChangeTask(Operation::Add, t, Revision()) == Result::Saved); }

void Seed() {
    agenda::reminder_scope = old_tasks;
    agenda::calendar_scope = old_events;
    Rows();
    Task inbox{0, Today(), -1, "local inbox", true};
    inbox.undated = true;
    Add(inbox);
    Task dual{0, Today(), 600, "linked interval", false, 0, Today(), 660};
    assert(RouteNew(dual, "todo"));
    dual.calendar = CalendarLink::Linked;
    dual.event_key = "old-calendar-key";
    dual.delivery = Delivery::Clean;
    dual.cloud_id = 42;
    dual.remote_key = "old-reminder-key";
    Add(dual);
    Task meeting{0, Today(), 700, "calendar only", false, 0, Today(), 760};
    meeting.kind = ItemKind::Calendar;
    meeting.event_key = "meeting";
    Task holiday{0, Today(), -1, "holiday"};
    holiday.kind = ItemKind::Holiday;
    holiday.event_key = "holiday";
    assert(ReconcileCalendar({meeting, holiday}, 0, old_events, false));
    Task legacy{0, Today(), 800, "pre-cloud interval", false, 0, Today(), 845};
    Add(legacy);
    agenda::reminder_scope = new_tasks;
    agenda::calendar_scope = new_events;
    agenda::mirror_intervals = true;
}
void Check(int mask) {
    MigrationCounts counts;
    assert(CopyExisting(mask & CopyReminders, mask & CopyCalendar, counts) == Result::Saved);
    assert(counts.reminders == (mask & CopyReminders ? 2u : 0u));
    assert(counts.events == (mask & CopyCalendar ? 3u : 0u));
    const auto revision = Revision();
    assert(CopyExisting(mask & CopyReminders, mask & CopyCalendar, counts) == Result::Saved);
    assert(!counts.reminders && !counts.events && revision == Revision());
    size_t reminders = 0, events = 0;
    for (const auto& t : Rows()) {
        if (t.delivery == Delivery::Create && t.task_scope == new_tasks) ++reminders;
        if (t.calendar == CalendarLink::Create && t.cal_scope == new_events) ++events;
        if (t.kind == ItemKind::Holiday) assert(!t.migration_sides);
    }
    assert(reminders == (mask & CopyReminders ? 2u : 0u));
    assert(events == (mask & CopyCalendar ? 3u : 0u));
    if (mask & CopyReminders) assert(Find("local inbox", CopyReminders).done);
    if (mask) {
        auto copy = Find("linked interval", mask);
        assert(copy.event_key.empty() && copy.remote_key.empty() && !copy.cloud_id);
    }
    const auto original = Find("linked interval", 0);
    assert(original.cloud_id == 42 && original.event_key == "old-calendar-key" &&
           original.remote_key == "old-reminder-key");
}
void Restart(int mask) {
    agenda::reminder_scope = new_tasks;
    agenda::calendar_scope = new_events;
    auto rows = Rows();
    const auto before = Revision();
    MigrationCounts counts;
    assert(CopyExisting(mask & CopyReminders, mask & CopyCalendar, counts) == Result::Saved);
    assert(Revision() == before && !counts.reminders && !counts.events);
    if (mask == CopyCalendar) {
        auto event = Find("linked interval", mask);
        assert(UpdateCalendarLink(event, CalendarLink::Linked, "new-event"));
        event.event_key = "new-event";
        event.delivery = Delivery::Create; // The calendar subscription normally creates companion reminders.
        event.kind = ItemKind::Calendar;
        assert(ReconcileCalendar({event}, 0, new_events, false));
        assert(SetDone(event.id, true) && Find("linked interval", mask).delivery == Delivery::Local);
        assert(SetDone(event.id, false));
    }
    if (mask == CopyReminders) {
        auto task = Find("linked interval", mask);
        assert(StoreSyncResult(task, Delivery::Clean, 77, "new-reminder", "v1"));
        task = Find("linked interval", mask);
        auto remote = task;
        remote.origin_id = remote.migration_sides = 0;
        assert(ImportOfficial({remote}, Today(), new_tasks, true, false));
        auto edited = Find("linked interval", mask);
        edited.title += " edited";
        edited.calendar = CalendarLink::Create; // Normal edit routing with interval mirroring enabled.
        assert(ChangeTask(Operation::Edit, edited, Revision()) == Result::Saved);
        assert(Find(edited.title, mask).calendar == CalendarLink::None);
    }
    if (mask == CopyCalendar || mask == CopyReminders) {
        assert(CopyExisting(mask == CopyCalendar, mask == CopyReminders, counts) == Result::Saved);
        assert(counts.reminders == (mask == CopyCalendar ? 2u : 0u));
        assert(counts.events == (mask == CopyReminders ? 3u : 0u));
        if (mask == CopyCalendar) {
            auto merged = Find("linked interval", CopyCalendar | CopyReminders);
            assert(merged.task_scope == new_tasks && merged.cal_scope == new_events);
        } else {
            assert(Find("linked interval edited", CopyReminders).calendar == CalendarLink::None);
            assert(Find("linked interval", CopyCalendar).delivery == Delivery::Local);
        }
        assert(CopyExisting(true, true, counts) == Result::Saved && !counts.events && !counts.reminders);
    }
}

void Full() {
    Seed();
    Task filler{0, Today(), -1, "already here"};
    filler.task_scope = new_tasks;
    filler.delivery = Delivery::Create;
    while (Rows().size() < kMaxTasks)
        Add(filler);
    const auto before = Rows();
    const auto revision = Revision();
    MigrationCounts counts;
    assert(CopyExisting(true, true, counts) == Result::Full);
    assert(!counts.events && !counts.reminders && Rows() == before && Revision() == revision);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        Restart(std::stoi(argv[1]));
        return 0;
    }
    auto exe = std::filesystem::absolute(argv[0]);
    for (int mask = 0; mask <= 4; ++mask) {
        char dir[] = "/tmp/note4c-copy-XXXXXX";
        assert(mkdtemp(dir));
        auto pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            assert(chdir(dir) == 0);
            if (mask == 4) {
                Full();
                _exit(0);
            }
            Seed();
            Check(mask);
            auto arg = std::to_string(mask);
            execl(exe.c_str(), exe.c_str(), arg.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        int status;
        assert(waitpid(pid, &status, 0) == pid);
        std::filesystem::remove_all(dir);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    puts("Independent migration, legacy rows, restart, idempotence, capacity and one-sided sync passed.");
}
