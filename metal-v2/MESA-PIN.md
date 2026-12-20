# Mesa upstream pin (F1 bundle)

`build-bundle-f1-a830-debian.sh` does **not** vendor Mesa. It links the
freedreno/ir3/nir/compiler archives from a Mesa checkout the build host
provides:

| Item | Value |
|---|---|
| Upstream | https://gitlab.freedesktop.org/mesa/mesa (freedesktop.org) |
| Source location | `$MESA_SRC` (default: `<metal-v2>/mesa` next to the script) |
| Build location | `$MESA_BLD` (default: `<metal-v2>/build-mesa-arm64e`) |
| Cross template | `meson-cross-darwin-arm64e.ini.in` (in this directory) |
| Pinned commit | **Not recorded in the build host snapshot** — the Debian checkout under `native-metal-v2/f1-stage-c-work/mesa` is a plain source snapshot without a `.git` directory, so no commit hash could be verified. Record the exact commit here when the host checkout is re-cloned from upstream: `git -C "$MESA_SRC" rev-parse HEAD`. |
| Required archives | `libfreedreno_ir3.a`, `libir3encode.a`, `libir3decode.a`, `libisaspec.a`, `libfreedreno_common.a`, `libnir.a`, `libcompiler.a`, `libmesa_util.a` (see `MESA_ARCHIVES` in the build script) |

The bundle is only reproducible once the Mesa commit is pinned in the table
above; until then, rebuilds depend on the host's Mesa snapshot.
