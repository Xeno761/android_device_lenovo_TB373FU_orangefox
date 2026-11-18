#!/usr/bin/env python3
"""Verify packaged payload hashes and optionally extract its runtime libraries."""
import argparse
import hashlib
import json
from pathlib import Path
from repack_current_vendor_boot import layout, decode
from validate_ramdisk_stream import read_cpio

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--image', type=Path, required=True)
p.add_argument('--manifest', type=Path, required=True)
p.add_argument('--extract-libs', type=Path)
a = p.parse_args()
fragments = [body for _, kind, name, body in layout(a.image.read_bytes())[3]
             if kind == 2 and name == 'recovery']
if len(fragments) != 1:
    raise ValueError('Expected exactly one recovery fragment')
files = read_cpio(decode(fragments[0]))[2]
expected = json.loads(a.manifest.read_text())
for name, digest in expected.items():
    if name not in files or hashlib.sha256(files[name][1]).hexdigest() != digest:
        raise ValueError('Packaged payload mismatch: '+name)
if a.extract_libs:
    a.extract_libs.mkdir(parents=True, exist_ok=True)
    for name, (_, body) in files.items():
        parts = name.split('/')
        if len(parts) == 3 and parts[:2] == ['system', 'lib64'] and name.endswith('.so'):
            (a.extract_libs/parts[-1]).write_bytes(body)
print('PASS:', len(expected), 'packaged payload hashes match their build inputs')
