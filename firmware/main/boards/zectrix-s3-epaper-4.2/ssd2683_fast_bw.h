#ifndef ZECTRIX_SSD2683_FAST_BW_H
#define ZECTRIX_SSD2683_FAST_BW_H

#include <stdint.h>

namespace ssd2683_fast_bw {

// The refresh task can still be driving an old snapshot when the UI changes.
// Once the first native-colour frame is on glass, expose its original start
// time so a short dwell cannot dismiss a frame that is still being drawn.
class ColorFrameClock {
public:
    void Track(uint32_t frame) {
        if (frame != frame_) { frame_ = frame; started_us_ = 0; }
    }
    uint32_t Frame() const { return frame_; }
    void Presented(uint32_t snapshot, int64_t waveform_start_us) {
        if (snapshot && snapshot == frame_ && !started_us_) started_us_ = waveform_start_us;
    }
    int64_t Started(uint32_t frame) const { return frame && frame == frame_ ? started_us_ : 0; }
private:
    uint32_t frame_ = 0;
    int64_t started_us_ = 0;
};

enum class MenuFrame : uint8_t { Outside, Entry, Navigation };

// Coalesce menu navigation while the framebuffer can still change. An isolated
// key settles quickly; a burst follows the typist's cadence with a bounded wait.
struct MenuRefreshWindow {
    int64_t first = 0, last = 0, deadline = 0;
    void Note(int64_t now) {
        const auto gap = now - last;
        if (!deadline || gap > 260000) first = now;
        int64_t quiet = 110000;
        if (deadline && gap <= 260000)
            quiet = gap < 100000 ? 140000 : (gap > 200000 ? 240000 : gap + 40000);
        last = now;
        deadline = now + quiet < first + 500000 ? now + quiet : first + 500000;
    }
};

// A menu entry or another manual page change takes native-colour glass over
// with the inverse/restore pair. Each of the four pixels in a packed byte has
// its low bit set for red or white; glass already all black/yellow needs none.
constexpr bool NeedsPreflash(bool requested, bool glass_known, uint8_t glass_colors) {
    return requested && (!glass_known || (glass_colors & 0x55) != 0);
}

enum class RecoveryMode : uint8_t {
    Quality,
    DeferredInteraction,
    PlannerFocus,  // The UI supplies the unfocused frame when interaction expires.
};

constexpr uint32_t RecoveryDelayMs(RecoveryMode mode,
                                   uint32_t quality_ms,
                                   uint32_t deferred_ms) {
    if (mode == RecoveryMode::PlannerFocus) return 0;
    return mode == RecoveryMode::DeferredInteraction ? deferred_ms : quality_ms;
}

// Recovery delays describe how long the completed FAST_BW result remains on
// glass, not how long ago the request was queued. In particular, an
// inverse/restore pair (two waveforms at least 4 s apart) takes a good part of
// the 10 s quality delay by itself.
constexpr uint32_t RecoveryDeadlineFromCompletion(uint32_t completed_tick,
                                                  RecoveryMode mode,
                                                  uint32_t quality_delay_ticks,
                                                  uint32_t deferred_delay_ticks) {
    return completed_tick + RecoveryDelayMs(
        mode, quality_delay_ticks, deferred_delay_ticks);
}

// The fast path drives a black/yellow RAM waveform, so every semantic RawDraw
// colour (00=black, 01=white, 10=yellow, 11=red) is reduced to one of those
// two. Ink stays ink: black and red become black. Paper stays paper: white
// and yellow become yellow. The theme's selection style (white on red) thus
// reads as yellow on black, and its yellow cards keep their black text.
constexpr bool SemanticIsFastBlack(uint8_t color) {
    return color == 0x00 || color == 0x03;
}

// Four 2bpp semantic pixels -> the high nibble of a 1bpp "is black" mask
// (bit set = black), MSB first like the framebuffer.
constexpr uint8_t SemanticByteToBlackNibble(uint8_t packed) {
    uint8_t out = 0;
    for (int pixel = 0; pixel < 4; ++pixel) {
        const uint8_t color = static_cast<uint8_t>((packed >> (6 - pixel * 2)) & 0x03);
        if (SemanticIsFastBlack(color)) {
            out |= static_cast<uint8_t>(0x80U >> pixel);
        }
    }
    return out;
}

// The RAM waveform selects one of four transitions per pixel from the
// previous and next physical state: bit 1 = previous was yellow, bit 0 = next
// is yellow. Codes 0 (black->black) and 3 (yellow->yellow) are hold states;
// only 1 and 2 drive the pixel. The previous state therefore has to be what
// is really on the glass, which is why the driver tracks it explicitly.
constexpr uint8_t TransitionCode(bool old_black, bool new_black) {
    return static_cast<uint8_t>((old_black ? 0U : 2U) | (new_black ? 0U : 1U));
}

// Packs four transitions from the top nibbles of two black masks.
constexpr uint8_t EncodeTransitionByte(uint8_t old_nibble, uint8_t new_nibble) {
    uint8_t out = 0;
    for (int pixel = 0; pixel < 4; ++pixel) {
        const uint8_t bit = static_cast<uint8_t>(0x80U >> pixel);
        out = static_cast<uint8_t>((out << 2) |
                                   TransitionCode((old_nibble & bit) != 0,
                                                  (new_nibble & bit) != 0));
    }
    return out;
}

// One pixel of a single differential update, planned from the exact colour on
// the glass (any of the four, as left by a full-colour waveform) rather than
// from its black/yellow reduction. A pixel whose colour does not change holds,
// so a status-bar change over a photo leaves the photo's white and red exactly
// as the full-colour waveform drew them. A pixel that already shows the fast
// colour of the new value (yellow under a new white) also holds. Every other
// pixel is driven by the transition into its target from the opposite state,
// whatever it really was: from white or red that is the only way to make the
// controller drive it at all.
struct FastByPixelStep {
    bool old_black;
    bool new_black;
    bool driven;
    uint8_t glass_after;
};

constexpr FastByPixelStep PlanFastByPixel(uint8_t glass, uint8_t next) {
    const bool target_black = SemanticIsFastBlack(next);
    if (glass == next) {
        return {target_black, target_black, false, glass};
    }
    const bool glass_black_or_yellow = glass == 0x00 || glass == 0x02;
    if (glass_black_or_yellow && SemanticIsFastBlack(glass) == target_black) {
        return {target_black, target_black, false, glass};
    }
    return {!target_black, target_black, true,
            static_cast<uint8_t>(target_black ? 0x00 : 0x02)};
}

enum class FastByPlan : uint8_t {
    // Nothing changes in black/yellow terms: no waveform at all.
    Skip,
    // One differential waveform; unchanged pixels hold.
    Single,
    // Invert the current image, then draw the target from that state. Every
    // pixel is driven at least once, so the pair takes over glass whose state
    // is unknown (boot, a failed waveform) and clears the ghosting a large
    // page change or a long run of singles leaves.
    InverseRestore,
};

constexpr FastByPlan PlanFastByUpdate(bool cache_valid,
                                      uint32_t changed_pixels,
                                      uint32_t total_pixels,
                                      uint32_t page_change_percent,
                                      uint32_t singles_since_pair,
                                      uint32_t cleanup_interval) {
    if (!cache_valid) {
        return FastByPlan::InverseRestore;
    }
    if (changed_pixels == 0) {
        return FastByPlan::Skip;
    }
    if (static_cast<uint64_t>(changed_pixels) * 100U >=
        static_cast<uint64_t>(total_pixels) * page_change_percent) {
        return FastByPlan::InverseRestore;
    }
    if (cleanup_interval > 0 && singles_since_pair >= cleanup_interval) {
        return FastByPlan::InverseRestore;
    }
    return FastByPlan::Single;
}

// Full-colour refresh of a window. With PTLW (0x83) partial mode on, DTM
// takes the window's pixels only, row by row, and DRF drives the standard
// colour waveform there while the rest of the glass holds; it takes as long
// as a full-screen refresh (~23 s) but only the window flashes. Measured on
// the Note4C: whole-frame data sent under a window wrapped inside it as
// garbage. Every window leaves a faint one-pixel outline along its boundary,
// visible on white paper whatever the window held -- a window over unchanged
// paper drew one too -- so widening the window only moves the line; a
// whole-screen refresh removes it. The window's horizontal bounds go in steps
// of four pixels, which is one byte of the semantic 2bpp frame. Bounds are
// inclusive; x1 < x0 is empty.
struct ColorWindow {
    int16_t x0 = 0, y0 = 0, x1 = -1, y1 = -1;
    constexpr bool Empty() const { return x1 < x0 || y1 < y0; }
    constexpr uint32_t Pixels() const {
        return Empty() ? 0U : static_cast<uint32_t>(x1 - x0 + 1) * static_cast<uint32_t>(y1 - y0 + 1);
    }
    constexpr bool operator==(const ColorWindow &) const = default;
};

constexpr ColorWindow WholeScreen(int width, int height) {
    return {0, 0, static_cast<int16_t>(width - 1), static_cast<int16_t>(height - 1)};
}

constexpr ColorWindow WindowUnion(ColorWindow a, ColorWindow b) {
    if (a.Empty()) return b;
    if (b.Empty()) return a;
    return {a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0,
            a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1};
}

// Bounding window of the bytes in which two semantic 2bpp frames differ, so
// it is already aligned to PTLW's four-pixel step.
constexpr ColorWindow DiffWindow(const uint8_t *a, const uint8_t *b, int width, int height) {
    const int row_bytes = width / 4;
    int x0 = row_bytes, x1 = -1, y0 = height, y1 = -1;
    for (int y = 0; y < height; ++y) {
        const uint8_t *ra = a + y * row_bytes;
        const uint8_t *rb = b + y * row_bytes;
        int first = 0;
        while (first < row_bytes && ra[first] == rb[first]) ++first;
        if (first == row_bytes) continue;
        int last = row_bytes - 1;
        while (ra[last] == rb[last]) --last;
        if (first < x0) x0 = first;
        if (last > x1) x1 = last;
        if (y0 == height) y0 = y;
        y1 = y;
    }
    if (x1 < 0) return {};
    return {static_cast<int16_t>(x0 * 4), static_cast<int16_t>(y0),
            static_cast<int16_t>(x1 * 4 + 3), static_cast<int16_t>(y1)};
}

enum class ColorPlan : uint8_t {
    // The glass already shows the frame in native colour.
    Skip,
    // Only the window has colour debt or new content.
    Window,
    Screen,
};

// `region` covers every pixel a fast waveform left in black/yellow since the
// last colour refresh plus every pixel the new frame changes. A region over
// `max_percent` of the screen (a page change, a preflash pair) takes the whole
// screen: a window that large hides little of the flash and still leaves its
// outline. The refresh after `max_windows`
// windows in a row covers the whole screen anyway, which clears the outlines
// those windows left.
constexpr ColorPlan PlanColorRefresh(bool glass_known, ColorWindow region, uint32_t total_pixels,
                                     uint32_t max_percent, uint32_t windows_in_a_row,
                                     uint32_t max_windows) {
    if (!glass_known) return ColorPlan::Screen;
    if (region.Empty()) return ColorPlan::Skip;
    if (max_percent == 0 || windows_in_a_row >= max_windows) return ColorPlan::Screen;
    if (static_cast<uint64_t>(region.Pixels()) * 100U >
        static_cast<uint64_t>(total_pixels) * max_percent) {
        return ColorPlan::Screen;
    }
    return ColorPlan::Window;
}

// Wrap-safe for deadlines less than half the uint32_t tick range away.
constexpr bool DeadlineReached(uint32_t now, uint32_t deadline) {
    return static_cast<int32_t>(now - deadline) >= 0;
}

// A same-content FULL_COLOR is useful only when it is the first known screen
// baseline or when a non-standard FAST_BW waveform has run since the previous
// full refresh. This makes repeated explicit requests idempotent without
// suppressing the one recovery pass that removes FAST_BW colour/ghosting debt.
constexpr bool FullColorHasWork(bool four_color_panel,
                                bool previous_frame_synced,
                                bool framebuffer_changed,
                                bool fast_bw_since_full) {
    return !four_color_panel || !previous_frame_synced ||
           framebuffer_changed || fast_bw_since_full;
}

static_assert(SemanticByteToBlackNibble(0x00) == 0xF0, "black must stay black");
static_assert(SemanticByteToBlackNibble(0x55) == 0x00, "white must become yellow");
static_assert(SemanticByteToBlackNibble(0xAA) == 0x00, "yellow must stay yellow");
static_assert(SemanticByteToBlackNibble(0xFF) == 0xF0, "red must become black");
static_assert(SemanticByteToBlackNibble(0x1B) == 0x90,
              "black, white, yellow, red must map independently");
static_assert(TransitionCode(true, true) == 0, "black hold");
static_assert(TransitionCode(true, false) == 1, "black to yellow");
static_assert(TransitionCode(false, true) == 2, "yellow to black");
static_assert(TransitionCode(false, false) == 3, "yellow hold");
static_assert(EncodeTransitionByte(0xF0, 0xF0) == 0x00, "all-black hold");
static_assert(EncodeTransitionByte(0x00, 0x00) == 0xFF, "all-yellow hold");
static_assert(EncodeTransitionByte(0x00, 0xF0) == 0xAA, "yellow to black everywhere");
static_assert(EncodeTransitionByte(0xA0, 0x60) == 0x63,
              "transitions must be packed MSB first per pixel");
static_assert(!PlanFastByPixel(0x01, 0x01).driven &&
                  PlanFastByPixel(0x01, 0x01).glass_after == 0x01,
              "unchanged white must hold and stay white");
static_assert(!PlanFastByPixel(0x03, 0x03).driven &&
                  PlanFastByPixel(0x03, 0x03).glass_after == 0x03,
              "unchanged red must hold and stay red");
static_assert(!PlanFastByPixel(0x02, 0x01).driven,
              "fast yellow already shows a new white");
static_assert(!PlanFastByPixel(0x00, 0x03).driven,
              "fast black already shows a new red");
static_assert(PlanFastByPixel(0x01, 0x00).driven &&
                  !PlanFastByPixel(0x01, 0x00).old_black &&
                  PlanFastByPixel(0x01, 0x00).new_black &&
                  PlanFastByPixel(0x01, 0x00).glass_after == 0x00,
              "white to black is a yellow-to-black drive");
static_assert(PlanFastByPixel(0x03, 0x02).driven &&
                  PlanFastByPixel(0x03, 0x02).old_black &&
                  PlanFastByPixel(0x03, 0x02).glass_after == 0x02,
              "red to yellow is a black-to-yellow drive");
static_assert(PlanFastByPixel(0x03, 0x00).driven,
              "red to black must be driven, or the red would stay");
static_assert(PlanFastByPixel(0x01, 0x02).driven,
              "white to yellow must be driven, or the white would stay");
static_assert(PlanFastByUpdate(false, 0, 120000, 30, 0, 10) == FastByPlan::InverseRestore,
              "an unknown glass state must be taken over with a pair");
static_assert(PlanFastByUpdate(true, 0, 120000, 30, 0, 10) == FastByPlan::Skip,
              "no black/yellow change must not run a waveform");
static_assert(PlanFastByUpdate(true, 100, 120000, 30, 0, 10) == FastByPlan::Single,
              "a small change is one differential waveform");
static_assert(PlanFastByUpdate(true, 36000, 120000, 30, 0, 10) == FastByPlan::InverseRestore,
              "a page change at the threshold uses a pair");
static_assert(PlanFastByUpdate(true, 100, 120000, 30, 10, 10) == FastByPlan::InverseRestore,
              "the cleanup interval forces a pair");
static_assert(PlanFastByUpdate(true, 100, 120000, 30, 99, 0) == FastByPlan::Single,
              "a cleanup interval of 0 disables the cleanup pair");
static_assert(!DeadlineReached(99, 100), "deadline must not fire early");
static_assert(DeadlineReached(100, 100), "deadline must fire on equality");
static_assert(DeadlineReached(1, UINT32_MAX), "deadline comparison must handle tick wrap");
static_assert(FullColorHasWork(true, false, false, false),
              "boot must establish a full-color baseline");
static_assert(FullColorHasWork(true, true, false, true),
              "FAST_BW debt requires one same-content recovery");
static_assert(!FullColorHasWork(true, true, false, false),
              "same content after FULL_COLOR must not refresh again");
static_assert(FullColorHasWork(true, true, true, false),
              "changed content must honor an explicit full refresh");
static_assert(RecoveryDelayMs(RecoveryMode::Quality, 10000, 30000) == 10000,
              "quality mode must use its shorter recovery delay");
static_assert(RecoveryDelayMs(RecoveryMode::DeferredInteraction, 10000, 30000) == 30000,
              "menu interaction must use its deferred recovery delay");
static_assert(RecoveryDeadlineFromCompletion(14000, RecoveryMode::Quality,
                                             10000, 30000) == 24000,
              "quality dwell must start after FAST_BW completes");
static_assert(RecoveryDeadlineFromCompletion(UINT32_MAX - 4,
                                             RecoveryMode::Quality, 10, 30) == 5,
              "completion-based deadline must preserve unsigned tick wrap");

static_assert(WindowUnion({}, {4, 2, 7, 3}) == ColorWindow{4, 2, 7, 3},
              "an empty window adds nothing");
static_assert(WindowUnion({0, 10, 3, 12}, {8, 2, 11, 3}) == ColorWindow{0, 2, 11, 12},
              "a union is the bounding box of both windows");
static_assert(ColorWindow{0, 0, 3, 1}.Pixels() == 8 && ColorWindow{}.Pixels() == 0,
              "inclusive bounds");
namespace detail {
// A 32x4 frame (8 bytes per row) with the given pixels turned white.
constexpr ColorWindow DiffOfPixels(int x0, int y0, int x1, int y1) {
    uint8_t a[32] = {};
    uint8_t b[32] = {};
    b[y0 * 8 + x0 / 4] |= static_cast<uint8_t>(0x40 >> ((x0 % 4) * 2));
    b[y1 * 8 + x1 / 4] |= static_cast<uint8_t>(0x40 >> ((x1 % 4) * 2));
    return DiffWindow(a, b, 32, 4);
}
}  // namespace detail
static_assert(detail::DiffOfPixels(5, 2, 5, 2) == ColorWindow{4, 2, 7, 2},
              "one pixel widens to its whole byte");
static_assert(detail::DiffOfPixels(0, 0, 31, 3) == ColorWindow{0, 0, 31, 3},
              "opposite corners span the frame");
static_assert(detail::DiffOfPixels(13, 3, 18, 1) == ColorWindow{12, 1, 19, 3},
              "the window bounds every changed byte");
static_assert(PlanColorRefresh(false, {}, 120000, 15, 0, 4) == ColorPlan::Screen,
              "unknown glass needs the whole screen");
static_assert(PlanColorRefresh(true, {}, 120000, 15, 0, 4) == ColorPlan::Skip,
              "glass already in native colour needs nothing");
static_assert(PlanColorRefresh(true, {0, 0, 399, 44}, 120000, 15, 0, 4) == ColorPlan::Window,
              "15 % of the screen still takes a window");
static_assert(PlanColorRefresh(true, {0, 0, 399, 45}, 120000, 15, 0, 4) == ColorPlan::Screen,
              "more than 15 % takes the whole screen");
static_assert(PlanColorRefresh(true, {0, 0, 3, 0}, 120000, 15, 4, 4) == ColorPlan::Screen,
              "the refresh after four windows covers the whole screen");
static_assert(PlanColorRefresh(true, {0, 0, 3, 0}, 120000, 0, 0, 4) == ColorPlan::Screen,
              "0 % turns windows off");

}  // namespace ssd2683_fast_bw

#endif  // ZECTRIX_SSD2683_FAST_BW_H
