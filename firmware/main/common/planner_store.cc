#include "planner.h"
#include "spiffs_writer.h"
#include "sync_policy.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <set>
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
constexpr uint32_t kCloudMagic = 0x354e4c50;      // PLN5 stores routing and durable pending changes.
constexpr uint32_t kLinkedMagic = 0x364e4c50;  // PLN6 adds the independent Outlook binding.
constexpr uint32_t kScopedMagic = 0x374e4c50;  // PLN7: provider identities and versioned resources.
constexpr uint32_t kMigrationMagic = 0x384e4c50; // PLN8 adds explicit migration sides in the cleanup flags.
constexpr uint32_t kUnionMagic = 0x394e4c50; // PLN9 keeps per-side reconciliation flags.
constexpr size_t kMaxKey = 1024;
constexpr size_t kMaxArchived = 512;
constexpr size_t kMaxScopes = 64;
constexpr size_t kMaxBytes =
    19 + 4 * kMaxScopes + 8 * kMaxArchived + kMaxTasks * (57 + kMaxTitleBytes + 4 * kMaxKey);
struct Snapshot {
    uint32_t revision = 0;
    bool official_baseline = false;
    std::vector<uint32_t> reminder_accounts;
    std::vector<uint64_t> archived; // Namespace and remote ID of a completed, locally retired reminder.
    std::vector<Task> tasks;
};

enum class SlotState { Valid, Missing, Damaged, IoError };
bool BySchedule(const Task& a, const Task& b) {
    return std::tie(a.date, a.minutes, a.id) < std::tie(b.date, b.minutes, b.id);
}
using Clock = std::chrono::steady_clock;
// A calendar delete spanning two services needs a fresh completion read from the reminder provider.
std::map<uint32_t, Clock::time_point> confirmed_purges;
std::mutex mutex;
Snapshot current;
std::map<uint32_t, uint32_t> row_changed; // Last user-visible change, bounded by the local task limit.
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
    const bool merging = magic == kUnionMagic;
    const bool migration = merging || magic == kMigrationMagic;
    const bool scoped = migration || magic == kScopedMagic;
    const bool linked = scoped || magic == kLinkedMagic;
    const bool cloud = linked || magic == kCloudMagic;
    const bool dated = cloud || magic == kCompletedMagic;
    const bool interval = dated || magic == kIntervalMagic;
    if (magic != kMagic && magic != kVoiceMagic && !interval) return SlotState::Damaged;
    snapshot.revision = Take(pos, 4);
    if (linked && end-pos < 3) return SlotState::Damaged;
    snapshot.official_baseline = linked && Take(pos,1);
    if (scoped) {
        if (end - pos < 5) return SlotState::Damaged;
        size_t scopes = Take(pos, 1);
        if (scopes > kMaxScopes || end - pos < int(scopes * 4 + 4)) return SlotState::Damaged;
        for (size_t i = 0; i < scopes; ++i)
            snapshot.reminder_accounts.push_back(Take(pos, 4));
        if (end - pos < 4) return SlotState::Damaged;
        const size_t archived = Take(pos, 2);
        if (archived > kMaxArchived || end - pos < int(8 * archived + 2)) return SlotState::Damaged;
        for (size_t i = 0; i < archived; ++i) {
            const auto scope = Take(pos, 4), id = Take(pos, 4);
            snapshot.archived.push_back((uint64_t(scope) << 32) | id);
        }
    }
    const size_t count = Take(pos, 2);
    if (!snapshot.revision || count > kMaxTasks) return SlotState::Damaged;
    snapshot.tasks.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const int fixed_bytes = linked ? 38 : cloud ? 34 : dated ? 26 : interval ? 22 : magic == kVoiceMagic ? 16 : 12;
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
        if (dated) {
            const auto completed = Take(pos, 4);
            if (completed > 99991231 || (completed && !ValidDate(completed))) return SlotState::Damaged;
            task.completed_date = static_cast<int>(completed);
        }
        if (cloud) {
            task.cloud_id = Take(pos, 4);
            const auto delivery = Take(pos, 1), kind = Take(pos, 1), changes = Take(pos, 1),
                       undated = Take(pos, 1);
            if (delivery > unsigned(Delivery::CalendarReceipt) ||
                kind > unsigned(scoped ? ItemKind::Holiday : ItemKind::Calendar) || changes > 15 ||
                undated > 1)
                return SlotState::Damaged;
            task.delivery = Delivery(delivery);
            task.kind = ItemKind(kind);
            task.changes = changes;
            task.undated = undated;
        }
        if (linked) {
            const auto state = Take(pos,1), hidden = Take(pos,1), n = Take(pos,2);
            if (state > unsigned(CalendarLink::Edit) || hidden > 1 || n > kMaxKey || end - pos < int(n) + 2)
                return SlotState::Damaged;
            task.calendar = CalendarLink(state);
            task.outside_calendar = hidden;
            task.event_key.assign(reinterpret_cast<const char*>(pos),n);
            pos += n;
        } else if (cloud && task.kind == ItemKind::Calendar) {
            if (task.delivery == Delivery::CalendarReceipt) {
                task.calendar = CalendarLink::Linked;
                task.outside_calendar = task.changes != 0;
                task.delivery = Delivery::Local;
            } else {
                task.calendar = task.delivery == Delivery::Sending ? CalendarLink::Sending : CalendarLink::Create;
                task.delivery = Delivery::Create;
            }
            task.changes = 0;
        }
        if (scoped) {
            if (end - pos < 21) return SlotState::Damaged;
            task.task_scope = Take(pos, 4);
            task.cal_scope = Take(pos, 4);
            task.origin_id = Take(pos, 4);
            const auto cleanup = Take(pos, 1);
            if (cleanup > (merging ? 63u : migration ? 15u : 3u)) return SlotState::Damaged;
            task.migration_sides = (cleanup >> 2) & 3;
            task.detached_sides = cleanup >> 4;
            task.auto_purge = cleanup & 1;
            task.purge_hold = cleanup & 2;
            for (auto* text : {&task.remote_key, &task.remote_version, &task.event_version}) {
                if (end - pos < 4) return SlotState::Damaged;
                auto n = Take(pos, 2);
                if (n > kMaxKey || end - pos < int(n) + 2) return SlotState::Damaged;
                text->assign(reinterpret_cast<const char*>(pos), n);
                pos += n;
            }
        }
        const unsigned flags = Take(pos, 1);
        const size_t length = Take(pos, 1);
        if (!task.id || task.id > snapshot.revision || date > 99991231 ||
            flags > (interval ? 3u : 1u) || (task.completed_date && !(flags & 1)) ||
            length > size_t(end - pos) || length > kMaxTitleBytes) return SlotState::Damaged;
        task.date = int(date);
        task.done = flags & 1;
        if (task.done) task.completion_order = count - i;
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
        std::sort(current.tasks.begin(), current.tasks.end(), BySchedule);
    } else if (states[0] != SlotState::Missing || states[1] != SlotState::Missing) {
        return false;
    }
    for (const auto& row : current.tasks) row_changed[row.id] = current.revision;
    published_revision.store(current.revision);
    loaded = true;
    return true;
}

