# Extracting Virtua Racing's tile fonts

The extractor uses the game's own initialized character RAM so it can recover glyph pixels
after the game has loaded them from its ROMs. It currently exports the text layouts identified
in the code:

- The printable 8x8 ASCII tile set (the `FROM` label uses character code `c` as tile `c`).
- The 8x16 set, where source byte `c` uses tile `c * 2 + (0x83 << 7) - 0x40` and the tile below
  it. Bytes `0x20` through `0x5f` retain their ASCII Unicode values; `0x60` through `0xff` are
  mapped to Unicode private-use codepoints U+E060 through U+E0FF. The latter include the ROM's
  non-ASCII glyphs; the mapping preserves their source byte without guessing a Japanese encoding.
- The 2x3 tile digits used by the car panel, plus the two 2x3 VR character codes used for `km/h`.
  The special codes are assigned Unicode private-use codepoints U+E083 and U+E084 in the BDF and
  atlas metadata; their original VR byte codes are retained in the metadata.

The 2x3 glyphs are assembled row-major from six adjacent tile codes. For the 8x8 and 8x16 text
fonts, pen 1 supplies the glyph mask; other pens are outline/shadow colors. The 2x3 graphics use
all nonzero pens as the glyph mask. The PNG is a pixel-art atlas; JSON alongside it records each
glyph's encoding, tile codes, bounds, advance, bearings, foreground pens, and atlas position. BDF
files are generated directly from the same assembled pixels.
The extended glyphs use private-use Unicode codepoints because the ROM's byte-to-Unicode mapping
is not established; an application displaying Japanese strings must translate VR source bytes
using the recorded `source_code` values.

Use your local ROM archive; no ROM or extracted font assets are committed:

```sh
make vr-regions
make build/bin/model1run
mkdir -p build/vr-font
M1_VR_LANGUAGE=1 M1_CHAR_RAM_DUMP=build/vr-font/char-ram.bin \
  build/bin/model1run --game vr build/vr 12000 0
python3 tools/games/vr/extract_font.py build/vr-font/char-ram.bin build/vr-font
```

Set `M1_VR_LANGUAGE=0` instead to select Japanese before the run.
The resulting `vr-*.png`, `vr-*.json`, and `vr-*.bdf` files are written under `build/vr-font`.
The 12,000-frame run lets the game reach its attract screens before the RAM snapshot. If another
game mode loads additional glyph data, capture that mode separately and add its mapping before
including it in the generated font.
Decorative ROM images and the color-name and ordinal artwork are not character fonts and are
intentionally excluded.
