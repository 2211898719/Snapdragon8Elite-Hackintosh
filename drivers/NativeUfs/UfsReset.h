// SPDX-License-Identifier: BSD-2-Clause-Patent
// The controller reset and re-establishment sequence, written from the JEDEC UFSHCI v3.0/v4.0 register model
// (the host controller reset HCE 0 then 1; the UIC DME commands including DME_LINKSTARTUP; NOP OUT; TEST UNIT
// READY) and the SM8750's public UFS vendor register offsets. Nothing else is referenced: the sequence runs on
// the same operations the bring-up already uses in this driver (the request list start, the NOP OUT, the
// device's queries), so the reset re-establishes exactly what the bring-up established. The boot firmware's
// QMP PHY table is the firmware's: it is neither captured nor rewritten.
//
// Port (the driver's reset port and the host test's model implement it; every operation is one the bring-up
// already has):
//   uint32_t read32 (unsigned offset);               // controller register, ordered
//   void write32 (unsigned offset, uint32_t value);  // controller register, ordered
//   bool waitReg (unsigned offset, uint32_t mask, uint32_t value, uint32_t timeoutMs);   // bounded wait
//   bool dmeGet (uint32_t attribute, uint32_t selector, uint32_t *value);   // UIC DME_GET
//   bool dmeSet (uint32_t attribute, uint32_t selector, uint32_t value);    // UIC DME_SET
//   bool linkStartup ();                            // UIC DME_LINKSTARTUP (0x16)
//   bool startQueue ();                             // the request list back (RootQueue.h's hostStartQueue)
//   bool nopOut (uint32_t timeoutUs);               // NOP OUT (RootCommands.h's hostNop's command)
//   bool deviceInit (uint32_t timeoutMs);           // the device's init queries (RootDevice.h's reads)
//   bool unitReady ();                             // TEST UNIT READY; false while a Unit Attention stands
//   void delayUs (uint32_t us); void sleepMs (uint32_t ms);
#pragma once
#include <stdint.h>

