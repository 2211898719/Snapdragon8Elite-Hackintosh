// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable DIO4485 / FSA4480 (0x42 on i2c@a8c000, gpio44/45) DP Alt-Mode & USB-C switch planner and rollback state machine
// modeled on erhai's UsbssSwitch.h. No I/O, no locks, no allocation.
#pragma once
#include <stdint.h>
#include "Gauge.h"

namespace pianopower::dio4485 {

constexpr uint8_t kMuxAddress = 0x42u;
constexpr uint8_t kRegDeviceId = 0x00u;
constexpr uint8_t kDeviceIdDio4485 = 0xf6u;
constexpr uint8_t kRegSwitchEnable = 0x04u;
constexpr uint8_t kRegSwitchSelect = 0x05u;
constexpr uint8_t kRegSwitchStatus0 = 0x06u;
constexpr uint8_t kRegSwitchStatus1 = 0x07u;
constexpr uint8_t kRegFunctionEnable = 0x12u;

// 0x04 SWITCH_ENABLE bits: DEVICE (7), SBU1/2 (6:5), USB DN/DP (4:3), audio SENSE/MIC/AGND (2:0).
constexpr uint8_t kEnableDevice = 0x80u;
constexpr uint8_t kEnableSbu = 0x60u;
constexpr uint8_t kEnableUsb = 0x18u;
constexpr uint8_t kEnableAudioMask = 0x07u;

// 0x05 SWITCH_SELECT bits: SBU orientation (6:5, 0x60=reverse CC2), USB D+/D- (4:3, 0x18=connected).
constexpr uint8_t kSelectSbuMask = 0x60u;
constexpr uint8_t kSelectSbuNormal = 0x00u;
constexpr uint8_t kSelectSbuReverse = 0x60u;
constexpr uint8_t kSelectUsbMask = 0x18u;
constexpr uint8_t kSelectUsb = 0x18u;

// 0x12 FUNCTION_ENABLE bits: bit 0 auto jack detect must be 0 during manual DP/USB switch routing.
constexpr uint8_t kFuncAutoJackDetect = 0x01u;

// Canonical USB-only safe state (preserves USB D+/D- for COM4/COM5/COM6 and USB host).
constexpr uint8_t kUsbOnlyEnable = uint8_t(kEnableDevice | kEnableUsb);   // 0x98
constexpr uint8_t kUsbOnlySelect = kSelectUsb;                            // 0x18

// Settling delays matching fsa4480_set / DpHw.h: 35 us after opening SBU switches, 15 us after closing new route.
constexpr uint32_t kSwitchOffDelayUs = 35u;
constexpr uint32_t kSwitchOnDelayUs = 15u;

// POSIX / Darwin negative errnos (portable without <sys/errno.h> dependency in kernel/host).
constexpr int kErrPerm = -1;
constexpr int kErrIo = -5;
constexpr int kErrNoMem = -12;
constexpr int kErrBusy = -16;
constexpr int kErrNoDev = -19;
constexpr int kErrInval = -22;
constexpr int kErrTimedOut = -110;

struct BusIo {
    void *ctx = nullptr;
    int (*readReg)(void *ctx, uint8_t reg, uint8_t *value) = nullptr;
    int (*writeReg)(void *ctx, uint8_t reg, uint8_t value) = nullptr;
    void (*delayUs)(void *ctx, uint32_t us) = nullptr;
};

inline bool orientationValid(uint8_t orientation) { return orientation <= 2u; }
inline bool orientationReverse(uint8_t orientation) { return orientation == 2u; }

struct ModePlan {
    bool valid = false;
    uint8_t enable = kUsbOnlyEnable;
    uint8_t select = kUsbOnlySelect;
};

// Computes target DIO4485 registers:
//   - USB-only (dp=false, usb=true): 0x04=0x98, 0x05=0x18
//   - DP 4-lane C/E (dp=true, usb=false): USB switch off -> 0x04=0xe0, 0x05=0x00 (CC1/normal) or 0x60 (CC2/reverse)
//   - DP 2-lane Pin D (dp=true, usb=true): keeps USB2 HS on -> 0x04=0xf8, 0x05=0x18 (CC1/normal) or 0x78 (CC2/reverse)
inline ModePlan planDpMode(bool dp, bool usb, uint8_t orientation)
{
    if (!orientationValid(orientation)) return {false, kUsbOnlyEnable, kUsbOnlySelect};
    const bool rev = orientationReverse(orientation);
    if (!dp) {
        return {true,
                uint8_t(kEnableDevice | (usb ? kEnableUsb : 0u)),
                uint8_t(usb ? kSelectUsb : 0u)};
    }
    return {true,
            uint8_t(kEnableDevice | kEnableSbu | (usb ? kEnableUsb : 0u)),
            uint8_t((usb ? kSelectUsb : 0u) | (rev ? kSelectSbuReverse : kSelectSbuNormal))};
}

// Strict register write allowlist: only 0x04, 0x05, 0x12 with safe bit masks.
inline bool writeAllowed(uint8_t reg, uint8_t value)
{
    switch (reg) {
    case kRegSwitchEnable:
        return (value & kEnableDevice) != 0 && (value & kEnableAudioMask) == 0;
    case kRegSwitchSelect:
        return (value & uint8_t(~(kSelectSbuMask | kSelectUsbMask))) == 0;
    case kRegFunctionEnable:
        return (value & kFuncAutoJackDetect) == 0;
    default:
        return false;
    }
}

// Open-drain software I2C adapter pinned strictly to DIO4485 @ 0x42 (never touches Gauge.h's 0x6a-only bus).
class OpenDrain0x42 {
public:
    explicit OpenDrain0x42(const I2cIo &io) : io_(io) {}

