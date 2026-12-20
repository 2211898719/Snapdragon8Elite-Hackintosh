// SPDX-License-Identifier: BSD-2-Clause-Patent
// Probe: which IOSurfaces does the installed Metal driver refuse in newTextureWithDescriptor:iosurface:plane:?
// WebKit's GPU process logged iosurface_p0_bounds_err for BGRA8 views of 446x405, 484x128, 958x405, 512x405 surfaces.
// Build (arm64e, the GPU bundle has no arm64 slice): clang -arch arm64e -fobjc-arc -framework Metal -framework IOSurface
//   -framework Foundation iosurface_tex_probe.m -o iosurface_tex_probe
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurface.h>

static void probe(id<MTLDevice> dev, uint32_t w, uint32_t h, OSType fourcc, int bpe, size_t forceBpr) {
    NSMutableDictionary *p = [@{ (id)kIOSurfaceWidth: @(w), (id)kIOSurfaceHeight: @(h),
                                 (id)kIOSurfacePixelFormat: @(fourcc) } mutableCopy];
    if (bpe) p[(id)kIOSurfaceBytesPerElement] = @(bpe);
    if (forceBpr) p[(id)kIOSurfaceBytesPerRow] = @(forceBpr);
    if (getenv("PROBE_PLANES") && fourcc == '&BGA') {
        size_t bpr = forceBpr ? forceBpr : ((w * 4 + 63) & ~(size_t)63);
        p[(id)kIOSurfacePlaneInfo] = @[ @{ (id)kIOSurfacePlaneWidth: @(w), (id)kIOSurfacePlaneHeight: @(h),
            (id)kIOSurfacePlaneBytesPerElement: @(4), (id)kIOSurfacePlaneBytesPerRow: @(bpr),
            (id)kIOSurfacePlaneOffset: @(0), (id)kIOSurfacePlaneSize: @(bpr * h) } ];
    }
    IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)p);
    char cc[5] = { (char)(fourcc >> 24), (char)(fourcc >> 16), (char)(fourcc >> 8), (char)fourcc, 0 };
    if (!s) { printf("%4ux%-4u %s bpe=%d bpr=%zu: IOSurfaceCreate failed\n", w, h, cc, bpe, forceBpr); return; }
    size_t pc = IOSurfaceGetPlaneCount(s);
    printf("%4ux%-4u %s bpe=%d req_bpr=%zu: planes=%zu bpr=%zu h=%zu alloc=%zu", w, h, cc, bpe, forceBpr, pc,
           IOSurfaceGetBytesPerRow(s), IOSurfaceGetHeight(s), IOSurfaceGetAllocSize(s));
    IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
    uintptr_t base = (uintptr_t)IOSurfaceGetBaseAddress(s);
    for (size_t i = 0; i < pc; i++)
        printf(" | p%zu off=%lu bpr=%zu h=%zu w=%zu bpe=%zu", i, (unsigned long)((uintptr_t)IOSurfaceGetBaseAddressOfPlane(s, i) - base),
               IOSurfaceGetBytesPerRowOfPlane(s, i), IOSurfaceGetHeightOfPlane(s, i), IOSurfaceGetWidthOfPlane(s, i),
               IOSurfaceGetBytesPerElementOfPlane(s, i));
    IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                 width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    d.storageMode = MTLStorageModeManaged;
    if (getenv("PROBE_LAYOUT_ONLY") || IOSurfaceGetBytesPerRow(s) < (size_t)w * 4) {
        printf("  => (layout only)\n");
    } else {
        id<MTLTexture> t = [dev newTextureWithDescriptor:d iosurface:s plane:0];
        printf("  => %s\n", t ? "OK" : "NIL");
    }
    CFRelease(s);
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        printf("device: %s\n", dev ? dev.name.UTF8String : "(none)");
        if (!dev) return 1;
        const uint32_t sizes[][2] = { {446, 405}, {484, 128}, {958, 405}, {512, 405}, {512, 512}, {1472, 920} };
        for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
            uint32_t w = sizes[i][0], h = sizes[i][1];
            probe(dev, w, h, 'BGRA', 4, 0);
            probe(dev, w, h, '&BGA', 0, 0);
            probe(dev, w, h, 'BGRA', 4, (w * 4 + 15) & ~15u);
            probe(dev, w, h, '&BGA', 4, 0);
            probe(dev, w, h, '&BGA', 4, (w * 4 + 63) & ~63u);
        }
    }
    return 0;
}
