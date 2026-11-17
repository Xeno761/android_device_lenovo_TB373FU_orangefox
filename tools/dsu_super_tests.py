"""Integrity and extraction tests for the super-to-DSU boundary."""
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest
import zipfile

from dsu_super import chunks, inspect, pack


def fixture(path):
    image = bytearray(1 << 20)
    geometry = bytearray(52)
    struct.pack_into('<II', geometry, 0, 0x616c4467, 52)
    struct.pack_into('<III', geometry, 40, 65536, 3, 4096)
    geometry[8:40] = hashlib.sha256(geometry).digest()
    image[4096:4148] = geometry
    part = struct.pack('<36sIIII', b'system_a', 1, 0, 3, 0)
    extents = (struct.pack('<QIQI', 1, 0, 1024, 0) +
               struct.pack('<QIQI', 1, 1, 0, 0) +
               struct.pack('<QIQI', 1, 0, 1026, 0))
    group = struct.pack('<36sIQ', b'main_a', 0, 1 << 20)
    device = struct.pack('<QIIQ36sI', 1024, 4096, 0, len(image), b'super', 0)
    tables = part + extents + group + device
    header = bytearray(256)
    struct.pack_into('<IHHI', header, 0, 0x414c5030, 10, 2, len(header))
    struct.pack_into('<I', header, 44, len(tables))
    header[48:80] = hashlib.sha256(tables).digest()
    offset = 0
    for at, count, size in [(80, 1, 52), (92, 3, 24), (104, 1, 48), (116, 1, 64)]:
        struct.pack_into('<III', header, at, offset, count, size)
        offset += count * size
    header[12:44] = hashlib.sha256(header).digest()
    image[12288:12544] = header
    image[12544:12544+len(tables)] = tables
    image[1024*512:1025*512] = b'A' * 512
    image[1026*512:1027*512] = b'B' * 512
    path.write_bytes(image)


class SuperTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.image = self.root / 'super.img'
        fixture(self.image)

    def tearDown(self):
        self.temp.cleanup()

    def test_noncontiguous_and_zero_extents_roundtrip(self):
        plan = inspect(self.image)
        output = self.root / 'rom.zip'
        pack(self.image, output, plan)
        with zipfile.ZipFile(output) as z:
            data = z.read('system.img')
            self.assertEqual(data, b'A'*512 + bytes(512) + b'B'*512)
            self.assertIsNone(z.testzip())
            manifest = json.loads(z.read('dsu-manifest.json'))
            self.assertEqual(manifest['partitions'][0]['sha256'], hashlib.sha256(data).hexdigest())

    def test_corrupt_geometry_header_and_tables_rejected(self):
        original = self.image.read_bytes()
        for offset in (4104, 12300, 12544):
            with self.subTest(offset=offset):
                data = bytearray(original)
                data[offset] ^= 1
                self.image.write_bytes(data)
                with self.assertRaisesRegex(ValueError, 'checksum'):
                    inspect(self.image)

    def test_truncated_image_rejected(self):
        with self.image.open('r+b') as f:
            f.truncate(600000)
        with self.assertRaisesRegex(ValueError, 'length'):
            inspect(self.image)

    def test_existing_output_preserved(self):
        output = self.root / 'rom.zip'
        output.write_bytes(b'keep')
        with self.assertRaisesRegex(ValueError, 'already exists'):
            pack(self.image, output, inspect(self.image))
        self.assertEqual(output.read_bytes(), b'keep')


if __name__ == '__main__':
    unittest.main()
