#!/usr/bin/env python3
"""Post-build verification gates for Xiaomi Pad 6S Pro (sheng) boot.img, payload.img, NativeUfs.late.o, and rootfs."""
from __future__ import annotations

import argparse
import hashlib
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

MAX_BOOT_IMG_BYTES = 202_375_168


def fail(msg: str) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)
    raise SystemExit(1)


def ok(msg: str) -> None:
    print(f"PASS: {msg}")


def parse_adt(buf: bytes, off: int = 0, prefix: str = "") -> tuple[dict[str, dict[str, bytes]], int]:
    np, nc = struct.unpack_from("<II", buf, off)
    off += 8
    props: dict[str, bytes] = {}
    for _ in range(np):
        name = buf[off : off + 32].split(b"\0", 1)[0].decode("latin1")
        sz = struct.unpack_from("<I", buf, off + 32)[0] & 0x7FFFFFFF
        props[name] = buf[off + 36 : off + 36 + sz]
        off += 36 + ((sz + 3) & ~3)
    node_name = props.get("name", b"?").rstrip(b"\0").decode("latin1")
    path = f"{prefix}/{node_name}"
    out = {path: props}
    for _ in range(nc):
        ch, off = parse_adt(buf, off, path)
        out.update(ch)
    return out, off


def check_native_ufs(native_ufs_o: Path, objdump: str) -> None:
    if not native_ufs_o.is_file():
        fail(f"NativeUfs.late.o not found: {native_ufs_o}")
    dis = subprocess.check_output([objdump, "-d", str(native_ufs_o)], text=True)
    if "findRootLayout" not in dis:
        fail(f"findRootLayout symbol missing from {native_ufs_o}")
    start = dis.index("findRootLayout")
    end = dis.find("\n\n", start)
    body = dis[start:end] if end != -1 else dis[start : start + 8000]
    for hx in ("#0x6d", "#0x61", "#0x63", "#0x6f", "#0x73"):
        if hx not in body:
            fail(f"NativeUfs.late.o findRootLayout missing dual-boot 'macos' compare {hx}")
    ok(f"NativeUfs.late.o findRootLayout compares against m-a-c-o-s")


def check_boot_and_payload(args: argparse.Namespace) -> None:
    boot_img: Path = args.boot_img
    if not boot_img.is_file():
        fail(f"boot.img not found: {boot_img}")
    raw = boot_img.read_bytes()
    size = len(raw)
    if size > MAX_BOOT_IMG_BYTES:
        fail(f"boot.img size {size} exceeds hard limit {MAX_BOOT_IMG_BYTES}")
    if raw[:8] != b"ANDROID!":
        fail(f"boot.img missing ANDROID! magic ({raw[:8]!r})")
    k_sz, _, r_sz, _, s_sz, _, _, page, version, _ = struct.unpack_from("<10I", raw, 8)
    if version != 0 or page < 2048 or (page & (page - 1)):
        fail(f"boot.img invalid v0 header (version={version}, page={page})")
    ok(f"boot.img header v0 valid, size={size} bytes (<= {MAX_BOOT_IMG_BYTES}), kernel={k_sz}, ramdisk={r_sz}, second={s_sz}")

    if not args.payload_img:
        return
    pimg: Path = args.payload_img
    if not pimg.is_file():
        fail(f"payload.img not found: {pimg}")
    mcopy = shutil.which("mcopy") or str(Path.home() / "unixnu-local/bin/mcopy")

    with tempfile.TemporaryDirectory() as tmp:
        td = Path(tmp)
        toml_p = td / "unixnu.toml"
        adt_p = td / "kernel.macho.adt"
        subprocess.run([mcopy, "-i", str(pimg), "::/EFI/UniXNU/unixnu.toml", str(toml_p)], check=True)
        subprocess.run([mcopy, "-i", str(pimg), "::/EFI/UniXNU/Payloads/kernel.macho.adt", str(adt_p)], check=True)

        toml_text = toml_p.read_text()
        blocks = toml_text.split("[[entry]]")
        if len(blocks) < 2:
            fail("unixnu.toml has no [[entry]] blocks")
        xnu_block = blocks[1]
        if "data-reset=" in xnu_block:
            fail("Default [[entry]] in unixnu.toml contains forbidden data-reset=")
        for req in ("enable-jobs=com.openssh.sshd", "ci-mps=0"):
            if req not in xnu_block:
                fail(f"Default [[entry]] missing required arg {req!r}")
        for line in xnu_block.splitlines():
            if line.startswith("args = "):
                val = line.split('"', 1)[1].rsplit('"', 1)[0]
                if len(val.encode()) >= 1000:
                    fail(f"Default XNU args length {len(val.encode())} >= 1000 bytes (DarwinBoot limit)")
                ok(f"unixnu.toml default entry safe (args len={len(val.encode())} < 1000, no data-reset=)")

        nodes, _ = parse_adt(adt_p.read_bytes())
        root = nodes.get("/device-tree", {})
        chosen = nodes.get("/device-tree/chosen", {})
        sn = root.get("serial-number", b"").rstrip(b"\0").decode("latin1")
        ecid = chosen.get("unique-chip-id", b"").hex()
        mem_sz = struct.unpack("<Q", chosen["darwinboot-memory-size"])[0]
        wifi_mac = chosen.get("mac-address-wifi0", b"").hex()
        ok(f"ADT: serial={sn!r}, ecid={ecid}, darwinboot-memory-size={hex(mem_sz)}, mac-address-wifi0={wifi_mac}")

        if args.expected_mem_size and mem_sz != int(args.expected_mem_size, 0):
            fail(f"ADT darwinboot-memory-size {hex(mem_sz)} != {args.expected_mem_size}")
        if args.expected_ecid and ecid != args.expected_ecid:
            fail(f"ADT ECID {ecid} != {args.expected_ecid}")
        if args.expected_serial and sn != args.expected_serial:
            fail(f"ADT serial-number {sn!r} != {args.expected_serial!r}")
        if args.expected_wifi_mac and wifi_mac != args.expected_wifi_mac:
            fail(f"ADT mac-address-wifi0 {wifi_mac} != {args.expected_wifi_mac}")

        if args.gpuaddon:
            gpu_p = td / "kernel.macho.gpuaddon"
            subprocess.run([mcopy, "-i", str(pimg), "::/EFI/UniXNU/Payloads/kernel.macho.gpuaddon", str(gpu_p)], check=True)
            exp = hashlib.sha256(args.gpuaddon.read_bytes()).hexdigest()
            got = hashlib.sha256(gpu_p.read_bytes()).hexdigest()
            if got != exp:
                fail(f"Payload gpuaddon SHA-256 mismatch: payload={got[:16]} != expected={exp[:16]}")
            ok(f"Payload gpuaddon SHA-256 exact match ({got[:16]}...)")

        if args.trustcache:
            tc_p = td / "kernel.macho.trustcache"
            subprocess.run([mcopy, "-i", str(pimg), "::/EFI/UniXNU/Payloads/kernel.macho.trustcache", str(tc_p)], check=True)
            exp = hashlib.sha256(args.trustcache.read_bytes()).hexdigest()
            got = hashlib.sha256(tc_p.read_bytes()).hexdigest()
            if got != exp:
                fail(f"Payload trustcache SHA-256 mismatch: payload={got[:16]} != expected={exp[:16]}")
            ok(f"Payload trustcache SHA-256 exact match ({got[:16]}...)")


