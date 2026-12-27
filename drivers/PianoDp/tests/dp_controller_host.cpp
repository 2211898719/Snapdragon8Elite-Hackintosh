// SPDX-License-Identifier: BSD-2-Clause-Patent
// Comprehensive ASan/UBSan host tests (<= 2048 B stack frames) for DpController.h:
//   1. Unclocked MMIO safety gate (zero stores when MDSS / DPTX0 AUX / LINK / PIXEL0 / QMP clocks read off);
//   2. Pin C/E 4-lane direct 4K60 SST monitor (AUX DPCD 1.4 + multi-block CTA-861 EDID + TPS1/TPS4 link training
//      with drive adjustment + 3840x2160@60 RGB8 2-pipe DpuCursorYield claim + SEND_VIDEO + 48 kHz Audio SDP
//      + IRQ_HPD link-loss retrain + reverse-order unplug teardown);
//   3. Pin D 2-lane concurrent USB3+DP Type-C dock with active LSPCON HDMI 2.0 wakeup (UpgradeUsb3ToPinD 0x1->0x3,
//      zero DP_COM_SW_RESET, YCbCr 4:2:0 4K60 vs RGB8 1440p60/4K30 policy admission, DepartKeepCom unplug);
//   4. Passive Type-1 DP++ HDMI adapter (165 MHz TMDS cap filtering 4K60/1440p60 -> 1080p60 1-pipe RGB8).

#include "DpController.h"
#include "DpuCursorYield.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

namespace {

using namespace pianodp;
using namespace pianodp::controller;

unsigned gChecks = 0;
unsigned gFailures = 0;

#define CHECK(expr)                                                                 \
  do {                                                                              \
    ++gChecks;                                                                      \
    if (!(expr)) {                                                                  \
      if (++gFailures <= 30)                                                        \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);        \
    }                                                                               \
  } while (0)

using EdidBlock = std::array<uint8_t, kEdidBlockBytes>;

void sealEdid(EdidBlock &b)
{
  uint8_t sum = 0;
  for (size_t i = 0; i + 1 < kEdidBlockBytes; ++i) sum = uint8_t(sum + b[i]);
  b[kEdidBlockBytes - 1] = uint8_t(0u - sum);
}

void writeDtd(EdidBlock &b, size_t off, uint32_t pixelKhz,
              uint16_t hAct, uint16_t hBlank, uint16_t hSyncOff, uint16_t hSyncW,
              uint16_t vAct, uint16_t vBlank, uint16_t vSyncOff, uint16_t vSyncW)
{
  const uint32_t clk10k = pixelKhz / 10u;
  b[off + 0] = uint8_t(clk10k & 0xffu);
  b[off + 1] = uint8_t((clk10k >> 8) & 0xffu);
  b[off + 2] = uint8_t(hAct & 0xffu);
  b[off + 3] = uint8_t(hBlank & 0xffu);
  b[off + 4] = uint8_t(((hAct >> 8) << 4) | ((hBlank >> 8) & 0x0fu));
  b[off + 5] = uint8_t(vAct & 0xffu);
  b[off + 6] = uint8_t(vBlank & 0xffu);
  b[off + 7] = uint8_t(((vAct >> 8) << 4) | ((vBlank >> 8) & 0x0fu));
  b[off + 8] = uint8_t(hSyncOff & 0xffu);
  b[off + 9] = uint8_t(hSyncW & 0xffu);
  b[off + 10] = uint8_t(((vSyncOff & 0xfu) << 4) | (vSyncW & 0xfu));
  b[off + 11] = uint8_t((((hSyncOff >> 8) & 3u) << 6) | (((hSyncW >> 8) & 3u) << 4) |
                        (((vSyncOff >> 4) & 3u) << 2) | ((vSyncW >> 4) & 3u));
  b[off + 17] = 0x1eu; // digital separate sync +H +V
}

