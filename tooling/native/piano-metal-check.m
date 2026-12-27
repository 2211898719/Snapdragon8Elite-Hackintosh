// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real Metal device regression. The standard build uses system discovery.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#import <MetalPerformanceShadersGraph/MetalPerformanceShadersGraph.h>
#import "piano-metal-device.h"
#include <stdint.h>
#include <stdio.h>
#include <time.h>

enum { MiB = 1u << 20, HeapBytes = 8u * MiB, Samples = 32, Rows = 1024, Cols = 2048, K = 16 };

static uint64_t now(void)
{
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static BOOL waitForCommands(id<MTLCommandBuffer> cb)
{
    if (!cb) return NO;
    dispatch_semaphore_t retired = dispatch_semaphore_create(0);
    [cb addCompletedHandler:^(id<MTLCommandBuffer> _) { (void)_; dispatch_semaphore_signal(retired); }];
    [cb commit];
    return !dispatch_semaphore_wait(retired, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC))
        && cb.status == MTLCommandBufferStatusCompleted && !cb.error;
}

static BOOL matches(id<MTLBuffer> output, uint8_t value)
{
    const uint8_t *bytes = output.contents;
    if (!bytes || output.length != 4096) return NO;
    for (NSUInteger i = 0; i < output.length; ++i) if (bytes[i] != value) return NO;
    return YES;
}

static BOOL fillAndRead(id<MTLCommandBuffer> cb, id<MTLBuffer> source, NSUInteger offset,
                        id<MTLBuffer> output, uint8_t value)
{
    if (!source || offset > source.length || source.length - offset < 4096) return NO;
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    if (!blit) return NO;
    [blit fillBuffer:source range:NSMakeRange(offset, 4096) value:value];
    [blit copyFromBuffer:source sourceOffset:offset toBuffer:output destinationOffset:0 size:4096];
    [blit endEncoding];
    return YES;
}

static BOOL checkHeap(id<MTLCommandQueue> queue, id<MTLBuffer> output)
{
    MTLHeapDescriptor *desc = [MTLHeapDescriptor new];
    desc.storageMode = MTLStorageModePrivate;
    desc.size = HeapBytes;
    id<MTLHeap> h = [queue.device newHeapWithDescriptor:desc];
    if (!h || h.size != HeapBytes) return NO;
    for (uint8_t i = 0; i < 16; ++i) {
        @autoreleasepool {
            id<MTLBuffer> b = [h newBufferWithLength:HeapBytes options:MTLResourceStorageModePrivate];
            if (!b || h.usedSize != HeapBytes) return NO;
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            if (!fillAndRead(cb, b, (i % 2) ? HeapBytes - 4096 : 0, output, 21 + i)) return NO;
            if (i % 2) {
                [b makeAliasable];
                if (h.usedSize || h.currentAllocatedSize != HeapBytes) return NO;
            }
            if (!waitForCommands(cb) || !matches(output, 21 + i)) return NO;
        }
        if (h.size != HeapBytes || h.usedSize || [h maxAvailableSizeWithAlignment:4096] != HeapBytes) return NO;
    }
    printf("heap iterations=16 capacity=%lu backing=%lu\n",
           (unsigned long)h.size, (unsigned long)h.currentAllocatedSize);
    return YES;
}

static BOOL checkTemporary(id<MTLCommandQueue> queue, id<MTLBuffer> output)
{
    MPSMatrixDescriptor *desc = [MPSMatrixDescriptor matrixDescriptorWithRows:Rows columns:Cols
        rowBytes:Cols * sizeof(float) dataType:MPSDataTypeFloat32];
    NSUInteger reference = 0, peak = 0;
    for (uint8_t i = 0; i < Samples; ++i) {
        @autoreleasepool {
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            if (!cb) return NO;
            MPSTemporaryMatrix *t = [MPSTemporaryMatrix temporaryMatrixWithCommandBuffer:cb matrixDescriptor:desc];
            if (!t || !t.data || !fillAndRead(cb, t.data, t.offset, output, 130 + i)) return NO;
            t.readCount = 0;
            if (!waitForCommands(cb) || !matches(output, 130 + i)) return NO;
        }
        NSUInteger used = queue.device.currentAllocatedSize;
        if (i == 7) reference = used;
        if (i >= 7 && used > peak) peak = used;
    }
    printf("temporary iterations=%d warm=%lu peak=%lu\n", Samples,
           (unsigned long)reference, (unsigned long)peak);
    return reference && peak >= reference && peak - reference < 4u * HeapBytes;
}

