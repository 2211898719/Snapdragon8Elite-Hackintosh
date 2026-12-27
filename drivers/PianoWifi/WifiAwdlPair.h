// SPDX-License-Identifier: BSD-2-Clause-Patent
// Explicitly bounded interoperability checks for consecutive TCP
// segments per QoS MPDU. Keep the original packets until both the radio
// and the selected TCP peer acknowledge them. No TX BA negotiation.
#pragma once
#include "WifiAwdlPeer.h"

namespace pianowifi::awdl {

// For a selected series only. Allocate in unused alignment padding
// immediately before the normal station pool. If it does not fit,
// leave the arena and every station/peer allocation exactly as before.
struct MsduPages {
  static constexpr unsigned kBase = 4u, kSlots = 8u;
  static constexpr uint32_t kStride = 2u * kAwdlPairDmaBytes;
  static constexpr uint32_t kBytes = kSlots * kStride;
  static_assert(kBase >= kAwdlPairPages && kSlots <= kAwdlTxPipelineSlots &&
                kStride > AwdlTxPair::kVhtLimit + 4u && kReoPoolBytes % kBytes == 0);
  uint8_t *va = nullptr;
  uint64_t bus = 0;
  unsigned count = 0;

  bool plan(Arena &a)
  {
    if (va || bus || count || !a.va || !a.bus || a.used > a.bytes || a.bus > ~uint64_t(0) - a.bytes) return false;
    const uint64_t end = a.bus + a.used;
    const uint64_t before = (0ull - end) & (arenaAlign(kReoPoolBytes) - 1u);
    if (before + kReoPoolBytes > a.bytes - a.used) return false;
    for (unsigned n = kSlots; n >= kBase; n /= 2u) {
      const uint32_t bytes = n * kStride;
      const uint64_t gap = (0ull - end) & (arenaAlign(bytes) - 1u);
      if (gap + bytes > before) continue;
      va = arenaAlloc(a, bytes, &bus);
      if (va) count = n;
      return va != nullptr;
    }
    return false;
  }

  uint64_t address(unsigned i) const
  {
    if (count != kBase && count != kSlots) return 0;
    const uint32_t bytes = count * kStride;
    if (!va || !bus || (bus & (bytes - 1u)) || bus > ~uint64_t(0) - bytes || i >= count) return 0;
    return bus + i * kStride;
  }

  uint64_t isolatedAddress(unsigned i = 0) const
  {
    static_assert(AwdlTxPair::kIsolatedBytes == 2u * kStride);
    if (i >= count / 2u) return 0;
    const auto at = address(2u * i);
    return at && !(at & (AwdlTxPair::kIsolatedBytes - 1u)) && address(2u * i + 1u) == at + kStride ? at : 0;
  }
};

struct PairCheck {
  enum State : uint32_t { Off, Armed, Waiting, Delivered, Refused, Expired, Cancelled, Listening };
  State state = Off;
  uint32_t attempts = 0, posted = 0, completed = 0, confirmed = 0, failed = 0;
  uint32_t bytes = 0, sequence = 0, end = 0, reply = 0;
  uint64_t until = 0, deadline = 0;
  uint32_t limit = 0, delivered = 0, payloadBytes = 0, waitMs = 0, longestMs = 0;
  struct Flight {
    uint32_t head = 0, sequence = 0, end = 0, desc = 0;
    uint64_t sent = 0, startedUs = 0;
    uint64_t dwell = 0;
    uint32_t errors = 0, bucket = 0, scan = 0;
    uint16_t lengths[AwdlTxPair::kMaxParts] = {};
    bool radio = false, tcp = false, dataCommand = false;
  };
  Flight ring[MsduPages::kSlots] = {};
  uint32_t first = 0, used = 0, depth = 0, peak = 0, ackEvents = 0;
  struct Radio {
    unsigned peak = 0, samples = 0;
    uint64_t totalUs = 0, longestUs = 0;
    // Union of the in-flight intervals, including unsuccessful events.
    // This is host-observed time with at least one outstanding command,
    // not a measurement of physical airtime. Count empty gaps separately.
    uint64_t firstUs = 0, startUs = 0, endUs = 0, busyUs = 0;
    uint64_t gapsUs = 0, longestGapUs = 0, longGapsUs = 0;
    uint32_t gaps = 0, longGaps = 0;
    bool invalid = false;

    void begin(uint64_t t)
    {
      if (invalid || !t || t < endUs || startUs) { invalid = true; return; }
      if (!firstUs) firstUs = t;
      else {
        const uint64_t gap = t - endUs;
        ++gaps;
        gapsUs += gap;
        if (gap > longestGapUs) longestGapUs = gap;
        if (gap >= 10000u) { ++longGaps; longGapsUs += gap; }
      }
      startUs = t;
    }

    void finish(uint64_t t)
    {
      if (invalid || !startUs || t < startUs) { invalid = true; return; }
      busyUs += t - startUs;
      endUs = t;
      startUs = 0;
    }

    uint64_t span() const
    {
      return !invalid && !startUs && firstUs && endUs >= firstUs ? endUs - firstUs : 0;
    }
  } radio;

  // Durations within the selected flow only. No peer identifiers or
  // absolute clocks are exported. A train is uninterrupted when, after
  // the preceding successful completion, another command was outstanding.
  struct Timing {
    uint64_t firstMs = 0, tailMs = 0, replyMs = 0;
    uint32_t lead = 0, tail = 0, tailEnd = 0;
    uint64_t lastUs = 0, lastTsf = 0;
    uint32_t intervals = 0, hostUs = 0, fast = 0, slow = 0;
    uint32_t high = 0, cross = 0, roll = 0;

    // Count groups using any of the four upper bits, or crossing
    // either boundary inside one group. Never export a sequence.
    void sequence(uint16_t first, uint32_t count)
    {
      if (count < 2u || count > AwdlTxPair::kMaxParts) return;
      const uint32_t last = first + count - 1u;
      high += last > 4095u;
      cross += (first >> 12u) != (last >> 12u);
      roll += last > 65535u;
    }
    uint32_t stamped = 0, correlated = 0, stampUs = 0, matchingUs = 0;
    uint32_t lastPpdu = 0, identified = 0, equalIds = 0, consecutive = 0, separated = 0;

    void ordinary(bool after, uint32_t next, uint64_t now)
    {
      if (!after) {
        if (!lead) firstMs = now;
        ++lead;
      } else {
        ++tail;
        tailMs = now;
        tailEnd = next;
        replyMs = 0;
      }
    }

    void posting() { tail = tailEnd = 0; tailMs = replyMs = 0; }

    void finish(uint64_t t, uint64_t stamp, bool good, bool more, uint32_t ppdu = 0)
    {
      if (good && ppdu) ++identified;
      if (good && stamp) ++stamped;
      if (good && lastUs && t >= lastUs && t - lastUs <= 150000u) {
        // Report counts only. Other traffic and wraps may separate
        // identifiers, so a gap does not imply a missing completion.
        if (lastPpdu && ppdu) {
          if (ppdu == lastPpdu) ++equalIds;
          else if (ppdu == lastPpdu + 1u) ++consecutive;
          else ++separated;
        }
        ++intervals;
        const uint32_t gap = uint32_t(t - lastUs);
        hostUs += gap;
        fast += gap < 1000u;
        slow += gap >= 2000u;
        if (lastTsf && stamp > lastTsf && stamp - lastTsf <= 150000u) {
          ++correlated;
          stampUs += uint32_t(stamp - lastTsf);
          matchingUs += gap;
        }
      }
      lastUs = good && more ? t : 0;
      lastPpdu = good && more ? ppdu : 0;
      lastTsf = lastUs ? stamp : 0;
    }

    static uint32_t delta(uint64_t a, uint64_t b)
    {
      return a && b >= a && b - a <= 45000u ? uint32_t(b - a) : 0u;
    }
  } timing;

  // Pure, checksummed feedback on the selected flow that did not match
  // a new submitted end. Count only. Neither a partial ACK nor a SACK
  // block can release any of the retained originals.
  struct Feedback {
    struct Sample {
      uint32_t before = 0, head = 0, inside = 0, beyond = 0, sack = 0, missing = 0;

      void note(uint32_t firstSeq, uint32_t lastEnd, uint32_t ack, bool holes)
      {
        const uint32_t offset = ack - firstSeq;
        if (offset >= 0x80000000u) {
          ++before;
          const uint32_t distance = firstSeq - ack;
          if (distance <= (1u << 23) && (!missing || distance < missing)) missing = distance;
        } else if (!offset) ++head;
        else if (offset <= lastEnd - firstSeq) ++inside;
        else ++beyond;
        if (holes) ++sack;
      }
    } current, last;
    uint32_t deadlines = 0, outstanding = 0, pendingRadio = 0;

