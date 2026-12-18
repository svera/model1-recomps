#!/usr/bin/env python3
import json
import pathlib
import struct
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
EXTRACTOR = ROOT / "tools/games/vr/extract_font.py"
WORD_COUNT = 0x40000
FONT_8X16_BASE = ((0x83 << 7) - 0x40) & 0x3fff


class VRFontExtractTest(unittest.TestCase):
    def test_exports_composed_glyphs_png_metadata_and_bdf(self):
        words = [0] * WORD_COUNT
        # 8x8 'A': one pixel at the upper-left.
        words[ord("A") * 16] = 0x1000
        # 8x16 'A': one pixel in each tile, at opposite corners.
        top = ord("A") * 2 + FONT_8X16_BASE
        words[top * 16] = 0x0100
        words[(top + 1) * 16 + 1] = 0x0001
        # 2x3 '0': opposite corners of the first and last tile.
        digit_top = (0x8400 + 0x10 * 6) & 0x3fff
        words[digit_top * 16] = 0x8000
        words[(digit_top + 5) * 16 + 1] = 0x0001

        with tempfile.TemporaryDirectory() as temp:
            temp = pathlib.Path(temp)
            char_ram = temp / "char-ram.bin"
            char_ram.write_bytes(struct.pack(f">{WORD_COUNT}H", *words))
            output = temp / "out"
            subprocess.run(
                ["python3", str(EXTRACTOR), str(char_ram), str(output)],
                check=True,
                capture_output=True,
                text=True,
            )

            metadata = json.loads((output / "vr-8x16.json").read_text())
            glyph = next(item for item in metadata["glyphs"] if item["codepoint"] == ord("A"))
            self.assertEqual(glyph["tile_codes"], [top, top + 1])
            self.assertEqual((glyph["width"], glyph["height"], glyph["advance"]), (8, 16, 8))
            self.assertFalse(glyph["blank"])
            self.assertEqual(glyph["atlas_x"], metadata["atlas"]["cell_width"] + 1)

            bdf = (output / "vr-8x16.bdf").read_text()
            self.assertIn("STARTCHAR U+0041\nENCODING 65\n", bdf)
            self.assertIn("BBX 8 16 0 0\nBITMAP\n", bdf)
            glyph_block = bdf.split("STARTCHAR U+0041\n", 1)[1].split("ENDCHAR", 1)[0]
            bitmap = glyph_block.split("BITMAP\n", 1)[1].splitlines()
            self.assertEqual(bitmap[0], "40")
            self.assertEqual(bitmap[8], "01")

            png = (output / "vr-8x16.png").read_bytes()
            self.assertTrue(png.startswith(b"\x89PNG\r\n\x1a\n"))
            self.assertEqual(struct.unpack(">II", png[16:24]), (160, 252))
            self.assertEqual(len(metadata["glyphs"]), 224)
            self.assertNotIn(ord("a"), {item["codepoint"] for item in metadata["glyphs"]})
            extended = next(item for item in metadata["glyphs"] if item["codepoint"] == 0xE061)
            self.assertEqual(extended["source_code"], 0x61)

            small_metadata = json.loads((output / "vr-8x8.json").read_text())
            self.assertIn(ord("a"), {item["codepoint"] for item in small_metadata["glyphs"]})
            self.assertEqual(
                next(item for item in small_metadata["glyphs"] if item["codepoint"] == ord("A"))["foreground_pens"],
                [1],
            )

            large_metadata = json.loads((output / "vr-2x3.json").read_text())
            digit = next(item for item in large_metadata["glyphs"] if item["codepoint"] == ord("0"))
            self.assertEqual(digit["tile_codes"], list(range(digit_top, digit_top + 6)))
            self.assertEqual((digit["width"], digit["height"], digit["advance"]), (16, 24, 16))
            kmh_glyph = next(item for item in large_metadata["glyphs"] if item["codepoint"] == 0xE083)
            self.assertEqual(kmh_glyph["source_code"], 0x83)
            self.assertEqual(len(kmh_glyph["tile_codes"]), 6)
            large_bdf = (output / "vr-2x3.bdf").read_text()
            digit_block = large_bdf.split("STARTCHAR U+0030\n", 1)[1].split("ENDCHAR", 1)[0]
            large_bitmap = digit_block.split("BITMAP\n", 1)[1].splitlines()
            self.assertEqual(large_bitmap[0], "8000")
            self.assertEqual(large_bitmap[16], "0001")

    def test_rejects_wrong_sized_character_ram_dump(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = pathlib.Path(temp)
            dump = temp / "bad.bin"
            dump.write_bytes(b"short")
            result = subprocess.run(
                ["python3", str(EXTRACTOR), str(dump), str(temp / "out")],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("expected 524288 bytes, got 5", result.stderr)


if __name__ == "__main__":
    unittest.main()