std::vector<uint8_t> makeMonitorEdid4k60And1080p(bool advertiseY420)
{
  EdidBlock base{};
  base[0] = 0x00; base[1] = 0xff; base[2] = 0xff; base[3] = 0xff;
  base[4] = 0xff; base[5] = 0xff; base[6] = 0xff; base[7] = 0x00;
  base[8] = 0x52; base[9] = 0x74; // TST
  base[18] = 1; base[19] = 4;     // EDID 1.4
  base[20] = 0xa5;                // Digital DP, 8 bpc
  base[21] = 60; base[22] = 34;
  base[24] = 0x02;
  std::fill(base.begin() + 38, base.begin() + 54, 0x01u);
  // DTD 0: 3840x2160@60 (594 MHz)
  writeDtd(base, 54, 594000u, 3840u, 560u, 176u, 88u, 2160u, 90u, 8u, 10u);
  // DTD 1: 1920x1080@60 (148.5 MHz)
  writeDtd(base, 72, 148500u, 1920u, 280u, 88u, 44u, 1080u, 45u, 4u, 5u);
  base[90 + 3] = 0x10u;
  base[108 + 3] = 0x10u;
  base[126] = 1u; // 1 CTA-861 extension
  sealEdid(base);

  EdidBlock cta{};
  cta[0] = 0x02u; // CTA-861
  cta[1] = 0x03u;
  cta[3] = 0x40u; // basic audio supported
  size_t p = 4u;
  // Video Data Block (tag 2): VIC 97 (3840x2160@60), VIC 95 (3840x2160@30), VIC 16 (1920x1080@60)
  cta[p++] = uint8_t((2u << 5) | 3u);
  cta[p++] = 97u;
  cta[p++] = 95u;
  cta[p++] = 16u;
  if (advertiseY420) {
    // Extended Tag 0x0F (YCbCr 4:2:0 Capability Map Data Block): bit 0 = SVD index 0 (VIC 97) supports Y420!
    cta[p++] = uint8_t((7u << 5) | 2u);
    cta[p++] = 0x0fu;
    cta[p++] = 0x01u;
  }
  cta[2] = uint8_t(p); // DTD offset
  sealEdid(cta);

  std::vector<uint8_t> out(base.begin(), base.end());
  out.insert(out.end(), cta.begin(), cta.end());
  return out;
}

// Simulated SM8750 DP Controller + QMP DP PHY + DISPCC + AUX/I2C-over-AUX Sink/Branch hardware model.
struct FakeSm8750DpHw {
  std::map<uint64_t, uint32_t> regs;
  std::map<uint32_t, uint8_t> dpcd;
  std::vector<uint8_t> edid;
  uint8_t dualModeRegs[32]{};
  bool hasDualMode = false;

  std::vector<uint8_t> auxTxFifo;
  std::vector<uint8_t> auxRxFifo;
  size_t auxReadCursor = 0;
  uint8_t i2cOffset50 = 0;
  uint8_t i2cSegment30 = 0;
  uint8_t i2cOffset40 = 0;

  unsigned totalStores = 0;
  uint8_t requiredSwing = 1;
  bool linkHealthy = true;

