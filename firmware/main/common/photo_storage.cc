/**
 * @file photo_storage.cc
 * @brief SPIFFS-based photo storage implementation
 *
 * Uses POSIX file I/O on the "assets" SPIFFS partition.
 * Index file "photos.idx" stores a simple binary header + PhotoInfo records.
 */

#include "photo_storage.h"
#include "spiffs_writer.h"

#include <esp_log.h>
#include <esp_partition.h>
#include <esp_spiffs.h>
#include <cJSON.h>
#include <nvs.h>
#include <nvs_flash.h>

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdlib.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <algorithm>
#include <cerrno>
#include <unistd.h>
#include <mutex>

static const char* kTag = "PhotoStorage";

// SPIFFS mount point and partition label (must match partition table)
#ifndef PHOTO_DIRECTORY
#define PHOTO_DIRECTORY "/spiffs"
#endif
static const char* kBasePath = PHOTO_DIRECTORY;
static const char* kPartitionLabel = "assets";
// SPIFFS is flat (no real directories). Keep photo files directly under mount path.
static const char* kPhotoDir = PHOTO_DIRECTORY;
static const char* kIndexFile = PHOTO_DIRECTORY "/photos.idx";
// save_index() writes here first and renames over kIndexFile, so a reset in
// the middle of a write can never leave a truncated live index behind.
static const char* kIndexTmpFile = PHOTO_DIRECTORY "/photos.idx.tmp";

// Index file format:
// Bytes 0-3: magic "PHOT"
// Bytes 4-5: version (uint16)
// Bytes 6-7: count (uint16)
// Then N * sizeof(PhotoInfo) records

#define INDEX_MAGIC 0x50484F54  // "PHOT"
#define INDEX_VERSION 2

static PhotoInfo s_photos[PHOTO_MAX_PHOTOS];
static int s_photo_count = 0;
static bool s_initialized = false;
static bool s_check_stages = true;
// HTTP upload/delete handlers and the UI task access the index concurrently.
// Serialize the in-memory index and its files as one transaction so a render
// never observes a half-shifted list after deletion. Recursive is intentional:
// public helpers lazily call photo_storage_init().
static std::recursive_mutex s_storage_mutex;

static int save_index(void);
// Staged files are private to the storage mutex. The journal is published
// last. Until then the live image, sidecar and index are untouched.
constexpr char kPixels[] = PHOTO_DIRECTORY "/photo-new.px";
constexpr char kMeta[] = PHOTO_DIRECTORY "/photo-new.js";
constexpr char kIndex[] = PHOTO_DIRECTORY "/photo-new.idx";
constexpr char kMarker[] = PHOTO_DIRECTORY "/photo.tx";
constexpr char kMarkerTmp[] = PHOTO_DIRECTORY "/photo.tx.tmp";
struct Change { char operation; char id[sizeof(PhotoInfo::id)]; };

static bool remove_if_present(const char* path) {
    return unlink(path) == 0 || errno == ENOENT;
}

static bool write_file(const char* path, const void* data, size_t bytes) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    const bool ok = spiffs_io::WriteBlocks(f, data, bytes) && fflush(f) == 0 && fsync(fileno(f)) == 0;
    return fclose(f) == 0 && ok;
}


// ID sequence. Kept in NVS rather than derived from the clock: photo IDs must
// stay unique for the life of the device, and every timebase available at
// upload time restarts -- esp_timer_get_time() on each boot, and the wall
// clock is unset until SNTP or the RTC provides it.
static const char* kIdNamespace = "photos";
static const char* kIdSeqKey = "next_seq";

static void terminate_photo_info_strings(PhotoInfo* info) {
    if (!info) return;
    info->id[sizeof(info->id) - 1] = '\0';
    info->title[sizeof(info->title) - 1] = '\0';
    info->date[sizeof(info->date) - 1] = '\0';
    info->location[sizeof(info->location) - 1] = '\0';
    info->body[sizeof(info->body) - 1] = '\0';
    info->path[sizeof(info->path) - 1] = '\0';
}

static bool is_digits_string(const char* value) {
    if (!value || value[0] == '\0') return false;
    for (const char* p = value; *p; ++p) {
        if (!isdigit(static_cast<unsigned char>(*p))) return false;
    }
    return true;
}

static void format_epoch_date(uint64_t epoch, char* out, size_t out_size) {
    if (!out || out_size == 0) return;
    if (epoch > 100000000000ULL) {
        epoch /= 1000;
    }
    time_t ts = static_cast<time_t>(epoch);
    struct tm tm_buf;
    if (localtime_r(&ts, &tm_buf) == nullptr) {
        return;
    }
    strftime(out, out_size, "%Y-%m-%d", &tm_buf);
}

