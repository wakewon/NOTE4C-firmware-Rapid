#include "common/recording_cue.h"
#include "common/reminders.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

// Inspect the sound itself: boundaries, peak level, smoothness and note order.
// The I2S, mute and recording lifecycle are checked on the device separately.
double Energy(bool start, unsigned hz, size_t begin, size_t end) {
    double real = 0, imag = 0;
    for (size_t i = begin; i < end; ++i) {
        const double phase = 2 * std::acos(-1.0) * hz * i / voice::cue::kRate;
        real += voice::cue::Sample(i, start) * std::cos(phase);
        imag += voice::cue::Sample(i, start) * std::sin(phase);
    }
    return real * real + imag * imag;
}

int main(int argc, char** argv) {
    using reminder::Sound;
    constexpr Sound modes[] = {Sound::Voice, Sound::Chime, Sound::Silent, Sound::Off};
    for (auto todo : modes) {
        for (auto calendar : modes) {
            const bool both_muted = (todo == Sound::Silent || todo == Sound::Off) &&
                                    (calendar == Sound::Silent || calendar == Sound::Off);
            assert(reminder::SharedCuesEnabled(todo, calendar) == !both_muted);
        }
    }
    assert(voice::cue::AlertSample(0) == 0);
    assert(voice::cue::AlertSample(voice::cue::kAlertSamples - 1) == 0);
    for (size_t i = voice::cue::kSamples; i < voice::cue::kSamples + voice::cue::kAlertGap; ++i)
        assert(voice::cue::AlertSample(i) == 0);
    for (bool start : {true, false}) {
        assert(voice::cue::Sample(0, start) == 0);
        assert(voice::cue::Sample(voice::cue::kSamples - 1, start) == 0);
        assert(voice::cue::Sample(voice::cue::kSamples, start) == 0);
        int peak = 0, step = 0, last = 0;
        std::array<int16_t, voice::cue::kSamples> pcm{};
        for (size_t i = 0; i < pcm.size(); ++i) {
            pcm[i] = voice::cue::Sample(i, start);
            peak = std::max(peak, std::abs(int(pcm[i])));
            step = std::max(step, std::abs(pcm[i] - last));
            last = pcm[i];
        }
        assert(peak > 1500 && peak < 4500 && step < 1600);
        const unsigned first = start ? 784 : 1047;
        const unsigned second = start ? 1047 : 784;
        assert(Energy(start, first, 0, 480) > 10 * Energy(start, second, 0, 480));
        assert(Energy(start, second, 1440, 1800) > 10 * Energy(start, first, 1440, 1800));
        // Optional raw PCM for a listening preview; tests need no output path.
        if (argc == 2) {
            const auto name = std::string(argv[1]) + (start ? "-start.pcm" : "-end.pcm");
            FILE* out = fopen(name.c_str(), "wb");
            assert(out && fwrite(pcm.data(), sizeof(pcm[0]), pcm.size(), out) == pcm.size());
            assert(fclose(out) == 0);
        }
        printf("%s cue: 120 ms, peak %d, largest step %d, smooth boundaries and note order passed\n",
               start ? "start" : "end", peak, step);
    }
}
