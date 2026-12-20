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

## Committed Unified Patch (Self-Verified Against Upstream `85fda3b36405`)

All 23 Mesa modifications required by `build-bundle-f1-a830-debian.sh` — including:
- `meson.options` & `meson.build` (`-Dfreedreno-kmds=darwin`, `tu-darwin-abi-dir`)
- `src/freedreno/ir3/ir3_delay.c` (`compiler->gen >= 8` Gen8 errata guard)
- `src/freedreno/ir3/{ir3.c,ir3_compiler.c,ir3_legalize.c,ir3_shader.c,ir3_disk_cache.c,meson.build}`
- `src/freedreno/fdl/fd6_view.cc` & `src/freedreno/common/freedreno_devices.py`
- `src/freedreno/vulkan/*`, `src/util/{cache_ops_aarch64.c,os_misc.c}`, `src/vulkan/wsi/wsi_common_metal_layer.m`

are committed in full as a single `git apply`-verified MIT patch:

```bash
git clone https://gitlab.freedesktop.org/mesa/mesa.git metal-v2/mesa
git -C metal-v2/mesa checkout 85fda3b36405bcaea8bffc64aa4f2651dc90770d
git -C metal-v2/mesa apply "$(pwd)/metal-v2/patches/mesa/0001-mesa-85fda3b-darwin-a830-gen8.patch"
```

Do not commit `metal-v2/mesa/` itself (it is a third-party build input, ignored by `.gitignore`).

## Cross-compiler wiring

`build-bundle-f1-a830-debian.sh` renders `meson-cross-darwin-arm64e.ini.in`
into `build-mesa-cross.ini` with `@CC@` / `@CXX@` / `@SDK@` set from:

- `metal-v2/bin/darwin-a830-cc` — wraps `clang`
- `metal-v2/bin/darwin-a830-cxx` — wraps `clang++`
- `metal-v2/bin/darwin-a830-ld` — wraps `ld64.lld` (`${DARWIN_LLD:-ld64.lld-24}`)

Both add `-target arm64e-apple-macos14.0 -isysroot "$MACOS_SDK"` (and
`-nostdinc++ -isystem "$MACOS_SDK/usr/include/c++/v1"` for C++), plus
`-B"$LLVM_BIN" -fuse-ld=lld` on link invocations. `MACOS_SDK` and
`LLVM_BIN` are environment parameters with defaults
(`/opt/unixnu-linux/sdks/MacOSX26.1.sdk`, `/opt/unixnu-linux/llvm/bin`).