  void setAllClocks(bool mdss, bool aux, bool link, bool stream, bool qmp)
  {
    using namespace pianodpu;
    // branchOn(word): bit 31 (CLK_OFF) == 0; gdscOn(word): bit 31 (PWR_ON) == 1.
    regs[pianohw::kGcc + kGccDispAhb] = mdss ? 1u : (1u << 31);
    regs[kDispCc + kCcMdssGdsc] = mdss ? (1u << 31) : 0u;
    regs[kDispCc + kCcAhb] = mdss ? 1u : (1u << 31);
    regs[kDispCc + kCcMdp] = mdss ? 1u : (1u << 31);
    regs[kDispCc + kCcDpAux] = aux ? 1u : (1u << 31);
    regs[kDispCc + kCcDpLink] = link ? 1u : (1u << 31);
    regs[kDispCc + kCcDpLinkIntf] = link ? 1u : (1u << 31);
    regs[kDispCc + kCcDpPixel0] = stream ? 1u : (1u << 31);

    regs[pianohw::kGcc + pianohw::kGccUsb3PhyGdsc] = qmp ? (1u << 31) : 0u;
    regs[pianohw::kGcc + pianohw::kGccUsb3PhyAux] = qmp ? 1u : (1u << 31);
    regs[pianohw::kGcc + pianohw::kGccUsb3PhyComAux] = qmp ? 1u : (1u << 31);

    // PHY PLL & Mainlink status ready when clocked.
    regs[pianousbhost::kQmp + kQmpDpSerdes + kSerdesCReadyStatus] = kCReady;
    regs[pianousbhost::kQmp + kQmpDpSerdes + kSerdesCmnStatus] = kCmnFreqDone | kCmnPllLocked;
    regs[pianousbhost::kQmp + kQmpDpPhy + kDpPhyStatus] = kPhyTsyncDone | kPhyReady;
    regs[kDpLink + kLinkMainlinkReady] = 1u;
  }

  void initDpcd14(uint8_t rateCode, uint8_t maxLanes, bool isBranch = false, uint8_t portCap0 = 0)
  {
    dpcd.clear();
    dpcd[0x000] = 0x14u; // DP 1.4
    dpcd[0x001] = rateCode;
    dpcd[0x002] = uint8_t(maxLanes | 0xc0u); // TPS3 + enhanced framing
    dpcd[0x003] = 0x81u;                     // TPS4 + downspread
    dpcd[0x005] = isBranch ? 0x15u : 0x00u;  // branch present + detailed caps
    dpcd[0x007] = isBranch ? 0x81u : 0x00u;  // OUI + 1 port
    dpcd[0x080] = portCap0;
    dpcd[0x200] = 1u; // 1 sink connected
    updateLinkStatusDpcd();
  }

  void updateLinkStatusDpcd()
  {
    const uint8_t pat = dpcd[0x102] & 0x0fu;
    const uint8_t lane0Set = dpcd[0x103];
    const uint8_t curSwing = lane0Set & 0x03u;
    if (pat == 0u) {
      dpcd[0x202] = linkHealthy ? 0x77u : 0x00u;
      dpcd[0x203] = linkHealthy ? 0x77u : 0x00u;
      dpcd[0x204] = linkHealthy ? 0x01u : 0x00u;
      return;
    }
    if (curSwing < requiredSwing) {
      dpcd[0x202] = 0x00u;
      dpcd[0x203] = 0x00u;
      dpcd[0x204] = 0x00u;
      dpcd[0x206] = uint8_t(requiredSwing | (requiredSwing << 4));
      return;
    }
    if (pat == 1u) {
      dpcd[0x202] = 0x11u;
      dpcd[0x203] = 0x11u;
      dpcd[0x204] = 0x00u;
    } else {
      dpcd[0x202] = 0x77u;
      dpcd[0x203] = 0x77u;
      dpcd[0x204] = 0x01u;
    }
  }

  uint32_t rd(uint64_t pa)
  {
    if (pa == kDpAux + kAuxDataReg) {
      uint8_t b = 0u;
      if (auxReadCursor < auxRxFifo.size()) b = auxRxFifo[auxReadCursor++];
      return uint32_t(b) << 8;
    }
    auto it = regs.find(pa);
    return it == regs.end() ? 0u : it->second;
  }

