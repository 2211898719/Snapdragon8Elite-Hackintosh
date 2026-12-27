#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Create a side-by-side application Metal plug-in and a derived trust cache on Debian."""
import argparse
import hashlib
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

from seal_resources import BASE, PUBLICATION, REPO, inspect_bundle, seal

SIGN = REPO / 'tooling/k27/sign_macho_4k.py'
APPEND = REPO / 'tooling/native/dynamic-island/trustcache_append.py'


def command(*args, capture=False):
    return subprocess.run([sys.executable, *args], check=True, text=True,
                          stdout=subprocess.PIPE if capture else None).stdout


def build(source, revision, trustcache, base_cdhash, output):
    if not 1 <= revision <= 255 or not re.fullmatch('[0-9a-fA-F]{40}', base_cdhash):
        raise ValueError('expected revision 1..255 and a known compositor CDHash')
    if inspect_bundle(source) != BASE:
        raise ValueError('start with the standard NativeAdrenoMetalV2 bundle')
    name = f'{BASE}Client{revision}'
    contents = source / 'Contents'
    info = (contents / 'Info.plist').read_bytes()
    if plistlib.loads(info).get('CFBundleIdentifier') != 'org.unixnu.' + BASE:
        raise ValueError('unexpected source bundle identifier')
    if output.exists() or output.is_symlink():
        raise ValueError('output directory already exists')
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent, prefix='.client-') as temp:
        work = Path(temp) / 'stage'
        bundle = work / (name + '.bundle')
        c = bundle / 'Contents'
        exe = c / 'MacOS' / name
        exe.parent.mkdir(parents=True)
        (c / 'Resources').mkdir()
        shutil.copyfile(contents / 'MacOS' / BASE, exe)
        exe.chmod(0o755)
        shutil.copyfile(contents / PUBLICATION, c / PUBLICATION)
        # Preserve the base build's XML layout and the principal class name.
        plist = c / 'Info.plist'
        plist.write_bytes(info.replace((BASE + '</string>').encode(), (name + '</string>').encode()))
        identifier = 'org.unixnu.' + name
        if plistlib.loads(plist.read_bytes()).get('CFBundleIdentifier') != identifier:
            raise ValueError('client identifier mismatch')
        resources = seal(bundle)
        inputs = ('--info-plist', plist, '--code-resources', resources, exe)
        digest = command(SIGN, '--cdhash', '--identifier', identifier, *inputs, capture=True).strip()
        if not re.fullmatch('[0-9a-f]{40}', digest) or digest == base_cdhash.lower():
            raise ValueError('invalid client CDHash')
        command(SIGN, '--verify', *inputs)
        seal(bundle, verify=True)
        command(Path(__file__).with_name('check_bundle_macho.py'), exe)
        (work / f'{name}.cdhash').write_text(digest + '\n')
        command(APPEND, '--trustcache', trustcache, '--output', work / 'plugin.tc',
                '--cdhash', digest, '--expect-present', base_cdhash)
        archive = work / 'f1-stageA-nmv2.tar.gz'
        with tarfile.open(archive, 'w:gz', format=tarfile.USTAR_FORMAT) as tar:
            tar.add(bundle, arcname=bundle.name)
        files = [exe, plist, resources, archive, work / 'plugin.tc']
        lines = ['BUNDLE_CDHASH=' + digest] + [
            f'{hashlib.sha256(f.read_bytes()).hexdigest()}  {f.relative_to(work)}' for f in files]
        (work / 'f1-stageA-nmv2.manifest.txt').write_text('\n'.join(lines) + '\n')
        work.rename(output)
    print(f'Verified {name} {digest}, select with piano-metal-v2-client={revision}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True, help='freshly built Metal bundle')
    parser.add_argument('--revision', type=int, required=True)
    parser.add_argument('--trustcache', type=Path, required=True, help='original, unmodified trust cache')
    parser.add_argument('--base-cdhash', required=True, help='CDHash of the retained compositor bundle')
    parser.add_argument('--output', type=Path, required=True, help='new directory')
    args = parser.parse_args()
    try:
        build(args.source, args.revision, args.trustcache, args.base_cdhash, args.output)
    except (OSError, ValueError, plistlib.InvalidFileException, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
