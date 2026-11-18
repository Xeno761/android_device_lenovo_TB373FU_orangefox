#!/usr/bin/env python3
"""Preserve original newc metadata while adding the ROM Manager payload."""
from pathlib import Path
import hashlib
import argparse
import json

tree = Path(__file__).resolve().parents[1]
base = tree.parent
parser=argparse.ArgumentParser()
parser.add_argument('--base',type=Path)
parser.add_argument('--recovery-executable',type=Path)
parser.add_argument('--library',action='append',default=[],help='NAME=/path/to/rebuilt/library.so')
args=parser.parse_args()
payload = {'system/bin/fox_rom_manager': (tree/'out/fox_rom_manager').read_bytes()}
if not args.base:
    payload['system/bin/tb373fu_crypto_profile'] = (base/'crypto-profile-dsu-fixed').read_bytes()
theme = tree/'components/recovery/gui/theme/landscape_hdpi'
payload['system/bin/tb373fu_prepare_multiboot.sh'] = (tree/'recovery/root/system/bin/tb373fu_prepare_multiboot.sh').read_bytes()
for name in ('tb373fu_wait_tee.sh','tb373fu_usb_storage.sh'):
    payload['system/bin/'+name]=(tree/'recovery/root/system/bin'/name).read_bytes()
payload['system/etc/twrp.flags']=(tree/'recovery/root/system/etc/twrp.flags').read_bytes()
if args.recovery_executable:
    executable=args.recovery_executable.read_bytes()
    if executable[:4]!=b'\x7fELF': raise ValueError('Recovery executable is not ELF')
    payload['system/bin/recovery']=executable
for argument in args.library:
    name,path=argument.split('=',1)
    if Path(name).name!=name or not name.endswith('.so'): raise ValueError('Invalid library name')
    payload['system/lib64/'+name]=Path(path).read_bytes()
payload['init.recovery.microtrust.rc'] = (tree/'recovery/root/init.recovery.microtrust.rc').read_bytes()
for p in (theme/'images/SVG/NavPanel').glob('rm_button_*.svg'):
    payload['twres/images/SVG/NavPanel/'+p.name] = p.read_bytes()
for rel in ['ui.xml', 'resources/vars.xml', 'pages/roms.xml', 'pages/reboot.xml',
            'pages/wipe.xml', 'pages/templates/base.xml', 'images/SVG/NavPanel/roms.svg']:
    payload['twres/'+rel] = (theme/rel).read_bytes()
for p in (theme/'themes/styles').glob('*.xml'):
    payload['twres/themes/styles/'+p.name] = p.read_bytes()
original = b'' if args.base else (base/'recovery.cpio').read_bytes()
if args.base:
    from repack_current_vendor_boot import layout, decode
    from validate_ramdisk_stream import read_cpio
    fragments=[body for _,kind,name,body in layout(args.base.read_bytes())[3] if kind==2 and name=='recovery']
    if len(fragments)!=1: raise ValueError('Expected one recovery fragment')
    original=decode(fragments[0])
    files=read_cpio(original)[2]
    detector=bytes(files['system/bin/tb373fu_crypto_profile'][1])
    marker=b'\0gsi/dsu/active\0'
    if detector.count(marker)==1: detector=detector.replace(marker,b'\0gsi/dsu/booted\0')
    elif detector.count(b'\0gsi/dsu/booted\0')!=1: raise ValueError('Unrecognized crypto detector')
    payload['system/bin/tb373fu_crypto_profile']=detector
    init=bytes(files['init.recovery.microtrust.rc'][1])
    needle=b'/system/bin/tb373fu_crypto_profile --prepare'
    if init.count(needle)!=1: raise ValueError('Unrecognized crypto startup')
    payload['init.recovery.microtrust.rc']=init.replace(needle,b'/system/bin/sh /system/bin/tb373fu_prepare_multiboot.sh')
for name, body in payload.items():
    if name.endswith(('.sh', '.rc', '.flags')):
        payload[name] = body.replace(b'\r\n', b'\n')
payload_hashes = {name: hashlib.sha256(body).hexdigest() for name, body in payload.items()}
result = bytearray()
seen = set()

def emit(name, fields, body):
    fields = list(fields)
    encoded = name.encode()+b'\0'
    fields[6], fields[11], fields[12] = len(body), len(encoded), 0
    result.extend(b'070701'+b''.join(f'{v:08x}'.encode() for v in fields))
    result.extend(encoded)
    result.extend(b'\0'*(-len(result)%4))
    result.extend(body)
    result.extend(b'\0'*(-len(result)%4))

pos = 0
while original[pos:pos+6] in (b'070701', b'070702'):
    fields = [int(original[pos+6+i*8:pos+14+i*8],16) for i in range(13)]
    start = pos+110
    name = original[start:start+fields[11]-1].decode()
    start = (start+fields[11]+3)&~3
    body = original[start:start+fields[6]]
    pos = (start+fields[6]+3)&~3
    if name == 'TRAILER!!!': break
    key = name.removeprefix('./')
    seen.add(key)
    emit(name, fields, payload.pop(key, body))
for name, body in payload.items():
    parts = name.split('/')
    for i in range(1,len(parts)):
        directory = '/'.join(parts[:i])
        if directory not in seen:
            emit(directory,[0,0o40755,0,0,2,0,0,0,0,0,0,0,0],b'')
            seen.add(directory)
    emit(name,[0,0o100755 if name.startswith('system/bin/') else 0o100644,0,0,1,0,0,0,0,0,0,0,0],body)
emit('TRAILER!!!',[0]*13,b'')
output = tree/'out/rom-manager-recovery.cpio'
output.write_bytes(result)
(tree/'out/rom-manager-payload.json').write_text(json.dumps(payload_hashes, indent=2)+'\n')
print(output, hashlib.sha256(result).hexdigest())
