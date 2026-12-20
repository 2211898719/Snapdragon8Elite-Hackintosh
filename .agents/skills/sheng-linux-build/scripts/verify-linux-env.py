#!/usr/bin/env python3
"""Preflight checker for zero-Xcode Linux builds of Xiaomi Pad 6S Pro (sheng) macOS 27.3 boot.img & rootfs."""
from __future__ import annotations

import argparse
import os
import platform
import re
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path


class Checker:
    def __init__(self) -> None:
        self.fails = 0
        self.warns = 0

    def ok(self, msg: str) -> None:
        print(f"OK    {msg}")

    def warn(self, msg: str) -> None:
        self.warns += 1
        print(f"WARN  {msg}")

    def fail(self, msg: str, fix: str = "") -> None:
        self.fails += 1
        print(f"FAIL  {msg}")
        if fix:
            print(f"      FIX: {fix}")


def run_out(cmd: list[str], env: dict[str, str] | None = None, input_text: str | None = None) -> tuple[int, str]:
    try:
        r = subprocess.run(cmd, env=env, input=input_text, capture_output=True, text=True, timeout=30)
        return r.returncode, (r.stdout + "\n" + r.stderr).strip()
    except (OSError, subprocess.SubprocessError) as e:
        return 127, str(e)


def find_exe(name: str, extra_dirs: list[Path]) -> Path | None:
    for d in extra_dirs:
        cand = d / name
        if cand.is_file() and os.access(cand, os.X_OK):
            return cand
    found = shutil.which(name)
    return Path(found) if found else None


def check_host(c: Checker, min_gb: int, check_path: Path) -> None:
    if platform.system() != "Linux":
        c.fail(f"Host OS is {platform.system()}, expected Linux", "Run this preflight on a glibc Linux host.")
    else:
        libc = platform.libc_ver()[0]
        if libc != "glibc":
            c.fail(f"C library is {libc!r}, expected glibc", "Use a glibc Linux distribution (Debian/Ubuntu/Fedora/Arch/openSUSE).")
        else:
            c.ok(f"Linux {platform.machine()} ({libc} {platform.libc_ver()[1]})")

    if sys.version_info >= (3, 11):
        c.ok(f"Python {sys.version_info.major}.{sys.version_info.minor}.{sys.version_info.micro}")
    else:
        c.fail(f"Python {sys.version_info.major}.{sys.version_info.minor} < 3.11", "Install Python 3.11 or newer.")

    probe = check_path if check_path.exists() else Path.cwd()
    free_gb = shutil.disk_usage(probe).free // (1024**3)
    if free_gb >= min_gb:
        c.ok(f"Free disk at {probe}: {free_gb} GiB (>= {min_gb} GiB)")
    else:
        c.warn(f"Free disk at {probe}: {free_gb} GiB (recommended >= {min_gb} GiB)")


