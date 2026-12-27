#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Core offline installation, lossless update, Android restore, and RAM image engine for Xiaomi Pad 8 Pro (piano).

Shared by:
- ``tools/piano-install`` (cross-platform Windows / macOS / Linux host CLI via Fastboot + USB ACM / TCP), and
- ``boot/installer/piano-setup-server.py`` (on-tablet LVGL 3200x2136 touch GUI installer via ``LocalTabletBackend``).

Enforces strict safety invariants:
1. Default CLI mode is dry-run preview (zero writes unless ``--execute`` is passed).
2. Full GPT + stock ``boot_a`` backups are saved before any partition or boot-slot write.
3. Personalized ADTs must pass ``Gate 6A`` (`adt_personalize.verify_gate6a`) in memory before writing.
4. Combined Stage 0 ``boot_a`` images must pass ``avb_seal.verify_signed_selector_boot`` against the tablet's
   own stock ``boot_a`` rollback index & AVB properties before writing, and every partition write is SHA-256 read-back verified.
"""
from __future__ import annotations

from contextlib import closing
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import time

DEVICE = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import account_settings  # noqa: E402
import adt_personalize  # noqa: E402
import avb_seal  # noqa: E402
import boot_slot  # noqa: E402
import bundle  # noqa: E402
import dbrdisk  # noqa: E402
import fat32_image  # noqa: E402
import installer_img_builder  # noqa: E402
import layout_planner  # noqa: E402
import menu_config  # noqa: E402
import transport  # noqa: E402

MKBOOTIMG = DEVICE / "tooling/bootimg/mkbootimg.py"
IMAGE_MAX_BYTES = 250_000_000
GIB = 1 << 30
MIB = 1 << 20
MIN_BATTERY_PERCENT = 30
INSTALLED_JSON_ESP = "EFI/piano-installer/installed.json"
MACHINE_ENV_ESP = "EFI/piano-installer/machine.env"
BACKUP_DIR_ESP = "EFI/piano-installer/backup"
INSTALL_LOG_ESP = "EFI/piano-installer/logs/install.log"


class _NullEvents:
    def step(self, name: str) -> None:
        print(f"==> STEP: {name}", flush=True)

    def transferred(self, name: str, done: int, total: int) -> None:
        pass


def _derive_ecid_from_serial(hw_serial: str) -> int:
    """Derive a stable non-zero 64-bit unique_chip_id from the tablet's SoC/ABL serial number."""
    clean = (hw_serial or "piano-default-unit").strip()
    if re.fullmatch(r"0[xX][0-9a-fA-F]+", clean):
        val = int(clean, 16) & ((1 << 64) - 1)
        if val:
            return val
    if re.fullmatch(r"[0-9]+", clean):
        val = int(clean, 10) & ((1 << 64) - 1)
        if val:
            return val
    digest = hashlib.sha256(b"piano-ecid-v1:" + clean.encode("utf-8")).digest()
    val = struct.unpack_from("<Q", digest, 0)[0]
    return val if val != 0 else 0x8750000000000001


def _detect_hyperos_major(avb_props: dict[str, str]) -> int:
    """Infer HyperOS major version (3 vs 4) from stock boot_a AVB properties."""
    os_ver = avb_props.get("com.android.build.boot.os_version", "")
    fingerprint = avb_props.get("com.android.build.boot.fingerprint", "")
    if "OS4." in fingerprint or os_ver.startswith("17"):
        return 4
    if "OS3." in fingerprint or os_ver.startswith("16"):
        return 3
    return 4


def _extract_uefi_kernel_and_dtb(uefi_boot_bytes: bytes, fallback_dtb: bytes | None = None) -> tuple[bytes, bytes]:
    """Extract ``(kernel_field, dtb_bytes)`` from ``boot-piano-uefi.img``."""
    avb = avb_seal.pack_selector.avb_info(uefi_boot_bytes)
    raw = uefi_boot_bytes[: avb["original_size"]] if avb else uefi_boot_bytes
    unpacked = installer_img_builder.unpack_android_bootimg(raw)
    kernel = unpacked["kernel"]
    dtb = unpacked["dtb"]
    if not dtb:
        # Scan tail of kernel (BootShim + FD + DTB) for FDT magic 0xd00dfeed matching exact tail length.
        fdt_magic = b"\xd0\x0d\xfe\xed"
        pos = 0
        while True:
            idx = kernel.find(fdt_magic, pos)
            if idx < 0:
                break
            if idx + 8 <= len(kernel):
                totalsize = struct.unpack_from(">I", kernel, idx + 4)[0]
                if totalsize >= 64 and idx + totalsize == len(kernel):
                    dtb = kernel[idx:]
                    break
            pos = idx + 4
    if not dtb and fallback_dtb:
        dtb = fallback_dtb
    if not dtb:
        raise ValueError("could not locate FDT (piano-boot.dtb) in boot-piano-uefi.img; supply esp-installer/piano.dtb")
    return kernel, dtb


