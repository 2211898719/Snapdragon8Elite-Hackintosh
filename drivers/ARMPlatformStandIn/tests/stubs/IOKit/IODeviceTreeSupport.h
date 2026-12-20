#pragma once
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
struct IORegistryPlane {};
inline const IORegistryPlane gDTPlane{};
inline const IORegistryPlane *gIODTPlane = &gDTPlane;
inline OSData gChosenChipId;
inline OSData gChosenChipIdValue;
inline OSData gChosenUniqueDeviceId;
inline bool gHasChosen = true;
inline void setChosenChipIdData(const void *unique, size_t nu, const void *chip, size_t nc)
{
    const uint8_t *u = static_cast<const uint8_t *>(unique);
    const uint8_t *c = static_cast<const uint8_t *>(chip);
    gChosenChipId.data.assign(u, u + nu);
    gChosenChipIdValue.data.assign(c, c + nc);
}
class IORegistryEntry : public OSObject {
public:
    static IORegistryEntry *fromPath(const char *path, const IORegistryPlane *)
    {
        if (!gHasChosen || std::strcmp(path, "/chosen") != 0) return nullptr;
        return new IORegistryEntry;
    }
    OSObject *getProperty(const char *key)
    {
        if (std::strcmp(key, "unique-chip-id") == 0 && !gChosenChipId.data.empty())
            return &gChosenChipId;
        if (std::strcmp(key, "chip-id") == 0 && !gChosenChipIdValue.data.empty())
            return &gChosenChipIdValue;
        if (std::strcmp(key, "unique-device-id") == 0 && !gChosenUniqueDeviceId.data.empty())
            return &gChosenUniqueDeviceId;
        return nullptr;
    }
};
