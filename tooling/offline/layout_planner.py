#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Universal multi-OS GPT partition planner for Xiaomi Pad 8 Pro (piano, 256 GB / 512 GB / 1 TB).

Supports all four layouts (plus safe reuse of an existing ``macos`` partition):
  - ``macos``               : macOS only (minimal ``userdata`` placeholder + ``macos_esp`` + ``macos``)
  - ``android-macos``       : Stock Android + macOS (default recommended; no Ubuntu required)
  - ``linux-macos``         : Ubuntu (reserved ``linux_rootfs`` + ``linux_data``) + macOS
  - ``android-linux-macos`` : Stock Android + Ubuntu (reserved) + macOS

Enforces strict safety invariants matching ``tooling/linux/gpt-layout.py``:
- Never modifies any partition before ``userdata`` (all bootloader/firmware/Android OS partitions stay byte-exact).
- Strictly refuses to overwrite, shrink, or overlap any reserved ``windows`` / ``win*`` / MSR / Recovery partition.
- Dynamically computes ``data_store_lba`` from the actual target ``macos`` partition bounds (zero hardcoded LBAs).
- Emits both human-readable previews, safe ``sgdisk`` commands, and raw primary+backup GPT images with valid CRC32.
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
import struct
import sys
import uuid
import zlib

DEVICE = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(DEVICE / "tooling/linux"))
import importlib.util  # noqa: E402

_spec = importlib.util.spec_from_file_location("gpt_layout", DEVICE / "tooling/linux/gpt-layout.py")
gpt_layout = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gpt_layout)

APFS_GUID = "7C3457EF-0000-11AA-AA11-00306543ECAC"
EFI_GUID = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
LINUX_GUID = "0FC63DAF-8483-4772-8E79-3D69D8477DE4"
ANDROID_DATA_GUID = "1B81E7E6-F50D-419B-A739-2AEEF8DA3335"
BASIC_DATA_GUID = "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"

MIB = 1 << 20
GIB = 1 << 30
ALIGN_BYTES = 1 * MIB
ESP_NAME = "macos_esp"
MACOS_NAME = "macos"
LINUX_ROOTFS_NAME = "linux_rootfs"
LINUX_DATA_NAME = "linux_data"

DEFAULT_ESP_MIB = 1024  # 1 GiB FAT32 ESP
DEFAULT_ANDROID_GIB = 16
MIN_ANDROID_GIB = 8
LINUX_ROOTFS_GIB = 60
MIN_LINUX_DATA_GIB = 8
MIN_MACOS_GIB = 40  # ~26 GiB root.img + 12 GiB Data + 2 GiB reserve

LAYOUTS = {
    "macos": ("macos",),
    "android-macos": ("android", "macos"),
    "linux-macos": ("linux", "macos"),
    "android-linux-macos": ("android", "linux", "macos"),
}

WINDOWS_NAMES = frozenset(("windows", "win", "win11", "win10", "winpe", "winre", "msr"))


@dataclass(frozen=True)
class PlannedPartition:
    number: int
    name: str
    type_guid: str
    part_guid: str
    first_lba: int
    last_lba: int
    attributes: int = 0

    def size_bytes(self, lba_bytes: int) -> int:
        return (self.last_lba - self.first_lba + 1) * lba_bytes


