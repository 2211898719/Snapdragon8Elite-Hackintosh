#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""R3: hold IOSurface use counts while a command buffer that touches the surface is in flight.

Symptom (user video 2026-12-03, NativeAdrenoMetalV2 with the segment-end CCU clean applied):
a window that is redrawn continuously (Activity Monitor CPU History meter, CPU-drawn) is shown
half transparent for one camera frame while being dragged over another window / the Dock; the
frames before and after show it opaque at the same position -> one panel refresh composited
without (or with a cleared) window surface.

Root cause (code review): NativeAdrenoMetalV2 never calls IOSurfaceIncrementUseCount
(`NMV2Texture::_iosurfaceUseCounted` is only ever cleared in dealloc). On real macOS the GPU
driver keeps a surface "in use" while command buffers referencing it are in flight, and
CoreAnimation backing stores check IOSurfaceIsInUse() before reusing a buffer. Without it, an
app can clear and redraw a window buffer on the CPU while WindowServer's composite that samples
it is still queued on the GPU.

Fix: at commit, collect the IOSurfaces behind every NMV2Texture / NMV2Buffer retained by the
command buffer (following texture views and buffer-backed textures), CFRetain them and call
IOSurfaceIncrementUseCount; release them as soon as the command buffer completes (before events,
presents and completed handlers) or in dealloc if it never completes.
UniXNU AdrenoMetal (MIT, NativeBridgeMetalFrontend.mm `countUse`) holds the count for the whole
texture lifetime in the render server; this version is per in-flight command buffer, all processes.

Part 2 (WindowServer only, 2026-12-03 after lock-screen / app-open regressions): every IOSurface-backed
texture created in WindowServer holds a use count for its whole lifetime (existing
`_iosurfaceUseCounted` flag, decremented in NMV2Texture dealloc), so a buffer that WindowServer still
shows as layer contents between composites is not recycled by its producer (app backing stores,
Aerial wallpaper video pool). A/B: /Library/GPUBundles/NativeAdrenoMetal.nosurfacehold.

