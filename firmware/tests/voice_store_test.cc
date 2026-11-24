#include "common/voice_contract.h"
#include "common/voice_store.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using voice::Memo;
namespace store = voice::store;
namespace fs = std::filesystem;

static Memo Recording(uint32_t id, int64_t created = 0x6d123456) {
    Memo memo;
    memo.id = id;
    memo.created = created;
    return memo;
}

static std::vector<uint8_t> Samples(size_t size) {
    std::vector<uint8_t> pcm(size);
    for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = static_cast<uint8_t>(i * 79 + 5);
    return pcm;
}

static void ListOne(const std::string& text) {
    std::vector<Memo> entries;
    assert(store::List(entries) && entries.size() == 1);
    assert(entries[0].id == 1 && entries[0].created == 0x6d123456);
    assert(entries[0].duration_ms == 100 && entries[0].transcript == text);
}

static void TestReopen(const std::vector<uint8_t>& pcm) {
    int status;
    const auto child = fork();
    assert(child >= 0);
    if (child == 0) {
        ListOne("下午三点出发。");
        store::Buffer wav;
        size_t bytes = 0;
        assert(store::LoadAudio(Recording(1), wav, bytes) && bytes == pcm.size() + 44);
        assert(voice::contract::ValidWav(wav.get(), bytes));
        assert(memcmp(wav.get() + 44, pcm.data(), pcm.size()) == 0);
        _exit(0);
    }
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void TestCorruptionAndDeletion(const std::vector<uint8_t>& pcm) {
    const char* sidecar = "vm6d123456-00000001.txt";
    const char* damaged = "vm6d123456-00000002.wav";
    std::ofstream(damaged, std::ios::binary) << "broken WAV";
    std::ofstream("voice.tmp", std::ios::binary) << "interrupted save";
    std::ofstream("planner-a.idx", std::ios::binary) << "unrelated";
    std::ofstream("vm1-1.txt", std::ios::binary) << "unrelated name";
    std::ofstream(sidecar, std::ios::binary) << "\xff";
    ListOne("");
    assert(fs::exists(damaged) && !fs::exists("voice.tmp"));
    assert(fs::exists("planner-a.idx") && fs::exists("vm1-1.txt"));
    store::Buffer wav;
    size_t bytes = 0;
    assert(!store::LoadAudio(Recording(2), wav, bytes));
    assert(!store::SaveTranscript(Recording(2), "损坏的原音"));
    assert(!store::SaveTranscript(Recording(8), "不存在的原音"));
    assert(store::SaveTranscript(Recording(1), "重新转写"));
    ListOne("重新转写");

    // Permission or I/O failure must not be treated as a missing transcript.
    assert(fs::remove(sidecar));
    assert(symlink(sidecar, sidecar) == 0);  // A deterministic ELOOP, even as root.
    std::vector<Memo> entries{Recording(999)};
    assert(!store::List(entries) && entries.size() == 1 && entries[0].id == 999);
    assert(!store::SaveTranscript(Recording(1), "不可覆盖"));
    assert(fs::remove(sidecar));

    assert(store::SaveTranscript(Recording(1), "应在删除时清理"));
    assert(unlink("vm6d123456-00000001.wav") == 0);  // Reset after deleting WAV, before sidecar.
    assert(store::List(entries) && entries.empty() && !fs::exists(sidecar));
    assert(store::Remove(Recording(1)) && store::Remove(Recording(2)));
    assert(store::SaveAudio(Recording(1), pcm.data(), pcm.size()));
    assert(store::Remove(Recording(1)) && store::Remove(Recording(1)));
    assert(store::List(entries) && entries.empty());
}

static void TestBoundsAndConcurrency() {
    const auto maximum = Samples(store::kRate * store::kSeconds * 2);
    assert(!store::SaveAudio(Recording(0), maximum.data(), 2));
    assert(!store::SaveAudio(Recording(1, -1), maximum.data(), 2));
    assert(!store::SaveAudio(Recording(1, int64_t(UINT32_MAX) + 1), maximum.data(), 2));
    assert(!store::SaveAudio(Recording(1), nullptr, 2));
    assert(!store::SaveAudio(Recording(1), maximum.data(), 0));
    assert(!store::SaveAudio(Recording(1), maximum.data(), 3));
    assert(!store::SaveAudio(Recording(1), maximum.data(), maximum.size() + 2));

    // Listing can run while a complete WAV or transcript is being staged.
    std::atomic<bool> done{false};
    std::thread browser([&] {
        do {
            std::vector<Memo> entries;
            assert(store::List(entries));
        } while (!done.load());
    });
    std::array<bool, 2> saved{};
    std::thread first([&] { saved[0] = store::SaveAudio(Recording(20), maximum.data(), maximum.size()); });
    std::thread second([&] { saved[1] = store::SaveAudio(Recording(20), maximum.data(), maximum.size()); });
    first.join();
    second.join();
    assert(saved[0] != saved[1]);
    assert(store::SaveTranscript(Recording(20), "完整录音"));
    done.store(true);
    browser.join();
    std::vector<Memo> entries;
    assert(store::List(entries) && entries.size() == 1 && entries[0].duration_ms == 30000);
    assert(!store::SaveAudio(Recording(20, 0), maximum.data(), 2));
    for (uint32_t i = 1; i < store::kMaxMemos; ++i) {
        assert(store::SaveAudio(Recording(i), maximum.data(), 2));
    }
    assert(!store::SaveAudio(Recording(100), maximum.data(), 2));
    assert(store::List(entries) && entries.size() == store::kMaxMemos);
    assert(store::Remove(Recording(1)));
    assert(store::SaveAudio(Recording(100, 0), maximum.data(), 2));
}

int main() {
    char workspace[] = "/tmp/note4c-voice-store-XXXXXX";
    assert(mkdtemp(workspace) && chdir(workspace) == 0);
    const auto pcm = Samples(3200);
    assert(store::SaveAudio(Recording(1), pcm.data(), pcm.size()));
    assert(!store::SaveAudio(Recording(1), pcm.data(), 2));
    assert(!store::SaveTranscript(Recording(1), std::string(4097, 'a')));
    assert(store::SaveTranscript(Recording(1), "下午三点出发。"));
    assert(store::SaveTranscript(Recording(1), "下午三点出发。"));
    assert(!store::SaveTranscript(Recording(1), "意外覆盖"));
    TestReopen(pcm);
    TestCorruptionAndDeletion(pcm);
    TestBoundsAndConcurrency();
    assert(chdir("/") == 0);
    fs::remove_all(workspace);
    puts("voice storage tests passed");
}
