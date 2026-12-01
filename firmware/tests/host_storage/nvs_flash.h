#pragma once
#include "nvs.h"
int nvs_get_str(nvs_handle_t, const char*, char*, size_t*);
int nvs_set_str(nvs_handle_t, const char*, const char*);
int nvs_get_blob(nvs_handle_t, const char*, void*, size_t*);
int nvs_set_blob(nvs_handle_t, const char*, const void*, size_t);
inline int nvs_get_i32(nvs_handle_t, const char*, int32_t*) { return ESP_ERR_NVS_NOT_FOUND; }
inline int nvs_set_i32(nvs_handle_t, const char*, int32_t) { return ESP_OK; }
inline int nvs_get_u8(nvs_handle_t, const char*, uint8_t*) { return ESP_ERR_NVS_NOT_FOUND; }
inline int nvs_set_u8(nvs_handle_t, const char*, uint8_t) { return ESP_OK; }
inline int nvs_erase_all(nvs_handle_t) { return ESP_OK; }
int nvs_erase_key(nvs_handle_t, const char*);
