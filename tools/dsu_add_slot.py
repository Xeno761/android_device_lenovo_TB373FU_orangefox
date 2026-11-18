#!/usr/bin/env python3
"""Add a DSU slot without invoking the stock installer's remove-existing path."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import zipfile


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--adb', default='adb')
    p.add_argument('--serial', required=True)
    p.add_argument('--package', type=Path, required=True)
    p.add_argument('--slot', required=True)
    p.add_argument('--preserve-slot', default='tb373fu_oneui9')
    p.add_argument('--log', type=Path, required=True)
    p.add_argument('--resume-incomplete', action='store_true')
    a = p.parse_args()
    for slot in (a.slot, a.preserve_slot):
        if not re.fullmatch(r'[A-Za-z0-9_-]+', slot):
            p.error('Invalid slot name')
    if a.slot == a.preserve_slot:
        p.error('New and preserved slots must differ')
    base = [a.adb, '-s', a.serial]

    def command(text):
        return base + ['shell', "su -c '" + text + "'"]

    def root(text):
        return subprocess.check_output(command(text), text=True).strip()

    if 'uid=0' not in root('id'):
        p.error('Root required')
    if root('getprop ro.gsid.image_running') == '1':
        p.error('Boot stock first; cannot install while a DSU guest is running')
    target = '/data/gsi/dsu/' + a.slot
    meta = '/metadata/gsi/dsu/' + a.slot
    exists = root('if [ -e ' + target + ' ] || [ -e ' + meta + ' ]; then echo exists; fi')
    if exists:
        if not a.resume_incomplete:
            p.error('Target slot already exists; refusing to overwrite')
        if root('if [ -f ' + meta + '/complete ]; then echo complete; fi'):
            p.error('Refusing to resume a completed slot')
    preserved = '/metadata/gsi/dsu/' + a.preserve_slot
    if root('cat ' + preserved + '/complete') != 'OK':
        p.error('Preserved installation is incomplete')
    snapshot_command = ('sha256sum ' + preserved + '/lp_metadata ' + preserved + '/complete ' +
                        preserved + '/metadata_encryption_dir')
    before = root(snapshot_command)
    remote = '/data/system/tb373fu-dsu-prototype.zip'
    if int(root('stat -c %s ' + remote)) != a.package.stat().st_size:
        p.error('Staged package missing or wrong size')
    offsets = {}
    with zipfile.ZipFile(a.package) as z, a.package.open('rb') as raw:
        plan = json.loads(z.read('dsu-manifest.json'))
        for entry in z.infolist():
            if not entry.filename.endswith('.img'):
                continue
            if entry.compress_type != zipfile.ZIP_STORED or entry.flag_bits & 1:
                p.error('A stored, unencrypted DSU ZIP is required')
            raw.seek(entry.header_offset)
            local = raw.read(30)
            if local[:4] != b'PK\x03\x04':
                p.error('Invalid ZIP local header')
            name_len, extra_len = struct.unpack_from('<HH', local, 26)
            offsets[entry.filename] = entry.header_offset + 30 + name_len + extra_len
    free = int(root('stat -f -c %a /data')) * int(root('stat -f -c %S /data'))
    if free < plan['installed_bytes'] + (4 << 30):
        p.error('Insufficient free storage')
    allowed = {'system', 'system_ext', 'product', 'vendor', 'system_dlkm', 'vendor_dlkm', 'odm_dlkm', 'odm'}
    if any(x['name'] not in allowed or x['size'] <= 0 for x in plan['partitions']):
        p.error('Invalid partition manifest')
    tasks = [('userdata', plan['userdata_bytes'], False)]
    if a.resume_incomplete:
        size = int(root('stat -c %s ' + target + '/userdata_gsi.img.0000'))
        if size != plan['userdata_bytes']:
            p.error('Existing incomplete slot has an unexpected userdata size')
        tasks = []
    tasks += [(x['name'], x['size'], True) for x in plan['partitions']]
    success = False
    with a.log.open('x', encoding='utf-8') as log:
        log.write('Preserved metadata before installation:\n' + before + '\n')
        log.flush()
        try:
            for name, size, readonly in tasks:
                print('Installing ' + a.slot + ': ' + name, flush=True)
                install = ('gsi_tool create-partition --install-dir ' + target +
                           ' --partition-name ' + name + ' --size ' + str(size))
                if readonly:
                    offset = offsets[name + '.img']
                    install = ('dd if=' + remote + ' bs=4194304 iflag=skip_bytes,count_bytes'
                               ' skip=' + str(offset) + ' count=' + str(size) +
                               ' status=none | ' + install)
                else:
                    install += ' --readwrite'
                # Each CLI operation temporarily enables the new slot; disable it immediately.
                script = ('set -o pipefail; ' + install +
                          '; result=$?; gsi_tool disable; exit $result')
                subprocess.run(command(script), stdout=log, stderr=subprocess.STDOUT,
                               check=True, timeout=600)
                log.flush()
            after = root(snapshot_command)
            log.write('\nPreserved metadata after installation:\n' + after + '\n')
            if before != after:
                raise RuntimeError('Preserved slot metadata changed; investigate before booting')
            if root('cat ' + meta + '/complete') != 'OK':
                raise RuntimeError('New installation did not complete')
            success = True
        finally:
            if not success:
                root('gsi_tool cancel')
            root('gsi_tool disable')
            if not success:
                root('if [ -f ' + meta + '/complete ]; then rm -f ' + meta + '/complete; fi')
    print('New slot installed and disabled. Preserved slot metadata is unchanged.', flush=True)


if __name__ == '__main__':
    main()
