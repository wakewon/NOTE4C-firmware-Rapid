#include "common/voice_input.h"

#include <cassert>
#include <cstdio>

using voice::input::Prepare;
using Pcm = std::vector<int16_t>;

static int Peak(const Pcm& pcm) {
    int peak = 0;
    for (int sample : pcm) peak = std::max(peak, std::abs(sample));
    return peak;
}

static Pcm Bursts(int amplitude, int hum = 0) {
    Pcm pcm(32000);
    for (size_t i = 0; i < pcm.size(); ++i) {
        const double phase = 2 * 3.14159265 * i / 16000;
        const int level = (i / 3200) % 2 ? amplitude : 0;
        pcm[i] = int16_t(1200 + hum * std::sin(50 * phase) + level * std::sin(400 * phase));
    }
    return pcm;
}

int main() {
    assert(!Prepare({}).Usable());
    Pcm silence(16000, 0);
    assert(!Prepare(silence).Usable() && !Peak(silence));
    Pcm bias(16000, -13000);
    assert(!Prepare(bias).Usable());
    silence[3200] = -32768;
    assert(!Prepare(silence).Usable());  // isolated switch noise
    Pcm noisy(16000);
    uint32_t seed = 7;
    for (auto& sample : noisy) {
        seed = seed * 1664525u + 1013904223u;
        sample = int(seed >> 24) - 128;
    }
    assert(!Prepare(noisy).Usable());
    auto marginal = Bursts(92);
    for (size_t i = 0; i < marginal.size(); ++i) marginal[i] += noisy[i % noisy.size()];
    const auto original = marginal;
    auto weak = Prepare(marginal);
    assert(weak.Usable() && !weak.ClearForEdits() && marginal == original);

    auto quiet = Bursts(100);
    auto levels = Prepare(quiet);
    assert(levels.Usable() && !levels.ClearForEdits());
    assert(levels.gain == 16 && Peak(quiet) > 1200 && Peak(quiet) < 2400);
    auto speech = Bursts(900, 1000);
    levels = Prepare(speech);
    assert(levels.Usable() && levels.ClearForEdits());
    assert(levels.floor < 150 && levels.active > 600);
    assert(levels.gain > 1 && Peak(speech) <= 24576);
    auto loud = Bursts(29000);
    levels = Prepare(loud);
    assert(levels.ClearForEdits() && levels.gain == 1);
    assert(Peak(loud) >= 27000);
    Pcm full(480000, -32768);
    for (size_t i = 0; i < full.size(); i += 2) full[i] = 32767;
    assert(!Prepare(full).Usable());
    puts("Voice level, gain, low-frequency rejection and edit limits passed.");
}
