#ifndef SSID_MANAGER_H
#define SSID_MANAGER_H

#include <string>
#include <vector>
#include <mutex>

struct SsidItem {
    std::string ssid;
    std::string password;
};

class SsidManager {
   public:
    static SsidManager& GetInstance() {
        static SsidManager instance;
        return instance;
    }

    bool AddSsid(const std::string& ssid, const std::string& password);
    bool RemoveSsid(const std::string& ssid);
    bool SetDefaultSsid(const std::string& ssid);
    bool RemoveSsid(int index);
    bool SetDefaultSsid(int index);
    bool Clear();
    std::vector<SsidItem> GetSsidList() const {
        std::lock_guard lock(mutex_);
        return ssid_list_;
    }

   private:
    SsidManager();
    ~SsidManager();

    bool LoadFromNvs();
    bool loaded_ = false;
    bool Store(const std::vector<SsidItem>& next);
    mutable std::mutex mutex_;

    std::vector<SsidItem> ssid_list_;
};

#endif  // SSID_MANAGER_H
