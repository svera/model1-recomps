import struct
import sys
import time
import zlib
from pathlib import Path

import profile_replay_disk as profile

destination = Path(sys.argv[2])
level = int(sys.argv[3])
assert 1 <= level <= 9
started = time.monotonic()
count = original_bytes = new_bytes = 0
output = bytearray(profile.data[:20])
for index, (pos, stored, raw, uncompressed, checksum) in enumerate(profile.blocks):
    payload = profile.data[pos:pos + stored]
    mask = profile.masks[2 * index] | profile.masks[2 * index + 1] << 8
    if index in profile.page_blocks and mask & ~3 == 0:
        contents = profile.block(index)
        inflated = zlib.decompress(contents[4:])
        compressed = zlib.compress(inflated, level)
        candidate = contents[:4] + compressed
        if len(candidate) < len(contents):
            assert zlib.decompress(candidate[4:]) == inflated
            payload = candidate
            raw = len(candidate)
            stored = raw
            uncompressed = 1
            checksum = zlib.crc32(candidate)
        count += 1
        original_bytes += profile.blocks[index][1]
        new_bytes += stored
    output += struct.pack("<III", raw, stored | (uncompressed << 31), checksum)
    output += payload
output += profile.data[profile.record_offset:-4]
output += struct.pack("<I", zlib.crc32(output))
with destination.open("xb") as file:
    file.write(output)
print(f"level={level} candidate_pages={count} elapsed_s={time.monotonic() - started:.2f}")
print(f"page_bytes_before={original_bytes} page_bytes_after={new_bytes}")
print(f"file_bytes_before={len(profile.data)} file_bytes_after={len(output)}")
