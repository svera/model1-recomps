#!/usr/bin/env python3
import importlib.util
import json
import pathlib
import struct
import subprocess
import tempfile
import unittest
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[1]
EXTRACTOR = ROOT / "tools/games/vr/extract_font.py"
WORD_COUNT = 0x40000
FONT_8X16_BASE = ((0x83 << 7) - 0x40) & 0x3fff
spec = importlib.util.spec_from_file_location("vr_extract_font", EXTRACTOR)
extract_font = importlib.util.module_from_spec(spec)
spec.loader.exec_module(extract_font)


class VRFontExtractTest(unittest.TestCase):
    def test_exports_composed_glyphs_png_and_metadata(self):
        words = [0] * WORD_COUNT
        # 8x8 'A': preserve several distinct pen indices.
        words[ord("A") * 16] = 0x12f0
        # 8x16 'A': one pixel in each tile, at opposite corners.
        top = ord("A") * 2 + FONT_8X16_BASE
        words[top * 16] = 0x0100
        words[(top + 1) * 16 + 1] = 0x0001
        # 2x3 '0': opposite corners of the first and last tile.
        digit_top = (0x8400 + 0x10 * 6) & 0x3fff
        words[digit_top * 16] = 0x8000
        words[(digit_top + 5) * 16 + 1] = 0x0001
        # Alternate 8x16 bank 'A' and 2x3 bank-D 'a'.
        bank2_top = ord("A") * 2 + 0xc0
        words[bank2_top * 16] = 0x1000
        bankd_top = (0xd << 7) + (ord("a") - 0x20) * 6
        words[(bankd_top + 3) * 16] = 0x1000

        with tempfile.TemporaryDirectory() as temp:
            temp = pathlib.Path(temp)
            char_ram = temp / "char-ram.bin"
            char_ram.write_bytes(struct.pack(f">{WORD_COUNT}H", *words))
            palette = temp / "palette-ram.bin"
            palette.write_bytes(bytes(extract_font.PALETTE_WORD_COUNT * 2))
            output = temp / "out"
            subprocess.run(
                ["python3", str(EXTRACTOR), str(char_ram), str(output), "--palette-ram", str(palette)],
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertFalse((output / "vr-ranking-2x3.json").exists())

            metadata = json.loads((output / "vr-8x16.json").read_text())
            glyph = next(item for item in metadata["glyphs"] if item["codepoint"] == ord("A"))
            self.assertEqual(glyph["tile_codes"], [top, top + 1])
            self.assertEqual((glyph["width"], glyph["height"], glyph["advance"]), (8, 16, 8))
            self.assertFalse(glyph["blank"])
            self.assertEqual(glyph["atlas_x"], metadata["atlas"]["cell_width"] + 1)

            png = (output / "vr-8x16.png").read_bytes()
            self.assertTrue(png.startswith(b"\x89PNG\r\n\x1a\n"))
            self.assertEqual(struct.unpack(">II", png[16:24]), (160, 252))
            self.assertEqual(metadata["atlas"]["pen_indices_file"], "vr-8x16.pens.png")
            self.assertEqual(len(metadata["glyphs"]), 224)
            self.assertNotIn(ord("a"), {item["codepoint"] for item in metadata["glyphs"]})
            extended = next(item for item in metadata["glyphs"] if item["codepoint"] == 0xE061)
            self.assertEqual(extended["source_code"], 0x61)

            bank2_metadata = json.loads((output / "vr-8x16-bank2.json").read_text())
            bank2_a = next(item for item in bank2_metadata["glyphs"] if item["codepoint"] == ord("A"))
            self.assertEqual(bank2_a["tile_codes"], [bank2_top, bank2_top + 1])
            self.assertFalse(bank2_a["blank"])
            self.assertEqual(len(bank2_metadata["glyphs"]), 64)

            small_metadata = json.loads((output / "vr-8x8.json").read_text())
            self.assertIn(ord("a"), {item["codepoint"] for item in small_metadata["glyphs"]})
            small_a = next(item for item in small_metadata["glyphs"] if item["codepoint"] == ord("A"))
            self.assertEqual(
                small_a["foreground_pens"],
                list(range(1, 16)),
            )
            pens = (output / small_metadata["atlas"]["pen_indices_file"]).read_bytes()
            self.assertEqual(pens[24:26], b"\x08\x00")
            length = struct.unpack(">I", pens[33:37])[0]
            self.assertEqual(pens[37:41], b"IDAT")
            raw = zlib.decompress(pens[41:41 + length])
            row_stride = small_metadata["atlas"]["width"] + 1
            start = small_a["atlas_y"] * row_stride + 1 + small_a["atlas_x"]
            self.assertEqual(raw[start:start + 3], bytes([1, 2, 15]))

            large_metadata = json.loads((output / "vr-2x3.json").read_text())
            digit = next(item for item in large_metadata["glyphs"] if item["codepoint"] == ord("0"))
            self.assertEqual(digit["tile_codes"], list(range(digit_top, digit_top + 6)))
            self.assertEqual((digit["width"], digit["height"], digit["advance"]), (16, 24, 16))
            kmh_glyph = next(item for item in large_metadata["glyphs"] if item["codepoint"] == 0xE083)
            self.assertEqual(kmh_glyph["source_code"], 0x83)
            self.assertEqual(len(kmh_glyph["tile_codes"]), 6)
            for name, selector in (("2x3", 8), ("2x3-bankd", 0xd)):
                data = json.loads((output / f"vr-{name}.json").read_text())
                lower_a = next(item for item in data["glyphs"] if item["codepoint"] == ord("a"))
                first = (selector << 7) + (ord("a") - 0x20) * 6
                self.assertEqual(lower_a["tile_codes"], list(range(first, first + 6)))
                self.assertEqual(len(data["glyphs"]), 101)
                self.assertEqual(
                    next(item for item in data["glyphs"] if item["codepoint"] == 0xe060)["source_code"],
                    0x60,
                )
            for name in ("8x8", "8x16", "8x16-bank2", "2x3", "2x3-bankd"):
                self.assertTrue((output / f"vr-{name}.pens.png").exists())
                self.assertFalse((output / f"vr-{name}.bdf").exists())

    def test_rejects_wrong_sized_character_ram_dump(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = pathlib.Path(temp)
            dump = temp / "bad.bin"
            dump.write_bytes(b"short")
            palette = temp / "palette.bin"
            palette.write_bytes(bytes(extract_font.PALETTE_WORD_COUNT * 2))
            result = subprocess.run(
                ["python3", str(EXTRACTOR), str(dump), str(temp / "out")],
                capture_output=True, text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("--palette-ram", result.stderr)
            result = subprocess.run(
                ["python3", str(EXTRACTOR), str(dump), str(temp / "out"), "--palette-ram", str(palette)],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("expected 524288 bytes, got 5", result.stderr)

    def test_palette_decoding_and_colored_atlas_metadata(self):
        palette = [0] * extract_font.PALETTE_WORD_COUNT
        palette[8 * 16 + 1] = 0x81af
        palette[13 * 16 + 1] = 0x81af
        palette[9 * 16 + 1] = 0x03e0
        palette[0x83 * 16 + 1] = 0x801f
        palette[4 * 16 + 1] = 0x83e0
        self.assertEqual(extract_font.palette_rgba(palette, 0x400, 0), (0, 0, 0, 0))
        self.assertEqual(extract_font.palette_rgba(palette, 0x400, 1), (123, 107, 0, 255))
        self.assertEqual(extract_font.palette_rgba(palette, 0x480, 1), (0, 127, 0, 255))
        self.assertEqual(extract_font.palette_rgba(palette, 0x180, 1, 0x80), (255, 0, 0, 255))
        with tempfile.TemporaryDirectory() as temp:
            temp = pathlib.Path(temp)
            dump = temp / "char-ram.bin"
            dump.write_bytes(bytes(WORD_COUNT * 2))
            palette_path = temp / "palette.bin"
            palette_path.write_bytes(struct.pack(f">{len(palette)}H", *palette))
            rom = temp / "maincpu.bin"
            with rom.open("wb") as file:
                file.seek(extract_font.RANKING_GLYPH_TABLE)
                file.write(bytes(64 * 6))
                file.seek(extract_font.RANKING_GLYPH_TABLE + (ord("A") & 0x3f) * 6)
                file.write(bytes([5, 0x81, 9, 3, 7, 2]))
            output = temp / "out"
            subprocess.run(
                ["python3", str(EXTRACTOR), str(dump), str(output), "--palette-ram", str(palette_path),
                 "--maincpu", str(rom)],
                check=True, capture_output=True, text=True,
            )
            for name, line in (("2x3", "8"), ("2x3-bankd", "13")):
                metadata = json.loads((output / f"vr-{name}.json").read_text())
                self.assertEqual(metadata["atlas"]["color_mode"], "captured_palette")
                self.assertEqual(metadata["palettes"][line][1], 0x81af)
            metadata = json.loads((output / "vr-8x16.json").read_text())
            self.assertEqual(metadata["atlas"]["palette_line_bits"], 0x80)
            self.assertEqual(metadata["palettes"]["131"][1], 0x801f)
            ranking = json.loads((output / "vr-ranking-2x3.json").read_text())
            glyphs = {glyph["source_code"]: glyph for glyph in ranking["glyphs"]}
            self.assertEqual(len(glyphs), 64)
            self.assertEqual(glyphs[ord("A")]["tile_codes"], [0x205, 0x281, 0x209, 0x203, 0x207, 0x202])
            self.assertEqual(glyphs[ord("A")]["codepoint"], ord("A"))
            self.assertEqual(glyphs[0x3a]["codepoint"], 0xe03a)
            self.assertEqual(glyphs[0x5f]["codepoint"], 0xe05f)
            self.assertEqual(ranking["atlas"]["color_mode"], "captured_palette")
            self.assertEqual(ranking["palettes"]["4"][1], 0x83e0)
            self.assertFalse((output / "vr-ranking-2x3.bdf").exists())
            self.assertFalse((output / "vr-ranking-heading-8x16.json").exists())
            rom.write_bytes(b"short")
            result = subprocess.run(
                ["python3", str(EXTRACTOR), str(dump), str(output), "--palette-ram", str(palette_path),
                 "--maincpu", str(rom)],
                capture_output=True, text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("missing VR ranking glyph table", result.stderr)

            palette_path.write_bytes(b"short")
            result = subprocess.run(
                ["python3", str(EXTRACTOR), str(dump), str(output), "--palette-ram", str(palette_path)],
                capture_output=True, text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("expected 8192 bytes, got 5", result.stderr)

    def test_rejects_truncated_ranking_table(self):
        with tempfile.TemporaryDirectory() as temp:
            rom = pathlib.Path(temp) / "maincpu.bin"
            with rom.open("wb") as file:
                file.seek(extract_font.RANKING_GLYPH_TABLE)
                file.write(bytes(64 * 6 - 1))
            with self.assertRaisesRegex(ValueError, "missing VR ranking glyph table"):
                extract_font.read_ranking_table(rom)

if __name__ == "__main__":
    unittest.main()
