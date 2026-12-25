#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Universal offline bundle packager and verifier for Xiaomi Pad 8 Pro (piano).

One offline bundle supports all Xiaomi Pad 8 Pro hardware variants (256 GB / 512 GB / 1 TB UFS,
8 / 12 / 16 / 24 GB RAM, BOE & CSOT panels, HyperOS OS3 & OS4) because:
1. ``root.img`` is a fixed-size read-only ``SHNGROOT`` image; persistent Data uses ``PersistOverlay``
   dynamically sized at install time via ``layout_planner.py``.
2. ``adt-template.bin`` is automatically sanitized of all maintainer device serials, MACs, UDIDs,
   Bluetooth addresses, and NVV3 NVRAM banks on export, then personalized per target tablet during install.
3. The bundle embeds the self-contained pure-Python ``piano-install`` runtime and Windows/macOS/Linux
   double-click launchers so end users do not need a compiler, toolchain, or Git checkout.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time

DEVICE = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import adt_personalize  # noqa: E402
import avb_seal  # noqa: E402
import dbrdisk  # noqa: E402

SCHEMA_VERSION = 1
STREAM_CHUNK = 4 << 20
SHNGROOT_MAGIC = b"SHNGROOT"

# Self-contained pure-Python runtime files copied into every standalone offline bundle.
EMBEDDED_RUNTIME_FILES = (
    "tools/piano-install",
    "tooling/offline/__init__.py",
    "tooling/offline/account_settings.py",
    "tooling/offline/adt_personalize.py",
    "tooling/offline/avb_seal.py",
    "tooling/offline/boot_slot.py",
    "tooling/offline/bundle.py",
    "tooling/offline/dbrdisk.py",
    "tooling/offline/fat32_image.py",
    "tooling/offline/installer_core.py",
    "tooling/offline/layout_planner.py",
    "tooling/offline/menu_config.py",
    "tooling/offline/transport.py",
    "tooling/offline/70-piano-macos-installer.rules",
    "tooling/adt/boot_args.py",
    "tooling/adt/nvv3.py",
    "tooling/adt/adt_extra_ram.py",
    "tooling/bootimg/mkbootimg.py",
    "tooling/linux/gpt-layout.py",
    "tooling/switch/pack-selector.py",
    "configs/profiles/piano-120hz-v2.toml",
)

LAUNCHER_FILES = (
    ("tooling/offline/launchers/install_windows.bat", "install_windows.bat", 0o644),
    ("tooling/offline/launchers/install_macos.command", "install_macos.command", 0o755),
    ("tooling/offline/launchers/install_linux.sh", "install_linux.sh", 0o755),
)

ESP_INSTALLER_NAMES = ("Image", "initramfs.img", "piano.dtb", "cmdline")


def sha256_file(path: Path) -> tuple[str, int]:
    """Stream-compute ``(sha256_hex, size_bytes)`` with constant memory footprint."""
    h = hashlib.sha256()
    total = 0
    with Path(path).open("rb") as f:
        while chunk := f.read(STREAM_CHUNK):
            h.update(chunk)
            total += len(chunk)
    return h.hexdigest(), total


def _copy_verified(src: Path, dst: Path, mode: int = 0o644) -> dict:
    dst.parent.mkdir(parents=True, exist_ok=True)
    h_src = hashlib.sha256()
    total = 0
    with Path(src).open("rb") as fin, dst.open("wb") as fout:
        while chunk := fin.read(STREAM_CHUNK):
            h_src.update(chunk)
            fout.write(chunk)
            total += len(chunk)
        fout.flush()
        os.fsync(fout.fileno())
    try:
        os.chmod(dst, mode)
    except OSError:
        pass
    got_sha, got_size = sha256_file(dst)
    if got_sha != h_src.hexdigest() or got_size != total:
        raise RuntimeError(f"read-back verification failed for {dst}")
    return {
        "stored_bytes": total,
        "stored_sha256": got_sha,
        "raw_bytes": total,
        "raw_sha256": got_sha,
        "compression": "none",
    }


