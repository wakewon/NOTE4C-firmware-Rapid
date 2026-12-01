#pragma once

#include "planner.h"

namespace outlook {
void Init();
void OpenEditorSession(bool open);
std::string EditorPin();
bool AllowEditor(const std::string& pin);
std::string EditorState(bool with_events);
bool CheckEvent(const std::string& key, bool done, uint32_t expected_revision);
bool Submit(const std::string& json, std::string& error);
bool SetClient(const std::string& id);
bool Forget();   // Protected configuration hotspot only.
bool Request();  // Physical settings button. Returns whether station Wi-Fi is needed.
enum class UsbAction { None, Sync, Web, Official };
UsbAction PollUsb();  // A physical USB sync request uses the same path as the settings button.
void Tick(bool online);
bool Due();
bool MaintainCompleted(int today);
bool RequestCheck(uint32_t row, uint32_t version, bool done);
std::string CheckNotice();
bool TakeStationRequest();
bool Busy();
std::string Status();
std::string VerificationSite();
uint32_t Revision();
bool AppendCached(std::vector<planner::Task>& tasks, uint32_t& revision, int offset);
}  // namespace outlook
