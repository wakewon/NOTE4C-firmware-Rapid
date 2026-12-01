#pragma once

#include "planner.h"
#include <functional>

namespace outlook {
// Timed rows are stored in UTC. All-day rows keep the calendar's civil dates.
struct Event {
    std::string key, title;
    int start = 0, minute = 0, end = 0, end_minute = 0;
    bool all_day = false, holiday = false;
    std::string etag;      // Present only for editable events.
    std::string labels{};  // JSON category array for calendar-backed checklists.
    bool done = false;
    int completed_date = 0;
    std::string transaction{};
    bool reference = false, mirror = false;
    bool operator==(const Event&) const = default;
};
constexpr size_t kMaxEvents = 256;
using Events = std::vector<Event>;
// Returns the HTTP response body, or an empty string on error.
using GetPage = std::function<std::string(const std::string& url, const std::string& timezone)>;
struct Source {
    std::string id, name;
    int role = 1;  // 0 hidden, 1 agenda, 2 legacy checklist, 3 reference dates, 4 linked actions
    bool writable = false, primary = false;
    bool operator==(const Source&) const = default;
};
struct Subscriptions {
    int months = 1;
    bool chosen = false;
    std::vector<Source> sources;
    bool operator==(const Subscriptions&) const = default;
};
bool Fetch(const GetPage& get, int today, Events& result, std::string& error, Subscriptions* subs = nullptr,
           int offset = 0, const Events& previous = {});
bool CompletedExpired(const Event& event, int cutoff, int offset);
std::string EncodeSubscriptions(const Subscriptions& subs);
bool DecodeSubscriptions(const std::string& data, Subscriptions& subs);
bool SelectSubscriptions(const std::string& json, Subscriptions& subs);

struct Mutation {
    std::string op, job, key, etag, payload, calendar{};
};
// Validate device-local dates, compare the edit version and build a Graph request.
bool PrepareMutation(const std::string& json, const Events& cache, int offset, Mutation& out,
                     std::string& error);
std::string EventUrl(const std::string& id, const std::string& calendar = {});
std::string Encode(const Events& events);
bool Decode(const std::string& data, Events& events);
void AppendToPlanner(const Events& events, int offset, std::vector<planner::Task>& tasks);
}  // namespace outlook
