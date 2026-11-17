#!/usr/bin/env python3
"""Inspect raw super images and stream a multi-partition DSU ZIP. No device writes."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import zipfile

GIB = 1 << 30
ALLOWED = {'system', 'system_ext', 'product', 'vendor', 'odm',
           'system_dlkm', 'vendor_dlkm', 'odm_dlkm'}


def exact(f, offset, size):
    f.seek(offset)
    data = f.read(size)
    if len(data) != size:
        raise ValueError('Truncated image')
    return data


def inspect(path, slot=0):
    length = path.stat().st_size
    with path.open('rb') as f:
        if exact(f, 0, 4) == b'\x3a\xff\x26\xed':
            raise ValueError('Sparse super: convert with simg2img first')
        geometry = exact(f, 4096, 4096)
        magic, size = struct.unpack_from('<II', geometry)
        if magic != 0x616c4467 or size != 52:
            raise ValueError('Invalid LP geometry')
        check = bytearray(geometry[:size])
        check[8:40] = bytes(32)
        if hashlib.sha256(check).digest() != geometry[8:40]:
            raise ValueError('LP geometry checksum mismatch')
        maximum, slots, block_size = struct.unpack_from('<III', geometry, 40)
        if not 0 <= slot < slots or maximum > 16 * 1024 * 1024:
            raise ValueError('Invalid metadata slot or maximum size')
        base = 12288 + maximum * slot
        header = exact(f, base, 128)
        magic, major, minor, header_size = struct.unpack_from('<IHHI', header)
        if magic != 0x414c5030 or major != 10 or not 128 <= header_size <= maximum:
            raise ValueError('Unsupported LP metadata header')
        header = exact(f, base, header_size)
        check = bytearray(header)
        check[12:44] = bytes(32)
        if hashlib.sha256(check).digest() != header[12:44]:
            raise ValueError('LP header checksum mismatch')
        tables_size = struct.unpack_from('<I', header, 44)[0]
        if header_size + tables_size > maximum:
            raise ValueError('Metadata tables exceed slot')
        tables = exact(f, base + header_size, tables_size)
        if hashlib.sha256(tables).digest() != header[48:80]:
            raise ValueError('LP tables checksum mismatch')

        def table(at, expected):
            offset, count, entry_size = struct.unpack_from('<III', header, at)
            if entry_size != expected or offset + count * entry_size > len(tables):
                raise ValueError('Invalid LP table bounds')
            return [tables[offset+i*entry_size:offset+(i+1)*entry_size]
                    for i in range(count)]

        extents = table(92, 24)
        devices = table(116, 64)
        if len(devices) != 1:
            raise ValueError('Only single-device super is supported')
        device_size = struct.unpack_from('<Q', devices[0], 16)[0]
        if device_size != length:
            raise ValueError('Super length does not match declared block device')
        partitions = []
        names = set()
        for entry in table(80, 52):
            name, attrs, first, count, group = struct.unpack('<36sIIII', entry)
            name = name.split(b'\0', 1)[0].decode('ascii')
            if not count or not name.endswith('_a' if slot == 0 else '_b'):
                continue
            target = name[:-2]
            if target not in ALLOWED or target in names:
                raise ValueError('Unsupported or duplicate partition: ' + name)
            names.add(target)
            if first + count > len(extents):
                raise ValueError('Invalid extent index')
            ranges = []
            for e in extents[first:first+count]:
                sectors, kind, sector, source = struct.unpack('<QIQI', e)
                if source or kind not in (0, 1):
                    raise ValueError('Unsupported extent target')
                offset, size = sector * 512, sectors * 512
                if kind == 0 and (offset < 12288 + 2*maximum*slots or offset+size > length):
                    raise ValueError('Extent exceeds data area')
                ranges.append({'offset': offset, 'size': size, 'zero': kind == 1})
            partitions.append({'name': target, 'size': sum(e['size'] for e in ranges),
                               'extents': ranges})
        if 'system' not in names:
            raise ValueError('Selected slot has no system partition')
        return {'source': str(path.resolve()), 'metadata_slot': slot,
                'super_bytes': length, 'partitions': partitions}


def chunks(f, partition):
    for extent in partition['extents']:
        f.seek(extent['offset'])
        remaining = extent['size']
        while remaining:
            count = min(4 << 20, remaining)
            data = bytes(count) if extent['zero'] else f.read(count)
            if len(data) != count:
                raise ValueError('Truncated partition data')
            remaining -= count
            yield data


def pack(path, output, plan):
    if output.exists():
        raise ValueError('Output already exists')
    required = sum(p['size'] for p in plan['partitions']) + (16 << 20)
    if shutil.disk_usage(output.parent).free < required:
        raise ValueError('Insufficient host disk space')
    # Exclusive creation preserves any pre-existing output, including a partial run.
    with output.open('xb') as dest, path.open('rb') as src:
        with zipfile.ZipFile(dest, 'w', compression=zipfile.ZIP_STORED, allowZip64=True) as z:
            for p in plan['partitions']:
                print('Packing ' + p['name'], flush=True)
                digest = hashlib.sha256()
                info = zipfile.ZipInfo(p['name'] + '.img')
                info.file_size = p['size']
                with z.open(info, 'w', force_zip64=True) as member:
                    for block in chunks(src, p):
                        member.write(block)
                        digest.update(block)
                p['sha256'] = digest.hexdigest()
            z.writestr('dsu-manifest.json', json.dumps(plan, indent=2))
        dest.flush()
        os.fsync(dest.fileno())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('super', type=Path)
    parser.add_argument('--slot', type=int, choices=(0, 1), default=0)
    parser.add_argument('--userdata-gib', type=int, default=32)
    parser.add_argument('--output', type=Path, help='Create DSU ZIP; otherwise inspect only')
    args = parser.parse_args()
    if not 1 <= args.userdata_gib <= 1024:
        parser.error('userdata must be between 1 and 1024 GiB')
    try:
        plan = inspect(args.super, args.slot)
        plan['userdata_bytes'] = args.userdata_gib * GIB
        plan['installed_bytes'] = plan['userdata_bytes'] + sum(p['size'] for p in plan['partitions'])
        plan['boot_verified'] = False
        if args.output:
            pack(args.super, args.output, plan)
        print(json.dumps(plan, indent=2))
    except (OSError, ValueError) as exc:
        parser.exit(1, str(exc) + '\n')


if __name__ == '__main__':
    main()
