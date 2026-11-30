#include "planner.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <mutex>
#include <tuple>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include <esp_spiffs.h>
#endif

#ifndef PLANNER_DIRECTORY
#define PLANNER_DIRECTORY "/spiffs"
#endif

namespace planner {
namespace {
constexpr const char* kSlots[] = {PLANNER_DIRECTORY "/planner-a.idx", PLANNER_DIRECTORY "/planner-b.idx"};
constexpr uint32_t kMagic = 0x314e4c50;  // PLN1, little-endian
constexpr uint32_t kVoiceMagic = 0x324e4c50;  // PLN2 adds the source memo ID.
constexpr uint32_t kIntervalMagic = 0x334e4c50;  // PLN3 adds end time and a delivery flag.
constexpr uint32_t kCompletedMagic = 0x344e4c50;  // PLN4 adds the civil completion day.
constexpr size_t kMaxBytes = 16 + kMaxTasks * (26 + kMaxTitleBytes);
struct Snapshot {
    uint32_t revision = 0;
    std::vector<Task> tasks;
};

enum class SlotState { Valid, Missing, Damaged, IoError };
std::mutex mutex;
Snapshot current;
std::atomic<uint32_t> published_revision{0};
bool loaded = false;
int active_slot = -1;

void Put(std::vector<uint8_t>& data, uint32_t value, size_t bytes) {
    for (size_t i = 0; i < bytes; ++i) data.push_back(uint8_t(value >> (8 * i)));
}

uint32_t Take(const uint8_t*& pos, size_t bytes) {
    uint32_t value = 0;
    for (size_t i = 0; i < bytes; ++i) value |= uint32_t(*pos++) << (8 * i);
    return value;
}

// CRC-32 (ISO-HDLC), calculated only when loading or editing a snapshot.
uint32_t Checksum(const uint8_t* data, size_t size) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

SlotState ReadSlot(int slot, Snapshot& snapshot) {
    FILE* file = fopen(kSlots[slot], "rb");
    if (!file) return errno == ENOENT ? SlotState::Missing : SlotState::IoError;
    long size = -1;
    if (fseek(file, 0, SEEK_END) == 0) size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return SlotState::IoError;
    }
    if (size < 14 || size > long(kMaxBytes)) {
        fclose(file);
        return SlotState::Damaged;
    }
    std::vector<uint8_t> data(static_cast<size_t>(size));
    const bool read_ok = fread(data.data(), 1, data.size(), file) == data.size();
    fclose(file);
    if (!read_ok) return SlotState::IoError;

    const uint8_t* pos = data.data();
    const uint8_t* end = pos + size - 4;
    const uint8_t* tail = end;
    if (Checksum(pos, size - 4) != Take(tail, 4)) return SlotState::Damaged;
    const auto magic = Take(pos, 4);
    const bool interval = magic == kIntervalMagic || magic == kCompletedMagic;
    if (magic != kMagic && magic != kVoiceMagic && !interval) return SlotState::Damaged;
    snapshot.revision = Take(pos, 4);
    const size_t count = Take(pos, 2);
    if (!snapshot.revision || count > kMaxTasks) return SlotState::Damaged;
    snapshot.tasks.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const int fixed_bytes = magic == kCompletedMagic ? 26 : interval ? 22 : magic == kVoiceMagic ? 16 : 12;
        if (end - pos < fixed_bytes) return SlotState::Damaged;
        Task task;
        task.id = Take(pos, 4);
        if (magic != kMagic) task.source_memo = Take(pos, 4);
        const uint32_t date = Take(pos, 4);
        task.minutes = int(Take(pos, 2)) - 1;
        if (interval) {
            const uint32_t end_date = Take(pos, 4);
            if (end_date > 99991231) return SlotState::Damaged;
            task.end_date = static_cast<int>(end_date);
            task.end_minutes = int(Take(pos, 2)) - 1;
        }
        if (magic == kCompletedMagic) {
            const auto completed = Take(pos, 4);
            if (completed > 99991231 || (completed && !ValidDate(completed))) return SlotState::Damaged;
            task.completed_date = static_cast<int>(completed);
        }
        const unsigned flags = Take(pos, 1);
        const size_t length = Take(pos, 1);
        if (!task.id || task.id > snapshot.revision || date > 99991231 ||
            flags > (interval ? 3u : 1u) || (task.completed_date && !(flags & 1)) ||
            length > size_t(end - pos) || length > kMaxTitleBytes) return SlotState::Damaged;
        task.date = int(date);
        task.done = flags & 1;
        task.reminded = flags & 2;
        task.title.assign(reinterpret_cast<const char*>(pos), length);
        pos += length;
        if (!ValidTask(task)) return SlotState::Damaged;
        snapshot.tasks.push_back(std::move(task));
    }
    return pos == end ? SlotState::Valid : SlotState::Damaged;
}

