#include "voice_store.h"
#include "voice_contract.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

#ifndef VOICE_DIRECTORY
#define VOICE_DIRECTORY "/spiffs"
#endif

namespace voice::store {
namespace {
constexpr size_t kMaxBytes = kRate * kSeconds * sizeof(int16_t);
constexpr char kTemporary[] = VOICE_DIRECTORY "/voice.tmp";
using File = std::unique_ptr<FILE, decltype(&fclose)>;
std::mutex store_mutex;

bool ValidIdentity(const Memo& memo) {
    return memo.id && memo.created >= 0 && memo.created <= UINT32_MAX;
}

std::string Name(const Memo& memo, const char* extension) {
    char leaf[32];
    snprintf(leaf, sizeof(leaf), "vm%08lx-%08lx.%s",
             static_cast<unsigned long>(memo.created), static_cast<unsigned long>(memo.id), extension);
    return std::string(VOICE_DIRECTORY "/") + leaf;
}

void Put32(uint8_t* out, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) out[i] = n >> (8 * i);
}

std::array<uint8_t, 44> Header(uint32_t pcm_bytes) {
    std::array<uint8_t, 44> h{};
    memcpy(h.data(), "RIFF", 4);
    Put32(h.data() + 4, pcm_bytes + 36);
    memcpy(h.data() + 8, "WAVEfmt ", 8);
    Put32(h.data() + 16, 16);
    h[20] = h[22] = 1;
    Put32(h.data() + 24, kRate);
    Put32(h.data() + 28, kRate * 2);
    h[32] = 2;
    h[34] = 16;
    memcpy(h.data() + 36, "data", 4);
    Put32(h.data() + 40, pcm_bytes);
    return h;
}

enum class FileState { Ready, Missing, Damaged, IoError };

FileState Inspect(FILE* file, size_t& bytes) {
    if (!file || fseek(file, 0, SEEK_END) != 0) return FileState::IoError;
    const long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) return FileState::IoError;
    if (size <= 44 || size > static_cast<long>(kMaxBytes + 44) || size % 2) return FileState::Damaged;
    std::array<uint8_t, 44> header;
    if (fread(header.data(), 1, header.size(), file) != header.size()) return FileState::IoError;
    if (header != Header(size - 44)) return FileState::Damaged;
    bytes = static_cast<size_t>(size);
    return FileState::Ready;
}

FileState ReadTranscript(const Memo& memo, std::string& text) {
    File file(fopen(Name(memo, "txt").c_str(), "rb"), fclose);
    if (!file) return errno == ENOENT ? FileState::Missing : FileState::IoError;
    if (fseek(file.get(), 0, SEEK_END) != 0) return FileState::IoError;
    const long size = ftell(file.get());
    if (size < 0 || fseek(file.get(), 0, SEEK_SET) != 0) return FileState::IoError;
    if (size == 0 || size > static_cast<long>(contract::kMaxTranscriptBytes)) return FileState::Damaged;
    std::string candidate(size, '\0');
    if (fread(candidate.data(), 1, size, file.get()) != static_cast<size_t>(size)) return FileState::IoError;
    if (!contract::ValidText(candidate, contract::kMaxTranscriptBytes)) return FileState::Damaged;
    text = std::move(candidate);
    return FileState::Ready;
}

bool AudioEntries(std::vector<Memo>& memos, bool clean_orphans) {
    using Dir = std::unique_ptr<DIR, decltype(&closedir)>;
    Dir dir(opendir(VOICE_DIRECTORY), closedir);
    if (!dir) return false;
    std::vector<std::string> orphan_text;
    for (;;) {
        errno = 0;
        auto* entry = readdir(dir.get());
        if (!entry) {
            if (errno) return false;
            break;
        }
        unsigned long created, id;
        char ext[4], extra;
        if (sscanf(entry->d_name, "vm%8lx-%8lx.%3[a-z]%c", &created, &id, ext, &extra) != 3 || !id) continue;
        const bool wav = strcmp(ext, "wav") == 0;
        if (!wav && (!clean_orphans || strcmp(ext, "txt") != 0)) continue;
        Memo memo;
        memo.created = created;
        memo.id = static_cast<uint32_t>(id);
        const auto path = Name(memo, ext);
        if (strcmp(strrchr(path.c_str(), '/') + 1, entry->d_name) != 0) continue;
        if (!wav) {
            // Deletion commits when the WAV is unlinked. A reset may leave
            // its text behind. Only touch canonical sidecars of missing WAVs.
            struct stat info{};
            if (stat(Name(memo, "wav").c_str(), &info) != 0) {
                if (errno != ENOENT) return false;
                orphan_text.push_back(path);
            }
            continue;
        }
        File file(fopen(path.c_str(), "rb"), fclose);
        size_t bytes = 0;
        const auto state = Inspect(file.get(), bytes);
        if (state == FileState::IoError) return false;
        if (state == FileState::Damaged) continue;  // Preserve the file for recovery.
        memo.duration_ms = (bytes - 44) * 1000 / (2 * kRate);
        memos.push_back(std::move(memo));
    }
    dir.reset();
    for (const auto& path : orphan_text) {
        if (unlink(path.c_str()) != 0 && errno != ENOENT) return false;
    }
    return true;
}

