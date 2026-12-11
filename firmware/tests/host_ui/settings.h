#pragma once
#include <map>
#include <string>
extern int test_view;
// planner_view is the test's own variable; any other key keeps what was set.
inline std::map<std::string, int>& test_settings() { static std::map<std::string, int> values; return values; }
struct Settings {
    Settings(const char*, bool) {}
    int GetInt(const char* key, int fallback) {
        if (std::string(key) == "planner_view") return test_view;
        const auto it = test_settings().find(key);
        return it == test_settings().end() ? fallback : it->second;
    }
    void SetInt(const char* key, int v) {
        if (std::string(key) == "planner_view") test_view = v;
        else test_settings()[key] = v;
    }
};
