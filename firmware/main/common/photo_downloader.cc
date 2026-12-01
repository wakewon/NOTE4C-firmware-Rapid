/**
 * @file photo_downloader.cc
 * @brief HTTP photo downloader implementation
 *
 * Uses esp_http_client for HTTP requests.
 * JSON parsing with cJSON for the photo list response.
 *
 * IMPORTANT: Uses config.timeout_ms (NOT setsockopt) for timeouts.
 */

#include "photo_downloader.h"
#include "photo_storage.h"

#include "bounded_http_get.h"
#include <atomic>
#include <mutex>
#include <new>

#include <esp_log.h>
#include <esp_http_client.h>
#include <cJSON.h>

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char* kTag = "PhotoDL";

// ============================================================
// Static state
// ============================================================

static char s_server_url[PHOTO_DOWNLOADER_URL_MAX] = {0};
static std::atomic<bool> s_initialized{false};
static std::mutex s_request_mutex;
static std::atomic<bool> s_syncing{false};
struct SyncActivity {
    SyncActivity() { s_syncing = true; }
    ~SyncActivity() { s_syncing = false; }
};

// HTTP response buffer (reused across requests)
constexpr size_t kListBytes = 32 * 1024;


// Static buffer for photo download (400x300 1bpp = 15000 bytes)
#define PHOTO_BUF_SIZE (400 * 300 / 8)  // 15000 bytes
static uint8_t s_photo_buf[PHOTO_BUF_SIZE];

// ============================================================
// HTTP event handler (collects response data)
// ============================================================

static int http_get(const char* url, char* text, int timeout_ms) {
    const int n = bounded_http::Get(url, text, kListBytes, timeout_ms, true);
    if (n >= 0) text[n] = '\0';
    return n;
}

// Helper: HTTP POST (no body, just confirm download)
// ============================================================

static int http_post(const char* url) {
    esp_http_client_config_t config = {};
    config.url = url;
    config.method = HTTP_METHOD_POST;
    config.disable_auto_redirect = true;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.timeout_ms = 5000;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        return -1;
    }

    esp_err_t err = esp_http_client_perform(client);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "Photo confirmation failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return -1;
    }

    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    return (status == 200) ? 0 : -1;
}

// ============================================================
// Parse server photo list JSON
// Returns number of photos parsed, or -1 on error
// ============================================================

// Server photo entry (temporary, for sync comparison)
typedef struct {
    char id[16];
    char title[64];
    uint16_t width;
    uint16_t height;
    uint32_t file_size;
    uint32_t timestamp;
} ServerPhotoEntry;

static bool valid_photo_id(const char* id) {
    if (!id || !id[0] || strnlen(id, sizeof(PhotoInfo::id)) >= sizeof(PhotoInfo::id)) return false;
    return strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") == strlen(id);
}

static int parse_photo_list(const char* json, ServerPhotoEntry* entries, int max_entries) {
    if (!json || !entries) return -1;

    cJSON* root = cJSON_ParseWithOpts(json, nullptr, true);
    if (!root) {
        ESP_LOGE(kTag, "Failed to parse photo list JSON");
        return -1;
    }

    if (!cJSON_IsArray(root)) {
        ESP_LOGE(kTag, "Expected JSON array for photo list");
        cJSON_Delete(root);
        return -1;
    }

    int count = cJSON_GetArraySize(root);
    if (count > max_entries) count = max_entries;

    for (int i = 0; i < count; i++) {
        cJSON* item = cJSON_GetArrayItem(root, i);
        if (!cJSON_IsObject(item)) { cJSON_Delete(root); return -1; }

        cJSON* j_id = cJSON_GetObjectItem(item, "id");
        cJSON* j_title = cJSON_GetObjectItem(item, "title");
        cJSON* j_width = cJSON_GetObjectItem(item, "width");
        cJSON* j_height = cJSON_GetObjectItem(item, "height");
        cJSON* j_size = cJSON_GetObjectItem(item, "size");
        cJSON* j_ts = cJSON_GetObjectItem(item, "ts");

        if (!cJSON_IsString(j_id) || !valid_photo_id(j_id->valuestring) ||
            !cJSON_IsNumber(j_width) || !cJSON_IsNumber(j_height) || !cJSON_IsNumber(j_size) ||
            j_width->valueint < 1 || j_width->valueint > 400 ||
            j_height->valueint < 1 || j_height->valueint > 300 ||
            j_size->valuedouble != ((j_width->valueint + 7) / 8) * j_height->valueint) {
            cJSON_Delete(root);
            return -1;
        }
        auto& entry = entries[i];
        entry = {};
        strlcpy(entry.id, j_id->valuestring, sizeof(entry.id));
        if (cJSON_IsString(j_title)) strlcpy(entry.title, j_title->valuestring, sizeof(entry.title));
        entry.width = j_width->valueint;
        entry.height = j_height->valueint;
        entry.file_size = j_size->valueint;
        if (cJSON_IsNumber(j_ts) && j_ts->valuedouble >= 0 && j_ts->valuedouble <= UINT32_MAX)
            entry.timestamp = static_cast<uint32_t>(j_ts->valuedouble);
    }

    cJSON_Delete(root);
    return count;
}

// ============================================================
// Download a single photo binary data
// ============================================================

