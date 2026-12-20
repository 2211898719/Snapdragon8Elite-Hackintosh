// SPDX-License-Identifier: BSD-2-Clause-Patent
// C++17 ASan+UBSan host test suite for r9.9 Track B1 (Dynamic Refresh 120 / 60 Hz):
// exercises the patched GopRefresh.h, PianoDpu/DpuSliceArgs.h, and PianoDpu/DpuModeSwitch.h
// directly from an applied patch tree — no duplicated constants or reimplementation.

#include "GopRefresh.h"
#include "DpuModeSwitch.h"
#include "DpuSliceArgs.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace {

int gChecks = 0;
int gFailures = 0;

#define CHECK(cond)                                                              \
  do {                                                                           \
    ++gChecks;                                                                   \
    if (!(cond)) {                                                               \
      ++gFailures;                                                               \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
    }                                                                            \
  } while (0)

using namespace pianodpu;
using namespace pianodpu::modes;

struct FakeDpuIo {
  std::map<uint64_t, uint32_t> regs;
  std::vector<uint64_t> dcsWrites;
  bool forceUnderrunOn60 = false;
  uint64_t nowNs = 1000000000ull;
  uint64_t phaseNs = 3000000ull;
  uint32_t frame0 = 10;
  uint32_t frame1 = 10;
  uint32_t pendingUnderrun = 0;

  void seed(unsigned hz, bool progFetchOn, refresh::Db db) {
    regs.clear();
    dcsWrites.clear();
    const auto &mode = *modeByHz(hz);
    const Geometry g{true, "ok", 16, 32, 427, 2, 104, kPanelHeight, 0, 32, 459, progFetchOn ? 24u : 0u, 0u};
    const LinkWords w = plan(g, mode);
    const auto dbw = refresh::dbWords(db);

    regs[kGcc + kGccDispAhb] = 1u << 0;
    regs[kDispCc + kCcMdssGdsc] = 1u << 31;
    regs[kDispCc + kCcAhb] = 1u << 0;
    regs[kDispCc + kCcNonGdscAhb] = 1u << 0;
    regs[kDispCc + kCcMdp] = 1u << 0;
    regs[kDispCc + kCcPclk0] = 1u << 0;
    regs[kDispCc + kCcPclk1] = 1u << 0;
    regs[kDispCc + kCcByte0] = 1u << 0;
    regs[kDispCc + kCcByte1] = 1u << 0;
    regs[kDispCc + kCcMdpRcg] = 0;

    regs[ctlReg(0, kCtlTop)] = 0x100u;
    regs[ctlReg(0, kCtlIntfActive)] = kIntfFlushDsi;
    regs[ctlReg(0, kCtlIntfMaster)] = 2u;
    regs[ctlReg(0, kCtlLayerActive)] = 3u;
    regs[ctlReg(0, kCtlFlush)] = 0u;
    regs[kMdp + kTopIntrStatus] = 0u;

    for (unsigned l = 0; l < 2; ++l) {
      const unsigned i = l + 1;
      regs[intfReg(i, kIntfEn)] = 1u;
      regs[intfReg(i, kIntfStatus)] = kIntfStatusOn;
      regs[intfReg(i, kIntfConfig)] = progFetchOn ? 0x80800000u : 0x00800000u;
      regs[intfReg(i, kIntfHsyncCtl)] = w.hsyncCtl;
      regs[intfReg(i, kIntfVsyncPeriod)] = w.period;
      regs[intfReg(i, kIntfVsyncWidth)] = w.vsyncWidth;
      regs[intfReg(i, kIntfDispVStart)] = w.dispVStart;
      regs[intfReg(i, kIntfDispVEnd)] = w.dispVEnd;
      regs[intfReg(i, kIntfDispHctl)] = w.dispHctl;
      regs[intfReg(i, kIntfProgFetch)] = w.progFetch;
      regs[intfReg(i, kIntfHsyncSkew)] = 0u;
      regs[intfReg(i, kIntfCountEn)] = kCountersOn;

      regs[dsiReg(l, kDsiCtrl)] = panel::kCtrlEnable | panel::kCtrlVideo;
      regs[dsiReg(l, kDsiTrigCtrl)] = panel::kTrigDmaSw;
      regs[dsiReg(l, kDsiTpgCtrl)] = 0u;
      regs[dsiReg(l, kDsiStatus0)] = 0u;
      regs[dsiReg(l, kDsiTotal)] = w.dsiTotal;
      regs[dsiReg(l, kDsiActiveH)] = w.dsiActiveH;
      regs[dsiReg(l, kDsiActiveV)] = w.dsiActiveV;
      regs[dsiReg(l, dbw.mode)] = 0u;
      regs[dsiReg(l, dbw.flush)] = 0u;
    }
  }

