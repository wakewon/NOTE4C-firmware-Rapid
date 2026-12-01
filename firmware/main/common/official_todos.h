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
