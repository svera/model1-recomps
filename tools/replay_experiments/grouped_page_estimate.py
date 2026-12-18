import struct
import time
import zlib

import profile_replay_disk as profile

selected = sorted(index for index in profile.page_blocks
                  if (profile.masks[2 * index] | profile.masks[2 * index + 1] << 8) & ~3 == 0)
limit = 64 * 1024
buffer = bytearray()
lengths = []
stored = old = 0
groups = 0
started = time.monotonic()


def flush():
    global stored, groups
    if not lengths:
        return
    compressed = zlib.compress(buffer, 6)
    assert zlib.decompress(compressed) == buffer
    # Each page needs a 4-byte anchor, 2-byte length and 4-byte group lookup;
    # each group needs a 12-byte header.
    stored += len(compressed) + 10 * len(lengths) + 12
    groups += 1
    buffer.clear()
    lengths.clear()


for index in selected:
    raw = profile.block(index)
    page = zlib.decompress(raw[4:])
    if buffer and len(buffer) + len(page) > limit:
        flush()
    buffer.extend(page)
    lengths.append(len(page))
    old += profile.blocks[index][1] + 12
flush()
print(f"64KiB grouped-page estimate: {len(selected)} pages, {groups} groups, "
      f"before={old} after={stored} saving={old - stored}, elapsed_s={time.monotonic() - started:.2f}")
print("Estimate only: assumes new indexed group format; not a replay file or playback test.")
