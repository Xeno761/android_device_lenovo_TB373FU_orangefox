#!/usr/bin/env python3
"""ADB driver for the DSU prototype. Install stages images but never reboots."""
import argparse
import json
from pathlib import Path
import subprocess
import zipfile


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('action', choices=('preflight', 'install', 'start', 'status', 'verify'))
    p.add_argument('--adb', default='adb')
    p.add_argument('--serial')
    p.add_argument('--package', type=Path)
    a = p.parse_args()
    if a.action == 'verify':
        import hashlib
        if not a.package:
            p.error('--package required')
        with zipfile.ZipFile(a.package) as z:
            manifest = json.loads(z.read('dsu-manifest.json'))
            for entry in manifest['partitions']:
                digest = hashlib.sha256()
                with z.open(entry['name'] + '.img') as image:
                    while block := image.read(4 << 20):
                        digest.update(block)
                if digest.hexdigest() != entry['sha256']:
                    p.error('Checksum mismatch: ' + entry['name'])
                print(entry['name'] + ': verified', flush=True)
        return
    if not a.serial:
        p.error('--serial required for device operations')
    base = [a.adb, '-s', a.serial]

    def adb(*args):
        return subprocess.check_output(base + list(args), text=True).strip()

    def root(command):
        return adb('shell', 'su', '-c', "'" + command + "'")

    if a.action == 'status':
        print(root('gsi_tool status'))
        return
    model = adb('shell', 'getprop', 'ro.product.device')
    if model != 'TB373FU':
        p.error('This prototype targets TB373FU only')
    if 'uid=0' not in root('id'):
        p.error('Root access required for DSU preflight')
    state = root('gsi_tool status')
    if state != 'normal':
        p.error('Existing/active DSU detected; refusing to replace it: ' + state)
    if adb('shell', 'getprop', 'ro.boot.verifiedbootstate') != 'orange':
        p.error('Unlocked bootloader required for this custom ROM')
    if not adb('shell', 'pm', 'path', 'com.android.dynsystem').startswith('package:'):
        p.error('Android DSU installer is missing')
    free = int(root('stat -f -c %a /data')) * int(root('stat -f -c %S /data'))
    result = {'device': model, 'dsu_status': state, 'available_bytes': free}
    if a.package:
        with zipfile.ZipFile(a.package) as z:
            plan = json.loads(z.read('dsu-manifest.json'))
            expected = {x['name'] + '.img': x['size'] for x in plan['partitions']}
            actual = {i.filename: i.file_size for i in z.infolist() if i.filename.endswith('.img')}
            if actual != expected or len(actual) != len(plan['partitions']):
                p.error('ZIP entries do not match manifest')
            required = plan['installed_bytes'] + a.package.stat().st_size + (2 << 30)
            if free < required:
                p.error('Not enough space for package, installed images, userdata, and headroom')
            result.update(userdata_bytes=plan['userdata_bytes'], required_bytes=required)
    print(json.dumps(result, indent=2), flush=True)
    if a.action not in ('install', 'start'):
        return
    if not a.package:
        p.error('--package required for install')
    staging = '/data/local/tmp/tb373fu-dsu-prototype.zip'
    remote = '/data/system/tb373fu-dsu-prototype.zip'
    if a.action == 'install':
        if root('if [ -e ' + remote + ' ]; then echo exists; fi'):
            p.error('Staged system package already exists; use start')
        subprocess.run(base + ['push', str(a.package), staging], check=True)
        root('mv ' + staging + ' ' + remote + ' && chown system:system ' + remote +
             ' && chmod 0600 ' + remote + ' && restorecon ' + remote)
    elif int(root('stat -c %s ' + remote)) != a.package.stat().st_size:
        p.error('Staged ZIP size mismatch; use install to transfer it')
    print(adb('shell', 'am', 'start', '-n',
              'com.android.dynsystem/.VerificationActivity',
              '-a', 'android.os.image.action.START_INSTALL',
              '-d', 'file://' + remote,
              '--el', 'KEY_USERDATA_SIZE', str(plan['userdata_bytes']),
              '--es', 'KEY_DSU_SLOT', 'tb373fu_oneui9',
              '--ez', 'KEY_ENABLE_WHEN_COMPLETED', 'false',
              '--ez', 'KEY_ONE_SHOT', 'true'))
    print('Installer requested. Complete any credential prompt on the tablet. '
          'Automatic boot selection is disabled; this script never reboots.')


if __name__ == '__main__':
    main()
