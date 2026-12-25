// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable SM8750 DisplayPort Alt-Mode Level 2-4 controller, AUX/I2C-over-AUX engine,
// QMP DP PHY clock-gated sequencer, branch/EDID policy orchestrator, and SST stream programmer.
// Zero raw MMIO stores, zero dynamic allocation, <= 2048 B stack frames: all hardware accesses
// run through a caller-supplied Hal (rd / store / delayUs) behind verified hardware clock gates.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "DpHw.h"
#include "DpSurvey.h"
#include "DpHotplug.h"
#include "DpHdmiBranch.h"
#include "DpEdidQuirks.h"
#include "DpExternalModes.h"
#include "DpAudioSdp.h"
#include "QmpComboArbiter.h"

namespace pianodp::controller {

// Hardware block clock-gate readiness snapshot (every gate re-read live before any access).
struct ControllerGates {
  bool mdssOn = false;      // GCC disp AHB + DISPCC MDSS GDSC + MDSS AHB + MDP
  bool coreAuxOn = false;   // mdssOn + DPTX0 AUX branch active
  bool linkOn = false;      // coreAuxOn + DPTX0 LINK + LINK_INTF branches active
  bool streamOn = false;    // linkOn + DPTX0 PIXEL0 branch active
  bool qmpDpOn = false;     // QMP GDSC + aux + com_aux branches active
};

template <typename Hal>
inline ControllerGates evaluateGates(Hal &hal)
{
  auto load = [&](uint64_t pa) -> uint32_t { return hal.rd(pa); };
  ControllerGates g{};
  unsigned loads = 0;
  const pianodpu::ClockGate mdss = pianodpu::surveyClocks(load, &loads);
  g.mdssOn = mdss.readable;
  if (pianodpu::branchOn(mdss.gccDispAhb)) {
    const uint32_t auxCbcr = load(pianodpu::kDispCc + kCcDpAux);
    const uint32_t linkCbcr = load(pianodpu::kDispCc + kCcDpLink);
    const uint32_t linkIntfCbcr = load(pianodpu::kDispCc + kCcDpLinkIntf);
    const uint32_t pix0Cbcr = load(pianodpu::kDispCc + kCcDpPixel0);
    g.coreAuxOn = g.mdssOn && pianodpu::branchOn(auxCbcr);
    g.linkOn = g.coreAuxOn && pianodpu::branchOn(linkCbcr) && pianodpu::branchOn(linkIntfCbcr);
    g.streamOn = g.linkOn && pianodpu::branchOn(pix0Cbcr);
  }
  const pianousbhost::Clocks usb = pianousbhost::surveyClocks(load);
  g.qmpDpOn = usb.phyOn;
  return g;
}

// MSM DP AUX / AHB register bit definitions (from public msm dp_reg.h hardware specification).
constexpr uint32_t kAuxDataReg = 0x34u;
constexpr uint32_t kAuxDataIndexWrite = 1u << 31;
constexpr uint32_t kAuxDataRead = 1u << 0;
constexpr uint32_t kAuxCtrlEnable = 1u << 0;
constexpr uint32_t kAuxCtrlReset = 1u << 1;
constexpr uint32_t kAuxTransGo = 1u << 9;
constexpr uint32_t kAuxTransI2c = 1u << 8;
constexpr uint32_t kAhbIntrHpd = 1u << 0;
constexpr uint32_t kAhbIntrAuxI2cDone = 1u << 3;
constexpr uint32_t kAhbIntrWrongAddr = 1u << 6;
constexpr uint32_t kAhbIntrTimeout = 1u << 7;
constexpr uint32_t kAhbIntrNackDefer = 1u << 8;
constexpr uint32_t kAhbIntrWrongDataCnt = 1u << 9;
constexpr uint32_t kAhbIntrI2cNack = 1u << 10;
constexpr uint32_t kAhbIntrI2cDefer = 1u << 11;
constexpr uint32_t kAhbIntrAuxErrMask =
    kAhbIntrWrongAddr | kAhbIntrTimeout | kAhbIntrNackDefer |
    kAhbIntrWrongDataCnt | kAhbIntrI2cNack | kAhbIntrI2cDefer;
constexpr uint32_t kAhbIntrAuxAllMask = kAhbIntrAuxI2cDone | kAhbIntrAuxErrMask;

constexpr uint32_t kStateCtrlTps1 = 1u << 0;
constexpr uint32_t kStateCtrlTps2 = 1u << 1;
constexpr uint32_t kStateCtrlTps3 = 1u << 2;
constexpr uint32_t kStateCtrlTps4 = 1u << 3;
constexpr uint32_t kStateCtrlSendVideo = 1u << 7;
constexpr uint32_t kStateCtrlPushIdle = 1u << 8;
constexpr uint32_t kMainlinkEnable = 1u << 0;
constexpr uint32_t kConfigEnhancedFraming = 1u << 12;

enum class SessionStage : uint8_t {
  Parked = 0,
  GateBlocked,
  AuxReady,
  EdidFailed,
  TrainFailed,
  NoAdmittedMode,
  StreamFailed,
  Streaming,
};

inline constexpr const char *sessionStageName(SessionStage s)
{
  switch (s) {
  case SessionStage::Parked:         return "parked";
  case SessionStage::GateBlocked:    return "gate-blocked";
  case SessionStage::AuxReady:       return "aux-ready";
  case SessionStage::EdidFailed:     return "edid-failed";
  case SessionStage::TrainFailed:    return "train-failed";
  case SessionStage::NoAdmittedMode: return "no-mode";
  case SessionStage::StreamFailed:   return "video-failed";
  case SessionStage::Streaming:      return "video-active";
  }
  return "unknown";
}

// Clock-gated SM8750 DP Controller & QMP DP PHY adapter satisfying DpLinkTrain / DpHotplug / DpHdmiBranch Io.
template <typename Hal>
class DpControllerAdapter {
 public:
  static constexpr unsigned kAuxPollIterations = 200u;
  static constexpr unsigned kPhyLockPollIterations = 200u;
  static constexpr unsigned kMainlinkPollIterations = 100u;

