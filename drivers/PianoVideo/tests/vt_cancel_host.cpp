// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Real PianoVideoVTHost cancellation, worker teardown join, and multi-epoch test.
#include "vt_cancel_kernel_shim.h"
#include <deque>
#include <map>
#include <vector>
#define PIANO_VIDEO_VT_HOST_TEST
#include "../vt/PianoVideoVTHost.cpp"
#undef PIANO_VIDEO_VT_HOST_TEST

namespace {
struct NativeScript {
  std::atomic<unsigned> opens{0}, prepares{0}, submits{0}, polls{0}, releases{0}, closes{0};
  std::atomic<bool> cancelled{false};
  std::mutex evMtx;
  std::condition_variable evCv;
  uint32_t seq{0};
  bool ready{true};
  uint64_t pendingToken{0};
  bool deliverPicture{false};
  int openRc{0}, prepareRc{0};
  uint32_t nextSid{0x56360021u};
  void reset() {
    opens = prepares = submits = polls = releases = closes = 0;
    cancelled = false;
    ready = true;
    pendingToken = 0;
    deliverPicture = false;
    openRc = 0; prepareRc = 0; nextSid = 0x56360021u;
  }
} native;
} // namespace

extern "C" {
bool piano_video_native_ready(void) { return native.ready; }
int piano_video_native_open(uint32_t *s) { ++native.opens; if (native.openRc) return native.openRc; *s = native.nextSid++; return 0; }
int piano_video_native_prepare(uint32_t, const pianovideo::codec::Config *) { ++native.prepares; return native.prepareRc; }
int piano_video_native_submit(uint32_t, const uint8_t *, uint32_t, uint64_t token, const pianovideo::codec::Config *) {
  ++native.submits;
  if (native.deliverPicture) native.pendingToken = token;
  return 0;
}
int piano_video_native_poll(uint32_t, pianovideo::native::Frame *f) {
  ++native.polls;
  if (native.deliverPicture && native.pendingToken && !f->memory && !f->noOutput) {
    *f = {};
    f->memory = new IOMemoryDescriptor();
    f->length = 147456;
    f->token = native.pendingToken;
    f->index = 0;
    native.pendingToken = 0;
    return 0;
  }
  return 1;
}
int piano_video_native_frame_release(uint32_t, pianovideo::native::Frame *f) {
  ++native.releases;
  if (f->memory) f->memory->release();
  *f = {};
  return 0;
}
bool piano_video_native_layout(uint32_t, pianovideo::native::Layout *l) {
  if (!l) return false;
  *l = {};
  l->width = 320;
  l->height = 240;
  l->codedWidth = 320;
  l->codedHeight = 240;
  l->stride = 320;
  l->uvOffset = 320u * 240u;
  l->bytes = 320u * 240u * 3u / 2u;
  l->bitdepth = 8;
  l->format = 0x34323076u;
  return true;
}
bool piano_video_native_zerocopy_init(uint32_t) { return true; }
int piano_video_native_zerocopy_bind(uint32_t, IOMemoryDescriptor *, uint64_t, uint32_t, uint32_t *, int *) { return -1; }
void piano_video_native_zerocopy_release_inflight(uint32_t, int) {}
int piano_video_native_raw_free_index(uint32_t) { return -1; }
int piano_video_native_raw_requeue(uint32_t, uint32_t, uint32_t, int) { return -1; }
int piano_video_native_frame_release_ext(uint32_t sid, pianovideo::native::Frame *f, uint32_t, int, bool) {
  return piano_video_native_frame_release(sid, f);
}
void piano_video_native_cancel(uint32_t) { native.cancelled = true; }
int piano_video_native_drain(uint32_t) { return 0; }
int piano_video_native_drain_status(uint32_t, uint64_t *) { return 1; }
int piano_video_native_close(uint32_t) { ++native.closes; return 0; }
uint32_t piano_video_native_event_seq(void) { std::lock_guard<std::mutex> lk(native.evMtx); return native.seq; }
void piano_video_native_wake(void) {
  std::lock_guard<std::mutex> lk(native.evMtx);
  ++native.seq;
  native.evCv.notify_all();
}
int piano_video_native_wait(uint32_t seen, uint64_t deadlineUs) {
  std::unique_lock<std::mutex> lk(native.evMtx);
  if (native.seq != seen) return 0;
  native.evCv.wait_for(lk, std::chrono::milliseconds(deadlineUs == UINT64_MAX ? 5 : 2), [&] { return native.seq != seen; });
  return native.seq != seen ? 1 : 2;
}
uint64_t piano_video_native_deadline_us(uint32_t) { return UINT64_MAX; }
uint64_t piano_video_native_irq_count(void) { return 0; }
unsigned piano_video_vtenc_inventory(vtwire::Plist *, int *, unsigned) { return 0; }
int piano_video_vtenc_message(void **, const pianovideo::vtenc::HostCallbacks *, const uint8_t *, uint32_t, const uint32_t *, unsigned) { return 0; }
void piano_video_vtenc_destroy(void **) {}
}