def check_kernel_toolchain(c: Checker, local_root: Path, toolchain_root: Path, extra_dirs: list[Path], mode: str) -> None:
    # Detect CLT prefix (either Mode A unixnu-local/toolchain or Mode B /opt/unixnu-linux)
    clt_candidates = [
        local_root / "toolchain/CommandLineTools/usr",
        toolchain_root / "CommandLineTools/usr",
    ]
    clt = next((p for p in clt_candidates if (p / "bin/ld").is_file()), None)
    if clt is None:
        c.fail(
            "cctools-port CommandLineTools/usr/bin/ld not found",
            "Run: sudo python3 UniXNU/scripts/linux/setup-toolchain.py /opt/unixnu-linux",
        )
    else:
        rc, out = run_out([str(clt / "bin/ld"), "-v"])
        if "ld64-956.6" in out:
            c.ok(f"Kernel linker: {clt / 'bin/ld'} (ld64-956.6)")
        elif "ld64-609" in out:
            c.fail(
                f"Kernel linker is ld64-609 ({clt / 'bin/ld'}) which corrupts XNU links",
                "Rebuild cctools-port at tag 1030.6.3-ld64-956.6 via setup-toolchain.py.",
            )
        else:
            c.warn(f"Kernel linker version unrecognized ({out.splitlines()[0] if out else rc}); expected ld64-956.6")

    # Check XNU-patched clang (__builtin_xnu_type_summary)
    xnu_clang_candidates = [
        Path(os.environ["CROSS_CLANG"]) if os.environ.get("CROSS_CLANG") else Path("/nonexistent"),
        local_root / "toolchain/llvm/bin/clang",
        toolchain_root / "llvm/bin/clang",
    ]
    xnu_clang = next((p for p in xnu_clang_candidates if p.is_file()), None)
    if xnu_clang is None:
        c.fail(
            "XNU-patched clang not found",
            "Build patched clang-24 via UniXNU/scripts/linux/setup-toolchain.py (applies llvm-xnu-builtin-type.patch).",
        )
    else:
        rc, out = run_out(
            [str(xnu_clang), "-target", "arm64e-apple-ios27.0", "-E", "-"],
            input_text="#if __has_builtin(__builtin_xnu_type_summary)\nOK_XNU_BUILTIN\n#endif\n",
        )
        if rc == 0 and "OK_XNU_BUILTIN" in out:
            c.ok(f"XNU clang has __builtin_xnu_type_summary: {xnu_clang}")
        else:
            c.fail(
                f"{xnu_clang} lacks __builtin_xnu_type_summary",
                "Rebuild LLVM with UniXNU/scripts/linux/llvm-xnu-builtin-type.patch.",
            )

    # Check CLT wrappers
    if clt is not None:
        for w in ("clang", "clang++", "xcrun", "codesign"):
            p = clt / "bin" / w
            if p.is_file() and os.access(p, os.X_OK):
                c.ok(f"CLT wrapper: {p}")
            else:
                c.fail(f"Missing CLT wrapper: {p}", "See references/toolchain-bootstrap.md to install CLT wrappers.")

    # Full from-scratch XNU needs migcom + iig
    if mode == "bootstrap":
        migcom = next((p / "libexec/migcom" for p in clt_candidates if (p / "libexec/migcom").is_file()), None)
        iig = next(
            (p for p in (toolchain_root / "XcodeDefault.xctoolchain/usr/bin/iig", local_root / "toolchain/XcodeDefault.xctoolchain/usr/bin/iig") if p.is_file()),
            None,
        )
        if migcom:
            c.ok(f"migcom: {migcom}")
        else:
            c.fail("migcom missing (required for from-scratch XNU build)", "Run UniXNU/scripts/linux/setup-toolchain.py.")
        if iig:
            c.ok(f"iig: {iig}")
        else:
            c.fail("iig missing (required for from-scratch XNU build)", "Run UniXNU/scripts/linux/setup-toolchain.py.")


