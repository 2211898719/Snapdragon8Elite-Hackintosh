// SPDX-License-Identifier: BSD-2-Clause-Patent
// Probe: does the installed Metal driver wrap read-only memory with newBufferWithBytesNoCopy? (WindowServer's CoreAnimation
// logged "nil buffer from memory" for icon-sized images; the kernel import returned kIOReturnVMError.)
// clang -arch arm64e -fobjc-arc -framework Metal -framework Foundation nocopy_probe.m -o nocopy_probe
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>

static void try(id<MTLDevice> dev, const char *what, void *p, size_t len) {
    id<MTLBuffer> b = [dev newBufferWithBytesNoCopy:p length:len options:MTLResourceStorageModeShared deallocator:nil];
    printf("%-44s len=%-8zu => %s\n", what, len, b ? "OK" : "NIL");
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        printf("device: %s\n", dev.name.UTF8String);
        const size_t len = 3 * 16384;
        void *rw = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        memset(rw, 1, len);
        try(dev, "anonymous RW", rw, len);
        void *ro = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        memset(ro, 2, len);
        mprotect(ro, len, PROT_READ);
        try(dev, "anonymous, then mprotect(PROT_READ)", ro, len);
        char path[] = "/tmp/nocopy_probe_XXXXXX";
        int fd = mkstemp(path);
        ftruncate(fd, len);
        void *fro = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, 0);
        try(dev, "file mapping PROT_READ (MAP_SHARED)", fro, len);
        void *fpr = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
        try(dev, "file mapping PROT_READ (MAP_PRIVATE)", fpr, len);
        void *frw = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        try(dev, "file mapping RW (MAP_SHARED)", frw, len);
        unlink(path);
    }
    return 0;
}
