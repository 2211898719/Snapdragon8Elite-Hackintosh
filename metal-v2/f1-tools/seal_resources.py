#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Seal the publication marker in the CodeResources of a native Metal plug-in."""
import argparse
from pathlib import Path
import plistlib
import re
import runpy

REPO = Path(__file__).resolve().parents[2]
BASE = 'NativeAdrenoMetalV2'
PUBLICATION = f'Resources/{BASE}.publish'


def inspect_bundle(bundle: Path) -> str:
    if bundle.is_symlink() or not bundle.is_dir() or bundle.suffix != '.bundle':
        raise ValueError('expected a bundle directory')
    name = bundle.stem
    if not re.fullmatch(BASE + r'(?:Client[1-9][0-9]{0,2})?', name):
        raise ValueError('unexpected bundle basename')
    if name != BASE and int(name.split('Client')[-1]) > 255:
        raise ValueError('client revision must fit the device property')
    contents = bundle / 'Contents'
    wanted = {'Info.plist', f'MacOS/{name}', PUBLICATION}
    seen = set()
    for path in bundle.rglob('*'):
        if path.is_symlink():
            raise ValueError('symlinks are not supported inside the plug-in')
        if path.is_dir():
            if path != contents and path.relative_to(contents).as_posix() not in (
                    'MacOS', 'Resources', '_CodeSignature'):
                raise ValueError('unexpected bundle directory')
            continue
        if not path.is_file():
            raise ValueError('non-regular bundle entry')
        rel = path.relative_to(contents).as_posix()
        if rel != '_CodeSignature/CodeResources':
            seen.add(rel)
    if seen != wanted:
        raise ValueError('unexpected or missing Metal bundle files')
    info = plistlib.loads((contents / 'Info.plist').read_bytes())
    if (info.get('CFBundleExecutable') != name or info.get('CFBundleName') != name or
            info.get('NSPrincipalClass') != BASE + 'Device' or info.get('CFBundlePackageType') != 'BNDL'):
        raise ValueError('executable, class or package type mismatch')
    if (contents / PUBLICATION).read_bytes() != b'stageA2-non-compositor-opt-in\n':
        raise ValueError('unexpected Metal publication marker')
    return name


def seal(bundle: Path, verify: bool = False) -> Path:
    name = inspect_bundle(bundle)
    contents = bundle / 'Contents'
    # Reuse the repository's standard macOS resource rules. This bundle has
    # only one sealed resource, which is covered in both v1 and v2 tables.
    builder = REPO / 'tooling/camera/extension/build-linux-camera.py'
    resources = runpy.run_path(str(builder))['build_code_resources'](contents, name)
    table = plistlib.loads(resources)
    table['files'] = {PUBLICATION: table['files2'][PUBLICATION]['hash']}
    serialized = plistlib.dumps(table)
    target = contents / '_CodeSignature/CodeResources'
    if verify:
        if target.read_bytes() != serialized:
            raise ValueError('CodeResources does not match the bundle')
    else:
        target.parent.mkdir(exist_ok=True)
        if target.exists() and target.stat().st_nlink != 1:
            raise ValueError('refusing to replace a linked resource table')
        target.write_bytes(serialized)
    return target


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bundle', type=Path)
    parser.add_argument('--verify', action='store_true')
    args = parser.parse_args()
    try:
        print(seal(args.bundle, args.verify))
    except (OSError, ValueError, plistlib.InvalidFileException) as error:
        parser.error(str(error))
