#!/usr/bin/env python3
"""Open-source buildability & clean-export gate (prevents local-only repo gaps).

Exports a clean tree via ``git archive`` (completely isolated from local
untracked/ignored files) and enforces:
  1. `.gitignore` uses anchored `/src/` (no unanchored `src/` hiding nested sources).
  2. Nested `src/` source trees under `metal-v2/` and `drivers/` are present in Git.
  3. Core build entrypoints (`build-native-kext.py`, >=25 `build-native-*.sh`,
     `build-kc-k27.sh`, `build-fd.sh`, `build-k273-image.sh`, `build-ram-images.py`,
     `mkbootimg.py`, `sign_macho_4k.py`, `make-k273-data-seed-linux.sh`,
     `darwin-a830-{cc,cxx,ld}`, `meson-cross-darwin-arm64e.ini.in`) exist in the clean export.
  4. Mesa `85fda3b` patch exists in the clean export and carries both hard anchors
     required by `build-bundle-f1-a830-debian.sh` (`compiler->gen >= 8`, `'darwin'`).
  5. Zero forbidden binaries, zero >2 MiB files, and zero personal leaks / LAN IPs
     across the entire clean export.
"""

from __future__ import annotations

import argparse
import io
import os
import re
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

FORBIDDEN_EXTS = {
    ".o", ".a", ".dylib", ".so", ".img", ".bin", ".mbn", ".elf", ".dmg",
    ".pkg", ".ipsw", ".zip", ".tar", ".gz", ".xz", ".zst", ".trustcache",
}
MAX_FILE_BYTES = 2 * 1024 * 1024

