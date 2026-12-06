#!/usr/bin/env python3
"""Repack an lv_font_fmt_txt 1 bpp font into the packed_font.h layout.

The source stays the C file lv_font_conv generated. Its glyph descriptors
take 16 bytes each with LV_FONT_FMT_TXT_LARGE and its 38 cmaps another
12 KB, about a quarter of each Source Han face. Here each glyph keeps one
byte, an index into the few hundred distinct metrics; a bitmap offset is
kept only for every 32nd glyph and summed from the metrics in between; and
code points are looked up in a presence bitmap per 256-code-point page.

Bitmaps stay byte for byte as they are (zero copy) unless 8x4 tiles with
duplicates shared make them smaller, which they do for the 24 px face only.
Every lookup and pixel is checked against the source before writing.
"""

import argparse
import re
import sys
from pathlib import Path

BLOCK = 32          # glyphs per stored bitmap offset; packed_font.cc relies on it
TILE_W, TILE_H = 8, 4
MAX_BOX = 32        # packed_font.cc decodes tiled glyphs into a 32x32 buffer


def parse(path: Path):
    text = path.read_text(encoding="utf-8")
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)

    def body(pattern):
        m = re.search(pattern, text, re.S)
        if not m:
            raise SystemExit(f"{path}: {pattern!r} not found")
        return m.group(1)

    def number(name):
        return int(body(r"\." + name + r"\s*=\s*(-?\d+)"))

    if number("bpp") != 1 or number("bitmap_format") != 0 or not re.search(r"\.kern_dsc\s*=\s*NULL", text):
        raise SystemExit(f"{path}: only plain 1 bpp fonts without kerning are supported")
    bitmap = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{1,2})\b", body(r"glyph_bitmap\[\]\s*=\s*\{(.*?)\};")))
    dsc = [tuple(int(v) for v in m.groups()) for m in re.finditer(
        r"\{\s*\.bitmap_index\s*=\s*(\d+),\s*\.adv_w\s*=\s*(\d+),\s*\.box_w\s*=\s*(\d+),\s*\.box_h\s*=\s*(\d+),"
        r"\s*\.ofs_x\s*=\s*(-?\d+),\s*\.ofs_y\s*=\s*(-?\d+)\s*\}", body(r"glyph_dsc\[\]\s*=\s*\{(.*?)\};"))]
    lists = {m.group(2): [int(x, 0) for x in re.findall(r"0x[0-9a-fA-F]+|\d+", m.group(3))]
             for m in re.finditer(r"static const (uint16_t|uint8_t) (\w+)\[\]\s*=\s*\{(.*?)\};", text, re.S)}
    cmaps = []
    for m in re.finditer(r"\.range_start\s*=\s*(\d+),\s*\.range_length\s*=\s*(\d+),\s*\.glyph_id_start\s*=\s*(\d+),"
                         r"\s*\.unicode_list\s*=\s*(\w+),\s*\.glyph_id_ofs_list\s*=\s*(\w+),\s*\.list_length\s*=\s*(\d+),"
                         r"\s*\.type\s*=\s*LV_FONT_FMT_TXT_CMAP_(\w+)", text):
        start, length, gid = (int(m.group(i)) for i in (1, 2, 3))
        unicode_list, list_length = lists.get(m.group(4)), int(m.group(6))
        # lv_utils_bsearch over the first list_length keys; the lists are sorted.
        keys = {key: position for position, key in enumerate(unicode_list[:list_length])} if unicode_list else None
        cmaps.append((start, length, gid, keys, lists.get(m.group(5)), m.group(7)))
    if len(cmaps) != number("cmap_num"):
        raise SystemExit(f"{path}: parsed {len(cmaps)} cmaps, font declares {number('cmap_num')}")

    font = {k: number(k) for k in ("line_height", "base_line", "underline_position", "underline_thickness")}
    font["name"] = body(r"const lv_font_t (\w+) = \{")
    return bitmap, dsc, cmaps, font