def _compress_zstd_verified(src: Path, dst: Path, level: int = 10) -> dict:
    zstd_bin = shutil.which("zstd")
    if not zstd_bin:
        raise RuntimeError("`zstd` CLI not found; omit --compress-root or install zstd")
    raw_sha, raw_bytes = sha256_file(src)
    dst.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([zstd_bin, f"-{level}", "-T0", "-f", "-q", str(src), "-o", str(dst)], check=True)
    stored_sha, stored_bytes = sha256_file(dst)
    return {
        "stored_bytes": stored_bytes,
        "stored_sha256": stored_sha,
        "raw_bytes": raw_bytes,
        "raw_sha256": raw_sha,
        "compression": "zstd",
    }


def _validate_selector(selector_path: Path) -> None:
    blob = Path(selector_path).read_bytes()
    if avb_seal.pack_selector.SEL_TAG not in blob:
        raise ValueError(f"{selector_path} does not carry Stage 0 selector tag {avb_seal.pack_selector.SEL_TAG!r}")


def _validate_uefi_boot(uefi_path: Path) -> dict:
    blob = Path(uefi_path).read_bytes()
    avb = avb_seal.pack_selector.avb_info(blob)
    raw = blob[: avb["original_size"]] if avb else blob
    parsed = avb_seal.pack_selector.read_boot(raw)
    if parsed["ramdisk"]:
        raise ValueError(f"{uefi_path}: Stage 1 UEFI boot image must not contain a ramdisk")
    return {
        "header_version": 4,
        "kernel_bytes": len(parsed["kernel"]),
    }


def _inspect_root_header(root_path: Path, is_zstd: bool) -> dict:
    if is_zstd:
        zstd_bin = shutil.which("zstd")
        if not zstd_bin:
            raise ValueError(f"{root_path} is .zst compressed, and zstd CLI is unavailable to inspect its header")
        proc = subprocess.Popen([zstd_bin, "-dc", str(root_path)], stdout=subprocess.PIPE)
        assert proc.stdout is not None
        head = proc.stdout.read(4096)
        proc.terminate()
        proc.wait()
        proc_wc = subprocess.Popen([zstd_bin, "-dc", str(root_path)], stdout=subprocess.PIPE)
        assert proc_wc.stdout is not None
        h = hashlib.sha256()
        raw_bytes = 0
        while chunk := proc_wc.stdout.read(STREAM_CHUNK):
            h.update(chunk)
            raw_bytes += len(chunk)
        if proc_wc.wait() != 0:
            raise ValueError(f"corrupt zstd archive: {root_path}")
        raw_sha = h.hexdigest()
    else:
        with Path(root_path).open("rb") as f:
            head = f.read(4096)
        raw_sha, raw_bytes = sha256_file(root_path)

    if raw_bytes < (1 << 20) or (raw_bytes % 4096) != 0:
        raise ValueError(f"{root_path}: root image logical size ({raw_bytes}) must be >= 1 MiB and 4 KiB aligned")
    has_shngroot = head[:8] == SHNGROOT_MAGIC
    return {
        "raw_bytes": raw_bytes,
        "raw_sha256": raw_sha,
        "shngroot_header": has_shngroot,
    }


