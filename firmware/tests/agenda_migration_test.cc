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
    inbox.title = "open undated";
    inbox.done = false;
    Add(inbox);
    Task dated{0, Today(), 710, "already completed with time", true};
    Add(dated);
    const int tomorrow = AddDays(Today(), 1);
    Task dual{0, tomorrow, 600, "linked interval", false, 0, tomorrow, 660};
    assert(RouteNew(dual, "todo"));
    dual.calendar = CalendarLink::Linked;
    dual.event_key = "old-calendar-key";
    dual.delivery = Delivery::Clean;
    dual.cloud_id = 42;
    dual.remote_key = "old-reminder-key";
    Add(dual);
    Task meeting{0, tomorrow, 700, "calendar only", false, 0, tomorrow, 760};
    meeting.kind = ItemKind::Calendar;
    meeting.event_key = "meeting";
    Task holiday{0, Today(), -1, "holiday"};
    holiday.kind = ItemKind::Holiday;
    holiday.event_key = "holiday";
    assert(ReconcileCalendar({meeting, holiday}, 0, old_events, false));
    Task legacy{0, tomorrow, 800, "pre-cloud interval", false, 0, tomorrow, 845};
    Add(legacy);
    agenda::reminder_scope = new_tasks;
    agenda::calendar_scope = new_events;
    agenda::mirror_intervals = true;
}
void Check(int mask) {
    MigrationCounts counts;
    assert(CopyExisting(mask & CopyReminders, mask & CopyCalendar, counts) == Result::Saved);
    assert(counts.reminders == (mask & CopyReminders ? 3u : 0u));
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
    assert(reminders == (mask & CopyReminders ? 3u : 0u));
    assert(events == (mask & CopyCalendar ? 3u : 0u));
    assert(Find("local inbox", 0).done && Find("already completed with time", 0).done);
    if (mask & CopyReminders) assert(Find("open undated", CopyReminders).delivery == Delivery::Create);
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
        assert(counts.reminders == (mask == CopyCalendar ? 3u : 0u));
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

void HistoryPolicy() {
    const int64_t epoch = 1800000000;
    assert(!agenda::DueAt(epoch, epoch + 1800, 30));
    assert(agenda::DueAt(epoch + 1800, epoch + 1800, 30));
    assert(!agenda::DueAt(epoch + 1800, epoch + 86400, 1440));
    assert(agenda::DueAt(epoch - 100, epoch + 86400, 1440)); // Correct a stale RTC deadline.

    agenda::push_completed = agenda::push_ended = false;
    agenda::reminder_scope = agenda::calendar_scope = agenda::kNoService;
    const int now = Today(), yesterday = AddDays(now, -1), tomorrow = AddDays(now, 1);
    Task open{0, now, -1, "undated task"}; open.undated = true;
    Task done = open; done.title = "closed"; done.done = true;
    Task past{0, yesterday, 600, "past", false, 0, yesterday, 620};
    Task future{0, tomorrow, 600, "future", false, 0, tomorrow, 620};
    assert(RouteNew(past, "calendar") && RouteNew(future, "calendar"));
    for (auto& t : {open, done, past, future}) Add(t);
    assert(!CalendarEnded(future, tomorrow, 619) && CalendarEnded(future, tomorrow, 620));
    Task all{0, now, -1, "all day"};
    assert(!CalendarEnded(all, now, 1439) && CalendarEnded(all, tomorrow, 0));
    all.end_date = tomorrow; all.end_minutes = 0;
    assert(!CalendarEnded(all, now, 1439) && CalendarEnded(all, tomorrow, 0));
    agenda::reminder_scope = new_tasks; agenda::calendar_scope = new_events;
    MigrationCounts n;
    assert(CopyExisting(true, true, n) == Result::Saved && n.reminders == 1 && n.events == 1);
    assert(CopyExisting(true, true, n) == Result::Saved && !n.reminders && !n.events);
    agenda::push_completed = true;
    assert(CopyExisting(true, false, n) == Result::Saved && n.reminders == 1 && !n.events);
    assert(!agenda::DeferredMigration(Find("closed", CopyReminders)));
    agenda::push_ended = true;
    assert(CopyExisting(false, true, n) == Result::Saved && n.events == 1);
    Task cloud = done; cloud.title = "remote history"; cloud.cloud_id = 777; cloud.completed_date = now;
    assert(ImportOfficial({cloud}, now, new_tasks));
    for(const auto& row : Rows()) assert(row.title != cloud.title);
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
void ReplaceBindings() {
    agenda::calendar_scope = old_events;
    agenda::reminder_scope = old_tasks;
    Task item{0, Today(), 600, "independent bindings", false, 0, Today(), 645};
    assert(RouteNew(item, "todo"));
    item.delivery = Delivery::Clean;
    item.cloud_id = 52;
    item.remote_key = "old-task";
    item.remote_version = "old-version";
    item.calendar = CalendarLink::Linked;
    item.event_key = "old-event";
    item.event_version = "old-etag";
    Add(item);
    const auto id = Rows().front().id;
    assert(ResetProviderBindings(CopyReminders));
    auto after = Rows().front();
    assert(!after.cloud_id && after.remote_key.empty() && after.remote_version.empty() &&
           after.delivery == Delivery::Local && after.calendar == CalendarLink::Linked &&
           after.event_key == "old-event" && after.event_version == "old-etag");
    agenda::reminder_scope = new_tasks;
    MigrationCounts counts;
    assert(CopyExisting(true, false, counts) == Result::Saved && counts.reminders == 1);
    item.cloud_id = 11;
    item.remote_key = "new-task";
    item.remote_version = "new-version";
    assert(ImportOfficial({item}, Today(), new_tasks));
    assert(Rows().size() == 1 && Rows().front().id == id && Rows().front().delivery == Delivery::Clean &&
           Rows().front().remote_version == "new-version");
    assert(ResetProviderBindings(CopyCalendar));
    after = Rows().front();
    assert(after.calendar == CalendarLink::None && after.event_key.empty() && after.event_version.empty() &&
           after.cloud_id == 11 && after.remote_key == "new-task");
    agenda::calendar_scope = new_events;
    item.event_key = "new-event";
    item.event_version = "new-etag";
    assert(ReconcileCalendar({item}, 0, new_events));
    assert(Rows().size() == 1 && Rows().front().event_key == "new-event" && Rows().front().cloud_id == 11);
    for (int cycle = 0; cycle < 3; ++cycle) {
        const auto target = cycle % 2 ? new_tasks : old_tasks;
        assert(ResetProviderBindings(CopyReminders));
        agenda::reminder_scope = target;
        assert(ImportOfficial({item}, Today(), target));
        assert(Rows().size() == 1 && Rows().front().id == id && !Rows().front().detached_sides);
    }
    // When the destination was downloaded first, a later one-time copy must not upload it again.
    Task active{0, Today(), -1, "already in the new list"};
    active.undated = true;
    active.cloud_id = 99;
    assert(ImportOfficial({item, active}, Today(), old_tasks));
    Task local = active;
    local.cloud_id = 0;
    Add(local);
    assert(CopyExisting(true, false, counts) == Result::Saved);
    assert(ImportOfficial({item, active}, Today(), old_tasks));
    for (const auto& t : Rows())
        if (t.title == active.title) assert(t.delivery != Delivery::Create);
    assert(CopyExisting(true, false, counts) == Result::Saved && !counts.reminders);
    // Repeated undated names cannot identify a particular remote task.
    assert(ResetProviderBindings(CopyReminders));
    Task undated{0, Today(), -1, "shopping"};
    undated.undated = true;
    undated.cloud_id = 77;
    assert(ImportOfficial({undated}, Today(), old_tasks));
    assert(ResetProviderBindings(CopyReminders));
    agenda::reminder_scope = new_tasks;
    Task another = undated;
    another.cloud_id = 78;
    assert(ImportOfficial({undated, another}, Today(), new_tasks));
    const auto all = Rows();
    assert(std::count_if(all.begin(), all.end(), [](const Task& t){
        return t.title == "shopping" && t.delivery == Delivery::Local;
    }) == 1);
    assert(std::count_if(all.begin(), all.end(), [](const Task& t){
        return t.title == "shopping" && t.delivery == Delivery::Clean;
    }) == 2);
}
void PauseForMerge() {
    agenda::calendar_scope = old_events;
    agenda::reminder_scope = old_tasks;
    Task remote{0, Today(), 600, "original"};
    remote.cloud_id = 83;
    remote.delivery = Delivery::Clean;
    assert(ImportOfficial({remote}, Today(), old_tasks));
    auto row = Rows().front();
    assert(ChangeTask(Operation::Remove, row, Revision()) == Result::Saved);
    assert(ResetProviderBindings(CopyReminders | CopyCalendar));
    agenda::calendar_scope = agenda::kNoService;
    agenda::reminder_scope = agenda::kNoService;
    std::vector<Task> visible;
    assert(ReadTasks(visible) && visible.size() == 1 && visible.front().delivery == Delivery::Local && !visible.front().cloud_id);
    Task local{0, Today(), 600, "local appointment", false, 0, Today(), 660};
    assert(RouteNew(local, "calendar") && local.kind == ItemKind::Calendar &&
           local.delivery == Delivery::Local && local.calendar == CalendarLink::None);
    Add(local);
    MigrationCounts counts;
    assert(CopyExisting(true, false, counts) == Result::Invalid);
}
void ResumeMerge() {
    agenda::calendar_scope = agenda::kNoService;
    agenda::reminder_scope = old_tasks;
    assert(Rows().front().detached_sides == CopyReminders); // marker survives a restart
    Task added{0, Today(), 601, "new remote"};
    added.cloud_id = 84;
    added.delivery = Delivery::Clean;
    assert(ImportOfficial({added}, Today(), old_tasks, true, false)); // partial results prove no deletions
    assert(!Rows().front().cloud_id && Rows().front().remote_version.empty());
    assert(ImportOfficial({added}, Today(), old_tasks));
    auto kept = Rows().front();
    assert(!kept.cloud_id && kept.delivery == Delivery::Local && kept.detached_sides == CopyReminders);
    std::vector<Task> visible;
    assert(ReadTasks(visible) && visible.size() == 3);
    assert(ImportOfficial({}, Today(), old_tasks) && Rows().size() == 2); // subsequent clean deletion
    agenda::calendar_scope = old_events;
    agenda::reminder_scope = agenda::kNoService;
    Task cal{0, Today(), 600, "calendar only", false, 0, Today(), 650};
    assert(RouteNew(cal, "calendar") && cal.delivery == Delivery::Local && cal.calendar == CalendarLink::Create);
    Add(cal);
    cal = Rows().back();
    assert(UpdateCalendarLink(cal, CalendarLink::Linked, "cal-key"));
    assert(SetDone(cal.id, true) && Rows().back().delivery == Delivery::Local);
    assert(ResetProviderBindings(CopyCalendar));
    assert(ReconcileCalendar({}, Today(), old_events) && Rows().back().event_key.empty());
    assert(CalendarDeleted("cal-key", old_events));
    assert(Rows().back().calendar == CalendarLink::None && Rows().back().done);
    // Unbound completed history is skipped at every pull. Reopening begins a normal binding
    // and subsequent completion still propagates, even when there has never been a due date.
    Task history{0, Today(), -1, "old cloud history", true};
    history.undated = true;
    history.cloud_id = 86;
    history.completed_date = Today();
    auto contains = [&](uint32_t cloud) {
        const auto rows = Rows();
        return std::any_of(rows.begin(), rows.end(), [&](const Task& t) { return t.cloud_id == cloud; });
    };
    assert(ImportOfficial({history}, Today(), old_tasks) && !contains(86));
    assert(ImportOfficial({history}, Today(), old_tasks) && !contains(86));
    history.done = false;
    history.completed_date = 0;
    assert(ImportOfficial({history}, Today(), old_tasks) && contains(86));
    history.done = true;
    history.completed_date = Today();
    assert(ImportOfficial({history}, Today(), old_tasks) && contains(86) && Rows().back().done);
    // A lost calendar edit and the independent remote reminder both survive.
    agenda::reminder_scope = old_tasks;
    Task dual{0, Today(), 600, "remote reminder", false, 0, Today(), 630};
    assert(RouteNew(dual, "todo"));
    dual.calendar = CalendarLink::Linked;
    dual.event_key = "edit-vs-delete";
    dual.event_version = "v1";
    dual.delivery = Delivery::Clean;
    dual.cloud_id = 97;
    Add(dual);
    dual = Rows().back();
    dual.title = "offline calendar edit";
    assert(ChangeTask(Operation::Edit, dual, Revision()) == Result::Saved);
    assert(CalendarDeleted("edit-vs-delete", old_events));
    Task surviving{0, Today(), 600, "remote reminder", false, 0, Today(), 630};
    surviving.cloud_id = 97;
    assert(ImportOfficial({surviving}, Today(), old_tasks));
    auto after = Rows();
    assert(std::any_of(after.begin(), after.end(), [](const auto& t) {
        return t.kind == ItemKind::Calendar && t.title == "offline calendar edit" &&
               !t.cloud_id && t.delivery == Delivery::Local && t.calendar == CalendarLink::None;
    }));
    assert(std::any_of(after.begin(), after.end(), [](const auto& t) {
        return t.kind == ItemKind::Todo && t.title == "remote reminder" && t.cloud_id == 97;
    }));
    agenda::calendar_scope = agenda::kNoService;
    Task typed{0, Today(), 700, "calendar without cloud calendar", false, 0, Today(), 745};
    assert(RouteNew(typed, "calendar") && typed.calendar == CalendarLink::None);
    Add(typed);
    typed = Rows().back();
    assert(StoreSyncResult(typed, Delivery::Clean, 98));
    typed.kind = ItemKind::Todo;
    typed.cloud_id = 98;
    assert(ImportOfficial({typed}, Today(), old_tasks) && Rows().back().kind == ItemKind::Calendar);

}
} // namespace

int main(int argc, char** argv) {
    agenda::push_ended = true; // These fixtures exercise migration of dated history too.
    if (argc == 2) {
        if (std::string_view(argv[1]) == "resume-merge") ResumeMerge();
        else Restart(std::stoi(argv[1]));
        return 0;
    }
    auto exe = std::filesystem::absolute(argv[0]);
    for (int mask = 0; mask <= 7; ++mask) {
        char dir[] = "/tmp/note4c-copy-XXXXXX";
        assert(mkdtemp(dir));
        auto pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            assert(chdir(dir) == 0);
            if (mask == 7) { HistoryPolicy(); _exit(0); }
            if (mask == 6) { ReplaceBindings(); _exit(0); }
            if (mask == 5) {
                PauseForMerge();
                execl(exe.c_str(), exe.c_str(), "resume-merge", static_cast<char*>(nullptr));
                _exit(127);
            }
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