def _align_up(lba: int, lba_bytes: int) -> int:
    step = ALIGN_BYTES // lba_bytes
    return ((lba + step - 1) // step) * step


def _align_down(lba: int, lba_bytes: int) -> int:
    step = ALIGN_BYTES // lba_bytes
    return ((lba + 1) // step) * step - 1


def _is_windows_part(part: dict) -> bool:
    low = part["name"].strip().lower()
    tguid = part["type_guid"].upper()
    if tguid in gpt_layout.WINDOWS_TYPE_GUIDS:
        return True
    if tguid == BASIC_DATA_GUID and (low in WINDOWS_NAMES or low.startswith("win")):
        return True
    return low in WINDOWS_NAMES


def detect_existing_layout(gpt: dict) -> dict:
    """Summarize what OS partitions already exist on the parsed LUN 0 GPT."""
    by_name = {p["name"]: p for p in gpt["partitions"]}
    has_macos = MACOS_NAME in by_name
    has_esp = ESP_NAME in by_name or "esp" in by_name
    has_linux = LINUX_ROOTFS_NAME in by_name and LINUX_DATA_NAME in by_name
    has_windows = any(_is_windows_part(p) for p in gpt["partitions"])
    has_userdata = "userdata" in by_name
    if has_macos and has_linux:
        kind = "android-linux-macos" if has_userdata else "linux-macos"
    elif has_macos:
        kind = "android-macos" if has_userdata else "macos"
    elif has_linux:
        kind = "android-linux"
    else:
        kind = "stock"
    return {
        "kind": kind,
        "has_macos": has_macos,
        "has_esp": has_esp,
        "esp_name": ESP_NAME if ESP_NAME in by_name else ("esp" if "esp" in by_name else None),
        "has_linux": has_linux,
        "has_windows": has_windows,
        "has_userdata": has_userdata,
    }


def _check_macos_data_plan(gpt: dict, macos_part: dict, *, root_bytes: int, data_gib: int | None = None) -> dict:
    """Compute PersistOverlay data_store_lba and integer Data GiB for ``macos_part``."""
    synthetic_gpt = dict(gpt, partitions=[macos_part])
    plan = gpt_layout.plan_macos_layout(
        synthetic_gpt,
        partition_name=macos_part["name"],
        root_bytes=root_bytes,
        auto_data=data_gib is None,
        data_gib=data_gib,
    )
    return {
        "data_gib": plan["PIANO_DATA_GIB"],
        "data_size_mib": plan["PIANO_DATA_SIZE_MIB"],
        "data_seed_pages": plan["PIANO_DATA_SEED_PAGES"],
        "data_store_lba": plan["PIANO_DATA_STORE_LBA"],
        "store_blocks": plan["store_blocks"],
        "macos_part_last": plan["PIANO_MACOS_PART_LAST"],
    }


def plan_layout(
    gpt: dict,
    layout: str,
    *,
    root_bytes: int = 26 * GIB,
    android_gib: int | None = None,
    linux_gib: int | None = None,
    data_gib: int | None = None,
    esp_mib: int = DEFAULT_ESP_MIB,
    reuse_existing: bool = False,
) -> dict:
    """Plan partition layout without touching any disk.

    If ``reuse_existing=True`` and a valid ``macos`` partition is already present, keeps the GPT unchanged
    and only computes the adaptive ``data_store_lba`` geometry.
    """
    if layout not in LAYOUTS:
        raise ValueError(f"unknown layout {layout!r} (expected one of {', '.join(LAYOUTS)})")
    lba_bytes = gpt["lba_bytes"]
    if lba_bytes not in (512, 4096):
        raise ValueError(f"unsupported logical block size {lba_bytes}")
    parts = sorted(gpt["partitions"], key=lambda p: p["first_lba"])
    by_name = {p["name"]: p for p in parts}
    existing = detect_existing_layout(gpt)

    if reuse_existing:
        if MACOS_NAME not in by_name:
            raise ValueError("reuse_existing requested, but no 'macos' partition exists in GPT")
        macos = by_name[MACOS_NAME]
        if macos["protected"]:
            raise ValueError(f"refused: 'macos' partition is marked protected ({macos['protected_reason']})")
        data_plan = _check_macos_data_plan(gpt, macos, root_bytes=root_bytes, data_gib=data_gib)
        esp_name = existing["esp_name"]
        return {
            "mode": "reuse",
            "gpt_changed": False,
            "reuse_existing": True,
            "layout": existing["kind"],
            "lba_bytes": lba_bytes,
            "total_bytes": gpt["total_bytes"],
            "esp_partition": esp_name,
            "esp_name": esp_name,
            "macos_partition": MACOS_NAME,
            "macos_first_lba": macos["first_lba"],
            "macos_last_lba": macos["last_lba"],
            "partitions": [
                PlannedPartition(
                    p["number"],
                    p["name"],
                    p["type_guid"],
                    p["part_guid"],
                    p["first_lba"],
                    p["last_lba"],
                    p["attributes"],
                )
                for p in parts
            ],
            "preserved_prefix_count": len(parts),
            "windows_preserved": existing["has_windows"],
            "data_plan": data_plan,
            **data_plan,
        }

    if "userdata" not in by_name:
        raise ValueError("GPT has no 'userdata' partition; cannot safely derive repartition boundaries")
    userdata = by_name["userdata"]
    ud_idx = next(i for i, p in enumerate(parts) if p["name"] == "userdata")

    # Never touch any partition before userdata.
    prefix = parts[:ud_idx]
    for p in prefix:
        if p["number"] == userdata["number"]:
            raise ValueError("internal GPT ordering error")

    # Determine the safe end of the region we may carve: stop strictly before any reserved Windows partition.
    tail_after_ud = parts[ud_idx + 1 :]
    windows_tail = [p for p in tail_after_ud if _is_windows_part(p)]
    for p in tail_after_ud:
        if not _is_windows_part(p) and p["name"] not in (LINUX_ROOTFS_NAME, LINUX_DATA_NAME, ESP_NAME, MACOS_NAME, "esp"):
            raise ValueError(
                f"unrecognized partition {p['name']!r} after userdata; refusing to modify GPT"
            )
    if windows_tail:
        region_end_lba = min(p["first_lba"] for p in windows_tail) - 1
    else:
        region_end_lba = gpt["last_usable_lba"]

    ud_first = userdata["first_lba"]
    region_end_aligned = _align_down(region_end_lba, lba_bytes)
    region_bytes = (region_end_aligned - ud_first + 1) * lba_bytes

    eff_android_gib = DEFAULT_ANDROID_GIB if android_gib is None else int(android_gib)
    if eff_android_gib < MIN_ANDROID_GIB:
        raise ValueError(f"android_gib must be >= {MIN_ANDROID_GIB} (got {eff_android_gib})")
    # On macos-only / linux-macos layouts without Android, keep a small minimal userdata placeholder
    # so Qualcomm ABL/recovery metadata stays structurally sane.
    if "android" not in LAYOUTS[layout] and android_gib is None:
        eff_android_gib = MIN_ANDROID_GIB

    esp_bytes = esp_mib * MIB
    if esp_bytes < 512 * MIB or esp_bytes % ALIGN_BYTES:
        raise ValueError("esp_mib must be a multiple of 1 MiB and >= 512 MiB")

    with_linux = "linux" in LAYOUTS[layout]
    remaining_after_android_esp = region_bytes - eff_android_gib * GIB - esp_bytes
    min_needed = (MIN_MACOS_GIB + (LINUX_ROOTFS_GIB + MIN_LINUX_DATA_GIB if with_linux else 0)) * GIB
    if remaining_after_android_esp < min_needed:
        raise ValueError(
            f"not enough free space ({region_bytes / GIB:.1f} GiB) for layout {layout!r}; "
            f"need at least {(eff_android_gib * GIB + esp_bytes + min_needed) / GIB:.1f} GiB"
        )

    if with_linux:
        if linux_gib is not None:
            if linux_gib < LINUX_ROOTFS_GIB + MIN_LINUX_DATA_GIB:
                raise ValueError(f"linux_gib must be >= {LINUX_ROOTFS_GIB + MIN_LINUX_DATA_GIB}")
            linux_total_bytes = linux_gib * GIB
            if remaining_after_android_esp - linux_total_bytes < MIN_MACOS_GIB * GIB:
                raise ValueError("linux_gib leaves less than minimum macOS space")
        else:
            # Half of remaining space (rounded down to 1 GiB) goes to Linux, half to macOS.
            linux_total_gib = max(LINUX_ROOTFS_GIB + MIN_LINUX_DATA_GIB, (remaining_after_android_esp // GIB) // 2)
            linux_total_bytes = linux_total_gib * GIB
        linux_data_bytes = linux_total_bytes - LINUX_ROOTFS_GIB * GIB
    else:
        linux_data_bytes = 0

    planned: list[PlannedPartition] = [
        PlannedPartition(
            p["number"],
            p["name"],
            p["type_guid"],
            p["part_guid"],
            p["first_lba"],
            p["last_lba"],
            p["attributes"],
        )
        for p in prefix
    ]

    cur_first = ud_first
    next_num = userdata["number"]

    def add(name: str, type_guid: str, part_guid: str, size_bytes: int | None) -> PlannedPartition:
        nonlocal cur_first, next_num
        first = _align_up(cur_first, lba_bytes) if name != "userdata" else cur_first
        if size_bytes is None:
            last = region_end_aligned
        else:
            blocks = size_bytes // lba_bytes
            last = first + blocks - 1
        if last > region_end_aligned or last < first:
            raise ValueError(f"planned partition {name!r} exceeds available region")
        part = PlannedPartition(next_num, name, type_guid.upper(), part_guid.upper(), first, last, 0)
        planned.append(part)
        cur_first = last + 1
        next_num += 1
        return part

    add("userdata", userdata["type_guid"], userdata["part_guid"], eff_android_gib * GIB)
    if with_linux:
        add(LINUX_ROOTFS_NAME, LINUX_GUID, str(uuid.uuid4()), LINUX_ROOTFS_GIB * GIB)
        add(LINUX_DATA_NAME, LINUX_GUID, str(uuid.uuid4()), linux_data_bytes)
    esp_part = add(ESP_NAME, EFI_GUID, str(uuid.uuid4()), esp_bytes)
    macos_part = add(MACOS_NAME, APFS_GUID, str(uuid.uuid4()), None)

    # Re-append preserved Windows partitions untouched (keeping their original numbers when possible).
    for wp in windows_tail:
        planned.append(
            PlannedPartition(
                next_num,
                wp["name"],
                wp["type_guid"],
                wp["part_guid"],
                wp["first_lba"],
                wp["last_lba"],
                wp["attributes"],
            )
        )
        next_num += 1

    # Verify zero overlap across all planned partitions.
    for a, b in zip(planned, planned[1:]):
        if a.last_lba >= b.first_lba:
            raise ValueError(f"internal overlap between {a.name} and {b.name}")

    macos_dict = {
        "number": macos_part.number,
        "name": macos_part.name,
        "type_guid": macos_part.type_guid,
        "part_guid": macos_part.part_guid,
        "first_lba": macos_part.first_lba,
        "last_lba": macos_part.last_lba,
        "blocks": macos_part.last_lba - macos_part.first_lba + 1,
        "size_bytes": macos_part.size_bytes(lba_bytes),
        "attributes": 0,
        "protected": False,
        "protected_reason": "",
    }
    data_plan = _check_macos_data_plan(gpt, macos_dict, root_bytes=root_bytes, data_gib=data_gib)

    return {
        "mode": "repartition",
        "gpt_changed": True,
        "layout": layout,
        "lba_bytes": lba_bytes,
        "total_bytes": gpt["total_bytes"],
        "reuse_existing": False,
        "esp_partition": esp_part.name,
        "esp_name": esp_part.name,
        "esp_first_lba": esp_part.first_lba,
        "esp_last_lba": esp_part.last_lba,
        "esp_size_bytes": esp_part.size_bytes(lba_bytes),
        "macos_partition": macos_part.name,
        "macos_first_lba": macos_part.first_lba,
        "macos_last_lba": macos_part.last_lba,
        "macos_size_bytes": macos_part.size_bytes(lba_bytes),
        "partitions": planned,
        "preserved_prefix_count": len(prefix),
        "windows_preserved": bool(windows_tail),
        "data_plan": data_plan,
        **data_plan,
    }


def sgdisk_commands(plan: dict, device: str = "/dev/sda") -> list[str]:
    """Generate safe sgdisk commands that leave every prefix and Windows partition untouched."""
    if not plan["gpt_changed"]:
        return []
    prefix_n = plan["preserved_prefix_count"]
    cmds = []
    # Caller runs delete in reverse order for non-Windows partitions after prefix_n.
    new_tail = [p for p in plan["partitions"][prefix_n:] if not _is_windows_part({"name": p.name, "type_guid": p.type_guid})]
    for p in new_tail:
        cmds.append(
            f"sgdisk -n {p.number}:{p.first_lba}:{p.last_lba} "
            f"-t {p.number}:{p.type_guid} -u {p.number}:{p.part_guid} "
            f"-c {p.number}:{p.name} {device}"
        )
    return cmds


def format_plan_summary(plan: dict) -> str:
    """Return a concise human-readable Chinese/English partition plan table."""
    lba = plan["lba_bytes"]
    lines = [
        f"布局: {plan['layout']} ({'复用现有 macos 分区 / GPT 不变' if not plan['gpt_changed'] else '仅重切 userdata 及之后的非 Windows 空间'})",
        f"逻辑扇区: {lba} B · Windows 分区保护: {'已保留' if plan['windows_preserved'] else '无'}",
        f"前 {plan['preserved_prefix_count']} 个原厂分区: 100% 保持原样不动",
        "计划分区表（受影响的尾部）:",
    ]
    start_idx = 0 if not plan["gpt_changed"] else plan["preserved_prefix_count"]
    for p in plan["partitions"][start_idx:]:
        gib = p.size_bytes(lba) / GIB
        lines.append(f"  #{p.number:<3} {p.name:<16} LBA {p.first_lba}..{p.last_lba}  ({gib:.2f} GiB)")
    lines.append(
        f"PersistOverlay: data_gib={plan['data_gib']} GiB, data_store_lba={plan['data_store_lba']} "
        f"(store_blocks={plan['store_blocks']}, macos_last_lba={plan['macos_part_last']})"
    )
    return "\n".join(lines)


def build_gpt_pair(gpt: dict, plan: dict) -> tuple[bytes, bytes]:
    """Build CRC32-verified primary (LBA 0..entries) and backup (entries..last) GPT byte images."""
    lba = gpt["lba_bytes"]
    num_entries = 128
    entry_size = 128
    entries_sectors = (num_entries * entry_size + lba - 1) // lba
    table = bytearray(num_entries * entry_size)
    for p in plan["partitions"]:
        if not (1 <= p.number <= num_entries):
            raise ValueError(f"partition number {p.number} exceeds GPT entry capacity {num_entries}")
        off = (p.number - 1) * entry_size
        name_utf16 = p.name.encode("utf-16-le")[:72].ljust(72, b"\x00")
        struct.pack_into(
            "<16s16sQQQ72s",
            table,
            off,
            uuid.UUID(p.type_guid).bytes_le,
            uuid.UUID(p.part_guid).bytes_le,
            p.first_lba,
            p.last_lba,
            p.attributes,
            name_utf16,
        )
    entries_crc = zlib.crc32(table) & 0xFFFFFFFF
    backup_lba = gpt["backup_lba"]
    disk_guid_le = uuid.UUID(gpt["disk_guid"]).bytes_le

    def make_header(cur_lba: int, alt_lba: int, entries_lba: int) -> bytes:
        hdr = bytearray(lba)
        struct.pack_into(
            "<8sIIIIQQQQ16sQIII",
            hdr,
            0,
            b"EFI PART",
            0x00010000,
            92,
            0,
            0,
            cur_lba,
            alt_lba,
            gpt["first_usable_lba"],
            gpt["last_usable_lba"],
            disk_guid_le,
            entries_lba,
            num_entries,
            entry_size,
            entries_crc,
        )
        crc = zlib.crc32(hdr[:92]) & 0xFFFFFFFF
        struct.pack_into("<I", hdr, 16, crc)
        return bytes(hdr)

    primary = bytearray(2 * lba + len(table))
    primary[lba : 2 * lba] = make_header(1, backup_lba, 2)
    primary[2 * lba : 2 * lba + len(table)] = table

    backup_entries_lba = backup_lba - entries_sectors
    backup = bytearray(len(table) + lba)
    backup[0 : len(table)] = table
    backup[len(table) : len(table) + lba] = make_header(backup_lba, 1, backup_entries_lba)
    return bytes(primary), bytes(backup)


def build_gpt_images(gpt: dict, plan: dict) -> dict:
    """Return structured dict with primary/backup GPT byte buffers and ``backup_entries_lba``."""
    lba = gpt["lba_bytes"]
    entries_sectors = (128 * 128 + lba - 1) // lba
    backup_entries_lba = gpt["backup_lba"] - entries_sectors
    primary, backup = build_gpt_pair(gpt, plan)
    return {
        "primary_lba0_to_entries": primary,
        "backup_entries_and_header": backup,
        "backup_entries_lba": backup_entries_lba,
    }
