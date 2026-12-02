#pragma once
#include "esp_partition.h"
#include <cstdint>
#include <cstring>

using nvs_handle_t = unsigned;
constexpr int NVS_READWRITE = 1, NVS_READONLY = 0, ESP_ERR_NVS_NOT_FOUND = 1, ESP_ERR_NVS_INVALID_LENGTH = 2;
inline bool fail_commit = false;
inline uint32_t sequence = 1;
inline int nvs_open(const char*, int, nvs_handle_t* handle) {
    *handle = 1;
    return ESP_OK;
}
inline void nvs_close(nvs_handle_t) {}
inline int nvs_get_u32(nvs_handle_t, const char*, uint32_t* n) {
    *n = sequence;
    return ESP_OK;
}
inline int nvs_set_u32(nvs_handle_t, const char*, uint32_t n) {
    sequence = n;
    return ESP_OK;
}
inline int nvs_commit(nvs_handle_t) { return fail_commit ? ESP_FAIL : ESP_OK; }
int nvs_get_blob(nvs_handle_t, const char*, void*, size_t*);
int nvs_set_blob(nvs_handle_t, const char*, const void*, size_t);
int nvs_erase_key(nvs_handle_t, const char*);