def pack_bundle(
    out_dir: Path,
    *,
    adt_path: Path,
    trust_path: Path,
    seed_path: Path,
    uefi_boot_path: Path,
    selector_path: Path,
    kc_path: Path | None = None,
    kc_os3_path: Path | None = None,
    kc_os4_path: Path | None = None,
    root_img_path: Path | None = None,
    installer_img_path: Path | None = None,
    esp_installer_dir: Path | None = None,
    firmware_dir: Path | None = None,
    profile_path: Path | None = None,
    logo_bmp_path: Path | None = None,
    bin_dir: Path | None = None,
    version: str = "0.7.4",
    macos_build: str = "27.3 (26C5035r)",
    update_only: bool = False,
    compress_root: bool = False,
    embed_runtime: bool = True,
    repo_root: Path = DEVICE,
) -> dict:
    """Assemble and verify an offline installer or update bundle in ``out_dir``."""
    out_dir = Path(out_dir)
    if not update_only and root_img_path is None:
        raise ValueError("full offline bundle requires --root-img (or pass --update-only for a payload update bundle)")
    if kc_path is None and kc_os3_path is None and kc_os4_path is None:
        raise ValueError("at least one kernel collection (--kc, --kc-os3, or --kc-os4) is required")

    # Pre-validate inputs before creating bundle files.
    _validate_selector(selector_path)
    uefi_meta = _validate_uefi_boot(uefi_boot_path)
    seed_meta = dbrdisk.inspect_seed(seed_path)

    raw_adt = Path(adt_path).read_bytes()
    clean_adt = adt_personalize.sanitize_adt(raw_adt)
    leaks = adt_personalize.check_adt_sanitized(clean_adt)
    if leaks:
        raise ValueError("ADT sanitization failed: " + "; ".join(leaks))

    out_dir.mkdir(parents=True, exist_ok=True)
    payloads_dir = out_dir / "payloads"
    payloads_dir.mkdir(parents=True, exist_ok=True)

    artifacts: dict[str, dict] = {}

    # 1. Sanitized ADT template.
    adt_dst = payloads_dir / "adt-template.bin"
    adt_dst.write_bytes(clean_adt)
    adt_sha, adt_len = sha256_file(adt_dst)
    artifacts["adt"] = {
        "path": "payloads/adt-template.bin",
        "stored_bytes": adt_len,
        "stored_sha256": adt_sha,
        "raw_bytes": adt_len,
        "raw_sha256": adt_sha,
        "compression": "none",
        "sanitized": True,
    }

    # 2. Kernel collections (unified and/or OS3 / OS4 specific).
    kc_variants: dict[str, str] = {}
    for role, src, fname in (
        ("kc", kc_path, "kernel.macho"),
        ("kc_os3", kc_os3_path, "kernel-os3.macho"),
        ("kc_os4", kc_os4_path, "kernel-os4.macho"),
    ):
        if src is not None:
            meta = _copy_verified(Path(src), payloads_dir / fname, 0o755)
            meta["path"] = f"payloads/{fname}"
            artifacts[role] = meta
            kc_variants[role] = f"payloads/{fname}"

    # 3. Trust cache, Data seed, UEFI boot image, Stage 0 selector.
    for role, src, fname in (
        ("trust", trust_path, "kernel.macho.trustcache"),
        ("seed", seed_path, "scratch-data.img"),
        ("uefi_boot", uefi_boot_path, "boot-piano-uefi.img"),
        ("selector", selector_path, "selector.bin"),
    ):
        meta = _copy_verified(Path(src), payloads_dir / fname, 0o644)
        meta["path"] = f"payloads/{fname}"
        if role == "seed":
            meta["seed_info"] = seed_meta
        elif role == "uefi_boot":
            meta["uefi_info"] = uefi_meta
        artifacts[role] = meta

    # 4. Optional RAM installer boot.img & ESP menu installer files.
    if installer_img_path is not None:
        meta = _copy_verified(Path(installer_img_path), payloads_dir / "piano-installer.img", 0o644)
        meta["path"] = "payloads/piano-installer.img"
        artifacts["installer_img"] = meta

    esp_inst_files: list[dict] = []
    if esp_installer_dir is not None and Path(esp_installer_dir).is_dir():
        src_esp = Path(esp_installer_dir)
        for name in ESP_INSTALLER_NAMES:
            fp = src_esp / name
            if fp.is_file():
                rel = f"payloads/esp-installer/{name}"
                meta = _copy_verified(fp, out_dir / rel, 0o644)
                meta["path"] = rel
                meta["esp_rel"] = f"EFI/piano-installer/{name}"
                esp_inst_files.append(meta)

    # 5. Root disk image (for full bundle).
    if root_img_path is not None:
        root_src = Path(root_img_path)
        already_zst = root_src.name.endswith(".zst")
        root_info = _inspect_root_header(root_src, is_zstd=already_zst)
        if already_zst:
            meta = _copy_verified(root_src, payloads_dir / "root.img.zst", 0o644)
            meta.update(
                path="payloads/root.img.zst",
                raw_bytes=root_info["raw_bytes"],
                raw_sha256=root_info["raw_sha256"],
                compression="zstd",
                shngroot_header=root_info["shngroot_header"],
            )
        elif compress_root:
            meta = _compress_zstd_verified(root_src, payloads_dir / "root.img.zst")
            meta.update(path="payloads/root.img.zst", shngroot_header=root_info["shngroot_header"])
        else:
            meta = _copy_verified(root_src, payloads_dir / "root.img", 0o644)
            meta.update(path="payloads/root.img", shngroot_header=root_info["shngroot_header"])
        artifacts["root_img"] = meta

    # 6. Optional kext firmware tree (EFI/UniXNU/firmware/*).
    fw_entries: list[dict] = []
    if firmware_dir is not None and Path(firmware_dir).is_dir():
        froot = Path(firmware_dir)
        for fp in sorted(froot.rglob("*")):
            if fp.is_file():
                sub = fp.relative_to(froot).as_posix()
                rel = f"payloads/firmware/{sub}"
                meta = _copy_verified(fp, out_dir / rel, 0o644)
                meta["path"] = rel
                meta["esp_rel"] = f"EFI/UniXNU/firmware/{sub}"
                fw_entries.append(meta)

    # 7. Boot profile & optional splash logo.
    prof_src = Path(profile_path) if profile_path else (repo_root / "configs/profiles/piano-120hz-v2.toml")
    prof_meta = _copy_verified(prof_src, payloads_dir / "profile.toml", 0o644)
    prof_meta["path"] = "payloads/profile.toml"
    artifacts["profile"] = prof_meta

    if logo_bmp_path is not None and Path(logo_bmp_path).is_file():
        logo_meta = _copy_verified(Path(logo_bmp_path), payloads_dir / "logo.bmp", 0o644)
        logo_meta["path"] = "payloads/logo.bmp"
        artifacts["logo_bmp"] = logo_meta

    # 8. Optional bundled platform-tools (`bin/<platform>/fastboot`).
    if bin_dir is not None and Path(bin_dir).is_dir():
        bsrc = Path(bin_dir)
        for fp in sorted(bsrc.rglob("*")):
            if fp.is_file():
                sub = fp.relative_to(bsrc).as_posix()
                mode = 0o755 if os.access(fp, os.X_OK) or fp.suffix.lower() in (".exe", "") else 0o644
                _copy_verified(fp, out_dir / "bin" / sub, mode)

    # 9. Embed self-contained pure-Python installer runtime and double-click launchers.
    if embed_runtime:
        for rel in EMBEDDED_RUNTIME_FILES:
            src = repo_root / rel
            if src.is_file():
                mode = 0o755 if rel.startswith("tools/") else 0o644
                _copy_verified(src, out_dir / "runtime" / rel, mode)
        for src_rel, dst_name, mode in LAUNCHER_FILES:
            src = repo_root / src_rel
            if src.is_file():
                _copy_verified(src, out_dir / dst_name, mode)

    manifest = {
        "schema_version": SCHEMA_VERSION,
        "device": "piano",
        "device_name": "Xiaomi Pad 8 Pro",
        "soc": "SM8750",
        "kind": "update" if update_only else "full",
        "version": version,
        "macos_build": macos_build,
        "created_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "universal_storage_skus": ["256G", "512G", "1T"],
        "universal_ram_skus": ["8G", "12G", "16G", "24G"],
        "kc_variants": kc_variants,
        "artifacts": artifacts,
        "firmware_files": fw_entries,
        "esp_installer_files": esp_inst_files,
    }
    manifest_path = out_dir / "install.json"
    manifest_path.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    verify_bundle(out_dir)
    return manifest


