// SPDX-License-Identifier: BSD-2-Clause-Patent
// The fixed refresh contract of NativeGopDisplay (boot-arg native-gop-display-120=1; docs/drivers/native-gop-display.md "120 Hz"):
// the numbers the driver gives macOS 27.3 for one rate, so that every interface WindowServer reads tells the same rate.
//   - the timing element (TimingElements, raw +56 = Hz << 16): QuartzCore's mode refresh, CGDisplayModeGetRefreshRate;
//   - IOMobileFramebufferLegacy::get_timing_attributes_gated (27.3 vtable slot 423): the family's own one returns 1/60 s whatever the
//     mode (min interval 0x04444444 in 32.32 seconds, max the same or 1/24 s); its setDisplayRefreshProperties() publishes what the
//     slot returns as the registry dictionary IOMFBDisplayRefresh, whose displayMinRefreshInterval QuartzCore's
//     AppleDisplay::update_display_limits stores and AppleInternalDisplay::heartbeat_rate falls back to;
//   - the VBL tick, on absolute deadlines one period apart (a relative re-arm drifts by the work loop's latency every tick).
// Portable (no kernel headers): NativeGopDisplay.cpp is the kernel side, tests/gop_host.cpp the host test.
#pragma once
#include <stdint.h>

namespace goprefresh {

// IOMFB::RefreshTimingAttributes as 27.3's IOMobileFramebufferLegacy::get_timing_attributes_gated (0xfffffe000ac32880) fills it:
// six 64-bit words, pairs of (32.32 fixed-point seconds, mach absolute time): the minimum interval, the maximum, the step.
enum : unsigned { kMinFixed, kMinAbs, kMaxFixed, kMaxAbs, kStepFixed, kStepAbs, kWords };

// One period in 32.32 seconds, rounded down as the family's constants are (60 Hz: 0x04444444, 24 Hz: 0x0aaaaaaa).
constexpr uint64_t periodFixed(uint32_t hz) { return hz ? (uint64_t(1) << 32) / hz : 0; }
// One period in nanoseconds (the family converts 1/60 s as 16666666 ns).
constexpr uint64_t periodNs(uint32_t hz) { return hz ? 1000000000ull / hz : 0; }

// A fixed rate: minimum = maximum = one period, no step (no adaptive sync, no ProMotion range: the panel's mode is fixed).
// nsToAbs converts nanoseconds to mach absolute time. False for a rate outside 30..240 (the driver's accepted range).
template <class NsToAbs> bool fixedAttributes(uint32_t hz, NsToAbs nsToAbs, uint64_t words[kWords])
{
    if (hz < 30 || hz > 240)
        return false;
    const uint64_t fixed = periodFixed(hz), abs = nsToAbs(periodNs(hz));
    words[kMinFixed] = fixed;
    words[kMinAbs] = abs;
    words[kMaxFixed] = fixed;
    words[kMaxAbs] = abs;
    words[kStepFixed] = 0;
    words[kStepAbs] = 0;
    return true;
}

// Discrete 120 / 60 Hz dynamic-refresh gating and scaling modes (IOMFBDisplayRefresh always reports fixed current rate).
constexpr bool dynamicModeAllowed(bool optIn, unsigned dpuModeHz)
{
    return optIn && (dpuModeHz == 120u || dpuModeHz == 60u);
}

enum class HwScaleMode : uint32_t {
    kOmit = 0u,      // omit IOMFBScalingLimits
    kScale4x = 1u,   // default 4/4 scaling limits
    kGpu1x = 2u,     // advertise 1/1 limits so Metal GPU composites HiDPI (matches x1e-iomfb-hwscale=2)
};

inline HwScaleMode parseHwScaleMode(uint32_t raw)
{
    if (raw == 0u)
        return HwScaleMode::kOmit;
    if (raw == 2u)
        return HwScaleMode::kGpu1x;
    return HwScaleMode::kScale4x;
}

inline uint32_t scalingLimitValue(HwScaleMode mode)
{
    return mode == HwScaleMode::kGpu1x ? 1u : mode == HwScaleMode::kScale4x ? 4u : 0u;
}

// Publishes activeHz first (score 2000) followed by the alternate 120/60 Hz VFP rate (score 1900) when dynamic refresh is armed.
inline unsigned buildDiscreteModes(bool dynRefresh, uint32_t activeHz, uint32_t outHz[2])
{
    outHz[0] = activeHz;
    if (!dynRefresh || (activeHz != 120u && activeHz != 60u))
        return 1u;
    outHz[1] = activeHz == 120u ? 60u : 120u;
    return 2u;
}

inline uint32_t timingIdForHz(const uint32_t *modes, unsigned count, uint32_t baseId, uint32_t hz)
{
    for (unsigned i = 0; i < count; ++i)
        if (modes[i] == hz)
            return baseId + i;
    return 0;
}

// Guard against a stale WorkLoop timer expiry arriving immediately after set_digital_out_mode re-arms fVBLDue.
constexpr bool staleVblPending(uint64_t due, uint64_t now)
{
    return due != 0 && now < due;
}

// The VBL tick's next absolute deadline. due: the current one (0: none armed), now, period (all mach absolute time).
//   - none armed: one period from now;
//   - one still ahead (a swap submitted mid-period calls swap_begin_gated, which re-arms): kept, the phase does not move;
//   - one passed (the tick fired, or the work loop was late): the next on the same grid after now, skipping the missed ones (no
//     burst of catch-up ticks); more than 8 periods behind (a stop, a long stall): a fresh grid from now.
constexpr uint64_t nextDeadline(uint64_t due, uint64_t now, uint64_t period)
{
    if (!period)
        return now;
    if (!due || (now > due && now - due > 8 * period))
        return now + period;
    if (due > now)
        return due;
    return due + ((now - due) / period + 1) * period;
}

enum class M3ModeOutcome : uint8_t { Applied, FallbackBoot60, OfflineFail };

struct M3ModeDecision {
    M3ModeOutcome outcome;
    uint32_t refreshHz;
    bool refreshContract;
    uint32_t dpuModeHz;
};

// Decides how NativeGopDisplay::createDisplayAttributes() handles the initial PianoDpuMode handshake.
// Only fails display startup when scanout recovery explicitly reports offline; any lookup/mode refusal
// falls back to boot 60 Hz so the display never disappears behind the boot progress bar.
constexpr M3ModeDecision resolveInitialM3Mode(uint32_t requestedHz, uint32_t bootHz,
                                              bool offline, bool succeededOrAborted, uint32_t verifiedHz)
{
    if (offline)
        return {M3ModeOutcome::OfflineFail, bootHz, false, 0};
    if (succeededOrAborted && verifiedHz >= 30 && verifiedHz <= 240)
        return {M3ModeOutcome::Applied, verifiedHz, true, requestedHz};
    return {M3ModeOutcome::FallbackBoot60, bootHz, false, 0};
}

enum : unsigned {
    kM3PollStepMs = 50,
    kM3PollTimeoutMs = 6000,
    kM3PollMaxAttempts = 120,
};

// Overflow-safe deadline clamp for one poll step or sub-slice within an overall deadline.
constexpr uint64_t m3PollStepEnd(uint64_t now, uint64_t stepAbs, uint64_t deadline)
{
    if (now >= deadline)
        return deadline;
    const uint64_t rem = deadline - now;
    return stepAbs >= rem ? deadline : now + stepAbs;
}

// Continue polling only while PianoDpu reports not-ready and both elapsed deadline and attempt budget remain.
constexpr bool m3PollShouldContinue(bool notReady, uint64_t now, uint64_t deadline,
                                    unsigned attempt, unsigned maxAttempts)
{
    return notReady && now < deadline && attempt + 1 < maxAttempts;
}

enum class VblSource : uint8_t { Stopped = 0, HardwareVsync = 1, SoftwareTimer = 2 };

struct VblDecision {
    VblSource source = VblSource::Stopped;
    bool armSoftTimer = false;
    bool keepHwVsync = false;
    bool idleStopped = false;
    bool darkStopped = false;
};

// Decide whether VBL ticks come from PianoDpu's INTF1 vsync interrupt or fall back to the software timer.
// When hwIrqLive is true on the internal panel, the software timer never runs; otherwise
// the existing idle/dark software timer rules apply while preserving active VSync clients or held timed swaps.
constexpr VblDecision chooseVblSource(bool hwIrqLive, bool panelOff, bool external, bool plugged,
                                      bool idleStop, bool darkStop, unsigned refreshLeft, bool unfinished,
                                      bool waiting, bool queued, bool recentActivity,
                                      bool vsyncClients = false, bool timedHeld = false)
{
    VblDecision d;
    if (external && !plugged && !queued) {
        d.source = VblSource::Stopped;
        return d;
    }
    if (panelOff) {
        if (darkStop && !refreshLeft && !unfinished && !waiting && !queued) {
            d.source = VblSource::Stopped;
            d.darkStopped = true;
            return d;
        }
    }
    if (hwIrqLive && !external && !panelOff) {
        d.keepHwVsync = queued || waiting || refreshLeft != 0 || unfinished || recentActivity || vsyncClients || timedHeld;
        d.source = d.keepHwVsync ? VblSource::HardwareVsync : VblSource::Stopped;
        d.idleStopped = !d.keepHwVsync;
        return d;
    }
    if (idleStop && !refreshLeft && !unfinished && !vsyncClients && !timedHeld && (waiting || !queued)) {
        d.source = VblSource::Stopped;
        d.idleStopped = true;
        return d;
    }
    if (darkStop && panelOff && !refreshLeft && !unfinished && !waiting && !queued) {
        d.source = VblSource::Stopped;
        d.darkStopped = true;
        return d;
    }
    d.source = VblSource::SoftwareTimer;
    d.armSoftTimer = true;
    return d;
}

// Compute the GPU fence deadline (mach absolute time) for a frame programmed at `nowAbs` so it catches the
// next hardware vsync grid tick, minus `marginAbs` for flip/flush overhead.
constexpr uint64_t fenceDeadlineAbs(uint64_t nowAbs, uint64_t lastVsyncAbs, uint64_t periodAbs, uint64_t marginAbs)
{
    if (!periodAbs)
        return nowAbs;
    uint64_t targetVsync = 0;
    if (lastVsyncAbs && nowAbs >= lastVsyncAbs && nowAbs - lastVsyncAbs <= 120 * periodAbs) {
        targetVsync = lastVsyncAbs + ((nowAbs - lastVsyncAbs) / periodAbs + 1) * periodAbs;
    } else {
        targetVsync = nowAbs + periodAbs;
    }
    return targetVsync > marginAbs ? targetVsync - marginAbs : 0;
}

// Track true panel VBlank period across a 64-frame span so intermediate interrupt latencies cancel out,
// smoothing successive spans with a 3:1 exponential moving average.
struct VblankPeriodTracker {
    static constexpr uint32_t kCalibrationWindow = 64;
    uint64_t windowStart = 0;
    uint64_t lastEdge = 0;
    uint32_t steps = 0;
    uint64_t periodAbs = 0;