def pack_personal_ram_image(
    bundle_dir: Path,
    out_image: Path,
    *,
    identity: dict[str, str] | None = None,
    unique_chip_id: int | str = 0x8750000123456789,
    mem_total_kb: int = 16 * 1024 * 1024,
    bt_address: str | None = None,
    hyperos_major: int | None = None,
    data_store_lba: int | None = None,
    data_seed_pages: int | None = None,
    data_persist: int = 0,
    reset_after_seconds: int = 180,
    extra_boot_args: list[str] | tuple[str, ...] = (),
    seed_override: Path | None = None,
) -> dict:
    """Synthesize a Gate-6A-verified personalized ``boot-piano-macos-personal.img`` offline in pure Python."""
    bundle_dir = Path(bundle_dir)
    manifest = bundle.verify_bundle(bundle_dir, verify_hashes=False)
    arts = manifest["artifacts"]

    ident = dict(identity) if identity else adt_personalize.generate_identity()
    ram_tier, ram_window = adt_personalize.ram_window_for_kb(mem_total_kb, adopted=True)

    extra = list(extra_boot_args)
    if mem_total_kb <= 18 * 1024 * 1024 and not any(t.startswith("piano-gpu-pt-2m=") for t in extra):
        extra.append("piano-gpu-pt-2m=0")
    if reset_after_seconds > 0:
        extra.extend((f"piano-reset-after={int(reset_after_seconds)}", "piano-reset-to=bootloader"))

    profile_path = bundle_dir / arts["profile"]["path"]
    tokens = menu_config.build_macos_boot_args(
        profile_path,
        root_part="macos",
        data_store_lba=data_store_lba,
        data_persist=data_persist,
        extra_args=extra,
    )

    template_adt = (bundle_dir / arts["adt"]["path"]).read_bytes()
    personal_adt, adt_info = adt_personalize.personalize_adt(
        template_adt,
        serial=ident["PIANO_SERIAL"],
        mlb=ident["PIANO_MLB"],
        rom=ident["PIANO_ROM"],
        unique_chip_id=unique_chip_id,
        ram_window_bytes=ram_window,
        memory_adoption=True,
        bt_address=bt_address or ident.get("PIANO_BT_MAC"),
        boot_args_tokens=tokens,
        boot_args_set="ram",
    )
    ok_6a, msg_6a = adt_personalize.verify_gate6a(personal_adt)
    if not ok_6a:
        raise ValueError(f"Gate 6A failed on personalized RAM ADT: {msg_6a}")

    kc_art = bundle.select_kc_artifact(manifest, hyperos_major)
    kc_bytes = (bundle_dir / kc_art["path"]).read_bytes()
    trust_bytes = (bundle_dir / arts["trust"]["path"]).read_bytes()
    seed_bytes = Path(seed_override).read_bytes() if seed_override else (bundle_dir / arts["seed"]["path"]).read_bytes()
    if data_persist == 2 and data_seed_pages is not None:
        seed_bytes = dbrdisk.resize_seed_logical(seed_bytes, int(data_seed_pages) * dbrdisk.PAGE)

    unixnu_toml = menu_config.generate_unixnu_toml(
        macos_args_line=adt_info["boot_args_line"],
        include_android=False,
        include_linux=False,
        include_prev=False,
        include_installer=False,
        timeout=0,
        default_entry="macos",
    ).encode("utf-8")

    fat_files: dict[str, bytes] = {
        "EFI/UniXNU/unixnu.toml": unixnu_toml,
        "EFI/UniXNU/Payloads/kernel.macho": kc_bytes,
        "EFI/UniXNU/Payloads/kernel.macho.adt": personal_adt,
        "EFI/UniXNU/Payloads/kernel.macho.trustcache": trust_bytes,
        "EFI/UniXNU/Payloads/scratch-data.img": seed_bytes,
    }
    for fw in manifest.get("firmware_files") or []:
        fat_files[fw["esp_rel"]] = (bundle_dir / fw["path"]).read_bytes()

    content_bytes = sum(len(v) for v in fat_files.values())
    fat_target_bytes = max(36 * MIB, int(content_bytes * 1.06) + 4 * MIB)
    ramdisk_fat = fat32_image.build_fat32(
        fat_files,
        sector_size=512,
        total_bytes=fat_target_bytes,
        volume_label="PIANOESP",
    )

    fallback_dtb = None
    esp_dtb = bundle_dir / "payloads/esp-installer/piano.dtb"
    if esp_dtb.is_file():
        fallback_dtb = esp_dtb.read_bytes()
    uefi_bytes = (bundle_dir / arts["uefi_boot"]["path"]).read_bytes()
    kernel_field, dtb_bytes = _extract_uefi_kernel_and_dtb(uefi_bytes, fallback_dtb)

    out_image = Path(out_image)
    out_image.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="piano-personal-ram-") as tmp:
        tdir = Path(tmp)
        k_p = tdir / "kernel"
        r_p = tdir / "ramdisk.fat"
        d_p = tdir / "dtb"
        k_p.write_bytes(kernel_field)
        r_p.write_bytes(ramdisk_fat)
        d_p.write_bytes(dtb_bytes)
        subprocess.run(
            [
                sys.executable,
                str(MKBOOTIMG),
                *installer_img_builder.V2_ARGS,
                "--kernel",
                str(k_p),
                "--ramdisk",
                str(r_p),
                "--dtb",
                str(d_p),
                "--output",
                str(out_image),
            ],
            check=True,
        )

    size = out_image.stat().st_size
    if size > IMAGE_MAX_BYTES:
        out_image.unlink(missing_ok=True)
        raise ValueError(f"personalized RAM boot image ({size} B) exceeds ABL 250 MB limit ({IMAGE_MAX_BYTES} B)")
    sha, _ = bundle.sha256_file(out_image)
    return {
        "image": str(out_image),
        "bytes": size,
        "sha256": sha,
        "ram_tier": ram_tier,
        "ram_window_bytes": ram_window,
        "gate6a": msg_6a,
        "boot_args_line": adt_info["boot_args_line"],
    }


def _build_remote_probe_script() -> str:
    """Single-shot Python probe executed on the tablet RAM installer to gather hardware & GPT facts cleanly."""
    return r"""python3 - <<'PY'
import glob, json, os, re
from pathlib import Path

root = Path(os.environ.get("PIANO_PROBE_ROOT", "/"))
def rpath(p):
    return root / p.lstrip("/")

mem_kb = 16 * 1024 * 1024
mi = rpath("/proc/meminfo")
if mi.is_file():
    m = re.search(r"MemTotal:\s+(\d+)\s+kB", mi.read_text())
    if m:
        mem_kb = int(m.group(1))

battery = 100
charging = True
for cap in sorted(rpath("/sys/class/power_supply").glob("*/capacity")) if rpath("/sys/class/power_supply").is_dir() else []:
    try:
        battery = int(cap.read_text().strip())
        st_file = cap.with_name("status")
        st = st_file.read_text().strip().lower() if st_file.is_file() else "charging"
        charging = st in ("charging", "full", "not charging")
        break
    except Exception:
        pass

cmdline = ""
for cp in ("/run/piano/abl-cmdline", "/proc/cmdline"):
    fp = rpath(cp)
    if fp.is_file():
        cmdline = fp.read_text().strip()
        break

hw_serial = ""
m_ser = re.search(r"(?:androidboot\.serialno|serialno)=([^\s]+)", cmdline)
if m_ser:
    hw_serial = m_ser.group(1)
elif rpath("/sys/devices/soc0/serial_number").is_file():
    hw_serial = rpath("/sys/devices/soc0/serial_number").read_text().strip()

panel_info = {}
cal_p = rpath("/etc/piano/thp-calibration.json")
if cal_p.is_file():
    try:
        panel_info = json.loads(cal_p.read_text())
    except Exception:
        pass

# Map PARTNAME -> /dev/<devname> and parent disk.
parts_map = {}
luns = {}
sys_block = rpath("/sys/class/block")
if sys_block.is_dir():
    for node in sorted(sys_block.glob("*")):
        ue = node / "uevent"
        if not ue.is_file():
            continue
        kv = dict(line.split("=", 1) for line in ue.read_text().splitlines() if "=" in line)
        devname = kv.get("DEVNAME", node.name)
        if kv.get("DEVTYPE") == "disk" and re.fullmatch(r"sd[a-f]|nvme0n1|loop\d+", devname):
            lbs_p = node / "queue/logical_block_size"
            sz_p = node / "size"
            lbs = int(lbs_p.read_text().strip()) if lbs_p.is_file() else 4096
            sz512 = int(sz_p.read_text().strip()) if sz_p.is_file() else 0
            luns[devname] = {"dev": str(rpath(f"/dev/{devname}")), "lba_bytes": lbs, "total_bytes": sz512 * 512}
        if "PARTNAME" in kv:
            parent = re.sub(r"p?\d+$", "", devname)
            parts_map[kv["PARTNAME"]] = {
                "dev": str(rpath(f"/dev/{devname}")),
                "devname": devname,
                "parent": parent,
                "partn": int(kv.get("PARTN", "0")),
            }

print(json.dumps({
    "mem_total_kb": mem_kb,
    "battery": battery,
    "charging": charging,
    "cmdline": cmdline,
    "hw_serial": hw_serial,
    "panel": panel_info,
    "luns": luns,
    "parts": parts_map,
}))
PY"""


def _read_remote_head_bytes(channel, disk_dev: str, nbytes: int) -> bytes:
    """Read raw leading bytes from ``disk_dev`` without assuming it carries a GPT (e.g. UFS boot LUNs)."""
    script = (
        "python3 -c "
        + transport.quote(
            f"import base64; f=open({disk_dev!r},'rb'); d=f.read({nbytes}); f.close(); print(base64.b64encode(d).decode())"
        )
    )
    b64 = channel.run(script, quiet=True)
    import base64

    return base64.b64decode(b64)