    static bool hasSack(const uint8_t *f, uint32_t n)
    {
      if (!f || n < 74u || n > 114u || 4u * (f[66] >> 4u) != n - 54u) return false;
      for (unsigned off = 74u; off < n;) {
        const uint8_t kind = f[off++];
        if (!kind) return false;
        if (kind == 1u) continue;
        if (off >= n) return false;
        const uint8_t len = f[off++];
        if (len < 2u || len - 2u > n - off) return false;
        if (kind == 5u && len >= 10u && len % 8u == 2u) return true;
        off += len - 2u;
      }
      return false;
    }
  } feedback;

  // Classify only the empty intervals between consecutive aggregate
  // submissions. Ignore time after the final completion, even when the
  // ordinary transfer continues. A sample describes the previous turn.
  struct Pauses {
    enum Reason : unsigned { Unseen, NoQueue, PeerAway, OffChannel, ShortTail, Feedback, Ordinary, Ready, Count };
    uint64_t tick = 0, lastPlan = 0;
    uint32_t pending[Count] = {}, total[Count] = {};
    Reason why = Unseen;
    bool invalid = false;
    // Five GHz social, same as station, 2.4 GHz social, idle, other.
    uint32_t plan[5] = {}, snapshots = 0;
    // Classify the station portion separately. These are observations
    // only. A matching number cannot by itself authorize another ROC.
    uint32_t classes[5] = {}, standard = 0, allowed = 0, recent = 0;
    uint32_t social[5] = {}, shape[7] = {}, aligned = 0;
    uint32_t possible = 0, projectedUs = 0, pendingUs = 0;
    bool projecting = false;
    // Separate the first four submissions and first four after a gap
    // of at least 10 ms from the rest, even in a partially filled run.
    uint32_t posts[3] = {}, errors[3] = {}, position = 0;
    unsigned bucket = 0;

    void begin(uint64_t t)
    {
      if (tick || !t) { invalid = true; return; }
      tick = t;
      why = Unseen;
    }

    void decide(uint64_t t, Reason next, bool common = false)
    {
      if (!tick || invalid) return;
      if (t < tick || t - tick > 45000000u || next >= Count) { invalid = true; return; }
      pending[why] += uint32_t(t - tick);
      if (projecting) pendingUs += uint32_t(t - tick);
      why = next;
      projecting = common && next == PeerAway;
      tick = t;
    }

    unsigned post(uint64_t t, uint64_t previous, bool first)
    {
      if (!first && tick && !invalid) {
        decide(t, Unseen);
        if (!invalid) {
          for (unsigned i = 0; i < Count; ++i) {
            total[i] += pending[i];
            pending[i] = 0;
          }
          tick = 0;
          projectedUs += pendingUs;
          pendingUs = 0;
          if (previous && t >= previous && t - previous >= 10000u) { position = 0; bucket = 1; }
        }
      }
      if (position++ >= 4u) bucket = 2u;
      ++posts[bucket];
      return bucket;
    }

    static bool permitted(const RegChannel &r, uint32_t station)
    {
      return station >= 5000u && r.freq == station && !isSocialFreq(station) &&
             nw_awdl_is_supported_channel(station) && r.allowed && !r.radar && !r.passive &&
             r.powerDbm >= 0 && r.maxBwMhz >= 20u;
    }

    static bool synchronizedPlan(const nw_awdl_proto &proto, const nw_awdl_peer &p, uint64_t t)
    {
      const uint64_t now = t / 1000u;
      return p.in_use && p.has_sync && p.has_chanseq && p.chanseq_ms &&
             now >= p.chanseq_ms && now - p.chanseq_ms < 250u && proto.enabled && proto.sync_enabled &&
             p.last_sync_rx_ts_us && t >= p.last_sync_rx_ts_us && t - p.last_sync_rx_ts_us < 250000u &&
             p.last_sync_seq && proto.last_diff_sync_seq == p.last_sync_seq && t >= proto.aw_epoch_us &&
             proto.has_master_sync && !nw_awdl_proto_is_master(&proto) && proto.peer_count == 1u &&
             bytesEqual(p.mac, proto.election.master_addr, 6u) && bytesEqual(p.mac, proto.election.sync_addr, 6u);
    }

    static bool fresh(const nw_awdl_proto &proto, const nw_awdl_peer &p, uint64_t t)
    {
      return p.chanseq_standard && synchronizedPlan(proto, p, t);
    }

    static bool shared(const nw_awdl_proto &proto, const uint8_t *mac, uint64_t t, uint32_t station)
    {
      if (t > ~uint64_t(0) - 20000u || station < 5000u || isSocialFreq(station) ||
          !nw_awdl_is_supported_channel(station)) return false;
      const uint8_t ch = nw_awdl_freq_to_chan(station), op = nw_awdl_freq_to_opclass(station);
      if (!ch || !op) return false;
      for (const auto &p : proto.peers) {
        if (!p.in_use || !bytesEqual(p.mac, mac, 6u)) continue;
        if (!fresh(proto, p, t)) return false;
        const auto a = nw_awdl_proto_slot_at(&proto, t);
        const auto b = nw_awdl_proto_slot_at(&proto, t + 20000u);
        return p.chanseq[a] == ch && p.chanseq[b] == ch &&
               p.chanseq_class[a] == op && p.chanseq_class[b] == op;
      }
      return false;
    }

    void schedule(const nw_awdl_proto &proto, const uint8_t *mac, uint64_t t, uint32_t station,
                  bool usable = false)
    {
      if (lastPlan && (t < lastPlan || t - lastPlan < 32000u)) return;
      lastPlan = t;
      for (const auto &p : proto.peers) {
        if (!p.in_use || !p.has_chanseq || !bytesEqual(p.mac, mac, 6u)) continue;
        const bool clock = synchronizedPlan(proto, p, t);
        const bool synced = clock && p.chanseq_standard;
        aligned += clock;
        if (p.chanseq_encoding == 0xffu) ++shape[0];
        else for (unsigned j = 0; j < 6; ++j) shape[1 + j] += (p.chanseq_shape >> j) & 1u;
        standard += p.chanseq_standard;
        allowed += usable;
        recent += synced;
        for (unsigned i = 0; i < NW_AWDL_CHANSEQ_LEN; ++i) {
          const auto c = p.chanseq[i];
          const uint32_t freq = c ? nw_awdl_chan_to_freq(c) : 0u;
          const unsigned k = !c ? 3u : (freq >= 5000u && isSocialFreq(freq)) ? 0u :
                             (station && freq == station) ? 1u : c == 6u ? 2u : 4u;
          ++plan[k];
          if (!k) {
            const auto op = p.chanseq_class[i];
            const bool same = op && op == nw_awdl_freq_to_opclass(freq);
            ++social[!op ? 0u : same ? 1u : op == 128u ? 2u : op == 124u ? 3u : 4u];
          }
          if (k == 1u) {
            const auto op = p.chanseq_class[i];
            const bool same = op && op == nw_awdl_freq_to_opclass(station);
            ++classes[!op ? 0u : same ? 1u : op == 128u ? 2u : op == 116u || op == 117u ? 3u : 4u];
            possible += same && usable && synced;
          }
        }
        ++snapshots;
        return;
      }
    }
  } pauses;
  uint32_t discarded = 0, noAck = 0, other = 0, nearEnd = 0;
  // Only the recovery selector may resume after a known radio failure.
  // Never retry a DMA frame. All originals in a failed window remain
  // queued, even those with a successful individual completion.
  struct Recovery {
    static constexpr unsigned kMaxCycles = 8u, kMinGroups = 16u, kWitnesses = 16u;
    bool enabled = false, draining = false, guard = false;
    uint32_t lateWindows = 0, lateGroups = 0;
    uint32_t cycles = 0, groups = 0, proofs = 0, resumed = 0, baseline = 0;
    uint32_t next = 0, fresh = 0, witness[kWitnesses] = {};
    bool ordinary() const { return cycles != resumed; }
    bool pending() const { return cycles != proofs; }
    // Record exact ends of contiguous ordinary submissions. The
    // outstanding window must be followed by four *new* segments.
    void record(uint32_t bytes, uint32_t end)
    {
      const bool beyond = next - end < (1u << 23);
      next += bytes;
      if (beyond) {
        ++fresh;
        if (fresh >= 4u) witness[(fresh - 4u) % kWitnesses] = next;
      }
    }
    bool accepts(uint32_t ack) const
    {
      if (!pending() || fresh < 4u) return false;
      for (unsigned i = 0; i < kWitnesses && i <= fresh - 4u; ++i)
        if (witness[i] == ack) return true;
      return false;
    }
  } recovery;
  bool blocked = false;
  uint16_t port = 0, remote = 0;
  bool extended = false, multiWindow = false, isolated = false, dataSeries = false;
  unsigned parts = 2u;
  uint8_t peer[6] = {};
  // Optional comparison on one selected return. Keep the first complete
  // recovery interval at five parts, then drain it before changing the
  // buffer stride. The first wider submission must succeed on its own.
  struct Step {
    static constexpr unsigned kProof = Recovery::kMinGroups;
    static bool bound(unsigned n) { return n == kProof + 1u || n == 2u * kProof || n == 4096u; }
    static bool size(unsigned n) { return n == 6u || n == 7u; }
    uint32_t target = 0, posted = 0, delivered = 0, payload = 0;
    bool advanced = false, reverted = false;
    bool canAppend(unsigned sent) const
    {
      if (!target || reverted) return true;
      return advanced ? delivered != 0 : sent < kProof;
    }
  } step;

