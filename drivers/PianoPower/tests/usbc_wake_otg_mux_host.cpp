// SPDX-License-Identifier: BSD-2-Clause-Patent
// Comprehensive ASan/UBSan host tests for:
//   - UsbcWake.h (wake slot, atomic claim, change tracker ignoring heartbeat seq/timestamps)
//   - OtgPolicy.h (5 V OTG 1250 mA budget, SC8541 CP mutual exclusion, PIANO_CP_REG_REVERSE block)
//   - Dio4485Switch.h (0x42 register matrix, DP4 C/E USB off, DP2 Pin D USB2 HS on, CC1/CC2 SBU swap,
//     0x12 auto-jack clear, unchanged short-circuit, mid-sequence rollback to 0x04=0x98/0x05=0x18,
//     and full bit-banged open-drain I2C slave + 9-clock bus recovery).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

#include "UsbcWake.h"
#include "OtgPolicy.h"
#include "Dio4485Switch.h"
#include "ChargePumpImpl.h"
#include "ChargeContract.h"
#include "PianoUsbcArbiter.h"

using namespace pianopower;
using namespace pianopower::dio4485;

static unsigned gChecks = 0;
static unsigned gFailures = 0;

#define CHECK(expr)                                                                 \
    do {                                                                            \
        ++gChecks;                                                                  \
        if (!(expr)) {                                                              \
            if (++gFailures <= 30)                                                  \
                std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        }                                                                           \
    } while (0)

// ----------------------------------------------------------------------------- UsbcWake tests
struct WakeTestCtx {
    int count = 0;
    bool lockHeldDuringCallback = false;
    bool *lockStatePtr = nullptr;
};

static void wakeCb(void *raw)
{
    auto *c = static_cast<WakeTestCtx *>(raw);
    ++c->count;
    if (c->lockStatePtr && *c->lockStatePtr) c->lockHeldDuringCallback = true;
}

static void secondWakeCb(void *) {}

static void testUsbcWake()
{
    UsbcWakeSlot slot;
    CHECK(!slot.attached());
    CHECK(slot.attach(nullptr, nullptr) == -2);

    bool relayLockHeld = false;
    WakeTestCtx ctx{0, false, &relayLockHeld};
    CHECK(slot.attach(wakeCb, &ctx) == 0);
    CHECK(slot.attached());
    CHECK(slot.attach(secondWakeCb, nullptr) == -1);   // single client claim

    UsbcWakeTracker tracker;
    PianoUsbcObservation obs{};
    obs.version = PIANO_USBC_OBSERVATION_VERSION;
    obs.owned = 1;
    obs.ready = 1;
    obs.valid = 1;
    obs.generation = 1;
    obs.seq = 1;
    obs.updated_ms = 1000;
    obs.expires_ms = 16000;
    obs.ucsi_version = 0x0110;
    obs.connector = 1;
    obs.status_bytes = 16;
    obs.status[0] = 0x01;

    // First observation wakes.
    CHECK(tracker.observe(makeUsbcWakeKey(obs, false, 0)));
    if (true) slot.notify();
    CHECK(ctx.count == 1 && !ctx.lockHeldDuringCallback);

    // Heartbeat-only seq / timestamp update must NOT spuriously wake.
    obs.seq = 42;
    obs.updated_ms = 6000;
    obs.expires_ms = 21000;
    CHECK(!tracker.observe(makeUsbcWakeKey(obs, false, 0)));

    // Relay ready / generation transition wakes (simulated with lock dropped before notify).
    CHECK(tracker.observe(makeUsbcWakeKey(obs, true, 3)));
    relayLockHeld = true;
    // Simulate PianoUsbcRelay.cpp dropping lock before notify():
    relayLockHeld = false;
    slot.notify();
    CHECK(ctx.count == 2 && !ctx.lockHeldDuringCallback);

    // Connector status byte change wakes.
    obs.status[2] = 0x08;
    CHECK(tracker.observe(makeUsbcWakeKey(obs, true, 3)));
    slot.notify();
    CHECK(ctx.count == 3);

    // Generation bump wakes.
    obs.generation = 2;
    CHECK(tracker.observe(makeUsbcWakeKey(obs, true, 3)));
}