  unsigned activeVtotal() const { return regs.at(intfReg(1, kIntfVsyncPeriod)) / 576u; }
  uint64_t frameNs() const { return (uint64_t(regs.at(intfReg(1, kIntfVsyncPeriod))) * 1000000000ull) / kPixelClockHz; }

  void advanceNs(uint64_t dtNs) {
    nowNs += dtNs;
    const uint64_t fns = frameNs();
    phaseNs += dtNs;
    if (phaseNs >= fns) {
      const uint32_t df = static_cast<uint32_t>(phaseNs / fns);
      phaseNs %= fns;
      frame0 += df;
      frame1 += df;
    }
  }

  uint32_t rd(uint64_t pa) {
    if (pa == intfReg(1, kIntfLineCount) || pa == intfReg(2, kIntfLineCount))
      return static_cast<uint32_t>((phaseNs * activeVtotal()) / frameNs());
    if (pa == intfReg(1, kIntfFrameCount)) return frame0;
    if (pa == intfReg(2, kIntfFrameCount)) return frame1;
    const auto it = regs.find(pa);
    return it == regs.end() ? 0u : it->second;
  }

  bool wr(uint64_t pa, uint32_t v) {
    if (pa == dsiReg(0, panel::kDsiTpgFifo) || pa == dsiReg(1, panel::kDsiTpgFifo))
      dcsWrites.push_back(pa);
    if (pa == kMdp + kTopIntrClear) {
      pendingUnderrun &= ~v;
      regs[kMdp + kTopIntrStatus] = pendingUnderrun;
      return true;
    }
    regs[pa] = v;
    if (pa == ctlReg(0, kCtlFlush) && (v & kFlushIntf)) {
      regs[pa] = 0;  // latched immediately
      if (forceUnderrunOn60 && regs[intfReg(1, kIntfVsyncPeriod)] == 576u * 4620u)
        pendingUnderrun |= kUnderrunBits;
    }
    return true;
  }

  uint32_t modeUnderruns() const { return pendingUnderrun; }
  bool clearModeUnderruns() {
    pendingUnderrun = 0;
    regs[kMdp + kTopIntrStatus] = 0;
    return true;
  }
  bool voteModeBandwidth(const Mode &) { return true; }
  void delayUs(uint32_t us) { advanceNs(uint64_t(us) * 1000ull); }
  void sleepMs(uint32_t ms) { advanceNs(uint64_t(ms) * 1000000ull); }
  uint64_t pollDeadline(uint32_t us) const { return nowNs / 1000ull + us; }
  void pollWait(uint64_t deadline, bool) {
    const uint64_t curUs = nowNs / 1000ull;
    if (deadline > curUs) advanceNs((deadline - curUs) * 1000ull);
  }
  uint64_t nowUs() const { return nowNs / 1000ull; }
  uintptr_t irqOff() const { return 1; }
  void irqRestore(uintptr_t) const {}
};

