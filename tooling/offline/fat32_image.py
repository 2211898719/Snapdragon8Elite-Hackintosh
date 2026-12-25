#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-Python FAT32 filesystem image writer (zero mtools / mkfs.vfat / dosfstools dependency).

Supports both 512-byte sectors (Android boot.img FAT32 RAM payloads) and 4096-byte sectors (UFS ``macos_esp``
partitions with optional ``hidden_sectors = first_lba``), nested directories, UCS-2 Long File Names (LFN),
mirrored FATs, FSInfo sector, and backup boot sector. Compatible with EDK2 FatDxe, ``tools/check-kc-gates.py::Fat32``,
and ``tooling/persist/common.py::fat32_read``.
"""
from __future__ import annotations

from pathlib import Path
import re
import struct

MIN_FAT32_CLUSTERS = 65525
ATTR_READ_ONLY = 0x01
ATTR_VOLUME_ID = 0x08
ATTR_DIRECTORY = 0x10
ATTR_ARCHIVE = 0x20
ATTR_LFN = 0x0F
EOC = 0x0FFFFFFF
RESERVED_SECTORS_DEFAULT = 32
SHORT_SAFE_RE = re.compile(r"^[A-Z0-9!#$%&'()\-@^_`{}~]+$")


def _lfn_checksum(short11: bytes) -> int:
    s = 0
    for b in short11:
        s = (((s & 1) << 7) | (s >> 1)) + b
        s &= 0xFF
    return s


def _make_short_name(name: str, used: set[bytes]) -> tuple[bytes, bool]:
    """Build an 11-byte FAT 8.3 short name. Returns ``(short11, needs_lfn)``."""
    upper = name.upper()
    if "." in upper:
        stem, ext = upper.rsplit(".", 1)
    else:
        stem, ext = upper, ""
    needs_lfn = False
    if (
        name != upper
        or len(stem) > 8
        or len(ext) > 3
        or not stem
        or (stem and not SHORT_SAFE_RE.fullmatch(stem))
        or (ext and not SHORT_SAFE_RE.fullmatch(ext))
    ):
        needs_lfn = True
    clean_stem = "".join(c if re.fullmatch(r"[A-Z0-9!#$%&'()\-@^_`{}~]", c) else "_" for c in stem.lstrip("."))
    clean_ext = "".join(c if re.fullmatch(r"[A-Z0-9!#$%&'()\-@^_`{}~]", c) else "_" for c in ext)[:3]
    if not clean_stem:
        clean_stem = "FILE"
    candidate = (clean_stem[:8].ljust(8) + clean_ext.ljust(3)).encode("ascii")
    if not needs_lfn and candidate not in used:
        used.add(candidate)
        return candidate, False
    # Generate unique ~N alias.
    base = clean_stem[:6] or "FILE"
    for n in range(1, 1000000):
        suffix = f"~{n}"
        alias = ((base[: 8 - len(suffix)] + suffix).ljust(8) + clean_ext.ljust(3)).encode("ascii")
        if alias not in used:
            used.add(alias)
            return alias, True
    raise RuntimeError(f"exhausted 8.3 aliases for {name!r}")


def _lfn_entries(name: str, short11: bytes) -> bytes:
    """Encode UCS-2 LFN directory entries in reverse disk order."""
    checksum = _lfn_checksum(short11)
    units = name.encode("utf-16-le") + b"\x00\x00"
    # Pad to multiple of 13 UTF-16 code units (26 bytes) with 0xFFFF.
    rem = (-len(units)) % 26
    units += b"\xff" * rem
    count = len(units) // 26
    out = bytearray()
    for idx in range(count, 0, -1):
        seq = idx | (0x40 if idx == count else 0)
        chunk = units[(idx - 1) * 26 : idx * 26]
        out += struct.pack("<B10sBBB12sH4s", seq, chunk[0:10], ATTR_LFN, 0, checksum, chunk[10:22], 0, chunk[22:26])
    return bytes(out)


def _dir_entry(short11: bytes, attr: int, first_cluster: int, size: int) -> bytes:
    # Deterministic epoch timestamp (2026-01-01 00:00:00).
    dos_date = ((2026 - 1980) << 9) | (1 << 5) | 1
    dos_time = 0
    return struct.pack(
        "<11sBBBHHHHHHHI",
        short11,
        attr,
        0,
        0,
        dos_time,
        dos_date,
        dos_date,
        (first_cluster >> 16) & 0xFFFF,
        dos_time,
        dos_date,
        first_cluster & 0xFFFF,
        size,
    )


def _choose_geometry(total_bytes: int, sector_size: int, min_bytes: int, sectors_per_cluster: int | None) -> tuple[int, int, int, int]:
    """Return (total_sectors, spc, reserved_sectors, fat_sectors) guaranteeing >= 65525 FAT32 clusters."""
    if sector_size not in (512, 4096):
        raise ValueError(f"unsupported sector_size {sector_size} (expected 512 or 4096)")
    reserved = RESERVED_SECTORS_DEFAULT if sector_size == 512 else 8
    size_bytes = max(total_bytes, min_bytes)
    # Guarantee enough sectors for MIN_FAT32_CLUSTERS at the chosen spc.
    spc_candidates = [sectors_per_cluster] if sectors_per_cluster else [1, 2, 4, 8, 16, 32]
    for spc in spc_candidates:
        if spc < 1 or (spc & (spc - 1)):
            raise ValueError(f"invalid sectors_per_cluster {spc}")
        # Estimate needed sectors for minimum cluster count.
        min_data_sectors = MIN_FAT32_CLUSTERS * spc
        min_fat_sectors = ((MIN_FAT32_CLUSTERS + 2) * 4 + sector_size - 1) // sector_size
        min_total_sectors = reserved + 2 * min_fat_sectors + min_data_sectors
        total_sectors = max((size_bytes + sector_size - 1) // sector_size, min_total_sectors)
        # Solve fat_sectors iteratively.
        fat_sectors = min_fat_sectors
        for _ in range(8):
            data_sectors = total_sectors - reserved - 2 * fat_sectors
            clusters = data_sectors // spc
            need_fat = ((clusters + 2) * 4 + sector_size - 1) // sector_size
            if need_fat == fat_sectors:
                break
            fat_sectors = need_fat
        data_sectors = total_sectors - reserved - 2 * fat_sectors
        clusters = data_sectors // spc
        if clusters >= MIN_FAT32_CLUSTERS and data_sectors >= 0:
            # Verify spc doesn't blow up RAM unreasonably when auto-choosing.
            if sectors_per_cluster or (total_sectors * sector_size <= max(size_bytes * 2, min_total_sectors * sector_size)):
                return total_sectors, spc, reserved, fat_sectors
    raise ValueError(f"cannot compute valid FAT32 geometry for {size_bytes} bytes (sector={sector_size})")


def _build_boot_sector(
    *,
    sector_size: int,
    spc: int,
    reserved: int,
    total_sectors: int,
    fat_sectors: int,
    root_cluster: int,
    hidden_sectors: int,
    volume_label: str,
    volume_id: int,
) -> bytes:
    label = volume_label.upper().encode("ascii", "replace")[:11].ljust(11, b" ")
    bs = bytearray(sector_size)
    bs[0:3] = b"\xeb\x58\x90"
    bs[3:11] = b"PIANOESP"
    struct.pack_into(
        "<HBHBHHBHHHII",
        bs,
        11,
        sector_size,
        spc,
        reserved,
        2,  # num FATs (mirrored)
        0,  # root entries (0 for FAT32)
        0,  # total sectors 16
        0xF8,  # media descriptor
        0,  # fat16 size
        63,  # sectors per track
        255,  # heads
        hidden_sectors & 0xFFFFFFFF,
        total_sectors,
    )
    struct.pack_into(
        "<IHHIHH12sBBBI11s8s",
        bs,
        36,
        fat_sectors,
        0,  # ext_flags (mirrored)
        0,  # fs_version 0
        root_cluster,
        1,  # FSInfo sector
        6 if reserved > 6 else 2,  # backup boot sector
        bytes(12),
        0x80,  # drive number
        0,
        0x29,  # extended boot signature
        volume_id & 0xFFFFFFFF,
        label,
        b"FAT32   ",
    )
    bs[510:512] = b"\x55\xaa"
    return bytes(bs)


def _build_fsinfo(sector_size: int, free_clusters: int, next_free: int) -> bytes:
    info = bytearray(sector_size)
    info[0:4] = b"RRaA"
    info[484:488] = b"rrAa"
    struct.pack_into("<II", info, 488, free_clusters, next_free)
    info[508:512] = b"\x00\x00\x55\xaa"
    return bytes(info)


def build_fat32(
    files: dict[str, bytes],
    *,
    sector_size: int = 512,
    size_bytes: int = 0,
    total_bytes: int | None = None,
    sectors_per_cluster: int | None = None,
    hidden_sectors: int = 0,
    volume_label: str = "PIANOESP",
    volume_id: int = 0x5049414E,
) -> bytes:
    """Build a complete FAT32 filesystem image in memory containing ``{relpath: data}``.

    Paths use ``/`` separators without leading slash (e.g. ``EFI/UniXNU/unixnu.toml``).
    """
    if total_bytes is not None and not size_bytes:
        size_bytes = total_bytes
    tree: dict = {"dirs": {}, "files": {}}
    total_file_bytes = 0
    for raw_path, content in sorted(files.items()):
        rel = raw_path.strip("/")
        if not rel or ".." in rel.split("/"):
            raise ValueError(f"invalid FAT32 path: {raw_path!r}")
        parts = rel.split("/")
        cur = tree
        for seg in parts[:-1]:
            cur = cur["dirs"].setdefault(seg, {"dirs": {}, "files": {}})
        data = bytes(content)
        cur["files"][parts[-1]] = data
        total_file_bytes += len(data)

    # Rough minimum size to hold files + metadata + cluster slack.
    est_bytes = int(total_file_bytes * 1.05) + (4 << 20)
    total_sectors, spc, reserved, fat_sectors = _choose_geometry(
        size_bytes,
        sector_size,
        est_bytes,
        sectors_per_cluster,
    )
    cluster_size = sector_size * spc
    total_clusters = (total_sectors - reserved - 2 * fat_sectors) // spc
    backup_sector = 6 if reserved > 6 else 2

    # Cluster allocation tables: index 0 and 1 are reserved; root starts at cluster 2.
    fat = [0] * (total_clusters + 2)
    fat[0] = 0x0FFFFFF8
    fat[1] = EOC
    next_cluster = 2
    cluster_blobs: list[bytes] = []

    def alloc_chain(data: bytes) -> int:
        nonlocal next_cluster
        if not data:
            return 0
        count = (len(data) + cluster_size - 1) // cluster_size
        start = next_cluster
        if start + count > total_clusters + 2:
            raise ValueError("FAT32 image too small for supplied files")
        for i in range(count):
            c = start + i
            fat[c] = (c + 1) if i + 1 < count else EOC
            chunk = data[i * cluster_size : (i + 1) * cluster_size]
            if len(chunk) < cluster_size:
                chunk += bytes(cluster_size - len(chunk))
            cluster_blobs.append(chunk)
        next_cluster += count
        return start

    # Reserve cluster 2 for root directory first.
    root_cluster = next_cluster
    fat[root_cluster] = EOC
    next_cluster += 1
    cluster_blobs.append(bytes(cluster_size))

    def _build_subdir_entries(node: dict, reserved_cluster: int) -> bytes:
        # Allocate cluster(s) for this directory BEFORE allocating its children so chain stays clean.
        nonlocal next_cluster
        need_bytes = 64  # "." + ".."
        for nm in (*node["dirs"], *node["files"]):
            need_bytes += 32 * (1 + (len(nm) + 12) // 13)
        dir_clusters = (need_bytes + cluster_size - 1) // cluster_size
        start = next_cluster
        if start != reserved_cluster:
            raise AssertionError("directory reservation mismatch")
        if start + dir_clusters > total_clusters + 2:
            raise ValueError("FAT32 image too small for directories")
        for i in range(dir_clusters):
            fat[start + i] = (start + i + 1) if i + 1 < dir_clusters else EOC
            cluster_blobs.append(bytes(cluster_size))
        next_cluster += dir_clusters
        _, data = _encode_node(node, start, _parent_hint[0])
        if len(data) > dir_clusters * cluster_size:
            raise ValueError("FAT32 directory overflow")
        data += bytes(dir_clusters * cluster_size - len(data))
        for i in range(dir_clusters):
            cluster_blobs[start - 2 + i] = data[i * cluster_size : (i + 1) * cluster_size]
        return data

    _parent_hint = [root_cluster]

    def _encode_node(node: dict, self_cluster: int, parent_cluster: int) -> tuple[int, bytes]:
        used: set[bytes] = set()
        raw = bytearray()
        if self_cluster == root_cluster:
            label11 = volume_label.upper().encode("ascii", "replace")[:11].ljust(11, b" ")
            raw += _dir_entry(label11, ATTR_VOLUME_ID, 0, 0)
        else:
            raw += _dir_entry(b".          ", ATTR_DIRECTORY, self_cluster, 0)
            raw += _dir_entry(b"..         ", ATTR_DIRECTORY, 0 if parent_cluster == root_cluster else parent_cluster, 0)

        prev_parent = _parent_hint[0]
        _parent_hint[0] = self_cluster
        try:
            for dname in sorted(node["dirs"]):
                short11, need_lfn = _make_short_name(dname, used)
                child_start = next_cluster
                _build_subdir_entries(node["dirs"][dname], child_start)
                if need_lfn:
                    raw += _lfn_entries(dname, short11)
                raw += _dir_entry(short11, ATTR_DIRECTORY, child_start, 0)
        finally:
            _parent_hint[0] = prev_parent

        for fname in sorted(node["files"]):
            data = node["files"][fname]
            short11, need_lfn = _make_short_name(fname, used)
            fcluster = alloc_chain(data)
            if need_lfn:
                raw += _lfn_entries(fname, short11)
            raw += _dir_entry(short11, ATTR_ARCHIVE, fcluster, len(data))
        return self_cluster, bytes(raw)

    # Pre-size root directory clusters before encoding children.
    root_need = 32  # volume label
    for nm in (*tree["dirs"], *tree["files"]):
        root_need += 32 * (1 + (len(nm) + 12) // 13)
    root_clusters = (root_need + cluster_size - 1) // cluster_size
    for i in range(1, root_clusters):
        c = next_cluster
        fat[root_cluster + i - 1] = c
        fat[c] = EOC
        cluster_blobs.append(bytes(cluster_size))
        next_cluster += 1

    _, root_data = _encode_node(tree, root_cluster, root_cluster)
    if len(root_data) > root_clusters * cluster_size:
        raise ValueError("FAT32 root directory overflow")
    root_data += bytes(root_clusters * cluster_size - len(root_data))
    for i in range(root_clusters):
        cluster_blobs[root_cluster - 2 + i] = root_data[i * cluster_size : (i + 1) * cluster_size]

    # Assemble image buffer.
    total_bytes = total_sectors * sector_size
    image = bytearray(total_bytes)
    free_clusters = max(0, (total_clusters + 2) - next_cluster)
    bs = _build_boot_sector(
        sector_size=sector_size,
        spc=spc,
        reserved=reserved,
        total_sectors=total_sectors,
        fat_sectors=fat_sectors,
        root_cluster=root_cluster,
        hidden_sectors=hidden_sectors,
        volume_label=volume_label,
        volume_id=volume_id,
    )
    fsinfo = _build_fsinfo(sector_size, free_clusters, next_cluster)
    image[0:sector_size] = bs
    image[sector_size : 2 * sector_size] = fsinfo
    image[backup_sector * sector_size : (backup_sector + 1) * sector_size] = bs
    image[(backup_sector + 1) * sector_size : (backup_sector + 2) * sector_size] = fsinfo

    fat_bytes = struct.pack(f"<{len(fat)}I", *fat)
    fat_padded = fat_bytes + bytes(fat_sectors * sector_size - len(fat_bytes))
    fat1_off = reserved * sector_size
    fat2_off = (reserved + fat_sectors) * sector_size
    image[fat1_off : fat1_off + len(fat_padded)] = fat_padded
    image[fat2_off : fat2_off + len(fat_padded)] = fat_padded

    data_off = (reserved + 2 * fat_sectors) * sector_size
    for idx, blob in enumerate(cluster_blobs):
        off = data_off + idx * cluster_size
        image[off : off + cluster_size] = blob
    return bytes(image)


def build_fat32_from_dir(src_dir: Path, out_path: Path, **kwargs) -> Path:
    """Collect all regular files under ``src_dir`` and write a FAT32 image to ``out_path``."""
    src_dir = Path(src_dir)
    files = {}
    for path in sorted(src_dir.rglob("*")):
        if path.is_file():
            files[path.relative_to(src_dir).as_posix()] = path.read_bytes()
    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(build_fat32(files, **kwargs))
    return out_path
