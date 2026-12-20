---
name: piano-linux-build
description: Complete 100% glibc-Linux zero-Xcode / zero-macOS-host build, signing, packaging, trustcache, and tablet verification guide for Xiaomi Pad 8 Pro (piano, SM8750, macOS 27.3 26C5035r), paired with sheng-linux-build toolchain standards.
---

# Xiaomi Pad 8 Pro (`piano`) — Linux-Only Build, Signing & Tablet Ops Skill

This skill works together with [`sheng-linux-build`](../sheng-linux-build/SKILL.md) (toolchain bootstrap, zero-Xcode Linux compilation, 4 KiB Mach-O signing concepts, and verification philosophy) and specializes every path, script, env var, pitfall, and tablet rule for **Xiaomi Pad 8 Pro (`piano`, Snapdragon 8 Elite / SM8750, macOS 27.3 `26C5035r`)**.

> **Non-Negotiable Hard Safety Rules**
> 1. **NEVER run `fastboot flash`** on `boot_a`, `boot_b`, `vendor_boot_a`, `init_boot_a`, or Android partitions unless an explicit signed backup/rollback flow is approved. ALWAYS test macOS kernels via RAM boot: `fastboot -s 4f76883b boot <image.img>` (or `tools/windows/ram_boot.ps1`).
> 2. **NEVER restage `scratch-data.img`** (`PIANO_DATA_PERSIST=2`). Keep the seed identity intact so the persistent 536 GiB APFS Data store resumes untouched.
> 3. **NEVER rewrite `PianoTouch.o`** unless explicitly asked for touch work: the BOE calibration symbol `__ZN10pianotouchL16kUnitCalibrationE` is fragile and device-verified.
> 4. **NEVER run `git pull` / `git reset --hard` on the Debian build host**: Debian holds verified local build patches (`v13.18` baseline + active work).
> 5. **NEVER commit Apple binaries (`bluetoothd`, `dyld_shared_cache`, `sysextd` stock binaries, `.ipsw`), Qualcomm proprietary firmware (`*.mbn`), Apple certs (`*.p12`), or private Wi-Fi/BT MAC addresses** into Git.
> 6. **NEVER run CLT shim binaries (`/usr/bin/python3`, `clang`, `swift`, `lipo`) on the tablet's macOS**: they hang or pop GUI CLT install prompts. Always use `/usr/bin/perl`, `/usr/bin/osascript -l JavaScript`, `/usr/bin/plutil`, `/usr/sbin/ioreg`, `/usr/bin/log`, `/usr/bin/codesign`.

---

## 1. Environment & Topology

