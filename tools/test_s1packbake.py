#!/usr/bin/env python3
"""s1packbake.py's file form against psp/src/s1pack.c's, by hand-worked numbers.

usage: python3 tools/test_s1packbake.py"""
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import s1packbake  # noqa: E402

CRC = 0x1234ABCD
# bsp 0: three slots, one empty; bsp 3: two slots
BSP0 = [b'\x11' * 100, b'', b'\x22' * 64]
BSP3 = [b'\x33' * 1, b'\x44' * 129]


def u32(data, at, count=1):
    return struct.unpack_from('<%dI' % count, data, at)


class Pack(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.dir.name, 'x.s1p')
        # given out of order: sections go in bsp order
        s1packbake.write_pack(self.path, CRC, {3: BSP3, 0: BSP0})
        with open(self.path, 'rb') as f:
            self.data = f.read()

    def tearDown(self):
        self.dir.cleanup()

    def test_header(self):
        # 3 words + 32 slots of 6 words = 780, padded by 52 to 832
        self.assertEqual(u32(self.data, 0, 3), (0x4B503153, 0x305, CRC))
        self.assertEqual(self.data[:4], b'S1PK')
        self.assertEqual(self.data[780:832], bytes(52))
        # bsp 1's slot, never written
        self.assertEqual(self.data[36:60], bytes(24))

    def test_bsp0(self):
        # section at 832; its table 3 x 8 = 24 B, so the spans start at 896.
        # 100 B -> 896..996, padded to 1024; empty at 1024; 64 B -> 1024..1088
        self.assertEqual(u32(self.data, 12, 6), (0x305, CRC, 0, 832, 1088 - 832, 3))
        self.assertEqual(u32(self.data, 832, 6), (896, 100, 1024, 0, 1024, 64))
        self.assertEqual(self.data[856:896], bytes(40))
        self.assertEqual(self.data[896:996], BSP0[0])
        self.assertEqual(self.data[996:1024], bytes(28))
        self.assertEqual(self.data[1024:1088], BSP0[2])

    def test_bsp3(self):
        # section at 1088; table 16 B, spans from 1152. 1 B padded to 1216;
        # 129 B -> 1216..1345, padded to 1408, the file's end
        self.assertEqual(u32(self.data, 12 + 3 * 24, 6), (0x305, CRC, 3, 1088, 1408 - 1088, 2))
        self.assertEqual(u32(self.data, 1088, 4), (1152, 1, 1216, 129))
        self.assertEqual(self.data[1152:1153], BSP3[0])
        self.assertEqual(self.data[1153:1216], bytes(63))
        self.assertEqual(self.data[1216:1345], BSP3[1])
        self.assertEqual(self.data[1345:], bytes(63))
        self.assertEqual(len(self.data), 1408)

    def test_sum(self):
        out = subprocess.run([sys.executable, s1packbake.__file__, '--sum', self.path],
                             capture_output=True, text=True, check=True).stdout
        self.assertEqual(out.splitlines(), [
            's1pack: bsp 0 sum slots 3 bytes 164 crc %08x' % zlib.crc32(b''.join(BSP0)),
            's1pack: bsp 3 sum slots 2 bytes 130 crc %08x' % zlib.crc32(b''.join(BSP3)),
        ])
        self.assertEqual(s1packbake.read_pack(self.path), (CRC, {0: BSP0, 3: BSP3}))

    def test_map_crc(self):
        pgeo = os.path.join(self.dir.name, 'x.pgeo')
        with open(pgeo, 'wb') as f:
            f.write(struct.pack('<III', 1, 2, CRC) + bytes(52))
        self.assertEqual(s1packbake.map_crc_of(pgeo), CRC)

    def test_refused(self):
        with self.assertRaises(ValueError):
            s1packbake.write_pack(self.path, CRC, {32: BSP0})
        with open(self.path, 'wb') as f:
            f.write(self.data[:4] + struct.pack('<I', 0x105) + self.data[8:])
        with self.assertRaisesRegex(ValueError, 'version'):
            s1packbake.read_pack(self.path)


