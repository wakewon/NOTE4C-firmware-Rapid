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
    std::string source{};  // Owning calendar of the last verified event.
    bool awaiting_readback = false; // Transient input for a confirmed create missing from calendarView.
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
    int days = 0; // 7/14-day windows, or zero to use calendar months.
    bool operator==(const Subscriptions&) const = default;
};
struct FetchReport {
    int first = 0, until = 0, calendars = 0, subscribed = 0, returned = 0, kept = 0;
};
using SourceCount = std::function<void(const Source&, int)>;
bool Fetch(const GetPage& get, int today, Events& result, std::string& error, Subscriptions* subs = nullptr,
           int offset = 0, int minute = 0, FetchReport* report = nullptr, const SourceCount& count = {},
           const Events& tracked = {}, size_t history_cursor = 0);
bool CompletedExpired(const Event& event, int cutoff, int offset);
std::string EncodeSubscriptions(const Subscriptions& subs);
bool DecodeSubscriptions(const std::string& data, Subscriptions& subs);
bool SelectSubscriptions(const std::string& json, Subscriptions& subs);

struct Mutation {
    std::string op, job, key, etag, payload, calendar{};
};
// Validate device-local dates, compare the edit version and build a Graph request.
bool PrepareMutation(const std::string& json, const Events& cache, int offset, Mutation& out,
                     std::string& error, Event* preview = nullptr);
struct QueuedEdit {
    std::string request, issue, cloud_key;
    Event original, preview;
    Mutation change;
    bool confirmed = false, attempted = false;
};
using Outbox = std::vector<QueuedEdit>;
constexpr size_t kOutboxLimit = 32;
std::string EncodeOutbox(const Outbox& queue);
bool DecodeOutbox(const std::string& data, Outbox& queue);
Events WithLocalChanges(const Events& cached, const Outbox& queue);
std::string EventUrl(const std::string& id, const std::string& calendar = {});
std::string Encode(const Events& events);
bool Decode(const std::string& data, Events& events);
void AppendToPlanner(const Events& events, int offset, std::vector<planner::Task>& tasks);
}  // namespace outlook