  explicit DpControllerAdapter(Hal &hal) : hal_(hal) {}

  ControllerGates gates() const { return evaluateGates(hal_); }

  void delayUs(unsigned us) { hal_.delayUs(us); }

  bool enableAux()
  {
    const ControllerGates g = gates();
    if (!g.coreAuxOn || !g.qmpDpOn) return false;

    // Power up QMP DP PHY AUX & PLL blocks without disturbing DP_COM USB3 peer state.
    const uint64_t dpPhyBase = pianousbhost::kQmp + kQmpDpPhy;
    const uint32_t pdAux = kPdPwrdn | kPdPsr | kPdAux | kPdPll | kPdClamp;
    hal_.store(dpPhyBase + kDpPhyPdCtl, pdAux);
    hal_.delayUs(20);

    // Pulse AUX soft reset, enable HPD & AUX controller, clear stale AUX interrupt bits.
    const uint32_t auxCtrl = hal_.rd(kDpAux + kAuxCtrl);
    hal_.store(kDpAux + kAuxCtrl, auxCtrl | kAuxCtrlReset);
    hal_.delayUs(10);
    hal_.store(kDpAux + kAuxCtrl, (auxCtrl & ~kAuxCtrlReset) | kAuxCtrlEnable);
    hal_.store(kDpAux + kAuxHpdCtrl, 1u);
    hal_.store(kDpAux + kAuxTimeoutCount, 0xffffu);
    hal_.store(kDpAux + kAuxLimits, 0xffffu);
    hal_.store(kDpAhb + kAhbIntrStatus, kAhbIntrAuxAllMask);
    auxEnabled_ = true;
    return true;
  }

  DpAuxStatus auxRead(uint32_t addr, uint8_t *buf, size_t len)
  {
    return auxTransfer(true, false, false, addr, buf, len);
  }