bool Save(const Snapshot& snapshot) {
    std::vector<uint8_t> data;
    const bool has_voice = std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(),
        [](const Task& t) { return t.source_memo != 0; });
    const bool merging = std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(), [](const Task& t) { return t.detached_sides != 0; });
    const bool migration = merging || std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(), [](const Task& t) { return t.migration_sides != 0; });
    const bool scoped = migration || !snapshot.reminder_accounts.empty() || !snapshot.archived.empty() ||
                        std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(), [](const Task& t) {
                            return t.purge_hold || t.origin_id || t.task_scope || t.cal_scope ||
                                   t.auto_purge || !t.remote_key.empty() || !t.remote_version.empty() ||
                                   !t.event_version.empty();
                        });
    const bool linked = scoped || snapshot.official_baseline ||
                        std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(),
                                    [](const Task& t) { return t.calendar != CalendarLink::None; });
    const bool cloud = linked || std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(),
                                   [](const Task &t) { return t.delivery != Delivery::Local; });
    const bool dated = cloud || std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(),
                                            [](const Task &t) { return t.completed_date != 0; });
    const bool extended = dated || std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(),
        [](const Task& t) { return t.end_date || t.reminded; });
    Put(data,
        merging ? kUnionMagic : migration ? kMigrationMagic : scoped ? kScopedMagic
        : linked   ? kLinkedMagic
        : cloud    ? kCloudMagic
        : dated    ? kCompletedMagic
        : extended ? kIntervalMagic
                   : (has_voice ? kVoiceMagic : kMagic),
        4);
    Put(data, snapshot.revision, 4);
    if (linked) Put(data,snapshot.official_baseline,1);
    if (scoped) {
        Put(data, snapshot.reminder_accounts.size(), 1);
        for (auto id : snapshot.reminder_accounts)
            Put(data, id, 4);
        Put(data, snapshot.archived.size(), 2);
        for (auto key : snapshot.archived) {
            Put(data, uint32_t(key >> 32), 4);
            Put(data, uint32_t(key), 4);
        }
    }
    Put(data, snapshot.tasks.size(), 2);
    // Record recency in the order of the existing rows. Older firmware can
    // still read the snapshot and no extra flash bytes are needed.
    std::vector<const Task*> ordered;
    ordered.reserve(snapshot.tasks.size());
    for (const auto& task : snapshot.tasks) ordered.push_back(&task);
    std::sort(ordered.begin(), ordered.end(), [](const Task* a, const Task* b) {
        if (a->completion_order != b->completion_order) return a->completion_order > b->completion_order;
        return BySchedule(*a, *b);
    });
    for (const auto* entry : ordered) {
        const auto& task = *entry;
        Put(data, task.id, 4);
        if (extended || has_voice) Put(data, task.source_memo, 4);
        Put(data, task.date, 4);
        Put(data, task.minutes + 1, 2);
        if (extended) {
            Put(data, task.end_date, 4);
            Put(data, task.end_minutes + 1, 2);
        }
        if (dated) Put(data, task.completed_date, 4);
        if (cloud) {
            Put(data, task.cloud_id, 4);
            Put(data, unsigned(task.delivery), 1);
            Put(data, unsigned(task.kind), 1);
            Put(data, task.changes, 1);
            Put(data, task.undated, 1);
        }
        if (linked) {
            if (task.event_key.size() > kMaxKey) return false;
            Put(data,unsigned(task.calendar),1);
            Put(data,task.outside_calendar,1);
            Put(data,task.event_key.size(),2);
            data.insert(data.end(),task.event_key.begin(),task.event_key.end());
        }
        if (scoped) {
            Put(data, task.task_scope, 4);
            Put(data, task.cal_scope, 4);
            Put(data, task.origin_id, 4);
            Put(data, unsigned(task.auto_purge) | (unsigned(task.purge_hold) << 1) | (unsigned(task.migration_sides) << 2) | (unsigned(task.detached_sides) << 4), 1);
            for (const auto* field : {&task.remote_key, &task.remote_version, &task.event_version}) {
                if (field->size() > kMaxKey) return false;
                Put(data, field->size(), 2);
                data.insert(data.end(), field->begin(), field->end());
            }
        }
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
    bool ok = spiffs_io::WriteBlocks(file, data.data(), data.size()) &&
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
    return a.title == b.title && a.undated == b.undated && (a.undated || a.date == b.date) &&
           a.minutes == b.minutes && a.end_date == b.end_date && a.end_minutes == b.end_minutes;
}

Result Install(Snapshot& next) {
    std::sort(next.tasks.begin(), next.tasks.end(), BySchedule);
    // Web clients already carry the snapshot revision. A write can proceed
    // if its own rows have not changed since that snapshot.
    auto stage = [](Delivery d) { return d == Delivery::Edit ? Delivery::Clean : d; };
    std::map<uint32_t, uint32_t> changed;
    for (auto& row : next.tasks) {
        auto old = std::find_if(current.tasks.begin(), current.tasks.end(), [&](const Task& t) { return t.id == row.id; });
        if (!row.done) row.completion_order = 0;
        else if (old != current.tasks.end() && old->done) row.completion_order = old->completion_order;
        else if (!row.completion_order) row.completion_order = next.revision;
        bool same = old != current.tasks.end() && SameReminder(*old, row) && old->done == row.done &&
            old->kind == row.kind && stage(old->delivery) == stage(row.delivery) && old->calendar == row.calendar &&
            old->cloud_id == row.cloud_id && old->task_scope == row.task_scope && old->cal_scope == row.cal_scope &&
            old->event_key == row.event_key && old->remote_key == row.remote_key &&
            old->outside_calendar == row.outside_calendar && old->auto_purge == row.auto_purge;
        changed.emplace(row.id, same ? row_changed.at(row.id) : next.revision);
    }
    if (!Save(next)) return Result::StorageError;
    row_changed.swap(changed);
    current = std::move(next);
    published_revision.store(current.revision);
    return Result::Saved;
}

// Calendar-only rows can always be reprojected from the Outlook snapshot.
bool MakeRoom(Snapshot& snapshot, size_t count = 1) {
    while (snapshot.tasks.size() + count > kMaxTasks) {
        auto it = std::find_if(snapshot.tasks.rbegin(), snapshot.tasks.rend(), [](const Task& t) {
            return !t.cal_scope && (t.kind == ItemKind::Calendar || t.kind == ItemKind::Holiday) &&
                   t.calendar == CalendarLink::Linked && t.delivery == Delivery::Local && !t.cloud_id &&
                   !t.detached_sides && !t.origin_id && !t.source_memo && !t.done && !t.reminded;
        });
        if (it == snapshot.tasks.rend()) return false;
        snapshot.tasks.erase(std::next(it).base());
    }
    return true;
}

void LinkReminder(Task& t) {
    if (t.calendar == CalendarLink::Linked && t.delivery == Delivery::Local &&
        !(t.detached_sides & CopyReminders) && t.migration_sides != CopyCalendar && agenda::reminder_scope != agenda::kNoService) {
        t.task_scope = agenda::reminder_scope.load();
        t.delivery = Delivery::Create;
    }
}

bool SameMigrationDetails(const Task& a, const Task& b) {
    return a.title == b.title && a.undated == b.undated && (a.undated || a.date == b.date) &&
           a.minutes == b.minutes && a.end_date == b.end_date && a.end_minutes == b.end_minutes;
}

// Reattach only an unambiguous business record, without keeping credentials, IDs
// or version history for former providers. Matching itself never queues a cloud write.
bool MatchDetached(Snapshot& snapshot, const std::vector<Task>& incoming, uint32_t scope, uint8_t side) {
    const bool calendar = side == CopyCalendar;
    auto end_day = [](const Task& t) {
        return t.minutes < 0 && !t.end_date ? AddDays(t.date, 1) : t.end_date;
    };
    auto same = [&](const Task& a, const Task& b) {
        if (!calendar) return a.done == b.done && SameMigrationDetails(a, b);
        return a.kind != ItemKind::Holiday && b.kind != ItemKind::Holiday &&
               a.title == b.title && a.date == b.date && a.minutes == b.minutes &&
               end_day(a) == end_day(b) && (a.minutes < 0 || a.end_minutes == b.end_minutes);
    };
    auto lost_receipt = [&](const Task& t) {
        return !calendar && scope != agenda::kNoService && (scope & 0x80000000u) &&
               t.task_scope == scope && t.delivery == Delivery::Sending && !t.cloud_id;
    };
    bool changed = false;
    for (const auto& r : incoming) {
        if (calendar ? r.event_key.empty() : (!r.cloud_id || (r.done && !agenda::push_completed))) continue;
        const auto bound = std::find_if(snapshot.tasks.begin(), snapshot.tasks.end(), [&](const Task& t) {
            return calendar ? t.cal_scope == scope && t.event_key == r.event_key
                            : t.task_scope == scope && t.cloud_id == r.cloud_id;
        });
        auto candidate = snapshot.tasks.end();
        for (auto it = snapshot.tasks.begin(); it != snapshot.tasks.end(); ++it) {
            const bool pending = calendar ? it->calendar == CalendarLink::Create && it->cal_scope == scope
                                          : it->delivery == Delivery::Create && it->task_scope == scope;
            const bool detached = calendar ? it->calendar == CalendarLink::None : it->delivery == Delivery::Local;
            if (!calendar && r.done && !pending) continue;
            if (!(lost_receipt(*it) || ((it->detached_sides & side) && detached) || ((it->migration_sides & side) && pending)) ||
                !same(*it, r)) continue;
            if (candidate != snapshot.tasks.end()) { candidate = snapshot.tasks.end(); break; }
            candidate = it;
        }
        if (candidate == snapshot.tasks.end() ||
            std::count_if(incoming.begin(), incoming.end(), [&](const Task& t) { return same(t, r); }) != 1) continue;
        if (bound != snapshot.tasks.end()) {
            // The user may request migration after this destination has already been downloaded.
            // Keep its stable local ID and cancel a redundant create without disturbing its other link.
            if ((!(candidate->migration_sides & side) && !lost_receipt(*candidate)) || !same(*bound, r) ||
                (calendar ? candidate->calendar != CalendarLink::Create || bound->calendar != CalendarLink::Linked
                          : (!lost_receipt(*candidate) && candidate->delivery != Delivery::Create) || bound->delivery != Delivery::Clean)) continue;
            candidate->origin_id = bound->origin_id ? bound->origin_id : bound->id;
            candidate->migration_sides &= ~side;
            candidate->detached_sides |= side;
            if (calendar) {
                candidate->calendar = CalendarLink::None;
                candidate->cal_scope = agenda::kNoService;
            } else {
                candidate->delivery = Delivery::Local;
                candidate->changes = 0;
                candidate->remote_key.clear();
                candidate->remote_version.clear();
                candidate->task_scope = agenda::kNoService;
            }
            changed = true;
            continue;
        }
        if (calendar) {
            candidate->cal_scope = scope;
            candidate->calendar = CalendarLink::Linked;
            candidate->event_key = r.event_key;
            candidate->event_version = r.event_version;
        } else {
            candidate->task_scope = scope;
            candidate->delivery = Delivery::Clean;
            candidate->cloud_id = r.cloud_id;
            candidate->remote_key = r.remote_key;
            candidate->remote_version = r.remote_version;
            candidate->changes = 0;
        }
        candidate->detached_sides &= ~side;
        changed = true;
    }
    return changed;
}

