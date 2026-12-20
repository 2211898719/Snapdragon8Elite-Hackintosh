// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// probe_bga_ubwc_size.m: Read-only G4e-0 probe on target macOS to measure
// IOSurface allocSize / plane layout for 2944x1840 '&BGA' vs 'BGRA',
// checking whether '&BGA' naturally provides >= 21,757,952 B (UBWC 4.0).
//
// Compile on target macOS:
//   clang -O2 -Wall -Wextra -framework Foundation -framework IOSurface probe_bga_ubwc_size.m -o probe_bga_ubwc_size

#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#include <stdio.h>
#include <stdint.h>

static void probeFormat(uint32_t fourcc, const char *name, size_t bpe) {
    NSDictionary *props = @{
        (id)kIOSurfaceWidth: @(2944),
        (id)kIOSurfaceHeight: @(1840),
        (id)kIOSurfacePixelFormat: @(fourcc),
        (id)kIOSurfaceBytesPerElement: @(bpe),
    };
    IOSurfaceRef surf = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    if (!surf) {
        printf("[%s] IOSurfaceCreate failed\n", name);
        return;
    }
    const size_t allocSize = IOSurfaceGetAllocSize(surf);
    const size_t bpr = IOSurfaceGetBytesPerRow(surf);
    const size_t planes = IOSurfaceGetPlaneCount(surf);
    const uint64_t ubwcNeed = 21757952ULL; // 90112 (flag) + 21667840 (pixel)
    printf("[%s] fourcc=0x%08x w=%zu h=%zu bpr=%zu planes=%zu allocSize=%zu (vs UBWC 21757952: %+lld bytes, %s)\n",
           name, fourcc, IOSurfaceGetWidth(surf), IOSurfaceGetHeight(surf), bpr, planes,
           allocSize, (long long)allocSize - (long long)ubwcNeed,
           allocSize >= ubwcNeed ? "FITS_UBWC" : "TOO_SMALL");
    for (size_t p = 0; p < planes; p++) {
        printf("  plane[%zu]: w=%zu h=%zu bpr=%zu bpe=%zu\n",
               p, IOSurfaceGetWidthOfPlane(surf, p), IOSurfaceGetHeightOfPlane(surf, p),
               IOSurfaceGetBytesPerRowOfPlane(surf, p), IOSurfaceGetBytesPerElementOfPlane(surf, p));
    }
    CFRelease(surf);
}

int main(void) {
    @autoreleasepool {
        probeFormat(0x42475241u /* 'BGRA' */, "BGRA", 4);
        probeFormat(0x26424741u /* '&BGA' */, "&BGA_bpe1", 1);
        probeFormat(0x26424741u /* '&BGA' */, "&BGA_bpe4", 4);
    }
    return 0;
}