  // Test whether the two documented command paths overlap. A single
  // management command must finish first. Submit one data command after
  // the second management command, then drain both before alternating.
  // The buffers, credit checks, channel and maximum depth do not change.
  struct Mix {
    bool enabled = false;
    uint32_t data = 0, ok = 0, fail = 0, delivered = 0, overlap = 0, reordered = 0;
    static bool bound(uint32_t n) { return n == 3u || n == 16u || n == 4096u; }
    bool next(uint32_t n) const { return enabled && n >= 2u && !(n & 1u); }
  } mix;
  bool nextDataCommand() const { return dataSeries || mix.next(posted); }

  // A single, explicitly selected peer may prove a bulk flow without a
  // caller-supplied port. Never learn from discovery, a SYN alone or an
  // unrelated receive counter. All proof data dies with the selection.
  struct Flow {
    static constexpr uint32_t kHistory = 32u;
    uint32_t activation = 0;
    uint64_t selected = 0;
    uint64_t mapping = 0, last = 0;
    uint32_t ordinary = 0, acknowledged = 0, reports = 0, errors = 0;
    uint32_t ends[kHistory] = {};
    bool ready() const { return acknowledged >= kHistory && reports >= 4u; }
    bool observe(uint32_t ack)
    {
      for (uint32_t i = ordinary; i > acknowledged && ordinary - i < kHistory; --i) {
        if (ends[(i - 1u) % kHistory] != ack) continue;
        acknowledged = i;
        ++reports;
        return true;
      }
      return false;
    }
  } flow;

  // Keep a cumulative limit so all original accounting and DMA checks
  // still apply across batches. No further batch after a radio failure,
  // a TCP deadline, or an ordinary recovery. Small tests stop after two.
  struct Batches {
    uint32_t size = 0, count = 0, first = 0, proved = 0;
    static bool bound(uint32_t n) { return n == 32u || n == 256u || n == 4096u; }
    uint32_t maximum() const { return size == 4096u ? 8u : 2u; }
    bool valid(uint32_t limit) const
    {
      return bound(size) && count && count <= maximum() && limit == count*size &&
             first == limit-size && proved <= count && proved+1u >= count;
    }
  } batches;

  bool learning() const { return flow.mapping && state == Armed && attempts == batches.first; }

  // Both a preselected return and the idle-configured stream policy
  // start with ordinary traffic. No aggregate is eligible at this point.
  void startReturn(const AwdlHwRuntime &rt, const uint8_t *target, uint64_t now, uint32_t bound,
                   unsigned count = 5u)
  {
    piano_awdl_memcpy(peer, target, 6u);
    flow.activation = rt.roc.opens.session;
    flow.selected = now;
    parts = count;
    isolated = count > AwdlTxPair::kWindowParts;
    extended = recovery.guard = true;
    multiWindow = recovery.enabled = bound > 1u;
    depth = multiWindow ? MsduPages::kBase : 1u;
    limit = bound;
    until = now + 22000u;
    deadline = now + 45000u;
    state = Listening;
  }

  static bool capable(const AwdlHwRuntime &rt, const DirectPeer &p, const uint8_t *mac, uint64_t now,
                      bool full = false, unsigned count = 2u, bool feedback = false, bool largeReturn = false,
                      bool data = false)
  {
    if (data && (!full || !feedback || largeReturn != (count > AwdlTxPair::kWindowParts))) return false;
    if (!AwdlTxPair::limit(count) || !rt.configuredEnabled || rt.quiescing || !rt.protoInited ||
        !rt.macValid || rt.roc.dataTimeouts ||
        (full && !rt.filter.vht20()) ||
        rt.operMode != kModeUserBridge || p.mode != 6 || !StreamPolicy::active(p, now) || !p.readyForBa(mac) ||
        !p.report.matches || !DirectPeer::live(rt.proto, mac, now)) return false;
    for (const auto &ba : rt.ba.peers)
      if (ba.used && bytesEqual(ba.mac, mac, 6u) && (ba.baTxOk || ba.baTxSent || ba.kickoutPending)) return false;
    for (const auto &entry : rt.proto.peers) {
      if (!entry.in_use || !bytesEqual(entry.mac, mac, 6u)) continue;
      // Large one-shot probes need both advertised MPDU capacity and
      // observed VHT20 traffic from this sole mapped peer. Do not infer
      // the actual transmit rate from the receive metadata.
      if (count > 2u || data) {
        const auto &rx = rt.rxStats;
        if (!full || rt.activePeerCount() != 1 || p.report.matches < 32u) return false;
        if (feedback) {
          // Evidence from the new mapping only. A previous download
          // cannot satisfy any part of the return-first experiment.
          const auto &r = p.received;
          if (rt.filter.mode != RxFilter::kVhtStation || (!data && (largeReturn ? count < 6u : count != 5u)) ||
              r.valid2 < 32u ||
              r.valid2 > r.ack2 || r.advertised != entry.vht_caps || r.rxMap != entry.vht_rx_mcs) return false;
        } else if (!rx.hasVht || rx.types[3] < 32u || rx.vht != entry.vht_caps ||
                   rx.vhtRx != entry.vht_rx_mcs || ((rx.lastRate >> 8u) & 15u) != 3u ||
                   ((rx.lastRate >> 18u) & 7u) || ((rx.lastRate >> 24u) & 127u) != 3u) return false;
      }
      const unsigned first = entry.vht_rx_mcs & 3u, second = (entry.vht_rx_mcs >> 2) & 3u;
      return entry.has_ht && entry.ht_rx_mcs == 0xffffu && entry.has_vht &&
             (!full || AwdlTxPair::extendedCap(entry.vht_caps, count)) &&
             (first == 1 || first == 2) && (second == 1 || second == 2);
    }
    return false;
  }

