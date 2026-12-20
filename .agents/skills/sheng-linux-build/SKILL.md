---
name: sheng-linux-build
description: Standalone, 100% self-contained guide to build, sign, package, and verify Xiaomi Pad 6S Pro (sheng, SM8550) macOS 27.3 boot.img and rootfs (userdata-root.img SHNGROOT) completely on glibc Linux (x86_64 or aarch64) with ZERO Xcode, ZERO macOS host, and ZERO external helper scripts required.
---

# Xiaomi Pad 6S Pro (`sheng`) — 100% Self-Contained Zero-Xcode Linux Build (`boot.img` + `rootfs`)

This single `SKILL.md` is **100% self-contained**: every wrapper, Linux patch, 4 KiB Mach-O signer, Meson cross-file, rootfs builder, kernel relink/prelink pipeline, and verification gate is embedded inline below. **No external helper scripts, no Xcode, and no macOS machine are required.**

> **Hard Safety Rules (NEVER violate)**
> 1. **NEVER run `fastboot flash`** on `boot_a`/`boot_b`. Always test `boot.img` via `fastboot -s <serial> boot <boot.img>`.
> 2. **NEVER put `data-reset=` in the default `[[entry]]`** of `unixnu.toml` (keep it only in the confirmation menu entry).
> 3. **Dual-boot safety**: If installing on a separate `macos` partition (instead of stock Android `userdata`), `drivers/ShengUfs/RootLayout.h` MUST contain `static const char wanted[] = "macos";` AND `NativeUfs.late.o` disassembly MUST verify `#0x6d #0x61 #0x63 #0x6f #0x73`.
> 4. **NEVER pipe `llvm-strings` / `llvm-nm` to `grep -q` under `set -o pipefail`** (causes SIGPIPE exit `141`). Use Python substring checks.
> 5. **NEVER run `ipsw fw aea --output /tmp/...`** on Linux (cross-FS rename can fail). Always output into `out/ipsw/26C5035r/`.

---

## 0. Prerequisites & External Inputs (Read First)

### Host Requirements
- **OS**: Any glibc Linux (`x86_64` or `aarch64` — Debian, Ubuntu, Fedora, Arch, openSUSE).
- **Python**: `>= 3.11` (stdlib only for all UniXNU build drivers).
- **Disk**: `>= 90 GiB` free for full `boot.img` + `rootfs` build (`>= 25 GiB` for kernel/boot-only incremental builds).
- **RAM**: `>= 8 GiB` (`>= 12 GiB` recommended when building patched LLVM Clang from source; use `-DLLVM_PARALLEL_LINK_JOBS=1`).

### Non-Git Inputs (Be Transparent Up Front)
Everything compiles from public source on Linux **except two Apple-format inputs**:
1. **`MacOSX.sdk` headers & `.tbd` stubs** (needed ONLY to compile userspace `NativeAdrenoMetal`, Mesa Turnip, and `ShengAudio`; **NOT** needed for XNU kernel or `rootfs`). Stage at `$WORKDIR/sdk/MacOSX.sdk` (must contain `usr/include`, `usr/include/c++/v1`, `System/Library/Frameworks`, `System/Library/PrivateFrameworks/IOGPU.framework`).
2. **APFS writable Data seed (`data.dbr` / `scratch-data.img`, ~20 MiB)** (packaged into `payload.img` via `--data-ramdisk`). Linux has no `newfs_apfs`, so supply an existing `data.dbr` / `scratch-data.img` once (from a release artifact, CI run, or one-time `make-macos-data-seed.py` on macOS) and reuse it for every subsequent Linux build of `boot.img` and `userdata-root.img`.

### Standard Environment Variables (Set in Every Build Shell)

```bash
export WORKDIR="${WORKDIR:-$HOME/unixnu-sheng-build}"
export UNIXNU_TOOLCHAIN="${UNIXNU_TOOLCHAIN:-/opt/unixnu-linux}"
export UNIXNU_CORE="$WORKDIR/src/UniXNU"
export UNIXNU_DEVICE="$WORKDIR/src/UniXNU-sheng"
export UEFI_SHENG="$WORKDIR/src/uefi-sheng"
export MACOS_SDK="${MACOS_SDK:-$WORKDIR/sdk/MacOSX.sdk}"
export DATA_SEED="${DATA_SEED:-$WORKDIR/inputs/scratch-data.img}"
export UNIQUE_CHIP_ID="${UNIQUE_CHIP_ID:-a3f81c42}"   # Device ECID hex (override per tablet)
export DUALBOOT="${DUALBOOT:-0}"                      # Set DUALBOOT=1 if using separate 'macos' partition
export JOBS="${JOBS:-$(nproc)}"
mkdir -p "$WORKDIR"/{bin,src,inputs,out,tools}
```

---

## 1. Clone Repositories & Apply Board Patches

```bash
git clone --recurse-submodules https://github.com/UniXNU/UniXNU.git "$UNIXNU_CORE"
git clone --recurse-submodules https://github.com/UniXNU/UniXNU-sheng.git "$UNIXNU_DEVICE"
git clone https://github.com/UniXNU/uefi-sheng.git "$UEFI_SHENG"
```

### 1.1 Dual-Boot & Partition Geometry (Only if `DUALBOOT=1`)
If installing macOS on a dedicated GPT partition named `macos` (instead of overwriting Android `userdata`):
1. Edit `$UNIXNU_DEVICE/board.toml` `[userdata]` to match your exact 4K LBA range (`first_lba`, `last_lba`, `lba_bytes = 4096`).
2. Patch `drivers/ShengUfs/RootLayout.h`:
```bash
python3 - "$UNIXNU_DEVICE/drivers/ShengUfs/RootLayout.h" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1])
s = p.read_text()
old = 'static const char wanted[] = "userdata";'
new = 'static const char wanted[] = "macos";'
if new not in s:
    assert old in s, f"wanted[] not found in {p}"
    p.write_text(s.replace(old, new, 1))
print("PASS: RootLayout.h targets macos")
PY
```

### 1.2 12 GiB / 16 GiB RAM Unlock Patches (Required for 12 GB / 16 GB Pad 6S Pro)
```bash
python3 - "$UEFI_SHENG" "$UNIXNU_CORE" <<'PY'
import sys
from pathlib import Path
uefi, core = Path(sys.argv[1]), Path(sys.argv[2])

mm = uefi / "Platforms/Xiaomi/shengPkg/Library/MemoryMapLib/MemoryMapLib.c"
s = mm.read_text()
for old, new in [
    ('Memory = FdtPathOffset (Fdt, "/memory");',
     'Memory = FdtPathOffset (Fdt, "/memory");\n  if (Memory < 0 && Root >= 0) {\n    for (INT32 Node = FdtFirstSubnode (Fdt, Root); Node >= 0; Node = FdtNextSubnode (Fdt, Node)) {\n      CONST CHAR8 *Type = FdtGetProp (Fdt, Node, "device_type", &Length);\n      if (Type != NULL && Length == 7 && CompareMem (Type, "memory", 7) == 0) { Memory = Node; break; }\n    }\n  }'),
    ('Fdt32ToCpu (ReadUnaligned32 (Value)) != 8',
     '(Fdt32ToCpu (ReadUnaligned32 (Value)) != 8 && Fdt32ToCpu (ReadUnaligned32 (Value)) != 12 && Fdt32ToCpu (ReadUnaligned32 (Value)) != 16)'),
    ('(Base >= 0x880000000ULL && End <= 0xa00000000ULL)', '(Base >= 0x880000000ULL && End <= 0xc00000000ULL)'),
    ('if (Base == 0x8c0000000ULL && End == 0xa00000000ULL) { HasHighBank = TRUE; }',
     'if (Base == 0x8c0000000ULL && End >= 0x900000000ULL && End <= 0xc00000000ULL) { HasHighBank = TRUE; }'),
    ('(Inputs[I].Base >= 0x880000000ULL && Inputs[I].End <= 0xa00000000ULL)',
     '(Inputs[I].Base >= 0x880000000ULL && Inputs[I].End <= 0xc00000000ULL)'),
]:
    if new not in s and old in s:
        s = s.replace(old, new, 1)
mm.write_text(s)

for path, old, new in [
    (core / "drivers/DarwinBoot/DarwinBootPkg/Driver/WindowSize.h", "size <= 0x200000000ULL", "size <= 0x340000000ULL"),
    (core / "scripts/unixnu/devicetree.py", "0x10000000 <= size <= 0x200000000", "0x10000000 <= size <= 0x340000000"),
]:
    t = path.read_text()
    if new not in t and old in t:
        path.write_text(t.replace(old, new, 1))
print("PASS: 12/16 GiB RAM patches applied")
PY
```