namespace {
struct BitWriter {
  std::vector<uint8_t> bytes;
  uint32_t bits = 0;
  void put(uint32_t v, unsigned n) {
    for (unsigned i = n; i--;) {
      if ((bits & 7) == 0) bytes.push_back(0);
      if ((v >> i) & 1) bytes[bits >> 3] |= uint8_t(1u << (7 - (bits & 7)));
      ++bits;
    }
  }
  void ue(uint32_t v) {
    unsigned len = 1;
    for (uint32_t x = v + 1; x >>= 1;) ++len;
    put(0, len - 1);
    put(v + 1, len);
  }
  void se(int32_t v) { ue(v <= 0 ? uint32_t(-v) * 2 : uint32_t(v) * 2 - 1); }
  std::vector<uint8_t> nal(uint8_t header) {
    put(1, 1);
    while (bits & 7) put(0, 1);
    std::vector<uint8_t> out = {header};
    for (size_t i = 0; i < bytes.size(); ++i) {
      if (out.size() >= 3 && !out[out.size() - 2] && !out.back() && bytes[i] <= 3) out.push_back(3);
      out.push_back(bytes[i]);
    }
    return out;
  }
};

static std::vector<uint8_t> makeSps() {
  BitWriter b;
  b.put(77, 8); b.put(0x40, 8); b.put(13, 8);
  b.ue(0); b.ue(0); b.ue(0); b.ue(1); b.ue(2); b.put(0, 1);
  b.ue(19); b.ue(14); b.put(1, 1); b.put(1, 1); b.put(0, 1);
  b.put(1, 1); b.put(0, 1); b.put(0, 1); b.put(0, 1); b.put(0, 1);
  b.put(0, 1); b.put(0, 1); b.put(0, 1); b.put(0, 1);
  b.put(1, 1); b.put(1, 1); b.ue(0); b.ue(0); b.ue(9); b.ue(9); b.ue(1); b.ue(2);
  return b.nal(0x67);
}
static std::vector<uint8_t> makePps() {
  BitWriter b;
  b.ue(0); b.ue(0); b.put(1, 1); b.put(0, 1); b.ue(0); b.ue(0); b.ue(0);
  b.put(0, 1); b.put(0, 2); b.se(0); b.se(0); b.se(0); b.put(1, 1); b.put(0, 1); b.put(0, 1);
  return b.nal(0x68);
}
static std::vector<uint8_t> makeAvcc(const std::vector<uint8_t> &s, const std::vector<uint8_t> &p) {
  std::vector<uint8_t> o = {1, s[1], s[2], s[3], 0xff, 0xe1, uint8_t(s.size() >> 8), uint8_t(s.size())};
  o.insert(o.end(), s.begin(), s.end());
  o.push_back(1); o.push_back(uint8_t(p.size() >> 8)); o.push_back(uint8_t(p.size()));
  o.insert(o.end(), p.begin(), p.end());
  return o;
}
static std::vector<uint8_t> makeAvcIdr(const pianovideo::avc::Config &c) {
  BitWriter b;
  b.ue(0); b.ue(2); b.ue(0); b.put(0, c.s.frameBits); b.ue(0);
  if (!c.s.pocType) b.put(0, c.s.pocBits);
  auto nal = b.nal(0x65);
  std::vector<uint8_t> au(4 + nal.size());
  vtwire::put32(au.data(), uint32_t(nal.size()));
  std::memcpy(au.data() + 4, nal.data(), nal.size());
  return au;
}
static void appendAtom(std::vector<uint8_t> &out, uint32_t kind, const void *p, uint32_t n) {
  const auto at = out.size();
  out.resize(at + 8 + n);
  vtwire::put32(out.data() + at, 8 + n);
  vtwire::put32(out.data() + at + 4, kind);
  if (n) std::memcpy(out.data() + at + 8, p, n);
}
static std::vector<uint8_t> makeFds(const std::vector<uint8_t> &avcc) {
  std::vector<uint8_t> fds(86, 0);
  appendAtom(fds, vtwire::cc("avcC"), avcc.data(), uint32_t(avcc.size()));
  fds.resize(fds.size() + 4, 0);
  vtwire::put32(fds.data(), uint32_t(fds.size()));
  vtwire::put32(fds.data() + 4, vtwire::cc("avc1"));
  vtwire::put32(fds.data() + 32, (320u << 16) | 240u);
  return fds;
}
static std::vector<uint8_t> makeDfrm(const uint8_t uuid[16], uint64_t req, int64_t token, const std::vector<uint8_t> &sample) {
  using namespace vtwire;
  uint8_t head[256] = {};
  Writer w(head, sizeof head);
  w.header(cc("dfrm"), FlagRequest, uuid, req);
  w.s64(cc(",frm"), token);
  w.u32(cc(",dfl"), 1);
  std::vector<uint8_t> body;
  uint32_t count = 1, bytes = uint32_t(sample.size());
  uint8_t timing[72] = {};
  uint32_t scale = 90000, valid = 1;
  std::memcpy(timing + 24 + 8, &scale, 4);
  std::memcpy(timing + 24 + 12, &valid, 4);
  appendAtom(body, cc("nsmp"), &count, 4);
  appendAtom(body, cc("ssiz"), &bytes, 4);
  appendAtom(body, cc("stia"), timing, 72);
  appendAtom(body, cc("sdat"), sample.data(), uint32_t(sample.size()));
  std::vector<uint8_t> sbuf;
  appendAtom(sbuf, cc("sbuf"), body.data(), uint32_t(body.size()));
  std::vector<uint8_t> out(head, head + w.size());
  const auto at = out.size();
  out.resize(at + 16 + sbuf.size());
  put32(out.data() + at, uint32_t(16 + sbuf.size()));
  put32(out.data() + at + 4, cc("para"));
  put32(out.data() + at + 8, cc(",sbf"));
  put32(out.data() + at + 12, cc("=sbf"));
  std::memcpy(out.data() + at + 16, sbuf.data(), sbuf.size());
  return out;
}

struct TestTransport {
  std::mutex mtx;
  std::condition_variable cv;
  std::deque<std::vector<uint8_t>> replies;
  void *host = nullptr;
  uint8_t uuid[16] = {};
  TestTransport() {
    host = droidvm_vthost_client_open(this, sendCb, nullptr, 100);
    assert(host);
  }
  ~TestTransport() { droidvm_vthost_client_close(host); }
  static bool sendCb(void *ctx, const uint8_t *b, uint32_t n) {
    auto *self = static_cast<TestTransport *>(ctx);
    std::lock_guard<std::mutex> lk(self->mtx);
    self->replies.emplace_back(b, b + n);
    self->cv.notify_all();
    return true;
  }
  std::vector<uint8_t> next(uint32_t wantType) {
    std::unique_lock<std::mutex> lk(mtx);
    while (true) {
      assert(cv.wait_for(lk, std::chrono::seconds(3), [&] { return !replies.empty(); }));
      auto msg = std::move(replies.front());
      replies.pop_front();
      vtwire::Header h{};
      assert(vtwire::header(msg.data(), uint32_t(msg.size()), h));
      if (h.type == wantType) return msg;
    }
  }
  void sendRaw(const std::vector<uint8_t> &msg) {
    assert(droidvm_vthost_message(host, msg.data(), uint32_t(msg.size()), nullptr, 0) == 0);
  }
};
} // namespace