  // Only while the explicitly named peer is mapped and quiet. Learn
  // or select an ephemeral local port. Never output the address or port.
  bool arm(const AwdlHwRuntime &rt, const DirectPeer &p, uint64_t selection, uint64_t now,
           unsigned kind = 0, unsigned pages = 0)
  {
    if (state == Waiting || rt.txCopiedSlot != kAwdlTxRingSlots) return false;
    if (!selection) {
      // Keep the pages unavailable after a missing firmware completion,
      // even across a statistics clear. Only a radio reset frees them.
      const bool unsafe = blocked || posted != completed + failed;
      *this = {};
      blocked = unsafe;
      return true;
    }
    if (kind > 12u || blocked || (kind >= 4u && pages != MsduPages::kBase && pages != MsduPages::kSlots)) return false;
    if (kind == 12u) {
      // Before a fresh connection, remember one explicitly selected
      // peer. Do not map, defer any data, or submit a frame here.
      const unsigned series = unsigned(selection >> 48u);
      if (!now || series < 1u || series > 3u || state != Off || p.state != DirectPeer::Idle ||
          !rt.configuredEnabled || rt.quiescing || !rt.macValid || !rt.protoInited || !rt.proto.enabled ||
          rt.operMode != kModeUserBridge || rt.filter.mode != RxFilter::kVhtStation ||
          rt.txCount || rt.afCount || rt.roc.txInFlightCount || rt.roc.offchanTimeout || rt.roc.dataTimeouts ||
          !rt.roc.opens.session || rt.roc.opens.syn.count || rt.roc.opens.queued.count ||
          rt.activePeerCount() != 1u) return false;
      uint8_t target[6];
      for (unsigned i = 0; i < 6; ++i) target[i] = uint8_t(selection >> (8u * (5u - i)));
      if (!DirectPeer::live(rt.proto, target, now)) return false;
      startReturn(rt, target, now, series == 3u ? 4096u : series == 2u ? 16u : 1u);
      return true;
    }
    if (kind == 10u || kind == 11u) {
      const unsigned series = unsigned(selection >> 48u);
      if ((kind == 10u ? series != 0u : series != 1u && series != 2u) ||
          state != Off || rt.txCount || rt.afCount || rt.roc.txInFlightCount ||
          !p.mappedMs || p.mappedMs > now || p.received.full2 < 32u || rt.roc.offchanTimeout) return false;
      uint8_t target[6];
      for (unsigned i = 0; i < 6; ++i) target[i] = uint8_t(selection >> (8u * (5u - i)));
      if (!capable(rt, p, target, now, true, 5u)) return false;
      piano_awdl_memcpy(peer, target, 6u);
      flow.mapping = p.mappedMs;
      flow.errors = rt.roc.dataFailed;
      parts = 5u;
      extended = recovery.guard = true;
      multiWindow = recovery.enabled = series != 0u;
      depth = series ? MsduPages::kBase : 1u;
      limit = series == 2u ? 4096u : series == 1u ? 16u : 1u;
      until = now + 10000u;
      deadline = series ? now + 45000u : until + 150u;
      state = Armed;
      return true;
    }
    const bool singleLarge = kind == 8u;
    const bool large = singleLarge || kind == 9u;
    const bool many = kind >= 3u;
    const bool burst = kind == 1 || kind == 2 || (kind >= 4u && !singleLarge);
    // The original indices 1..16384 still select small frames. The next
    // 16383 use a fresh page for a single pair of unrestricted MTU segments.
    const unsigned value = unsigned(selection >> 48);
    if (value > 32767u) return false;
    // A separate selector uses bits 13:12 for 3, 4 or 5 parts, the
    // low 12 bits for the ephemeral port index. Only the series control
    // accepts bit 14 to raise the limit from 16 to 4096 submissions.
    if (kind == 3u && (value & 16384u)) return false;
    // Six or seven MSDUs need two contiguous slots each. The one-shot
    // selector still permits only one submission. A separate series
    // selector uses four disjoint pairs of slots and no depth override.
    if (singleLarge && value >= 8192u) return false;
    if (kind == 9u && ((value & 8192u) || pages != MsduPages::kSlots)) return false;
    const unsigned count = many ? (large ? 6u : 3u) + ((value >> 12) & 3u) : 2u;
    if (!AwdlTxPair::limit(count) || (count > AwdlTxPair::kWindowParts) != large) return false;
    const bool high = value > 16384u;
    // A separate control allows 16 or 4096 pairs. Both require the
    // extended capability, even if the first two packets are small.
    const bool full = high || burst || many;
    // The deeper selector alone uses bits 11:10 for 5..8 slots.
    // Keep the full port range of all earlier controls unchanged.
    const unsigned window = kind == 7u ? 5u + ((value >> 10u) & 3u) : MsduPages::kBase;
    if (kind >= 4u && window > pages) return false;
    const unsigned index = many ? value & (kind == 7u ? 1023u : 4095u) : (high ? value - 16384u : value);
    if (state != Off || index == 0 || index > 16384u || rt.txCount || rt.afCount || rt.roc.txInFlightCount) return false;
    uint8_t target[6];
    for (unsigned i = 0; i < 6; ++i) target[i] = uint8_t(selection >> (8u * (5u - i)));
    if (!capable(rt, p, target, now, full, count)) return false;
    extended = full;
    parts = count;
    isolated = large;
    multiWindow = kind >= 4u && !singleLarge;
    recovery.enabled = kind >= 5u && !singleLarge;
    recovery.guard = kind >= 6u;
    limit = burst ? (high ? 4096u : 16u) : 1u;
    depth = multiWindow ? window : (kind == 2 ? kAwdlPairPages : 1u);
    piano_awdl_memcpy(peer, target, 6u);
    port = uint16_t(49151u + index);
    until = now + 10000u;
    deadline = burst ? now + 45000u : until + 150u;
    state = Armed;
    return true;
  }

  static uint32_t payload(const AwdlEthSlot &s)
  {
    if (s.len < 512u || s.len > kAwdlEthMax || s.retried || !isUcTcpData(s.frame, s.len) ||
        (s.frame[67] & ~8u) != 0x10u || (s.frame[66] & 15u)) return 0u;
    return s.len - 54u - 4u * (s.frame[66] >> 4u);
  }

  static uint16_t be16(const uint8_t *a) { return uint16_t((unsigned(a[0]) << 8u) | a[1]); }

  // A series without a port selector additionally needs evidence on the
  // current ROC. Remember exact ends of ordinary packets that have already
  // been submitted. No packet is kept back while waiting for this proof.
  struct Contact {
    static constexpr uint32_t kRecentMs = 12, kEnds = 16;
    struct End { uint32_t next = 0; uint64_t sent = 0; } ends[kEnds] = {};
    uint64_t dwell = 0, last = 0;
    uint32_t scan = 0, errors = 0, n = 0, acked = 0, normalProofs = 0, renewals = 0;

    bool current(const P2pRocEngine &r, uint64_t now) const
    {
      return last && dwell && scan == r.scanSeq && dwell == r.dwellEndMs && r.dataFailed == errors &&
             now >= last && now - last < kRecentMs && r.canSend(now);
    }

    void record(const P2pRocEngine &r, uint32_t seq, uint32_t bytes, uint64_t now)
    {
      if (!r.canSend(now)) return;
      if (scan != r.scanSeq || dwell != r.dwellEndMs || errors != r.dataFailed || n >= 65536u ||
          (n && (seq != ends[(n - 1u) % kEnds].next || now < ends[(n - 1u) % kEnds].sent ||
                 now - ends[(n - 1u) % kEnds].sent >= kRecentMs))) {
        n = acked = 0;
        last = 0;
      }
      dwell = r.dwellEndMs;
      scan = r.scanSeq;
      errors = r.dataFailed;
      ends[n++ % kEnds] = { seq + bytes, now };
    }

    bool report(const P2pRocEngine &r, uint32_t ack, uint64_t now)
    {
      if (!dwell || scan != r.scanSeq || dwell != r.dwellEndMs || errors != r.dataFailed || !r.canSend(now)) return false;
      for (uint32_t i = n; i >= 2u && i > acked && n - i < kEnds; --i) {
        const End &e = ends[(i - 1u) % kEnds];
        if (e.next != ack || now < e.sent || now - e.sent >= kRecentMs) continue;
        acked = i;
        last = now;
        ++normalProofs;
        return true;
      }
      return false;
    }

    void renew(const P2pRocEngine &r, const Flight &f, uint64_t now)
    {
      if (!f.dwell || f.scan != r.scanSeq || f.dwell != r.dwellEndMs || f.errors != r.dataFailed ||
          !r.canSend(now) || now < f.sent || now - f.sent >= kRecentMs) return;
      dwell = f.dwell;
      scan = f.scan;
      errors = f.errors;
      last = now;
      ++renewals;
    }
  } contact;

  bool checkContact() const { return flow.mapping && (multiWindow || flow.activation); }

  void noteOrdinary(const AwdlHwRuntime &rt, const AwdlEthSlot &s, uint64_t now)
  {
    if (!checkContact() || state != Armed || !port || now >= until || !rt.txCount ||
        rt.txHead >= kAwdlTxRingSlots || &s != &rt.txRing[rt.txHead] ||
        s.queuedMs < flow.mapping || s.queuedMs > now || s.len < 1200u) return;
    const uint32_t bytes = payload(s);
    const auto *f = s.frame;
    if (!bytes || !bytesEqual(f, peer, 6u) || !bytesEqual(f + 6, rt.selfMac, 6u) ||
        !StreamPolicy::linkLocal(f + 22, rt.selfMac) || !StreamPolicy::linkLocal(f + 38, peer) ||
        be16(f + 54) != port || be16(f + 56) != remote || ackWord(f + 62) != reply ||
        rt.localWindow.scale(f, s.len, now) == LocalWindow::kUnknown ||
        // Learning has already advanced end through this packet. Once
        // learning stops, reject earlier retransmissions as before.
        (attempts && !learning() && ackWord(f + 58) - end >= (1u << 23))) return;
    timing.ordinary(posted != 0, ackWord(f + 58) + bytes, now);
    contact.record(rt.roc, ackWord(f + 58), bytes, now);
  }

