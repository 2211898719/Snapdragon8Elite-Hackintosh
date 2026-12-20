#pragma once
#include <IOKit/IOService.h>
#define PIANO_AKS_HOST_STUBS 1
using user_addr_t = uint64_t;
inline void *IOMallocZero(size_t n) { return std::calloc(1, n); }
inline void IOFree(void *p, size_t) { std::free(p); }
inline void *IOMallocData(size_t n) { return std::calloc(1, n); }
inline void *IOMallocZeroData(size_t n) { return std::calloc(1, n); }
inline void IOFreeData(void *p, size_t) { std::free(p); }
inline int copyin(user_addr_t uaddr, void *dst, size_t n)
{
    if (!uaddr || !dst || n == 0) return -1;
    std::memcpy(dst, reinterpret_cast<const void *>(static_cast<uintptr_t>(uaddr)), n);
    return 0;
}
inline void IOLog(const char *, ...) {}
inline int timingsafe_bcmp(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *pa = static_cast<const volatile uint8_t *>(a);
    const volatile uint8_t *pb = static_cast<const volatile uint8_t *>(b);
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) diff |= static_cast<uint8_t>(pa[i] ^ pb[i]);
    return diff != 0;
}
