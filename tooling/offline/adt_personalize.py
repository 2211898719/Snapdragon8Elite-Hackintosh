#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-Python binary ADT sanitizer and per-device personalizer for Xiaomi Pad 8 Pro (piano).

Zero ``dtc``, ``fdtput``, or ``unixnu-research`` dependencies: edits flattened Apple Device Trees directly
using ``tooling/adt/boot_args.py`` and ``tooling/adt/nvv3.py`` so offline bundles can be personalized in <1 s
on Windows, macOS, or Linux.
"""
from __future__ import annotations

import hashlib
import importlib.util
import os
from pathlib import Path
import re
import secrets
import struct
import sys

DEVICE = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(DEVICE / "tooling/adt"))
import boot_args  # noqa: E402
import nvv3  # noqa: E402
from adt_extra_ram import (  # noqa: E402
    ADOPTED_PLACEHOLDERS,
    BYTES as EXTRA_RAM_BYTES,
    NAME as EXTRA_RAM_NAME,
)

# Default SM8750 chip ID from configs/k273-adt.toml / configs/board.toml.
DEFAULT_CHIP_ID = 0x00008750
ALNUM_UPPER = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
SERIAL_RE = re.compile(r"^[0-9A-Z]{10,12}$")
MLB_RE = re.compile(r"^[0-9A-Z]{17}$")
UDID_RE = re.compile(r"^(?:0[xX])?([0-9a-fA-F]{32})$")

# RAM window table matching docs/zh-CN/build-and-install.md & tooling/linux/build-all-linux.sh.
# (min_memtotal_kb, tier_name, standard_window, adopted_window)
RAM_TIERS = (
    (18 * 1024 * 1024, "24g", 0x53FE00000, 0x57FE00000),
    (13 * 1024 * 1024, "16g", 0x33FE00000, 0x37FE00000),
    (9 * 1024 * 1024, "12g", 0x200000000, 0x200000000),
    (0, "8g", 0x100000000, 0x100000000),
)

PERSONAL_ROOT_PROPS = frozenset(("serial-number", "mlb-serial-number"))
PERSONAL_CHOSEN_PROPS = frozenset((
    "mac-address-wifi0",
    "mac-address-bluetooth0",
    "unique-device-id",
    "nvram-proxy-data",
    "nvram-bank-size",
    "nvram-raw",
))
PERSONAL_ARMIO_NODES = frozenset(("piano-bt",))

SANITIZED_SERIAL_PLACEHOLDER = b"PIANOSANITIZED".ljust(32, b"\x00")
SANITIZED_MLB_PLACEHOLDER = b"00000000000000000\x00"


def _prop_index(node: list, name: str) -> int | None:
    for idx, prop in enumerate(node[0]):
        if prop[0] == name:
            return idx
    return None


def _get_prop(node: list, name: str):
    idx = _prop_index(node, name)
    return node[0][idx] if idx is not None else None


def _set_prop(node: list, name: str, value: bytes) -> None:
    idx = _prop_index(node, name)
    if idx is not None:
        node[0][idx][1] = len(value)
        node[0][idx][2] = bytes(value)
    else:
        node[0].append([name, len(value), bytes(value), name.encode("ascii").ljust(32, b"\x00")])


def _del_prop(node: list, name: str) -> bool:
    idx = _prop_index(node, name)
    if idx is None:
        return False
    del node[0][idx]
    return True


def _find_child(parent: list, name: str) -> list | None:
    want = name.encode("ascii")
    for child in parent[1]:
        prop = _get_prop(child, "name")
        if prop is not None and prop[2].rstrip(b"\x00") == want:
            return child
    return None


def _del_child(parent: list, name: str) -> bool:
    want = name.encode("ascii")
    for idx, child in enumerate(parent[1]):
        prop = _get_prop(child, "name")
        if prop is not None and prop[2].rstrip(b"\x00") == want:
            del parent[1][idx]
            return True
    return False


def _make_node(name: str, props: list[tuple[str, bytes]]) -> list:
    all_props = [["name", len(name) + 1, name.encode("ascii") + b"\x00", b"name".ljust(32, b"\x00")]]
    for k, v in props:
        all_props.append([k, len(v), bytes(v), k.encode("ascii").ljust(32, b"\x00")])
    return [all_props, []]


def parse_mac(value: str | bytes, label: str = "MAC") -> bytes:
    """Validate and return a 6-byte unicast non-zero non-broadcast MAC address."""
    if isinstance(value, (bytes, bytearray)):
        raw = bytes(value)
    else:
        cleaned = value.strip().replace(":", "").replace("-", "")
        if len(cleaned) != 12 or any(c not in "0123456789abcdefABCDEF" for c in cleaned):
            raise ValueError(f"{label}: expected 6-byte MAC address")
        raw = bytes.fromhex(cleaned)
    if len(raw) != 6 or (raw[0] & 1) or raw in (bytes(6), b"\xff" * 6):
        raise ValueError(f"{label}: must be a unicast non-zero, non-broadcast MAC address")
    return raw


def generate_identity() -> dict[str, str]:
    """Generate a fresh random per-unit identity (matching tools/gen-identity.py format)."""
    serial = "".join(secrets.choice(ALNUM_UPPER) for _ in range(10))
    mlb = "".join(secrets.choice(ALNUM_UPPER) for _ in range(17))
    mac = bytearray(secrets.token_bytes(6))
    mac[0] = (mac[0] | 0x02) & 0xFE  # locally administered unicast
    rom = bytes(mac).hex()
    prefix = ":".join(f"{b:02x}" for b in mac[:4])
    u = bytearray(secrets.token_bytes(16))
    u[6] = (u[6] & 0x0F) | 0x40
    u[8] = (u[8] & 0x3F) | 0x80
    h = u.hex().upper()
    platform_uuid = f"{h[0:8]}-{h[8:12]}-{h[12:16]}-{h[16:20]}-{h[20:32]}"
    return {
        "PIANO_SERIAL": serial,
        "PIANO_MLB": mlb,
        "PIANO_ROM": rom,
        "PIANO_MAC_PREFIX": prefix,
        "PIANO_PLATFORM_UUID": platform_uuid,
    }


def derive_unique_device_id(chip_id: int, unique_chip_id: int) -> bytes:
    """Deterministic 16-byte /chosen/unique-device-id matching tooling/adt/make-piano-adt.py."""
    if not (0 < chip_id < (1 << 32)) or not (0 < unique_chip_id < (1 << 64)):
        raise ValueError("chip_id (u32) and unique_chip_id (u64) must be non-zero")
    return hashlib.sha256(b"piano-fairplay-udid-v1" + struct.pack("<IQ", chip_id, unique_chip_id)).digest()[:16]


def ram_window_for_kb(mem_total_kb: int | None, *, adopted: bool = True) -> tuple[str, int]:
    """Select (tier_name, window_bytes) from Linux /proc/meminfo MemTotal KiB."""
    if mem_total_kb is None:
        return "12g", 0x200000000
    for min_kb, tier, std_win, adopted_win in RAM_TIERS:
        if mem_total_kb >= min_kb:
            return tier, adopted_win if adopted else std_win
    return "8g", 0x100000000


def sanitize_adt(adt_bytes: bytes) -> bytes:
    """Strip all per-device identity fields and boot-arg tails from an ADT for safe offline-bundle export."""
    root = boot_args.load(adt_bytes)
    _set_prop(root, "serial-number", SANITIZED_SERIAL_PLACEHOLDER)
    if _get_prop(root, "mlb-serial-number") is not None:
        _set_prop(root, "mlb-serial-number", SANITIZED_MLB_PLACEHOLDER)

    chosen = boot_args.chosen(root)
    for name in PERSONAL_CHOSEN_PROPS:
        _del_prop(chosen, name)
    for name in list(boot_args.tail_props(chosen).keys()):
        _del_prop(chosen, name)
    # Reset dynamic placeholders to pure zeros so no single-boot telemetry leaks into template.
    if _get_prop(chosen, EXTRA_RAM_NAME) is not None:
        _set_prop(chosen, EXTRA_RAM_NAME, bytes(EXTRA_RAM_BYTES))
    for name, size in ADOPTED_PLACEHOLDERS:
        if _get_prop(chosen, name) is not None:
            _set_prop(chosen, name, bytes(size))

    arm_io = _find_child(root, "arm-io")
    if arm_io is not None:
        for node_name in PERSONAL_ARMIO_NODES:
            _del_child(arm_io, node_name)

    return boot_args.serialize(root)


def check_adt_sanitized(adt_bytes: bytes) -> list[str]:
    """Return a list of leaked personal-identity properties if an ADT is not cleanly sanitized."""
    root = boot_args.load(adt_bytes)
    problems: list[str] = []
    ser = _get_prop(root, "serial-number")
    if ser is not None and ser[2] != SANITIZED_SERIAL_PLACEHOLDER:
        problems.append("/:serial-number carries a non-placeholder value")
    mlb = _get_prop(root, "mlb-serial-number")
    if mlb is not None and mlb[2] != SANITIZED_MLB_PLACEHOLDER:
        problems.append("/:mlb-serial-number carries a non-placeholder value")
    chosen = boot_args.chosen(root)
    for name in PERSONAL_CHOSEN_PROPS:
        if _get_prop(chosen, name) is not None:
            problems.append(f"/chosen:{name} must be stripped from template ADT")
    arm_io = _find_child(root, "arm-io")
    if arm_io is not None:
        for node_name in PERSONAL_ARMIO_NODES:
            if _find_child(arm_io, node_name) is not None:
                problems.append(f"/arm-io/{node_name} must be stripped from template ADT")
    return problems


def _read_chip_id(root: list) -> int:
    chosen = boot_args.chosen(root)
    prop = _get_prop(chosen, "chip-id")
    if prop is not None and len(prop[2]) >= 4:
        val = struct.unpack_from("<I", prop[2], 0)[0]
        if val:
            return val
    return DEFAULT_CHIP_ID


def personalize_adt(
    template_bytes: bytes,
    *,
    serial: str,
    mlb: str,
    rom: str | bytes,
    unique_chip_id: int | str,
    ram_window_bytes: int,
    memory_adoption: bool = True,
    bt_address: str | bytes | None = None,
    unique_device_id: str | bytes | None = None,
    soc_name: str | None = None,
    extra_ram: bool = True,
    boot_args_tokens: list[str] | tuple[str, ...] | None = None,
    boot_args_set: str = "ram",
    boot_args_reserve: int = 0,
    addon_slot: bool | None = None,
) -> tuple[bytes, dict]:
    """Inject per-unit identity, NVV3 bank, Bluetooth MAC, RAM window, and optional split boot-args into an ADT.

    Returns ``(personalized_adt_bytes, info_dict)``. Never logs sensitive identity values.
    """
    serial = serial.strip().upper()
    mlb = mlb.strip().upper()
    if not SERIAL_RE.fullmatch(serial):
        raise ValueError("PIANO_SERIAL must be 10-12 uppercase ASCII alphanumeric characters")
    if not MLB_RE.fullmatch(mlb):
        raise ValueError("PIANO_MLB must be 17 uppercase ASCII alphanumeric characters")
    rom_raw = parse_mac(rom, "PIANO_ROM")
    bt_raw = parse_mac(bt_address, "bluetooth-address") if bt_address is not None else None

    ecid = int(unique_chip_id, 16) if isinstance(unique_chip_id, str) else int(unique_chip_id)
    if not (0 < ecid < (1 << 64)):
        raise ValueError("unique_chip_id must be a non-zero 64-bit integer")

    max_window = 0x57FE00000 if memory_adoption else 0x53FE00000
    if not (0x10000000 <= ram_window_bytes <= max_window) or (ram_window_bytes % 0x200000):
        raise ValueError(f"ram_window_bytes {ram_window_bytes:#x} must be 2 MiB aligned in [0x10000000, {max_window:#x}]")

    root = boot_args.load(template_bytes)
    chip_id = _read_chip_id(root)
    if unique_device_id is not None:
        if isinstance(unique_device_id, (bytes, bytearray)):
            udid = bytes(unique_device_id)
        else:
            m = UDID_RE.fullmatch(unique_device_id.strip())
            if not m:
                raise ValueError("unique_device_id must be 32 hex chars")
            udid = bytes.fromhex(m.group(1))
        if len(udid) != 16 or udid == bytes(16):
            raise ValueError("unique_device_id must be 16 non-zero bytes")
    else:
        udid = derive_unique_device_id(chip_id, ecid)

    _set_prop(root, "serial-number", serial.encode("ascii").ljust(32, b"\x00"))
    _set_prop(root, "mlb-serial-number", mlb.encode("ascii") + b"\x00")

    if soc_name:
        product = _find_child(root, "product")
        if product is not None:
            _set_prop(product, "product-soc-name", soc_name.encode("utf-8") + b"\x00")

    chosen = boot_args.chosen(root)
    _set_prop(chosen, "unique-chip-id", struct.pack("<Q", ecid))
    _set_prop(chosen, "unique-device-id", udid)
    _set_prop(chosen, "mac-address-wifi0", rom_raw)
    if bt_raw is not None:
        _set_prop(chosen, "mac-address-bluetooth0", bt_raw)
    else:
        _del_prop(chosen, "mac-address-bluetooth0")

    bank = nvv3.build(mlb=mlb, rom=rom_raw)
    _set_prop(chosen, "nvram-bank-size", struct.pack("<I", len(bank)))
    _set_prop(chosen, "nvram-proxy-data", bank)
    _set_prop(chosen, "nvram-raw", struct.pack("<I", 0))
    _set_prop(chosen, "darwinboot-memory-size", struct.pack("<Q", ram_window_bytes))

    if extra_ram:
        _set_prop(chosen, EXTRA_RAM_NAME, bytes(EXTRA_RAM_BYTES))
    if memory_adoption:
        for name, size in ADOPTED_PLACEHOLDERS:
            _set_prop(chosen, name, bytes(size))

    if addon_slot is not None:
        mem_map = _find_child(chosen, "memory-map")
        if mem_map is not None:
            if addon_slot:
                _set_prop(mem_map, "GpuAddon", struct.pack("<QQ", 0, 0))
            else:
                _del_prop(mem_map, "GpuAddon")

    arm_io = _find_child(root, "arm-io")
    if arm_io is not None:
        _del_child(arm_io, "piano-bt")
        if bt_raw is not None:
            arm_io[1].append(_make_node("piano-bt", [("bt-address", bt_raw)]))

    result = boot_args.serialize(root)
    info: dict = {
        "ram_window_bytes": ram_window_bytes,
        "memory_adoption": memory_adoption,
        "extra_ram": extra_ram,
        "bt_injected": bt_raw is not None,
        "nvv3_bytes": len(bank),
        "chip_id": hex(chip_id),
    }

    if boot_args_tokens is not None:
        kept, tail = boot_args.fit(list(boot_args_tokens), boot_args_set, reserve=boot_args_reserve, force=True)
        if tail:
            result = boot_args.with_set(result, boot_args_set, tail)
        info["boot_args_line"] = " ".join(kept)
        info["boot_args_tail_bytes"] = len(" ".join(tail).encode("ascii")) if tail else 0
    return result, info


def load_machine_env(path: Path) -> dict[str, str]:
    """Read KEY=VALUE lines from a local machine.env file."""
    values: dict[str, str] = {}
    for raw in Path(path).read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, val = line.split("=", 1)
        val = val.strip()
        if len(val) >= 2 and val[0] == val[-1] and val[0] in ('"', "'"):
            val = val[1:-1]
        values[key.strip()] = val
    return values


def save_machine_env(path: Path, identity: dict[str, str]) -> None:
    """Persist per-device identity with owner-only permissions (0600)."""
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        "# Per-machine identity for Xiaomi Pad 8 Pro (piano). Keep private; never commit.",
        *(f"{k}={v}" for k, v in identity.items()),
    ]
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    try:
        os.chmod(path, 0o600)
    except OSError:
        pass


def verify_gate6a(adt_bytes: bytes) -> tuple[bool, str]:
    """Run tools/check-kc-gates.py's Gate 6A validator directly in memory."""
    spec = importlib.util.spec_from_file_location("check_kc_gates", DEVICE / "tools/check-kc-gates.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.gate6a_adt_boot_properties(adt_bytes)