  static bool learnable(const AwdlHwRuntime &rt, const AwdlEthSlot &s, uint64_t now,
                        const uint8_t *target, uint64_t mapping)
  {
    if (!rt.txCount || rt.txHead >= kAwdlTxRingSlots || &s != &rt.txRing[rt.txHead] ||
        s.queuedMs < mapping || s.queuedMs > now || s.len < 1200u || !payload(s)) return false;
    const auto *f = s.frame;
    return bytesEqual(f, target, 6u) && bytesEqual(f + 6u, rt.selfMac, 6u) &&
           StreamPolicy::linkLocal(f + 22, rt.selfMac) && StreamPolicy::linkLocal(f + 38, target) &&
           be16(f + 54) >= 49152u && be16(f + 56) &&
           rt.localWindow.scale(f, s.len, now) != LocalWindow::kUnknown;
  }

  // Called only for the original queue head after a successful ordinary
  // data submission. Bind once to both ports and the reverse TCP sequence.
  // A batch boundary must not move either sequence or switch streams.
  // Reuse the mapping, never the previous ACK history or contact proof.
  bool continueFlow(const AwdlHwRuntime &rt, const DirectPeer &p, const AwdlEthSlot &s, uint64_t now)
  {
    if (state != Delivered || !batches.valid(limit) || batches.count >= batches.maximum() ||
        batches.proved != batches.count || step.target || mix.enabled || dataSeries ||
        parts != 5u || !extended || !multiWindow || isolated || depth != MsduPages::kBase ||
        !flow.activation || flow.activation != rt.roc.opens.session || !flow.mapping ||
        flow.mapping != p.mappedMs || !flow.ready() || !flow.selected || now < flow.selected ||
        now - flow.selected >= 130000u || now >= deadline || now >= until ||
        rt.txCopiedSlot != kAwdlTxRingSlots || rt.roc.txInFlightCount || rt.roc.teardownWanted ||
        rt.roc.offchanTimeout || used || blocked || failed || other || !recovery.enabled ||
        !recovery.guard || recovery.draining || recovery.cycles || recovery.groups ||
        feedback.deadlines || attempts != limit || posted != limit || completed != limit ||
        delivered != limit || confirmed != limit || radio.startUs || radio.invalid || pauses.invalid ||
        !radio.endUs || now < radio.endUs / 1000u || now - radio.endUs / 1000u >= 150u ||
        !capable(rt,p,peer,now,true,5u,true) || !learnable(rt,s,now,peer,flow.mapping) ||
        be16(s.frame+54) != port || be16(s.frame+56) != remote ||
        ackWord(s.frame+58) != end || ackWord(s.frame+62) != reply) return false;
    ++batches.count;
    batches.first = recovery.baseline = limit;
    limit += batches.size;
    flow.ordinary = flow.reports = flow.acknowledged = 0;
    flow.errors = rt.roc.dataFailed;
    flow.last = now;
    contact.n = contact.acked = 0;
    contact.last = 0;
    until = now + 22000u;
    deadline = now + 45000u;
    state = Armed;
    return true;
  }

  // An intervening data error or gap invalidates the run of ordinary
  // submissions. The next segment is still sent through the normal path.
  void learn(const AwdlHwRuntime &rt, const AwdlEthSlot &s, uint64_t now)
  {
    if (!learning() || now >= until || !learnable(rt, s, now, peer, flow.mapping)) return;
    const auto *f = s.frame;
    if (port && (be16(f + 54) != port || be16(f + 56) != remote)) return;
    const uint32_t seq = ackWord(f + 58);
    if (!port) {
      port = be16(f + 54);
      remote = be16(f + 56);
    }
    if (seq != end || reply != ackWord(f + 62) || rt.roc.dataFailed != flow.errors ||
        now < flow.last || now - flow.last >= 1000u) {
      if (batches.first) { state = Cancelled; return; }
      flow.ordinary = flow.reports = flow.acknowledged = 0;
      flow.errors = rt.roc.dataFailed;
    }
    if (flow.ordinary >= 65536u) { state = Refused; return; }
    flow.last = now;
    reply = ackWord(f + 62);
    end = seq + payload(s);
    flow.ends[flow.ordinary++ % Flow::kHistory] = end;
  }

  uint32_t slot(uint32_t i) const
  {
    return (first + i) % (multiWindow && depth >= MsduPages::kBase && depth <= MsduPages::kSlots ?
                          depth : kAwdlPairPages);
  }
  uint32_t page() const { return slot(used); }
  uint32_t offset() const { return parts * used; }
  Flight &at(uint32_t i) { return ring[slot(i)]; }
  const Flight &at(uint32_t i) const { return ring[slot(i)]; }

  bool canAppend() const
  {
    // Even a windowed run must prove the first pair in isolation.
    return state == Waiting && !recovery.draining && delivered > recovery.baseline &&
           used < depth && posted < limit && attempts == posted && step.canAppend(posted) &&
           !(mix.enabled && posted == 3u);
  }

  // Called only after selecting a contiguous, on-channel continuation.
  // Never give a management or ordinary frame a larger radio budget.
  uint8_t appendLimit(uint8_t ordinary, uint8_t available, unsigned syncDue) const
  {
    if (syncDue != NW_AWDL_SYNC_NONE || !recovery.guard || !multiWindow || !canAppend() ||
        depth <= ordinary || depth > MsduPages::kSlots || depth > available) return ordinary;
    return uint8_t(depth);
  }

  // Long groups leave little time for the reverse ACK at the end of a
  // shared slot. Check the advertised peer schedule as well as our ROC.
  bool room(const AwdlHwRuntime &rt, uint64_t nowUs) const
  {
    if (!recovery.guard) return rt.roc.canSend(nowUs / 1000u, 12u);
    if (!rt.roc.canSend(nowUs / 1000u, 20u) || nowUs > ~uint64_t(0) - 20000u) return false;
    const auto ch = nw_awdl_freq_to_chan(rt.roc.activeFreqMhz);
    return ch && nw_awdl_proto_peer_chan_at(&rt.proto, peer, nowUs) == ch &&
           nw_awdl_proto_peer_chan_at(&rt.proto, peer, nowUs + 20000u) == ch;
  }

  bool mayResume() const
  {
    return recovery.enabled && !other && delivered >= recovery.baseline + Recovery::kMinGroups &&
           recovery.cycles < Recovery::kMaxCycles && posted < limit && posted == attempts;
  }

  // Check every segment, including those on the other side of a ring
  // wrap. The exact span is checked again before releasing originals.
  bool contiguous(const AwdlHwRuntime &rt, uint32_t head, const Flight *saved = nullptr) const
  {
    if (!AwdlTxPair::limit(parts) || head >= kAwdlTxRingSlots) return false;
    const auto &a = rt.txRing[head];
    if (!payload(a) || !bytesEqual(a.frame, peer, 6u) || !bytesEqual(a.frame + 6u, rt.selfMac, 6u) ||
        be16(a.frame + 54) != port || !be16(a.frame + 56) ||
        !StreamPolicy::linkLocal(a.frame + 22, rt.selfMac) || !StreamPolicy::linkLocal(a.frame + 38, peer)) return false;
    uint32_t next = ackWord(a.frame + 58);
    const uint32_t reverse = ackWord(a.frame + 62);
    if (saved && (saved->sequence != next || reverse != reply || be16(a.frame + 56) != remote)) return false;
    for (unsigned i = 0; i < parts; ++i) {
      const auto &s = rt.txRing[(head + i) % kAwdlTxRingSlots];
      const uint32_t bytes = payload(s);
      if (!bytes || (!extended && s.len > 741u) || (saved && saved->lengths[i] != s.len) ||
          !bytesEqual(a.frame, s.frame, 12) || !bytesEqual(a.frame + 22, s.frame + 22, 36) ||
          ackWord(s.frame + 58) != next || ackWord(s.frame + 62) != reverse) return false;
      next += bytes;
    }
    return !saved || next == saved->end;
  }

