/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared USB-C connector safety arbiter policy, dead-man lease store, and plan snapshot
 * contract across PianoPower, PianoUsbHost, PianoDp, and piano-usbc-ctl (machdep.piano_usbc.*).
 * Portable C11 / C++17+: no I/O, no locks, no dynamic allocation.
 */
#ifndef PIANO_USBC_ARBITER_H
#define PIANO_USBC_ARBITER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_USBC_PLAN_VERSION 4u

enum {
    PIANO_USBC_FN_USB2HOST = 1u << 0,
    PIANO_USBC_FN_DP       = 1u << 1,
    PIANO_USBC_FN_USB3     = 1u << 2,
    PIANO_USBC_FN_OTG_VBUS = 1u << 3,
};

enum {
    PIANO_USBC_SW_HOST            = 0,
    PIANO_USBC_SW_HOST_DEADLINE_S = 1,
    PIANO_USBC_SW_STRICT          = 2,
    PIANO_USBC_SW_SOURCE          = 3,
    PIANO_USBC_SW_SINKHOST        = 4,
    PIANO_USBC_SW_REPEATER        = 5,
    PIANO_USBC_SW_DRSWAP          = 6,
    PIANO_USBC_SW_DP              = 7,
    PIANO_USBC_SW_LANES           = 8,
    PIANO_USBC_SW_DIO_USB         = 9,
    PIANO_USBC_SW_LEASE_S         = 10,
    PIANO_USBC_SW_NOPAN           = 11,
    PIANO_USBC_SW_COUNT           = 12,
};

typedef struct PianoUsbcPlan {
    uint32_t version;
    uint32_t generation;
    uint64_t epoch;
    uint16_t dp_svid;
    uint8_t valid;
    uint8_t connected;
    uint8_t partner;
    uint8_t power;          /* 0 = none, 1 = source (we provide VBUS), 2 = sink (partner provides VBUS) */
    uint8_t data;           /* 0 = none, 1 = host (DFP), 2 = device (UFP) */
    uint8_t admitted;
    uint8_t held;
    uint8_t mux;
    uint8_t pin;
    uint8_t orientation;
    uint8_t hpd;
    uint8_t drswap_state;
    uint8_t drswap_attempts;
    uint16_t drswap_error;
} PianoUsbcPlan;

typedef struct PianoUsbcPolicy {
    uint32_t set;
    int32_t value[PIANO_USBC_SW_COUNT];
    uint32_t lease_s;
    uint32_t remaining_ms;
    uint8_t expired;
} PianoUsbcPolicy;

#ifdef __cplusplus
} /* extern "C" */

#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

namespace pianousbc {

inline constexpr const char *switchName(unsigned sw)
{
    switch (sw) {
    case PIANO_USBC_SW_HOST:            return "host";
    case PIANO_USBC_SW_HOST_DEADLINE_S: return "host_deadline_s";
    case PIANO_USBC_SW_STRICT:          return "strict";
    case PIANO_USBC_SW_SOURCE:          return "source";
    case PIANO_USBC_SW_SINKHOST:        return "sinkhost";
    case PIANO_USBC_SW_REPEATER:        return "repeater";
    case PIANO_USBC_SW_DRSWAP:          return "drswap";
    case PIANO_USBC_SW_DP:              return "dp";
    case PIANO_USBC_SW_LANES:           return "lanes";
    case PIANO_USBC_SW_DIO_USB:         return "dio_usb";
    case PIANO_USBC_SW_LEASE_S:         return "lease_s";
    case PIANO_USBC_SW_NOPAN:           return "nopan";
    default:                            return "unknown";
    }
}

inline constexpr bool switchValueValid(unsigned sw, int32_t v)
{
    if (sw >= PIANO_USBC_SW_COUNT) return false;
    if (v == -1) return true; /* -1 clears runtime override back to boot default */
    switch (sw) {
    case PIANO_USBC_SW_HOST:            return v >= 0 && v <= 2;
    case PIANO_USBC_SW_HOST_DEADLINE_S: return v >= 1 && v <= 3600;
    case PIANO_USBC_SW_LEASE_S:         return v >= 0 && v <= 3600;
    case PIANO_USBC_SW_DP:              return v >= 0 && v <= 3;
    case PIANO_USBC_SW_LANES:           return v == 0 || v == 2 || v == 4;
    case PIANO_USBC_SW_STRICT:
    case PIANO_USBC_SW_SOURCE:
    case PIANO_USBC_SW_SINKHOST:
    case PIANO_USBC_SW_REPEATER:
    case PIANO_USBC_SW_DRSWAP:
    case PIANO_USBC_SW_DIO_USB:
    case PIANO_USBC_SW_NOPAN:
        return v == 0 || v == 1;
    default:
        return false;
    }
}

inline int32_t policyGet(const PianoUsbcPolicy &p, unsigned sw, int32_t fallback)
{
    return sw < PIANO_USBC_SW_COUNT && ((p.set >> sw) & 1u) ? p.value[sw] : fallback;
}

class PolicyStore {
public:
    static constexpr uint32_t kDeadManShutoffMask =
        (1u << PIANO_USBC_SW_HOST) |
        (1u << PIANO_USBC_SW_SOURCE) |
        (1u << PIANO_USBC_SW_SINKHOST) |
        (1u << PIANO_USBC_SW_DRSWAP) |
        (1u << PIANO_USBC_SW_DP);