### Windows Host (`D:\piano-macos`)
- Open-source workspace root: `D:\piano-macos`
- Ignored device source tree: `D:\piano-macos\src\UniXNU-xiaomipad8pro`
- Ignored reference tree (`sheng` comparison): `D:\piano-macos\reference\UniXNU-sheng`
- Ignored releases & RAM images: `D:\piano-macos\out\releases\v13.18\` (and `v13.19\` next)
- Ignored device work & telemetry: `D:\piano-macos\local\device-work\`, `D:\piano-macos\local\telemetry\`
- Tablet USB serial ports (while booted into macOS):
  - `COM4`: kernel serial console (`stderr-log`)
  - `COM5`: `pianousb-shell` root `/bin/zsh` (always write in 32-byte chunks with `>= 10 ms` sleep; wrap `log show` / `installer` in `perl -e 'alarm 12; exec @ARGV'`; never flood with multi-line unpaced pastes or long `log show --last 3m` without `alarm`)
  - `COM6`: `PianoUsbHID` keyboard/mouse port (`tools/windows/com6_type.ps1`)
- Tablet Fastboot serial: `4f76883b`

### Debian Linux Build Host (`piano-debian`, Dual-Boot on the Same Hardware)
Note: When the tablet runs macOS, Debian (`piano-debian`) is offline; when the tablet boots Debian, SSH as `piano@piano-debian`.

Standard build environment variables on Debian:
```bash
export SRC=/home/piano/piano-macos-build/src/UniXNU-xiaomipad8pro
export PIANO_GPU_FW=/home/piano/piano-macos-build/unit-fw          # parent of qcom/
export UNIXNU_RESEARCH=/home/piano/piano-macos-build/unixnu-research
export PIANO_MKBOOTIMG=/home/piano/piano-macos-build/tools/mkbootimg.py
export PIANO_K27_TREE="$SRC/out/k273/k27-tree"                       # MUST export explicitly!
export PIANO_BOOTARGS_LIVE_DIR="$SRC/out/v13-tools/live-meta"
export PIANO_SENSOR_PACK="$SRC/out/sensors/piano-sensors.pack"
export PIANO_FW_ADDON=1
export PIANO_DATA_PERSIST=2
```

---

## 2. Verified Linux Build & Host-Test Procedures (Zero Xcode)

### 2.1 Component Host Tests & Cross-Compilation Pitfalls
1. **`NativeGopDisplay` & `PianoVideo` host tests**:
   - Host GNU `g++` fails `-Werror=multichar` on FourCC literals (e.g. `'BGRA'`, `'420v'`).
   - Always pass `CC=clang CXX=clang++` when running host unit tests.
2. **`PianoA830` (`Adreno 830`) host tests vs. Darwin `arm64e` object build**:
   - **Host tests (`run-a830-host-tests.py`)**: export `XNU_TOOLCHAIN_BIN=/usr/bin` and `ASAN_OPTIONS=detect_leaks=0` (Linux ASan enables LSan by default, which flags intentionally unfreed mock BOs in `test_userclient`; note `test_p1wire` may time out under ASan).
   - **Darwin `arm64e` kext object build**: **UNSET `XNU_TOOLCHAIN_BIN`** (`unset XNU_TOOLCHAIN_BIN`) and set `PIANO_A830_HOST_TESTS=0` so `xcrun` selects the Linux Darwin cross-compiler (`arm64e`) instead of `/usr/bin/clang`. Note `board_tests()` has pre-existing Debian GCC / missing macOS SDK `IOKit/IOTypes.h` gaps — do not confuse those with your patch regressions.
   - Verify targeted `PianoA830` tests pass under both `upstream` and `ADRENO830_MACOS` build modes.
3. **XNU VFS / KeyStoreStandIn kernel compilation**:
   - Rebuild the `k27` kernel inside `$PIANO_K27_TREE` / `$SRC` and verify zero unresolved imports.
4. **Kext Collection (`build-kc-k27.sh`)**:
   - **MUST export `PIANO_K27_TREE="$SRC/out/k273/k27-tree"`**; otherwise `k27-tree.sh` falls back to `~/.config/piano/env` -> `unixnu-research/k27-tree` and misses `kc-build273-piano.py` and the patched `kc-build.py` (which enforces `Built-In=True`, `MT Built-In=True`, `HIDPointerAccelerationMultiplier=65536`).
   - Verify `0` vtable problem slots in the linked KC output.

### 2.2 Boot Args 1023-Byte Clipping Invariant (CRITICAL)
- `boot_args.py`'s `legacy_clip()` clips `kern.bootargs` to 1023 bytes (`LEGACY_MAX`), which truncates the userspace string seen by short readers such as `NativeAdrenoMetal`.
- If byte `1023` lands on whitespace or reordered arguments push a needed flag past `1023`, userspace behavior breaks silently.
- **Rule**: Keep `PIANO_EXTRA_ARGS=""` and replace/append tokens **in-place** cleanly inside `PIANO_EXACT_ARGS`, verifying `legacy_clip()` output does not hit the `1023` boundary error during `build-ram-images.py`.

### 2.3 Dual RAM Image Build & Verification Gate
- Always generate **both** `120hz` (`piano-dpu-modes=120`) and `60hz` (`piano-dpu-modes=60`) RAM boot images.
- Verify with `verify-ram-images.py build-A-bundled.json` (pass the JSON manifest path, NOT a directory or `.img` path). Only the known pre-existing 1 pool-ADT `ROOT_27_3` check is expected to warn on `pool` layouts; everything else must pass.
- Pull both `.img` and `.json` files to `D:\piano-macos\out\releases\v<ver>\` and **verify exact SHA-256 parity** between Debian and Windows before booting.

### 2.4 Linux 4 KiB Mach-O Signing, Entitlements & Static TrustCache
- macOS 27.3 AMFI requires 4 KiB (`pageSize=12`) code signatures (`CodeDirectory`) for userspace executables/dylibs staged into Data/Preboot, plus matching SHA-256 CDHashes registered in `kernel.macho.trustcache` (or loaded trustcache).
- **Important (`v13.19` Bluetooth & Camera)**: Basic ad-hoc `sign_macho_4k.py` handles plain `CodeDirectory`, whereas privileged daemons (`bluetoothd`, `piano-bt-runtime-mount`, `PianoCameraExtension`, standalone camera clients) **MUST** carry embedded **XML entitlements (`0xFADE7171`, CSSLOT 5)** and **DER entitlements (`0xFADE7172`, CSSLOT 7)** (plus preserved identifier/platform=27 flags), signed via an extended `sign_macho_4k.py` or `rcodesign` / `ldid` on Linux.
- Always verify every newly signed binary on the tablet with `/usr/bin/codesign --verify --strict` and `/usr/bin/codesign --display --verbose=4 --entitlements :- <path>`.
- Stage binaries outside any Git repo (e.g., `/private/var/piano/...` or `/tmp` workdirs on Debian), with `root:wheel` ownership and **no** `0022` group/world write bits.

---

## 3. Tablet Diagnostic & Verification Discipline

- Never guess runtime failures from source alone when `COM4` (kernel monitor) or `COM5` (`pianousb-shell`) is reachable.
- Always run live `COM5` diagnostics via `D:\piano-macos\tools\windows\com5_run.ps1` (paced 32-byte writes, `alarm 12` timeout guards, ANSI stripping, explicit end markers).
- Keep a clean separation in all reports between:
  1. Verified facts (exact file + line numbers, command output, SHA-256 checksums),
  2. Live measurements,
  3. Hypotheses or unverified paths.