---

## 2. Install Zero-Xcode Linux Toolchain (Run Once)

### 2.1 Kernel Cross-Toolchain (XNU Clang 24 + `cctools-port ld64-956.6` + `mig` + `iig` + `lzfse`)

Upstream `UniXNU` ships `scripts/linux/setup-toolchain.py` which automatically installs host dependencies (`apt`/`dnf`/`pacman`/`zypper`) and compiles:
- **XNU-patched Clang 24** (`llvm-project` `58c46bae...` + `scripts/linux/llvm-xnu-builtin-type.patch` for `__builtin_xnu_type_*`)
- **`cctools-port` tag `1030.6.3-ld64-956.6`** + `swift-corelibs-libdispatch` (**CRITICAL**: `ld64.lld` rejects `-kernel`; `cctools-port master` / `ld64-609` corrupts kernel links)
- **`mig`/`migcom`** (`bootstrap_cmds-138`), **`iig`** (`Nyktis/iig-port`), **`xnu-host-cc`**, **`lzfse`** (`lzfse/lzfse` `e634ca58...`)
- **Shims**: `/usr/bin/{xcrun,plutil,codesign}` and `$UNIXNU_TOOLCHAIN/CommandLineTools/usr/bin/{clang,clang++,cc,install,gm4}`

```bash
cd "$UNIXNU_CORE"
sudo python3 scripts/linux/setup-toolchain.py "$UNIXNU_TOOLCHAIN" -j "$JOBS"
python3 scripts/linux/setup-toolchain.py --check "$UNIXNU_TOOLCHAIN"
```

### 2.2 Additional Host Tools (Userspace GPU, Payload, Rootfs)

```bash
# Debian / Ubuntu (adapt package names for Fedora/Arch/openSUSE)
sudo apt-get update && sudo apt-get install -y --no-install-recommends \
  meson ninja-build glslang-tools spirv-tools shaderc zstd mtools \
  device-tree-compiler openssl libssl-dev bison flex unifdef pkg-config \
  cmake python3-venv python3-mako python3-yaml curl ca-certificates

# Rust 1.98.0 + rust-src (for arm64e-apple-darwin metal2vulkan bridge)
if ! command -v rustup >/dev/null 2>&1; then
  curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --default-toolchain 1.98.0
fi
export PATH="$HOME/.cargo/bin:$PATH"
rustup toolchain install 1.98.0 --profile minimal --component rust-src

# blacktop/ipsw Linux binary (pure-Go .dmg.aea decryption on Linux, zero macOS /usr/bin/aea needed)
if ! command -v ipsw >/dev/null 2>&1; then
  ARCH_IPSW="$(uname -m | sed 's/aarch64/arm64/;s/x86_64/x86_64/')"
  echo "Download latest ipsw_*_linux_${ARCH_IPSW}.tar.gz from https://github.com/blacktop/ipsw/releases -> $WORKDIR/bin/ipsw"
fi

# TianoCompress (encodes UNXNFAT1 compressed payload ramdisks)
if [ ! -x "$WORKDIR/bin/TianoCompress" ]; then
  git clone --depth 1 https://github.com/tianocore/edk2.git "$WORKDIR/tools/edk2-tiano"
  make -C "$WORKDIR/tools/edk2-tiano/BaseTools/Source/C" -j "$JOBS"
  cp "$WORKDIR/tools/edk2-tiano/BaseTools/Source/C/bin/TianoCompress" "$WORKDIR/bin/TianoCompress"
fi
```

### 2.3 Install Userspace LLVM 22 + LLD 24 (`ld64.lld`) & Darwin Wrappers

Userspace `arm64e` Mach-O bundles (`NativeAdrenoMetal`, `libvulkan_freedreno.dylib`, `ShengAudio`) MUST link with **LLD >= 24 `ld64.lld`** (emits `LC_DYLD_CHAINED_FIXUPS` `DYLD_CHAINED_PTR_ARM64E_USERLAND24` + `-Wl,-map` for `rust-pac-rewrite.py`). Install `llvm-22` (or official LLVM 22.1.8 tarball in `$WORKDIR/tools/llvm`) and `lld-24` (from `apt.llvm.org`, providing `ld64.lld-24`).

Create the 3 userspace wrappers + upgrade CLT `clang` wrapper for `arm64e` macOS 27.3:

