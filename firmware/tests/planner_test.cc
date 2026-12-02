#include "common/planner.h"
#include "common/sync_policy.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace planner;

static void TestDatesAndText() {
    assert(ValidDate(20000229));
    assert(!ValidDate(19000229));
    assert(!ValidDate(21000229));
    assert(!ValidDate(20261131));
    assert(AddDays(20240228, 2) == 20240301);
    assert(AddDays(20250101, -1) == 20241231);
    assert(AddDays(20261124, std::numeric_limits<int>::max()) == 0);
    assert(AddMonths(20240131, 1) == 20240229);
    assert(AddMonths(20250228, -14) == 20231228);
    assert(Weekday(20261122) == 6 && MondayOfWeek(20260101) == 20251229);
    assert(ValidTask({0, 20261124, 1439, "整理资料 📚", false}));
    assert(!ValidTask({0, 20261124, 1440, "x", false}));
    assert(!ValidTask({0, 20261124, -1, std::string(121, 'a'), false}));
    assert(!ValidTask({0, 20261124, -1, "断\xe4\xb8", false}));
    assert(!ValidTask({0, 20261124, -1, "a\n", false}));
    int day = 19900101;
    for (int i = 0; i < 42000; ++i) {
        const int next = AddDays(day, 1);
        assert(ValidDate(next) && AddDays(next, -1) == day);
        assert(Weekday(next) == (Weekday(day) + 1) % 7);
        day = next;
    }
}

// Each child starts with a fresh firmware cache, like a new boot.
static void Reboot(void (*test)()) {
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0) { test(); _exit(0); }
    int status = 0;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void TestCompletionHistory() {
    assert(std::filesystem::create_directory("checked-order") && chdir("checked-order") == 0);
    Reboot([] {
        const int today = Today(), past = AddDays(today, -45);
        assert(ChangeTask(Operation::Add, {0,past,600,"过期很久的待办"}, 0) == Result::Saved);
        assert(ChangeTask(Operation::Add, {0,today,-1,"先完成的待办"}, 1) == Result::Saved);
        assert(SetDone(2,true) && SetDone(1,true));
        assert(MaintainCompleted(today) == Result::Saved);
        std::vector<Task> rows;
        assert(ReadTasks(rows) && rows.size() == 2);
        assert(rows[0].date == past && rows[0].minutes == 600 && rows[0].completed_date == today);
        assert(rows[0].completion_order > rows[1].completion_order);
        auto revision = Revision();
        assert(SetDone(2,true) && Revision() == revision);
    });
    Reboot([] {
        std::vector<Task> rows;
        assert(ReadTasks(rows) && rows.size() == 2 && rows[0].completion_order > rows[1].completion_order);
        assert(SetDone(2,false) && SetDone(2,true));
        assert(ReadTasks(rows) && rows[1].completion_order > rows[0].completion_order);
        assert(SetDone(1,false) && ReadTasks(rows));
        assert(!rows[0].completed_date && !rows[0].completion_order && Overdue(rows[0],Today(),0));
        Task event{0,AddDays(Today(),-45),600,"之前的日程",false,0,AddDays(Today(),-45),700};
        event.kind=ItemKind::Calendar;
        event.event_key="checked-event";
        const int completed_on = AddDays(Today(),-1);
        assert(CheckCalendarEvent(event,true,0,completed_on));
        const auto revision = Revision();
        assert(CheckCalendarEvent(event,true) && Revision()==revision);
        assert(ReconcileCalendar({}, AddDays(Today(),-8)));
        assert(ReadTasks(rows) && std::any_of(rows.begin(),rows.end(),[&](const auto& t){
            return t.event_key==event.event_key && t.done && t.completed_date==completed_on;
        }));
        assert(CalendarDeleted(event.event_key) && ReadTasks(rows) && rows.size()==2);
    });
    assert(chdir("..") == 0);
}

