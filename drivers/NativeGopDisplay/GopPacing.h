// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portions informed by Snapdragon-Hackintosh X1EDisplayPacing.h (MIT) & X1EGopDisplay.cpp (BSD-2-Clause-Patent).
// Clean-room host-testable display pacing, timed-present latch-up escape, VBL clamp, mHz calculation,
// note_vbl_ISR guard, and async thread_call refresh state machine for NativeGopDisplay.
#pragma once
#include <stdint.h>

namespace goppacing {

struct Clock {
    uint64_t nowAbsolute = 0;
    uint64_t nowContinuous = 0;
    uint64_t lastFrameEnd = 0;
    uint64_t period = 0;
    uint64_t horizon = 0;
    uint64_t accepted = 0;
    bool phasedOrdinary = false;
    bool periodCalibrated = true;
};

enum class Decision : uint8_t {
    Due = 0,
    Early,
    NeedsPhase,
    Ordinary,
    OrdinaryUnphased,
};

inline bool isDue(Decision d)
{
    return d == Decision::Due || d == Decision::Ordinary || d == Decision::OrdinaryUnphased;
}

constexpr uint64_t kMaxPhaseAgePeriods = 120;
constexpr uint64_t kUncalibratedMaxPhaseAgePeriods = 16;
constexpr unsigned kPeriodSpanFrames = 64;

// 64-frame telescoping span estimator to filter software-timer / IRQ jitter across constant-rate windows.
struct PeriodEstimator {
    uint64_t spanStart = 0;
    uint32_t spanCount = 0;
    uint64_t measured = 0;

    void reset()
    {
        spanStart = 0;
        spanCount = 0;
        measured = 0;
    }

    bool observe(uint64_t now, uint64_t last, uint64_t nominal)
    {
        if (!last || now <= last || !nominal) {
            spanStart = now;
            spanCount = 0;
            return false;
        }
        const uint64_t delta = now - last;
        if (delta < nominal - nominal / 8 || delta > nominal + nominal / 8) {
            spanStart = now;
            spanCount = 0;
            return false;
        }
        if (spanCount == 0) {
            spanStart = last;
            spanCount = 1;
            return false;
        }
        if (++spanCount < kPeriodSpanFrames)
            return false;
        const uint64_t spanAvg = (now - spanStart + spanCount / 2) / spanCount;
        measured = measured ? (measured * 3 + spanAvg + 2) / 4 : spanAvg;
        spanStart = now;
        spanCount = 0;
        return true;
    }
};

// Requested-presentation timing gate with macOS 27.x 2-frame latch-up escape:
// when IOMFBDisplay free_pages == 1, finish_update stamps nextFrameEnd + 0.875*P;
// releasing (nextFrameEnd + 0.75*P, nextFrameEnd + 0.9375*P) prevents half-rate lockups.
inline Decision decideTimedPresent(uint64_t requestedContinuous, const Clock &c)
{
    if (!requestedContinuous || !c.period || c.nowContinuous < c.nowAbsolute)
        return Decision::Due;
    const uint64_t asleep = c.nowContinuous - c.nowAbsolute;
    if (requestedContinuous <= asleep)
        return Decision::Due;
    const uint64_t requested = requestedContinuous - asleep;
    if (requested <= c.nowAbsolute || requested - c.nowAbsolute <= c.period / 2 ||
        (c.horizon && requested - c.nowAbsolute > c.horizon))
        return Decision::Due;

    const uint64_t lastFrameEnd = c.lastFrameEnd > c.nowAbsolute ? c.nowAbsolute : c.lastFrameEnd;
    const uint64_t span = c.period + (c.phasedOrdinary ? c.period / 2 : c.period / 16);
    const bool ordinary = c.accepted && (requested <= c.accepted || (requested - c.accepted) <= span);
    const uint64_t maxAge = c.periodCalibrated ? kMaxPhaseAgePeriods : kUncalibratedMaxPhaseAgePeriods;
    const uint64_t elapsed = lastFrameEnd ? (c.nowAbsolute - lastFrameEnd) : 0;
    const uint64_t agePeriods = elapsed / c.period;
    if (!lastFrameEnd || agePeriods >= maxAge)
        return ordinary ? Decision::OrdinaryUnphased : Decision::NeedsPhase;

    uint64_t nextFrameEnd = lastFrameEnd + c.period;
    if (agePeriods > 0) {
        const uint64_t nearest = lastFrameEnd + ((elapsed + c.period / 2) / c.period) * c.period;
        const uint64_t dist = nearest > c.nowAbsolute ? (nearest - c.nowAbsolute) : (c.nowAbsolute - nearest);
        const uint64_t uncertainty = agePeriods * (c.periodCalibrated ? (c.period / 4096) : (c.period / 512));
        if (dist <= uncertainty)
            return ordinary ? Decision::OrdinaryUnphased : Decision::NeedsPhase;
        nextFrameEnd = nearest > c.nowAbsolute ? nearest : (nearest + c.period);
    }

    if (requested <= nextFrameEnd || requested - nextFrameEnd <= c.period / 2)
        return Decision::Due;

    if (!c.phasedOrdinary && agePeriods <= 2 &&
        requested > nextFrameEnd + (c.period * 3) / 4 &&
        requested < nextFrameEnd + c.period - c.period / 16)
        return Decision::Due;

    return (ordinary && c.phasedOrdinary) ? Decision::Ordinary : Decision::Early;
}

inline uint32_t clampedVblPeriodNs(uint64_t measuredNs, uint32_t nominalHz)
{
    const uint32_t hz = (nominalHz >= 30u && nominalHz <= 240u) ? nominalHz : 60u;
    const uint32_t nomNs = (1000000000u + hz / 2u) / hz;
    if (measuredNs == 0ULL)
        return nomNs;
    const uint64_t tol = static_cast<uint64_t>(nomNs) / 50u;   // +/- 2%
    if (measuredNs + tol < nomNs || measuredNs > static_cast<uint64_t>(nomNs) + tol)
        return nomNs;
    return static_cast<uint32_t>(measuredNs);
}

inline uint64_t absToContinuous(uint64_t absTs, uint64_t nowAbs, uint64_t nowCont)
{
    if (!absTs)
        return 0ULL;
    if (nowCont <= nowAbs)
        return absTs;
    const uint64_t asleep = nowCont - nowAbs;
    return (absTs > UINT64_MAX - asleep) ? UINT64_MAX : (absTs + asleep);
}

inline uint32_t computeMilliHz(uint32_t dFrames, uint64_t dNs)
{
    if (!dFrames || !dNs)
        return 0u;
    const uint64_t mhz = (static_cast<uint64_t>(dFrames) * 1000000000000ULL + dNs / 2ULL) / dNs;
    return mhz > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(mhz);
}

// Guard iomfbNoteVBL so standby idle / dark VBL disarm (4.2 W target) and stop teardown are never disrupted.
constexpr bool shouldEmitNoteVbl(bool noteVblEnabled, bool displayOn, bool powerPublishedOff, bool vblStopped, bool vblIdle, bool stopping)
{
    return noteVblEnabled && displayOn && !powerPublishedOff && !vblStopped && !vblIdle && !stopping;
}

constexpr bool isDynamicVfpHz(uint32_t hz)
{
    return hz == 120u || hz == 60u;
}

// Coalesced non-blocking async state machine for runtime {120, 60} Hz transitions off the IOMFB WorkLoop.
struct AsyncRefreshState {
    uint32_t activeHz = 0;
    uint32_t pendingHz = 0;
    bool enabled = false;
    bool inFlight = false;
    bool locked = false;
    bool stopping = false;
    uint32_t requests = 0;
    uint32_t coalesced = 0;
    uint32_t completed = 0;
    uint32_t failures = 0;