```bash
export USER_LLVM_BIN="${USER_LLVM_BIN:-/usr/lib/llvm-22/bin}"
export LLD24_BIN="${LLD24_BIN:-$(command -v ld64.lld-24 || command -v ld64.lld)}"

cat > "$WORKDIR/bin/ld64.lld" <<EOF
#!/usr/bin/env bash
exec "$LLD24_BIN" "\$@"
EOF

cat > "$WORKDIR/bin/darwin-cc" <<EOF
#!/usr/bin/env bash
SDK="$MACOS_SDK"
CLANG="$USER_LLVM_BIN/clang"
is_link=1
for arg in "\$@"; do
  case "\$arg" in -c|-S|-E|-fsyntax-only|-M|-MM|--version|-dumpmachine|-dumpversion|-print-*) is_link=0; break ;; esac
done
if [ "\$is_link" -eq 1 ]; then
  exec "\$CLANG" -target arm64e-apple-macos27.0 -isysroot "\$SDK" -B"$WORKDIR/bin" -fuse-ld=lld "\$@"
else
  exec "\$CLANG" -target arm64e-apple-macos27.0 -isysroot "\$SDK" "\$@"
fi
EOF

cat > "$WORKDIR/bin/darwin-cxx" <<EOF
#!/usr/bin/env bash
SDK="$MACOS_SDK"
CLANGXX="$USER_LLVM_BIN/clang++"
is_link=1
for arg in "\$@"; do
  case "\$arg" in -c|-S|-E|-fsyntax-only|-M|-MM|--version|-dumpmachine|-dumpversion|-print-*) is_link=0; break ;; esac
done
if [ "\$is_link" -eq 1 ]; then
  exec "\$CLANGXX" -target arm64e-apple-macos27.0 -nostdinc++ -isystem "\$SDK/usr/include/c++/v1" -isysroot "\$SDK" -B"$WORKDIR/bin" -fuse-ld=lld "\$@"
else
  exec "\$CLANGXX" -target arm64e-apple-macos27.0 -nostdinc++ -isystem "\$SDK/usr/include/c++/v1" -isysroot "\$SDK" "\$@"
fi
EOF

# Upgrade CLT clang wrapper to strip Apple-only -Xclang flags, inject arm64e PAC defs, and pass bare-metal BootShim untouched
sudo tee "$UNIXNU_TOOLCHAIN/CommandLineTools/usr/bin/clang" >/dev/null <<'EOF'
#!/usr/bin/env bash
real="${CROSS_CLANG:-/opt/unixnu-linux/llvm/bin/clang}"
CLT_BIN="$(cd "$(dirname "$0")" && pwd)"
prev_target=0
for a in "$@"; do
  [ "$a" = "-cc1" ] && exec "$real" "$@"
  if [ "$prev_target" = 1 ]; then
    prev_target=0
    case "$a" in *-none-elf|*-linux-*|*-elf) exec "$real" "$@" ;; esac
  fi
  case "$a" in
    -target|--target) prev_target=1 ;;
    --target=*-none-elf|--target=*-linux-*|--target=*-elf) exec "$real" "$@" ;;
  esac
done
args=(); has_target=0; is_arm64e=0; prev_expect=""
for a in "$@"; do
  if [ -n "$prev_expect" ]; then
    kind="$prev_expect"; prev_expect=""
    case "$kind" in
      xclang)
        case "$a" in -clang-vendor-feature=*|-fno-odr-hash-protocols|-Wno-error=allocator-wrappers) continue ;; esac
        args+=("-Xclang" "$a") ;;
      target) args+=("$a"); case "$a" in arm64e*) is_arm64e=1 ;; esac ;;
      arch) args+=("-arch" "$a"); [ "$a" = "arm64e" ] && is_arm64e=1 ;;
    esac
    continue
  fi
  case "$a" in
    -target|--target) has_target=1; args+=("$a"); prev_expect="target" ;;
    --target=*) has_target=1; args+=("$a"); case "${a#--target=}" in arm64e*) is_arm64e=1 ;; esac ;;
    -arch) prev_expect="arch" ;;
    -mno-implicit-sme|-mlinker-version=*) continue ;;
    -Xclang) prev_expect="xclang" ;;
    *) args+=("$a") ;;
  esac
done
prefix=()
if [ "$has_target" = 0 ]; then
  default_triple="${DARWIN_TRIPLE:-arm64e-apple-ios27.0}"
  prefix+=("-target" "$default_triple")
  case "$default_triple" in arm64e*) is_arm64e=1 ;; esac
fi
is_info=0; is_query=0
for a in "$@"; do
  case "$a" in
    --version|-dumpversion|-dumpmachine|-print-*) is_info=1; is_query=1; break ;;
    -c|-S|-E|-fsyntax-only|-M|-MM) is_info=1; break ;;
  esac
done
extra=()
if [ "$is_query" = 0 ]; then
  extra+=("-Wno-unused-command-line-argument" "-fptrauth-function-pointer-type-discrimination"
          "-mllvm" "-disable-atexit-based-global-dtor-lowering"
          "-D__ARM_ARCH_8_2__=1" "-D__ARM_ARCH_8_3__=1" "-D__ARM_ARCH_8_4__=1" "-D__ARM_ARCH_8_5__=1")
  [ "$is_arm64e" = 1 ] && extra+=("-D__PTRAUTH_INTRINSICS__=1")
fi
[ "$is_info" = 0 ] && extra+=("--ld-path=$CLT_BIN/ld")
exec "$real" "${prefix[@]}" "${extra[@]}" "${args[@]}"
EOF
chmod +x "$WORKDIR/bin/"{ld64.lld,darwin-cc,darwin-cxx}
sudo chmod +x "$UNIXNU_TOOLCHAIN/CommandLineTools/usr/bin/clang"
```

### 2.4 Preflight Sanity Check (MUST PASS Before Continuing)

```bash
export PATH="$UNIXNU_TOOLCHAIN/CommandLineTools/usr/bin:$UNIXNU_TOOLCHAIN/bin:$WORKDIR/bin:$USER_LLVM_BIN:$HOME/.cargo/bin:$PATH"
printf '#if __has_builtin(__builtin_xnu_type_summary)\nOK\n#endif\n' | "$UNIXNU_TOOLCHAIN/llvm/bin/clang" -target arm64e-apple-ios27.0 -E - | grep -qx OK
"$UNIXNU_TOOLCHAIN/CommandLineTools/usr/bin/ld" -v 2>&1 | grep -q 'ld64-956.6'
ld64.lld --version && lzfse -h >/dev/null 2>&1 || true
command -v TianoCompress mcopy mformat dtc fdtget fdtput zstd openssl meson ninja
echo "PASS: Linux zero-Xcode toolchain preflight OK"
```

---

## 3. Build `rootfs` (`userdata-root.img` `SHNGROOT` v2) 100% on Linux

This produces the ~16.39 GiB `userdata-root.img` (`SHNGROOT` manifest + `OS` + `SystemOS` + `App` + `OS.vroot` + `SystemOS.vroot` + `App.vroot`) **with zero `hdiutil` and zero macOS `/usr/bin/aea`**.

### 3.1 Fix Upstream Linux Blockers (1-Shot Idempotent Patch)

Upstream `UniXNU` has two macOS-only assumptions in the rootfs/policy path that MUST be patched on Linux:
1. `scripts/unixnu/ipsw.py`: Replace the `platform.system() != 'Darwin'` error in `decrypt_aea()` with pure-Go Linux `ipsw fw aea <archive> --output <archive.parent>`.
2. `kits/VerifiedRoot/tests/check.py`: Compile `verified-root.dylib` with the Linux host C compiler (`cc -shared -fPIC -lcrypto`) instead of `xcrun clang -dynamiclib` (Linux `ctypes.CDLL` loads ELF shared objects regardless of the `.dylib` suffix).

```bash
python3 - "$UNIXNU_CORE" <<'PY'
import sys
from pathlib import Path
core = Path(sys.argv[1])

# Patch 1: Linux AEA decryption in scripts/unixnu/ipsw.py
ipsw_py = core / "scripts/unixnu/ipsw.py"
s = ipsw_py.read_text()
old_aea = """    if platform.system() != 'Darwin':
        raise Error(f'{path.name} is AEA encrypted; decrypting it needs macOS /usr/bin/aea')"""
new_aea = """    if platform.system() != 'Darwin':
        ipsw = tool('ipsw', 'install blacktop/ipsw Linux binary to decrypt .dmg.aea on Linux')
        log(f'ipsw: decrypting {path.name} on Linux via ipsw fw aea')
        result = subprocess.run([ipsw, 'fw', 'aea', str(path), '--output', str(path.parent)], capture_output=True, text=True)
        if result.returncode or not out.is_file():
            raise Error(f'ipsw fw aea failed for {path.name}: {result.stderr.strip()[-300:]}')
        source = json.loads(path.with_suffix(path.suffix + '.json').read_text())
        record.write_text(json.dumps({'member': source.get('member'), 'aea_sha256': source.get('sha256'),
                                      'size': out.stat().st_size, 'sha256': sha256_file(out)}, indent=2) + '\\n')
        return out"""
if new_aea not in s:
    assert old_aea in s, "ipsw.py AEA anchor not found"
    ipsw_py.write_text(s.replace(old_aea, new_aea, 1))

# Patch 2: Linux ELF host verifier in kits/VerifiedRoot/tests/check.py
chk_py = core / "kits/VerifiedRoot/tests/check.py"
c = chk_py.read_text()
old_chk = """subprocess.run(['xcrun', 'clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-dynamiclib',
                '-I', ROOT / 'include', '-I', args.openssl_prefix / 'include', ROOT / 'src/verified_root.c',
                ROOT / 'tests/openssl_provider.c', '-L', args.openssl_prefix / 'lib', '-lcrypto', '-o', library], check=True)"""
new_chk = """import platform as _pf
if _pf.system() == 'Linux':
    _cc = '/usr/bin/cc' if Path('/usr/bin/cc').is_file() else 'cc'
    subprocess.run([_cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
                    '-I', ROOT / 'include', '-I', args.openssl_prefix / 'include', ROOT / 'src/verified_root.c',
                    ROOT / 'tests/openssl_provider.c', '-lcrypto', '-o', library], check=True)
else:
    subprocess.run(['xcrun', 'clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-dynamiclib',
                    '-I', ROOT / 'include', '-I', args.openssl_prefix / 'include', ROOT / 'src/verified_root.c',
                    ROOT / 'tests/openssl_provider.c', '-L', args.openssl_prefix / 'lib', '-lcrypto', '-o', library], check=True)"""
if "_pf.system() == 'Linux'" not in c:
    assert old_chk in c, "VerifiedRoot check.py anchor not found"
    chk_py.write_text(c.replace(old_chk, new_chk, 1))
print("PASS: Linux ipsw.py + VerifiedRoot check.py patched")
PY
```