static void TestVoiceMigration() {
    // Fixed PLN1 bytes written by an older firmware, with an independent CRC.
    constexpr unsigned char legacy[] = {
        0x50,0x4c,0x4e,0x31,0x08,0x00,0x00,0x00,0x02,0x00,0x02,0x00,0x00,0x00,
        0x02,0x29,0x35,0x01,0x00,0x00,0x01,0x09,0xe6,0x97,0xa7,0xe5,0xbe,0x85,
        0xe5,0x8a,0x9e,0x07,0x00,0x00,0x00,0x03,0x29,0x35,0x01,0x2c,0x02,0x00,
        0x07,0x6d,0x65,0x65,0x74,0x69,0x6e,0x67,0x23,0x59,0xb9,0xab,
    };
    constexpr uint32_t source = 0xfedcba98;
    std::filesystem::create_directory("migration");
    assert(chdir("migration") == 0);
    std::ofstream("planner-a.idx", std::ios::binary).write(
        reinterpret_cast<const char*>(legacy), sizeof(legacy));
    Reboot([] {
        std::vector<Task> tasks;
        uint32_t revision;
        assert(ReadTasks(tasks, &revision) && revision == 8 && tasks.size() == 2);
        assert(tasks[0].id == 2 && tasks[0].title == "旧待办" && tasks[0].date == 20261122);
        assert(tasks[0].done && tasks[0].minutes == -1 && tasks[0].source_memo == 0);
        assert(tasks[1].id == 7 && tasks[1].date == 20261123 && tasks[1].minutes == 555);
        assert(!tasks[1].done && tasks[1].source_memo == 0 && tasks[1].title == "meeting");
        assert(!std::filesystem::exists("planner-b.idx"));
        Task draft{0, 20261124, 600, "发邮件", false, source};
        assert(ChangeTask(Operation::Add, draft, revision) == Result::Saved && Revision() == 9);
        // A lost acknowledgement can replay the original expected revision.
        assert(ChangeTask(Operation::Add, draft, revision) == Result::Saved && Revision() == 9);
    });
    Reboot([] {
        std::vector<Task> tasks;
        assert(ReadTasks(tasks) && tasks.size() == 3 && tasks[2].id == 9 && tasks[2].source_memo == source);
        assert(tasks[0].source_memo == 0 && tasks[1].source_memo == 0);
        Task edit{9, 20261125, 90, "改过的标题", false};  // Browser sends no source_memo.
        assert(ChangeTask(Operation::Edit, edit, 9) == Result::Saved);
        assert(SetDone(9, true) && Revision() == 11);
        assert(ChangeTask(Operation::Add, {0,20261124,-1,"旧草稿",false,source}, 8) == Result::Saved);
        assert(ReadTasks(tasks) && Revision() == 11 && tasks.size() == 3);
        assert(tasks[2].source_memo == source && tasks[2].title == edit.title && tasks[2].done);
    });
    Reboot([] {
        std::vector<Task> tasks;
        assert(ReadTasks(tasks) && tasks[2].source_memo == source && tasks[2].done);
        assert(tasks[2].date == 20261125 && tasks[2].minutes == 90);
        Task again{0, 20261126, -1, "新的确认", false, source};
        assert(ChangeTask(Operation::Remove, tasks[2], 11) == Result::Saved);
        assert(ChangeTask(Operation::Add, again, 8) == Result::Conflict);
        assert(ChangeTask(Operation::Add, again, 12) == Result::Saved);
        assert(ReadTasks(tasks) && tasks.size() == 3 && tasks[2].id == 13);
    });
    assert(chdir("..") == 0);
}

