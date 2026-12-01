#pragma once
#include <cstddef>
using esp_err_t = int;
constexpr int ESP_OK = 0, ESP_FAIL = -1;
constexpr int ESP_PARTITION_TYPE_DATA = 1, ESP_PARTITION_SUBTYPE_DATA_SPIFFS = 2;
struct esp_partition_t {
    size_t size;
};
inline const esp_partition_t* esp_partition_find_first(int, int, const char*) { return nullptr; }
inline int esp_partition_read(const esp_partition_t*, size_t, void*, size_t) { return ESP_FAIL; }
