#pragma once
#include <cassert>
#include <deque>

// Advance capture and submission separately, after the caller releases its lock.
using Entry = void (*)(void*);
inline std::deque<Entry> workers;
constexpr int pdPASS = 1;
inline int xTaskCreate(Entry fn, const char*, int, void*, int, void*) {
    workers.push_back(fn);
    return pdPASS;
}
inline void vTaskDelete(void*) {}
inline void RunWorker() {
    assert(!workers.empty());
    auto fn = workers.front();
    workers.pop_front();
    fn(nullptr);
}