// SPIFFS cannot rename over an existing destination. Keep an invalid
// transcript until its replacement has been fully written and flushed.
bool Publish(const std::string& target, const void* header, size_t header_size,
             const void* data, size_t length, bool replace_damaged = false) {
    if (!replace_damaged) {
        struct stat st{};
        if (stat(target.c_str(), &st) == 0 || errno != ENOENT) return false;
    }
    FILE* file = fopen(kTemporary, "wb");
    if (!file) return false;
    bool ok = (!header_size || fwrite(header, 1, header_size, file) == header_size) &&
              fwrite(data, 1, length, file) == length && fflush(file) == 0 && fsync(fileno(file)) == 0;
    if (fclose(file) != 0) ok = false;
    if (ok && replace_damaged) ok = unlink(target.c_str()) == 0;
    if (ok) ok = rename(kTemporary, target.c_str()) == 0;
    if (!ok) unlink(kTemporary);
    return ok;
}
}  // namespace

void FreeBuffer::operator()(uint8_t* p) const { free(p); }
Buffer Allocate(size_t bytes) {
#ifdef ESP_PLATFORM
    return Buffer(static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
#else
    return Buffer(static_cast<uint8_t*>(malloc(bytes)));
#endif
}

bool List(std::vector<Memo>& memos) {
    std::lock_guard lock(store_mutex);
    unlink(kTemporary);
    std::vector<Memo> result;
    if (!AudioEntries(result, true)) return false;
    for (auto& memo : result) {
        if (ReadTranscript(memo, memo.transcript) == FileState::IoError) return false;
    }
    std::sort(result.begin(), result.end(), [](const Memo& a, const Memo& b) {
        return a.created != b.created ? a.created > b.created : a.id > b.id;
    });
    memos.swap(result);
    return true;
}

bool SaveAudio(const Memo& memo, const uint8_t* pcm, size_t bytes) {
    if (!ValidIdentity(memo) || !pcm || !bytes || bytes > kMaxBytes || bytes % 2) return false;
    std::lock_guard lock(store_mutex);
    std::vector<Memo> entries;
    if (!AudioEntries(entries, true) || entries.size() >= kMaxMemos ||
        std::any_of(entries.begin(), entries.end(), [&](const Memo& entry) { return entry.id == memo.id; })) {
        return false;
    }
    const auto header = Header(bytes);
    return Publish(Name(memo, "wav"), header.data(), header.size(), pcm, bytes);
}

bool LoadAudio(const Memo& memo, Buffer& wav, size_t& bytes) {
    if (!ValidIdentity(memo)) return false;
    std::lock_guard lock(store_mutex);
    File file(fopen(Name(memo, "wav").c_str(), "rb"), fclose);
    size_t size = 0;
    if (Inspect(file.get(), size) != FileState::Ready || fseek(file.get(), 0, SEEK_SET) != 0) return false;
    auto data = Allocate(size);
    if (!data || fread(data.get(), 1, size, file.get()) != size) return false;
    wav = std::move(data);
    bytes = size;
    return true;
}

bool SaveTranscript(const Memo& memo, const std::string& text) {
    if (!ValidIdentity(memo) || !contract::ValidText(text, contract::kMaxTranscriptBytes)) return false;
    std::lock_guard lock(store_mutex);
    File wav(fopen(Name(memo, "wav").c_str(), "rb"), fclose);
    size_t bytes = 0;
    if (Inspect(wav.get(), bytes) != FileState::Ready) return false;
    wav.reset();
    std::string previous;
    const auto state = ReadTranscript(memo, previous);
    if (state == FileState::Ready) return previous == text;
    if (state == FileState::IoError) return false;
    return Publish(Name(memo, "txt"), nullptr, 0, text.data(), text.size(), state == FileState::Damaged);
}

bool Remove(const Memo& memo) {
    if (!ValidIdentity(memo)) return false;
    std::lock_guard lock(store_mutex);
    if (unlink(Name(memo, "wav").c_str()) != 0 && errno != ENOENT) return false;
    return unlink(Name(memo, "txt").c_str()) == 0 || errno == ENOENT;
}
}  // namespace voice::store
