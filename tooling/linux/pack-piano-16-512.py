#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Assemble this release from verified private inputs on Linux. No images or recursive directory copies."""
import argparse
import hashlib
import os
import re
import stat
import sys
import zipfile
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "offline"))
from piano_kit import BUNDLE, CAMERA, EXPECTED, FILES, PINS, ROOT, parse_manifest, require

TOP = "Piano-16-512"


def checks(vtables, keeping):
    rows = [row.strip() for row in vtables.splitlines() if "vtable check" in row]
    require(len(rows) == 13 and len(set(rows)) == len(rows) and
            all(re.fullmatch(r"vtable check [A-Za-z0-9_]+ vs [A-Za-z0-9_]+: 0 problem slots", r)
                for r in rows), "Incomplete KC vtable data or unexpected problem slots")
    counts = re.findall(r"^keeping ([0-9]+) kexts\b", keeping, re.M)
    require(counts == ["74"], "Unexpected KC bundle count")
    return ("\n".join(rows + [f"keeping {counts[0]} kexts"]) + "\n").encode()


def mapping(args):
    inputs = {dest: ROOT / src for src, dest in FILES.items()}
    for name in PINS:
        tier, rel = name.split("/", 1)
        if name.startswith(CAMERA):
            inputs[name] = args.camera_dir / rel
        elif tier == "payloads":
            if rel.startswith(BUNDLE + "/"):
                inputs[name] = args.client_dir / rel
            else:
                inputs[name] = {
                    "kernel.macho": args.kc,
                    "kernel.macho.trustcache": args.trust,
                    "firmware/gen80000_sqe.fw": args.sqe,
                    "firmware/PianoAudio/fs19xx.fsm": args.audio,
                }[rel]
        else:
            if tier == "tablet" and ".app/" in rel:
                rel = "arm64e/" + rel
            inputs[name] = args.diagnostics / rel
    require(set(inputs) | {"payloads/kc-checks.txt"} == EXPECTED, "Incomplete allowlist")
    return inputs


def add(z, name, data):
    mode = 0o755 if ("/MacOS/" in name or name.startswith(("Mac/piano-", "tablet/piano-")) or
                     name.endswith(".command") or name == "tools/piano-update-16-512") else 0o644
    info = zipfile.ZipInfo(TOP + "/" + name, (2026, 12, 27, 0, 0, 0))
    info.create_system = 3
    info.external_attr = (stat.S_IFREG | mode) << 16
    z.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)


def package(args):
    inputs = mapping(args)
    log = checks(args.build_log.read_text(errors="replace"), args.kc_log.read_text(errors="replace"))
    require(args.output.suffix == ".zip", "Choose a new .zip filename")
    require(not args.output.is_symlink(), "Refusing a linked destination")
    with args.output.open("xb") as output:
        try:
            with zipfile.ZipFile(output, "w") as z:
                sums = []
                for name in sorted(EXPECTED):
                    if name in inputs:
                        p = inputs[name]
                        require(p.is_file() and not p.is_symlink(), f"Missing or linked input: {name}")
                        limit = 120_000_000 if name in PINS else 2_097_152
                        require(0 < p.stat().st_size <= limit, f"Unexpected size: {name}")
                        data = p.read_bytes()
                    else:
                        require(name == "payloads/kc-checks.txt", "Unexpected material")
                        data = log
                    sha = hashlib.sha256(data).hexdigest()
                    require(sha == PINS.get(name, sha), f"Unverified binary: {name}")
                    sums.append(f"{sha}  {name}\n")
                    add(z, name, data)
                    del data
                manifest = "".join(sums)
                parse_manifest(manifest)
                add(z, "SHA256SUMS", manifest.encode())
        except BaseException:
            args.output.unlink(missing_ok=True)
            raise
    with zipfile.ZipFile(args.output) as z:
        require(z.testzip() is None, "Archive CRC error")
        require(sorted(z.namelist()) == sorted(TOP + "/" + n for n in EXPECTED | {"SHA256SUMS"}),
                "Unexpected archive contents")
    print(f"PASS  {len(EXPECTED)} files plus SHA256SUMS, {args.output.stat().st_size} bytes")


if __name__ == "__main__":
    os.umask(0o077)
    require(sys.platform == "linux", "Use the Debian build environment")
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("kc", "trust", "client-dir", "camera-dir", "audio", "sqe", "diagnostics", "build-log", "kc-log", "output"):
        parser.add_argument("--" + option, type=Path, required=True)
    package(parser.parse_args())