static void TestIntervalsAndDelivery() {
    const Task night{0, 20261231, 22 * 60, "夜班", false, 0, 20270101, 6 * 60};
    const Task check{0, 20270101, 2 * 60, "巡检"};
    const Task all_day{0, 20270101, -1, "元旦"};
    assert(ValidTask(night) && IntersectsDates(night, 20261231, 20261231));
    assert(IntersectsDates(night, 20270101, 20270131));
    assert(!IntersectsDates(night, 20270102, 20270102));
    Task midnight = night;
    midnight.end_minutes = 0;
    assert(ValidTask(midnight) && !IntersectsDates(midnight, 20270101, 20270101));
    assert(ValidTask({0,20261231,-1,"全天待办",false,0,20270101,0}));
    for (const Task& bad : std::vector<Task>{
             {0,20261231,-1,"全天结束日期无效",false,0,20261231,0},
             {0,20261231,120,"起止相同",false,0,20261231,120},
             {0,20261231,120,"结束过早",false,0,20261230,120},
             {0,20261231,120,"结束日期错误",false,0,20260229,120},
             {0,20261231,120,"结束时刻错误",false,0,20270101,1440},
             {0,20261231,120,"缺少结束日期",false,0,0,1}}) assert(!ValidTask(bad));

    assert(std::filesystem::create_directory("intervals") && chdir("intervals") == 0);
    assert(AddMemoTasks(123, {night,check}) == Result::Saved);
    assert(AddMemoTasks(123, {night,check}) == Result::Saved && Revision() == 2);
    assert(ChangeTask(Operation::Add, all_day, 2) == Result::Saved);
    std::vector<Task> tasks;
    assert(ReadTasks(tasks) && tasks.size() == 3);
    auto day = TasksOnDate(tasks, 20270101);
    assert(day.size() == 3 && day[0]->title == all_day.title && day[1]->title == night.title &&
           day[2]->title == check.title && day[1]->id != day[2]->id);
    Task before = *day[1];
    Task edited = before;
    edited.title = "调整后的夜班";
    assert(ChangeTask(Operation::Edit, edited, 3) == Result::Saved);
    assert(MarkReminded(before) == Result::Conflict && MarkReminded(*day[0]) == Result::Conflict);
    assert(MarkReminded(edited) == Result::Saved && Revision() == 5);
    assert(MarkReminded(edited) == Result::Saved && Revision() == 5);
    edited.end_minutes = 7 * 60;
    assert(ChangeTask(Operation::Edit, edited, 5) == Result::Saved);
    assert(ReadTasks(tasks) && tasks.front().reminded);
    edited.minutes += 15;
    assert(ChangeTask(Operation::Edit, edited, 6) == Result::Saved);
    assert(ReadTasks(tasks) && !tasks.front().reminded);
    // A failed commit must not deliver an alarm or publish part of a group.
    assert(std::filesystem::create_directory("planner-new.idx"));
    assert(MarkReminded(edited) == Result::StorageError);
    assert(AddMemoTasks(456, {night,check}) == Result::StorageError);
    assert(ReadTasks(tasks) && tasks.size() == 3 && !tasks.front().reminded && Revision() == 7);
    assert(std::filesystem::remove("planner-new.idx"));
    assert(MarkReminded(edited) == Result::Saved);
    assert(ChangeTask(Operation::Remove, edited, 8) == Result::Saved);
    assert(AddMemoTasks(123, {night,check}) == Result::Saved && Revision() == 9);
    assert(ReadTasks(tasks) && tasks.size() == 2);
    const Task point = tasks.back();
    assert(point.title == check.title && point.source_memo == 123 && !point.reminded);
    assert(MarkReminded(point) == Result::Saved);
    assert(AddMemoTasks(456, {night,check}) == Result::Saved);
    assert(chdir("..") == 0);
}

// A spoken "done" names tasks it was shown. It completes all of them in one
// commit, or none if any of them changed in between.
static void TestVoiceCompletion() {
    assert(std::filesystem::create_directory("complete") && chdir("complete") == 0);
    assert(ChangeTask(Operation::Add, {0, 20261126, 9 * 60, "买菜"}, 0) == Result::Saved);
    assert(ChangeTask(Operation::Add, {0, 20261126, -1, "交报告"}, 1) == Result::Saved);
    assert(ChangeTask(Operation::Add, {0, 20261126, 18 * 60, "跑步"}, 2) == Result::Saved);
    std::vector<Task> tasks;
    assert(ReadTasks(tasks) && tasks.size() == 3);
    const Task report = tasks[0], shopping = tasks[1], running = tasks[2];
    assert(report.title == "交报告" && shopping.title == "买菜");
    assert(CompleteTasks({}) == Result::Invalid);
    Task renamed = running;
    renamed.title = "散步";
    assert(CompleteTasks({shopping, renamed}) == Result::Conflict && Revision() == 3);
    Task gone = running;
    gone.id = 99;
    assert(CompleteTasks({shopping, gone}) == Result::Missing && Revision() == 3);
    assert(ReadTasks(tasks) && std::none_of(tasks.begin(), tasks.end(), [](const Task& t) { return t.done; }));
    assert(CompleteTasks({shopping, report}) == Result::Saved && Revision() == 4);
    assert(CompleteTasks({shopping, report}) == Result::Saved && Revision() == 4);
    assert(ReadTasks(tasks) && tasks[0].done && tasks[1].done && !tasks[2].done);
    assert(chdir("..") == 0);
}