A/B switch: create /Library/GPUBundles/NativeAdrenoMetal.nosurfaceuse (or set
NM_V2_DISABLE_SURFACE_USE=1) and restart the GPU clients to disable it.
"""
import sys
from pathlib import Path

MARK = "X1E R3 surface use count"


def patch(src_root: Path) -> None:
    mm = src_root / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm"
    txt = mm.read_text()
    if MARK in txt:
        print(f"Already patched: {mm}")
        return

    edits = [
        # 1. Per-command-buffer state.
        (
            "    uintptr_t _retainedRecent[64];\n",
            "    uintptr_t _retainedRecent[64];\n"
            "    std::vector<IOSurfaceRef> _x1eSurfaceUse; // X1E R3 surface use count: CFRetained + use-counted\n"
            "    BOOL _x1eSurfaceUseAcquired;\n",
        ),
        # 1b. Declarations (NMV2CommandQueue's _commitBuffer: is implemented before NMV2CommandBuffer).
        (
            "- (void)_runCommitTimeUboCopies;\n",
            "- (void)_runCommitTimeUboCopies;\n"
            "- (void)_x1eAcquireSurfaceUse; // X1E R3 surface use count\n"
            "- (void)_x1eReleaseSurfaceUse;\n",
        ),
        # 2. Helpers.
        (
            "@implementation NMV2CommandBuffer\n",
            "// X1E R3 surface use count: keep IOSurfaceIsInUse() true while GPU work that reads/writes the\n"
            "// surface is in flight, so CoreAnimation does not recycle a window buffer under a queued composite.\n"
            "static BOOL nm_x1e_surface_use_enabled(void) {\n"
            "    static dispatch_once_t once;\n"
            "    static BOOL enabled = YES;\n"
            "    dispatch_once(&once, ^{\n"
            "        const char *env = getenv(\"NM_V2_DISABLE_SURFACE_USE\");\n"
            "        if ((env && env[0] == '1') ||\n"
            "            access(\"/Library/GPUBundles/NativeAdrenoMetal.nosurfaceuse\", F_OK) == 0) {\n"
            "            enabled = NO;\n"
            "        }\n"
            "    });\n"
            "    return enabled;\n"
            "}\n"
            "\n"
            "static IOSurfaceRef nm_x1e_object_surface(__unsafe_unretained id obj) {\n"
            "    if (NMV2Texture *t = nm_v2_as_texture(obj)) {\n"
            "        for (int depth = 0; t && depth < 8; ++depth) {\n"
            "            if (t->_iosurface) return t->_iosurface;\n"
            "            if (t->_parentBuffer && t->_parentBuffer->_iosurface) return t->_parentBuffer->_iosurface;\n"
            "            t = t->_parentTexture;\n"
            "        }\n"
            "        return nullptr;\n"
            "    }\n"
            "    if (NMV2Buffer *b = nm_v2_as_buffer(obj)) return b->_iosurface;\n"
            "    return nullptr;\n"
            "}\n"
            "\n"
            "@implementation NMV2CommandBuffer\n"
            "- (void)_x1eAcquireSurfaceUse {\n"
            "    if (!nm_x1e_surface_use_enabled()) return;\n"
            "    NSArray *objs = nil;\n"
            "    NMV2_LOCK(self) {\n"
            "        if (_x1eSurfaceUseAcquired) return;\n"
            "        _x1eSurfaceUseAcquired = YES;\n"
            "        objs = [_retainedObjects copy];\n"
            "    }\n"
            "    std::vector<IOSurfaceRef> surfs;\n"
            "    for (id obj in objs) {\n"
            "        IOSurfaceRef s = nm_x1e_object_surface(obj);\n"
            "        if (s && std::find(surfs.begin(), surfs.end(), s) == surfs.end()) surfs.push_back(s);\n"
            "    }\n"
            "    for (IOSurfaceRef s : surfs) {\n"
            "        CFRetain(s);\n"
            "        IOSurfaceIncrementUseCount(s);\n"
            "    }\n"
            "    NMV2_LOCK(self) {\n"
            "        _x1eSurfaceUse.insert(_x1eSurfaceUse.end(), surfs.begin(), surfs.end());\n"
            "    }\n"
            "}\n"
            "- (void)_x1eReleaseSurfaceUse {\n"
            "    std::vector<IOSurfaceRef> surfs;\n"
            "    NMV2_LOCK(self) {\n"
            "        surfs.swap(_x1eSurfaceUse);\n"
            "    }\n"
            "    for (IOSurfaceRef s : surfs) {\n"
            "        IOSurfaceDecrementUseCount(s);\n"
            "        CFRelease(s);\n"
            "    }\n"
            "}\n",
        ),
        # 3. Acquire on the queue commit path.
        (
            "- (void)_commitBuffer:(NMV2CommandBuffer *)cb preferInline:(BOOL)preferInline {\n"
            "    if (!cb) return;\n",
            "- (void)_commitBuffer:(NMV2CommandBuffer *)cb preferInline:(BOOL)preferInline {\n"
            "    if (!cb) return;\n"
            "    [cb _x1eAcquireSurfaceUse]; // X1E R3 surface use count\n",
        ),
        # 4. Acquire on the queue-less commit path.
        (
            "        [_queue _commitBuffer:self preferInline:inlineCommitEnabled];\n"
            "        return;\n"
            "    }\n"
            "    [self _runCommitTimeUboCopies];\n",
            "        [_queue _commitBuffer:self preferInline:inlineCommitEnabled];\n"
            "        return;\n"
            "    }\n"
            "    [self _x1eAcquireSurfaceUse]; // X1E R3 surface use count\n"
            "    [self _runCommitTimeUboCopies];\n",
        ),
        # 5. Release on completion, before events / presents / completed handlers.
        (
            "    // Signal encoded events whether or not the command buffer succeeded",
            "    [self _x1eReleaseSurfaceUse]; // X1E R3 surface use count: GPU work retired (or failed)\n"
            "    // Signal encoded events whether or not the command buffer succeeded",
        ),
    ]
    for old, new in edits:
        if txt.count(old) != 1:
            raise SystemExit(f"Anchor not found exactly once in {mm}:\n{old}")
        txt = txt.replace(old, new, 1)

    # 7. WindowServer only: hold the use count for the whole life of every IOSurface-backed texture
    #    (UniXNU AdrenoMetal `countUse`). Covers the gap between frames, when WindowServer still has
    #    an app buffer as layer contents but no command buffer referencing it is in flight, so the
    #    app could start redrawing it before the next composite (blank first frames on app open).
    #    Uses the existing `_iosurfaceUseCounted` flag; NMV2Texture dealloc already decrements it.
    #    Views share the parent's count (they retain `_parentTexture`).
    #    A/B: /Library/GPUBundles/NativeAdrenoMetal.nosurfacehold disables this part only.
    # 7b (2026-12-04): skip multi-plane (YCbCr video: 420v / 420f / x420) surfaces. Video pools
    #    (CVPixelBufferPool) recycle a frame only when IOSurfaceIsInUse() is false; CoreAnimation keeps
    #    the textures, so a lifetime hold made the Aerial lock-screen pool allocate a new 4K x420 frame
    #    every time, and WindowServer pinned 146 of them (~3.9 GB RAM + GPU VA, 4.27b va-dump): stutter,
    #    VaSpaceExhausted, black wallpaper. Video frames are written by the decoder, not redrawn in
    #    place, so they do not need the hold; the per-command-buffer use count (part 1) still covers them.
    #    research/2026-12-04-gpu-lockscreen-wallpaper.
    hold_helper = (
        "static BOOL nm_x1e_surface_hold_enabled(void) { // X1E R3 surface use count (render-server hold)\n"
        "    static dispatch_once_t once;\n"
        "    static BOOL enabled = NO;\n"
        "    dispatch_once(&once, ^{\n"
        "        const char *prog = getprogname();\n"
        "        enabled = prog && strcmp(prog, \"WindowServer\") == 0 &&\n"
        "                  access(\"/Library/GPUBundles/NativeAdrenoMetal.nosurfacehold\", F_OK) != 0;\n"
        "    });\n"
        "    return enabled;\n"
        "}\n"
        "\n"
    )
    anchor = "- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)desc"
    first = txt.find(anchor)
    if first < 0:
        raise SystemExit("newTextureWithDescriptor: not found")
    # Insert the helper before the @implementation that contains the first IOSurface texture factory.
    impl = txt.rfind("\n@implementation ", 0, first)
    if impl < 0:
        raise SystemExit("@implementation before newTextureWithDescriptor: not found")
    txt = txt[: impl + 1] + hold_helper + txt[impl + 1:]

    import re
    site_re = re.compile(r"^( +)CFRetain\(iosurface\);\n\1tex->_iosurface = iosurface;\n", re.M)

    def add_hold(m):
        ind = m.group(1)
        return (
            m.group(0)
            + f"{ind}if (nm_x1e_surface_hold_enabled() && !tex->_iosurfaceUseCounted &&\n"
            + f"{ind}    IOSurfaceGetPlaneCount(iosurface) < 2) {{ // X1E R3 surface use count (not video, see 7b)\n"
            + f"{ind}    IOSurfaceIncrementUseCount(iosurface);\n"
            + f"{ind}    tex->_iosurfaceUseCounted = YES;\n"
            + f"{ind}}}\n"
        )

    txt, sites = site_re.subn(add_hold, txt)
    if sites != 4:
        raise SystemExit(f"expected 4 IOSurface texture sites, found {sites}")

    # 8. Outside WindowServer: a command buffer that touches an IOSurface does not return from
    #    -commit until it has been submitted to the kernel. Command buffers with sealed segments,
    #    event waits or shadow work are otherwise submitted later on `_submitQueue`; the app can
    #    hand the surface to WindowServer first, whose composite then reaches the (in-order) ring
    #    before the app's drawing -> half-drawn / transparent new windows.
    #    Skipped when it could deadlock: event waits, called on the submit / present / callback queue.
    #    A/B: /Library/GPUBundles/NativeAdrenoMetal.nosubmitwait.
    edits2 = [
        (
            "- (void)_x1eReleaseSurfaceUse;\n",
            "- (void)_x1eReleaseSurfaceUse;\n"
            "- (void)_x1eWaitSubmittedIfSharedSurface;\n",
        ),
        (
            "- (void)_x1eReleaseSurfaceUse {\n",
            "- (void)_x1eWaitSubmittedIfSharedSurface {\n"
            "    static dispatch_once_t once;\n"
            "    static BOOL enabled = NO;\n"
            "    dispatch_once(&once, ^{\n"
            "        const char *prog = getprogname();\n"
            "        enabled = !(prog && strcmp(prog, \"WindowServer\") == 0) &&\n"
            "                  access(\"/Library/GPUBundles/NativeAdrenoMetal.nosubmitwait\", F_OK) != 0;\n"
            "    });\n"
            "    if (!enabled || !_queue) return;\n"
            "    BOOL need = NO;\n"
            "    NMV2_LOCK(self) {\n"
            "        need = !_x1eSurfaceUse.empty() && !_hasEventWaits;\n"
            "    }\n"
            "    if (!need) return;\n"
            "    if (tNMV2ActiveSubmitQueue != nullptr ||\n"
            "        dispatch_get_specific(&kNMV2SubmitQueueKey) != nullptr) return;\n"
            "    NMV2DeviceState *st = nm_v2_state(_device);\n"
            "    if (st && dispatch_get_specific(&kNMV2PresentQueueKey) == (__bridge void *)st) return;\n"
            "    [_waitCond lock];\n"
            "    if ([self _isOccupyingCallbackQueueLocked]) {\n"
            "        [_waitCond unlock];\n"
            "        return;\n"
            "    }\n"
            "    while (!_submitDone) {\n"
            "        [_waitCond wait];\n"
            "    }\n"
            "    [_waitCond unlock];\n"
            "}\n"
            "- (void)_x1eReleaseSurfaceUse {\n",
        ),
        (
            "        [_queue _commitBuffer:self preferInline:inlineCommitEnabled];\n"
            "        return;\n",
            "        [_queue _commitBuffer:self preferInline:inlineCommitEnabled];\n"
            "        [self _x1eWaitSubmittedIfSharedSurface]; // X1E R3 surface use count: submit-before-handoff\n"
            "        return;\n",
        ),
    ]
    for old, new in edits2:
        if txt.count(old) != 1:
            raise SystemExit(f"Anchor (part 3) not found exactly once in {mm}:\n{old}")
        txt = txt.replace(old, new, 1)

    # 6. Release in dealloc if the command buffer never completed.
    import re
    m = re.search(r"(@implementation NMV2CommandBuffer\n.*?\n- \(void\)dealloc \{\n)", txt, re.S)
    if not m:
        raise SystemExit("NMV2CommandBuffer dealloc not found")
    txt = txt[: m.end()] + "    [self _x1eReleaseSurfaceUse]; // X1E R3 surface use count\n" + txt[m.end():]

    mm.write_text(txt)
    print(f"Patched: {mm}")


if __name__ == "__main__":
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.home() / "x1e-native-metal/src"
    patch(root)