static void apply_default_metadata(PhotoInfo* info) {
    if (!info) return;
    if (info->title[0] == '\0') {
        strlcpy(info->title, "那年今日", sizeof(info->title));
    }
    if (info->date[0] == '\0' && info->timestamp > 0) {
        format_epoch_date(info->timestamp, info->date, sizeof(info->date));
    } else if (is_digits_string(info->date) && strlen(info->date) >= 9) {
        format_epoch_date(strtoull(info->date, nullptr, 10), info->date, sizeof(info->date));
    }
    if (info->location[0] == '\0') {
        strlcpy(info->location, "未知地点", sizeof(info->location));
    }
    if (info->body[0] == '\0') {
        strlcpy(info->body, "暂无文案", sizeof(info->body));
    }
}

// The writable index and .meta sidecars may contain stale or corrupt paths.
// All firmware photo saves use this name; never let a persisted path point
// a read/delete at the planner or another file on the shared partition.
static bool make_photo_path(const char* id, char (&path)[PHOTO_MAX_PATH]) {
    const size_t length = strnlen(id, sizeof(PhotoInfo::id));
    if (length == 0 || length >= sizeof(PhotoInfo::id) ||
        memchr(id, '/', length) || memchr(id, '\\', length)) return false;
    snprintf(path, sizeof(path), "%s/%s.bin", kPhotoDir, id);
    return true;
}

static bool photo_file_available(const PhotoInfo& info) {
    if (info.id[0] == '\0' || info.path[0] == '\0' || info.file_size == 0) {
        return false;
    }
    struct stat st = {};
    return stat(info.path, &st) == 0 &&
           static_cast<uint64_t>(st.st_size) == static_cast<uint64_t>(info.file_size);
}

static bool load_meta_file(const char* meta_path, PhotoInfo* out_info) {
    if (!meta_path || !out_info) return false;

    FILE* f = fopen(meta_path, "rb");
    if (!f) {
        ESP_LOGW(kTag, "Failed to open meta file: %s", meta_path);
        return false;
    }

    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char json_buf[4096];
    if (len <= 0 || static_cast<size_t>(len) >= sizeof(json_buf)) {
        fclose(f);
        ESP_LOGW(kTag, "Invalid meta file size: %s", meta_path);
        return false;
    }

    size_t read_len = fread(json_buf, 1, static_cast<size_t>(len), f);
    fclose(f);
    if (read_len != static_cast<size_t>(len)) {
        ESP_LOGW(kTag, "Short read for meta file: %s", meta_path);
        return false;
    }
    json_buf[read_len] = '\0';

    cJSON* root = cJSON_Parse(json_buf);
    if (!root) {
        ESP_LOGW(kTag, "Failed to parse meta JSON: %s", meta_path);
        return false;
    }

    memset(out_info, 0, sizeof(*out_info));
    cJSON* item = nullptr;

    item = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (cJSON_IsString(item) && item->valuestring) {
        strlcpy(out_info->id, item->valuestring, sizeof(out_info->id));
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "title");
    if (cJSON_IsString(item) && item->valuestring) {
        strlcpy(out_info->title, item->valuestring, sizeof(out_info->title));
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "date");
    if (cJSON_IsString(item) && item->valuestring) {
        strlcpy(out_info->date, item->valuestring, sizeof(out_info->date));
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "location");
    if (cJSON_IsString(item) && item->valuestring) {
        strlcpy(out_info->location, item->valuestring, sizeof(out_info->location));
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "body");
    if (cJSON_IsString(item) && item->valuestring) {
        strlcpy(out_info->body, item->valuestring, sizeof(out_info->body));
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "width");
    if (cJSON_IsNumber(item)) out_info->width = static_cast<uint16_t>(item->valueint);
    item = cJSON_GetObjectItemCaseSensitive(root, "height");
    if (cJSON_IsNumber(item)) out_info->height = static_cast<uint16_t>(item->valueint);
    item = cJSON_GetObjectItemCaseSensitive(root, "file_size");
    if (cJSON_IsNumber(item) && item->valuedouble > 0 && item->valuedouble <= UINT32_MAX)
        out_info->file_size = static_cast<uint32_t>(item->valuedouble);
    item = cJSON_GetObjectItemCaseSensitive(root, "timestamp");
    if (cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble <= UINT32_MAX)
        out_info->timestamp = static_cast<uint32_t>(item->valuedouble);
    cJSON_Delete(root);
    apply_default_metadata(out_info);
    return make_photo_path(out_info->id, out_info->path);
}

