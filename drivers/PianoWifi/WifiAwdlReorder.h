// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native Wi-Fi monitor deliveries bypass REO even after an HT BlockAck
// agreement. Hold forward gaps briefly, within the negotiated window.
// The radio thread owns all state. Nothing retains a DMA buffer.
#pragma once
#include "WifiAwdlEngine.h"

namespace pianowifi::awdl {

struct MonitorOrder {
  static constexpr uint32_t kSlots = 64, kMask = kSlots - 1, kSeqMask = 4095;
  static constexpr uint32_t kDefaultWaitMs = 5;
  uint32_t waitMs = kDefaultWaitMs;
  static constexpr unsigned kTids = AwdlBaPeer::kRxTids;
  static_assert(kSlots == 64 && (4096u % kSlots) == 0);

  struct Stats {
    uint32_t held = 0, recovered = 0, timed = 0, advanced = 0, late = 0, duplicate = 0;
    uint32_t peak = 0, overflow = 0, discarded = 0;
    uint32_t skipped = 0, delay[4] = {};  // late fills <5, <16, <48 and <256 ms from first held MPDU
  } stats;
  struct Hole {
    uint32_t since;
    uint16_t seq;
    bool valid;
  };
  struct Lane {
    uint64_t posted = 0, since = 0;
    uint16_t next = 0, window = 0;
    uint8_t token = 0, count = 0;
    uint8_t index[kSlots] = {};  // zero or slot + 1
    Hole holes[kSlots] = {};   // metadata only, never used to delay or drop a delivery
  } lane[kTids];
  struct Packet {
    uint32_t len, phy;
    uint8_t bytes[kAwdlFrameMax];
  } packet[kSlots];
  uint64_t used = 0;

  static uint16_t following(uint16_t seq) { return uint16_t((seq + 1u) & kSeqMask); }

  void drop()
  {
    for (auto &l : lane) {
      stats.discarded += l.count;
      l = Lane{};
    }
    used = 0;
  }

  template<class Deliver>
  void drain(Lane &l, bool force, Deliver emit)
  {
    for (uint32_t i = 0; l.count && i < kSlots; ++i) {
      auto &entry = l.index[l.next & kMask];
      if (entry) {
        const unsigned id = entry - 1u;
        auto &p = packet[id];
        emit(p.bytes, p.len, p.phy);
        if (!force) ++stats.recovered;
        used &= ~(1ull << id);
        entry = 0;
        --l.count;
      } else if (!force) break;
      else {
        l.holes[l.next & kMask] = {uint32_t(l.since), l.next, true};
        ++stats.skipped;
      }
      l.next = following(l.next);
    }
  }

  template<class Deliver>
  void service(uint64_t now, const AwdlBaPeer *peer, Deliver emit)
  {
    for (unsigned tid = 0; tid < kTids; ++tid) {
      Lane &l = lane[tid];
      if (!l.window) continue;
      if (!peer || !(peer->baRxOk & (1u << tid)) || l.posted != peer->rx[tid].posted ||
          l.token != peer->rx[tid].token || l.window != peer->rx[tid].window) {
        drain(l, true, emit);
        l = Lane{};
      } else if (l.count && (now < l.since || now - l.since >= waitMs)) {
        stats.timed += l.count;
        drain(l, true, emit);
      }
    }
  }

  // The caller already validated the MPDU, peer ID, address pair,
  // non-DS BSSID, QoS header and absence of fragmentation/aggregation
  // within this MPDU. Late arrivals still go through normal deduplication.
  template<class Deliver>
  bool push(const AwdlBaPeer &peer, uint8_t tid, uint16_t seq, const uint8_t *data,
            uint32_t len, uint32_t phy, uint64_t now, Deliver emit)
  {
    if (tid >= kTids || !(peer.baRxOk & (1u << tid)) || !data || !len ||
        len > kAwdlFrameMax || seq > kSeqMask) return false;
    const auto &a = peer.rx[tid];
    if (!a.window || a.window > kSlots) return false;
    Lane &l = lane[tid];
    if (a.posted != l.posted || a.token != l.token || a.window != l.window) {
      // ADDBA confirmation may follow the first MPDUs. Do not wait on
      // sequence numbers that predate our observation of the agreement.
      drain(l, true, emit);
      l.next = seq;
      l.posted = a.posted;
      l.token = a.token;
      l.window = a.window;
    }
    if (l.count && (now < l.since || now - l.since >= waitMs)) {
      stats.timed += l.count;
      drain(l, true, emit);
    }
    const uint32_t delta = (uint32_t(seq) + 4096u - l.next) & kSeqMask;
    if (delta >= 2048u) {
      ++stats.late;
      auto &hole = l.holes[seq & kMask];
      if (hole.valid && hole.seq == seq) {
        const uint32_t age = uint32_t(now) - hole.since;
        if (age < 256) ++stats.delay[age < 5 ? 0 : age < 16 ? 1 : age < 48 ? 2 : 3];
        hole.valid = false;
      }
      emit(data, len, phy);
      return true;
    }
    if (l.holes[seq & kMask].seq == seq) l.holes[seq & kMask].valid = false;
    if (delta && delta < l.window) {
      auto &entry = l.index[seq & kMask];
      if (entry) {
        // Collapse only byte-identical retransmissions. Release a
        // conflicting frame through the ordinary data path.
        const Packet &p = packet[entry - 1u];
        if (p.len == len && bytesEqual(p.bytes, data, len)) {
          ++stats.duplicate;
          return true;
        }
        drain(l, true, emit);
        emit(data, len, phy);
        return true;
      }
      if (~used) {
        const unsigned id = unsigned(__builtin_ctzll(~used));
        Packet &p = packet[id];
        piano_awdl_memcpy(p.bytes, data, len);
        p.len = len;
        p.phy = phy;
        used |= 1ull << id;
        entry = uint8_t(id + 1u);
        if (!l.count) l.since = now;
        if (++l.count > stats.peak) stats.peak = l.count;
        ++stats.held;
        return true;
      }
      ++stats.overflow;
      drain(l, true, emit);
      emit(data, len, phy);
      return true;
    }
    if (delta) {
      ++stats.advanced;
      drain(l, true, emit);
    }
    emit(data, len, phy);
    l.next = following(seq);
    drain(l, false, emit);
    return true;
  }
};

}  // namespace pianowifi::awdl
