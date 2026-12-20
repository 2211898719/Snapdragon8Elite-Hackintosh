// SPDX-License-Identifier: BSD-2-Clause-Patent
// Probe the inputs of QuartzCore's CA::WindowServer::IOMFBDisplay::framebuffer_pixel_format() on macOS 27.2.1 (26B131):
// the CFStrings CADeviceSupportsUniversalCompression() looks up, its result and CADeviceUseFramebufferCompression()'s,
// and the IOMFBDisplay vtable slots +0x800 / +0xa50 (printed unslid, named from `dyld_info -disassemble`).
// Unslid addresses below are from 26B131's dyld cache only.
// clang -arch arm64e -fobjc-arc -framework QuartzCore -framework Foundation ca_fbformat_probe.m -o ca_fbformat_probe
#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>
#include <mach-o/dyld.h>
#include <ptrauth.h>

static intptr_t qcSlide(void) {
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
        if (strstr(_dyld_get_image_name(i), "QuartzCore.framework/Versions/A/QuartzCore")) return _dyld_get_image_vmaddr_slide(i);
    return 0;
}

static void showString(const char *what, uintptr_t unslid, intptr_t slide) {
    CFStringRef s = (CFStringRef)(void *)(unslid + slide);
    char buf[256] = "?";
    CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8);
    printf("%s @%#lx = \"%s\"\n", what, (unsigned long)unslid, buf);
}

static int callBool(uintptr_t unslid, intptr_t slide) {
    void *raw = (void *)(unslid + slide);
    int (*fn)(void) = ptrauth_sign_unauthenticated(raw, ptrauth_key_function_pointer, 0);
    return fn();
}

int main(void) {
    @autoreleasepool {
        (void)[CALayer class];
        const intptr_t slide = qcSlide();
        printf("QuartzCore slide %#lx\n", (unsigned long)slide);
        showString("UniversalCompression key 1", 0x1E2D1E9F0, slide);
        showString("UniversalCompression key 2", 0x1E2D1EA10, slide);
        printf("CADeviceSupportsUniversalCompression() = %d\n", callBool(0x18DFEFE70, slide));
        printf("CADeviceUseFramebufferCompression()    = %d\n", callBool(0x18DFEFB78, slide));
        const uintptr_t vt = 0x1E2D05B88 + 0x10 + slide;
        for (unsigned off = 0x800; off <= 0xa50; off += 0x250) {
            uintptr_t p = (uintptr_t)ptrauth_strip(*(void **)(vt + off), ptrauth_key_asia);
            printf("IOMFBDisplay vtable +%#x -> unslid %#lx\n", off, (unsigned long)(p - slide));
        }
    }
    return 0;
}