    BusIo busIo()
    {
        return {this,
                [](void *c, uint8_t r, uint8_t *v) { return static_cast<OpenDrain0x42 *>(c)->readReg(r, v); },
                [](void *c, uint8_t r, uint8_t v) { return static_cast<OpenDrain0x42 *>(c)->writeReg(r, v); },
                [](void *c, uint32_t us) { static_cast<OpenDrain0x42 *>(c)->io_.delayUs(static_cast<OpenDrain0x42 *>(c)->io_.ctx, us); }};
    }

    bool recover()
    {
        io_.sda(io_.ctx, true);
        for (unsigned i = 0; i < 9 && !io_.readSda(io_.ctx); ++i) {
            io_.scl(io_.ctx, false);
            io_.delayUs(io_.ctx, kHalfBitUs);
            if (!sclHigh()) return false;
            io_.delayUs(io_.ctx, kHalfBitUs);
        }
        stop();
        return io_.readSda(io_.ctx) && io_.readScl(io_.ctx);
    }

    int readReg(uint8_t reg, uint8_t *value)
    {
        if (!value) return kErrInval;
        if ((!io_.readSda(io_.ctx) || !io_.readScl(io_.ctx)) && !recover()) return kErrBusy;
        I2cResult r = I2cResult::ok;
        uint8_t byte = 0;
        if (!start()) r = I2cResult::busBusy;
        else if (!writeByte(uint8_t(kMuxAddress << 1), &r)) r = r != I2cResult::ok ? r : I2cResult::nackAddress;
        else if (!writeByte(reg, &r)) r = r != I2cResult::ok ? r : I2cResult::nackData;
        else if (!start()) r = I2cResult::busBusy;
        else if (!writeByte(uint8_t((kMuxAddress << 1) | 1u), &r)) r = r != I2cResult::ok ? r : I2cResult::nackAddress;
        else (void)readByte(&byte, false, &r);
        stop();
        io_.delayUs(io_.ctx, kBusFreeUs);
        if (r == I2cResult::ok) *value = byte;
        return mapResult(r);
    }

    int writeReg(uint8_t reg, uint8_t value)
    {
        if (!writeAllowed(reg, value)) return kErrInval;
        if ((!io_.readSda(io_.ctx) || !io_.readScl(io_.ctx)) && !recover()) return kErrBusy;
        I2cResult r = I2cResult::ok;
        if (!start()) r = I2cResult::busBusy;
        else if (!writeByte(uint8_t(kMuxAddress << 1), &r)) r = r != I2cResult::ok ? r : I2cResult::nackAddress;
        else if (!writeByte(reg, &r)) r = r != I2cResult::ok ? r : I2cResult::nackData;
        else if (!writeByte(value, &r)) r = r != I2cResult::ok ? r : I2cResult::nackData;
        stop();
        io_.delayUs(io_.ctx, kBusFreeUs);
        return mapResult(r);
    }

private:
    const I2cIo io_;