  DpAuxStatus auxWrite(uint32_t addr, const uint8_t *buf, size_t len)
  {
    return auxTransfer(true, true, false, addr, const_cast<uint8_t *>(buf), len);
  }

  bool i2cReadChunk(uint8_t i2cAddr7, uint8_t regOffset, uint8_t *buf, size_t len)
  {
    if (!buf || !len || len > 16u) return false;
    uint8_t off = regOffset;
    if (auxTransfer(false, true, true, i2cAddr7, &off, 1u) != DpAuxStatus::Ack) return false;
    return auxTransfer(false, false, false, i2cAddr7, buf, len) == DpAuxStatus::Ack;
  }

  bool i2cWriteChunk(uint8_t i2cAddr7, uint8_t regOffset, const uint8_t *buf, size_t len)
  {
    if (!buf || !len || len > 15u) return false;
    uint8_t pkt[16]{};
    pkt[0] = regOffset;
    for (size_t i = 0; i < len; ++i) pkt[1u + i] = buf[i];
    return auxTransfer(false, true, false, i2cAddr7, pkt, 1u + len) == DpAuxStatus::Ack;
  }

  // E-DDC multi-block I2C-over-AUX EDID chunk reader (segment 0x30 for blocks >= 2, DDC 0x50).
  DpAuxStatus readEdid(size_t linearOffset, uint8_t *bytes, size_t size)
  {
    if (!bytes || !size || size > 16u) return DpAuxStatus::IoError;
    const uint8_t segment = static_cast<uint8_t>(linearOffset / 256u);
    const uint8_t subOffset = static_cast<uint8_t>(linearOffset & 0xffu);
    if (segment > 0u) {
      uint8_t seg = segment;
      const DpAuxStatus segSt = auxTransfer(false, true, true, 0x30u, &seg, 1u);
      if (segSt != DpAuxStatus::Ack) return segSt;
    }
    uint8_t off = subOffset;
    const DpAuxStatus offSt = auxTransfer(false, true, true, 0x50u, &off, 1u);
    if (offSt != DpAuxStatus::Ack) return offSt;
    const bool keepMot = ((linearOffset + size) & 0x7fu) != 0u;
    return auxTransfer(false, false, keepMot, 0x50u, bytes, size);
  }

  branch::BranchAuxOps branchAuxOps()
  {
    branch::BranchAuxOps ops{};
    ops.ctx = this;
    ops.auxRead = [](void *c, uint32_t addr, uint8_t *b, size_t n) {
      return static_cast<DpControllerAdapter *>(c)->auxRead(addr, b, n) == DpAuxStatus::Ack;
    };
    ops.i2cRead = [](void *c, uint8_t i2cAddr, uint8_t reg, uint8_t *b, size_t n) {
      auto *self = static_cast<DpControllerAdapter *>(c);
      size_t done = 0;
      while (done < n) {
        const size_t chunk = (n - done) > 16u ? 16u : (n - done);
        if (!self->i2cReadChunk(i2cAddr, static_cast<uint8_t>(reg + done), b + done, chunk)) return false;
        done += chunk;
      }
      return true;
    };
    ops.i2cWrite = [](void *c, uint8_t i2cAddr, uint8_t reg, const uint8_t *b, size_t n) {
      return static_cast<DpControllerAdapter *>(c)->i2cWriteChunk(i2cAddr, reg, b, n);
    };
    ops.delayUs = [](void *c, uint32_t us) {
      static_cast<DpControllerAdapter *>(c)->delayUs(us);
    };
    return ops;
  }