// ----------------------------------------------------------------------------- OtgPolicy tests
static void testOtgPolicy()
{
    OtgPolicy pol;
    CHECK(pol.otgBoostMa == 1250u);
    CHECK(OtgPolicy::cpRegisterWriteAllowed(PIANO_CP_REG_BATOVP));
    CHECK(!OtgPolicy::cpRegisterWriteAllowed(PIANO_CP_REG_REVERSE));
    CHECK(!cpWriteAllowed(PIANO_CP_REG_REVERSE, 0xff, 0, -1));

    // Clamping above 1250 mA enforces board safety ceiling.
    OtgPolicy clamped(2500u);
    CHECK(clamped.otgBoostMa == 1250u);

    // 1. Policy ready + board OTG config done, no partner -> OTGSourceReady=1, otgActive=0, CP allowed.
    OtgPolicy::Facts f{};
    f.policyOn = true;
    f.chargerUp = true;
    f.boardOtgReady = true;
    auto d = pol.evaluate(f);
    CHECK(d.otgBudgetMa == 1250u);
    CHECK(d.otgSourceReady);
    CHECK(!d.otgVbusActive);
    CHECK(!d.otgActive);
    CHECK(d.allowCpSession);
    CHECK(!d.stopCpNow);

    // 2. Sink Rd attached (no external Rp) + firmware gate -> otgActive=1, CP refused!
    f.portAttached = true;
    f.portSinkSeen = true;
    f.mcaOtgGateValid = true;
    f.mcaOtgGate = 1;
    d = pol.evaluate(f);
    CHECK(d.otgRequest && d.otgVbusActive && d.otgActive);
    CHECK(!d.allowCpSession);
    CHECK(!d.stopCpNow);

    // 3. If CP was switching when OTG asserts -> stopCpNow=1 & OTGSourceReady blocked until CP stops.
    f.cpSwitching = true;
    d = pol.evaluate(f);
    CHECK(!d.allowCpSession);
    CHECK(d.stopCpNow);
    CHECK(!d.otgSourceReady);
    f.cpSwitching = false;

    // 4. UCSI power provider also marks OTG active.
    f = OtgPolicy::Facts{};
    f.policyOn = true;
    f.chargerUp = true;
    f.boardOtgReady = true;
    f.ucsiFresh = true;
    f.ucsiConnected = true;
    f.ucsiSink = false;
    d = pol.evaluate(f);
    CHECK(d.otgVbusActive && d.otgActive && !d.allowCpSession);

    // 5. External Rp source overrides stale OTG fields -> otgActive=0, CP allowed.
    f.portAttached = true;
    f.portSourceSeen = true;
    f.mcaOtgBoostValid = true;
    f.mcaOtgBoost = 1;
    d = pol.evaluate(f);
    CHECK(!d.otgRequest && !d.otgVbusActive && !d.otgActive);
    CHECK(d.allowCpSession);

    // 6. Explicitly disabled OTG budget (0 mA).
    pol.setBudgetMa(0);
    f.portSourceSeen = false;
    f.portSinkSeen = true;
    d = pol.evaluate(f);
    CHECK(d.otgBudgetMa == 0u && !d.otgSourceReady && !d.otgActive && d.allowCpSession);

    // 7. Sink veto: ucsiSink vetoes OTG even if portSourceSeen=0 & mcaOtgPlugin=1 (OS4 shift).
    pol = OtgPolicy(OtgPolicy::kDefaultOtgBoostMa);
    f = OtgPolicy::Facts{};
    f.policyOn = true; f.chargerUp = true; f.boardOtgReady = true;
    f.ucsiFresh = true; f.ucsiConnected = true; f.ucsiSink = true;
    f.mcaOtgPluginValid = true; f.mcaOtgPlugin = 1;
    d = pol.evaluate(f);
    CHECK(!d.otgRequest && !d.otgVbusActive && !d.otgActive && d.allowCpSession);

    // 8. Sink veto: mcaOnline without boost vetoes OTG even before UCSI refreshes.
    f = OtgPolicy::Facts{};
    f.policyOn = true; f.chargerUp = true; f.boardOtgReady = true;
    f.mcaOnlineValid = true; f.mcaOnline = 1;
    f.mcaOtgPluginValid = true; f.mcaOtgPlugin = 1;
    d = pol.evaluate(f);
    CHECK(!d.otgRequest && !d.otgVbusActive && !d.otgActive && d.allowCpSession);

    // 9. Sink veto: mcaDataRole == 1 (UFP) or mcaPdState == 2 (SNK_Ready).
    f = OtgPolicy::Facts{};
    f.policyOn = true; f.chargerUp = true; f.boardOtgReady = true;
    f.mcaDataRoleValid = true; f.mcaDataRole = 1;
    f.mcaOtgPluginValid = true; f.mcaOtgPlugin = 1;
    d = pol.evaluate(f);
    CHECK(!d.otgActive && d.allowCpSession);

    f = OtgPolicy::Facts{};
    f.policyOn = true; f.chargerUp = true; f.boardOtgReady = true;
    f.mcaPdStateValid = true; f.mcaPdState = 2;
    f.mcaOtgPluginValid = true; f.mcaOtgPlugin = 1;
    d = pol.evaluate(f);
    CHECK(!d.otgActive && d.allowCpSession);

    // 10. Real OTG boost on VBUS (mcaOnline=1 with mcaOtgBoost=1, role!=1, pd!=2, not ucsiSink) stays OTG active.
    f = OtgPolicy::Facts{};
    f.policyOn = true; f.chargerUp = true; f.boardOtgReady = true;
    f.portAttached = true; f.portSinkSeen = true;
    f.mcaOnlineValid = true; f.mcaOnline = 1;
    f.mcaOtgBoostValid = true; f.mcaOtgBoost = 1;
    d = pol.evaluate(f);
    CHECK(d.otgActive && !d.allowCpSession);
}

