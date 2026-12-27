// SPDX-License-Identifier: BSD-2-Clause-Patent
// One short-lived AWDL peer on the P2P device.
// Each step tests a different capability: lookup, routing, receive ADDBA.
#pragma once
#include "WifiAwdlEngine.h"
#include "WifiAwdlReorder.h"
#include "WifiBa.h"

namespace pianowifi::awdl {

// Prefer an independent pool after the normal station allocations. Smaller
// DMA windows can still lend unused space at the end of the station pool.
// Only a full radio reset permits reusing a published queue address.
struct DirectQueues {
  static constexpr uint32_t kBytes = kReoPoolBytes / 16u;
  static constexpr uint32_t kDedicatedBytes = kReoPoolBytes;
  ReoPool pool;

  bool plan(Arena &arena)
  {
    // Preserve room for the station's secondary queue block. Never fail
    // a station allocation in order to extend the direct peer lifetime.
    if (pool.va || !arena.va || !arena.bus || arena.used > arena.bytes ||
        arena.bus > ~uint64_t(0) - arena.bytes) return false;
    const uint64_t address = arena.bus + arena.used;
    const uint64_t padding = (0ull - address) & (arenaAlign(kDedicatedBytes) - 1u);
    if (padding + kDedicatedBytes + (1u << 20) > arena.bytes - arena.used) return false;
    uint64_t bus = 0;
    uint8_t *va = arenaAlloc(arena, kDedicatedBytes, &bus);
    if (!va) return false;
    reoPoolInit(pool, va, bus, kDedicatedBytes);
    return true;
  }

  unsigned remaining() const
  {
    return pool.va && pool.bus && !pool.wraps && pool.used <= pool.bytes
        ? (pool.bytes - pool.used) / kReoPoolStep : 0u;
  }

  bool hasRoom(const ReoPool &station, uint32_t queues) const
  {
    if (pool.va) return remaining() >= queues;
    return station.va && station.bus && !station.wraps && station.bytes >= 2u * kBytes &&
           station.used <= station.bytes - kBytes && !(station.bytes % kReoPoolStep) &&
           !(station.bus % 128u) && station.bus + station.bytes >= station.bus &&
           queues <= kBytes / kReoPoolStep;
  }

  bool reserve(ReoPool &station)
  {
    if (!hasRoom(station, 9u)) return false;
    if (pool.va) return true;
    station.bytes -= kBytes;
    reoPoolInit(pool, station.va + station.bytes, station.bus + station.bytes, kBytes);
    return true;
  }

  uint64_t take(uint32_t tid, uint32_t window, uint32_t ssn)
  {
    uint8_t *va = nullptr;
    uint64_t bus = 0;
    if ((tid >= kBaTids && tid != kStaNonQosTid) || !window || window > kBaWindowHt || ssn > 4095u ||
        (tid == kStaNonQosTid && (window != 1u || ssn)) ||
        !pool.va || pool.wraps || pool.used > pool.bytes || pool.bytes - pool.used < kReoPoolStep ||
        !reoPoolTake(pool, kReoPoolStep, &va, &bus, nullptr)) return 0;
    reoQueueInit(va, tid, window, ssn);
    return bus;
  }
};

struct DirectPeer {
  enum State : uint8_t { Idle, Observe, Armed, Creating, Mapped, Retire, Deleting, Fault };
  enum Action : uint8_t { None, Create, Delete };
  struct Report {
    uint32_t creates = 0, maps = 0, indexed = 0, deletes = 0, unmaps = 0, deleted = 0, failures = 0;
    uint32_t raw = 0, full = 0, ast = 0, matches = 0, ethernet = 0, native = 0, delivered = 0, rejected = 0;
    uint32_t routing = 0, queues = 0, negotiated = 0, accepted = 0, declined = 0, exhausted = 0, reason = 0;
    uint32_t aggregate = 0, retries = 0, ended = 0, skipped = 0;
    uint32_t qos = 0, next = 0, gaps = 0, behind = 0, repeats = 0, nativeWifi = 0;
    uint32_t tcpFirst = 0, tcpNext = 0, tcpGap = 0, tcpBehind = 0, tcpGapBytes = 0;
  } report;
  // Count accepted link-local TCP packets for this mapping only.
  // Keep ACKs separate from full-sized packets. No inference about
  // the peer's receive rate, BA or A-MSDU support from these counters.
  struct Received {
    uint32_t packets = 0, full = 0, acks = 0, vht = 0, full2 = 0, ack2 = 0;
    uint32_t valid2 = 0, advertised = 0;
    uint16_t rxMap = 0;
  } received;
  uint64_t mappedMs = 0;
  // Per-trial diagnostic at the Ethernet handoff. Nothing from the flow
  // is exported except the counts. Does not change delivery or ordering.
  uint8_t tcpFlow[36] = {};
  uint32_t tcpExpected = 0;
  void observeTcp(const uint8_t *eth, uint32_t n)
  {
    if (state != Mapped || cancel || !isUcTcpData(eth, n) || !bytesEqual(eth + 6, target, 6)) return;
    const uint32_t seq = ackWord(eth + 58);
    const uint32_t end = seq + (n - 54u - 4u * (eth[66] >> 4));
    if (!report.tcpFirst || !bytesEqual(eth + 22, tcpFlow, sizeof tcpFlow)) {
      ++report.tcpFirst;
      piano_awdl_memcpy(tcpFlow, eth + 22, sizeof tcpFlow);
    } else if (seq == tcpExpected) ++report.tcpNext;
    else if (seq - tcpExpected < 0x80000000u) {
      ++report.tcpGap;
      report.tcpGapBytes += seq - tcpExpected;
    } else {
      ++report.tcpBehind;
      if (end - tcpExpected >= 0x80000000u) return;
    }
    tcpExpected = end;
  }
  uint16_t nextSeq[17] = {};  // expected 12-bit sequence + 1, zero until first MPDU
  void observeSeq(uint8_t tid, uint16_t seq)
  {
    if (tid > 16 || seq >= 4096) return;
    if (nextSeq[tid]) {
      const unsigned distance = (uint32_t(seq) + 4097u - nextSeq[tid]) & 4095u;
      if (!distance) ++report.next;
      else if (distance < 2048u) ++report.gaps;
      else {
        if (distance == 4095u) ++report.repeats;
        else ++report.behind;
        return;
      }
    }
    nextSeq[tid] = uint16_t(((seq + 1u) & 4095u) + 1u);
  }
  State state = Idle;
  uint8_t target[6] = {};
  bool cancel = false, seenMap = false, seenUnmap = false, seenDelete = false;
  bool managed = false;
  uint32_t cursor = 0;
  uint64_t expires = 0, until = 0;
  uint16_t peerId = 0;
  uint8_t mode = 0;
  uint32_t orderWaitMs = MonitorOrder::kDefaultWaitMs;
  uint8_t ending = 0;
  uint64_t staged = 0;
  uint64_t nextSetup = 0;
  struct Agreement {
    uint64_t prepared = 0;
    uint16_t window = 0, ssn = 0;
    bool posted = false;
  } agreement[kBaTids];
  // A zero WMI return leaves the command unposted. Retry the exact same
  // address, never overwrite memory after it has been handed to firmware.
  uint64_t unsentBus = 0;
  uint16_t unsentWindow = 0, unsentSsn = 0;
  uint8_t unsentTid = 0;

