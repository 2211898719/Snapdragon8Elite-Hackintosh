// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real Metal resources. Keep the empty heaps alive and then reuse them in reverse.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import "piano-metal-device.h"
#include <stdio.h>
#include <stdint.h>
#include "piano-metal-resident.h"
enum { MiB = 1024*1024, Count = 14, Block = 4096 };
static BOOL exercise(id<MTLHeap> heap, id<MTLCommandQueue> queue, id<MTLBuffer> output, uint8_t val) {
    @autoreleasepool {
        id<MTLBuffer> b = [heap newBufferWithLength:heap.size options:MTLResourceStorageModePrivate];
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        if (!b || !cb || !blit || heap.usedSize != heap.size || b.length != heap.size) return NO;
        for (unsigned edge = 0; edge < 2; ++edge) {
            const NSUInteger off = edge ? b.length - Block : 0;
            [blit fillBuffer:b range:NSMakeRange(off, Block) value:(uint8_t)(val + edge)];
            [blit copyFromBuffer:b sourceOffset:off toBuffer:output destinationOffset:edge*Block size:Block];
        }
        [blit endEncoding];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [cb addCompletedHandler:^(id<MTLCommandBuffer> c) { (void)c; dispatch_semaphore_signal(done); }];
        [cb commit];
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 8*NSEC_PER_SEC)) ||
            cb.status != MTLCommandBufferStatusCompleted || cb.error) return NO;
        const uint8_t *p = output.contents;
        if (!p) return NO;
        for (NSUInteger i = 0; i < 2*Block; ++i)
            if (p[i] != val + i/Block) return NO;
    }
    return heap.usedSize == 0 && [heap maxAvailableSizeWithAlignment:4096] == heap.size;
}
int main(int argc, const char *argv[]) {
    BOOL resident = NO, requireRetired = NO;
    for (int i = 1; i < argc; ++i) {
        if (!resident && !strcmp(argv[i], "--resident")) resident = YES;
        else if (!requireRetired && !strcmp(argv[i], "--require-retired")) requireRetired = YES;
        else {
            fputs("usage: heap [--resident] [--require-retired]\n", stderr);
            return 64;
        }
    }
    int rc;
    @autoreleasepool {
        setbuf(stdout, NULL);
        id<MTLDevice> gpu = pianoTestDevice();
        if (!gpu) return 1;
        id<MTLCommandQueue> queue = [gpu newCommandQueue];
        id<MTLBuffer> output = [gpu newBufferWithLength:2*Block options:MTLResourceStorageModeShared];
        if (!queue || !output) return 2;
        if (resident && (rc = footprint("start"))) return rc;
        printf("budget recommended_MiB=%llu start=%lu\n",
           (unsigned long long)(gpu.recommendedMaxWorkingSetSize/MiB),(unsigned long)gpu.currentAllocatedSize);
        NSMutableArray<id<MTLHeap>> *all = [NSMutableArray arrayWithCapacity:Count];
        for (unsigned pass = 0; pass < 2; ++pass) {
            for (unsigned k = 0; k < Count; ++k) {
                @autoreleasepool {
                    const unsigned i = pass ? Count - 1 - k : k;
                    const NSUInteger size = (i < 6 ? 38 : 8) * MiB;
                    if (!pass) {
                        MTLHeapDescriptor *d = [MTLHeapDescriptor new];
                        d.storageMode = MTLStorageModePrivate;
                        d.type = MTLHeapTypeAutomatic;
                        d.size = size;
                        id<MTLHeap> h = [gpu newHeapWithDescriptor:d];
                        if (!h || h.size != size) return 3;
                        [all addObject:h];
                    }
                    if (!exercise(all[i],queue,output,(uint8_t)(21 + 2*i + 80*pass))) return 4;
                }
            }
            if (!pianoTestDeviceVerified(gpu)) return 5;
            if (resident && (rc = footprint(pass ? "reverse" : "forward"))) return rc;
            NSUInteger logical = 0, allocated = 0, used = 0;
            for (id<MTLHeap> h in all) {
                logical += h.size;
                allocated += h.currentAllocatedSize;
                used += h.usedSize;
            }
            printf("pass=%u heaps=%lu logical=%lu backing=%lu used=%lu device=%lu verified_bytes=%u\n",
                pass, (unsigned long)all.count, (unsigned long)logical, (unsigned long)allocated, (unsigned long)used,
                (unsigned long)gpu.currentAllocatedSize, Count*2*Block);
            if (used || logical != 292u * MiB || all.count != Count || allocated > logical) return 6;
            if (requireRetired && allocated) {
                fputs("empty heaps still report allocated storage\n", stderr);
                return 12;
            }
        }
        [all removeAllObjects];
        if (resident && (rc = footprint("closed"))) return rc;
        if (!pianoTestDeviceVerified(gpu)) return 7;
        printf("PASS retention after=%lu\n", (unsigned long)gpu.currentAllocatedSize);
        return 0;
    }
}
