# Linux Zero-Xcode Toolchain Bootstrap Reference

Complete, verified recipes for setting up the zero-Xcode Linux build environment on any glibc Linux (`aarch64` or `x86_64`), either with `sudo` (standard) or rootless (user-space sysroot like `/home/Tony/unixnu-local`).

---

## 1. Standard Host Setup (With `sudo`, Any glibc Linux)

### 1.1 Install Kernel Cross-Toolchain (`setup-toolchain.py`)

`UniXNU/scripts/linux/setup-toolchain.py` automatically detects `apt` / `dnf` / `pacman` / `zypper`, installs host packages, and builds:
- Patched **LLVM Clang 24** (`llvm-project` commit `58c46bae21181fb4240cf964461bea738d96d50e` + `scripts/linux/llvm-xnu-builtin-type.patch`)
- **`cctools-port` `1030.6.3-ld64-956.6`** + **`swift-corelibs-libdispatch` (`swift-6.4.0-RELEASE`)**
- **`mig` / `migcom`** (`bootstrap_cmds-138`)
- **`iig`** (`Nyktis/iig-port` commit `ea6d147d668ca15d490da638012243fcd705f30d` + `iig-port-darwin-target.patch`)
- **`xnu-host-cc`** (Linux ELF host compiler with `libmacho.a` / `libstuff.a`)
- **`lzfse`** (`lzfse/lzfse` commit `e634ca58b4821d9f3d560cdc6df5dec02ffc93fd`)
- Shims: `xcrun`, `plutil`, `codesign`, `clang`, `clang++`, `cc`, `install`, `gm4`

```bash
cd "$UNIXNU_CORE"
sudo python3 scripts/linux/setup-toolchain.py /opt/unixnu-linux -j "$(nproc)"
python3 scripts/linux/setup-toolchain.py --check /opt/unixnu-linux
```

### 1.2 Additional Packages for Userspace GPU/Turnip, Payload, UEFI & Rootfs

```bash
# Debian / Ubuntu example
sudo apt-get install -y --no-install-recommends \
  meson ninja-build glslang-tools spirv-tools shaderc \
  zstd mtools device-tree-compiler openssl libssl-dev \
  bison flex unifdef pkg-config cmake python3-venv python3-mako python3-yaml

# Rust 1.98.0 + rust-src (for arm64e-apple-darwin metal2vulkan bridge)
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --default-toolchain 1.98.0
rustup toolchain install 1.98.0 --profile minimal --component rust-src

# blacktop/ipsw Linux binary (for pure-Go .dmg.aea decryption on Linux)
# Download matching linux_arm64 or linux_x86_64 tarball from https://github.com/blacktop/ipsw/releases
# and place `ipsw` into ~/.local/bin/ipsw (chmod +x).
```

### 1.3 Userspace LLVM 22 + LLD 24 (`ld64.lld`)

Userspace `arm64e` Mach-O bundles (`NativeAdrenoMetal`, `libvulkan_freedreno.dylib`, `ShengAudio`) link with **LLD 24 `ld64.lld`** (which emits `LC_DYLD_CHAINED_FIXUPS` `DYLD_CHAINED_PTR_ARM64E_USERLAND24` and Apple-compatible `-Wl,-map` required by `rust-pac-rewrite.py`), while compiling with LLVM 22.1.8 (`clang`/`clang++`).

- Install `lld-24` from `apt.llvm.org` (or extract the Debian `.deb` into `$UNIXNU_LOCAL/tools/lld24`).
- Download official LLVM 22.1.8 tarball for your arch (`aarch64-linux-gnu` or `x86_64-linux-gnu`) into `$UNIXNU_LOCAL/tools/llvm`.

### 1.4 `TianoCompress` (for `UNXNFAT1` Compressed Payload Ramdisk)

```bash
git clone --depth 1 https://github.com/tianocore/edk2.git "$UNIXNU_LOCAL/tools/edk2-tiano"
make -C "$UNIXNU_LOCAL/tools/edk2-tiano/BaseTools/Source/C" -j "$(nproc)"
cp "$UNIXNU_LOCAL/tools/edk2-tiano/BaseTools/Source/C/bin/TianoCompress" "$UNIXNU_LOCAL/bin/TianoCompress"
```

---

## 2. Verbatim Wrapper Scripts (Verified on `v5`–`v29`)

Replace `/home/Tony/unixnu-local` with your `$UNIXNU_LOCAL` prefix.

### 2.1 `$UNIXNU_LOCAL/bin/ld64.lld`

```bash
#!/usr/bin/env bash
export LD_LIBRARY_PATH="/home/Tony/unixnu-local/tools/lld24/usr/lib/aarch64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec /home/Tony/unixnu-local/tools/lld24/usr/lib/llvm-24/bin/ld64.lld "$@"
```

### 2.2 `$UNIXNU_LOCAL/bin/darwin-cc`

