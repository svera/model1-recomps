import struct
import sys
import zlib
from pathlib import Path

import profile_replay_disk as original

data = Path(sys.argv[2]).read_bytes()
assert data[:8] == b"M1RBLOCK"
version, blocks, records, count = struct.unpack_from("<IIII", data, 8)
assert (version, blocks, records) == (3, original.nblocks, original.nrecords)
assert zlib.crc32(data[:-4]) == struct.unpack_from("<I", data, len(data) - 4)[0]
offset = 24
groups = []
for _ in range(count):
    raw, stored, checksum = struct.unpack_from("<III", data, offset)
    offset += 12
    uncompressed = zlib.decompress(data[offset:offset + stored])
    assert len(uncompressed) == raw and zlib.crc32(uncompressed) == checksum
    groups.append(uncompressed)
    offset += stored
positions = [0] * count
page_count = 0
for index in range(blocks):
    raw, flags, checksum = struct.unpack_from("<III", data, offset)
    offset += 12
    before = original.block(index)
    if flags & 0x40000000:
        group = flags & 0x3fffffff
        assert not flags & 0x80000000 and group < len(groups) and index in original.page_blocks
        anchor, = struct.unpack_from("<I", before)
        assert checksum == anchor
        assert zlib.decompress(before[4:]) == groups[group][positions[group]:positions[group] + raw]
        positions[group] += raw
        page_count += 1
    else:
        stored = flags & 0x7fffffff
        payload = data[offset:offset + stored]
        offset += stored
        decoded = payload if flags & 0x80000000 else zlib.decompress(payload)
        assert len(decoded) == raw and zlib.crc32(decoded) == checksum and decoded == before
assert all(position == len(group) for position, group in zip(positions, groups))
assert data[offset:-4] == original.data[original.record_offset:-4]
print(f"Verified all {blocks} blocks, {page_count} grouped pages and every record")