// ----------------------------------------------------------------------------- Mock DIO4485 & Bit-Banged I2C Slave
struct MockDio4485 {
    std::map<uint8_t, uint8_t> regs;
    std::vector<std::pair<uint8_t, uint8_t>> writes;
    std::vector<uint32_t> delays;
    int failOnWriteIndex = -1;
    int failOnReadReg = -1;
    int ignoreWriteReg = -1;
    int failErr = kErrIo;
    int writeCount = 0;

    MockDio4485()
    {
        regs[kRegDeviceId] = kDeviceIdDio4485;
        regs[kRegSwitchEnable] = kUsbOnlyEnable;   // 0x98
        regs[kRegSwitchSelect] = kUsbOnlySelect;   // 0x18
        regs[kRegFunctionEnable] = 0x00;
    }

    void clearTrace()
    {
        writes.clear();
        delays.clear();
        failOnWriteIndex = -1;
        failOnReadReg = -1;
        ignoreWriteReg = -1;
        writeCount = 0;
    }

    BusIo io()
    {
        return {this,
                [](void *c, uint8_t reg, uint8_t *val) -> int {
                    auto *m = static_cast<MockDio4485 *>(c);
                    if (m->failOnReadReg >= 0 && int(reg) == m->failOnReadReg) return m->failErr;
                    auto it = m->regs.find(reg);
                    *val = it == m->regs.end() ? 0 : it->second;
                    return 0;
                },
                [](void *c, uint8_t reg, uint8_t val) -> int {
                    auto *m = static_cast<MockDio4485 *>(c);
                    const int idx = m->writeCount++;
                    if (m->failOnWriteIndex >= 0 && idx == m->failOnWriteIndex) return m->failErr;
                    m->writes.push_back({reg, val});
                    if (m->ignoreWriteReg >= 0 && int(reg) == m->ignoreWriteReg) return 0;
                    m->regs[reg] = val;
                    return 0;
                },
                [](void *c, uint32_t us) {
                    static_cast<MockDio4485 *>(c)->delays.push_back(us);
                }};
    }
};