  // Only the exact locally administered unicast address of a synchronized
  // peer. No selection by discovery order or signal strength.
  static bool live(const nw_awdl_proto &proto, const uint8_t *mac, uint64_t now)
  {
    if (!proto.peer_count || (mac[0] & 3u) != 2u || bytesEqual(mac, proto.self_mac, 6)) return false;
    uint32_t active = 0u, matches = 0u;
    bool ok = false;
    for (const auto &p : proto.peers) {
      if (!p.in_use) continue;
      ++active;
      if (!bytesEqual(p.mac, mac, 6)) continue;
      ++matches;
      ok = p.has_sync && p.has_chanseq && now <= p.last_seen_ms + 3000u;
    }
    return ok && matches == 1u && active == proto.peer_count;
  }

  bool request(uint64_t selection, const nw_awdl_proto &proto, uint64_t now)
  {
    if (!selection) { cancel = true; return true; }
    const uint32_t requested = uint32_t(selection >> 48) & 0xffu;
    const uint32_t hold = uint32_t(selection >> 56);
    if (state != Idle || requested < 1 || (requested > 4 && requested != 6) ||
        (hold && (requested != 6 || (hold != 16 && hold != 48)))) return false;
    uint8_t mac[6];
    for (unsigned i = 0; i < 6; ++i) mac[i] = uint8_t(selection >> (8u * (5u - i)));
    if (!live(proto, mac, now)) return false;
    *this = DirectPeer{};
    mode = uint8_t(requested);
    if (hold) orderWaitMs = hold;
    piano_awdl_memcpy(target, mac, sizeof target);
    expires = now + 45000u;
    state = mode == 1 ? Observe : Armed;
    return true;
  }

  void finish(bool fault)
  {
    if (fault) ++report.failures;
    state = fault ? Fault : Idle;
    managed = false;
    piano_awdl_memset(target, 0, sizeof target);
    piano_awdl_memset(tcpFlow, 0, sizeof tcpFlow);
    tcpExpected = 0;
    seenMap = false;
    peerId = 0;
  }

  bool blocksVdevDelete() const
  {
    return state == Creating || state == Mapped || state == Retire || state == Deleting ||
           (state == Fault && report.creates && !seenUnmap && !seenDelete);
  }

  // HTT's table is a short history, not a persistent association table.
  // Start at the CREATE boundary and consume each later event only once.
  void events(const HttRx &rx)
  {
    const uint32_t count = rx.peerEvents - cursor;
    if (count > kHttPeerMapsKept) { cancel = true; ++report.failures; }
    for (uint32_t n = count > kHttPeerMapsKept ? kHttPeerMapsKept : count; n; --n) {
      const auto &p = rx.peer[(rx.peerEvents - n) % kHttPeerMapsKept];
      if (p.unmapped) {
        if (seenMap && p.peerId == peerId && !seenUnmap) {
          seenUnmap = true;
          ++report.unmaps;
        }
      } else if (p.vdevId == kAwdlVdevId && bytesEqual(p.mac, target, 6) && !seenMap) {
        seenMap = true;
        peerId = uint16_t(p.peerId);
        ++report.maps;
        if (p.hasSearch) ++report.indexed;
      } else if (seenMap && p.peerId == peerId && (p.vdevId != kAwdlVdevId || !bytesEqual(p.mac, target, 6))) {
        cancel = true;
        ++report.failures;
      }
    }
    cursor = rx.peerEvents;
  }