    void init(uint32_t initialHz, bool dynEnabled, bool lockedAtBoot)
    {
        activeHz = initialHz;
        pendingHz = 0;
        enabled = dynEnabled;
        inFlight = false;
        locked = lockedAtBoot;
        stopping = false;
        requests = coalesced = completed = failures = 0;
    }

    enum class EnqueueResult : uint8_t {
        Queued = 0,
        Coalesced,
        AlreadyActive,
        InvalidRate,
        Unsupported,
        Locked,
        Stopping,
    };

    EnqueueResult request(uint32_t targetHz, bool &shouldKick)
    {
        shouldKick = false;
        if (stopping)
            return EnqueueResult::Stopping;
        if (!enabled)
            return EnqueueResult::Unsupported;
        if (!isDynamicVfpHz(targetHz))
            return EnqueueResult::InvalidRate;
        if (locked)
            return EnqueueResult::Locked;
        if (!inFlight && pendingHz == 0 && activeHz == targetHz)
            return EnqueueResult::AlreadyActive;
        ++requests;
        if (inFlight) {
            if (pendingHz != 0)
                ++coalesced;
            pendingHz = targetHz;
            return EnqueueResult::Coalesced;
        }
        pendingHz = targetHz;
        shouldKick = true;
        return EnqueueResult::Queued;
    }

    bool beginNext(uint32_t &outHz)
    {
        if (stopping || locked || !pendingHz) {
            pendingHz = 0;
            inFlight = false;
            return false;
        }
        if (pendingHz == activeHz) {
            pendingHz = 0;
            inFlight = false;
            return false;
        }
        outHz = pendingHz;
        pendingHz = 0;
        inFlight = true;
        return true;
    }

    bool finishStep(uint32_t verifiedHz, bool ok, bool lockedOut, bool &morePending)
    {
        inFlight = false;
        if (ok && isDynamicVfpHz(verifiedHz)) {
            activeHz = verifiedHz;
            ++completed;
        } else {
            ++failures;
            if (isDynamicVfpHz(verifiedHz))
                activeHz = verifiedHz;
            if (lockedOut) {
                locked = true;
                pendingHz = 0;
            }
        }
        morePending = !stopping && !locked && pendingHz != 0 && pendingHz != activeHz;
        if (!morePending && (stopping || locked || pendingHz == activeHz))
            pendingHz = 0;
        return morePending;
    }

    void beginStop()
    {
        stopping = true;
        pendingHz = 0;
    }
};

}   // namespace goppacing
