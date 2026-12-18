import struct
import sys
import zlib
from pathlib import Path

import profile_replay_disk as original

candidate = Path(sys.argv[2]).read_bytes()
assert candidate[:20] == original.data[:20]
assert zlib.crc32(candidate[:-4]) == struct.unpack_from("<I", candidate, len(candidate) - 4)[0]
offset = 20
changed = 0
for index in range(original.nblocks):
    raw, flags, checksum = struct.unpack_from("<III", candidate, offset)
    offset += 12
    size = flags & 0x7fffffff
    data = candidate[offset:offset + size]
    offset += size
    decoded = data if flags >> 31 else zlib.decompress(data)
    assert len(decoded) == raw and zlib.crc32(decoded) == checksum
    before = original.block(index)
    if decoded != before:
        assert index in original.page_blocks
        mask = original.masks[2 * index] | original.masks[2 * index + 1] << 8
        assert mask & ~3 == 0
        assert decoded[:4] == before[:4]
        assert zlib.decompress(decoded[4:]) == zlib.decompress(before[4:])
        changed += 1
assert candidate[offset:-4] == original.data[original.record_offset:-4]
print(f"Verified all {original.nblocks} blocks and all record bytes; {changed} pages recompressed losslessly")