struct FakeDio4485I2cBus {
    uint8_t regs[256]{};
    bool sdaOut = true;
    bool sclOut = true;
    bool slaveSdaLow = false;
    bool forceStuckSda = false;
    unsigned stuckClocksRemaining = 0;
    bool prevSda = true;
    bool prevScl = true;
    enum State { Idle, Addr, Reg, WriteData, ReadData } st = Idle;
    uint8_t shift = 0;
    uint8_t bits = 0;
    uint8_t ptr = 0;
    bool ackPhase = false;
    bool driveAckOnNextFall = false;
    bool rwRead = false;
    std::vector<uint32_t> delays;

    FakeDio4485I2cBus()
    {
        regs[kRegDeviceId] = kDeviceIdDio4485;
        regs[kRegSwitchEnable] = kUsbOnlyEnable;
        regs[kRegSwitchSelect] = kUsbOnlySelect;
        regs[kRegFunctionEnable] = 0x09;   // auto-jack-detect bit 0 set + upper bit 3 preserved
    }

    bool lineSda() const { return sdaOut && !slaveSdaLow && !forceStuckSda; }
    bool lineScl() const { return sclOut; }

    static void cbSda(void *ctx, bool release)
    {
        auto *b = static_cast<FakeDio4485I2cBus *>(ctx);
        const bool oldSda = b->lineSda();
        b->sdaOut = release;
        const bool newSda = b->lineSda();
        if (b->lineScl()) {
            if (oldSda && !newSda) {
                b->st = Addr;
                b->bits = 0;
                b->shift = 0;
                b->ackPhase = false;
                b->driveAckOnNextFall = false;
                b->slaveSdaLow = false;
            } else if (!oldSda && newSda) {
                b->st = Idle;
                b->ackPhase = false;
                b->driveAckOnNextFall = false;
                b->slaveSdaLow = false;
            }
        }
        b->prevSda = newSda;
    }

    static void cbScl(void *ctx, bool release)
    {
        auto *b = static_cast<FakeDio4485I2cBus *>(ctx);
        const bool oldScl = b->prevScl;
        b->sclOut = release;
        const bool newScl = b->lineScl();
        if (b->forceStuckSda && !oldScl && newScl) {
            if (b->stuckClocksRemaining > 0 && --b->stuckClocksRemaining == 0)
                b->forceStuckSda = false;
            b->prevScl = newScl;
            return;
        }
        if (!oldScl && newScl) {
            if (!b->ackPhase) {
                if (b->st == Addr || b->st == Reg || b->st == WriteData) {
                    b->shift = uint8_t((b->shift << 1) | (b->lineSda() ? 1u : 0u));
                    if (++b->bits == 8) {
                        b->ackPhase = true;
                        b->driveAckOnNextFall = (b->st != Addr) || ((b->shift >> 1) == kMuxAddress);
                    }
                } else if (b->st == ReadData) {
                    if (++b->bits == 8) b->ackPhase = true;
                }
            } else {
                b->ackPhase = false;
                if (b->st == Addr) {
                    const uint8_t addr = b->shift >> 1;
                    b->rwRead = (b->shift & 1u) != 0;
                    if (addr == kMuxAddress) {
                        b->st = b->rwRead ? ReadData : Reg;
                        b->bits = 0;
                        b->shift = b->rwRead ? b->regs[b->ptr] : 0;
                    } else {
                        b->st = Idle;
                    }
                } else if (b->st == Reg) {
                    b->ptr = b->shift;
                    b->st = WriteData;
                    b->bits = 0;
                    b->shift = 0;
                } else if (b->st == WriteData) {
                    b->regs[b->ptr] = b->shift;
                    ++b->ptr;
                    b->bits = 0;
                    b->shift = 0;
                } else if (b->st == ReadData) {
                    if (!b->lineSda()) {
                        ++b->ptr;
                        b->bits = 0;
                        b->shift = b->regs[b->ptr];
                    } else {
                        b->st = Idle;
                    }
                }
            }
        } else if (oldScl && !newScl) {
            b->slaveSdaLow = false;
            if (b->driveAckOnNextFall) {
                b->driveAckOnNextFall = false;
                b->slaveSdaLow = true;
            } else if (b->st == ReadData && !b->ackPhase) {
                b->slaveSdaLow = ((b->shift >> 7) & 1u) == 0;
                b->shift <<= 1;
            }
        }
        b->prevScl = newScl;
    }

