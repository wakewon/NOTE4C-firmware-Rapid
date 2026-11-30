#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace planner {

enum class ItemKind { Todo, Calendar, Holiday, Checklist };

// Dates are local civil dates (YYYYMMDD). -1 is an all-day task.
struct Task {
    uint32_t id = 0;
    int date = 0;
    int minutes = -1;
    std::string title;
    bool done = false;
    uint32_t source_memo = 0;  // Nonzero for items created together from one dictation.
    int end_date = 0;          // Local date and minute of the exclusive interval end.
    int end_minutes = -1;      // No end date/time for a point reminder or all-day task.
    bool reminded = false;
    ItemKind kind = ItemKind::Todo;  // Calendar rows exist only in the display snapshot.
    int completed_date = 0;  // Local civil day the task was checked, zero if unknown.
};

constexpr size_t kMaxTasks = 96;
constexpr size_t kMaxTitleBytes = 120;
constexpr size_t kMaxMemoTasks = 4;
bool ValidDate(int date);
int Today();  // Device civil date, zero until the clock is set.
int DaysInMonth(int year, int month);
int Weekday(int date);  // Monday = 0
int MondayOfWeek(int date);
int AddDays(int date, int days);
int AddMonths(int date, int months);
bool ValidTask(const Task& task);
bool IntersectsDates(const Task& task, int first, int last);
// The input snapshot is sorted by the store. Pointers borrow from that snapshot.
std::vector<const Task*> TasksOnDate(const std::vector<Task>& tasks, int date);

// Read a consistent snapshot sorted by date, time and ID. Reading is lazy:
// other firmware screens do not open the planner files at boot.
bool ReadTasks(std::vector<Task>& out, uint32_t* revision = nullptr);
uint32_t Revision();
bool SetDone(uint32_t id, bool done);

enum class Operation { Add, Edit, Check, Remove };
enum class Result { Saved, Invalid, Conflict, Full, Missing, StorageError };

// expected_revision protects a browser edit from overwriting intervening
// changes on another phone or the device itself.
Result MaintainCompleted(int today);
Result ChangeTask(Operation operation, const Task& task, uint32_t expected_revision);
Result AddMemoTasks(uint32_t source_memo, const std::vector<Task>& tasks);
// Marks every listed task done in one commit, or none. Each entry must still
// exist with the same title and schedule: a voice command names the tasks it
// was shown, and an edit in between must not complete a different item.
// Already-completed entries are accepted, so a replayed command is harmless.
Result CompleteTasks(const std::vector<Task>& expected);
// Persist delivery only for this exact reminder. Edits or completion during
// playback must not acknowledge a replacement. Repeating a delivery is idempotent.
Result MarkReminded(const Task& expected);

}  // namespace planner
