#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-Python ``DBRDISK1`` packed Data seed inspector, unpacker, packer, and account customizer.

Matches ``tooling/persist/common.py::seed_info`` and ``NativeRamBlock``'s ``SparseDisk.h`` / ``SeedDisk.h``
identity algorithm (`SHNGSEED2` page hashing above 2 GiB, full logical SHA-256 at or below 2 GiB).
Also provides ``customize_seed_account_linux`` so the on-tablet RAM installer (or a Linux host with ``apfs.ko``)
can mount ``scratch-data.img``, inject the user's custom macOS administrator account, password, and auto-login
via ``account_settings.apply_to_mounted_data()``, and repack ``DBRDISK1`` deterministically.
"""
from __future__ import annotations

import argparse
import errno
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import account_settings  # noqa: E402

MAGIC = b"DBRDISK1"
VERSION = 1
PAGE = 4096
LBA = 4096
MAX_INPUT_BYTES = 256 * (1 << 20)
MAX_LOGICAL_BYTES = 1 << 40  # 1 TiB
PLAIN_HASH_LIMIT = 2 * (1 << 30)  # 2 GiB
CHUNK_BYTES = 1 << 20  # 1 MiB
ZERO_PAGE = bytes(PAGE)
ZERO_CHUNK = bytes(CHUNK_BYTES)


def store_blocks(pages: int) -> int:
    """PersistOverlay.h windowBlocks: 1 header block + presence bitmap blocks + 1 block per 4 KiB page."""
    return 1 + (pages + 8 * LBA - 1) // (8 * LBA) + pages


def parse_extents(blob: bytes | memoryview) -> tuple[int, list[tuple[int, memoryview]]]:
    """Validate a ``DBRDISK1`` buffer and return ``(logical_bytes, [(byte_offset, data_view), ...])``."""
    view = memoryview(blob)
    if len(view) < 32 or len(view) > MAX_INPUT_BYTES:
        raise ValueError(f"DBRDISK1 size {len(view)} out of bounds (32..{MAX_INPUT_BYTES})")
    magic, version, page, logical, count = struct.unpack_from("<8sIIQQ", view, 0)
    if (
        magic != MAGIC
        or version != VERSION
        or page != PAGE
        or not (0 < logical <= MAX_LOGICAL_BYTES)
        or (logical % PAGE) != 0
        or count > 65536
        or count > (len(view) - 32) // 16
    ):
        raise ValueError("invalid DBRDISK1 header")
    cursor = 32 + 16 * count
    end = 0
    extents: list[tuple[int, memoryview]] = []
    for idx in range(count):
        offset, length = struct.unpack_from("<QQ", view, 32 + 16 * idx)
        if (
            length == 0
            or ((offset | length) % PAGE) != 0
            or offset < end
            or offset > logical
            or length > logical - offset
            or length > len(view) - cursor
        ):
            raise ValueError(f"invalid DBRDISK1 extent {idx}")
        extents.append((offset, view[cursor : cursor + length]))
        end = offset + length
        cursor += length
    if cursor != len(view):
        raise ValueError("trailing bytes after DBRDISK1 extents")
    return logical, extents


def compute_seed_identity(logical: int, extents: list[tuple[int, memoryview | bytes]]) -> str:
    """Compute the seed identity SHA-256 exactly as ``tooling/persist/common.py::seed_info`` does."""
    h = hashlib.sha256()
    if logical > PLAIN_HASH_LIMIT:
        h.update(b"SHNGSEED2" + struct.pack("<Q", logical))
        for offset, data in extents:
            for j in range(0, len(data), PAGE):
                page = bytes(data[j : j + PAGE])
                if page != ZERO_PAGE:
                    h.update(struct.pack("<Q", (offset + j) // PAGE) + page)
        return h.hexdigest()

    next_page = 0
    for offset, data in extents:
        for j in range(0, len(data), PAGE):
            page = bytes(data[j : j + PAGE])
            index = (offset + j) // PAGE
            if page == ZERO_PAGE:
                continue
            if index > next_page:
                gap_bytes = (index - next_page) * PAGE
                while gap_bytes > 0:
                    step = min(len(ZERO_CHUNK), gap_bytes)
                    h.update(memoryview(ZERO_CHUNK)[:step])
                    gap_bytes -= step
            h.update(page)
            next_page = index + 1
    tail_bytes = (logical // PAGE - next_page) * PAGE
    while tail_bytes > 0:
        step = min(len(ZERO_CHUNK), tail_bytes)
        h.update(memoryview(ZERO_CHUNK)[:step])
        tail_bytes -= step
    return h.hexdigest()


def inspect_seed(seed_input: Path | bytes) -> dict:
    """Inspect a ``DBRDISK1`` packed seed file or byte buffer."""
    data = seed_input.read_bytes() if isinstance(seed_input, Path) else bytes(seed_input)
    logical, extents = parse_extents(data)
    pages = logical // PAGE
    return {
        "file_sha256": hashlib.sha256(data).hexdigest(),
        "bytes": len(data),
        "logical_bytes": logical,
        "extents": len(extents),
        "pages": pages,
        "store_blocks": store_blocks(pages),
        "identity_sha256": compute_seed_identity(logical, extents),
    }


def resize_seed_logical(seed_input: Path | bytes, target_logical_bytes: int) -> bytes:
    """Return a ``DBRDISK1`` buffer whose logical size matches ``target_logical_bytes`` (4 KiB-aligned)."""
    data = bytearray(seed_input.read_bytes() if isinstance(seed_input, Path) else seed_input)
    logical, extents = parse_extents(data)
    if not (0 < target_logical_bytes <= MAX_LOGICAL_BYTES) or (target_logical_bytes % PAGE) != 0:
        raise ValueError(f"target_logical_bytes {target_logical_bytes} out of bounds or unaligned")
    max_end = (extents[-1][0] + len(extents[-1][1])) if extents else 0
    if target_logical_bytes < max_end:
        raise ValueError(f"target_logical_bytes {target_logical_bytes} < seed extent end {max_end}")
    if target_logical_bytes == logical:
        return bytes(data)
    struct.pack_into("<Q", data, 16, target_logical_bytes)
    return bytes(data)


def unpack_to_sparse_file(seed_path: Path, raw_out: Path) -> dict:
    """Unpack a ``DBRDISK1`` seed to a sparse raw disk image without materializing zero holes."""
    data = Path(seed_path).read_bytes()
    logical, extents = parse_extents(data)
    raw_out = Path(raw_out)
    raw_out.parent.mkdir(parents=True, exist_ok=True)
    with raw_out.open("wb") as out:
        out.truncate(logical)
        for offset, payload in extents:
            out.seek(offset)
            out.write(payload)
        out.flush()
        os.fsync(out.fileno())
    return {
        "logical_bytes": logical,
        "pages": logical // PAGE,
        "extents": len(extents),
    }


def _iter_data_ranges(fd: int, logical: int):
    """Yield ``(start, end)`` non-hole byte ranges via ``SEEK_DATA``/``SEEK_HOLE``, or full span if unsupported."""
    if not hasattr(os, "SEEK_DATA") or not hasattr(os, "SEEK_HOLE"):
        yield 0, logical
        return
    pos = 0
    while pos < logical:
        saved = os.lseek(fd, 0, os.SEEK_CUR)
        try:
            start = os.lseek(fd, pos, os.SEEK_DATA)
            end = min(os.lseek(fd, start, os.SEEK_HOLE), logical)
        except OSError as exc:
            if exc.errno == errno.ENXIO:
                return
            if exc.errno in (errno.EINVAL, errno.ENOTSUP, getattr(errno, "EOPNOTSUPP", errno.ENOTSUP)):
                yield pos, logical
                return
            raise
        finally:
            os.lseek(fd, saved, os.SEEK_SET)
        yield start, end
        pos = end


def pack_from_raw_file(raw_path: Path, seed_out: Path, *, overwrite: bool = True) -> dict:
    """Pack a raw page-aligned disk image into ``DBRDISK1`` zero-skipped format and verify its metadata."""
    raw_path = Path(raw_path)
    seed_out = Path(seed_out)
    logical = raw_path.stat().st_size
    if not (0 < logical <= MAX_LOGICAL_BYTES) or (logical % PAGE) != 0:
        raise ValueError(f"raw image size {logical} must be non-zero, 4096-byte aligned, and <= 1 TiB")

    extents: list[tuple[int, bytearray]] = []
    total_encoded = 32
    with raw_path.open("rb") as stream:
        fd = stream.fileno()
        seen_last = -1
        for start, end in _iter_data_ranges(fd, logical):
            first_chunk = (start // CHUNK_BYTES) * CHUNK_BYTES
            for base in range(first_chunk, end, CHUNK_BYTES):
                if base <= seen_last:
                    continue
                seen_last = base
                stream.seek(base)
                want = min(CHUNK_BYTES, logical - base)
                chunk = stream.read(want)
                if len(chunk) != want:
                    raise ValueError("raw image size changed while packing DBRDISK1")
                if chunk == ZERO_CHUNK[:want]:
                    continue
                for at in range(0, len(chunk), PAGE):
                    page = chunk[at : at + PAGE]
                    if page == ZERO_PAGE:
                        continue
                    off = base + at
                    if extents and extents[-1][0] + len(extents[-1][1]) == off:
                        extents[-1][1].extend(page)
                    else:
                        extents.append((off, bytearray(page)))
                        total_encoded += 16
                    total_encoded += PAGE
                    if total_encoded > MAX_INPUT_BYTES or len(extents) > 65536:
                        raise ValueError("non-zero Data seed content exceeds 256 MiB DBRDISK1 bound")

    seed_out.parent.mkdir(parents=True, exist_ok=True)
    mode = "wb" if overwrite else "xb"
    with seed_out.open(mode) as out:
        out.write(struct.pack("<8sIIQQ", MAGIC, VERSION, PAGE, logical, len(extents)))
        for off, buf in extents:
            out.write(struct.pack("<QQ", off, len(buf)))
        for _, buf in extents:
            out.write(buf)
        out.flush()
        os.fsync(out.fileno())
    return inspect_seed(seed_out)


def _ensure_apfs_module(apfs_module: Path | None = None) -> None:
    fs_text = Path("/proc/filesystems").read_text(encoding="utf-8") if Path("/proc/filesystems").is_file() else ""
    if "\tapfs\n" in fs_text or " apfs\n" in fs_text:
        return
    if apfs_module and Path(apfs_module).is_file():
        subprocess.run(["insmod", str(apfs_module)], check=False, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    else:
        subprocess.run(["modprobe", "apfs"], check=False, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    fs_text = Path("/proc/filesystems").read_text(encoding="utf-8") if Path("/proc/filesystems").is_file() else ""
    if "apfs" not in fs_text:
        raise RuntimeError(
            "Linux kernel lacks writable apfs module (apfs.ko not loaded in /proc/filesystems); "
            "cannot customize scratch-data.img in place without apfs.ko"
        )


def customize_seed_account_linux(
    seed_in: Path,
    seed_out: Path,
    settings: dict,
    *,
    replace_default_user: str | None = account_settings.DEFAULT_USER,
    apfs_module: Path | None = None,
    work_dir: Path | None = None,
) -> dict:
    """Unpack ``seed_in``, mount APFS RW via ``apfs.ko``, apply ``settings``, and repack to ``seed_out``."""
    if sys.platform != "linux" or os.geteuid() != 0:
        raise RuntimeError("customize_seed_account_linux requires root on Linux with apfs.ko")
    for tool in ("losetup", "mount", "umount"):
        if not shutil.which(tool):
            raise RuntimeError(f"missing required Linux utility: {tool}")

    _ensure_apfs_module(apfs_module)
    tmp_ctx = tempfile.TemporaryDirectory(prefix="piano-seed-", dir=str(work_dir) if work_dir else None)
    with tmp_ctx as tmp:
        tmp_path = Path(tmp)
        raw_img = tmp_path / "scratch-data.raw"
        mnt_dir = tmp_path / "mnt"
        mnt_dir.mkdir(parents=True, exist_ok=True)
        unpack_to_sparse_file(seed_in, raw_img)

        loop_dev = ""
        mounted = False
        try:
            loop_dev = subprocess.check_output(
                ["losetup", "--find", "--show", str(raw_img)],
                text=True,
                stderr=subprocess.STDOUT,
            ).strip()
            # Try cknodes first (linux-apfs-rw safety check), falling back to plain rw if module omits cknodes.
            res = subprocess.run(
                ["mount", "-t", "apfs", "-o", "rw,cknodes", loop_dev, str(mnt_dir)],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
            )
            if res.returncode != 0:
                subprocess.run(
                    ["mount", "-t", "apfs", "-o", "rw", loop_dev, str(mnt_dir)],
                    check=True,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                )
            mounted = True
            acct_info = account_settings.apply_to_mounted_data(
                mnt_dir,
                settings,
                replace_default_user=replace_default_user,
                chown_files=True,
            )
            subprocess.run(["sync"], check=False)
            subprocess.run(["umount", str(mnt_dir)], check=True)
            mounted = False
            subprocess.run(["losetup", "-d", loop_dev], check=True)
            loop_dev = ""
        finally:
            if mounted:
                subprocess.run(["umount", "-l", str(mnt_dir)], check=False)
            if loop_dev:
                subprocess.run(["losetup", "-d", loop_dev], check=False)

        seed_meta = pack_from_raw_file(raw_img, seed_out, overwrite=True)
        return {"account": acct_info, "seed": seed_meta}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_ins = sub.add_parser("inspect", help="Inspect a DBRDISK1 packed Data seed")
    p_ins.add_argument("seed", type=Path)

    p_unp = sub.add_parser("unpack", help="Unpack DBRDISK1 seed to a sparse raw image")
    p_unp.add_argument("seed", type=Path)
    p_unp.add_argument("raw", type=Path)

    p_pck = sub.add_parser("pack", help="Pack a raw image into DBRDISK1 format")
    p_pck.add_argument("raw", type=Path)
    p_pck.add_argument("seed", type=Path)

    p_cus = sub.add_parser("customize-account", help="Mount DBRDISK1 via apfs.ko and apply custom macOS account")
    p_cus.add_argument("--in", dest="seed_in", type=Path, required=True)
    p_cus.add_argument("--out", dest="seed_out", type=Path, required=True)
    p_cus.add_argument("--recipe", type=Path, required=True, help="JSON/TOML settings file")
    p_cus.add_argument("--apfs-ko", type=Path, help="Optional path to apfs.ko")
    p_cus.add_argument("--replace-default", default=account_settings.DEFAULT_USER)

    args = ap.parse_args(argv)
    if args.cmd == "inspect":
        print(json.dumps(inspect_seed(args.seed), indent=2))
    elif args.cmd == "unpack":
        print(json.dumps(unpack_to_sparse_file(args.seed, args.raw), indent=2))
    elif args.cmd == "pack":
        print(json.dumps(pack_from_raw_file(args.raw, args.seed), indent=2))
    elif args.cmd == "customize-account":
        settings = account_settings.load_recipe(args.recipe)
        res = customize_seed_account_linux(
            args.seed_in,
            args.seed_out,
            settings,
            replace_default_user=args.replace_default or None,
            apfs_module=args.apfs_ko,
        )
        print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