  // Level 3 QMP DP PHY lane/rate/swing configuration (respecting live QMP DP_COM Pin D USB3 state).
  bool setPhy(uint32_t rateKhz, unsigned lanes, unsigned swing, unsigned preemphasis)
  {
    if (!validDpLink({rateKhz, lanes}) || rateKhz > kPianoDpMaxRateKhz ||
        swing > 3u || preemphasis > 3u - swing)
      return false;
    const ControllerGates g = gates();
    if (!g.linkOn || !g.qmpDpOn) return false;

    const uint64_t dpPhyBase = pianousbhost::kQmp + kQmpDpPhy;
    const uint64_t serdesBase = pianousbhost::kQmp + kQmpDpSerdes;
    const uint64_t txABase = pianousbhost::kQmp + kQmpDpTxA;
    const uint64_t txBBase = pianousbhost::kQmp + kQmpDpTxB;

    const uint32_t laneBits = (lanes <= 2u) ? kPdLane01 : (kPdLane01 | kPdLane23);
    hal_.store(dpPhyBase + kDpPhyPdCtl, kPdPwrdn | kPdPsr | kPdAux | kPdPll | kPdClamp | laneBits);
    const uint32_t vcoDiv = (rateKhz == kDpHbr2Khz) ? 2u : 1u;
    hal_.store(dpPhyBase + kDpPhyVcoDiv, vcoDiv);
    hal_.store(dpPhyBase + kDpPhyCfg, 0x01u);
    hal_.store(dpPhyBase + kDpPhyCfg1, 0x0eu);

    // Program normalized drive codes into TXA/TXB DRV_LVL (+0x14) & EMP_POST1 (+0x0c) and link levels.
    const uint32_t drvCode = 0x10u + swing * 0x08u;
    const uint32_t empCode = 0x20u + preemphasis * 0x05u;
    hal_.store(txABase + 0x14u, drvCode);
    hal_.store(txABase + 0x0cu, empCode);
    if (lanes > 2u) {
      hal_.store(txBBase + 0x14u, drvCode);
      hal_.store(txBBase + 0x0cu, empCode);
    }

    bool pllReady = false;
    for (unsigned i = 0; i < kPhyLockPollIterations; ++i) {
      const uint32_t cReady = hal_.rd(serdesBase + kSerdesCReadyStatus);
      const uint32_t cmn = hal_.rd(serdesBase + kSerdesCmnStatus);
      const uint32_t phySt = hal_.rd(dpPhyBase + kDpPhyStatus);
      if ((cReady & kCReady) && ((cmn & (kCmnFreqDone | kCmnPllLocked)) == (kCmnFreqDone | kCmnPllLocked)) &&
          ((phySt & (kPhyTsyncDone | kPhyReady)) == (kPhyTsyncDone | kPhyReady))) {
        pllReady = true;
        break;
      }
      hal_.delayUs(10);
    }
    if (!pllReady) return false;

    const uint32_t cfgWord = ((lanes - 1u) << 4) | (enhancedFraming_ ? kConfigEnhancedFraming : 0u);
    hal_.store(kDpLink + kLinkConfigCtrl, cfgWord);
    hal_.store(kDpLink + kLinkLaneMap, 0xe4u);
    hal_.store(kDpLink + kLinkLevels, (swing & 0x3u) | ((preemphasis & 0x3u) << 3));
    hal_.store(kDpLink + kLinkMainlinkCtrl, kMainlinkEnable);
    return true;
  }

  void setEnhancedFraming(bool en) { enhancedFraming_ = en; }

  void setPattern(DpTrainingPattern pattern)
  {
    if (!gates().linkOn) return;
    uint32_t st = 0u;
    switch (pattern) {
    case DpTrainingPattern::Tps1:     st = kStateCtrlTps1; break;
    case DpTrainingPattern::Tps2:     st = kStateCtrlTps2; break;
    case DpTrainingPattern::Tps3:     st = kStateCtrlTps3; break;
    case DpTrainingPattern::Tps4:     st = kStateCtrlTps4; break;
    case DpTrainingPattern::Disabled: st = 0u; break;
    }
    hal_.store(kDpLink + kLinkStateCtrl, st);
  }

