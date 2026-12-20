#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Portions derived from UniXNU/AdrenoMetal NativeAdrenoMetalPlugin.mm (MIT License).
"""C2b: enable QuartzCore triple-buffered latency in WindowServer via ca-triple-buffer=1.

Root cause (2026-12-04 C2 baseline + 2026-12-06 code audit):
- NativeAdrenoMetalV2.bundle did not port `ca-triple-buffer=1` from XnuCpuMetal / AdrenoMetal.
- Without CA_FORCE_TRIPLE_BUFFERED_LATENCY, CoreAnimation treats the display as double-buffered
  and drops frames whenever non-blocking swap_wait(N, timeout=0) sees `kIOReturnBusy` (latchHeld)
  while `X1EDpuFlipMaps = 3` already provides triple-buffered scanout surfaces.

Derived from refs/UniXNU_AdrenoMetal/NativeAdrenoMetalPlugin.mm (lines 768-787, MIT).
A/B switch: create /Library/GPUBundles/NativeAdrenoMetal.notriplebuf and restart WindowServer.
"""
import sys
from pathlib import Path

MARK = "X1E C2b ca-triple-buffer"

ANCHOR = "static BOOL nm_x1e_surface_hold_enabled(void)"
FALLBACK_ANCHOR = "@implementation NMV2CommandBuffer\n"

CODE = """// X1E C2b ca-triple-buffer (MIT, derived from UniXNU/AdrenoMetal NativeAdrenoMetalPlugin.mm):
// Read kern.bootargs via sysctlbyname and set QuartzCore's CA_FORCE_TRIPLE_BUFFERED_LATENCY
// in WindowServer when ca-triple-buffer=1 is present (disabled if NativeAdrenoMetal.notriplebuf exists).
static bool nm_x1e_boot_arg_set(const char *needle) {
    char args[2048] = {};
    size_t sz = sizeof(args) - 1;
    if (sysctlbyname("kern.bootargs", args, &sz, nullptr, 0) != 0) return false;
    size_t nlen = strlen(needle);
    const char *p = args;
    while ((p = strstr(p, needle)) != nullptr) {
        bool left_ok = (p == args) || p[-1] == ' ' || p[-1] == '\\t';
        bool right_ok = p[nlen] == '\\0' || p[nlen] == ' ' || p[nlen] == '\\t';
        if (left_ok && right_ok) return true;
        p += nlen;
    }
    return false;
}

__attribute__((constructor)) static void x1e_ca_triple_buffer_init(void) {
    const char *prog = getprogname();
    if (!prog || strcmp(prog, "WindowServer") != 0) return;
    if (access("/Library/GPUBundles/NativeAdrenoMetal.notriplebuf", F_OK) == 0) {
        os_log(OS_LOG_DEFAULT, "NativeAdrenoMetalV2: CA_FORCE_TRIPLE_BUFFERED_LATENCY disabled by .notriplebuf");
        return;
    }
    if (!nm_x1e_boot_arg_set("ca-triple-buffer=1")) return;
    auto setOption = reinterpret_cast<void (*)(unsigned, bool)>(dlsym(RTLD_DEFAULT, "CASetDebugOption"));
    auto optionName = reinterpret_cast<const char *(*)(unsigned)>(dlsym(RTLD_DEFAULT, "CAGetDebugOptionEnvVariableName"));
    unsigned index = ~0u;
    for (unsigned i = 0; optionName && i < 1024; ++i) {
        const char *name = optionName(i);
        if (!name) break;
        if (strcmp(name, "CA_FORCE_TRIPLE_BUFFERED_LATENCY") == 0) {
            index = i;
            break;
        }
    }
    const bool set = setOption && index != ~0u;
    if (set) setOption(index, true);
    os_log(OS_LOG_DEFAULT, "NativeAdrenoMetalV2: CA_FORCE_TRIPLE_BUFFERED_LATENCY %{public}s (option %u)",
           set ? "set" : "not found", index);
}

"""


def patch(src_root: Path) -> None:
    mm = src_root / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm"
    txt = mm.read_text()
    if MARK in txt:
        print(f"Already patched: {mm}")
        return

    # Ensure sysctlbyname / dlfcn / os_log headers are included (check if already present)
    extra_incs = ""
    if "<sys/sysctl.h>" not in txt:
        extra_incs += "#include <sys/sysctl.h>\n"
    if "<dlfcn.h>" not in txt:
        extra_incs += "#include <dlfcn.h>\n"
    if "<os/log.h>" not in txt:
        extra_incs += "#include <os/log.h>\n"
    if extra_incs:
        first_inc = txt.find("#include ")
        if first_inc < 0:
            first_inc = txt.find("#import ")
        if first_inc < 0:
            raise SystemExit(f"No #include/#import anchor found in {mm}")
        txt = txt[:first_inc] + extra_incs + txt[first_inc:]

    anchor = ANCHOR if ANCHOR in txt else FALLBACK_ANCHOR
    if anchor not in txt:
        raise SystemExit(f"Target anchor not found in {mm}")
    txt = txt.replace(anchor, CODE + anchor, 1)
    mm.write_text(txt)
    print(f"Patched: {mm}")


if __name__ == "__main__":
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.home() / "x1e-native-metal/src"
    patch(root)