static int rebuild_index_from_meta_files(void) {
    DIR* dir = opendir(kPhotoDir);
    if (!dir) {
        ESP_LOGW(kTag, "Failed to open photo dir for rebuild");
        return -1;
    }

    s_photo_count = 0;
    struct dirent* entry = nullptr;
    while ((entry = readdir(dir)) != nullptr && s_photo_count < PHOTO_MAX_PHOTOS) {
        const char* name = entry->d_name;
        size_t name_len = strlen(name);
        if (name_len < 6 || strcasecmp(name + name_len - 5, ".meta") != 0) {
            continue;
        }

        char meta_path[320];
        snprintf(meta_path, sizeof(meta_path), "%s/%s", kPhotoDir, name);

        PhotoInfo info;
        if (!load_meta_file(meta_path, &info)) {
            continue;
        }

        if (!photo_file_available(info)) {
            // Skip, but keep the file: this runs during boot, and a stat that
            // fails for any transient reason must not destroy the only other
            // record of a photo.
            ESP_LOGW(kTag, "Skipping photo metadata without a readable image: %s", info.id);
            continue;
        }
        s_photos[s_photo_count++] = info;
    }
    closedir(dir);

    save_index();
    ESP_LOGI(kTag, "Rebuilt photo index from meta files: %d photos", s_photo_count);
    return s_photo_count;
}

// Write index file.
//
// The index used to be rewritten in place ("wb" truncates first). A reset in
// that window -- a brownout during a Wi-Fi burst, a stall-guard restart, the
// settings restart -- left a short or empty index, load_index() then dropped
// every photo past the cut, and the next save made the loss permanent: every
// later slideshow wake found nothing to show and the frame never changed
// again. Write a complete copy first and swap it in; SPIFFS rename() refuses
// an existing target, hence the remove() in between, which load_index()
// recovers from.
static int write_index(const char* path) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        ESP_LOGE(kTag, "Failed to open index for writing");
        return -1;
    }

    uint32_t magic = INDEX_MAGIC;
    uint16_t version = INDEX_VERSION;
    uint16_t count = (uint16_t)s_photo_count;
    bool ok = fwrite(&magic, sizeof(magic), 1, f) == 1 &&
              fwrite(&version, sizeof(version), 1, f) == 1 &&
              fwrite(&count, sizeof(count), 1, f) == 1;
    if (ok && s_photo_count > 0) {
        ok = spiffs_io::WriteBlocks(f, s_photos, sizeof(PhotoInfo) * s_photo_count);
    }
    if (fflush(f) != 0 || fsync(fileno(f)) != 0) ok = false;
    if (fclose(f) != 0) {
        ok = false;
    }
    if (!ok) {
        ESP_LOGE(kTag, "Failed to write photo index; previous index kept");
        remove(path);
        return -1;
    }

    return 0;
}

static int save_index(void) {
    if (write_index(kIndexTmpFile) != 0 || !remove_if_present(kIndexFile)) return -1;
    if (rename(kIndexTmpFile, kIndexFile) != 0) {
        ESP_LOGE(kTag, "Failed to install new photo index");
        return -1;
    }
    return 0;
}

static int write_meta_file(const PhotoInfo* info) {
    if (!info || info->id[0] == '\0') return -1;

    cJSON* root = cJSON_CreateObject();
    if (!root) return -1;
    const bool complete = cJSON_AddStringToObject(root, "id", info->id) &&
        cJSON_AddStringToObject(root, "title", info->title) &&
        cJSON_AddStringToObject(root, "date", info->date) &&
        cJSON_AddStringToObject(root, "location", info->location) &&
        cJSON_AddStringToObject(root, "body", info->body) &&
        cJSON_AddNumberToObject(root, "width", info->width) &&
        cJSON_AddNumberToObject(root, "height", info->height) &&
        cJSON_AddNumberToObject(root, "file_size", info->file_size) &&
        cJSON_AddNumberToObject(root, "timestamp", info->timestamp) &&
        cJSON_AddStringToObject(root, "path", info->path);
    char* json_str = complete ? cJSON_PrintUnformatted(root) : nullptr;
    const bool ok = json_str && write_file(kMeta, json_str, strlen(json_str));
    cJSON_free(json_str);
    cJSON_Delete(root);
    return ok ? 0 : -1;
}

