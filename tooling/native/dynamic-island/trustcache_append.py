#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Record layout adapted from sqlsec/Snapdragon-Hackintosh dynamic-island
# trust module (MIT): 20B CDHash + u8 type + 3B pad = the 24B stride
# check-kc-gates.py parse_trustcache already expects.
"""Extend a golden kernel.macho.trustcache with re-pinned CDHashes.

Layout (mirrors tools/check-kc-gates.py parse_trustcache): a u32 segment
count followed by that many u32 segment offsets; segment bodies follow
contiguously and each body is a whole number of 24-byte records.

The append is a full table rewrite, never a byte-tail splice:

1. Parse the old segment table.
2. Append the given records (20B CDHash + u8 type 2 + 3B pad) to the
   target segment.
3. Re-sort that segment's records by 20B CDHash ascending and deduplicate
   — the XNU runtime binary-searches segments, so order is a contract,
   not a nicety (an unsorted segment would pass Gate 5 yet get AMFI
   SIGKILLed on device).
4. Rewrite the segment count and offset table from scratch.
5. Re-run the parse_trustcache-style self-check: every pre-existing
   expected CDHash still present (parity), the new CDHashes present, and
   the total entry count at or above the minimum (10000 by default,
   matching MIN_TRUST_ENTRIES in check-kc-gates.py).

Inputs and outputs are out-of-repo paths chosen by the caller (the
golden trustcache lives in the seed/golden layer, e.g. /Volumes/ExtSSD).
"""
from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

RECORD_SIZE = 24          # 20B CDHash + u8 type + 3B pad
CDHASH_SIZE = 20
TYPE_TRUST = 2
DEFAULT_MIN_ENTRIES = 10000   # == check-kc-gates.py MIN_TRUST_ENTRIES


class TrustError(ValueError):
    """A fail-closed check refused the trustcache edit."""


def parse_table(data: bytes):
    """Return (count, offsets, segments) where segments are (start, end)."""
    if len(data) < 8:
        raise TrustError("trustcache too small")
    count = struct.unpack_from("<I", data, 0)[0]
    if count == 0 or count > 10000 or 4 + 4 * count > len(data):
        raise TrustError(f"implausible trustcache segment count {count}")
    offsets = struct.unpack_from(f"<{count}I", data, 4)
    segments = []
    for i, start in enumerate(offsets):
        end = offsets[i + 1] if i + 1 < count else len(data)
        if end < start or start > len(data):
            raise TrustError(f"segment {i} offsets not monotonic or out of bounds")
        segments.append((start, min(end, len(data))))
    return count, offsets, segments


def build_record(cdhash: bytes, rec_type: int = TYPE_TRUST) -> bytes:
    if len(cdhash) != CDHASH_SIZE:
        raise TrustError(f"CDHash must be {CDHASH_SIZE} bytes, got {len(cdhash)}")
    return struct.pack("<20sB3x", cdhash, rec_type)


def _records_of(body: bytes) -> list:
    if len(body) % RECORD_SIZE:
        raise TrustError(f"segment body {len(body)} bytes is not a {RECORD_SIZE}-byte stride")
    return [body[i:i + RECORD_SIZE] for i in range(0, len(body), RECORD_SIZE)]


def _cdhash_of(record: bytes) -> bytes:
    return record[:CDHASH_SIZE]


def append_records(data: bytes, cdhashes, segment: int = 0,
                   rec_type: int = TYPE_TRUST) -> bytes:
    """Append records to one segment, re-sorting and deduplicating it.

    The whole table (count, offset array, bodies) is rebuilt; nothing is
    spliced onto the byte tail.
    """
    count, _offsets, segments = parse_table(data)
    if not (0 <= segment < count):
        raise TrustError(f"segment {segment} outside 0..{count - 1}")
    bodies = [data[start:end] for start, end in segments]

    incoming = []
    for h in cdhashes:
        raw = bytes.fromhex(h) if isinstance(h, str) else bytes(h)
        if len(raw) != CDHASH_SIZE:
            raise TrustError(f"CDHash must be {CDHASH_SIZE} bytes, got {len(raw)}")
        incoming.append(build_record(raw, rec_type))

    target = _records_of(bodies[segment]) + incoming
    # XNU binary-search contract: 20B CDHash ascending, no duplicates.
    seen = set()
    ordered = []
    for record in sorted(target, key=_cdhash_of):
        digest = _cdhash_of(record)
        if digest in seen:
            continue
        seen.add(digest)
        ordered.append(record)
    bodies[segment] = b"".join(ordered)

    header_size = 4 + 4 * count
    offsets = []
    cursor = header_size
    for body in bodies:
        offsets.append(cursor)
        cursor += len(body)
    out = struct.pack(f"<I{count}I", count, *offsets)
    out += b"".join(bodies)
    return out


def self_check(data: bytes, expected_present=(), min_entries: int = DEFAULT_MIN_ENTRIES):
    """parse_trustcache-parity checks: presence + entry-count floor."""
    if len(data) < 8:
        raise TrustError("trustcache too small")
    count = struct.unpack_from("<I", data, 0)[0]
    if count == 0 or count > 10000 or 4 + 4 * count > len(data):
        raise TrustError(f"implausible trustcache segment count {count}")
    offsets = struct.unpack_from(f"<{count}I", data, 4)
    total = 0
    for i, start in enumerate(offsets):
        end = offsets[i + 1] if i + 1 < count else len(data)
        total += max(0, end - start)
    entries = total // RECORD_SIZE
    if entries < min_entries:
        raise TrustError(f"entries ~{entries} below minimum {min_entries}")
    for digest in expected_present:
        raw = bytes.fromhex(digest) if isinstance(digest, str) else bytes(digest)
        if raw not in data:
            raise TrustError(f"expected CDHash {digest if isinstance(digest, str) else raw.hex()} not present")
    return entries


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--trustcache", required=True, type=Path,
                    help="golden kernel.macho.trustcache (out-of-repo seed/golden layer)")
    ap.add_argument("--cdhash", action="append", required=True,
                    help="40-hex CDHash to register (repeat per hash)")
    ap.add_argument("--segment", type=int, default=0,
                    help="target segment index (default 0)")
    ap.add_argument("--output", type=Path, default=None,
                    help="output path (default: <input>.extended)")
    ap.add_argument("--min-entries", type=int, default=DEFAULT_MIN_ENTRIES,
                    help="entry-count floor for the self-check (default 10000)")
    ap.add_argument("--expect-present", action="append", default=[],
                    help="additional 40-hex CDHash that must survive (parity)")
    args = ap.parse_args(argv)
    try:
        data = args.trustcache.read_bytes()
        before_entries = self_check(data, min_entries=args.min_entries)
        patched = append_records(data, args.cdhash, segment=args.segment)
        entries = self_check(patched,
                             expected_present=list(args.expect_present) + list(args.cdhash),
                             min_entries=args.min_entries)
        out = args.output or args.trustcache.with_suffix(args.trustcache.suffix + ".extended")
        out.write_bytes(patched)
        print(f"trustcache extended: entries {before_entries} -> {entries}, wrote {out}")
        return 0
    except (OSError, ValueError, struct.error) as error:
        ap.error(str(error))


if __name__ == "__main__":
    sys.exit(main())