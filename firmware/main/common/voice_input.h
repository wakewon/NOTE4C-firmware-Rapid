#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace voice::input {
struct Levels {
    int floor = 0;
    int active = 0;
    int gain = 1;

    // Reject silence, isolated taps and nearly steady noise. These are
    // pre-gain levels, so boosting the clip cannot authorize an edit.
    bool Usable() const { return active >= 8 && active * 10 >= floor * 13; }
    bool ClearForEdits() const { return active >= 160 && active >= floor * 3; }
};

// In-place, 16 kHz mono PCM16. Run in the submission worker, off the
// capture task, before the first upload. The WAV length never changes.
inline Levels Prepare(std::span<int16_t> pcm) {
    constexpr size_t frame = 320;  // 20 ms
    if (pcm.size() < frame * 5) return {};
    std::vector<uint16_t> levels;
    levels.reserve(pcm.size() / frame);
    // Cascade two 120 Hz Butterworth high-passes. One section still
    // leaves enough 50 Hz hum to mask soft speech in the level test.
    struct HighPass {
        float x1, x2, y1 = 0, y2 = 0;
        float Filter(float x) {
            const float y = 0.96722728f * (x - 2 * x1 + x2) + 1.93338023f * y1 - 0.93552890f * y2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            return y;
        }
    };
    const float initial = pcm.front();
    HighPass first{initial, initial}, second{};
    auto filtered = [&](int16_t sample) {
        return std::clamp(int(second.Filter(first.Filter(sample))), -32768, 32767);
    };
    int peak = 0;
    int64_t power = 0;
    size_t count = 0;
    for (int16_t sample : pcm) {
        const int value = filtered(sample);
        peak = std::max(peak, std::abs(value));
        power += value * value;
        if (++count == frame) {
            levels.push_back(static_cast<uint16_t>(std::sqrt(float(power) / frame)));
            power = 0;
            count = 0;
        }
    }
    std::sort(levels.begin(), levels.end());
    // Require several active frames, but keep a short command within
    // a long press. A single peak limits gain, never establishes speech.
    const size_t active_frames = std::clamp<size_t>(levels.size() / 20, 5, 10);
    Levels result{levels[levels.size() / 10], levels[levels.size() - active_frames]};
    // Near the noise floor the provider recovered names better from
    // the original waveform. Keep that input intact, with edits blocked.
    if (!result.Usable() || result.active * 2 < result.floor * 3) return result;
    result.gain = std::clamp(24576 / peak, 1, 16);
    first = {initial, initial};
    second = {};
    for (auto& sample : pcm)
        sample = static_cast<int16_t>(filtered(sample) * result.gain);
    return result;
}
}  // namespace voice::input