// Read index file.
//
// This runs on every boot, scheduled wakes included, so it must not write.
// Problems are resolved in memory; the .meta file kept next to every photo
// is the authority whenever the index itself cannot be trusted.
static int load_index(void) {
    FILE *f = fopen(kIndexFile, "rb");
    if (!f) {
        if (errno != ENOENT) return -1;
        // Either a fresh partition, or save_index() was interrupted between
        // removing the old index and renaming the complete new one.
        if (rename(kIndexTmpFile, kIndexFile) == 0) {
            ESP_LOGW(kTag, "Recovered photo index from an interrupted update");
            f = fopen(kIndexFile, "rb");
        }
        if (!f) {
            if (errno != ENOENT) return -1;
            s_photo_count = 0;
            return rebuild_index_from_meta_files();
        }
    }
    // A leftover copy from a write that never completed is left alone: the
    // next save_index() overwrites it, and removing a file that is normally
    // absent cost a full-partition SPIFFS name scan (~270 ms) on every boot.
    // It is only ever renamed into place when the live index is missing,
    // which save_index() allows only after the copy was written completely.

    uint32_t magic = 0;
    uint16_t version = 0;
    uint16_t count = 0;

    if (fread(&magic, sizeof(magic), 1, f) != 1 ||
        fread(&version, sizeof(version), 1, f) != 1 ||
        fread(&count, sizeof(count), 1, f) != 1) {
        fclose(f);
        ESP_LOGE(kTag, "Failed to read index header; rebuilding from meta files");
        s_photo_count = 0;
        return rebuild_index_from_meta_files();
    }

    if (magic != INDEX_MAGIC || version != INDEX_VERSION) {
        fclose(f);
        ESP_LOGW(kTag, "Index version mismatch (magic=0x%08X ver=%d), rebuilding", magic, version);
        s_photo_count = 0;
        return rebuild_index_from_meta_files();
    }

    if (count > PHOTO_MAX_PHOTOS) {
        count = PHOTO_MAX_PHOTOS;
    }

    s_photo_count = 0;
    for (int i = 0; i < count; i++) {
        PhotoInfo info = {};
        if (fread(&info, sizeof(PhotoInfo), 1, f) != 1) {
            // A short index lost every record past the cut. Dropping them and
            // saving the remainder -- the previous behaviour -- made that loss
            // permanent; the .meta files still describe every photo.
            fclose(f);
            ESP_LOGE(kTag, "Photo index truncated at record %d/%d; rebuilding from meta files",
                     i, count);
            s_photo_count = 0;
            return rebuild_index_from_meta_files();
        }
        // The index lives in writable flash and can be truncated/corrupted by
        // an interrupted update. Never pass unterminated persisted fields to
        // strcmp/stat/logging routines.
        terminate_photo_info_strings(&info);
        // No stat() of the image here. On SPIFFS every stat is a scan of the
        // whole partition for the name -- about 30 ms each, for every photo,
        // on every wake -- and the gallery loads photos transactionally and
        // already skips one whose file turns out missing or short. Never
        // delete or rewrite anything from here either: a transient failure
        // during a wake must not cost a photo for good.
        if (!make_photo_path(info.id, info.path) || info.file_size == 0) {
            ESP_LOGW(kTag, "Skipping invalid photo record in index: %s",
                     info.id[0] ? info.id : "<invalid>");
            continue;
        }
        apply_default_metadata(&info);
        s_photos[s_photo_count++] = info;
    }

    fclose(f);
    ESP_LOGI(kTag, "Loaded %d photos from index", s_photo_count);
    return 0;
}

// True when the photo partition has never been written (all 0xFF). Reads
// until the first programmed byte, so a partition with data answers quickly.
static bool partition_is_blank(void) {
    const esp_partition_t* partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, kPartitionLabel);
    if (!partition) return false;
    uint32_t chunk[256];
    for (size_t offset = 0; offset < partition->size; offset += sizeof(chunk)) {
        const size_t length =
            std::min<size_t>(sizeof(chunk), partition->size - offset);
        if (esp_partition_read(partition, offset, chunk, length) != ESP_OK) {
            return false;
        }
        for (size_t i = 0; i < length / sizeof(chunk[0]); ++i) {
            if (chunk[i] != 0xFFFFFFFFu) return false;
        }
    }
    return true;
}

