#pragma once
#include "planner.h"
#include <functional>
#include <string>
#include <vector>

namespace agenda {
struct Credentials {
    std::string collection, username, password;
};
struct Resource {
    planner::Task task;
    std::string key, version, document;
    bool safe_to_edit = true;
    std::string creation_marker{};
};
struct Reply {
    int status = 0;
    std::string body, etag, location{};
};
using Transport =
    std::function<Reply(const std::string& method, const std::string& url, const std::string& body,
                        const std::string& condition, const std::string& version)>;
struct DavEntry {
    std::string href, version, data;
    bool event = false, todo = false, components = false, calendar = false;
    std::string principal{}, home{}, name{};
};
bool DavResponse(const std::string& xml, std::vector<DavEntry>& entries);
bool HttpsCollection(const std::string& url);
std::string ChildUrl(const std::string& collection, const std::string& href);
bool Stamp(const std::string& value, bool day, int offset, int& date, int& minute);
std::string Utc(int date, int minute, int offset, bool iso = false);
bool CalendarResource(const DavEntry& entry, bool event, int today, int offset, std::vector<Resource>& out,
                      int& skipped);
std::string CalendarCompletion(const std::string& original, bool done, int completed, int offset);
std::string CalendarDocument(const planner::Task& task, bool event, const std::string& uid, int offset,
                             const std::string& original = {});
bool SyncDav(const Credentials& cfg, bool event, uint32_t scope, const std::string& install, int today,
             int offset, const Transport& http, std::string& message, bool mirror_new);
bool SyncDida(const std::string& project, uint32_t scope, const std::string& install, int today, int offset,
              const Transport& http, std::string& message, bool mirror_new);
uint32_t KeyNumber(const std::string& key);
} // namespace agenda
