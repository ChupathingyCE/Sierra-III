#!/usr/bin/env python3
"""bspform S1's pack (<map>.s1p), written on the host in the form the PSP reads.

This is the file form only: psp/src/s1pack.c and psp/include/s1pack.h, of the
s1block + s1block3b version. The spans' bytes are the caller's.

  header, 832 bytes: magic 'S1PK', version, map_crc, 32 bsp slots of
    {version, map_crc, bsp, offset, bytes, clusters}, zero pad
  a section per bsp: its table, one {offset, bytes} a slot (offsets from the
    file's start), then its spans, each starting on 64 bytes, zero pads

All words are little-endian u32.

usage: python3 s1packbake.py --sum file.s1p"""
import struct
import sys
import zlib

MAGIC = 0x4B503153  # 'S1PK'
S1PACK_VERSION = 5
S1PACK_RECORDS_APART = 0x100
S1PACK_POOL_NUMBERS = 0x200
VERSION = S1PACK_VERSION | S1PACK_RECORDS_APART | S1PACK_POOL_NUMBERS
BSPS = 32
ALIGN = 64

HEAD = struct.Struct('<III')  # magic, version, map_crc
SLOT = struct.Struct('<IIIIII')  # version, map_crc, bsp, offset, bytes, clusters
ENTRY = struct.Struct('<II')  # offset, bytes
HEADER_BYTES = 832  # HEAD + 32 SLOTs + 52 of pad


def round_up(at):
    return (at + ALIGN - 1) & ~(ALIGN - 1)


def map_crc_of(pgeo_path):
    """The crc the PSP opens the pack with: the .pgeo header's third word (as stencilbake.py takes it)."""
    with open(pgeo_path, 'rb') as f:
        return struct.unpack_from('<I', f.read(64), 8)[0]


def write_pack(path, map_crc, bsps):
    """bsps is {bsp number: [span bytes, one a table slot, in slot order]}. Sections go in bsp order."""
    for bsp, spans in bsps.items():
        if not 0 <= bsp < BSPS:
            raise ValueError('bsp %d: a pack holds bsps 0 to %d' % (bsp, BSPS - 1))
        if not spans:
            raise ValueError('bsp %d has no spans' % bsp)
    header = bytearray(HEADER_BYTES)
    HEAD.pack_into(header, 0, MAGIC, VERSION, map_crc)
    body = bytearray()
    for bsp in sorted(bsps):
        spans = bsps[bsp]
        section = HEADER_BYTES + len(body)
        table_bytes = len(spans) * ENTRY.size
        at = round_up(section + table_bytes)
        table = bytearray()
        data = bytearray()
        for span in spans:
            table += ENTRY.pack(at, len(span))
            data += span
            data += bytes(round_up(len(span)) - len(span))
            at += round_up(len(span))
        body += table
        body += bytes(round_up(table_bytes) - table_bytes)
        body += data
        SLOT.pack_into(header, HEAD.size + bsp * SLOT.size,
                       VERSION, map_crc, bsp, section, at - section, len(spans))
    with open(path, 'wb') as f:
        f.write(header)
        f.write(body)


def read_pack(path):
    """(map_crc, {bsp: [span bytes]}) of the slots the PSP would take (s1pack_has); ValueError on a file it wouldn't."""
    with open(path, 'rb') as f:
        data = f.read()
    if len(data) < HEADER_BYTES:
        raise ValueError('short header')
    magic, version, map_crc = HEAD.unpack_from(data, 0)
    if magic != MAGIC:
        raise ValueError('magic')
    if version != VERSION:
        raise ValueError('version %#x, not %#x' % (version, VERSION))
    bsps = {}
    for bsp in range(BSPS):
        s_version, s_crc, s_bsp, offset, size, clusters = SLOT.unpack_from(data, HEAD.size + bsp * SLOT.size)
        if s_version != version or s_crc != map_crc or s_bsp != bsp or not size or not clusters:
            continue
        if offset + clusters * ENTRY.size > len(data):
            raise ValueError('bsp %d: its table runs past the end' % bsp)
        spans = []
        for k in range(clusters):
            at, length = ENTRY.unpack_from(data, offset + k * ENTRY.size)
            if at + length > len(data):
                raise ValueError('bsp %d slot %d runs past the end' % (bsp, k))
            spans.append(data[at:at + length])
        bsps[bsp] = spans
    return map_crc, bsps


def sum_lines(path):
    """One line a bsp, as the PSP logs when it writes one: the crc chains over the spans' own bytes, no pads."""
    lines = []
    for bsp, spans in sorted(read_pack(path)[1].items()):
        crc = 0
        for span in spans:
            crc = zlib.crc32(span, crc)
        lines.append('s1pack: bsp %u sum slots %u bytes %u crc %08x'
                     % (bsp, len(spans), sum(len(s) for s in spans), crc))
    return lines


def main(argv):
    if len(argv) != 2 or argv[0] != '--sum':
        print(__doc__, file=sys.stderr)
        return 2
    try:
        lines = sum_lines(argv[1])
    except (OSError, ValueError) as e:
        print('s1packbake: %s: %s' % (argv[1], e), file=sys.stderr)
        return 1
    for line in lines:
        print(line)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