def _read_remote_gpt(channel, disk_dev: str, total_bytes: int, lba_bytes: int) -> tuple[bytes, dict]:
    """Read primary GPT bytes from ``disk_dev`` on tablet and parse via ``gpt_layout.parse_gpt_bytes``."""
    head_bytes = max(64 * 1024, 40 * lba_bytes)
    head_raw = _read_remote_head_bytes(channel, disk_dev, head_bytes)
    parsed = layout_planner.gpt_layout.parse_gpt_bytes(
        head_raw,
        lba_bytes=lba_bytes,
    )
    return head_raw, parsed


def _read_fat32_files_from_remote_esp(channel, esp_dev: str | None, rel_paths: tuple[str, ...]) -> dict[str, bytes]:
    """Read specific files directly from ``esp_dev`` FAT32 volume without mounting."""
    if not esp_dev:
        return {}
    try:
        raw_head = channel.run(
            "python3 -c "
            + transport.quote(
                f"import base64,gzip; f=open({esp_dev!r},'rb'); d=f.read(512*1024*1024); f.close(); "
                "print(base64.b64encode(gzip.compress(d,1)).decode())"
            ),
            quiet=True,
            timeout=180,
        )
        import base64
        import gzip
        import importlib.util

        esp_blob = gzip.decompress(base64.b64decode(raw_head))
        spec = importlib.util.spec_from_file_location("persist_common", DEVICE / "tooling/persist/common.py")
        pcommon = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(pcommon)
        parsed_fat = pcommon.fat32_read(esp_blob)
        files_ci = {k.lower(): v for k, v in (parsed_fat.get("files") or {}).items()}
        found: dict[str, bytes] = {}
        for rel in rel_paths:
            val = files_ci.get(rel.strip("/").lower())
            if val is not None:
                found[rel] = val
        return found
    except Exception:
        return {}


def _read_existing_esp_metadata(channel, esp_dev: str | None) -> dict:
    """Read ``installed.json``, ``machine.env``, and whether payloads exist on ``macos_esp``."""
    found = _read_fat32_files_from_remote_esp(
        channel,
        esp_dev,
        (INSTALLED_JSON_ESP, MACHINE_ENV_ESP, "EFI/UniXNU/Payloads/kernel.macho"),
    )
    if not found:
        return {}
    out: dict = {}
    if INSTALLED_JSON_ESP in found:
        try:
            out["installed"] = json.loads(found[INSTALLED_JSON_ESP].decode("utf-8"))
        except Exception:
            pass
    if MACHINE_ENV_ESP in found:
        env_map = {}
        for line in found[MACHINE_ENV_ESP].decode("utf-8", errors="replace").splitlines():
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                k, v = line.split("=", 1)
                env_map[k.strip()] = v.strip()
        out["machine_env"] = env_map
    out["has_current_payloads"] = "EFI/UniXNU/Payloads/kernel.macho" in found
    return out


def inspect_tablet(channel, *, lun0_override: str | None = None) -> dict:
    """Gather complete hardware, partition layout, existing install, and stock AVB metadata from tablet."""
    raw_json = channel.run(_build_remote_probe_script(), quiet=True)
    facts = json.loads(raw_json)
    luns = facts["luns"]
    parts = facts["parts"]

    if lun0_override and lun0_override in luns:
        lun0_name = lun0_override
    elif "sda" in luns:
        lun0_name = "sda"
    elif "userdata" in parts and parts["userdata"]["parent"] in luns:
        lun0_name = parts["userdata"]["parent"]
    elif "macos" in parts and parts["macos"]["parent"] in luns:
        lun0_name = parts["macos"]["parent"]
    elif luns:
        lun0_name = sorted(luns.keys())[0]
    else:
        raise RuntimeError("No UFS LUN block devices (/dev/sda..sdf) detected on tablet.")

    lun0 = luns[lun0_name]
    lun0_head, gpt = _read_remote_gpt(channel, lun0["dev"], lun0["total_bytes"], lun0["lba_bytes"])
    existing = layout_planner.detect_existing_layout(gpt)

    esp_dev = None
    if existing["esp_name"] and existing["esp_name"] in parts:
        esp_dev = parts[existing["esp_name"]]["dev"]
    esp_meta = _read_existing_esp_metadata(channel, esp_dev)
    installed = esp_meta.get("installed")
    if not installed and existing["has_macos"]:
        installed = {
            "version": "installed",
            "layout": existing["kind"] if existing["kind"] in layout_planner.LAYOUTS else "android-macos",
        }

    systems: list[str] = []
    if existing["has_userdata"]:
        systems.append("android")
    if existing["has_linux"]:
        systems.append("linux")
    if existing["has_macos"]:
        systems.append("macos")

    ram_tier, ram_window = adt_personalize.ram_window_for_kb(facts["mem_total_kb"], adopted=True)
    ram_gb = int(tier_num) if (tier_num := ram_tier.rstrip("g")).isdigit() else max(8, round(facts["mem_total_kb"] / (1024 * 1024)))
    disk_gb = round(lun0["total_bytes"] / 1_000_000_000)

    active_slot = "a"
    m_slot = re.search(r"androidboot\.slot_suffix=_([abAB])", facts.get("cmdline", ""))
    if m_slot:
        active_slot = m_slot.group(1).lower()
    elif "boot_b" in parts and "boot_a" not in parts:
        active_slot = "b"
    elif "boot_b" in parts and "boot_a" in parts:
        boot_parent = parts["boot_a"]["parent"]
        if boot_parent in luns:
            try:
                _, boot_gpt = _read_remote_gpt(
                    channel,
                    luns[boot_parent]["dev"],
                    luns[boot_parent]["total_bytes"],
                    luns[boot_parent]["lba_bytes"],
                )
                by_nm = {p["name"]: p for p in boot_gpt.get("partitions", [])}
                if (
                    "boot_b" in by_nm
                    and (by_nm["boot_b"]["attributes"] & boot_slot.ACTIVE_BIT)
                    and not (by_nm.get("boot_a", {}).get("attributes", 0) & boot_slot.ACTIVE_BIT)
                ):
                    active_slot = "b"
            except Exception:
                pass

    modes = ["install"]
    if existing["has_macos"]:
        modes = ["update", "reinstall-macos", "install", "restore-android"]

    return {
        "model": "Xiaomi Pad 8 Pro (piano)",
        "hw_serial": facts["hw_serial"],
        "unique_chip_id": _derive_ecid_from_serial(facts["hw_serial"]),
        "mem_total_kb": facts["mem_total_kb"],
        "ram_gb": ram_gb,
        "ram_tier": ram_tier,
        "ram_window_bytes": ram_window,
        "disk_gb": disk_gb,
        "battery": facts["battery"],
        "charging": facts["charging"],
        "unlocked": True,
        "active_slot": active_slot,
        "boot_part_name": f"boot_{active_slot}",
        "panel": facts["panel"],
        "lun0_name": lun0_name,
        "lun0_dev": lun0["dev"],
        "lun0_gpt_head": lun0_head,
        "luns": luns,
        "parts": parts,
        "gpt": gpt,
        "existing_layout": existing,
        "systems": systems,
        "installed": installed,
        "saved_region": (installed or {}).get("region", account_settings.DEFAULT_REGION),
        "machine_env": esp_meta.get("machine_env"),
        "modes": modes,
    }