def select_kc_artifact(manifest: dict, hyperos_major: int | None = None) -> dict:
    """Pick the matching kernel collection artifact for HyperOS OS3 / OS4 (or unified fallback)."""
    arts = manifest["artifacts"]
    if hyperos_major == 4 and "kc_os4" in arts:
        return arts["kc_os4"]
    if hyperos_major == 3 and "kc_os3" in arts:
        return arts["kc_os3"]
    for key in ("kc", "kc_os4", "kc_os3"):
        if key in arts:
            return arts[key]
    raise KeyError("no kernel collection entry found in bundle install.json")


def verify_bundle(bundle_dir: Path, *, verify_hashes: bool = True) -> dict:
    """Validate an offline bundle's ``install.json``, SHA-256 digests, sanitized ADT, and privacy hygiene."""
    bundle_dir = Path(bundle_dir)
    manifest_path = bundle_dir / "install.json"
    if not manifest_path.is_file():
        raise FileNotFoundError(f"missing bundle manifest: {manifest_path}")
    raw_text = manifest_path.read_text(encoding="utf-8")
    if re.search(r"/(?:Users|home)/[A-Za-z0-9._-]+", raw_text):
        raise ValueError("install.json contains a host personal home path leak")

    manifest = json.loads(raw_text)
    if manifest.get("schema_version") != SCHEMA_VERSION or manifest.get("device") != "piano":
        raise ValueError(f"unsupported bundle manifest schema or device in {manifest_path}")
    kind = manifest.get("kind")
    if kind not in ("full", "update"):
        raise ValueError(f"invalid bundle kind: {kind!r}")

    arts = manifest.get("artifacts") or {}
    required = ["adt", "trust", "seed", "uefi_boot", "selector", "profile"]
    if kind == "full":
        required.append("root_img")
    for req in required:
        if req not in arts:
            raise ValueError(f"bundle is missing required artifact role: {req}")
    if not any(k in arts for k in ("kc", "kc_os3", "kc_os4")):
        raise ValueError("bundle is missing kernel collection (kc / kc_os3 / kc_os4)")

    all_records = [
        *arts.values(),
        *(manifest.get("firmware_files") or []),
        *(manifest.get("esp_installer_files") or []),
    ]
    for rec in all_records:
        rel = rec["path"]
        fp = bundle_dir / rel
        if not fp.is_file():
            raise FileNotFoundError(f"bundle file missing: {rel}")
        size = fp.stat().st_size
        if size != rec["stored_bytes"]:
            raise ValueError(f"{rel}: size {size} != manifest {rec['stored_bytes']}")
        if verify_hashes:
            got_sha, _ = sha256_file(fp)
            if got_sha != rec["stored_sha256"]:
                raise ValueError(f"{rel}: SHA-256 mismatch (got {got_sha}, expected {rec['stored_sha256']})")

    # Confirm ADT template is sanitized.
    adt_bytes = (bundle_dir / arts["adt"]["path"]).read_bytes()
    leaks = adt_personalize.check_adt_sanitized(adt_bytes)
    if leaks:
        raise ValueError("bundle ADT template failed sanitization check: " + "; ".join(leaks))

    # Confirm seed is valid DBRDISK1.
    dbrdisk.inspect_seed(bundle_dir / arts["seed"]["path"])
    # Confirm selector tag is intact.
    _validate_selector(bundle_dir / arts["selector"]["path"])
    return manifest
