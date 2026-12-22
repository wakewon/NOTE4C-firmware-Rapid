#pragma once
class WifiManager {
public:
    static WifiManager& GetInstance() { static WifiManager manager; return manager; }
    bool IsConnected() { return true; }
};