  // Do not delay a single packet. After a successful pair the exact
  // peer, ports and reverse sequence must still match. Any gap may
  // contain ordinary packets, but never pair an earlier retransmission.
  bool candidate(const AwdlHwRuntime &rt, uint64_t now) const
  {
    if (batches.size && (!batches.valid(limit) || parts != 5u || mix.enabled || dataSeries ||
                         step.target || isolated || !flow.mapping || !flow.activation || !multiWindow ||
                         !extended || !recovery.guard || !recovery.enabled || depth != MsduPages::kBase ||
                         attempts < batches.first ||
                         batches.proved != batches.count - unsigned(attempts == batches.first))) return false;
    if (mix.enabled && (!Mix::bound(limit) || parts != 5u || dataSeries || step.target || isolated ||
                        !multiWindow || !extended || !flow.activation || !flow.mapping ||
                        !recovery.enabled || !recovery.guard || depth != MsduPages::kBase)) return false;
    if (step.target && (!Step::bound(limit) || !Step::size(step.target) || !flow.activation ||
                        !flow.mapping || dataSeries || !extended || !multiWindow || !recovery.guard ||
                        !recovery.enabled || depth != MsduPages::kBase ||
                        parts != (step.advanced && !step.reverted ? step.target : 5u) ||
                        (!step.advanced && posted >= Step::kProof))) return false;
    if (checkContact() && !contact.current(rt.roc, now)) return false;
    if (learning() && (!flow.ready() || now < flow.last || now - flow.last >= 1000u ||
                       flow.errors != rt.roc.dataFailed)) return false;
    if ((state != Armed && !canAppend()) || recovery.pending() || recovery.draining ||
        attempts != delivered + used + recovery.groups || attempts >= limit ||
        !AwdlTxPair::limit(parts) || now >= until || rt.txCount < offset() + parts ||
        (parts > AwdlTxPair::kWindowParts) != isolated ||
        (isolated && (!recovery.guard || recovery.enabled != multiWindow ||
                      (multiWindow && depth != MsduPages::kSlots / 2u))) ||
        (multiWindow ? (parts < 3u || depth < MsduPages::kBase || depth > MsduPages::kSlots ||
                        (depth != MsduPages::kBase && !recovery.guard) ||
                        (!batches.size && !mix.enabled && !step.target && limit != 16u && limit != 4096u))
                     : (parts > 2u && (depth != 1u || limit != 1u || page()))) ||
        rt.txCopiedSlot != kAwdlTxRingSlots) return false;
    const uint32_t head = (rt.txHead + offset()) % kAwdlTxRingSlots;
    if (!contiguous(rt, head)) return false;
    const auto &a = rt.txRing[head];
    if (rt.localWindow.scale(a.frame, a.len, now) == LocalWindow::kUnknown) return false;
    if (recovery.ordinary() && ackWord(a.frame + 58) != recovery.next) return false;
    return (!delivered && !flow.mapping) ||
           (be16(a.frame + 56) == remote && ackWord(a.frame + 62) == reply &&
            ackWord(a.frame + 58) - end <= (used || learning() ? 0u : 1u << 23));
  }

  uint32_t prepare(const AwdlHwRuntime &rt, const DirectPeer &p, uint64_t now,
                   uint8_t *out, uint32_t cap, uint32_t seq, uint32_t localVht = 0)
  {
    if ((flow.mapping && flow.mapping != p.mappedMs) || (!used && rt.roc.txInFlightCount) ||
        (flow.activation && flow.activation != rt.roc.opens.session) ||
        !candidate(rt, now) || !capable(rt, p, peer, now, extended, parts, flow.activation != 0u, isolated, dataSeries) ||
        (extended && !AwdlTxPair::extendedCap(localVht, parts))) return 0;
    if (used && !intact(rt)) return 0;
    const uint32_t head = (rt.txHead + offset()) % kAwdlTxRingSlots;
    const auto &a = rt.txRing[head];
    AwdlTxPair::Part list[AwdlTxPair::kMaxParts];
    uint32_t span = 0;
    for (unsigned i = 0; i < parts; ++i) {
      const auto &s = rt.txRing[(head + i) % kAwdlTxRingSlots];
      list[i] = {s.frame, s.len};
      span += payload(s);
    }
    const uint32_t len = AwdlTxPair::encodeParts(out, cap, list, parts, seq, extended, isolated);
    if (!len) return 0;
    ++attempts;
    bytes = len;
    sequence = ackWord(a.frame + 58);
    end = sequence + span;
    Flight &pending = at(used);
    pending = {};
    pending.head = head;
    pending.dwell = rt.roc.dwellEndMs;
    pending.scan = rt.roc.scanSeq;
    pending.errors = rt.roc.dataFailed;
    for (unsigned i = 0; i < parts; ++i) pending.lengths[i] = uint16_t(list[i].size);
    pending.sequence = sequence;
    pending.end = end;
    remote = be16(a.frame + 56);
    reply = ackWord(a.frame + 62);
    return len;
  }

  // The originals remain queued until both the firmware and remote TCP
  // stack confirm delivery. Any other result resumes the usual path.
  void submit(int rc, uint32_t id, uint64_t now, uint64_t startedUs = 0)
  {
    if ((state != Armed && state != Waiting) || attempts != posted + 1 ||
        attempts > limit || used >= depth) return;
    if (rc != 1) { state = Refused; return; }
    if (recovery.ordinary()) ++recovery.resumed;
    Flight &f = at(used);
    f.dataCommand = nextDataCommand();
    if (mix.enabled) {
      mix.data += f.dataCommand;
      for (unsigned i = 0; i < used; ++i)
        if (!at(i).radio && at(i).dataCommand != f.dataCommand) { ++mix.overlap; break; }
    }
    f.desc = id;
    f.sent = now;
    f.startedUs = startedUs;
    f.bucket = pauses.post(startedUs, radio.endUs, !posted);
    if (!used) feedback.current = {};
    if (checkContact()) {
      contact.n = contact.acked = 0;
      timing.posting();
    }
    if (posted == completed + failed) radio.begin(startedUs);
    if (batches.size && posted == batches.first) ++batches.proved;
    if (step.advanced && !step.reverted) ++step.posted;
    ++posted;
    if (posted - completed - failed > radio.peak) radio.peak = posted - completed - failed;
    if (++used > peak) peak = used;
    const uint64_t expiry = at(0).sent + 150u;
    until = expiry < deadline ? expiry : deadline;
    state = Waiting;
  }

  void complete(const MgmtTxComplete &c, bool offchan, bool edge = false, uint64_t nowUs = 0)
  {
    if (!c.seen) return;
    for (uint32_t i = 0; i < used; ++i) {
      Flight &f = at(i);
      if (f.radio || c.descId != f.desc || offchan != f.dataCommand) continue;
      if (mix.enabled) {
        if (offchan) {
          if (c.status == kWmiMgmtTxStatusOk) ++mix.ok;
          else ++mix.fail;
        }
        for (unsigned j = 0; j < i; ++j)
          if (!at(j).radio) { ++mix.reordered; break; }
      }
      f.radio = true;
      timing.finish(nowUs, c.tsf, c.status == kWmiMgmtTxStatusOk, completed + failed + 1u < posted, c.ppdu);
      if (completed + failed + 1u == posted) {
        radio.finish(nowUs);
        pauses.begin(nowUs);
      }
      if (f.startedUs && nowUs >= f.startedUs) {
        const uint64_t elapsed = nowUs - f.startedUs;
        ++radio.samples;
        radio.totalUs += elapsed;
        if (elapsed > radio.longestUs) radio.longestUs = elapsed;
      }
      if (c.status == kWmiMgmtTxStatusOk) ++completed;
      else {
        ++failed;
        if (f.bucket < 3u) ++pauses.errors[f.bucket];
        if (c.status == 1u) ++discarded;
        else if (c.status == 3u) ++noAck;
        else ++other;
        if (edge) ++nearEnd;
        if (state == Waiting) {
          if (mayResume()) recovery.draining = true;
          else state = Refused;
        }
      }
      return;
    }
  }

  bool intact(const AwdlHwRuntime &rt) const
  {
    const uint32_t n = used + unsigned(attempts != posted);
    if (!n || n > depth || n > (multiWindow ? MsduPages::kSlots : kAwdlPairPages) || !AwdlTxPair::limit(parts) ||
        rt.txCount < parts * n || rt.txHead >= kAwdlTxRingSlots) return false;
    for (uint32_t i = 0; i < n; ++i) {
      const Flight &f = at(i);
      if (f.head != (rt.txHead + parts * i) % kAwdlTxRingSlots || !contiguous(rt, f.head, &f) ||
          (i && at(i - 1).end != f.sequence)) return false;
    }
    return true;
  }