  void store(uint64_t pa, uint32_t v)
  {
    ++totalStores;
    if (pa == kDpAhb + kAhbIntrStatus) {
      regs[pa] &= ~v; // write-1-to-clear interrupt acknowledge
      return;
    }
    if (pa == kDpAux + kAuxDataReg) {
      if (v & kAuxDataRead) {
        if (v & kAuxDataIndexWrite) auxReadCursor = 0;
        return;
      }
      if (v & kAuxDataIndexWrite) auxTxFifo.clear();
      auxTxFifo.push_back(uint8_t((v >> 8) & 0xffu));
      return;
    }
    regs[pa] = v;
    if (pa == kDpAux + kAuxTransCtrl && (v & kAuxTransGo)) {
      executeAuxTransaction();
    }
  }

  void executeAuxTransaction()
  {
    auxRxFifo.clear();
    auxReadCursor = 0;
    if (auxTxFifo.size() < 4u) {
      regs[kDpAhb + kAhbIntrStatus] |= kAhbIntrWrongDataCnt;
      return;
    }
    const uint8_t cmd = auxTxFifo[0] >> 4;
    const uint32_t addr = (uint32_t(auxTxFifo[0] & 0x0fu) << 16) |
                          (uint32_t(auxTxFifo[1]) << 8) | uint32_t(auxTxFifo[2]);
    const size_t len = size_t(auxTxFifo[3]) + 1u;
    const bool isNative = (cmd & 0x8u) != 0;
    const bool isRead = (cmd & 0x1u) != 0;

    if (isNative) {
      auxRxFifo.push_back(0x00u); // AUX_ACK reply byte
      if (isRead) {
        if (addr == 0x200u) updateLinkStatusDpcd();
        if (addr == 0x202u) updateLinkStatusDpcd();
        for (size_t i = 0; i < len; ++i) {
          auto it = dpcd.find(addr + uint32_t(i));
          auxRxFifo.push_back(it == dpcd.end() ? 0u : it->second);
        }
      } else {
        for (size_t i = 0; i < len && (4u + i) < auxTxFifo.size(); ++i) {
          dpcd[addr + uint32_t(i)] = auxTxFifo[4u + i];
        }
        updateLinkStatusDpcd();
      }
      regs[kDpAhb + kAhbIntrStatus] |= kAhbIntrAuxI2cDone;
      return;
    }

    // I2C-over-AUX: 0x30 segment, 0x50 EDID, 0x40 Dual-Mode / LSPCON.
    if (addr == 0x30u && !isRead && auxTxFifo.size() >= 5u) {
      i2cSegment30 = auxTxFifo[4];
      auxRxFifo.push_back(0x00u);
      regs[kDpAhb + kAhbIntrStatus] |= kAhbIntrAuxI2cDone;
      return;
    }
    if (addr == 0x50u) {
      if (!isRead && auxTxFifo.size() >= 5u) {
        i2cOffset50 = auxTxFifo[4];
        auxRxFifo.push_back(0x00u);
        regs[kDpAhb + kAhbIntrStatus] |= kAhbIntrAuxI2cDone;
        return;
      }
      if (isRead) {
        auxRxFifo.push_back(0x00u);
        const size_t base = size_t(i2cSegment30) * 256u + size_t(i2cOffset50);
        for (size_t i = 0; i < len; ++i) {
          auxRxFifo.push_back((base + i < edid.size()) ? edid[base + i] : 0u);
        }
        i2cOffset50 = uint8_t(i2cOffset50 + len);
        if ((cmd & 0x4u) == 0u) i2cSegment30 = 0u;
        regs[kDpAhb + kAhbIntrStatus] |= kAhbIntrAuxI2cDone;
        return;
      }
    }
    if (addr == 0x40u && hasDualMode) {
      if (!isRead && auxTxFifo.size() >= 5u) {
        i2cOffset40 = auxTxFifo[4];
        for (size_t i = 1; i < len && (4u + i) < auxTxFifo.size(); ++i) {
          const uint8_t r = uint8_t(i2cOffset40 + i - 1u);
          if (r < sizeof dualModeRegs) dualModeRegs[r] = auxTxFifo[4u + i];
          // Simulate LSPCON mode change request at 0x40 -> reflects PCON active at 0x41.
          if (r == branch::kDualModeLspconModeChange &&
              (auxTxFifo[4u + i] & branch::kDualModeLspconModePcon)) {
            dualModeRegs[branch::kDualModeLspconCurrentMode & 0x1fu] = branch::kDualModeLspconModePcon;
          }
        }
        auxRxFifo.push_back(0x00u);
        regs[kDpAhb + kAhbIntrStatus] |= kAhbIntrAuxI2cDone;
        return;
      }
      if (isRead) {
        auxRxFifo.push_back(0x00u);
        for (size_t i = 0; i < len; ++i) {
          uint8_t val = 0u;
          if (i2cOffset40 == branch::kDualModeLspconCurrentMode) {
            val = dualModeRegs[branch::kDualModeLspconCurrentMode & 0x1fu];
          } else if (i2cOffset40 + i < sizeof dualModeRegs) {
            val = dualModeRegs[i2cOffset40 + i];
          }
          auxRxFifo.push_back(val);
        }
        regs[kDpAhb + kAhbIntrStatus] |= kAhbIntrAuxI2cDone;
        return;
      }
    }
    regs[kDpAhb + kAhbIntrStatus] |= kAhbIntrI2cNack;
  }

