#pragma once
#include <string>

namespace management {
// Only the physical web-management action opens a session.
void Open();
void Close();
bool Active();
std::string ScreenCode();
std::string Unlock(const std::string& code);
bool Authorized(const std::string& cookie);
}