// A missing stage means its rename already succeeded during an earlier pass.
static bool install_stage(const char* stage, const char* target) {
    struct stat st{};
    if (stat(stage, &st) != 0) return errno == ENOENT && stat(target, &st) == 0;
    return remove_if_present(target) && rename(stage, target) == 0;
}

static bool finish_change(const Change& change, bool index_loaded) {
    char image[PHOTO_MAX_PATH]{}, meta[PHOTO_MAX_PATH]{};
    if (!make_photo_path(change.id, image)) return false;
    snprintf(meta, sizeof(meta), "%s/%s.meta", kPhotoDir, change.id);
    switch (change.operation) {
    case 'D': {
        // Free the image before allocating a replacement index on a full volume.
        if (!remove_if_present(image) || !remove_if_present(meta)) return false;
        if (!index_loaded && load_index() < 0) return false;
        for (int i = 0; i < s_photo_count; ++i) {
            if (strcmp(s_photos[i].id, change.id) != 0) continue;
            std::move(s_photos + i + 1, s_photos + s_photo_count, s_photos + i);
            --s_photo_count;
            break;
        }
        if (save_index() != 0) return false;
        break;
    }
    case 'S':
        if (!install_stage(kPixels, image)) return false;
        [[fallthrough]];
    case 'M':
        if (!install_stage(kMeta, meta)) return false;
        [[fallthrough]];
    case 'R':
        if (!install_stage(kIndex, kIndexFile)) return false;
        break;
    default:
        return false;
    }
    return remove_if_present(kMarker);
}

// The staged index is the final order. Journal only the files to remove.
struct AlbumLayout {
    char operation = 'B';
    uint8_t removed = 0;
    char ids[PHOTO_MAX_PHOTOS][sizeof(PhotoInfo::id)]{};
    size_t bytes() const { return offsetof(AlbumLayout, ids) + removed * sizeof(ids[0]); }
};

static bool finish_layout(const AlbumLayout& layout) {
    if (layout.removed > PHOTO_MAX_PHOTOS) return false;
    char path[PHOTO_MAX_PATH];
    for (unsigned i = 0; i < layout.removed; ++i)
        if (!make_photo_path(layout.ids[i], path)) return false;

    if (!install_stage(kIndex, kIndexFile)) return false;
    for (unsigned i = 0; i < layout.removed; ++i) {
        make_photo_path(layout.ids[i], path);
        if (!remove_if_present(path)) return false;
        snprintf(path, sizeof(path), "%s/%s.meta", kPhotoDir, layout.ids[i]);
        if (!remove_if_present(path)) return false;
    }
    return remove_if_present(kMarker);
}

static bool recover_change() {
    FILE* f = fopen(kMarker, "rb");
    if (!f) return errno == ENOENT;
    // A full disk may only have room to rename the existing sidecar. Its
    // validated ID then serves as the deletion journal without new data.
    const int operation = fgetc(f);
    if (operation == 'B') {
        rewind(f);
        AlbumLayout layout{};
        const size_t size = fread(&layout, 1, sizeof(layout), f);
        const bool valid = fgetc(f) == EOF && !ferror(f) && size == layout.bytes();
        fclose(f);
        return valid && finish_layout(layout);
    }
    if (operation == '{') {
        fclose(f);
        PhotoInfo saved{};
        if (!load_meta_file(kMarker, &saved)) return false;
        Change deletion{'D', {}};
        strlcpy(deletion.id, saved.id, sizeof(deletion.id));
        return finish_change(deletion, false);
    }
    rewind(f);
    Change pending{};
    const bool valid = fread(&pending, 1, sizeof(pending), f) == sizeof(pending) &&
                       fgetc(f) == EOF && !ferror(f);
    fclose(f);
    return valid && finish_change(pending, false);
}

static void discard_stages() {
    for (const char* path : {kPixels, kMeta, kIndex, kMarkerTmp}) remove_if_present(path);
}

// A reset before journal publication can leave scratch files. Reclaim them
// before the first mutation, without scanning for them on every display wake.
static void prepare_write() {
    if (s_check_stages) {
        discard_stages();
        s_check_stages = false;
    }
}

static int cancel_preparation() {
    discard_stages();
    s_initialized = false; // Reload the previous durable index on the next access.
    return -1;
}