```bash
#!/usr/bin/env bash
SDK="/home/Tony/unixnu-local/sdk/MacOSX.sdk"
CLANG="/home/Tony/unixnu-local/tools/llvm/bin/clang"
is_link=1
for arg in "$@"; do
  case "$arg" in
    -c|-S|-E|-fsyntax-only|-M|-MM|--version|-dumpmachine|-dumpversion|-print-*)
      is_link=0
      break
      ;;
  esac
done
if [ "$is_link" -eq 1 ]; then
  exec "$CLANG" -target arm64e-apple-macos27.0 -isysroot "$SDK" -B/home/Tony/unixnu-local/bin -fuse-ld=lld "$@"
else
  exec "$CLANG" -target arm64e-apple-macos27.0 -isysroot "$SDK" "$@"
fi
```

### 2.3 `$UNIXNU_LOCAL/bin/darwin-cxx`

```bash
#!/usr/bin/env bash
SDK="/home/Tony/unixnu-local/sdk/MacOSX.sdk"
CLANGXX="/home/Tony/unixnu-local/tools/llvm/bin/clang++"
is_link=1
for arg in "$@"; do
  case "$arg" in
    -c|-S|-E|-fsyntax-only|-M|-MM|--version|-dumpmachine|-dumpversion|-print-*)
      is_link=0
      break
      ;;
  esac
done
if [ "$is_link" -eq 1 ]; then
  exec "$CLANGXX" -target arm64e-apple-macos27.0 \
    -nostdinc++ -isystem "$SDK/usr/include/c++/v1" \
    -isysroot "$SDK" -B/home/Tony/unixnu-local/bin -fuse-ld=lld "$@"
else
  exec "$CLANGXX" -target arm64e-apple-macos27.0 \
    -nostdinc++ -isystem "$SDK/usr/include/c++/v1" \
    -isysroot "$SDK" "$@"
fi
```

### 2.4 `$CLT/bin/clang` (Kernel Cross-Compiler Wrapper Using XNU-Patched Clang 24 + `ld64-956.6`)

> **Critical behaviors**:
> 1. Passes bare-metal (`*-none-elf`, `*-linux-*`, `-cc1`) through untouched so UEFI `BootShim` compiles cleanly.
> 2. Drops Apple-only flags `-mno-implicit-sme`, `-mlinker-version=*`, and `-Xclang` Apple-only options (`-clang-vendor-feature=*`, `-fno-odr-hash-protocols`, `-Wno-error=allocator-wrappers`).
> 3. Injects `-fptrauth-function-pointer-type-discrimination`, `-mllvm -disable-atexit-based-global-dtor-lowering`, `__ARM_ARCH_8_2..8_5__=1`, `__PTRAUTH_INTRINSICS__=1` (for `arm64e`), and `--ld-path=$CLT_BIN/ld` (Apple `ld64-956.6`).

```bash
#!/usr/bin/env bash
real="${CROSS_CLANG:-/home/Tony/unixnu-local/toolchain/llvm/bin/clang}"
CLT_BIN="/home/Tony/unixnu-local/toolchain/CommandLineTools/usr/bin"

prev_target=0
for a in "$@"; do
    if [ "$a" = "-cc1" ]; then
        exec "${real}" "$@"
    fi
    if [ "$prev_target" = 1 ]; then
        prev_target=0
        case "$a" in
            *-none-elf|*-linux-*|*-elf)
                exec "${real}" "$@"
                ;;
        esac
    fi
    case "$a" in
        -target|--target) prev_target=1 ;;
        --target=*-none-elf|--target=*-linux-*|--target=*-elf) exec "${real}" "$@" ;;
    esac
done

args=()
has_target=0
is_arm64e=0
prev_expect=""
for a in "$@"; do
    if [ -n "$prev_expect" ]; then
        kind="$prev_expect"; prev_expect=""
        case "$kind" in
            xclang)
                case "$a" in
                    -clang-vendor-feature=*|-fno-odr-hash-protocols|-Wno-error=allocator-wrappers) continue ;;
                esac
                args+=("-Xclang" "$a")
                ;;
            target)
                args+=("$a")
                case "$a" in arm64e*) is_arm64e=1 ;; esac
                ;;
            arch)
                args+=("-arch" "$a")
                if [ "$a" = "arm64e" ]; then is_arm64e=1; fi
                ;;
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
    extra+=(
        "-Wno-unused-command-line-argument"
        "-fptrauth-function-pointer-type-discrimination"
        "-mllvm" "-disable-atexit-based-global-dtor-lowering"
        "-D__ARM_ARCH_8_2__=1" "-D__ARM_ARCH_8_3__=1" "-D__ARM_ARCH_8_4__=1" "-D__ARM_ARCH_8_5__=1"
    )
    if [ "$is_arm64e" = 1 ]; then extra+=("-D__PTRAUTH_INTRINSICS__=1"); fi
fi
if [ "$is_info" = 0 ]; then
    extra+=("--ld-path=$CLT_BIN/ld")
fi

exec "${real}" "${prefix[@]}" "${extra[@]}" "${args[@]}"
```

