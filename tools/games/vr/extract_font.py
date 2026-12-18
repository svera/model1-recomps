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
ASCII_8X8 = range(0x20, 0x7f)
FONT_CODES_8X16 = range(0x20, 0x100)
FONT_8X16_BASE = (0x83 << 7) - 0x40


def read_words(path):
    data = pathlib.Path(path).read_bytes()
    if len(data) != WORD_COUNT * 2:
        raise ValueError(f"{path}: expected {WORD_COUNT * 2} bytes, got {len(data)}")
    return struct.unpack(f">{WORD_COUNT}H", data)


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


def make_glyph(words, codepoint, codes, columns, rows, source_code=None, ink_pens=(1,)):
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
        "ink_pens": ink_pens,
        "pixels": pixels,
    }


def png_chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data +
            struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff))


def write_png(path, glyphs, width, height):
    columns = 16
    rows = math.ceil(len(glyphs) / columns)
    padding = 1
    cell_width, cell_height = width + padding * 2, height + padding * 2
    image_width, image_height = columns * cell_width, rows * cell_height
    rgba = bytearray(image_width * image_height * 4)
    for index, glyph in enumerate(glyphs):
        ox = (index % columns) * cell_width + padding
        oy = (index // columns) * cell_height + padding
        for y, row in enumerate(glyph["pixels"]):
            for x, pen in enumerate(row):
                if pen in glyph["ink_pens"]:
                    pixel = ((oy + y) * image_width + ox + x) * 4
                    rgba[pixel:pixel + 4] = b"\xff\xff\xff\xff"

    scanlines = bytearray()
    stride = image_width * 4
    for y in range(image_height):
        scanlines.append(0)
        scanlines.extend(rgba[y * stride:(y + 1) * stride])
    data = (b"\x89PNG\r\n\x1a\n" +
            png_chunk(b"IHDR", struct.pack(">2I5B", image_width, image_height, 8, 6, 0, 0, 0)) +
            png_chunk(b"IDAT", zlib.compress(scanlines)) +
            png_chunk(b"IEND", b""))
    pathlib.Path(path).write_bytes(data)
    return image_width, image_height, cell_width, cell_height


def write_metadata(path, font_name, glyphs, atlas):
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
        },
        "glyphs": [],
    }
    for index, glyph in enumerate(glyphs):
        record = {
            key: glyph[key] for key in
            ("codepoint", "character", "width", "height", "advance", "bearing_x", "bearing_y", "tile_codes")
        }
        record["foreground_pens"] = list(glyph["ink_pens"])
        if glyph["source_code"] is not None:
            record["source_code"] = glyph["source_code"]
        record.update({
            "atlas_x": (index % 16) * cell_width + 1,
            "atlas_y": (index // 16) * cell_height + 1,
            "blank": not any(pen in glyph["ink_pens"] for row in glyph["pixels"] for pen in row),
        })
        metadata["glyphs"].append(record)
    pathlib.Path(path).write_text(json.dumps(metadata, indent=2, ensure_ascii=True) + "\n")


def write_bdf(path, glyphs, width, height):
    lines = [
        "STARTFONT 2.1",
        f"FONT -Model1-VR-{width}x{height}-medium-r-normal--{height}-75-75-75-c-80-ISO10646-1",
        f"SIZE {height} 72 72",
        f"FONTBOUNDINGBOX {width} {height} 0 0",
        "STARTPROPERTIES 4",
        f'FONT_ASCENT {height}',
        "FONT_DESCENT 0",
        "CHARSET_REGISTRY \"ISO10646\"",
        "CHARSET_ENCODING \"1\"",
        "ENDPROPERTIES",
        f"CHARS {len(glyphs)}",
    ]
    for glyph in glyphs:
        codepoint = glyph["codepoint"]
        lines.extend([
            f"STARTCHAR U+{codepoint:04X}",
            f"ENCODING {codepoint}",
            f"SWIDTH {round(width * 1000 / height)} 0",
            f"DWIDTH {width} 0",
            f"BBX {width} {height} 0 0",
            "BITMAP",
        ])
        for row in glyph["pixels"]:
            packed = bytearray((width + 7) // 8)
            for x, pen in enumerate(row):
                if pen in glyph["ink_pens"]:
                    packed[x // 8] |= 1 << (7 - x % 8)
            lines.append(packed.hex().upper())
        lines.append("ENDCHAR")
    lines.append("ENDFONT")
    pathlib.Path(path).write_text("\n".join(lines) + "\n")


def export_font(out_dir, name, glyphs, width, height):
    stem = f"vr-{name}"
    png_path = out_dir / f"{stem}.png"
    json_path = out_dir / f"{stem}.json"
    bdf_path = out_dir / f"{stem}.bdf"
    atlas = write_png(png_path, glyphs, width, height)
    write_metadata(json_path, name, glyphs, atlas)
    write_bdf(bdf_path, glyphs, width, height)
    return png_path, json_path, bdf_path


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

    large_symbols = []
    for digit in range(10):
        codepoint = ord("0") + digit
        first = (0x8400 + (digit + 0x10) * 6) & 0x3fff
        large_symbols.append(make_glyph(
            words, codepoint, [first + i for i in range(6)], 2, 3, ink_pens=tuple(range(1, 16))
        ))
    for source_code in (0x83, 0x84):
        codepoint = 0xe000 + source_code
        first = ((source_code - 0x20) * 6 + (8 << 7)) & 0x3fff
        large_symbols.append(make_glyph(
            words, codepoint, [first + i for i in range(6)], 2, 3, source_code=source_code,
            ink_pens=tuple(range(1, 16))
        ))
    return [
        ("8x8", ascii_8x8, 8, 8),
        ("8x16", ascii_8x16, 8, 16),
        ("2x3", large_symbols, 16, 24),
    ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("char_ram", help="big-endian 0x40000-word character RAM dump")
    parser.add_argument("output_dir", type=pathlib.Path)
    args = parser.parse_args()
    try:
        words = read_words(args.char_ram)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for name, glyphs, width, height in make_font_sets(words):
        output = export_font(args.output_dir, name, glyphs, width, height)
        print("wrote " + ", ".join(str(path) for path in output))


if __name__ == "__main__":
    main()