def check_rootfs(rootfs_img: Path, board_toml: Path | None, profile_toml: Path | None) -> None:
    if not rootfs_img.is_file():
        fail(f"rootfs image not found: {rootfs_img}")
    size = rootfs_img.stat().st_size
    with rootfs_img.open("rb") as f:
        hdr = f.read(4096)
    if hdr[:8] != b"SHNGROOT":
        fail(f"{rootfs_img}: invalid SHNGROOT magic {hdr[:8]!r}")
    if hashlib.sha256(hdr[:4064]).digest() != hdr[4064:4096]:
        fail(f"{rootfs_img}: SHNGROOT header SHA-256 mismatch")
    version, count, declared = struct.unpack_from("<IIQ", hdr, 8)
    if version not in (1, 2) or declared != size:
        fail(f"{rootfs_img}: SHNGROOT version={version} declared={declared} != file size {size}")

    if board_toml and board_toml.is_file():
        ud = tomllib.loads(board_toml.read_text()).get("userdata", {})
        cap = (ud["last_lba"] - ud["first_lba"] + 1) * ud.get("lba_bytes", 4096)
        if size > cap:
            fail(f"rootfs size {size} exceeds board.toml [userdata] capacity {cap}")
        ok(f"rootfs fits board.toml partition ({size} <= {cap} bytes)")

    root_pins = {}
    if profile_toml and profile_toml.is_file():
        root_pins = tomllib.loads(profile_toml.read_text()).get("root", {})

    for idx in range(count):
        raw_name, offset, esize, blk, flags, digest = struct.unpack_from("<32sQQII32s", hdr, 24 + 128 * idx)
        name = raw_name.rstrip(b"\0").decode("utf-8")
        pin = root_pins.get(name.lower() + "_image_sha256")
        if pin and digest.hex() != pin:
            fail(f"rootfs entry {name} header sha256 {digest.hex()} != profile pin {pin}")
        ok(f"rootfs entry {name:14s} off={offset:#010x} size={esize:12d} blk={blk} flags={flags} sha256={digest.hex()[:16]}...")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--boot-img", type=Path, default=None)
    ap.add_argument("--payload-img", type=Path, default=None)
    ap.add_argument("--native-ufs-o", type=Path, default=None)
    ap.add_argument("--gpuaddon", type=Path, default=None)
    ap.add_argument("--trustcache", type=Path, default=None)
    ap.add_argument("--rootfs-img", type=Path, default=None)
    ap.add_argument("--board-toml", type=Path, default=None)
    ap.add_argument("--profile-toml", type=Path, default=None)
    ap.add_argument("--expected-serial", default=None)
    ap.add_argument("--expected-ecid", default=None)
    ap.add_argument("--expected-mem-size", default="0x280000000")
    ap.add_argument("--expected-wifi-mac", default=None)
    args = ap.parse_args()

    if not any((args.boot_img, args.native_ufs_o, args.rootfs_img)):
        ap.error("Specify at least one of --boot-img, --native-ufs-o, or --rootfs-img")

    if args.native_ufs_o:
        objdump = shutil.which("llvm-objdump") or str(Path.home() / "unixnu-local/tools/llvm/bin/llvm-objdump")
        check_native_ufs(args.native_ufs_o, objdump)

    if args.boot_img:
        check_boot_and_payload(args)

    if args.rootfs_img:
        check_rootfs(args.rootfs_img, args.board_toml, args.profile_toml)

    print("PASS: all gates succeeded")
    return 0


if __name__ == "__main__":
    sys.exit(main())
