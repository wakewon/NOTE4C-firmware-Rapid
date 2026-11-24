#pragma once

namespace reminder {
// Call these from the application task after SPIFFS has been mounted.
void Tick(bool station_connected, bool local_service);
int NextWakeSeconds(bool wifi_enabled);
bool WantsCacheConnection();
void NoteConnectionAttempt();
bool CacheBusy();
bool Busy();
void DismissNotice();
}  // namespace reminder