class Spans(unittest.TestCase):
    """two materials, one cluster with all three surfaces and one with none:
    material 0 opaque and lit, two triangles on 4 vertices; material 1
    see-through and unlit, one triangle (its vertices stay out of the span)"""

    def setUp(self):
        def vertex(x, y, u, v):
            return struct.pack('<3fI2f', x, y, 0.0, 0, u, v)

        square = b''.join(vertex(x, y, x, y) for x, y in ((0, 0), (1, 0), (0, 1), (1, 1)))
        lightmap = b''.join(struct.pack('<I2h', 0, t, t) for t in (0, 32767, 0, 32767))
        materials = [
            s1packbake.Material(0, 2, color=0xFF102030, base_key=0x100, lightmap_key=0x200, alpha_tested=1,
                                address=0x0C000000, lit=True, count=4, vertices=square + lightmap),
            s1packbake.Material(2, 1, pass_=s1packbake.SEE_THROUGH, base_key=0x300, address=0x0C000100,
                                count=3, vertices=square[:72]),
        ]
        surfaces = [(0, 1, 2), (2, 1, 3), (0, 1, 2)]
        self.spans = s1packbake.bsp_spans(materials, surfaces, [[2, 0, 1, 0], []], 24)

    def test_sizes(self):
        # chunk 0: record 32, 56 list words 224, vertices 48 + 48, indices 16,
        # pool numbers 16 = 384; chunk 1: record 32, 29 words 128 = 160
        self.assertEqual([len(s) for s in self.spans], [16 + 384 + 160, 16])
        self.assertEqual(self.spans[0][:16], struct.pack('<II8x', 2, 560))
        self.assertEqual(self.spans[1], struct.pack('<II8x', 0, 16))

    def test_records(self):
        record = s1packbake.RECORD
        self.assertEqual(record.unpack_from(self.spans[0], 16),
                         (0, 0, 1, 0x100, 0x200, 0xFF102030, 368, 48, 56, 24, 6))
        self.assertEqual(record.unpack_from(self.spans[0], 400),
                         (1, 2, 0, 0x300, 0, 0, 0xFFFFFFFF, 432, 29, 0, 3))

    def test_vertices(self):
        span = self.spans[0]
        # the lattice's origin is (0.5, 0.5, 0) at 1/256
        self.assertEqual(struct.unpack_from('<5h', span, 272), (0, 0, -128, -128, 0))
        self.assertEqual(struct.unpack_from('<5h', span, 302), (32767, 32767, 128, 128, 0))
        self.assertEqual(struct.unpack_from('<5h', span, 320), (0, 0, -128, -128, 0))
        self.assertEqual(struct.unpack_from('<5h', span, 350), (32767, 32767, 128, 128, 0))
        self.assertEqual(span[368:384], bytes((0, 1, 2, 2, 1, 3)) + bytes(10))
        self.assertEqual(span[384:400], struct.pack('<4H', 0, 1, 2, 3) + b'\xff' * 8)

    def test_list(self):
        words = struct.unpack_from('<56I', self.spans[0], 48)
        # records: materials 288, clusters 16, chunks 64, boxes 32: matrices at
        # 400; two of 64 and 4 slot keys 64: slots at 592
        self.assertEqual(words[0], 0x17000000)
        self.assertEqual(words[5:7], (0x10000000, 0x0A000000 | 400))
        self.assertEqual(words[11:13], (0x10000000, 0x0A000000 | 592))
        self.assertEqual(words[19], 0x02000000 | 368)
        self.assertEqual(words[21], 0x01000000 | 272)
        self.assertEqual(words[25], 0x08000000 | (48 + 4 * 51))
        self.assertEqual(words[26:28], (0x10000000, 0x0A000000 | (592 + 192)))
        self.assertIn((0x100F0000, 0x0AFFFFF0), list(zip(words, words[1:])))  # the fog mark
        self.assertEqual(words[-1], 0x0B000000)
        # the see-through chunk's list: its own matrix, no vertices to point at
        other = struct.unpack_from('<29I', self.spans[0], 432)
        self.assertEqual(other[6], 0x0A000000 | 464)
        self.assertEqual((other[19], other[21]), (0x02000000, 0x01000000))