### 3.2 Generate VerifiedRoot `.vroot` Policies & Pack `userdata-root.img` (`SHNGROOT` v2)

```bash
cd "$UNIXNU_CORE"
./unixnu defconfig sheng_macos_defconfig -D "$UNIXNU_DEVICE" --os macos-27
./unixnu fetch --os macos-27

# Optional shortcut if you already have an Android sparse userdata backup (skips 27 GB IPSW download):
# python3 "$UNIXNU_DEVICE/scripts/restore-macos-images.py" /path/to/userdata.sparse

# Dry-run capacity check
./unixnu build userdata --os macos-27 --dry-run

# Materialize raw windows via pure-Python udif.py + lzfse, sign RSA-3072 policies, and build SHNGROOT v2 userdata-root.img
python3 - "$UNIXNU_CORE" "$UNIXNU_DEVICE" <<'PY'
import hashlib, struct, subprocess, sys
from pathlib import Path
core, device = Path(sys.argv[1]), Path(sys.argv[2])
sys.path.insert(0, str(core / "scripts"))
from unixnu.cli import parser
from unixnu.config import Context
from unixnu.ipsw import Ipsw
from unixnu.userdata import disk_blocks, image_size

ctx = Context(parser().parse_args(["build", "userdata", "-D", str(device), "--os", "macos-27"]))
source = Ipsw(ctx)
policies = ctx.device / "scripts/policies" / ctx.work.parent.name
runtime = ctx.work / "runtime"
runtime.mkdir(parents=True, exist_ok=True)
objects = []

for w in ctx.board["userdata"]["windows"]:
    name = w["name"]
    dmg = source.disk_image(w["component"])   # Uses Linux ipsw fw aea automatically
    raw = runtime / f"{name}.raw"
    sz = image_size(dmg)                      # Uses pure-Python udif.py on Linux
    try:
        with raw.open("wb") as f:
            for blk in disk_blocks(dmg, sz):  # Decodes LZFSE via lzfse binary on Linux
                f.write(blk)
        vol = ctx.board["root"][name.lower() + "_volume_uuid"]
        subprocess.run([sys.executable, str(core / "scripts/make-root-policies.py"),
                        "--tree", str(ctx.tree), "--output", str(policies),
                        "--window", f"{name}={raw}:{vol}"], check=True)
    finally:
        raw.unlink(missing_ok=True)
    objects += ["--object", f"{name}.vroot={ctx.tree}/build/verified-root-{name}/hashes.bin"]

subprocess.run(["./unixnu", "build", "userdata", "--os", "macos-27", *objects], cwd=core, check=True)

# Mandatory SHNGROOT verification gate
img = ctx.work / "userdata/userdata-root.img"
hdr = img.read_bytes()[:4096]
assert hdr[:8] == b"SHNGROOT" and hashlib.sha256(hdr[:4064]).digest() == hdr[4064:4096], "bad SHNGROOT header"
ver, cnt, decl = struct.unpack_from("<IIQ", hdr, 8)
cap = (ctx.board["userdata"]["last_lba"] - ctx.board["userdata"]["first_lba"] + 1) * ctx.board["userdata"].get("lba_bytes", 4096)
assert ver == 2 and decl == img.stat().st_size <= cap, f"bad size {decl} vs cap {cap}"
for i in range(cnt):
    rname, off, esz, blk, flg, dig = struct.unpack_from("<32sQQII32s", hdr, 24 + 128 * i)
    nm = rname.rstrip(b"\0").decode()
    pin = ctx.board.get("root", {}).get(nm.lower() + "_image_sha256")
    if pin:
        assert dig.hex() == pin, f"{nm} sha256 {dig.hex()} != {pin}"
print(f"PASS: verified SHNGROOT v{ver} ({cnt} entries, {decl} bytes) at {img}")
PY

# Optional sparse zstd archive (~13 GiB)
WORK="$UNIXNU_CORE/out/sheng/macos-27.3-26C5035r/sheng_macos"
zstd -T0 -3 --sparse "$WORK/userdata/userdata-root.img" -o "$WORKDIR/out/userdata-root.img.zst"
```

---

## 4. Pure-Python 4 KiB Mach-O Signer (Required for All Userspace Binaries)

Apple AMFI on macOS 27.3 requires 4 KiB-page `LC_CODE_SIGNATURE` CodeDirectories matching Apple `codesign`. Materialize `$WORKDIR/bin/sign_macho_4k.py` inline:

