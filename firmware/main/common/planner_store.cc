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
constexpr size_t kMaxBytes = 16 + kMaxTasks * (16 + kMaxTitleBytes);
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
    if (magic != kMagic && magic != kVoiceMagic) return SlotState::Damaged;
    snapshot.revision = Take(pos, 4);
    const size_t count = Take(pos, 2);
    if (!snapshot.revision || count > kMaxTasks) return SlotState::Damaged;
    snapshot.tasks.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        if (end - pos < (magic == kVoiceMagic ? 16 : 12)) return SlotState::Damaged;
        Task task;
        task.id = Take(pos, 4);
        if (magic == kVoiceMagic) task.source_memo = Take(pos, 4);
        const uint32_t date = Take(pos, 4);
        task.minutes = int(Take(pos, 2)) - 1;
        const unsigned done = Take(pos, 1);
        const size_t length = Take(pos, 1);
        if (!task.id || task.id > snapshot.revision || date > 99991231 || done > 1 ||
            length > size_t(end - pos) || length > kMaxTitleBytes) return SlotState::Damaged;
        task.date = int(date);
        task.done = done;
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
    Put(data, has_voice ? kVoiceMagic : kMagic, 4);
    Put(data, snapshot.revision, 4);
    Put(data, snapshot.tasks.size(), 2);
    for (const Task& task : snapshot.tasks) {
        Put(data, task.id, 4);
        if (has_voice) Put(data, task.source_memo, 4);
        Put(data, task.date, 4);
        Put(data, task.minutes + 1, 2);
        Put(data, task.done, 1);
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
    } else {
        auto it = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) { return t.id == task.id; });
        if (it == next.tasks.end()) return Result::Missing;
        if (op == Operation::Remove) {
            next.tasks.erase(it);
        } else if (op == Operation::Check) {
            if (it->done == task.done) return Result::Saved;
            it->done = task.done;
        } else {
            if (it->title == task.title && it->date == task.date && it->minutes == task.minutes &&
                it->done == task.done) return Result::Saved;
            const uint32_t source = it->source_memo;
            *it = task;
            it->source_memo = source;
        }
    }
    std::sort(next.tasks.begin(), next.tasks.end(), [](const Task& a, const Task& b) {
        return std::tie(a.date, a.minutes, a.id) < std::tie(b.date, b.minutes, b.id);
    });
    if (!Save(next)) return Result::StorageError;
    current = std::move(next);
    published_revision.store(current.revision);
    return Result::Saved;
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
}  // namespace planner
