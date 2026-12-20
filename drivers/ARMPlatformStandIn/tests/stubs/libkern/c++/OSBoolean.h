#pragma once
#include <IOKit/IOService.h>
class OSBoolean final : public OSObject {
public:
    void release() override {}
};
inline OSBoolean gTrueBoolean;
constexpr OSObject *kOSBooleanTrue = &gTrueBoolean;
