#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <set>
#include <vector>

using UInt32 = uint32_t;
using IOByteCount = size_t;
using IOReturn = int32_t;
using uid_t = uint32_t;
using boolean_t = bool;

constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnError = static_cast<IOReturn>(0xe00002bc);
constexpr IOReturn kIOReturnNoMemory = static_cast<IOReturn>(0xe00002bd);
constexpr IOReturn kIOReturnVMError = static_cast<IOReturn>(0xe00002c0);
constexpr IOReturn kIOReturnNotPrivileged = static_cast<IOReturn>(0xe00002c1);
constexpr IOReturn kIOReturnBadArgument = static_cast<IOReturn>(0xe00002c2);
constexpr IOReturn kIOReturnNoSpace = static_cast<IOReturn>(0xe00002d6);
constexpr IOReturn kIOReturnNotReady = static_cast<IOReturn>(0xe00002d8);
constexpr IOReturn kIOReturnNotPermitted = static_cast<IOReturn>(0xe00002e2);
constexpr IOReturn kIOReturnNotFound = static_cast<IOReturn>(0xe00002f0);
constexpr IOReturn kIOReturnNotReadable = static_cast<IOReturn>(0xe00002ce);
constexpr IOReturn kIOReturnUnsupportedMode = static_cast<IOReturn>(0xe00002e6);
constexpr const char *kIOClientPrivilegeAdministrator = "root";

struct MockTask {
    bool admin = false;
    std::set<std::string> entitlements;
};
using task_t = MockTask *;

inline uid_t gCurrentUid = 0;
inline std::string gMockProcName;
inline uint32_t gUiBootArg = 0;
inline int32_t gAuthModeBootArg = 1;

extern "C" inline boolean_t PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg)
{
    if (arg_string && std::strcmp(arg_string, "piano-aks-ui") == 0 && max_arg >= static_cast<int>(sizeof(uint32_t))) {
        std::memcpy(arg_ptr, &gUiBootArg, sizeof(uint32_t));
        return true;
    }
    if (arg_string && std::strcmp(arg_string, "piano-aks-auth") == 0 && max_arg >= static_cast<int>(sizeof(int32_t))) {
        std::memcpy(arg_ptr, &gAuthModeBootArg, sizeof(int32_t));
        return true;
    }
    return false;
}

inline int proc_selfpid() { return 1234; }
inline void proc_name(int, void *buf, int size)
{
    if (!buf || size <= 0) return;
    char *dst = static_cast<char *>(buf);
    std::memset(dst, 0, static_cast<size_t>(size));
    if (!gMockProcName.empty()) {
        std::strncpy(dst, gMockProcName.c_str(), static_cast<size_t>(size - 1));
    }
}

class OSObject {
public:
    int refs = 1;
    virtual ~OSObject() = default;
    void retain() { ++refs; }
    virtual void release() { if (--refs == 0) delete this; }
};

class OSDictionary : public OSObject {};

#define OSDynamicCast(type, obj) dynamic_cast<type *>(obj)
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, base)

class IOService : public OSObject {
public:
    unsigned publications = 0, stops = 0;
    std::map<std::string, bool> boolProps;
    std::map<std::string, unsigned long long> intProps;
    virtual bool start(IOService *) { return true; }
    virtual void stop(IOService *) { ++stops; }
    virtual void free() {}
    void setName(const char *) {}
    bool setProperty(const char *k, bool v) { boolProps[k] = v; return true; }
    bool setProperty(const char *k, unsigned long long v, unsigned int) { intProps[k] = v; return true; }
    void registerService() { ++publications; }
    virtual IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, class IOUserClient **) = 0;
    virtual IOReturn newUserClient(task_t, void *, UInt32, class IOUserClient **) = 0;
};