uint32_t OriginId(const Task& t) { return t.origin_id ? t.origin_id : t.id; }

bool DisplayedInAccount(const Task& row) {
    if (!agenda::Visible(row)) return false;
    if (!row.origin_id) return true;
    auto rank = [](const Task& t) {
        const bool reminder = t.delivery != Delivery::Local && t.task_scope == agenda::reminder_scope;
        const bool calendar = t.calendar != CalendarLink::None && t.cal_scope == agenda::calendar_scope;
        return 2 * int(reminder) + int(calendar);
    };
    return std::none_of(current.tasks.begin(), current.tasks.end(), [&](const Task& other) {
        if (other.id == row.id || OriginId(other) != row.origin_id || !agenda::Visible(other) ||
            !SameMigrationDetails(row, other) || other.outside_calendar || other.auto_purge ||
            other.delivery == Delivery::Remove || other.delivery == Delivery::CalendarReceipt ||
            agenda::Expired(other, Today()))
            return false;
        return rank(other) > rank(row) || (rank(other) == rank(row) && other.id < row.id);
    });
}

Result UpdateTask(Snapshot& next, Operation op, const Task& task) {
    if (op == Operation::Add || op == Operation::Edit) {
        if (!ValidTask(task)) return Result::Invalid;
    }
    if (op == Operation::Add) {
        if (!MakeRoom(next)) return Result::Full;
        next.tasks.push_back(task);
        next.tasks.back().id = next.revision;
        next.tasks.back().reminded = false;
        next.tasks.back().completed_date = task.done ? Today() : 0;
    } else {
        auto it = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) { return t.id == task.id; });
        if (it == next.tasks.end()) return Result::Missing;
        if (it->outside_calendar || it->delivery == Delivery::Remove || it->delivery == Delivery::CalendarReceipt)
            return Result::Missing;
        if (op == Operation::Mirror) {
            if (it->calendar != CalendarLink::None || !it->cloud_id || !NeedsCalendar(*it)) return Result::Invalid;
            it->cal_scope = agenda::calendar_scope.load();
            if (it->migration_sides) it->migration_sides |= CopyCalendar;
            it->calendar = CalendarLink::Create;
            return Result::Saved;
        }
        if (op == Operation::Retry) {
            if (it->delivery != Delivery::Sending || it->cloud_id)
                return Result::Invalid;
            it->delivery = Delivery::Create;
            return Result::Saved;
        }
        if (it->cal_scope && it->cal_scope != agenda::kNoService && it->cal_scope == agenda::calendar_scope &&
            it->calendar == CalendarLink::Linked && (op == Operation::Edit || op == Operation::Remove)) {
            if (it->event_version.empty() || it->event_key.find('#') != std::string::npos)
                return Result::Conflict;
            if (op == Operation::Edit) {
                if (!ValidTask(task) || it->kind != task.kind || task.undated ||
                    (task.minutes >= 0 && !task.end_date))
                    return Result::Invalid;
                it->title = task.title;
                it->date = task.date;
                it->minutes = task.minutes;
                it->end_date = task.end_date;
                it->end_minutes = task.end_minutes;
                it->reminded = false;
                it->calendar = CalendarLink::Edit;
            } else
                it->calendar = CalendarLink::Remove;
            return Result::Saved;
        }
        if (op != Operation::Check &&
            (it->delivery == Delivery::Sending ||
             (it->calendar != CalendarLink::None && it->calendar != CalendarLink::Create)))
            return Result::Conflict;
        if (op == Operation::Remove) {
            if (it->cloud_id)
                it->delivery = Delivery::Remove;
            else
                next.tasks.erase(it);
        } else if (op == Operation::Check) {
            if (it->done == task.done) return Result::Saved;
            if (it->cloud_id) {
                it->changes |= kDoneChanged;
                it->delivery = Delivery::Edit;
            }
            it->purge_hold = false;
            it->done = task.done;
            it->completed_date = task.done ? Today() : 0;
            if (!task.done && it->kind == ItemKind::Todo && it->delivery == Delivery::Local &&
                agenda::reminder_scope != agenda::kNoService) {
                it->task_scope = agenda::reminder_scope;
                it->delivery = Delivery::Create;
                it->migration_sides |= CopyReminders;
            }
        } else {
            if (it->kind != task.kind)
                return Result::Invalid;
            if (agenda::OfficialScope(it->task_scope) && it->cloud_id && it->minutes >= 0 && task.minutes < 0)
                return Result::Invalid;
            if (SameReminder(*it, task) && it->done == task.done) return Result::Saved;
            const uint32_t source = it->source_memo;
            const bool reminded = it->reminded && it->date == task.date && it->minutes == task.minutes;
            const int completed = !task.done ? 0 : it->done ? it->completed_date : Today();
            auto delivery = it->delivery;
            const auto cloud_id = it->cloud_id;
            uint8_t changes = it->changes;
            if (it->cloud_id) {
                if (it->title != task.title) changes |= kTitleChanged;
                if (it->undated != task.undated || (!task.undated && it->date != task.date) ||
                    it->minutes != task.minutes || it->end_date != task.end_date ||
                    it->end_minutes != task.end_minutes)
                    changes |= kScheduleChanged;
                if (it->done != task.done) changes |= kDoneChanged;
                delivery = Delivery::Edit;
            }
            const bool keep_target = it->detached_sides || it->delivery == Delivery::Local ||
                                     it->migration_sides == CopyReminders || it->calendar == CalendarLink::Create;
            const bool rescheduled = it->kind == ItemKind::Calendar && it->calendar == CalendarLink::None &&
                                     agenda::calendar_scope != agenda::kNoService &&
                                     CalendarEnded(*it, Today(), LocalMinute()) && !CalendarEnded(task, Today(), LocalMinute());
            const auto calendar = rescheduled ? CalendarLink::Create : keep_target ? it->calendar : task.calendar;
            const auto old_scope = it->task_scope, old_calendar_scope = it->cal_scope;
            const auto remote = it->remote_key, version = it->remote_version;
            const auto origin = it->origin_id;
            const auto sides = it->migration_sides, merge = it->detached_sides;
            *it = task;
            it->task_scope = old_scope;
            it->cal_scope =
                calendar == CalendarLink::Create && (rescheduled || !keep_target) ? agenda::calendar_scope.load() : old_calendar_scope;
            it->origin_id = origin;
            it->migration_sides = sides;
            it->detached_sides = merge;
            it->remote_key = remote;
            it->remote_version = version;
            it->calendar = calendar;
            it->delivery = delivery;
            it->cloud_id = cloud_id;
            it->changes = changes;
            it->completed_date = completed;
            it->source_memo = source;
            it->reminded = reminded;
        }
    }
    return Result::Saved;
}

bool RowUnchanged(uint32_t id, uint32_t observed) {
    const auto it = row_changed.find(id);
    return observed <= current.revision && it != row_changed.end() && it->second <= observed;
}

