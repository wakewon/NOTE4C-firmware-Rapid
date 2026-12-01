/**
 * @file holiday_fetcher.cc
 * @brief Chinese official holiday schedule fetcher
 *
 * Fetches State Council holiday data from timor.tech API.
 * The annual response contains dated entries with a boolean holiday flag.
 * The provider's separate rest field is a duration, not the day type.
 *
 * Data is cached in NVS under key "holiday_YYYY" (blob, ~2KB per year).
 */

#include "holiday_fetcher.h"
#include <esp_log.h>
#include "bounded_http_get.h"
#include "planner.h"
#include <cJSON.h>
#include <memory>
#include <mutex>
#include <nvs_flash.h>
#include <nvs.h>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <algorithm>

namespace holiday_fetcher {

static constexpr char kTag[] = "HolidayFetcher";
static constexpr char kNvsNamespace[] = "holiday_cache";
static constexpr int kMaxResponseSize = 8192;

// In-memory cache (populated from NVS at init)
static HolidayCache s_cache = {};
static bool s_loaded = false;

// HTTP response buffer
static char s_resp_buf[kMaxResponseSize + 1] = {0};
static std::mutex cache_mutex, fetch_mutex;

static bool ParseResponse(int year, const char* json, HolidayCache& next) {
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_ParseWithOpts(json, nullptr, true), cJSON_Delete);
    const auto* code = cJSON_GetObjectItemCaseSensitive(root.get(), "code");
    const auto* days = cJSON_GetObjectItemCaseSensitive(root.get(), "holiday");
    if (!cJSON_IsNumber(code) || code->valuedouble != 0 || !cJSON_IsObject(days) || !days->child) return false;
    next = {};
    next.year = year;
    for (const auto* row = days->child; row; row = row->next) {
        const auto* date = cJSON_GetObjectItemCaseSensitive(row, "date");
        const auto* holiday = cJSON_GetObjectItemCaseSensitive(row, "holiday");
        const auto* name = cJSON_GetObjectItemCaseSensitive(row, "name");
        if (!cJSON_IsString(date) || !cJSON_IsBool(holiday) || !cJSON_IsString(name) ||
            next.entry_count == kMaxHolidayEntries) return false;
        int y, m, d;
        const char* text = date->valuestring;
        if (strlen(text) != 10 || text[4] != '-' || text[7] != '-' ||
            sscanf(text, "%4d-%2d-%2d", &y, &m, &d) != 3 || y != year ||
            !planner::ValidDate(y * 10000 + m * 100 + d)) return false;
        auto& entry = next.entries[next.entry_count++];
        entry.year = y; entry.month = m; entry.day = d;
        entry.is_rest = cJSON_IsTrue(holiday);
        size_t n = std::min(strlen(name->valuestring), sizeof(entry.name) - 1);
        while (n && (static_cast<unsigned char>(name->valuestring[n]) & 0xc0) == 0x80) --n;
        memcpy(entry.name, name->valuestring, n);
    }
    return true;
}

/**
 * @brief Save cache to NVS using raw NVS blob API.
 */
static bool SaveCache(const HolidayCache& cache) {
    char key[32];
    snprintf(key, sizeof(key), "holiday_%d", cache.year);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "NVS open failed: %s", esp_err_to_name(err));
        return false;
    }

    // Serialize: entry_count (int) + entries array
    int blob_size = sizeof(int) + cache.entry_count * sizeof(HolidayEntry);
    if (blob_size > 4000) {  // NVS blob limit
        nvs_close(handle);
        return false;
    }

    uint8_t blob[sizeof(int) + sizeof(cache.entries)];
    memcpy(blob, &cache.entry_count, sizeof(int));
    if (cache.entry_count > 0) {
        memcpy(blob + sizeof(int), cache.entries,
               cache.entry_count * sizeof(HolidayEntry));
    }

    err = nvs_set_blob(handle, key, blob, blob_size);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "NVS save failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(kTag, "Saved %d entries for %d to NVS", cache.entry_count, cache.year);
    }
    nvs_close(handle);
    return err == ESP_OK;
}

/**
 * @brief Load cache for a year from NVS.
 */
