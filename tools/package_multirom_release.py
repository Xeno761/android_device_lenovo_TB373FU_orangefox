#!/usr/bin/env python3
"""Assemble release assets from a validated recovery image, without flashing."""
from pathlib import Path
import argparse, hashlib, subprocess, zipfile
from repack_current_vendor_boot import layout, decode

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--image', type=Path, required=True)
parser.add_argument('--output-dir', type=Path, required=True)
parser.add_argument('--notes', type=Path, required=True)
args=parser.parse_args()
root=args.output_dir.resolve()
root.mkdir(parents=True, exist_ok=True)
source=args.image.resolve()
output=root/'OrangeFox-TB373FU-MultiROM-vendor_boot.img'
data=source.read_bytes()
if output.exists(): assert output.read_bytes()==data
else: output.write_bytes(data)
archive=decode(next(body for _,kind,name,body in layout(data)[3] if kind==2 and name=='recovery'))
recovery=subprocess.run(['lz4','-l','-c'],input=archive,stdout=subprocess.PIPE,check=True).stdout
kit=root/'TB373FU-OrangeFox-MultiROM-repack-kit.zip'
readme='''OrangeFox MultiROM recovery repack kit — TB373FU

This kit contains the exact recovery archive from the released image, NOT the
platform drivers, kernel or a full Android build tree.

Requirements: Linux/WSL, Python 3.14 (compression.zstd), lz4, liblz4, libzstd,
and avbtool on PATH or /usr/local/bin/avbtool. Obtain avbtool from AOSP.

1. Extract this kit into a new directory.
2. Copy your compatible full 64 MiB vendor_boot backup into it as vendor_boot.img.
3. Linux/WSL: bash repack_recovery.sh
   Windows with WSL configured: powershell -File repack_recovery.ps1
4. Output: vendor_boot-repacked.img. Existing output is never overwritten.

The script replaces only the recovery fragment and preserves the supplied base's
other ramdisk fragments and DTB. It regenerates an unsigned NONE AVB hash footer.
This does not guarantee kernel, driver, encryption or boot compatibility. Do not
use unrelated device/firmware bases. Keep a known-good original for rollback.
This kit never flashes automatically. Follow the release notes for limitations.
'''
tools=Path(__file__).parent
with zipfile.ZipFile(kit,'x',compression=zipfile.ZIP_DEFLATED) as z:
    z.writestr('README.txt',readme)
    z.writestr('recovery.cpio.lz4',recovery)
    z.write(args.notes,'RELEASE-NOTES.md')
    for name in ['repack_recovery.py','repack_recovery.sh','repack_recovery.ps1','repack_current_vendor_boot.py','validate_recovery_image.py','validate_ramdisk_stream.py']:
        body=(tools/name).read_bytes()
        if name.endswith('.sh'): body=body.replace(b'\r\n',b'\n')
        z.writestr(name,body)
with zipfile.ZipFile(kit) as z: assert z.testzip() is None
checks=root/'MultiROM-SHA256SUMS.txt'
checks.write_text(''.join(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+p.name+'\n' for p in [output,kit]),encoding='ascii')
print(checks.read_text())