  // Called only for an ordinary queue head actually posted to the
  // radio. Requeued copies, other flows and out-of-order frames cannot
  // advance the witness sequence.
  void ordinary(const AwdlHwRuntime &rt, const AwdlEthSlot &s)
  {
    if (state != Armed || !recovery.ordinary() || !rt.txCount || rt.txHead >= kAwdlTxRingSlots ||
        &s != &rt.txRing[rt.txHead]) return;
    const uint32_t bytes = payload(s);
    const auto *f = s.frame;
    if (!bytes || !bytesEqual(f, peer, 6u) || !bytesEqual(f + 6u, rt.selfMac, 6u) ||
        !StreamPolicy::linkLocal(f + 22, rt.selfMac) || !StreamPolicy::linkLocal(f + 38, peer) ||
        be16(f + 54) != port || be16(f + 56) != remote ||
        ackWord(f + 58) != recovery.next || ackWord(f + 62) != reply) return;
    if (recovery.fresh >= 4096u) { state = Refused; return; }
    recovery.record(bytes, end);
  }

  void observe(const AwdlHwRuntime &rt, const uint8_t *eth, uint32_t n, uint64_t now)
  {
    const bool witness = state == Armed && recovery.pending();
    const bool ordinaryAck = state == Armed && checkContact() && contact.n;
    const bool learnAck = learning() && flow.ordinary && now >= flow.last && now - flow.last < 1000u;
    if (now >= until || recovery.draining || !eth || n < 74 || n > 114 ||
        (!learnAck && !witness && !ordinaryAck && (state != Waiting || confirmed == posted || !intact(rt)))) return;
    if (eth[12] != 0x86 || eth[13] != 0xdd || (eth[14] >> 4) != 6 || eth[20] != 6 ||
        be16(eth + 18) != n - 54u || (eth[66] & 15u) || (eth[66] >> 4) * 4u != n - 54u ||
        (eth[67] & 0x3fu) != 0x10u || !bytesEqual(eth, rt.selfMac, 6u) || !bytesEqual(eth + 6u, peer, 6u) ||
        !StreamPolicy::linkLocal(eth + 22u, peer) || !StreamPolicy::linkLocal(eth + 38u, rt.selfMac) ||
        be16(eth + 54u) != remote || be16(eth + 56u) != port || ackWord(eth + 58u) != reply) return;
    if (flow.mapping && !StreamPolicy::wireAck(eth, n)) return;
    if (ordinaryAck) {
      const uint32_t next = ackWord(eth + 62u);
      contact.report(rt.roc, next, now);
      if (timing.tail && !timing.replyMs && next == timing.tailEnd && now >= timing.tailMs)
        timing.replyMs = now;
    }
    if (learnAck) {
      if (flow.errors == rt.roc.dataFailed) flow.observe(ackWord(eth + 62u));
      return;
    }
    if (witness) {
      if (recovery.accepts(ackWord(eth + 62u))) ++recovery.proofs;
      return;
    }
    if (ordinaryAck) return;
    // Accept only an exact submitted end. All outstanding pairs are
    // contiguous, so this ACK covers the entire preceding prefix.
    for (uint32_t i = 0; i < used; ++i) {
      if (at(i).tcp || now < at(i).sent || ackWord(eth + 62u) != at(i).end) continue;
      if (checkContact()) contact.renew(rt.roc, at(i), now);
      ++ackEvents;
      for (uint32_t j = 0; j <= i; ++j) {
        if (!at(j).tcp) { at(j).tcp = true; ++confirmed; }
      }
      return;
    }
    if (flow.mapping && state == Waiting && used && used <= MsduPages::kSlots)
      feedback.current.note(at(0).sequence, at(used - 1u).end, ackWord(eth + 62u),
                            Feedback::hasSack(eth, n));
  }

  void measure(const AwdlHwRuntime &rt, uint64_t t, uint32_t station, bool waiting, bool onChannel,
               bool available, bool usable = false)
  {
    if (state != Armed && state != Waiting) return;
    pauses.schedule(rt.proto, peer, t, station, usable);
    if (!pauses.tick) return;
    const bool pending = state == Waiting && (!canAppend() || rt.txCount < offset() + parts);
    const auto reason = pending ? Pauses::Feedback : !rt.txCount ? Pauses::NoQueue :
                        waiting ? Pauses::PeerAway : !onChannel ? Pauses::OffChannel :
                        !room(rt, t) ? Pauses::ShortTail :
                        !available || rt.txCount < offset() + parts || recovery.pending() ||
                        (checkContact() && !contact.current(rt.roc, t / 1000u)) ? Pauses::Ordinary : Pauses::Ready;
    pauses.decide(t, reason, reason == Pauses::PeerAway && usable && Pauses::shared(rt.proto, peer, t, station));
  }

  void turn(AwdlHwRuntime &rt, const DirectPeer &p, uint64_t now, bool enabled)
  {
    if (state == Listening) {
      if (now >= until) { state = Expired; return; }
      if (!enabled || !flow.activation || flow.activation != rt.roc.opens.session || rt.quiescing ||
          !rt.configuredEnabled || !rt.protoInited || !rt.proto.enabled || !rt.macValid ||
          rt.filter.mode != RxFilter::kVhtStation || rt.operMode != kModeUserBridge ||
          rt.activePeerCount() != 1u || !DirectPeer::live(rt.proto, peer, now) ||
          rt.roc.dataTimeouts || rt.roc.offchanTimeout ||
          (p.state != DirectPeer::Idle && (!StreamPolicy::active(p, now) || !bytesEqual(peer, p.target, 6u)))) {
        state = Cancelled;
        return;
      }
      if (p.state != DirectPeer::Mapped || !p.mappedMs || p.mappedMs > now ||
          p.mappedMs < flow.selected || !capable(rt, p, peer, now, true, 5u, true)) return;
      flow.mapping = p.mappedMs;
      flow.errors = rt.roc.dataFailed;
      state = Armed;
      return;
    }
    if (state != Armed && state != Waiting) return;
    if (!enabled || (flow.mapping && flow.mapping != p.mappedMs) ||
        (flow.activation && flow.activation != rt.roc.opens.session) ||
        !capable(rt, p, peer, now, extended, parts, flow.activation != 0u, isolated, dataSeries)) {
      state = Cancelled;
      return;
    }
    const bool late = now >= until;
    if (late && state == Waiting && flow.mapping && used) {
      ++feedback.deadlines;
      feedback.outstanding = used;
      feedback.pendingRadio = posted - completed - failed;
      feedback.last = feedback.current;
    }
    if (late && (!recovery.guard || state != Waiting || now >= deadline || recovery.draining ||
                 !mayResume() || recovery.lateWindows >= 2u || posted != completed + failed)) {
      state = Expired;
      return;
    }
    if (state != Waiting) return;
    if (!intact(rt) || rt.txCopiedSlot != kAwdlTxRingSlots) { state = Cancelled; return; }
    if (late || recovery.draining) {
      // Radio ownership ends only at the last matching completion.
      // Never wait longer for TCP or accept a late acknowledgement.
      // A TCP deadline with all radio events present can use the same
      // ordinary fallback and fresh-segment proof at most twice.
      if (!used || posted != attempts || posted != delivered + recovery.groups + used ||
          other || !recovery.enabled || recovery.ordinary()) { state = Refused; return; }
      for (uint32_t i = 0; i < used; ++i) {
        if (!at(i).radio) {
          if (late) state = Expired;
          return;
        }
      }
      if (posted != completed + failed) { state = Refused; return; }
      if (late) {
        ++recovery.lateWindows;
        recovery.lateGroups += used;
      }
      recovery.draining = false;
      ++recovery.cycles;
      recovery.groups += used;
      recovery.baseline = delivered;
      recovery.next = at(0).sequence;
      recovery.fresh = 0;
      first = slot(used);
      used = 0;
      if (step.advanced && !step.reverted) {
        // No radio owner remains. The original Ethernet packets and
        // recovery witness are independent of the abandoned frame size.
        step.reverted = true;
        parts = 5u;
        isolated = false;
      }
      until = deadline;
      state = Armed;
      return;
    }
    while (used) {
      const Flight &f = at(0);
      if (!f.radio || !f.tcp || now < f.sent) break;
      const uint32_t duration = uint32_t(now - f.sent);
      waitMs += duration;
      if (duration > longestMs) longestMs = duration;
      payloadBytes += f.end - f.sequence;
      if (mix.enabled && f.dataCommand) ++mix.delivered;
      if (step.advanced && !step.reverted) {
        ++step.delivered;
        step.payload += f.end - f.sequence;
      }
      ++delivered;
      for (unsigned i = 0; i < parts; ++i) rt.removeTxAt(0);
      --used;
      first = (first + 1u) % depth;
      if (used) feedback.current = {};
    }
    until = used && at(0).sent + 150u < deadline ? at(0).sent + 150u : deadline;
    if (!used) state = delivered >= limit ? Delivered : Armed;
    if (state == Armed && step.target && !step.advanced && posted == Step::kProof) {
      if (!Step::bound(limit) || !Step::size(step.target) || step.reverted || dataSeries ||
          !flow.activation || !flow.mapping || !extended || !multiWindow || !recovery.guard ||
          !recovery.enabled || depth != MsduPages::kBase || parts != 5u || isolated ||
          attempts != posted || completed != posted || delivered != posted || confirmed != posted ||
          failed || recovery.cycles || blocked || radio.startUs || radio.invalid ||
          !capable(rt, p, peer, now, true, step.target, true, true)) {
        state = Cancelled;
        return;
      }
      step.advanced = true;
      parts = step.target;
      isolated = true;
    }
  }
};

// Local opt-in before discovery. No recipient, port, new connection or
// packet is selected by the caller. Only an already-posted ordinary data
// frame for the live TCP mapping can start the learning window.
struct StreamGroups {
  uint32_t limit = 0;
  unsigned parts = 5u;
  bool dataSeries = false, staged = false, mixed = false, batches = false;
  bool paced = false;
  static constexpr uint32_t kData = 1u << 24u;
  static constexpr uint32_t kStep = 1u << 25u;
  static constexpr uint32_t kMix = 1u << 26u;
  static constexpr uint32_t kBatches = 1u << 27u;
  static constexpr uint32_t kPaced = 1u << 28u;
  static constexpr uint32_t kOptions = kData | kStep | kMix | kBatches | kPaced;

