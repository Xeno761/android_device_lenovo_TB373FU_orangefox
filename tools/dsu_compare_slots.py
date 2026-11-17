#!/usr/bin/env python3
"""Check that two DSU slots use disjoint physical backing extents."""
import argparse
import hashlib
import re
import struct
import subprocess


def ranges(data):
    if data[:4] != b'gDla' or data[4096:4100] != b'0PLA':
        raise ValueError('Invalid LP image')
    size = struct.unpack_from('<I', data, 4104)[0]
    header = bytearray(data[4096:4096+size])
    checksum = bytes(header[12:44]); header[12:44] = bytes(32)
    if hashlib.sha256(header).digest() != checksum:
        raise ValueError('Invalid metadata checksum')
    length = struct.unpack_from('<I', header, 44)[0]
    tables = data[4096+size:4096+size+length]
    if hashlib.sha256(tables).digest() != header[48:80]:
        raise ValueError('Invalid tables checksum')

    def table(at, expected):
        offset, count, stride = struct.unpack_from('<III', header, at)
        if stride != expected or offset+count*stride > len(tables):
            raise ValueError('Invalid table bounds')
        return [tables[offset+i*stride:offset+(i+1)*stride] for i in range(count)]

    devices = [x[24:60].split(b'\0', 1)[0].decode() for x in table(116, 64)]
    extents = [struct.unpack('<QIQI', x) for x in table(92, 24)]
    result = []
    for entry in table(80, 52):
        name, flags, first, count, group = struct.unpack('<36sIIII', entry)
        name = name.split(b'\0', 1)[0].decode()
        if first+count > len(extents):
            raise ValueError('Invalid extent bounds')
        for sectors, kind, target, source in extents[first:first+count]:
            if kind == 0:
                result.append((devices[source], target, target+sectors, name))
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--adb', default='adb')
    p.add_argument('--serial', required=True)
    p.add_argument('slots', nargs=2)
    a = p.parse_args()
    sets = []
    for slot in a.slots:
        if not re.fullmatch('[A-Za-z0-9_-]+', slot):
            p.error('Invalid slot')
        data = subprocess.check_output([a.adb, '-s', a.serial, 'exec-out',
               "su -c 'cat /metadata/gsi/dsu/" + slot + "/lp_metadata'"])
        sets.append(ranges(data))
    for left in sets[0]:
        for right in sets[1]:
            if left[0] == right[0] and max(left[1], right[1]) < min(left[2], right[2]):
                p.error('Overlapping backing storage: ' + str(left) + ' / ' + str(right))
    print('PASS: all physical extents are disjoint, including both userdata images.')
    for slot, entries in zip(a.slots, sets):
        userdata = sum(end-start for dev, start, end, name in entries if name == 'userdata_gsi') * 512
        print(slot + ': private userdata = ' + str(userdata) + ' bytes')


if __name__ == '__main__':
    main()
