#!/usr/bin/env python3
"""Compress a web page into the gzip member that gzip_page::Send() serves.

Each source is either a plain file, embedded byte for byte, or a `.inc` file
holding the C++ string literals the firmware used to compile in: raw strings
`R"tag(...)tag"` and `#include "other.inc"` lines, concatenated in order.
Anything else in a `.inc` file is an error, so a page can never silently lose
text that the C++ compiler would have kept.

The member always has FLG=0 (no name, no comment, no extra field) and MTIME=0:
the device inflates it from offset 10 when a client does not accept gzip, and
the image should not change when nothing but the build time did.
"""

import argparse
import re
import struct
import sys
import zlib
from pathlib import Path

RAW_STRING = re.compile(r'R"([^()\\\s]{0,16})\(')
INCLUDE = re.compile(r'#include\s+"([^"]+)"')


def literal_bytes(path: Path, stack=()) -> bytes:
    if path in stack:
        raise SystemExit(f"{path}: recursive #include")
    text = path.read_text(encoding="utf-8")
    out = bytearray()
    pos = 0
    while pos < len(text):
        if text[pos].isspace():
            pos += 1
            continue
        if text.startswith("//", pos):
            end = text.find("\n", pos)
            pos = len(text) if end < 0 else end + 1
            continue
        match = INCLUDE.match(text, pos)
        if match and (pos == 0 or text[pos - 1] == "\n"):
            out += literal_bytes(path.parent / match.group(1), stack + (path,))
            pos = match.end()
            continue
        match = RAW_STRING.match(text, pos)
        if match:
            close = ")" + match.group(1) + '"'
            end = text.find(close, match.end())
            if end < 0:
                raise SystemExit(f"{path}: unterminated raw string R\"{match.group(1)}(")
            out += text[match.end():end].encode("utf-8")
            pos = end + len(close)
            continue
        line = text.count("\n", 0, pos) + 1
        raise SystemExit(f"{path}:{line}: unsupported text {text[pos:pos + 24]!r}")
    return bytes(out)


def page_bytes(sources) -> bytes:
    return b"".join(literal_bytes(src) if src.suffix == ".inc" else src.read_bytes()
                    for src in sources)


def gzip_member(data: bytes) -> bytes:
    compressor = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    deflated = compressor.compress(data) + compressor.flush()
    # ID1 ID2 CM FLG MTIME(4) XFL=2 (maximum compression) OS=255 (unknown)
    header = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\xff"
    trailer = struct.pack("<II", zlib.crc32(data) & 0xFFFFFFFF, len(data))
    return header + deflated + trailer


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("output", type=Path)
    parser.add_argument("sources", type=Path, nargs="+")
    args = parser.parse_args()

    page = page_bytes(args.sources)
    if not page or b"\0" in page:
        raise SystemExit(f"{args.output}: page is empty or contains a NUL byte")
    member = gzip_member(page)
    if zlib.decompress(member, 31) != page:
        raise SystemExit(f"{args.output}: gzip round trip failed")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(member)
    return 0


if __name__ == "__main__":
    sys.exit(main())