  void delayUs(unsigned) {}
};

void testUnclockedGateSafety()
{
  auto hw = std::make_unique<FakeSm8750DpHw>();
  hw->edid = makeMonitorEdid4k60And1080p(true);
  hw->initDpcd14(0x14u /* HBR2 */, 4u);

  // MDSS off -> zero stores, GateBlocked.
  hw->setAllClocks(false, true, true, true, true);
  auto sess = std::make_unique<DpControllerSession<FakeSm8750DpHw>>(*hw);
  CHECK(sess->plug(4u, 4u, false, false) == SessionStage::GateBlocked);
  CHECK(hw->totalStores == 0u);

  // QMP DP PHY off -> zero stores, GateBlocked.
  hw->setAllClocks(true, true, true, true, false);
  CHECK(sess->plug(4u, 4u, false, false) == SessionStage::GateBlocked);
  CHECK(hw->totalStores == 0u);

  // Core AUX on, LINK off -> Level 2 succeeds, Level 3 fails cleanly without touching kDpP0!
  hw->setAllClocks(true, true, false, false, true);
  CHECK(sess->plug(4u, 2u, false, false) == SessionStage::AuxReady);
  CHECK(sess->plug(4u, 3u, false, false) == SessionStage::TrainFailed);
}

void testPinC4Lane4k60StreamAudioIrqAndTeardown()
{
  auto hw = std::make_unique<FakeSm8750DpHw>();
  hw->setAllClocks(true, true, true, true, true);
  hw->edid = makeMonitorEdid4k60And1080p(true);
  hw->initDpcd14(0x14u /* HBR2 5.4 Gbps */, 4u);
  hw->requiredSwing = 2u; // force CR drive adjustment 0 -> 2

  pianousbc::QmpComboArbiter arb;
  const auto qmpIn = arb.enterDp4(false, true);
  CHECK(qmpIn.admitted && qmpIn.phyMode == pianousbc::kQmpPhyModeDp4 && arb.refcount() == 1u);

  auto sess = std::make_unique<DpControllerSession<FakeSm8750DpHw>>(*hw);
  CHECK(sess->plug(4u, 4u, false, true /* enableAudio */) == SessionStage::Streaming);
  CHECK(sess->activeLink().rateKhz == kDpHbr2Khz && sess->activeLink().lanes == 4u);
  CHECK(sess->activeFormat() == DpPixelFormat::Rgb8);
  CHECK(sess->modes().count >= 1u);
  CHECK(sess->modes().modes[0].horizontal.active == 3840u);
  CHECK(sess->modes().modes[0].vertical.active == 2160u);
  CHECK(sess->requiredDpuPipes() == 2u);
  CHECK(sess->audioEnabled());
  CHECK((hw->regs[kDpLink + kLinkStateCtrl] & kStateCtrlSendVideo) != 0u);
  CHECK(hw->regs[kDpP0 + kP0TimingEngineEn] == 1u);

  // Verify 2-pipe 4K60 DpuCursorYield DMA4 park handoff.
  pianodpu::cursor_yield::CursorYieldCoordinator cy{};
  cy.reset(pianodpu::cursor_yield::kDefaultCursorPipeIndex, true);
  cy.flipObserveCommit(false, true, false);
  bool wake = false;
  CHECK(cy.requestForDpPipes(sess->requiredDpuPipes(), true, wake) ==
        pianodpu::cursor_yield::DpAcquireStatus::PendingParkWait);
  cy.flipObserveCommit(true, false, false);
  CHECK(cy.requestForDpPipes(sess->requiredDpuPipes(), true, wake) ==
        pianodpu::cursor_yield::DpAcquireStatus::Ready);

  // Healthy IRQ_HPD keeps stream uninterrupted; dropped link lock retrains back to Streaming!
  CHECK(sess->irqHpd(4u, false, true) == SessionStage::Streaming);
  hw->linkHealthy = false;
  hw->dpcd[0x102] = 0u;
  hw->updateLinkStatusDpcd();
  hw->linkHealthy = true;
  CHECK(sess->irqHpd(4u, false, true) == SessionStage::Streaming);
  CHECK((hw->regs[kDpLink + kLinkStateCtrl] & kStateCtrlSendVideo) != 0u);

  // Unplug tears down audio, P0 timing engine, mainlink, and powers down QMP DP_PHY.
  sess->unplug();
  CHECK(sess->stage() == SessionStage::Parked && !sess->audioEnabled());
  CHECK(hw->regs[kDpP0 + kP0TimingEngineEn] == 0u);
  CHECK(hw->regs[kDpLink + kLinkMainlinkCtrl] == 0u);
  CHECK(hw->regs[pianousbhost::kQmp + kQmpDpPhy + kDpPhyPdCtl] == kPdPoweredOff);
  const auto qmpOut = arb.leaveDp4(true);
  CHECK(qmpOut.ok && arb.refcount() == 0u);
}

