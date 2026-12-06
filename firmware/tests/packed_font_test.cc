// Every code point of the repacked Source Han faces must read exactly as the
// lv_font_conv sources do through LVGL's own lv_font_fmt_txt.c: the glyph
// descriptor, every pixel of the raw bitmap rawdraw draws, and the A8 buffer
// LVGL's label renderer asks for. Build steps: tests/README.md.

#include <cstdio>
#include <cstring>

#include "packed_font.h"

extern "C" {
extern const lv_font_t source_medium, source_regular;
extern const lv_font_t SourceHanSansSC_Medium_slim, SourceHanSansSC_Regular_slim;

// The two lv_draw_buf calls lv_font_get_bitmap_fmt_txt() makes, for A8 with
// no stride alignment, shared by both sides of the comparison.
uint32_t lv_draw_buf_width_to_stride(uint32_t w, lv_color_format_t) { return w; }
void lv_draw_buf_flush_cache(const lv_draw_buf_t*, const lv_area_t*) {}
}

namespace {

int failures = 0;

void Fail(const char* face, uint32_t letter, const char* what) {
    if (++failures <= 20) std::printf("%s U+%04X: %s differs\n", face, static_cast<unsigned>(letter), what);
}

bool Pixel(const lv_font_glyph_dsc_t& g, const uint8_t* bits, int x, int y) {
    const int row_bits = g.stride ? g.stride * 8 : g.box_w;
    const int bit = y * row_bits + x;
    return bits[bit >> 3] & (0x80 >> (bit & 7));
}

int Compare(const char* face, const lv_font_t* source, const lv_font_t* packed) {
    int glyphs = 0;
    for (uint32_t letter = 0; letter < 0x110000; ++letter) {
        lv_font_glyph_dsc_t a{}, b{};
        const bool found_a = source->get_glyph_dsc(source, &a, letter, 0);
        const bool found_b = packed->get_glyph_dsc(packed, &b, letter, 0);
        if (found_a != found_b) Fail(face, letter, "presence");
        if (!found_a || !found_b) continue;
        ++glyphs;
        if (a.adv_w != b.adv_w || a.box_w != b.box_w || a.box_h != b.box_h || a.ofs_x != b.ofs_x ||
            a.ofs_y != b.ofs_y || a.format != b.format || a.is_placeholder != b.is_placeholder) {
            Fail(face, letter, "descriptor");
            continue;
        }
        a.resolved_font = source;
        b.resolved_font = packed;

        a.req_raw_bitmap = b.req_raw_bitmap = 1;
        const auto* bits_a = static_cast<const uint8_t*>(source->get_glyph_bitmap(&a, nullptr));
        const auto* bits_b = static_cast<const uint8_t*>(packed->get_glyph_bitmap(&b, nullptr));
        if (!bits_a != !bits_b) Fail(face, letter, "raw bitmap presence");
        if (bits_a && bits_b) {
            for (int y = 0; y < a.box_h; ++y)
                for (int x = 0; x < a.box_w; ++x)
                    if (Pixel(a, bits_a, x, y) != Pixel(b, bits_b, x, y)) {
                        Fail(face, letter, "pixel");
                        y = a.box_h;
                        break;
                    }
        }

        static uint8_t data_a[64 * 64], data_b[64 * 64];
        memset(data_a, 0x5a, sizeof(data_a));
        memset(data_b, 0x5a, sizeof(data_b));
        lv_draw_buf_t buf_a{}, buf_b{};
        buf_a.data = data_a;
        buf_b.data = data_b;
        a.req_raw_bitmap = b.req_raw_bitmap = 0;
        const void* out_a = source->get_glyph_bitmap(&a, &buf_a);
        const void* out_b = packed->get_glyph_bitmap(&b, &buf_b);
        if ((out_a == &buf_a) != (out_b == &buf_b) || !out_a != !out_b) Fail(face, letter, "A8 result");
        if (memcmp(data_a, data_b, sizeof(data_a)) != 0) Fail(face, letter, "A8 pixels");
    }
    std::printf("%s: %d glyphs compared\n", face, glyphs);
    return glyphs;
}

}  // namespace

int main() {
    const int medium = Compare("Medium", &source_medium, &SourceHanSansSC_Medium_slim);
    const int regular = Compare("Regular", &source_regular, &SourceHanSansSC_Regular_slim);
    if (medium < 6000 || regular < 6000) {
        std::printf("too few glyphs\n");
        return 1;
    }
    std::printf(failures ? "%d differences\n" : "all identical\n", failures);
    return failures != 0;
}