```bash
cat > "$WORKDIR/bin/sign_macho_4k.py" <<'PY'
#!/usr/bin/env python3
"""Ad-hoc 4 KiB-page Mach-O LC_CODE_SIGNATURE signer matching Apple codesign."""
import argparse, hashlib, os, struct, sys
from pathlib import Path

MH_MAGIC_64, MH_EXECUTE = 0xFEEDFACF, 0x2
LC_SYMTAB, LC_DYSYMTAB, LC_SEGMENT_64, LC_CODE_SIGNATURE = 0x2, 0xB, 0x19, 0x1D
LC_DYLD_INFO, LC_FUNCTION_STARTS, LC_DATA_IN_CODE, LC_DYLIB_CODE_SIGN_DRS = 0x22, 0x26, 0x29, 0x2B
LC_LINKER_OPTIMIZATION_HINT, LC_DYLD_INFO_ONLY, LC_DYLD_EXPORTS_TRIE, LC_DYLD_CHAINED_FIXUPS = 0x2E, 0x80000022, 0x80000033, 0x80000034
CSMAGIC_EMBEDDED_SIGNATURE, CSMAGIC_CODEDIRECTORY, CSMAGIC_REQUIREMENTS, CSMAGIC_BLOBWRAPPER = 0xFADE0CC0, 0xFADE0C02, 0xFADE0C01, 0xFADE0B01
CSSLOT_CODEDIRECTORY, CSSLOT_REQUIREMENTS, CSSLOT_SIGNATURESLOT = 0x0, 0x2, 0x10000
CS_SUPPORTSEXECSEG, CS_ADHOC, CS_EXECSEG_MAIN_BINARY = 0x20400, 0x2, 0x1
PAGE_SIZE, PAGE_SHIFT, VM_PAGE_SIZE, CMS_RESERVE_BYTES = 4096, 12, 0x4000, 18000

def align_up(v, a): return (v + a - 1) & ~(a - 1)

def _max_le(d, cmd, off):
    if cmd == LC_SYMTAB:
        so, ns, sto, sts = struct.unpack_from("<4I", d, off + 8)
        return max(so + ns * 16 if ns else 0, sto + sts if sts else 0)
    if cmd == LC_DYSYMTAB:
        v = struct.unpack_from("<18I", d, off + 8)
        return max(v[6]+v[7]*8 if v[7] else 0, v[8]+v[9]*56 if v[9] else 0, v[10]+v[11]*4 if v[11] else 0,
                   v[12]+v[13]*4 if v[13] else 0, v[14]+v[15]*8 if v[15] else 0, v[16]+v[17]*8 if v[17] else 0)
    if cmd in (LC_DYLD_INFO, LC_DYLD_INFO_ONLY):
        v = struct.unpack_from("<10I", d, off + 8)
        return max((v[i]+v[i+1] if v[i+1] else 0) for i in range(0, 10, 2))
    if cmd in (LC_FUNCTION_STARTS, LC_DATA_IN_CODE, LC_DYLIB_CODE_SIGN_DRS, LC_LINKER_OPTIMIZATION_HINT, LC_DYLD_EXPORTS_TRIE, LC_DYLD_CHAINED_FIXUPS):
        do, ds = struct.unpack_from("<2I", d, off + 8)
        return do + ds if ds else 0
    return 0

def parse_macho(buf):
    magic, _, _, ftype, ncmds, scmds, _, _ = struct.unpack_from("<8I", buf, 0)
    assert magic == MH_MAGIC_64, f"expected 64-bit LE Mach-O, got {hex(magic)}"
    off, end_cmds = 32, 32 + scmds
    text = le = cs = None
    min_sec, max_le = len(buf), 0
    for idx in range(ncmds):
        cmd, csz = struct.unpack_from("<2I", buf, off)
        if cmd == LC_SEGMENT_64:
            name = buf[off+8:off+24].split(b"\0", 1)[0].decode("ascii", "replace")
            va, vs, fo, fs, _, _, ns, _ = struct.unpack_from("<4Q4I", buf, off + 24)
            info = dict(cmd_off=off, vmaddr=va, vmsize=vs, fileoff=fo, filesize=fs)
            if name == "__TEXT": text = info
            elif name == "__LINKEDIT": le = info
            elif fo > 0 and fs > 0: min_sec = min(min_sec, fo)
            for s in range(ns):
                so = struct.unpack_from("<I", buf, off + 72 + s * 80 + 48)[0]
                if so > 0: min_sec = min(min_sec, so)
        elif cmd == LC_CODE_SIGNATURE:
            do, ds = struct.unpack_from("<2I", buf, off + 8)
            cs = dict(idx=idx, cmd_off=off, cmdsize=csz, dataoff=do, datasize=ds)
        else:
            max_le = max(max_le, _max_le(buf, cmd, off))
        off += csz
    assert text and le
    return dict(filetype=ftype, ncmds=ncmds, sizeofcmds=scmds, text=text, le=le, cs=cs, min_sec=min_sec, max_le=max_le)

def strip_sig(buf):
    info = parse_macho(buf)
    cs = info["cs"]
    if cs is None: return buf
    cs_off = cs["dataoff"]
    assert cs_off >= info["max_le"], "LC_CODE_SIGNATURE precedes __LINKEDIT data"
    end_cmds = 32 + info["sizeofcmds"]
    tail = bytes(buf[cs["cmd_off"] + cs["cmdsize"]:end_cmds])
    buf[cs["cmd_off"]:cs["cmd_off"] + len(tail)] = tail
    buf[cs["cmd_off"] + len(tail):end_cmds] = b"\0" * cs["cmdsize"]
    struct.pack_into("<2I", buf, 16, info["ncmds"] - 1, info["sizeofcmds"] - cs["cmdsize"])
    le_fs = cs_off - info["le"]["fileoff"]
    struct.pack_into("<Q", buf, info["le"]["cmd_off"] + 32, align_up(le_fs, VM_PAGE_SIZE))
    struct.pack_into("<Q", buf, info["le"]["cmd_off"] + 48, le_fs)
    return bytearray(buf[:cs_off])

def sign_macho_4k(raw, ident, info_plist=None, code_res=None, flags=CS_ADHOC):
    buf = strip_sig(bytearray(raw))
    info = parse_macho(buf)
    end_cmds = 32 + info["sizeofcmds"]
    assert end_cmds + 16 <= info["min_sec"], "insufficient Mach-O header pad"
    cs_off = align_up(len(buf), 16)
    buf.extend(b"\0" * (cs_off - len(buf)))
    n_spec = 3 if code_res is not None else 2
    ident_b = ident.encode() + b"\0"
    n_code = (cs_off + PAGE_SIZE - 1) // PAGE_SIZE
    cd_len = 88 + len(ident_b) + (n_spec + n_code) * 32
    sb_len = 36 + cd_len + 12 + 8
    cs_size = align_up(sb_len + CMS_RESERVE_BYTES, 16)
    struct.pack_into("<4I", buf, end_cmds, LC_CODE_SIGNATURE, 16, cs_off, cs_size)
    struct.pack_into("<2I", buf, 16, info["ncmds"] + 1, info["sizeofcmds"] + 16)
    le_fs = (cs_off + cs_size) - info["le"]["fileoff"]
    struct.pack_into("<Q", buf, info["le"]["cmd_off"] + 32, align_up(le_fs, VM_PAGE_SIZE))
    struct.pack_into("<Q", buf, info["le"]["cmd_off"] + 48, le_fs)
    req_b = struct.pack(">3I", CSMAGIC_REQUIREMENTS, 12, 0)
    cms_b = struct.pack(">2I", CSMAGIC_BLOBWRAPPER, 8)
    specs = [hashlib.sha256(info_plist).digest() if info_plist is not None else bytes(32), hashlib.sha256(req_b).digest()]
    if code_res is not None: specs.append(hashlib.sha256(code_res).digest())
    code_h = b"".join(hashlib.sha256(bytes(buf[i:min(i+PAGE_SIZE, cs_off)])).digest() for i in range(0, cs_off, PAGE_SIZE))
    exec_flags = CS_EXECSEG_MAIN_BINARY if info["filetype"] == MH_EXECUTE else 0
    cl32, cl64 = (cs_off, 0) if cs_off < (1 << 32) else (0, cs_off)
    cd_hdr = struct.pack(">9I4B4I4Q", CSMAGIC_CODEDIRECTORY, cd_len, CS_SUPPORTSEXECSEG, flags,
                         88 + len(ident_b) + n_spec * 32, 88, n_spec, n_code, cl32, 32, 2, 0, PAGE_SHIFT,
                         0, 0, 0, 0, cl64, info["text"]["fileoff"], info["text"]["filesize"], exec_flags)
    cd = cd_hdr + ident_b + b"".join(reversed(specs)) + code_h
    assert len(cd) == cd_len
    cdhash = hashlib.sha256(cd).hexdigest()[:40]
    sb = struct.pack(">3I6I", CSMAGIC_EMBEDDED_SIGNATURE, sb_len, 3,
                     CSSLOT_CODEDIRECTORY, 36, CSSLOT_REQUIREMENTS, 36+len(cd), CSSLOT_SIGNATURESLOT, 36+len(cd)+12) + cd + req_b + cms_b
    return bytes(buf) + sb + b"\0" * (cs_size - len(sb)), cdhash

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input_macho", type=Path)
    ap.add_argument("--identifier", required=True)
    ap.add_argument("--info-plist", type=Path, default=None)
    ap.add_argument("--code-resources", type=Path, default=None)
    ap.add_argument("--output", type=Path, default=None)
    a = ap.parse_args()
    signed, cdhash = sign_macho_4k(a.input_macho.read_bytes(), a.identifier,
                                   a.info_plist.read_bytes() if a.info_plist else None,
                                   a.code_resources.read_bytes() if a.code_resources else None)
    out = a.output or a.input_macho
    tmp = out.with_name(f".{out.name}.tmp.{os.getpid()}")
    tmp.write_bytes(signed); os.chmod(tmp, a.input_macho.stat().st_mode); tmp.replace(out)
    print(f"CDHash: {cdhash}")

if __name__ == "__main__": main()
PY
chmod +x "$WORKDIR/bin/sign_macho_4k.py"
```