  Action step(const HttRx &rx, uint64_t now, bool wanted, bool ready)
  {
    if (state == Idle || state == Fault) return None;
    if (!wanted || now >= expires) {
      if (!cancel) report.reason = !wanted ? 1u : 2u;
      cancel = true;
    }
    if (state == Armed || state == Observe) {
      if (cancel) finish(false);
      return state == Armed && ready ? Create : None;
    }
    events(rx);
    if (state == Creating) {
      if (seenMap) { state = Mapped; mappedMs = now; }
      else if (now >= until) { cancel = true; ++report.failures; }
    }
    if (state == Deleting) {
      if (seenDelete && (!seenMap || seenUnmap)) finish(false);
      else if (now >= until) finish(true);
      return None;
    }
    if (seenUnmap) { finish(true); return None; }
    if (cancel && state != Retire) { state = Retire; until = now + 120u; }
    if (state != Retire) return None;
    if (now >= until) { finish(true); return None; }
    return Delete;
  }

  bool canRoute() const
  {
    return mode >= 3 && state == Mapped && seenMap && !seenUnmap && report.indexed && !cancel;
  }

  // Configure a single route and the eight user TIDs plus non-QoS in
  // separate radio turns. Do not consume a fresh slot on a credit retry.
  template <class Route, class Setup>
  void routeTurn(DirectQueues &arena, ReoPool &station, uint64_t now, Route route, Setup setup)
  {
    if (!canRoute() || report.queues >= kBaTids + 1u || now < nextSetup) return;
    nextSetup = managed ? now : (now + 2u);
    if (!report.routing) {
      if (!arena.reserve(station)) { ++report.exhausted; cancel = true; return; }
      const int rc = route();
      if (rc > 0) ++report.routing;
      if (rc < 0) { ++report.failures; cancel = true; }
      return;
    }
    const uint32_t tid = report.queues < kBaTids ? report.queues : kStaNonQosTid;
    if (!staged) staged = arena.take(tid, 1, 0);
    if (!staged) { ++report.exhausted; cancel = true; return; }
    const int rc = setup(tid, staged, 1);
    if (rc > 0) { ++report.queues; staged = 0; }
    if (rc < 0) { ++report.failures; cancel = true; }
  }

  bool readyForBa(const uint8_t *mac) const
  {
    return (mode == 4 || mode == 6) && canRoute() && (managed || report.matches || report.delivered) &&
           report.queues == kBaTids + 1u && bytesEqual(mac, target, 6);
  }

  void endBa(const uint8_t *mac, uint8_t tid)
  {
    static_assert(kBaTids == AwdlBaPeer::kRxTids);
    if (tid < kBaTids && bytesEqual(mac, target, 6)) {
      agreement[tid] = Agreement{};
      if (unsentTid == tid) unsentBus = 0;
      ending &= ~(1u << tid);
    }
  }

  // Give a live peer time to leave aggregation before deleting its AST
  // entry. Never postpone a stop, sleep, kickout or loss of the peer.
  // Retain 40 ms of the original retirement deadline for DELETE credits.
  bool waitForEnd(const AwdlBaManager &ba, uint64_t now, bool wanted)
  {
    if (state != Retire || mode < 4 || !seenMap || seenUnmap) return false;
    const int idx = ba.findPeer(target);
    if (idx >= 0) ending |= ba.peers[idx].baRxOk;
    if (wanted && report.reason != 3u && now + 40u < until) return ending || ba.pendingReply;
    if (ending) { ++report.skipped; ending = 0; }
    return false;
  }

  template <class Send>
  bool sendEnd(AwdlBaManager &ba, const uint8_t *own, uint16_t &seq, bool available, Send send)
  {
    if (state != Retire || !ending || !available || ba.pendingReply || !own) return false;
    uint8_t frame[kBaDelbaFrameBytes];
    for (uint8_t tid = 0; tid < kBaTids; ++tid) {
      if (!(ending & (1u << tid))) continue;
      // Recipient, not initiator. Reason 37: no further use of the agreement.
      const uint32_t n = AwdlBaManager::buildDelbaAction(frame, target, own, kPianoAwdlBssid, false, tid, 37, seq);
      seq = uint16_t((seq + 1u) & 0xfffu);
      if (!send(frame, n)) return false;
      ++report.ended;
      endBa(target, tid);
      const int idx = ba.findPeer(target);
      if (idx >= 0) ba.peers[idx].forgetRx(tid);
      return true;
    }
    return false;
  }

