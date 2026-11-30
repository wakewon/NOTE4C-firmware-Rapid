#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

// A quiet pair of overlapping, rounded notes. Pure PCM generation keeps the
// recording cues offline and avoids embedding another audio asset.
namespace voice::cue {
constexpr size_t kRate = 16000;
constexpr size_t kSamples = 1920;  // 120 ms, including the soft release
namespace detail {
constexpr int16_t kSine[] = {
    0, 3212, 6393, 9512, 12539, 15446, 18204, 20787,
    23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329,
    23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212,
    0, -3212, -6393, -9512, -12539, -15446, -18204, -20787,
    -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609,
    -32767, -32609, -32137, -31356, -30273, -28898, -27245, -25329,
    -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212,
};
inline int Sine(size_t sample, unsigned hz) {
    const uint32_t phase = static_cast<uint64_t>(sample) * hz * 64 * 65536 / kRate;
    const unsigned index = (phase >> 16) & 63;
    const int first = kSine[index], next = kSine[(index + 1) & 63];
    return first + (next - first) * static_cast<int>(phase & 65535) / 65536;
}
inline int Note(size_t age, unsigned hz, int amplitude) {
    constexpr size_t length = 1440;  // 90 ms
    constexpr size_t attack = 96;   // 6 ms, smoothstep attack
    if (age >= length) return 0;
    const int64_t a = std::min(age, attack);
    const int64_t fade_in = a * a * (3 * attack - 2 * a) * 32767 / (attack * attack * attack);
    const int64_t remaining = length - 1 - age;
    const int64_t envelope = fade_in * remaining * remaining / ((length - 1) * (length - 1));
    // A faint, faster-decaying overtone adds warmth without a sharp bell edge.
    const int harmonic = Sine(age, hz * 2) / 12 * remaining / static_cast<int64_t>(length);
    return (Sine(age, hz) + harmonic) * envelope * amplitude / (32767LL * 32767);
}
}  // namespace detail
inline int16_t Sample(size_t position, bool start) {
    constexpr size_t delay = 480;  // 30 ms between the two notes
    if (position >= kSamples) return 0;
    const unsigned first = start ? 784 : 1047;
    const unsigned second = start ? 1047 : 784;
    int value = detail::Note(position, first, 2600);
    if (position >= delay) value += detail::Note(position - delay, second, 2200);
    return static_cast<int16_t>(value);
}
constexpr size_t kAlertGap = 1600;  // 100 ms
constexpr size_t kAlertSamples = kSamples * 2 + kAlertGap;
inline int16_t AlertSample(size_t position) {
    const size_t second = kSamples + kAlertGap;
    // The reminder repeats the same soft motif, at a slightly stronger level.
    return Sample(position < second ? position : position - second, true) * 3 / 2;
}
}  // namespace voice::cue
