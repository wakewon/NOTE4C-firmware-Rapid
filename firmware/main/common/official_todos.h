#pragma once

#include "planner.h"
#include <functional>

namespace official {
struct Response {
    int status = 0;
    std::string body;
};
using Request = std::function<Response(const char *method, const std::string &path, const std::string &body)>;
// request is bound to the official HTTPS origin. The account must own this device.
bool Synchronize(const std::string &device, const std::string &installation, int today, const Request &request,
                 std::string &message);
std::string JobId(const std::string &installation, uint32_t local_id);
// A reminder service that keeps one instant per task carries a range as the
// last line of its notes: "2026-12-12 14:00 – 2026-12-12 17:10", or
// "全天 2026-12-12 – 2026-12-14" (inclusive). The line is honoured only for
// the point it starts at, so a time moved on a phone drops it.
void ReadSpan(const std::string& notes, planner::Task& t);
// `notes` with the line recognised for `previous` (its observed copy) removed,
// and with one for `t` appended when `t` is a range and `append` is set.
std::string WithSpan(std::string notes, const planner::Task* previous, const planner::Task& t, bool append = true);
bool Configure(std::string key, std::string device); // Empty key disables sync.
void Init();
bool ClearConnection(); // Called under the exclusive service lock.
bool Due();
uint32_t Revision();
bool Busy();
void Tick(bool online);
void RequestSync(bool calendar = false);
std::string CalendarStatus();
std::string Status(bool compact = false);
} // namespace official