Result Apply(Operation op, const Task& task, const uint32_t* expected_revision) {
    std::lock_guard lock(mutex);
    if (!Load() || current.revision == UINT32_MAX) return Result::StorageError;
    if (op == Operation::Add && task.source_memo &&
        std::any_of(current.tasks.begin(), current.tasks.end(), [&](const Task& t) { return t.source_memo == task.source_memo; }))
        return ValidTask(task) ? Result::Saved : Result::Invalid;
    if (expected_revision && current.revision != *expected_revision &&
        (op == Operation::Add || !RowUnchanged(task.id, *expected_revision))) return Result::Conflict;
    Snapshot next = current;
    ++next.revision;
    const auto result = UpdateTask(next, op, task);
    if (result != Result::Saved || next.tasks == current.tasks) return result;
    return Install(next);
}

}  // namespace

bool ReadTasks(std::vector<Task>& out, uint32_t* revision, bool include_missing_receipts) {
    std::lock_guard<std::mutex> guard(mutex);
    if (!Load()) return false;
    out.clear();
    const int today = Today();
    for (const auto &row : current.tasks) {
        const bool needs_review = include_missing_receipts && row.delivery == Delivery::Sending &&
            !row.cloud_id && row.task_scope == agenda::reminder_scope && row.task_scope != agenda::kNoService;
        if ((!needs_review && (!DisplayedInAccount(row) || agenda::Expired(row, today))) || row.auto_purge ||
            row.outside_calendar || row.delivery == Delivery::Remove || row.delivery == Delivery::CalendarReceipt)
            continue;
        auto &visible = out.emplace_back(row);
        if (row.undated && today) visible.date = row.done && row.completed_date ? row.completed_date : today;
    }
    std::stable_sort(out.begin(), out.end(), BySchedule);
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
    if (tasks.size() > UINT32_MAX - current.revision) return Result::StorageError;
    Snapshot next = current;
    if (!MakeRoom(next, tasks.size())) return Result::Full;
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
        if (!agenda::Visible(*it) || it->kind == ItemKind::Holiday || it->auto_purge ||
            it->outside_calendar || it->delivery == Delivery::Remove || it->delivery == Delivery::Sending ||
            !SameReminder(*it, want))
            return Result::Conflict;
        if (!it->done) {
            changed = true;
            if (it->cloud_id) {
                it->changes |= kDoneChanged;
                it->delivery = Delivery::Edit;
            } else if (it->delivery == Delivery::Create && !(it->migration_sides & CopyReminders)) {
                // Consecutive voice commands can complete a new task before its first upload.
                it->changes |= kDoneChanged;
            }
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
    Snapshot next = current;
    const auto undated = [](const Task& t) { return t.done && !t.completed_date; };
    std::erase_if(next.tasks, [&](Task& t) {
        if ((t.calendar != CalendarLink::None && t.calendar != CalendarLink::Linked) || t.auto_purge ||
            (t.delivery != Delivery::Clean && t.delivery != Delivery::Local && !agenda::DeferredMigration(t)) ||
            !agenda::Visible(t) ||
            !agenda::Expired(t, today))
            return false;
        const bool cal = t.calendar == CalendarLink::Linked;
        const bool reminder = t.cloud_id != 0;
        // Both copies must be eligible and both policies must permit removal.
        const bool own = (!cal || t.cal_scope == agenda::calendar_scope) &&
                         (!reminder || t.task_scope == agenda::reminder_scope);
        Task other = t;
        other.kind = t.kind == ItemKind::Calendar ? ItemKind::Todo : ItemKind::Calendar;
        const bool agree = !(cal && reminder) || agenda::Expired(other, today);
        if (own && agree && (cal || reminder) && (!cal || agenda::delete_events) &&
            (!reminder || agenda::delete_reminders)) {
            t.auto_purge = true;
            if (cal)
                t.calendar = CalendarLink::Remove;
            else
                t.delivery = Delivery::Remove;
            return false;
        }
        // Keep a completion marker while the selected calendar still returns this occurrence.
        if (cal && !t.outside_calendar) return false;
        if (t.cloud_id) {
            uint64_t key = (uint64_t(t.task_scope) << 32) | t.cloud_id;
            if (std::find(next.archived.begin(), next.archived.end(), key) == next.archived.end()) {
                if (next.archived.size() >= kMaxArchived) return false;
                next.archived.push_back(key);
            }
        }
        return true;
    });
    if (next.tasks == current.tasks && std::none_of(next.tasks.begin(), next.tasks.end(), undated))
        return Result::Saved;
    if (current.revision == UINT32_MAX) return Result::StorageError;
    // Older formats never recorded completion. Start their retention on migration.
    for (auto& t : next.tasks)
        if (undated(t)) t.completed_date = today;
    ++next.revision;
    return Install(next);
}

bool ReadSyncRows(std::vector<Task> &out) {
    std::lock_guard lock(mutex);
    if (!Load()) return false;
    out = current.tasks;
    return true;
}

bool ReadReminderTasks(std::vector<Task> &out, uint32_t *version) {
    std::lock_guard lock(mutex);
    if (!Load()) return false;
    out.clear();
    for (const auto &task : current.tasks) {
        if (task.kind != ItemKind::Holiday && DisplayedInAccount(task) && !task.auto_purge &&
            !task.outside_calendar && task.delivery != Delivery::Remove && task.minutes >= 0)
            out.push_back(task);
    }
    if (version) *version = current.revision;
    return true;
}

bool UpdateCalendarLink(const Task& expected, CalendarLink state, const std::string& key) {
    std::lock_guard lock(mutex);
    if (!Load() || current.revision == UINT32_MAX || key.size() > kMaxKey) return false;
    Snapshot next = current;
    for (auto& t : next.tasks)
        if (t.id == expected.id && t.calendar == expected.calendar && SameReminder(t, expected)) {
            if (t.calendar == CalendarLink::Edit && state == CalendarLink::Linked && t.cloud_id) {
                t.delivery = Delivery::Edit;
                t.changes |= kDetailsChanged;
            }
            if (t.calendar == CalendarLink::Create && state == CalendarLink::None) {
                t.detached_sides |= CopyCalendar;
                t.cal_scope = agenda::kNoService;
            }
            t.calendar = state;
            t.event_key = key;
            ++next.revision;
            return Install(next) == Result::Saved;
        }
    return false;
}

bool MatchCalendarCopies(const std::vector<Task>& events, uint32_t scope) {
    std::lock_guard lock(mutex);
    if (!Load()) return false;
    Snapshot next = current;
    if (!MatchDetached(next, events, scope, CopyCalendar)) return true;
    if (next.revision == UINT32_MAX) return false;
    ++next.revision;
    return Install(next) == Result::Saved;
}

// A mirror previously uploaded to a reminder account is an independent, real task.
// Disconnect it without sending a deletion. Keep its local ID for outstanding write receipts.
static bool ApplyCalendarRoles(Snapshot& next, const std::vector<Task>& events, uint32_t scope) {
    for (const auto& e : events) {
        if (e.id) continue; // An explicit device draft already owns its two bindings.
        auto row = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) {
            return t.cal_scope == scope && t.calendar == CalendarLink::Linked && t.kind == ItemKind::Calendar &&
                   !t.auto_purge && e.event_key == t.event_key;
        });
        if (row == next.tasks.end()) continue;
        if (e.delivery == Delivery::Create) {
            if (row->delivery != Delivery::Local || agenda::reminder_scope == agenda::kNoService) continue;
            auto separate = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) {
                return t.origin_id == row->id && t.kind == ItemKind::Todo && t.migration_sides == CopyReminders &&
                       t.calendar == CalendarLink::None && t.task_scope == agenda::reminder_scope;
            });
            if (separate != next.tasks.end()) {
                // A previous copy can still have a write in flight or an independent edit.
                // Keep both until the association can be restored without duplicating a remote task.
                if (separate->delivery != Delivery::Clean || separate->auto_purge || !SameMigrationDetails(*separate, e)) {
                    row->detached_sides |= CopyReminders;
                    continue;
                }
                row->detached_sides &= ~CopyReminders;
                row->cloud_id = separate->cloud_id;
                row->remote_key = separate->remote_key;
                row->remote_version = separate->remote_version;
                row->task_scope = separate->task_scope;
                row->delivery = separate->delivery;
                row->done = separate->done;
                row->completed_date = separate->completed_date;
                row->completion_order = separate->completion_order;
                next.tasks.erase(separate);
            } else {
                row->task_scope = agenda::reminder_scope;
                row->detached_sides &= ~CopyReminders;
                if (row->migration_sides) row->migration_sides |= CopyReminders;
                LinkReminder(*row);
            }
            continue;
        }
        if (row->delivery == Delivery::Local || row->delivery == Delivery::Remove ||
            row->delivery == Delivery::CalendarReceipt) continue;
        if (!row->cloud_id && row->delivery == Delivery::Create) {
            row->delivery = Delivery::Local;
            row->migration_sides &= ~CopyReminders;
            row->detached_sides &= ~CopyReminders;
            row->changes = 0;
            continue;
        }
        if (next.tasks.size() >= kMaxTasks || next.revision >= UINT32_MAX - 1) return false;
        Task local = e;
        local.id = ++next.revision;
        local.cal_scope = scope;
        local.task_scope = agenda::reminder_scope.load();
        local.kind = ItemKind::Calendar;
        local.calendar = CalendarLink::Linked;
        local.done = row->done;
        local.completed_date = row->completed_date;
        local.completion_order = row->completion_order;
        local.reminded = row->reminded;
        row->kind = ItemKind::Todo;
        row->origin_id = local.id;
        row->calendar = CalendarLink::None;
        row->cal_scope = agenda::kNoService;
        row->outside_calendar = false;
        row->event_key.clear();
        row->event_version.clear();
        row->migration_sides = CopyReminders;
        next.tasks.push_back(std::move(local));
    }
    return true;
}

