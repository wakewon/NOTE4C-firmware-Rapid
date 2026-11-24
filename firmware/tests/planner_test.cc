#include "common/planner.h"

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

int main() {
    TestDatesAndText();
    char workspace[] = "/tmp/note4c-planner-test-XXXXXX";
    assert(mkdtemp(workspace) && chdir(workspace) == 0);
    TestVoiceMigration();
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
        for (uint32_t i = 0; i < kMaxTasks; ++i) assert(ChangeTask(Operation::Add, input, i) == Result::Saved);
        assert(ChangeTask(Operation::Add, input, kMaxTasks) == Result::Full);
    });
    assert(chdir("/") == 0);
    std::filesystem::remove_all(workspace);
    puts("planner tests passed");
}