void testGopRefreshHelpers() {
  auto toAbs = [](uint64_t ns) { return (ns * 24ull) / 1000ull; };
  uint64_t words[goprefresh::kWords] = {};

  CHECK(goprefresh::rangeAttributes(120, 60, toAbs, words));
  CHECK(words[goprefresh::kMinFixed] == 0x02222222ull);  // 1/120 s
  CHECK(words[goprefresh::kMinAbs] == 199999ull);
  CHECK(words[goprefresh::kMaxFixed] == 0x04444444ull);  // 1/60 s
  CHECK(words[goprefresh::kMaxAbs] == 399999ull);
  CHECK(words[goprefresh::kStepFixed] == 0ull);
  CHECK(words[goprefresh::kStepAbs] == 0ull);
  CHECK(std::fabs(double(words[goprefresh::kMinFixed]) / 4294967296.0 - 1.0 / 120.0) < 1e-9);
  CHECK(std::fabs(double(words[goprefresh::kMaxFixed]) / 4294967296.0 - 1.0 / 60.0) < 1e-9);
  CHECK(!goprefresh::rangeAttributes(60, 120, toAbs, words));
  CHECK(!goprefresh::rangeAttributes(241, 60, toAbs, words));
  CHECK(!goprefresh::rangeAttributes(120, 29, toAbs, words));

  CHECK(goprefresh::dynamicModeAllowed(true, 120));
  CHECK(goprefresh::dynamicModeAllowed(true, 60));
  CHECK(!goprefresh::dynamicModeAllowed(true, 144));
  CHECK(!goprefresh::dynamicModeAllowed(true, 90));
  CHECK(!goprefresh::dynamicModeAllowed(true, 0));
  CHECK(!goprefresh::dynamicModeAllowed(false, 120));

  uint32_t out[2] = {};
  CHECK(goprefresh::buildDiscreteModes(true, 120, out) == 2 && out[0] == 120 && out[1] == 60);
  CHECK(goprefresh::buildDiscreteModes(true, 60, out) == 2 && out[0] == 60 && out[1] == 120);
  CHECK(goprefresh::buildDiscreteModes(true, 144, out) == 1 && out[0] == 144);
  CHECK(goprefresh::buildDiscreteModes(false, 120, out) == 1 && out[0] == 120);
  CHECK(goprefresh::timingIdForHz(out, 1, 1000, 120) == 1000);
  CHECK(goprefresh::timingIdForHz(out, 1, 1000, 60) == 0);

  uint32_t dyn[2] = {};
  const unsigned cnt = goprefresh::buildDiscreteModes(true, 120, dyn);
  CHECK(cnt == 2);
  CHECK(goprefresh::timingIdForHz(dyn, cnt, 1000, 120) == 1000);
  CHECK(goprefresh::timingIdForHz(dyn, cnt, 1000, 60) == 1001);
  CHECK(goprefresh::timingIdForHz(dyn, cnt, 1000, 90) == 0);

  CHECK(!goprefresh::staleVblPending(0, 5000));
  CHECK(goprefresh::staleVblPending(9000, 5000));
  CHECK(!goprefresh::staleVblPending(5000, 5000));
  CHECK(!goprefresh::staleVblPending(4000, 5000));
}

void testSliceArgsGating() {
  auto eval = [](uint32_t modeArg, uint32_t dynArg, uint32_t refreshDb = 1) {
    auto rdNum = [&](const char *name, void *buf, unsigned len) -> bool {
      uint32_t val = 0;
      if (std::strcmp(name, "piano-dpu") == 0) val = 2;
      else if (std::strcmp(name, "piano-dpu-modes") == 0) val = modeArg;
      else if (std::strcmp(name, "piano-dpu-refresh-db") == 0) val = refreshDb;
      else if (std::strcmp(name, "native-gop-display-dyn-refresh") == 0) val = dynArg;
      else return false;
      std::memcpy(buf, &val, len);
      return true;
    };
    auto rdStr = [&](const char *, char *, unsigned) -> bool { return false; };
    return slices::readStartupArgs(rdNum, rdStr);
  };

  const auto off = eval(120, 0);
  CHECK(off.modesEnabled() && !off.dynRefresh);
  CHECK(off.modeAllowed(120) && !off.modeAllowed(60) && !off.modeAllowed(90) && !off.modeAllowed(144));

  const auto dyn120 = eval(120, 1);
  CHECK(dyn120.modesEnabled() && dyn120.dynRefresh);
  CHECK(dyn120.modeAllowed(120) && dyn120.modeAllowed(60));
  CHECK(!dyn120.modeAllowed(90) && !dyn120.modeAllowed(144) && !dyn120.modeAllowed(0));

  const auto highLocked = eval(144, 1);
  CHECK(highLocked.modesEnabled() && !highLocked.dynRefresh);
  CHECK(highLocked.modeAllowed(144) && !highLocked.modeAllowed(120) && !highLocked.modeAllowed(60));
}