// Local IDs never depend on Graph page order. A missing event may simply have moved
// beyond the subscription window. Only an explicitly deleted event queues a cloud delete.
bool ReconcileCalendar(const std::vector<Task>& events, int window_start, uint32_t scope,
                       bool complete_snapshot, bool subscription_roles, const std::function<bool(const std::string&)>& subscribed) {
    std::lock_guard lock(mutex);
    if (!Load() || current.revision == UINT32_MAX) return false;
    Snapshot next = current;
    if (complete_snapshot) MatchDetached(next, events, scope, CopyCalendar);
    if (subscription_roles && !ApplyCalendarRoles(next, events, scope)) return false;
    for (auto& t : next.tasks) {
        if (!complete_snapshot || t.cal_scope != scope || t.calendar != CalendarLink::Linked) continue;
        if (subscribed && !subscribed(t.event_key)) {
            if (t.delivery != Delivery::Local || t.cloud_id) {
                t.calendar = CalendarLink::None;
                t.kind = ItemKind::Todo;
                t.cal_scope = agenda::kNoService;
                t.outside_calendar = false;
                t.event_key.clear(); t.event_version.clear();
                t.migration_sides = CopyReminders;
            } else t.outside_calendar = true;
            continue;
        }
        // Range queries omit completed history. Keep a visible local check
        // for undo until retention or an explicit deletion applies.
        if (t.done && !t.outside_calendar) continue;
        // The Graph window advancing past a due date must not dismiss an overdue task.
        if (window_start && t.kind == ItemKind::Todo && !t.done &&
            (t.end_date ? t.end_date : t.date) < window_start)
            continue;
        // A range-limited calendar query cannot prove that the underlying reminder was deleted.
        if (t.cloud_id) continue;
        t.outside_calendar = true;
    }
    for (const auto& e : events) {
        if (e.event_key.empty() || e.event_key.size() > kMaxKey || !ValidTask(e)) return false;
        auto it = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) {
            return t.cal_scope == scope && t.calendar != CalendarLink::None &&
                   (t.event_key == e.event_key || (e.id && t.id == e.id && t.event_key.empty()));
        });
        if (it == next.tasks.end()) continue;
        if (it->delivery == Delivery::Remove || it->auto_purge || it->calendar == CalendarLink::Edit ||
            it->calendar == CalendarLink::Remove)
            continue;
        if (e.kind == ItemKind::Holiday && (!scope || it->kind == ItemKind::Todo)) {
            it->outside_calendar = true;
            continue;
        }
        Task updated = *it;
        updated.detached_sides &= ~CopyCalendar;
        if (scope && updated.kind != ItemKind::Todo) updated.kind = e.kind;
        updated.calendar = CalendarLink::Linked;
        updated.event_key = e.event_key;
        updated.event_version = e.event_version;
        updated.outside_calendar = false;
        updated.title = e.title;
        updated.date = e.date;
        updated.minutes = e.minutes;
        updated.end_date = e.end_date;
        updated.end_minutes = e.end_minutes;
        if (updated.kind == ItemKind::Todo && updated.minutes < 0 && e.end_date == AddDays(e.date, 1)) {
            updated.end_date = 0;
            updated.end_minutes = -1;
        }
        if (!SameReminder(*it, updated)) {
            if (updated.cloud_id && updated.kind != ItemKind::Holiday) {
                updated.delivery = Delivery::Edit;
                updated.changes |= kDetailsChanged;
            }
            if (updated.date != it->date || updated.minutes != it->minutes) updated.reminded = false;
        }
        if (e.delivery == Delivery::Create && updated.task_scope == agenda::reminder_scope) LinkReminder(updated);
        *it = std::move(updated);
    }
    std::vector<uint32_t> parents;
    if (subscription_roles) {
        for (const auto& t : next.tasks)
            if (t.origin_id && t.migration_sides == CopyReminders) parents.push_back(t.origin_id);
    }
    std::erase_if(next.tasks, [&](Task& t) {
        if (subscription_roles && (t.done || std::find(parents.begin(), parents.end(), t.id) != parents.end()))
            return false;
        if (t.cal_scope != scope || t.calendar != CalendarLink::Linked || !t.outside_calendar) return false;
        return !t.origin_id && !t.cloud_id && t.delivery == Delivery::Local && !t.source_memo;
    });
    for (auto e : events) {
        if (e.kind == ItemKind::Holiday && !scope) continue;
        if (!scope && e.delivery == Delivery::Local && next.tasks.size() >= kMaxTasks - 8) continue;
        if (std::any_of(next.tasks.begin(), next.tasks.end(),
                        [&](const Task& t) { return t.cal_scope == scope && t.event_key == e.event_key; }))
            continue;
        if (next.revision >= UINT32_MAX - 1 || !MakeRoom(next)) return false;
        e.id = ++next.revision;
        e.cal_scope = scope;
        e.task_scope = agenda::reminder_scope.load();
        if (e.task_scope == agenda::kNoService) e.delivery = Delivery::Local;
        e.calendar = CalendarLink::Linked;
        next.tasks.push_back(std::move(e));
    }
    if (next.tasks == current.tasks) return true;
    ++next.revision;
    return Install(next) == Result::Saved;
}

bool CalendarDeleted(const std::string& key, uint32_t scope) {
    std::lock_guard lock(mutex);
    if (key.empty() || !Load() || current.revision == UINT32_MAX) return false;
    Snapshot next = current;
    auto it = std::find_if(next.tasks.begin(), next.tasks.end(),
                           [&](const Task& t) { return t.cal_scope == scope && t.event_key == key; });
    if (it == next.tasks.end()) return true;
    // A calendar edit raced a cloud deletion. Keep the edited draft locally and let the
    // reminder keep its own cloud data. Do not turn the rejected calendar edit into a reminder write.
    if (!it->auto_purge && it->calendar == CalendarLink::Edit && it->cloud_id) {
        if (next.revision >= UINT32_MAX - 1 || next.tasks.size() >= kMaxTasks) return false;
        const auto index = it - next.tasks.begin();
        Task draft;
        draft.id = ++next.revision;
        draft.kind = ItemKind::Calendar;
        draft.title = it->title;
        draft.date = it->date;
        draft.minutes = it->minutes;
        draft.end_date = it->end_date;
        draft.end_minutes = it->end_minutes;
        draft.done = it->done;
        draft.completed_date = it->completed_date;
        draft.completion_order = it->completion_order;
        draft.reminded = it->reminded;
        draft.task_scope = draft.cal_scope = agenda::kNoService;
        next.tasks.push_back(std::move(draft));
        it = next.tasks.begin() + index;
    }
    confirmed_purges.erase(it->id);
    if (!it->auto_purge && (it->cloud_id || it->delivery != Delivery::Local ||
                            it->calendar == CalendarLink::Edit)) {
        if (it->cloud_id || it->delivery != Delivery::Local) it->kind = ItemKind::Todo;
        it->detached_sides &= ~CopyCalendar;
        it->event_version.clear();
        it->cal_scope = agenda::kNoService;
        it->calendar = CalendarLink::None;
        it->event_key.clear();
        it->outside_calendar = false;
    } else if (it->cloud_id || it->delivery == Delivery::Sending) {
        it->calendar = CalendarLink::None;
        it->event_key.clear();
        it->outside_calendar = true;
        it->delivery = Delivery::Remove;
    } else
        next.tasks.erase(it);
    ++next.revision;
    return Install(next) == Result::Saved;
}