    void reset(uint64_t nowMs = 0)
    {
        (void)nowMs;
        set_ = 0;
        for (unsigned i = 0; i < PIANO_USBC_SW_COUNT; ++i) value_[i] = 0;
        leaseS_ = 0;
        expiresMs_ = 0;
    }

    bool write(unsigned sw, int32_t v, uint64_t nowMs)
    {
        if (!switchValueValid(sw, v)) return false;
        if (v == -1) {
            set_ &= ~(1u << sw);
            value_[sw] = 0;
            if (sw == PIANO_USBC_SW_LEASE_S) {
                leaseS_ = 0;
                expiresMs_ = 0;
            }
            return true;
        }
        set_ |= (1u << sw);
        value_[sw] = v;
        if (sw == PIANO_USBC_SW_LEASE_S) {
            leaseS_ = uint32_t(v);
            expiresMs_ = leaseS_ ? (nowMs + uint64_t(leaseS_) * 1000ull) : 0ull;
        }
        return true;
    }

    void renew(uint64_t nowMs)
    {
        if (leaseS_ > 0) {
            expiresMs_ = nowMs + uint64_t(leaseS_) * 1000ull;
        }
    }

    int32_t rawValue(unsigned sw) const
    {
        if (sw >= PIANO_USBC_SW_COUNT) return -1;
        return ((set_ >> sw) & 1u) ? value_[sw] : -1;
    }

    PianoUsbcPolicy snapshot(uint64_t nowMs) const
    {
        PianoUsbcPolicy p{};
        p.set = set_;
        for (unsigned i = 0; i < PIANO_USBC_SW_COUNT; ++i) p.value[i] = value_[i];
        p.lease_s = leaseS_;
        if (leaseS_ > 0) {
            if (nowMs >= expiresMs_) {
                p.expired = 1;
                p.remaining_ms = 0;
                p.set |= kDeadManShutoffMask;
                p.value[PIANO_USBC_SW_HOST] = 0;
                p.value[PIANO_USBC_SW_SOURCE] = 0;
                p.value[PIANO_USBC_SW_SINKHOST] = 0;
                p.value[PIANO_USBC_SW_DRSWAP] = 0;
                p.value[PIANO_USBC_SW_DP] = 0;
            } else {
                const uint64_t rem = expiresMs_ - nowMs;
                p.remaining_ms = rem > 0xffffffffull ? 0xffffffffu : uint32_t(rem);
            }
        }
        return p;
    }

    size_t formatState(const PianoUsbcPlan &plan, uint64_t nowMs, char *buf, size_t cap) const
    {
        if (!buf || cap == 0) return 0;
        const PianoUsbcPolicy p = snapshot(nowMs);
        const int n = snprintf(
            buf, cap,
            "plan v%u gen=%u epoch=%llu valid=%u conn=%u partner=%u power=%u data=%u mux=%u svid=%#x "
            "drswap=%u/%u(err=%#x) lease=%us(rem=%ums,exp=%u) "
            "host=%d deadline=%d strict=%d source=%d sinkhost=%d drswap_sw=%d dp=%d lanes=%d dio_usb=%d",
            plan.version ? plan.version : PIANO_USBC_PLAN_VERSION,
            plan.generation,
            (unsigned long long)plan.epoch,
            unsigned(plan.valid),
            unsigned(plan.connected),
            unsigned(plan.partner),
            unsigned(plan.power),
            unsigned(plan.data),
            unsigned(plan.mux),
            unsigned(plan.dp_svid),
            unsigned(plan.drswap_state),
            unsigned(plan.drswap_attempts),
            unsigned(plan.drswap_error),
            p.lease_s,
            p.remaining_ms,
            unsigned(p.expired),
            rawValue(PIANO_USBC_SW_HOST),
            rawValue(PIANO_USBC_SW_HOST_DEADLINE_S),
            rawValue(PIANO_USBC_SW_STRICT),
            rawValue(PIANO_USBC_SW_SOURCE),
            rawValue(PIANO_USBC_SW_SINKHOST),
            rawValue(PIANO_USBC_SW_DRSWAP),
            rawValue(PIANO_USBC_SW_DP),
            rawValue(PIANO_USBC_SW_LANES),
            rawValue(PIANO_USBC_SW_DIO_USB));
        return n > 0 ? (size_t(n) < cap ? size_t(n) : cap - 1) : 0;
    }

private:
    uint32_t set_ = 0;
    int32_t value_[PIANO_USBC_SW_COUNT]{};
    uint32_t leaseS_ = 0;
    uint64_t expiresMs_ = 0;
};

} /* namespace pianousbc */
#endif /* __cplusplus */

#endif /* PIANO_USBC_ARBITER_H */