static bool LoadCache(int year) {
    char key[32];
    snprintf(key, sizeof(key), "holiday_%d", year);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return false;
    }

    size_t blob_size = 0;
    err = nvs_get_blob(handle, key, nullptr, &blob_size);
    if (err != ESP_OK || blob_size < sizeof(int)) {
        nvs_close(handle);
        return false;
    }

    uint8_t blob[sizeof(int) + sizeof(s_cache.entries)];
    if (blob_size > sizeof(blob)) {
        nvs_close(handle);
        return false;
    }

    err = nvs_get_blob(handle, key, blob, &blob_size);
    nvs_close(handle);
    if (err != ESP_OK || blob_size < sizeof(int)) return false;

    int count = 0;
    memcpy(&count, blob, sizeof(int));
    if (count < 0 || count > kMaxHolidayEntries) return false;

    int expected = (int)sizeof(int) + count * (int)sizeof(HolidayEntry);
    if ((int)blob_size != expected) return false;

    HolidayCache next{};
    next.year = year;
    next.entry_count = count;
    for (int i = 0; i < count; ++i) {
        const auto* record = blob + sizeof(int) + sizeof(HolidayEntry) * i;
        if (record[offsetof(HolidayEntry, is_rest)] > 1) return false;
        auto& entry = next.entries[i];
        memcpy(&entry, record, sizeof(entry));
        if (entry.year != year || !planner::ValidDate(year * 10000 + entry.month * 100 + entry.day))
            return false;
        entry.name[sizeof(entry.name) - 1] = 0;
    }
    s_cache = next;
    ESP_LOGI(kTag, "Loaded %d cached entries for %d", count, year);
    s_loaded = true;
    return true;
}

// ============================================================
// Public API
// ============================================================

bool Init() {
    // Load current year's data from cache
    time_t now = time(nullptr);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);
    int year = tm_buf.tm_year + 1900;

    std::lock_guard lock(cache_mutex);
    s_loaded = LoadCache(year) || LoadCache(year + 1);

    return s_loaded;
}

bool Fetch(int year) {
    if (year < 1 || year > 9999) return false;
    std::lock_guard fetch_lock(fetch_mutex);
    char url[80];
    snprintf(url, sizeof(url), "https://timor.tech/api/holiday/year/%d", year);
    const int s_resp_len = bounded_http::Get(url, s_resp_buf, kMaxResponseSize, 10000, true);
    if (s_resp_len < 0) return false;
    s_resp_buf[s_resp_len] = '\0';
    ESP_LOGI(kTag, "Received %d bytes", s_resp_len);

    HolidayCache next{};
    if (!ParseResponse(year, s_resp_buf, next)) {
        ESP_LOGE(kTag, "Failed to parse response");
        return false;
    }

    std::lock_guard lock(cache_mutex);
    if (!SaveCache(next)) return false;
    s_cache = next;
    s_loaded = true;
    return true;
}

static const HolidayEntry* FindEntry(int year, int month, int day) {
    if (!s_loaded) return nullptr;
    for (int i = 0; i < s_cache.entry_count; i++) {
        const HolidayEntry& e = s_cache.entries[i];
        if (e.year == year && e.month == month && e.day == day) {
            return &e;
        }
    }
    return nullptr;
}

bool IsHoliday(int year, int month, int day) {
    std::lock_guard lock(cache_mutex);
    const HolidayEntry* e = FindEntry(year, month, day);
    return e != nullptr && e->is_rest;
}

bool IsMakeupWorkday(int year, int month, int day) {
    std::lock_guard lock(cache_mutex);
    const HolidayEntry* e = FindEntry(year, month, day);
    return e != nullptr && !e->is_rest;
}

const char* GetHolidayName(int year, int month, int day) {
    std::lock_guard lock(cache_mutex);
    const HolidayEntry* e = FindEntry(year, month, day);
    if (e && e->is_rest && e->name[0] != '\0') {
        thread_local char name[sizeof(HolidayEntry::name)];
        strlcpy(name, e->name, sizeof(name));
        return name;
    }
    return nullptr;
}

const char* GetMakeupLabel(int year, int month, int day) {
    std::lock_guard lock(cache_mutex);
    const HolidayEntry* e = FindEntry(year, month, day);
    if (e && !e->is_rest) {
        return "班";
    }
    return nullptr;
}

}  // namespace holiday_fetcher
