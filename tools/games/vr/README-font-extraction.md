# Extracting Virtua Racing's tile fonts

The extractor uses the game's own initialized character RAM so it can recover glyph pixels
after the game has loaded them from its ROMs. It currently exports the text layouts identified
in the code:

- The printable 8x8 ASCII tile set (the `FROM` label uses character code `c` as tile `c`).
- The 8x16 set, where source byte `c` uses tile `c * 2 + (0x83 << 7) - 0x40` and the tile below
  it. Bytes `0x20` through `0x5f` retain their ASCII Unicode values; `0x60` through `0xff` are
  mapped to Unicode private-use codepoints U+E060 through U+E0FF. The latter include the ROM's
  non-ASCII glyphs; the mapping preserves their source byte without guessing a Japanese encoding.
- A second 8x16 bank (`vr-8x16-bank2`), selected by the game's `0x02` or `0x82` selector.
  Its ASCII-range bytes `0x20` through `0x5f` use tile `c * 2 + (0x02 << 7) - 0x40` and
  the tile below it. Later bytes overlap the first 8x16 bank and are not exported again.
- Two 2x3 banks (`vr-2x3` and `vr-2x3-bankd`), selected by `0x08` and `0x0d`
  respectively (the game also uses `0x8d`). Source byte `c` starts at tile
  `(selector << 7) + (c - 0x20) * 6`, with the tile index masked to 14 bits.
  They include uppercase, lowercase and punctuation as well as the car-panel digits.
  Bytes `0x20` through `0x5f` and `0x61` through `0x7a` use their ASCII Unicode values;
  bytes `0x60` and `0x7b` through `0x84` retain their source codes in private-use Unicode.
  This includes the two `km/h` symbols U+E083 and U+E084.
- The ranking screen's 16x24 font (`vr-ranking-2x3`), exported only with `--maincpu`.
  Each source byte from `0x20` through `0x5f` selects six individual tile offsets from
  the ROM table at `0x2f2456`, indexed by `c & 0x3f`. The offsets are ORed with `0x200`
  and assembled row-major. Confirmed letters, digits, space, and punctuation use ASCII;
  other entries, including ordinal artwork, use U+E000 plus the source byte. The JSON
  retains `source_code` for every glyph.

The 2x3 glyphs are assembled row-major from six adjacent tile codes. Every font uses all nonzero
pens, including outlines and highlights, colored using the captured tile palette RAM. Pen 0 is
transparent. The `*.pens.png` atlas stores each original pen index as an 8-bit grayscale value
from 0 to 15; it is lossless data, not a color preview. JSON records the palette words, tile
codes, palette selection, glyph encoding, bounds, advance, bearings, and atlas position.

The colors reflect the captured frame and the game's selected tile attributes: the 8x8 `FROM`
label, the 8x16 live monitor caption (`0x83`) and car-panel label (`0x02`), the 2x3 banks, and
white ranking text (`0x8200`). Other game modes or attributes can use different palette lines
or change the palette. Capture the desired frame and palette together; these files do not claim
to include every color variant. No BDF is generated because it cannot preserve the colors; older
monochrome BDF files in existing output directories are not removed automatically.
The extended glyphs use private-use Unicode codepoints because the ROM's byte-to-Unicode mapping
is not established; an application displaying Japanese strings must translate VR source bytes
using the recorded `source_code` values.

The VR app uses the 16x24 font for PAUSED and MENU headings, the uppercase 8x16 font for selectable
menu labels and values, and the 8x8 font for help text, breadcrumbs, bottom instructions and the
version caption, directly from the player's ROM at startup. They do not require these exported files.
Menu and overlay glyphs follow the game's 384-line display scale and arcade pixel aspect ratio,
using nearest sampling; non-integer display scales can make individual pixels uneven.
Informational rows and strings containing unsupported characters keep the regular font. The version
caption's middle-dot separator also uses the regular font because it is not in the 8x8 bank.
Option glyphs omit the ROM's black pixels and use the heading's main yellow for their ink in both
selection states. Selected options are darkened for contrast on the matching yellow highlight.
Replay elapsed and total time glyphs keep the ROM's black outline.
Other menu fonts retain their original ROM colors.

Use your local ROM archive; no ROM or extracted font assets are committed:

```sh
make vr-regions
make build/bin/model1run
mkdir -p build/vr-font
M1_VR_LANGUAGE=1 M1_CHAR_RAM_DUMP=build/vr-font/char-ram.bin \
  M1_PALETTE_RAM_DUMP=build/vr-font/palette-ram.bin \
  build/bin/model1run --game vr build/vr 12000 0
python3 tools/games/vr/extract_font.py build/vr-font/char-ram.bin build/vr-font \
  --palette-ram build/vr-font/palette-ram.bin \
  --maincpu build/vr/maincpu.bin
```

Set `M1_VR_LANGUAGE=0` instead to select Japanese before the run.
The resulting `vr-*.png`, `vr-*.pens.png`, and `vr-*.json` files are written under `build/vr-font`.
The 12,000-frame run lets the game reach its attract screens before the RAM snapshot. If another
game mode loads additional glyph data, capture that mode separately and add its mapping before
including it in the generated font. Bank contents depend on the capture; the alternate banks'
ASCII glyph masks look alike in the English attract-mode snapshot, but the game selects them
independently. Bytes beyond the exported ranges may address other resources rather than glyphs.
Decorative ROM images and the color-name and ordinal artwork are not character fonts and are
intentionally excluded except where they occupy entries in the ranking glyph table. The small
green ranking-heading images have not yet been mapped into a complete standalone font and are
not exported.
