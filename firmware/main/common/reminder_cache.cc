#include "reminder_cache.h"
#include "spiffs_writer.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

#ifndef REMINDER_DIRECTORY
#define REMINDER_DIRECTORY "/spiffs"
#endif
namespace reminder::cache {
namespace {
std::mutex mutex;
constexpr char kTmp[] = REMINDER_DIRECTORY "/remind.tmp";
constexpr size_t kHeader = 8;
std::string Path(const std::string& n) { return std::string(REMINDER_DIRECTORY "/") + n; }
uint32_t Hash(const std::vector<uint8_t>& bytes) {
    uint32_t h = 2166136261u;
    for (uint8_t b : bytes) h = (h ^ b) * 16777619u;
    return h;
}
Catalog Scan(const std::vector<std::string>& wanted, bool prune) {
    Catalog entries;
    DIR* dir = opendir(REMINDER_DIRECTORY);
    if (!dir) return entries;
    std::vector<std::string> stale;
    while (auto* item = readdir(dir)) {
        if (!IsCacheName(item->d_name)) continue;
        const std::string name(item->d_name);
        struct stat st{};
        if (stat(Path(name).c_str(), &st) != 0) continue;
        if (st.st_size <= static_cast<long>(kHeader) || st.st_size > static_cast<long>(kHeader + kCacheSampleLimit) ||
            (prune && std::find(wanted.begin(), wanted.end(), name) == wanted.end())) {
            stale.push_back(name);
        } else {
            entries.push_back({name, static_cast<size_t>(st.st_size)});
        }
    }
    closedir(dir);
    for (const auto& name : stale) unlink(Path(name).c_str());
    return entries;
}
}  // namespace
Catalog Reconcile(const std::vector<std::string>& wanted) {
    std::lock_guard lock(mutex);
    unlink(kTmp);  // Any interrupted write was never published.
    return Scan(wanted, true);
}
bool Has(const Catalog& catalog, const std::string& name) {
    return std::any_of(catalog.begin(), catalog.end(), [&](const auto& e){ return e.name == name; });
}

bool Save(const std::vector<std::string>& order, const std::string& name,
          const std::vector<int16_t>& pcm, size_t free_above_reserve) {
    const auto target = std::find(order.begin(), order.end(), name);
    if (!IsCacheName(name.c_str()) || order.size() > kCacheSlots || target == order.end() ||
        pcm.size() < 2 || pcm.size() > kCacheSampleLimit * 2) return false;
    std::vector<uint8_t> encoded(pcm.size() / 2);
    for (size_t i = 0; i < encoded.size(); ++i)
        encoded[i] = EncodeSample((int(pcm[2 * i]) + pcm[2 * i + 1]) / 2);
    std::lock_guard lock(mutex);
    const auto existing = Scan(order, false);
    if (Has(existing, name)) return true;
    size_t used = 0;
    for (const auto& e : existing) used += e.bytes;
    const size_t need = kHeader + encoded.size();
    // A newly added earlier event may displace later synthesized audio. User
    // files are never candidates, even if the photo partition is almost full.
    for (auto it = order.end(); (used + need > kCacheBytes || need > free_above_reserve) && it != target + 1;) {
        --it;
        const auto e = std::find_if(existing.begin(), existing.end(), [&](const Entry& e){return e.name == *it;});
        if (e != existing.end() && unlink(Path(e->name).c_str()) == 0) {
            used -= e->bytes;
            free_above_reserve += e->bytes;
        }
    }
    if (used + need > kCacheBytes || need > free_above_reserve) return false;
    const uint32_t hash = Hash(encoded);
    uint8_t header[kHeader] = {'G','7','1','1',uint8_t(hash),uint8_t(hash>>8),uint8_t(hash>>16),uint8_t(hash>>24)};
    FILE* f = fopen(kTmp, "wb");
    if (!f) return false;
    bool ok = fwrite(header, 1, kHeader, f) == kHeader &&
              spiffs_io::WriteBlocks(f, encoded.data(), encoded.size()) &&
              fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (fclose(f) != 0) ok = false;
    if (ok) ok = rename(kTmp, Path(name).c_str()) == 0;
    if (!ok) unlink(kTmp);
    return ok;
}

void Discard(const std::string& name) {
    if (!IsCacheName(name.c_str())) return;
    std::lock_guard lock(mutex);
    unlink(Path(name).c_str());
}
bool Load(const std::string& name, std::vector<uint8_t>& samples) {
    if (!IsCacheName(name.c_str())) return false;
    std::lock_guard lock(mutex);
    const auto path = Path(name);
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || st.st_size <= static_cast<long>(kHeader) ||
        st.st_size > static_cast<long>(kHeader + kCacheSampleLimit)) return false;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::array<uint8_t,kHeader> header{};
    samples.resize(st.st_size - kHeader);
    bool ok = fread(header.data(),1,header.size(),f) == header.size() &&
              fread(samples.data(),1,samples.size(),f) == samples.size();
    fclose(f);
    uint32_t expected = uint32_t(header[4]) | uint32_t(header[5]) << 8 |
                        uint32_t(header[6]) << 16 | uint32_t(header[7]) << 24;
    if (!ok || memcmp(header.data(), "G711", 4) || Hash(samples) != expected) {
        samples.clear();
        unlink(path.c_str());
        return false;
    }
    return true;
}
}  // namespace reminder::cache
