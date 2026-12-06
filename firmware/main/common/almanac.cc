#include "almanac.h"
#include "planner.h"
#include <cJSON.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <unistd.h>
#include <dirent.h>
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#else
#define RTC_DATA_ATTR
#endif
#ifndef ALMANAC_DIRECTORY
#define ALMANAC_DIRECTORY "/spiffs"
#endif

namespace almanac {
namespace {
constexpr const char* months[] = {"",     "正月", "二月", "三月", "四月",   "五月",  "六月",
                                  "七月", "八月", "九月", "十月", "十一月", "十二月"};
constexpr const char* days[] = {"",     "初一", "初二", "初三", "初四", "初五", "初六", "初七",
                                "初八", "初九", "初十", "十一", "十二", "十三", "十四", "十五",
                                "十六", "十七", "十八", "十九", "二十", "廿一", "廿二", "廿三",
                                "廿四", "廿五", "廿六", "廿七", "廿八", "廿九", "三十"};
constexpr const char* terms[] = {"",     "小寒", "大寒", "立春", "雨水", "惊蛰", "春分", "清明", "谷雨",
                                 "立夏", "小满", "芒种", "夏至", "小暑", "大暑", "立秋", "处暑", "白露",
                                 "秋分", "寒露", "霜降", "立冬", "小雪", "大雪", "冬至"};
constexpr const char* original_terms[] = {
    "",     "小寒", "大寒", "立春", "雨水", "驚蟄", "春分", "清明", "穀雨", "立夏", "小滿", "芒種", "夏至",
    "小暑", "大暑", "立秋", "處暑", "白露", "秋分", "寒露", "霜降", "立冬", "小雪", "大雪", "冬至"};
constexpr const char* holidays[] = {"",       "元旦",   "春节",   "清明节",         "劳动节",
                                    "端午节", "中秋节", "国庆节", "中秋节、国庆节", "国庆节、中秋节",
                                    "假期"};
template <size_t N>
int Index(const char* const (&names)[N], const std::string& value) {
    for (size_t i = 1; i < N; ++i)
        if (value == names[i]) return i;
    return 0;
}
int Slot(int date) { return date / 100 % 100 * 32 + date % 100; }
struct PublishedYear {
    int year;
    Day months[12][31];
};
constexpr PublishedYear bundled[] = {
#include "assets/almanac/annual.inc"
};
const PublishedYear* BundledYear(int year) {
    for (const auto& edition : bundled)
        if (edition.year == year) return &edition;
    return nullptr;
}
struct Year {
    uint32_t version = 0;
    int year = 0;
    uint32_t checked = 0;
    uint8_t lunar = 0, holidays = 0;
    Table rows{};
};
struct File {
    Year year{};
    uint32_t crc = 0;
};
uint32_t Sum(const Year& data) {
    uint32_t crc = 2166136261u;
    for (size_t i = 0; i < sizeof(data); ++i)
        crc = (crc ^ reinterpret_cast<const uint8_t*>(&data)[i]) * 16777619u;
    return crc;
}
std::string Path(int year, int slot) {
    return std::string(ALMANAC_DIRECTORY) + "/dates-" + std::to_string(year) + (slot ? "-b.dat" : "-a.dat");
}
std::mutex mutex;
std::map<int, Year> memory;
std::atomic<uint32_t> revision{0};
RTC_DATA_ATTR int64_t next_check = 0;
Year& Load(int year) {
    if (!memory.contains(year)) {
        if (memory.size() >= 4) memory.erase(memory.begin());
        Year& state = memory[year];
        state.year = year;
        for (int slot : {0, 1}) {
            FILE* f = fopen(Path(year, slot).c_str(), "rb");
            if (!f) continue;
            File disk{};
            bool ok = fread(&disk, 1, sizeof(disk), f) == sizeof(disk) && fgetc(f) == EOF;
            fclose(f);
            if (ok && disk.crc == Sum(disk.year) && disk.year.year == year &&
                disk.year.version > state.version)
                state = disk.year;
        }
    }
    return memory.at(year);
}
bool Save(Year& next) {
    ++next.version;
    File data{};
    data.year = next;
    data.crc = Sum(data.year);
    FILE* f = fopen(Path(next.year, next.version % 2).c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(&data, 1, sizeof(data), f) == sizeof(data) && !fflush(f) && !fsync(fileno(f));
    if (fclose(f) || !ok) return false;
    std::lock_guard lock(mutex);
    auto& previous = memory[next.year];
    // The monthly re-download parses the same tables again and has to persist
    // its timestamp, but only new rows are news to a page. Bumping the
    // revision on every save repainted a planner on glass in full colour once
    // a month for nothing.
    const bool rows_changed = previous.lunar != next.lunar || previous.holidays != next.holidays ||
                              memcmp(previous.rows.data(), next.rows.data(), sizeof(next.rows)) != 0;
    previous = next;
    if (rows_changed) ++revision;
    return true;
}
}  // namespace

bool ParseLunar(int year, const std::string& response, Table& rows) {
    Table next = rows;
    int expected = year * 10000 + 101, first_month = 0, current = 0, count = 0, term_count = 0;
    size_t pos = 0;
    const auto prefix = std::to_string(year) + "年";
    while (pos < response.size()) {
        auto end = response.find('\n', pos);
        auto line = response.substr(pos, end == response.npos ? response.npos : end - pos);
        pos = end == response.npos ? response.size() : end + 1;
        if (!line.starts_with(prefix)) continue;
        char lunar[32]{}, week[32]{}, term[32]{};
        int y, m, d;
        int n = sscanf(line.c_str(), "%d年%d月%d日 %31s %31s %31s", &y, &m, &d, lunar, week, term);
        int date = expected;
        if (n < 5 || y != year || y * 10000 + m * 100 + d != date || !planner::ValidDate(date)) return false;
        std::string l = lunar;
        bool leap = l.starts_with("閏") || l.starts_with("闰");
        int month = Index(months, leap ? l.substr(3) : l);
        int day = month ? 1 : Index(days, l);
        if (!day) return false;
        if (month) {
            current = month + (leap ? 16 : 0);
            if (!first_month) first_month = leap ? month : (month + 10) % 12 + 1;
        }
        int t = Index(original_terms, term);
        if (!t) t = Index(terms, term);
        if (n == 6 && !t) return false;
        if (t && t != ++term_count) return false;
        auto& r = next[Slot(date)];
        r.month = current;
        r.day = day;
        r.term = t;
        ++count;
        expected = planner::AddDays(date, 1);
    }
    if (!first_month || term_count != 24 || expected != (year + 1) * 10000 + 101 || count < 365) return false;
    for (auto& r : next)
        if (r.day && !r.month) r.month = first_month;
    rows = next;
    return true;
}
bool ParseHolidays(int year, const std::string& response, Table& rows) {
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_ParseWithOpts(response.c_str(), nullptr, true),
                                                         cJSON_Delete);
    auto y = cJSON_GetObjectItemCaseSensitive(root.get(), "year");
    auto list = cJSON_GetObjectItemCaseSensitive(root.get(), "days");
    if (!cJSON_IsNumber(y) || y->valuedouble != year || !cJSON_IsArray(list) || !list->child) return false;
    Table next = rows;
    for (auto& r : next) r.leave = 0;
    for (auto row = list->child; row; row = row->next) {
        auto name = cJSON_GetObjectItemCaseSensitive(row, "name"),
             date = cJSON_GetObjectItemCaseSensitive(row, "date"),
             off = cJSON_GetObjectItemCaseSensitive(row, "isOffDay");
        int a, b, c;
        if (!cJSON_IsString(name) || !cJSON_IsString(date) || !cJSON_IsBool(off) ||
            strlen(date->valuestring) != 10 || sscanf(date->valuestring, "%4d-%2d-%2d", &a, &b, &c) != 3)
            return false;
        if (a != year) continue;
        int key = a * 10000 + b * 100 + c;
        if (!planner::ValidDate(key)) return false;
        int id = Index(holidays, name->valuestring);
        next[Slot(key)].leave = (id ? id : 10) + (cJSON_IsTrue(off) ? 0 : 16);
    }
    rows = next;
    return true;
}
Info Lookup(int date) {
    if (!planner::ValidDate(date)) return {};
    std::lock_guard lock(mutex);
    const auto& year = Load(date / 10000);
    auto d = year.rows[Slot(date)];
    const auto* edition = BundledYear(year.year);
    if (edition) {
        const auto& base = edition->months[date / 100 % 100 - 1][date % 100 - 1];
        if (!year.lunar) {
            d.month = base.month;
            d.day = base.day;
            d.term = base.term;
        }
        if (!year.holidays) d.leave = base.leave;
    }
    Info info;
    info.published_terms = year.lunar || edition;
    if (d.day) info.lunar = std::string(d.month > 16 ? "闰" : "") + months[d.month % 16] + days[d.day];
    if (d.term) info.term = terms[d.term];
    if (d.leave) info.leave = std::string(holidays[d.leave % 16]) + (d.leave > 16 ? " · 班" : " · 休");
    return info;
}
uint32_t Revision() { return revision.load(); }
bool HasBundledYear(int year) { return BundledYear(year) != nullptr; }
unsigned Coverage(int year) {
    if (year < 2020 || year > 2100) return 0;
    std::lock_guard lock(mutex);
    const auto& state = Load(year);
    return state.lunar | (state.holidays << 1);
}
bool Due(int year) {
    if (year < 2020 || year > 2100) return false;
    auto now = time(nullptr);
    std::lock_guard lock(mutex);
    if (next_check > now && next_check - now <= 86400) return false;
    for (int y : {year, year + 1}) {
        const auto& s = Load(y);
        if (((!s.lunar || !s.holidays) && !HasBundledYear(y)) || now - s.checked >= 30 * 86400) return true;
    }
    next_check = now + 86400;
    return false;
}
void PruneYears(int year) {
    std::lock_guard lock(mutex);
    DIR* dir = opendir(ALMANAC_DIRECTORY);
    if (!dir) return;
    while (auto* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.size() != 16 || !name.starts_with("dates-") ||
            (name.substr(10) != "-a.dat" && name.substr(10) != "-b.dat"))
            continue;
        const auto digits = name.substr(6, 4);
        if (digits.find_first_not_of("0123456789") != digits.npos) continue;
        const int file_year = atoi(digits.c_str());
        if (file_year != year && file_year != year + 1)
            remove((std::string(ALMANAC_DIRECTORY) + "/" + name).c_str());
    }
    closedir(dir);
}
void Refresh(int year, const std::function<std::string(const std::string&)>& get) {
    {
        std::lock_guard lock(mutex);
        next_check = time(nullptr) + 86400;
    }
    for (int y : {year, year + 1}) {
        Year next;
        {
            std::lock_guard lock(mutex);
            next = Load(y);
        }
        const bool monthly = time(nullptr) - next.checked >= 30 * 86400;
        if (!monthly && ((next.lunar && next.holidays) || HasBundledYear(y))) continue;
        bool changed = false;
        if (!next.lunar || monthly) {
            auto data =
                get("https://www.hko.gov.hk/tc/gts/time/calendar/text/files/T" + std::to_string(y) + "c.txt");
            if (ParseLunar(y, data, next.rows)) {
                next.lunar = 1;
                changed = true;
            }
        }
        if (!next.holidays || monthly) {
            auto data = get("https://raw.githubusercontent.com/NateScarlet/holiday-cn/master/" +
                            std::to_string(y) + ".json");
            if (ParseHolidays(y, data, next.rows)) {
                next.holidays = 1;
                next.checked = time(nullptr);
                changed = true;
            }
        }
        if (changed) {
            next.checked = time(nullptr);
            Save(next);
        }
    }
    if (Coverage(year) || HasBundledYear(year)) PruneYears(year);
    if (Coverage(year) != 3) {
        std::lock_guard lock(mutex);
        next_check = time(nullptr) + (HasBundledYear(year) ? 86400 : 900);
    }
}
}  // namespace almanac