    static int mapResult(I2cResult r)
    {
        switch (r) {
        case I2cResult::ok: return 0;
        case I2cResult::nackAddress: return kErrNoDev;
        case I2cResult::busBusy: return kErrBusy;
        case I2cResult::stretchTimeout: return kErrTimedOut;
        default: return kErrIo;
        }
    }

    bool sclHigh()
    {
        io_.scl(io_.ctx, true);
        for (unsigned elapsed = 0; !io_.readScl(io_.ctx); elapsed += kHalfBitUs) {
            if (elapsed >= kStretchUs) return false;
            io_.delayUs(io_.ctx, kHalfBitUs);
        }
        return true;
    }

    bool start()
    {
        io_.sda(io_.ctx, true);
        io_.delayUs(io_.ctx, kHalfBitUs);
        if (!sclHigh()) return false;
        io_.delayUs(io_.ctx, kHalfBitUs);
        if (!io_.readSda(io_.ctx)) return false;
        io_.sda(io_.ctx, false);
        io_.delayUs(io_.ctx, kHalfBitUs);
        io_.scl(io_.ctx, false);
        io_.delayUs(io_.ctx, kHalfBitUs);
        return true;
    }

    void stop()
    {
        io_.sda(io_.ctx, false);
        io_.delayUs(io_.ctx, kHalfBitUs);
        (void)sclHigh();
        io_.delayUs(io_.ctx, kHalfBitUs);
        io_.sda(io_.ctx, true);
        io_.delayUs(io_.ctx, kHalfBitUs);
    }

    bool writeByte(uint8_t byte, I2cResult *error)
    {
        for (int bit = 7; bit >= 0; --bit) {
            io_.sda(io_.ctx, ((byte >> bit) & 1u) != 0);
            io_.delayUs(io_.ctx, kHalfBitUs);
            if (!sclHigh()) { *error = I2cResult::stretchTimeout; return false; }
            io_.delayUs(io_.ctx, kHalfBitUs);
            io_.scl(io_.ctx, false);
            io_.delayUs(io_.ctx, kHalfBitUs);
        }
        io_.sda(io_.ctx, true);
        io_.delayUs(io_.ctx, kHalfBitUs);
        if (!sclHigh()) { *error = I2cResult::stretchTimeout; return false; }
        const bool ack = !io_.readSda(io_.ctx);
        io_.delayUs(io_.ctx, kHalfBitUs);
        io_.scl(io_.ctx, false);
        io_.delayUs(io_.ctx, kHalfBitUs);
        return ack;
    }

