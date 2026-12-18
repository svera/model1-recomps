import collections
import struct
import sys
import zlib
from pathlib import Path

path = Path(sys.argv[1])
data = path.read_bytes()
assert data[:8] == b"M1RBLOCK"
assert zlib.crc32(data[:-4]) == struct.unpack_from("<I", data, len(data) - 4)[0]
version, nblocks, nrecords = struct.unpack_from("<III", data, 8)
assert version == 2
offset = 20
blocks = []
for _ in range(nblocks):
    raw, flags, checksum = struct.unpack_from("<III", data, offset)
    offset += 12
    size = flags & 0x7fffffff
    assert 0 < raw <= 16384 and 0 < size <= len(data) - 4 - offset
    blocks.append((offset, size, raw, flags >> 31, checksum))
    offset += size
record_offset = offset
records = []
for _ in range(nrecords):
    count, = struct.unpack_from("<I", data, offset)
    offset += 4
    assert count <= nblocks and offset + 4 * count <= len(data) - 4
    records.append(struct.unpack_from(f"<{count}I", data, offset))
    offset += 4 * count
assert offset == len(data) - 4
assert all(index < nblocks for record in records for index in record)
categories = ("presentation", "3D logic", "RAM", "polygons", "textures", "characters",
              "sound checkpoints", "manifest", "scene descriptors")
masks = bytearray(nblocks * 2)
page_blocks = set()


def mark(index, category):
    assert 0 <= index < nblocks
    previous = masks[2 * index] | masks[2 * index + 1] << 8
    mask = previous | 1 << category
    masks[2 * index] = mask & 255
    masks[2 * index + 1] = mask >> 8
    return previous & 1 << category == 0


def block(index):
    pos, stored, raw, uncompressed, checksum = blocks[index]
    payload = data[pos:pos + stored]
    result = payload if uncompressed else zlib.decompress(payload)
    assert len(result) == raw and zlib.crc32(result) == checksum
    return result


def record_blob(index, category):
    result = []
    for i in records[index]:
        mark(i, category)
        result.append(block(i))
    return b"".join(result)


def page(index, category):
    if not mark(index, category):
        return
    page_blocks.add(index)
    raw = block(index)
    base, = struct.unpack_from("<I", raw)
    if base != 0xffffffff:
        assert base < index
        page(base, category)


seen_packets = set()


def packet(index, category):
    if (index, category) in seen_packets:
        return
    seen_packets.add((index, category))
    desc = record_blob(index, category)
    assert desc[:8] == b"M1PAGES\0"
    version, nregions = struct.unpack_from("<II", desc, 8)
    assert version == 3
    off = 16
    for _ in range(nregions):
        _, _, count, ntables = struct.unpack_from("<IIII", desc, off)
        off += 16
        tables = struct.unpack_from(f"<{ntables}I", desc, off)
        off += ntables * 4
        found = 0
        for table_index in tables:
            mark(table_index, category)
            table = block(table_index)
            assert len(table) % 8 == 0
            for idx, length in struct.iter_unpack("<II", table):
                assert 0 < length <= 4096
                page(idx, category)
                found += 1
        assert found == count
    assert off == len(desc)


seen_ram = set()


def ram(index):
    if index in seen_ram:
        return
    seen_ram.add(index)
    for descriptor in records[index]:
        if not mark(descriptor, 2):
            continue
        raw = block(descriptor)
        assert len(raw) == 12
        _, base, delta = struct.unpack("<III", raw)
        mark(base, 2)
        if delta != 0xffffffff:
            mark(delta, 2)


seen_tables = set()


def geometry(index, category):
    if (index, category) in seen_tables:
        return
    seen_tables.add((index, category))
    table = record_blob(index, category)
    assert len(table) % 4 == 0
    for (idx,) in struct.iter_unpack("<I", table):
        page(idx, category)


root = record_blob(nrecords - 1, 7)
assert root[:8] == b"M1RACE\0\0"
race_version, count = struct.unpack_from("<II", root, 8)
assert race_version == 4 and len(root) == 16 + count * 4
manifest = b"".join(block(i) for (i,) in struct.iter_unpack("<I", root[16:]))
for (i,) in struct.iter_unpack("<I", root[16:]):
    mark(i, 7)
pos = 0
manifest_version, game_len = struct.unpack_from("<II", manifest, pos)
pos += 8
game = manifest[pos:pos + game_len].decode()
pos += game_len
started, best, total, course, difficulty, laps, cheats, views, initial, frames, sounds = \
    struct.unpack_from("<qIIBBBIIIII", manifest, pos)
pos += struct.calcsize("<qIIBBBIIIII")
assert manifest_version == 4 and views == 1
for _ in range(sounds):
    _, index = struct.unpack_from("<II", manifest, pos)
    pos += 8
    for part in records[index]:
        mark(part, 6)
scenes = [initial]
for _ in range(frames):
    _, _, _, _, _, _, _, _, _, _, scene, _, _, commands = \
        struct.unpack_from("<QQ8hIffI", manifest, pos)
    pos += struct.calcsize("<QQ8hIffI") + commands * 3
    scenes.append(scene)
assert pos == len(manifest)
for scene in scenes:
    desc = record_blob(scene, 8)
    assert desc[:8] == b"M1SHARE\x01" and len(desc) == 44
    refs = struct.unpack_from("<9I", desc, 8)
    packet(refs[0], 0)
    for idx in refs[1:4]:
        packet(idx, 1)
    for idx in refs[4:6]:
        ram(idx)
    for category, idx in enumerate(refs[6:9], 3):
        geometry(idx, category)

totals = collections.Counter()
for index, (_, size, _, _, _) in enumerate(blocks):
    mask = masks[2 * index] | masks[2 * index + 1] << 8
    if mask == 0:
        name = "unreferenced"
    elif mask & (mask - 1):
        name = "shared between categories"
    else:
        name = categories[mask.bit_length() - 1]
    totals[name] += size
totals["block headers"] = nblocks * 12
totals["record index"] = len(data) - 4 - record_offset
totals["file header and checksum"] = 24
assert sum(totals.values()) == len(data)
print(f"file={path} bytes={len(data)} blocks={nblocks} records={nrecords}")
print(f"game={game} laps={laps} frames={frames} sound_checkpoints={sounds}")
for name, size in totals.most_common():
    print(f"{name:28} {size:12d} {size / 1048576:9.2f} MiB {size * 100 / len(data):6.2f}%")
