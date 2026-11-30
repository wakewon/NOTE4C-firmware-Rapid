# Planner Pixel 16

This 1-bit bitmap subset is derived from the standard GNU Unifont 18.0.01 release. It preserves the original 8×16 and 16×16 glyph pixels. Identical 8×4 pixel tiles share one flash entry. Each glyph stores a little-endian 16-bit index per tile, ordered by tile row then column. Drawing reconstructs one glyph at a time in 32 bytes of task-local storage. It includes Basic Latin, Latin-1, punctuation, arrows, symbols, fullwidth forms and all 20,992 characters in the basic CJK Unified Ideographs block. [GNU Unifont](https://unifoundry.com/unifont/)

Copyright (C) 1998–2026 Roman Czyborra, Paul Hardy, Qianqian Fang, Andrew Miller, Johnnie Weaver, David Corbett, Ælla Chiana Moskopp, Rebecca Bettencourt, Minseo Lee, Ho-Seok Ee, et al. This subset is distributed under the [SIL Open Font License 1.1](OFL-1.1.txt).

To reproduce the packed data and range table from the repository root, download the [18.0.01 HEX release](https://unifoundry.com/pub/unifont/unifont-18.0.01/font-builds/unifont-18.0.01.hex.gz) and run the following command. The upstream gzip SHA-256 is `e66385c79a0b8b24a466f3129930e08a966a935b4bf3b28c6bb17a9df9bf791d`.

```sh
python3 firmware/scripts/build_planner_font.py unifont-18.0.01.hex.gz
```