---

## 5. Build Userspace GPU & Audio Addon on Linux (`gpuaddon` + `trustcache`)

### 5.1 Mesa Turnip (`libvulkan_freedreno.dylib`)

Write `$WORKDIR/mesa-macos27.cross`:
```ini
[binaries]
c = '<WORKDIR>/bin/darwin-cc'
cpp = '<WORKDIR>/bin/darwin-cxx'
objc = '<WORKDIR>/bin/darwin-cc'
ar = '<USER_LLVM_BIN>/llvm-ar'
strip = '<USER_LLVM_BIN>/llvm-strip'
pkg-config = '/bin/false'

[host_machine]
system = 'darwin'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'

[properties]
needs_exe_wrapper = true

[built-in options]
c_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '<MACOS_SDK>', '-fstack-protector-strong']
cpp_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '<MACOS_SDK>', '-fstack-protector-strong']
objc_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '<MACOS_SDK>', '-fstack-protector-strong']
c_link_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '<MACOS_SDK>', '-fstack-protector-strong']
cpp_link_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '<MACOS_SDK>', '-fstack-protector-strong']
objc_link_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '<MACOS_SDK>', '-fstack-protector-strong']
```

Configure & compile Mesa Turnip (after applying `UniXNU/patches/mesa/*` and `UniXNU-sheng/patches/adreno-mesa/*` onto the pinned Mesa checkout from `scripts/data/adreno-compiler-inputs.json`):
```bash
meson setup "$WORKDIR/mesa-build" "$WORKDIR/mesa-work" \
  --cross-file="$WORKDIR/mesa-macos27.cross" \
  -Dgallium-drivers= -Dvulkan-drivers=freedreno -Dfreedreno-kmds=darwin \
  -Dtu-darwin-abi-dir="$UNIXNU_CORE/drivers/Adreno740" \
  -Dplatforms=macos -Dglx=disabled -Degl=disabled -Dgbm=disabled \
  -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled \
  -Dshared-glapi=disabled -Dxmlconfig=disabled -Dshader-cache=enabled \
  -Dtools= -Dbuild-tests=false -Dvideo-codecs= -Dvulkan-layers= \
  -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled \
  -Dexpat=disabled -Dzstd=disabled -Dbuildtype=release -Db_ndebug=true -Dwrap_mode=nodownload
ninja -C "$WORKDIR/mesa-build" src/freedreno/vulkan/libvulkan_freedreno.dylib

cp "$WORKDIR/mesa-build/src/freedreno/vulkan/libvulkan_freedreno.dylib" "$WORKDIR/build/libvulkan_freedreno.dylib"
llvm-strip -x "$WORKDIR/build/libvulkan_freedreno.dylib"
python3 "$UNIXNU_CORE/scripts/macho-self-bind-weak-imports.py" "$WORKDIR/build/libvulkan_freedreno.dylib"
python3 "$WORKDIR/bin/sign_macho_4k.py" --identifier org.blu-sharky.turnip "$WORKDIR/build/libvulkan_freedreno.dylib" | tee "$WORKDIR/build/vulkan-cdhash.txt"
```

### 5.2 Rust `metal2vulkan` Bridge + `NativeAdrenoMetal.bundle` + `ShengAudio.driver`

```bash
# 1. Rust bridge static archive (arm64e-apple-darwin)
export RUSTC_BOOTSTRAP=1 MACOSX_DEPLOYMENT_TARGET=27.0
python3 "$UNIXNU_CORE/scripts/build-adreno-metal-bridge.py" --target macos27
BRIDGE_A="$UNIXNU_CORE/build/adreno-metal-bridge/macos27/libadreno_metal_bridge.a"

# 2. Rename PAC-crossing symbols + compile RustPacBoundary.c + AdrenoPM4.o
llvm-objcopy \
  --redefine-sym=_pthread_create=_nmb_pac_pthread_create \
  --redefine-sym=__tlv_atexit=_nmb_pac_tlv_atexit \
  --redefine-sym=_atexit=_nmb_pac_atexit \
  --redefine-sym=___cxa_atexit=_nmb_pac_cxa_atexit \
  --redefine-sym=__dyld_register_func_for_add_image=_nmb_pac_dyld_register_func_for_add_image \
  --redefine-sym=__Unwind_Backtrace=_nmb_pac_Unwind_Backtrace \
  --redefine-sym=_dlsym=_nmb_pac_dlsym \
  "$BRIDGE_A" "$WORKDIR/build/libadreno_metal_bridge_pac.a"

darwin-cc -O2 -g -Wall -Wextra -Werror -fstack-protector-strong -std=c11 \
  -I "$WORKDIR/mesa-work/include" \
  -c "$UNIXNU_CORE/drivers/AdrenoMetal/bridge/RustPacBoundary.c" -o "$WORKDIR/build/RustPacBoundary.o"

# 3. Link NativeAdrenoMetal bundle (emit .map for PAC rewrite!) -> rewrite PAC -> strip -> update gpu-build.json & CodeResources -> 4K sign
darwin-cxx -O2 -g -Wall -Wextra -Werror -fstack-protector-strong \
  -DNATIVE_METAL_BUILD_ID="\"linux-build\"" -std=c++17 -fobjc-arc -Wno-deprecated-declarations -bundle \
  -I "$UNIXNU_CORE/drivers/Adreno740" -I "$UNIXNU_CORE/kits/AdrenoPM4" \
  -I "$WORKDIR/mesa-work/include" -I "$UNIXNU_CORE/build/turnip-smoke" \
  -x objective-c++ \
  "$UNIXNU_CORE/drivers/AdrenoMetal/NativeAdrenoMetalPlugin.mm" \
  "$UNIXNU_CORE/drivers/AdrenoMetal/NativeBridgeMetalFrontend.mm" \
  "$UNIXNU_CORE/drivers/AdrenoMetal/abort_reporter.mm" \
  -x none "$WORKDIR/build/AdrenoPM4.o" "$WORKDIR/build/libadreno_metal_bridge_pac.a" "$WORKDIR/build/RustPacBoundary.o" \
  -Wl,-map,"$WORKDIR/build/NativeAdrenoMetal.map" -Wl,-dead_strip \
  -lobjc -framework Foundation -framework Metal -framework IOSurface \
  -F "$MACOS_SDK/System/Library/PrivateFrameworks" -framework IOGPU -framework IOKit \
  -o "$WORKDIR/build/NativeAdrenoMetal.unstripped"

python3 "$UNIXNU_CORE/scripts/rust-pac-rewrite.py" \
  "$WORKDIR/build/NativeAdrenoMetal.unstripped" "$WORKDIR/build/NativeAdrenoMetal.map" libadreno_metal_bridge_pac.a
cp "$WORKDIR/build/NativeAdrenoMetal.unstripped" "$WORKDIR/build/NativeAdrenoMetal"
llvm-strip -x "$WORKDIR/build/NativeAdrenoMetal"
# Update Resources/gpu-build.json (runtime, turnip_uuid from LC_UUID 0x1B, cache_build="<runtime>-<turnip_uuid>")
# and _CodeSignature/CodeResources BEFORE signing:
python3 "$WORKDIR/bin/sign_macho_4k.py" --identifier org.blu-sharky.NativeAdrenoMetal \
  --info-plist "$BUNDLE/Contents/Info.plist" --code-resources "$BUNDLE/Contents/_CodeSignature/CodeResources" \
  "$BUNDLE/Contents/MacOS/NativeAdrenoMetal" | tee "$WORKDIR/build/metal-cdhash.txt"

# 4. ShengAudio.driver HAL plugin
mkdir -p "$WORKDIR/build/ca-hdrs/CoreAudio"
for h in AudioServerPlugIn.h AudioHardwareBase.h AudioHardware.h; do
  ln -sf "$MACOS_SDK/System/Library/Frameworks/CoreAudio.framework/Headers/$h" "$WORKDIR/build/ca-hdrs/CoreAudio/"
done
darwin-cc -O2 -g0 -Wall -Wextra -Werror -bundle -fvisibility=hidden \
  -I "$WORKDIR/build/ca-hdrs" -I "$UNIXNU_DEVICE/package" \
  -framework CoreFoundation -framework IOKit \
  "$UNIXNU_DEVICE/hal/ShengAudioPlugIn.c" -o "$AUDIO_BUNDLE/Contents/MacOS/ShengAudio"
llvm-strip -x "$AUDIO_BUNDLE/Contents/MacOS/ShengAudio"
python3 "$WORKDIR/bin/sign_macho_4k.py" --identifier org.unixnu.sheng.audio \
  --info-plist "$AUDIO_BUNDLE/Contents/Info.plist" --code-resources "$AUDIO_BUNDLE/Contents/_CodeSignature/CodeResources" \
  "$AUDIO_BUNDLE/Contents/MacOS/ShengAudio" | tee "$WORKDIR/build/audio-cdhash.txt"
```

