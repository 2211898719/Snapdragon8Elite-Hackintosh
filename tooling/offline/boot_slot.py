#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mark slot A (`boot_a`) as started successfully in LUN 4 (`sde`) GPT on Xiaomi Pad 8 Pro (piano).

Adapted from yzddmr6/onepluspad-2pro-macos tools/installer/boot_slot.py (BSD-2-Clause-Patent) for piano:
`fastboot flash boot_a` resets ABL's A/B retry counter without setting the `successful` bit, and only Android's
boot control HAL marks it. Without bit 54 (`0x7F` in attribute byte 6), ABL boots slot A 7 times and then drops
to fastboot. Updating both primary and backup GPT copies atomically with rollback + ESP backup avoids the 7-boot
trap completely.
"""
from __future__ import annotations

from collections import namedtuple
from contextlib import closing
from dataclasses import dataclass
import mmap
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import zlib

SAVED_REL = "EFI/piano-installer/backup/lun4-gpt"
ESP_MOUNT = "/run/piano/boot-slot-esp"
HOLD_FILE = "/run/piano/installer-hold"

HEADER_STRUCT = struct.Struct("<8sIIIIQQQQ16sQIII")
Header = namedtuple(
    "Header",
    "signature revision size crc reserved lba other first last guid entries count entry_size entries_crc",
)
ENTRY_STRUCT = struct.Struct("<16s16sQQQ72s")
Entry = namedtuple("Entry", "kind guid first last attributes name")

# Byte 6 of GPT attributes (bits 48..55): priority 48-49, active 50, retries 51-53, successful 54, unbootable 55.
SLOT_ATTR_BYTE = 48 + 6
MARKED_SUCCESS = 0x7F
ACTIVE_BIT = 1 << 50

WARNING_MSG = (
    "WARNING: boot_a could not be marked as started successfully ({0}).\n"
    "Installation is complete and the tablet boots normally, but without this mark ABL starts slot A only 7 times.\n"
    "If it stops in fastboot after 7 reboots, run: fastboot --set-active=a && fastboot reboot"
)
DAMAGED_MSG = (
    "CRITICAL: Do not power off or reboot ({0}). One GPT copy is intact while rollback failed on the other."
)


class DamagedGptError(Exception):
    """Raised if restoring a GPT copy fails read-back verification."""


def _need(cond: bool, msg: str) -> None:
    if not cond:
        raise ValueError(msg)


class BlockDisk:
    """Sector-aligned block-device/file reader & writer (uses O_DIRECT + mmap when supported on Linux)."""

    def __init__(self, path: Path | str, sector: int, *, direct: bool = True) -> None:
        self.path = Path(path)
        self.sector = sector
        flags = os.O_RDWR
        if direct and hasattr(os, "O_DIRECT"):
            try:
                self.fd = os.open(self.path, flags | os.O_DIRECT)
                self._direct = True
                return
            except OSError:
                pass
        self.fd = os.open(self.path, flags)
        self._direct = False

    def close(self) -> None:
        os.close(self.fd)

    def read(self, lba: int, count: int) -> bytes:
        nbytes = count * self.sector
        if self._direct and hasattr(os, "preadv"):
            with mmap.mmap(-1, nbytes) as buf:
                _need(os.preadv(self.fd, [buf], lba * self.sector) == nbytes, f"short read at sector {lba}")
                return buf[:]
        data = os.pread(self.fd, nbytes, lba * self.sector)
        _need(len(data) == nbytes, f"short read at sector {lba}")
        return data

    def write(self, lba: int, data: bytes) -> None:
        _need(len(data) % self.sector == 0, "unaligned sector write")
        if self._direct:
            with mmap.mmap(-1, len(data)) as buf:
                buf[:] = data
                _need(os.pwrite(self.fd, buf, lba * self.sector) == len(data), f"short write at sector {lba}")
            return
        _need(os.pwrite(self.fd, data, lba * self.sector) == len(data), f"short write at sector {lba}")

    def flush(self) -> None:
        os.fsync(self.fd)


@dataclass(frozen=True)
class GptCopy:
    header: bytes
    entries: bytes

    @property
    def fields(self) -> Header:
        return Header._make(HEADER_STRUCT.unpack_from(self.header))

    def runs(self) -> tuple[tuple[int, bytes], tuple[int, bytes]]:
        return (self.fields.entries, self.entries), (self.fields.lba, self.header)

    def find(self, name: str) -> tuple[int, Entry]:
        size = self.fields.entry_size
        parsed = [Entry._make(ENTRY_STRUCT.unpack_from(self.entries, i * size)) for i in range(self.fields.count)]
        matches = [
            (num, e)
            for num, e in enumerate(parsed, 1)
            if e.name.decode("utf-16-le", "replace").split("\0", 1)[0] == name
        ]
        _need(len(matches) == 1, f"expected 1 partition named {name!r}, found {len(matches)}")
        return matches[0]

    def slot_offset(self, number: int) -> int:
        return (number - 1) * self.fields.entry_size + SLOT_ATTR_BYTE

    def with_slot(self, number: int, value: int) -> GptCopy:
        entries = bytearray(self.entries)
        entries[self.slot_offset(number)] = value
        header = bytearray(self.header)
        entries_crc = zlib.crc32(entries[: self.fields.count * self.fields.entry_size]) & 0xFFFFFFFF
        struct.pack_into("<I", header, 88, entries_crc)
        struct.pack_into("<I", header, 16, header_crc(header, self.fields.size))
        return GptCopy(bytes(header), bytes(entries))

    def others(self, number: int) -> tuple[bytes, ...]:
        at = self.slot_offset(number)
        return (
            self.header[:16],
            self.header[20:88],
            self.header[92:],
            self.entries[:at],
            self.entries[at + 1 :],
        )


def header_crc(header: bytes | bytearray, size: int) -> int:
    return zlib.crc32(bytes(header[:16]) + bytes(4) + bytes(header[20:size])) & 0xFFFFFFFF


def read_copy(disk, lba: int) -> GptCopy:
    header = disk.read(lba, 1)
    h = Header._make(HEADER_STRUCT.unpack_from(header))
    _need(
        h.signature == b"EFI PART"
        and HEADER_STRUCT.size <= h.size <= disk.sector
        and h.crc == header_crc(header, h.size)
        and h.lba == lba
        and h.entry_size >= ENTRY_STRUCT.size,
        f"GPT header at sector {lba} is invalid or CRC mismatch",
    )
    size = h.count * h.entry_size
    sectors = (size + disk.sector - 1) // disk.sector
    entries = disk.read(h.entries, sectors)
    _need(
        h.entries_crc == (zlib.crc32(entries[:size]) & 0xFFFFFFFF),
        f"GPT entries at sector {h.entries} failed CRC check",
    )
    return GptCopy(header, entries)


def write_copy(disk, copy: GptCopy, number: int) -> None:
    sec_idx = copy.slot_offset(number) // disk.sector
    disk.write(
        copy.fields.entries + sec_idx,
        copy.entries[sec_idx * disk.sector : (sec_idx + 1) * disk.sector],
    )
    disk.write(copy.fields.lba, copy.header)
    disk.flush()


def put_back(disk, copies: list[GptCopy], number: int) -> None:
    for copy in copies:
        try:
            write_copy(disk, copy, number)
            same = read_copy(disk, copy.fields.lba) == copy
        except (OSError, ValueError):
            same = False
        if not same:
            raise DamagedGptError(f"partition table copy at sector {copy.fields.lba} could not be restored")


def mark_boot_slot(
    disk,
    boot_bounds: tuple[int, int, int] | None = None,
    keep_cb=None,
    *,
    slot: str | None = None,
) -> bool:
    """Mark the active ``boot_<a>`` or ``boot_<b>`` attribute byte 6 as ``0x7F`` in both GPT copies on ``disk``.

    ``boot_bounds``: optional ``(part_num, first_lba, last_lba)`` from sysfs for cross-checking.
    ``slot``: optional ``"a"`` or ``"b"``; auto-detects the active slot from GPT ``ACTIVE_BIT`` if omitted.
    Returns ``True`` if modified, ``False`` if already ``0x7F``.
    """
    primary = read_copy(disk, 1)
    backup = read_copy(disk, primary.fields.other)
    _need(backup.fields.other == 1, "primary and backup GPT headers do not reference each other")
    _need(backup.entries == primary.entries, "primary and backup GPT entry arrays differ")
    sectors = [
        lba + i
        for copy in (backup, primary)
        for lba, data in copy.runs()
        for i in range(len(data) // disk.sector)
    ]
    _need(len(set(sectors)) == len(sectors), "primary and backup GPT regions overlap")

    if slot is None:
        a_active = False
        b_active = False
        try:
            _, ea = primary.find("boot_a")
            a_active = bool(ea.attributes & ACTIVE_BIT)
        except ValueError:
            pass
        try:
            _, eb = primary.find("boot_b")
            b_active = bool(eb.attributes & ACTIVE_BIT)
        except ValueError:
            pass
        if b_active and not a_active:
            slot = "b"
        else:
            slot = "a"

    slot_clean = slot.lower().lstrip("_")
    _need(slot_clean in ("a", "b"), f"invalid boot slot {slot!r}")
    target_name = f"boot_{slot_clean}"
    other_name = "boot_b" if slot_clean == "a" else "boot_a"

    number, entry = primary.find(target_name)
    if boot_bounds is not None:
        _need((number, entry.first, entry.last) == boot_bounds, f"{target_name} GPT bounds differ from kernel sysfs")
    try:
        _, entry_other = primary.find(other_name)
        other_active = bool(entry_other.attributes & ACTIVE_BIT)
    except ValueError:
        other_active = False
    _need(bool(entry.attributes & ACTIVE_BIT) and not other_active, f"slot {slot_clean.upper()} is not the active boot slot")

    if primary.entries[primary.slot_offset(number)] == MARKED_SUCCESS:
        return False

    if keep_cb is not None:
        keep_cb((backup, primary))

    undo: list[GptCopy] = []
    try:
        for copy, do_write in ((backup, True), (primary, True), (backup, False)):
            undo = [copy] + [c for c in undo if c is not copy]
            if do_write:
                write_copy(disk, copy.with_slot(number, MARKED_SUCCESS), number)
            now = read_copy(disk, copy.fields.lba)
            _need(
                now.entries[now.slot_offset(number)] == MARKED_SUCCESS and now.others(number) == copy.others(number),
                f"GPT copy at sector {copy.fields.lba} failed read-back verification",
            )
    except Exception as exc:
        put_back(disk, undo, number)
        raise ValueError(f"{exc}; original GPT restored") from exc
    return True


def mark_boot_a(disk, boot_a_bounds: tuple[int, int, int] | None = None, keep_cb=None) -> bool:
    """Backward-compatible wrapper for marking ``boot_a`` as ``0x7F``."""
    return mark_boot_slot(disk, boot_a_bounds, keep_cb=keep_cb, slot="a")


def _find_boot_part_sysfs(root: Path = Path("/"), part_name: str = "boot_a") -> tuple[Path, int, tuple[int, int, int]]:
    """Locate ``boot_a`` or ``boot_b`` block device parent LUN, sector size, and ``(partn, first_lba, last_lba)`` in sysfs."""
    sys_block = root / "sys/class/block"
    for node in sorted(sys_block.glob("*")):
        uevent_file = node / "uevent"
        if not uevent_file.is_file():
            continue
        kv = dict(line.split("=", 1) for line in uevent_file.read_text(encoding="utf-8").splitlines() if "=" in line)
        if kv.get("PARTNAME") == part_name:
            dev_name = re.sub(r"p?\d+$", "", kv["DEVNAME"])
            sector = int((sys_block / dev_name / "queue/logical_block_size").read_text(encoding="utf-8").strip())
            first = int((node / "start").read_text(encoding="utf-8").strip()) * 512 // sector
            count = int((node / "size").read_text(encoding="utf-8").strip()) * 512 // sector
            partn = int(kv["PARTN"])
            return root / "dev" / dev_name, sector, (partn, first, first + count - 1)
    raise FileNotFoundError(f"{part_name} partition not found in /sys/class/block")


def _find_boot_a_sysfs(root: Path = Path("/")) -> tuple[Path, int, tuple[int, int, int]]:
    return _find_boot_part_sysfs(root, "boot_a")


def _save_backup_to_esp(esp_device: str | None, sector: int, copies: tuple[GptCopy, GptCopy]) -> None:
    if not esp_device:
        return
    mnt = Path(ESP_MOUNT)
    mnt.mkdir(parents=True, exist_ok=True)
    subprocess.run(["mount", "-t", "vfat", "-o", "rw", esp_device, str(mnt)], check=True)
    try:
        dest = mnt / SAVED_REL
        dest.mkdir(parents=True, exist_ok=True)
        for copy in copies:
            for lba, data in copy.runs():
                fp = dest / f"sector-{lba}.bin"
                with fp.open("wb") as f:
                    f.write(data)
                    f.flush()
                    os.fsync(f.fileno())
                _need(fp.read_bytes() == data, f"{fp.name} read-back mismatch on ESP")
    finally:
        subprocess.run(["sync"], check=False)
        subprocess.run(["umount", str(mnt)], check=False)


def mark_live_tablet(esp_device: str | None = None, *, root: Path = Path("/"), slot: str | None = None) -> bool:
    """Mark the active ``boot_a`` or ``boot_b`` partition on the running Linux RAM installer."""
    probe_part = f"boot_{slot.lower().lstrip('_')}" if slot else "boot_a"
    try:
        disk_dev, sector, bounds = _find_boot_part_sysfs(root, probe_part)
    except FileNotFoundError:
        if slot:
            raise
        disk_dev, sector, bounds = _find_boot_part_sysfs(root, "boot_b")
        slot = "b"
    subprocess.run(["blockdev", "--setrw", str(disk_dev)], check=False)
    with closing(BlockDisk(disk_dev, sector, direct=True)) as disk:
        if slot is None:
            primary = read_copy(disk, 1)
            try:
                _, eb = primary.find("boot_b")
                _, ea = primary.find("boot_a")
                if bool(eb.attributes & ACTIVE_BIT) and not bool(ea.attributes & ACTIVE_BIT):
                    slot = "b"
                    _, _, bounds = _find_boot_part_sysfs(root, "boot_b")
                else:
                    slot = "a"
            except (ValueError, FileNotFoundError):
                slot = "a"
        return mark_boot_slot(
            disk,
            bounds,
            keep_cb=(lambda copies: _save_backup_to_esp(esp_device, sector, copies)) if esp_device else None,
            slot=slot,
        )


def main(argv: list[str] | None = None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    esp_dev = argv[0] if argv and not argv[0].startswith("--") else None
    slot = None
    for idx, tok in enumerate(argv):
        if tok == "--slot" and idx + 1 < len(argv):
            slot = argv[idx + 1]
    hold = Path(HOLD_FILE)
    if hold.exists():
        sys.exit(hold.read_text(encoding="utf-8"))
    try:
        changed = mark_live_tablet(esp_dev, slot=slot)
        label = f"boot_{slot.lower().lstrip('_')}" if slot else "active boot slot"
        if changed:
            print(f"{label} marked as started successfully in both GPT copies (backup in {SAVED_REL})")
        else:
            print(f"{label} is already marked as started successfully; GPT unchanged")
        return 0
    except DamagedGptError as exc:
        hold.parent.mkdir(parents=True, exist_ok=True)
        hold.write_text(DAMAGED_MSG.format(exc), encoding="utf-8")
        sys.exit(hold.read_text(encoding="utf-8"))
    except Exception as exc:
        print(WARNING_MSG.format(exc))
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