    bool readByte(uint8_t *byte, bool ack, I2cResult *error)
    {
        uint8_t v = 0;
        io_.sda(io_.ctx, true);
        for (int bit = 7; bit >= 0; --bit) {
            io_.delayUs(io_.ctx, kHalfBitUs);
            if (!sclHigh()) { *error = I2cResult::stretchTimeout; return false; }
            if (io_.readSda(io_.ctx)) v |= uint8_t(1u << bit);
            io_.delayUs(io_.ctx, kHalfBitUs);
            io_.scl(io_.ctx, false);
        }
        io_.sda(io_.ctx, !ack);
        io_.delayUs(io_.ctx, kHalfBitUs);
        if (!sclHigh()) { *error = I2cResult::stretchTimeout; return false; }
        io_.delayUs(io_.ctx, kHalfBitUs);
        io_.scl(io_.ctx, false);
        io_.sda(io_.ctx, true);
        *byte = v;
        return true;
    }
};

inline int probeDevice(const BusIo &io, uint8_t *idOut, uint8_t *enableOut, uint8_t *selectOut, uint8_t *funcOut)
{
    if (!io.readReg) return kErrInval;
    uint8_t id = 0, en = 0, sel = 0, fn = 0;
    int ret = io.readReg(io.ctx, kRegDeviceId, &id);
    if (ret) return ret;
    if (idOut) *idOut = id;
    if (id != kDeviceIdDio4485) return kErrNoDev;
    if ((ret = io.readReg(io.ctx, kRegSwitchEnable, &en))) return ret;
    if ((ret = io.readReg(io.ctx, kRegSwitchSelect, &sel))) return ret;
    if ((ret = io.readReg(io.ctx, kRegFunctionEnable, &fn))) return ret;
    if (enableOut) *enableOut = en;
    if (selectOut) *selectOut = sel;
    if (funcOut) *funcOut = fn;
    return 0;
}

// Best-effort rollback to USB-only safe state (0x04=0x98, 0x05=0x18) so COM4/COM5/COM6 and USB D+/D- never stay dead.
inline void rollbackToUsbOnly(const BusIo &io)
{
    if (!io.writeReg || !io.delayUs) return;
    (void)io.writeReg(io.ctx, kRegSwitchEnable, kEnableDevice);
    io.delayUs(io.ctx, kSwitchOffDelayUs);
    uint8_t fn = 0;
    if (io.readReg && io.readReg(io.ctx, kRegFunctionEnable, &fn) == 0 && (fn & kFuncAutoJackDetect) != 0) {
        (void)io.writeReg(io.ctx, kRegFunctionEnable, uint8_t(fn & ~kFuncAutoJackDetect));
    }
    (void)io.writeReg(io.ctx, kRegSwitchSelect, kUsbOnlySelect);
    (void)io.writeReg(io.ctx, kRegSwitchEnable, kUsbOnlyEnable);
    io.delayUs(io.ctx, kSwitchOnDelayUs);
}

// Applies DP / USB mux routing with unchanged-state short-circuit, break-before-make settling delays, readback verification,
// and automatic rollback to USB-only (0x04=0x98, 0x05=0x18) on mid-sequence I2C failure.
inline int applyDpMode(const BusIo &io, bool dp, bool usb, uint8_t orientation,
                       bool dpMuxEnabled, bool pumpActive, bool *rolledBackOut = nullptr)
{
    if (rolledBackOut) *rolledBackOut = false;
    if (!orientationValid(orientation)) return kErrInval;
    if (!dpMuxEnabled) return kErrPerm;
    if (pumpActive) return kErrBusy;
    if (!io.readReg || !io.writeReg || !io.delayUs) return kErrInval;

    uint8_t devId = 0, curEnable = 0, curSelect = 0, curFunc = 0;
    int ret = probeDevice(io, &devId, &curEnable, &curSelect, &curFunc);
    if (ret) return ret;

    const ModePlan plan = planDpMode(dp, usb, orientation);
    const uint8_t nextFunc = uint8_t(curFunc & ~kFuncAutoJackDetect);

    // Unchanged state short-circuit: zero writes, zero delays.
    if (curEnable == plan.enable && curSelect == plan.select && curFunc == nextFunc)
        return 0;

    auto failRollback = [&](int err) -> int {
        if (rolledBackOut) *rolledBackOut = true;
        rollbackToUsbOnly(io);
        return err;
    };

    if (curFunc != nextFunc) {
        if ((ret = io.writeReg(io.ctx, kRegFunctionEnable, nextFunc))) return failRollback(ret);
    }

    // Keep D+/D- live when transitioning between USB-only and Pin D (usb stays enabled on SoC route);
    // otherwise open switches cleanly (0x80) before updating 0x05 select.
    const bool keepUsb = usb && (curEnable & kEnableUsb) == kEnableUsb && (curSelect & kSelectUsbMask) == kSelectUsb;
    const uint8_t safeOpenEnable = uint8_t(kEnableDevice | (keepUsb ? kEnableUsb : 0u));
    if ((curEnable & kEnableSbu) != 0 || dp || curEnable != safeOpenEnable) {
        if (curEnable != safeOpenEnable) {
            if ((ret = io.writeReg(io.ctx, kRegSwitchEnable, safeOpenEnable))) return failRollback(ret);
        }
        io.delayUs(io.ctx, kSwitchOffDelayUs);
    }

    if ((ret = io.writeReg(io.ctx, kRegSwitchSelect, plan.select))) return failRollback(ret);
    if ((ret = io.writeReg(io.ctx, kRegSwitchEnable, plan.enable))) return failRollback(ret);
    io.delayUs(io.ctx, kSwitchOnDelayUs);

    uint8_t rbEnable = 0, rbSelect = 0;
    if ((ret = io.readReg(io.ctx, kRegSwitchEnable, &rbEnable))) return failRollback(ret);
    if ((ret = io.readReg(io.ctx, kRegSwitchSelect, &rbSelect))) return failRollback(ret);
    if (rbEnable != plan.enable || rbSelect != plan.select) return failRollback(kErrIo);
    return 0;
}

}  // namespace pianopower::dio4485
