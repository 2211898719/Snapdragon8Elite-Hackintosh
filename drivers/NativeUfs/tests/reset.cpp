// SPDX-License-Identifier: BSD-2-Clause-Patent
// The clean-room reset (UfsReset.h) and the engine's recovery verdict: the snapshot takes the vendor configuration
// and the three DME phases, the recovery runs HCE 0 -> 1, the link startup, the request list, the NOP and the
// device's init within their bounds, the retries stop at the bound, and a failed recovery fails its held commands
// live when the stream may still move data and dead when the controller is confirmed stopped. Standalone: the
// vendor register 0x284c sits past the device model's register window, so the test supplies its own registers.
#include "../UfsReset.h"
#include "../UfsAsyncQueue.h"
#include <cassert>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// The reset port: a register map (sparse, so the vendor's 0x284c fits), the recorded operation order, and the
// failure injection the retry-bound tests use.
struct ResetPort {
  std::map<unsigned, uint32_t> regs;
  std::vector<std::string> ops;
  bool failWait = false;
  bool failLink = false;
  bool failNop = false;
  bool failInit = false;
  bool failUnit = false;
  unsigned linkCalls = 0, nopCalls = 0, unitCalls = 0, dmeGets = 0;
  uint32_t read32 (unsigned offset) { auto it = regs.find (offset); return it == regs.end () ? 0 : it->second; }
  void write32 (unsigned offset, uint32_t value)
  {
    regs[offset] = value;
    ops.push_back (offset == 0x34 && !value ? "hce0" : offset == 0x34 ? "hce1" : "w");
  }
  bool waitReg (unsigned, uint32_t, uint32_t, uint32_t) { ops.push_back ("wait"); return !failWait; }
  bool dmeGet (uint32_t, uint32_t, uint32_t *value) { ++dmeGets; *value = 0x2a; return true; }
  bool dmeSet (uint32_t attribute, uint32_t, uint32_t) { ops.push_back ("dme" + std::to_string (attribute)); return true; }
  bool linkStartup () { ++linkCalls; ops.push_back ("link"); return !failLink; }
  bool startQueue () { ops.push_back ("queue"); return true; }
  bool nopOut (uint32_t) { ++nopCalls; ops.push_back ("nop"); return !failNop; }
  bool deviceInit (uint32_t) { ops.push_back ("init"); return !failInit; }
  bool unitReady () { ++unitCalls; ops.push_back ("tur"); return !failUnit; }
  void delayUs (uint32_t) { ops.push_back ("delay"); }
  void sleepMs (uint32_t) { ops.push_back ("sleep"); }
  // The index of the first `token`, or the end when it never ran.
  size_t at (const char *token) const
  {
    for (size_t i = 0; i < ops.size (); ++i) if (ops[i] == token) return i;
    return ops.size ();
  }
};

