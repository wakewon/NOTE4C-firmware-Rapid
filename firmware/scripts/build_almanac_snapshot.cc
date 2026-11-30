// Build with common/almanac.cc, planner.cc and cJSON on a host.
// Each argument triple is a civil year, HKO text file and holiday-cn JSON file.
#include "common/almanac.h"
#include "common/planner.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>

static std::string Read(const char* path) {
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
int main(int argc, char** argv) {
    if (argc < 4 || (argc - 1) % 3) return 1;
    std::vector<std::pair<int, almanac::Table>> years;
    for (int arg = 1; arg < argc; arg += 3) {
        int year = std::atoi(argv[arg]);
        almanac::Table rows{};
        if (!almanac::ParseLunar(year, Read(argv[arg + 1]), rows) ||
            !almanac::ParseHolidays(year, Read(argv[arg + 2]), rows))
            return 1;
        years.emplace_back(year, rows);
    }
    std::puts("// Generated from the HKO conversion tables and holiday-cn with build_almanac_snapshot.cc.");
    for (const auto& [year, rows] : years) {
        std::printf("{%d, {\n", year);
        for (int month = 1; month <= 12; ++month) {
            std::printf("    {");
            for (int day = 1; day <= planner::DaysInMonth(year, month); ++day) {
                const auto& r = rows[month * 32 + day];
                std::printf("{%u,%u,%u,%u},", r.month, r.day, r.term, r.leave);
            }
            std::puts("},");
        }
        std::puts("}},");
    }
}