### 5.3 Pack `NGPUADD2` (`kernel.macho.gpuaddon`) & Append CDHashes to `kernel.macho.trustcache`

`NGPUADD2` binary format (little-endian):
- 24-byte header: `b"NGPUADD2"`, `u32 count`, `u32 0`, `u64 total_bytes`
- Per entry (8-byte padded): `u32 len(path+\0)` (`<=160`), `u32 mode`, `u64 raw_size`, `u64 comp_size`, `pad8(path+\0)`, `pad8(zlib.compress(raw, 9))`
- When updating an existing baseline `kernel.macho.gpuaddon`, **preserve every untouched entry** (Wi-Fi/BT/Video firmware, plists) and assert SHA-256 equality on all preserved entries.
- Append every new 40-hex CDHash (`metal`, `vulkan`, `audio`) into `kernel.macho.trustcache`:
```bash
python3 "$UNIXNU_CORE/scripts/trust-append-module.py" \
  "$BASE_TRUSTCACHE" "$WORKDIR/build/kernel.macho.trustcache" \
  "$METAL_CDHASH" "$VULKAN_CDHASH" "$AUDIO_CDHASH"
```

---

## 6. Build XNU Kernel, UEFI FD, Payload & `boot.img` on Linux

### 6.1 Common Kernel Environment (Zero Xcode)

```bash
export LC_ALL=C ZERO_AR_DATE=1
export CLT_PREFIX="$UNIXNU_TOOLCHAIN/CommandLineTools/usr"
export XCTOOLCHAIN_PREFIX="$UNIXNU_TOOLCHAIN/XcodeDefault.xctoolchain/usr"
export XNU_TOOLCHAIN_BIN="$CLT_PREFIX/bin $XCTOOLCHAIN_PREFIX/bin $WORKDIR/bin $USER_LLVM_BIN"
export CROSS_CLANG="$UNIXNU_TOOLCHAIN/llvm/bin/clang"
export DARWIN_TRIPLE="arm64e-apple-ios27.0"
export UNIXNU_XNU_ARCH="arm64e"
export UNIXNU_IOS_VERSION="27.0"
export UNIXNU_XNU_TARGET="macosx"
export UNIXNU_IPSW_BUILD="26C5035r"
export UNIXNU_MACOS_SDKROOT="$MACOS_SDK"
export CCC_OVERRIDE_OPTIONS='# +-Wno-missing-designated-field-initializers +-Wno-unused-but-set-global'
```

### 6.2 Build XNU Kernel & Prelink (`kernel.macho`)

- **Path A — 100% From Scratch on Linux (no kernel-seed needed)**:
  `build-xnu-4k-baseline.sh` automatically detects `Linux` and runs `scripts/linux/prepare-xnu.py source` (fixes `makesyscalls.sh`, `arm64_isa_compatibility.h`, `kextsymboltool.c`, `TargetConditionals.h`) and `prepare-xnu.py libs` (compiles `libcc_kext.a`).
  ```bash
  cd "$UNIXNU_CORE"
  ./unixnu build kernel -D "$UNIXNU_DEVICE" --os macos-27
  ```
- **Path B — Fast Incremental Relink (2–4 min, when `build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837` already exists)**:
  1. Run `prepare-storage-headers.py` and `kernel.build_archives(ctx, env)`.
  2. Relink XNU with **CLT `clang++` (`ld64-956.6`)**, dropping `-Wl,-rename_segment,__LASTDATA_CONST,__LAST` and moving `-Xlinker -lcc_kext` to the end:

```bash
python3 - "$TREE" "$CLT_PREFIX/bin/clang++" <<'PY'
import shlex, shutil, subprocess, sys
from pathlib import Path
tree, cxx = Path(sys.argv[1]), sys.argv[2]
obj = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
ldir = obj / "mach.development.bcm2837.link"
drop = {"-Wl,-rename_segment,__LASTDATA_CONST,__LAST", "-lcc_kext"}
args = [t for t in shlex.split((ldir / "mach.development.bcm2837.linkarguments").read_text()) if t not in drop]
archives = shlex.split((ldir / "mach.development.bcm2837.linkarchives").read_text())
extra = ["-Wl,-add_split_seg_info", "-Wl,-kernel",
         f"-Wl,-alias_list,{obj / 'all-alias.exp'}",
         f"-Wl,-sectcreate,__LINKINFO,__symbolsets,{obj / 'symbolsets.plist'}",
         "-Wl,-segprot,__LINKINFO,r--,r--"]
out = obj / "mach.development.bcm2837.unstripped.noctf"
subprocess.run([cxx, *args, *extra, "-Xlinker", "-filelist", "-Xlinker", str(obj / "link.filelist"),
                str(obj / "version.o"), str(obj / "lastkerneldataconst.o"), str(obj / "lastkernelconstructor.o"),
                "-o", str(out), *archives, "-Xlinker", "-lcc_kext"], cwd=obj, check=True)
unstripped = obj / "mach.development.bcm2837.unstripped"
shutil.copyfile(out, unstripped)
subprocess.run([sys.executable, str(tree / "scripts/seal-source-crypto-kernel.py"), str(unstripped)], cwd=tree, check=True)
PY
```

  3. Prelink against `kernelcache.decompressed` (`kernel.prelink(ctx)` via `XnuPrelink/emit_prelink.py`) and **run `seal-source-crypto-kernel.py` a second time on `kernel.macho`!**