def check_userspace_and_payload(c: Checker, local_root: Path, extra_dirs: list[Path]) -> None:
    # Userspace Darwin wrappers + lld-24
    for tool_name, hint in (
        ("darwin-cc", "Install darwin-cc wrapper (see references/toolchain-bootstrap.md)"),
        ("darwin-cxx", "Install darwin-cxx wrapper (see references/toolchain-bootstrap.md)"),
        ("ld64.lld", "Install lld-24 ld64.lld wrapper (see references/toolchain-bootstrap.md)"),
        ("TianoCompress", "Build EDK II BaseTools/Source/C/bin/TianoCompress"),
        ("mcopy", "Install mtools (apt install mtools)"),
        ("mformat", "Install mtools (apt install mtools)"),
        ("dtc", "Install device-tree-compiler (apt install device-tree-compiler)"),
        ("fdtget", "Install device-tree-compiler (apt install device-tree-compiler)"),
        ("fdtput", "Install device-tree-compiler (apt install device-tree-compiler)"),
        ("llvm-objdump", "Install LLVM tools"),
        ("llvm-nm", "Install LLVM tools"),
        ("llvm-strings", "Install LLVM tools"),
        ("llvm-strip", "Install LLVM tools"),
        ("llvm-objcopy", "Install LLVM tools"),
        ("zstd", "Install zstd (apt install zstd)"),
    ):
        found = find_exe(tool_name, extra_dirs)
        if found:
            c.ok(f"{tool_name}: {found}")
        else:
            c.fail(f"Missing tool: {tool_name}", hint)

    lld = find_exe("ld64.lld", extra_dirs)
    if lld:
        rc, out = run_out([str(lld), "--version"])
        m = re.search(r"(\d+)\.\d+", out)
        major = int(m.group(1)) if m else 0
        if major >= 24:
            c.ok(f"ld64.lld major={major} (arm64e chained fixups supported)")
        else:
            c.warn(f"ld64.lld version is {out!r}; arm64e Mach-O userspace linking was verified with LLD >= 24")

    # Rust 1.98.0 + rust-src
    cargo_bin = Path.home() / ".cargo/bin"
    rustup = find_exe("rustup", [cargo_bin, *extra_dirs])
    if rustup:
        rc, out = run_out([str(rustup), "toolchain", "list"])
        if "1.98.0" in out:
            c.ok("Rust toolchain 1.98.0 installed")
        else:
            c.warn("Rust 1.98.0 not listed (only needed if rebuilding libadreno_metal_bridge.a): rustup toolchain install 1.98.0 --profile minimal --component rust-src")
    else:
        c.warn("rustup not found (only needed if rebuilding Rust metal2vulkan bridge)")

    # SDKs
    macos_sdk = Path(os.environ.get("UNIXNU_MACOS_SDKROOT", str(local_root / "sdk/MacOSX.sdk")))
    ios_sdk = Path(os.environ.get("UNIXNU_SDKROOT", str(local_root / "kernel-seed/iphoneos-sdk")))
    if (macos_sdk / "usr/include").is_dir():
        c.ok(f"MacOSX.sdk headers present: {macos_sdk}")
    else:
        c.fail(f"MacOSX.sdk missing at {macos_sdk}", "Stage MacOSX.sdk headers/TBDs or set UNIXNU_MACOS_SDKROOT.")
    if (ios_sdk / "usr/include").is_dir() or (ios_sdk / "System/Library/Frameworks/Kernel.framework").is_dir():
        c.ok(f"iPhoneOS SDK / fakeroot present: {ios_sdk}")
    else:
        c.warn(f"iPhoneOS SDK not found at {ios_sdk} (ok if building XNU from scratch with fakeroot, required for kernel-seed mode)")


def check_rootfs_tools(c: Checker, toolchain_root: Path, extra_dirs: list[Path]) -> None:
    lzfse = find_exe("lzfse", [toolchain_root / "bin", *extra_dirs])
    if lzfse:
        c.ok(f"lzfse: {lzfse}")
    else:
        c.fail(
            "lzfse not found (required by udif.py & kernelcache decompression on Linux)",
            "Build https://github.com/lzfse/lzfse (commit e634ca58b4821d9f3d560cdc6df5dec02ffc93fd) or run setup-toolchain.py.",
        )

    ipsw = find_exe("ipsw", [Path.home() / ".local/bin", *extra_dirs])
    if ipsw:
        c.ok(f"ipsw (Linux AEA decrypt): {ipsw}")
    else:
        c.warn(
            "ipsw CLI not found (required to decrypt .dmg.aea from fresh IPSW on Linux; not needed if using --restore-sparse or cached .raw.dmg). "
            "Install blacktop/ipsw Linux release binary into ~/.local/bin/ipsw."
        )

    openssl = find_exe("openssl", extra_dirs)
    if openssl:
        c.ok(f"openssl: {openssl}")
    else:
        c.fail("openssl CLI not found", "Install openssl (apt install openssl).")

    evp_candidates = [
        Path("/usr/include/openssl/evp.h"),
        Path("/usr/local/include/openssl/evp.h"),
        Path.home() / "unixnu-local/tools/sysroot/usr/include/openssl/evp.h",
    ]
    evp = next((p for p in evp_candidates if p.is_file()), None)
    if evp:
        c.ok(f"OpenSSL 3 headers: {evp}")
    else:
        c.fail("OpenSSL 3 development headers (openssl/evp.h) not found", "Install libssl-dev (apt install libssl-dev).")

    host_cc = find_exe("cc", extra_dirs) or find_exe("gcc", extra_dirs) or find_exe("clang", extra_dirs)
    if host_cc:
        c.ok(f"Host C compiler (for Linux ELF VerifiedRoot library): {host_cc}")
    else:
        c.fail("No Linux host C compiler found", "Install build-essential or clang.")


