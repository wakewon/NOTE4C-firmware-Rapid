#pragma once
#include "esp_partition.h"
struct esp_vfs_spiffs_conf_t {
    const char* base_path;
    const char* partition_label;
    int max_files;
    bool format_if_mount_failed;
};
inline bool esp_spiffs_mounted(const char*) { return true; }
inline int esp_vfs_spiffs_register(esp_vfs_spiffs_conf_t*) { return ESP_OK; }
inline int esp_spiffs_info(const char*, size_t*, size_t*) { return ESP_FAIL; }
