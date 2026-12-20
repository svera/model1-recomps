#!/usr/bin/env python3
"""Export Virtua Racing's tile-based text fonts from a model1run character-RAM dump.

The dump is 0x40000 big-endian 16-bit character-RAM words. Generate it with:
    M1_VR_LANGUAGE=1 M1_CHAR_RAM_DUMP=build/vr-font/char-ram.bin build/bin/model1run --game vr build/vr 12000 0
"""
import argparse
import json
import math
import pathlib
import struct
import zlib

WORD_COUNT = 0x40000
PALETTE_WORD_COUNT = 0x1000
ASCII_8X8 = range(0x20, 0x7f)
FONT_CODES_8X16 = range(0x20, 0x100)
FONT_8X16_BASE = (0x83 << 7) - 0x40
FONT_CODES_2X3 = range(0x20, 0x85)
RANKING_GLYPH_TABLE = 0x2f2456


def read_words(path, count=WORD_COUNT):
    data = pathlib.Path(path).read_bytes()
    if len(data) != count * 2:
        raise ValueError(f"{path}: expected {count * 2} bytes, got {len(data)}")
    return struct.unpack(f">{count}H", data)


def read_ranking_table(path):
    with pathlib.Path(path).open("rb") as source:
        source.seek(RANKING_GLYPH_TABLE)
        data = source.read(64 * 6)
    if len(data) != 64 * 6:
        raise ValueError(f"{path}: missing VR ranking glyph table at 0x{RANKING_GLYPH_TABLE:x}")
    return data


def palette_rgba(palette, tile_code, pen, palette_line_bits=0):
    if pen == 0:
        return (0, 0, 0, 0)
    line = ((tile_code >> 7) | palette_line_bits) & 0xff
    color = palette[line * 16 + pen]
    channels = []
    for shift in (0, 5, 10):
        value = (color >> shift) & 31
        value = (value << 3) | (value >> 2)
        channels.append(value if color & 0x8000 else value >> 1)
    return (*channels, 255)


def tile_pixels(words, code):
    if not 0 <= code < 0x4000:
        raise ValueError(f"tile code out of range: {code}")
    base = code * 16
    pixels = []
    for y in range(8):
        row = words[base + y * 2] << 16 | words[base + y * 2 + 1]
        pixels.append(tuple((row >> (28 - 4 * x)) & 0xf for x in range(8)))
    return pixels


def compose_tiles(words, codes, columns, rows):
    tiles = [tile_pixels(words, code) for code in codes]
    pixels = []
    for tile_y in range(rows):
        for pixel_y in range(8):
            pixels.append(tuple(
                pixel
                for tile_x in range(columns)
                for pixel in tiles[tile_y * columns + tile_x][pixel_y]
            ))
    return pixels


def make_glyph(words, codepoint, codes, columns, rows, source_code=None):
    width, height = columns * 8, rows * 8
    pixels = compose_tiles(words, codes, columns, rows)
    return {
        "codepoint": codepoint,
        "character": chr(codepoint),
        "width": width,
        "height": height,
        "advance": width,
        "bearing_x": 0,
        "bearing_y": height,
        "tile_codes": codes,
        "source_code": source_code,
        "pixels": pixels,
    }


def png_chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data +
            struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff))


