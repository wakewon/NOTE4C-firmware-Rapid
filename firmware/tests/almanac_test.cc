#include "common/almanac.h"
#include "common/planner.h"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>

std::string Read(const char* path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

int main(int argc, char** argv) {
    // Use the published 2026 tables. The test working directory is the cache.
    assert(argc == 3);
    const auto lunar = Read(argv[1]), holidays = Read(argv[2]);
    almanac::Table rows{};
    assert(almanac::ParseLunar(2026, lunar, rows));
    assert(almanac::ParseHolidays(2026, holidays, rows));
    const auto& spring = rows[2 * 32 + 17];
    assert(spring.month == 1 && spring.day == 1 && spring.leave == 2);
    assert(rows[12 * 32 + 7].term == 23);
    assert(rows[2 * 32 + 14].leave == 18);
    assert(!almanac::ParseLunar(2027, lunar, rows));
    assert(!almanac::ParseLunar(2026, lunar.substr(0, lunar.size() / 2), rows));
    assert(!almanac::ParseHolidays(2026, R"({"year":2026,"days":[{}]})", rows));
    assert(rows[12 * 32 + 7].term == 23 && spring.leave == 2);
    assert(almanac::HasBundledYear(2026) && almanac::HasBundledYear(2027));
    assert(!almanac::HasBundledYear(2028));
    if (almanac::Coverage(2026) == 0) {
        assert(almanac::Lookup(20260214).leave == "春节 · 班" && almanac::Lookup(20261207).term == "大雪");
        assert(almanac::Lookup(20260217).lunar == "正月初一");
        std::ofstream("dates-2024-a.dat") << "old";
        std::ofstream("notes-2024-a.dat") << "keep";
        almanac::Refresh(2026, [&](const std::string& url) {
            if (url.ends_with("T2026c.txt")) return lunar;
            if (url.ends_with("2026.json")) return holidays;
            return std::string{};
        });
    }
    assert(!std::ifstream("dates-2024-a.dat").good() && std::ifstream("notes-2024-a.dat").good());
    almanac::Refresh(2026, [](const std::string& url) {
        assert(url.find("2026") == url.npos);
        return std::string{};
    });
    assert(almanac::Coverage(2026) == 3);
    assert(almanac::Lookup(20260217).lunar == "正月初一");
    assert(almanac::Lookup(20260214).leave == "春节 · 班");
    assert(almanac::Lookup(20261207).term == "大雪");
    puts("2026 lunar dates, solar terms, holidays, workdays, incomplete data and offline cache passed");
}