int main() {
  stubAdmissionHash = true;
  const auto avcc = makeAvcc(makeSps(), makePps());
  pianovideo::avc::Config avcCfg;
  assert(pianovideo::avc::config(avcc.data(), uint32_t(avcc.size()), avcCfg));
  const auto fds = makeFds(avcc);
  const auto idr = makeAvcIdr(avcCfg);

  for (unsigned epoch = 1; epoch <= 4; ++epoch) {
    native.reset();
    native.deliverPicture = (epoch % 2 == 1);
    TestTransport t;
    t.uuid[0] = uint8_t(epoch);
    // 1. +dec
    {
      uint8_t b[128]; vtwire::Writer w(b, sizeof b);
      w.header(vtwire::cc("+dec"), vtwire::FlagRequest, t.uuid, 1);
      w.s32(vtwire::cc(",cod"), int32_t(vtwire::cc("avc1")));
      t.sendRaw({b, b + w.size()});
      auto rep = t.next(vtwire::cc("+dec"));
      int32_t err = -1; assert(vtwire::paramS32(rep.data(), uint32_t(rep.size()), vtwire::cc(",err"), err) && err == 0);
    }
    // 2. dsta
    {
      uint8_t b[512]; vtwire::Writer w(b, sizeof b);
      w.header(vtwire::cc("dsta"), vtwire::FlagRequest, t.uuid, 2);
      w.raw(vtwire::cc(",fds"), vtwire::cc("=fds"), fds.data(), uint32_t(fds.size()));
      t.sendRaw({b, b + w.size()});
      (void)t.next(vtwire::cc("Dpba"));
      auto rep = t.next(vtwire::cc("dsta"));
      int32_t err = -1; assert(vtwire::paramS32(rep.data(), uint32_t(rep.size()), vtwire::cc(",err"), err) && err == 0);
    }
    // 3. dfrm -> if deliverPicture, worker emits Dbuf -> dinv cancels mid-Dbuf cleanly; else cancels mid-poll
    {
      t.sendRaw(makeDfrm(t.uuid, 101, 77, idr));
      if (native.deliverPicture) {
        (void)t.next(vtwire::cc("Dbuf"));
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
    // 4. dcan side-effect-free while started
    {
      uint8_t b[512]; vtwire::Writer w(b, sizeof b);
      w.header(vtwire::cc("dcan"), vtwire::FlagRequest, t.uuid, 102);
      w.raw(vtwire::cc(",fds"), vtwire::cc("=fds"), fds.data(), uint32_t(fds.size()));
      t.sendRaw({b, b + w.size()});
      auto rep = t.next(vtwire::cc("dcan"));
      int32_t can = 0; assert(vtwire::paramS32(rep.data(), uint32_t(rep.size()), vtwire::cc(",can"), can) && can == 1);
    }
    // 5. dinv synchronous teardown joins worker, releases loan, closes native session
    {
      uint8_t b[128]; vtwire::Writer w(b, sizeof b);
      w.header(vtwire::cc("dinv"), vtwire::FlagRequest, t.uuid, 103);
      t.sendRaw({b, b + w.size()});
      auto rep = t.next(vtwire::cc("dinv"));
      int32_t err = -1; assert(vtwire::paramS32(rep.data(), uint32_t(rep.size()), vtwire::cc(",err"), err) && err == 0);
      assert(native.cancelled && native.closes == 1);
      if (native.deliverPicture) assert(native.releases == 1);
    }
    // 6. -dec
    {
      uint8_t b[128]; vtwire::Writer w(b, sizeof b);
      w.header(vtwire::cc("-dec"), vtwire::FlagRequest, t.uuid, 104);
      t.sendRaw({b, b + w.size()});
      assert(native.closes == 1);
    }
  }
  // Multi-session Client: 2 concurrent UUID streams on same VTDecoderXPCService Client + -12906 fallback on -16/-12
  {
    native.reset();
    TestTransport t;
    uint8_t uuidA[16] = {0xaa, 1}, uuidB[16] = {0xbb, 2}, uuidC[16] = {0xcc, 3};
    auto openStart = [&](const uint8_t u[16], uint64_t reqBase, int32_t wantStaErr) {
      uint8_t b[512]; vtwire::Writer w(b, sizeof b);
      w.header(vtwire::cc("+dec"), vtwire::FlagRequest, u, reqBase);
      w.s32(vtwire::cc(",cod"), int32_t(vtwire::cc("avc1")));
      t.sendRaw({b, b + w.size()});
      auto r1 = t.next(vtwire::cc("+dec"));
      int32_t err1 = -1; assert(vtwire::paramS32(r1.data(), uint32_t(r1.size()), vtwire::cc(",err"), err1) && err1 == 0);

      vtwire::Writer ws(b, sizeof b);
      ws.header(vtwire::cc("dsta"), vtwire::FlagRequest, u, reqBase + 1);
      ws.raw(vtwire::cc(",fds"), vtwire::cc("=fds"), fds.data(), uint32_t(fds.size()));
      t.sendRaw({b, b + ws.size()});
      if (wantStaErr == 0) (void)t.next(vtwire::cc("Dpba"));
      auto r2 = t.next(vtwire::cc("dsta"));
      int32_t err2 = -1; assert(vtwire::paramS32(r2.data(), uint32_t(r2.size()), vtwire::cc(",err"), err2) && err2 == wantStaErr);
    };
    openStart(uuidA, 200, 0);
    openStart(uuidB, 210, 0);
    assert(native.opens == 2 && native.prepares == 2);

    // 5th session hitting -16 (-EBUSY) returns -12906 (kVTCouldNotFindVideoDecoderErr) so VideoToolbox falls back cleanly.
    native.openRc = -16;
    openStart(uuidC, 220, -12906);
    {
      uint8_t b[128]; vtwire::Writer w(b, sizeof b);
      w.header(vtwire::cc("-dec"), vtwire::FlagRequest, uuidC, 229);
      t.sendRaw({b, b + w.size()});
    }
    // Prepare OOM (-12) also returns -12906 and cleans up native session cleanly.
    native.openRc = 0;
    native.prepareRc = -12;
    openStart(uuidC, 230, -12906);
    assert(native.closes == 1);
    {
      uint8_t b[128]; vtwire::Writer w(b, sizeof b);
      w.header(vtwire::cc("-dec"), vtwire::FlagRequest, uuidC, 239);
      t.sendRaw({b, b + w.size()});
    }

    // Close uuidA while uuidB keeps running, then close uuidB cleanly.
    for (const uint8_t *u : {uuidA, uuidB}) {
      uint8_t b[128]; vtwire::Writer w(b, sizeof b);
      w.header(vtwire::cc("dinv"), vtwire::FlagRequest, u, 240);
      t.sendRaw({b, b + w.size()});
      auto r = t.next(vtwire::cc("dinv"));
      int32_t err = -1; assert(vtwire::paramS32(r.data(), uint32_t(r.size()), vtwire::cc(",err"), err) && err == 0);
      vtwire::Writer wd(b, sizeof b);
      wd.header(vtwire::cc("-dec"), vtwire::FlagRequest, u, 241);
      t.sendRaw({b, b + wd.size()});
    }
    assert(native.closes == 3);
  }
  std::puts("VT cancel host PASS (synchronous dinv worker-join + Dbuf-race + dcan + 4 epochs + multi-UUID + -12906 fallback)");
  return 0;
}