  // A positive answer requires a real, hardware-addressable queue.
  // Never edit an REO descriptor already given to the radio. Retry a
  // posted request without reposting when only its reply lost a credit.
  template <class Setup>
  bool setupBa(DirectQueues &arena, const uint8_t *mac, uint8_t tid, uint16_t window, uint16_t ssn,
               uint64_t now, Setup setup, bool *deferred = nullptr)
  {
    if (deferred) *deferred = false;
    if (!readyForBa(mac) || tid >= kBaTids || !window || window > kBaWindowHt || ssn > 4095 || now >= expires)
      return false;
    auto &a = agreement[tid];
    if (a.posted && a.window == window && a.ssn == ssn && now >= a.prepared &&
        now - a.prepared <= kBaRxExpiryMs) return true;
    const bool stagedMatch = unsentBus && unsentTid == tid && unsentWindow == window && unsentSsn == ssn;
    const uint64_t bus = stagedMatch ? unsentBus : arena.take(tid, window, ssn);
    unsentBus = 0;
    if (!bus) { ++report.exhausted; return false; }
    const int posted = setup(tid, bus, window);
    if (!posted && deferred && readyForBa(mac)) {
      unsentBus = bus;
      unsentTid = tid;
      unsentWindow = window;
      unsentSsn = ssn;
      *deferred = true;
    }
    if (posted != 1) return false;
    a = {now, window, ssn, true};
    ++report.negotiated;
    return readyForBa(mac);
  }

  void posted(Action a, int rc, uint32_t firstEvent, uint64_t now)
  {
    if (a == None || !rc) return;  // out of credits, no command posted
    if (rc < 0) { finish(true); return; }
    if (a == Create) {
      ++report.creates;
      cursor = firstEvent;
      state = Creating;
      until = now + 1000u;
    } else {
      ++report.deletes;
      state = Deleting;
      until = now + 350u;
    }
  }

  bool onDelete(uint32_t vdev, const uint8_t *mac)
  {
    if (state != Deleting || vdev != kAwdlVdevId || !bytesEqual(target, mac, 6)) return false;
    if (!seenDelete) ++report.deleted;
    seenDelete = true;
    return true;
  }

  // Reconstruct only the outer header when HW has already removed LLC.
  // Check both MAC addresses, the non-DS BSSID, AST and subheader before
  // using the inner EtherType. Nothing from another peer can enter en0
  // just because a descriptor says Ethernet II.
  static uint32_t reconstruct(const uint8_t *desc, const uint8_t *eth, uint32_t n,
                              uint8_t *out, uint32_t cap)
  {
    const bool qos = desc[kRxMpduFc] == 0x88u;
    const uint32_t h = qos ? 26u : 24u;
    if (n < 22u || n > kAwdlFrameMax || h + 8u + n - 14u > cap ||
        !bytesEqual(eth, desc + kRxMpduAddr1, 6) || !bytesEqual(eth + 6, desc + kRxMpduAddr2, 6) ||
        eth[12] != 8u || eth[13] != 0u || eth[14] != 3u || eth[15] != 4u ||
        eth[18] || eth[19] || eth[20] != 0x86u || eth[21] != 0xddu) return 0;
    if (qos && (!(dpdetail::get32(desc + kRxMpduInfo4) & 0x80u) || (desc[kRxMpduQos] & 0x80u))) return 0;
    piano_awdl_memcpy(out, desc + kRxMpduFc, 24);
    if (qos) piano_awdl_memcpy(out + 24, desc + kRxMpduQos, 2);
    piano_awdl_memcpy(out + h, kAwdlLlcSnap, 8);
    piano_awdl_memcpy(out + h + 8u, eth + 14, n - 14u);
    return h + 8u + n - 14u;
  }

  void deliverMonitor(AwdlHwRuntime &rt, const uint8_t *data, uint32_t n, uint32_t phy, uint64_t now)
  {
    uint32_t accepted = 0;
    if (rt.receiveDot11Data(data, n, now, phy, &accepted)) observeTcp(rt.ethDecapScratch, accepted);
  }

  const AwdlBaPeer *orderedPeer(const AwdlHwRuntime &rt, uint64_t now) const
  {
    if (mode != 6 || !readyForBa(target) || !rt.configuredEnabled || rt.quiescing || now >= expires) return nullptr;
    const int idx = rt.ba.findPeer(target);
    if (idx < 0 || rt.ba.peers[idx].kickoutPending || !rt.ba.peers[idx].baRxOk) return nullptr;
    return &rt.ba.peers[idx];
  }

  void serviceOrder(AwdlHwRuntime &rt, MonitorOrder &order, uint64_t now, bool enabled)
  {
    if (mode != 6) return;
    if (!enabled || !rt.configuredEnabled || rt.quiescing) { order.drop(); return; }
    order.service(now, orderedPeer(rt, now), [&](const uint8_t *p, uint32_t n, uint32_t phy) {
      deliverMonitor(rt, p, n, phy, now);
    });
  }

