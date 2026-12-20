#pragma once
#include <IOKit/IOService.h>
inline uid_t kauth_getuid() { return gCurrentUid; }
