import struct
import sys
import time
import zlib
from pathlib import Path

import profile_replay_disk as profile

started = time.monotonic()
selected = sorted(index for index in profile.page_blocks
                  if (profile.masks[2 * index] | profile.masks[2 * index + 1] << 8) & ~3 == 0)
group_bytes = bytearray()
groups = []
pages = {}


def flush():
    if not group_bytes:
        return
    compressed = zlib.compress(group_bytes, 6)
    assert zlib.decompress(compressed) == group_bytes
    groups.append((len(group_bytes), compressed, zlib.crc32(group_bytes)))
    group_bytes.clear()


for index in selected:
    source = profile.block(index)
    anchor, = struct.unpack_from("<I", source)
    inflated = zlib.decompress(source[4:])
    assert 0 < len(inflated) <= 4096
    if group_bytes and len(group_bytes) + len(inflated) > 65536:
        flush()
    pages[index] = (len(inflated), len(groups), anchor)
    group_bytes.extend(inflated)
flush()
assert groups
output = bytearray(b"M1RBLOCK")
output += struct.pack("<IIII", 3, profile.nblocks, profile.nrecords, len(groups))
for raw, compressed, checksum in groups:
    output += struct.pack("<III", raw, len(compressed), checksum)
    output += compressed
for index, (pos, stored, raw, uncompressed, checksum) in enumerate(profile.blocks):
    if index in pages:
        length, group, anchor = pages[index]
        output += struct.pack("<III", length, 0x40000000 | group, anchor)
    else:
        output += struct.pack("<III", raw, stored | (uncompressed << 31), checksum)
        output += profile.data[pos:pos + stored]
output += profile.data[profile.record_offset:-4]
output += struct.pack("<I", zlib.crc32(output))
destination = Path(sys.argv[2])
with destination.open("xb") as file:
    file.write(output)
print(f"Grouped replay: pages={len(pages)}, groups={len(groups)}, "
      f"before={len(profile.data)}, after={len(output)}, elapsed_s={time.monotonic() - started:.2f}")