static int download_photo_binary(const char* photo_id, uint8_t* out_buf, uint32_t max_size) {
    char url[512];
    snprintf(url, sizeof(url), "%s/api/photos/%s.bin", s_server_url, photo_id);

    return bounded_http::Get(url, out_buf, max_size, 30000, true);
}

// ============================================================
// Public API
// ============================================================

int photo_downloader_init(const PhotoDownloaderConfig* cfg) {
    if (!cfg || !cfg->server_url[0]) {
        ESP_LOGE(kTag, "Invalid config");
        return -1;
    }

    std::lock_guard lock(s_request_mutex);
    if (strnlen(cfg->server_url, sizeof(cfg->server_url)) == sizeof(cfg->server_url)) return -1;
    strlcpy(s_server_url, cfg->server_url, sizeof(s_server_url));
    s_initialized = true;
    s_syncing = false;

    ESP_LOGI(kTag, "Photo downloader initialized");
    return 0;
}

int photo_sync(void) {
    if (!s_initialized) {
        ESP_LOGE(kTag, "Not initialized");
        return -1;
    }

    std::unique_lock lock(s_request_mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        ESP_LOGW(kTag, "Sync already in progress");
        return -1;
    }

    SyncActivity activity;
    int downloaded = 0;

    // Fetch photo list from server
    char url[512];
    snprintf(url, sizeof(url), "%s/api/photos", s_server_url);
    ESP_LOGI(kTag, "Fetching photo list");

    std::unique_ptr<char[]> list(new(std::nothrow) char[kListBytes + 1]);
    if (!list) return -1;
    int resp_len = http_get(url, list.get(), 10000);
    if (resp_len < 0) {
        ESP_LOGE(kTag, "Failed to fetch photo list");
        return -1;
    }

    ESP_LOGI(kTag, "Server returned %d bytes", resp_len);

    // Parse server list
    #define MAX_SERVER_PHOTOS PHOTO_MAX_PHOTOS
    std::unique_ptr<ServerPhotoEntry[]> server_entries(new(std::nothrow) ServerPhotoEntry[MAX_SERVER_PHOTOS]{});
    if (!server_entries) return -1;
    int server_count = parse_photo_list(list.get(), server_entries.get(), MAX_SERVER_PHOTOS);
    if (server_count < 0) {
        ESP_LOGE(kTag, "Failed to parse server photo list");
        return -1;
    }

    ESP_LOGI(kTag, "Server has %d photos", server_count);

    // Compare with local and download new ones
    list.reset();
    for (int i = 0; i < server_count; i++) {
        if (photo_exists(server_entries[i].id)) {
            ESP_LOGD(kTag, "Already have photo %s, skipping", server_entries[i].id);
            continue;
        }

        ESP_LOGI(kTag, "Downloading new photo %s: %s (%dx%d, %d bytes)",
                 server_entries[i].id, server_entries[i].title,
                 server_entries[i].width, server_entries[i].height,
                 server_entries[i].file_size);

        // Download binary data
        int bytes = download_photo_binary(server_entries[i].id, s_photo_buf, sizeof(s_photo_buf));
        if (bytes != static_cast<int>(server_entries[i].file_size)) {
            ESP_LOGE(kTag, "Failed to download %s", server_entries[i].id);
            continue;
        }

        // Save to SPIFFS
        PhotoInfo info;
        memset(&info, 0, sizeof(info));
        strncpy(info.id, server_entries[i].id, sizeof(info.id) - 1);
        strncpy(info.title, server_entries[i].title, sizeof(info.title) - 1);
        info.width = server_entries[i].width;
        info.height = server_entries[i].height;
        info.file_size = (uint32_t)bytes;
        info.timestamp = server_entries[i].timestamp;

        if (photo_save(&info, s_photo_buf) == 0) {
            downloaded++;

            // Confirm download to server
            char confirm_url[256];
            snprintf(confirm_url, sizeof(confirm_url),
                     "%s/api/photos/%s/downloaded", s_server_url, server_entries[i].id);
            http_post(confirm_url);
        } else {
            ESP_LOGE(kTag, "Failed to save photo %s to SPIFFS", server_entries[i].id);
        }
    }

    ESP_LOGI(kTag, "Sync complete: %d new photos downloaded (total: %d)",
             downloaded, photo_get_count());
    return downloaded;
}

int photo_download_single(const char* photo_id) {
    std::unique_lock lock(s_request_mutex, std::try_to_lock);
    if (!s_initialized || !lock.owns_lock() || !valid_photo_id(photo_id)) {
        return -1;
    }

    SyncActivity activity;
    if (photo_exists(photo_id)) {
        ESP_LOGI(kTag, "Photo %s already exists locally", photo_id);
        return 0;
    }

    ESP_LOGI(kTag, "Downloading single photo: %s", photo_id);

    int bytes = download_photo_binary(photo_id, s_photo_buf, sizeof(s_photo_buf));
    if (bytes != sizeof(s_photo_buf)) return -1;

    PhotoInfo info;
    memset(&info, 0, sizeof(info));
    strncpy(info.id, photo_id, sizeof(info.id) - 1);
    snprintf(info.title, sizeof(info.title), "%s", photo_id);  // fallback title
    info.width = 400;
    info.height = 300;
    info.file_size = (uint32_t)bytes;
    info.timestamp = 0;

    return photo_save(&info, s_photo_buf);
}

bool photo_downloader_is_ready(void) {
    return s_initialized;
}

bool photo_downloader_is_syncing(void) {
    return s_syncing;
}