bool Load() {
    if (loaded) return true;
#ifdef ESP_PLATFORM
    if (!esp_spiffs_mounted("assets")) return false;
#endif
    Snapshot slots[2];
    SlotState states[2] = {ReadSlot(0, slots[0]), ReadSlot(1, slots[1])};
    if (states[0] == SlotState::IoError || states[1] == SlotState::IoError) return false;
    for (int i = 0; i < 2; ++i) {
        if (states[i] == SlotState::Valid &&
            (active_slot < 0 || slots[i].revision > slots[active_slot].revision)) active_slot = i;
    }
    if (active_slot >= 0) {
        current = std::move(slots[active_slot]);
    } else if (states[0] != SlotState::Missing || states[1] != SlotState::Missing) {
        return false;
    }
    published_revision.store(current.revision);
    loaded = true;
    return true;
}

bool Save(const Snapshot& snapshot) {
    std::vector<uint8_t> data;
    const bool has_voice = std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(),
        [](const Task& t) { return t.source_memo != 0; });
    const bool dated = std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(),
        [](const Task& t) { return t.completed_date != 0; });
    const bool extended = dated || std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(),
        [](const Task& t) { return t.end_date || t.reminded; });
    Put(data, dated ? kCompletedMagic : extended ? kIntervalMagic : (has_voice ? kVoiceMagic : kMagic), 4);
    Put(data, snapshot.revision, 4);
    Put(data, snapshot.tasks.size(), 2);
    for (const Task& task : snapshot.tasks) {
        Put(data, task.id, 4);
        if (extended || has_voice) Put(data, task.source_memo, 4);
        Put(data, task.date, 4);
        Put(data, task.minutes + 1, 2);
        if (extended) {
            Put(data, task.end_date, 4);
            Put(data, task.end_minutes + 1, 2);
        }
        if (dated) Put(data, task.completed_date, 4);
        Put(data, unsigned(task.done) | (unsigned(task.reminded) << 1), 1);
        Put(data, task.title.size(), 1);
        data.insert(data.end(), task.title.begin(), task.title.end());
    }
    Put(data, Checksum(data.data(), data.size()), 4);
    // Keep the last complete generation untouched through any reset or short write.
    const int slot = active_slot == 0 ? 1 : 0;
    constexpr const char* temporary = PLANNER_DIRECTORY "/planner-new.idx";
    FILE* file = fopen(temporary, "wb");
    if (!file) return false;
    bool ok = fwrite(data.data(), 1, data.size(), file) == data.size() &&
              fflush(file) == 0 && fsync(fileno(file)) == 0;
    if (fclose(file) != 0) ok = false;
    // SPIFFS cannot rename over an existing file. Until rename succeeds the
    // current slot (or an empty first-run store) remains authoritative.
    if (ok && remove(kSlots[slot]) != 0 && errno != ENOENT) ok = false;
    if (ok) ok = rename(temporary, kSlots[slot]) == 0;
    if (ok) active_slot = slot;
    else remove(temporary);
    return ok;
}

bool SameReminder(const Task& a, const Task& b) {
    return a.title == b.title && a.date == b.date && a.minutes == b.minutes &&
           a.end_date == b.end_date && a.end_minutes == b.end_minutes;
}

Result Install(Snapshot& next) {
    std::sort(next.tasks.begin(), next.tasks.end(), [](const Task& a, const Task& b) {
        return std::tie(a.date, a.minutes, a.id) < std::tie(b.date, b.minutes, b.id);
    });
    if (!Save(next)) return Result::StorageError;
    current = std::move(next);
    published_revision.store(current.revision);
    return Result::Saved;
}

Result Apply(Operation op, const Task& task, const uint32_t* expected_revision) {
    std::lock_guard<std::mutex> guard(mutex);
    if (!Load()) return Result::StorageError;
    // A lost acknowledgement can repeat a confirmed memo with its old
    // revision. An existing link is already saved, including any later edits.
    if (op == Operation::Add && task.source_memo &&
        std::any_of(current.tasks.begin(), current.tasks.end(), [&](const Task& existing) {
            return existing.source_memo == task.source_memo;
        })) return ValidTask(task) ? Result::Saved : Result::Invalid;
    if (current.revision == std::numeric_limits<uint32_t>::max()) return Result::StorageError;
    if (expected_revision && current.revision != *expected_revision) return Result::Conflict;
    Snapshot next = current;
    ++next.revision;
    if (op == Operation::Add || op == Operation::Edit) {
        if (!ValidTask(task)) return Result::Invalid;
    }
    if (op == Operation::Add) {
        if (next.tasks.size() >= kMaxTasks) return Result::Full;
        next.tasks.push_back(task);
        next.tasks.back().id = next.revision;
        next.tasks.back().reminded = false;
        next.tasks.back().completed_date = task.done ? Today() : 0;
    } else {
        auto it = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) { return t.id == task.id; });
        if (it == next.tasks.end()) return Result::Missing;
        if (op == Operation::Remove) {
            next.tasks.erase(it);
        } else if (op == Operation::Check) {
            if (it->done == task.done) return Result::Saved;
            it->done = task.done;
            it->completed_date = task.done ? Today() : 0;
        } else {
            if (SameReminder(*it, task) && it->done == task.done) return Result::Saved;
            const uint32_t source = it->source_memo;
            const bool reminded = it->reminded && it->date == task.date && it->minutes == task.minutes;
            const int completed = !task.done ? 0 : it->done ? it->completed_date : Today();
            *it = task;
            it->completed_date = completed;
            it->source_memo = source;
            it->reminded = reminded;
        }
    }
    return Install(next);
}
}  // namespace