def _resolve_stock_boot_a(channel, probe: dict, backup_dir: Path) -> Path:
    """Obtain the clean stock Android ``boot_<active_slot>.img`` (never switching slots back to an inactive OTA slot)."""
    backup_dir.mkdir(parents=True, exist_ok=True)
    boot_part = probe.get("boot_part_name") or "boot_a"
    saved_candidates = [backup_dir / f"stock_{boot_part}.img"]
    if boot_part == "boot_a":
        saved_candidates.append(backup_dir / "stock_boot_a.img")
    for saved_stock in saved_candidates:
        if saved_stock.is_file():
            blob = saved_stock.read_bytes()
            avb = avb_seal.pack_selector.stock_avb(blob)
            if avb and avb_seal.pack_selector.SEL_TAG not in blob[: avb["original_size"]]:
                return saved_stock

    saved_stock = backup_dir / f"stock_{boot_part}.img"
    if boot_part not in probe["parts"]:
        raise RuntimeError(f"{boot_part} partition not found on tablet")
    boot_dev = probe["parts"][boot_part]["dev"]
    live_dump = backup_dir / f"live_{boot_part}.img"
    channel.download(boot_dev, live_dump, overwrite=True)
    blob = live_dump.read_bytes()
    avb = avb_seal.pack_selector.avb_info(blob)
    if not avb:
        raise RuntimeError(f"live {boot_part} on tablet has no AVB footer")

    raw_body = blob[: avb["original_size"]]
    if avb_seal.pack_selector.SEL_TAG not in raw_body:
        shutil.copyfile(live_dump, saved_stock)
        return saved_stock

    # Live boot_<slot> already has Stage 0 selector; try reading backed-up stock_boot_<slot>.img from macos_esp!
    esp_name = probe["existing_layout"].get("esp_name")
    if esp_name and esp_name in probe["parts"]:
        esp_dev = probe["parts"][esp_name]["dev"]
        rels = (f"{BACKUP_DIR_ESP}/stock_{boot_part}.img", f"{BACKUP_DIR_ESP}/stock_boot_a.img")
        esp_bak = _read_fat32_files_from_remote_esp(channel, esp_dev, rels)
        for bak_rel in rels:
            if bak_rel in esp_bak and avb_seal.pack_selector.SEL_TAG not in esp_bak[bak_rel]:
                saved_stock.write_bytes(esp_bak[bak_rel])
                return saved_stock

    raise RuntimeError(
        f"live {boot_part} already carries Stage 0 selector and no clean stock_{boot_part}.img backup was found in "
        f"{backup_dir} or {BACKUP_DIR_ESP}/; supply --stock-boot-a <boot.img>."
    )


def format_transaction_preview(
    *,
    mode: str,
    probe: dict,
    manifest: dict | None,
    plan: dict | None,
    region: str,
    account: dict,
    hyperos_major: int,
) -> str:
    """Format a crystal-clear dry-run preview plan before any destructive action."""
    lines = [
        "=" * 78,
        f"Xiaomi Pad 8 Pro (piano) Offline Installer Plan — Mode: {mode.upper()}",
        "=" * 78,
        f"  Target Hardware : {probe['model']} | RAM: {probe['ram_gb']} GB ({probe['ram_tier']}, window={probe['ram_window_bytes']:#x})",
        f"  Storage (LUN 0) : {probe['lun0_dev']} ({probe['disk_gb']} GB, LBA={probe['gpt']['lba_bytes']} B)",
        f"  Battery         : {probe['battery']}% ({'charging' if probe['charging'] else 'discharging'})",
        f"  HyperOS Base    : OS{hyperos_major}",
    ]
    if manifest:
        kc_art = bundle.select_kc_artifact(manifest, hyperos_major)
        lines.append(f"  Offline Bundle  : v{manifest['version']} ({manifest['macos_build']}) | KC: {kc_art['path']}")
    if plan:
        lines.append(f"  Target Layout   : {plan['layout']} (reuse_existing={plan['reuse_existing']})")
        lines.append(
            f"  PersistOverlay  : Data={plan['data_plan']['data_gib']} GiB | data_store_lba={plan['data_plan']['data_store_lba']}"
        )
        lines.append("  Boot Menu       : Standalone UniXNU Multi-OS Menu (PC-free boot into macOS / HyperOS / Fastboot)")
        lines.append("")
        lines.append(layout_planner.format_plan_summary(plan))
    if mode in ("install", "reinstall-macos"):
        if account.get("use_default"):
            lines.append(f"  macOS Account   : template default ('{account_settings.DEFAULT_USER}') | Region: {region}")
        else:
            u = account.get("user") or account_settings.DEFAULT_USER
            al = "enabled" if account.get("auto_login", True) else "disabled"
            lines.append(f"  macOS Account   : admin '{u}' | Auto-Login: {al} | Region: {region}")
    lines.append("=" * 78)
    return "\n".join(lines)


