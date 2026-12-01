#pragma once
class WifiManager {
   public:
    static WifiManager& GetInstance() {
        static WifiManager manager;
        return manager;
    }
    void ClearFastReconnectCache(const char*) {}
    void ClearIpFastCache(const char*) {}
};