def glyph_id(cmaps, letter):
    """get_glyph_dsc_id() from lv_font_fmt_txt.c, letter for letter."""
    if letter == 0:
        return 0
    for start, length, gid, keys, ofs_list, kind in cmaps:
        rcp = (letter - start) & 0xFFFFFFFF
        if rcp >= length:
            continue
        if kind == "FORMAT0_TINY":
            return gid + rcp
        if kind == "FORMAT0_FULL":
            if ofs_list[rcp] == 0 and letter != start:
                continue
            return gid + ofs_list[rcp]
        position = keys.get(rcp)
        if position is None:
            return 0
        return gid + (position if kind == "SPARSE_TINY" else ofs_list[position])
    return 0


def rows_of(bitmap, glyph):
    """Each row of a glyph as an int, MSB = leftmost pixel."""
    index, _, w, h, _, _ = glyph
    bits = int.from_bytes(bitmap[index:index + (w * h + 7) // 8], "big") if w * h else 0
    total = ((w * h + 7) // 8) * 8
    return [(bits >> (total - (r + 1) * w)) & ((1 << w) - 1) for r in range(h)]


def tiles_of(rows, w, h):
    """8x4 tiles, left to right then top to bottom, rows padded with zeros."""
    stride = (w + 7) // 8
    padded = [(row << (stride * 8 - w)) if w else 0 for row in rows]
    out = []
    for ty in range(0, h, TILE_H):
        for tx in range(stride):
            out.append(bytes((padded[ty + i] >> ((stride - 1 - tx) * 8)) & 0xFF if ty + i < h else 0
                             for i in range(TILE_H)))
    return out


def c_array(ctype, name, values, per_line=16, fmt="{}"):
    lines = [", ".join(fmt.format(v) for v in values[i:i + per_line]) for i in range(0, len(values), per_line)]
    return f"static const {ctype} {name}[] = {{\n    " + ",\n    ".join(lines) + "\n};\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()

    bitmap, dsc, cmaps, font = parse(args.source)
    name = font["name"]

    # Glyphs in code-point order, so a glyph's index is its rank among the
    # font's code points (glyph id 0 is lv_font_conv's reserved entry).
    letters = [cp for cp in range(0x10000) if glyph_id(cmaps, cp)]
    if any(start + length > 0x10000 for start, length, *_ in cmaps) or \
            [glyph_id(cmaps, cp) for cp in letters] != list(range(1, len(letters) + 1)) or \
            len(letters) != len(dsc) - 1:
        raise SystemExit(f"{args.source}: glyph ids are not the BMP code points in order")
    glyphs = dsc[1:]
    expected = 0
    for g in glyphs:
        if g[0] != expected:
            raise SystemExit(f"{args.source}: bitmaps are not stored back to back")
        expected += (g[2] * g[3] + 7) // 8

    metrics = sorted({g[1:] for g in glyphs})
    if len(metrics) > 256:
        raise SystemExit(f"{args.source}: {len(metrics)} distinct metrics do not fit one byte")
    metric_index = {m: i for i, m in enumerate(metrics)}

    raw_size = len(bitmap)
    tile_pool, tile_numbers, glyph_tiles = {}, [], []
    for g in glyphs:
        numbers = [tile_pool.setdefault(t, len(tile_pool)) for t in tiles_of(rows_of(bitmap, g), g[2], g[3])]
        glyph_tiles.append(numbers)
        tile_numbers += numbers
    tiled_size = 4 * len(tile_pool) + 2 * len(tile_numbers)
    space = glyphs[letters.index(0x20)] if 0x20 in letters else None
    # A tab is drawn as a space twice as wide, reading past the space's own
    # bitmap; only an empty space reads the same from both layouts.
    tiled = (tiled_size < raw_size and len(tile_pool) <= 0x10000 and
             max(max(g[2], g[3]) for g in glyphs) <= MAX_BOX and (space is None or space[2] * space[3] == 0))

    def span(m):
        w, h = m[1], m[2]
        return ((w + 7) // 8) * ((h + 3) // 4) if tiled else (w * h + 7) // 8

    block_start, offset = [], 0
    for i, g in enumerate(glyphs):
        if i % BLOCK == 0:
            block_start.append(offset)
        offset += span(g[1:])

    pages = sorted({cp >> 8 for cp in letters})
    if len(pages) > 255:
        raise SystemExit(f"{args.source}: too many code point pages")
    page_slot = [0xFF] * 256
    page_bits, page_first = [], []
    for slot, page in enumerate(pages):
        page_slot[page] = slot
        members = [cp & 0xFF for cp in letters if cp >> 8 == page]
        bits = bytearray(32)
        for low in members:
            bits[low >> 3] |= 0x80 >> (low & 7)
        page_bits.append(bytes(bits))
        page_first.append(letters.index((page << 8) | members[0]))

    # Self-check: what the device will compute, against the source.
    for i, cp in enumerate(letters):
        slot = page_slot[cp >> 8]
        low = cp & 0xFF
        bits = page_bits[slot]
        rank = page_first[slot] + sum(bin(b).count("1") for b in bits[:low >> 3]) + \
            bin(bits[low >> 3] >> (8 - (low & 7))).count("1")
        assert rank == i, hex(cp)
        g = glyphs[i]
        start = block_start[i // BLOCK] + sum(span(glyphs[j][1:]) for j in range(i - i % BLOCK, i))
        if tiled:
            assert glyph_tiles[i] == tile_numbers[start:start + span(g[1:])], hex(cp)
        else:
            assert start == g[0], hex(cp)

    out = [f"/* Generated by pack_font.py from {args.source.name}; do not edit. */\n",
           '#include "packed_font.h"\n\n']
    out.append(c_array("packed_font_metrics_t", "metrics",
                       [f"{{{m[0]}, {span(m)}, {m[1]}, {m[2]}, {m[3]}, {m[4]}}}" for m in metrics], per_line=4))
    out.append(c_array("uint8_t", "glyph_metrics", [metric_index[g[1:]] for g in glyphs], per_line=24))
    out.append(c_array("uint32_t", "block_start", block_start, per_line=12))
    out.append(c_array("uint8_t", "page_slot", page_slot, per_line=32))
    out.append("static const uint8_t page_bits[][32] = {\n" + ",\n".join(
        "    {" + ", ".join(f"0x{b:02x}" for b in bits) + "}" for bits in page_bits) + "\n};\n")
    out.append(c_array("uint16_t", "page_first", page_first, per_line=16))
    if tiled:
        pool = b"".join(sorted(tile_pool, key=tile_pool.get))
        out.append(c_array("uint8_t", "glyph_bitmap", list(pool), per_line=16, fmt="0x{:02x}"))
        out.append(c_array("uint16_t", "glyph_tiles", tile_numbers, per_line=16))
    else:
        out.append(c_array("uint8_t", "glyph_bitmap", list(bitmap), per_line=16, fmt="0x{:02x}"))
    out.append(f"""
static const packed_font_dsc_t font_dsc = {{
    .page_slot = page_slot,
    .page_bits = page_bits,
    .page_first = page_first,
    .glyph_metrics = glyph_metrics,
    .metrics = metrics,
    .block_start = block_start,
    .bitmap = glyph_bitmap,
    .tiles = {"glyph_tiles" if tiled else "NULL"},
    .glyph_count = {len(glyphs)},
}};

const lv_font_t {name} = {{
    .get_glyph_dsc = packed_font_get_glyph_dsc,
    .get_glyph_bitmap = packed_font_get_glyph_bitmap,
    .line_height = {font["line_height"]},
    .base_line = {font["base_line"]},
    .subpx = LV_FONT_SUBPX_NONE,
    .underline_position = {font["underline_position"]},
    .underline_thickness = {font["underline_thickness"]},
    .dsc = &font_dsc,
    .fallback = NULL,
    .user_data = NULL,
}};
""")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("".join(out), encoding="utf-8")
    old = 16 * len(dsc) + raw_size
    new = 8 * len(metrics) + len(glyphs) + 4 * len(block_start) + 256 + 34 * len(pages) + \
        (tiled_size if tiled else raw_size)
    print(f"{name}: {len(glyphs)} glyphs, {len(metrics)} metrics, {'tiled' if tiled else 'raw'} bitmaps, "
          f"~{old} -> ~{new} bytes (cmaps excluded from the old figure)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
