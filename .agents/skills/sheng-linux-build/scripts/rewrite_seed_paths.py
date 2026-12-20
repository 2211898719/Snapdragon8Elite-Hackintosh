#!/usr/bin/env python3
import json
import sys
from pathlib import Path

seed_paths = json.loads((Path.home() / 'unixnu-local/kernel-seed/build-paths.json').read_text())
tree_dir = Path(sys.argv[1]).resolve()

replacements = [
    (seed_paths['tree'], str(tree_dir)),
    (seed_paths['sdk'], str(Path.home() / 'unixnu-local/kernel-seed/iphoneos-sdk')),
    (seed_paths['toolchain'], str(Path.home() / 'unixnu-local/toolchain/CommandLineTools/usr')),
    ('/Users/runner/work/UniXNU-sheng/UniXNU-sheng/UniXNU', str(Path.home() / 'unixnu-local/src/UniXNU-clean')),
]

xnu_build = tree_dir / 'build/xnu'
exts = {'.json', '.linkarchives', '.linkarguments', '.filelist', '.libfilelist', '.LDFLAGS', '.d', '.exp'}
changed = 0
for p in xnu_build.rglob('*'):
    if not p.is_file() or p.is_symlink():
        continue
    if p.suffix not in exts and p.name != '.LDFLAGS' and not p.name.endswith('.linkarchives') and not p.name.endswith('.linkarguments'):
        continue
    raw = p.read_bytes()
    if b'\x00' in raw:
        continue
    text = raw.decode('utf-8', errors='surrogateescape')
    orig = text
    for old, new in replacements:
        if old in text:
            text = text.replace(old, new)
    if text != orig:
        p.write_text(text, encoding='utf-8', errors='surrogateescape')
        changed += 1
print(f'rewrote {changed} files under {xnu_build}')