// Deliberately vary the inputs every iteration. Products and sums are
// exactly representable in binary32, so a stale or partial result fails.
static BOOL checkGraph(id<MTLCommandQueue> queue)
{
    MPSGraph *g = [MPSGraph new];
    MPSGraphTensor *x = [g placeholderWithShape:@[@(Rows), @(K)] dataType:MPSDataTypeFloat32 name:nil];
    MPSGraphTensor *y = [g placeholderWithShape:@[@(K), @(Cols)] dataType:MPSDataTypeFloat32 name:nil];
    MPSGraphTensor *out = [g reLUWithTensor:[g matrixMultiplicationWithPrimaryTensor:x
        secondaryTensor:y name:nil] name:nil];
    id<MTLBuffer> a = [queue.device newBufferWithLength:Rows * K * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b = [queue.device newBufferWithLength:K * Cols * sizeof(float) options:MTLResourceStorageModeShared];
    NSMutableData *storage = [NSMutableData dataWithLength:Rows * Cols * sizeof(float)];
    float *p = a.contents, *q = b.contents, *actual = storage.mutableBytes;
    if (!x || !y || !out || !p || !q || !actual) return NO;
    NSUInteger warm = 0, peak = 0;
    uint64_t elapsed = 0;
    for (int iteration = 0; iteration < Samples; ++iteration) {
        @autoreleasepool {
            for (int j = 0; j < Rows * K; ++j) p[j] = (j / K) % 7 - 2 + iteration;
            for (int j = 0; j < K * Cols; ++j) q[j] = 1 + (j % Cols) % 11;
            MPSGraphTensorData *da = [[MPSGraphTensorData alloc] initWithMTLBuffer:a
                shape:@[@(Rows), @(K)] dataType:MPSDataTypeFloat32];
            MPSGraphTensorData *db = [[MPSGraphTensorData alloc] initWithMTLBuffer:b
                shape:@[@(K), @(Cols)] dataType:MPSDataTypeFloat32];
            if (!da || !db) return NO;
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            MPSGraphExecutionDescriptor *ed = [MPSGraphExecutionDescriptor new];
            __block BOOL success = NO;
            ed.completionHandler = ^(MPSGraphTensorDataDictionary *result, NSError *err) {
                (void)result;
                success = !err;
                dispatch_semaphore_signal(done);
            };
            uint64_t start = now();
            NSDictionary *rr = [g runAsyncWithMTLCommandQueue:queue feeds:@{x:da, y:db}
                targetTensors:@[out] targetOperations:nil executionDescriptor:ed];
            if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC)) ||
                !success || !rr[out]) return NO;
            if (iteration >= 8) elapsed += now() - start;
            memset(actual, 0xff, storage.length);
            [[rr[out] mpsndarray] readBytes:actual strideBytes:nil];
            for (int j = 0; j < Rows * Cols; ++j) {
                int left = (j / Cols) % 7 - 2 + iteration;
                if (actual[j] != K * MAX(left, 0) * (1 + (j % Cols) % 11)) return NO;
            }
        }
        NSUInteger used = queue.device.currentAllocatedSize;
        if (iteration == 7) warm = used;
        if (iteration >= 7 && used > peak) peak = used;
    }
    printf("graph iterations=%d elements=%d warm=%lu peak=%lu average_us=%.2f\n",
           Samples, Samples * Rows * Cols, (unsigned long)warm, (unsigned long)peak,
           elapsed / (1000.0 * (Samples - 8)));
    return warm && peak >= warm && peak - warm < 8u * HeapBytes;
}

int main(void)
{
    @autoreleasepool {
        setbuf(stdout, NULL);
        id<MTLDevice> device = pianoTestDevice();
        if (!device) return 1;
        printf("device=%s\n", device.name.UTF8String);
        id<MTLCommandQueue> queue = [device newCommandQueue];
        id<MTLBuffer> output = [device newBufferWithLength:4096 options:MTLResourceStorageModeShared];
        if (!queue || !output) return 2;
        @autoreleasepool { if (!checkHeap(queue, output)) return 3; }
        @autoreleasepool { if (!checkTemporary(queue, output)) return 4; }
        if (!pianoTestDeviceVerified(device)) return 6;
        @autoreleasepool { if (!checkGraph(queue)) return 5; }
        if (!pianoTestDeviceVerified(device)) return 6;
        puts("PASS Metal heap, MPS temporary matrix, MPSGraph");
        return 0;
    }
}