bool ReadTasks(std::vector<Task>& out, uint32_t* revision) {
    std::lock_guard<std::mutex> guard(mutex);
    if (!Load()) return false;
    out = current.tasks;
    if (revision) *revision = current.revision;
    return true;
}

uint32_t Revision() {
    return published_revision.load();
}

bool SetDone(uint32_t id, bool done) {
    Task task;
    task.id = id;
    task.done = done;
    return Apply(Operation::Check, task, nullptr) == Result::Saved;
}

Result ChangeTask(Operation op, const Task& task, uint32_t expected_revision) {
    return Apply(op, task, &expected_revision);
}

Result AddMemoTasks(uint32_t source_memo, const std::vector<Task>& tasks) {
    if (!source_memo || tasks.empty() || tasks.size() > kMaxMemoTasks ||
        !std::all_of(tasks.begin(), tasks.end(), ValidTask)) return Result::Invalid;
    std::lock_guard lock(mutex);
    if (!Load()) return Result::StorageError;
    if (std::any_of(current.tasks.begin(), current.tasks.end(),
            [source_memo](const Task& t) { return t.source_memo == source_memo; })) return Result::Saved;
    if (current.tasks.size() + tasks.size() > kMaxTasks) return Result::Full;
    if (tasks.size() > UINT32_MAX - current.revision) return Result::StorageError;
    Snapshot next = current;
    for (const auto& task : tasks) {
        auto& added = next.tasks.emplace_back(task);
        added.source_memo = source_memo;
        added.id = ++next.revision;
        added.done = added.reminded = false;
        added.completed_date = 0;
    }
    return Install(next);
}

Result CompleteTasks(const std::vector<Task>& expected) {
    if (expected.empty() || expected.size() > kMaxTasks) return Result::Invalid;
    std::lock_guard lock(mutex);
    if (!Load()) return Result::StorageError;
    Snapshot next = current;
    bool changed = false;
    for (const auto& want : expected) {
        auto it = std::find_if(next.tasks.begin(), next.tasks.end(),
            [&](const Task& t) { return t.id == want.id; });
        if (it == next.tasks.end()) return Result::Missing;
        if (!SameReminder(*it, want)) return Result::Conflict;
        if (!it->done) {
            changed = true;
            it->done = true;
            it->completed_date = Today();
        }
    }
    if (!changed) return Result::Saved;
    if (current.revision == UINT32_MAX) return Result::StorageError;
    ++next.revision;
    return Install(next);
}

Result MaintainCompleted(int today) {
    if (today < 20200101 || !ValidDate(today)) return Result::Invalid;
    std::lock_guard lock(mutex);
    if (!Load()) return Result::StorageError;
    const int cutoff = AddMonths(today, -1);
    const auto expired = [cutoff](const Task& t) {
        return t.done && t.completed_date && t.completed_date < cutoff &&
               !IntersectsDates(t, cutoff, 99991231);
    };
    const auto undated = [](const Task& t) { return t.done && !t.completed_date; };
    if (std::none_of(current.tasks.begin(), current.tasks.end(), [&](const Task& t) {
            return expired(t) || undated(t);
        })) return Result::Saved;
    if (current.revision == UINT32_MAX) return Result::StorageError;
    Snapshot next = current;
    std::erase_if(next.tasks, expired);
    // Older formats never recorded completion. Start their retention on migration.
    for (auto& t : next.tasks)
        if (undated(t)) t.completed_date = today;
    ++next.revision;
    return Install(next);
}

Result MarkReminded(const Task& expected) {
    std::lock_guard lock(mutex);
    if (!Load()) return Result::StorageError;
    auto it = std::find_if(current.tasks.begin(), current.tasks.end(),
        [&](const Task& t) { return t.id == expected.id; });
    if (it == current.tasks.end()) return Result::Missing;
    if (it->done || it->minutes < 0 || !SameReminder(*it, expected)) return Result::Conflict;
    if (it->reminded) return Result::Saved;
    if (current.revision == UINT32_MAX) return Result::StorageError;
    Snapshot next = current;
    next.tasks[it - current.tasks.begin()].reminded = true;
    ++next.revision;
    return Install(next);
}
}  // namespace planner
