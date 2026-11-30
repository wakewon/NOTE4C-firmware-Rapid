#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace almanac {
struct Day {
    uint8_t month = 0, day = 0, term = 0, leave = 0;
};
using Table = std::array<Day, 416>;
bool ParseLunar(int year, const std::string& response, Table& rows);
bool ParseHolidays(int year, const std::string& response, Table& rows);
struct Info {
    std::string lunar, term, leave;
    bool published_terms = false;
};
Info Lookup(int date);
uint32_t Revision();
bool HasBundledYear(int year);
unsigned Coverage(int year);  // Bit 0: lunar/solar terms, bit 1: holiday/workday calendar.
bool Due(int year);
void Refresh(int year, const std::function<std::string(const std::string&)>& get);
}  // namespace almanac
