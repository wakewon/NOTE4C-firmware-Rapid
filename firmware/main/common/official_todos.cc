#include "official_todos.h"
#include "sync_policy.h"
#include <cJSON.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>

namespace official {
namespace {
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
using planner::Delivery;
using planner::Task;
const cJSON *Field(const cJSON *o, const char *k) { return cJSON_GetObjectItemCaseSensitive(o, k); }
std::string Text(const cJSON *o, const char *k) {
    auto *v = Field(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}
Json Result(const Response &response) {
    Json obj(cJSON_ParseWithOpts(response.body.c_str(), nullptr, true), cJSON_Delete);
    const auto *code = Field(obj.get(), "code");
    if (response.status < 200 || response.status >= 300 || !cJSON_IsNumber(code) || code->valuedouble != 0)
        obj.reset();
    return obj;
}
bool SameDevice(std::string a, std::string b) {
    auto lower = [](unsigned char c) { return std::tolower(c); };
    std::transform(a.begin(), a.end(), a.begin(), lower);
    std::transform(b.begin(), b.end(), b.begin(), lower);
    return !a.empty() && a == b;
}
bool Date(const std::string &s, int &day) {
    int y, m, d;
    if (s.size() != 10 || s[4] != '-' || s[7] != '-' || sscanf(s.c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3)
        return false;
    day = y * 10000 + m * 100 + d;
    return planner::ValidDate(day);
}
constexpr std::string_view kLegacySpanPrefix = "[NOTE4C] ";
std::string LastSpanLine(const std::string& description) {
    auto line = description.substr(description.find_last_of('\n') + 1);
    if (line.starts_with(kLegacySpanPrefix)) line.erase(0, kLegacySpanPrefix.size());
    return line;
}
} // namespace
void ReadSpan(const std::string& description, Task& t) {
    const auto span = LastSpanLine(description);
    int y, m, d, h, minute, ey, em, ed, eh, end_min, n = 0, first, last;
    if (sscanf(span.c_str(), "%4d-%2d-%2d %2d:%2d – %4d-%2d-%2d %2d:%2d%n", &y, &m, &d, &h, &minute, &ey, &em,
               &ed, &eh, &end_min, &n) == 10 &&
        static_cast<size_t>(n) == span.size() && !t.undated && y * 10000 + m * 100 + d == t.date &&
        h * 60 + minute == t.minutes && eh >= 0 && eh < 24 && end_min >= 0 && end_min < 60) {
        last = ey * 10000 + em * 100 + ed;
        if (planner::ValidDate(last) && std::pair(last, eh * 60 + end_min) > std::pair(t.date, t.minutes)) {
            t.end_date = last;
            t.end_minutes = eh * 60 + end_min;
        }
    } else {
        if (sscanf(span.c_str(), "全天 %4d-%2d-%2d – %4d-%2d-%2d%n", &y, &m, &d, &ey, &em, &ed, &n) == 6 &&
            static_cast<size_t>(n) == span.size())
            first = ey * 10000 + em * 100 + ed;
        else if (sscanf(span.c_str(), "全天 %4d-%2d-%2d – %8d%n", &y, &m, &d, &first, &n) != 4 ||
                 static_cast<size_t>(n) != span.size())
            return;
        if (!t.undated && t.minutes < 0 && y * 10000 + m * 100 + d == t.date && planner::ValidDate(first) &&
            first >= t.date && (last = planner::AddDays(first, 1)) != 0) {
            t.end_date = last;
            t.end_minutes = 0;
        }
    }
}
std::string WithSpan(std::string description, const Task* previous, const Task& t, bool append) {
    if (previous) {
        // Replace only a recognized schedule for the previously observed start.
        auto parsed = *previous;
        parsed.end_date = 0;
        ReadSpan(description, parsed);
        char single[48];
        snprintf(single, sizeof(single), "[NOTE4C] 全天 %04d-%02d-%02d", parsed.date / 10000,
                 parsed.date / 100 % 100, parsed.date % 100);
        const auto start = description.find_last_of('\n') + 1;
        if (parsed.end_date || description.substr(start) == single)
            description.erase(start ? start - 1 : 0);
    }
    char span[96]{};
    if (append && t.end_date && t.minutes >= 0)
        snprintf(span, sizeof(span), "%04d-%02d-%02d %02d:%02d – %04d-%02d-%02d %02d:%02d", t.date / 10000,
                 t.date / 100 % 100, t.date % 100, t.minutes / 60, t.minutes % 60, t.end_date / 10000,
                 t.end_date / 100 % 100, t.end_date % 100, t.end_minutes / 60, t.end_minutes % 60);
    else if (append && t.end_date && t.end_date > planner::AddDays(t.date, 1)) {
        const int last = planner::AddDays(t.end_date, -1);
        snprintf(span, sizeof(span), "全天 %04d-%02d-%02d – %04d-%02d-%02d", t.date / 10000, t.date / 100 % 100,
                 t.date % 100, last / 10000, last / 100 % 100, last % 100);
    }
    if (*span) {
        if (!description.empty()) description += '\n';
        description += span;
    }
    return description;
}
namespace {
// Zectrix has no conditional update. Keep a local fingerprint for each independently editable field.
std::string Fingerprint(std::string_view value) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : value) h = (h ^ c) * 1099511628211ULL;
    char hex[17];
    snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
    return hex;
}
// The text std::to_string(double) gives under C++26 (P2587): plain
// std::to_chars, the shortest digits that read back as the same double, fixed
// or scientific whichever is shorter (fixed on a tie). Remote versions saved
// by earlier firmware hash that text, so it must not change, but to_chars
// itself linked ~120 KB of Ryu tables for this one field. newlib's correctly
// rounded %e and strtod find the same digits.
std::string ExactInteger(double a) {
    int binary_exp = 0;
    const uint64_t mantissa = static_cast<uint64_t>(std::ldexp(std::frexp(a, &binary_exp), 53));
    int shift = binary_exp - 53;
    if (shift <= 0) return std::to_string(mantissa >> -shift);
    // Beyond 2^53 newlib's %.0f pads the shortest digits with zeros where
    // to_chars prints the exact value. Only values under 10^23 (2^77) get
    // here: three 32-bit limbs, most significant first.
    uint32_t limb[3] = {0, static_cast<uint32_t>(mantissa >> 32), static_cast<uint32_t>(mantissa)};
    for (; shift > 0; --shift) {
        limb[0] = limb[0] << 1 | limb[1] >> 31;
        limb[1] = limb[1] << 1 | limb[2] >> 31;
        limb[2] <<= 1;
    }
    std::string reversed;
    while (limb[0] || limb[1] || limb[2]) {
        uint64_t remainder = 0;
        for (auto& l : limb) {
            const uint64_t current = remainder << 32 | l;
            l = static_cast<uint32_t>(current / 10);
            remainder = current % 10;
        }
        reversed += static_cast<char>('0' + remainder);
    }
    return {reversed.rbegin(), reversed.rend()};
}
std::string ShortestDouble(double v) {
    if (std::isnan(v)) return std::signbit(v) ? "-nan" : "nan";
    if (std::isinf(v)) return v < 0 ? "-inf" : "inf";
    if (v == 0) return std::signbit(v) ? "-0" : "0";
    const double a = std::fabs(v);
    int binary_exp = 0;
    // Below a power of two the doubles are twice as dense, so the nearest
    // decimal can miss while the next one up still reads back as `a`.
    const bool power_of_two = std::frexp(a, &binary_exp) == 0.5;
    char sci[40];
    for (int precision = 0; precision <= 17; ++precision) {
        snprintf(sci, sizeof(sci), "%.*e", precision, a);
        if (strtod(sci, nullptr) == a) break;
        if (!power_of_two) continue;
        char up[40];
        char* e = strchr(sci, 'e');
        int exp = atoi(e + 1);
        memcpy(up, sci, e - sci);
        char* d = up + (e - sci) - 1;
        for (;; --d) {
            if (*d == '.') continue;
            if (*d != '9') { ++*d; break; }
            *d = '0';
            if (d == up) { *d = '1'; ++exp; break; }
        }
        snprintf(up + (e - sci), sizeof(up) - (e - sci), "e%d", exp);
        if (strtod(up, nullptr) == a) {
            strcpy(sci, up);
            break;
        }
    }
    const char* e = strchr(sci, 'e');
    std::string digits;
    for (const char* c = sci; c < e; ++c)
        if (*c != '.') digits += *c;
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
    const int exp = atoi(e + 1);
    char exponent[16];
    snprintf(exponent, sizeof(exponent), "e%c%02d", exp < 0 ? '-' : '+', std::abs(exp));
    std::string scientific = digits.substr(0, 1);
    if (digits.size() > 1) scientific += "." + digits.substr(1);
    scientific += exponent;
    std::string fixed;
    if (exp < 0) {
        fixed = "0." + std::string(-exp - 1, '0') + digits;
    } else if (digits.size() <= static_cast<size_t>(exp) + 1) {
        // An integer of exp + 1 digits; work out the exact ones only where
        // they could be shorter than the scientific form.
        fixed = static_cast<size_t>(exp) + 1 <= scientific.size() ? ExactInteger(a) : std::string(exp + 1, '0');
    } else {
        fixed = digits.substr(0, exp + 1) + "." + digits.substr(exp + 1);
    }
    return (v < 0 ? "-" : "") + (fixed.size() <= scientific.size() ? fixed : scientific);
}
bool Parse(const cJSON *row, int today, Task &t) {
    const auto *id = Field(row, "id");
    const auto *done = Field(row, "completed");
    if (!cJSON_IsNumber(id) || !(id->valuedouble >= 1 && id->valuedouble <= UINT32_MAX) ||
        uint32_t(id->valuedouble) != id->valuedouble || !cJSON_IsBool(done))
        return false;
    t.cloud_id = uint32_t(id->valuedouble);
    if (!cJSON_IsString(Field(row, "title"))) return false;
    t.title = planner::DisplayTitle(Text(row, "title"));
    t.done = cJSON_IsTrue(done);
    for (const auto* key : {"dueDate", "dueTime"}) {
        const auto* v = Field(row,key);
        if (v && !cJSON_IsNull(v) && !cJSON_IsString(v)) return false;
    }
    auto date = Text(row, "dueDate"), time = Text(row, "dueTime");
    t.undated = date.empty();
    t.date = today;
    if (!date.empty() && !Date(date, t.date)) return false;
    if (!time.empty() && !t.undated) {
        int h, m;
        if ((time.size() != 5 && !(time.size() == 8 && time.substr(5) == ":00")) || time[2] != ':' ||
            sscanf(time.c_str(), "%2d:%2d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59)
            return false;
        t.minutes = h * 60 + m;
    }
    if (t.done) {
        t.completed_date = today;
        auto *update = Field(row, "updateDate");
        if (cJSON_IsNumber(update)) {
            double epoch = update->valuedouble;
            if (epoch > 1000000000000.) epoch /= 1000.;
            if (epoch >= 1577836800 && epoch < 4102444800.) {
                const time_t ts = static_cast<time_t>(epoch);
                struct tm local{};
                if (localtime_r(&ts, &local))
                    t.completed_date = std::min(today, (local.tm_year + 1900) * 10000 +
                                                           (local.tm_mon + 1) * 100 + local.tm_mday);
            }
        }
        if (t.undated) t.date = t.completed_date;
    }
    ReadSpan(Text(row, "description"), t);
    const auto* updated = Field(row, "updateDate");
    const auto stamp = cJSON_IsNumber(updated) ? ShortestDouble(updated->valuedouble) : Text(row, "updateDate");
    t.remote_version = Fingerprint(Text(row, "title")) + Fingerprint(date + "|" + time + "|" +
                       std::to_string(t.end_date) + "|" + std::to_string(t.end_minutes)) +
                       (t.done ? "1" : "0") + Fingerprint(stamp + "|" + Text(row, "description"));
    t.delivery = Delivery::Clean;
    return planner::ValidTask(t);
}
std::string Payload(const Task& t, const std::string& device, const std::string& title, bool schedule = true,
                    std::string description = {}, const Task* previous = nullptr, std::string_view receipt = {}) {
    Json o(cJSON_CreateObject(), cJSON_Delete);
    char date[24], time[24];
    snprintf(date, sizeof(date), "%04d-%02d-%02d", t.date / 10000, t.date / 100 % 100, t.date % 100);
    snprintf(time, sizeof(time), "%02d:%02d", t.minutes / 60, t.minutes % 60);
    if (!o || (!title.empty() && !cJSON_AddStringToObject(o.get(), "title", title.c_str())) ||
        (!device.empty() && !cJSON_AddStringToObject(o.get(), "deviceId", device.c_str())) ||
        (schedule && !cJSON_AddStringToObject(o.get(), "dueDate", t.undated ? "" : date)) ||
        (schedule && !(t.minutes < 0 ? cJSON_AddNullToObject(o.get(), "dueTime")
                                     : cJSON_AddStringToObject(o.get(), "dueTime", time))))
        return {};
    const auto original = description;
    if (!receipt.empty() && description.starts_with(receipt) &&
        (description.size() == receipt.size() || description[receipt.size()] == '\n'))
        description.erase(0, receipt.size() + (description.size() > receipt.size()));
    if (schedule) description = WithSpan(std::move(description), previous, t);
    if (!device.empty() && !receipt.empty()) {
        if (!description.empty()) description.insert(0, "\n");
        description.insert(0, receipt);
    }
    if (description != original && !cJSON_AddStringToObject(o.get(), "description", description.c_str()))
        return {};
    std::unique_ptr<char, decltype(&cJSON_free)> s(cJSON_PrintUnformatted(o.get()), cJSON_free);
    return s ? s.get() : "";
}
} // namespace
std::string JobId(const std::string &installation, uint32_t id) {
    std::string prefix;
    for (char c : installation)
        if (std::isxdigit(static_cast<unsigned char>(c))) prefix += std::tolower(c);
    if (prefix.size() != 32) return {};
    char suffix[9];
    snprintf(suffix, sizeof(suffix), "%08lx", static_cast<unsigned long>(id));
    return prefix.substr(0, 24) + suffix;
}

bool Synchronize(const std::string &device, const std::string &installation, int today, const Request &req,
                 std::string &message) {
    message = "官方待办读取失败";
    if (!planner::ValidDate(today) || device.empty() || JobId(installation, 1).empty()) return false;
    auto devices = Result(req("GET", "/devices", {}));
    auto *list = Field(devices.get(), "data");
    bool owned = false;
    if (cJSON_IsArray(list))
        for (auto *r = list->child; r; r = r->next)
            owned |= SameDevice(Text(r, "deviceId"), device);
    if (!owned) {
        message = "请核对官方待办密钥和设备 ID";
        return false;
    }
    std::string encoded = device;
    for (size_t i = 0; (i = encoded.find(':', i)) != encoded.npos; i += 3)
        encoded.replace(i, 1, "%3A");
    auto snapshot = Result(req("GET", "/todos?deviceId=" + encoded, {}));
    list = Field(snapshot.get(), "data");
    if (!cJSON_IsArray(list)) return false;
    const auto scope = agenda::reminder_scope.load();
    if (!agenda::OfficialScope(scope)) return false;
    std::vector<Task> local, remote;
    if (!planner::ReadSyncRows(local)) return false;
    std::erase_if(local, [&](const Task& t) { return t.task_scope != scope; });
    std::map<uint32_t, std::string_view> descriptions;
    for (auto *r = list->child; r; r = r->next) {
        Task t;
        if (!SameDevice(Text(r, "deviceId"), device) || !Parse(r, today, t) ||
            std::any_of(remote.begin(), remote.end(),
                        [&](const Task &v) { return v.cloud_id == t.cloud_id; })) {
            message = "官方列表数据不完整，已保留缓存";
            return false;
        }
        if (const auto* note = Field(r, "description"); cJSON_IsString(note))
            descriptions.emplace(t.cloud_id, note->valuestring);
        remote.push_back(std::move(t));
    }
    // The service assigns IDs. Keep a temporary receipt in the description until the ID
    // is durable. Recognize the previous firmware's staged title on interrupted creates.
    auto marker = [&](const Task& t) { return "[NOTE4C-" + JobId(installation, t.id) + "]"; };
    auto has_receipt = [&](const Task& row, const std::string& receipt) {
        const auto it = descriptions.find(row.cloud_id);
        if (it == descriptions.end()) return false;
        const auto note = it->second;
        return note.substr(0, note.find('\n')) == receipt;
    };
    auto matches = [&](const Task& row, const std::string& receipt) {
        return row.title == receipt || has_receipt(row, receipt);
    };
    for (const auto& pending : local) {
        if (pending.cloud_id || (pending.delivery != Delivery::Sending && pending.delivery != Delivery::Create &&
                                 pending.delivery != Delivery::Remove)) continue;
        const auto receipt = marker(pending);
        if (std::count_if(remote.begin(), remote.end(),
                          [&](const Task& r) { return matches(r, receipt); }) > 1) {
            message = "多条待办有相同创建回执，请核对官方列表";
            return false;
        }
    }
    auto visible = remote;
    std::erase_if(visible, [&](const Task& t) {
        return std::any_of(local.begin(), local.end(), [&](const Task& l) {
            return (l.delivery == Delivery::Sending || l.delivery == Delivery::Create ||
                    (l.delivery == Delivery::Remove && !l.cloud_id)) &&
                   matches(t, marker(l));
        });
    });
    if (!planner::ImportOfficial(visible, today, scope)) {
        message = "官方待办缓存已满或无法写入";
        return false;
    }
    if (!planner::ReadSyncRows(local)) return false;
    std::erase_if(local, [&](const Task& t) { return t.task_scope != scope; });
    // The service can retain a previous dueTime after accepting an all-day update.
    // Report that discrepancy without queuing endless writes or a local alarm.
    bool retained_time = std::any_of(local.begin(), local.end(), [&](const Task& t) {
        return t.calendar == planner::CalendarLink::Linked && !t.outside_calendar && t.minutes < 0 &&
               t.cloud_id &&
               std::any_of(
                   remote.begin(), remote.end(),
                   [&](const Task& r) { return t.cloud_id == r.cloud_id && r.minutes >= 0; });
    });
    int writes = 0;
    bool ambiguous = false, missing = false;
    for (auto t : local) {
        if (t.delivery == Delivery::Local || t.delivery == Delivery::Clean || agenda::DeferredMigration(t)) continue;
        if (writes >= 4) {
            message = "官方待办继续同步";
            return true;
        }
        if (t.auto_purge && !agenda::PurgeAllowed(t, today)) {
            planner::CancelPurge(t);
            continue;
        }
        const auto tag = marker(t);
        if (t.delivery == Delivery::Create || t.delivery == Delivery::Sending) {
            auto it =
                std::find_if(remote.begin(), remote.end(), [&](const Task& r) { return matches(r, tag); });
            uint32_t id = 0;
            if (it != remote.end())
                id = it->cloud_id;
            else if (t.delivery == Delivery::Sending) {
                ambiguous = true;
                continue;
            } else {
                const auto payload = Payload(t, device, t.title, true, {}, nullptr, tag);
                if (payload.empty() || !planner::StoreSyncResult(t, Delivery::Sending)) return false;
                t.delivery = Delivery::Sending;
                auto reply = req("POST", "/todos", payload);
                auto saved = Result(reply);
                Task created;
                auto* row = Field(saved.get(), "data");
                if (!SameDevice(Text(row, "deviceId"), device) || !Parse(row, today, created) ||
                    created.title != t.title) {
                    message = "创建结果待核对";
                    return false;
                }
                id = created.cloud_id;
            }
            if (!planner::StoreSyncResult(t, Delivery::Edit, id)) return false;
            if (it == remote.end()) {
                // Re-read the stored note before removing the receipt, preserving edits made elsewhere.
                ++writes;
                continue;
            }
            t.cloud_id = id;
            t.delivery = Delivery::Edit;
            t.changes = planner::kDetailsChanged | planner::kDoneChanged;
        }
        auto found = std::find_if(remote.begin(), remote.end(),
                                  [&](const Task& r) { return r.cloud_id == t.cloud_id; });
        // A delete can race the first POST. Its durable marker identifies the companion.
        if (t.delivery == Delivery::Remove && !t.cloud_id)
            found = std::find_if(remote.begin(), remote.end(), [&](const Task& r) { return matches(r, tag); });
        const auto path = "/todos/" + std::to_string(found == remote.end() ? t.cloud_id : found->cloud_id);
        if (t.delivery == Delivery::Remove) {
            if (found != remote.end() &&
                ((t.auto_purge && !found->done) ||
                 (t.cloud_id && (found->done != t.done || found->title != t.title || found->minutes != t.minutes ||
                   t.undated != found->undated || (!t.undated && found->date != t.date) ||
                   (!t.remote_version.empty() && found->remote_version != t.remote_version))))) {
                if (t.auto_purge) planner::CancelPurge(t);
                else if (!planner::StoreSyncResult(t, Delivery::Clean, t.cloud_id, {}, found->remote_version)) return false;
                message = "删除前云端待办已变化，已保留";
                return false;
            }
            if (found != remote.end() && !Result(req("DELETE", path, {}))) return false;
            if (!planner::StoreSyncResult(t, Delivery::Remove)) return false;
        } else if (t.delivery == Delivery::Edit) {
            if (found == remote.end()) {
                missing = true;
                continue;
            }
            const bool rename = (t.changes & planner::kTitleMask) && t.title != found->title;
            const bool schedule = (t.changes & planner::kScheduleMask) &&
                                  (t.undated != found->undated || (!t.undated && t.date != found->date) ||
                                   t.minutes != found->minutes);
            const bool write_span = (t.calendar != planner::CalendarLink::None ||
                                     t.end_date != found->end_date || t.end_minutes != found->end_minutes) &&
                                    (t.changes & planner::kScheduleMask);
            if (t.remote_version.size() == found->remote_version.size() && t.remote_version.size() >= 32 &&
                ((rename && t.remote_version.compare(0, 16, found->remote_version, 0, 16) != 0) ||
                 ((schedule || (write_span && (t.end_date != found->end_date || t.end_minutes != found->end_minutes))) &&
                  t.remote_version.compare(16, 16, found->remote_version, 16, 16) != 0))) {
                message = "两端修改了同一字段，已保留两端待办";
                return false;
            }
            const bool details = rename || schedule || write_span || has_receipt(*found, tag);
            if (details) {
                const auto note = descriptions.find(t.cloud_id);
                auto body = Payload(t, {}, rename ? t.title : "", schedule || write_span,
                                    note == descriptions.end() ? "" : std::string(note->second), &*found, tag);
                if (body.empty() || !Result(req("PUT", path, body))) return false;
            }
            const bool toggle = (t.changes & planner::kDoneChanged) && t.done != found->done;
            if (toggle && !Result(req("PUT", path + "/complete", {}))) return false;
            auto version = found->remote_version;
            if (details || toggle) {
                auto verified = Result(req("GET", "/todos?deviceId=" + encoded, {}));
                const auto* items = Field(verified.get(), "data");
                if (!cJSON_IsArray(items)) return false;
                version.clear();
                for (auto* item = items->child; item; item = item->next) {
                    const auto* id = Field(item, "id");
                    if (!cJSON_IsNumber(id) || id->valuedouble != t.cloud_id) continue;
                    Task stored;
                    if (!SameDevice(Text(item, "deviceId"), device) || !Parse(item, today, stored)) return false;
                    version = stored.remote_version;
                    break;
                }
                if (version.empty()) return false;
            }
            if (!planner::StoreSyncResult(t, Delivery::Clean, t.cloud_id, {}, version)) return false;
        }
        ++writes;
    }
    message = missing         ? "云端待办已删除，请移除本地记录"
              : ambiguous     ? "创建结果待核对，请在网页处理"
              : retained_time ? "已同步，官方仍保留原时刻"
                              : "官方待办已同步";
    return true;
}
} // namespace official
