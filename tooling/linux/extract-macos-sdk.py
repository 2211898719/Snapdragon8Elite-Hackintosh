#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-Python glibc-Linux extractor for Apple MacOSX*.sdk from Command Line Tools .pkg (zero macOS / zero Xcode).

Reads a flat Apple installer .pkg (XAR archive) containing one or more pbzx-compressed
odc-format CPIO payloads (e.g., CLTools_SDK_macOS15.pkg/Payload or CLTools_SDK_macOS26.pkg/Payload),
decompresses XZ/raw pbzx chunks in parallel using Python's stdlib lzma module, resolves
Apple's NULLcanary hardlink convention per CPIO stream, and writes MacOSX*.sdk to --out.

Usage:
  tooling/linux/extract-macos-sdk.py <Command_Line_Tools.pkg> --out /opt/unixnu-linux/sdks [--dry-run] [--jobs N]

If you downloaded a Command_Line_Tools_for_Xcode_*.dmg from developer.apple.com, first extract
the inner .pkg on Linux with 7zip:
  7z x Command_Line_Tools_for_Xcode_*.dmg
  tooling/linux/extract-macos-sdk.py "Command Line Tools/Command Line Tools.pkg" --out /opt/unixnu-linux/sdks
"""
from __future__ import annotations

import argparse
import concurrent.futures
import io
import json
import lzma
import os
import posixpath
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zlib
from pathlib import Path

XAR_MAGIC = b'xar!'
PBZX_MAGIC = b'pbzx'
XZ_MAGIC = b'\xfd7zXZ\x00'
ODC_MAGIC = b'070707'
NULL_CANARY = b'NULLcanary\x00'
S_IFMT = 0o170000
S_IFDIR = 0o040000
S_IFREG = 0o100000
S_IFLNK = 0o120000


def parse_xar_toc(pkg_path: Path) -> tuple[int, ET.Element]:
    """Parse XAR header and decompressed XML Table of Contents. Returns (heap_offset, toc_root)."""
    with pkg_path.open('rb') as f:
        hdr = f.read(28)
        if len(hdr) < 28 or hdr[:4] != XAR_MAGIC:
            raise SystemExit(
                f'{pkg_path}: not a XAR .pkg archive. If this is a .dmg, unpack it first with:\n'
                f'  7z x "{pkg_path}"\n'
                f'and pass the extracted "Command Line Tools.pkg" to this script.'
            )
        header_size, version, toc_comp_len, toc_uncomp_len, _cksum_alg = struct.unpack('>HHQQI', hdr[4:28])
        if version != 1 or header_size < 28:
            raise SystemExit(f'{pkg_path}: unsupported XAR header (version={version}, size={header_size})')
        f.seek(header_size)
        toc_raw = f.read(toc_comp_len)
        if len(toc_raw) != toc_comp_len:
            raise SystemExit(f'{pkg_path}: truncated XAR TOC')
        toc_xml = zlib.decompress(toc_raw)
        if len(toc_xml) != toc_uncomp_len:
            raise SystemExit(f'{pkg_path}: XAR TOC length mismatch ({len(toc_xml)} != {toc_uncomp_len})')
        heap_offset = header_size + toc_comp_len
        return heap_offset, ET.fromstring(toc_xml)


def iter_xar_files(elem: ET.Element, prefix: str = ''):
    """Recursively yield (full_xar_path, file_element) for every <file> entry in a XAR TOC."""
    for child in elem.findall('file'):
        name_el = child.find('name')
        if name_el is None or not name_el.text:
            continue
        name = name_el.text.strip()
        full = f'{prefix}/{name}' if prefix else name
        ftype = (child.findtext('type') or '').strip()
        if ftype == 'directory':
            yield from iter_xar_files(child, full)
        else:
            yield full, child


def find_sdk_payloads(toc: ET.Element) -> list[dict]:
    """Locate Payload entries in the XAR TOC (preferring CLTools_SDK_macOS* payloads when present)."""
    all_payloads: list[dict] = []
    toc_node = toc.find('toc')
    search_root = toc_node if toc_node is not None else toc
    for full_path, fnode in iter_xar_files(search_root):
        base = posixpath.basename(full_path)
        if base != 'Payload':
            continue
        data_el = fnode.find('data')
        if data_el is None:
            continue
        offset = int(data_el.findtext('offset') or '0')
        length = int(data_el.findtext('length') or '0')
        size = int(data_el.findtext('size') or str(length))
        enc_el = data_el.find('encoding')
        encoding = enc_el.attrib.get('style', '') if enc_el is not None else ''
        all_payloads.append({
            'path': full_path,
            'offset': offset,
            'length': length,
            'size': size,
            'encoding': encoding,
        })
    sdk_only = [p for p in all_payloads if 'sdk' in p['path'].lower() and 'macos' in p['path'].lower()]
    if sdk_only:
        return sdk_only
    sdk_any = [p for p in all_payloads if 'sdk' in p['path'].lower()]
    return sdk_any or all_payloads


def _decompress_pbzx_chunk(item: tuple[int, bytes, int]) -> tuple[int, bytes]:
    idx, payload, expected = item
    # If comp_len == expected and payload is not XZ-compressed, it is stored raw.
    if payload.startswith(XZ_MAGIC) and (expected == 0 or len(payload) != expected):
        raw = lzma.decompress(payload)
    else:
        raw = payload
    if expected and len(raw) != expected:
        raise ValueError(f'pbzx chunk {idx}: decompressed {len(raw)} bytes, expected {expected}')
    return idx, raw


def iter_pbzx_blocks(stream, total_length: int, jobs: int = 4):
    """Yield decompressed byte chunks from a pbzx stream (or pass-through raw/xz/gzip CPIO)."""
    start_pos = stream.tell()
    magic = stream.read(4)
    if len(magic) < 4:
        return
    if magic == ODC_MAGIC[:4]:
        stream.seek(start_pos)
        yield stream.read(total_length)
        return
    if magic.startswith(b'\x1f\x8b'):
        stream.seek(start_pos)
        yield zlib.decompress(stream.read(total_length), 16 + zlib.MAX_WBITS)
        return
    if magic != PBZX_MAGIC:
        raise ValueError(f'unsupported payload magic {magic!r} (expected pbzx, gzip, or odc CPIO)')

    hdr = stream.read(8)
    if len(hdr) < 8:
        raise ValueError('truncated pbzx flags header')
    _default_block_size, = struct.unpack('>Q', hdr)
    consumed = 12
    batch: list[tuple[int, bytes, int]] = []
    chunk_idx = 0
    batch_size = max(1, jobs * 2)

    def flush(executor):
        if not batch:
            return []
        if executor is None or len(batch) == 1:
            out = [_decompress_pbzx_chunk(x) for x in batch]
        else:
            out = list(executor.map(_decompress_pbzx_chunk, batch))
        batch.clear()
        return [data for _, data in out]

    with (concurrent.futures.ThreadPoolExecutor(max_workers=jobs) if jobs > 1 else _NullCtx()) as pool:
        while consumed < total_length:
            chdr = stream.read(16)
            if len(chdr) < 16:
                raise ValueError(f'truncated pbzx chunk header at offset {consumed} / {total_length}')
            uncomp_len, comp_len = struct.unpack('>QQ', chdr)
            consumed += 16
            if comp_len > total_length - consumed:
                raise ValueError(f'pbzx chunk {chunk_idx} length {comp_len} exceeds payload bounds')
            data = stream.read(comp_len)
            if len(data) != comp_len:
                raise ValueError(f'truncated pbzx chunk {chunk_idx} data ({len(data)} != {comp_len})')
            consumed += len(data)
            # In pbzx, uncomp_len is the chunk's uncompressed byte count (when non-zero and not a bit-flag-only legacy value).
            # Legacy emitters sometimes set 0x01000000 as a nominal 16 MiB cap on the last shorter chunk, so only enforce exact
            # length when uncomp_len == comp_len (raw chunk).
            expected = uncomp_len if (uncomp_len > 0 and comp_len == uncomp_len and not data.startswith(XZ_MAGIC)) else 0
            batch.append((chunk_idx, data, expected))
            chunk_idx += 1
            if len(batch) >= batch_size:
                for block in flush(pool):
                    yield block
        for block in flush(pool):
            yield block


class _NullCtx:
    def __enter__(self):
        return None

    def __exit__(self, *exc):
        return False


class _ChunkReader:
    """Streaming reader over an iterator of byte chunks with exact read(n)."""

    def __init__(self, chunks):
        self._iter = iter(chunks)
        self._buf = bytearray()
        self._eof = False

    def read_exact(self, n: int) -> bytes:
        while len(self._buf) < n and not self._eof:
            try:
                nxt = next(self._iter)
                if nxt:
                    self._buf.extend(nxt)
            except StopIteration:
                self._eof = True
        if len(self._buf) < n:
            out = bytes(self._buf)
            self._buf.clear()
            return out
        out = bytes(self._buf[:n])
        del self._buf[:n]
        return out


def normalize_sdk_relpath(raw_name: str) -> str | None:
    """Map an archive member path inside Command Line Tools to a clean relative path under SDKs/.

    Accepts paths like:
      ./Library/Developer/CommandLineTools/SDKs/MacOSX26.1.sdk/...
      ./SDKs/MacOSX15.4.sdk/...
      MacOSX26.1.sdk/...
    Returns 'MacOSX26.1.sdk/...' (or 'MacOSX26.1.sdk'), or None if outside an SDK directory.
    """
    cleaned = posixpath.normpath(raw_name.lstrip('./'))
    if not cleaned or cleaned == '.' or cleaned.startswith('..'):
        return None
    parts = cleaned.split('/')
    for i, part in enumerate(parts):
        if part.startswith('MacOSX') and part.endswith('.sdk'):
            sub = '/'.join(parts[i:])
            if '..' in parts[i:]:
                raise ValueError(f'path traversal in archive member: {raw_name!r}')
            return sub
    return None


def extract_odc_cpio_stream(chunks, out_dir: Path, dry_run: bool = False) -> dict:
    """Extract MacOSX*.sdk entries from a single odc CPIO stream.

    Hardlink table is scoped strictly to this CPIO stream so (dev, ino) keys never collide
    across separate sub-package payloads. Resolves Apple's NULLcanary\\0 hardlink convention
    (where non-last links carry the 11-byte canary and the final link carries the real data).
    """
    reader = _ChunkReader(chunks)
    # Scope hardlink tracking strictly per CPIO stream
    hardlink_targets: dict[tuple[int, int], Path] = {}
    deferred_canaries: dict[tuple[int, int], list[tuple[Path, int]]] = {}
    stats = {'sdks': set(), 'dirs': 0, 'files': 0, 'symlinks': 0, 'hardlinks': 0}
    saw_trailer = False
    out_root = out_dir.resolve()

    while True:
        hdr = reader.read_exact(76)
        if not hdr:
            break
        if len(hdr) < 76:
            raise ValueError(f'truncated odc CPIO header ({len(hdr)} bytes)')
        if hdr[:6] != ODC_MAGIC:
            raise ValueError(f'expected odc CPIO header 070707, got {hdr[:6]!r}')
        dev = int(hdr[6:12], 8)
        ino = int(hdr[12:18], 8)
        mode = int(hdr[18:24], 8)
        nlink = int(hdr[36:42], 8)
        namesize = int(hdr[59:65], 8)
        filesize = int(hdr[65:76], 8)

        raw_name_bytes = reader.read_exact(namesize)
        if len(raw_name_bytes) != namesize:
            raise ValueError('truncated CPIO entry name')
        raw_name = raw_name_bytes.rstrip(b'\x00').decode('utf-8', errors='surrogateescape')
        data = reader.read_exact(filesize) if filesize else b''
        if len(data) != filesize:
            raise ValueError(f'truncated CPIO payload for {raw_name!r}')

        if raw_name == 'TRAILER!!!':
            saw_trailer = True
            break

        rel = normalize_sdk_relpath(raw_name)
        if rel is None:
            continue
        sdk_name = rel.split('/', 1)[0]
        stats['sdks'].add(sdk_name)

        # Resolve ONLY the parent directory, NEVER the final entry itself:
        # calling resolve() on an existing symlink (e.g. Versions/Current -> A) would
        # dereference into Versions/A and cause symlink replacement to delete Versions/A!
        candidate = out_root / rel
        if not dry_run:
            candidate.parent.mkdir(parents=True, exist_ok=True)
        parent_real = candidate.parent.resolve()
        if parent_real != out_root and not parent_real.is_relative_to(out_root):
            raise ValueError(f'refusing extraction outside output root: {rel!r}')
        dest = parent_real / posixpath.basename(rel)

        ftype = mode & S_IFMT
        perm = mode & 0o7777
        if ftype == S_IFDIR:
            stats['dirs'] += 1
            if not dry_run:
                if dest.is_symlink():
                    dest.unlink()
                dest.mkdir(parents=True, exist_ok=True)
        elif ftype == S_IFLNK:
            stats['symlinks'] += 1
            target = data.decode('utf-8', errors='surrogateescape')
            if not dry_run:
                if dest.is_symlink():
                    dest.unlink()
                elif dest.exists():
                    if dest.is_dir():
                        shutil.rmtree(dest)
                    else:
                        dest.unlink()
                os.symlink(target, dest)
        elif ftype == S_IFREG:
            key = (dev, ino)
            if nlink > 1 and data == NULL_CANARY:
                # Apple odc CPIO hardlink placeholder: real bytes arrive on a later entry with same (dev, ino)
                if key in hardlink_targets:
                    stats['hardlinks'] += 1
                    if not dry_run:
                        if dest.is_symlink() or dest.exists():
                            dest.unlink()
                        os.link(hardlink_targets[key], dest)
                else:
                    deferred_canaries.setdefault(key, []).append((dest, perm))
            else:
                stats['files'] += 1
                if not dry_run:
                    if dest.is_symlink() or dest.exists():
                        dest.unlink()
                    dest.write_bytes(data)
                    os.chmod(dest, perm or 0o644)
                if nlink > 1:
                    hardlink_targets[key] = dest
                    if key in deferred_canaries:
                        for pending_dest, _ in deferred_canaries.pop(key):
                            stats['hardlinks'] += 1
                            if not dry_run:
                                pending_dest.parent.mkdir(parents=True, exist_ok=True)
                                if pending_dest.is_symlink() or pending_dest.exists():
                                    pending_dest.unlink()
                                os.link(dest, pending_dest)

    if not saw_trailer:
        raise ValueError('truncated odc CPIO stream: missing TRAILER!!!')
    if deferred_canaries:
        sample = next(iter(deferred_canaries.values()))[0][0]
        raise ValueError(f'unresolved NULLcanary hardlinks ({len(deferred_canaries)} groups, e.g. {sample})')
    return stats


def verify_extracted_sdks(out_dir: Path, sdk_names: set[str]) -> list[dict]:
    """Validate each extracted SDK has SDKSettings.json or SDKSettings.plist and usr/include."""
    results = []
    for name in sorted(sdk_names):
        sdk_path = out_dir / name
        if sdk_path.is_symlink():
            # e.g., MacOSX.sdk -> MacOSX26.1.sdk
            results.append({'name': name, 'path': str(sdk_path), 'symlink': os.readlink(sdk_path)})
            continue
        has_settings = (sdk_path / 'SDKSettings.json').is_file() or (sdk_path / 'SDKSettings.plist').is_file()
        has_headers = (sdk_path / 'usr/include').is_dir() or (sdk_path / 'System/Library/Frameworks').is_dir()
        if not has_settings or not has_headers:
            raise SystemExit(
                f'{sdk_path}: incomplete SDK (SDKSettings={has_settings}, headers={has_headers})'
            )
        results.append({'name': name, 'path': str(sdk_path), 'symlink': None})
    return results


def unwrap_dmg_to_pkg(dmg_path: Path, work_dir: Path) -> Path:
    """Optionally unwrap a Command Line Tools .dmg via 7z when --from-dmg is explicitly requested."""
    seven_z = shutil.which('7z') or shutil.which('7zz')
    if not seven_z:
        raise SystemExit(
            f'{dmg_path}: 7z not found. Install 7zip (`sudo apt install -y 7zip`) and run:\n'
            f'  7z x "{dmg_path}" -o/tmp/clt-extract'
        )
    subprocess.run([seven_z, 'x', '-y', f'-o{work_dir}', str(dmg_path)], check=True)
    pkgs = sorted(work_dir.rglob('*.pkg'))
    if not pkgs:
        raise SystemExit(f'{dmg_path}: no .pkg found inside .dmg after 7z extraction')
    return pkgs[0]


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('input', type=Path, help='Apple Command Line Tools .pkg (or .dmg with --from-dmg)')
    ap.add_argument('--out', type=Path, default=Path('/opt/unixnu-linux/sdks'),
                    help='Output directory where MacOSX*.sdk will be written (default: /opt/unixnu-linux/sdks)')
    ap.add_argument('--jobs', type=int, default=min(os.cpu_count() or 4, 8),
                    help='Parallel LZMA decompression threads (default: min(nproc, 8))')
    ap.add_argument('--from-dmg', action='store_true',
                    help='Automatically unwrap an input .dmg with 7z into a temp dir first')
    ap.add_argument('--dry-run', action='store_true',
                    help='Inspect XAR TOC and list matching SDK payloads without writing files')
    ap.add_argument('--json', action='store_true', help='Print machine-readable JSON summary')
    args = ap.parse_args(argv)

    inp = args.input
    if not inp.is_file():
        raise SystemExit(f'{inp}: file not found')

    if inp.suffix.lower() == '.dmg' and not args.from_dmg:
        raise SystemExit(
            f'{inp}: input is a .dmg, not a flat .pkg.\n'
            f'Unpack it first on Linux with 7zip:\n'
            f'  7z x "{inp}"\n'
            f'or re-run this script with --from-dmg.'
        )

    with tempfile.TemporaryDirectory(prefix='extract-sdk-') as tmp:
        pkg = unwrap_dmg_to_pkg(inp, Path(tmp)) if (args.from_dmg and inp.suffix.lower() == '.dmg') else inp
        heap_offset, toc = parse_xar_toc(pkg)
        payloads = find_sdk_payloads(toc)
        if not payloads:
            raise SystemExit(f'{pkg}: no Payload entries found in XAR TOC')

        if args.dry_run:
            summary = {'pkg': str(pkg), 'out': str(args.out), 'dry_run': True, 'payloads': payloads}
            if args.json:
                print(json.dumps(summary, indent=2))
            else:
                print(f'XAR TOC ok: {pkg} ({len(payloads)} candidate payload(s))')
                for p in payloads:
                    print(f'  payload: {p["path"]} (offset={p["offset"]}, length={p["length"]})')
                print(f'dry run: would extract MacOSX*.sdk into {args.out}')
            return 0

        args.out.mkdir(parents=True, exist_ok=True)
        total = {'sdks': set(), 'dirs': 0, 'files': 0, 'symlinks': 0, 'hardlinks': 0}
        with pkg.open('rb') as f:
            for p in payloads:
                f.seek(heap_offset + p['offset'])
                chunks = iter_pbzx_blocks(f, p['length'], jobs=max(1, args.jobs))
                st = extract_odc_cpio_stream(chunks, args.out, dry_run=False)
                total['sdks'].update(st['sdks'])
                for k in ('dirs', 'files', 'symlinks', 'hardlinks'):
                    total[k] += st[k]

        if not total['sdks']:
            raise SystemExit(f'{pkg}: no MacOSX*.sdk files found in {len(payloads)} payload(s)')
        verified = verify_extracted_sdks(args.out, total['sdks'])

        # Ensure a canonical MacOSX.sdk symlink points to the newest real versioned SDK if absent
        real_sdks = [v for v in verified if v['symlink'] is None and v['name'] != 'MacOSX.sdk']
        link_path = args.out / 'MacOSX.sdk'
        if real_sdks and not link_path.exists() and not link_path.is_symlink():
            newest = sorted(real_sdks, key=lambda v: v['name'])[-1]['name']
            os.symlink(newest, link_path)

        summary = {
            'pkg': str(pkg),
            'out': str(args.out),
            'sdks': verified,
            'counts': {k: total[k] for k in ('dirs', 'files', 'symlinks', 'hardlinks')},
        }
        if args.json:
            print(json.dumps(summary, indent=2))
        else:
            names = ', '.join(v['name'] for v in verified)
            print(f'PASS: extracted {names} into {args.out} '
                  f'({total["files"]} files, {total["dirs"]} dirs, {total["symlinks"]} symlinks, {total["hardlinks"]} hardlinks)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
