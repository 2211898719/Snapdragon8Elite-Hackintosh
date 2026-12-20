# Mesa upstream pin (F1 bundle)

`build-bundle-f1-a830-debian.sh` does **not** vendor Mesa. It links the
freedreno/ir3/nir/compiler archives from a Mesa checkout the build host
provides.

| Item | Value |
|---|---|
| Upstream | https://gitlab.freedesktop.org/mesa/mesa (freedesktop.org) |
| Baseline | **26.3.0-devel** (2026-12-05, post-26.2.0 snapshot; `docs/relnotes/26.2.0.rst` present) |
| Source location | `$MESA_SRC` (default: `<metal-v2>/mesa` next to the script) |
| Build location | `$MESA_BLD` (default: `<metal-v2>/build-mesa-arm64e`) |
| Cross template | `meson-cross-darwin-arm64e.ini.in` (in this directory) |
| Meson subprojects | `libxml2-2.11.6`, `libarchive-3.7.2`, `lua-5.4.6` (wrap subprojects; fetch via `meson wrap install` / `--wrap-mode=forcefallback` as needed) |
| Required archives | `libfreedreno_ir3.a`, `libir3encode.a`, `libir3decode.a`, `libisaspec.a`, `libfreedreno_common.a`, `libnir.a`, `libcompiler.a`, `libmesa_util.a` (see `MESA_ARCHIVES` in the build script) |

## Locally patched files (2026-12-11 – 2026-12-13)

Six files under `mesa/src/freedreno/` were patched locally on the
build host for Adreno 830 (Gen8) correctness:

| File | Notes |
|---|---|
| `fdl/fd6_view.cc` | Gen8 view handling |
| `common/freedreno_devices.py` | Adreno 830 device data |
| `ir3/ir3_legalize.c` | Gen8 legalization |
| `ir3/ir3_delay.c` | Gen8 delay slots (`compiler->gen >= 8` guard; verified by `docs/native-metal-v2/f1-graft/stage_f1_tree.py`) |
| `ir3/ir3_compiler.c` | Gen8 compiler paths |
| `ir3/ir3.c` | Gen8 entry points |

Repo state of the patches: `docs/native-metal-v2/f1-graft/patches/mesa-ir3-gen8/0001-mesa-ir3-gen8-errata-85fda3b36405.patch`
carries the ir3 Gen8 errata series (based on upstream `85fda3b`);
`docs/native-metal-v2/f1-graft/stage_f1_tree.py` grafts the patched
tree and asserts the Gen8 guards. Not every one of the six files is
yet a standalone committed patch — re-applying them from the build
host snapshot is a known gap tracked under TASK-REPRO-001. Do not
commit the Mesa snapshot itself (`metal-v2/mesa/` is a build input,
not source).

## Cross-compiler wiring

`build-bundle-f1-a830-debian.sh` renders `meson-cross-darwin-arm64e.ini.in`
into `build-mesa-cross.ini` with `@CC@` / `@CXX@` / `@SDK@` set from:

- `metal-v2/bin/darwin-a830-cc` — wraps `clang`
- `metal-v2/bin/darwin-a830-cxx` — wraps `clang++`

Both add `-target arm64e-apple-macos14.0 -isysroot "$MACOS_SDK"` (and
`-nostdinc++ -isystem "$MACOS_SDK/usr/include/c++/v1"` for C++), plus
`-B"$LLVM_BIN" -fuse-ld=lld` on link invocations. `MACOS_SDK` and
`LLVM_BIN` are environment parameters with defaults
(`/opt/unixnu-linux/sdks/MacOSX26.1.sdk`, `/opt/unixnu-linux/llvm/bin`).
