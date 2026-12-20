#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare target .rgba8 outputs against golden reference .rgba8 outputs."""
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <ref_dir> <target_dir> [tol=2]")
        return 2
    ref_dir = Path(sys.argv[1])
    tgt_dir = Path(sys.argv[2])
    tol = int(sys.argv[3]) if len(sys.argv) > 3 else 2

    refs = sorted(ref_dir.glob("*.rgba8"))
    if not refs:
        print(f"No .rgba8 files in {ref_dir}", file=sys.stderr)
        return 2

    total_wrong = 0
    print(f"| Test | Pixels | Wrong (tol={tol}) | Max Abs Err | Mean Abs Err | Status |")
    print("| --- | ---: | ---: | ---: | ---: | --- |")
    for rpath in refs:
        tpath = tgt_dir / rpath.name
        if not tpath.exists():
            print(f"| `{rpath.stem}` | - | MISSING | - | - | FAIL |")
            total_wrong += 1
            continue
        rb = rpath.read_bytes()
        tb = tpath.read_bytes()
        if len(rb) != len(tb):
            print(f"| `{rpath.stem}` | {len(rb)//4} | SIZE MISMATCH | - | - | FAIL |")
            total_wrong += 1
            continue
        npix = len(rb) // 4
        wrong = 0
        max_err = 0
        sum_err = 0
        for i in range(0, len(rb), 4):
            d0 = abs(rb[i] - tb[i])
            d1 = abs(rb[i + 1] - tb[i + 1])
            d2 = abs(rb[i + 2] - tb[i + 2])
            d3 = abs(rb[i + 3] - tb[i + 3])
            m = max(d0, d1, d2, d3)
            if m > tol:
                wrong += 1
            if m > max_err:
                max_err = m
            sum_err += d0 + d1 + d2 + d3
        mean_err = sum_err / (len(rb) or 1)
        status = "PASS" if wrong == 0 else "FAIL"
        total_wrong += wrong
        print(f"| `{rpath.stem}` | {npix} | {wrong} | {max_err} | {mean_err:.3f} | {status} |")

    print(f"\nTotal wrong pixels across all tests: {total_wrong}")
    return 0 if total_wrong == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
