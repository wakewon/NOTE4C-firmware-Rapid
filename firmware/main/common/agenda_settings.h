#pragma once
#include "agenda_protocol.h"
#include <shared_mutex>
struct cJSON;
namespace agenda {
std::shared_mutex& ServiceLock();
void InitSettings();
void SelectOfficialList(const std::string& id, const std::string& legacy);
std::string SettingsJson();
std::string Discover(bool events, std::string& error);
bool SaveSettings(const cJSON* body, std::string& error,
                  planner::MigrationCounts& queued);
bool RunSelected(const std::string& installation, int today, std::string& result);
} // namespace agenda
