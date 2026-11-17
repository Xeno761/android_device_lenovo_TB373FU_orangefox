#!/usr/bin/env python3
"""Explicit, shallow source sync. Never syncs a whole Android manifest."""
import argparse
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--root', type=Path, required=True)
    p.add_argument('--manifest', type=Path, required=True)
    p.add_argument('paths', nargs='+')
    a = p.parse_args()
    manifest = ET.parse(a.manifest).getroot()
    remotes = {x.attrib['name']: x.attrib['fetch'] for x in manifest.findall('remote')}
    default = manifest.find('default').attrib
    projects = {x.attrib.get('path', x.attrib['name']): x for x in manifest.findall('project')}
    for path in a.paths:
        if any(x in path.lower() for x in ('rust', 'darwin', 'windows', 'prebuilts/sdk', 'kernel/prebuilts')):
            p.error('Excluded source/toolchain: ' + path)
        if path not in projects:
            p.error('Path absent from pinned manifest: ' + path)
    a.root.mkdir(parents=True, exist_ok=True)
    for path in a.paths:
        project = projects[path]
        directory = a.root / path
        if directory.exists():
            print('Already present: ' + path, flush=True)
            continue
        url = remotes[project.attrib.get('remote', default['remote'])].rstrip('/') + '/' + project.attrib['name']
        revision = project.attrib.get('revision', default['revision'])
        directory.mkdir(parents=True)
        print('Fetching only ' + path + ' @ ' + revision, flush=True)
        subprocess.run(['git', 'init', '-q', str(directory)], check=True)
        subprocess.run(['git', '-C', str(directory), 'remote', 'add', 'origin', url], check=True)
        subprocess.run(['git', '-C', str(directory), 'fetch', '--depth=1', '--no-tags', 'origin', revision], check=True)
        subprocess.run(['git', '-C', str(directory), 'checkout', '-q', '--detach', 'FETCH_HEAD'], check=True)
        for item in project:
            if item.tag not in ('linkfile', 'copyfile'):
                continue
            src, dst = directory / item.attrib['src'], a.root / item.attrib['dest']
            dst.parent.mkdir(parents=True, exist_ok=True)
            if dst.exists() or dst.is_symlink():
                continue
            if item.tag == 'linkfile':
                dst.symlink_to(src)
            else:
                import shutil
                shutil.copyfile(src, dst)


if __name__ == '__main__':
    main()
