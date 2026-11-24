#include "planner_font.h"
#include <algorithm>
#include <iterator>

extern "C" const uint8_t _binary_planner_pixel_16_dat_start[];

namespace {
struct GlyphRange {
    uint16_t first;
    uint16_t last;
    uint8_t bytes_per_glyph;
    uint32_t offset;
};
constexpr GlyphRange ranges[] = {
#include "assets/planner-font/ranges.inc"
};

bool Describe(const lv_font_t* font, lv_font_glyph_dsc_t* out, uint32_t code, uint32_t) {
    const auto* range = std::lower_bound(std::begin(ranges), std::end(ranges), code,
        [](const GlyphRange& item, uint32_t value) { return item.last < value; });
    if (range == std::end(ranges) || code < range->first) return false;

    out->resolved_font = font;
    out->adv_w = out->box_w = range->bytes_per_glyph / 2;
    out->box_h = 16;
    out->ofs_x = 0;
    out->ofs_y = -2;
    out->stride = out->box_w / 8;
    out->format = LV_FONT_GLYPH_FORMAT_A1;
    out->gid.index = range->offset + (code - range->first) * range->bytes_per_glyph;
    return true;
}

const void* Bitmap(lv_font_glyph_dsc_t* glyph, struct _lv_draw_buf_t*) {
    return _binary_planner_pixel_16_dat_start + glyph->gid.index;
}
}  // namespace

const lv_font_t planner_pixel_16 = {
    .get_glyph_dsc = Describe,
    .get_glyph_bitmap = Bitmap,
    .line_height = 16,
    .base_line = 2,
    .static_bitmap = 1,
    .fallback = &SourceHanSansSC_Regular_slim,
};
