#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace planner {

// Dates are local civil dates (YYYYMMDD). -1 is an all-day task.
struct Task {
    uint32_t id = 0;
    int date = 0;
    int minutes = -1;
    std::string title;
    bool done = false;
    uint32_t source_memo = 0;  // A confirmed memo generates at most one live task.
};

constexpr size_t kMaxTasks = 96;
constexpr size_t kMaxTitleBytes = 120;
bool ValidDate(int date);
int DaysInMonth(int year, int month);
int Weekday(int date);  // Monday = 0
int MondayOfWeek(int date);
int AddDays(int date, int days);
int AddMonths(int date, int months);
bool ValidTask(const Task& task);

// Read a consistent snapshot sorted by date, time and ID. Reading is lazy:
// other firmware screens do not open the planner files at boot.
bool ReadTasks(std::vector<Task>& out, uint32_t* revision = nullptr);
uint32_t Revision();
bool SetDone(uint32_t id, bool done);

enum class Operation { Add, Edit, Check, Remove };
enum class Result { Saved, Invalid, Conflict, Full, Missing, StorageError };

// expected_revision protects a browser edit from overwriting intervening
// changes on another phone or the device itself.
Result ChangeTask(Operation operation, const Task& task, uint32_t expected_revision);

}  // namespace planner
