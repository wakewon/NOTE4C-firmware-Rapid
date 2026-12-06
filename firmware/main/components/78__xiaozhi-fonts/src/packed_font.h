#pragma once

// Fonts repacked by pack_font.py from lv_font_conv output. Every glyph
// descriptor, bitmap and pixel matches what lv_font_fmt_txt returns for the
// source font (tests/packed_font_test.cc checks all code points); only the
// layout in flash differs.

#include <stdbool.h>
#include <stdint.h>

#ifdef LV_LVGL_H_INCLUDE_SIMPLE
#include "lvgl.h"
#else
#include "lvgl/lvgl.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t adv_w;  // 1/16 px, as lv_font_fmt_txt stores it
    uint16_t span;   // bitmap bytes, or 8x4 tiles in a tiled font
    uint8_t box_w;
    uint8_t box_h;
    int8_t ofs_x;
    int8_t ofs_y;
} packed_font_metrics_t;

typedef struct {
    const uint8_t* page_slot;          // 256 BMP pages; 0xFF = no glyph in the page
    const uint8_t (*page_bits)[32];    // per slot: code points present, MSB first
    const uint16_t* page_first;        // per slot: index of the page's first glyph
    const uint8_t* glyph_metrics;      // per glyph, in code point order
    const packed_font_metrics_t* metrics;
    const uint32_t* block_start;       // per 32 glyphs: offset of the first one's bitmap
    const uint8_t* bitmap;             // lv_font_fmt_txt A1 bits, or 4-byte 8x4 tiles
    const uint16_t* tiles;             // tiled fonts: each glyph's tiles, row by row; else NULL
    uint16_t glyph_count;
} packed_font_dsc_t;

bool packed_font_get_glyph_dsc(const lv_font_t* font, lv_font_glyph_dsc_t* dsc_out, uint32_t letter,
                               uint32_t letter_next);
const void* packed_font_get_glyph_bitmap(lv_font_glyph_dsc_t* dsc, lv_draw_buf_t* draw_buf);

#ifdef __cplusplus
}
#endif