  // Level 4 Mainlink + P0 stream timing bring-up.
  bool startStreamWithPolicy(DpLink link,
                             const DpExternalTiming &ext,
                             DpPixelFormat fmt,
                             uint8_t tuValidSymbols)
  {
    const ControllerGates g = gates();
    if (!g.streamOn) return false;

    const uint32_t hTotal = ext.horizontal.total;
    const uint32_t vTotal = ext.vertical.total;
    const uint32_t hActive = ext.horizontal.active;
    const uint32_t vActive = ext.vertical.active;
    const uint32_t hSyncW = ext.horizontal.syncWidth;
    const uint32_t hStart = ext.horizontal.syncWidth + ext.horizontal.backPorch;
    if (!hActive || !vActive || hTotal <= hActive || vTotal <= vActive || !tuValidSymbols) return false;

    // MISC0: bit 0 async=0, bits [2:1] color format, bits [7:5] 8bpc=001 (0x20); MISC1 bit 6 in bits [15:8] for Y420.
    uint32_t misc = 0x20u;
    if (fmt == DpPixelFormat::Ycbcr420) {
      misc |= (1u << 14); // MISC1 bit 6 VSC/YCbCr420 indicator
    }

    const uint32_t cfgWord = ((link.lanes - 1u) << 4) | (enhancedFraming_ ? kConfigEnhancedFraming : 0u);
    hal_.store(kDpLink + kLinkConfigCtrl, cfgWord);
    hal_.store(kDpLink + kLinkTotalHorVer, (hTotal & 0xffffu) | ((vTotal & 0xffffu) << 16));
    hal_.store(kDpLink + kLinkActiveHorVer, (hActive & 0xffffu) | ((vActive & 0xffffu) << 16));
    hal_.store(kDpLink + kLinkMisc, misc);
    hal_.store(kDpLink + kLinkTu, (uint32_t(kDpTuSize) << 16) | (tuValidSymbols & 0x7fu));

    const uint32_t pol = (ext.horizontal.positiveSync ? 0u : (1u << 0)) |
                         (ext.vertical.positiveSync ? 0u : (1u << 1));
    hal_.store(kDpP0 + kP0IntfConfig, pol);
    hal_.store(kDpP0 + kP0HsyncCtl, ((hSyncW & 0xffffu) << 16) | (hTotal & 0xffffu));
    hal_.store(kDpP0 + kP0VsyncPeriodF0, vTotal * hTotal);
    hal_.store(kDpP0 + kP0DisplayHctl, (((hStart + hActive - 1u) & 0xffffu) << 16) | (hStart & 0xffffu));
    hal_.store(kDpP0 + kP0TimingEngineEn, 1u);

    hal_.store(kDpLink + kLinkMainlinkCtrl, kMainlinkEnable);
    bool ready = false;
    for (unsigned i = 0; i < kMainlinkPollIterations; ++i) {
      if (hal_.rd(kDpLink + kLinkMainlinkReady) & 1u) {
        ready = true;
        break;
      }
      hal_.delayUs(10);
    }
    if (!ready) {
      hal_.store(kDpP0 + kP0TimingEngineEn, 0u);
      return false;
    }
    hal_.store(kDpLink + kLinkStateCtrl, kStateCtrlSendVideo);
    streamActive_ = true;
    return true;
  }

  void applyAudioSequence(const audio::AudioProgramSequence &seq)
  {
    if (!gates().linkOn) return;
    for (size_t i = 0; i < seq.count; ++i) {
      const auto &w = seq.writes[i];
      hal_.store(kDpLink + w.offset, w.value);
    }
  }

  void teardown()
  {
    const ControllerGates g = gates();
    if (streamActive_ && g.linkOn) {
      hal_.store(kDpLink + kLinkStateCtrl, kStateCtrlPushIdle);
      hal_.delayUs(20);
    }
    if (g.streamOn) {
      hal_.store(kDpP0 + kP0TimingEngineEn, 0u);
    }
    if (g.linkOn) {
      hal_.store(kDpLink + kLinkStateCtrl, 0u);
      hal_.store(kDpLink + kLinkMainlinkCtrl, 0u);
    }
    if (auxEnabled_ && g.coreAuxOn) {
      hal_.store(kDpAux + kAuxCtrl, 0u);
    }
    if (auxEnabled_ && g.qmpDpOn) {
      hal_.store(pianousbhost::kQmp + kQmpDpPhy + kDpPhyPdCtl, kPdPoweredOff);
    }
    streamActive_ = false;
    auxEnabled_ = false;
  }