def execute_transaction(
    channel,
    *,
    mode: str,
    bundle_dir: Path | None,
    work_dir: Path,
    layout: str | None = None,
    region: str = account_settings.DEFAULT_REGION,
    account: dict | None = None,
    dry_run: bool = False,
    ignore_battery: bool = False,
    stock_boot_a_override: Path | None = None,
    seed_customizer=None,
    mark_slot_fn=None,
    trial_boot_fn=None,
    events=None,
) -> dict:
    """Execute ``install``, ``reinstall-macos``, ``update``, or ``restore-android`` transaction."""
    ev = events or _NullEvents()
    account = dict(account or {"use_default": True, "auto_login": True})
    work_dir = Path(work_dir)
    backup_dir = work_dir / "backup"
    backup_dir.mkdir(parents=True, exist_ok=True)

    ev.step("check")
    manifest = None
    if mode != "restore-android":
        if bundle_dir is None:
            raise ValueError(f"mode {mode!r} requires an offline bundle directory (--bundle)")
        bundle_dir = Path(bundle_dir)
        manifest = bundle.verify_bundle(bundle_dir, verify_hashes=not dry_run)
        if mode in ("install", "reinstall-macos") and manifest["kind"] != "full":
            raise ValueError(f"mode {mode!r} requires a full offline bundle carrying root.img (got update-only bundle)")

    probe = inspect_tablet(channel)
    if not dry_run and not ignore_battery and probe["battery"] < MIN_BATTERY_PERCENT and not probe["charging"]:
        raise RuntimeError(
            f"Battery is {probe['battery']}% and not charging; charge to >= {MIN_BATTERY_PERCENT}% before flashing."
        )

    if stock_boot_a_override is not None:
        stock_boot_path = Path(stock_boot_a_override)
    else:
        stock_boot_path = _resolve_stock_boot_a(channel, probe, backup_dir)
    stock_boot_bytes = stock_boot_path.read_bytes()
    stock_avb = avb_seal.pack_selector.stock_avb(stock_boot_bytes)
    hyperos_major = _detect_hyperos_major(stock_avb["props"])

    # Determine partition plan.
    plan = None
    if mode in ("install", "reinstall-macos", "update"):
        assert manifest is not None
        root_bytes = (
            manifest["artifacts"]["root_img"]["raw_bytes"]
            if "root_img" in manifest["artifacts"]
            else 26 * GIB
        )
        chosen_layout = layout or (probe["installed"] or {}).get("layout") or "android-macos"
        reuse = mode in ("reinstall-macos", "update")
        plan = layout_planner.plan_layout(
            probe["gpt"],
            chosen_layout,
            root_bytes=root_bytes,
            reuse_existing=reuse,
        )

    preview = format_transaction_preview(
        mode=mode,
        probe=probe,
        manifest=manifest,
        plan=plan,
        region=region,
        account=account,
        hyperos_major=hyperos_major,
    )
    print(preview, flush=True)
    if dry_run:
        return {
            "dry_run": True,
            "mode": mode,
            "preview": preview,
            "plan": plan,
            "hyperos_major": hyperos_major,
        }

    # Save raw LUN leading header backups before writing anything (UFS boot LUNs sdb/sdc may not carry a GPT).
    for lun_name, lun_info in sorted(probe["luns"].items()):
        gpt_bak = backup_dir / f"{lun_name}-gpt-head.bin"
        if not gpt_bak.exists():
            head_raw = _read_remote_head_bytes(channel, lun_info["dev"], max(64 * 1024, 40 * lun_info["lba_bytes"]))
            gpt_bak.write_bytes(head_raw)

    if mode == "restore-android":
        return _execute_restore_android(channel, probe, stock_boot_bytes, backup_dir, ev, mark_slot_fn)

    assert manifest is not None and bundle_dir is not None and plan is not None
    arts = manifest["artifacts"]
    lba_bytes = plan["lba_bytes"]

    # Step 2: Repartition (if fresh install) and unlock block writes.
    if mode in ("install", "reinstall-macos"):
        ev.step("partition")
        channel.run(f"blockdev --setrw {transport.quote(probe['lun0_dev'])} 2>/dev/null || true", quiet=True)
        if not plan["reuse_existing"]:
            gpt_imgs = layout_planner.build_gpt_images(probe["gpt"], plan)
            pri_tmp = work_dir / "lun0-primary-gpt.bin"
            bak_tmp = work_dir / "lun0-backup-gpt.bin"
            pri_tmp.write_bytes(gpt_imgs["primary_lba0_to_entries"])
            bak_tmp.write_bytes(gpt_imgs["backup_entries_and_header"])

            channel.stream_to_block(pri_tmp, probe["lun0_dev"], expected_raw_bytes=len(gpt_imgs["primary_lba0_to_entries"]))
            # Write backup GPT at exact backup_entries_lba offset.
            bak_off_lba = gpt_imgs["backup_entries_lba"]
            b64_bak = subprocess.run(
                [sys.executable, "-c", f"import base64,sys; sys.stdout.write(base64.b64encode(open({str(bak_tmp)!r},'rb').read()).decode())"],
                check=True,
                stdout=subprocess.PIPE,
                text=True,
            ).stdout
            channel.run(
                f"python3 -c \"import base64,os; fd=os.open({probe['lun0_dev']!r}, os.O_RDWR); "
                f"os.pwrite(fd, base64.b64decode({b64_bak!r}), {bak_off_lba * lba_bytes}); os.fsync(fd); os.close(fd)\"",
                quiet=True,
            )
            channel.run(
                f"partprobe {transport.quote(probe['lun0_dev'])} 2>/dev/null || "
                f"blockdev --rereadpt {transport.quote(probe['lun0_dev'])} 2>/dev/null || true",
                quiet=True,
            )
            time.sleep(1.0)
            probe = inspect_tablet(channel, lun0_override=probe["lun0_name"])

        # Resolve target partition block devices (or byte-offset windows if kernel didn't create /dev/sdaN in mock).
        macos_dev = probe["parts"].get("macos", {}).get("dev")
        if macos_dev:
            channel.run(f"blockdev --setrw {transport.quote(macos_dev)} 2>/dev/null || true", quiet=True)
            # Zero out PersistOverlay store header block at data_store_lba so fresh install starts a clean Data volume!
            macos_part_obj = next(
                (p for p in plan["partitions"] if p.name == "macos"),
                None,
            )
            macos_first = (
                macos_part_obj.first_lba
                if macos_part_obj
                else next(p["first_lba"] for p in probe["gpt"]["partitions"] if p["name"] == "macos")
            )
            rel_store_lba = plan["data_plan"]["data_store_lba"] - macos_first
            channel.run(
                f"dd if=/dev/zero of={transport.quote(macos_dev)} bs={lba_bytes} seek={rel_store_lba} count=4 conv=notrunc status=none 2>/dev/null || true",
                quiet=True,
            )

        # Step 3: Stream root.img to macos partition with SHA-256 readback.
        ev.step("download")
        root_art = arts["root_img"]
        root_local = bundle_dir / root_art["path"]
        is_zst = root_art["compression"] == "zstd"
        if not macos_dev:
            raise RuntimeError("macos partition device node (/dev/sdaN) did not appear after GPT update")
        channel.stream_to_block(
            root_local,
            macos_dev,
            is_zstd=is_zst,
            expected_raw_bytes=root_art["raw_bytes"],
            expected_raw_sha256=root_art["raw_sha256"],
            progress_cb=lambda done, tot: ev.transferred("download", done, tot),
        )
    else:
        ev.step("download")
        ev.transferred("download", 1, 1)

    # Step 4: Assemble personalized ADT, customized Data seed, and multi-OS FAT32 ESP.
    ev.step("assemble")
    ident = dict(probe.get("machine_env") or {})
    if not all(k in ident for k in ("PIANO_SERIAL", "PIANO_MLB", "PIANO_ROM", "PIANO_PLATFORM_UUID")):
        ident = adt_personalize.generate_identity()
    adt_personalize.save_machine_env(work_dir / "machine.env", ident)

    # Customize Data seed if installing/reinstalling with user account settings; preserve existing seed on `update`!
    seed_src_path = bundle_dir / arts["seed"]["path"]
    final_seed_bytes: bytes | None = None
    esp_name = plan.get("esp_name") or "macos_esp"
    esp_dev = probe["parts"].get(esp_name, {}).get("dev")

    prev_esp_payloads: dict[str, bytes] = {}
    if mode == "update" and esp_dev:
        prev_esp_payloads = _read_fat32_files_from_remote_esp(
            channel,
            esp_dev,
            (
                "EFI/UniXNU/Payloads/kernel.macho",
                "EFI/UniXNU/Payloads/kernel.macho.adt",
                "EFI/UniXNU/Payloads/kernel.macho.trustcache",
                "EFI/UniXNU/Payloads/scratch-data.img",
            ),
        )
        final_seed_bytes = prev_esp_payloads.get("EFI/UniXNU/Payloads/scratch-data.img")

    if final_seed_bytes is None:
        need_seed_edit = mode in ("install", "reinstall-macos") and (
            not account.get("use_default", False) or region != account_settings.DEFAULT_REGION
        )
        if need_seed_edit:
            recipe_doc: dict = {"region": region}
            if not account.get("use_default", False) and account.get("user") and account.get("password"):
                recipe_doc.update(
                    user=account["user"],
                    password=account["password"],
                    auto_login=bool(account.get("auto_login", True)),
                )
            if seed_customizer is not None:
                custom_seed_path = work_dir / "custom-scratch-data.img"
                seed_customizer(seed_src_path, custom_seed_path, recipe_doc)
                final_seed_bytes = custom_seed_path.read_bytes()
            else:
                # Run dbrdisk.py customize-account inside the Linux RAM installer where apfs.ko runs!
                remote_in = "/tmp/piano-seed-in.img"
                remote_out = "/tmp/piano-seed-out.img"
                remote_recipe = "/tmp/piano-account.json"
                local_recipe = work_dir / "account-recipe.json"
                local_recipe.write_text(json.dumps({"settings": recipe_doc}), encoding="utf-8")
                try:
                    os.chmod(local_recipe, 0o600)
                except OSError:
                    pass
                try:
                    channel.upload(seed_src_path, remote_in)
                    channel.upload(local_recipe, remote_recipe)
                    channel.run(
                        "python3 /opt/piano/tooling/offline/dbrdisk.py customize-account "
                        f"--in {remote_in} --out {remote_out} --recipe {remote_recipe} "
                        "--apfs-ko /lib/modules/piano/apfs.ko",
                        timeout=300,
                        label="customize macOS administrator account & auto-login in scratch-data.img",
                    )
                    custom_seed_path = work_dir / "custom-scratch-data.img"
                    channel.download(remote_out, custom_seed_path, overwrite=True)
                    final_seed_bytes = custom_seed_path.read_bytes()
                finally:
                    local_recipe.unlink(missing_ok=True)
                    channel.run(f"rm -f {remote_in} {remote_out} {remote_recipe}", quiet=True)
        else:
            final_seed_bytes = seed_src_path.read_bytes()

    target_seed_pages = plan["data_plan"]["data_seed_pages"]
    final_seed_bytes = dbrdisk.resize_seed_logical(final_seed_bytes, target_seed_pages * dbrdisk.PAGE)
    seed_info = dbrdisk.inspect_seed(final_seed_bytes)

    # Build daily-driver 120 Hz boot args bound to this tablet's dynamic data_store_lba.
    data_store_lba = plan["data_plan"]["data_store_lba"]
    extra_esp_args = ("piano-gpu-pt-2m=0",) if probe["mem_total_kb"] <= 18 * 1024 * 1024 else ()
    macos_tokens = menu_config.build_macos_boot_args(
        bundle_dir / arts["profile"]["path"],
        root_part="macos",
        data_store_lba=data_store_lba,
        data_persist=2,
        extra_args=extra_esp_args,
    )
    personal_adt, adt_info = adt_personalize.personalize_adt(
        (bundle_dir / arts["adt"]["path"]).read_bytes(),
        serial=ident["PIANO_SERIAL"],
        mlb=ident["PIANO_MLB"],
        rom=ident["PIANO_ROM"],
        unique_chip_id=probe["unique_chip_id"],
        ram_window_bytes=probe["ram_window_bytes"],
        memory_adoption=True,
        bt_address=ident.get("PIANO_BT_MAC"),
        boot_args_tokens=macos_tokens,
        boot_args_set="ram",
    )
    ok_6a, msg_6a = adt_personalize.verify_gate6a(personal_adt)
    if not ok_6a:
        raise RuntimeError(f"Gate 6A check failed on personalized ESP ADT: {msg_6a}")

    kc_art = bundle.select_kc_artifact(manifest, hyperos_major)
    kc_bytes = (bundle_dir / kc_art["path"]).read_bytes()
    trust_bytes = (bundle_dir / arts["trust"]["path"]).read_bytes()

    # Collect previous payloads if mode == "update" so `macOS (Previous)` rollback entry works!
    prev_files: dict[str, bytes] = {}
    if mode == "update" and prev_esp_payloads:
        for fn in ("kernel.macho", "kernel.macho.adt", "kernel.macho.trustcache", "scratch-data.img"):
            old_b = prev_esp_payloads.get(f"EFI/UniXNU/Payloads/{fn}")
            if old_b is not None:
                prev_files[f"EFI/UniXNU/Payloads/previous/{fn}"] = old_b

    has_android = "android" in layout_planner.LAYOUTS.get(plan["layout"], ())
    has_linux = "linux" in layout_planner.LAYOUTS.get(plan["layout"], ())
    esp_inst_list = manifest.get("esp_installer_files") or []
    has_esp_installer = len(esp_inst_list) == len(bundle.ESP_INSTALLER_NAMES)
    installer_cmdline = menu_config.DEFAULT_INSTALLER_CMDLINE
    for ein in esp_inst_list:
        if ein["esp_rel"].endswith("/cmdline"):
            installer_cmdline = (bundle_dir / ein["path"]).read_text(encoding="utf-8", errors="replace").strip()
            break
    logo_name = "logo.bmp" if "logo_bmp" in arts else None

    unixnu_toml = menu_config.generate_unixnu_toml(
        macos_args_line=adt_info["boot_args_line"],
        include_android=has_android,
        include_linux=has_linux,
        include_prev=bool(prev_files),
        include_installer=has_esp_installer,
        installer_cmdline=installer_cmdline,
        timeout=3,
        default_entry="macos",
        logo_bmp=logo_name,
    ).encode("utf-8")

    active_slot = probe.get("active_slot") or "a"
    boot_part = probe.get("boot_part_name") or f"boot_{active_slot}"
    installed_record = {
        "version": manifest["version"],
        "macos_build": manifest["macos_build"],
        "layout": plan["layout"],
        "region": region,
        "hyperos_major": hyperos_major,
        "active_slot": active_slot,
        "boot_part": boot_part,
        "data_store_lba": data_store_lba,
        "data_gib": plan["data_plan"]["data_gib"],
        "seed_sha256": seed_info["file_sha256"],
        "seed_identity_sha256": seed_info["identity_sha256"],
        "kc_sha256": kc_art["raw_sha256"],
        "installed_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    }

    esp_files: dict[str, bytes] = {
        "EFI/UniXNU/unixnu.toml": unixnu_toml,
        "EFI/UniXNU/Payloads/kernel.macho": kc_bytes,
        "EFI/UniXNU/Payloads/kernel.macho.adt": personal_adt,
        "EFI/UniXNU/Payloads/kernel.macho.trustcache": trust_bytes,
        "EFI/UniXNU/Payloads/scratch-data.img": final_seed_bytes,
        INSTALLED_JSON_ESP: (json.dumps(installed_record, indent=2) + "\n").encode("utf-8"),
        MACHINE_ENV_ESP: (work_dir / "machine.env").read_bytes(),
        f"{BACKUP_DIR_ESP}/stock_{boot_part}.img": stock_boot_bytes,
        f"{BACKUP_DIR_ESP}/stock_boot_a.img": stock_boot_bytes,
        f"{BACKUP_DIR_ESP}/lun0-gpt-head.bin": probe["lun0_gpt_head"],
        **prev_files,
    }
    if logo_name:
        esp_files["EFI/UniXNU/logo.bmp"] = (bundle_dir / arts["logo_bmp"]["path"]).read_bytes()
    for fw in manifest.get("firmware_files") or []:
        esp_files[fw["esp_rel"]] = (bundle_dir / fw["path"]).read_bytes()
    for ein in esp_inst_list:
        esp_files[ein["esp_rel"]] = (bundle_dir / ein["path"]).read_bytes()

    # Determine ESP geometry and build 4K/512B sector FAT32 image.
    esp_part_obj = next((p for p in plan["partitions"] if p.name == esp_name), None)
    if esp_part_obj is not None:
        esp_first_lba = esp_part_obj.first_lba
        esp_part_bytes = esp_part_obj.size_bytes(lba_bytes)
    else:
        raw_ep = next(p for p in probe["gpt"]["partitions"] if p["name"] == esp_name)
        esp_first_lba = raw_ep["first_lba"]
        esp_part_bytes = raw_ep["size_bytes"]

    # Size FAT32 volume cleanly inside esp_part_bytes (at least 260 MiB for >=65525 4K clusters, <= partition size).
    esp_content_sum = sum(len(v) for v in esp_files.values())
    esp_img_target = min(esp_part_bytes, max(300 * MIB, int(esp_content_sum * 1.15) + 32 * MIB))
    esp_fat_bytes = fat32_image.build_fat32(
        esp_files,
        sector_size=lba_bytes,
        total_bytes=esp_img_target,
        hidden_sectors=esp_first_lba,
        volume_label="PIANOESP",
    )
    if len(esp_fat_bytes) > esp_part_bytes:
        raise RuntimeError(f"generated FAT32 ESP ({len(esp_fat_bytes)} B) exceeds {esp_name} partition ({esp_part_bytes} B)")
    esp_img_path = work_dir / "macos_esp.fat32.img"
    esp_img_path.write_bytes(esp_fat_bytes)
    esp_sha = hashlib.sha256(esp_fat_bytes).hexdigest()

    if not esp_dev:
        raise RuntimeError(f"ESP partition device node for {esp_name!r} not found on tablet")
    channel.run(f"blockdev --setrw {transport.quote(esp_dev)} 2>/dev/null || true", quiet=True)
    channel.stream_to_block(
        esp_img_path,
        esp_dev,
        expected_raw_bytes=len(esp_fat_bytes),
        expected_raw_sha256=esp_sha,
    )

    # Step 5: Pack & AVB-seal Stage 0 combined boot_a, optional trial RAM boot, and write boot_a + mark slot A.
    ev.step("boot")
    selector_bytes = (bundle_dir / arts["selector"]["path"]).read_bytes()
    uefi_boot_bytes = (bundle_dir / arts["uefi_boot"]["path"]).read_bytes()
    signed_boot_a, seal_meta = avb_seal.pack_and_seal_selector_boot(
        stock_boot_bytes,
        selector_bytes,
        uefi_boot_bytes,
    )
    ok_avb, avb_errs = avb_seal.verify_signed_selector_boot(signed_boot_a, stock_boot_bytes)
    if not ok_avb:
        raise RuntimeError("Stage 0 combined boot_a failed AVB verification: " + "; ".join(avb_errs))

    signed_boot_path = work_dir / f"{boot_part}.selector.signed.img"
    signed_boot_path.write_bytes(signed_boot_a)

    # Clear misc Stage 0 boot flag so normal boot enters UniXNU menu -> macOS instead of Android one-shot.
    if "misc" in probe["parts"]:
        misc_dev = probe["parts"]["misc"]["dev"]
        channel.run(
            f"blockdev --setrw {transport.quote(misc_dev)} 2>/dev/null || true; "
            f"dd if=/dev/zero of={transport.quote(misc_dev)} bs=4096 count=1 conv=notrunc status=none 2>/dev/null || true",
            quiet=True,
        )

    if trial_boot_fn is not None:
        trial_ram_path = work_dir / "boot-piano-macos-trial.img"
        with tempfile.TemporaryDirectory(prefix="piano-trial-seed-") as stmp:
            s_override = Path(stmp) / "scratch-data.img"
            s_override.write_bytes(final_seed_bytes)
            pack_personal_ram_image(
                bundle_dir,
                trial_ram_path,
                identity=ident,
                unique_chip_id=probe["unique_chip_id"],
                mem_total_kb=probe["mem_total_kb"],
                bt_address=ident.get("PIANO_BT_MAC"),
                hyperos_major=hyperos_major,
                data_store_lba=data_store_lba,
                data_seed_pages=target_seed_pages,
                data_persist=2,
                reset_after_seconds=180,
                seed_override=s_override,
            )
        trial_boot_fn(trial_ram_path, signed_boot_path)
        boot_unmarked = False
    else:
        boot_dev = probe["parts"][boot_part]["dev"]
        boot_parent = probe["parts"][boot_part]["parent"]
        if boot_parent in probe["luns"]:
            channel.run(f"blockdev --setrw {transport.quote(probe['luns'][boot_parent]['dev'])} 2>/dev/null || true", quiet=True)
        channel.run(f"blockdev --setrw {transport.quote(boot_dev)} 2>/dev/null || true", quiet=True)
        channel.stream_to_block(
            signed_boot_path,
            boot_dev,
            expected_raw_bytes=len(signed_boot_a),
            expected_raw_sha256=seal_meta["signed_sha256"],
        )
        boot_unmarked = not _mark_boot_slot(channel, esp_dev, mark_slot_fn, slot=active_slot)

    reserved_list = ["linux"] if (has_linux and not probe["existing_layout"]["has_linux"]) else []
    return {
        "dry_run": False,
        "mode": mode,
        "layout": plan["layout"],
        "active_slot": active_slot,
        "boot_part": boot_part,
        "data_store_lba": data_store_lba,
        "hyperos_major": hyperos_major,
        "boot_a_sha256": seal_meta["signed_sha256"],
        "esp_sha256": esp_sha,
        "gate6a": msg_6a,
        "boot_unmarked": boot_unmarked,
        "reserved": reserved_list,
    }


def _mark_boot_slot(channel, esp_dev: str | None, mark_slot_fn, *, slot: str = "a") -> bool:
    if mark_slot_fn is not None:
        return bool(mark_slot_fn(esp_dev))
    try:
        out = channel.run(
            f"python3 /opt/piano/tooling/offline/boot_slot.py {transport.quote(esp_dev or '')} --slot {transport.quote(slot)}",
            quiet=True,
        )
        if out:
            print(out, flush=True)
        return not out.startswith("WARNING")
    except Exception as exc:
        print(boot_slot.WARNING_MSG.format(exc), flush=True)
        return False


def _execute_restore_android(channel, probe: dict, stock_boot_bytes: bytes, backup_dir: Path, ev, mark_slot_fn) -> dict:
    """Restore stock Android ``boot_<active_slot>`` and expand ``userdata`` back across reclaimed partitions."""
    ev.step("boot")
    if avb_seal.pack_selector.SEL_TAG in stock_boot_bytes:
        raise RuntimeError("refused: stock boot candidate still contains Stage 0 selector tag")
    stock_sha = hashlib.sha256(stock_boot_bytes).hexdigest()
    active_slot = probe.get("active_slot") or "a"
    boot_part = probe.get("boot_part_name") or f"boot_{active_slot}"
    stock_tmp = backup_dir / f"restore_stock_{boot_part}.img"
    stock_tmp.write_bytes(stock_boot_bytes)

    boot_dev = probe["parts"][boot_part]["dev"]
    boot_parent = probe["parts"][boot_part]["parent"]
    if boot_parent in probe["luns"]:
        channel.run(f"blockdev --setrw {transport.quote(probe['luns'][boot_parent]['dev'])} 2>/dev/null || true", quiet=True)
    channel.run(f"blockdev --setrw {transport.quote(boot_dev)} 2>/dev/null || true", quiet=True)
    channel.stream_to_block(
        stock_tmp,
        boot_dev,
        expected_raw_bytes=len(stock_boot_bytes),
        expected_raw_sha256=stock_sha,
    )
    boot_unmarked = not _mark_boot_slot(channel, None, mark_slot_fn, slot=active_slot)

    ev.step("partition")
    gpt = probe["gpt"]
    lba_bytes = gpt["lba_bytes"]
    parts = sorted(gpt["partitions"], key=lambda p: p["first_lba"])
    by_name = {p["name"]: p for p in parts}
    if "userdata" in by_name:
        ud = by_name["userdata"]
        # Reclaim trailing partitions created by our installer (macos_esp, macos, linux_rootfs, linux_data), preserving windows!
        removable = {
            layout_planner.ESP_NAME,
            "esp",
            layout_planner.MACOS_NAME,
            layout_planner.LINUX_ROOTFS_NAME,
            layout_planner.LINUX_DATA_NAME,
        }
        kept_before = [p for p in parts if p["first_lba"] < ud["first_lba"]]
        kept_after = [p for p in parts if p["first_lba"] > ud["first_lba"] and p["name"] not in removable]
        ud_last = (min(p["first_lba"] for p in kept_after) - 1) if kept_after else gpt["last_usable_lba"]

        restored_parts: list[layout_planner.PlannedPartition] = []
        for idx, p in enumerate(kept_before, 1):
            restored_parts.append(
                layout_planner.PlannedPartition(
                    number=idx,
                    name=p["name"],
                    type_guid=p["type_guid"],
                    part_guid=p["part_guid"],
                    first_lba=p["first_lba"],
                    last_lba=p["last_lba"],
                    attributes=p["attributes"],
                )
            )
        restored_parts.append(
            layout_planner.PlannedPartition(
                number=len(restored_parts) + 1,
                name="userdata",
                type_guid=ud["type_guid"],
                part_guid=ud["part_guid"],
                first_lba=ud["first_lba"],
                last_lba=ud_last,
                attributes=ud["attributes"],
            )
        )
        for p in kept_after:
            restored_parts.append(
                layout_planner.PlannedPartition(
                    number=len(restored_parts) + 1,
                    name=p["name"],
                    type_guid=p["type_guid"],
                    part_guid=p["part_guid"],
                    first_lba=p["first_lba"],
                    last_lba=p["last_lba"],
                    attributes=p["attributes"],
                )
            )
        fake_plan = {"partitions": restored_parts}
        gpt_imgs = layout_planner.build_gpt_images(gpt, fake_plan)
        pri_tmp = backup_dir / "restore-lun0-pri.bin"
        bak_tmp = backup_dir / "restore-lun0-bak.bin"
        pri_tmp.write_bytes(gpt_imgs["primary_lba0_to_entries"])
        bak_tmp.write_bytes(gpt_imgs["backup_entries_and_header"])

        channel.run(f"blockdev --setrw {transport.quote(probe['lun0_dev'])} 2>/dev/null || true", quiet=True)
        channel.stream_to_block(pri_tmp, probe["lun0_dev"], expected_raw_bytes=len(gpt_imgs["primary_lba0_to_entries"]))
        bak_off = gpt_imgs["backup_entries_lba"] * lba_bytes
        b64_bak = subprocess.run(
            [sys.executable, "-c", f"import base64,sys; sys.stdout.write(base64.b64encode(open({str(bak_tmp)!r},'rb').read()).decode())"],
            check=True,
            stdout=subprocess.PIPE,
            text=True,
        ).stdout
        channel.run(
            f"python3 -c \"import base64,os; fd=os.open({probe['lun0_dev']!r}, os.O_RDWR); "
            f"os.pwrite(fd, base64.b64decode({b64_bak!r}), {bak_off}); os.fsync(fd); os.close(fd)\"",
            quiet=True,
        )
        # Wipe first 4 MiB of userdata so HyperOS cleanly formats F2FS userdata on first boot.
        ud_off = ud["first_lba"] * lba_bytes
        channel.run(
            f"dd if=/dev/zero of={transport.quote(probe['lun0_dev'])} bs=4096 seek={ud_off // 4096} count=1024 conv=notrunc status=none 2>/dev/null || true",
            quiet=True,
        )

    return {
        "dry_run": False,
        "mode": "restore-android",
        "boot_a_sha256": stock_sha,
        "boot_unmarked": boot_unmarked,
        "reserved": [],
    }


class LocalTabletBackend:
    """Backend adapter used by ``boot/installer/piano-setup-server.py`` inside the on-tablet LVGL touch UI."""

    CANDIDATE_BUNDLE_PATHS = (
        Path("/run/piano/bundle"),
        Path("/mnt/bundle"),
        Path("/mnt/usb/piano-macos-bundle"),
        Path("/opt/piano/bundle"),
    )

    def __init__(
        self,
        *,
        root: Path | str = "/",
        default_bundle: Path | None = None,
        work_dir: Path | None = None,
        seed_customizer=None,
        mark_slot_fn=None,
    ) -> None:
        self.shell = transport.LocalTabletShell(root=root)
        self.default_bundle = Path(default_bundle) if default_bundle else None
        self.work_dir = Path(work_dir) if work_dir else self.shell.path("/tmp/piano-install-work")
        self.seed_customizer = seed_customizer
        self.mark_slot_fn = mark_slot_fn

    def resolve_local_bundle(self, explicit: Path | None = None) -> Path | None:
        if explicit and (Path(explicit) / "install.json").is_file():
            return Path(explicit)
        if self.default_bundle and (self.default_bundle / "install.json").is_file():
            return self.default_bundle
        for cand in self.CANDIDATE_BUNDLE_PATHS:
            p = self.shell.path(cand)
            if (p / "install.json").is_file():
                return p
        # Auto-scan mounted USB storage under /mnt or /media if present.
        for base_str in ("/mnt", "/media", "/run/media"):
            base = self.shell.path(base_str)
            if base.is_dir():
                for hit in sorted(base.glob("*/install.json")) + sorted(base.glob("*/*/install.json")):
                    return hit.parent
        return None

    def has_local_bundle(self) -> bool:
        return self.resolve_local_bundle() is not None

    def inspect_device(self) -> dict:
        return inspect_tablet(self.shell)

    def is_online(self) -> bool:
        if self.has_local_bundle():
            return True
        try:
            out = self.shell.run("ip route show default 2>/dev/null || true", quiet=True)
            return bool(out.strip())
        except Exception:
            return False

    def scan_wifi(self) -> list[dict]:
        if not shutil.which("piano-net"):
            return []
        try:
            out = self.shell.run("piano-net scan", quiet=True)
            return json.loads(out)
        except Exception:
            return []

    def connect_wifi(self, ssid: str, psk: str) -> str | None:
        if not shutil.which("piano-net"):
            return "offline_bundle_required"
        try:
            self.shell.run(f"piano-net connect {shlex.quote(ssid)}", data=psk.encode("utf-8") + b"\n", quiet=True)
            return None
        except Exception as exc:
            return str(exc)[:120] or "connect_failed"

    def execute_transaction(
        self,
        *,
        mode: str,
        layout: str | None,
        region: str,
        account: dict,
        offline_bundle: Path | None,
        events=None,
        log=None,
    ) -> dict:
        bdir = self.resolve_local_bundle(offline_bundle)
        res = execute_transaction(
            self.shell,
            mode=mode,
            bundle_dir=bdir,
            work_dir=self.work_dir,
            layout=layout,
            region=region,
            account=account,
            dry_run=False,
            seed_customizer=self.seed_customizer,
            mark_slot_fn=self.mark_slot_fn,
            events=events,
        )
        if log is not None:
            self.flush_install_log(log.text())
        return res

    def flush_install_log(self, text: str) -> str | None:
        try:
            probe = inspect_tablet(self.shell)
            esp_name = probe["existing_layout"].get("esp_name")
            if not esp_name or esp_name not in probe["parts"]:
                return None
            esp_dev = probe["parts"][esp_name]["dev"]
            mnt = self.shell.path("/run/piano/log-esp")
            mnt.mkdir(parents=True, exist_ok=True)
            self.shell.run(f"mount -t vfat -o rw {transport.quote(esp_dev)} {transport.quote(mnt)}", quiet=True)
            try:
                log_file = mnt / INSTALL_LOG_ESP
                log_file.parent.mkdir(parents=True, exist_ok=True)
                log_file.write_text(text, encoding="utf-8")
                return INSTALL_LOG_ESP
            finally:
                self.shell.run(f"sync; umount {transport.quote(mnt)} 2>/dev/null || true", quiet=True)
        except Exception:
            return None