  bool receive(AwdlHwRuntime &rt, const uint8_t *desc, const uint8_t *frame, uint32_t n,
               uint32_t decap, bool monitor, uint64_t now, MonitorOrder *order = nullptr)
  {
    if (!desc || !frame || n < 14u || !rt.macValid) return false;
    const uint32_t flags = dpdetail::get32(desc + kRxMpduInfo4);
    const bool valid = (flags & kRxMpduHeaderValid) == kRxMpduHeaderValid;
    const bool ast = (getLe16(desc + kRxMpduInfo3) & kRxMpduAstValid) != 0;
    const bool match = ast && seenMap && !seenUnmap && getLe16(desc + kRxDescPeerId) == peerId;
    const bool direct = (desc[kRxMpduFc] == 8u || desc[kRxMpduFc] == 0x88u) &&
                        !(desc[kRxMpduFc + 1u] & 0xc7u) && !(desc[kRxMpduSeqCtrl] & 15u) &&
                        bytesEqual(desc + kRxMpduAddr3, kPianoAwdlBssid, 6);
    const bool ours = bytesEqual(desc + kRxMpduAddr1, rt.selfMac, 6);
    const bool fromTarget = state != Idle && state != Fault && bytesEqual(desc + kRxMpduAddr2, target, 6);
    if (valid && direct && match && ours && fromTarget) {
      if (dpdetail::get32(desc + kRxMpduInfo5) & kRxMpduAmpdu) ++report.aggregate;
      if (desc[kRxMpduFc + 1u] & 8u) ++report.retries;
      if (decap == kRxDecapNativeWifi) ++report.nativeWifi;
      if (desc[kRxMpduFc] == 0x88u) {
        ++report.qos;
        if (flags & 0x80u) observeSeq(desc[kRxMpduQos] & 15u, getLe16(desc + kRxMpduSeqCtrl) >> 4);
      } else observeSeq(16, getLe16(desc + kRxMpduSeqCtrl) >> 4);
    }
    if (monitor) {
      if (!isAwdlDataFrame(frame, n) || state == Idle || state == Fault ||
          !bytesEqual(frame + 4, rt.selfMac, 6) || !bytesEqual(frame + 10, target, 6)) return false;
      ++report.raw;
      if (valid && direct && ours && fromTarget) ++report.full;
      if (ast) ++report.ast;
      if (match) ++report.matches;
      if (order && mode == 6 && valid && direct && ours && fromTarget && match &&
          decap == kRxDecapNativeWifi && desc[kRxMpduFc] == 0x88u && (flags & 0x80u) &&
          !(desc[kRxMpduQos] & 0x80u) && !(desc[kRxMpduFc + 1] & 4u) && n <= kAwdlFrameMax) {
        const auto *ba = orderedPeer(rt, now);
        if (ba) return order->push(*ba, desc[kRxMpduQos] & 15u, getLe16(desc + kRxMpduSeqCtrl) >> 4u,
            frame, n, dpdetail::get32(desc + kRxDescInfo12), now,
            [&](const uint8_t *p, uint32_t bytes, uint32_t phy) { deliverMonitor(rt, p, bytes, phy, now); });
      }
      return false;  // normal validated raw path
    }
    const bool ethernet = decap == kRxDecapEthernet || decap == kRxDecap8023;
    if (!match && !ours && !direct && !(ethernet && bytesEqual(frame, rt.selfMac, 6))) return false;
    if (ethernet) ++report.ethernet;
    else ++report.native;
    if (state != Mapped || cancel || !valid || !match || !direct || !ours || !fromTarget ||
        !rt.configuredEnabled || rt.quiescing || now >= expires) { ++report.rejected; return true; }
    const uint8_t *dot = frame;
    uint32_t bytes = n;
    if (decap == kRxDecapEthernet) {
      dot = rt.dot11Scratch;
      bytes = reconstruct(desc, frame, n, rt.dot11Scratch, sizeof(rt.dot11Scratch));
    } else if (decap == kRxDecapRaw) {
      bytes -= 4u;
    } else if (decap != kRxDecapNativeWifi) {
      bytes = 0;
    }
    if (isAwdlDataFrame(dot, bytes) && bytesEqual(dot + 4, rt.selfMac, 6) &&
        bytesEqual(dot + 10, target, 6) && rt.receiveDot11Data(dot, bytes, now, dpdetail::get32(desc + kRxDescInfo12)))
      ++report.delivered;
    else ++report.rejected;
    return true;
  }
};

// An opt-in lease for a local TCP stream. The network callback may only
// leave an address and a timestamp. All firmware work still runs on the
// radio thread through DirectPeer, including normal DELBA and unmap.
struct StreamPolicy {
  static constexpr uint32_t kMode = 254u, kLeaseMs = 15000u, kFreshMs = 1000u, kSetupHoldMs = 200u;
  // One sample per turn, using the previous decision for the elapsed
  // interval. Host time estimates only, not physical airtime.
  struct Timing {
    enum State { Empty, OffChannel, PeerWait, Full, Ready, Count };
    uint64_t us[Count] = {}, lastUs = 0;
    State lastState = Empty;
    uint32_t mismatch = 0;
    void sample(uint64_t nowUs, bool enabled, State state)
    {
      if (enabled && lastUs && nowUs > lastUs && nowUs - lastUs <= 100000u)
        us[lastState] += nowUs - lastUs;
      lastUs = enabled ? nowUs : 0u;
      lastState = state;
    }
  } timing;
  uint32_t observed = 0, starts = 0, renewals = 0, noSpace = 0;
  uint8_t candidate[6] = {};
  uint64_t last = 0, retry = 0;
  bool pending = false, provisional = false;