 private:
  DpAuxStatus auxTransfer(bool isNative, bool isWrite, bool mot, uint32_t addr, uint8_t *buf, size_t len)
  {
    if (!buf || len == 0 || len > 16u || addr > 0xfffffu) return DpAuxStatus::IoError;
    if (!gates().coreAuxOn) return DpAuxStatus::IoError;

    const uint8_t cmdNibble = static_cast<uint8_t>(
        (isNative ? 0x8u : 0x0u) | (isWrite ? 0x0u : 0x1u) | (!isNative && mot ? 0x4u : 0x0u));
    uint8_t hdr[4] = {
        static_cast<uint8_t>((cmdNibble << 4) | ((addr >> 16) & 0x0fu)),
        static_cast<uint8_t>((addr >> 8) & 0xffu),
        static_cast<uint8_t>(addr & 0xffu),
        static_cast<uint8_t>(len - 1u),
    };

    hal_.store(kDpAhb + kAhbIntrStatus, kAhbIntrAuxAllMask);
    for (unsigned i = 0; i < 4u; ++i) {
      const uint32_t w = (uint32_t(hdr[i]) << 8) | (i == 0u ? kAuxDataIndexWrite : 0u);
      hal_.store(kDpAux + kAuxDataReg, w);
    }
    if (isWrite) {
      for (size_t i = 0; i < len; ++i) {
        hal_.store(kDpAux + kAuxDataReg, uint32_t(buf[i]) << 8);
      }
    }

    const uint32_t totalBytes = uint32_t(4u + (isWrite ? len : 0u));
    const uint32_t trans = kAuxTransGo | (isNative ? 0u : kAuxTransI2c) | ((totalBytes - 1u) & 0x1fu);
    hal_.store(kDpAux + kAuxTransCtrl, trans);

    uint32_t intr = 0u;
    for (unsigned poll = 0; poll < kAuxPollIterations; ++poll) {
      intr = hal_.rd(kDpAhb + kAhbIntrStatus);
      if (intr & kAhbIntrAuxAllMask) break;
      hal_.delayUs(10);
    }
    hal_.store(kDpAux + kAhbIntrStatus - (kDpAux - kDpAhb), intr & kAhbIntrAuxAllMask);
    hal_.store(kDpAux + kAuxTransCtrl, 0u);

    if (intr & kAhbIntrTimeout) return DpAuxStatus::Timeout;
    if (intr & (kAhbIntrNackDefer | kAhbIntrI2cDefer)) {
      const uint32_t auxSt = hal_.rd(kDpAux + kAuxStatus);
      return (auxSt & 0x2u) ? DpAuxStatus::Defer : DpAuxStatus::Nack;
    }
    if (intr & (kAhbIntrI2cNack | kAhbIntrWrongAddr)) return DpAuxStatus::Nack;
    if (intr & kAhbIntrWrongDataCnt) return DpAuxStatus::ShortTransfer;
    if (!(intr & kAhbIntrAuxI2cDone)) return DpAuxStatus::Timeout;

    if (!isWrite) {
      // Prime read index at byte 0 (reply status byte), then read len payload bytes.
      hal_.store(kDpAux + kAuxDataReg, kAuxDataIndexWrite | kAuxDataRead);
      (void)hal_.rd(kDpAux + kAuxDataReg);
      for (size_t i = 0; i < len; ++i) {
        buf[i] = static_cast<uint8_t>((hal_.rd(kDpAux + kAuxDataReg) >> 8) & 0xffu);
      }
    }
    return DpAuxStatus::Ack;
  }

  Hal &hal_;
  bool auxEnabled_ = false;
  bool streamActive_ = false;
  bool enhancedFraming_ = true;
};

// Full Level 2-4 SST External Display Session state (heap/member-resident so stack frames stay < 512 B).
template <typename Hal>
class DpControllerSession {
 public:
  explicit DpControllerSession(Hal &hal) : adapter_(hal) {}

