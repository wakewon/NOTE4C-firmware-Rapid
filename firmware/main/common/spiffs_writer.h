#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#ifdef ESP_PLATFORM
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace spiffs_io {
// SPIFFS can reclaim only a bounded number of erase blocks per write. A large
// write can report ENOSPC even when most of the partition is reclaimable.
inline bool WriteBlocks(FILE* file, const void* data, size_t bytes) {
    const auto* p = static_cast<const uint8_t*>(data);
    while (bytes) {
        const size_t block = std::min<size_t>(bytes, 4096);
        if (fwrite(p, 1, block, file) != block) return false;
        p += block;
        bytes -= block;
#ifdef ESP_PLATFORM
        // Garbage collection can make consecutive writes CPU-bound for seconds.
        if (bytes) vTaskDelay(1);
#endif
    }
    return true;
}
}  // namespace spiffs_io