static int publish_change(char operation, const char* id) {
    if (operation != 'D' && write_index(kIndex) != 0) return cancel_preparation();
    Change change{operation, {}};
    strlcpy(change.id, id, sizeof(change.id));
    if (!write_file(kMarkerTmp, &change, sizeof(change))) {
        remove_if_present(kMarkerTmp);
        if (operation != 'D') return cancel_preparation();
        char meta[PHOTO_MAX_PATH];
        snprintf(meta, sizeof(meta), "%s/%s.meta", kPhotoDir, id);
        PhotoInfo saved{};
        if (!load_meta_file(meta, &saved) || strcmp(saved.id, id) || rename(meta, kMarker) != 0)
            return cancel_preparation();
    } else if (rename(kMarkerTmp, kMarker) != 0) {
        return cancel_preparation();
    }
    if (finish_change(change, true)) return 0;
    s_initialized = false; // Keep the committed stages for recovery, including across reboot.
    return -1;
}

int photo_storage_init(void) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (s_initialized) {
        ESP_LOGW(kTag, "Already initialized");
        return 0;
    }

    // Mount SPIFFS. Never format automatically when the partition holds
    // data: format_if_mount_failed turned any failed mount -- a read error at
    // low battery voltage, say -- into the silent loss of every photo, after
    // which no slideshow wake had anything left to show. Only a blank
    // partition (first use) is formatted.
    esp_vfs_spiffs_conf_t conf = {
        .base_path = kBasePath,
        .partition_label = kPartitionLabel,
        .max_files = 10,
        .format_if_mount_failed = false,
    };

    esp_err_t ret = esp_spiffs_mounted(kPartitionLabel) ? ESP_OK : esp_vfs_spiffs_register(&conf);
    if (ret == ESP_FAIL && partition_is_blank()) {
        ESP_LOGW(kTag, "Photo partition is blank; formatting it for first use");
        conf.format_if_mount_failed = true;
        ret = esp_vfs_spiffs_register(&conf);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(kTag, "Failed to mount SPIFFS: %s (photos left untouched)",
                 esp_err_to_name(ret));
        return -1;
    }

    size_t total = 0, used = 0;
    ret = esp_spiffs_info(kPartitionLabel, &total, &used);
    if (ret == ESP_OK) {
        ESP_LOGI(kTag, "SPIFFS mounted: total=%d KB, used=%d KB", total / 1024, used / 1024);
    }

    // SPIFFS is flat: there is no photo directory to create. Checking the
    // mount root with stat() failed every time and cost a full-partition name
    // scan (~270 ms) on every boot.

    if (!recover_change() || load_index() < 0) return -1;

    s_initialized = true;
    ESP_LOGI(kTag, "Photo storage initialized (%d photos)", s_photo_count);
    return 0;
}

static bool load_next_id_seq(uint32_t& seq) {
    seq = 1;
    nvs_handle_t handle = 0;
    const auto opened = nvs_open(kIdNamespace, NVS_READONLY, &handle);
    if (opened != ESP_OK) return opened == ESP_ERR_NVS_NOT_FOUND;
    uint32_t value = 0;
    const auto result = nvs_get_u32(handle, kIdSeqKey, &value);
    nvs_close(handle);
    if (result == ESP_OK) seq = value ? value : 1;
    return result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND;
}

static bool store_next_id_seq(uint32_t seq) {
    nvs_handle_t handle = 0;
    if (nvs_open(kIdNamespace, NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGW(kTag, "Cannot open %s for the photo ID sequence", kIdNamespace);
        return false;
    }
    const bool saved = nvs_set_u32(handle, kIdSeqKey, seq) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return saved;
}

int photo_alloc_id(const char *prefix, char *out, size_t out_size) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!out || out_size < sizeof(PhotoInfo::id)) {
        return -1;
    }
    if (!s_initialized && photo_storage_init() != 0) {
        return -1;
    }

    char tag[5] = "ph";
    if (prefix && prefix[0] != '\0') {
        strlcpy(tag, prefix, sizeof(tag));
    }

    // The sequence is persisted before it is used, so a crash between the
    // write and the save burns an ID rather than reusing one. The index scan
    // is the backstop for the remaining case: NVS erased while the SPIFFS
    // photos survived.
    uint32_t seq;
    if (!load_next_id_seq(seq)) return -1;
    for (int attempt = 0; attempt < PHOTO_MAX_PHOTOS + 1; ++attempt) {
        snprintf(out, out_size, "%s%09lu", tag, (unsigned long)seq);
        seq = (seq == UINT32_MAX) ? 1 : seq + 1;
        bool taken = false;
        for (int i = 0; i < s_photo_count; ++i) {
            if (strcmp(s_photos[i].id, out) == 0) {
                taken = true;
                break;
            }
        }
        if (!taken) {
            if (store_next_id_seq(seq)) return 0;
            out[0] = '\0';
            return -1;
        }
        ESP_LOGW(kTag, "Photo ID %s already present; advancing sequence", out);
    }

    store_next_id_seq(seq);
    ESP_LOGE(kTag, "Could not allocate a free photo ID");
    out[0] = '\0';
    return -1;
}