// A voice completion made before the creation receipt still belongs to the current account.
static void TestVoiceCompletionBeforeUpload() {
    assert(std::filesystem::create_directory("before-upload") && chdir("before-upload") == 0);
    Task fresh{0, 20261126, 9 * 60, "买菜"}, migrating{0, 20261126, -1, "交报告"};
    fresh.delivery = migrating.delivery = Delivery::Create;
    migrating.migration_sides = CopyReminders;
    assert(ChangeTask(Operation::Add, fresh, 0) == Result::Saved);
    assert(ChangeTask(Operation::Add, migrating, 1) == Result::Saved);
    std::vector<Task> tasks;
    assert(ReadTasks(tasks) && tasks.size() == 2 && CompleteTasks(tasks) == Result::Saved);
    assert(ReadTasks(tasks) && agenda::DeferredMigration(tasks[0]) && !agenda::DeferredMigration(tasks[1]));
    auto sending = tasks[1];
    assert(StoreSyncResult(sending, Delivery::Sending));
    sending.delivery = Delivery::Sending;
    assert(StoreSyncResult(sending, Delivery::Edit, 51));
    assert(ReadSyncRows(tasks) && std::any_of(tasks.begin(), tasks.end(), [](const Task& t) {
        return t.cloud_id == 51 && t.done && (t.changes & kDoneChanged);
    }));
}

