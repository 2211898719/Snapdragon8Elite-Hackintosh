#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline builder for ``piano-installer.img`` and ESP ``EFI/piano-installer/*`` payloads.

Zero network access: overlays the Piano LVGL touch UI (`piano-installer-ui`), `/init`,
`piano-setup-server.py`, `tooling/offline/*.py`, and optional `apfs.ko` onto an existing local
Xiaomi Pad 8 Pro mainline Linux RAM image (such as `boot-ram-maintenance.img`) or explicit
`Image` + `initramfs` + `piano.dtb` inputs using a pure-Python SVR4 `newc` cpio generator and
the tracked `tooling/bootimg/mkbootimg.py`.
"""
from __future__ import annotations

import gzip
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

DEVICE = Path(__file__).resolve().parents[2]
MKBOOTIMG = DEVICE / "tooling/bootimg/mkbootimg.py"
V2_ARGS = [
    "--header_version",
    "2",
    "--pagesize",
    "4096",
    "--base",
    "0",
    "--kernel_offset",
    "0x00008000",
    "--ramdisk_offset",
    "0x01000000",
    "--tags_offset",
    "0x00000100",
    "--dtb_offset",
    "0x01f00000",
]
DEFAULT_CMDLINE = "console=ttyMSM0,115200n8 earlycon quiet loglevel=3 piano.installer=1"

REPO_OVERLAY_FILES = (
    ("boot/installer/piano-setup-server.py", "opt/piano/boot/installer/piano-setup-server.py", 0o755),
    ("tooling/offline/__init__.py", "opt/piano/tooling/offline/__init__.py", 0o644),
    ("tooling/offline/account_settings.py", "opt/piano/tooling/offline/account_settings.py", 0o644),
    ("tooling/offline/adt_personalize.py", "opt/piano/tooling/offline/adt_personalize.py", 0o644),
    ("tooling/offline/avb_seal.py", "opt/piano/tooling/offline/avb_seal.py", 0o644),
    ("tooling/offline/boot_slot.py", "opt/piano/tooling/offline/boot_slot.py", 0o644),
    ("tooling/offline/bundle.py", "opt/piano/tooling/offline/bundle.py", 0o644),
    ("tooling/offline/dbrdisk.py", "opt/piano/tooling/offline/dbrdisk.py", 0o644),
    ("tooling/offline/fat32_image.py", "opt/piano/tooling/offline/fat32_image.py", 0o644),
    ("tooling/offline/installer_core.py", "opt/piano/tooling/offline/installer_core.py", 0o644),
    ("tooling/offline/layout_planner.py", "opt/piano/tooling/offline/layout_planner.py", 0o644),
    ("tooling/offline/menu_config.py", "opt/piano/tooling/offline/menu_config.py", 0o644),
    ("tooling/offline/transport.py", "opt/piano/tooling/offline/transport.py", 0o644),
    ("tooling/adt/boot_args.py", "opt/piano/tooling/adt/boot_args.py", 0o644),
    ("tooling/adt/nvv3.py", "opt/piano/tooling/adt/nvv3.py", 0o644),
    ("tooling/adt/adt_extra_ram.py", "opt/piano/tooling/adt/adt_extra_ram.py", 0o644),
    ("tooling/bootimg/mkbootimg.py", "opt/piano/tooling/bootimg/mkbootimg.py", 0o755),
    ("tooling/linux/gpt-layout.py", "opt/piano/tooling/linux/gpt-layout.py", 0o644),
    ("tooling/switch/pack-selector.py", "opt/piano/tooling/switch/pack-selector.py", 0o644),
    ("configs/profiles/piano-120hz-v2.toml", "opt/piano/configs/profiles/piano-120hz-v2.toml", 0o644),
)


def _align4(n: int) -> int:
    return (-n) & 3


def build_newc_cpio(entries: list[tuple[str, bytes, int]]) -> bytes:
    """Create a deterministic SVR4 `newc` (`070701`) cpio archive in memory (zero host `cpio` dependency)."""
    out = bytearray()
    ino = 300000
    seen_dirs: set[str] = set()

    def _emit(name: str, body: bytes, mode: int, nlink: int = 1) -> None:
        nonlocal ino
        ino += 1
        name_b = name.encode("utf-8") + b"\x00"
        hdr = (
            f"070701"
            f"{ino:08X}"
            f"{mode:08X}"
            f"{0:08X}"
            f"{0:08X}"
            f"{nlink:08X}"
            f"{1735689600:08X}"
            f"{len(body):08X}"
            f"{0:08X}"
            f"{0:08X}"
            f"{0:08X}"
            f"{0:08X}"
            f"{len(name_b):08X}"
            f"{0:08X}"
        ).encode("ascii")
        out.extend(hdr)
        out.extend(name_b)
        out.extend(bytes(_align4(len(hdr) + len(name_b))))
        out.extend(body)
        out.extend(bytes(_align4(len(body))))

    for raw_path, body, perm in entries:
        clean = raw_path.strip("/")
        if not clean:
            continue
        parts = clean.split("/")
        for idx in range(1, len(parts)):
            d = "/".join(parts[:idx])
            if d not in seen_dirs:
                seen_dirs.add(d)
                _emit(d, b"", 0o040755, nlink=2)
        full_mode = perm if (perm & 0o170000) else (0o100000 | (perm & 0o7777))
        _emit(clean, body, full_mode, nlink=1)

    # CPIO trailer
    trailer_name = b"TRAILER!!!\x00"
    hdr = ("070701" + "00000000" * 11 + f"{len(trailer_name):08X}" + "00000000").encode("ascii")
    out.extend(hdr)
    out.extend(trailer_name)
    out.extend(bytes(_align4(len(hdr) + len(trailer_name))))
    # Pad archive to 512-byte boundary for Linux initramfs concatenation decoder.
    rem = (-len(out)) % 512
    if rem:
        out.extend(bytes(rem))
    return bytes(out)


def unpack_android_bootimg(blob: bytes) -> dict:
    """Unpack an AOSP v2, v3, or v4 `ANDROID!` boot image into kernel, ramdisk, dtb, and cmdline."""
    if len(blob) < 4096 or blob[:8] != b"ANDROID!":
        raise ValueError("not an ANDROID! boot image")
    hdr_ver_v3 = struct.unpack_from("<I", blob, 40)[0]
    if hdr_ver_v3 in (3, 4) and struct.unpack_from("<I", blob, 20)[0] in (1580, 1584):
        k_sz, r_sz, _, _ = struct.unpack_from("<4I", blob, 8)
        cmdline = blob[44 : 44 + 1536].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        page = 4096
        k_off = page
        r_off = k_off + ((k_sz + page - 1) // page) * page
        return {
            "header_version": hdr_ver_v3,
            "page_size": page,
            "kernel": blob[k_off : k_off + k_sz],
            "ramdisk": blob[r_off : r_off + r_sz],
            "dtb": b"",
            "cmdline": cmdline,
        }

    # Header v0 / v1 / v2
    k_sz, _, r_sz, _, s_sz, _, _, page, hdr_ver = struct.unpack_from("<9I", blob, 8)
    if page not in (2048, 4096, 8192, 16384):
        raise ValueError(f"unsupported boot.img page size {page}")
    cmdline_lo = blob[64 : 64 + 512].split(b"\x00", 1)[0]
    cmdline_hi = blob[576 + 32 : 576 + 32 + 1024].split(b"\x00", 1)[0]
    cmdline = (cmdline_lo + cmdline_hi).decode("utf-8", errors="replace")

    def _pages(n: int) -> int:
        return (n + page - 1) // page

    k_off = page
    r_off = k_off + _pages(k_sz) * page
    s_off = r_off + _pages(r_sz) * page
    rec_sz = 0
    if hdr_ver >= 1:
        rec_sz = struct.unpack_from("<I", blob, 1632)[0]
    dtb_off = s_off + _pages(s_sz) * page + _pages(rec_sz) * page
    dtb_bytes = b""
    if hdr_ver >= 2 and len(blob) >= 1652:
        dtb_sz = struct.unpack_from("<I", blob, 1648)[0]
        dtb_bytes = blob[dtb_off : dtb_off + dtb_sz]

    return {
        "header_version": hdr_ver,
        "page_size": page,
        "kernel": blob[k_off : k_off + k_sz],
        "ramdisk": blob[r_off : r_off + r_sz],
        "dtb": dtb_bytes,
        "cmdline": cmdline,
    }


def build_installer_images(
    out_dir: Path,
    *,
    base_bootimg: Path | None = None,
    kernel_path: Path | None = None,
    initramfs_path: Path | None = None,
    dtb_path: Path | None = None,
    ui_bin_path: Path | None = None,
    apfs_ko_path: Path | None = None,
    extra_bins: list[Path] | tuple[Path, ...] = (),
    cmdline: str | None = None,
    version: str = "0.7.4",
    macos_build: str = "27.3 (26C5035r)",
    repo_root: Path = DEVICE,
) -> dict:
    """Build ``piano-installer.img`` + ``esp-installer/{Image,initramfs.img,piano.dtb,cmdline}`` offline."""
    if base_bootimg is not None:
        unpacked = unpack_android_bootimg(Path(base_bootimg).read_bytes())
        kernel_bytes = unpacked["kernel"]
        base_ramdisk = unpacked["ramdisk"]
        dtb_bytes = Path(dtb_path).read_bytes() if dtb_path else unpacked["dtb"]
        base_cmdline = unpacked["cmdline"]
    else:
        if not (kernel_path and initramfs_path and dtb_path):
            raise ValueError("pass either --from-bootimg or all of --kernel, --initramfs, and --dtb")
        kernel_bytes = Path(kernel_path).read_bytes()
        base_ramdisk = Path(initramfs_path).read_bytes()
        dtb_bytes = Path(dtb_path).read_bytes()
        base_cmdline = ""

    if not kernel_bytes:
        raise ValueError("Linux kernel Image is empty")
    if not dtb_bytes:
        raise ValueError("Device tree blob (piano.dtb) is empty; pass --dtb explicitly if base boot.img has none")

    final_cmdline = cmdline if cmdline is not None else (base_cmdline.strip() or DEFAULT_CMDLINE)
    if "piano.installer=" not in final_cmdline:
        final_cmdline = (final_cmdline + " piano.installer=1").strip()

    overlay_entries: list[tuple[str, bytes, int]] = [
        ("init", (repo_root / "boot/installer/init").read_bytes(), 0o755),
    ]
    for src_rel, dst_rel, mode in REPO_OVERLAY_FILES:
        src = repo_root / src_rel
        if src.is_file():
            overlay_entries.append((dst_rel, src.read_bytes(), mode))

    release_doc = json.dumps({"version": version, "macos": macos_build}, indent=2).encode("utf-8") + b"\n"
    overlay_entries.append(("opt/piano/release.json", release_doc, 0o644))

    if ui_bin_path is not None:
        ui_bytes = Path(ui_bin_path).read_bytes()
        if ui_bytes[:4] != b"\x7fELF":
            raise ValueError(f"{ui_bin_path}: expected Linux aarch64 ELF binary for piano-installer-ui")
        overlay_entries.append(("bin/piano-installer-ui", ui_bytes, 0o755))

    if apfs_ko_path is not None:
        overlay_entries.append(("lib/modules/piano/apfs.ko", Path(apfs_ko_path).read_bytes(), 0o644))

    for extra in extra_bins:
        ep = Path(extra)
        overlay_entries.append((f"usr/local/bin/{ep.name}", ep.read_bytes(), 0o755))

    cpio_raw = build_newc_cpio(overlay_entries)
    cpio_gz = gzip.compress(cpio_raw, compresslevel=6, mtime=0)
    # Pad base ramdisk to 4-byte boundary if uncompressed cpio, or append directly if compressed archive.
    pad = bytes((-len(base_ramdisk)) % 4) if base_ramdisk[:6] == b"070701" else b""
    combined_ramdisk = base_ramdisk + pad + cpio_gz

    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    esp_dir = out_dir / "esp-installer"
    esp_dir.mkdir(parents=True, exist_ok=True)

    (esp_dir / "Image").write_bytes(kernel_bytes)
    (esp_dir / "initramfs.img").write_bytes(combined_ramdisk)
    (esp_dir / "piano.dtb").write_bytes(dtb_bytes)
    (esp_dir / "cmdline").write_text(final_cmdline + "\n", encoding="utf-8")

    installer_img = out_dir / "piano-installer.img"
    with tempfile.TemporaryDirectory(prefix="piano-inst-img-") as tmp:
        tdir = Path(tmp)
        k_tmp = tdir / "kernel"
        r_tmp = tdir / "ramdisk"
        d_tmp = tdir / "dtb"
        k_tmp.write_bytes(kernel_bytes)
        r_tmp.write_bytes(combined_ramdisk)
        d_tmp.write_bytes(dtb_bytes)
        subprocess.run(
            [
                sys.executable,
                str(MKBOOTIMG),
                *V2_ARGS,
                "--cmdline",
                final_cmdline,
                "--kernel",
                str(k_tmp),
                "--ramdisk",
                str(r_tmp),
                "--dtb",
                str(d_tmp),
                "--output",
                str(installer_img),
            ],
            check=True,
        )

    img_bytes = installer_img.read_bytes()
    return {
        "installer_img": str(installer_img),
        "installer_bytes": len(img_bytes),
        "installer_sha256": hashlib.sha256(img_bytes).hexdigest(),
        "esp_installer_dir": str(esp_dir),
        "has_touch_ui": ui_bin_path is not None,
        "has_apfs_ko": apfs_ko_path is not None,
        "cmdline": final_cmdline,
    }