  // A newly discovered peer can miss several SYNs before a first
  // connection escalates the sparse idle schedule. Compare against the
  // usual schedule under identical conditions. Only the opt-in profile
  // can start a single, non-renewable interval. No peer mapping or data
  // transmission here. Channel selection and STA preemption stay intact.
  static void firstWindow(AwdlHwRuntime &rt, uint64_t nowUs, bool idle)
  {
    auto &o = rt.roc.opens;
    const uint64_t now = nowUs / 1000u;
    if (!o.session || o.syn.count || o.queued.count || !rt.configuredEnabled || rt.quiescing ||
        !rt.protoInited || !rt.macValid || rt.operMode != kModeUserBridge ||
        (rt.filter.mode != 176u && !rt.filter.openWindow()) || now < o.start || now - o.start >= 8000u)
      return;
    auto &proto = rt.proto;
    if (!proto.enabled || !proto.sync_enabled) return;
    if (!o.active && nw_awdl_proto_is_escalated(&proto, now)) o.active = o.tick(now);
    if (o.common || proto.peer_count != 1u || now < o.nextCheck) return;
    o.nextCheck = now + 16u;
    for (const auto &peer : proto.peers) {
      if (!peer.in_use || peer.last_seen_ms < o.start || now < peer.last_seen_ms ||
          now - peer.last_seen_ms >= 250u || !DirectPeer::live(proto, peer.mac, now)) continue;
      if (!o.synced) o.synced = o.tick(now);
      if (!nw_awdl_proto_is_master(&proto) &&
          (!proto.has_master_sync || !bytesEqual(proto.election.master_addr, peer.mac, 6u))) return;
      uint32_t freq = 0, wait = 0;
      const uint32_t dwell = nw_awdl_proto_peer_social_window(&proto, peer.mac, nowUs, false, &freq, &wait);
      if (!dwell || freq < 5000u || !isSocialFreq(freq)) return;
      o.common = o.tick(now);
      o.waitMs = wait;
      o.dwellMs = dwell;
      if (!idle || !rt.filter.openWindow() || o.active || rt.txCount || rt.afCount ||
          rt.roc.dataTimeouts || rt.roc.teardownWanted) return;
      proto.escalate_until_ms = now + NW_AWDL_ESCALATION_HOLD_MS;
      o.early = o.active = o.common;
      return;
    }
  }

  // A peer can cache the first HT advertisement well before the SYN.
  // Do not change TX policy or BA admission when announcing RX support.
  static void advertise(nw_awdl_proto &proto, unsigned chains, bool enabled, uint32_t manual, const TxPolicy &tx)
  {
    const bool autoRx = enabled && !manual;
    proto.rx_ht_two_streams = chains == 2u && (autoRx || tx.rxTwoStreams);
    proto.rx_ht_ampdu64 = proto.rx_ht_two_streams && (autoRx || tx.rxAmpdu64);
    proto.rx_vht20 = false;
  }

  // The firmware advertises the maximum A-MPDU exponent as a number.
  // Require the matching receiver features and actual 5 GHz dwell.
  static bool vht20(const nw_awdl_proto &proto, RxFilter filter, uint32_t freq, uint32_t caps)
  {
    constexpr uint32_t features = kDot11VhtCapRxLdpc | kDot11VhtCapRxStbc1;
    static_assert(NW_AWDL_VHT20_CAPS == (features | (3u << kDot11VhtCapAmpduShift)));
    return filter.vht20() && proto.rx_ht_two_streams && proto.rx_ht_ampdu64 &&
           freq >= 5000u && isSocialFreq(freq) && (caps & features) == features &&
           ((caps & kDot11VhtCapAmpduMask) >> kDot11VhtCapAmpduShift) >= 3u;
  }

  // Use the existing follower cadence only with a backlog of stream
  // traffic and recent contact with the elected master. Never defer PSF.
  static bool deferMif(const AwdlHwRuntime &rt, const DirectPeer &p, uint64_t now)
  {
    const auto &proto = rt.proto;
    if (!active(p, now) || rt.txCount < 8u || rt.afCount || !proto.last_mif_ms ||
        now < proto.last_mif_ms || now - proto.last_mif_ms >= NW_AWDL_SLAVE_MIF_PERIOD_MS ||
        !DirectPeer::live(proto, p.target, now) || !bytesEqual(proto.election.master_addr, p.target, 6) ||
        nw_awdl_proto_is_master(&proto)) return false;
    const auto &s = rt.txRing[rt.txHead];
    if (s.len < 74u || !p.readyForBa(s.frame) || s.frame[20] != 6u ||
        (s.frame[67] & 0x17u) != 0x10u || rt.localWindow.scale(s.frame, s.len, now) == LocalWindow::kUnknown)
      return false;
    for (const auto &peer : proto.peers)
      if (peer.in_use && bytesEqual(peer.mac, p.target, 6))
        return peer.has_sync && peer.has_chanseq && now >= peer.last_seen_ms && now - peer.last_seen_ms < 250u;
    return false;
  }

