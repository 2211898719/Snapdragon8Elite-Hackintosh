// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// RAM16G R3 (docs/extra-ram.md): PianoVideo's extra-RAM pool (use 3, video) and its report machdep.piano_extra_ram_video. Apart from
// PianoVideo.cpp because <sys/sysctl.h> declares `struct session`, which collides with pianovideo::session there.
#include <PianoExtraRamSysctl.h>

// constinit: no static constructor needed (a kext C++ initializer must not be relied on for the defaults, e.g. testArg = 1).
constinit pianoxram::KernelPool gPianoVideoExtra;

extern "C" void piano_video_av1_gate_b_test(char *out, size_t cap);

namespace {
struct sysctl_oid gOid;
struct sysctl_oid gAv1Oid;
int handler(struct sysctl_oid *, void *, int, struct sysctl_req *req) { return pianoxram::sysctlRead(gPianoVideoExtra, req); }
int av1Handler(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
  if (req->newptr) return EPERM;
  char buf[256] = {};
  piano_video_av1_gate_b_test(buf, sizeof buf);
  return SYSCTL_OUT(req, buf, strnlen(buf, sizeof buf) + 1);
}
bool gRegistered = false;
} // namespace

void pianoVideoExtraRamSysctl()
{
  if (gRegistered) return;
  gRegistered = true;
  pianoxram::registerSysctl(gOid, "piano_extra_ram_video", handler);
  pianoxram::registerSysctl(gAv1Oid, "piano_video_av1_test", av1Handler);
}