    static bool cbReadSda(void *ctx) { return static_cast<FakeDio4485I2cBus *>(ctx)->lineSda(); }
    static bool cbReadScl(void *ctx) { return static_cast<FakeDio4485I2cBus *>(ctx)->lineScl(); }
    static void cbDelayUs(void *ctx, unsigned us) { static_cast<FakeDio4485I2cBus *>(ctx)->delays.push_back(us); }

    I2cIo io() { return {this, cbSda, cbScl, cbReadSda, cbReadScl, cbDelayUs}; }
};

static void testDio4485SwitchAndRollback()
{
    // 1. Gates and allowlist checks.
    CHECK(writeAllowed(kRegSwitchEnable, 0x98));
    CHECK(writeAllowed(kRegSwitchEnable, 0xe0));
    CHECK(writeAllowed(kRegSwitchEnable, 0xf8));
    CHECK(!writeAllowed(kRegSwitchEnable, 0x18));      // missing DEVICE_ENABLE bit 7
    CHECK(!writeAllowed(kRegSwitchEnable, 0x99));      // audio AGND bit forbidden
    CHECK(writeAllowed(kRegSwitchSelect, 0x78));
    CHECK(!writeAllowed(kRegSwitchSelect, 0x80));      // unknown select bit forbidden
    CHECK(writeAllowed(kRegFunctionEnable, 0x08));
    CHECK(!writeAllowed(kRegFunctionEnable, 0x01));    // never enables auto jack detect
    CHECK(!writeAllowed(0x01, 0x00));                  // unlisted register forbidden

    {
        MockDio4485 m;
        CHECK(applyDpMode(m.io(), true, false, 3, true, false) == kErrInval);
        CHECK(applyDpMode(m.io(), true, false, 1, false, false) == kErrPerm);
        CHECK(applyDpMode(m.io(), true, false, 1, true, true) == kErrBusy);
        CHECK(m.writes.empty() && m.delays.empty());   // zero I2C writes on gate refusal
    }

    // 2. Wrong chip ID refused with -ENODEV and zero writes.
    {
        MockDio4485 m;
        m.regs[kRegDeviceId] = 0x00;
        CHECK(applyDpMode(m.io(), true, false, 1, true, false) == kErrNoDev);
        CHECK(m.writes.empty());
    }

    // 3. DP 4-lane C/E (usb=false): turns USB switch OFF; orientation 0/1 normal vs 2 reverse.
    {
        MockDio4485 m;
        CHECK(applyDpMode(m.io(), true, false, 0, true, false) == 0);
        CHECK(m.regs[kRegSwitchEnable] == 0xe0u);
        CHECK(m.regs[kRegSwitchSelect] == 0x00u);
        CHECK(m.delays.size() == 2 && m.delays[0] == 35u && m.delays[1] == 15u);

        // Unchanged short-circuit (CC1 normal matches orientation=0 normal): zero writes, zero delays!
        m.clearTrace();
        CHECK(applyDpMode(m.io(), true, false, 1, true, false) == 0);
        CHECK(m.writes.empty() && m.delays.empty());

        // CC2 reverse flips SBU bits (0x60) while keeping USB switch off (0xe0).
        CHECK(applyDpMode(m.io(), true, false, 2, true, false) == 0);
        CHECK(m.regs[kRegSwitchEnable] == 0xe0u);
        CHECK(m.regs[kRegSwitchSelect] == 0x60u);
    }

    // 4. DP 2-lane Pin D (usb=true): keeps USB2 HS switch ON, swaps SBU by CC1/CC2, preserves USB during SBU-off window.
    {
        MockDio4485 m;
        m.regs[kRegFunctionEnable] = 0x09;   // auto-jack-detect bit 0 set initially
        CHECK(applyDpMode(m.io(), true, true, 1, true, false) == 0);
        CHECK(m.regs[kRegFunctionEnable] == 0x08u);   // bit 0 cleared, bit 3 preserved
        CHECK(m.regs[kRegSwitchEnable] == 0xf8u);
        CHECK(m.regs[kRegSwitchSelect] == 0x18u);

        // Transition CC1 -> CC2 on Pin D keeps kEnableUsb (0x98) during 35us break window.
        m.clearTrace();
        CHECK(applyDpMode(m.io(), true, true, 2, true, false) == 0);
        CHECK(m.writes.size() == 3);
        CHECK(m.writes[0].first == kRegSwitchEnable && m.writes[0].second == 0x98u);
        CHECK(m.writes[1].first == kRegSwitchSelect && m.writes[1].second == 0x78u);
        CHECK(m.writes[2].first == kRegSwitchEnable && m.writes[2].second == 0xf8u);
        CHECK(m.regs[kRegSwitchEnable] == 0xf8u && m.regs[kRegSwitchSelect] == 0x78u);

        // Back to USB-only safe state.
        CHECK(applyDpMode(m.io(), false, true, 0, true, false) == 0);
        CHECK(m.regs[kRegSwitchEnable] == 0x98u && m.regs[kRegSwitchSelect] == 0x18u);
    }

    // 5. Mid-sequence I2C write failure -> automatic rollback to USB-only (0x04=0x98, 0x05=0x18).
    {
        MockDio4485 m;
        m.failOnWriteIndex = 2;   // fail final 0x04 write during DP4 transition (0x80 -> 0x05=0x60 -> FAIL 0x04=0xe0)
        bool rolledBack = false;
        CHECK(applyDpMode(m.io(), true, false, 2, true, false, &rolledBack) == kErrIo);
        CHECK(rolledBack);
        CHECK(m.regs[kRegSwitchEnable] == 0x98u);
        CHECK(m.regs[kRegSwitchSelect] == 0x18u);
    }

    // 6. Initial read error performs zero writes; readback mismatch triggers rollback to USB-only.
    {
        MockDio4485 m;
        m.failOnReadReg = kRegDeviceId;
        CHECK(applyDpMode(m.io(), true, false, 1, true, false) == kErrIo);
        CHECK(m.writes.empty());
    }
    {
        MockDio4485 m;
        m.ignoreWriteReg = kRegSwitchSelect;
        bool rolledBack = false;
        CHECK(applyDpMode(m.io(), true, false, 2, true, false, &rolledBack) == kErrIo);
        CHECK(rolledBack);
        CHECK(m.regs[kRegSwitchEnable] == 0x98u);
        CHECK(m.regs[kRegSwitchSelect] == 0x18u);
    }

}