  SessionStage stage() const { return stage_; }
  DpLink activeLink() const { return link_; }
  DpPixelFormat activeFormat() const { return format_; }
  const DpExternalModes &modes() const { return modes_; }
  const edid_quirks::ModeDecision &decision() const { return decision_; }
  const branch::BranchCaps &branchCaps() const { return branch_; }
  const edid_quirks::CtaEdidCaps &ctaCaps() const { return cta_; }
  bool audioEnabled() const { return audioActive_; }
  uint8_t requiredDpuPipes() const { return stage_ == SessionStage::Streaming ? decision_.pipesNeeded : 0u; }

  // Execute Level 2 (AUX/DPCD/Branch/EDID), Level 3 (Link Training + Policy Mode Selection),
  // and Level 4 (Stream Timing + Optional Audio SDP) up to maxLevel (2, 3, or 4).
  SessionStage plug(unsigned pinLanes, unsigned maxLevel, bool allowY420, bool enableAudio)
  {
    unplug();
    if (!validDpLaneCount(pinLanes) || maxLevel < 2u) {
      return stage_ = SessionStage::Parked;
    }
    if (!adapter_.enableAux()) {
      return stage_ = SessionStage::GateBlocked;
    }

    // Level 2a: Read DPCD receiver capabilities + probe DP++/LSPCON/Active HDMI branch.
    DpAuxStatus auxSt = DpAuxStatus::Ack;
    if (!dp_train_detail::readReceiverCaps(adapter_, rxCaps_, auxSt)) {
      adapter_.teardown();
      return stage_ = SessionStage::TrainFailed;
    }
    uint8_t rawDpcd8[8]{};
    if (adapter_.auxRead(0x000u, rawDpcd8, sizeof rawDpcd8) != DpAuxStatus::Ack) {
      adapter_.teardown();
      return stage_ = SessionStage::TrainFailed;
    }
    auto bOps = adapter_.branchAuxOps();
    branch_ = {};
    (void)branch::probeBranchDevice(bOps, rawDpcd8[5], rawDpcd8[7], rxCaps_.revision, branch_);

    // Level 2b: Read multi-block EDID over I2C-over-AUX 0x50 and parse CTA-861 extension quirks.
    size_t edidLen = kEdidBlockBytes;
    for (size_t offset = 0; offset < edidLen; offset += kDpEdidAuxChunk) {
      bool ok = false;
      for (unsigned attempt = 1u; attempt <= kDpEdidAuxAttempts; ++attempt) {
        const DpAuxStatus reply = adapter_.readEdid(offset, edidBytes_ + offset, kDpEdidAuxChunk);
        if (reply == DpAuxStatus::Ack) {
          ok = true;
          break;
        }
        if (reply != DpAuxStatus::Defer && reply != DpAuxStatus::Timeout) break;
        adapter_.delayUs(kDpEdidAuxRetryDelayUs);
      }
      if (!ok) {
        adapter_.teardown();
        return stage_ = SessionStage::EdidFailed;
      }
      if (offset + kDpEdidAuxChunk == kEdidBlockBytes) {
        if (!edid_detail::edidHeaderOk(edidBytes_) || !edid_detail::edidChecksumOk(edidBytes_) ||
            edidBytes_[126] >= kEdidMaxBlocks) {
          adapter_.teardown();
          return stage_ = SessionStage::EdidFailed;
        }
        edidLen = (size_t(edidBytes_[126]) + 1u) * kEdidBlockBytes;
      }
    }
    if (parseEdid(edidBytes_, edidLen, edid_) != EdidStatus::Ok) {
      adapter_.teardown();
      return stage_ = SessionStage::EdidFailed;
    }
    cta_ = {};
    (void)edid_quirks::parseCtaEdidBlocks(edidBytes_, edidLen, cta_);
    stage_ = SessionStage::AuxReady;
    if (maxLevel == 2u) return stage_;

    // Level 3: Train DP link within HBR2 / pinLanes budget and select optimal policy-ranked mode.
    adapter_.setEnhancedFraming(rxCaps_.enhancedFraming);
    const DpTrainResult tr = dp_train_detail::trainWithCaps(adapter_, pinLanes, rxCaps_);
    if (tr.status != DpTrainStatus::Trained) {
      adapter_.teardown();
      return stage_ = SessionStage::TrainFailed;
    }
    link_ = tr.link;
    modes_ = buildDpExternalModesWithPolicy(edid_, cta_, branch_, link_, allowY420, format_, decision_);
    if (!modes_.count || !decision_.accepted) {
      adapter_.teardown();
      return stage_ = SessionStage::NoAdmittedMode;
    }
    if (maxLevel == 3u) return stage_;

    // Level 4: Program DP Link + P0 stream timing and optional Audio SDP sequence.
    if (!adapter_.startStreamWithPolicy(link_, modes_.modes[0], format_, decision_.tuValidSymbols)) {
      adapter_.teardown();
      return stage_ = SessionStage::StreamFailed;
    }
    if (enableAudio && cta_.basicAudio) {
      const audio::AudioFormatConfig cfg{48000u, 2u, 16u, 0x00u, false};
      audio::AudioProgramSequence seq{};
      if (audio::buildAudioEnableSequence(link_.rateKhz, cfg, true, true, seq)) {
        adapter_.applyAudioSequence(seq);
        audioActive_ = true;
      }
    }
    return stage_ = SessionStage::Streaming;
  }