int photo_save(const PhotoInfo *info, const uint8_t *data_1bpp) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!s_initialized) {
        if (photo_storage_init() != 0) {
            return -1;
        }
    }
    if (!info || !data_1bpp) {
        return -1;
    }

    char bin_path[PHOTO_MAX_PATH];
    if (!make_photo_path(info->id, bin_path)) return -1;
    int existing_index = -1;
    for (int i = 0; i < s_photo_count; ++i) {
        if (strcmp(s_photos[i].id, info->id) == 0) {
            existing_index = i;
            break;
        }
    }

    if (existing_index < 0 && s_photo_count >= PHOTO_MAX_PHOTOS) {
        ESP_LOGE(kTag, "Photo storage full (%d)", PHOTO_MAX_PHOTOS);
        return -1;
    }

    prepare_write();
    if (!info->file_size || !write_file(kPixels, data_1bpp, info->file_size)) return cancel_preparation();

    // Add to or update the in-memory index.
    PhotoInfo *entry = nullptr;
    if (existing_index >= 0) {
        entry = &s_photos[existing_index];
    } else {
        entry = &s_photos[s_photo_count];
    }
    memcpy(entry, info, sizeof(PhotoInfo));
    terminate_photo_info_strings(entry);
    strncpy(entry->path, bin_path, PHOTO_MAX_PATH - 1);
    entry->path[PHOTO_MAX_PATH - 1] = '\0';
    apply_default_metadata(entry);
    if (existing_index < 0) {
        s_photo_count++;
    }

    if (write_meta_file(entry) != 0) return cancel_preparation();
    return publish_change('S', entry->id);
}

int photo_load(const char *id, uint8_t *out_buffer, uint32_t max_size) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if ((!s_initialized && photo_storage_init() != 0) || !id || !out_buffer) {
        return -1;
    }

    // Find the photo
    for (int i = 0; i < s_photo_count; i++) {
        if (strcmp(s_photos[i].id, id) == 0) {
            if (s_photos[i].file_size > max_size) {
                ESP_LOGE(kTag, "Buffer too small: %d > %d", s_photos[i].file_size, max_size);
                return -1;
            }

            FILE *f = fopen(s_photos[i].path, "rb");
            if (!f) {
                ESP_LOGE(kTag, "Failed to open %s", s_photos[i].path);
                return -1;
            }

            size_t n = fread(out_buffer, 1, s_photos[i].file_size, f);
            fclose(f);

            if (n != s_photos[i].file_size) {
                ESP_LOGE(kTag, "Read incomplete: %d/%d", n, s_photos[i].file_size);
                return -1;
            }

            return (int)n;
        }
    }

    return -1;  // Not found
}

int photo_list(PhotoInfo *out_list, int max_count) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!out_list || max_count <= 0) return 0;
    if (!s_initialized && photo_storage_init() != 0) {
        return -1;
    }

    int n = (max_count < s_photo_count) ? max_count : s_photo_count;
    for (int i = 0; i < n; i++) {
        memcpy(&out_list[i], &s_photos[i], sizeof(PhotoInfo));
    }
    return n;
}

int photo_delete(const char *id) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!s_initialized || !id) {
        return -1;
    }

    // Find the photo
    int idx = -1;
    for (int i = 0; i < s_photo_count; i++) {
        if (strcmp(s_photos[i].id, id) == 0) {
            idx = i;
            break;
        }
    }

    if (idx < 0) {
        return -1;  // Not found
    }

    prepare_write();
    return publish_change('D', id);
}

int photo_get_count(void) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!s_initialized) {
        if (photo_storage_init() != 0) {
            return 0;
        }
    }
    return s_photo_count;
}

int photo_get_by_index(int index, PhotoInfo *out) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!s_initialized) {
        if (photo_storage_init() != 0) {
            return -1;
        }
    }
    if (!out || index < 0 || index >= s_photo_count) {
        return -1;
    }
    memcpy(out, &s_photos[index], sizeof(PhotoInfo));
    return 0;
}

