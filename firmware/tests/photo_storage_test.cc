// Simulate interruption at filesystem transaction boundaries using real files.
// Each child stops without running destructors. The parent reopens the store.
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>
#include "settings.h"

static const char *stop_before_rename = nullptr, *fail_open = nullptr;
static const char* stop_before_unlink = nullptr;
static int checked_unlink(const char* path) {
    if (stop_before_unlink && !strcmp(stop_before_unlink, path)) _exit(74);
    return unlink(path);
}
static int checked_rename(const char* from, const char* to) {
    if (stop_before_rename && !strcmp(stop_before_rename, from)) _exit(73);
    return rename(from, to);
}
static FILE* checked_open(const char* path, const char* mode) {
    if (fail_open && mode[0] == 'w' && !strcmp(path, fail_open)) {
        errno = ENOSPC;
        return nullptr;
    }
    return fopen(path, mode);
}
#define rename checked_rename
#define fopen checked_open
#define unlink checked_unlink
#include "common/photo_storage.cc"
#undef unlink
#undef fopen
#undef rename

// GetString performs a size query and a separate read on the same NVS key.
enum class Read { Stable, Grow, Shrink, Missing, Failed };
static Read scenario;
int nvs_set_str(nvs_handle_t, const char*, const char*) { return ESP_OK; }
int nvs_erase_key(nvs_handle_t, const char*) { return ESP_OK; }
int nvs_get_str(nvs_handle_t, const char*, char* out, size_t* length) {
    if (!out) {
        *length = scenario == Read::Grow ? 2 : 6;
        return ESP_OK;
    }
    if (scenario == Read::Missing) return ESP_ERR_NVS_NOT_FOUND;
    if (scenario == Read::Failed) return ESP_FAIL;
    if (scenario == Read::Grow) {
        scenario = Read::Stable;
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    const char* value = scenario == Read::Shrink ? "x" : "value";
    *length = strlen(value) + 1;
    memcpy(out, value, *length);
    return ESP_OK;
}

static void reboot() {
    s_initialized = false;
    s_check_stages = true;
    assert(photo_storage_init() == 0);
}
static PhotoInfo row(const char* id, const char* title) {
    PhotoInfo p{};
    strlcpy(p.id, id, sizeof(p.id));
    strlcpy(p.title, title, sizeof(p.title));
    p.width = 400;
    p.height = 300;
    p.file_size = 15000;
    return p;
}
static void verify(const char* id, const char* title, uint8_t shade) {
    PhotoInfo p{};
    assert(photo_get_by_id(id, &p) == 0 && !strcmp(p.title, title));
    std::vector<uint8_t> bytes(15000);
    assert(photo_load(id, bytes.data(), bytes.size()) == 15000);
    assert(bytes == std::vector<uint8_t>(15000, shade));
}
int main() {
    char tmp[] = "/tmp/note4-photo-test-XXXXXX";
    const auto previous = std::filesystem::current_path();
    assert(mkdtemp(tmp) && chdir(tmp) == 0);
    auto a = row("test-a", "first"), b = row("test-b", "second");
    std::vector<uint8_t> old_pixels(15000, 0x55), next_pixels(15000, 0xff);
    assert(photo_save(&a, old_pixels.data()) == 0 && photo_save(&b, old_pixels.data()) == 0);
    auto edited = row(a.id, "changed");
    for (auto stage : {kPixels, kMeta, kIndex, kMarkerTmp}) {
        fail_open = stage;
        assert(photo_save(&edited, next_pixels.data()) < 0);
        fail_open = nullptr;
        reboot();
        verify(a.id, "first", 0x55);
    }
    for (auto stage : {kMarkerTmp, kPixels, kMeta, kIndex}) {
        assert(photo_save(&a, old_pixels.data()) == 0);
        const pid_t pid = fork();
        assert(pid >= 0);
        if (!pid) {
            stop_before_rename = stage;
            photo_save(&edited, next_pixels.data());
            _exit(1);
        }
        int status;
        assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 73);
        reboot();
        if (stage == kMarkerTmp)
            verify(a.id, "first", 0x55);
        else
            verify(a.id, "changed", 0xff);
        verify(b.id, "second", 0x55);
    }
    fail_open = kIndex;
    assert(photo_move(b.id, -1) < 0);
    fail_open = nullptr;
    PhotoInfo first{};
    assert(photo_get_by_index(0, &first) == 0 && !strcmp(first.id, a.id));
    assert(photo_move(b.id, -1) == 0);
    reboot();
    assert(photo_get_by_index(0, &first) == 0 && !strcmp(first.id, b.id));
    fail_open = kIndexTmpFile;
    assert(photo_delete(a.id) < 0);
    fail_open = nullptr;
    reboot();
    assert(photo_get_count() == 1 && !photo_exists(a.id));
    verify(b.id, "second", 0x55);
    assert(photo_update_info(b.id, &edited) == 0);
    reboot();
    verify(b.id, "changed", 0x55);
    fail_open = kMarkerTmp;
    assert(photo_delete(b.id) == 0);
    fail_open = nullptr;
    reboot();
    assert(photo_get_count() == 0);
    auto c = row("test-c", "third");
    const std::vector<std::string> original{a.id, b.id, c.id}, final{c.id, a.id};
    assert(photo_save(&a, old_pixels.data()) == 0 && photo_save(&b, old_pixels.data()) == 0 &&
           photo_save(&c, next_pixels.data()) == 0);
    assert(photo_apply_layout(original, {a.id, a.id}) == PhotoEditResult::Invalid);
    assert(photo_apply_layout(original, {"absent"}) == PhotoEditResult::Invalid);
    assert(photo_apply_layout({a.id, b.id}, {}) == PhotoEditResult::Conflict);
    for (auto stage : {kIndex, kMarkerTmp}) {
        fail_open = stage;
        assert(photo_apply_layout(original, final) == PhotoEditResult::StorageError);
        fail_open = nullptr;
        assert(photo_get_count() == 3);
        assert(photo_get_by_index(0, &first) == 0 && !strcmp(first.id, a.id));
        assert(photo_exists(b.id));
    }
    char removed_path[PHOTO_MAX_PATH];
    assert(make_photo_path(b.id, removed_path));
    for (const auto* stage : {kMarkerTmp, kIndex, static_cast<const char*>(removed_path)}) {
        auto child = fork();
        assert(child >= 0);
        if (!child) {
            if (stage == removed_path) stop_before_unlink = stage;
            else stop_before_rename = stage;
            photo_apply_layout(original, final);
            _exit(1);
        }
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
        assert(WEXITSTATUS(status) == (stage == removed_path ? 74 : 73));
        reboot();
        if (stage == kMarkerTmp) {
            assert(photo_get_count() == 3 && photo_exists(b.id));
        } else {
            assert(photo_get_count() == 2 && !photo_exists(b.id));
            assert(!std::filesystem::exists(removed_path));
            assert(photo_get_by_index(0, &first) == 0 && !strcmp(first.id, c.id));
            verify(a.id, "first", 0x55);
            verify(c.id, "third", 0xff);
            if (stage == kIndex) {
                assert(photo_save(&b, old_pixels.data()) == 0);
                assert(photo_apply_layout({c.id, a.id, b.id}, original) == PhotoEditResult::Saved);
            }
        }
    }
    assert(photo_apply_layout(original, final) == PhotoEditResult::Saved);
    assert(photo_apply_layout(final, {a.id, c.id}) == PhotoEditResult::Saved);
    assert(photo_apply_layout({a.id, c.id}, {}) == PhotoEditResult::Saved);
    reboot();
    assert(photo_get_count() == 0);
    char id[16]{};
    fail_commit = true;
    assert(photo_alloc_id("qa", id, sizeof(id)) < 0 && !id[0]);
    Settings settings("test");
    for (auto r : {Read::Stable, Read::Grow, Read::Shrink, Read::Missing, Read::Failed}) {
        scenario = r;
        assert(settings.GetString("key", "default") == (r == Read::Missing || r == Read::Failed ? "default"
                                                        : r == Read::Shrink                     ? "x"
                                                                                                : "value"));
    }
    std::filesystem::current_path(previous);
    std::filesystem::remove_all(tmp);
    puts("Photo transactions, power interruptions, allocation failures and NVS read races passed.");
}