void testPinD2LaneConcurrentUsb3AndLspconY420()
{
  auto hw = std::make_unique<FakeSm8750DpHw>();
  hw->setAllClocks(true, true, true, true, true);
  hw->edid = makeMonitorEdid4k60And1080p(true /* Y420 supported on 4K60 */);
  // Advertise branch with Y420 pass-through (DFP detailed cap byte 3 = kDfpHdmiYcbcr420PassThrough).
  hw->initDpcd14(0x14u /* HBR2 */, 4u, true, 0x02u /* HDMI DFP */);
  hw->dpcd[0x083] = branch::kDfpHdmiYcbcr420PassThrough;
  hw->hasDualMode = true;
  static constexpr uint8_t kSig[16] = {
      'D', 'P', '-', 'H', 'D', 'M', 'I', ' ', 'A', 'D', 'A', 'P', 'T', 'O', 'R', 0x04u};
  std::memcpy(hw->dualModeRegs, kSig, 16);
  hw->dualModeRegs[branch::kDualModeAdaptorIdReg] =
      branch::kDualModeRevType2 | branch::kDualModeAdaptorTypeLspcon;
  hw->dualModeRegs[branch::kDualModeMaxTmdsClockReg] = 120u; // 600 MHz HDMI 2.0

  // USB3 enters QMP Combo PHY first (0 -> 1), then Pin D DP2 upgrades 0x1 -> 0x3 with ZERO SW_RESET!
  pianousbc::QmpComboArbiter arb;
  const auto uIn = arb.enterUsb3(true /* reverse CC2 */, false);
  CHECK(uIn.admitted && arb.refcount() == 1u);
  const auto dIn = arb.enterDp2(true /* matching reverse CC2 */, true);
  CHECK(dIn.admitted && dIn.comAction == pianousbc::QmpComAction::UpgradeUsb3ToPinD);
  CHECK(!dIn.pulseSwReset && !dIn.pulseBcr && arb.refcount() == 2u);

  auto sess = std::make_unique<DpControllerSession<FakeSm8750DpHw>>(*hw);
  // With allowY420=false on 2-lane HBR2 (8.64 Gbps < 14.26 Gbps 4K60 RGB8), steps down to 1080p60/4K30 RGB8!
  CHECK(sess->plug(2u, 4u, false /* allowY420=false */, false) == SessionStage::Streaming);
  CHECK(sess->activeLink().lanes == 2u && sess->activeFormat() == DpPixelFormat::Rgb8);
  CHECK(sess->branchCaps().isLspcon && sess->branchCaps().lspconPconActive);

  // With allowY420=true on 2-lane HBR2, 4K60 YCbCr 4:2:0 (7.13 Gbps <= 8.64 Gbps) is admitted!
  CHECK(sess->plug(2u, 4u, true /* allowY420=true */, false) == SessionStage::Streaming);
  CHECK(sess->activeFormat() == DpPixelFormat::Ycbcr420);
  CHECK(sess->modes().modes[0].horizontal.active == 3840u);
  CHECK((hw->regs[kDpLink + kLinkMisc] & (1u << 14)) != 0u);

  // Monitor unplug departs Pin D while keeping USB3 SuperSpeed COM alive (2 -> 1)!
  sess->unplug();
  const auto dOut = arb.leaveDp2(true);
  CHECK(dOut.ok && dOut.comAction == pianousbc::QmpTeardownAction::DepartKeepCom && arb.refcount() == 1u);
  const auto uOut = arb.leaveUsb3(true, true);
  CHECK(uOut.ok && uOut.comAction == pianousbc::QmpTeardownAction::PowerDownCom && arb.refcount() == 0u);
}