int main ()
{
  // ---- The snapshot: the vendor configuration and the three DME phases, captured while the link is static ----
  {
    ResetPort port;
    for (unsigned i = 0; i < ufs_reset::kVendorRegCount; ++i) port.regs[ufs_reset::kVendorRegs[i]] = 0xa0000000u + i;
    const ufs_reset::Snapshot snap = ufs_reset::take (port);
    assert (snap.valid);
    for (unsigned i = 0; i < ufs_reset::kVendorRegCount; ++i) assert (snap.vendor[i] == 0xa0000000u + i);
    assert (port.dmeGets == 3);                                   // phase 0 lane FSM, phase 1 lane FSM, phase 2 power mode
    assert (snap.phase0[0].valid && snap.phase0[0].attribute == ufs_reset::kDmeTxLaneFsm);
    assert (snap.phase1[0].valid && snap.phase1[0].attribute == ufs_reset::kDmeTxLaneFsm);
    assert (snap.phase2[0].valid && snap.phase2[0].attribute == ufs_reset::kCapturePowerMode);
  }

  // ---- A healthy recovery runs the whole chain in order and succeeds --------------------------------------
  {
    ResetPort port;
    for (unsigned i = 0; i < ufs_reset::kVendorRegCount; ++i) port.regs[ufs_reset::kVendorRegs[i]] = 0x11;
    const ufs_reset::Snapshot snap = ufs_reset::take (port);
    port.ops.clear ();
    assert (ufs_reset::recover (port, snap));
    // HCE 0 before HCE 1; the lane state back before the link; the link before the request list; the NOP before
    // the init queries; the init before the unit ready.
    assert (port.at ("hce0") < port.at ("hce1"));
    assert (port.at ("dme65") < port.at ("link"));               // phase 0 (the lane FSM, attribute 0x41) before the link
    assert (port.at ("link") < port.at ("queue"));
    assert (port.at ("nop") < port.at ("init"));
    assert (port.at ("init") < port.at ("tur"));
    assert (port.linkCalls == 1 && port.nopCalls == 1 && port.unitCalls == 1);
    // The vendor configuration is written back around the link startup (twice: before and after).
    unsigned vendorWrites = 0;
    for (const std::string &op : port.ops) if (op == "w") ++vendorWrites;
    assert (vendorWrites == 2 * ufs_reset::kVendorRegCount);
  }

  // ---- The retries stop at their bounds --------------------------------------------------------------------
  {
    // The link never comes up: kLinkStartups tries per host reset, kHostResets host resets in all.
    ResetPort port;
    for (unsigned i = 0; i < ufs_reset::kVendorRegCount; ++i) port.regs[ufs_reset::kVendorRegs[i]] = 0x11;
    const ufs_reset::Snapshot snap = ufs_reset::take (port);
    port.failLink = true;
    assert (!ufs_reset::recover (port, snap));
    assert (port.linkCalls == ufs_reset::kLinkStartups * ufs_reset::kHostResets);
    // The host controller reset never takes: no link startup is ever reached.
    ResetPort port2;
    for (unsigned i = 0; i < ufs_reset::kVendorRegCount; ++i) port2.regs[ufs_reset::kVendorRegs[i]] = 0x11;
    const ufs_reset::Snapshot snap2 = ufs_reset::take (port2);
    port2.failWait = true;
    assert (!ufs_reset::recover (port2, snap2));
    assert (port2.linkCalls == 0);
  }

  // ---- The engine's recovery verdict: live when the stream may move, dead when it is confirmed stopped ------
  {
    struct EngMmio {
      uint32_t regs[64] = {};
      uint32_t read32 (unsigned offset) { return regs[offset / 4]; }
      void write32 (unsigned offset, uint32_t value)
      {
        if (offset == 0x20) regs[0x20 / 4] &= ~value;
        else regs[offset / 4] = value;
      }
    };
    struct EngPort {
      bool locked = false;
      std::vector<int> wakeLive;
      void lockIrq () { locked = true; }
      void unlockIrq () { locked = false; }
      uint64_t now () { return 1000; }
      uint32_t readOcs (unsigned) { return 0; }
      void wakeDirect (unsigned, int, uint32_t, bool live) { wakeLive.push_back (live ? 1 : 0); }
      void scheduleDelivery (unsigned) {}
      void armTimeout (uint64_t) {}
      void cancelTimeout () {}
      void lockTimeout () {}
      void unlockTimeout () {}
      void scheduleRecovery () {}
      void prepareRequeue (unsigned) {}
    };
    static EngMmio engMmio;
    static EngPort engPort;
    static UfsSdbQueue<EngMmio> engQueue (engMmio);
    static UfsAsyncEngine<UfsSdbQueue<EngMmio>, EngPort> engine (engQueue, engPort);

    // A fatal status takes the command back; a recovery that could not stop the DMA fails it live (its pages stay
    // with it), and one that confirmed the controller stopped fails it dead.
    engine.reset (32);
    engPort.wakeLive.clear ();
    assert (engine.submitDirect (0, 0, 2000));                   // the port's clock reads 1000
    engMmio.regs[0x20 / 4] |= kUfsIrqFatal;
    assert (engine.handleInterrupt () == 0 && engine.isRecovering ());
    assert (engine.finishRecovery (false, true) == 0);            // dmaStopped: the stream is fenced
    assert (engPort.wakeLive.size () == 1 && engPort.wakeLive[0] == 0);   // live false: no stray DMA
    // The same, with the controller merely erroring (not confirmed stopped): the command stays live.
    engine.reset (32);
    engPort.wakeLive.clear ();
    assert (engine.submitDirect (0, 0, 2000));
    engMmio.regs[0x20 / 4] |= kUfsIrqFatal;
    assert (engine.handleInterrupt () == 0 && engine.isRecovering ());
    assert (engine.finishRecovery (false, false) == 0);           // not stopped: the pages stay with the command
    assert (engPort.wakeLive.size () == 1 && engPort.wakeLive[0] == 1);   // live true
  }

  return 0;
}