class FromFiles(unittest.TestCase):
    """the command over a made-up map: one bsp, one cluster, one lit triangle"""

    def test_command(self):
        tags, bsp_at = 0x09600000, 0x09A00000

        def put(into, at, form, *values):
            struct.pack_into('<' + form, into, at, *values)

        tag = bytearray(0x1000)
        put(tag, 0, 'IiIiiIiII', tags + 0x24, 0, 0, 3, 0, 0, 0, 0, 0x74616773)
        for i, (group, address) in enumerate(((b'scnr', 0x100), (b'senv', 0x740), (b'bitm', 0x900))):
            put(tag, 0x24 + 32 * i, 'IIIiIIII', struct.unpack('>I', group)[0], 0, 0, i, tags + 0x90,
                tags + address, 0, 0)
        put(tag, 0x100 + 0x5A4, 'iI', 1, tags + 0x700)
        put(tag, 0x700, 'III', 2048 + len(tag), 0x800, bsp_at)
        put(tag, 0x740 + 36, 'h2xH', 3, 1)  # an environment shader, alpha tested
        put(tag, 0x740 + 148, 'i', 2)  # its base map
        put(tag, 0x900 + 96, 'iI', 2, tags + 0xA00)
        bsp = bytearray(0x800)
        put(bsp, 0, 'I', bsp_at + 0x20)
        put(bsp, 0x20 + 12, 'i', 2)  # the lightmaps' bitmap group
        put(bsp, 0x20 + 248, 'iI', 1, bsp_at + 0x200)
        put(bsp, 0x20 + 260, 'iI', 1, bsp_at + 0x220)
        put(bsp, 0x20 + 308, 'iI', 1, bsp_at + 0x400)
        put(bsp, 0x200, '3H', 0, 1, 2)
        put(bsp, 0x220, 'h', 1)  # the lightmap's page
        put(bsp, 0x220 + 20, 'iI', 1, bsp_at + 0x250)
        put(bsp, 0x250 + 12, 'i', 1)
        put(bsp, 0x250 + 18, 'Hii', 0, 0, 1)
        put(bsp, 0x250 + 176, 'h2xi8xI', 1, 3, bsp_at + 0x360)
        put(bsp, 0x250 + 196, 'h2xi8xI', 3, 3, bsp_at + 0x370)
        put(bsp, 0x360, '3I', 0, 0x0C000000, 0)
        put(bsp, 0x370, '3I', 0, 0x0C000000 + 96, 0)
        put(bsp, 0x400 + 0x34, 'iI', 1, bsp_at + 0x480)
        put(bsp, 0x480 + 0x18, 'iI', 1, bsp_at + 0x4B0)
        head = bytearray(2048)
        put(head, 0, '4sii4siI', b'daeh', 5, 2048 + len(tag) + len(bsp), b'', 2048, len(tag))
        vertices = b''.join(struct.pack('<3f12x2f', x, y, 0, x, y) for x, y in ((0, 0), (1, 0), (0, 1))) + bytes(24)
        pgeo = struct.pack('<16I', 0x4F454750, 1, CRC, len(vertices), *[0] * 12) + vertices
        ptex = struct.pack('<III', 0x31585450, 1, 20) + struct.pack('<I16x', tags + 0xA02)
        with tempfile.TemporaryDirectory() as folder:
            for name, data in (('x.map', head + tag + bsp), ('x.pgeo', pgeo), ('x.ptex', ptex)):
                with open(os.path.join(folder, name), 'wb') as f:
                    f.write(data)
            paths = [os.path.join(folder, n) for n in ('x.map', 'x.pgeo', 'x.s1p')]
            run = subprocess.run([sys.executable, s1packbake.__file__] + paths, capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn('s1pack: bsp 0 sum slots 1 ', run.stdout)
            crc, bsps = s1packbake.read_pack(paths[2])
        self.assertEqual(crc, CRC)
        record = s1packbake.RECORD.unpack_from(bsps[0][0], 16)
        # the base map's relief key, the lightmap page's record, drawn (indices in the span)
        self.assertEqual(record[:5], (0, 0, 1, tags + 0xA02, tags + 0xA00 + 48))
        self.assertNotEqual(record[6], 0xFFFFFFFF)
        self.assertEqual((record[8], record[10]), (56, 3))


if __name__ == '__main__':
    unittest.main()