  // Data queue trials name an explicit count, even for five parts.
  // Two to four parts are limited to a single submission. Preserve
  // every previous setting and never apply the choice to other traffic.
  static bool valid(uint32_t n)
  {
    const uint32_t count = (n & ~kOptions) >> 16u, bound = n & 0xffffu;
    // A zero bound with this selector is the paced, ordinary-only
    // control. No grouping policy is armed by that value.
    if (n & kPaced)
      return (n & kOptions) == kPaced && count == 5u &&
             (!bound || bound == 1u || bound == 16u || bound == 4096u);
    if (n & kBatches)
      return !(n & (kData | kStep | kMix)) && count == 5u && PairCheck::Batches::bound(bound);
    if (n & kMix)
      return !(n & (kData | kStep)) && count == 5u && PairCheck::Mix::bound(bound);
    if (n & kStep)
      return !(n & kData) && PairCheck::Step::size(count) && PairCheck::Step::bound(bound);
    if (n & kData)
      return count >= 2u && count <= AwdlTxPair::kMaxParts &&
             (bound == 1u || (count >= 5u && (bound == 16u || bound == 4096u)));
    return !n || ((!count || count == 6u || count == 7u) && (bound == 1u || bound == 16u || bound == 4096u));
  }
  uint32_t value() const
  {
    return limit | ((dataSeries || mixed || batches || paced || parts > 5u) ? uint32_t(parts) << 16u : 0u) |
           (dataSeries ? kData : 0u) | (staged ? kStep : 0u) | (mixed ? kMix : 0u) |
           (batches ? kBatches : 0u) | (paced ? kPaced : 0u);
  }
  static bool storage(unsigned n) { return n == MsduPages::kBase || n == MsduPages::kSlots; }

  bool configure(PairCheck &pair, const AwdlHwRuntime &rt, const DirectPeer &p, uint32_t n,
                 unsigned pages, bool automatic)
  {
    if (!valid(n) || !rt.filterIdle() || p.state != DirectPeer::Idle ||
        rt.txCopiedSlot != kAwdlTxRingSlots) return false;
    if (n) {
      if (value() || !automatic || rt.filter.mode != RxFilter::kVhtStation || !storage(pages) ||
          ((n >> 16u) && pages != MsduPages::kSlots) || rt.roc.dataTimeouts || rt.roc.offchanTimeout ||
          pair.state || pair.blocked) return false;
    } else if (limit && !pair.arm(rt, p, 0, 0)) return false;
    limit = n & 0xffffu;
    dataSeries = n & kData;
    staged = n & kStep;
    mixed = n & kMix;
    batches = n & kBatches;
    paced = n & kPaced;
    parts = (n >> 16u) ? ((n & ~kOptions) >> 16u) : 5u;
    return true;
  }

  bool defer(AwdlHwRuntime &rt, const DirectPeer &p, uint64_t nowUs) const
  {
    auto &r = rt.roc;
    const auto now = nowUs / 1000u;
    if (!paced || !rt.txCount || rt.txHead >= kAwdlTxRingSlots || rt.afCount ||
        !rt.configuredEnabled || rt.quiescing || rt.filter.mode != RxFilter::kVhtStation ||
        !rt.protoInited || !rt.proto.enabled || rt.operMode != kModeUserBridge ||
        r.teardownWanted || !r.opens.session || r.dataTimeouts || !r.offchanReady(nowUs) ||
        !r.canSend(now, 6u) || !StreamPolicy::active(p, now) || !p.mappedMs ||
        p.mappedMs < r.opens.start || p.mappedMs > now || rt.activePeerCount() != 1u) return false;
    const auto &s = rt.txRing[rt.txHead];
    const auto *f = s.frame;
    if (s.queuedMs < p.mappedMs || s.queuedMs > now || s.len < 1200u || s.len > kAwdlEthMax ||
        !isUcTcpData(f, s.len) || (f[67] & ~8u) != 0x10u || !p.readyForBa(f) ||
        !bytesEqual(f + 6u, rt.selfMac, 6u) || !StreamPolicy::linkLocal(f + 22, rt.selfMac) ||
        !StreamPolicy::linkLocal(f + 38, p.target) ||
        rt.localWindow.scale(f, s.len, now) == LocalWindow::kUnknown) return false;
    return r.opens.bulk.defer(r.opens.tick(now), r.opens.tick(p.mappedMs), r.scanSeq,
                              r.dwellEndMs, r.txInFlightCount != 0u);
  }

  // One flow per activation. On a rapid toggle or any unresolved
  // submission leave the old result in place and do not start again.
  // A user can disable the policy when idle. That preserves DMA blocks.
  void beforeEnable(PairCheck &pair, const AwdlHwRuntime &rt, const DirectPeer &p) const
  {
    if (!limit || !rt.filterIdle() || p.state != DirectPeer::Idle ||
        !pair.flow.activation || pair.flow.activation != rt.roc.opens.session ||
        pair.state == PairCheck::Waiting || pair.blocked || pair.used || pair.other ||
        pair.attempts != pair.posted || pair.posted != pair.completed + pair.failed ||
        pair.posted != pair.delivered + pair.recovery.groups || pair.recovery.ordinary() ||
        pair.state == PairCheck::Refused || pair.state == PairCheck::Expired) return;
    (void)pair.arm(rt, p, 0, 0);
  }

  bool begin(PairCheck &pair, const AwdlHwRuntime &rt, const DirectPeer &p, const AwdlEthSlot &s,
             uint64_t now, unsigned pages, bool automatic, uint32_t localVht = 0u) const
  {
    const bool large = parts > 5u;
    if (!limit || (!dataSeries && parts < 5u) || !valid(value()) || !automatic || pair.blocked ||
        !storage(pages) || ((large || dataSeries || mixed || batches) &&
                            (pages != MsduPages::kSlots || !AwdlTxPair::extendedCap(localVht, parts))) ||
        !rt.roc.opens.session || !rt.proto.enabled || rt.roc.teardownWanted || rt.roc.offchanTimeout ||
        rt.txCopiedSlot != kAwdlTxRingSlots || !p.mappedMs || p.mappedMs < rt.roc.opens.start ||
        p.mappedMs > now || p.received.valid2 < 32u ||
        !PairCheck::learnable(rt, s, now, p.target, p.mappedMs) ||
        !PairCheck::capable(rt, p, p.target, now, true, parts, true, large, dataSeries)) return false;
    if (pair.state)
      return batches && pair.batches.size == limit && pair.continueFlow(rt, p, s, now);
    pair.startReturn(rt, p.target, now, limit, staged ? 5u : parts);
    if (batches) { pair.batches.size = limit; pair.batches.count = 1u; }
    pair.step.target = staged ? parts : 0u;
    pair.dataSeries = dataSeries;
    pair.mix.enabled = mixed;
    pair.flow.mapping = p.mappedMs;
    pair.flow.errors = rt.roc.dataFailed;
    pair.state = PairCheck::Armed;
    return true;
  }
};

}  // namespace pianowifi::awdl
