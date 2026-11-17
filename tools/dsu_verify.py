#!/usr/bin/env python3
"""Read-only verification of installed DSU images through their raw LP extents.

Backing-file reads can pass through host metadata encryption. Verify the exact
physical extents that first-stage init will map instead. No block-device writes.
"""
import argparse
import hashlib
import json
import re
import struct
import subprocess
import zipfile


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--adb', default='adb')
    p.add_argument('--serial', required=True)
    p.add_argument('--slot', default='tb373fu_oneui9')
    p.add_argument('--package', required=True)
    a = p.parse_args()
    if not re.fullmatch(r'[A-Za-z0-9_-]+', a.slot):
        p.error('Invalid slot')

    def root(command):
        return subprocess.check_output([a.adb, '-s', a.serial, 'exec-out',
                                        "su -c '" + command + "'"])

    data = root('cat /metadata/gsi/dsu/' + a.slot + '/lp_metadata')
    # liblp serialized image format starts with one geometry block and one header.
    if data[:4] != b'gDla' or data[4096:4100] != b'0PLA':
        p.error('Unsupported serialized LP metadata')
    header_size = struct.unpack_from('<I', data, 4104)[0]
    header = bytearray(data[4096:4096+header_size])
    expected = bytes(header[12:44])
    header[12:44] = bytes(32)
    if hashlib.sha256(header).digest() != expected:
        p.error('LP header checksum mismatch')
    size = struct.unpack_from('<I', header, 44)[0]
    tables = data[4096+header_size:4096+header_size+size]
    if len(tables) != size or hashlib.sha256(tables).digest() != header[48:80]:
        p.error('LP tables checksum mismatch')

    def table(at, expected_size):
        offset, count, stride = struct.unpack_from('<III', header, at)
        if stride != expected_size or offset + count*stride > len(tables):
            p.error('Invalid LP table')
        return [tables[offset+i*stride:offset+(i+1)*stride] for i in range(count)]

    extents = [struct.unpack('<QIQI', e) for e in table(92, 24)]
    devices = []
    for d in table(116, 64):
        name = d[24:60].split(b'\0', 1)[0].decode('ascii')
        if not re.fullmatch(r'[A-Za-z0-9_-]+', name):
            p.error('Invalid block device name')
        devices.append('/dev/block/by-name/' + name)
    partitions = {}
    for e in table(80, 52):
        name, flags, first, count, group = struct.unpack('<36sIIII', e)
        name = name.split(b'\0', 1)[0].decode('ascii')
        if first + count > len(extents):
            p.error('Invalid extent index')
        partitions[name] = extents[first:first+count]
    with zipfile.ZipFile(a.package) as z:
        manifest = json.loads(z.read('dsu-manifest.json'))
    for part in manifest['partitions']:
        mapped = partitions[part['name'] + '_gsi']
        if sum(e[0]*512 for e in mapped) != part['size']:
            p.error('Mapped size mismatch: ' + part['name'])
        commands = []
        for sectors, kind, target, source in mapped:
            if kind not in (0, 1) or source >= len(devices):
                p.error('Unsupported extent')
            device = devices[source] if kind == 0 else '/dev/zero'
            offset = target*512 if kind == 0 else 0
            commands.append('dd if=' + device + ' bs=4194304 iflag=skip_bytes,count_bytes'
                            ' skip=' + str(offset) + ' count=' + str(sectors*512) + ' status=none')
        digest = root('( ' + '; '.join(commands) + ' ) | sha256sum').decode().split()[0]
        if digest != part['sha256']:
            p.error('Raw extent hash mismatch: ' + part['name'] + ': ' + digest)
        print(part['name'] + ': raw DSU blocks verified', flush=True)
    userdata = sum(e[0]*512 for e in partitions['userdata_gsi'])
    if userdata != manifest['userdata_bytes']:
        p.error('Userdata allocation mismatch')
    print('Private userdata allocation verified: ' + str(userdata) + ' bytes')


if __name__ == '__main__':
    main()
