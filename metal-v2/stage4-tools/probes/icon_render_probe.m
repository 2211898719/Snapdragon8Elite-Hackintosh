// SPDX-License-Identifier: MIT
// Probe NSWorkspace / IconServices icon rendering on macOS 27 (arm64e).
// Renders 32x32 (16pt @2x) and 128x128 icons for exact Activity Monitor processes.
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#include <stdio.h>

static void dumpIcon(NSString *appPath, NSString *tag, NSString *outDir, int px) {
    NSImage *img = [[NSWorkspace sharedWorkspace] iconForFile:appPath];
    if (!img) {
        printf("[%s] iconForFile returned nil\n", tag.UTF8String);
        return;
    }

    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL
                      pixelsWide:px
                      pixelsHigh:px
                   bitsPerSample:8
                 samplesPerPixel:4
                        hasAlpha:YES
                        isPlanar:NO
                  colorSpaceName:NSDeviceRGBColorSpace
                    bitmapFormat:0
                     bytesPerRow:px * 4
                    bitsPerPixel:32];
    if (!rep) {
        printf("[%s] failed to allocate NSBitmapImageRep\n", tag.UTF8String);
        return;
    }

    NSGraphicsContext *ctx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:ctx];
    [[NSColor clearColor] set];
    NSRectFill(NSMakeRect(0, 0, px, px));
    [img drawInRect:NSMakeRect(0, 0, px, px)
           fromRect:NSZeroRect
          operation:NSCompositingOperationCopy
           fraction:1.0];
    [ctx flushGraphics];
    [NSGraphicsContext restoreGraphicsState];

    const uint8_t *data = [rep bitmapData];
    size_t total = (size_t)px * (size_t)px;
    size_t nonzero = 0, transparent = 0, white = 0, gray = 0;
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < total; i++) {
        uint8_t r = data[i * 4 + 0];
        uint8_t g = data[i * 4 + 1];
        uint8_t b = data[i * 4 + 2];
        uint8_t a = data[i * 4 + 3];
        if (a == 0) transparent++;
        if (r || g || b || a) nonzero++;
        if (r >= 250 && g >= 250 && b >= 250 && a >= 250) white++;
        if (abs((int)r - (int)g) <= 2 && abs((int)g - (int)b) <= 2 && a > 0) gray++;
        hash ^= ((uint64_t)r << 24) | ((uint64_t)g << 16) | ((uint64_t)b << 8) | a;
        hash *= 1099511628211ULL;
    }

    NSString *outPath = [NSString stringWithFormat:@"%@/%@_%d.png", outDir, tag, px];
    NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    [png writeToFile:outPath atomically:YES];

    printf("[%-16s %dx%d] total=%zu nonzero=%zu transp=%zu white=%zu gray=%zu fnv=0x%016llx -> %s\n",
           tag.UTF8String, px, px, total, nonzero, transparent, white, gray,
           (unsigned long long)hash, outPath.UTF8String);
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        NSString *outDir = (argc > 1) ? [NSString stringWithUTF8String:argv[1]] : @"/tmp/icon-probe";
        [[NSFileManager defaultManager] createDirectoryAtPath:outDir
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:nil];
        struct { const char *tag; const char *path; } apps[] = {
            {"finder", "/System/Library/CoreServices/Finder.app"},
            {"actmon", "/System/Applications/Utilities/Activity Monitor.app"},
            {"viewbridge", "/System/Library/PrivateFrameworks/ViewBridge.framework/Versions/A/XPCServices/ViewBridgeAuxiliary.xpc"},
            {"quicklookui", "/System/Library/Frameworks/QuickLookUI.framework/Versions/A/XPCServices/QuickLookUIService.xpc"},
            {"journalwidget", "/System/Applications/Journal.app/Contents/PlugIns/JournalWidgets.appex"},
            {"journal", "/System/Applications/Journal.app"},
        };
        for (size_t i = 0; i < sizeof(apps) / sizeof(apps[0]); i++) {
            NSString *p = [NSString stringWithUTF8String:apps[i].path];
            NSString *t = [NSString stringWithUTF8String:apps[i].tag];
            dumpIcon(p, t, outDir, 32);
            dumpIcon(p, t, outDir, 128);
        }
    }
    return 0;
}