  static bool linkLocal(const uint8_t *ip, const uint8_t *mac)
  {
    return ackWord(ip) == 0xfe800000u && !ackWord(ip + 4) &&
           ip[8] == (mac[0] ^ 2u) && bytesEqual(ip + 9, mac + 1, 2) &&
           ip[11] == 0xff && ip[12] == 0xfe && bytesEqual(ip + 13, mac + 3, 3);
  }

  // Validate a pure TCP ACK from an already checked link-local pair.
  // Include the IPv6 pseudo-header. No extension headers or fragments.
  static bool wireAck(const uint8_t *f, uint32_t n)
  {
    if (!f || n < 74u || n > 114u || f[12] != 0x86 || f[13] != 0xdd || (f[14] >> 4u) != 6 ||
        f[20] != 6u || (f[66] & 15u) || 4u * (f[66] >> 4u) != n - 54u ||
        uint32_t(f[18]) * 256u + f[19] != n - 54u || (f[67] & 0x3fu) != 0x10u) return false;
    uint32_t sum = n - 54u + 6u;
    for (uint32_t i = 22u; i < n; i += 2u) sum += uint32_t(f[i]) * 256u + f[i+1u];
    while (sum >> 16u) sum = (sum & 0xffffu) + (sum >> 16u);
    return sum == 0xffffu;
  }

  static void noteRate(DirectPeer &p, const AwdlHwRuntime &rt, const AwdlEthSlot &s, uint64_t now)
  {
    const auto *f = s.frame;
    const uint32_t n = s.len;
    if (n < 74u || n > kAwdlEthMax || !rt.configuredEnabled || rt.quiescing || !rt.macValid ||
        !rt.protoInited || rt.operMode != kModeUserBridge || !active(p, now) || p.mode != 6u ||
        !p.mappedMs || s.queuedMs < p.mappedMs || now < s.queuedMs || now - s.queuedMs >= kFreshMs ||
        !p.readyForBa(f + 6) || !bytesEqual(f, rt.selfMac, 6) || f[12] != 0x86u || f[13] != 0xddu ||
        (f[14] >> 4u) != 6u || f[20] != 6u || uint32_t(f[18]) * 256u + f[19] != n - 54u ||
        !linkLocal(f + 22, p.target) || !linkLocal(f + 38, rt.selfMac) || !(f[54] | f[55]) ||
        !(f[56] | f[57]) || (f[66] & 15u) || (f[67] & 0x37u) != 0x10u) return;
    const uint32_t hdr = 4u * (f[66] >> 4u);
    if (hdr < 20u || hdr > n - 54u) return;
    const bool ack = hdr == n - 54u && !(f[67] & 8u);
    const bool full = n >= 1200u;
    auto &r = p.received;
    if (r.packets == ~0u) return;
    ++r.packets;
    if (ack) ++r.acks;
    if (full) ++r.full;
    if (((s.rxPhy >> 8u) & 15u) != 3u || ((s.rxPhy >> 18u) & 7u)) return;
    ++r.vht;
    if (((s.rxPhy >> 24u) & 127u) != 3u) return;
    if (ack) ++r.ack2;
    if (full) ++r.full2;
    if (!ack || rt.filter.mode != RxFilter::kVhtStation || rt.activePeerCount() != 1u ||
        !wireAck(f, n)) return;
    for (const auto &entry : rt.proto.peers) {
      if (!entry.in_use || !bytesEqual(entry.mac, p.target, 6u)) continue;
      if (!entry.has_ht || entry.ht_rx_mcs != 0xffffu || !entry.has_vht) { r.valid2 = 0; return; }
      if (r.advertised != entry.vht_caps || r.rxMap != entry.vht_rx_mcs) {
        r.advertised = entry.vht_caps;
        r.rxMap = entry.vht_rx_mcs;
        r.valid2 = 0;
      }
      ++r.valid2;
      break;
    }
  }

  bool note(const AwdlHwRuntime &rt, const uint8_t *eth, uint32_t n, uint64_t now)
  {
    if (!eth || n < 74u || !rt.configuredEnabled || !rt.protoInited || !rt.macValid || rt.quiescing ||
        rt.operMode != kModeUserBridge || (eth[0] & 3u) != 2u || !bytesEqual(eth + 6, rt.selfMac, 6) ||
        eth[12] != 0x86 || eth[13] != 0xdd || (eth[14] >> 4) != 6 || eth[20] != 6 ||
        (uint32_t(eth[18]) * 256u + eth[19]) != n - 54u ||
        (eth[66] >> 4) < 5 || (eth[66] >> 4) * 4u > n - 54u ||
        !(eth[54] | eth[55]) || !(eth[56] | eth[57]) ||
        !linkLocal(eth + 22, eth + 6) || !linkLocal(eth + 38, eth) ||
        rt.localWindow.scale(eth, n, now) == LocalWindow::kUnknown ||
        !DirectPeer::live(rt.proto, eth, now)) return false;
    // A validated local SYN or SYN-ACK is the first opportunity to map a
    // receiver. It cannot prolong a lease, even on repeated retransmits.
    const bool reply = (eth[67] & 2u) != 0;
    if (!reply && (eth[67] & 0x15u) != 0x10u) return false;
    if (reply && (((eth[67] & 0x3fu) != 0x12 && (eth[67] & 0x3fu) != 0x02) || (eth[66] & 15u) ||
                  (eth[66] >> 4) * 4u != n - 54u || (pending && !provisional))) return false;
    provisional = reply;
    ++observed;
    piano_awdl_memcpy(candidate, eth, 6);
    last = now;
    pending = true;
    return true;
  }

