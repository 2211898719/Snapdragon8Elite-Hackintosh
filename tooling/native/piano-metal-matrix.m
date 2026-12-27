// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compare the *same* 1024 x 16 x 2048 workload on each explicitly opened plugin.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#import "piano-metal-device.h"
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>

enum { M = 1024, N = 2048, K = 16, Samples = 32, Warmup = 8 };

static int cmpDuration(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x > y ? 1 : x < y ? -1 : 0;
}

static MPSMatrix *makeMatrix(id<MTLDevice> device, NSUInteger rows, NSUInteger columns)
{
    MPSMatrixDescriptor *desc = [MPSMatrixDescriptor matrixDescriptorWithRows:rows columns:columns
        rowBytes:columns * sizeof(float) dataType:MPSDataTypeFloat32];
    id<MTLBuffer> buf = [device newBufferWithLength:rows * columns * sizeof(float)
                            options:MTLResourceStorageModeShared];
    if (!buf || !desc || !buf.contents) return nil;
    return [[MPSMatrix alloc] initWithBuffer:buf descriptor:desc];
}

static int checkMatrix(id<MTLDevice> gpu)
{
    id<MTLCommandQueue> queue = [gpu newCommandQueue];
    MPSMatrix *a = makeMatrix(gpu, M, K);
    MPSMatrix *b = makeMatrix(gpu, K, N);
    MPSMatrix *c = makeMatrix(gpu, M, N);
    if (!queue || queue.device != gpu || !a || !b || !c) return 2;
    MPSMatrixMultiplication *mul = [[MPSMatrixMultiplication alloc] initWithDevice:gpu
        transposeLeft:NO transposeRight:NO resultRows:M resultColumns:N interiorColumns:K alpha:1 beta:0];
    if (!mul || mul.device != gpu || !pianoTestDeviceVerified(gpu)) return 3;
    uint64_t ns[Samples-Warmup] = {0}, total = 0;
    NSUInteger warm = 0, peak = 0;
    for (int iteration = 0; iteration < Samples; ++iteration) {
        @autoreleasepool {
            float *left = a.data.contents, *right = b.data.contents, *out = c.data.contents;
            if (!left || !right || !out) return 4;
            for (int j = 0; j < M*K; ++j) left[j] = (j/K)%7 - 2 + iteration;
            for (int j = 0; j < K*N; ++j) right[j] = 1 + (j%N)%11;
            memset(out, 0xff, M*N*sizeof(float));
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            uint64_t before = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            if (!cb) return 5;
            [mul encodeToCommandBuffer:cb leftMatrix:a rightMatrix:b resultMatrix:c];
            [cb addCompletedHandler:^(id<MTLCommandBuffer> _) { (void)_; dispatch_semaphore_signal(done); }];
            [cb commit];
            if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 15*NSEC_PER_SEC)) ||
                cb.error || cb.status != MTLCommandBufferStatusCompleted) return 6;
            uint64_t elapsed = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - before;
            if (iteration >= Warmup) {
                ns[iteration-Warmup] = elapsed;
                total += elapsed;
            }
            for (int j = 0; j < M*N; ++j) {
                int value = K * ((j/N)%7 - 2 + iteration) * (1 + (j%N)%11);
                if (out[j] != value) {
                    printf("matrix mismatch iteration=%d element=%d\n",iteration,j);
                    return 7;
                }
            }
        }
        if (iteration == Warmup-1) warm = gpu.currentAllocatedSize;
        if (iteration >= Warmup-1 && gpu.currentAllocatedSize > peak) peak = gpu.currentAllocatedSize;
    }
    if (!pianoTestDeviceVerified(gpu) || !warm || peak < warm || peak-warm >= (64u<<20)) return 8;
    qsort(ns,Samples-Warmup,sizeof(uint64_t),cmpDuration);
    const int n = Samples-Warmup;
    printf("matrix iterations=%d warmups=%d elements=%d warm=%lu peak=%lu average_us=%.2f median_us=%.2f p95_us=%.2f\n",
           Samples, Warmup, Samples*M*N, (unsigned long)warm, (unsigned long)peak, total/1000.0/n,
           (ns[n/2-1]+ns[n/2])/2000.0, ns[(95*n+99)/100-1]/1000.0);
    return 0;
}

int main(void)
{
    @autoreleasepool {
        setbuf(stdout, NULL);
        id<MTLDevice> gpu = pianoTestDevice();
        if (!gpu) return 1;
        printf("device=%s\n",gpu.name.UTF8String);
        return checkMatrix(gpu);
    }
}