LEAK_PATTERNS = [
    ("LAN IP 10.0.0.x", re.compile(rb"10\.0\.0\.\d+")),
    ("LAN IP 192.168.x.x", re.compile(rb"192\.168\.\d+\.\d+")),
    ("Local Mac user path", re.compile(rb"/Users/joney")),
    ("Local Debian user path", re.compile(rb"/home/piano")),
    ("GitHub PAT", re.compile(rb"\bgh[po]_[A-Za-z0-9_]{20,}")),
    ("Private key block", re.compile(rb"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
]

REQUIRED_FILES = [
    "tooling/k27/build-native-kext.py",
    "tooling/k27/build-native-image.sh",
    "tooling/kc/build-kc-k27.sh",
    "tooling/firmware/build-fd.sh",
    "tooling/k273/build-k273-image.sh",
    "tooling/bootimg/build-ram-images.py",
    "tooling/bootimg/mkbootimg.py",
    "tooling/k27/sign_macho_4k.py",
    "tooling/userland/make-k273-data-seed-linux.sh",
    "metal-v2/build-bundle-f1-a830-debian.sh",
    "metal-v2/meson-cross-darwin-arm64e.ini.in",
    "metal-v2/bin/darwin-a830-cc",
    "metal-v2/bin/darwin-a830-cxx",
    "metal-v2/bin/darwin-a830-ld",
    "metal-v2/patches/mesa/0001-mesa-85fda3b-darwin-a830-gen8.patch",
    "metal-v2/unixnu-nativemetal/cpp/air-to-nir/src/air_to_nir.cpp",
    "metal-v2/unixnu-nativemetal/cpp/pm4-a830/src/pm4_a830_cabi.cpp",
    "metal-v2/unixnu-nativemetal/rust/metal-plan/src/batch_builder.rs",
    "metal-v2/unixnu-nativemetal/rust/backend-xnu-adreno/src/lib.rs",
    "drivers/PianoMicNS/third_party/rnnoise/src/denoise.c",
]


def check_clean_tree(tree_root: Path) -> list[str]:
    errors: list[str] = []

    # 1. .gitignore anchored /src/
    gi = tree_root / ".gitignore"
    if not gi.is_file():
        errors.append("MISSING .gitignore")
    else:
        for idx, line in enumerate(gi.read_text(errors="replace").splitlines(), 1):
            if line.strip() == "src/":
                errors.append(f".gitignore:{idx} has unanchored 'src/' (must be '/src/')")

    # 2. Required build scripts, Mesa patch, and nested src/ sources
    for rel in REQUIRED_FILES:
        if not (tree_root / rel).is_file():
            errors.append(f"MISSING required file in clean export: {rel}")

    native_builders = list((tree_root / "tooling/k27").glob("build-native-*.sh"))
    if len(native_builders) < 25:
        errors.append(f"Expected >=25 tooling/k27/build-native-*.sh scripts, found {len(native_builders)}")

    # 3. Mesa 85fda3b patch hard anchors
    mesa_patch = tree_root / "metal-v2/patches/mesa/0001-mesa-85fda3b-darwin-a830-gen8.patch"
    if mesa_patch.is_file():
        ptxt = mesa_patch.read_text(errors="replace")
        if "compiler->gen >= 8" not in ptxt:
            errors.append("Mesa patch missing hard anchor 'compiler->gen >= 8' (ir3_delay.c)")
        if "'darwin'" not in ptxt or "tu-darwin-abi-dir" not in ptxt:
            errors.append("Mesa patch missing hard anchor 'darwin' / 'tu-darwin-abi-dir' (meson.options)")


    # 3b. No HTML anti-bot/Anubis pollution in any .patch file
    for pfile in sorted(tree_root.rglob("*.patch")):
        pt = pfile.read_text(errors="replace").lower()
        if "<!doctype html" in pt or "making sure you" in pt:
            errors.append(f"HTML anti-bot pollution in patch: {pfile.relative_to(tree_root).as_posix()}")

    # 3c. No stale pre-monorepo paths ($D/package/, root unixnu.lock/board.toml, $D/patches/k27) in tooling/ & scripts/
    stale_re = re.compile(r'\$D/package/|["\x27]package/|\$D/unixnu\.lock|\$D/board\.toml|\$D/patches/k27')
    for base_name in ("tooling", "scripts"):
        bdir = tree_root / base_name
        if not bdir.is_dir():
            continue
        for sf in sorted(bdir.rglob("*")):
            if not sf.is_file() or sf.suffix in (".pyc", ".png", ".jpg", ".webp"):
                continue
            for ln, line in enumerate(sf.read_text(errors="replace").splitlines(), 1):
                if line.lstrip().startswith("#"):
                    continue
                if stale_re.search(line):
                    errors.append(f"STALE monorepo path: {sf.relative_to(tree_root).as_posix()}:{ln}")
                    break

    # 3d. build-native-standin.sh must compile KeyStoreStandIn.cpp and SepManagerStandIn.cpp
    standin_sh = tree_root / "tooling/k27/build-native-standin.sh"
    if standin_sh.is_file():
        stxt = standin_sh.read_text(errors="replace")
        for req_cpp in ("KeyStoreStandIn.cpp", "SepManagerStandIn.cpp"):
            if req_cpp not in stxt:
                errors.append(f"build-native-standin.sh missing {req_cpp}")


    # 3e. No personal $HOME/piano-macos-build defaults in metal-v2/build-bundle-f1-a830-debian.sh
    bb = tree_root / "metal-v2/build-bundle-f1-a830-debian.sh"
    if bb.is_file() and "$HOME/piano-macos-build" in bb.read_text(errors="replace"):
        errors.append("metal-v2/build-bundle-f1-a830-debian.sh still defaults to $HOME/piano-macos-build")

    # 3f. No stale ../../../package/ includes in tooling/
    for sf in sorted((tree_root / "tooling").rglob("*")):
        if sf.is_file() and sf.suffix in (".c", ".h", ".cpp", ".mm", ".sh", ".py", "") and "../../../package/" in sf.read_text(errors="replace"):
            errors.append(f"STALE ../../../package/ include: {sf.relative_to(tree_root).as_posix()}")

    # 3g. No broken relative links to docs/drivers/ in drivers/*/README.md
    for rm in sorted((tree_root / "drivers").rglob("README.md")):
        if "docs/drivers/" in rm.read_text(errors="replace") and "](" in rm.read_text(errors="replace"):
            if re.search(r"\]\([^)]*docs/drivers/", rm.read_text(errors="replace")):
                errors.append(f"BROKEN docs/drivers/ link in {rm.relative_to(tree_root).as_posix()}")

    # 4. Forbidden binaries, >2 MiB files, and leaks across the entire clean export
    for path in sorted(tree_root.rglob("*")):
        if not path.is_file():
            continue
        rel = path.relative_to(tree_root)
        rel_str = rel.as_posix()
        size = path.stat().st_size
        if size > MAX_FILE_BYTES:
            errors.append(f"OVERSIZED (>2 MiB): {rel_str} ({size} bytes)")
        if path.suffix.lower() in FORBIDDEN_EXTS:
            errors.append(f"FORBIDDEN binary extension: {rel_str}")
        # Skip self-definition of leak regexes in this checker & its unit tests
        if rel_str in ("tools/check-oss-buildability.py", "tools/tests/test_oss_buildability.py"):
            continue
        data = path.read_bytes()
        for label, pat in LEAK_PATTERNS:
            if pat.search(data):
                errors.append(f"LEAK ({label}): {rel_str}")

    return errors


def export_git_ref(repo: Path, ref: str, dest: Path) -> None:
    proc = subprocess.run(
        ["git", "-C", str(repo), "archive", "--format=tar", ref],
        capture_output=True,
        check=True,
    )
    with tarfile.open(fileobj=io.BytesIO(proc.stdout), mode="r:") as tf:
        tf.extractall(dest)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", default=str(Path(__file__).resolve().parents[1]))
    ap.add_argument("--ref", default="HEAD", help="Git ref to export cleanly (default: HEAD)")
    ap.add_argument("--dir", help="Check an existing directory instead of exporting a git ref")
    args = ap.parse_args(argv)

    if args.dir:
        errors = check_clean_tree(Path(args.dir))
        label = args.dir
    else:
        with tempfile.TemporaryDirectory(prefix="oss-clean-export-") as td:
            export_git_ref(Path(args.repo), args.ref, Path(td))
            errors = check_clean_tree(Path(td))
        label = f"git archive {args.ref}"

    if errors:
        print(f"FAIL ({len(errors)} issues in {label}):", file=sys.stderr)
        for e in errors[:40]:
            print(f"  - {e}", file=sys.stderr)
        return 1
    print(f"PASS: clean export ({label}) verified — all nested src/, build scripts, Mesa 85fda3b patch, 0 binaries, 0 leaks.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
