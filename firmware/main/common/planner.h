#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace planner {

enum MigrationSide : uint8_t { CopyReminders = 1, CopyCalendar = 2 };
struct MigrationCounts {
    unsigned reminders = 0, events = 0;
};

enum class CalendarLink : uint8_t { None, Create, Sending, Linked, Remove, Edit };
enum class ItemKind { Todo, Calendar, Holiday, Checklist };

// Local is the default for records from earlier firmware. Only new routed items are published.
enum class Delivery : uint8_t { Local, Create, Sending, Clean, Edit, Remove, CalendarReceipt };
// Bit 0 denotes both fields (including initial creation and earlier pending records).
constexpr unsigned kDetailsChanged = 1, kDoneChanged = 2, kTitleChanged = 4, kScheduleChanged = 8;
constexpr unsigned kTitleMask = kDetailsChanged | kTitleChanged;
constexpr unsigned kScheduleMask = kDetailsChanged | kScheduleChanged;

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
    ItemKind kind = ItemKind::Todo; // Includes local calendar drafts waiting for Outlook.
    int completed_date = 0;         // Civil completion day, zero if unknown.
    Delivery delivery = Delivery::Local;
    uint32_t cloud_id = 0; // Zectrix ID; independent of the stable local row ID.
    uint8_t changes = 0;
    bool undated = false;
    CalendarLink calendar = CalendarLink::None;
    std::string event_key{};
    bool outside_calendar = false;
    uint32_t task_scope = 0, cal_scope = 0, origin_id = 0;
    std::string remote_key{}, remote_version{}, event_version{};
    bool auto_purge = false, purge_hold = false;
    uint8_t migration_sides = 0; // Explicit destinations for a copy of an existing item.
    uint8_t detached_sides = 0; // Local content eligible to match the newly selected source; contains no provider identity.
    uint32_t completion_order = 0; // Local display order only. Larger values were checked more recently.
    bool operator==(const Task &) const = default;
};

constexpr size_t kMaxTasks = 96;
constexpr size_t kMaxTitleBytes = 120;
constexpr size_t kMaxMemoTasks = 4;
bool ValidDate(int date);
int LocalMinute();
bool CalendarEnded(const Task& t, int today, int minute);
int Today();  // Device civil date, zero until the clock is set.
int DaysInMonth(int year, int month);
int Weekday(int date);  // Monday = 0
int MondayOfWeek(int date);
int DaysBetween(int from, int to);
int AddDays(int date, int days);
int AddMonths(int date, int months);
bool ValidTask(const Task& task);
std::string DisplayTitle(std::string title);
bool RouteNew(Task &task, const std::string &type); // auto, todo or calendar
bool ReadSyncRows(std::vector<Task> &out);
bool StoreSyncResult(const Task& expected, Delivery state, uint32_t cloud_id = 0, const std::string& key = {},
                     const std::string& version = {});
bool ResetOfficialBaseline();
bool ImportOfficial(const std::vector<Task>& rows, int today, uint32_t scope = 0, bool mirror_new = true,
                    bool complete_snapshot = true);
bool CalendarPurgeReady(const Task& expected);
bool CancelPurge(const Task& expected);
bool HiddenCalendar(const std::string& key);
bool MemoRecorded(uint32_t memo);
bool ReadReminderTasks(std::vector<Task> &out, uint32_t *revision = nullptr);
bool UpdateCalendarLink(const Task& expected, CalendarLink state, const std::string& key = {});
bool MatchCalendarCopies(const std::vector<Task>& events, uint32_t scope);
bool ReconcileCalendar(const std::vector<Task>& events, int window_start = 0, uint32_t scope = 0,
                       bool complete_snapshot = true, bool subscription_roles = false,
                       const std::function<bool(const std::string&)>& subscribed = {});
bool CalendarDeleted(const std::string& key, uint32_t scope = 0);
bool CheckCalendarEvent(const Task& event, bool done, uint32_t expected_revision = 0, int completed_on = 0);
bool Overdue(const Task& task, int today, int minute);
bool NeedsCalendar(const Task& task);
bool IntersectsDates(const Task& task, int first, int last);
// The input snapshot is sorted by the store. Pointers borrow from that snapshot.
std::vector<const Task*> TasksOnDate(const std::vector<Task>& tasks, int date);

// Read a consistent snapshot sorted by date, time and ID. Reading is lazy:
// other firmware screens do not open the planner files at boot.
bool ReadTasks(std::vector<Task>& out, uint32_t* revision = nullptr, bool include_missing_receipts = false);
uint32_t Revision();
bool SetDone(uint32_t id, bool done);

enum class Operation { Add, Edit, Check, Remove, Retry, Mirror };
enum class Result { Saved, Invalid, Conflict, Full, Missing, StorageError };
bool ResetProviderBindings(uint8_t sides);
Result CopyExisting(bool reminders, bool events, MigrationCounts& queued);

// expected_revision protects a browser edit from overwriting intervening
// changes on another phone or the device itself.
Result MaintainCompleted(int today);
// Dida's Open API keeps one instant per task: a timed or all-day range comes
// back as a point at its dueDate (measured 2026-12-11, same- and multi-day,
// with or without timeZone). The device sends a range as its start instead,
// where its reminder belongs, and keeps the interval itself.
bool DidaStartPoint(const Task& local, const Task& remote);
bool DidaDueOnly(const Task& local, const Task& remote); // The end point earlier firmware left.
bool DidaCollapsed(const Task& local, const Task& remote);
// Queues a bound, clean row's schedule for one more write without claiming
// its title or completion as local edits; `version` is the copy it replaces.
bool ResendSchedule(const Task& expected, const std::string& version);
bool CanAttachDidaReceipt(const Task& pending, const Task& copy);
struct TaskAction {
    Operation op = Operation::Check;
    uint32_t id = 0;
    uint32_t copy = 0; // With Retry, select an existing Dida copy instead of resending.
    bool done = false;
    uint32_t seen = 0;
};
Result ApplyTaskBatch(const std::vector<TaskAction>& actions, uint32_t observed_revision, uint32_t& conflict_id);
Result AttachReminderReceipt(uint32_t pending_id, uint32_t local_copy_id, uint32_t expected_revision);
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