def check_repo_invariants(c: Checker, device_dir: Path) -> None:
    if not device_dir.is_dir():
        c.warn(f"Device repo not found at {device_dir} (pass --device PATH to check RootLayout.h & board.toml)")
        return
    rl = device_dir / "drivers/ShengUfs/RootLayout.h"
    if rl.is_file():
        txt = rl.read_text(errors="replace")
        if 'static const char wanted[] = "macos";' in txt:
            c.ok(f"Dual-boot invariant: {rl} targets \"macos\"")
        else:
            c.fail(
                f"{rl} does NOT target \"macos\" (risk of overwriting/mounting Linux userdata!)",
                'Patch static const char wanted[] = "userdata"; -> "macos"; in drivers/ShengUfs/RootLayout.h.',
            )
    bt = device_dir / "board.toml"
    if bt.is_file():
        data = tomllib.loads(bt.read_text())
        ud = data.get("userdata", {})
        fl, ll, lb = ud.get("first_lba"), ud.get("last_lba"), ud.get("lba_bytes", 4096)
        if fl and ll and ll > fl:
            cap_gib = ((ll - fl + 1) * lb) / (1024**3)
            c.ok(f"board.toml [userdata]: first_lba={fl} last_lba={ll} lba_bytes={lb} ({cap_gib:.2f} GiB)")
        else:
            c.fail(f"Invalid [userdata] geometry in {bt}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--mode", choices=("incremental", "bootstrap", "rootfs", "all"), default="all")
    ap.add_argument("--local-root", type=Path, default=Path(os.environ.get("UNIXNU_LOCAL", str(Path.home() / "unixnu-local"))))
    ap.add_argument("--toolchain", type=Path, default=Path(os.environ.get("UNIXNU_TOOLCHAIN", "/opt/unixnu-linux")))
    ap.add_argument("--device", type=Path, default=None, help="Path to UniXNU-sheng checkout")
    args = ap.parse_args()

    local_root = args.local_root.expanduser()
    toolchain_root = args.toolchain.expanduser()
    device_dir = args.device or (local_root / "src/UniXNU-sheng")
    extra_dirs = [
        local_root / "toolchain/CommandLineTools/usr/bin",
        toolchain_root / "CommandLineTools/usr/bin",
        local_root / "bin",
        local_root / "tools/llvm/bin",
        local_root / "tools/sysroot/usr/bin",
        toolchain_root / "bin",
    ]

    c = Checker()
    min_gb = 60 if args.mode in ("rootfs", "bootstrap", "all") else 20
    check_host(c, min_gb, local_root if local_root.exists() else Path.cwd())

    if args.mode in ("incremental", "bootstrap", "all"):
        check_kernel_toolchain(c, local_root, toolchain_root, extra_dirs, args.mode)
        check_userspace_and_payload(c, local_root, extra_dirs)

    if args.mode in ("rootfs", "all"):
        check_rootfs_tools(c, toolchain_root, extra_dirs)

    check_repo_invariants(c, device_dir)

    print(f"\nSUMMARY: {c.fails} FAIL, {c.warns} WARN")
    return 0 if c.fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