def write_png(path, glyphs, width, height, palette, palette_line_bits, pen_indices=False):
    columns = 16
    rows = math.ceil(len(glyphs) / columns)
    padding = 1
    cell_width, cell_height = width + padding * 2, height + padding * 2
    image_width, image_height = columns * cell_width, rows * cell_height
    channels = 1 if pen_indices else 4
    pixels = bytearray(image_width * image_height * channels)
    for index, glyph in enumerate(glyphs):
        ox = (index % columns) * cell_width + padding
        oy = (index // columns) * cell_height + padding
        for y, row in enumerate(glyph["pixels"]):
            for x, pen in enumerate(row):
                pixel = ((oy + y) * image_width + ox + x) * channels
                if pen_indices:
                    pixels[pixel] = pen
                else:
                    tile = glyph["tile_codes"][(y // 8) * (width // 8) + x // 8]
                    pixels[pixel:pixel + 4] = bytes(palette_rgba(palette, tile, pen, palette_line_bits))

    scanlines = bytearray()
    stride = image_width * channels
    for y in range(image_height):
        scanlines.append(0)
        scanlines.extend(pixels[y * stride:(y + 1) * stride])
    data = (b"\x89PNG\r\n\x1a\n" +
            png_chunk(b"IHDR", struct.pack(">2I5B", image_width, image_height, 8,
                                            0 if pen_indices else 6, 0, 0, 0)) +
            png_chunk(b"IDAT", zlib.compress(scanlines)) +
            png_chunk(b"IEND", b""))
    pathlib.Path(path).write_bytes(data)
    return image_width, image_height, cell_width, cell_height


def write_metadata(path, font_name, glyphs, atlas, palette, palette_line_bits):
    image_width, image_height, cell_width, cell_height = atlas
    metadata = {
        "font": font_name,
        "format": "Model 1 4bpp tile character RAM",
        "atlas": {
            "file": pathlib.Path(path).with_suffix(".png").name,
            "width": image_width,
            "height": image_height,
            "columns": 16,
            "cell_width": cell_width,
            "cell_height": cell_height,
            "padding": 1,
            "color_mode": "captured_palette",
            "pen_indices_file": pathlib.Path(path).with_suffix(".pens.png").name,
            "palette_line_bits": palette_line_bits,
        },
        "glyphs": [],
    }
    lines = sorted({((tile >> 7) | palette_line_bits) & 0xff
                    for glyph in glyphs for tile in glyph["tile_codes"]})
    metadata["palettes"] = {str(line): list(palette[line * 16:(line + 1) * 16]) for line in lines}
    for index, glyph in enumerate(glyphs):
        record = {
            key: glyph[key] for key in
            ("codepoint", "character", "width", "height", "advance", "bearing_x", "bearing_y", "tile_codes")
        }
        record["foreground_pens"] = list(range(1, 16))
        if glyph["source_code"] is not None:
            record["source_code"] = glyph["source_code"]
        record.update({
            "atlas_x": (index % 16) * cell_width + 1,
            "atlas_y": (index // 16) * cell_height + 1,
            "blank": not any(pen for row in glyph["pixels"] for pen in row),
        })
        metadata["glyphs"].append(record)
    pathlib.Path(path).write_text(json.dumps(metadata, indent=2, ensure_ascii=True) + "\n")


def export_font(out_dir, name, glyphs, width, height, palette, palette_line_bits=0):
    stem = f"vr-{name}"
    png_path = out_dir / f"{stem}.png"
    json_path = out_dir / f"{stem}.json"
    pens_path = out_dir / f"{stem}.pens.png"
    atlas = write_png(png_path, glyphs, width, height, palette, palette_line_bits)
    write_png(pens_path, glyphs, width, height, palette, palette_line_bits, pen_indices=True)
    write_metadata(json_path, name, glyphs, atlas, palette, palette_line_bits)
    return png_path, pens_path, json_path


def make_font_sets(words):
    ascii_8x8 = [
        make_glyph(words, codepoint, [codepoint], 1, 1)
        for codepoint in ASCII_8X8
    ]
    ascii_8x16 = []
    for source_code in FONT_CODES_8X16:
        codepoint = source_code if source_code < 0x60 else 0xe000 + source_code
        top = (source_code * 2 + FONT_8X16_BASE) & 0x3fff
        ascii_8x16.append(make_glyph(
            words, codepoint, [top, top + 1], 1, 2,
            source_code=source_code if codepoint >= 0xe000 else None
        ))

    bank2_8x16 = [
        make_glyph(words, codepoint, [codepoint * 2 + 0xc0, codepoint * 2 + 0xc1], 1, 2)
        for codepoint in range(0x20, 0x60)
    ]

    large_fonts = []
    for selector in (8, 0xd):
        glyphs = []
        for source_code in FONT_CODES_2X3:
            is_ascii = source_code < 0x60 or 0x61 <= source_code <= 0x7a
            codepoint = source_code if is_ascii else 0xe000 + source_code
            first = (selector << 7) + (source_code - 0x20) * 6
            glyphs.append(make_glyph(
                words, codepoint, [first + i for i in range(6)], 2, 3,
                source_code=source_code if not is_ascii else None
            ))
        large_fonts.append(glyphs)
    return [
        ("8x8", ascii_8x8, 8, 8),
        ("8x16", ascii_8x16, 8, 16),
        ("8x16-bank2", bank2_8x16, 8, 16),
        ("2x3", large_fonts[0], 16, 24),
        ("2x3-bankd", large_fonts[1], 16, 24),
    ]


def make_ranking_font(words, table):
    glyphs = []
    for source_code in range(0x20, 0x60):
        mapped = (source_code in (0x20, 0x22, 0x27, 0x2d, 0x2e, 0x2f) or
                  0x30 <= source_code <= 0x39 or 0x41 <= source_code <= 0x5a)
        codepoint = source_code if mapped else 0xe000 + source_code
        offset = (source_code & 0x3f) * 6
        tiles = [0x200 | code for code in table[offset:offset + 6]]
        glyphs.append(make_glyph(words, codepoint, tiles, 2, 3, source_code=source_code))
    return glyphs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("char_ram", help="big-endian 0x40000-word character RAM dump")
    parser.add_argument("output_dir", type=pathlib.Path)
    parser.add_argument("--palette-ram", required=True, help="big-endian 0x1000-word tile palette RAM dump")
    parser.add_argument("--maincpu", help="VR maincpu.bin with the ranking glyph table")
    args = parser.parse_args()
    try:
        words = read_words(args.char_ram)
        palette = read_words(args.palette_ram, PALETTE_WORD_COUNT)
        ranking_table = read_ranking_table(args.maincpu) if args.maincpu else None
    except (OSError, ValueError) as error:
        parser.error(str(error))
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for name, glyphs, width, height in make_font_sets(words):
        output = export_font(args.output_dir, name, glyphs, width, height, palette,
                             palette_line_bits=0x80 if name == "8x16" else 0)
        print("wrote " + ", ".join(str(path) for path in output))
    if ranking_table is not None:
        output = export_font(args.output_dir, "ranking-2x3", make_ranking_font(words, ranking_table), 16, 24,
                             palette)
        print("wrote " + ", ".join(str(path) for path in output))


if __name__ == "__main__":
    main()