int photo_get_by_id(const char *id, PhotoInfo *out) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!s_initialized) {
        if (photo_storage_init() != 0) return -1;
    }
    if (!id || !out) return -1;
    for (int i = 0; i < s_photo_count; ++i) {
        if (strcmp(s_photos[i].id, id) == 0) {
            memcpy(out, &s_photos[i], sizeof(PhotoInfo));
            return 0;
        }
    }
    return -1;
}

bool photo_exists(const char *id) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if ((!s_initialized && photo_storage_init() != 0) || !id) {
        return false;
    }
    for (int i = 0; i < s_photo_count; i++) {
        if (strcmp(s_photos[i].id, id) == 0) {
            return true;
        }
    }
    return false;
}

int photo_update_info(const char *id, const PhotoInfo *updates) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!s_initialized) {
        if (photo_storage_init() != 0) return -1;
    }
    if (!id || !updates) return -1;

    for (int i = 0; i < s_photo_count; ++i) {
        if (strcmp(s_photos[i].id, id) != 0) continue;

        prepare_write();
        strlcpy(s_photos[i].title, updates->title, sizeof(s_photos[i].title));
        strlcpy(s_photos[i].date, updates->date, sizeof(s_photos[i].date));
        strlcpy(s_photos[i].location, updates->location, sizeof(s_photos[i].location));
        strlcpy(s_photos[i].body, updates->body, sizeof(s_photos[i].body));
        apply_default_metadata(&s_photos[i]);
        if (write_meta_file(&s_photos[i]) != 0) return cancel_preparation();
        return publish_change('M', id);
    }
    return -1;
}

int photo_move(const char *id, int delta) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!s_initialized) {
        if (photo_storage_init() != 0) return -1;
    }
    if (!id || delta == 0) return -1;

    int idx = -1;
    for (int i = 0; i < s_photo_count; ++i) {
        if (strcmp(s_photos[i].id, id) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) return -1;

    const int target = idx + (delta < 0 ? -1 : 1);
    if (target < 0 || target >= s_photo_count) return -1;

    prepare_write();
    PhotoInfo tmp = s_photos[idx];
    s_photos[idx] = s_photos[target];
    s_photos[target] = tmp;
    return publish_change('R', id);
}

PhotoEditResult photo_apply_layout(const std::vector<std::string>& base, const std::vector<std::string>& keep) {
    std::lock_guard<std::recursive_mutex> lock(s_storage_mutex);
    if (!s_initialized && photo_storage_init() != 0) return PhotoEditResult::StorageError;
    if (base.size() > PHOTO_MAX_PHOTOS || keep.size() > base.size()) return PhotoEditResult::Invalid;
    AlbumLayout layout;
    for (const auto& id : base) {
        char path[PHOTO_MAX_PATH];
        if (id.size() >= sizeof(PhotoInfo::id) || id.find('\0') != id.npos ||
            !make_photo_path(id.c_str(), path) || std::count(base.begin(), base.end(), id) != 1)
            return PhotoEditResult::Invalid;
    }
    for (const auto& id : keep) {
        if (std::find(base.begin(), base.end(), id) == base.end() || std::count(keep.begin(), keep.end(), id) != 1)
            return PhotoEditResult::Invalid;
    }
    for (const auto& id : base)
        if (std::find(keep.begin(), keep.end(), id) == keep.end())
            strlcpy(layout.ids[layout.removed++], id.c_str(), sizeof(layout.ids[0]));
    auto matches = [](const auto& ids) {
        return ids.size() == size_t(s_photo_count) && std::equal(ids.begin(), ids.end(), s_photos,
            [](const std::string& id, const PhotoInfo& photo) { return id == photo.id; });
    };
    if (matches(keep)) return PhotoEditResult::Saved;
    if (!matches(base)) return PhotoEditResult::Conflict;
    prepare_write();
    for (size_t i = 0; i < keep.size(); ++i) {
        auto record = std::find_if(s_photos + i, s_photos + s_photo_count,
            [&](const PhotoInfo& photo) { return keep[i] == photo.id; });
        if (record != s_photos + i) std::swap(*record, s_photos[i]);
    }
    s_photo_count = int(keep.size());
    // Reserve the complete replacement before publishing or deleting anything.
    // On a full volume a failed attempt must still leave the original album usable.
    if (write_index(kIndex) != 0 || !write_file(kMarkerTmp, &layout, layout.bytes()) ||
        rename(kMarkerTmp, kMarker) != 0) {
        cancel_preparation();
        return PhotoEditResult::StorageError;
    }
    if (finish_layout(layout)) return PhotoEditResult::Saved;
    s_initialized = false;
    return PhotoEditResult::StorageError;
}
