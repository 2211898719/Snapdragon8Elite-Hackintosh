#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build a signed, on-demand AppKit test application with a stable bundle ID."""
from pathlib import Path
import plistlib
import runpy
import shutil
import subprocess
import sys
import tempfile


def package(executable: Path):
    products = {
        'piano-share-check-arm64': ('org.piano.check.share', 'Piano Share Check'),
        'piano-progress-check-arm64': ('org.piano.check.progress', 'Piano AirDrop Progress'),
        'piano-progress-check-arm64e': ('org.piano.check.progress', 'Piano AirDrop Progress'),
    }
    if executable.name not in products or executable.is_symlink():
        raise ValueError('expected a supported arm64 or arm64e probe')
    root = Path(__file__).resolve().parents[2]
    builder = root / 'tooling/camera/extension/build-linux-camera.py'
    signer = root / 'tooling/k27/sign_macho_4k.py'
    identifier, name = products[executable.name]
    parent = executable.parent
    if executable.name.endswith('-arm64e'):
        parent = parent / 'arm64e'
        parent.mkdir(exist_ok=True)
    destination = parent / (name + '.app')
    with tempfile.TemporaryDirectory(dir=executable.parent) as temp:
        stage = Path(temp) / destination.name
        contents = stage / 'Contents'
        binary = contents / 'MacOS' / name
        binary.parent.mkdir(parents=True)
        shutil.copyfile(executable, binary)
        binary.chmod(0o755)
        info = contents / 'Info.plist'
        plist = dict(CFBundleIdentifier=identifier,
            CFBundleName=name, CFBundleDisplayName=name, CFBundleExecutable=name,
            CFBundlePackageType='APPL', NSPrincipalClass='NSApplication',
            CFBundleShortVersionString='1.0', CFBundleVersion='1',
            LSMinimumSystemVersion='14.0', NSHighResolutionCapable=True)
        if identifier == 'org.piano.check.progress':
            plist['LSUIElement'] = True
        info.write_bytes(plistlib.dumps(plist))
        resources = contents / '_CodeSignature' / 'CodeResources'
        resources.parent.mkdir()
        resources.write_bytes(runpy.run_path(str(builder))['build_code_resources'](contents, name))
        inputs = ['--info-plist', info, '--code-resources', resources, binary]
        subprocess.run([sys.executable, signer, '--identifier', identifier, *inputs], check=True)
        subprocess.run([sys.executable, signer, '--verify', *inputs], check=True)
        if destination.exists():
            prior = destination / 'Contents' / 'Info.plist'
            if destination.is_symlink() or plistlib.loads(prior.read_bytes())['CFBundleIdentifier'] != identifier:
                raise ValueError('unexpected destination')
            destination.rename(Path(temp) / 'previous')
        stage.rename(destination)


if __name__ == '__main__':
    package(Path(sys.argv[1]))
