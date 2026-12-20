#pragma once
#include <IOKit/IOService.h>
class IOMemoryDescriptor : public OSObject {
public:
    uint8_t bytes[512]{};
    size_t length = sizeof(bytes);
    unsigned prepared = 0, completed = 0;
    IOReturn prepareResult = kIOReturnSuccess;
    size_t getLength() const { return length; }
    IOReturn prepare() { ++prepared; return prepareResult; }
    IOReturn complete() { ++completed; return kIOReturnSuccess; }
    IOByteCount readBytes(size_t offset, void *dst, size_t n) const { std::memcpy(dst, bytes + offset, n); return n; }
    IOByteCount writeBytes(size_t offset, const void *src, size_t n) { std::memcpy(bytes + offset, src, n); return n; }
};
