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
    out->gid.index = range->offset + (code - range->first) * (range->bytes_per_glyph / 2);
    return true;
}

const void* Bitmap(lv_font_glyph_dsc_t* glyph, struct _lv_draw_buf_t*) {
    // 每次只还原一个字形。并行绘制的任务各自持有缓冲区。
    thread_local uint8_t bitmap[32];
    const auto* index = _binary_planner_pixel_16_dat_start + glyph->gid.index;
    const int stride = glyph->stride;
    for (int row = 0; row < 16; row += 4) {
        for (int col = 0; col < stride; ++col, index += 2) {
            const unsigned tile = index[0] | (unsigned(index[1]) << 8);
            const auto* pixels = _binary_planner_pixel_16_dat_start + 4 * tile;
            for (int i = 0; i < 4; ++i) bitmap[(row + i) * stride + col] = pixels[i];
        }
    }
    return bitmap;
}
}  // namespace

const lv_font_t planner_pixel_16 = {
    .get_glyph_dsc = Describe,
    .get_glyph_bitmap = Bitmap,
    .line_height = 16,
    .base_line = 2,
    .fallback = &SourceHanSansSC_Regular_slim,
};