  // Pre-arm provisional mapping immediately on an incoming link-local TCP SYN
  // from a synchronized peer so hardware REO queues are ready before the peer
  // transmits its first ADDBA Request. Cannot prolong an established lease.
  bool noteRxSyn(const AwdlHwRuntime &rt, const uint8_t *eth, uint32_t n, uint64_t now)
  {
    if (!eth || n < 74u || !rt.configuredEnabled || !rt.protoInited || !rt.macValid || rt.quiescing ||
        rt.operMode != kModeUserBridge || !bytesEqual(eth, rt.selfMac, 6) || (eth[6] & 3u) != 2u ||
        eth[12] != 0x86 || eth[13] != 0xdd || (eth[14] >> 4) != 6 || eth[20] != 6 ||
        (uint32_t(eth[18]) * 256u + eth[19]) != n - 54u || (eth[67] & 0x3fu) != 0x02u ||
        (eth[66] & 15u) != 0u || (eth[66] >> 4) < 5u || (eth[66] >> 4) * 4u != n - 54u ||
        !(eth[54] | eth[55]) || !(eth[56] | eth[57]) ||
        !linkLocal(eth + 22, eth + 6) || !linkLocal(eth + 38, eth) ||
        (pending && !provisional) || !DirectPeer::live(rt.proto, eth + 6, now)) return false;
    provisional = true;
    ++observed;
    piano_awdl_memcpy(candidate, eth + 6, 6);
    last = now;
    pending = true;
    return true;
  }

  void clear(DirectPeer &p)
  {
    if (p.managed) p.cancel = true;
    pending = false;
    piano_awdl_memset(candidate, 0, sizeof candidate);
    last = 0;
  }

  bool turn(DirectPeer &p, const nw_awdl_proto &proto, uint64_t now, bool enabled, bool space, RxFilter filter = {})
  {
    if (!enabled || p.state == DirectPeer::Fault || (p.state != DirectPeer::Idle && !p.managed)) {
      clear(p);
      return false;
    }
    if (!pending || now < last) return false;
    const uint64_t seen = last;
    const bool valid = now - last < kFreshMs && DirectPeer::live(proto, candidate, now);
    const bool same = bytesEqual(p.target, candidate, 6);
    uint64_t selection = (uint64_t(filter.orderHold()) << 56) | (6ull << 48);
    for (unsigned i = 0; i < 6; ++i) selection |= uint64_t(candidate[i]) << (8u * (5u - i));
    pending = false;
    piano_awdl_memset(candidate, 0, sizeof candidate);
    if (!valid) return false;
    if (p.managed) {
      if (!provisional && same && !p.cancel && now < p.expires && seen + kLeaseMs > p.expires) {
        p.expires = seen + kLeaseMs;
        ++renewals;
      }
      return false;
    }
    if (now < retry) return false;
    if (!space) { ++noSpace; retry = now + 30000u; return false; }
    if (!p.request(selection, proto, now)) return false;
    p.expires = seen + (provisional ? kFreshMs : kLeaseMs);
    p.managed = true;
    retry = now + 5000u;
    ++starts;
    return true;
  }

  static bool active(const DirectPeer &p, uint64_t now)
  {
    return p.managed && !p.cancel && now < p.expires &&
           (p.state == DirectPeer::Armed || p.state == DirectPeer::Creating || p.state == DirectPeer::Mapped);
  }

  // A full 4 MiB send buffer takes over six seconds to drain at 5 Mb/s.
  // Give the same bounded grace to a manually selected, mapped stream as
  // to the automatic path. Never let an idle trial extend a peer lease.
  static constexpr uint32_t kBulkTxAgeMs = kLeaseMs / 2u;
  static bool bulkQueue(const DirectPeer &p, const nw_awdl_proto &proto, uint64_t now)
  {
    if (active(p, now)) return true;
    return !p.managed && p.mode == 6 && now < p.expires && p.readyForBa(p.target) &&
           DirectPeer::live(proto, p.target, now);
  }

  // A request can arrive while the nine queues are still being installed.
  // Wait briefly for the real descriptor match. Never infer success here.
  static bool waitForSetup(const DirectPeer &p, const AwdlBaRxEvent &ev, const nw_awdl_proto &proto, uint64_t now)
  {
    if (ev.action != kBaActReq || !ev.immediate || ev.tid >= kBaTids || now < ev.receivedMs ||
        now - ev.receivedMs >= kSetupHoldMs || !DirectPeer::live(proto, ev.sa, now)) return false;
    // A Mac may send its first ADDBA before the local TCP SYN-ACK.
    // Hold only the request. This cannot select a peer or create a route.
    if (p.state == DirectPeer::Idle) return true;
    return active(p, now) && bytesEqual(ev.sa, p.target, 6) && !p.readyForBa(ev.sa);
  }
};

}  // namespace pianowifi::awdl
