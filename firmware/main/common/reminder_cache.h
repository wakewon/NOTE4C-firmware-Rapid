#pragma once
#include "reminder_schedule.h"
#include <vector>

namespace reminder::cache {
struct Entry { std::string name; size_t bytes; };
using Catalog = std::vector<Entry>;
// Removes only cache files outside the selected set. Each reader gets a complete file.
Catalog Reconcile(const std::vector<std::string>& wanted);
bool Has(const Catalog& catalog, const std::string& name);
bool Save(const std::vector<std::string>& order, const std::string& name,
          const std::vector<int16_t>& pcm, size_t free_above_reserve);
void Discard(const std::string& name);
bool Load(const std::string& name, std::vector<uint8_t>& samples);
}  // namespace reminder::cache