bool CheckCalendarEvent(const Task& event, bool done, uint32_t expected_revision, int completed_on) {
    if (event.event_key.empty() || event.kind != ItemKind::Calendar || !ValidTask(event)) return false;
    std::lock_guard lock(mutex);
    if (!Load() || current.revision == UINT32_MAX) return false;
    Snapshot next = current;
    if (expected_revision && expected_revision != next.revision) return false;
    auto it = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) {
        return t.cal_scope == event.cal_scope && t.event_key == event.event_key;
    });
    if (it == next.tasks.end()) {
        if (!MakeRoom(next)) return false;
        next.tasks.push_back(event);
        it = std::prev(next.tasks.end());
        it->id = next.revision + 1;
        it->calendar = CalendarLink::Linked;
        it->task_scope = agenda::reminder_scope.load();
    }
    if (it->outside_calendar || it->delivery == Delivery::Remove) return false;
    if (it->done == done) return true;
    it->done = done;
    it->completed_date = done ? (ValidDate(completed_on) ? completed_on : Today()) : 0;
    if (event.delivery == Delivery::Create) LinkReminder(*it);
    if (it->cloud_id) {
        it->delivery = Delivery::Edit;
        it->changes |= kDoneChanged;
    }
    ++next.revision;
    return Install(next) == Result::Saved;
}

bool CalendarPurgeReady(const Task& expected) {
    if (!expected.auto_purge || !expected.cloud_id) return true;
    std::lock_guard lock(mutex);
    auto proof = confirmed_purges.find(expected.id);
    return proof != confirmed_purges.end() && Clock::now() - proof->second < std::chrono::minutes(2) &&
           expected.task_scope == agenda::reminder_scope && expected.done && agenda::delete_reminders &&
           agenda::delete_events;
}
bool CancelPurge(const Task& expected) {
    std::lock_guard lock(mutex);
    if (!Load() || current.revision == UINT32_MAX) return false;
    Snapshot next = current;
    auto it = std::find(next.tasks.begin(), next.tasks.end(), expected);
    if (it == next.tasks.end() || !it->auto_purge) return false;
    confirmed_purges.erase(it->id);
    it->auto_purge = false;
    it->purge_hold = true;
    if (it->calendar == CalendarLink::Remove) it->calendar = CalendarLink::Linked;
    if (it->delivery == Delivery::Remove) it->delivery = Delivery::Clean;
    ++next.revision;
    return Install(next) == Result::Saved;
}
bool HiddenCalendar(const std::string& key) {
    std::lock_guard lock(mutex);
    if (!Load()) return true;
    const int today = Today();
    return std::any_of(current.tasks.begin(), current.tasks.end(), [&](const Task& t) {
        return !t.cal_scope && t.event_key == key && (t.auto_purge || agenda::Expired(t, today));
    });
}

namespace {
uint8_t ExistingSides(const Task& t) {
    if (t.migration_sides) return t.migration_sides | t.detached_sides;
    // Before cloud routing, timed intervals had no stored kind.
    const bool local_interval =
        t.task_scope != agenda::kNoService && t.delivery == Delivery::Local && t.calendar == CalendarLink::None && t.end_date;
    const bool reminder = t.kind == ItemKind::Todo || t.delivery != Delivery::Local;
    const bool calendar =
        !t.undated && (t.minutes < 0 || t.end_date) &&
        (t.kind == ItemKind::Calendar || t.calendar != CalendarLink::None || local_interval ||
         (t.task_scope == agenda::kNoService && !t.detached_sides && !t.done && NeedsCalendar(t)));
    return t.detached_sides | (reminder ? CopyReminders : 0) | (calendar ? CopyCalendar : 0);
}

uint8_t DestinationSides(const Task& t) {
    return ((t.delivery != Delivery::Local && t.task_scope == agenda::reminder_scope) ? CopyReminders : 0) |
           ((t.calendar != CalendarLink::None && t.cal_scope == agenda::calendar_scope) ? CopyCalendar : 0);
}
} // namespace

bool ResetProviderBindings(uint8_t sides) {
    if (!sides) return true;
    std::lock_guard lock(mutex);
    if (!Load()) return false;
    Snapshot next = current;
    if (sides & CopyReminders) {
        next.official_baseline = false;
        next.reminder_accounts.clear();
        next.archived.clear();
    }
    for (auto& t : next.tasks) {
        const bool reminder = (sides & CopyReminders) && t.delivery != Delivery::Local;
        const bool calendar = (sides & CopyCalendar) && t.calendar != CalendarLink::None;
        if (!reminder && (sides & CopyReminders) && t.calendar != CalendarLink::None)
            t.task_scope = agenda::kNoService;
        if (!calendar && (sides & CopyCalendar) && t.delivery != Delivery::Local)
            t.cal_scope = agenda::kNoService;
        if (!reminder && !calendar) continue;
        if (t.auto_purge) {
            if (t.calendar == CalendarLink::Remove) t.calendar = CalendarLink::Linked;
            if (t.delivery == Delivery::Remove) t.delivery = Delivery::Clean;
            t.auto_purge = false;
            t.purge_hold = true;
        }
        if (reminder) {
            t.detached_sides |= CopyReminders;
            t.task_scope = agenda::kNoService;
            t.delivery = Delivery::Local;
            t.cloud_id = t.changes = 0;
            t.remote_key.clear();
            t.remote_version.clear();
        }
        if (calendar) {
            t.detached_sides |= CopyCalendar;
            t.cal_scope = agenda::kNoService;
            t.calendar = CalendarLink::None;
            t.event_key.clear();
            t.event_version.clear();
            t.outside_calendar = false;
        }
        t.migration_sides &= ~sides;
        if (!t.cloud_id && t.calendar == CalendarLink::None) t.purge_hold = false;
    }
    if (sides & CopyCalendar)
        std::erase_if(next.tasks, [](const Task& t) {
            return t.kind == ItemKind::Holiday && t.calendar == CalendarLink::None && !t.cloud_id;
        });
    confirmed_purges.clear();
    if (next.tasks != current.tasks || next.archived != current.archived ||
        next.reminder_accounts != current.reminder_accounts || next.official_baseline != current.official_baseline) {
        if (next.revision == UINT32_MAX) return false;
        ++next.revision;
        if (Install(next) != Result::Saved) return false;
    }
    // Falling back to either on-disk slot must never resurrect an old account's queued operations.
    return active_slot < 0 || Save(current);
}

Result CopyExisting(bool reminders, bool events, MigrationCounts& queued) {
    queued = {};
    if ((reminders && agenda::reminder_scope == agenda::kNoService) ||
        (events && agenda::calendar_scope == agenda::kNoService)) return Result::Invalid;
    if (!reminders && !events) return Result::Saved;
    const uint8_t selected = (reminders ? CopyReminders : 0) | (events ? CopyCalendar : 0);
    std::lock_guard lock(mutex);
    if (!Load() || current.revision == UINT32_MAX) return Result::StorageError;
    Snapshot next = current;
    const int today = Today();
    const int minute = LocalMinute();
    MigrationCounts added;
    for (const auto& source : current.tasks) {
        if ((source.kind != ItemKind::Todo && source.kind != ItemKind::Calendar) || source.outside_calendar ||
            source.auto_purge || source.purge_hold || agenda::Expired(source, today) ||
            source.delivery == Delivery::Remove || source.delivery == Delivery::Sending ||
            source.delivery == Delivery::CalendarReceipt || source.calendar == CalendarLink::Sending ||
            source.calendar == CalendarLink::Remove || source.calendar == CalendarLink::Edit)
            continue;
        uint8_t needed = selected & ExistingSides(source);
        if (source.done && !agenda::push_completed) needed &= ~CopyReminders;
        if (!agenda::push_ended && CalendarEnded(source, today, minute)) needed &= ~CopyCalendar;
        if (source.undated || (source.minutes >= 0 && !source.end_date)) needed &= ~CopyCalendar;
        if (!needed) continue;
        const auto origin = OriginId(source);
        for (const auto& t : next.tasks)
            if (OriginId(t) == origin) needed &= ~DestinationSides(t);
        if (!needed) continue;

        // Extend the same copy when a second destination is selected later. Never
        // replace a binding to an old account or propagate a write to an unselected side.
        auto target = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) {
            if (OriginId(t) != origin || t.outside_calendar || t.auto_purge || t.purge_hold) return false;
            if ((needed & CopyCalendar) && t.calendar != CalendarLink::None) return false;
            if ((needed & CopyReminders) && t.delivery != Delivery::Local) return false;
            if ((t.detached_sides & needed) && t.id == source.id) return true;
            if (t.calendar == CalendarLink::None && t.delivery == Delivery::Local) return t.id == source.id;
            if (!SameMigrationDetails(t, source) || ((needed & CopyReminders) && t.done != source.done))
                return false;
            const uint8_t existing = DestinationSides(t);
            return existing && (t.migration_sides == existing || (selected & existing));
        });
        auto source_row = std::find_if(next.tasks.begin(), next.tasks.end(),
                                       [&](const Task& t) { return t.id == source.id; });
        source_row->origin_id = origin;
        if (target == next.tasks.end()) {
            if (next.tasks.size() >= kMaxTasks) return Result::Full;
            if (next.revision >= UINT32_MAX - 1) return Result::StorageError;
            auto& copy = next.tasks.emplace_back();
            copy.id = ++next.revision;
            copy.title = source.title;
            copy.date = source.date;
            copy.minutes = source.minutes;
            copy.end_date = source.end_date;
            copy.end_minutes = source.end_minutes;
            copy.undated = source.undated;
            copy.done = source.done;
            copy.completed_date = source.completed_date;
            copy.completion_order = source.completion_order;
            copy.reminded = source.reminded;
            target = std::prev(next.tasks.end());
        }
        // An offline interval may enter each service on a different boot.
        // Retain the other eligible side when reusing the only local row.
        if (target->id == source.id && source.delivery == Delivery::Local && source.calendar == CalendarLink::None)
            target->detached_sides |= ExistingSides(source) & ~needed;
        target->origin_id = origin;
        target->migration_sides = DestinationSides(*target) | needed;
        if (needed & CopyReminders) {
            target->task_scope = agenda::reminder_scope;
            target->delivery = Delivery::Create;
            ++added.reminders;
        }
        if (needed & CopyCalendar) {
            target->cal_scope = agenda::calendar_scope;
            target->calendar = CalendarLink::Create;
            ++added.events;
        }
        if (target->migration_sides == CopyReminders)
            target->kind = ItemKind::Todo;
        else
            target->kind = target->migration_sides == CopyCalendar ? ItemKind::Calendar : source.kind;
    }
    if (!added.reminders && !added.events) return Result::Saved;
    ++next.revision;
    const auto result = Install(next);
    if (result == Result::Saved) queued = added;
    return result;
}

