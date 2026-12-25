// SPDX-License-Identifier: BSD-2-Clause-Patent
// The USB-C relay's kernel glue (UsbcRelay.h; the contract is package/include/PianoUsbcContract.h): the piano_usbc_* functions a client
// kext calls from its threads, and the three hooks PianoPower's own thread calls (step after each pass, receive before PianoMca sees a
// message, pending in its wait). One spin lock guards the core; callbacks run on PianoPower's thread with it dropped, counted in busy
// so a detach can wait them out. Nothing here touches the charger owner or the DSP: requests go out through piano_adsp_send on the
// channel PianoPower passes in.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include "UsbcWake.h"
extern "C" {
#include "PianoAdsp.h"
#include "UsbcRelay.h"
}

SYSCTL_DECL(_machdep);

namespace {
UsbcRelay gRelay;                 // zero: no client (usbc_relay_attach sets what a client needs)
PianoUsbcObservation gObservation;
pianousbc::PolicyStore gPolicyStore;
PianoUsbcPlan gPlan = {PIANO_USBC_PLAN_VERSION, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
struct SharedUorSlot {
  uint32_t nextToken = 1;
  uint32_t activeToken = 0;
  uint32_t activeGen = 0;
  uint64_t cmd = 0;
  uint8_t state = 0;   // 0=idle, 1=queued, 2=inflight, 3=done, 4=cancelled
  uint8_t kick = 0;
  uint32_t doneToken = 0;
  uint32_t doneGen = 0;
  uint32_t doneCci = 0;
  uint16_t doneError = 0;
} gUor;
pianopower::UsbcWakeSlot gWakeSlot;
pianopower::UsbcWakeTracker gWakeTracker;
bool gRelayReadySnapshot = false;
uint32_t gRelayGenSnapshot = 0;
uint32_t gWakeAttachPending = 0;
IOSimpleLock *volatile gLock;
const void *volatile gWake;       // PianoPower's wait event (set by the first step)
thread_t volatile gOwner;         // PianoPower's thread (set by the first step)

uint64_t relayNowMs()
{
  uint64_t abs = 0, ns = 0;
  clock_get_uptime(&abs);
  absolutetime_to_nanoseconds(abs, &ns);
  return ns / 1000000ull;
}

// The lock, made by whoever needs it first (a client may attach before PianoPower's first step).
IOSimpleLock *lock()
{
  IOSimpleLock *l = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);
  if (l) return l;
  IOSimpleLock *fresh = IOSimpleLockAlloc();
  if (!fresh) return nullptr;
  IOSimpleLock *expected = nullptr;
  if (__atomic_compare_exchange_n(&gLock, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return fresh;
  IOSimpleLockFree(fresh);
  return expected;
}

void wakeOwner()
{
  if (const void *w = __atomic_load_n(&gWake, __ATOMIC_ACQUIRE)) thread_wakeup((event_t)w);
}

struct Held {
  IOSimpleLock *l;
  Held() : l(lock()) { if (l) IOSimpleLockLock(l); }
  ~Held() { if (l) IOSimpleLockUnlock(l); }
};
}  // namespace

extern "C" int piano_usbc_attach(const PianoUsbcClient *client, void *context)
{
  int r;
  {
    Held h;
    if (!h.l) return -2;
    r = usbc_relay_attach(&gRelay, client, context);
  }
  if (!r) wakeOwner();   // a ready owner tells the client at its next step
  return r;
}

extern "C" void piano_usbc_detach(void)
{
  {
    Held h;
    if (!h.l || !gRelay.attached) return;
    gRelay.closing = 1;   // no new callback starts
  }
  // A callback in progress returns first, unless this is that callback (PianoPower's thread).
  if (current_thread() != __atomic_load_n(&gOwner, __ATOMIC_ACQUIRE))
    for (;;) {
      uint32_t busy;
      {
        Held h;
        busy = gRelay.busy;
      }
      if (!busy) break;
      IOSleep(1);
    }
  Held h;
  usbc_relay_detach(&gRelay);
}

extern "C" int piano_usbc_send(const void *data, uint32_t length)
{
  int r;
  {
    Held h;
    if (!h.l) return -4;
    r = usbc_relay_queue(&gRelay, static_cast<const uint8_t *>(data), length);
  }
  if (!r) wakeOwner();
  return r;
}

extern "C" void piano_usbc_status(PianoUsbcStatus *out)
{
  if (!out) return;
  Held h;
  usbc_relay_status(&gRelay, out);
}

extern "C" void piano_usbc_observation(PianoUsbcObservation *out)
{
  if (!out) return;
  Held h;
  if (h.l) *out = gObservation;
  else memset(out, 0, sizeof *out);
}

extern "C" int piano_usbc_wake_attach(void (*wake)(void *context), void *context)
{
  const int r = gWakeSlot.attach(wake, context);
  if (r == 0) {
    __atomic_store_n(&gWakeAttachPending, 1u, __ATOMIC_RELEASE);
    wakeOwner();
  }
  return r;
}

extern "C" void piano_usbc_relay_observe(const PianoUsbcObservation *snapshot)
{
  bool notify = false;
  if (snapshot) {
    Held h;
    if (h.l) {
      gObservation = *snapshot;
      const pianopower::UsbcWakeKey key = pianopower::makeUsbcWakeKey(
          gObservation, gRelayReadySnapshot, gRelayGenSnapshot);
      const bool changed = gWakeTracker.observe(key);
      const bool attachNotify = __atomic_exchange_n(&gWakeAttachPending, 0u, __ATOMIC_ACQ_REL) != 0;
      notify = changed || (attachNotify && (key.ready || key.valid || key.relayReady));
    }
  }
  if (notify) gWakeSlot.notify();   // called with no relay lock held
}

// ---------------------------------------------------------------------------------------------------- PianoPower's hooks
extern "C" void piano_usbc_relay_step(PianoAdspChannel *channel, int ready, uint32_t generation, const void *wake)
{
  __atomic_store_n(&gWake, wake, __ATOMIC_RELEASE);
  __atomic_store_n(&gOwner, current_thread(), __ATOMIC_RELEASE);
  PianoUsbcClient client = {};
  void *context = nullptr;
  bool tell = false;
  bool notifyWake = false;
  uint32_t told = 0;
  {
    Held h;
    if (!h.l) return;
    gRelay.kick = 0;
    if (usbc_relay_link(&gRelay, ready, generation)) {
      tell = true;
      client = gRelay.client;
      context = gRelay.context;
      told = gRelay.generation;
      gRelay.busy++;
    }
    gRelayReadySnapshot = gRelay.ready != 0;
    gRelayGenSnapshot = gRelay.generation;
    const pianopower::UsbcWakeKey key = pianopower::makeUsbcWakeKey(
        gObservation, gRelayReadySnapshot, gRelayGenSnapshot);
    const bool wakeChanged = gWakeTracker.observe(key);
    const bool attachNotify = __atomic_exchange_n(&gWakeAttachPending, 0u, __ATOMIC_ACQ_REL) != 0;
    notifyWake = wakeChanged || (attachNotify && (key.ready || key.valid || key.relayReady));
  }
  if (tell) {
    if (client.state) client.state(context, ready != 0, told);
    Held h;
    usbc_relay_told(&gRelay);
    gRelay.busy--;
  }
  if (notifyWake) gWakeSlot.notify();   // called with no relay lock held
  if (!channel) return;
  // The queue, in order; a full channel queue keeps the request for the next pass (PianoPower's thread wakes at least every 5 s while
  // the charger is linked).
  for (unsigned n = 0; n < PIANO_USBC_QUEUE; ++n) {
    uint8_t out[PIANO_USBC_MAX_MESSAGE];
    uint32_t length = 0;
    {
      Held h;
      const uint8_t *data = nullptr;
      length = usbc_relay_peek(&gRelay, &data);
      if (length) memcpy(out, data, length);
    }
    if (!length) break;
    const int r = piano_adsp_send(channel, out, length);
    Held h;
    if (r) {
      gRelay.send_failures++;
      break;
    }
    usbc_relay_pop(&gRelay);
  }
}

extern "C" int piano_usbc_relay_receive(const uint8_t *data, uint32_t length)
{
  PianoUsbcClient client = {};
  void *context = nullptr;
  {
    Held h;
    if (!h.l) return 0;
    if (usbc_relay_classify(&gRelay, data, length) == USBC_MINE_NONE) return 0;
    client = gRelay.client;
    context = gRelay.context;
    gRelay.busy++;
    gRelay.delivered++;
  }
  client.ucsi(context, data, length);
  Held h;
  gRelay.busy--;
  return 1;
}

extern "C" int piano_usbc_relay_pending(void)
{
  Held h;
  return h.l && (gRelay.kick || gUor.kick || __atomic_load_n(&gWakeAttachPending, __ATOMIC_ACQUIRE) != 0);
}

extern "C" int piano_usbc_relay_attached(void)
{
  Held h;
  return h.l && gRelay.attached && !gRelay.closing;
}

extern "C" int piano_usbc_request_uor(uint64_t uor_control, uint32_t expected_generation, uint32_t *token_out)
{
  if (token_out) *token_out = 0;
  constexpr uint64_t kAllowedSetUorDfp = 0x09ull | (1ull << 16) | (1ull << 23);
  if (uor_control != kAllowedSetUorDfp || !token_out) return -2;
  {
    Held h;
    if (!h.l) return -3;
    if (!gObservation.owned || !gObservation.ready || gObservation.generation != expected_generation) return -3;
    if (gUor.state == 1 || gUor.state == 2) return -1;
    uint32_t tok = gUor.nextToken++;
    if (!tok) tok = gUor.nextToken++;
    gUor.activeToken = tok;
    gUor.activeGen = expected_generation;
    gUor.cmd = uor_control;
    gUor.state = 1;
    gUor.kick = 1;
    *token_out = tok;
  }
  wakeOwner();
  return 0;
}

extern "C" int piano_usbc_uor_result(uint32_t token, uint32_t *generation_out, uint32_t *cci_out, uint16_t *error_out)
{
  if (!token) return -1;
  Held h;
  if (!h.l) return -1;
  if (gUor.doneToken == token && gUor.state == 3) {
    if (generation_out) *generation_out = gUor.doneGen;
    if (cci_out) *cci_out = gUor.doneCci;
    if (error_out) *error_out = gUor.doneError;
    gUor.state = 0;
    return 1;
  }
  if (gUor.activeToken == token && (gUor.state == 1 || gUor.state == 2)) return 0;
  return -1;
}

extern "C" int piano_usbc_relay_take_uor(uint64_t *cmd_out, uint32_t active_generation, uint32_t *token_out)
{
  bool cancelled = false;
  int taken = 0;
  {
    Held h;
    if (!h.l) return 0;
    gUor.kick = 0;
    if (gUor.state == 1) {
      if (!active_generation || gUor.activeGen != active_generation) {
        gUor.state = 4;
        cancelled = true;
      } else {
        if (cmd_out) *cmd_out = gUor.cmd;
        if (token_out) *token_out = gUor.activeToken;
        gUor.state = 2;
        taken = 1;
      }
    }
  }
  if (cancelled) gWakeSlot.notify();
  return taken;
}

extern "C" void piano_usbc_relay_complete_uor(uint32_t token, uint32_t generation, uint32_t cci, uint16_t error)
{
  bool notify = false;
  {
    Held h;
    if (h.l && token && gUor.activeToken == token) {
      gUor.doneToken = token;
      gUor.doneGen = generation;
      gUor.doneCci = cci;
      gUor.doneError = error;
      gUor.state = 3;
      notify = true;
    }
  }
  if (notify) gWakeSlot.notify();
}

extern "C" void piano_usbc_relay_cancel_uor(uint32_t active_generation)
{
  bool notify = false;
  {
    Held h;
    if (h.l && (gUor.state == 1 || gUor.state == 2) && gUor.activeGen != active_generation) {
      gUor.state = 4;
      notify = true;
    }
  }
  if (notify) gWakeSlot.notify();
}

extern "C" void piano_usbc_policy_get(PianoUsbcPolicy *out, uint64_t now_ms)
{
  if (!out) return;
  Held h;
  if (h.l) *out = gPolicyStore.snapshot(now_ms);
  else memset(out, 0, sizeof *out);
}

extern "C" void piano_usbc_plan_set(const PianoUsbcPlan *plan)
{
  if (!plan) return;
  Held h;
  if (h.l) gPlan = *plan;
}

extern "C" void piano_usbc_plan_get(PianoUsbcPlan *out)
{
  if (!out) return;
  Held h;
  if (h.l) *out = gPlan;
  else memset(out, 0, sizeof *out);
}

namespace {
struct sysctl_oid_list gUsbcChildren;
struct sysctl_oid gUsbcNodeOid;
struct sysctl_oid gUsbcStateOid;
struct sysctl_oid gUsbcSwitchOids[PIANO_USBC_SW_COUNT];
struct sysctl_oid gUsbcRenewOid;
struct sysctl_oid gUsbcResetOid;
volatile uint32_t gUsbcSysctlsRegistered = 0;

int usbcStateSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  char line[384];
  {
    Held h;
    if (!h.l) return ENOMEM;
    (void)gPolicyStore.formatState(gPlan, relayNowMs(), line, sizeof line);
  }
  return SYSCTL_OUT(req, line, strlen(line) + 1);
}

int usbcSwitchSysctl(struct sysctl_oid *oidp, void *, int arg2, struct sysctl_req *req)
{
  const unsigned sw = unsigned(arg2);
  if (sw >= PIANO_USBC_SW_COUNT) return EINVAL;
  int v = -1;
  {
    Held h;
    if (!h.l) return ENOMEM;
    v = gPolicyStore.rawValue(sw);
  }
  const int err = sysctl_handle_int(oidp, &v, 0, req);
  if (err || !req->newptr) return err;
  {
    Held h;
    if (!h.l) return ENOMEM;
    if (!gPolicyStore.write(sw, v, relayNowMs())) return EINVAL;
  }
  gWakeSlot.notify();
  wakeOwner();
  return 0;
}

int usbcActionSysctl(struct sysctl_oid *oidp, void *, int arg2, struct sysctl_req *req)
{
  int v = 0;
  const int err = sysctl_handle_int(oidp, &v, 0, req);
  if (err || !req->newptr) return err;
  if (v != 1) return EINVAL;
  {
    Held h;
    if (!h.l) return ENOMEM;
    if (arg2 == 0) gPolicyStore.renew(relayNowMs());
    else gPolicyStore.reset(relayNowMs());
  }
  gWakeSlot.notify();
  wakeOwner();
  return 0;
}
}  // namespace

extern "C" void piano_usbc_register_sysctls(void)
{
  uint32_t expected = 0;
  if (!__atomic_compare_exchange_n(&gUsbcSysctlsRegistered, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    return;
  gUsbcNodeOid.oid_parent = &sysctl__machdep_children;
  gUsbcNodeOid.oid_number = OID_AUTO;
  gUsbcNodeOid.oid_kind = int(CTLTYPE_NODE | CTLFLAG_RW | CTLFLAG_OID2 | CTLFLAG_LOCKED);
  gUsbcNodeOid.oid_arg1 = &gUsbcChildren;
  gUsbcNodeOid.oid_arg2 = 0;
  gUsbcNodeOid.oid_name = "piano_usbc";
  gUsbcNodeOid.oid_handler = nullptr;
  gUsbcNodeOid.oid_fmt = "N";
  gUsbcNodeOid.oid_descr = "PianoPower USB-C safety arbiter";
  gUsbcNodeOid.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&gUsbcNodeOid);

  gUsbcStateOid.oid_parent = &gUsbcChildren;
  gUsbcStateOid.oid_number = OID_AUTO;
  gUsbcStateOid.oid_kind = int(CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_OID2 | CTLFLAG_LOCKED);
  gUsbcStateOid.oid_arg1 = nullptr;
  gUsbcStateOid.oid_arg2 = 0;
  gUsbcStateOid.oid_name = "state";
  gUsbcStateOid.oid_handler = usbcStateSysctl;
  gUsbcStateOid.oid_fmt = "A";
  gUsbcStateOid.oid_descr = "USB-C connector plan and dead-man lease state";
  gUsbcStateOid.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&gUsbcStateOid);

  for (unsigned sw = 0; sw < PIANO_USBC_SW_COUNT; ++sw) {
    struct sysctl_oid &o = gUsbcSwitchOids[sw];
    o.oid_parent = &gUsbcChildren;
    o.oid_number = OID_AUTO;
    o.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_OID2 | CTLFLAG_LOCKED);
    o.oid_arg1 = nullptr;
    o.oid_arg2 = int(sw);
    o.oid_name = pianousbc::switchName(sw);
    o.oid_handler = usbcSwitchSysctl;
    o.oid_fmt = "I";
    o.oid_descr = "USB-C safety arbiter switch (-1 = boot default)";
    o.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&o);
  }

  gUsbcRenewOid.oid_parent = &gUsbcChildren;
  gUsbcRenewOid.oid_number = OID_AUTO;
  gUsbcRenewOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_OID2 | CTLFLAG_LOCKED);
  gUsbcRenewOid.oid_arg1 = nullptr;
  gUsbcRenewOid.oid_arg2 = 0;
  gUsbcRenewOid.oid_name = "renew";
  gUsbcRenewOid.oid_handler = usbcActionSysctl;
  gUsbcRenewOid.oid_fmt = "I";
  gUsbcRenewOid.oid_descr = "Renew USB-C dead-man lease timer (write 1)";
  gUsbcRenewOid.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&gUsbcRenewOid);

  gUsbcResetOid.oid_parent = &gUsbcChildren;
  gUsbcResetOid.oid_number = OID_AUTO;
  gUsbcResetOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_OID2 | CTLFLAG_LOCKED);
  gUsbcResetOid.oid_arg1 = nullptr;
  gUsbcResetOid.oid_arg2 = 1;
  gUsbcResetOid.oid_name = "reset";
  gUsbcResetOid.oid_handler = usbcActionSysctl;
  gUsbcResetOid.oid_fmt = "I";
  gUsbcResetOid.oid_descr = "Reset all USB-C arbiter switches to boot defaults (write 1)";
  gUsbcResetOid.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&gUsbcResetOid);
}
