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

int main() {
    TestDatesAndText();
    char workspace[] = "/tmp/note4c-planner-test-XXXXXX";
    assert(mkdtemp(workspace) && chdir(workspace) == 0);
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