int main() {
    TestDatesAndText();
    char workspace[] = "/tmp/note4c-planner-test-XXXXXX";
    assert(mkdtemp(workspace) && chdir(workspace) == 0);
    TestCompletionHistory();
    TestVoiceMigration();
    Reboot([] {
        assert(chdir("migration") == 0);
        std::vector<Task> tasks;
        assert(MaintainCompleted(19700101) == Result::Invalid);
        assert(MaintainCompleted(20270131) == Result::Saved && ReadTasks(tasks));
        assert(tasks.front().completed_date == 20270131);
        const auto migrated = Revision();
        assert(MaintainCompleted(20270228) == Result::Saved && Revision() == migrated);
        assert(MaintainCompleted(20270301) == Result::Saved && ReadTasks(tasks));
        assert(tasks.size() == 2 && !tasks.front().done);
    });
    Reboot(TestIntervalsAndDelivery);
    Reboot(TestVoiceCompletion);
    Reboot(TestVoiceCompletionBeforeUpload);
    Reboot([] {
        assert(chdir("complete") == 0);
        std::vector<Task> tasks;
        assert(ReadTasks(tasks) && tasks[0].completed_date == Today() && tasks[1].completed_date == Today());
        const int day = Today();
        const int future = AddMonths(day, 3);
        auto upcoming = tasks[0];
        upcoming.date = future;
        assert(ChangeTask(Operation::Edit, upcoming, Revision()) == Result::Saved);
        assert(SetDone(tasks[2].id, true) && SetDone(tasks[2].id, false));
        assert(ReadTasks(tasks));
        for (const auto& t : tasks) assert(t.completed_date == (t.done ? day : 0));
        assert(MaintainCompleted(future) == Result::Saved && ReadTasks(tasks));
        assert(tasks.size() == 2 && !tasks.front().done && tasks.back().date == future);
        const auto clean = Revision();
        assert(MaintainCompleted(future) == Result::Saved && Revision() == clean);
    });
    Reboot([] {
        assert(chdir("intervals") == 0);
        std::vector<Task> tasks;
        assert(ReadTasks(tasks) && tasks.size() == 4 && Revision() == 12);
        assert(tasks.front().end_date == 20270101 && tasks.front().end_minutes == 360);
        assert(!tasks.front().reminded && tasks[2].source_memo == 123 && tasks[2].reminded);
        assert(tasks.back().source_memo == 456 && !tasks.back().reminded);
    });
    Reboot([] {
        std::vector<Task> tasks;
        uint32_t revision = 42;
        assert(ReadTasks(tasks, &revision) && tasks.empty() && revision == 0);
        Task timed{0, 20261124, 725, "会议记录", false};
        Task all_day{0, 20261124, -1, "还书", false};
        assert(ChangeTask(Operation::Add, timed, 0) == Result::Saved);
        assert(ChangeTask(Operation::Add, all_day, 0) == Result::Conflict);
        assert(ChangeTask(Operation::Add, all_day, 1) == Result::Saved);
        assert(ReadTasks(tasks, &revision) && revision == 2 && tasks.size() == 2);
        assert(tasks[0].id == 2 && tasks[1].minutes == 725);
        assert(SetDone(2, true) && Revision() == 3);
        assert(SetDone(2, true) && Revision() == 3);
        assert(!SetDone(99, true) && Revision() == 3);
    });
    Reboot([] {
        std::vector<Task> tasks;
        assert(ReadTasks(tasks) && Revision() == 3 && tasks.front().done);
        Task a = tasks.back(), b = a;
        a.title = "甲"; b.title = "乙";
        Result concurrent;
        std::thread browser([&] { concurrent = ChangeTask(Operation::Edit, a, 3); });
        const Result device = ChangeTask(Operation::Edit, b, 3);
        browser.join();
        assert((concurrent == Result::Saved && device == Result::Conflict) ||
               (device == Result::Saved && concurrent == Result::Conflict));
        assert(ReadTasks(tasks) && Revision() == 4 && tasks.back().title != "会议记录");
        assert(ChangeTask(Operation::Remove, tasks.back(), 4) == Result::Saved);
    });
    Reboot([] {
        std::vector<Task> tasks;
        assert(ReadTasks(tasks) && tasks.size() == 1 && tasks.front().id == 2 && Revision() == 5);
    });
    // A truncated latest generation and an uninstalled temporary file should
    // expose the last complete version. A user can still edit that snapshot.
    std::ofstream("planner-a.idx", std::ios::trunc) << "partial";
    std::ofstream("planner-new.idx", std::ios::trunc) << "partial";
    Reboot([] {
        std::vector<Task> tasks;
        assert(ReadTasks(tasks) && tasks.size() == 2 && Revision() == 4);
        assert(SetDone(1, true) && Revision() == 5);
    });
    std::ofstream("planner-a.idx", std::ios::trunc) << "partial";
    std::ofstream("planner-b.idx", std::ios::trunc) << "partial";
    Reboot([] {
        std::vector<Task> tasks;
        assert(!ReadTasks(tasks));
        assert(ChangeTask(Operation::Add, {0, 20261124, -1, "保留原文件", false}, 0) == Result::StorageError);
    });
    std::filesystem::remove("planner-a.idx");
    std::filesystem::remove("planner-b.idx");
    Reboot([] {
        Task input{0, 20261124, -1, "测试", false};
        for (uint32_t i = 0; i < kMaxTasks - 1; ++i) assert(ChangeTask(Operation::Add, input, i) == Result::Saved);
        assert(AddMemoTasks(1, {input,input}) == Result::Full && Revision() == kMaxTasks - 1);
        assert(ChangeTask(Operation::Add, input, kMaxTasks - 1) == Result::Saved);
        assert(ChangeTask(Operation::Add, input, kMaxTasks) == Result::Full);
    });
    assert(chdir("/") == 0);
    std::filesystem::remove_all(workspace);
    puts("planner tests passed");
}