void testModeSwitch120To60AndBack() {
  FakeDpuIo io;
  io.seed(120, true, refresh::Db::sunuefi);  // INTF_CONFIG = 0x80800000 (live tablet state)

  const Options dynOpts{.db = refresh::Db::sunuefi, .boe = true, .hwGatedAhb = false,
                        .panelUnavailable = false, .fixedHz = 120, .dynamic120_60 = true};
  unsigned invalidations = 0, replays = 0;
  auto inv = [&] { ++invalidations; };
  auto rep = [&] { ++replays; };

  // 1. Fixed mode rejects 60 Hz when dynamic120_60 == false.
  const Options fixedOpts{.fixedHz = 120};
  const auto rReject = switchTo(io, 60, fixedOpts, inv, rep);
  CHECK(rReject.why != nullptr && !rReject.timingTouched && invalidations == 0);

  // 2. Dynamic mode rejects 90 Hz and 144 Hz (Clock/DCS audit: non-VFP-only).
  const auto r90 = switchTo(io, 90, dynOpts, inv, rep);
  const auto r144 = switchTo(io, 144, dynOpts, inv, rep);
  CHECK(r90.why != nullptr && !r90.timingTouched);
  CHECK(r144.why != nullptr && !r144.timingTouched);

  // 3. 120 -> 60 Hz online switch: zero DCS commands, INTF_PROG_FETCH_START updated on both INTFs.
  const uint32_t expectedFetch120 = (2310u - 24u) * 576u + 1u;
  const uint32_t expectedFetch60 = (4620u - 24u) * 576u + 1u;
  CHECK(io.rd(intfReg(1, kIntfProgFetch)) == expectedFetch120);
  const auto r60 = switchTo(io, 60, dynOpts, inv, rep);
  CHECK(r60.why == nullptr && r60.timingTouched && !r60.reverted);
  CHECK(invalidations == 1 && replays == 1);
  CHECK(io.dcsWrites.empty());
  CHECK(io.rd(intfReg(1, kIntfVsyncPeriod)) == 576u * 4620u);
  CHECK(io.rd(intfReg(2, kIntfVsyncPeriod)) == 576u * 4620u);
  CHECK(io.rd(intfReg(1, kIntfProgFetch)) == expectedFetch60);
  CHECK(io.rd(intfReg(2, kIntfProgFetch)) == expectedFetch60);
  CHECK(io.rd(dsiReg(0, kDsiTotal)) == ((4619u << 16) | 575u));
  CHECK(io.rd(dsiReg(1, kDsiTotal)) == ((4619u << 16) | 575u));
  CHECK((io.rd(intfReg(1, kIntfConfig)) & kIntfConfigProgFetchEn) != 0);

  // 4. 60 -> 120 Hz online switch back: zero DCS commands, restores 2310 + progFetch120.
  const auto r120 = switchTo(io, 120, dynOpts, inv, rep);
  CHECK(r120.why == nullptr && r120.timingTouched && !r120.reverted);
  CHECK(invalidations == 2 && replays == 2);
  CHECK(io.dcsWrites.empty());
  CHECK(io.rd(intfReg(1, kIntfVsyncPeriod)) == 576u * 2310u);
  CHECK(io.rd(intfReg(2, kIntfVsyncPeriod)) == 576u * 2310u);
  CHECK(io.rd(intfReg(1, kIntfProgFetch)) == expectedFetch120);
  CHECK(io.rd(intfReg(2, kIntfProgFetch)) == expectedFetch120);

  // 5. Underrun during 120 -> 60 Hz automatically rolls back to 120 Hz cleanly.
  io.forceUnderrunOn60 = true;
  const auto rFail = switchTo(io, 60, dynOpts, inv, rep);
  CHECK(rFail.why != nullptr && rFail.reverted && rFail.restoreWhy == nullptr);
  CHECK(rFail.from == 120u && rFail.underruns != 0u);
  CHECK(io.rd(intfReg(1, kIntfVsyncPeriod)) == 576u * 2310u);
  CHECK(io.rd(intfReg(2, kIntfVsyncPeriod)) == 576u * 2310u);
  CHECK(io.rd(intfReg(1, kIntfProgFetch)) == expectedFetch120);
  CHECK(invalidations == 3 && replays == 3);
}

}  // namespace

int main() {
  testGopRefreshHelpers();
  testSliceArgsGating();
  testModeSwitch120To60AndBack();
  std::printf("test_dyn_refresh_host: %s (%d checks, %d failures)\n",
              gFailures ? "FAIL" : "ALL PASS", gChecks, gFailures);
  return gFailures ? 1 : 0;
}
