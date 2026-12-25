// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdio>
#include <map>
#include "ControllerLoan.h"
#include "UsbcDrSwapBroker.h"
#include "XhciHost.h"

int main()
{
  using namespace pianousbhost;
  // 1. Attach-scoped loan (budgetMs = 0, test = false): no timeout expiry.
  {
    ControllerLoan l;
    if (!l.begin(1000, 0, false) || l.deadline != 0 || l.diagnostic) return 1;
    l.started();
    if (l.end(10000000ull, true, true, true, false) != LoanEnd::none) return 2;
    if (l.end(10000000ull, false, true, true, false) != LoanEnd::relay) return 3;
    if (l.end(10000000ull, true, false, true, false) != LoanEnd::unplug) return 4;
    if (l.end(10000000ull, true, true, false, false) != LoanEnd::role) return 5;
    if (l.end(10000000ull, true, true, true, false, true) != LoanEnd::failure) return 6;
    if (!l.returning()) return 7;
    l.returned(true, true, true);
    if (!l.latched || l.phase != LoanPhase::device) return 8;
    l.disconnected();
    if (l.latched || !l.canBegin()) return 9;
  }

  // 2. Diagnostic loan: must have non-zero bounded budget <= 3600 s.
  {
    ControllerLoan d;
    if (d.begin(1000, 0, true)) return 10;
    if (!d.begin(1000, 60000, true) || d.deadline != 61000 || !d.diagnostic) return 11;
    d.started();
    if (d.end(2000, true, false, false, false) != LoanEnd::none) return 12;
    if (d.end(3000, true, false, false, true) != LoanEnd::none || !d.sawDevice) return 13;
    if (d.end(4000, true, false, false, false) != LoanEnd::unplug) return 14;
    if (d.end(61000, true, false, false, true) != LoanEnd::timeout) return 15;
  }

  // 3. Explicit bounded loan budgetMs > 0, test = false.
  {
    ControllerLoan t;
    if (!t.begin(1000, 240000, false) || t.deadline != 241000) return 16;
    t.started();
    if (t.end(240999, true, true, true, false) != LoanEnd::none) return 17;
    if (t.end(241000, true, true, true, false) != LoanEnd::timeout) return 18;
  }

  // 4. UsbcDrSwapBroker C1 dead-man & SET_UOR emission.
  {
    pianousbc::UsbcDrSwapBroker b(100);
    pianousbc::DrSwapInputs in{};
    in.nowMs = 1000;
    in.ucsiReady = true;
    in.bootStrict = true;
    in.bootHost = true;
    in.bootDrSwap = true;
    in.plan.epoch = 1;
    in.plan.generation = 1;
    in.plan.valid = 1;
    in.plan.connected = 1;
    in.plan.power = 2;   // sink
    in.plan.partner = 1; // DFP
    in.plan.data = 2;    // UFP mismatch
    auto cmd1 = b.step(in);
    if (cmd1.emit || b.state() != pianousbc::DrSwapState::Armed) return 19;
    in.nowMs = 1100;
    auto cmd2 = b.step(in);
    if (!cmd2.emit || b.state() != pianousbc::DrSwapState::InFlight) return 20;
    // Dead-man expiry cancels immediately.
    in.nowMs = 1200;
    in.policy.expired = 1;
    auto cmd3 = b.step(in);
    if (!cmd3.cancel || b.state() != pianousbc::DrSwapState::Off ||
        b.reason() != pianousbc::DrSwapReason::PolicyExpired)
      return 21;
  }

  // 5. Pin D concurrent QMP USB3 + live DP2 bring-up in qmpSwitchOrientation (zero DP_COM_SW_RESET / zero BCR pulse).
  {
    struct FakeQmpHal {
      std::map<uint64_t, uint32_t> regs;
      unsigned bcrWrites = 0;
      unsigned dpComSwResets = 0;
      unsigned dpResetAsserts = 0;
      uint32_t rd(uint64_t pa) const {
        auto it = regs.find(pa);
        return it == regs.end() ? 0u : it->second;
      }
      void wr(uint64_t pa, uint32_t v) {
        if (pa == pianohw::kGcc + kGccUsb3PhyPrimBcr ||
            pa == pianohw::kGcc + kGccUsb3DpPhyPrimBcr)
          ++bcrWrites;
        if (pa == kQmp + kDpComSwReset && (v & 1u))
          ++dpComSwResets;
        if (pa == kQmp + kDpComResetOvrd && (v & 0x3u))
          ++dpResetAsserts;
        regs[pa] = v;
        if (pa == kQmp + kPcs + kPcsStart && (v & 3u) == 3u)
          regs[kQmp + kPcs + kPcsStatus1] = 0u; // PCS READY
      }
      void delayUs(uint32_t) {}
      void sleepMs(uint32_t) {}
      bool glueClocked() const { return true; }
    };

    FakeQmpHal hal;
    // Live DP2 in reverse (CC2) orientation: PHY_MODE=0x2 (DP), TYPEC=0x3 (MUX|VAL), DP reset clear (0x0c = USB3 held).
    hal.regs[kQmp + kDpComPhyMode] = kPhyModeDp;
    hal.regs[kQmp + kDpComTypec] = kTypecPortSelectMux | kTypecPortSelectVal;
    hal.regs[kQmp + kDpComPowerDown] = 1u;
    hal.regs[kQmp + kDpComResetOvrd] = 0x0cu;
    hal.regs[kQmp + kPcs + kPcsStatus1] = kPcsPhyStatus; // USB3 PCS dark initially
    hal.regs[pianohw::kQscratch + pianohw::kQsGeneralCfg] =
        pianohw::kQsPipeUtmiClkSel | pianohw::kQsPipe3PhystatusSw;

    QmpUsb3Snapshot snap;
    snap.valid = true;
    snap.nonZero = 1;
    snap.serdes[0] = 0x5au;

    // 5a. Pin C/E (allowPinD = false) refuses to touch QMP when DP is active.
    const QmpOrientResult rSkip = qmpSwitchOrientation(hal, true, &snap, true, false);
    if (rSkip.ok || !rSkip.skippedDp) return 22;

    // 5b. Pin D (allowPinD = true) with mismatched orientation (normal vs live reverse DP2) refuses cleanly.
    const QmpOrientResult rConflict = qmpSwitchOrientation(hal, false, &snap, true, true);
    if (rConflict.ok || !rConflict.skippedDp) return 23;

    // 5c. Pin D (allowPinD = true) with matching reverse orientation upgrades 0x2 -> 0x3 and brings up USB3 PCS
    //     with ZERO GCC BCR pulses, ZERO DP_COM_SW_RESET pulses, and ZERO DP reset [1:0] assertions!
    const QmpOrientResult rPinD = qmpSwitchOrientation(hal, true, &snap, true, true);
    if (!rPinD.ok || !rPinD.pinDPreserved || !rPinD.restoredSnap) return 24;
    if (rPinD.afterMode != (kPhyModeUsb3 | kPhyModeDp)) return 25;
    if (hal.bcrWrites != 0 || hal.dpComSwResets != 0 || hal.dpResetAsserts != 0) return 26;
    if ((hal.regs[kQmp + kDpComResetOvrd] & 0x0fu) != 0u) return 27;
  }

  std::printf("PASS: session_lifecycle_host\n");
  return 0;
}