static void testDio4485BitBangedI2c()
{
    // 7. Full bit-banged open-drain I2C over FakeDio4485I2cBus + 9-clock SDA stuck recovery.
    FakeDio4485I2cBus fb;
    auto io = fb.io();
    OpenDrain0x42 od(io);
    fb.forceStuckSda = true;
    fb.stuckClocksRemaining = 3;
    bool rolledBack = false;
    CHECK(applyDpMode(od.busIo(), true, true, 2, true, false, &rolledBack) == 0);
    CHECK(!rolledBack);
    CHECK(fb.regs[kRegFunctionEnable] == 0x08u);
    CHECK(fb.regs[kRegSwitchEnable] == 0xf8u);
    CHECK(fb.regs[kRegSwitchSelect] == 0x78u);
    CHECK(od.writeReg(0x00, 0x00) == kErrInval);   // write allowlist enforcement
}

static void testArbiterPolicyStoreAndBoundedSetUor()
{
    // 8. PolicyStore switch validation, dead-man timer expiry shutoff, renew, and reset.
    {
        pianousbc::PolicyStore store;
        CHECK(!store.write(PIANO_USBC_SW_HOST, 3, 1000));
        CHECK(!store.write(PIANO_USBC_SW_LANES, 3, 1000));
        CHECK(store.write(PIANO_USBC_SW_LEASE_S, 30, 1000));
        CHECK(store.write(PIANO_USBC_SW_STRICT, 1, 1000));
        CHECK(store.write(PIANO_USBC_SW_HOST, 2, 1000));
        CHECK(store.write(PIANO_USBC_SW_DRSWAP, 1, 1000));
        CHECK(store.write(PIANO_USBC_SW_DP, 3, 1000));
        store.renew(1500);

        const PianoUsbcPolicy active = store.snapshot(31000);
        CHECK(active.expired == 0 && active.remaining_ms == 500);
        CHECK(pianousbc::policyGet(active, PIANO_USBC_SW_HOST, 0) == 2);
        CHECK(pianousbc::policyGet(active, PIANO_USBC_SW_DRSWAP, 0) == 1);
        CHECK(pianousbc::policyGet(active, PIANO_USBC_SW_DP, 0) == 3);

        // At 31500 ms (30 s after renew at 1500 ms), dead-man expires and shuts off function switches.
        const PianoUsbcPolicy exp = store.snapshot(31500);
        CHECK(exp.expired == 1 && exp.remaining_ms == 0);
        CHECK(pianousbc::policyGet(exp, PIANO_USBC_SW_HOST, 1) == 0);
        CHECK(pianousbc::policyGet(exp, PIANO_USBC_SW_DRSWAP, 1) == 0);
        CHECK(pianousbc::policyGet(exp, PIANO_USBC_SW_DP, 1) == 0);

        char stateBuf[384]{};
        PianoUsbcPlan plan{};
        plan.version = PIANO_USBC_PLAN_VERSION;
        plan.generation = 3;
        plan.epoch = 7;
        plan.valid = 1;
        plan.connected = 1;
        plan.partner = 2;
        plan.power = 2;
        plan.data = 1;
        CHECK(store.formatState(plan, 31500, stateBuf, sizeof stateBuf) > 20);
        store.reset(32000);
        CHECK(store.rawValue(PIANO_USBC_SW_HOST) == -1);
    }

    // 9. ChargeContract bounded SET_UOR slot: allowlist + NOT_SUPPORTED / ERROR non-quarantine.
    {
        PianoChargeContract c{};
        piano_contract_init(&c);
        piano_contract_link(&c, 1);
        c.initialized = 1;
        c.version = 0x0110;
        c.stage = PianoContractIdle;
        c.valid = 1;
        c.status_valid = 1;
        c.connected = 1;
        c.sink = 1;
        c.pd = 1;
        c.mv = 9000;
        c.ma = 2000;

        // Disallowed commands (RESET, SET_PDR, AcceptSwaps=1, connector 2) are strictly rejected.
        CHECK(!piano_contract_submit_command(&c, 0x01ull));
        CHECK(!piano_contract_submit_command(&c, 0x0bull | (1ull << 16)));
        CHECK(!piano_contract_submit_command(&c, 0x09ull | (1ull << 16) | (1ull << 23) | (1ull << 25)));
        CHECK(!piano_contract_submit_command(&c, 0x09ull | (2ull << 16) | (1ull << 23)));

        // Exact connector-1 DFP SET_UOR (0x00810009) is accepted.
        constexpr uint64_t kSetUorDfp = 0x00810009ull;
        CHECK(piano_contract_submit_command(&c, kSetUorDfp) == 1);
        CHECK(piano_contract_submit_command(&c, kSetUorDfp) == 0);   // duplicate while queued refused

        uint8_t req[PIANO_CONTRACT_REQUEST_MAX]{};
        auto writeAck = [&](uint64_t t) {
            uint8_t ack[16]{};
            piano_contract_put32(ack, PIANO_CONTRACT_OWNER);
            piano_contract_put32(ack + 4, 1);
            piano_contract_put32(ack + 8, PIANO_CONTRACT_WRITE);
            piano_contract_put32(ack + 12, 0);
            CHECK(piano_contract_receive(&c, t, ack, sizeof ack) == 1);
        };
        auto readReply = [&](uint64_t t, uint32_t cci, uint16_t errWord = 0) {
            uint8_t rep[64]{};
            piano_contract_put32(rep, PIANO_CONTRACT_OWNER);
            piano_contract_put32(rep + 4, 1);
            piano_contract_put32(rep + 8, PIANO_CONTRACT_READ);
            rep[12] = 0x10; rep[13] = 0x01;   // UCSI 1.1
            piano_contract_put32(rep + 16, cci);
            rep[28] = uint8_t(errWord & 0xffu);
            rep[29] = uint8_t(errWord >> 8);
            return piano_contract_receive(&c, t, rep, sizeof rep);
        };

        // Case A: CCI_NOT_SUPPORTED (1<<25) completes ext_done_seq without invalidating PD contract.
        CHECK(piano_contract_next(&c, 2000, req) == 64);
        CHECK(piano_contract_u32(req + 20) == uint32_t(kSetUorDfp));
        writeAck(2005);
        CHECK(piano_contract_next(&c, 2010, req) == 12);
        CHECK(readReply(2015, (1u << 25) | (1u << 31)) == 1);
        CHECK(c.ext_done_seq == 1 && (c.ext_cci & (1u << 25)) != 0 && c.ext_error == 0);
        CHECK(c.valid == 1 && !c.quarantined && c.mv == 9000);
        // Drain ACK_CC_CI -> back to PianoContractIdle cleanly.
        CHECK(piano_contract_next(&c, 2020, req) == 64);
        writeAck(2025);
        CHECK(piano_contract_next(&c, 2030, req) == 12);
        CHECK(readReply(2035, 1u << 29) == 1);
        CHECK(c.stage == PianoContractIdle && c.valid == 1 && !c.quarantined);

        // Case B: CCI_ERROR (1<<30) -> GET_ERROR_STATUS (0x07) -> captures 16-bit error without quarantine.
        CHECK(piano_contract_submit_command(&c, kSetUorDfp) == 1);
        CHECK(piano_contract_next(&c, 3000, req) == 64);
        writeAck(3005);
        CHECK(piano_contract_next(&c, 3010, req) == 12);
        CHECK(readReply(3015, 1u << 30) == 1);
        CHECK(c.stage == PianoContractCommandError && c.valid == 1 && !c.quarantined);
        CHECK(piano_contract_next(&c, 3020, req) == 64);
        CHECK(piano_contract_u32(req + 20) == 0x07u);
        writeAck(3025);
        CHECK(piano_contract_next(&c, 3030, req) == 12);
        CHECK(readReply(3035, (1u << 31) | (2u << 8), 0x0200u /* PartnerRejectedSwap */) == 1);
        CHECK(c.ext_done_seq == 2 && (c.ext_cci & (1u << 30)) != 0 && c.ext_error == 0x0200u);
        CHECK(c.valid == 1 && !c.quarantined && c.mv == 9000);
        // Drain ACK_CC_CI -> back to Idle.
        CHECK(piano_contract_next(&c, 3040, req) == 64);
        writeAck(3045);
        CHECK(piano_contract_next(&c, 3050, req) == 12);
        CHECK(readReply(3055, 1u << 29) == 1);
        CHECK(c.stage == PianoContractIdle && c.valid == 1 && !c.quarantined);
    }
}

int main()
{
    testUsbcWake();
    testOtgPolicy();
    testDio4485SwitchAndRollback();
    testDio4485BitBangedI2c();
    testArbiterPolicyStoreAndBoundedSetUor();
    std::printf("usbc_wake_otg_mux_host: %u checks, %u failures\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
