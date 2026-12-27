#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit and integration tests for Xiaomi Pad 8 Pro (piano) offline bundle, custom account, multi-OS menu, and touch UI."""
from __future__ import annotations

from contextlib import closing
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import plistlib
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import uuid
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tooling/offline"))
sys.path.insert(0, str(ROOT / "tooling/adt"))

import account_settings  # noqa: E402
import adt_personalize  # noqa: E402
import avb_seal  # noqa: E402
import boot_args  # noqa: E402
import boot_slot  # noqa: E402
import bundle  # noqa: E402
import dbrdisk  # noqa: E402
import fat32_image  # noqa: E402
import installer_core  # noqa: E402
import installer_img_builder  # noqa: E402
import layout_planner  # noqa: E402
import menu_config  # noqa: E402
import nvv3  # noqa: E402
import transport  # noqa: E402


def _load_repo_module(name: str, rel_path: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / rel_path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


check_kc_gates = _load_repo_module("check_kc_gates_mod", "tools/check-kc-gates.py")
persist_common = _load_repo_module("persist_common_mod", "tooling/persist/common.py")
setup_server_mod = _load_repo_module("piano_setup_server_mod", "boot/installer/piano-setup-server.py")


def _test_mac_bytes(last_byte: int = 0x55) -> bytes:
    return bytes([0x02, 0x11, 0x22, 0x33, 0x44, last_byte & 0xFF])


def _make_prop(name: str, val: bytes) -> list:
    return [name, len(val), bytes(val), name.encode("ascii").ljust(32, b"\x00")]


def _make_adt_node(name: str, props: list[tuple[str, bytes]], children: list | None = None) -> list:
    all_props = [_make_prop("name", name.encode("ascii") + b"\x00")]
    for k, v in props:
        all_props.append(_make_prop(k, v))
    return [all_props, list(children or [])]


def _build_synthetic_piano_adt(*, unsanitized: bool = True) -> bytes:
    """Construct a valid flattened Apple Device Tree satisfying Gate 6A structural prerequisites."""
    mem_map = _make_adt_node("memory-map", [])
    chosen_props = [
        ("chip-id", struct.pack("<I", 0x00008750)),
        ("unique-chip-id", struct.pack("<Q", 0x1122334455667788)),
        ("text-fixups", b"Storage,0\x00PlistFile,0\x00"),
        ("root-matching", b"<dict><key>IOProviderClass</key><string>IOMedia</string></dict>\x00"),
        ("darwinboot-memory-size", struct.pack("<Q", 0x200000000)),
    ]
    armio_children = []
    if unsanitized:
        leak_mac = _test_mac_bytes(0x99)
        chosen_props.extend(
            [
                ("mac-address-wifi0", leak_mac),
                ("mac-address-bluetooth0", leak_mac),
                ("unique-device-id", b"\xaa" * 16),
                ("nvram-proxy-data", nvv3.build(mlb="LEAKEDMLB12345678", rom=leak_mac)),
                ("nvram-bank-size", struct.pack("<I", 0x10000)),
                ("nvram-raw", struct.pack("<I", 0)),
            ]
        )
        armio_children.append(_make_adt_node("piano-bt", [("bt-address", leak_mac)]))

    chosen = _make_adt_node("chosen", chosen_props, [mem_map])
    defaults = _make_adt_node("defaults", [("no-effaceable-storage", struct.pack("<I", 1))])
    product = _make_adt_node("product", [("product-soc-name", b"Apple M4\x00")])
    arm_io = _make_adt_node("arm-io", [], armio_children)

    root_props = [
        ("model", b"Mac17,11\x00"),
        ("compatible", b"Mac17,11\x00"),
        ("serial-number", (b"LEAKSERIAL12" if unsanitized else b"PIANOSANITIZED").ljust(32, b"\x00")),
        ("mlb-serial-number", b"LEAKEDMLB12345678\x00" if unsanitized else b"00000000000000000\x00"),
    ]
    root = _make_adt_node("device-tree", root_props, [chosen, defaults, product, arm_io])
    return boot_args.serialize(root)


def _build_minimal_fdt() -> bytes:
    """Build a minimal valid Flattened Device Tree (`0xd00dfeed`) blob for boot.img tests."""
    # FDT header (40 bytes) + empty mem_rsvmap (16 bytes) + struct block (END_NODE/NOP/END = 16 bytes) + strings (0 bytes)
    struct_blk = struct.pack(">IIII", 1, 0, 2, 9)  # FDT_BEGIN_NODE "", FDT_END_NODE, FDT_END
    off_rsv = 40
    off_struct = 56
    off_strings = off_struct + len(struct_blk)
    totalsize = off_strings
    hdr = struct.pack(
        ">10I",
        0xD00DFEED,
        totalsize,
        off_struct,
        off_strings,
        off_rsv,
        17,
        16,
        0,
        0,
        len(struct_blk),
    )
    return hdr + bytes(16) + struct_blk


def _build_arm64_linux_kernel(payload_size: int = 16384, append_fdt: bool = False) -> bytes:
    """Build a synthetic ARM64 Linux `Image` header (`MZ` + branch code1 + `ARMd` magic at offset 56)."""
    buf = bytearray(max(payload_size, 4096))
    buf[0:2] = b"MZ"
    # code1 at offset 4 = AArch64 branch 0x14000010 (jumps to 0x44), text_offset=0, image_size=len(buf), flags=0xa
    struct.pack_into("<IQQQ", buf, 4, 0x14000010, 0, len(buf), 0xA)
    buf[56:60] = b"ARMd"
    out = bytes(buf)
    if append_fdt:
        fdt = _build_minimal_fdt()
        # Keep image_size >= total kernel+fdt so pack_selector.kernel_info passes.
        buf2 = bytearray(out + fdt)
        struct.pack_into("<Q", buf2, 16, len(buf2))
        out = bytes(buf2)
    return out


def _build_v4_boot_img(kernel: bytes, ramdisk: bytes = b"", cmdline: str = "") -> bytes:
    page = 4096
    hdr = bytearray(page)
    hdr[0:8] = b"ANDROID!"
    os_ver_patch = (16 << 11) | 3
    struct.pack_into("<4I4II", hdr, 8, len(kernel), len(ramdisk), os_ver_patch, 1584, 0, 0, 0, 0, 4)
    cmd_b = cmdline.encode("ascii")[:1535]
    hdr[44 : 44 + len(cmd_b)] = cmd_b
    k_pad = kernel + bytes((-len(kernel)) % page)
    r_pad = ramdisk + bytes((-len(ramdisk)) % page)
    return bytes(hdr) + k_pad + r_pad


def _build_synthetic_selector_bin() -> bytes:
    """Build a synthetic Stage 0 selector binary matching `pack_selector.wrap()` invariants."""
    ps = avb_seal.pack_selector
    m = 64  # 16-byte aligned metadata offset
    args_end = m + 96 + len(ps.SELECTOR_ARGS)
    stack = ps.align(args_end, 16)
    total = ps.align(stack + ps.SELECTOR_STACK + 64, 16)
    buf = bytearray(total)
    struct.pack_into("<I", buf, 0, 0x14000004)  # valid AArch64 branch
    buf[m : m + 16] = ps.META_MAGIC
    # m+16..m+80 stays zero (unfilled metadata slots)
    buf[m + 80 : m + 96] = ps.SEL_TAG
    buf[m + 96 : args_end] = ps.SELECTOR_ARGS
    # stack..stack+SELECTOR_STACK stays zero
    return bytes(buf)


def _build_synthetic_stock_gpt_disk(
    *,
    total_gib: int = 512,
    lba_bytes: int = 4096,
    include_windows: bool = False,
) -> tuple[bytes, bytes, dict]:
    """Create valid primary and backup GPT byte images for a stock Xiaomi Pad 8 Pro LUN 0 disk."""
    total_bytes = total_gib * (1 << 30)
    total_lbas = total_bytes // lba_bytes
    entry_count = 128
    entry_size = 128
    entries_lbas = (entry_count * entry_size + lba_bytes - 1) // lba_bytes
    first_usable = 2 + entries_lbas
    backup_hdr_lba = total_lbas - 1
    backup_entries_lba = backup_hdr_lba - entries_lbas
    last_usable = backup_entries_lba - 1

    step_1m = (1 << 20) // lba_bytes
    p1_first = step_1m
    p1_last = p1_first + (16 * (1 << 20) // lba_bytes) - 1  # 16 MiB misc/xbl_config
    p2_first = p1_last + 1
    p2_last = p2_first + (8 * (1 << 30) // lba_bytes) - 1  # 8 GiB super

    win_parts = []
    ud_first = p2_last + 1
    if include_windows:
        win_lbas = 64 * (1 << 30) // lba_bytes
        win_first = ((last_usable - win_lbas) // step_1m) * step_1m
        ud_last = win_first - 1
        win_parts.append(
            layout_planner.PlannedPartition(
                number=4,
                name="windows",
                type_guid=layout_planner.BASIC_DATA_GUID,
                part_guid=str(uuid.UUID(int=4)),
                first_lba=win_first,
                last_lba=last_usable,
            )
        )
    else:
        ud_last = last_usable

    planned = [
        layout_planner.PlannedPartition(
            number=1,
            name="misc",
            type_guid=layout_planner.BASIC_DATA_GUID,
            part_guid=str(uuid.UUID(int=1)),
            first_lba=p1_first,
            last_lba=p1_last,
        ),
        layout_planner.PlannedPartition(
            number=2,
            name="super",
            type_guid=layout_planner.BASIC_DATA_GUID,
            part_guid=str(uuid.UUID(int=2)),
            first_lba=p2_first,
            last_lba=p2_last,
        ),
        layout_planner.PlannedPartition(
            number=3,
            name="userdata",
            type_guid=layout_planner.ANDROID_DATA_GUID,
            part_guid=str(uuid.UUID(int=3)),
            first_lba=ud_first,
            last_lba=ud_last,
        ),
        *win_parts,
    ]

    entries_buf = bytearray(entries_lbas * lba_bytes)
    for idx, p in enumerate(planned):
        name_u16 = p.name.encode("utf-16-le")[:72].ljust(72, b"\x00")
        struct.pack_into(
            "<16s16sQQQ72s",
            entries_buf,
            idx * entry_size,
            uuid.UUID(p.type_guid).bytes_le,
            uuid.UUID(p.part_guid).bytes_le,
            p.first_lba,
            p.last_lba,
            p.attributes,
            name_u16,
        )
    entries_crc = zlib.crc32(entries_buf[: entry_count * entry_size]) & 0xFFFFFFFF
    disk_guid = uuid.UUID(int=0x8750).bytes_le

    def _hdr(my_lba: int, alt_lba: int, ent_lba: int) -> bytes:
        sec = bytearray(lba_bytes)
        raw = bytearray(
            struct.pack(
                "<8sIIIIQQQQ16sQIII",
                b"EFI PART",
                0x00010000,
                92,
                0,
                0,
                my_lba,
                alt_lba,
                first_usable,
                last_usable,
                disk_guid,
                ent_lba,
                entry_count,
                entry_size,
                entries_crc,
            )
        )
        crc = zlib.crc32(raw) & 0xFFFFFFFF
        struct.pack_into("<I", raw, 16, crc)
        sec[:92] = raw
        return bytes(sec)

    mbr = bytearray(lba_bytes)
    mbr[510:512] = b"\x55\xaa"
    pri = bytes(mbr) + _hdr(1, backup_hdr_lba, 2) + bytes(entries_buf)
    bak = bytes(entries_buf) + _hdr(backup_hdr_lba, 1, backup_entries_lba)
    parsed = layout_planner.gpt_layout.parse_gpt_bytes(
        pri,
        lba_bytes=lba_bytes,
    )
    return pri, bak, parsed


class TestAccountSettings(unittest.TestCase):
    def test_account_validation_and_kcpassword_roundtrip(self) -> None:
        self.assertIsNone(account_settings.account_fault("alice_01", "changeme"))
        self.assertEqual(account_settings.account_fault("Alice", "changeme"), "user")
        self.assertEqual(account_settings.account_fault("1alice", "changeme"), "user")
        self.assertEqual(account_settings.account_fault("a" * 32, "changeme"), "user")
        self.assertEqual(account_settings.account_fault("root", "changeme"), "reserved")
        self.assertEqual(account_settings.account_fault("windowserver", "changeme"), "reserved")
        self.assertEqual(account_settings.account_fault("alice", ""), "password")
        self.assertEqual(account_settings.account_fault("alice", "bad\x00nul"), "password")

        for sample_in in ("changeme", "x", "example_long_unicode_口令_2026!"):
            enc = account_settings.encode_kcpassword(sample_in)
            self.assertEqual(len(enc) % 11, 0)
            self.assertEqual(account_settings.decode_kcpassword(enc), sample_in)

    def test_apply_to_mounted_data_replaces_piano_and_toggles_autologin(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            mnt = Path(tmp)
            # Seed template default `piano` user & home directory.
            (mnt / "Users/piano/Desktop").mkdir(parents=True)
            (mnt / "Users/piano/Desktop/welcome.txt").write_text("hello", encoding="utf-8")
            users_dir = mnt / account_settings.USERS_DIR
            groups_dir = mnt / account_settings.GROUPS_DIR
            users_dir.mkdir(parents=True)
            groups_dir.mkdir(parents=True)
            old_guid = "11111111-2222-3333-4444-555555555555"
            (users_dir / "piano.plist").write_bytes(
                plistlib.dumps({"name": ["piano"], "generateduid": [old_guid]}, fmt=plistlib.FMT_BINARY)
            )
            for grp_rel in (account_settings.ADMIN_PLIST, account_settings.STAFF_PLIST):
                (mnt / grp_rel).write_bytes(
                    plistlib.dumps({"users": ["root", "piano"], "groupmembers": [old_guid]}, fmt=plistlib.FMT_BINARY)
                )

            # 1. Apply custom admin `alice` with auto_login=True and region=zh_CN.
            info = account_settings.apply_to_mounted_data(
                mnt,
                {"user": "alice", "password": "changeme", "auto_login": True, "region": "zh_CN"},
                replace_default_user="piano",
                chown_files=False,
                iterations=1000,
            )
            self.assertEqual(info["user"], "alice")
            self.assertTrue(info["auto_login"])
            self.assertFalse((users_dir / "piano.plist").exists())
            self.assertFalse((mnt / "Users/piano").exists())
            self.assertTrue((mnt / "Users/alice/Desktop/welcome.txt").is_file())

            alice_plist = plistlib.loads((users_dir / "alice.plist").read_bytes())
            self.assertEqual(alice_plist["name"], ["alice"])
            self.assertEqual(alice_plist["home"], ["/Users/" + "alice"])
            self.assertTrue(any(";DisabledTags;SecureToken" in a for a in alice_plist["authentication_authority"]))
            self.assertEqual(alice_plist["_writers_passwd"], ["alice"])

            admin_plist = plistlib.loads((mnt / account_settings.ADMIN_PLIST).read_bytes())
            self.assertIn("alice", admin_plist["users"])
            self.assertNotIn("piano", admin_plist["users"])

            kc_blob = (mnt / "private/etc/kcpassword").read_bytes()
            self.assertEqual(account_settings.decode_kcpassword(kc_blob), "changeme")
            login_plist = plistlib.loads((mnt / account_settings.LOGIN_PLIST).read_bytes())
            self.assertEqual(login_plist["autoLoginUser"], "alice")

            # Check ecosystem daemons are NOT disabled and piano keyboard types exist.
            dis_plist = plistlib.loads((mnt / account_settings.DISABLED_PLIST).read_bytes())
            for eco in account_settings.ECOSYSTEM_PROTECTED_JOBS:
                self.assertNotIn(eco, dis_plist)
            kb_plist = plistlib.loads((mnt / account_settings.KEYBOARDTYPE_PLIST).read_bytes())
            self.assertEqual(kb_plist["keyboardtype"]["20555-6900-0"], 40)

            # 2. Re-apply with auto_login=False and region=ja_JP: kcpassword & autoLoginUser must be removed.
            account_settings.apply_to_mounted_data(
                mnt,
                {"user": "alice", "password": "changeme", "auto_login": False, "region": "ja_JP"},
                replace_default_user="piano",
                chown_files=False,
                iterations=1000,
            )
            self.assertFalse((mnt / "private/etc/kcpassword").exists())
            login_plist2 = plistlib.loads((mnt / account_settings.LOGIN_PLIST).read_bytes())
            self.assertNotIn("autoLoginUser", login_plist2)
            self.assertTrue(os.readlink(mnt / "private/etc/localtime").endswith("Asia/Tokyo"))


class TestAdtPersonalizeAndGate6A(unittest.TestCase):
    def test_sanitize_personalize_and_gate6a_pass(self) -> None:
        dirty = _build_synthetic_piano_adt(unsanitized=True)
        self.assertGreater(len(adt_personalize.check_adt_sanitized(dirty)), 0)

        clean = adt_personalize.sanitize_adt(dirty)
        self.assertEqual(adt_personalize.check_adt_sanitized(clean), [])

        ident = adt_personalize.generate_identity()
        tokens = menu_config.build_macos_boot_args(data_store_lba=9876543, data_persist=2)
        bt_mac = _test_mac_bytes(0x77)
        for mem_kb, expected_tier in (
            (8 * 1024 * 1024, "8g"),
            (12 * 1024 * 1024, "12g"),
            (16 * 1024 * 1024, "16g"),
            (24 * 1024 * 1024, "24g"),
        ):
            tier, win = adt_personalize.ram_window_for_kb(mem_kb, adopted=True)
            self.assertEqual(tier, expected_tier)
            personalized, info = adt_personalize.personalize_adt(
                clean,
                serial=ident["PIANO_SERIAL"],
                mlb=ident["PIANO_MLB"],
                rom=ident["PIANO_ROM"],
                unique_chip_id=0x8750ABCDEF012345,
                ram_window_bytes=win,
                memory_adoption=True,
                bt_address=bt_mac,
                boot_args_tokens=tokens,
                boot_args_set="ram",
            )
            self.assertTrue(info["bt_injected"])
            ok, detail = adt_personalize.verify_gate6a(personalized)
            self.assertTrue(ok, f"Gate 6A failed for {tier}: {detail}")


class TestFat32Image(unittest.TestCase):
    def test_512b_and_4096b_fat32_pass_both_repo_readers(self) -> None:
        files = {
            "EFI/UniXNU/unixnu.toml": b'version = 1\n[boot]\ndefault = "macos"\n',
            "EFI/UniXNU/Payloads/kernel.macho": b"MACH_KERNEL_STUB" * 128,
            "EFI/UniXNU/Payloads/kernel.macho.adt": b"ADT_DATA" * 64,
            "EFI/UniXNU/Payloads/previous/kernel.macho": b"OLD_KERNEL" * 32,
            "EFI/piano-installer/installed.json": b'{"version": "0.7.4"}\n',
        }
        for sector, hidden, total_mb in ((512, 0, 40), (4096, 204800, 300)):
            img = fat32_image.build_fat32(
                files,
                sector_size=sector,
                total_bytes=total_mb * (1 << 20),
                hidden_sectors=hidden,
                volume_label="PIANOESP",
            )
            gate_fat = check_kc_gates.Fat32(img)
            listed = gate_fat.file_paths()
            self.assertEqual(len(listed), len(files))
            pc_fat = persist_common.fat32_read(img)
            self.assertEqual(pc_fat["problems"], [], f"sector={sector} problems={pc_fat['problems']}")
            for rel, expected in files.items():
                self.assertEqual(gate_fat.extract(rel), expected)
                self.assertEqual(pc_fat["files"][rel], expected)


class TestAvbSealAndSelector(unittest.TestCase):
    rsa_key = None

    @classmethod
    def setUpClass(cls) -> None:
        cls.rsa_key = avb_seal.generate_rsa4096_key()

    def test_pack_seal_and_cli_verify_selector_boot(self) -> None:
        stock_unsigned = _build_v4_boot_img(_build_arm64_linux_kernel(8192), b"INITRD_STOCK", "console=ttyMSM0")
        stock_props = {
            "com.android.build.boot.os_version": "17.0.0",
            "com.android.build.boot.security_patch": "2026-03-01",
            "com.android.build.boot.fingerprint": "Xiaomi/piano/OS4.0.5",
        }
        stock_signed = avb_seal.seal_boot_image(
            stock_unsigned,
            partition_name="boot",
            partition_size=avb_seal.BOOT_PARTITION_BYTES,
            rollback_index=1735689600,
            props=stock_props,
            private_key=self.rsa_key,
        )
        selector_bin = _build_synthetic_selector_bin()
        uefi_boot = _build_v4_boot_img(_build_arm64_linux_kernel(73728, append_fdt=True), b"")

        combined_signed, meta = avb_seal.pack_and_seal_selector_boot(
            stock_signed,
            selector_bin,
            uefi_boot,
            private_key=self.rsa_key,
        )
        self.assertEqual(len(combined_signed), avb_seal.BOOT_PARTITION_BYTES)
        ok, errs = avb_seal.verify_signed_selector_boot(combined_signed, stock_signed)
        self.assertTrue(ok, f"verify_signed_selector_boot errors: {errs}")
        self.assertEqual(meta["avb"]["rollback_index"], 1735689600)

        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            s_p = tdir / "stock_boot.img"
            c_p = tdir / "combined_boot.img"
            u_p = tdir / "unsealed.img"
            s_p.write_bytes(stock_signed)
            c_p.write_bytes(combined_signed)
            u_p.write_bytes(uefi_boot)

            # Verify repo's official pack-selector.py --check-signed passes!
            res = subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "tooling/switch/pack-selector.py"),
                    "--check-signed",
                    str(c_p),
                    str(s_p),
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
            )
            self.assertEqual(res.returncode, 0, res.stdout)

            # Verify transport safety guard blocks flashing unsealed images to boot_a.
            with self.assertRaises(ValueError):
                transport._check_safe_boot_flash("boot_a", u_p)
            transport._check_safe_boot_flash("boot_a", c_p)


class TestLayoutPlannerAndBootSlot(unittest.TestCase):
    def test_all_skus_and_layouts_preserve_protected_and_windows_partitions(self) -> None:
        for sku_gib in (256, 512, 1024):
            for has_win in (False, True):
                _, _, gpt = _build_synthetic_stock_gpt_disk(total_gib=sku_gib, include_windows=has_win)
                layouts = ("macos", "android-macos") if (sku_gib == 256 and has_win) else tuple(layout_planner.LAYOUTS)
                for lay in layouts:
                    plan = layout_planner.plan_layout(gpt, lay, root_bytes=26 * (1 << 30))
                    imgs = layout_planner.build_gpt_images(gpt, plan)
                    reparsed = layout_planner.gpt_layout.parse_gpt_bytes(
                        imgs["primary_lba0_to_entries"],
                        lba_bytes=4096,
                    )
                    names = [p["name"] for p in reparsed["partitions"]]
                    self.assertEqual(names[:2], ["misc", "super"])
                    self.assertIn("macos_esp", names)
                    self.assertIn("macos", names)
                    if has_win:
                        self.assertEqual(names[-1], "windows")
                    # Also verify reuse_existing on the planned GPT.
                    reused = layout_planner.plan_layout(reparsed, lay, root_bytes=26 * (1 << 30), reuse_existing=True)
                    self.assertTrue(reused["reuse_existing"])
                    self.assertEqual(reused["data_plan"]["data_store_lba"], plan["data_plan"]["data_store_lba"])

    def test_boot_slot_marks_slot_a_atomically(self) -> None:
        lba = 4096
        total_lbas = 128
        ent_lbas = 4
        entries = bytearray(ent_lbas * lba)
        # Entry 1: boot_a (active bit 50 set, byte 6 = 0x3F before mark)
        attr_a = 0x3F << 48
        struct.pack_into(
            "<16s16sQQQ72s",
            entries,
            0,
            uuid.UUID(int=10).bytes_le,
            uuid.UUID(int=11).bytes_le,
            6,
            37,
            attr_a,
            "boot_a".encode("utf-16-le").ljust(72, b"\x00"),
        )
        # Entry 2: boot_b (inactive)
        struct.pack_into(
            "<16s16sQQQ72s",
            entries,
            128,
            uuid.UUID(int=10).bytes_le,
            uuid.UUID(int=12).bytes_le,
            38,
            69,
            0,
            "boot_b".encode("utf-16-le").ljust(72, b"\x00"),
        )
        ecrc = zlib.crc32(entries[: 128 * 128]) & 0xFFFFFFFF

        def _mk_hdr(my_lba: int, other: int, ent_start: int) -> bytes:
            sec = bytearray(lba)
            h = bytearray(
                struct.pack(
                    "<8sIIIIQQQQ16sQIII",
                    b"EFI PART",
                    0x00010000,
                    92,
                    0,
                    0,
                    my_lba,
                    other,
                    6,
                    total_lbas - 6,
                    uuid.UUID(int=99).bytes_le,
                    ent_start,
                    128,
                    128,
                    ecrc,
                )
            )
            struct.pack_into("<I", h, 16, zlib.crc32(h) & 0xFFFFFFFF)
            sec[:92] = h
            return bytes(sec)

        disk_buf = bytearray(total_lbas * lba)
        disk_buf[1 * lba : 2 * lba] = _mk_hdr(1, total_lbas - 1, 2)
        disk_buf[2 * lba : 6 * lba] = entries
        disk_buf[(total_lbas - 5) * lba : (total_lbas - 1) * lba] = entries
        disk_buf[(total_lbas - 1) * lba : total_lbas * lba] = _mk_hdr(total_lbas - 1, 1, total_lbas - 5)

        with tempfile.TemporaryDirectory() as tmp:
            img_p = Path(tmp) / "lun4.img"
            img_p.write_bytes(disk_buf)
            saved_copies = []
            with closing(boot_slot.BlockDisk(img_p, lba, direct=False)) as disk:
                changed = boot_slot.mark_boot_a(disk, (1, 6, 37), keep_cb=saved_copies.append)
                self.assertTrue(changed)
                self.assertEqual(len(saved_copies), 1)
                # Second call is idempotent (already 0x7F).
                self.assertFalse(boot_slot.mark_boot_a(disk, (1, 6, 37)))


class TestDbrdiskParity(unittest.TestCase):
    def test_pack_unpack_and_seed_info_parity_below_and_above_2gib(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            # 1. Small disk (<= 2 GiB -> full SHA-256 identity)
            raw_small = tdir / "small.raw"
            seed_small = tdir / "small.seed"
            unpacked_small = tdir / "small.unpacked"
            with raw_small.open("wb") as f:
                f.truncate(16 * 4096)
                f.seek(0)
                f.write(b"APFS_HDR" * 512)
                f.seek(10 * 4096)
                f.write(b"USER_PLIST" + bytes(4086))

            meta = dbrdisk.pack_from_raw_file(raw_small, seed_small)
            repo_meta = persist_common.seed_info(seed_small)
            self.assertEqual(meta, repo_meta)

            dbrdisk.unpack_to_sparse_file(seed_small, unpacked_small)
            self.assertEqual(raw_small.read_bytes(), unpacked_small.read_bytes())

            # 2. Large logical disk (> 2 GiB -> SHNGSEED2 page identity) synthesized directly in memory
            logical_large = 3 * (1 << 30)
            p0 = b"NXSB" + bytes(4092)
            p99 = b"ALICE_ADMIN" + bytes(4096 - 11)
            large_seed_blob = (
                struct.pack("<8sIIQQ", b"DBRDISK1", 1, 4096, logical_large, 2)
                + struct.pack("<QQQQ", 0, 4096, 99 * 4096, 4096)
                + p0
                + p99
            )
            large_seed_path = tdir / "large.seed"
            large_seed_path.write_bytes(large_seed_blob)
            self.assertEqual(dbrdisk.inspect_seed(large_seed_path), persist_common.seed_info(large_seed_path))

            # 3. resize_seed_logical aligns store_blocks with layout_planner's data_store_lba (e.g. 306 GiB = 80,216,064 pages)
            resized_306g = dbrdisk.resize_seed_logical(large_seed_blob, 80216064 * 4096)
            info_306g = dbrdisk.inspect_seed(resized_306g)
            self.assertEqual(info_306g["pages"], 80216064)
            self.assertEqual(info_306g["store_blocks"], 80218513)
            self.assertEqual(124551935 + 1 - 262144 - info_306g["store_blocks"], 44071279)


class TestEndToEndOfflineBundleAndTouchSetupServer(unittest.TestCase):
    rsa_key = None

    @classmethod
    def setUpClass(cls) -> None:
        cls.rsa_key = avb_seal.generate_rsa4096_key()

    def _create_mock_bundle(self, base: Path) -> tuple[Path, bytes]:
        inputs = base / "maintainer-inputs"
        inputs.mkdir(parents=True)

        dirty_adt = inputs / "piano.adt"
        dirty_adt.write_bytes(_build_synthetic_piano_adt(unsanitized=True))

        kc_os4 = inputs / "kc-os4.macho"
        kc_os4.write_bytes(b"\xcf\xfa\xed\xfe" + b"PIANO_KC_OS4_PAYLOAD" * 256)
        kc_os3 = inputs / "kc-os3.macho"
        kc_os3.write_bytes(b"\xcf\xfa\xed\xfe" + b"PIANO_KC_OS3_PAYLOAD" * 256)

        trust = inputs / "kernel.macho.trustcache"
        trust.write_bytes(b"TRUSTCACHE_V1" * 64)

        raw_seed = inputs / "seed.raw"
        with raw_seed.open("wb") as f:
            f.truncate(32 * 4096)
            f.seek(0)
            f.write(b"TEMPLATE_APFS_SEED" + bytes(4096 - 18))
        seed = inputs / "scratch-data.img"
        dbrdisk.pack_from_raw_file(raw_seed, seed)

        uefi_boot = inputs / "boot-piano-uefi.img"
        uefi_boot.write_bytes(_build_v4_boot_img(_build_arm64_linux_kernel(73728, append_fdt=True), b""))

        selector = inputs / "selector.bin"
        selector.write_bytes(_build_synthetic_selector_bin())

        root_img = inputs / "root.img"
        root_payload = b"SHNGROOT" + (b"MACOS_27_3_SYSTEM_BLOCK_" * 1024)
        root_payload += bytes((-len(root_payload)) % 4096) + bytes(2 * (1 << 20))
        root_img.write_bytes(root_payload)

        # Build piano-installer.img + esp-installer/ offline
        base_ram_boot = inputs / "boot-ram-maint.img"
        with tempfile.TemporaryDirectory() as btmp:
            kp = Path(btmp) / "k"
            rp = Path(btmp) / "r"
            dp = Path(btmp) / "d"
            kp.write_bytes(_build_arm64_linux_kernel(8192))
            rp.write_bytes(installer_img_builder.build_newc_cpio([("bin/sh", b"stub", 0o755)]))
            dp.write_bytes(_build_minimal_fdt())
            subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "tooling/bootimg/mkbootimg.py"),
                    *installer_img_builder.V2_ARGS,
                    "--kernel",
                    str(kp),
                    "--ramdisk",
                    str(rp),
                    "--dtb",
                    str(dp),
                    "--output",
                    str(base_ram_boot),
                ],
                check=True,
            )

        inst_build_out = base / "inst-build"
        fake_ui_elf = inputs / "piano-installer-ui"
        fake_ui_elf.write_bytes(b"\x7fELF" + b"FAKE_AARCH64_LVGL_UI" * 16)
        installer_img_builder.build_installer_images(
            inst_build_out,
            base_bootimg=base_ram_boot,
            ui_bin_path=fake_ui_elf,
        )

        bundle_dir = base / "piano-offline-bundle"
        bundle.pack_bundle(
            bundle_dir,
            adt_path=dirty_adt,
            trust_path=trust,
            seed_path=seed,
            uefi_boot_path=uefi_boot,
            selector_path=selector,
            kc_os3_path=kc_os3,
            kc_os4_path=kc_os4,
            root_img_path=root_img,
            installer_img_path=inst_build_out / "piano-installer.img",
            esp_installer_dir=inst_build_out / "esp-installer",
            version="0.7.4",
        )

        stock_unsigned = _build_v4_boot_img(_build_arm64_linux_kernel(8192), b"STOCK_INITRD")
        stock_boot_a = avb_seal.seal_boot_image(
            stock_unsigned,
            partition_name="boot",
            partition_size=avb_seal.BOOT_PARTITION_BYTES,
            rollback_index=1735689600,
            props={
                "com.android.build.boot.os_version": "17.0.0",
                "com.android.build.boot.security_patch": "2026-03-01",
                "com.android.build.boot.fingerprint": "Xiaomi/piano/OS4.0.5",
            },
            private_key=self.rsa_key,
        )
        return bundle_dir, stock_boot_a

    def _create_mock_tablet_fs(self, root: Path, stock_boot_a: bytes) -> None:
        (root / "proc").mkdir(parents=True)
        (root / "proc/meminfo").write_text("MemTotal:       16384000 kB\n", encoding="utf-8")
        (root / "proc/cmdline").write_text("androidboot.serialno=PIANOTEST9988\n", encoding="utf-8")
        (root / "sys/class/power_supply/battery").mkdir(parents=True)
        (root / "sys/class/power_supply/battery/capacity").write_text("88\n", encoding="utf-8")
        (root / "sys/class/power_supply/battery/status").write_text("Charging\n", encoding="utf-8")

        pri, bak, _ = _build_synthetic_stock_gpt_disk(total_gib=256)
        (root / "dev").mkdir(parents=True)
        sda = root / "dev/sda"
        with sda.open("wb") as f:
            f.truncate(256 * (1 << 30))
            f.seek(0)
            f.write(pri)
            f.seek(256 * (1 << 30) - len(bak))
            f.write(bak)

        # Create partition nodes for misc, userdata, macos_esp, macos, and LUN 4 sde / sde1 (boot_a).
        for name in ("sda1", "sda2", "sda3", "sda4", "sda5", "sde"):
            (root / "dev" / name).write_bytes(bytes(4096))
        (root / "dev/sde1").write_bytes(stock_boot_a)

        sys_blk = root / "sys/class/block"
        for disk_name, total_bytes in (("sda", 256 * (1 << 30)), ("sde", 512 * (1 << 20))):
            dnode = sys_blk / disk_name
            (dnode / "queue").mkdir(parents=True)
            (dnode / "uevent").write_text(f"DEVNAME={disk_name}\nDEVTYPE=disk\n", encoding="utf-8")
            (dnode / "queue/logical_block_size").write_text("4096\n", encoding="utf-8")
            (dnode / "size").write_text(f"{total_bytes // 512}\n", encoding="utf-8")

        part_defs = [
            ("sda1", "misc", 1),
            ("sda2", "super", 2),
            ("sda3", "userdata", 3),
            ("sda4", "macos_esp", 4),
            ("sda5", "macos", 5),
            ("sde1", "boot_a", 1),
        ]
        for devname, partname, partn in part_defs:
            pnode = sys_blk / devname
            pnode.mkdir(parents=True)
            (pnode / "uevent").write_text(
                f"DEVNAME={devname}\nDEVTYPE=partition\nPARTNAME={partname}\nPARTN={partn}\n",
                encoding="utf-8",
            )

    def test_full_lifecycle_pack_ram_dryrun_touch_install_update_and_restore(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            bundle_dir, stock_boot_a = self._create_mock_bundle(base)

            # 1. Test offline `pack_personal_ram_image` synthesis & Gate 6A validation.
            personal_ram = base / "boot-piano-macos-personal.img"
            ram_report = installer_core.pack_personal_ram_image(
                bundle_dir,
                personal_ram,
                mem_total_kb=16 * 1024 * 1024,
                bt_address="02:11:22:33:44:66",  # privacy-scan: ok
            )
            self.assertTrue(personal_ram.is_file())
            self.assertEqual(ram_report["ram_tier"], "16g")
            self.assertNotIn("piano-gpu-pt-2m=1", ram_report["boot_args_line"])
            self.assertIn("27.3 required properties present", ram_report["gate6a"])

            # 2. Create mock tablet filesystem & verify dry-run writes 0 bytes.
            tab_root = base / "mock-tablet"
            self._create_mock_tablet_fs(tab_root, stock_boot_a)
            os.environ["PIANO_PROBE_ROOT"] = str(tab_root)
            try:
                custom_accounts_applied: list[dict] = []

                def _mock_seed_customizer(seed_in: Path, seed_out: Path, recipe_doc: dict) -> None:
                    custom_accounts_applied.append(dict(recipe_doc))
                    # Write updated marker page into DBRDISK1 seed so seed identity reflects customization.
                    raw_tmp = base / "seed-custom.raw"
                    dbrdisk.unpack_to_sparse_file(seed_in, raw_tmp)
                    with raw_tmp.open("r+b") as f:
                        f.seek(4096)
                        f.write(json.dumps(recipe_doc).encode("utf-8").ljust(4096, b"\x00"))
                    dbrdisk.pack_from_raw_file(raw_tmp, seed_out)

                backend = installer_core.LocalTabletBackend(
                    root=tab_root,
                    default_bundle=bundle_dir,
                    work_dir=base / "work",
                    seed_customizer=_mock_seed_customizer,
                    mark_slot_fn=lambda _esp: True,
                )

                with (tab_root / "dev/sda").open("rb") as f_sda:
                    sda_head_before = f_sda.read(65536)
                dry_res = installer_core.execute_transaction(
                    backend.shell,
                    mode="install",
                    bundle_dir=bundle_dir,
                    work_dir=base / "work-dry",
                    layout="android-macos",
                    dry_run=True,
                )
                self.assertTrue(dry_res["dry_run"])
                with (tab_root / "dev/sda").open("rb") as f_sda:
                    self.assertEqual(f_sda.read(65536), sda_head_before)
                self.assertEqual((tab_root / "dev/sde1").read_bytes(), stock_boot_a)

                # 3. Walk the LVGL Touch UI SetupServer end-to-end in offline mode!
                ui_messages: list[dict] = []
                server = setup_server_mod.SetupServer(
                    lambda line: ui_messages.append(json.loads(line)),
                    backend=backend,
                    offline_bundle=bundle_dir,
                )
                server.start()
                self.assertEqual(ui_messages[-1]["screen"], "welcome")
                self.assertEqual(ui_messages[-1]["modes"], ["install"])

                server.handle({"action": "mode", "value": "install"})
                self.assertEqual(ui_messages[-1]["screen"], "layouts")

                server.handle({"action": "layout", "id": "android-macos", "region": "zh_CN"})
                self.assertEqual(ui_messages[-1]["screen"], "account")
                self.assertTrue(ui_messages[-1]["auto_login"])

                # Bad username triggers inline validation error on account screen.
                server.handle(
                    {
                        "action": "account",
                        "user": "RootBad",
                        "password": "changeme",
                        "confirm": "changeme",
                        "auto_login": False,
                    }
                )
                self.assertEqual(ui_messages[-1]["screen"], "account")
                self.assertEqual(ui_messages[-1]["error"], "user")
                self.assertFalse(ui_messages[-1]["auto_login"])

                # Valid custom account jumps STRAIGHT to `confirm` (skipping Wi-Fi in offline bundle mode!).
                server.handle(
                    {
                        "action": "account",
                        "user": "alice",
                        "password": "changeme",
                        "confirm": "changeme",
                        "auto_login": True,
                    }
                )
                self.assertEqual(ui_messages[-1]["screen"], "confirm")
                self.assertEqual(ui_messages[-1]["minutes"], 6)

                server.handle({"action": "confirm"})
                assert server.worker is not None
                server.worker.join(timeout=30.0)
                self.assertFalse(server.worker.is_alive())
                self.assertEqual(ui_messages[-1]["screen"], "done", f"messages: {ui_messages[-3:]}")
                self.assertFalse(ui_messages[-1]["unmarked"])

                # Verify custom account was applied with auto_login=True!
                self.assertEqual(len(custom_accounts_applied), 1)
                self.assertEqual(custom_accounts_applied[0]["user"], "alice")
                self.assertTrue(custom_accounts_applied[0]["auto_login"])

                # Verify written ESP FAT32 multi-OS menu, Gate 6A ADT, backups, and Stage 0 boot_a!
                esp_raw = (tab_root / "dev/sda4").read_bytes()
                esp_parsed = persist_common.fat32_read(esp_raw)
                self.assertEqual(esp_parsed["problems"], [])
                esp_files = esp_parsed["files"]
                toml_str = esp_files["EFI/UniXNU/unixnu.toml"].decode("utf-8")
                self.assertIn('id = "macos"', toml_str)
                self.assertIn('title = "HyperOS"', toml_str)
                self.assertIn('title = "Install and update"', toml_str)
                self.assertIn('id = "fastboot"', toml_str)
                self.assertNotIn('action = "fastboot"', toml_str)
                self.assertNotIn("args_file", toml_str)
                self.assertNotIn("boot_splash", toml_str)

                esp_adt = esp_files["EFI/UniXNU/Payloads/kernel.macho.adt"]
                ok6a, _ = adt_personalize.verify_gate6a(esp_adt)
                self.assertTrue(ok6a)
                esp_tail = " ".join(
                    v[2].rstrip(b"\x00").decode("ascii")
                    for v in boot_args.tail_props(boot_args.chosen(boot_args.load(esp_adt))).values()
                )
                self.assertIn("piano-gpu-pt-2m=0", esp_tail)
                self.assertNotIn("piano-gpu-pt-2m=1", esp_tail)
                inst_meta = json.loads(esp_files[installer_core.INSTALLED_JSON_ESP])
                self.assertEqual(inst_meta["layout"], "android-macos")
                env_first = esp_files[installer_core.MACHINE_ENV_ESP]
                self.assertIsNotNone(env_first)

                written_boot_a = (tab_root / "dev/sde1").read_bytes()
                ok_boot, boot_errs = avb_seal.verify_signed_selector_boot(written_boot_a, stock_boot_a)
                self.assertTrue(ok_boot, boot_errs)

                # 4. Run lossless `update` (even from a clean work_dir so stock_boot_a backup is read from ESP!)
                up_res = installer_core.execute_transaction(
                    backend.shell,
                    mode="update",
                    bundle_dir=bundle_dir,
                    work_dir=base / "work-update-fresh",
                    mark_slot_fn=lambda _esp: True,
                )
                self.assertEqual(up_res["mode"], "update")
                esp_after_up = persist_common.fat32_read((tab_root / "dev/sda4").read_bytes())
                self.assertEqual(esp_after_up["problems"], [])
                self.assertEqual(esp_after_up["files"][installer_core.MACHINE_ENV_ESP], env_first)
                self.assertIn("EFI/UniXNU/Payloads/previous/kernel.macho", esp_after_up["files"])
                toml_after_up = esp_after_up["files"]["EFI/UniXNU/unixnu.toml"].decode("utf-8")
                self.assertIn('id = "macos-prev"', toml_after_up)

                # 5. Run `restore-android` and verify stock boot_a + single expanded userdata GPT!
                rst_res = installer_core.execute_transaction(
                    backend.shell,
                    mode="restore-android",
                    bundle_dir=None,
                    work_dir=base / "work",
                    mark_slot_fn=lambda _esp: True,
                )
                self.assertEqual(rst_res["mode"], "restore-android")
                self.assertEqual((tab_root / "dev/sde1").read_bytes(), stock_boot_a)
                with (tab_root / "dev/sda").open("rb") as f_sda:
                    restored_head = f_sda.read(65536)
                restored_gpt = layout_planner.gpt_layout.parse_gpt_bytes(
                    restored_head,
                    lba_bytes=4096,
                )
                restored_names = [p["name"] for p in restored_gpt["partitions"]]
                self.assertEqual(restored_names, ["misc", "super", "userdata"])
            finally:
                os.environ.pop("PIANO_PROBE_ROOT", None)


if __name__ == "__main__":
    unittest.main()