namespace ufs_reset {

// The controller's vendor configuration the reset clears: read once while the link is static (AHIT reads 0),
// written back around the link startup. SM8750 UFS controller offsets (public).
enum : unsigned {
  kVendorRegCount = 9,
};
static constexpr uint32_t kVendorRegs[kVendorRegCount] = { 0xc0, 0xc4, 0xd0, 0xd8, 0xdc, 0xe0, 0xf8, 0xfc, 0x284c };

// The bounded budgets of the sequence.
static constexpr unsigned kHostResets = 5;
static constexpr unsigned kLinkStartups = 3;
static constexpr unsigned kNops = 10;
static constexpr uint32_t kNopTimeoutUs = 50000;
static constexpr uint32_t kDeviceInitMs = 1500;
static constexpr uint32_t kHceStopMs = 10;
static constexpr uint32_t kHceStartDelayUs = 100;
static constexpr uint32_t kHceStartMs = 1000;
static constexpr unsigned kUnitAttentions = 3;

enum : uint32_t {
  kDmeTxLaneFsm = 0x41U,            // TX lane FSM state — the attribute the bring-up's link check reads
  kCapturePowerMode = 0xffffffffU,   // the power-mode capture slot: the port answers it with the device's
                                     // current power mode (the value the bring-up's state line reads)
};

// One DME capture, replayed with DME_SET when the link comes back.
struct DmeCapture {
  uint32_t attribute = 0;
  uint32_t selector = 0;
  uint32_t value = 0;
  bool valid = false;
};

// The link's static state, captured while AHIT reads 0 (nothing in flight, auto-hibernate off — the caller's
// moment, before the runtime timer starts): the vendor configuration above, and the three phases' UniPro DME
// attributes — phase 0 before DME_LINKSTARTUP (the lane state the link ran with), phase 1 after the link is up
// (the operational state the startup established), phase 2 the device's power mode. A capture the device
// refuses stays invalid and is not replayed.
struct Snapshot {
  uint32_t vendor[kVendorRegCount] = {};
  DmeCapture phase0[1] = {};
  DmeCapture phase1[1] = {};
  DmeCapture phase2[1] = {};
  bool valid = false;
};

// Capture the static state. The vendor registers are always read; each DME capture is marked valid only when
// the device answers it.
template <class Port>
static inline Snapshot take (Port &port)
{
  Snapshot snap;
  for (unsigned i = 0; i < kVendorRegCount; ++i) snap.vendor[i] = port.read32 (kVendorRegs[i]);
  uint32_t value = 0;
  if (port.dmeGet (kDmeTxLaneFsm, 0, &value)) { snap.phase0[0].attribute = kDmeTxLaneFsm; snap.phase0[0].value = value; snap.phase0[0].valid = true; }
  if (port.dmeGet (kDmeTxLaneFsm, 0, &value)) { snap.phase1[0].attribute = kDmeTxLaneFsm; snap.phase1[0].value = value; snap.phase1[0].valid = true; }
  if (port.dmeGet (kCapturePowerMode, 0, &value)) { snap.phase2[0].attribute = kCapturePowerMode; snap.phase2[0].value = value; snap.phase2[0].valid = true; }
  snap.valid = true;
  return snap;
}

// Replay one phase's valid captures with DME_SET, in order. False when the device refuses one.
template <class Port>
static inline bool replay (Port &port, const DmeCapture *phase, unsigned count)
{
  for (unsigned i = 0; i < count; ++i) {
    if (!phase[i].valid) continue;
    if (!port.dmeSet (phase[i].attribute, phase[i].selector, phase[i].value)) return false;
  }
  return true;
}

template <class Port>
static inline void writeVendor (Port &port, const Snapshot &snap)
{
  for (unsigned i = 0; i < kVendorRegCount; ++i) port.write32 (kVendorRegs[i], snap.vendor[i]);
}

// The reset, per the spec's host controller reset and the driver's own link path: HCE 0 and wait the clear, a
// short quiesce, HCE 1 and wait the set; the phase-0 state back (vendor, then DME); DME_LINKSTARTUP (bounded);
// the phase-1 and phase-2 state back (DME, then vendor); the request list; NOP OUT (bounded); the device's init
// queries and TEST UNIT READY clearing the Unit Attention (bounded). The whole chain is tried up to kHostResets
// times; false when every try failed.
template <class Port>
static inline bool recover (Port &port, const Snapshot &snap)
{
  if (!snap.valid) return false;
  for (unsigned attempt = 0; attempt < kHostResets; ++attempt) {
    port.write32 (0x34, 0);                                  // HCE: stop
    if (!port.waitReg (0x34, 1, 0, kHceStopMs)) continue;
    port.delayUs (kHceStartDelayUs);
    port.write32 (0x34, 1);                                  // HCE: start
    if (!port.waitReg (0x34, 1, 1, kHceStartMs)) continue;
    writeVendor (port, snap);
    if (!replay (port, snap.phase0, 1)) continue;
    bool linked = false;
    for (unsigned i = 0; i < kLinkStartups; ++i)
      if (port.linkStartup ()) { linked = true; break; }
    if (!linked) continue;
    if (!replay (port, snap.phase1, 1) || !replay (port, snap.phase2, 1)) continue;
    writeVendor (port, snap);
    if (!port.startQueue ()) continue;
    bool nop = false;
    for (unsigned i = 0; i < kNops; ++i)
      if (port.nopOut (kNopTimeoutUs)) { nop = true; break; }
    if (!nop) continue;
    if (!port.deviceInit (kDeviceInitMs)) continue;
    bool ready = false;
    for (unsigned i = 0; i < kUnitAttentions; ++i)
      if (port.unitReady ()) { ready = true; break; }
    if (!ready) continue;
    return true;
  }
  return false;
}

}  // namespace ufs_reset
