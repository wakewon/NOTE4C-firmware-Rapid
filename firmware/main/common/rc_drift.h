#pragma once

#include <cstdint>

// The deep-sleep timer counts the RTC slow clock, an RC oscillator whose rate
// during a long sleep differs from its boot calibration by around 1 %. Slideshow
// and sync deadlines live in that same timebase (esp_rtc_get_time_us), so they
// need nothing. Wall-clock targets -- local midnight, a board rotation, a
// reminder -- were programmed as if RC seconds were real ones, and a fast RC
// clock woke the device that much early: ~70 s before a reminder two hours
// out, minutes before midnight, each followed by a second boot to wait out the
// rest. The PCF8563 restores the true time on every wake, so each deep sleep
// measures the ratio, and the commit converts wall seconds to RC seconds with it.
namespace rc_drift {

// RC seconds per wall second, in parts per million.
constexpr int64_t kUnity = 1000000;
// Wider than any healthy RC oscillator; a sample outside it is a clock that was
// changed during the sleep, not drift.
constexpr int64_t kMinPpm = 970000, kMaxPpm = 1030000;
// The PCF8563 reads whole seconds, so a short sleep says nothing useful.
constexpr int64_t kMinSampleWallUs = 15LL * 60 * 1000000;

// 0 when the sleep cannot be used.
constexpr int64_t SamplePpm(int64_t rc_elapsed_us, int64_t wall_elapsed_us) {
    if (wall_elapsed_us < kMinSampleWallUs || rc_elapsed_us <= 0) return 0;
    const int64_t ppm = (rc_elapsed_us * kUnity + wall_elapsed_us / 2) / wall_elapsed_us;
    return ppm < kMinPpm || ppm > kMaxPpm ? 0 : ppm;
}

// The first sample replaces the unity guess; later ones move it a quarter of
// the way, since temperature makes single sleeps vary.
constexpr int64_t Blend(int64_t current_ppm, uint32_t samples, int64_t sample_ppm) {
    if (!sample_ppm) return current_ppm;
    return samples == 0 ? sample_ppm : (3 * current_ppm + sample_ppm + 2) / 4;
}

// `early_s` aims a target that must not be missed a little before it.
constexpr int WallToRcSeconds(int wall_s, int64_t ppm, int early_s = 0) {
    if (wall_s <= 0) return wall_s;
    if (ppm < kMinPpm || ppm > kMaxPpm) ppm = kUnity;
    const int64_t rc = (static_cast<int64_t>(wall_s) * ppm + kUnity / 2) / kUnity - early_s;
    return rc < 1 ? 1 : (rc > INT32_MAX ? INT32_MAX : static_cast<int>(rc));
}

static_assert(SamplePpm(1010LL * 1000000, 1000LL * 1000000) == 1010000, "fast RC clock");
static_assert(SamplePpm(2970LL * 1000000, 3000LL * 1000000) == 990000, "slow RC clock");
static_assert(SamplePpm(600LL * 1000000, 600LL * 1000000) == 0, "too short to tell");
static_assert(SamplePpm(1500LL * 1000000, 1000LL * 1000000) == 0, "a clock change, not drift");
static_assert(Blend(kUnity, 0, 1010000) == 1010000 && Blend(1010000, 3, 1006000) == 1009000);
static_assert(Blend(1010000, 3, 0) == 1010000, "an unusable sleep changes nothing");
// A reminder two hours out on a 1 % fast clock: program 7272 RC seconds, two early.
static_assert(WallToRcSeconds(7200, 1010000, 2) == 7270);
static_assert(WallToRcSeconds(7200, kUnity) == 7200 && WallToRcSeconds(1, 990000) == 1);
static_assert(WallToRcSeconds(0, 1010000) == 0 && WallToRcSeconds(-1, 1010000) == -1, "disabled stays disabled");
static_assert(WallToRcSeconds(3, kUnity, 5) == 1 && WallToRcSeconds(100, 2000000) == 100, "bounded");

}  // namespace rc_drift
