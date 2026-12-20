// SPDX-License-Identifier: BSD-2-Clause-Patent
// Event-driven UCSI observation + relay state wake slot and change tracker (modeled on erhai UsbcWake.h).
#pragma once
#include <stdint.h>
#include "../include/PianoUsbcContract.h"

namespace pianopower {

struct UsbcWakeKey {
    bool owned = false;
    bool ready = false;
    bool valid = false;
    bool relayReady = false;
    uint32_t generation = 0;
    uint32_t relayGeneration = 0;
    uint16_t ucsiVersion = 0;
    uint8_t connector = 0;
    uint8_t statusBytes = 0;
    uint8_t status[16] = {};

    bool operator==(const UsbcWakeKey &o) const
    {
        if (owned != o.owned || ready != o.ready || valid != o.valid || relayReady != o.relayReady ||
            generation != o.generation || relayGeneration != o.relayGeneration ||
            ucsiVersion != o.ucsiVersion || connector != o.connector || statusBytes != o.statusBytes)
            return false;
        for (unsigned i = 0; i < 16; ++i)
            if (status[i] != o.status[i]) return false;
        return true;
    }
    bool operator!=(const UsbcWakeKey &o) const { return !(*this == o); }
};

inline UsbcWakeKey makeUsbcWakeKey(const PianoUsbcObservation &obs, bool relayReady = false, uint32_t relayGen = 0)
{
    UsbcWakeKey k;
    k.owned = obs.owned != 0;
    k.ready = obs.ready != 0;
    k.valid = obs.valid != 0;
    k.relayReady = relayReady;
    k.generation = obs.generation;
    k.relayGeneration = relayGen;
    k.ucsiVersion = obs.ucsi_version;
    k.connector = obs.connector;
    k.statusBytes = obs.status_bytes;
    for (unsigned i = 0; i < 16; ++i) k.status[i] = obs.status[i];
    return k;
}

struct UsbcWakeTracker {
    bool initialized = false;
    UsbcWakeKey last{};

    bool observe(const UsbcWakeKey &next)
    {
        if (!initialized || next != last) {
            initialized = true;
            last = next;
            return true;
        }
        return false;
    }

    void reset()
    {
        initialized = false;
        last = {};
    }
};

struct UsbcWakeSlot {
    uint32_t claimed = 0;
    void (*wake)(void *) = nullptr;
    void *ctx = nullptr;

    // Returns 0 if attached, -1 if already claimed, -2 if fn is NULL.
    int attach(void (*fn)(void *), void *arg)
    {
        if (!fn) return -2;
        uint32_t expected = 0;
        if (!__atomic_compare_exchange_n(&claimed, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return -1;
        ctx = arg;
        __atomic_store_n(&wake, fn, __ATOMIC_RELEASE);
        return 0;
    }

    bool attached() const
    {
        return __atomic_load_n(&wake, __ATOMIC_ACQUIRE) != nullptr;
    }

    void notify()
    {
        void (*fn)(void *) = __atomic_load_n(&wake, __ATOMIC_ACQUIRE);
        if (fn) fn(ctx);
    }
};

}  // namespace pianopower