  // Handle short-pulse IRQ_HPD (500-1000 us): re-verify DPCD 0x200..0x207 and retrain only if link lock dropped.
  SessionStage irqHpd(unsigned pinLanes, bool allowY420, bool enableAudio)
  {
    if (stage_ != SessionStage::Streaming) return stage_;
    uint8_t irqBytes[kDpHpdIrqBytes]{};
    if (adapter_.auxRead(kDpSinkCount, irqBytes, sizeof irqBytes) != DpAuxStatus::Ack) {
      return plug(pinLanes, 4u, allowY420, enableAudio);
    }
    DpHpdIrq irq{};
    if (!parseDpHpdIrq(irqBytes, sizeof irqBytes, rxCaps_.revision, link_.lanes, irq)) {
      return plug(pinLanes, 4u, allowY420, enableAudio);
    }
    if (rxCaps_.hasSinkCount() && irq.sinkCount == 0u) {
      unplug();
      return stage_;
    }
    if (irq.linkHealthy && !irq.downstreamChanged) {
      return stage_;
    }
    return plug(pinLanes, 4u, allowY420, enableAudio);
  }

  void unplug()
  {
    if (audioActive_) {
      audio::AudioProgramSequence td{};
      audio::buildAudioTeardownSequence(td);
      adapter_.applyAudioSequence(td);
      audioActive_ = false;
    }
    if (stage_ != SessionStage::Parked && stage_ != SessionStage::GateBlocked) {
      adapter_.teardown();
    }
    link_ = {};
    format_ = DpPixelFormat::Rgb8;
    modes_ = {};
    decision_ = {};
    branch_ = {};
    cta_ = {};
    rxCaps_ = {};
    edid_ = {};
    stage_ = SessionStage::Parked;
  }

 private:
  DpControllerAdapter<Hal> adapter_;
  SessionStage stage_ = SessionStage::Parked;
  DpLink link_{};
  DpPixelFormat format_ = DpPixelFormat::Rgb8;
  DpReceiverCaps rxCaps_{};
  branch::BranchCaps branch_{};
  edid_quirks::CtaEdidCaps cta_{};
  EdidInfo edid_{};
  DpExternalModes modes_{};
  edid_quirks::ModeDecision decision_{};
  uint8_t edidBytes_[kEdidMaxBytes]{};
  bool audioActive_ = false;
};

} // namespace pianodp::controller