bool MemoRecorded(uint32_t memo) {
    std::lock_guard lock(mutex);
    return memo && Load() && std::any_of(current.tasks.begin(), current.tasks.end(), [memo](const Task &t) {
               return t.source_memo == memo;
           });
}

bool DidaStartPoint(const Task& pending, const Task& copy) {
    if (!pending.end_date || pending.undated || copy.undated || copy.end_date) return false;
    return copy.date == pending.date && copy.minutes == pending.minutes;
}

bool DidaDueOnly(const Task& pending, const Task& copy) {
    if (!pending.end_date || pending.undated || copy.undated || copy.end_date) return false;
    const bool all_day = pending.minutes < 0;
    return copy.date == (all_day ? AddDays(pending.end_date, -1) : pending.end_date) &&
           copy.minutes == (all_day ? -1 : pending.end_minutes);
}

bool DidaCollapsed(const Task& pending, const Task& copy) {
    return DidaStartPoint(pending, copy) || DidaDueOnly(pending, copy);
}

bool ResendSchedule(const Task& expected, const std::string& version) {
    std::lock_guard lock(mutex);
    if (!Load() || current.revision == UINT32_MAX) return false;
    Snapshot next = current;
    auto it = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) { return t.id == expected.id; });
    if (it == next.tasks.end() || it->delivery != Delivery::Clean || !it->cloud_id) return false;
    Task compare = *it;
    compare.reminded = expected.reminded;
    if (compare != expected) return false;
    // Only the schedule is claimed: the import keeps the local interval and
    // still takes a title or completion changed on the service since then.
    it->delivery = Delivery::Edit;
    it->changes = kScheduleChanged;
    if (!version.empty()) it->remote_version = version;
    ++next.revision;
    return Install(next) == Result::Saved;
}

bool CanAttachDidaReceipt(const Task& pending, const Task& copy) {
    if (pending.task_scope == agenda::kNoService || !(pending.task_scope & 0x80000000u) ||
        pending.task_scope != agenda::reminder_scope || copy.task_scope != pending.task_scope ||
        pending.delivery != Delivery::Sending || pending.cloud_id || copy.delivery != Delivery::Clean ||
        !copy.cloud_id || copy.remote_key.empty() || copy.calendar != CalendarLink::None ||
        copy.source_memo || copy.origin_id || copy.detached_sides || copy.auto_purge ||
        pending.title != copy.title || (!pending.done && copy.done)) return false;
    if (SameMigrationDetails(pending, copy)) return true;
    return DidaCollapsed(pending, copy);
}

// Both IDs name local records. Keep the original row (including voice/calendar
// links) and adopt only a verified reminder-only copy. No provider write.
static Result AttachCopy(Snapshot& next, uint32_t pending_id, uint32_t local_copy_id) {
    auto find = [&](uint32_t id) {
        return std::find_if(next.tasks.begin(), next.tasks.end(), [=](const Task& t) { return t.id == id; });
    };
    auto pending = find(pending_id), copy = find(local_copy_id);
    if (pending == next.tasks.end() || copy == next.tasks.end()) return Result::Missing;
    if (!CanAttachDidaReceipt(*pending, *copy)) return Result::Conflict;
    pending->changes = 0;
    if (pending->done != copy->done) pending->changes |= kDoneChanged;
    if (!SameMigrationDetails(*pending, *copy)) pending->changes |= kScheduleChanged;
    pending->cloud_id = copy->cloud_id;
    pending->remote_key = copy->remote_key;
    pending->remote_version = copy->remote_version;
    pending->delivery = pending->changes ? Delivery::Edit : Delivery::Clean;
    pending->detached_sides &= ~CopyReminders;
    next.tasks.erase(copy);
    return Result::Saved;
}

Result ApplyTaskBatch(const std::vector<TaskAction>& actions, uint32_t observed_revision, uint32_t& conflict_id) {
    std::lock_guard lock(mutex);
    conflict_id = 0;
    if (!Load() || current.revision == UINT32_MAX) return Result::StorageError;
    if (actions.empty() || actions.size() > kMaxTasks) return Result::Invalid;
    Snapshot next = current;
    ++next.revision;
    std::set<uint32_t> touched;
    for (const auto& a : actions) {
        conflict_id = a.id;
        if (a.op != Operation::Check && a.op != Operation::Remove && a.op != Operation::Retry) return Result::Invalid;
        if (!a.id || !touched.insert(a.id).second || (a.copy && (a.op != Operation::Retry || !touched.insert(a.copy).second)))
            return Result::Conflict;
        const auto seen = a.seen ? a.seen : observed_revision;
        if (!RowUnchanged(a.id, seen) || (a.copy && !RowUnchanged(a.copy, seen)))
            return Result::Conflict;
        const auto row = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) { return t.id == a.id; });
        if (row == next.tasks.end() || !agenda::Visible(*row) || row->outside_calendar || row->auto_purge)
            return Result::Conflict;
        if (a.op == Operation::Retry && row->task_scope != agenda::reminder_scope) return Result::Conflict;
        if (a.op == Operation::Remove && row->calendar == CalendarLink::Linked) return Result::Conflict;
        if (a.op == Operation::Retry && !a.copy && std::any_of(current.tasks.begin(), current.tasks.end(),
                [&](const Task& t) { return CanAttachDidaReceipt(*row, t); })) return Result::Conflict;
        Task input;
        input.id = a.id;
        input.done = a.done;
        const auto result = a.copy ? AttachCopy(next, a.id, a.copy) : UpdateTask(next, a.op, input);
        if (result != Result::Saved) return result;
    }
    conflict_id = 0;
    return next.tasks == current.tasks ? Result::Saved : Install(next);
}

Result AttachReminderReceipt(uint32_t id, uint32_t copy, uint32_t revision) {
    if (!copy) return Result::Invalid;
    uint32_t conflict;
    return ApplyTaskBatch({{Operation::Retry, id, copy}}, revision, conflict);
}

bool StoreSyncResult(const Task& expected, Delivery state, uint32_t cloud_id, const std::string& key,
                     const std::string& version) {
    std::lock_guard lock(mutex);
    if (!Load() || current.revision == UINT32_MAX) return false;
    Snapshot next = current;
    auto it =
        std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task &t) { return t.id == expected.id; });
    if (it == next.tasks.end()) return false;
    Task compare = *it;
    compare.reminded = expected.reminded; // Reminder playback can finish during a network request.
    if (compare != expected) return false;
    if (state == Delivery::Remove) {
        next.tasks.erase(it);
    } else {
        if (!key.empty()) it->remote_key = key;
        if (!version.empty()) it->remote_version = version;
        it->cloud_id = cloud_id;
        it->delivery = state;
        if (cloud_id && state == Delivery::Clean) it->detached_sides &= ~CopyReminders;
        // Creating the remote ID does not acknowledge local edits such as a spoken completion.
        if (state != Delivery::Sending) it->changes = state == Delivery::Edit ? kDetailsChanged | kDoneChanged : 0;
    }
    ++next.revision;
    return Install(next) == Result::Saved;
}