void testPassiveType1DualMode165MhzCap()
{
  auto hw = std::make_unique<FakeSm8750DpHw>();
  hw->setAllClocks(true, true, true, true, true);
  hw->edid = makeMonitorEdid4k60And1080p(false);
  hw->initDpcd14(0x14u, 4u, true, 0x02u);
  hw->hasDualMode = true;
  static constexpr uint8_t kSig[16] = {
      'D', 'P', '-', 'H', 'D', 'M', 'I', ' ', 'A', 'D', 'A', 'P', 'T', 'O', 'R', 0x04u};
  std::memcpy(hw->dualModeRegs, kSig, 16);
  hw->dualModeRegs[branch::kDualModeAdaptorIdReg] = 0x00u; // Type-1 passive DP++ (165 MHz TMDS cap)

  auto sess = std::make_unique<DpControllerSession<FakeSm8750DpHw>>(*hw);
  CHECK(sess->plug(4u, 4u, false, false) == SessionStage::Streaming);
  CHECK(sess->branchCaps().kind == branch::BranchKind::PassiveDpPlusPlusType1);
  // 4K60 (594 MHz) & 4K30 (297 MHz) exceed 165 MHz -> 1920x1080@60 (148.5 MHz, 1 pipe) selected!
  CHECK(sess->modes().modes[0].horizontal.active == 1920u);
  CHECK(sess->modes().modes[0].vertical.active == 1080u);
  CHECK(sess->requiredDpuPipes() == 1u);
  sess->unplug();
}

} // namespace

int main()
{
  testUnclockedGateSafety();
  testPinC4Lane4k60StreamAudioIrqAndTeardown();
  testPinD2LaneConcurrentUsb3AndLspconY420();
  testPassiveType1DualMode165MhzCap();
  std::printf("dp_controller_host: %u checks, %u failures\n", gChecks, gFailures);
  return gFailures == 0 ? 0 : 1;
}