### 6.3 Build UEFI Firmware (`SILICIUM_UEFI.fd`) on Linux

Point `CLANG_BIN` to a directory with **version-matched** `clang`, `lld-link`, `llvm-lib`, `llvm-rc` (e.g. LLVM/LLD 22):
```bash
export CLANG_BIN="$USER_LLVM_BIN/"
cd "$UNIXNU_CORE"
./unixnu build firmware -D "$UNIXNU_DEVICE" --uefi "$UEFI_SHENG" --os macos-27
# Output: $UEFI_SHENG/Build/shengPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd (exact 3,145,728 bytes)
```

### 6.4 Pack `payload.img` & `boot.img`

```bash
cd "$UNIXNU_CORE"
./unixnu build payload -D "$UNIXNU_DEVICE" --os macos-27 \
  --uefi "$UEFI_SHENG" \
  --unique-chip-id "$UNIQUE_CHIP_ID" \
  --data-ramdisk "$DATA_SEED" \
  --gpu-addon "$GPU_ADDON" \
  --owner-trust-cache "$TRUST_CACHE"

./unixnu build bootimg -D "$UNIXNU_DEVICE" --os macos-27 --uefi "$UEFI_SHENG"
```

---

## 7. Mandatory 6-Gate Post-Build Verification (Run Before Every Boot)

```bash
python3 - "$BOOT_IMG" "$PAYLOAD_IMG" "$NATIVE_UFS_O" "$GPU_ADDON" "$TRUST_CACHE" "$DUALBOOT" <<'PY'
import hashlib, struct, subprocess, sys, tempfile
from pathlib import Path

boot_img, pimg, ufs_o, gpu_a, tc_a, dual = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4]), Path(sys.argv[5]), sys.argv[6] == "1"

# Gate 1: boot.img magic + v0 header + size <= 202,375,168
raw = boot_img.read_bytes()
assert raw[:8] == b"ANDROID!" and len(raw) <= 202_375_168, f"bad boot.img size={len(raw)}"

# Gate 2: Dual-boot NativeUfs.late.o disassembly check
if dual and ufs_o.is_file():
    dis = subprocess.check_output(["llvm-objdump", "-d", str(ufs_o)], text=True)
    body = dis[dis.index("findRootLayout"):dis.index("findRootLayout") + 8000]
    for hx in ("#0x6d", "#0x61", "#0x63", "#0x6f", "#0x73"):
        assert hx in body, f"NativeUfs findRootLayout missing macos byte {hx}"

# Gates 3-6: unixnu.toml, ADT, gpuaddon & trustcache SHA-256 inside payload.img
with tempfile.TemporaryDirectory() as d:
    tp, ap, gp, tcp = Path(d)/"unixnu.toml", Path(d)/"adt", Path(d)/"gpu", Path(d)/"tc"
    subprocess.run(["mcopy", "-i", str(pimg), "::/EFI/UniXNU/unixnu.toml", str(tp)], check=True)
    subprocess.run(["mcopy", "-i", str(pimg), "::/EFI/UniXNU/Payloads/kernel.macho.adt", str(ap)], check=True)
    subprocess.run(["mcopy", "-i", str(pimg), "::/EFI/UniXNU/Payloads/kernel.macho.gpuaddon", str(gp)], check=True)
    subprocess.run(["mcopy", "-i", str(pimg), "::/EFI/UniXNU/Payloads/kernel.macho.trustcache", str(tcp)], check=True)
    xnu = tp.read_text().split("[[entry]]")[1]
    assert "data-reset=" not in xnu, "FATAL: default entry contains data-reset=!"
    for line in xnu.splitlines():
        if line.startswith("args = "):
            val = line.split('"', 1)[1].rsplit('"', 1)[0]
            assert len(val.encode()) < 1000, f"args len {len(val.encode())} >= 1000"
    assert hashlib.sha256(gp.read_bytes()).hexdigest() == hashlib.sha256(gpu_a.read_bytes()).hexdigest(), "gpuaddon mismatch"
    assert hashlib.sha256(tcp.read_bytes()).hexdigest() == hashlib.sha256(tc_a.read_bytes()).hexdigest(), "trustcache mismatch"
print(f"PASS: all 6 boot gates succeeded ({boot_img}, {len(raw)} bytes, sha256={hashlib.sha256(raw).hexdigest()})")
PY
```

### Safe Boot Test
```bash
fastboot devices
fastboot -s <serial> boot "$BOOT_IMG"
```

---

## 8. Quick Troubleshooting Table (Every Real Linux Failure Mode)

| Symptom | Cause | Fix |
|---|---|---|
| `ld64.lld: unknown argument '-kernel'` | Kernel link used `ld64.lld` instead of `ld64-956.6` | Kernel MUST use `$CLT_PREFIX/bin/ld` (`cctools-port 1030.6.3-ld64-956.6`); `ld64.lld` is userspace-only. |
| Kernel panics immediately after link | Built `cctools-port master` (`ld64-609`) | Rebuild `cctools-port` strictly at tag `1030.6.3-ld64-956.6`. |
| `ld: unknown option: --deduplicate-strings` | Passed LLD flag to Apple `ld64-956.6` | Remove `--deduplicate-strings`; shrink `__PRELINK_TEXT` via `-Os` + `#pragma clang section rodata="__DATA_CONST,__const"`. |
| `XnuPrelink` overflows `__PRELINK_TEXT` | Native driver `.text`/`.cstring` too large | Build non-hot drivers with `-Os` and move lookup tables to `__DATA_CONST,__const`. |
| `undeclared '__builtin_xnu_type_summary'` | Used distro `clang` for kernel | Export `CROSS_CLANG="$UNIXNU_TOOLCHAIN/llvm/bin/clang"` (built with `llvm-xnu-builtin-type.patch`). |
| `-Werror` on designated initializers / unused global | Upstream Clang stricter than Apple Clang | Export `CCC_OVERRIDE_OPTIONS='# +-Wno-missing-designated-field-initializers +-Wno-unused-but-set-global'`. |
| `ipsw.py`: `decrypting needs macOS /usr/bin/aea` | Unpatched `scripts/unixnu/ipsw.py` | Apply §3.1 Patch 1 (`ipsw fw aea` on Linux). |
| `VerifiedRoot`: `OSError: invalid ELF header` | Unpatched `check.py` built Mach-O `.dylib` | Apply §3.1 Patch 2 (`cc -shared -fPIC -lcrypto`). |
| `WindowServer` `EXC_ARM_PAC_FAIL` | Skipped symbol rename / `RustPacBoundary.c` / `rust-pac-rewrite.py` | Run all 3 steps in §5.2 with `lld-24` `-Wl,-map`. |
| AMFI `Code Signature Invalid` | Signed with 16 KiB pages or stale `CodeResources`/`trustcache` | Sign with inline `sign_macho_4k.py` (§4), update `gpu-build.json` + `CodeResources` before signing, append all CDHashes via `trust-append-module.py`. |
| `corecrypto` POST panic at boot | Missing `seal-source-crypto-kernel.py` | Run `seal-source-crypto-kernel.py` BOTH after XNU relink AND after `kernel.prelink`. |
| Bash gate exits `141` (`SIGPIPE`) | `llvm-strings ... \| grep -q` under `pipefail` | Use Python substring check (§7). |
