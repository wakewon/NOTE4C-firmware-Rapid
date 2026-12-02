#include "voice_store.h"
#include "spiffs_writer.h"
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
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif
#include <opus.h>

#ifndef VOICE_DIRECTORY
#define VOICE_DIRECTORY "/spiffs"
#endif

namespace voice::store {
namespace {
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

enum class FileState { Ready, Missing, Damaged, IoError };

// A .vop starts with the original 16 kHz PCM WAV header, followed by the
// packet format version, encoder delay, checksum and fixed-size Opus packets.
// The decoder trims both the encoder lookahead and the padded final frame.
constexpr size_t kFrame = 320;  // 20 ms
constexpr int kBitrate = 24000;
constexpr size_t kPacket = kBitrate / 8 / 50;
constexpr size_t kPrefix = 8;
constexpr size_t kSmallPcm = 8192;

uint32_t Checksum(const uint8_t* p, size_t bytes, uint32_t h = 2166136261u) {
    for (size_t i = 0; i < bytes; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

// Leave CPU time for the idle task/watchdog while converting long recordings.
void YieldCodec(size_t packet) {
#ifdef ESP_PLATFORM
    if (packet % 16 == 15) vTaskDelay(1);
#else
    (void)packet;
#endif
}

size_t Pack(const uint8_t* pcm, size_t bytes, Buffer& output) {
    if (bytes < kSmallPcm) return 0;
    auto state = Allocate(opus_encoder_get_size(1));
    auto* enc = reinterpret_cast<OpusEncoder*>(state.get());
    opus_int32 delay = 0;
    if (!enc || opus_encoder_init(enc, kRate, 1, OPUS_APPLICATION_VOIP) != OPUS_OK ||
        opus_encoder_ctl(enc, OPUS_SET_BITRATE(kBitrate)) != OPUS_OK ||
        opus_encoder_ctl(enc, OPUS_SET_VBR(0)) != OPUS_OK ||
        opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(1)) != OPUS_OK ||
        opus_encoder_ctl(enc, OPUS_GET_LOOKAHEAD(&delay)) != OPUS_OK || delay < 0 || delay > int(kFrame)) return 0;
    const size_t samples = bytes / 2;
    const size_t packets = (samples + delay + kFrame - 1) / kFrame;
    const size_t size = kPrefix + packets * kPacket;
    output = Allocate(size);
    if (!output) return 0;
    auto* data = output.get();
    data[0] = 'O';
    data[1] = 1;
    data[2] = static_cast<uint8_t>(delay);
    data[3] = static_cast<uint8_t>(delay >> 8);
    for (size_t i = 0; i < packets; ++i) {
        YieldCodec(i);
        std::array<opus_int16, kFrame> block{};
        const size_t start = i * kFrame;
        if (start < samples) memcpy(block.data(), pcm + 2 * start, 2 * std::min(kFrame, samples - start));
        auto* dst = data + kPrefix + i * kPacket;
        int written = opus_encode(enc, block.data(), kFrame, dst, kPacket);
        if (written <= 0 || (written < int(kPacket) && opus_packet_pad(dst, written, kPacket) != OPUS_OK)) return 0;
    }
    Put32(data + 4, Checksum(data + kPrefix, size - kPrefix, Checksum(data, 4)));
    return size;
}

bool Unpack(const uint8_t* data, size_t size, uint8_t* pcm, size_t bytes) {
    if (size <= kPrefix || data[0] != 'O' || data[1] != 1) return false;
    const size_t delay = data[2] | (unsigned(data[3]) << 8);
    const size_t samples = bytes / 2;
    const size_t packets = (samples + delay + kFrame - 1) / kFrame;
    if (delay > kFrame || size != kPrefix + packets * kPacket) return false;
    uint8_t sum[4];
    Put32(sum, Checksum(data + kPrefix, size - kPrefix, Checksum(data, 4)));
    if (memcmp(sum, data + 4, sizeof(sum)) != 0) return false;
    auto state = Allocate(opus_decoder_get_size(1));
    auto* dec = reinterpret_cast<OpusDecoder*>(state.get());
    if (!dec || opus_decoder_init(dec, kRate, 1) != OPUS_OK) return false;
    size_t copied = 0;
    for (size_t i = 0; i < packets; ++i) {
        YieldCodec(i);
        std::array<opus_int16, kFrame> block;
        if (opus_decode(dec, data + kPrefix + i * kPacket, kPacket, block.data(), kFrame, 0) != int(kFrame))
            return false;
        const size_t skip = i == 0 ? delay : 0;
        const size_t count = std::min(kFrame - skip, samples - copied);
        memcpy(pcm + 2 * copied, block.data() + skip, 2 * count);
        copied += count;
    }
    return copied == samples;
}

File OpenAudio(const Memo& memo, bool& packed) {
    packed = false;
    File file(fopen(Name(memo, "wav").c_str(), "rb"), fclose);
    if (!file && errno == ENOENT) {
        packed = true;
        file.reset(fopen(Name(memo, "vop").c_str(), "rb"));
    }
    return file;
}

FileState Inspect(FILE* file, bool packed, size_t& bytes, size_t& stored) {
    if (!file || fseek(file, 0, SEEK_END) != 0) return FileState::IoError;
    const long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) return FileState::IoError;
    if (size <= 44 || size > static_cast<long>(kMaxPcmBytes + 44)) return FileState::Damaged;
    std::array<uint8_t, 44> header;
    if (fread(header.data(), 1, header.size(), file) != header.size()) return FileState::IoError;
    const uint32_t pcm = uint32_t(header[40]) | uint32_t(header[41]) << 8 |
                         uint32_t(header[42]) << 16 | uint32_t(header[43]) << 24;
    stored = size - header.size();
    if (!pcm || pcm % 2 || pcm > kMaxPcmBytes || header != MakeWavHeader(pcm) ||
        (packed ? stored >= pcm : stored != pcm)) return FileState::Damaged;
    if (packed) {
        const size_t minimum = kPrefix + ((pcm / 2 + kFrame - 1) / kFrame) * kPacket;
        if ((stored != minimum && stored != minimum + kPacket) || pcm < kSmallPcm) return FileState::Damaged;
    }
    bytes = pcm + header.size();
    return FileState::Ready;
}

FileState ReadTranscript(const Memo& memo, const char* ext, std::string& text) {
    File file(fopen(Name(memo, ext).c_str(), "rb"), fclose);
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

bool UnlinkIfPresent(const std::string& path) {
    return unlink(path.c_str()) == 0 || errno == ENOENT;
}

bool UnlinkSources(const Memo& memo) {
    return UnlinkIfPresent(Name(memo, "wav")) && UnlinkIfPresent(Name(memo, "vop")) &&
           UnlinkIfPresent(Name(memo, "txt"));
}

// A .req is a standalone durable transcript. A WAV and optional .txt are
// legacy/pending input. Publish the .req first, then collect both source files.
bool ReadEntries(std::vector<Memo>& memos) {
    using Dir = std::unique_ptr<DIR, decltype(&closedir)>;
    Dir dir(opendir(VOICE_DIRECTORY), closedir);
    if (!dir) return false;
    std::vector<Memo> names;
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
        if (strcmp(ext, "wav") && strcmp(ext, "vop") && strcmp(ext, "txt") && strcmp(ext, "req")) continue;
        Memo memo;
        memo.created = created;
        memo.id = static_cast<uint32_t>(id);
        const auto path = Name(memo, ext);
        if (strcmp(strrchr(path.c_str(), '/') + 1, entry->d_name) != 0) continue;
        if (std::none_of(names.begin(), names.end(), [&](const Memo& other) {
                return memo.id == other.id && memo.created == other.created;
            })) names.push_back(std::move(memo));
    }
    dir.reset();
    for (auto& memo : names) {
        const auto request = ReadTranscript(memo, "req", memo.transcript);
        if (request == FileState::IoError) return false;
        if (request == FileState::Ready) {
            if (!UnlinkSources(memo)) return false;
        } else {
            bool packed;
            auto wav = OpenAudio(memo, packed);
            if (!wav) {
                if (errno != ENOENT || !UnlinkIfPresent(Name(memo, "txt"))) return false;
                continue;
            }
            size_t bytes = 0, stored = 0;
            const auto state = Inspect(wav.get(), packed, bytes, stored);
            if (state == FileState::IoError) return false;
            if (state == FileState::Damaged) continue;
            memo.duration_ms = (bytes - 44) * 1000 / (2 * kRate);
            if (ReadTranscript(memo, "txt", memo.transcript) == FileState::IoError) return false;
        }
        memos.push_back(std::move(memo));
    }
    return true;
}

// SPIFFS cannot rename over an existing destination. Keep an invalid
// transcript until its replacement has been fully written and flushed.
bool Publish(const std::string& target, const void* header, size_t header_size,
             const void* data, size_t length, bool replace_damaged = false) {
    // The caller established absence (or a damaged transcript) under store_mutex.
    FILE* file = fopen(kTemporary, "wb");
    if (!file) return false;
    bool ok = (!header_size || fwrite(header, 1, header_size, file) == header_size) &&
              spiffs_io::WriteBlocks(file, data, length) && fflush(file) == 0 && fsync(fileno(file)) == 0;
    if (fclose(file) != 0) ok = false;
    if (ok && replace_damaged) ok = unlink(target.c_str()) == 0;
    if (ok) ok = rename(kTemporary, target.c_str()) == 0;
    if (!ok) unlink(kTemporary);
    return ok;
}
}  // namespace

size_t FullRecordingBudget() {
    // One extra packet covers the encoder lookahead, even for a full last frame.
    return kPrefix + (kMaxPcmBytes / (2 * kFrame) + 1) * kPacket;
}
size_t RecordingPcmLimit(size_t budget) {
    if (budget < kSmallPcm) return budget & ~size_t{1};
    const size_t packets = (std::min(budget, FullRecordingBudget()) - kPrefix) / kPacket;
    return (packets - 1) * kFrame * 2;
}

WavHeader MakeWavHeader(uint32_t pcm_bytes) {
    WavHeader h{};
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

void FreeBuffer::operator()(uint8_t* p) const { free(p); }
Buffer Allocate(size_t bytes) {
#ifdef ESP_PLATFORM
    return Buffer(static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
#else
    return Buffer(static_cast<uint8_t*>(malloc(bytes)));
#endif
}

void TrimBuffer(Buffer& buffer, size_t bytes) {
    // A failed shrink keeps the original, valid WAV.
#ifdef ESP_PLATFORM
    auto* smaller = heap_caps_realloc(buffer.get(), bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    auto* smaller = realloc(buffer.get(), bytes);
#endif
    if (smaller) {
        buffer.release();
        buffer.reset(static_cast<uint8_t*>(smaller));
    }
}

bool List(std::vector<Memo>& memos) {
    std::lock_guard lock(store_mutex);
    unlink(kTemporary);
    std::vector<Memo> result;
    if (!ReadEntries(result)) return false;
    std::sort(result.begin(), result.end(), [](const Memo& a, const Memo& b) {
        return a.created != b.created ? a.created > b.created : a.id > b.id;
    });
    memos.swap(result);
    return true;
}

bool SaveAudio(const Memo& memo, const uint8_t* pcm, size_t bytes, size_t raw_budget) {
    if (!ValidIdentity(memo) || !pcm || !bytes || bytes > kMaxPcmBytes || bytes % 2) return false;
    std::lock_guard lock(store_mutex);
    std::vector<Memo> entries;
    if (!ReadEntries(entries) || entries.size() >= kMaxMemos ||
        std::any_of(entries.begin(), entries.end(), [&](const Memo& entry) { return entry.id == memo.id; })) {
        return false;
    }
    // A damaged source may have been omitted from the list. Preserve either
    // representation if this identity is already on disk.
    bool existing_packed;
    if (OpenAudio(memo, existing_packed) || errno != ENOENT) return false;
    const auto header = MakeWavHeader(bytes);
    Buffer compressed;
    const size_t packed_size = Pack(pcm, bytes, compressed);
    if (packed_size) return Publish(Name(memo, "vop"), header.data(), header.size(), compressed.get(), packed_size);
    return bytes <= raw_budget && Publish(Name(memo, "wav"), header.data(), header.size(), pcm, bytes);
}

bool LoadAudio(const Memo& memo, Buffer& wav, size_t& bytes) {
    if (!ValidIdentity(memo)) return false;
    std::lock_guard lock(store_mutex);
    bool packed;
    auto file = OpenAudio(memo, packed);
    size_t size = 0, stored = 0;
    if (Inspect(file.get(), packed, size, stored) != FileState::Ready) return false;
    auto data = Allocate(size);
    if (!data) return false;
    const auto header = MakeWavHeader(size - 44);
    memcpy(data.get(), header.data(), header.size());
    if (packed) {
        auto input = Allocate(stored);
        if (!input || fread(input.get(), 1, stored, file.get()) != stored ||
            !Unpack(input.get(), stored, data.get() + header.size(), size - header.size())) return false;
    } else if (fread(data.get() + header.size(), 1, stored, file.get()) != stored) return false;
    wav = std::move(data);
    bytes = size;
    return true;
}

bool RetainTranscript(const Memo& memo, const std::string& text) {
    if (!ValidIdentity(memo) || !contract::ValidText(text, contract::kMaxTranscriptBytes)) return false;
    std::lock_guard lock(store_mutex);
    std::string previous;
    const auto request = ReadTranscript(memo, "req", previous);
    if (request == FileState::IoError) return false;
    if (request == FileState::Ready) {
        if (previous != text) return false;
    } else {
        bool packed;
        auto wav = OpenAudio(memo, packed);
        size_t bytes = 0, stored = 0;
        if (Inspect(wav.get(), packed, bytes, stored) != FileState::Ready) return false;
        wav.reset();
        if (!Publish(Name(memo, "req"), nullptr, 0, text.data(), text.size(),
                     request == FileState::Damaged)) return false;
    }
    return UnlinkSources(memo);
}

bool Remove(const Memo& memo) {
    if (!ValidIdentity(memo)) return false;
    std::lock_guard lock(store_mutex);
    return UnlinkSources(memo) && UnlinkIfPresent(Name(memo, "req"));
}
}  // namespace voice::store
