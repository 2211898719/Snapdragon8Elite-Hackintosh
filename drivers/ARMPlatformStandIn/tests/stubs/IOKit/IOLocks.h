#pragma once
#include <mutex>
struct IOLock { std::mutex mu; };
inline IOLock *IOLockAlloc() { return new IOLock; }
inline void IOLockFree(IOLock *l) { delete l; }
inline void IOLockLock(IOLock *l) { l->mu.lock(); }
inline void IOLockUnlock(IOLock *l) { l->mu.unlock(); }
