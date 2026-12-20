#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSBoolean.h>

struct IOExternalMethodArguments {
    const uint64_t *scalarInput = nullptr;
    uint32_t scalarInputCount = 0;
    uint64_t *scalarOutput = nullptr;
    uint32_t scalarOutputCount = 0;
    void *structureOutput = nullptr;
    uint32_t structureOutputSize = 0;
    IOMemoryDescriptor *structureOutputDescriptor = nullptr;
    uint32_t structureOutputDescriptorSize = 0;
    const void *structureInput = nullptr;
    uint32_t structureInputSize = 0;
    IOMemoryDescriptor *structureInputDescriptor = nullptr;
    uint32_t structureInputDescriptorSize = 0;
};
struct IOExternalMethodDispatch {};

class IOUserClient : public OSObject {
public:
    bool started = false, terminated = false;
    static IOReturn clientHasPrivilege(void *security, const char *privilege)
    {
        auto *task = static_cast<MockTask *>(security);
        if (task && task->admin && std::strcmp(privilege, kIOClientPrivilegeAdministrator) == 0)
            return kIOReturnSuccess;
        return kIOReturnNotPrivileged;
    }
    static OSObject *copyClientEntitlement(task_t task, const char *name)
    {
        if (task && task->entitlements.count(name)) return kOSBooleanTrue;
        return nullptr;
    }
    virtual bool initWithTask(task_t, void *, UInt32, OSDictionary *) { return true; }
    bool attach(IOService *) { return true; }
    void detach(IOService *) {}
    virtual bool start(IOService *) { started = true; return true; }
    void terminate() { terminated = true; }
    virtual IOReturn clientClose() { return kIOReturnSuccess; }
    virtual IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch * = nullptr,
                                    OSObject * = nullptr, void * = nullptr) = 0;
};
