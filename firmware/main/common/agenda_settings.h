#pragma once
#include "agenda_protocol.h"
#include <shared_mutex>
struct cJSON;
namespace agenda {
std::shared_mutex& ServiceLock();
void InitSettings();
bool DisconnectNative(bool calendar); // Caller owns the exclusive service lock.
void RetryPendingSettings();
void SelectOfficialList(const std::string& id, const std::string& legacy);
std::string SettingsJson();
int StartDiscovery(bool events);
std::string DiscoveryStatus(int id);
bool SaveSettings(const cJSON* body, std::string& error,
                  planner::MigrationCounts& queued);
bool RunSelected(const std::string& installation, int today, std::string& result, bool calendar);
} // namespace agenda
