#include "packed_font.h"

namespace {

constexpr int kBlock = 32;     // pack_font.py BLOCK
constexpr int kMaxBox = 32;    // pack_font.py MAX_BOX

const packed_font_dsc_t* Dsc(const lv_font_t* font) {
    return static_cast<const packed_font_dsc_t*>(font->dsc);
}

// Index of the glyph for `letter`, or -1. Glyphs are stored in code point
// order, so the index is the number of the font's code points below it.
int GlyphIndex(const packed_font_dsc_t* f, uint32_t letter) {
    if (letter == 0 || letter > 0xFFFF) return -1;
    const uint8_t slot = f->page_slot[letter >> 8];
    if (slot == 0xFF) return -1;
    const uint8_t* bits = f->page_bits[slot];
    const unsigned low = letter & 0xFF;
    if (!(bits[low >> 3] & (0x80u >> (low & 7)))) return -1;
    int index = f->page_first[slot];
    for (unsigned i = 0; i < (low >> 3); ++i) index += __builtin_popcount(bits[i]);
    return index + __builtin_popcount(static_cast<unsigned>(bits[low >> 3]) >> (8 - (low & 7)));
}

const packed_font_metrics_t& Metrics(const packed_font_dsc_t* f, int index) {
    return f->metrics[f->glyph_metrics[index]];
}

uint32_t BitmapOffset(const packed_font_dsc_t* f, int index) {
    uint32_t offset = f->block_start[index / kBlock];
    for (int i = index - index % kBlock; i < index; ++i) offset += Metrics(f, i).span;
    return offset;
}

// A tiled glyph is rebuilt with whole-byte rows (stride = ceil(w / 8)); the
// returned pointer is valid until this task asks for the next glyph.
const uint8_t* TiledBitmap(const packed_font_dsc_t* f, int index) {
    thread_local uint8_t bitmap[kMaxBox * kMaxBox / 8];
    const auto& m = Metrics(f, index);
    const int stride = (m.box_w + 7) / 8;
    const uint16_t* tile = f->tiles + BitmapOffset(f, index);
    for (int top = 0; top < m.box_h; top += 4) {
        for (int col = 0; col < stride; ++col) {
            const uint8_t* pixels = f->bitmap + 4 * *tile++;
            for (int row = top; row < top + 4 && row < m.box_h; ++row) bitmap[row * stride + col] = pixels[row - top];
        }
    }
    return bitmap;
}

}  // namespace

// lv_font_get_glyph_dsc_fmt_txt() for a font without kerning, field for
// field, except that a tiled glyph reports its byte-aligned stride.
bool packed_font_get_glyph_dsc(const lv_font_t* font, lv_font_glyph_dsc_t* dsc_out, uint32_t letter,
                               uint32_t letter_next) {
    (void)letter_next;
    const bool is_tab = letter == '\t';
    if (is_tab) letter = ' ';
    const auto* f = Dsc(font);
    const int index = GlyphIndex(f, letter);
    if (index < 0) return false;
    const auto& m = Metrics(f, index);
    uint32_t adv_w = m.adv_w;
    if (is_tab) adv_w *= 2;
    dsc_out->adv_w = (adv_w + (1 << 3)) >> 4;
    dsc_out->box_h = m.box_h;
    dsc_out->box_w = m.box_w;
    dsc_out->ofs_x = m.ofs_x;
    dsc_out->ofs_y = m.ofs_y;
    dsc_out->stride = f->tiles ? (m.box_w + 7) / 8 : 0;
    dsc_out->format = LV_FONT_GLYPH_FORMAT_A1;
    dsc_out->is_placeholder = false;
    dsc_out->gid.index = index + 1;
    if (is_tab) dsc_out->box_w = dsc_out->box_w * 2;
    return true;
}

// The raw A1 bitmap for rawdraw (req_raw_bitmap), or LVGL's A8 conversion
// into draw_buf, as lv_font_get_bitmap_fmt_txt() does for a 1 bpp font.
const void* packed_font_get_glyph_bitmap(lv_font_glyph_dsc_t* g_dsc, lv_draw_buf_t* draw_buf) {
    if (!g_dsc->gid.index) return nullptr;
    const auto* f = Dsc(g_dsc->resolved_font);
    const int index = static_cast<int>(g_dsc->gid.index) - 1;
    const uint8_t* bits = f->tiles ? TiledBitmap(f, index) : f->bitmap + BitmapOffset(f, index);
    if (g_dsc->req_raw_bitmap) return bits;

    const auto& m = Metrics(f, index);
    if (!draw_buf || m.box_w * m.box_h == 0) return nullptr;
    const int row_bits = f->tiles ? (m.box_w + 7) / 8 * 8 : m.box_w;
    const uint32_t stride_out = lv_draw_buf_width_to_stride(m.box_w, LV_COLOR_FORMAT_A8);
    auto* out = static_cast<uint8_t*>(draw_buf->data);
    for (int y = 0; y < m.box_h; ++y, out += stride_out) {
        for (int x = 0; x < m.box_w; ++x) {
            const int bit = y * row_bits + x;
            out[x] = bits[bit >> 3] & (0x80 >> (bit & 7)) ? 0xFF : 0x00;
        }
    }
    lv_draw_buf_flush_cache(draw_buf, nullptr);
    return draw_buf;
}