### 2.5 `$CLT/bin/clang++`, `$CLT/bin/xcrun`, `$CLT/bin/codesign`

- **`clang++`**: `exec "$(dirname "$0")/clang" --driver-mode=g++ "$@"`
- **`codesign`**: `#!/bin/sh` → `exit 0` (userspace binaries are signed explicitly with `sign_macho_4k.py`)
- **`xcrun`**: Answers `--sdk macosx` with `$UNIXNU_MACOS_SDKROOT` (version `27.0`), all other SDK queries with `$UNIXNU_SDKROOT` (`iphoneos-sdk`, version `26.5`), and `-find TOOL` by searching `$XNU_TOOLCHAIN_BIN` before `$PATH`.

---

## 3. Importing a `local-kernel-seed` (Fast Incremental Mode)

If you have `kernel-cache.tar.zst`, `iphoneos-sdk.tar.zst`, `runtime-cache.tar.zst`, `SILICIUM_UEFI.fd`, and `build-paths.json` (exported once from CI or another host):

```bash
WORK="$UNIXNU_CORE/out/sheng/macos-27.3-26C5035r/sheng_macos"
mkdir -p "$WORK" "$UNIXNU_LOCAL/kernel-seed/iphoneos-sdk" "$UNIXNU_LOCAL/kernel-seed/runtime-cache"
tar --zstd -xf kernel-cache.tar.zst -C "$WORK"
tar --zstd -xf iphoneos-sdk.tar.zst -C "$UNIXNU_LOCAL/kernel-seed/iphoneos-sdk"
tar --zstd -xf runtime-cache.tar.zst -C "$UNIXNU_LOCAL/kernel-seed/runtime-cache"
```

Then rewrite embedded absolute macOS paths in `.json`, `.linkarchives`, `.linkarguments`, `.filelist`, `.libfilelist`, `.LDFLAGS`, `.d`, `.exp` under `$WORK/tree/build/xnu`:

```python
# rewrite_seed_paths.py <TREE_DIR>
import json, sys
from pathlib import Path

seed_paths = json.loads((Path.home() / "unixnu-local/kernel-seed/build-paths.json").read_text())
tree_dir = Path(sys.argv[1]).resolve()
replacements = [
    (seed_paths["tree"], str(tree_dir)),
    (seed_paths["sdk"], str(Path.home() / "unixnu-local/kernel-seed/iphoneos-sdk")),
    (seed_paths["toolchain"], str(Path.home() / "unixnu-local/toolchain/CommandLineTools/usr")),
    ("/Users/runner/work/UniXNU-sheng/UniXNU-sheng/UniXNU", str(Path.home() / "unixnu-local/src/UniXNU-clean")),
]
exts = {".json", ".linkarchives", ".linkarguments", ".filelist", ".libfilelist", ".LDFLAGS", ".d", ".exp"}
for p in (tree_dir / "build/xnu").rglob("*"):
    if not p.is_file() or p.is_symlink():
        continue
    if p.suffix not in exts and p.name != ".LDFLAGS" and not p.name.endswith((".linkarchives", ".linkarguments")):
        continue
    raw = p.read_bytes()
    if b"\x00" in raw:
        continue
    text = raw.decode("utf-8", errors="surrogateescape")
    orig = text
    for old, new in replacements:
        text = text.replace(old, new)
    if text != orig:
        p.write_text(text, encoding="utf-8", errors="surrogateescape")
```

---

## 4. Building UEFI Firmware (`SILICIUM_UEFI.fd`) on Linux (12 GiB RAM Patch)

Only needed when modifying UEFI / DarwinBoot. Otherwise reuse `SILICIUM_UEFI.fd` (`3,145,728` bytes).

1. Apply the 12 GiB RAM map fixes to `uefi-sheng/Platforms/Xiaomi/shengPkg/Library/MemoryMapLib/MemoryMapLib.c` (allow `12`/`16` GB RAM IDs and high bank `End <= 0xc00000000ULL`), `UniXNU/drivers/DarwinBoot/DarwinBootPkg/Driver/WindowSize.h` (`size <= 0x340000000ULL`), and `UniXNU/scripts/unixnu/devicetree.py` (`0x10000000 <= size <= 0x340000000`).
2. Point `CLANG_BIN` to a directory containing **version-matched** `clang`, `lld-link`, `llvm-lib`, `llvm-rc` (e.g. LLVM 22.1.8 + LLD 22.1.8):
   ```bash
   export CLANG_BIN="$UNIXNU_LOCAL/tools/llvm/bin/"
   cd "$UNIXNU_CORE"
   ./unixnu build firmware -D "$UNIXNU_DEVICE" --uefi "$UEFI_SHENG" --os macos-27
   ```
   Output: `$UEFI_SHENG/Build/shengPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd` (exact size `3,145,728` bytes).
