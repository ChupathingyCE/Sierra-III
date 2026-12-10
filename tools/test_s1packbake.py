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


if __name__ == '__main__':
    unittest.main()