bool ResetOfficialBaseline() {
    std::lock_guard lock(mutex);
    if (!Load()) return false;
    if (!current.official_baseline) return true;
    if (current.revision == UINT32_MAX) return false;
    Snapshot next = current;
    next.official_baseline = false;
    ++next.revision;
    return Install(next) == Result::Saved;
}

// Apply a complete, validated, device-scoped download in one generation.
bool ImportOfficial(const std::vector<Task>& rows, int today, uint32_t scope, bool mirror_new,
                    bool complete_snapshot) {
    std::lock_guard lock(mutex);
    if (!Load() || !ValidDate(today)) return false;
    Snapshot next = current;
    const bool initialized =
        scope ? std::find(current.reminder_accounts.begin(), current.reminder_accounts.end(), scope) !=
                    current.reminder_accounts.end()
              : current.official_baseline;
    if (!scope)
        next.official_baseline = true;
    else if (!initialized) {
        next.reminder_accounts.assign(1, scope);
    }

    if (complete_snapshot) MatchDetached(next, rows, scope, CopyReminders);
    // Preserve offline edits when the bound task was deleted in the cloud.
    for (auto& t : next.tasks) {
        if (!complete_snapshot || t.task_scope != scope || !t.cloud_id ||
            t.delivery != Delivery::Edit)
            continue;
        if (std::any_of(rows.begin(), rows.end(), [&](const Task& r) { return r.cloud_id == t.cloud_id; }))
            continue;
        t.detached_sides &= ~CopyReminders;
        t.delivery = Delivery::Local;
        t.cloud_id = 0;
        t.task_scope = agenda::kNoService;
        t.changes = 0;
        t.remote_key.clear();
        t.remote_version.clear();
    }
    std::erase_if(next.tasks, [&](const Task& t) {
        return complete_snapshot && t.task_scope == scope && t.calendar == CalendarLink::None &&
               t.delivery == Delivery::Clean && t.cloud_id &&
               std::none_of(rows.begin(), rows.end(),
                            [&](const Task& r) { return r.cloud_id == t.cloud_id; });
    });
    for (auto& t : next.tasks) {
        if (!t.auto_purge && complete_snapshot && t.task_scope == scope && t.calendar != CalendarLink::None &&
            t.delivery == Delivery::Clean && t.cloud_id &&
            std::none_of(rows.begin(), rows.end(), [&](const Task& r) { return t.cloud_id == r.cloud_id; })) {
            t.cloud_id = 0;
            t.task_scope = agenda::kNoService; // A later subscription refresh must not recreate a deleted reminder.
            t.delivery = Delivery::Local;
            t.remote_key.clear();
            t.remote_version.clear();
        }
    }
    for (auto& t : next.tasks) {
        if (t.task_scope != scope || !t.auto_purge || t.calendar != CalendarLink::Remove || !t.cloud_id)
            continue;
        auto r = std::find_if(rows.begin(), rows.end(), [&](const Task& remote) {
            return t.cloud_id == remote.cloud_id && t.remote_key == remote.remote_key;
        });
        if (r != rows.end() && (!(scope & 0x80000000u) || !t.remote_version.empty()) && r->done && r->title == t.title && r->minutes == t.minutes &&
            r->undated == t.undated && (t.undated || t.date == r->date) &&
            (agenda::OfficialScope(scope) || (r->end_date == t.end_date && r->end_minutes == t.end_minutes)) &&
            (t.remote_version.empty() || r->remote_version == t.remote_version)) {
            confirmed_purges[t.id] = Clock::now();
        } else {
            confirmed_purges.erase(t.id);
            t.auto_purge = false;
            t.purge_hold = true;
            t.calendar = CalendarLink::Linked;
            if (r != rows.end()) {
                t.done = r->done;
                t.completed_date = r->done ? t.completed_date : 0;
            }
        }
    }
    for (const auto& remote : rows) {
        if (!remote.cloud_id || !ValidTask(remote)) return false;
        auto token = (uint64_t(scope) << 32) | remote.cloud_id;
        auto archived = std::find(next.archived.begin(), next.archived.end(), token);
        const bool reopened = archived != next.archived.end();
        if (reopened) {
            if (remote.done) continue;
            next.archived.erase(archived);
        }
        auto it = std::find_if(next.tasks.begin(), next.tasks.end(), [&](const Task& t) {
            return t.task_scope == scope && t.cloud_id == remote.cloud_id;
        });
        if (it != next.tasks.end() && it->delivery != Delivery::Clean && it->delivery != Delivery::Edit)
            continue;
        if (it != next.tasks.end() && !it->remote_key.empty() && it->remote_key != remote.remote_key)
            return false;
        Task value = remote;
        value.task_scope = scope;
        value.cal_scope = agenda::calendar_scope.load();
        value.delivery = Delivery::Clean;
        if (it != next.tasks.end()) {
            it->detached_sides &= ~CopyReminders;
            value.detached_sides = it->detached_sides;
            if (it->calendar != CalendarLink::None) {
                if (it->delivery == Delivery::Clean) it->remote_version = remote.remote_version;
                const bool locally_checked = (it->changes & kDoneChanged) != 0;
                if (!locally_checked) {
                    if (!it->done || !it->completed_date || !remote.done)
                        it->completed_date = remote.completed_date;
                    it->done = remote.done;
                }
                // Outlook owns the linked title and interval. The official side owns completion.
                if (it->calendar == CalendarLink::Linked && !it->outside_calendar) {
                    if (it->title != remote.title) it->changes |= kTitleChanged;
                    if (it->date != remote.date || remote.undated ||
                        (it->minutes >= 0 && it->minutes != remote.minutes))
                        it->changes |= kScheduleChanged;
                    if (it->changes) it->delivery = Delivery::Edit;
                }
                continue;
            }
            value.kind = it->kind; // A reminder service has no field for the original local item type.
            value.cal_scope = it->cal_scope;
            if (it->delivery == Delivery::Edit) value.remote_version = it->remote_version;
            if (!(it->detached_sides & CopyCalendar) && it->migration_sides != CopyReminders && !it->done && !value.done && !NeedsCalendar(*it) && NeedsCalendar(value) &&
                it->delivery == Delivery::Clean) {
                value.calendar = CalendarLink::Create;
                value.cal_scope = agenda::calendar_scope;
            }
            value.purge_hold = it->purge_hold && value.done;
            value.origin_id = it->origin_id;
            value.migration_sides = it->migration_sides;
            value.id = it->id;
            value.source_memo = it->source_memo;
            if (it->delivery == Delivery::Edit) {
                value.delivery = it->delivery;
                value.changes = it->changes;
                if (it->changes & kTitleMask) value.title = it->title;
                if (it->changes & kScheduleMask) {
                    value.undated = it->undated;
                    value.date = it->date;
                    value.minutes = it->minutes;
                    value.end_date = it->end_date;
                    value.end_minutes = it->end_minutes;
                }
                if (it->changes & kDoneChanged) {
                    value.done = it->done;
                    value.completed_date = it->completed_date;
                }
            }
            if (it->undated && value.undated) value.date = it->date;
            value.reminded = it->reminded && SameReminder(*it, value);
            if (it->done && value.done && it->completed_date) value.completed_date = it->completed_date;
            if (it->done && value.done) value.completion_order = it->completion_order;
            *it = std::move(value);
        } else {
            // Closed history is not a new binding. A subsequent reopen arrives as an active task.
            if (value.done || agenda::Expired(value, today)) continue;
            if (next.revision == UINT32_MAX || !MakeRoom(next)) return false;
            if (!reopened && mirror_new && initialized && !value.done && NeedsCalendar(value))
                value.calendar = CalendarLink::Create;
            value.id = ++next.revision;
            next.tasks.push_back(std::move(value));
        }
    }
    if (next.reminder_accounts == current.reminder_accounts &&
        next.official_baseline == current.official_baseline && next.archived == current.archived &&
        next.tasks == current.tasks)
        return true;
    if (next.revision == UINT32_MAX) return false;
    ++next.revision;
    return Install(next) == Result::Saved;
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
