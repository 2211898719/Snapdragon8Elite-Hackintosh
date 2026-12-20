#!/usr/bin/env python3
"""Build and verify Xiaomi Pad 6S Pro (sheng) macOS 27.3 rootfs (userdata-root.img SHNGROOT) 100% on Linux.

Solves all three Linux-specific blockers without macOS or Xcode:
  1. AEA decryption (.dmg.aea -> .dmg) via blacktop/ipsw Linux binary (`ipsw fw aea`), writing UniXNU cache sidecars.
  2. UDIF DMG decoding via UniXNU's pure-Python `udif.py` + Apple's open-source `lzfse` binary (zero hdiutil).
  3. VerifiedRoot host shared library compiled as Linux ELF (`cc -shared -fPIC -lcrypto`) instead of macOS Mach-O.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import shutil
import struct
import subprocess
import sys
import types
import uuid
from pathlib import Path


def log(msg: str) -> None:
    print(f"== {msg}", flush=True)


def die(msg: str) -> None:
    print(f"FATAL: {msg}", file=sys.stderr, flush=True)
    raise SystemExit(1)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(4 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def find_openssl_prefix() -> tuple[Path, Path]:
    """Return (include_dir, lib_dir) for OpenSSL 3 on Linux."""
    candidates = [
        (Path("/usr/include"), Path("/usr/lib/aarch64-linux-gnu")),
        (Path("/usr/include"), Path("/usr/lib/x86_64-linux-gnu")),
        (Path("/usr/include"), Path("/usr/lib64")),
        (Path("/usr/include"), Path("/usr/lib")),
        (
            Path.home() / "unixnu-local/tools/sysroot/usr/include",
            Path.home() / "unixnu-local/tools/sysroot/usr/lib/aarch64-linux-gnu",
        ),
    ]
    for inc, lib in candidates:
        if (inc / "openssl/evp.h").is_file() and (
            (lib / "libcrypto.so").exists() or any(lib.glob("libcrypto.so.*")) or (lib / "libcrypto.a").exists()
        ):
            return inc, lib
    die("OpenSSL 3 headers/libcrypto not found. Install libssl-dev (apt install libssl-dev).")


def find_host_cc() -> str:
    """Find a native Linux ELF C compiler (never the Darwin cross-wrapper)."""
    for cand in ("/usr/bin/cc", "/usr/bin/gcc", "/usr/bin/clang", str(Path.home() / "unixnu-local/bin/cc")):
        if Path(cand).is_file() and os.access(cand, os.X_OK):
            return cand
    found = shutil.which("gcc") or shutil.which("cc")
    if found:
        return found
    die("No Linux host C compiler found (install build-essential or clang).")


def ensure_lzfse() -> str:
    toolchain = Path(os.environ.get("UNIXNU_TOOLCHAIN", "/opt/unixnu-linux"))
    for cand in (
        toolchain / "bin/lzfse",
        Path.home() / "unixnu-local/bin/lzfse",
        Path.home() / ".local/bin/lzfse",
    ):
        if cand.is_file() and os.access(cand, os.X_OK):
            return str(cand)
    found = shutil.which("lzfse")
    if found:
        return found
    die("lzfse binary not found. Build https://github.com/lzfse/lzfse (commit e634ca58) or run setup-toolchain.py.")


def decrypt_aea_linux(archive: Path) -> Path:
    """Decrypt an Apple .dmg.aea archive on Linux via `ipsw fw aea` and write UniXNU sidecar JSON."""
    plain = archive.with_suffix("")
    record = plain.with_suffix(plain.suffix + ".json")
    origin = archive.with_suffix(archive.suffix + ".json")

    if plain.is_file() and record.is_file() and origin.is_file():
        try:
            rec = json.loads(record.read_text())
            src = json.loads(origin.read_text())
            if rec.get("aea_sha256") == src.get("sha256") and rec.get("size") == plain.stat().st_size:
                log(f"aea: reusing decrypted {plain.name}")
                return plain
        except Exception:
            pass

    ipsw_bin = (
        shutil.which("ipsw")
        or next(
            (
                str(p)
                for p in (
                    Path(os.environ.get("UNIXNU_LOCAL", str(Path.home() / "unixnu-local"))) / "bin/ipsw",
                    Path.home() / ".local/bin/ipsw",
                )
                if p.is_file() and os.access(p, os.X_OK)
            ),
            None,
        )
    )
    if not ipsw_bin:
        die(
            f"{archive.name} is AEA-encrypted and `ipsw` CLI was not found on Linux. "
            "Install blacktop/ipsw Linux binary into ~/.local/bin/ipsw (or pass --restore-sparse)."
        )

    # IMPORTANT: Always output into archive.parent (never /tmp on Linux to avoid cross-fs rename errors).
    out_dir = archive.parent
    log(f"aea: decrypting {archive.name} on Linux using {ipsw_bin} -> {out_dir}")
    cmd = [ipsw_bin, "fw", "aea", str(archive), "--output", str(out_dir)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0 or not plain.is_file():
        die(f"ipsw fw aea failed for {archive.name} (rc={res.returncode}):\n{res.stdout[-1500:]}\n{res.stderr[-1500:]}")

    source_meta = json.loads(origin.read_text()) if origin.is_file() else {}
    digest = sha256_file(plain)
    record.write_text(
        json.dumps(
            {
                "member": source_meta.get("member", archive.name),
                "aea_sha256": source_meta.get("sha256", sha256_file(archive)),
                "size": plain.stat().st_size,
                "sha256": digest,
            },
            indent=2,
        )
        + "\n"
    )
    log(f"aea: decrypted {plain.name} ({plain.stat().st_size} bytes, sha256={digest[:16]}...)")
    return plain


def build_verified_root_host_linux(unixnu_core: Path, tree: Path) -> tuple[Path, Path]:
    """Build VerifiedRoot host ELF verifier + RSA-3072 owner keys natively on Linux."""
    kit = unixnu_core / "kits/VerifiedRoot"
    host = tree.resolve() / "build/verified-root-host"
    host.mkdir(parents=True, exist_ok=True)
    keys = host / "keys"
    keys.mkdir(mode=0o700, exist_ok=True)
    os.chmod(keys, 0o700)

    for name in ("owner", "other"):
        priv = keys / f"{name}.pem"
        pub = keys / f"{name}-public.pem"
        if not priv.exists():
            fd = os.open(priv, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
            os.close(fd)
            subprocess.run(
                ["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:3072", "-out", str(priv)],
                check=True,
                capture_output=True,
            )
        os.chmod(priv, 0o600)
        subprocess.run(["openssl", "pkey", "-in", str(priv), "-pubout", "-out", str(pub)], check=True, capture_output=True)

    # Note: UniXNU's root_policies.py looks for the filename `verified-root.dylib` even on Linux;
    # Linux ctypes.CDLL loads any valid ELF shared object regardless of extension.
    lib_path = host / "verified-root.dylib"
    inc_dir, lib_dir = find_openssl_prefix()
    host_cc = find_host_cc()
    cmd = [
        host_cc,
        "-std=c11",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-shared",
        "-fPIC",
        "-I",
        str(kit / "include"),
        "-I",
        str(inc_dir),
        str(kit / "src/verified_root.c"),
        str(kit / "tests/openssl_provider.c"),
        "-L",
        str(lib_dir),
        f"-Wl,-rpath,{lib_dir}",
        "-lcrypto",
        "-o",
        str(lib_path),
    ]
    log(f"verified-root: compiling Linux ELF host verifier {lib_path.name} with {host_cc}")
    subprocess.run(cmd, check=True)
    return lib_path, keys


def generate_policies_linux(ctx, unixnu_core: Path, window_images: list[tuple[str, Path]]) -> list[str]:
    """Generate signed 544-byte root policy headers + NAME.vroot hash tables on Linux."""
    sys.path.insert(0, str(unixnu_core / "scripts"))
    from unixnu.userdata import disk_blocks, image_size

    kit = unixnu_core / "kits/VerifiedRoot"
    lib_path, keys = build_verified_root_host_linux(unixnu_core, ctx.tree)
    policies_out = ctx.device / "scripts/policies" / ctx.work.parent.name
    runtime_dir = ctx.work / "runtime"
    runtime_dir.mkdir(parents=True, exist_ok=True)
    objects: list[str] = []

    for name, dmg in window_images:
        raw = runtime_dir / f"{name}.raw"
        size = image_size(dmg)
        log(f"policy: materializing raw disk for {name} ({size} bytes) via udif.py + lzfse")
        try:
            with raw.open("wb") as out_f:
                for block in disk_blocks(dmg, size):
                    out_f.write(block)
            volume = str(uuid.UUID(ctx.board["root"][name.lower() + "_volume_uuid"])).upper()
            work = ctx.tree.resolve() / f"build/verified-root-{name}"
            if work.exists():
                shutil.rmtree(work)
            subprocess.run(
                [
                    sys.executable,
                    str(kit / "tools/manifest.py"),
                    "--image",
                    str(raw),
                    "--private-key",
                    str(keys / "owner.pem"),
                    "--public-key",
                    str(keys / "owner-public.pem"),
                    "--volume-uuid",
                    volume,
                    "--generation",
                    "1",
                    "--output",
                    str(work),
                ],
                check=True,
                stdout=subprocess.DEVNULL,
            )
            report = work / "verification.json"
            subprocess.run(
                [
                    sys.executable,
                    str(kit / "tools/verify_image.py"),
                    "--library",
                    str(lib_path),
                    "--manifest",
                    str(work / "manifest.bin"),
                    "--trusted-key",
                    str(work / "trusted-key.bin"),
                    "--image",
                    str(raw),
                    "--volume-uuid",
                    volume,
                    "--minimum-generation",
                    "1",
                    "--output",
                    str(report),
                ],
                check=True,
            )
            envelope = (work / "manifest.bin").read_bytes()
            record = json.loads(report.read_text())
            expected_sha = ctx.board["root"][name.lower() + "_image_sha256"]
            if record["image_sha256"] != expected_sha:
                die(f"{name}: image sha256 {record['image_sha256']} != profile pin {expected_sha}")
            dest = policies_out / name
            dest.mkdir(parents=True, exist_ok=True)
            (dest / "manifest.header.bin").write_bytes(envelope[:544])
            shutil.copyfile(work / "trusted-key.bin", dest / "trusted-key.bin")
            shutil.copyfile(report, dest / "verification.json")
            hashes_path = work / "hashes.bin"
            objects.append(f"{name}.vroot={hashes_path}")
            log(f"policy: {name} verified ({record['blocks_verified']} blocks) -> {hashes_path}")
        finally:
            raw.unlink(missing_ok=True)

    return objects


def verify_shngroot_image(image: Path, board: dict) -> None:
    """Verify SHNGROOT manifest magic, header SHA-256, capacity, and every window SHA-256."""
    if not image.is_file():
        die(f"Rootfs image not found: {image}")
    file_size = image.stat().st_size
    spec = board["userdata"]
    capacity = (spec["last_lba"] - spec["first_lba"] + 1) * spec.get("lba_bytes", 4096)
    if file_size > capacity:
        die(f"Rootfs image {file_size} bytes exceeds partition capacity {capacity} bytes")

    with image.open("rb") as f:
        hdr = f.read(4096)
        if len(hdr) != 4096 or hdr[:8] != b"SHNGROOT":
            die(f"{image}: invalid SHNGROOT magic {hdr[:8]!r}")
        if hashlib.sha256(hdr[:4064]).digest() != hdr[4064:4096]:
            die(f"{image}: SHNGROOT manifest SHA-256 mismatch")
        version, count, declared_size = struct.unpack_from("<IIQ", hdr, 8)
        if version not in (1, 2) or declared_size != file_size:
            die(f"{image}: unexpected SHNGROOT version={version} declared={declared_size} actual={file_size}")
        log(f"verify: SHNGROOT v{version}, {count} entries, {file_size} / {capacity} bytes ({file_size / (1<<30):.2f} GiB)")

        root_pins = board.get("root", {})
        for idx in range(count):
            raw_name, offset, size, blk, flags, expected_digest = struct.unpack_from("<32sQQII32s", hdr, 24 + 128 * idx)
            name = raw_name.rstrip(b"\0").decode("utf-8")
            if offset + size > file_size:
                die(f"{image}: entry {name} out of bounds ({offset:#x}+{size:#x} > {file_size:#x})")
            f.seek(offset)
            h = hashlib.sha256()
            rem = size
            while rem > 0:
                chunk = f.read(min(8 << 20, rem))
                if not chunk:
                    die(f"{image}: unexpected EOF while hashing {name}")
                h.update(chunk)
                rem -= len(chunk)
            got = h.digest()
            if got != expected_digest:
                die(f"{image}: entry {name} SHA-256 mismatch (got {got.hex()} != header {expected_digest.hex()})")
            pin = root_pins.get(name.lower() + "_image_sha256")
            if pin and got.hex() != pin:
                die(f"{image}: window {name} SHA-256 {got.hex()} != profile pin {pin}")
            log(f"verify: OK {name:16s} off={offset:#010x} size={size:12d} blk={blk} flags={flags} sha256={got.hex()[:16]}...")


def main() -> int:
    if platform.system() != "Linux":
        die(f"This script is for Linux hosts (detected {platform.system()}).")

    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--unixnu", type=Path, required=True, help="Path to UniXNU core checkout (e.g. /home/Tony/unixnu-local/src/UniXNU-clean)")
    ap.add_argument("--device", type=Path, required=True, help="Path to UniXNU-sheng device checkout")
    ap.add_argument("--os", dest="os_profile", default="macos-27.3-26C5035r", help="OS profile (default: macos-27.3-26C5035r)")
    ap.add_argument("--ipsw", default=None, help="Local IPSW path or URL (defaults to profile.toml [ipsw].url)")
    ap.add_argument("--restore-sparse", type=Path, default=None, help="Optional Android sparse userdata backup to extract OS/SystemOS/App raw DMGs locally")
    ap.add_argument("--with-policies", action="store_true", help="Generate VerifiedRoot .vroot hash tables and signed policy headers on Linux")
    ap.add_argument("--reuse-policies", action="store_true", help="Reuse existing verified-root-*/hashes.bin if present; do not regenerate policies")
    ap.add_argument("--zstd", action="store_true", help="Also write sparse-compressed userdata-root.img.zst")
    ap.add_argument("--dry-run", action="store_true", help="Check inputs and partition capacity without extracting or writing")
    ap.add_argument("--verify-only", type=Path, default=None, help="Only verify an existing userdata-root.img against board/profile pins")
    args = ap.parse_args()

    unixnu_core = args.unixnu.resolve()
    device_dir = args.device.resolve()
    sys.path.insert(0, str(unixnu_core / "scripts"))
    from unixnu import feeds, userdata
    from unixnu.config import Context, LOCAL_KINDS
    from unixnu.ipsw import Ipsw

    ns = types.SimpleNamespace(
        command="build",
        config=None,
        device=str(device_dir),
        os=args.os_profile,
        out=None,
        jobs=os.cpu_count() or 8,
        local=None,
        uefi=None,
        clang_bin=None,
        edk2=None,
        kernel_sdk=None,
        kernel_tools=None,
        kernelcache=None,
        skip_prelink=False,
        skip_preflight=False,
        kernel=None,
        kernel_arg=None,
        boot_menu_theme=None,
        trust_cache=None,
        owner_trust_cache=None,
        skip_setup=False,
        data_ramdisk=None,
        init_data=False,
        gpu_addon=None,
        unique_chip_id=None,
        ipsw=args.ipsw,
        dry_run=args.dry_run,
        object=[],
        target=None,
        local_module=[],
        defconfig="sheng_macos_defconfig",
    )
    for k in LOCAL_KINDS:
        setattr(ns, f"local_{k}", None)
    ctx = Context(ns)

    if args.verify_only:
        verify_shngroot_image(args.verify_only.resolve(), ctx.board)
        print("PASS: SHNGROOT verification succeeded")
        return 0

    lzfse_bin = ensure_lzfse()
    os.environ["PATH"] = str(Path(lzfse_bin).parent) + os.pathsep + os.environ.get("PATH", "")

    if args.restore_sparse:
        log(f"Restoring OS/SystemOS/App raw DMGs from sparse backup: {args.restore_sparse}")
        subprocess.run(
            [sys.executable, str(device_dir / "scripts/restore-macos-images.py"), str(args.restore_sparse.resolve())],
            cwd=unixnu_core,
            check=True,
        )

    if args.dry_run:
        userdata.build(ctx, dry_run=True)
        print("PASS: rootfs dry-run succeeded")
        return 0

    # Ensure IPSW windows are extracted and AEA-decrypted on Linux BEFORE calling userdata.build(ctx)
    source = Ipsw(ctx)
    window_images: list[tuple[str, Path]] = []
    for window in ctx.board["userdata"]["windows"]:
        name = window["name"]
        comp = window["component"]
        raw_cached = source.cache / f"{name}.raw.dmg"
        pin = ctx.board.get("root", {}).get(name.lower() + "_image_sha256")
        if raw_cached.is_file() and pin and sha256_file(raw_cached) == pin:
            log(f"window {name}: using verified {raw_cached.name}")
            window_images.append((name, raw_cached))
            continue
        member_path = source.extract(comp)
        if member_path.suffix == ".aea":
            plain = decrypt_aea_linux(member_path)
            window_images.append((name, plain))
        else:
            window_images.append((name, member_path))

    # Build or attach .vroot objects
    objects: list[str] = []
    if args.with_policies:
        ctx.modules = feeds.resolve(ctx)
        objects = generate_policies_linux(ctx, unixnu_core, window_images)
    elif args.reuse_policies:
        for window in ctx.board["userdata"]["windows"]:
            hpath = ctx.tree / f"build/verified-root-{window['name']}/hashes.bin"
            if hpath.is_file():
                objects.append(f"{window['name']}.vroot={hpath}")
            else:
                log(f"note: {hpath} not present; packing without {window['name']}.vroot")

    ctx.args.object = objects
    img_path = userdata.build(ctx, dry_run=False)
    verify_shngroot_image(img_path, ctx.board)

    if args.zstd:
        zst_path = img_path.with_suffix(".img.zst")
        log(f"compressing {img_path.name} -> {zst_path.name}")
        subprocess.run(["zstd", "-T0", "-3", "--sparse", "-f", str(img_path), "-o", str(zst_path)], check=True)
        log(f"compressed: {zst_path} ({zst_path.stat().st_size} bytes, sha256={sha256_file(zst_path)})")

    print(f"PASS: Linux rootfs built and verified at {img_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