    constexpr void breakRun()
    {
        windowStart = 0;
        lastEdge = 0;
        steps = 0;
    }

    constexpr void reset()
    {
        breakRun();
        periodAbs = 0;
    }

    constexpr bool record(uint64_t edgeAbs, uint64_t nominalAbs)
    {
        if (!nominalAbs || !edgeAbs) {
            breakRun();
            return false;
        }
        if (!lastEdge || edgeAbs <= lastEdge) {
            lastEdge = edgeAbs;
            windowStart = edgeAbs;
            steps = 0;
            return false;
        }
        const uint64_t delta = edgeAbs - lastEdge;
        if (delta < nominalAbs - nominalAbs / 8 || delta > nominalAbs + nominalAbs / 8) {
            lastEdge = edgeAbs;
            windowStart = edgeAbs;
            steps = 0;
            return false;
        }
        lastEdge = edgeAbs;
        if (++steps < kCalibrationWindow)
            return false;
        const uint64_t spanAvg = (edgeAbs - windowStart + kCalibrationWindow / 2) / kCalibrationWindow;
        periodAbs = periodAbs ? (periodAbs * 3 + spanAvg + 2) / 4 : spanAvg;
        windowStart = edgeAbs;
        steps = 0;
        return true;
    }

    constexpr uint64_t effective(uint64_t nominalAbs) const { return periodAbs ? periodAbs : nominalAbs; }
    constexpr bool calibrated() const { return periodAbs != 0; }
};

enum class PresentVerdict : uint8_t {
    Due = 0,
    DueUnphased = 1,
    EscapeLatchup = 2,
    HoldUntilEdge = 3,
    HoldForPhase = 4,
};

constexpr bool presentReady(PresentVerdict v)
{
    return v == PresentVerdict::Due || v == PresentVerdict::DueUnphased || v == PresentVerdict::EscapeLatchup;
}

struct PresentQuery {
    uint64_t nowAbs = 0;
    uint64_t nowCont = 0;
    uint64_t anchorAbs = 0;
    uint64_t periodAbs = 0;
    uint64_t horizonAbs = 0;
    uint64_t acceptedCont = 0;
    bool calibrated = false;
};

// Decide whether a swap's requested presentation timestamp is due for the upcoming VBlank edge.
// Defers explicit future targets (e.g. 60 fps video) while releasing 2-frame latch-up stamps early.
constexpr PresentVerdict evaluatePresent(uint64_t requestedCont, const PresentQuery &q)
{
    if (!requestedCont || !q.periodAbs || q.nowCont < q.nowAbs)
        return PresentVerdict::Due;
    const uint64_t sleepDelta = q.nowCont - q.nowAbs;
    if (requestedCont <= sleepDelta)
        return PresentVerdict::Due;
    const uint64_t targetAbs = requestedCont - sleepDelta;
    if (targetAbs <= q.nowAbs + q.periodAbs / 2 || targetAbs - q.nowAbs > q.horizonAbs)
        return PresentVerdict::Due;
    const uint64_t acceptedAbs = q.acceptedCont > sleepDelta ? (q.acceptedCont - sleepDelta) : 0;
    const bool singleFrame = acceptedAbs != 0 && targetAbs <= acceptedAbs + q.periodAbs + q.periodAbs / 16;

    constexpr uint64_t kMaxCalibratedAge = 120;
    constexpr uint64_t kMaxRawAge = 16;
    const uint64_t anchor = q.anchorAbs > q.nowAbs ? q.nowAbs : q.anchorAbs;
    const uint64_t elapsed = anchor ? (q.nowAbs - anchor) : 0;
    const uint64_t age = elapsed / q.periodAbs;
    if (!anchor || age >= (q.calibrated ? kMaxCalibratedAge : kMaxRawAge))
        return singleFrame ? PresentVerdict::DueUnphased : PresentVerdict::HoldForPhase;

    uint64_t nextEdge = anchor + q.periodAbs;
    if (age > 0) {
        const uint64_t grid = anchor + ((elapsed + q.periodAbs / 2) / q.periodAbs) * q.periodAbs;
        const uint64_t gap = grid > q.nowAbs ? (grid - q.nowAbs) : (q.nowAbs - grid);
        const uint64_t drift = age * (q.calibrated ? (q.periodAbs / 4096) : (q.periodAbs / 512));
        if (gap <= drift)
            return singleFrame ? PresentVerdict::DueUnphased : PresentVerdict::HoldForPhase;
        nextEdge = grid > q.nowAbs ? grid : (grid + q.periodAbs);
    }
    if (targetAbs <= nextEdge + q.periodAbs / 2)
        return PresentVerdict::Due;
    if (age <= 2 && targetAbs > nextEdge + (q.periodAbs * 3) / 4 && targetAbs < nextEdge + q.periodAbs - q.periodAbs / 16)
        return PresentVerdict::EscapeLatchup;
    return PresentVerdict::HoldUntilEdge;
}

// Pack swap_wait(swapID, options) results and kLastCompletedSwap into two 32-bit trace fields.
constexpr uint32_t packSwapWaitB(int32_t familyResult, int32_t ourResult)
{
    return (static_cast<uint32_t>(familyResult) & 0xffffu) |
           ((static_cast<uint32_t>(ourResult) & 0xffffu) << 16);
}

constexpr uint32_t packSwapWaitC(uint32_t lastCompleted, uint32_t options)
{
    return (lastCompleted & 0x00ffffffu) | ((options & 0x7fu) << 24) | (options & 0x80000000u);
}

}   // namespace goprefresh
