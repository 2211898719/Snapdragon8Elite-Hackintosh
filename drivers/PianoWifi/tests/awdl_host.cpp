// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for native AWDL (WifiAwdlIoucRing.h, WifiAwdlCore.h, WifiAwdlEngine.h, WifiApple80211.h):
//   Suite 1: WifiAwdlIoucRing write/read, wrap padding, max payload, over-cap rejection, seq wrap
//   Suite 2: WifiAwdlCore IOCTLs, NAN reject, country defaults, D2D/AWDL TLVs, AirPlay suppression, nodes, sleep/wake
//   Suite 3: WifiAwdlEngine Eth<->802.11 LLC/SNAP, MonitorVdev + HTT 0x0c, SW2WBM rel 0x44, ReinjectDedup, P2pRoc, Election
//   Suite 4: Clean-Room BA Session & Deadline (REO-before-Resp 0/37, 400ms expiry, dedup, backoff, deadline, DELBA)
//   Suite 5: Clean-Room ICMPv6 Wake Protection & Coex (128/129 vs 130..143, 8s coex hold, 4.5s/250ms blind breath)
//   Suite 6: WifiApple80211 en0 Gating (default awdlEnabled=false vs enabled bit 32/72, SET 94 role 6/95/450)
#include "WifiApple80211.h"
#include "WifiAwdlCore.h"
#include "WifiAwdlEngine.h"
#include "WifiAwdlPeer.h"
#include "WifiAwdlPair.h"
#include "WifiAwdlInput.h"
#include "WifiAwdlIoucRing.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

using namespace pianowifi;
using namespace pianowifi::awdl;

static int gChecks = 0;
static int gFailures = 0;

#define CHECK(expr)                                                               \
  do {                                                                            \
    ++gChecks;                                                                    \
    if (!(expr)) {                                                                \
      ++gFailures;                                                                \
      std::printf("awdl_host FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);       \
    }                                                                             \
  } while (0)

namespace {

const uint8_t kPrimaryMac[6] = {0x8eu, 0xc7u, 0xdfu, 0xb9u, 0x38u, 0x51u};
const uint8_t kPeerMacA[6] = {0x02u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u};
const uint8_t kPeerMacB[6] = {0x02u, 0x99u, 0x88u, 0x77u, 0x66u, 0x55u};

// Helper to build a valid Apple AWDL PSF Action frame (802.11 + Category 127 + OUI + AWDL).
uint32_t makeAppleAwdlAction(uint8_t *buf, uint32_t cap, const uint8_t *sa, uint8_t subtype)
{
  const uint32_t n = buildAwdlPsfFrame(buf, cap, sa, 7u, 6u, 10u, 1u, 1000u);
  if (n > 30u) buf[30] = subtype;
  return n;
}

void buildIpv6Eth(uint8_t *eth, const uint8_t dst[6], const uint8_t src[6], uint8_t nextHdr,
                  uint16_t payloadLen, uint8_t icmpType, uint16_t srcPort, uint16_t dstPort, uint8_t tcpFlags)
{
  std::memset(eth, 0, 14u + 40u + 24u);
  std::memcpy(eth, dst, 6u);
  std::memcpy(eth + 6u, src, 6u);
  eth[12] = 0x86u;
  eth[13] = 0xddu;
  eth[14] = 0x60u;
  eth[14 + 4] = uint8_t(payloadLen >> 8u);
  eth[14 + 5] = uint8_t(payloadLen & 0xffu);
  eth[14 + 6] = nextHdr;
  eth[14 + 7] = 64u;
  if (nextHdr == 58u) {
    eth[14 + 40] = icmpType;
  } else if (nextHdr == 6u) {
    eth[14 + 40] = uint8_t(srcPort >> 8u);
    eth[14 + 41] = uint8_t(srcPort & 0xffu);
    eth[14 + 42] = uint8_t(dstPort >> 8u);
    eth[14 + 43] = uint8_t(dstPort & 0xffu);
    eth[14 + 40 + 13] = tcpFlags;
  }
}

void writeU32(uint8_t *p, uint32_t v) { std::memcpy(p, &v, 4u); }
void writeU16(uint8_t *p, uint16_t v) { std::memcpy(p, &v, 2u); }
uint32_t readU32(const uint8_t *p)
{
  uint32_t v = 0u;
  std::memcpy(&v, p, 4u);
  return v;
}

// ========================================================================= Suite 1
void testIoucRing()
{
  static_assert(sizeof(piano_awdl_iouc_ring_state) == 8u);
  static_assert(sizeof(piano_awdl_iouc_event_meta) == 0x30u);
  static_assert(PIANO_AWDL_IOUC_RING_BYTES == 65536u);
  static_assert(PIANO_AWDL_IOUC_STATE_BYTES == 16384u);

  std::vector<uint8_t> ring(PIANO_AWDL_IOUC_RING_BYTES, 0u);
  piano_awdl_iouc_ring_state st = {};
  uint16_t seq = 0u;

  uint8_t payload[64];
  for (size_t i = 0; i < sizeof(payload); ++i) payload[i] = uint8_t(i ^ 0x5au);

  CHECK(piano_awdl_iouc_ring_write(ring.data(), uint32_t(ring.size()), &st, &seq, 48u, "awdl0",
                                    payload, sizeof(payload), 1234ULL, 5678ULL) == 1);
  CHECK(seq == 1u);
  CHECK(st.write_offset > 0u && st.read_offset == 0u);

  piano_awdl_iouc_event_meta meta = {};
  std::memcpy(&meta, ring.data(), sizeof(meta));
  CHECK(meta.state == PIANO_AWDL_IOUC_STATE_VALID);
  CHECK(meta.event_code == 48u);
  CHECK(meta.sequence == 1u);
  CHECK(meta.payload_length == sizeof(payload));
  CHECK(std::strcmp(meta.ifname, "awdl0") == 0);
  CHECK(meta.timestamp_sec == 1234ULL && meta.timestamp_usec == 5678ULL);
  CHECK(std::memcmp(ring.data() + sizeof(meta), payload, sizeof(payload)) == 0);

  // Over-cap rejection (> 4080 bytes)
  std::vector<uint8_t> big(PIANO_AWDL_IOUC_MAX_PAYLOAD + 1u, 0x11u);
  CHECK(piano_awdl_iouc_ring_write(ring.data(), uint32_t(ring.size()), &st, &seq, 1u, "awdl0",
                                    big.data(), big.size(), 1ULL, 2ULL) == 0);

  // Full ring rejection when consumer has not moved read_offset
  std::vector<uint8_t> med(2000u, 0x33u);
  int pushed = 0;
  for (int i = 0; i < 64; ++i) {
    if (piano_awdl_iouc_ring_write(ring.data(), uint32_t(ring.size()), &st, &seq, 46u, "awdl0",
                                   med.data(), med.size(), 2ULL, 3ULL)) {
      ++pushed;
    } else {
      break;
    }
  }
  CHECK(pushed > 10 && pushed < 40);
  CHECK(piano_awdl_iouc_ring_write(ring.data(), uint32_t(ring.size()), &st, &seq, 46u, "awdl0",
                                    med.data(), med.size(), 2ULL, 3ULL) == 0);

  // Advance read/write near end and verify wrap-around inserts 'P' padding cleanly
  st.read_offset = 4096u;
  st.write_offset = PIANO_AWDL_IOUC_RING_BYTES - 128u;
  CHECK(piano_awdl_iouc_ring_write(ring.data(), uint32_t(ring.size()), &st, &seq, 55u, "awdl0",
                                    med.data(), 256u, 9ULL, 10ULL) == 1);
  CHECK(readU32(ring.data() + (PIANO_AWDL_IOUC_RING_BYTES - 128u)) == PIANO_AWDL_IOUC_STATE_PAD);
  std::memcpy(&meta, ring.data(), sizeof(meta));
  CHECK(meta.state == PIANO_AWDL_IOUC_STATE_VALID && meta.event_code == 55u && meta.payload_length == 256u);

  // C++ wrapper & corrupted read_offset resilience
  IoucRingState cppSt = {};
  uint16_t cppSeq = 0u;
  CHECK(ioucRingWrite(ring.data(), uint32_t(ring.size()), &cppSt, &cppSeq, 1u, "awdl0", payload, 16u, 5ULL, 6ULL));
  cppSt.read_offset = PIANO_AWDL_IOUC_RING_BYTES + 8u;
  CHECK(!ioucRingWrite(ring.data(), uint32_t(ring.size()), &cppSt, &cppSeq, 1u, "awdl0", payload, 16u, 5ULL, 6ULL));
}

// ========================================================================= Suite 2
struct CoreHarness {
  std::unique_ptr<piano_awdl_ioctl_state> st{new piano_awdl_ioctl_state{}};
  std::unique_ptr<piano_awdl_nodes> nodes{new piano_awdl_nodes{}};
  piano_awdl_status hwStatus = {};
  piano_awdl_core_ops ops = {};
  piano_awdl_errnos err = {EINVAL, EOPNOTSUPP};
  int configures = 0;
  int lastEnable = -1;
  uint32_t lastMode = 0;
  int chanseqCalls = 0;
  int quiesceCalls = 0;
  int linkState = -1;
  int wakeCalls = 0;
  int txActions = 0;
  std::vector<uint8_t> lastSvcTlvs;
  std::vector<uint32_t> events;
  char cc[3] = {'C', 'N', '\0'};

  CoreHarness()
  {
    piano_awdl_state_init(st.get(), kPrimaryMac);
    piano_awdl_nodes_init(nodes.get());
    ops.ctx = this;
    ops.configure = [](void *c, int en, uint32_t mode, const uint8_t *) -> int {
      auto *h = static_cast<CoreHarness *>(c);
      ++h->configures;
      h->lastEnable = en;
      h->lastMode = mode;
      h->hwStatus.enabled = en ? 1u : 0u;
      return 0;
    };
    ops.set_chanseq = [](void *c, const uint16_t *, size_t) -> int {
      ++static_cast<CoreHarness *>(c)->chanseqCalls;
      return 0;
    };
    ops.status_get = [](void *c, piano_awdl_status *out) {
      *out = static_cast<CoreHarness *>(c)->hwStatus;
    };
    ops.country_get = [](void *c, char outCc[3]) {
      std::memcpy(outCc, static_cast<CoreHarness *>(c)->cc, 3u);
    };
    ops.sleep_quiesce = [](void *c) { ++static_cast<CoreHarness *>(c)->quiesceCalls; };
    ops.post_event = [](void *c, uint32_t code, const void *, size_t) {
      static_cast<CoreHarness *>(c)->events.push_back(code);
    };
    ops.set_link = [](void *c, int up) { static_cast<CoreHarness *>(c)->linkState = up; };
    ops.wake_worker = [](void *c) { ++static_cast<CoreHarness *>(c)->wakeCalls; };
    ops.tx_action = [](void *c, const uint8_t *, uint32_t, const uint8_t *, size_t) -> int {
      ++static_cast<CoreHarness *>(c)->txActions;
      return 0;
    };
    ops.set_service_tlvs = [](void *c, const uint8_t *tlvs, size_t len) -> int {
      auto *h = static_cast<CoreHarness *>(c);
      h->lastSvcTlvs.assign(tlvs, tlvs + len);
      return 0;
    };
    ops.presence_done = [](void *c, const uint8_t mac[6]) {
      piano_awdl_nodes_ppp_done(static_cast<CoreHarness *>(c)->nodes.get(), mac);
    };
  }
};

void testCoreIoctlsAndServices()
{
  CoreHarness h;
  uint8_t derived[6] = {};
  piano_awdl_derive_mac(kPrimaryMac, derived);
  CHECK(std::memcmp(derived, h.st->mac, 6u) == 0);
  CHECK(std::memcmp(derived, kPrimaryMac, 6u) != 0);
  CHECK((derived[0] & 0x03u) == 0x02u);

  // Country defaults
  uint32_t mc = 0, sc = 0;
  uint8_t seq[16] = {};
  piano_awdl_country_defaults("CN", &mc, &sc, seq, nullptr);
  CHECK(mc == 149u && sc == 6u && seq[0] == 149u && seq[8] == 6u);
  piano_awdl_country_defaults("DE", &mc, &sc, seq, nullptr);
  CHECK(mc == 44u && sc == 6u && seq[0] == 44u);
  piano_awdl_country_defaults("US", &mc, &sc, seq, nullptr);
  CHECK(mc == 44u && sc == 149u && seq[2] == 149u);

  uint8_t buf[2048] = {};
  int32_t val = 0;
  uint32_t len = sizeof(buf);

  // HARDWARE_VERSION, DRIVER_VERSION, CAPS, VIRTUAL_IF_ROLE
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 0, PIANO_A80211_HARDWARE_VERSION, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(std::strcmp(reinterpret_cast<const char *>(buf), "WCN7860") == 0);

  len = sizeof(buf);
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 0, PIANO_A80211_DRIVER_VERSION, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(std::strcmp(reinterpret_cast<const char *>(buf), "PianoWifi-AWDL 1") == 0);

  len = PIANO_AWDL_CAPS_BYTES;
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 0, PIANO_A80211_CARD_CAPS, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(len == PIANO_AWDL_CAPS_BYTES);
  CHECK((buf[4] & 0x01u) != 0u);  // bit 32: AWDL
  CHECK((buf[9] & 0x01u) == 0u);  // bit 72: NAN off

  len = 0u;
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 0, PIANO_A80211_VIRTUAL_IF_ROLE, &val, &len, nullptr, 0u) == 0);
  CHECK(val == 6);

  // NAN & LLW rejection
  len = 0u;
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 0, 275, &val, &len, nullptr, 0u) == EOPNOTSUPP);
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 1, PIANO_A80211_LLW_IF_CREATE, &val, &len, nullptr, 0u) == EOPNOTSUPP);
  CHECK(h.st->nan_rejects == 1u);

  // Infra AirPlay suppression vs Explicit AirDrop activation
  std::memset(buf, 0, sizeof(buf));
  writeU32(buf, 1u);
  writeU32(buf + 4u, 1u);  // OP_ADD
  writeU32(buf + PIANO_AWDL_PEER_TRAFFIC_UID_LEN_OFF, 16u);
  std::memcpy(buf + PIANO_AWDL_PEER_TRAFFIC_UID_OFF, "AirPlayXPCHelper", 16u);
  writeU32(buf + PIANO_AWDL_PEER_TRAFFIC_ACTIVE_OFF, 1u);
  len = PIANO_AWDL_PEER_TRAFFIC_BYTES;
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 1, PIANO_A80211_AWDL_PEER_TRAFFIC, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(h.st->infra_airplay_active == 1u && h.st->sync_enabled == 0u);

  // Now add explicit AirDrop service params + PEER_SVC_REQ -> should override suppression and emit 0x02 TLV
  std::memset(buf, 0, sizeof(buf));
  writeU32(buf, 1u);
  writeU32(buf + 4u, 2u);   // count/values
  writeU32(buf + 8u, 1u);   // service_params bitmap
  writeU32(buf + 12u, 1u);  // bit 0 value (non-zero = active service param)
  len = 64u;
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 1, PIANO_A80211_AWDL_SERVICE_PARAMS, &val, &len, buf, sizeof(buf)) == 0);

  static const uint8_t kD2dAirDropPtr[] = {
      0x02u, 35u, 0x00u,  // tag=2 (ServiceResponse), record_len=35
      13u, 0x00u,         // kl=13 (11B name + rr + class)
      8u, '_', 'a', 'i', 'r', 'd', 'r', 'o', 'p', 0xc0u, 0x0cu,
      PIANO_AWDL_RR_PTR, 0x01u,
      16u, 0x00u,         // vl=16
      0x00u, 0x00u,       // frag=0
      4u, 'h', 'o', 's', 't', 8u, '_', 'a', 'i', 'r', 'd', 'r', 'o', 'p', 0xc0u, 0x0cu,
  };
  std::memset(buf, 0, sizeof(buf));
  writeU32(buf, 1u);
  // local MAC stays all-zeros at buf + 4..9, is_delete = 0 at buf + 10
  writeU16(buf + 16u, uint16_t(sizeof(kD2dAirDropPtr)));
  std::memcpy(buf + 20u, kD2dAirDropPtr, sizeof(kD2dAirDropPtr));
  len = 20u + uint32_t(sizeof(kD2dAirDropPtr));
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 1, PIANO_A80211_AWDL_PEER_SVC_REQ, &val, &len, buf, sizeof(buf)) == 0);
  CHECK(h.st->active_service_count == 1u);
  const size_t tlv2Off = (h.lastSvcTlvs.size() >= 3u) ? (3u + size_t(h.lastSvcTlvs[1])) : 0u;
  CHECK(h.lastSvcTlvs.size() >= 15u && h.lastSvcTlvs[0] == 0x06u);
  CHECK(tlv2Off < h.lastSvcTlvs.size() && h.lastSvcTlvs[tlv2Off] == 0x02u);
  CHECK(h.st->sync_enabled == 1u && h.lastEnable == 1 && h.linkState == 1);

  // Peer presence -> nodes_update -> nodes_take_events
  std::memset(buf, 0, sizeof(buf));
  writeU32(buf, 1u);
  std::memcpy(buf + 4u, kPeerMacA, 6u);
  len = PIANO_AWDL_PPP_DONE_BYTES;
  CHECK(piano_awdl_handle_ioctl(h.st.get(), &h.ops, &h.err, 1, PIANO_A80211_AWDL_PEER_PRESENCE, &val, &len, buf, sizeof(buf)) == 0);
  piano_awdl_node_event evs[8] = {};
  uint32_t ne = piano_awdl_nodes_take_events(h.nodes.get(), evs, 8u);
  CHECK(ne == 1u && evs[0].kind == PIANO_AWDL_NODE_PRESENT && std::memcmp(evs[0].mac, kPeerMacA, 6u) == 0);

  // Action frame RX event builder
  uint8_t rawAct[160] = {};
  const uint32_t actLen = makeAppleAwdlAction(rawAct, sizeof(rawAct), kPeerMacA, awdlp2a::kAwdlSubtypePsf);
  CHECK(actLen == kPsfFrameBytes);
  piano_awdl_action_meta meta = {};
  std::memcpy(meta.src_mac, kPeerMacA, 6u);
  std::memcpy(meta.bssid, kPianoAwdlBssid, 6u);
  meta.freq_mhz = 2437u;
  meta.rssi_dbm = -42;
  meta.rx_ts_us = 100000ULL;
  size_t evLen = 0u;
  CHECK(piano_awdl_build_af_rx_event(&meta, rawAct + 24u, actLen - 24u, buf, sizeof(buf), &evLen) == 1);
  CHECK(evLen == PIANO_AWDL_ACT_FRM_HDR_BYTES + actLen - 24u);

  // Sleep quiesce & wake restore
  piano_awdl_handle_sleep(h.st.get(), &h.ops);
  CHECK(h.st->sleeping == 1u && h.st->sync_enabled == 0u && h.quiesceCalls == 1 && h.linkState == 0);
  piano_awdl_handle_wake(h.st.get(), &h.ops);
  CHECK(h.st->sleeping == 0u && h.st->power_on == 1u);
}

static void testReceiveFilter()
{
  {
    uint8_t desc[kRxDescBytes] = {};
    writeU32(desc + kRxMpduInfo4, kRxMpduHeaderValid | 0x80u);
    writeU16(desc + kRxMpduInfo3, kRxMpduAstValid);
    writeU16(desc + kRxDescPeerId, 10u);
    writeU16(desc + kRxMpduSeqCtrl, 0xffe0u);
    desc[kRxMpduFc] = 0x88u;
    desc[kRxMpduFc + 1] = 0x42u;
    desc[kRxMpduQos] = 6;
    std::memcpy(desc + kRxMpduAddr1, kPrimaryMac, 6u);
    std::memcpy(desc + kRxMpduAddr2, kPeerMacA, 6u);
    uint32_t tid = 0;
    uint16_t sn = 0;
    CHECK(stationQos(desc, kPrimaryMac, kPeerMacA, 10u, tid, sn) && tid == 6 && sn == 4094);
    CHECK(!stationQos(desc, kPrimaryMac, kPeerMacA, 11u, tid, sn));
    CHECK(!stationQos(desc, kPeerMacA, kPrimaryMac, 10u, tid, sn));
    CHECK(!stationQos(desc, kPrimaryMac, kPrimaryMac, 10u, tid, sn));
    auto reject = [&](uint32_t offset, uint8_t mask) {
      desc[offset] ^= mask;
      CHECK(!stationQos(desc, kPrimaryMac, kPeerMacA, 10u, tid, sn));
      desc[offset] ^= mask;
    };
    reject(kRxMpduInfo4, 0x80u);
    reject(kRxMpduInfo3 + 1, 0x20u);
    reject(kRxMpduFc, 0x80u);
    reject(kRxMpduFc + 1, 2u);
    reject(kRxMpduFc + 1, 4u);
    reject(kRxMpduSeqCtrl, 1u);
    reject(kRxMpduQos, 0x80u);
    reject(kRxMpduQos, 8u);
  }
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->resetAll(kPrimaryMac);
  CHECK(rt->filterIdle() && !rt->filter.mode);
  rt->configuredEnabled = true;
  CHECK(!rt->filterIdle());
  rt->configuredEnabled = false;
  rt->mon.state = MonState::kHttRestoreHost0;
  CHECK(!rt->filterIdle());
  rt->mon.forceOff();
  rt->roc.state = RocState::kDeletingVdev;
  CHECK(!rt->filterIdle());
  rt->roc.forceDisabled();
  rt->txCount = 1;
  CHECK(!rt->filterIdle());
  rt->txCount = 0;
  rt->quiescing = true;
  CHECK(!rt->filterIdle());
  rt->quiescing = false;
  CHECK(rt->filterIdle());

  uint8_t base[72], host[72], mon[72], clear[72];
  static_assert(sizeof(base) == kHttRxSelectionWords * 4u);
  for (uint32_t radio : {0u, 1u}) {
    CHECK(httBuildRxSelection(base, sizeof(base), radio) == sizeof(base));
    CHECK(buildAwdlRxSelectionMonStatus(clear, sizeof(clear), radio, false) == sizeof(clear));
    for (uint32_t mode = 0; mode <= RxFilter::kShortOrder + 1; ++mode) {
      if (mode >= 2048u && mode != RxFilter::kOpenWindow && mode != RxFilter::kShortOrder) {
        CHECK(!RxFilter::valid(mode));
        continue;
      }
      RxFilter f{mode};
      CHECK(f.openWindow() == (mode == 2224u));
      CHECK(f.orderHold() == (mode == 4272u ? 16u : 48u));
      CHECK(f.renewStation() == bool(mode & 128u));
      CHECK(f.vht20() == bool(mode & 16u));
      CHECK(f.filtersOnly() == bool(mode & 32u));
      CHECK(f.monitorData() == !(mode & 64u));
      CHECK(buildAwdlRxSelectionHostBuf(host, sizeof(host), radio, true, f) == sizeof(host));
      CHECK(buildAwdlRxSelectionMonStatus(mon, sizeof(mon), radio, true, f) == sizeof(mon));
      const uint32_t h = mode & 3u;
      const bool mgmt = !(mode & 1024u);
      const uint32_t actions = 0x4800u | ((mode & 256u) ? 0u : 0x1200u) | ((mode & 512u) ? 0u : 0x2400u);
      for (uint32_t i = 0; i < kHttRxSelectionWords; ++i) {
        uint32_t want = readU32(base + 4u * i);
        if (h != 3 && i == 1) want |= (mgmt ? 7u << 16 : 0u) | (!h ? 7u << 22 : 0u);
        if (h != 3 && i == 3) want |= actions;
        if (h < 2 && i == 5) want |= (1u << 20) | (1u << 23);
        if (h != 3 && i == 11) want |= (mgmt ? 1u << 17 : 0u) | (!h ? 1u << 19 : 0u);
        CHECK(readU32(host + 4u * i) == want);
      }
      CHECK(readU32(mon + 12) == actions);
      CHECK(readU32(mon + 20) == ((mode & 64u) ? 0u : ((1u << 20) | (1u << 23))));
      CHECK(readU32(mon + 24) == kHttRxSelMonStatusTlvs);
      CHECK(readU32(mon + 44) == ((1u << 17) | ((mode & 68u) ? 0u : 1u << 19)));
      CHECK(readU32(mon + 4) == ((kRxBufferBytes & 0xffffu) | (7u << 16) | ((mode & 68u) ? 0u : 7u << 22)));
      CHECK(buildAwdlRxSelectionHostBuf(host, sizeof(host), radio, false, f) == sizeof(host));
      CHECK(buildAwdlRxSelectionMonStatus(mon, sizeof(mon), radio, false, f) == sizeof(mon));
      CHECK(!std::memcmp(base, host, sizeof(base)) && !std::memcmp(mon, clear, sizeof(clear)));
    }
  }
  CHECK(!buildAwdlRxSelectionHostBuf(host, sizeof(host), 0, true, RxFilter{2048}));
  CHECK(!buildAwdlRxSelectionHostBuf(host, sizeof(host), 0, true, RxFilter{2225}));
  CHECK(!buildAwdlRxSelectionMonStatus(mon, sizeof(mon), 0, true, RxFilter{0x80000000u}));
  CHECK(!buildAwdlRxSelectionHostBuf(host, 71, 0, true, RxFilter{3}));
  CHECK(!buildAwdlRxSelectionMonStatus(mon, 71, 0, true, RxFilter{4}));
  for (uint8_t profile : {kRocProfileFull, kRocProfileOffchan, kRocProfileLegacy}) {
    WmiWriter w;
    uint8_t original[512], reduced[512];
    const uint32_t n = buildRocStartScan(w, original, sizeof(original), kRocScanIdBase, kAwdlVdevId,
                                         5745u, kDefaultDwellMs, profile);
    CHECK(n > 68 && buildRocStartScan(w, reduced, sizeof(reduced), kRocScanIdBase, kAwdlVdevId,
                                      5745u, kDefaultDwellMs, profile, RxFilter{8}) == n);
    const uint32_t flags = readU32(original + 8u + 14u * 4u);
    CHECK(bool(flags & kWmiScanFlagPromisc) == (profile == kRocProfileFull));
    writeU32(original + 8u + 14u * 4u, flags & ~kWmiScanFlagPromisc);
    CHECK(!std::memcmp(original, reduced, n));
  }
}

static void testFiltersWithoutMonitorVdev()
{
  using Kind = MonitorVdevEngine::Action::Kind;
  // Exercise normal close, quiesce during setup, and a rejected HTT
  // request at each of the eight command boundaries. No VDEV command
  // may be produced even during partial setup or after a late event.
  for (unsigned stop = 0; stop <= 4; ++stop) {
    for (unsigned fault = 0; fault <= 8; ++fault) {
      for (bool urgent : {false, true}) {
        MonitorVdevEngine m;
        CHECK(m.configure(kPrimaryMac));
        unsigned applied = 0, recovered = 0, failures = 0;
        for (unsigned i = 0; i < stop; ++i) {
          auto a = m.step(true, false, 5220u, 1000u + i, true);
          CHECK(a.kind == Kind::kSendHttCfg && a.enableAwdl && a.radio == (i & 1u) && a.isMonStatus == (i >= 2u));
          CHECK(m.ownsErrDst() == (applied != 0u));
          CHECK(!m.vdevCreated && !m.vdevStarted && !m.vdevUp && !m.cmdInFlight);
          const auto retry = m.step(true, false, 5220u, 1000u + i, true);
          CHECK(retry.kind == a.kind && retry.enableAwdl == a.enableAwdl && retry.radio == a.radio &&
                retry.isMonStatus == a.isMonStatus);
          if (i == fault) {
            m.onCommandFailed(a, 1000u + i);
            ++failures;
            break;
          }
          m.onCommandSent(a, 1000u + i);
          ++applied;
          CHECK(m.ownsErrDst());
          CHECK(m.onVdevDeleteResp(kMonVdevId) && m.ownsErrDst());
        }
        if (applied == 4u) {
          CHECK(m.state == MonState::kActive);
          CHECK(m.step(true, false, 5220u, 1010u, true).kind == Kind::kNone);
        }
        if (applied) {
          for (unsigned i = 0; i < 4u; ++i) {
            auto a = m.step(urgent, urgent, 5220u, 1020u + i, true);
            CHECK(a.kind == Kind::kSendHttCfg && !a.enableAwdl && a.radio == (i & 1u) && a.isMonStatus == (i >= 2u));
            CHECK(m.ownsErrDst());
            if (i + 4u == fault) {
              m.onCommandFailed(a, 1020u + i);
              ++failures;
            } else {
              m.onCommandSent(a, 1020u + i);
              ++recovered;
            }
          }
        }
        CHECK(!m.ownsErrDst());
        CHECK(m.step(false, false, 5220u, 1030u, true).kind == Kind::kNone);
        CHECK(m.step(false, false, 5220u, 1031u, true).kind == Kind::kNone);
        CHECK(m.state == MonState::kOff && !m.creates && !m.starts && !m.deletes);
        CHECK(m.httCfgSent == applied && m.httRestoreSent == recovered && m.httFailed == failures);
        CHECK(m.step(true, false, 5220u, 1040u, false).kind == Kind::kSendVdevCreate);
      }
    }
  }
}

// ========================================================================= Suite 3
void testEngineProtocolAndMachines()
{
  // Eth <-> 802.11 LLC/SNAP roundtrip (MTU 1484 TX / 1500 RX)
  uint8_t ethIn[1484] = {};
  buildIpv6Eth(ethIn, kPeerMacA, kPrimaryMac, 17u, 1430u, 0u, 5353u, 5353u, 0u);
  uint8_t dot11[kAwdlFrameMax] = {};
  const uint32_t dlen = encapEthToDot11Data(ethIn, sizeof(ethIn), kPrimaryMac, 0x321u, dot11, sizeof(dot11), true);
  CHECK(dlen == 26u + kAwdlLlcSnapBytes + kAwdlDataHdrBytes + 2u + (sizeof(ethIn) - 14u));
  CHECK(isAwdlDataFrame(dot11, dlen));
  CHECK(dot11[26 + 8] == 0x03u && dot11[26 + 9] == 0x04u);

  uint8_t ethOut[kAwdlEthMax] = {};
  const uint32_t elen = decapDot11DataToEth(dot11, dlen, ethOut, sizeof(ethOut));
  CHECK(elen == sizeof(ethIn));
  CHECK(std::memcmp(ethOut, ethIn, sizeof(ethIn)) == 0);

  // Wrong BSSID must fail decap
  dot11[16] ^= 0xffu;
  CHECK(decapDot11DataToEth(dot11, dlen, ethOut, sizeof(ethOut)) == 0u);

  // Monitor VDEV state machine & fallback to 5745 MHz
  MonitorVdevEngine mon;
  CHECK(mon.configure(kPrimaryMac));
  uint64_t t = 1000u;
  auto a = mon.step(true, false, 5220u, t);
  CHECK(a.kind == MonitorVdevEngine::Action::Kind::kSendVdevCreate);
  mon.onCommandSent(a, t);
  CHECK(mon.step(true, false, 5220u, t + 10u).kind == MonitorVdevEngine::Action::Kind::kNone);
  t += kMonSettleMs;
  a = mon.step(true, false, 5220u, t);
  CHECK(a.kind == MonitorVdevEngine::Action::Kind::kSendVdevStart && a.freqMhz == 5220u);
  mon.onCommandSent(a, t);
  // Simulate firmware failing 5220 -> should fall back to 5745
  CHECK(mon.onVdevStartResp(kMonVdevId, 1u, t + 5u));
  CHECK(mon.fallbacks == 1u && mon.activeFreqMhz == kMonFallbackFreqMhz);
  CHECK(mon.onVdevStartResp(kMonVdevId, kWmiVdevStartOk, t + 10u));
  a = mon.step(true, false, 5220u, t + 15u);
  CHECK(a.kind == MonitorVdevEngine::Action::Kind::kSendVdevUp);
  mon.onCommandSent(a, t + 15u);
  for (int i = 0; i < 4; ++i) {
    a = mon.step(true, false, 5220u, t + 20u + uint64_t(i));
    CHECK(a.kind == MonitorVdevEngine::Action::Kind::kSendHttCfg && a.enableAwdl);
    mon.onCommandSent(a, t + 20u + uint64_t(i));
  }
  CHECK(mon.state == MonState::kActive && mon.ownsErrDst());

  // HTT 0x0c filter bit verification
  uint8_t selHost[kHttRxSelectionWords * 4u] = {};
  uint8_t selMon[kHttRxSelectionWords * 4u] = {};
  CHECK(buildAwdlRxSelectionHostBuf(selHost, sizeof(selHost), 0u, true) == sizeof(selHost));
  CHECK(buildAwdlRxSelectionMonStatus(selMon, sizeof(selMon), 0u, true) == sizeof(selMon));
  CHECK(readU32(selHost + 4u * 3u) == kHttRxSelFlags1ActionAll);
  CHECK((readU32(selHost + 4u * 5u) & kHttRxSelFlags3MoData) == kHttRxSelFlags3MoData);
  CHECK(readU32(selMon + 4u * 3u) == kHttRxSelFlags1ActionAll);
  CHECK(readU32(selMon + 4u * 5u) == kHttRxSelFlags3MoData);

  // SW2WBM + ReinjectDedup + synthetic drainMonitorErrDst
  std::vector<uint8_t> arenaMem(32u * 1024u * 1024u, 0u);
  Arena arena;
  arena.va = arenaMem.data();
  arena.bus = 0x80000000ULL;
  arena.bytes = uint32_t(arenaMem.size());
  Dp dp;
  HttRx htt;
  ChipIo cio = {};
  // Use simple dummy IO avoiding capture in ChipIo function pointers
  struct RegCap { uint32_t reg; uint32_t val; bool sawR0; uint32_t writes; } regCap = {};
  cio.ctx = &regCap;
  cio.read = [](void *, uint32_t) -> uint32_t { return 0u; };
  cio.write = [](void *c, uint32_t reg, uint32_t val) {
    auto *rc = static_cast<RegCap *>(c);
    rc->reg = reg;
    rc->val = val;
    if (reg == kSw2WbmR0) rc->sawR0 = true;
    ++rc->writes;
  };
  std::unique_ptr<AwdlHwRuntime> rt(new AwdlHwRuntime{});
  rt->resetAll(kPrimaryMac);
  CHECK(httPlan(htt, arena, true));
  CHECK(dpPlan(dp, arena, &htt));
  CHECK(sw2wbmPlan(rt->sw2wbm, arena));
  dp.programmed = true;
  sw2wbmProgram(dp, cio, rt->sw2wbm);
  CHECK(regCap.sawR0 && regCap.writes > 0u);

  // Populate 1 HTT_ERR_DST entry pointing to 1 link descriptor pointing to 1 raw 802.11 AWDL data MSDU
  htt.ring[kHttErrDst].announced = 1u;
  const uint32_t linkIdx = 1u;
  const uint64_t linkBus = dp.linkBus + uint64_t(linkIdx) * kDpLinkDescBytes;
  uint8_t *linkVa = dp.linkVa + uint64_t(linkIdx) * kDpLinkDescBytes;
  const uint32_t bufCookie = 3u;
  const uint64_t bufBus = htt.refillBus[bufCookie];
  uint8_t *bufVa = htt.refillVa[bufCookie];
  std::memset(bufVa, 0, kRxBufferBytes);
  // Raw/NativeWifi decap = 1 (kRxDecapNativeWifi) + MSDU_DONE
  dpdetail::put32(bufVa + kRxDescInfo11, (kRxDecapNativeWifi & kRxDescDecapMask) << kRxDescDecapShift);
  dpdetail::put32(bufVa + kRxDescInfo10, dlen);
  dpdetail::put32(bufVa + kRxDescInfo12, 0x03020327u);
  dpdetail::put32(bufVa + kRxDescInfo14, kRxDescMsduDone);
  // Restore valid AWDL BSSID in dot11 frame before copying to RX buffer
  dot11[16] ^= 0xffu;
  std::memcpy(bufVa + kRxDescBytes, dot11, dlen);
  // MSDU info inside link desc
  uint8_t *msdu = linkVa + kDpLinkMsduAt;
  dpdetail::put32(msdu + 0u, uint32_t(bufBus & 0xffffffffu));
  dpdetail::put32(msdu + 4u, uint32_t(bufBus >> 32u) | ((bufCookie & 0xfffffu) << 12u));
  dpdetail::put32(msdu + 8u, (dlen & kDpMsduLenMask) << kDpMsduLenShift);
  // Error ring entry 0
  uint8_t *ent = htt.ring[kHttErrDst].va;
  dpdetail::put32(ent + 0u, uint32_t(linkBus & 0xffffffffu));
  dpdetail::put32(ent + 4u, uint32_t(linkBus >> 32u) | ((linkIdx & 0xfffffu) << 12u));
  dpdetail::put32(ent + 24u, 0x00080001u);  // push_reason = 1 (not overflow/flush), seq = 1
  *htt.ring[kHttErrDst].head = htt.ring[kHttErrDst].entryWords;

  uint32_t rawSeen = 0u, ethReinj = 0u;
  const uint32_t drained = drainMonitorErrDst(
      dp, htt, cio, rt->sw2wbm, rt->mon, rt->dedup, t,
      [&](uint32_t, const uint8_t *, uint32_t) { ++ethReinj; },
      [&](const uint8_t *f, uint32_t l, uint32_t phy) {
        CHECK(phy == 0x03020327u);
        if (isAwdlDataFrame(f, l)) {
          uint8_t out[kAwdlEthMax];
          if (decapDot11DataToEth(f, l, out, sizeof(out)) == sizeof(ethIn)) ++rawSeen;
        }
      });
  CHECK(drained == 1u && rawSeen == 1u && ethReinj == 0u);
  CHECK(rt->mon.rawToAwdl == 1u && rt->mon.sw2wbmReturned == 1u);
  // Check SW2WBM rel_info0 == 0x44
  CHECK(dpdetail::get32(rt->sw2wbm.va + 8u) == kWbmRelInfo0SwIdleMsduLink);
  CHECK(regCap.reg == kSw2WbmR2);

  // ReinjectDedup 250ms window
  CHECK(!rt->dedup.isDuplicate(5u, 0u, 100u, 1000u));
  CHECK(rt->dedup.isDuplicate(5u, 0u, 100u, 1100u));
  CHECK(!rt->dedup.isDuplicate(5u, 0u, 100u, 1300u));

  // P2pRocEngine lifecycle, PSF TX, profile fallback, urgent sleep teardown, pruneAndElect
  uint8_t derived[6] = {};
  piano_awdl_derive_mac(kPrimaryMac, derived);
  P2pRocEngine roc;
  roc.setDirectMac(derived);
  P2pRocEngine::TickContext ctx;
  ctx.wantedMode = kModeActivePsf;
  ctx.hasTxBuf = true;
  ctx.txSocialMask = kAllSocialMask;
  ctx.nowMs = 2000u;
  auto ra = roc.step(ctx);
  CHECK(ra.kind == P2pRocEngine::Action::Kind::kSendVdevCreate);
  roc.onCommandSent(ra, 2000u);
  ctx.nowMs = 2000u + kVdevSettleMs;
  ra = roc.step(ctx);
  CHECK(ra.kind == P2pRocEngine::Action::Kind::kSendRocStart);
  roc.onCommandSent(ra, ctx.nowMs);
  WmiScanEvent sev = {};
  sev.type = kWmiScanEvForeignChannel;
  sev.scanId = ra.scanId;
  CHECK(roc.onScanEvent(sev, ctx.nowMs + 5u) && roc.state == RocState::kRocOnChannel);
  ctx.nowMs += 10u;
  ra = roc.step(ctx);
  CHECK(ra.kind == P2pRocEngine::Action::Kind::kSendPsfTx && (ra.descId & kTxDescMask) == kTxDescBase);
  roc.onCommandSent(ra, ctx.nowMs);
  MgmtTxComplete mtc = {};
  mtc.descId = ra.descId;
  mtc.status = kWmiMgmtTxStatusOk;
  CHECK(roc.onMgmtTxComplete(mtc) && roc.txAcked == 1u && !roc.txInFlight);

  // Urgent teardown
  ctx.preempt = PreemptReason::kSleepOrStop;
  ctx.nowMs += 10u;
  ra = roc.step(ctx);
  CHECK(ra.kind == P2pRocEngine::Action::Kind::kSendRocStop);
  roc.onCommandSent(ra, ctx.nowMs);
  WmiScanEvent stopEv = {};
  stopEv.type = kWmiScanEvCompleted;
  stopEv.scanId = ra.scanId;
  CHECK(roc.onScanEvent(stopEv, ctx.nowMs + 2u));
  ctx.nowMs += 3u;
  ra = roc.step(ctx);
  CHECK(ra.kind == P2pRocEngine::Action::Kind::kSendVdevDelete);
  roc.onCommandSent(ra, ctx.nowMs);
  CHECK(roc.onVdevDeleteResp(kAwdlVdevId) && !roc.isActive());

  // pruneAndElect clears stale peer + drops BA peer using copied MAC (not cleared buffer)
  rt->resetAll(kPrimaryMac);
  rt->touchPeer(kPeerMacA, -45, 5745u, 0xa2u, 100u, 1000u);
  rt->touchPeer(kPeerMacB, -55, 2437u, 0xa2u, 70u, 5000u);
  CHECK(rt->ba.ensurePeer(kPeerMacA, false, 1u) >= 0);
  rt->pruneAndElect(1000u + kAwdlPeerStaleMs + 10u);
  CHECK(rt->ba.findPeer(kPeerMacA) == -1);
  CHECK(std::memcmp(rt->masterMac, kPeerMacB, 6u) == 0 && rt->isMaster == 0u);
}

// ========================================================================= Suite 4
void testCleanRoomBaSessionAndDeadline()
{
  AwdlBaManager ba;
  uint8_t frame[kBaAddbaFrameBytes] = {};
  uint64_t coexHold = 0u;

  // Build ADDBA Request from peer A on AWDL BSSID
  AwdlBaManager::buildAddbaAction(frame, kPrimaryMac, kPeerMacA, kPianoAwdlBssid,
                                  kBaActReq, 9u, 0u, 0u, 64u, 77u, 1u);
  CHECK(ba.enqueueRxFrame(frame, sizeof(frame), 1000u, coexHold, kPrimaryMac));
  CHECK(coexHold == 1000u + kCoexHoldMs || coexHold == 1000u + kBaReqHoldMs);

  // Non-AWDL BSSID must be rejected cleanly so en0 baEvent handles it
  uint8_t staFrame[kBaAddbaFrameBytes] = {};
  AwdlBaManager::buildAddbaAction(staFrame, kPrimaryMac, kPeerMacA, kPeerMacB, kBaActReq, 2u, 0u, 0u, 64u, 1u, 1u);
  CHECK(!ba.enqueueRxFrame(staFrame, sizeof(staFrame), 1000u, coexHold, kPrimaryMac));

  // Case 1: REO setup fails -> decline with status 37
  uint16_t actionSeq = 1u;
  uint16_t lastRespStatus = 999u;
  uint32_t txCount = 0u;
  ba.drainRxEvents(
      1010u, true, actionSeq, kPrimaryMac,
      [&](const uint8_t *sa) { return ba.ensurePeer(sa, false, 1u); },
      [&](const uint8_t *, uint8_t, uint16_t, uint16_t) { return false; },
      [&](const uint8_t *resp, uint32_t rlen) {
        if (rlen == kBaAddbaFrameBytes) {
          lastRespStatus = getLe16(resp + 27u);
          ++txCount;
        }
        return true;
      });
  CHECK(txCount == 1u && lastRespStatus == kBaStatusDeclined);
  CHECK(ba.reqRx == 1u && ba.respTx == 1u);
  CHECK(!ba.isPeerBaReady(ba.findPeer(kPeerMacA), 1010u));

  // Case 2: REO setup succeeds -> ADDBA Resp status 0 (SUCCESS)
  CHECK(ba.enqueueRxFrame(frame, sizeof(frame), 1100u, coexHold, kPrimaryMac));
  int reoOrderCheck = 0;
  ba.drainRxEvents(
      1110u, true, actionSeq, kPrimaryMac,
      [&](const uint8_t *sa) { return ba.ensurePeer(sa, false, 1u); },
      [&](const uint8_t *, uint8_t tid, uint16_t win, uint16_t ssn) {
        CHECK(tid == 0u && win == 64u && ssn == 77u);
        reoOrderCheck = 1;
        return true;
      },
      [&](const uint8_t *resp, uint32_t) {
        CHECK(reoOrderCheck == 1);
        lastRespStatus = getLe16(resp + 27u);
        ++txCount;
        return ba.reserveReply(3u);
      });
  CHECK(txCount == 2u && lastRespStatus == kBaStatusSuccess);
  CHECK(!ba.isPeerBaReady(ba.findPeer(kPeerMacA), 1110u));
  CHECK(!ba.completeReply(4u, true) && ba.baRxOkCount() == 0);
  CHECK(ba.completeReply(3u, true));
  CHECK(ba.isPeerBaReady(ba.findPeer(kPeerMacA), 1110u));

  // Case 3: Duplicate within 1000ms must NOT tear down REO again (still sends ADDBA Resp 0)
  CHECK(ba.enqueueRxFrame(frame, sizeof(frame), 1500u, coexHold, kPrimaryMac));
  bool reoCalledOnDup = false;
  ba.drainRxEvents(
      1510u, true, actionSeq, kPrimaryMac,
      [&](const uint8_t *sa) { return ba.ensurePeer(sa, false, 1u); },
      [&](const uint8_t *, uint8_t, uint16_t, uint16_t) { reoCalledOnDup = true; return true; },
      [&](const uint8_t *, uint32_t) { ++txCount; return true; });
  CHECK(!reoCalledOnDup && txCount == 3u);

  // Case 4: Stale queue (> 400ms) skipped without sending
  CHECK(ba.enqueueRxFrame(frame, sizeof(frame), 2000u, coexHold, kPrimaryMac));
  uint32_t beforeStale = txCount;
  ba.drainRxEvents(
      2000u + kBaRxExpiryMs + 50u, true, actionSeq, kPrimaryMac,
      [&](const uint8_t *sa) { return ba.ensurePeer(sa, false, 1u); },
      [&](const uint8_t *, uint8_t, uint16_t, uint16_t) { return true; },
      [&](const uint8_t *, uint32_t) { ++txCount; return true; });
  CHECK(txCount == beforeStale);

  // Case 5: Initiator ADDBA backoff + 400ms baTxFirstMs deadline + DELBA reset
  ba.reset();
  const int pIdx = ba.ensurePeer(kPeerMacB, false, 1u);
  CHECK(pIdx >= 0);
  uint32_t reqSent = 0u;
  uint8_t lastToken = 0u;
  auto txInit = [&](const uint8_t *req, uint32_t rlen) -> bool {
    CHECK(rlen == kBaAddbaFrameBytes && req[24] == awdl::kBaCategory && req[25] == kBaActReq);
    lastToken = req[26];
    ++reqSent;
    return true;
  };
  CHECK(ba.pollInitiatorAddba(kPeerMacB, 3000u, true, kPrimaryMac, actionSeq, txInit));
  CHECK(reqSent == 1u);
  CHECK(!ba.isPeerBaReady(pIdx, 3200u));
  // Too early for 300ms backoff
  CHECK(!ba.pollInitiatorAddba(kPeerMacB, 3250u, true, kPrimaryMac, actionSeq, txInit));
  // 300ms backoff elapsed -> attempt 2
  CHECK(ba.pollInitiatorAddba(kPeerMacB, 3300u, true, kPrimaryMac, actionSeq, txInit));
  CHECK(reqSent == 2u);
  // 400ms baTxFirstMs deadline expires at 3400ms -> peer unblocks even without ADDBA Resp!
  CHECK(ba.isPeerBaReady(pIdx, 3400u));

  // Matching ADDBA Resp marks baTxOk, DELBA clears it
  AwdlBaManager::buildAddbaAction(frame, kPrimaryMac, kPeerMacB, kPianoAwdlBssid,
                                  kBaActResp, lastToken, kBaStatusSuccess, 0u, 64u, 0u, 2u);
  CHECK(ba.enqueueRxFrame(frame, sizeof(frame), 3420u, coexHold, kPrimaryMac));
  ba.drainRxEvents(
      3430u, true, actionSeq, kPrimaryMac,
      [&](const uint8_t *sa) { return ba.ensurePeer(sa, false, 1u); },
      [&](const uint8_t *, uint8_t, uint16_t, uint16_t) { return true; },
      [&](const uint8_t *, uint32_t) { return true; });
  CHECK(ba.peers[pIdx].baTxOk == 1u);

  uint8_t delba[kBaDelbaFrameBytes] = {};
  AwdlBaManager::buildDelbaAction(delba, kPrimaryMac, kPeerMacB, kPianoAwdlBssid, false, 0u, 37u, 3u);
  CHECK(ba.enqueueRxFrame(delba, sizeof(delba), 3500u, coexHold, kPrimaryMac));
  ba.drainRxEvents(
      3510u, true, actionSeq, kPrimaryMac,
      [&](const uint8_t *sa) { return ba.ensurePeer(sa, false, 1u); },
      [&](const uint8_t *, uint8_t, uint16_t, uint16_t) { return true; },
      [&](const uint8_t *, uint32_t) { return true; });
  CHECK(ba.delbaRx == 1u && ba.peers[pIdx].baTxOk == 0u && ba.peers[pIdx].baTxFirstMs == 0u);

  // STA responses and frames for other AWDL devices stay out of this queue.
  ba.reset();
  staFrame[25] = kBaActResp;
  CHECK(!ba.enqueueRxFrame(staFrame, sizeof staFrame, 4000, coexHold, kPrimaryMac));
  CHECK(!ba.enqueueRxFrame(frame, sizeof frame, 4000, coexHold, kPeerMacA));
  CHECK(!ba.enqueueRxFrame(frame, sizeof frame, 4000, coexHold, nullptr));
  CHECK(ba.rxCount == 0u);
  AwdlBaManager::buildAddbaAction(frame, kPrimaryMac, kPeerMacB, kPianoAwdlBssid,
                                  kBaActReq, 1u, 0u, 6u, 32u, 110u, 8u);
  frame[1] = 4u;
  CHECK(!ba.enqueueRxFrame(frame, sizeof frame, 4000, coexHold, kPrimaryMac));
  frame[1] = 0;
  CHECK(ba.enqueueRxFrame(frame, sizeof frame, 4000, coexHold, kPrimaryMac));
  frame[26] = 2;
  CHECK(ba.enqueueRxFrame(frame, sizeof frame, 4000, coexHold, kPrimaryMac));
  bool busy = true;
  auto drain = [&](unsigned t, bool onChannel) {
    ba.drainRxEvents(t, true, actionSeq, kPrimaryMac,
        [&](const uint8_t *sa) { return ba.ensurePeer(sa, false, 1u); },
        [](const uint8_t *, uint8_t, uint16_t, uint16_t) { return false; },
        [&](const uint8_t *resp, uint32_t len) {
          CHECK(len == kBaAddbaFrameBytes && getLe16(resp + 27u) == kBaStatusDeclined);
          CHECK(ba.reserveReply(resp[26]));
          if (busy) { ba.cancelReply(resp[26]); return false; }
          return true;
        }, onChannel);
  };
  drain(4001, false);
  CHECK(!ba.pendingReply && ba.rxCount == 2);
  drain(4002, true);
  CHECK(!ba.pendingReply && ba.replyBusy == 1 && ba.rxCount == 2 && !ba.reqRx);
  busy = false;
  drain(4003, true);
  CHECK(ba.pendingReply == 1 && ba.rxCount == 1 && ba.lastReqTid == 6 && ba.lastReqWindow == 32);
  CHECK(!ba.reserveReply(2) && !ba.completeReply(2, true));
  drain(4020, true);
  CHECK(ba.pendingReply == 1 && ba.replyUnmatched == 1 && ba.respTx == 1);
  CHECK(ba.completeReply(1, true));
  drain(4021, true);
  CHECK(ba.pendingReply == 2 && ba.rxCount == 0 && ba.respTx == 2 && ba.replyOk == 1);
  ba.resetPeersOnly();
  CHECK(!ba.reserveReply(3) && ba.completeReply(2, false) && ba.replyFailed == 1);
  CHECK(!ba.reserveReply(0));
  CHECK(ba.reserveReply(4) && ba.enqueueRxFrame(frame, sizeof frame, 4100, coexHold, kPrimaryMac));
  drain(4600, true);
  CHECK(ba.pendingReply == 4 && ba.rxCount == 0 && !ba.reserveReply(5));
  ba.reset();
  CHECK(!ba.pendingReply);
}

void testRxAgreementsFollowCompletions()
{
  AwdlBaManager ba;
  uint8_t f[kBaAddbaFrameBytes] = {};
  uint16_t seq = 1;
  uint64_t hold = 0;
  uint32_t setups = 0, releases = 0, id = 32;
  int index = ba.ensurePeer(kPeerMacA, false, 1u);
  CHECK(index >= 0);
  auto &p = ba.peers[index];
  auto drain = [&] {
    ba.drainRxEvents(102, true, seq, kPrimaryMac,
        [&](const uint8_t *mac) { return ba.findPeer(mac); },
        [&](const uint8_t *, uint8_t tid, uint16_t, uint16_t) {
          CHECK(tid < 8); ++setups; return true;
        },
        [&](const uint8_t *resp, uint32_t len) {
          CHECK(len == kBaAddbaFrameBytes && getLe16(resp + 27) ==
                (((getLe16(resp + 29) >> 2) & 15) < 8 ? kBaStatusSuccess : kBaStatusDeclined));
          return ba.reserveReply(++id);
        }, true, [&](const uint8_t *mac, uint8_t tid) {
          CHECK(ba.findPeer(mac) == index && tid == 1); ++releases;
        });
  };
  auto request = [&](uint8_t tid, uint8_t token) {
    const auto n = AwdlBaManager::buildAddbaAction(f, kPrimaryMac, kPeerMacA, kPianoAwdlBssid,
        kBaActReq, token, 0, tid, 16, 400, 1);
    CHECK(ba.enqueueRxFrame(f, n, 101, hold, kPrimaryMac));
    drain();
  };
  auto stop = [&] {
    const auto n = AwdlBaManager::buildDelbaAction(f, kPrimaryMac, kPeerMacA, kPianoAwdlBssid, true, 1, 37, 2);
    CHECK(ba.enqueueRxFrame(f, n, 101, hold, kPrimaryMac));
    drain();
  };
  request(0, 1);
  CHECK(!p.baRxOk && p.baRxPending == 1 && ba.completeReply(id, true) && p.baRxOk == 1);
  request(1, 2);
  CHECK(p.baRxOk == 1 && p.baRxPending == 2 && ba.completeReply(id, false) && p.baRxOk == 1);
  request(1, 2);
  CHECK(ba.completeReply(id, true) && p.baRxOk == 3 && setups == 3);
  request(0, 1);
  CHECK(!p.baRxPending && ba.completeReply(id, false) && p.baRxOk == 3 && setups == 3);
  stop();
  CHECK(p.baRxOk == 1 && releases == 1);
  request(1, 2);
  stop();
  CHECK(!p.baRxPending && ba.completeReply(id, true) && p.baRxOk == 1 && releases == 2);
  request(15, 4);
  CHECK(ba.completeReply(id, true) && setups == 4 && p.baRxOk == 1);
  request(0, 5);
  CHECK(!p.baRxOk && p.baRxPending == 1);
  ba.dropPeer(kPeerMacA);
  CHECK(ba.ensurePeer(kPeerMacA, false, 1) == index && ba.completeReply(id, true) && !p.baRxOk);
}

// ========================================================================= Suite 5
void testIcmpv6AndBlindBreath()
{
  std::unique_ptr<AwdlHwRuntime> rt(new AwdlHwRuntime{});
  rt->resetAll(kPrimaryMac);

  uint8_t eth[128] = {};
  // NDP Router Advertisement (134) / Neighbor Solicitation (135) / MLD (130..143) MUST NOT trigger wake/coex
  for (uint8_t t = 130u; t <= 143u; ++t) {
    buildIpv6Eth(eth, rt->selfMac, kPeerMacA, 58u, 24u, t, 0u, 0u, 0u);
    CHECK(!AwdlCoexPolicy::isActiveIpv6UnicastSession(eth, sizeof(eth), rt->selfMac, true));
    CHECK(rt->enqueueRxEth(eth, sizeof(eth), 1000u));
  }
  CHECK(rt->icmpv6Ignored == 14u && rt->coexHolds == 0u && rt->hwdpCoexHoldUntilMs == 0u);

  // ICMPv6 Echo Req (128) & Echo Rep (129) DO count as active session
  buildIpv6Eth(eth, rt->selfMac, kPeerMacA, 58u, 16u, 128u, 0u, 0u, 0u);
  CHECK(AwdlCoexPolicy::isActiveIpv6UnicastSession(eth, sizeof(eth), rt->selfMac, true));
  buildIpv6Eth(eth, rt->selfMac, kPeerMacA, 58u, 16u, 129u, 0u, 0u, 0u);
  CHECK(AwdlCoexPolicy::isActiveIpv6UnicastSession(eth, sizeof(eth), rt->selfMac, true));

  // Unicast TCP port 8770 (AirDrop) triggers 8s coex hold
  buildIpv6Eth(eth, rt->selfMac, kPeerMacA, 6u, 32u, 0u, 8770u, 51234u, 0x02u);
  CHECK(AwdlCoexPolicy::isXferTriggerEth(eth, sizeof(eth)));
  CHECK(rt->enqueueRxEth(eth, sizeof(eth), 2000u));
  CHECK(rt->coexHolds == 1u && rt->hwdpCoexHoldUntilMs == 2000u + kCoexHoldMs);

  // Blind-channel 4.5s stall -> 250ms breath pause
  rt->hwdpActive = true;
  rt->hwdpFreqMhz = 5220u;
  rt->lastMgmtRxMs = 1000u;
  rt->ba.ensurePeer(kPeerMacA, false, 1u);
  rt->ba.peers[0].baRxOk = 1u;
  CHECK(!rt->stepBlindChannelBreath(true, 5220u, 8u, 5000u));  // enters xferLock at 5000ms (until 7500ms)
  CHECK(rt->hwdpXferStartMs == 5000u && rt->xferLockUntilMs == 5000u + kXferLockMs);
  CHECK(!rt->stepBlindChannelBreath(true, 5220u, 2u, 7000u));  // renews xferLock at 7000ms (until 9500ms)
  CHECK(!rt->stepBlindChannelBreath(true, 5220u, 2u, 8000u));  // renews xferLock at 8000ms (until 10500ms)
  // At 9500ms (>= 4.5s in blind channel and >= 3.5s without management RX): must breath pause 250ms!
  CHECK(rt->stepBlindChannelBreath(true, 5220u, 0u, 9500u));
  CHECK(rt->xferLockUntilMs == 0u && rt->hwdpXferPauseUntilMs == 9500u + kBlindChanPauseMs);
  // During 250ms pause, xferLock stays unlocked; after 250ms expires, can re-enter
  CHECK(!rt->stepBlindChannelBreath(true, 5220u, 4u, 9600u));
  CHECK(rt->xferLockUntilMs == 0u);
  CHECK(!rt->stepBlindChannelBreath(true, 5220u, 4u, 9760u));
  CHECK(rt->xferLockUntilMs > 9760u);
}

// ========================================================================= Suite 6
void testApple80211En0Gating()
{
  using namespace pianowifi::a80211;
  State st;
  reset(st);
  CHECK(!st.awdlEnabled);
  Identity id = {"PianoWifi 1.0", "WCN7860", "PianoWifi"};
  std::vector<uint8_t> userMem(256u, 0u);
  std::vector<uint8_t> scratch(kScratchBytes, 0u);
  UserIo io = {};
  io.ctx = &userMem;
  io.copyIn = [](void *c, uint64_t from, void *to, uint32_t n) -> int {
    auto *v = static_cast<std::vector<uint8_t> *>(c);
    const size_t off = size_t(from - 0x100000ULL);
    if (off + n > v->size()) return 14;
    std::memcpy(to, v->data() + off, n);
    return 0;
  };
  io.copyOut = [](void *c, const void *from, uint64_t to, uint32_t n) -> int {
    auto *v = static_cast<std::vector<uint8_t> *>(c);
    const size_t off = size_t(to - 0x100000ULL);
    if (off + n > v->size()) return 14;
    std::memcpy(v->data() + off, from, n);
    return 0;
  };

  Req rq = {};
  std::strcpy(rq.name, "en0");
  // Default OFF: bit 32 clear; SET 94/95/450 unsupported
  rq.type = kCardCapabilities;
  rq.length = kCapBytes;
  rq.data = 0x100000ULL;
  Answer a = handle(st, id, false, rq, io, scratch.data());
  CHECK(a.error == 0 && (userMem[4] & 0x01u) == 0u);

  rq = Req{};
  std::strcpy(rq.name, "en0");
  rq.type = kVirtualIfCreate;
  rq.value = 6;
  CHECK(handle(st, id, true, rq, io, scratch.data()).error == kErrUnsupported);
  rq.type = kVirtualIfDelete;
  CHECK(handle(st, id, true, rq, io, scratch.data()).error == kErrUnsupported);
  rq.type = kGatewayAddr;
  CHECK(handle(st, id, true, rq, io, scratch.data()).error == kErrUnsupported);

  // Enabled: bit 32 set, bit 72 clear; SET 94 role 6 allowed, non-6 rejected; 95/450 accepted
  st.awdlEnabled = true;
  std::fill(userMem.begin(), userMem.end(), 0u);
  std::fill(scratch.begin(), scratch.end(), 0u);
  rq.type = kCardCapabilities;
  rq.length = kCapBytes;
  rq.data = 0x100000ULL;
  a = handle(st, id, false, rq, io, scratch.data());
  CHECK(a.error == 0 && (userMem[4] & 0x01u) == 0x01u && (userMem[9] & 0x01u) == 0u);

  // SET kVirtualIfCreate via buffer role=6 at offset +12
  std::fill(userMem.begin(), userMem.end(), 0u);
  writeU32(userMem.data() + 12u, 6u);
  rq = Req{};
  rq.type = kVirtualIfCreate;
  rq.length = 16u;
  rq.data = 0x100000ULL;
  CHECK(handle(st, id, true, rq, io, scratch.data()).error == 0);

  // Role != 6 rejected
  writeU32(userMem.data() + 12u, 2u);
  CHECK(handle(st, id, true, rq, io, scratch.data()).error == kErrUnsupported);

  // Scalar role == 6 fallback
  rq.length = 0u;
  rq.data = 0u;
  rq.value = 6;
  CHECK(handle(st, id, true, rq, io, scratch.data()).error == 0);

  // SET 95 & 450 accepted
  rq.type = kVirtualIfDelete;
  CHECK(handle(st, id, true, rq, io, scratch.data()).error == 0);
  rq.type = kGatewayAddr;
  CHECK(handle(st, id, true, rq, io, scratch.data()).error == 0);

  reset(st);
  CHECK(!st.awdlEnabled);
}

static void testAwdlV2InterfaceAndRoleContract()
{
  using namespace pianowifi::awdl;

  // 1) Initial awdl0 ifnet flags: IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, NO IFF_UP/IFF_RUNNING.
  const uint32_t initFlags = initialAwdlIfFlags();
  CHECK((initFlags & kAwdlIfFlagBroadcast) != 0u);
  CHECK((initFlags & kAwdlIfFlagSimplex) != 0u);
  CHECK((initFlags & kAwdlIfFlagMulticast) != 0u);
  CHECK((initFlags & kAwdlIfFlagUp) == 0u);
  CHECK((initFlags & kAwdlIfFlagRunning) == 0u);

  // 2) SIOCSIFFLAGS IFF_RUNNING sync: edge-triggered only (prevents recursion).
  uint32_t setF = 0u, clrM = 0u;
  CHECK(!syncRunningFlagsOnIoctl(initFlags, setF, clrM));
  CHECK(syncRunningFlagsOnIoctl(initFlags | kAwdlIfFlagUp, setF, clrM));
  CHECK(setF == kAwdlIfFlagRunning && clrM == kAwdlIfFlagRunning);
  CHECK(!syncRunningFlagsOnIoctl(initFlags | kAwdlIfFlagUp | kAwdlIfFlagRunning, setF, clrM));
  CHECK(syncRunningFlagsOnIoctl(initFlags | kAwdlIfFlagRunning, setF, clrM));
  CHECK(setF == 0u && clrM == kAwdlIfFlagRunning);

  // 3) Role & IORegistry contract strings match 27.3 wifip2pd + Snapdragon-Hackintosh X1EEthernet.
  CHECK(std::strcmp(kAwdlVirtRole, "AirLink") == 0);
  CHECK(std::strcmp(kAwdlClassOverride, "IO80211P2PInterface") == 0);
  CHECK(std::strcmp(kEn0ClassOverride, "IO80211Interface") == 0);
  CHECK(std::strcmp(kCtrlClassOverride, "IO80211Controller") == 0);
  CHECK(en0WifiIdentityActive(0u, true));
  CHECK(!en0WifiIdentityActive(0u, false));
}

static void testRocTransmitWindow()
{
  using Kind = P2pRocEngine::Action::Kind;
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->resetAll(kPrimaryMac);
  auto &roc = rt->roc;
  P2pRocEngine::Action start;
  start.kind = Kind::kSendRocStart;
  start.scanId = kRocScanIdBase;
  start.freqMhz = 5745;
  start.socialIdx = 2;
  start.dwellMs = 100;
  P2pRocEngine::TickContext ctx;
  ctx.wantedMode = kModeUserBridge;
  ctx.hasUserTx = ctx.hasTxBuf = true;
  ctx.userTxFreq = start.freqMhz;
  ctx.txSocialMask = kAllSocialMask;
  auto event = [&](uint32_t type, uint64_t ms, uint32_t freq = 5745u, uint32_t scan = kRocScanIdBase) {
    WmiScanEvent e = {};
    e.type = type; e.freq = freq; e.scanId = scan;
    CHECK(roc.onScanEvent(e, ms));
  };
  roc.onCommandSent(start, 990);
  event(kWmiScanEvBssChannel, 991, 0);
  event(kWmiScanEvForeignChannel, 992, 5220);
  event(kWmiScanEvForeignChannel, 993, 5745, kRocScanIdBase + 1u);
  ctx.nowMs = 994;
  CHECK(!roc.canSend(994) && roc.step(ctx).kind == Kind::kNone);
  event(kWmiScanEvForeignChannel, 1000);
  ctx.nowMs = 1000;
  auto tx = roc.step(ctx);
  CHECK(roc.canSend(1000) && tx.kind == Kind::kSendUserTx);
  roc.onCommandSent(tx, ctx.nowMs);
  roc.markDataFlight(tx, 1000000, false, true, 1498);
  event(kWmiScanEvForeignChannel, 1001);
  event(kWmiScanEvForeignChannel, 1001, 0);
  CHECK(roc.canSend(1001));
  event(kWmiScanEvForeignChannelExit, 1002, 0);
  ctx.nowMs = 1002;
  CHECK(!roc.canSend(1002) && roc.step(ctx).kind == Kind::kNone && roc.txInFlightCount == 1);
  event(kWmiScanEvForeignChannel, 1003, 0);
  event(kWmiScanEvForeignChannel, 1004, 5220);
  CHECK(!roc.canSend(1004));
  event(kWmiScanEvForeignChannel, 1005);
  CHECK(roc.canSend(1005));
  event(kWmiScanEvBssChannel | kWmiScanEvForeignChannel, 1006);
  ctx.nowMs = 1006;
  ctx.syncDueKind = NW_AWDL_SYNC_MIF;
  CHECK(!roc.canSend(1006) && roc.step(ctx).kind == Kind::kNone);
  ctx.syncDueKind = NW_AWDL_SYNC_NONE;
  event(kWmiScanEvForeignChannel, 1007);
  CHECK(roc.canSend(1007) && roc.dwellEndMs == 1100 && roc.rocDeadlineMs == 1100 + kRocFwGraceMs);
  CHECK(roc.rocOnChan == 1 && roc.txInFlightCount == 1);

  // The radio dwell and the peer's advertised channel are independent.
  // A rate fallback must not bypass the guard for an established flow.
  auto &proto = rt->proto;
  proto.aw_epoch_us = 1000000;
  proto.aw_base = 0;
  proto.active_chanseq[0] = 149;
  auto &peer = proto.peers[0];
  peer.in_use = peer.has_chanseq = true;
  std::memcpy(peer.mac, kPeerMacA, 6);
  peer.chanseq[0] = 149;
  peer.chanseq[1] = 6;
  auto &slot = rt->txRing[0];
  auto *f = slot.frame;
  buildIpv6Eth(f, kPeerMacA, rt->selfMac, 6, 20, 0, 5001, 8770, 0x12);
  f[66] = 0x50;
  rt->localWindow.inspect(f, 74, 1008);
  f[19] = 32; f[66] = 0x80; f[67] = 0x10;
  slot.len = 86;
  rt->txCount = rt->txTail = 1;
  roc.offchanPauseUntilUs = 4200000;
  CHECK(!roc.offchanReady(1057536));
  CHECK(rt->pickReadyTxIndex(5745, 1057535, kPeerMacA) == 0);
  CHECK(rt->pickReadyTxIndex(5745, 1057536, kPeerMacA) == 1);
  CHECK(rt->pickReadyTxIndex(5745, 1057536, kPeerMacB) == 0);
  CHECK(rt->pickReadyTxIndex(5745, 1057536) == 0);
  peer.chanseq[1] = 149;
  CHECK(rt->pickReadyTxIndex(5745, 1093999, kPeerMacA) == 0);
  CHECK(rt->pickReadyTxIndex(5745, 1094000, kPeerMacA) == 1);
  f[67] = 0x12;
  CHECK(rt->pickReadyTxIndex(5745, 1094000, kPeerMacA) == 0);
  f[67] = 0x18; f[18] = 5; f[19] = 12;
  slot.len = 54 + 5 * 256 + 12;
  CHECK(rt->pickReadyTxIndex(5745, 1094000, kPeerMacA) == 1);
  CHECK(rt->pickReadyTxIndex(5745, 1094000) == 0);
  ++f[55]; // another connection, no local SYN
  CHECK(rt->pickReadyTxIndex(5745, 1094000, kPeerMacA) == 0);
  CHECK(rt->txCount == 1 && !rt->dataQueueDrops && !rt->dataExpired);
  event(kWmiScanEvForeignChannel, 1100);
  ctx.nowMs = 1100;
  CHECK(!roc.canSend(1100) && roc.step(ctx).kind == Kind::kNone);
  CHECK(roc.txInFlightCount == 1 && !roc.rocTimeouts);
  auto stopped = roc;
  ctx.preempt = PreemptReason::kSleepOrStop;
  const auto sleepStop = stopped.step(ctx);
  CHECK(sleepStop.kind == Kind::kSendRocStop && !sleepStop.stopIsTimeout);
  stopped.onCommandSent(sleepStop, ctx.nowMs);
  CHECK(stopped.state == RocState::kRocStopping && !stopped.canSend(ctx.nowMs));
  ctx.preempt = PreemptReason::kNone;
  ctx.nowMs = roc.rocDeadlineMs;
  auto timeout = roc;
  const auto timedStop = timeout.step(ctx);
  CHECK(timedStop.kind == Kind::kSendRocStop && timedStop.stopIsTimeout);
  event(kWmiScanEvCompleted | kWmiScanEvForeignChannel, 1101, 0);
  CHECK(roc.state == RocState::kReadyIdle && !roc.dwellEndMs && !roc.foreignOpen);
  start.scanId++;
  roc.onCommandSent(start, 1120);
  event(kWmiScanEvForeignChannel, 1121, 5745, start.scanId);
  CHECK(roc.canSend(1121) && roc.findFreeTxSlot() != tx.txSlot && roc.txInFlightCount == 1);
  MgmtTxComplete c;
  c.descId = tx.descId;
  CHECK(roc.onMgmtTxComplete(c, 1122000) && !roc.txInFlight && roc.dataOk == 1u);
  CHECK(!roc.offchanReady(1122000));
}

static void testAwdlThroughputAndCoChannelPipeline()
{
  // 1) Multi-slot consecutive dwell & STA 5 GHz co-channel Master schedule alignment.
  uint8_t selfMac[6] = {};
  piano_awdl_derive_mac(kPrimaryMac, selfMac);
  nw_awdl_proto proto = {};
  CHECK(nw_awdl_proto_init(&proto, selfMac, 1000u) == 0);
  nw_awdl_proto_set_country(&proto, "US");
  nw_awdl_proto_set_enabled(&proto, true, NW_AWDL_OPER_MODE_USER_BRIDGE, 1000u);

  // Unescalated idle_chanseq[0..3] = {44, 0, 44, 0} -> single-slot dwell (~66 ms).
  const uint32_t idleDwell = nw_awdl_proto_consecutive_slot_dwell_ms(&proto, 1000u);
  CHECK(idleDwell >= 65u && idleDwell <= NW_AWDL_ROC_MAX_DWELL_MS);

  // Align Master schedule to STA on ch 149 (5745 MHz) in US -> active_chanseq[0..3] = {149,149,149,149}.
  nw_awdl_proto_set_sta_freq(&proto, 5745u);
  CHECK(proto.preferred_5g_freq_mhz == 5745u);
  CHECK(proto.active_chanseq[0] == 149u && proto.active_chanseq[1] == 149u &&
        proto.active_chanseq[2] == 149u && proto.active_chanseq[3] == 149u);
  CHECK(proto.active_chanseq[8] == 6u && proto.active_chanseq[9] == 149u &&
        proto.active_chanseq[10] == 149u && proto.active_chanseq[11] == 44u);

  // Trigger escalation via large data TX -> 4 consecutive ch 149 slots yield ~262-264 ms continuous dwell!
  uint8_t bigEth[1024] = {};
  buildIpv6Eth(bigEth, kPeerMacA, selfMac, 6u, 960u, 0u, 8770u, 52000u, 0x18u);
  CHECK(nw_awdl_proto_note_tx_eth(&proto, bigEth, sizeof(bigEth), 1000u));
  CHECK(nw_awdl_proto_is_escalated(&proto, 1000u));
  const uint32_t burstDwell = nw_awdl_proto_consecutive_slot_dwell_ms(&proto, 1000u);
  CHECK(burstDwell >= 260u && burstDwell <= NW_AWDL_ROC_BURST_MAX_DWELL_MS);

  // 2) Co-channel (8 ms gap), off-channel burst (16 ms gap), and busy-STA protection (66 ms dwell cap).
  nw_awdl_roc_pacing_input pin = {};
  pin.sta_associated = true;
  pin.has_pending_tx = true;
  pin.escalated = true;
  pin.same_channel_as_sta = true;
  pin.slot_dwell_ms = burstDwell;
  nw_awdl_roc_pacing_plan plan = nw_awdl_compute_roc_pacing(&pin);
  CHECK(plan.gap_ms == NW_AWDL_ROC_COCHAN_GAP_MS);
  CHECK(plan.dwell_ms == burstDwell);

  pin.same_channel_as_sta = false;
  pin.sta_high_throughput = false;
  plan = nw_awdl_compute_roc_pacing(&pin);
  CHECK(plan.gap_ms == NW_AWDL_ROC_BURST_GAP_MS);
  CHECK(plan.dwell_ms == burstDwell);

  pin.sta_high_throughput = true;
  plan = nw_awdl_compute_roc_pacing(&pin);
  CHECK(plan.gap_ms == NW_AWDL_ROC_ESCALATED_GAP_MS);
  CHECK(plan.dwell_ms == NW_AWDL_ROC_MAX_DWELL_MS);

  // 3) 8-slot pipelined P2pRocEngine TX burst + due MIF interleaving + out-of-order completion & timeout.
  P2pRocEngine roc;
  roc.setDirectMac(selfMac);
  P2pRocEngine::TickContext ctx;
  ctx.wantedMode = kModeUserBridge;
  ctx.hasTxBuf = true;
  ctx.maxTxInFlight = uint8_t(kAwdlTxPipelineSlots);
  ctx.txSocialMask = kAllSocialMask;
  ctx.rxSocialMask = kAllSocialMask;
  ctx.staAssociated = true;
  ctx.staSocialIdx = 2u;  // 5745 MHz
  ctx.protoSlotFreqMhz = 5745u;
  ctx.slotDwellMs = burstDwell;
  ctx.escalated = true;
  ctx.hasUserTx = true;
  ctx.userTxFreq = 5745u;
  ctx.nowMs = 3000u;

  auto a = roc.step(ctx);
  CHECK(a.kind == P2pRocEngine::Action::Kind::kSendVdevCreate);
  roc.onCommandSent(a, ctx.nowMs);
  ctx.nowMs += kVdevSettleMs;
  a = roc.step(ctx);
  CHECK(a.kind == P2pRocEngine::Action::Kind::kSendRocStart && a.freqMhz == 5745u && a.dwellMs == burstDwell);
  roc.onCommandSent(a, ctx.nowMs);
  WmiScanEvent sev = {};
  sev.type = kWmiScanEvForeignChannel;
  sev.scanId = a.scanId;
  CHECK(roc.onScanEvent(sev, ctx.nowMs + 2u));
  ctx.nowMs += 3u;

  // Fill 7 user TX slots, then interleave a due MIF sync frame in slot 7!
  uint32_t descIds[kAwdlTxPipelineSlots] = {};
  for (uint32_t i = 0u; i < kAwdlTxPipelineSlots - 1u; ++i) {
    ctx.userTxSeq = i + 1u;
    a = roc.step(ctx);
    CHECK(a.kind == P2pRocEngine::Action::Kind::kSendUserTx && a.txSlot == i);
    roc.onCommandSent(a, ctx.nowMs);
    descIds[i] = a.descId;
  }
  ctx.syncDueKind = NW_AWDL_SYNC_MIF;
  a = roc.step(ctx);
  CHECK(a.kind == P2pRocEngine::Action::Kind::kSendMifTx && a.txSlot == kAwdlTxPipelineSlots - 1u);
  roc.onCommandSent(a, ctx.nowMs);
  descIds[kAwdlTxPipelineSlots - 1u] = a.descId;
  CHECK(roc.txInFlight && roc.txInFlightCount == kAwdlTxPipelineSlots && !roc.hasFreeTxSlot());
  // Pipeline full -> next step emits kNone until a slot completes or times out.
  ctx.syncDueKind = NW_AWDL_SYNC_NONE;
  CHECK(roc.step(ctx).kind == P2pRocEngine::Action::Kind::kNone);

  // Out-of-order completion of slot 3 immediately frees slot 3 for a new user TX!
  MgmtTxComplete mtc = {};
  mtc.descId = descIds[3];
  mtc.status = kWmiMgmtTxStatusOk;
  CHECK(roc.onMgmtTxComplete(mtc));
  CHECK(roc.txInFlight && roc.txInFlightCount == kAwdlTxPipelineSlots - 1u && roc.hasFreeTxSlot());
  ctx.userTxSeq = 99u;
  a = roc.step(ctx);
  CHECK(a.kind == P2pRocEngine::Action::Kind::kSendUserTx && a.txSlot == 3u);
  roc.onCommandSent(a, ctx.nowMs);
  descIds[3] = a.descId;

  // Complete slots 0..6, leave slot 7 to expire via kTxTimeoutMs.
  for (uint32_t i = 0u; i < kAwdlTxPipelineSlots - 1u; ++i) {
    mtc.descId = descIds[i];
    CHECK(roc.onMgmtTxComplete(mtc));
  }
  CHECK(roc.txInFlight && roc.txInFlightCount == 1u);
  ctx.hasUserTx = false;
  ctx.nowMs += kTxTimeoutMs + 1u;
  (void)roc.step(ctx);
  CHECK(!roc.txInFlight && roc.txInFlightCount == 0u && roc.txTimeouts == 1u);

  // 4) 4096-slot TX & 1024-slot RX heap ring burst capacity without overflow drops.
  std::unique_ptr<AwdlHwRuntime> rt(new AwdlHwRuntime{});
  rt->resetAll(kPrimaryMac);
  rt->setStaFreqHint(5745u);
  CHECK(kAwdlTxRingSlots == 4096u && kAwdlRxRingSlots == 1024u);
  for (uint32_t i = 0u; i < kAwdlTxRingSlots; ++i) {
    uint8_t pkt[96] = {};
    buildIpv6Eth(pkt, kPeerMacA, rt->selfMac, 17u, 40u, 0u, uint16_t(10000u + i), 8770u, 0u);
    CHECK(rt->enqueueTxEth(pkt, sizeof(pkt), 4000u + i));
    if (i < kAwdlRxRingSlots) CHECK(rt->enqueueRxEth(pkt, sizeof(pkt), 4000u + i));
  }
  CHECK(rt->txCount == 4096u && rt->rxCount == 1024u && rt->rxDropped == 0u);

  // 5) Zero-blackout 16-slot escalated active_chanseq, CN ch 44/149 dual-5G support,
  //    incoming RX 16 ms burst ROC gap, and raw 802.11 unicast Retry duplicate filter.
  for (size_t s = 0u; s < NW_AWDL_CHANSEQ_LEN; ++s) {
    CHECK(proto.active_chanseq[s] != 0u);
  }
  nw_awdl_proto cnProto = {};
  CHECK(nw_awdl_proto_init(&cnProto, selfMac, 1000u) == 0);
  nw_awdl_proto_set_country(&cnProto, "CN");
  nw_awdl_proto_set_sta_freq(&cnProto, 5220u);
  CHECK(cnProto.preferred_5g_freq_mhz == 5220u);
  CHECK(cnProto.active_chanseq[0] == 44u && cnProto.active_chanseq[8] == 6u && cnProto.active_chanseq[15] == 44u);

  nw_awdl_roc_pacing_input rxPin = {};
  rxPin.sta_associated = true;
  rxPin.has_pending_tx = false;
  rxPin.escalated = true;
  rxPin.slot_dwell_ms = burstDwell;
  nw_awdl_roc_pacing_plan rxPlan = nw_awdl_compute_roc_pacing(&rxPin);
  CHECK(rxPlan.gap_ms == NW_AWDL_ROC_BURST_GAP_MS);
  CHECK(rxPlan.dwell_ms == burstDwell);

  uint8_t ucDot11[64] = {};
  ucDot11[0] = 0x08u;
  ucDot11[1] = 0x00u;
  std::memcpy(ucDot11 + 4u, rt->selfMac, 6u);
  std::memcpy(ucDot11 + 10u, kPeerMacA, 6u);
  putLe16(ucDot11 + 22u, uint16_t(0x123u << 4u));
  CHECK(!rt->isDuplicateRxDot11Data(ucDot11, sizeof(ucDot11), 5000u));
  ucDot11[1] = 0x08u;  // Retry bit set for same SA + seq12 within 100 ms -> dropped!
  CHECK(rt->isDuplicateRxDot11Data(ucDot11, sizeof(ucDot11), 5015u));
  CHECK(rt->rxRetryDupDrops == 1u);
  // QoS TIDs have independent sequence spaces, including TID 0 vs non-QoS.
  ucDot11[0] = 0x88u;
  CHECK(!rt->isDuplicateRxDot11Data(ucDot11, sizeof(ucDot11), 5016u));
  ucDot11[24] = 5u;
  CHECK(!rt->isDuplicateRxDot11Data(ucDot11, sizeof(ucDot11), 5017u));
  CHECK(rt->isDuplicateRxDot11Data(ucDot11, sizeof(ucDot11), 5018u));
  // Rejected retries must not perpetually extend the original timestamp.
  CHECK(rt->isDuplicateRxDot11Data(ucDot11, sizeof(ucDot11), 5100u));
  CHECK(!rt->isDuplicateRxDot11Data(ucDot11, sizeof(ucDot11), 5118u));
  CHECK(!rt->isDuplicateRxDot11Data(ucDot11, 24u, 5119u));

  auto receiver = std::make_unique<AwdlHwRuntime>();
  receiver->macValid = true;
  std::memcpy(receiver->selfMac, kPrimaryMac, 6u);
  uint8_t eth[kAwdlEthMax] = {}, raw[kAwdlFrameMax] = {};
  buildIpv6Eth(eth, kPrimaryMac, kPeerMacA, 6u, 1460u, 0u, 5000u, 8770u, 0x10u);
  const uint32_t n = encapEthToDot11Data(eth, sizeof(eth), kPeerMacA, 4095u, raw, sizeof(raw));
  CHECK(isAwdlDataFrame(raw, n));
  receiver->rxCount = kAwdlRxRingSlots;
  CHECK(!receiver->receiveDot11Data(raw, n, 6000u));
  CHECK(receiver->rxDropped == 1u);
  receiver->rxCount = 0;
  raw[1] |= 8u;
  receiver->ensureProtoInit(5999);
  nw_awdl_proto_set_enabled(&receiver->proto, true, NW_AWDL_OPER_MODE_USER_BRIDGE, 5999);
  nw_awdl_rx_meta meta = {};
  std::memcpy(meta.sa, kPeerMacA, 6u);
  uint8_t enhanced[23] = {NW_AWDL_TLV_ENH_DATA_RATE_CAPS, 20, 0, 0, 0, 0x2c, 0, 0, 0xff, 0xff};
  meta.tlv_len = sizeof enhanced;
  CHECK(nw_awdl_proto_ingest_rx(&receiver->proto, &meta, enhanced, sizeof enhanced - 1u, 6000) < 0);
  CHECK(nw_awdl_proto_ingest_rx(&receiver->proto, &meta, enhanced, sizeof enhanced, 6000) >= 0);
  CHECK(receiver->receiveDot11Data(raw, n, 6001u, 0x03020327u));
  CHECK(receiver->rxRing[0].rxPhy == 0x03020327u);
  CHECK(!receiver->receiveDot11Data(raw, n, 6002u));
  CHECK(receiver->rxStats.packets == 1u && receiver->rxStats.retries == 1u && receiver->rxStats.qos == 1u);
  CHECK(receiver->rxStats.wide == 0u && receiver->rxStats.multiStream == 1u && receiver->rxStats.types[3] == 1u);
  CHECK(receiver->rxStats.ht == 0x2cu && receiver->rxStats.rxMcs == 0xffffu);
  CHECK(receiver->rxCount == 1u && receiver->rxData == 1u);
  CHECK(receiver->rxRing[0].len == sizeof(eth) && !std::memcmp(receiver->rxRing[0].frame, eth, sizeof(eth)));
  putLe16(raw + 22u, 0u); // Sequence wrap.
  CHECK(receiver->receiveDot11Data(raw, n, 6003u));
  CHECK(receiver->rxRing[1].rxPhy == 0);
  raw[1] = 0u;
  putLe16(raw + 22u, 16u);
  std::memcpy(raw + 4u, kPeerMacB, 6u);
  CHECK(!receiver->receiveDot11Data(raw, n, 6004u));
  std::memcpy(raw + 4u, kPrimaryMac, 6u);
  raw[1] = 8u;
  CHECK(receiver->receiveDot11Data(raw, n, 6005u));
  CHECK(receiver->pollIntervalUs(6006u) == kAwdlIdlePollUs);
  receiver->configuredEnabled = true;
  receiver->roc.state = RocState::kRocOnChannel;
  CHECK(receiver->pollIntervalUs(6006u) == kAwdlBurstPollUs);
  CHECK(receiver->pollIntervalUs(6005u + kAwdlBurstHoldMs) == kAwdlIdlePollUs);
  receiver->quiescing = true;
  CHECK(receiver->pollIntervalUs(6007u) == kAwdlIdlePollUs);
  receiver->quiescing = false;
  receiver->roc.state = RocState::kRocStarting;
  CHECK(receiver->pollIntervalUs(6007u) == kAwdlIdlePollUs);

  // A long-lived descriptor may overlap a wrap of the seven-bit wire
  // counter. Even then, no two active DMA slots can have the same ID.
  P2pRocEngine wire;
  wire.state = RocState::kRocOnChannel;
  P2pRocEngine::Action user;
  user.kind = P2pRocEngine::Action::Kind::kSendUserTx;
  user.descId = wire.nextDescId();
  const uint32_t pending = user.descId;
  wire.onCommandSent(user, 6010u);
  wire.markDataFlight(user, 6010000u);
  CHECK(wire.dataOk == 0u && wire.txInFlightCount == 1u);
  wire.txSeq = kTxDescSeqMask + 1u;
  user.txSlot = 1u;
  user.descId = wire.nextDescId();
  CHECK(user.descId != pending && (user.descId & kTxDescMask) == kTxDescBase);
  wire.onCommandSent(user, 6011u);
  wire.markDataFlight(user, 6011000u);
  CHECK(wire.dataPeakFlight == 2u);
  mtc.descId = user.descId;
  mtc.status = kWmiMgmtTxStatusOk;
  CHECK(wire.onMgmtTxComplete(mtc, 6011150u));
  CHECK(wire.onMgmtTxComplete(mtc, 6011170u));
  CHECK(wire.txAcked == 1u && wire.dataOk == 1u && wire.txStale == 1u && wire.dataCompletionUs == 150u);
  CHECK(wire.nextDescId() != user.descId && wire.txInFlightCount == 1u);
  mtc.descId = pending;
  mtc.status = 1u;
  CHECK(wire.onMgmtTxComplete(mtc, 6012100u));
  CHECK(wire.dataFailed == 1u && wire.dataSlow == 1u && wire.dataCompletionUs == 2250u);
  CHECK(!wire.txInFlight && wire.dataTimeouts == 0u);
  user.descId = wire.nextDescId();
  wire.onCommandSent(user, 6013u);
  wire.markDataFlight(user, 6013000u);
  wire.expireTimedOutTx(6013u + kTxTimeoutMs);
  CHECK(!wire.txInFlight && wire.dataTimeouts == 1u && wire.txTimeouts == 1u);
  mtc.descId = user.descId;
  CHECK(wire.onMgmtTxComplete(mtc) && wire.txStale == 2u && wire.dataFailed == 1u);
  {
    bool paired = true;
    uint8_t discarded;
    uint16_t size;
    auto done = [&](bool off = false) {
      CHECK(wire.onMgmtTxComplete(mtc, 7030000, off, &discarded, &size, &paired));
      CHECK(discarded == 0xff && size == 0);
    };
    done();
    CHECK(!paired);
    user.descId = mtc.descId = wire.nextDescId();
    wire.onCommandSent(user, 7028);
    wire.markDataFlight(user, 7028100, false, true, 1500, 1500, false, true);
    done(true);
    CHECK(!paired && wire.txInFlightCount == 1);
    done();
    CHECK(paired && !wire.txInFlightCount);
    done();
    CHECK(!paired);
    wire.onCommandSent(user, 7029);
    mtc.status = 0;
    wire.markDataFlight(user, 7029100);
    done();
    CHECK(!paired && !wire.txInFlightCount);
  }


}

void testSelectiveFeedback()
{
  std::unique_ptr<AwdlHwRuntime> rt(new AwdlHwRuntime{});
  for (uint32_t n : {86u, 98u}) {
    uint8_t a[98] = {}, b[98] = {};
    buildIpv6Eth(a, kPeerMacA, kPrimaryMac, 6, n - 54, 0, 5012, 5013, 0x10);
    a[65] = 20;
    a[66] = uint8_t((n - 54) * 4);
    a[68] = 2;
    a[74] = a[75] = 1;
    a[76] = 8;
    a[77] = 10;
    a[81] = a[85] = 7;
    a[n - 12] = a[n - 11] = 1;
    a[n - 10] = 5;
    a[n - 9] = 10;
    a[n - 5] = 25;
    a[n - 1] = 28;
    std::memcpy(b, a, n);
    CHECK(!extendsSack(a, b, n));
    b[n - 1] = 30;
    b[70] = 12;
    CHECK(extendsSack(a, b, n) && !extendsSack(b, a, n));
    for (unsigned j : {0u, 13u, 14u, 19u, 20u, 28u, 38u, 58u, 62u, 66u, 67u, 68u, 69u,
                       73u, 75u, 76u, n - 12, n - 9, n - 5}) {
      b[j] ^= 1;
      CHECK(!extendsSack(a, b, n));
      b[j] ^= 1;
    }
    if (n == 98) {
      b[85] = 6;
      CHECK(!extendsSack(a, b, n));
      b[85] = 8;
    }
    a[65] = b[65] = 25;
    CHECK(!extendsSack(a, b, n));
    a[65] = b[65] = 40;
    CHECK(!extendsSack(a, b, n));
    std::memset(a + 62, 255, 4);
    std::memset(b + 62, 255, 4);
    CHECK(extendsSack(a, b, n));

    rt->resetAll(kPrimaryMac);
    rt->txTail = rt->txHead = kAwdlTxRingSlots - 6;
    auto queue = [&](uint8_t end, bool trial = true, uint64_t now = 15) {
      a[n - 1] = end;
      return rt->enqueueTxEth(a, n, now, trial);
    };
    for (uint8_t i = 28; i < 36; ++i) CHECK(queue(i, false));
    CHECK(rt->txCount == 8 && rt->txRing[1].frame[n - 1] == 35);
    CHECK(queue(36, false) && rt->txCount == 9);
    for (uint8_t i = 37; i <= 43; ++i) CHECK(queue(i));
    CHECK(rt->txCount == 9 && rt->ackStats.sackReplaced == 7 && rt->txRing[2].frame[n - 1] == 43);
    CHECK(queue(44) && rt->txCount == 10);
    rt->txCopiedSlot = 3;
    CHECK(queue(45) && rt->txCount == 11 && rt->txRing[3].frame[n - 1] == 44);
    CHECK(queue(46, true, 27) && rt->txCount == 12);
    CHECK(queue(46, true, 27) && queue(47, true, 27) && rt->txCount == 14);
    CHECK(rt->ackStats.sackReplaced == 7);
    rt->resetAll(kPrimaryMac);
    for (uint8_t i = 28; i < 33; ++i) CHECK(queue(i));
    CHECK(rt->txCount == 4 && rt->ackStats.sackReplaced == 1);
    CHECK(rt->txRing[2].frame[n - 1] == 30 && rt->txRing[3].frame[n - 1] == 32);
  }
}

void testInputBatch()
{
  struct Packet { Packet *next; unsigned id; };
  constexpr unsigned n = PIANO_WIFI_AWDL_RX_BATCH_MAX;
  Packet packets[n] = {};
  uint8_t data[n] = {};
  piano_awdl_rx_frame frames[n] = {};
  for (unsigned i = 0; i < n; ++i) {
    packets[i] = {&packets[i], i};
    data[i] = uint8_t(i);
    frames[i] = {&data[i], i & 1 ? 14u : 1514u};
  }
  unsigned calls = 0, fail = n;
  std::vector<unsigned> seen;
  auto run = [&](unsigned count, int rc = 0) {
    return inputBatch<Packet *>(frames, count,
        [&](const uint8_t *p, uint32_t len) {
          CHECK(len == 14 || len == 1514);
          return *p == fail ? nullptr : &packets[*p];
        },
        [](Packet *p, Packet *next) { p->next = next; },
        [&](Packet *p) {
          ++calls;
          for (unsigned i = 0; p && i <= n; ++i) { seen.push_back(p->id); p = p->next; }
          CHECK(!p);
          return rc;
        });
  };
  CHECK(!run(n + 1) && !run(0) && !calls);
  CHECK(run(n) == n && calls == 1 && seen.size() == n);
  for (unsigned i = 0; i < n; ++i) CHECK(seen[i] == i);
  frames[0].length = 13;
  frames[2].data = nullptr;
  frames[5].length = 1515;
  fail = 3;
  seen.clear();
  CHECK(!run(1) && calls == 1);
  CHECK(run(6) == 2 && calls == 2 && seen == std::vector<unsigned>({1, 4}));
  seen.clear();
  CHECK(!run(6, EIO) && calls == 3 && seen == std::vector<unsigned>({1, 4}));
}

void testMonitorOrder()
{
  auto r = std::make_unique<MonitorOrder>();
  AwdlBaPeer b;
  b.rx[0] = {60, 4094, 64, 1};
  b.rx[1] = {61, 10, 16, 2};
  std::vector<uint16_t> seen;
  auto emit = [&](const uint8_t *bytes, uint32_t n, uint32_t phy) {
    CHECK(n == 2 && phy == 1234u);
    seen.push_back(getLe16(bytes));
  };
  auto put = [&](uint8_t tid, uint16_t seq, uint64_t ms) {
    uint8_t tmp[2];
    putLe16(tmp, seq);
    const bool rc = r->push(b, tid, seq, tmp, 2, 1234, ms, emit);
    tmp[1] = tmp[0] = 0;  // caller immediately reuses the DMA buffer
    return rc;
  };
  CHECK(!put(0, 4094, 100));
  b.baRxOk = 3;
  CHECK(!put(8, 2, 100) && !put(0, 4096, 100));
  CHECK(put(0, 4094, 100) && put(0, 0, 101) && put(0, 1, 101));
  CHECK(put(0, 1, 101) && r->stats.duplicate == 1 && seen.size() == 1);
  CHECK(put(1, 10, 101) && put(1, 12, 101) && put(1, 11, 101));
  CHECK(put(0, 4095, 102));
  CHECK(seen == std::vector<uint16_t>({4094,10,11,12,4095,0,1}) && !r->used);
  CHECK(r->stats.held == 3 && r->stats.recovered == 3 && r->stats.peak == 2);
  CHECK(put(1, 14, 102) && put(1, 16, 103));
  r->service(106, &b, emit);
  CHECK(seen.size() == 7 && r->used);
  r->service(107, &b, emit);
  CHECK(seen.size() == 9 && seen[7] == 14 && seen[8] == 16 && !r->used && r->stats.timed == 2);
  CHECK(put(1, 13, 109) && seen.back() == 13 && r->stats.late == 1);
  CHECK(r->stats.skipped == 2 && r->stats.delay[1] == 1);
  CHECK(put(1, 18, 110) && put(1, 35, 110) && !r->used && r->stats.advanced == 1);
  CHECK(seen[10] == 18 && seen[11] == 35);
  CHECK(put(1, 40, 111));
  b.rx[1].token = 7;
  r->service(112, &b, emit);
  CHECK(!r->used && seen.back() == 40 && !r->lane[1].window);
  CHECK(put(1, 88, 113) && put(1, 90, 113));
  r->service(114, nullptr, emit);
  CHECK(!r->used && seen.back() == 90 && !r->lane[0].window);
  seen.clear();
  CHECK(put(0, 0, 115));
  for (unsigned i = 64; i > 1; --i) CHECK(put(0, uint16_t(i), 115));
  CHECK(put(1, 0, 115) && put(1, 2, 115));
  CHECK(!~r->used && put(1, 3, 115) && r->stats.overflow == 1);
  CHECK(put(0, 1, 116) && !r->used && seen.size() == 68);
  CHECK(seen[2] == 2 && seen[3] == 3);
  for (unsigned i = 1; i <= 64; ++i) CHECK(seen[i + 3] == i);
  CHECK(put(0, 67, 117));
  r->drop();
  CHECK(!r->used && r->stats.discarded == 1 && !r->lane[0].count);
  // Exercise every slot through multiple full wraps, including a flow
  // switch and reversed batches at the largest permitted window.
  seen.clear();
  CHECK(put(0, 0, 150));
  for (unsigned block = 0; block < 256; ++block)
    for (unsigned tail = 64; tail > 0; --tail) CHECK(put(0, (block * 64 + tail) & 4095u, 150 + block));
  CHECK(seen.size() == 16385 && !r->used);
  for (unsigned i = 0; i < seen.size(); ++i) CHECK(seen[i] == (i & 4095u));

  for (unsigned hold : {5u, 16u, 48u}) {
    r->drop();
    r->stats = {};
    r->waitMs = hold;
    const uint64_t begin = 0xfffffffeu;
    CHECK(put(0, 70, begin) && put(0, 72, begin));
    r->service(begin + hold - 1u, &b, emit);
    CHECK(r->used && r->stats.timed == 0);
    r->service(begin + hold, &b, emit);
    CHECK(!r->used && r->stats.timed == 1 && r->stats.skipped == 1);
    CHECK(put(0, 71, begin + hold) && put(0, 71, begin + hold));
    CHECK(r->stats.delay[hold == 5 ? 1 : hold == 16 ? 2 : 3] == 1);
    CHECK(put(0, 74, begin + hold + 1) && put(0, 73, begin + hold + 2));
    CHECK(r->stats.recovered == 1 && !r->used);
  }

  P2pRocEngine::TxRateReport tx;
  MgmtTxComplete c;
  tx.record(c);
  c.hasRateInfo = true;
  tx.record(c);
  c.phy = 3;
  c.rateKbps = 65000;
  c.retries = 2;
  tx.record(c);
  CHECK(tx.missing == 1 && tx.unknown == 1 && tx.known == 1 && tx.kbpsSum == 65000 && tx.retries == 2);
}

void testRadioFeedback()
{
  DirectPeer p;
  p.observeSeq(3, 4095);
  p.observeSeq(0, 127);
  p.observeSeq(3, 0);
  p.observeSeq(0, 129);
  p.observeSeq(0, 128);
  p.observeSeq(0, 129);
  p.observeSeq(3, 1);
  p.observeSeq(17, 0);
  p.observeSeq(0, 4096);
  CHECK(p.report.next == 2 && p.report.gaps == 1 && p.report.behind == 1 && p.report.repeats == 1);
  TxClasses c;
  uint8_t f[114] = {};
  buildIpv6Eth(f, kPeerMacA, kPrimaryMac, 6, 20, 0, 5001, 5002, 0x10);
  f[66] = 0x50;
  c.record(f, 74);
  f[19] = 32;
  c.record(f, 86);
  f[66] = 0x80;
  f[74] = f[75] = 1;
  f[76] = 8;
  f[77] = 10;
  c.record(f, 86);
  f[19] = 44;
  f[66] = 0xb0;
  f[86] = f[87] = 1;
  f[88] = 5;
  f[89] = 10;
  c.record(f, 98);
  CHECK(c.simple == 1 && c.timestamp == 1 && c.payload == 1 && c.sack == 1 && !c.other);
  for (unsigned n : {0u, 1u, 3u, 11u, 255u}) {
    f[89] = n;
    c.record(f, 98);
  }
  CHECK(c.sack == 1 && c.otherAck == 5);
  for (unsigned n = 0; n < 98; ++n) c.record(f, n);
  CHECK(c.other == 98);
  p.state = DirectPeer::Mapped;
  std::memcpy(p.target, kPeerMacA, 6);
  buildIpv6Eth(f, kPrimaryMac, kPeerMacA, 6, 24, 0, 5012, 5013, 0x18);
  f[66] = 0x50;
  auto record = [&](uint32_t seq) {
    for (unsigned i = 0; i < 4; ++i) f[61 - i] = uint8_t(seq >> (8u * i));
    p.observeTcp(f, 78);
  };
  record(0xfffffffcu); record(0); record(12); record(8); record(4); record(16);
  CHECK(p.report.tcpFirst == 1 && p.report.tcpNext == 2 && p.report.tcpBehind == 2);
  CHECK(p.report.tcpGap == 1 && p.report.tcpGapBytes == 8 && p.tcpExpected == 20);
  f[54]++;
  record(100);
  CHECK(p.report.tcpFirst == 2 && p.tcpExpected == 104);
  p.cancel = true;
  record(104);
  CHECK(p.tcpExpected == 104);
  p.finish(false);
  CHECK(!p.tcpExpected);
  for (uint8_t v : p.tcpFlow) CHECK(!v);
}

void testWrappedTransmitQueue()
{
  std::unique_ptr<AwdlHwRuntime> rt(new AwdlHwRuntime{});
  rt->resetAll(kPrimaryMac);
  auto &r = *rt;
  r.txHead = r.txTail = kAwdlTxRingSlots - 2u;
  uint8_t frame[96] = {}, dot[176] = {};
  buildIpv6Eth(frame, kPeerMacA, r.selfMac, 6, 32, 0, 5001, 5002, 0x18);
  frame[66] = 0x50;
  auto add = [&](uint32_t seq, uint64_t t, bool retry) {
    for (unsigned j = 0; j < 4; ++j) frame[58 + j] = uint8_t(seq >> (24u - 8u * j));
    if (!retry) return r.enqueueTxEth(frame, 86, t);
    uint32_t n = encapEthToDot11Data(frame, 86, r.selfMac, 1, dot, sizeof(dot), true);
    return n && r.requeueDiscardedDot11(dot, n, t);
  };
  auto slot = [&](uint32_t i) -> AwdlEthSlot & { return r.txRing[(r.txHead + i) % kAwdlTxRingSlots]; };
  auto check = [&](const std::vector<uint32_t> &expected) {
    CHECK(r.txCount == expected.size());
    CHECK((r.txHead + r.txCount) % kAwdlTxRingSlots == r.txTail);
    for (uint32_t i = 0; i < expected.size(); ++i) {
      CHECK(slot(i).len == 86 && ackWord(slot(i).frame + 58) == expected[i]);
      CHECK(r.oldestTxMs <= slot(i).queuedMs);
    }
  };
  for (unsigned seq : {20, 40, 60, 80}) CHECK(add(seq, 100 + seq, false));
  CHECK(add(30, 250, true));
  CHECK(add(70, 230, true));
  CHECK(add(10, 200, true));
  CHECK(add(90, 0, true));
  check({10, 20, 30, 40, 60, 70, 80, 90});
  CHECK(slot(2).retried && !slot(3).retried && slot(5).retried);
  r.txCopiedSlot = r.txHead;
  CHECK(!add(5, 300, true));
  r.removeTxAt(0);
  r.dropStaleTx(0, 10000, 10000000);
  check({10, 20, 30, 40, 60, 70, 80, 90});
  r.txCopiedSlot = kAwdlTxRingSlots;
  r.removeTxAt(2);
  r.removeTxAt(5);
  check({10, 20, 40, 60, 70, 90});
  CHECK(add(40, 290, false));
  r.dropStaleTx(0, 260, 260000, 100);
  check({10, 40, 70});
  CHECK(r.dataExpired == 3 && r.oldestTxMs == 200);
  r.dropStaleTx(0, 299, 299000, 100);
  check({10, 40, 70});
  r.dropStaleTx(0, 300, 300000, 100);
  check({40, 70});
  r.dropStaleTx(0, 700, 700000, 100);
  check({});
  CHECK(r.dataExpired == 6);
  // Exercise a full wrapped ring with alternating old and fresh slots.
  std::vector<uint32_t> kept;
  for (uint32_t i = 0; i < kAwdlTxRingSlots; ++i) {
    CHECK(add(i, i % 2 ? 80 : 40, false));
    if (i % 2) kept.push_back(i);
  }
  CHECK(!add(9000, 80, true));
  r.dropStaleTx(0, 50, 50000, 10);
  check(kept);
  CHECK(r.dataExpired == 6 + kAwdlTxRingSlots / 2);
  CHECK(add(0, 85, true));
  kept.insert(kept.begin(), 0);
  check(kept);
  r.dropStaleTx(0, 79, 79000, 0);
  check(kept);
  r.dropStaleTx(0, 85, 85000, 0);
  check({});
}

void testContiguousTxScheduling()
{
  std::unique_ptr<AwdlHwRuntime> rt(new AwdlHwRuntime{});
  auto &r = *rt;
  r.resetAll(kPrimaryMac);
  r.txHead = r.txTail = kAwdlTxRingSlots - 3;
  auto &proto = r.proto;
  proto.aw_epoch_us = 1000000;
  proto.aw_base = 0;
  proto.active_chanseq[0] = 149;
  auto &peer = proto.peers[0];
  peer.in_use = peer.has_chanseq = true;
  std::memcpy(peer.mac, kPeerMacA, 6);
  peer.chanseq[0] = 149;
  peer.chanseq[1] = 6;
  uint8_t tcp[200] = {}, dot[256] = {};
  auto make = [&](uint32_t seq, const uint8_t *dst, uint16_t port, uint8_t flags = 0x18) {
    buildIpv6Eth(tcp, dst, r.selfMac, 6, 120, 0, 5001, port, flags);
    tcp[66] = 0x50;
    for (unsigned j = 0; j < 4; ++j) tcp[58 + j] = uint8_t(seq >> (24u - 8u * j));
  };
  auto add = [&](uint32_t seq, uint64_t ms) {
    make(seq, kPeerMacA, 5002);
    return r.enqueueTxEth(tcp, 174, ms);
  };
  auto compare = [&]() {
    for (uint64_t now : {1001000u, 1057535u, 1057536u, 1066000u}) {
      for (auto freq : {5745u, 2437u, 5220u}) {
        uint32_t i = 0;
        while (i < r.txCount &&
               !r.isTxSlotReadyOnFreq(r.txRing[(r.txHead + i) % kAwdlTxRingSlots], freq, now, kPeerMacA)) ++i;
        CHECK(r.pickReadyTxIndex(freq, now, kPeerMacA) == i);
      }
    }
  };
  constexpr uint32_t start = 0u - 4u * 100u;
  for (uint32_t i = 0; i < kAwdlTxRingSlots; ++i)
    CHECK(add(start + i * 100u, 10));
  CHECK(r.txRun == kAwdlTxRingSlots && r.txScheduleCount() == 1);
  CHECK(r.txComparisonsSaved == uint64_t(kAwdlTxRingSlots) * (kAwdlTxRingSlots - 1) / 2);
  CHECK(!add(start + kAwdlTxRingSlots * 100u, 20));
  CHECK(r.txRun == kAwdlTxRingSlots && r.dataQueueDrops == 1);
  // Exact duplicates in the run must still refresh the original entry.
  CHECK(add(0, 30) && r.txTcpDedupDrops == 1);
  CHECK(r.txRing[(r.txHead + 4u) % kAwdlTxRingSlots].queuedMs == 30);
  compare();
  r.removeTxAt(0);
  CHECK(r.txRun == r.txCount && r.txRun == kAwdlTxRingSlots - 1);
  r.removeTxAt(2);
  CHECK(r.txRun == r.txCount - 2);
  compare();
  make(start + 300u, kPeerMacA, 5002);
  const uint32_t n = encapEthToDot11Data(tcp, 174, r.selfMac, 3, dot, sizeof(dot));
  CHECK(n && r.requeueDiscardedDot11(dot, n, 40));
  CHECK(r.txRun == r.txCount - 3);
  compare();
  r.dropStaleTx(0, 40, 40000, 20);
  CHECK(r.txCount == 2 && r.txRun == 0 && r.txScheduleCount() == 2);
  compare();
  r.dropStaleTx(0, 70, 70000, 20);
  // A duplicate outside a contiguous suffix can have the next sequence.
  CHECK(add(300, 100) && add(100, 101) && add(200, 102) && r.txRun == 2);
  CHECK(add(300, 103) && r.txCount == 3 && r.txTcpDedupDrops == 2);
  make(300, kPeerMacB, 5002);
  CHECK(r.enqueueTxEth(tcp, 174, 104) && r.txRun == 1);
  compare();
  make(400, kPeerMacB, 8770);
  CHECK(r.enqueueTxEth(tcp, 174, 105) && r.txRun == 1);
  make(500, kPeerMacB, 8770, 0x10);
  CHECK(r.enqueueTxEth(tcp, 174, 106) && r.txRun == 2);
  make(600, kPeerMacB, 8770, 0x08);
  CHECK(r.enqueueTxEth(tcp, 174, 107) && !r.txRun);
  compare();
  // A short segment and TCP options change the readiness class or stride.
  make(700, kPeerMacA, 5002);
  tcp[19] = 74;
  CHECK(r.enqueueTxEth(tcp, 128, 108) && !r.txRun);
  make(754, kPeerMacA, 5002);
  tcp[66] = 0x80;
  CHECK(r.enqueueTxEth(tcp, 174, 109) && r.txRun == 1);
  CHECK(add(842, 110) && r.txRun == 2);
  compare();
  make(892, kPeerMacA, 5002);
  CHECK(r.requeueDiscardedDot11(dot, encapEthToDot11Data(tcp, 174, r.selfMac, 4, dot, sizeof(dot)), 111));
  CHECK(!r.txRun);
  compare();
}

void testQueuedTcpSemantics()
{
  std::unique_ptr<AwdlHwRuntime> rt(new AwdlHwRuntime{});
  rt->resetAll(kPrimaryMac);
  uint8_t eth[96] = {};
  buildIpv6Eth(eth, kPeerMacA, rt->selfMac, 6, 32, 0, 5001, 5002, 0x10);
  uint8_t *tcp = eth + 54;
  tcp[12] = 8u << 4u;
  constexpr uint32_t bytes = 54 + 32;
  CHECK(!isUcTcpData(eth, bytes));
  for (uint8_t ack : {1, 2, 2, 2, 2}) {
    tcp[11] = ack;
    CHECK(rt->enqueueTxEth(eth, bytes, 1));
  }
  CHECK(rt->txCount == 5 && rt->txTcpDedupDrops == 0 && rt->txRing[0].frame[65] == 1);
  tcp[12] = 7u << 4u;
  CHECK(!isUcTcpData(eth, bytes - 1u));
  for (uint8_t control : {1, 2, 4}) {
    tcp[13] = control;
    CHECK(!isUcTcpData(eth, bytes));
  }
  tcp[13] = 0x18;
  CHECK(isUcTcpData(eth, bytes));
  CHECK(rt->enqueueTxEth(eth, bytes, 2));
  CHECK(rt->enqueueTxEth(eth, bytes, 3));
  CHECK(rt->txCount == 6 && rt->txTcpDedupDrops == 1 && rt->txRing[5].queuedMs == 3);
  // Same sequence and payload length. ACK, window, option, payload,
  // source address and destination address changes must all be retained.
  for (unsigned pos : {65u, 68u, 75u, 85u, 22u, 38u}) {
    ++eth[pos];
    CHECK(rt->enqueueTxEth(eth, bytes, 4));
    --eth[pos];
  }
  CHECK(rt->txCount == 12 && rt->txTcpDedupDrops == 1);

  // Two increasing leading ACKs, then cumulative tails. Identical ACKs
  // must still survive, including three duplicates after a lost segment.
  rt->resetAll(kPrimaryMac);
  rt->txTail = rt->txHead = kAwdlTxRingSlots - 1;
  tcp[13] = 0x10;
  tcp[12] = 8u << 4u;
  tcp[14] = 1;
  tcp[20] = tcp[21] = 1;
  tcp[22] = 8;
  tcp[23] = 10;
  const auto sendAck = [&](uint8_t n, uint64_t ms = 100) {
    tcp[11] = n;
    return rt->enqueueTxEth(eth, bytes, ms);
  };
  for (unsigned n = 1; n <= 9; ++n) CHECK(sendAck(uint8_t(n)));
  CHECK(rt->txCount == 2 && rt->txAckReplaced == 7);
  CHECK(rt->txRing[0].frame[65] == 9 && rt->txRing[kAwdlTxRingSlots - 1u].frame[65] == 1);
  CHECK(sendAck(10) && rt->txCount == 3);
  rt->txCopiedSlot = 1;
  CHECK(sendAck(11) && rt->txCount == 4 && rt->txRing[1].frame[65] == 10);
  CHECK(sendAck(12, 120) && rt->txCount == 5);
  CHECK(sendAck(12, 121) && sendAck(12, 122) && sendAck(12, 123));
  CHECK(rt->txCount == 8 && rt->txAckReplaced == 7);
  uint8_t next[96] = {};
  std::memcpy(next, eth, bytes);
  next[65]++;
  CHECK(advancesAck(eth, next, bytes));
  for (unsigned offset : {0u, 6u, 19u, 20u, 22u, 38u, 54u, 56u, 58u, 66u, 67u, 68u, 72u, 74u, 76u, 77u}) {
    next[offset] ^= 1u;
    CHECK(!advancesAck(eth, next, bytes));
    next[offset] ^= 1u;
  }
  next[65] -= 2;
  CHECK(!advancesAck(eth, next, bytes));
  // A genuine wrap is forward progress. A timestamp regression is not.
  std::memset(eth + 62, 0xff, 4);
  CHECK(advancesAck(eth, next, bytes));
  eth[81] = 4;
  CHECK(!advancesAck(eth, next, bytes));
  eth[19] = next[19] = 20;
  tcp[12] = next[66] = 5u << 4u;
  CHECK(advancesAck(eth, next, 74u));
  CHECK(!advancesAck(eth, next, 73u));
  CHECK(!advancesAck(eth, next, bytes));
}

void testEndDirectRx()
{
  DirectPeer p;
  AwdlBaManager ba;
  const int idx = ba.ensurePeer(kPeerMacA, false, 1);
  CHECK(idx >= 0);
  auto &peer = ba.peers[idx];
  p.mode = 4;
  p.seenMap = true;
  p.state = DirectPeer::Retire;
  p.until = 1120;
  std::memcpy(p.target, kPeerMacA, 6);
  peer.baRxOk = 0x81;
  uint16_t seq = 4095;
  unsigned calls = 0;
  auto post = [&](const uint8_t *f, uint32_t n) {
    CHECK(n == kBaDelbaFrameBytes && f[24] == awdl::kBaCategory && f[25] == kBaActDelba);
    CHECK(!std::memcmp(f + 4, kPeerMacA, 6) && !std::memcmp(f + 10, kPrimaryMac, 6));
    CHECK(!std::memcmp(f + 16, kPianoAwdlBssid, 6) && getLe16(f + 28) == 37);
    CHECK(getLe16(f + 26) == (calls > 1 ? 7u << 12 : 0));
    if (!calls++) return false;
    return ba.reserveReply(calls);
  };
  CHECK(p.waitForEnd(ba, 1000, true) && p.ending == 0x81);
  CHECK(!p.sendEnd(ba, kPrimaryMac, seq, false, post) && !calls);
  CHECK(!p.sendEnd(ba, kPrimaryMac, seq, true, post) && seq == 0 && p.ending == 0x81);
  CHECK(p.sendEnd(ba, kPrimaryMac, seq, true, post) && peer.baRxOk == 0x80);
  CHECK(p.waitForEnd(ba, 1050, true));
  CHECK(!p.sendEnd(ba, kPrimaryMac, seq, true, post) && calls == 2);
  CHECK(ba.completeReply(2, true));
  CHECK(p.sendEnd(ba, kPrimaryMac, seq, true, post) && peer.baRxOk == 0);
  CHECK(p.waitForEnd(ba, 1051, true) && ba.completeReply(3, false));
  CHECK(!p.waitForEnd(ba, 1053, true) && p.report.ended == 2 && !p.report.skipped);
  peer.baRxOk = 1;
  CHECK(!p.waitForEnd(ba, 1054, false) && !p.ending && p.report.skipped == 1);
  CHECK(!p.waitForEnd(ba, 1080, true) && p.report.skipped == 2);
}

void testScaledAckWindow()
{
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->resetAll(kPrimaryMac);
  uint8_t f[124] = {};
  buildIpv6Eth(f, kPeerMacA, rt->selfMac, 6, 24, 0, 5001, 5002, 0x12);
  f[66] = 0x60;
  f[74] = 1; f[75] = 3; f[76] = 3; f[77] = 6;
  auto &flow = rt->localWindow.entries[0];
  CHECK(flow.scale(f, 78, 0) == LocalWindow::kUnknown);
  flow.inspect(f, 78, 100);
  CHECK(flow.scale(f, 78, 100) == 6 && flow.scale(f, 78, 120100) == 6);
  for (unsigned off : {0u, 6u, 22u, 38u, 54u, 57u}) {
    f[off] ^= 1;
    CHECK(flow.scale(f, 78, 110) == LocalWindow::kUnknown);
    f[off] ^= 1;
  }
  CHECK(flow.scale(f, 78, 99) == LocalWindow::kUnknown);
  CHECK(flow.scale(f, 78, 120101) == LocalWindow::kUnknown);
  for (uint8_t v : {0, 1, 2, 4, 255}) {
    f[76] = v;
    flow.inspect(f, 78, 110);
    CHECK(!flow.valid);
  }
  f[76] = 3;
  f[77] = 15;
  flow.inspect(f, 78, 110);
  CHECK(!flow.valid);
  f[77] = 14;
  flow.inspect(f, 78, 110);
  CHECK(flow.valid && flow.shift == 14);
  f[19] = 28; f[66] = 0x70;
  std::memcpy(f + 78, f + 74, 4);
  flow.inspect(f, 82, 110);
  CHECK(!flow.valid);
  f[19] = 24; f[66] = 0x60; f[77] = 6;
  CHECK(rt->enqueueTxEth(f, 78, 120) && flow.valid);
  f[19] = 20; f[66] = 0x50; f[67] = 0x10; f[69] = 100;
  uint8_t next[74];
  std::memcpy(next, f, 74);
  next[69] = 99; next[65] = 64;
  CHECK(advancesAck(f, next, 74, 6));
  CHECK(!advancesAck(f, next, 74, 7) && !advancesAck(f, next, 74));
  next[65] = 63;
  CHECK(!advancesAck(f, next, 74, 6));
  next[69] = 0;
  CHECK(!advancesAck(f, next, 74, 0));
  for (unsigned i = 0; i < 100; ++i) {
    f[64] = uint8_t((i * 64) >> 8); f[65] = uint8_t(i * 64);
    f[69] = uint8_t(120 - i);
    CHECK(rt->enqueueTxEth(f, 74, 121));
  }
  CHECK(rt->txCount == 9 && rt->txAckReplaced == 92);
  CHECK(rt->ackStats.reduced && rt->ackStats.known && !rt->ackStats.blocked);
  CHECK(rt->enqueueTxEth(f, 74, 121) && rt->txCount == 10);
  f[67] = 0x11;
  CHECK(rt->enqueueTxEth(f, 74, 123) && !flow.valid);
  f[67] = 2;
  flow.inspect(f, 74, 125);
  CHECK(flow.valid && !flow.shift);
  rt->configureProto(false, 0, 127);
  CHECK(!flow.valid);
}

void testSubmittedAck()
{
  auto rt = std::make_unique<AwdlHwRuntime>();
  uint8_t f[100] = {};
  for (unsigned scenario = 0; scenario < 9; ++scenario) {
    rt->resetAll(kPrimaryMac);
    buildIpv6Eth(f, kPeerMacA, rt->selfMac, 6, 20, 0, 5140, 8770, 0x12);
    f[66] = 0x50;
    if (scenario != 1) rt->localWindow.inspect(f, 74, 98);
    f[67] = 0x10;
    f[69] = 200;
    CHECK(rt->enqueueTxEth(f, 74, 99, true));
    rt->submitted.record(rt->txRing[rt->txHead], 100);
    rt->removeTxAt(0);
    CHECK(!rt->txCount && rt->submitted.len == 74);
    f[65] = 10;
    CHECK(rt->enqueueTxEth(f, 74, 101, true));
    f[65] = 20;
    if (scenario == 2) f[65] = 10; // duplicate
    if (scenario == 3) f[67] |= 64; // ECN
    if (scenario == 4) f[69] = 189; // smaller right edge
    if (scenario == 5) rt->txCopiedSlot = rt->txHead;
    if (scenario == 6) rt->submitted.frame[57] ^= 1;
    CHECK(rt->enqueueTxEth(f, 74, scenario == 7 ? 112 : 102, scenario != 8));
    if (scenario) { CHECK(rt->txCount == 2 && !rt->ackStats.anchored); continue; }
    CHECK(rt->txCount == 1 && rt->ackStats.anchored == 1 && rt->txRing[rt->txHead].frame[65] == 20);
    for (unsigned i = 3; i <= 5; ++i) {
      f[65] = uint8_t(i * 10);
      CHECK(rt->enqueueTxEth(f, 74, 103, true));
    }
    CHECK(rt->txCount == 2 && rt->ackStats.anchored == 3);
    rt->configureProto(false, 0, 104);
    CHECK(!rt->submitted.len);
  }
}

void testVhtAdvertisement()
{
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->resetAll(kPrimaryMac);
  rt->configureProto(true, kModeUserBridge, 8000u);
  auto &p = rt->proto;
  TxPolicy tx;
  CHECK(decodeTxPolicy(0u, tx));
  for (unsigned chains : {0u, 1u, 2u, 3u}) {
    for (bool enabled : {false, true}) {
      StreamPolicy::advertise(p, chains, enabled, 0u, tx);
      CHECK(!p.rx_vht20);
      for (unsigned mhz : {0u, 2437u, 5200u, 5220u, 5745u, 6000u}) {
        for (unsigned mode : {0u, 1u, 15u, 16u, 31u}) {
          for (unsigned caps : {0u, 0x01800010u, 0x01800100u, 0x01000110u, 0x01800110u, 0x3391f9f6u}) {
            const bool supported = enabled && chains == 2u && (mode & 16u) &&
                (mhz == 5220u || mhz == 5745u) && (caps == 0x01800110u || caps == 0x3391f9f6u);
            CHECK(StreamPolicy::vht20(p, RxFilter{mode}, mhz, caps) == supported);
          }
        }
      }
    }
  }
  uint8_t bytes[kAwdlFrameMax];
  constexpr uint8_t ie[] = {17u, 14u, 0u, 191u, 12u, 0x10u, 1u, 0x80u, 1u,
                            0xf5u, 0xffu, 0u, 0u, 0xf5u, 0xffu, 0u, 0u};
  for (const bool mif : {false, true}) {
    StreamPolicy::advertise(p, 2u, true, 0u, tx);
    auto build = [&](unsigned cap) {
      std::memset(bytes, 0x5a, sizeof bytes);
      const uint32_t n = rt->buildSyncActionFrame(mif, 8001u, bytes, cap);
      CHECK(n >= NW_AWDL_MIN_ACTION_FRAME_LEN && n <= cap);
      if (cap < sizeof bytes) CHECK(bytes[cap] == 0x5au);
      return n;
    };
    const unsigned before = p.stats.vht_built;
    const unsigned base = build(sizeof bytes);
    p.rx_vht20 = StreamPolicy::vht20(p, RxFilter{16u}, 5745u, 0x3391f9f6u);
    for (unsigned extra = 0; extra < sizeof ie; ++extra) CHECK(build(base + extra) == base);
    CHECK(p.stats.vht_built == before);
    const auto n = build(base + sizeof ie);
    CHECK(n == base + sizeof ie && !std::memcmp(bytes + base, ie, sizeof ie));
    CHECK(p.stats.vht_built == before + 1u);
    nw_awdl_rx_meta meta{};
    const auto kind = nw_awdl_classify_rx_frame(bytes, n, 5745, -42, 8001000, &meta);
    CHECK(kind == (mif ? NW_MGMT_RX_AWDL_MIF : NW_MGMT_RX_AWDL_PSF));
    auto peer = std::make_unique<nw_awdl_proto>();
    CHECK(nw_awdl_proto_init(peer.get(), kPeerMacA, 8000) == 0);
    nw_awdl_proto_set_enabled(peer.get(), true, NW_AWDL_OPER_MODE_USER_BRIDGE, 8000);
    CHECK(nw_awdl_proto_ingest_rx(peer.get(), &meta, bytes, n, 8001) >= 0);
    const auto &seen = peer->peers[0];
    CHECK(seen.has_ht && seen.ht_ampdu == 3u && seen.ht_rx_mcs == 0xffffu);
    CHECK(seen.has_vht && seen.vht_caps == NW_AWDL_VHT20_CAPS && seen.vht_rx_mcs == 0xfff5u);
    constexpr uint8_t other[] = {17u, 2u, 0u, 1u, 0u};
    CHECK(!nw_awdl_proto_set_service_tlvs(&p, other, sizeof other));
    CHECK(build(sizeof bytes) == base + sizeof other && !std::memcmp(bytes + base, other, sizeof other));
    CHECK(!nw_awdl_proto_set_service_tlvs(&p, nullptr, 0));
    p.omit_mask |= NW_AWDL_OMIT_HT_CAPS;
    CHECK(build(sizeof bytes) == base - 23u);
    p.omit_mask &= ~NW_AWDL_OMIT_HT_CAPS;
    p.rx_ht_ampdu64 = false;
    CHECK(build(sizeof bytes) == base);
    p.rx_ht_ampdu64 = true;
    p.rx_ht_two_streams = false;
    CHECK(build(sizeof bytes) == base);
    CHECK(p.stats.vht_built == before + 1u);
  }
}

void testStreamScheduling()
{
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->resetAll(kPrimaryMac);
  auto &proto = rt->proto;
  for (unsigned manual : {0u, 8u, 64u, 254u}) {
    for (unsigned chains : {0u, 1u, 2u, 3u}) {
      for (bool enabled : {false, true}) {
        TxPolicy tx;
        CHECK(decodeTxPolicy(manual, tx));
        StreamPolicy::advertise(proto, chains, enabled, manual, tx);
        const bool two = chains == 2u && (manual ? manual >= 64 : enabled);
        CHECK(proto.rx_ht_two_streams == two);
        CHECK(proto.rx_ht_ampdu64 == (two && manual != 64u));
        CHECK(tx.rate == (manual == 254u ? 3u : 0u));
      }
    }
  }
  using Clock = StreamPolicy::Timing;
  Clock c;
  c.sample(1, true, Clock::Full);
  c.sample(100, true, Clock::PeerWait);
  c.sample(110, true, Clock::OffChannel);
  c.sample(90, true, Clock::Ready);
  c.sample(200000, true, Clock::Full);
  c.sample(200110, false, Clock::Ready);
  c.sample(200211, true, Clock::Empty);
  CHECK(c.us[Clock::Full] == 99 && c.us[Clock::PeerWait] == 10);
  CHECK(!c.us[Clock::OffChannel] && !c.us[Clock::Ready]);

  uint8_t f[100] = {};
  buildIpv6Eth(f, kPeerMacA, rt->selfMac, 6, 20, 0, 5140, 8770, 0x12);
  f[66] = 0x50;
  rt->localWindow.inspect(f, 74, 98);
  f[67] = 0x10;
  f[69] = 200;
  auto enqueue = [&](unsigned ack) {
    f[65] = uint8_t(ack);
    CHECK(rt->enqueueTxEth(f, 74, 100, true, true));
  };
  enqueue(0);
  rt->submitted.record(rt->txRing[rt->txHead], 100);
  rt->removeTxAt(0);
  for (unsigned i = 1; i <= 24; ++i) enqueue(i);
  CHECK(rt->ackStats.anchored == 7 && rt->txCount == 2 && rt->ackStats.capped == 1);
  enqueue(25);
  CHECK(rt->txCount == 3 && rt->ackStats.capped == 2);
  rt->txCopiedSlot = (rt->txHead + 2u) % kAwdlTxRingSlots;
  enqueue(26);
  CHECK(rt->txCount == 4 && rt->ackStats.copied == 1);
  rt->txCopiedSlot = kAwdlTxRingSlots;
  for (unsigned i = 0; i < 4; ++i) enqueue(26);
  CHECK(rt->txCount == 8);

  DirectPeer p;
  p.state = DirectPeer::Mapped;
  p.managed = p.seenMap = true;
  p.mode = 6;
  p.expires = 2000;
  p.report.queues = 9;
  p.report.matches = p.report.indexed = 1;
  std::memcpy(p.target, kPeerMacA, 6);
  proto.peer_count = 1;
  auto &peer = proto.peers[0];
  peer.in_use = peer.has_sync = peer.has_chanseq = true;
  peer.last_seen_ms = 100;
  std::memcpy(peer.mac, kPeerMacA, 6);
  std::memcpy(proto.election.master_addr, kPeerMacA, 6);
  CHECK(!StreamPolicy::deferMif(*rt, p, 120));
  proto.last_mif_ms = 100;
  CHECK(StreamPolicy::deferMif(*rt, p, 147));
  CHECK(!StreamPolicy::deferMif(*rt, p, 148));
  proto.last_mif_ms = 330;
  CHECK(!StreamPolicy::deferMif(*rt, p, 350));
  peer.last_seen_ms = 350;
  CHECK(StreamPolicy::deferMif(*rt, p, 350));
  p.cancel = true;
  CHECK(!StreamPolicy::deferMif(*rt, p, 350));
  p.cancel = false;
  std::memcpy(proto.election.master_addr, rt->selfMac, 6);
  CHECK(!StreamPolicy::deferMif(*rt, p, 350));
  CHECK(StreamPolicy::bulkQueue(p, proto, 350));
  p.managed = false;
  CHECK(StreamPolicy::bulkQueue(p, proto, 350));
  CHECK(!StreamPolicy::active(p, 350));
  CHECK(!StreamPolicy::bulkQueue(p, proto, p.expires));
  p.cancel = true;
  CHECK(!StreamPolicy::bulkQueue(p, proto, 350));
  p.cancel = false;
  p.report.matches = 0;
  CHECK(!StreamPolicy::bulkQueue(p, proto, 350));
  p.report.matches = 1;
  p.mode = 4;
  CHECK(!StreamPolicy::bulkQueue(p, proto, 350));
  p.mode = 6;
  p.expires = 16000;
  CHECK(!StreamPolicy::bulkQueue(p, proto, 3351));
  peer.last_seen_ms = 7000;
  CHECK(StreamPolicy::bulkQueue(p, proto, 7100));
  rt->dropStaleTx(0, 7100, 7100000, StreamPolicy::kBulkTxAgeMs);
  CHECK(rt->txCount == 8 && !rt->dataExpired);
  CHECK(StreamPolicy::kBulkTxAgeMs < StreamPolicy::kLeaseMs);
  rt->dropStaleTx(0, 100 + kStaleTxDropMs - 1, 100000);
  CHECK(rt->txCount == 8 && !rt->dataExpired);
  rt->dropStaleTx(0, 100 + kStaleTxDropMs, 100000);
  CHECK(!rt->txCount && rt->dataExpired == 8);
}

void testConcurrentWindowScaling()
{
  LocalWindows flows;
  constexpr unsigned unknown = LocalWindow::kUnknown;
  uint8_t f[78] = {};
  auto open = [&](unsigned port, unsigned scale, uint64_t time) {
    buildIpv6Eth(f, kPeerMacA, kPrimaryMac, 6, 24, 0, uint16_t(port), 8770, 0x12);
    f[66] = 0x60;
    f[74] = 1; f[75] = 3; f[76] = 3; f[77] = uint8_t(scale);
    flows.inspect(f, sizeof f, time);
  };
  auto ack = [&](unsigned port, uint64_t time, uint8_t flags = 0x10u) {
    buildIpv6Eth(f, kPeerMacA, kPrimaryMac, 6, 20, 0, uint16_t(port), 8770, flags);
    f[66] = 0x50;
    flows.inspect(f, 74, time);
    return flows.scale(f, 74, time);
  };
  open(5001, 6, 10);
  open(5002, 4, 11);
  CHECK(ack(5001, 1000) == 6 && ack(5002, 2000) == 4);
  // Two hours of activity on one connection must never refresh the other.
  for (unsigned i = 1; i <= 120; ++i) CHECK(ack(5001, 2000u + i * 60000u) == 6);
  CHECK(ack(5002, 7202000) == unknown);
  CHECK(ack(5001, 7322000) == 6);
  CHECK(ack(5001, 7442001) == unknown);  // cannot resurrect from an ACK
  open(5001, 4, 7442003);
  CHECK(ack(5001, 7442004, 0x14) == unknown);
  open(5001, 7, 7442005);
  open(5001, 31, 7442006);
  CHECK(ack(5001, 7442007) == unknown);
  open(5001, 3, 7442010);
  CHECK(ack(5001, 7442011, 0x11) == unknown);
  for (unsigned i = 0; i < LocalWindows::kCount; ++i) open(6000 + i, i, 8000000 + i);
  CHECK(ack(6000, 8000100) == 0);
  open(6100, 9, 8000200);
  CHECK(ack(6000, 8000201) == 0 && ack(6001, 8000201) == unknown && ack(6100, 8000201) == 9);
  // A truncated report or a non-TCP packet cannot extend a window's lifetime.
  f[19] = 21;
  flows.inspect(f, 74, 8120000);
  f[19] = 20; f[20] = 17;
  flows.inspect(f, 74, 8120100);
  CHECK(ack(6100, 8120202) == unknown);
  for (unsigned i = 0; i < 74; ++i) flows.inspect(f, i, 8200000);
  flows.inspect(nullptr, 78, 8200000);
  CHECK(flows.scale(nullptr, 78, 8200000) == unknown);
}

void testOffchannelData()
{
  TxPolicy policy;
  CHECK(!decodeTxPolicy(7u, policy) && !decodeTxPolicy(128u, policy) && !decodeTxPolicy(~0u, policy));
  CHECK(!decodeTxPolicy(256u, policy));
  for (unsigned mode = 0; mode < 256; ++mode) {
    if ((mode & 7u) == 7u || (mode & 192u) == 128u) { CHECK(!decodeTxPolicy(mode, policy)); continue; }
    CHECK(decodeTxPolicy(mode, policy));
    const unsigned low = mode & 63u;
    CHECK(policy.depth == (low < 16u ? 8 : low < 32u ? 1 : low < 48u ? 2 : 4));
    CHECK(!policy.advertiseHt2(0) && !policy.advertiseHt2(1) && !policy.advertiseHt2(3));
    CHECK(policy.advertiseHt2(2) == bool(mode & 64u));
    CHECK(policy.rxAmpdu64 == bool(mode & 128u));
    CHECK(policy.qos == bool(mode & 8u) && policy.useMgmtQueue == bool(mode & 4u));
    CHECK(policy.rate + (policy.useMgmtQueue ? 3u : 0u) == (mode & 7u));
  }
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->resetAll(kPrimaryMac);
  rt->configureProto(true, kModeUserBridge, 8000u);
  for (unsigned mode : {0u, 64u, 192u, 0u}) {
    CHECK(decodeTxPolicy(mode, policy));
    rt->proto.rx_ht_two_streams = policy.advertiseHt2(2u);
    rt->proto.rx_ht_ampdu64 = policy.rxAmpdu64;
    for (const bool mif : {false, true}) {
      uint8_t buf[kAwdlFrameMax] = {};
      const unsigned n = rt->buildSyncActionFrame(mif, 8001u, buf, sizeof buf);
      CHECK(n >= NW_AWDL_MIN_ACTION_FRAME_LEN);
      unsigned count = 0, pos = NW_AWDL_MIN_ACTION_FRAME_LEN;
      while (pos + 3u <= n) {
        const unsigned len = buf[pos + 1u] | (unsigned(buf[pos + 2u]) << 8);
        CHECK(pos + len + 3u <= n);
        if (buf[pos] == NW_AWDL_TLV_ENH_DATA_RATE_CAPS) {
          CHECK(len == 20u && buf[pos + 5u] == 0x2c && buf[pos + 8u] == 0xffu);
          CHECK(buf[pos + 7u] == (mode == 192u ? 3u : 0u));
          CHECK(buf[pos + 9u] == (mode ? 0xffu : 0u) && !buf[pos + 10u]);
          ++count;
        }
        pos += 3u + len;
      }
      CHECK(pos == n && count == 1u);
    }
  }
  awdlp2a::WmiP2pCaps caps;
  RegChannel ch;
  ch.freq = 5745;
  ch.allowed = true;
  CHECK(!allowOffchanData(caps, ch, kRocProfileFull, true));
  caps.offchanTxWmi = true;
  CHECK(!allowOffchanData(caps, ch, kRocProfileFull, true));
  caps.offchanDataTid = true;
  CHECK(allowOffchanData(caps, ch, kRocProfileFull, true));
  CHECK(!allowOffchanData(caps, ch, kRocProfileOffchan, true));
  CHECK(!allowOffchanData(caps, ch, kRocProfileFull, false));
  ch.radar = true;
  CHECK(!allowOffchanData(caps, ch, kRocProfileFull, true));
  ch.radar = false;
  ch.passive = true;
  CHECK(!allowOffchanData(caps, ch, kRocProfileFull, true));
  ch.passive = false;
  ch.freq = 2437;
  CHECK(!allowOffchanData(caps, ch, kRocProfileFull, true));
  uint8_t eth[512] = {}, raw[kAwdlFrameMax] = {}, out[192] = {};
  buildIpv6Eth(eth, kPeerMacA, kPrimaryMac, 6, sizeof(eth) - 54, 0, 1234, 1235, 0x10);
  const uint32_t n = encapEthToDot11Data(eth, sizeof(eth), kPrimaryMac, 1, raw, sizeof(raw), false);
  WmiWriter w;
  auto build = [&](unsigned mode, unsigned cap) {
    return buildAwdlOffchanData(w, out, cap, mode, 0x181, 5745, 0x12340000u, raw, n);
  };
  CHECK(!build(0, sizeof out) && !build(4, sizeof out) && !build(1, 119));
  raw[4] |= 1;
  CHECK(!build(1, sizeof out));
  raw[4] &= 0xfe;
  CHECK(!buildAwdlOffchanData(w, out, sizeof out, 1, 0x181, 2437, 0x12340000u, raw, n));
  CHECK(!buildAwdlOffchanData(w, out, sizeof out, 1, 0x17f, 5745, 0x12340000u, raw, n));
  for (unsigned mode = 1; mode <= 3; ++mode) {
    CHECK(build(mode, sizeof out) == 120u);
    CHECK(wmiGet(out, 0) == 0x7009 && wmiGet(out, 1) == 0x02830020);
    CHECK(wmiGet(out, 2) == 1u && wmiGet(out, 3) == 0x181 && wmiGet(out, 4) == 5745);
    CHECK(wmiGet(out, 5) == 0x12340000 && wmiGet(out, 6) == 0 && wmiGet(out, 7) == n);
    CHECK(wmiGet(out, 8) == 64 && wmiGet(out, 9) == 1 && !std::memcmp(out + 44, raw, 64));
    CHECK(wmiGet(out, 27) == 0x02840008);
    CHECK(wmiGet(out, 28) == (mode == 2 ? 0x30102000u : 0x30110000u));
    CHECK(wmiGet(out, 29) == (mode == 1 ? 0x108400u : mode == 2 ? 0x120400u : 0x140400u));
  }
  CHECK(buildAwdlMgmtTx(w, out, sizeof out, 1, 0x181, 5745, 0x12340000u, raw, n) == 108);
  CHECK(wmiGet(out, 0) == 0x7008 && wmiGet(out, 9) == 0);
  CHECK(!buildAwdlOffchanData(w, out, 127, 3, 0x181, 5745, 0x12340000u, raw, n, true));
  CHECK(buildAwdlOffchanData(w, out, sizeof out, 3, 0x181, 5745, 0x12340000u, raw, n, true) == 128);
  CHECK(wmiGet(out, 0) == 0x7008 && wmiGet(out, 9) == 1 && !wmiGet(out, 10) && !wmiGet(out, 11));
  CHECK(!std::memcmp(out + 52, raw, 64) && wmiGet(out, 29) == 0x02840008);
  CHECK(wmiGet(out, 30) == 0x30110000u && wmiGet(out, 31) == 0x140400u);
  // 2x2 MIMO + regulatory power (20 dBm -> 40 half-dBm = 0x28) + 7 retries; OFDM and HT MCS 5 stay 1SS.
  CHECK(buildAwdlOffchanData(w, out, sizeof out, 3, 0x181, 5745, 0x12340000u, raw, n, true, 2u, 2u, 25) == 128);
  CHECK(wmiGet(out, 30) == 0x70210028u && wmiGet(out, 31) == 0x140403u);
  CHECK(buildAwdlOffchanData(w, out, sizeof out, 2, 0x181, 5745, 0x12340000u, raw, n, true, 2u, 2u, 25) == 128);
  CHECK(wmiGet(out, 30) == 0x70102028u && wmiGet(out, 31) == 0x120403u);
  CHECK(buildAwdlOffchanData(w, out, sizeof out, 1, 0x181, 5745, 0x12340000u, raw, n, false, 2u, 2u, 18) == 120);
  CHECK(wmiGet(out, 28) == 0x70110024u && wmiGet(out, 29) == 0x108403u);
  uint8_t event[20] = {};
  wmiPut(event, 0, 0x02820010u);
  wmiPut(event, 1, 0x181u);
  wmiPut(event, 2, 3u);
  MgmtTxComplete c;
  CHECK(!assocParseMgmtTxComplete(c, event, 19, true));
  CHECK(!assocParseMgmtTxComplete(c, event, 20));
  CHECK(assocParseMgmtTxComplete(c, event, 20, true) && c.descId == 0x181 && c.status == 3);
  P2pRocEngine roc;
  roc.state = RocState::kRocOnChannel;
  P2pRocEngine::Action a;
  a.kind = P2pRocEngine::Action::Kind::kSendUserTx;
  // Status 1 (DISCARD) at dwell exit reports the un-retried DMA slot without pausing VHT rates.
  c.status = 1u;
  for (unsigned i = 0; i < 4; ++i) {
    a.txSlot = uint8_t(i);
    c.descId = a.descId = roc.nextDescId();
    roc.onCommandSent(a, 4u);
    roc.markDataFlight(a, 4000u, true, true, 1498, 1528, i == 3u);
    uint8_t dSlot = 0xffu;
    uint16_t dLen = 0u;
    CHECK(roc.onMgmtTxComplete(c, 4200u, true, &dSlot, &dLen) && !roc.txInFlight);
    CHECK(dSlot == (i == 3u ? 0xffu : uint8_t(i)) && dLen == (i == 3u ? 0u : 1528u));
  }
  CHECK(roc.offchanReady(4200u) && roc.offchanDiscard == 4 && roc.offchanStreak == 0);
  roc = P2pRocEngine{};
  roc.state = RocState::kRocOnChannel;
  a.txSlot = 0u;
  c.status = 3u;
  for (unsigned i = 0; i < 4; ++i) {
    c.descId = a.descId = roc.nextDescId();
    roc.onCommandSent(a, 5u);
    roc.markDataFlight(a, 5000u, true);
    CHECK(roc.onMgmtTxComplete(c, 5200u, false) && roc.txInFlight);
    CHECK(roc.onMgmtTxComplete(c, 5300u, true) && !roc.txInFlight);
  }
  CHECK(roc.offchanFail == 4 && roc.offchanNoAck == 4 && roc.txStale == 4 && !roc.offchanReady(5300u));
  CHECK(roc.offchanReady(3005300u));
  c.status = 0;
  c.descId = a.descId = roc.nextDescId();
  roc.onCommandSent(a, 3050u);
  roc.markDataFlight(a, 3050000u, false, true, 1498);
  CHECK(roc.onMgmtTxComplete(c, 3050100u, true) && roc.txInFlight);
  CHECK(roc.onMgmtTxComplete(c, 3050750u, false) && !roc.txInFlight);
  CHECK(roc.offchanSent == 5 && roc.offchanOk == 1 && roc.rateCompletionUs == 1950);
  CHECK(roc.dataLarge == 1 && roc.dataLargeUs == 750 && roc.dataFast == 1 && roc.dataNoAck == 4);
  a.descId = roc.nextDescId();
  roc.onCommandSent(a, 3100u);
  roc.markDataFlight(a, 3100000u, true);
  roc.expireTimedOutTx(3100u + kTxTimeoutMs);
  CHECK(roc.offchanTimeout == 1 && !roc.offchanReady(9999999u));
}

void testDedicatedQueues()
{
  constexpr unsigned mb = 1u << 20;
  auto mem = std::make_unique<uint8_t[]>(6u * mb);
  DirectQueues q;
  Arena arena{};
  constexpr uint64_t bus = 0x120000000ull;
  arenaInit(arena, mem.get(), bus, 6u * mb);
  ReoPool station;
  uint64_t first = 0;
  auto *sta = arenaAlloc(arena, kReoPoolBytes, &first);
  CHECK(sta == mem.get() && first == bus);
  reoPoolInit(station, sta, first, kReoPoolBytes);
  CHECK(!q.remaining() && q.plan(arena) && !q.plan(arena));
  CHECK(q.pool.va == sta + kReoPoolBytes && q.pool.bus == bus + kReoPoolBytes);
  CHECK(station.bytes == kReoPoolBytes && !station.used && !station.wraps);
  CHECK(arena.used == 4u * mb && arena.allocations == 2u && !arena.failures);
  constexpr unsigned count = DirectQueues::kDedicatedBytes / kReoPoolStep;
  CHECK(q.remaining() == count);
  station.wraps = 2; // independently reserved addresses cannot be handed to the station
  uint64_t addr = q.pool.bus;
  for (unsigned n = 0; n < count; ++n) {
    CHECK(q.remaining() == count - n);
    CHECK(q.reserve(station) == (count - n >= kBaTids + 1u));
    CHECK(q.take(0, 64, 0) == addr);
    addr += kReoPoolStep;
  }
  CHECK(!q.remaining() && !q.reserve(station) && !q.take(0, 1, 0));
  CHECK(!q.pool.wraps && !station.used && station.bytes == kReoPoolBytes);
  DirectQueues tiny;
  arenaInit(arena, mem.get(), bus, 4u * mb);
  arena.used = 128;
  CHECK(!tiny.plan(arena) && arena.used == 128 && !arena.failures);
  arenaInit(arena, mem.get(), ~uint64_t(0) - 8u, 6u * mb);
  CHECK(!tiny.plan(arena) && !arena.used);
  arenaInit(arena, mem.get(), bus, 6u * mb);
  arena.used = 128;
  CHECK(tiny.plan(arena) && tiny.pool.bus == bus + 2u * mb);
}

void testSelectedPair()
{
  {
    PairCheck::Timing t;
    CHECK(!t.delta(0, 10) && !t.delta(12, 10) && !t.delta(1, 45002) && t.delta(1, 45001) == 45000u);
    t.ordinary(false, 1000, 8);
    t.ordinary(false, 2000, 12);
    CHECK(t.lead == 2 && t.firstMs == 8 && !t.tail);
    t.ordinary(true, 3000, 30);
    t.replyMs = 38;
    t.ordinary(true, 4000, 40);
    CHECK(t.tail == 2 && t.tailMs == 40 && !t.replyMs && t.tailEnd == 4000);
    t.posting();
    CHECK(t.lead == 2 && !t.tail && !t.tailMs && !t.tailEnd);
    t.finish(1000, 1100, true, true);
    t.finish(1500, 1700, true, true);
    t.finish(3000, 3100, true, false);
    CHECK(t.intervals == 2 && t.fast == 1 && !t.slow && t.hostUs == 2000);
    CHECK(t.stamped == 3 && t.correlated == 2 && t.stampUs == 2000 && t.matchingUs == 2000);
    t.finish(5100, 5200, true, true);
    t.finish(7250, 5010, true, true);
    t.finish(7500, 7600, false, true);
    t.finish(7700, 7800, true, true);
    t.finish(7900, 0, true, true);
    t.finish(500000, 500100, true, false);
    CHECK(t.intervals == 4 && t.hostUs == 2000u + 2150u + 200u && t.slow == 1 && t.fast == 2);
    CHECK(t.stamped == 7 && t.correlated == 2 && !t.lastUs && !t.lastTsf);
    CHECK(!t.identified && !t.lastPpdu);
    t.finish(501000, 0, true, true, 71);
    t.finish(502000, 0, true, true, 71);
    t.finish(503000, 0, true, true, 72);
    t.finish(504000, 0, true, true, 79);
    CHECK(t.identified == 4 && t.equalIds == 1 && t.consecutive == 1 && t.separated == 1);
    t.finish(505000, 0, false, true, 80);
    CHECK(t.identified == 4 && !t.lastPpdu);
    t.finish(506000, 0, true, true, 81);
    t.finish(507000, 0, true, true);
    t.finish(508000, 0, true, true, 82);
    t.finish(670000, 0, true, false, 83);
    t.finish(670100, 0, true, false, 84);
    CHECK(t.identified == 8 && !t.lastPpdu && t.equalIds == 1 && t.consecutive == 1 && t.separated == 1);
    for (uint32_t word = 0; word <= 8; ++word)
      for (uint32_t n = 0; n < 65536; ++n)
        CHECK(StreamGroups::valid(word << 16u | n) ==
              ((!word && !n) || ((!word || word == 6u || word == 7u) && (n == 1u || n == 16u || n == 4096u))));
    for (uint32_t word = 0; word <= 8; ++word)
      for (uint32_t n = 0; n < 65536; ++n)
        CHECK(StreamGroups::valid(StreamGroups::kData | (word << 16u) | n) ==
              (word >= 2u && word <= 7u && (n == 1u || (word >= 5u && (n == 16u || n == 4096u)))));
    for (uint32_t word = 0; word <= 8; ++word)
      for (uint32_t n = 0; n < 65536; ++n) {
        const auto staged = StreamGroups::kStep | (word << 16u) | n;
        CHECK(StreamGroups::valid(staged) ==
              ((word == 6u || word == 7u) && (n == 17u || n == 32u || n == 4096u)));
        CHECK(!StreamGroups::valid(staged | StreamGroups::kData));
        CHECK(!StreamGroups::valid(staged | StreamGroups::kMix));
        const auto mix = StreamGroups::kMix | (word << 16u) | n;
        CHECK(StreamGroups::valid(mix) == (word == 5u && (n == 3u || n == 16u || n == 4096u)));
        CHECK(!StreamGroups::valid(mix | StreamGroups::kData));
        CHECK(!StreamGroups::valid(mix | StreamGroups::kBatches));
        const auto batches = StreamGroups::kBatches | (word << 16u) | n;
        CHECK(StreamGroups::valid(batches) ==
              (word == 5u && (n == 32u || n == 256u || n == 4096u)));
        CHECK(!StreamGroups::valid(batches | StreamGroups::kData));
        CHECK(!StreamGroups::valid(batches | StreamGroups::kStep));
        CHECK(!StreamGroups::valid(batches | (1u << 28u)));
        const auto paced = StreamGroups::kPaced | (word << 16u) | n;
        CHECK(StreamGroups::valid(paced) ==
              (word == 5u && (n == 0 || n == 1u || n == 16u || n == 4096u)));
        CHECK(!StreamGroups::valid(paced | StreamGroups::kData));
        CHECK(!StreamGroups::valid(paced | StreamGroups::kStep));
        CHECK(!StreamGroups::valid(paced | StreamGroups::kMix));
        CHECK(!StreamGroups::valid(paced | (1u << 29u)));
      }
  }
  {
    using G = PairCheck::Pauses;
    G g;
    CHECK(g.post(10, 0, true) == 0u);
    for (unsigned i = 0; i < 4; ++i) CHECK(g.post(20+i, 0, false) == (i == 3 ? 2u : 0u));
    g.begin(100);
    g.decide(150, G::PeerAway, true);
    g.decide(650, G::PeerAway);
    g.decide(9500, G::Feedback);
    g.decide(9600, G::ShortTail);
    CHECK(g.post(10100, 100, false) == 1);
    CHECK(g.total[G::Unseen] == 50 && g.total[G::PeerAway] == 9350 &&
          g.total[G::Feedback] == 100 && g.total[G::ShortTail] == 500);
    g.begin(11000);
    CHECK(g.projectedUs == 500u && !g.pendingUs && !g.projecting);
    g.decide(11100, G::OffChannel, true);
    CHECK(g.post(20999, 11000, false) == 1 && g.total[G::OffChannel] == 9899);
    CHECK(g.total[G::Unseen] == 150 && !g.invalid && g.projectedUs == 500u);
    CHECK(g.post(21000, 11000, false) == 1u && g.post(21001, 11000, false) == 1u);
    CHECK(g.post(21002, 11000, false) == 2u);
    CHECK(g.posts[0] == 4 && g.posts[1] == 4 && g.posts[2] == 2);
    g.begin(22000);
    g.decide(22400, G::Ready);
    CHECK(!g.total[G::Ready] && g.total[G::Unseen] == 150);
    g.decide(22399, G::Ordinary);
    CHECK(g.invalid);
  }
  {
    PairCheck::Radio r;
    CHECK(!r.span() && !r.invalid);
    r.begin(112);
    CHECK(!r.span());
    r.finish(223);
    CHECK(r.span() == 111 && r.busyUs == 111 && r.gaps == 0);
    r.begin(10222);
    CHECK(!r.span());
    r.finish(10555);
    CHECK(r.span() == 10443 && r.busyUs == 444 && r.gapsUs == 9999 && r.longGaps == 0);
    r.begin(20555);
    r.finish(20611);
    CHECK(r.span() == r.busyUs + r.gapsUs && r.busyUs == 500);
    CHECK(r.gaps == 2 && r.longestGapUs == 10000 && r.longGaps == 1 && r.longGapsUs == 10000);
    for (unsigned i = 0; i < 5; ++i) {
      auto bad = r;
      if (i == 0) bad.begin(0);
      if (i == 1) bad.begin(20000);
      if (i == 2) bad.finish(21000);
      if (i == 3) { bad.begin(22000); bad.begin(23000); }
      if (i == 4) { bad.begin(22000); bad.finish(21000); }
      CHECK(bad.invalid && !bad.span());
    }
  }
  {
    constexpr uint64_t base = 4u * kReoPoolBytes;
    constexpr unsigned bytes = 3u * kReoPoolBytes;
    auto memory = std::make_unique<uint8_t[]>(bytes);
    for (unsigned used : {0u, 1u, 16384u, MsduPages::kBytes, kReoPoolBytes - MsduPages::kBytes,
                          kReoPoolBytes - MsduPages::kBytes + 1u, kReoPoolBytes - MsduPages::kBytes/2u,
                          kReoPoolBytes - MsduPages::kBytes/2u + 1u, kReoPoolBytes, kReoPoolBytes + 4096u}) {
      Arena a;
      arenaInit(a, memory.get(), base, bytes);
      a.used = used;
      auto original = a;
      uint64_t oldStation = 0, newStation = 0;
      CHECK(arenaAlloc(original, kReoPoolBytes, &oldStation));
      MsduPages pages;
      CHECK(!pages.address(0));
      const uint64_t rest = oldStation - base - used;
      const unsigned slots = rest >= MsduPages::kBytes ? 8u : rest >= MsduPages::kBytes/2u ? 4u : 0u;
      const bool fit = slots > 0u;
      CHECK(pages.plan(a) == fit && !pages.plan(a));
      CHECK(pages.count == slots && !pages.address(slots) && !pages.address(~0u));
      CHECK(pages.isolatedAddress() == pages.address(0));
      CHECK(!pages.isolatedAddress(slots / 2u) && !pages.isolatedAddress(~0u));
      for (unsigned i = 0; i < slots / 2u; ++i) {
        const uint64_t addr = pages.isolatedAddress(i);
        CHECK(addr && addr == pages.address(i * 2u));
        CHECK(addr == pages.bus + i * AwdlTxPair::kIsolatedBytes);
        CHECK(!(addr & (AwdlTxPair::kIsolatedBytes - 1u)));
        CHECK(addr + AwdlTxPair::kIsolatedBytes <= oldStation);
      }
      CHECK(!fit || pages.isolatedAddress() + AwdlTxPair::kIsolatedBytes <= oldStation);
      auto unaligned = pages;
      unaligned.bus += 4096u;
      CHECK(!unaligned.isolatedAddress());
      if (fit) {
        for (unsigned i = 0; i < slots; ++i) {
          uint64_t bus = pages.address(i);
          CHECK(bus && !(bus & 4095u) && bus >= base + used && bus + MsduPages::kStride <= oldStation);
          CHECK(bus - pages.bus == i * MsduPages::kStride);
        }
      } else CHECK(a.used == used && !a.allocations);
      CHECK(!a.failures && arenaAlloc(a, kReoPoolBytes, &newStation) && oldStation == newStation);
      CHECK(a.used == original.used && !a.failures);
    }
    for (uint64_t start : {uint64_t(0), base, ~uint64_t(0) - 128}) {
      Arena a;
      arenaInit(a, memory.get(), start, kReoPoolBytes * 2u - 1u);
      a.used = 128;
      MsduPages pages;
      CHECK(!pages.plan(a) && a.used == 128 && !a.failures && !a.allocations);
    }
  }
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->txCopiedCount = AwdlTxPair::kMaxParts;
  rt->resetAll(kPrimaryMac);
  CHECK(rt->txCopiedCount == 1u && rt->txCopiedSlot == kAwdlTxRingSlots);
  rt->configuredEnabled = true;
  rt->operMode = kModeUserBridge;
  auto &entry = rt->proto.peers[0];
  rt->proto.peer_count = 1;
  entry.in_use = entry.has_sync = entry.has_chanseq = true;
  entry.has_ht = entry.has_vht = true;
  entry.ht_rx_mcs = 0xffffu;
  entry.vht_rx_mcs = 0xfffau;
  entry.last_seen_ms = 100;
  std::memcpy(entry.mac, kPeerMacA, 6);
  constexpr uint16_t port = 53612u, remote = 61213u;
  uint64_t selection = uint64_t(port - 49151u);
  for (auto x : kPeerMacA) selection = (selection << 8u) | x;
  DirectPeer p;
  p.mode = 6;
  p.managed = p.seenMap = true;
  p.state = DirectPeer::Mapped;
  p.expires = 15000;
  p.report.indexed = p.report.matches = 1;
  p.report.queues = 9;
  std::memcpy(p.target, kPeerMacA, 6);
  PairCheck t;
  CHECK(!t.arm(*rt, p, selection ^ 1, 100));
  CHECK(!t.arm(*rt, p, selection & 0xffffffffffffULL, 100));
  CHECK(!t.arm(*rt, p, selection | (uint64_t(1) << 63), 100));
  CHECK(!t.arm(*rt, p, selection, 3101));
  for (unsigned i = 0; i < 15; ++i) {
    auto saved = p;
    auto peer = entry;
    switch (i) {
      case 0: p.managed = false; break;
      case 1: p.seenMap = false; break;
      case 2: p.report.queues = 8; break;
      case 3: p.report.matches = 0; break;
      case 4: p.mode = 4; break;
      case 5: p.cancel = true; break;
      case 6: entry.has_sync = false; break;
      case 7: entry.has_chanseq = false; break;
      case 8: entry.ht_rx_mcs = 255; break;
      case 9: entry.has_vht = false; break;
      case 10: entry.vht_rx_mcs = 0xfffe; break;
      case 11: entry.vht_rx_mcs = 0xfffb; break;
      case 12: rt->afCount = 1; break;
      case 13: rt->roc.txInFlightCount = 1; break;
      default: rt->quiescing = true; break;
    }
    CHECK(!t.arm(*rt, p, selection, 100) && t.state == PairCheck::Off);
    rt->quiescing = false;
    rt->afCount = rt->roc.txInFlightCount = 0;
    p = saved;
    entry = peer;
  }
  auto &ba = rt->ba.peers[0];
  std::memcpy(ba.mac, kPeerMacA, 6);
  ba.used = ba.baTxSent = 1;
  CHECK(!t.arm(*rt, p, selection, 100));
  ba.baTxSent = 0;
  ba.baTxOk = 1;
  CHECK(!t.arm(*rt, p, selection, 100));
  ba.baTxOk = 0;
  ba.baRxOk = 1;
  CHECK(t.arm(*rt, p, selection, 100) && t.port == port);
  CHECK(!t.arm(*rt, p, selection, 101));
  CHECK(t.arm(*rt, p, 0, 102) && t.state == PairCheck::Off);
  CHECK(t.arm(*rt, p, selection, 103));
  auto expired = t;
  entry.last_seen_ms = 10102;
  expired.turn(*rt, p, 10103, true);
  CHECK(expired.state == PairCheck::Expired);
  entry.last_seen_ms = 104;

  auto be32 = [](uint8_t *b, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) b[3-i] = uint8_t(value >> (8*i));
  };
  auto ip = [](uint8_t *a, const uint8_t *mac) {
    a[0] = 0xfe; a[1] = 0x80;
    std::memcpy(a + 8, mac, 3);
    a[8] ^= 2; a[11] = 0xff; a[12] = 0xfe;
    std::memcpy(a + 13, mac + 3, 3);
  };
  uint8_t a[kAwdlEthMax] = {}, b[kAwdlEthMax] = {}, ack[120] = {}, raw[kAwdlPairDmaBytes] = {};
  constexpr uint32_t seq = 0xfffffef0u, reverse = 0x513491ffu;
  auto packet = [&](uint8_t *dst, uint32_t n, uint32_t sequence, bool back, uint8_t flags) {
    buildIpv6Eth(dst, back ? rt->selfMac : kPeerMacA, back ? kPeerMacA : rt->selfMac, 6,
                 n - 54u, 0, back ? remote : port, back ? port : remote, flags);
    ip(dst + 22, dst + 6);
    ip(dst + 38, dst);
    be32(dst + 58, back ? reverse : sequence);
    be32(dst + 62, back ? sequence : reverse);
    dst[66] = 0x50;
    for (uint32_t k = 74; k < n; ++k) dst[k] = uint8_t(k + sequence);
  };
  constexpr uint64_t base = 0x400000u;
  {
    P2pRocEngine radio;
    auto &opens = radio.opens;
    CHECK(!opens.tick(10));
    opens.begin(100u);
    CHECK(!opens.tick(99u) && opens.tick(100) == 1u && opens.tick(~uint64_t(0)) == ~0u);
    packet(a, 74, seq, false, 0x12);
    packet(b, 74, seq, true, 0xc2);
    for (unsigned i = 0; i < 74; ++i) {
      CHECK(!OpeningStats::open(a, i, true));
      CHECK(!OpeningStats::open(nullptr, i, false));
    }
    CHECK(!OpeningStats::open(nullptr, 74, false));
    CHECK(!OpeningStats::open(a, kAwdlEthMax+1u, true));
    CHECK(!OpeningStats::open(b, 74, true) && !OpeningStats::open(a, 74, false));
    CHECK(OpeningStats::open(a, 74, true) && OpeningStats::open(b, 74, false));
    for (unsigned idx : {0u,6u,12u,18u,20u,66u,67u}) {
      b[idx] ^= 1;
      CHECK(!OpeningStats::open(b, 74, false));
      b[idx] ^= 1;
    }
    opens.packet(b, 74, false, 103);
    opens.packet(a, 74, true, 105);
    opens.packet(b, 74, false, 108);
    CHECK(opens.syn.count == 2u && opens.syn.first == 4u && opens.queued.first == 6u);
    b[20] = 58u; b[21] = 255u; b[19] = 24; b[54] = 135u; b[55] = 0u;
    opens.packet(b, 78, false, 124);
    b[54] = 136u;
    opens.packet(b, 78, true, 125);
    b[21] = 254u;
    opens.packet(b, 78, true, 126);
    CHECK(opens.ns.first == 25 && opens.na.first == 26 && opens.na.count == 1u);
    radio.state = RocState::kRocOnChannel;
    P2pRocEngine::Action act;
    act.kind = P2pRocEngine::Action::Kind::kSendUserTx;
    act.txSlot = 0;
    MgmtTxComplete c;
    c.seen = true;
    for (unsigned j = 0; j < 3; ++j) {
      act.descId = c.descId = kTxDescBase + j;
      auto &slot = radio.txSlots[0];
      slot.active = true; slot.descId = act.descId;
      radio.txInFlightCount = 1;
      radio.markDataFlight(act, 130000+j*10000u, false, false, 74u, 102u, false, false, true);
      if (j == 2) opens.begin(151u);
      c.status = j == 0 ? 3u : 0u;
      CHECK(radio.onMgmtTxComplete(c, 135000+j*10000u));
      (void)radio.onMgmtTxComplete(c, 135000+j*10000u);
      if (j == 1) {
        CHECK(opens.posted.count == 2 && opens.posted.first == 31);
        CHECK(opens.ok.count == 1 && opens.ok.first == 46 && opens.fail.count == 1 && opens.fail.first == 36);
      }
    }
    CHECK(opens.session == 2 && !opens.ok.count && !opens.posted.count && !opens.syn.count);
    auto &bulk = opens.bulk;
    radio.foreignOpen = true;
    radio.activeDwellMs = 100;
    radio.dwellEndMs = 260;
    radio.scanSeq = 7;
    radio.offchanOk = 16;
    CHECK(!bulk.age(10,7,260));
    bulk.proof(10,7,260);
    CHECK(!bulk.age(9,7,260) && !bulk.age(10,8,260) && !bulk.age(10,7,261));
    CHECK(bulk.age(10,7,260)==1 && bulk.age(21,7,260)==1 && bulk.age(22,7,260)==2);
    auto sendBulk = [&](unsigned when, unsigned status, bool retry, bool paired) {
      auto &slot = radio.txSlots[0];
      act.descId = c.descId = kTxDescBase | (when & kTxDescSeqMask);
      slot.active = true;
      slot.descId = act.descId;
      radio.txInFlightCount = 1;
      radio.markDataFlight(act, 1000u*when, false, true, 1498u, 1528u, retry, paired);
      c.status = status;
      auto badId = c;
      badId.descId = kTxDescBase + when;
      CHECK(!radio.onMgmtTxComplete(badId, 1000u*when + 500u) && slot.active);
      CHECK(radio.onMgmtTxComplete(c, 1000u*(when+1u)));
      CHECK(radio.onMgmtTxComplete(c, 1000u*(when+2u)));
    };
    for (unsigned i = 0; i < 8; ++i) sendBulk(160+2*i, 3, i==1, false);
    CHECK(bulk.posted.count == 8 && bulk.posted.first == 10);
    CHECK(bulk.fail.count == 8 && bulk.fail.first == 11 && !bulk.ok.count);
    CHECK(bulk.paused.count == 1 && bulk.paused.first == 25);
    CHECK(bulk.recent == 6 && bulk.stale == 2 && !bulk.unseen);
    CHECK(bulk.noAck == 8 && bulk.retried == 1 && bulk.beforeGroup == 8);
    CHECK(bulk.entry == 7 && !bulk.edge && bulk.longest == 8);
    sendBulk(180, 0, false, false);
    sendBulk(182, 0, false, true);
    CHECK(bulk.ok.count == 1 && bulk.firstRecovery == 31 && bulk.grouped);
    ++radio.scanSeq;
    sendBulk(250, 1, false, false);
    CHECK(bulk.fail.count == 9 && bulk.beforeGroup == 8 && bulk.unseen == 1);
    CHECK(bulk.discard == 1 && bulk.edge == 1 && bulk.longest == 8);
    opens.begin(260);
    CHECK(!bulk.posted.count && !bulk.lastProof && !bulk.grouped && !bulk.run);
    CHECK(!bulk.defer(0,1,7,260,true) && !bulk.defer(5,0,7,260,true));
    CHECK(!bulk.defer(7,1,7,0,true) && !bulk.defer(~0u,1,7,260,true) && !bulk.checks);
    CHECK(!bulk.defer(10,1,7,260,false) && bulk.defer(10,1,7,260,true));
    bulk.proof(10,7,260);
    CHECK(!bulk.defer(11,1,7,260,true));
    CHECK(bulk.defer(11,11,7,260,true));
    CHECK(bulk.defer(12,1,8,260,true));
    CHECK(bulk.defer(12,1,7,261,true));
    CHECK(bulk.defer(22,1,7,260,true));
    CHECK(bulk.serial == 5 && !bulk.holds && !bulk.episodes);
    bulk.result(24,3,0,false,false,false);
    CHECK(!bulk.defer(25,25,7,260,false));
    bulk.proof(24,7,260);
    for (unsigned t=24; t<40; ++t) CHECK(bulk.defer(t,1,7,260,false));
    CHECK(!bulk.defer(40,1,7,260,false) && bulk.defer(40,1,7,260,true));
    bulk.result(41,1,0,false,false,false);
    for (unsigned t=41; t<89; ++t) CHECK(bulk.defer(t,1,7,260,false));
    CHECK(!bulk.defer(89,1,7,260,false));
    CHECK(bulk.holds == 64 && bulk.episodes == 2 && bulk.latest == 47);
    bulk.result(90,3,0,false,false,true);
    bulk.proof(91,7,260);
    CHECK(!bulk.defer(91,1,7,260,true));
    CHECK(bulk.defer(91,1,7,261,false));
    bulk.result(92,0,0,false,false,false);
    CHECK(!bulk.defer(92,1,7,261,false));
    bulk.result(93,2,0,false,false,false);
    CHECK(!bulk.defer(93,1,7,261,false));
    CHECK(bulk.holds == 65 && bulk.episodes == 3 && bulk.latest == 47);
    opens.begin(410);
    CHECK(!bulk.checks && !bulk.holds && !bulk.serial && !bulk.episodes && !bulk.lastMiss);
    uint8_t opt[114] = {};
    CHECK(!PairCheck::Feedback::hasSack(nullptr, 114));
    for (unsigned i = 0; i < 114; ++i) CHECK(!PairCheck::Feedback::hasSack(opt, i));
    opt[66] = 0x80;
    opt[74] = opt[75] = 1;
    opt[76] = 5;
    for (unsigned i = 0; i <= 255u; ++i) {
      opt[77] = uint8_t(i);
      CHECK(PairCheck::Feedback::hasSack(opt,86) == (i == 10));
    }
    PairCheck::Feedback::Sample wrapped{};
    wrapped.note(0xfffffff0u, 100, 0xffffffefu, true);
    wrapped.note(0xfffffff0u, 100, 0xfffffff0u, true);
    wrapped.note(0xfffffff0u, 100, 12u, false);
    wrapped.note(0xfffffff0u, 100, 101u, false);
    CHECK(wrapped.before==1 && wrapped.head==1 && wrapped.inside==1 && wrapped.beyond==1);
    CHECK(wrapped.sack==2 && wrapped.missing==1);
    PairCheck::Timing wide{};
    wide.sequence(4094,2);
    wide.sequence(4095,2);
    wide.sequence(4096,3);
    wide.sequence(65535,7);
    CHECK(wide.high==3 && wide.cross==2 && wide.roll==1);
  }
  CHECK(!AwdlTxPair::pairBus(0, kAwdlTxDmaBytes));
  CHECK(!AwdlTxPair::pairBus(base + 1, kAwdlTxDmaBytes));
  CHECK(!AwdlTxPair::pairBus(base, kAwdlTxDmaBytes - 1));
  CHECK(!AwdlTxPair::pairBus(~uint64_t(4095), kAwdlTxDmaBytes));
  CHECK(AwdlTxPair::pairBus(base, kAwdlTxDmaBytes) == base + kAwdlPairDmaOff);
  CHECK(!AwdlTxPair::pairBus(base, kAwdlTxDmaBytes, kAwdlPairPages));
  CHECK(!AwdlTxPair::pairBus(base, kAwdlTxDmaBytes, ~0u));
  for (unsigned i = 0; i < kAwdlPairPages; ++i) {
    uint64_t addr = AwdlTxPair::pairBus(base, kAwdlTxDmaBytes, i);
    CHECK(addr == base + kAwdlPairDmaOff + i * kAwdlPairDmaBytes);
    CHECK(addr >= base + kAwdlOrdinaryDmaBytes && addr + kAwdlPairDmaBytes <= base + kAwdlTxDmaBytes);
  }
  CHECK(arenaAlign(kAwdlTxDmaBytes) == arenaAlign(kAwdlOrdinaryDmaBytes));
  auto pageMem = std::make_unique<uint8_t[]>(kAwdlTxDmaBytes);
  std::memset(pageMem.get(), 0x5a, kAwdlTxDmaBytes);
  auto *page = pageMem.get() + kAwdlPairDmaOff;
  for (unsigned n = 742; n <= kAwdlEthMax; ++n) {
    packet(a, n, seq, false, 0x10);
    packet(b, n, seq + n - 74u, false, 0x18);
    const unsigned len = 26u + ((n + 19u) & ~3u) + n + 16u;
    CHECK(!AwdlTxPair::encode(page, kAwdlPairDmaBytes, a, n, b, n, 9));
    CHECK(!AwdlTxPair::encode(page, len - 1, a, n, b, n, 9, true));
    CHECK(AwdlTxPair::encode(page, len, a, n, b, n, 9, true) == len);
    CHECK(AwdlTxPair::valid(page, len) && !isAwdlDataFrame(page, len));
    CHECK(!AwdlTxPair::valid(page, len - 1) && !AwdlTxPair::valid(page, len + 1));
    CHECK(!std::memcmp(page + 54, a + 12, n - 12));
    CHECK(!std::memcmp(page + len - (n - 12u), b + 12, n - 12));
  }
  for (unsigned k = 0; k < kAwdlPairDmaOff; ++k) CHECK(pageMem[k] == 0x5a);
  for (unsigned k = AwdlTxPair::kPairLimit; k < kAwdlPairDmaBytes; ++k) CHECK(page[k] == 0x5a);
  CHECK(!AwdlTxPair::encode(page, kAwdlPairDmaBytes, a, kAwdlEthMax+1, b, kAwdlEthMax, 9, true));
  for (unsigned k = 0; k < AwdlTxPair::kPairLimit; ++k) CHECK(!AwdlTxPair::valid(page, k));
  {
    WmiWriter w;
    uint8_t out[160] = {};
    auto emit = [&](uint64_t bus, unsigned n, bool selected) {
      return buildAwdlOffchanData(w, out, sizeof out, 3, 0x181, 5745, bus, page, n, true, 2, 2, 18, selected);
    };
    const uint64_t bus = base + kAwdlPairDmaOff;
    CHECK(!emit(bus, 3088, false) && !emit(bus + 2048, 3088, true));
    CHECK(!emit(bus, 3089, true) && emit(bus, 3088, true) == 128u);
    CHECK(wmiGet(out, 5) == bus && wmiGet(out, 7) == 3088 && wmiGet(out, 8) == 64);
    CHECK(!std::memcmp(out + 52, page, 64));
  }
  {
    constexpr uint64_t bit = uint64_t(1) << 62;
    PairCheck large;
    CHECK(!large.arm(*rt, p, bit | selection, 104));
    rt->filter.mode = 176;
    entry.vht_caps = 0;
    CHECK(!large.arm(*rt, p, bit | selection, 104));
    entry.vht_caps = 3;
    CHECK(!large.arm(*rt, p, bit | selection, 104));
    entry.vht_caps = 2;
    ++rt->roc.dataTimeouts;
    CHECK(!large.arm(*rt, p, bit | selection, 104));
    --rt->roc.dataTimeouts;
    CHECK(large.arm(*rt, p, bit | selection, 104) && large.extended && large.port == port);
    packet(ack, 74, seq + 2880, true, 0x10);
    uint8_t auth[80] = {};
    packet(auth, 74, seq - 1, false, 0x12);
    rt->localWindow.inspect(auth, 74, 104);
    CHECK(rt->enqueueTxEth(a, kAwdlEthMax, 105) && rt->enqueueTxEth(b, kAwdlEthMax, 105));
    CHECK(!t.prepare(*rt, p, 106, page, kAwdlPairDmaBytes, 9, 1));
    CHECK(!large.prepare(*rt, p, 106, page, kAwdlPairDmaBytes, 9));
    CHECK(!large.prepare(*rt, p, 106, page, kAwdlPairDmaBytes, 9, 3));
    CHECK(!large.prepare(*rt, p, 106, page, kAwdlTxDmaSlotBytes, 9, 1));
    CHECK(large.prepare(*rt, p, 106, page, kAwdlPairDmaBytes, 9, 1) == 3088);
    large.submit(1, 0x181, 108);
    MgmtTxComplete event;
    event.seen = true;
    event.descId = 0x181;
    large.complete(event, false);
    auto stale = large;
    stale.turn(*rt, p, 260, true);
    CHECK(stale.state == PairCheck::Expired && stale.intact(*rt));
    large.observe(*rt, ack, 74, 109);
    large.turn(*rt, p, 110, true);
    CHECK(large.state == PairCheck::Delivered && rt->txCount == 0 && large.bytes == 3088);
    CHECK(large.delivered == 1 && large.payloadBytes == 2880 && large.waitMs == 2 && large.longestMs == 2);
    for (unsigned count : {16u, 4096u}) {
      PairCheck stream;
      rt->localWindow = {};
      rt->localWindow.inspect(auth, 74, 104);
      const uint64_t pick = count == 16 ? selection : bit | selection;
      CHECK(stream.arm(*rt, p, pick, 105, true));
      CHECK(stream.extended && stream.limit == count && stream.deadline == 45105);
      uint32_t start = seq;
      for (unsigned i = 0; i < count; ++i) {
        unsigned now = 110 + i * 3;
        entry.last_seen_ms = now;
        packet(a, kAwdlEthMax, start, false, 0x10);
        packet(b, kAwdlEthMax, start + 1440, false, 0x18);
        packet(ack, 74, start + 2880, true, 0x10);
        CHECK(rt->enqueueTxEth(a, kAwdlEthMax, now) && rt->enqueueTxEth(b, kAwdlEthMax, now));
        CHECK(stream.candidate(*rt, now));
        if (i > 0) {
          auto wrong = stream;
          ++wrong.remote; CHECK(!wrong.candidate(*rt, now));
          wrong = stream; ++wrong.reply; CHECK(!wrong.candidate(*rt, now));
          wrong = stream; wrong.end = start + 1; CHECK(!wrong.candidate(*rt, now));
          wrong = stream; wrong.end -= (1u << 23) + 1; CHECK(!wrong.candidate(*rt, now));
        }
        CHECK(stream.prepare(*rt, p, now, page, kAwdlPairDmaBytes, i, 1) == 3088);
        CHECK(!stream.candidate(*rt, now));
        event.descId = kTxDescBase | (i & kTxDescSeqMask);
        stream.submit(1, event.descId, now);
        stream.submit(1, event.descId, now);
        CHECK(stream.posted == i + 1 && stream.state == PairCheck::Waiting);
        stream.turn(*rt, p, now, true);
        CHECK(stream.intact(*rt) && rt->txCount == 2 && stream.state == PairCheck::Waiting);
        event.descId ^= 1;
        stream.complete(event, false);
        event.descId ^= 1;
        CHECK(stream.completed == i);
        stream.complete(event, false);
        stream.complete(event, false);
        stream.turn(*rt, p, now + 1, true);
        CHECK(stream.state == PairCheck::Waiting && stream.confirmed == i);
        if (i == 2) {
          auto missing = stream;
          missing.turn(*rt, p, now + 150, true);
          CHECK(missing.state == PairCheck::Expired && missing.intact(*rt));
        }
        stream.observe(*rt, ack, 74, now + 1);
        stream.observe(*rt, ack, 74, now + 1);
        stream.turn(*rt, p, now + 2, true);
        CHECK(stream.delivered == i + 1 && stream.completed == i + 1 && stream.confirmed == i + 1);
        CHECK(rt->txCount == 0 && stream.payloadBytes == 2880 * (i + 1));
        CHECK(stream.state == (i + 1 == count ? PairCheck::Delivered : PairCheck::Armed));
        start += 2880 + (i % 7 == 0 ? 1440 : 0);
      }
      CHECK(stream.waitMs == 2 * count && stream.longestMs == 2);
      CHECK(stream.arm(*rt, p, 0, 13000, true) && !stream.limit && !stream.attempts);
      entry.last_seen_ms = 104;
    }
    {
      rt->localWindow = {};
      rt->localWindow.inspect(auth, 74, 104);
      rt->txHead = rt->txTail = kAwdlTxRingSlots - 3;
      PairCheck series;
      CHECK(!series.arm(*rt, p, selection, 105, 3));
      CHECK(series.arm(*rt, p, selection, 105, 2));
      CHECK(series.depth == 3 && !series.used && series.limit == 16);
      auto position = [&](uint32_t i) { return seq + i * 2880u; };
      const uint32_t key = kTxDescBase | (kTxDescSeqMask - 1u);
      auto id = [&](unsigned i) { return kTxDescBase | ((key + i) & kTxDescSeqMask); };
      auto done = [&](PairCheck &t, unsigned i, unsigned status = 0u) {
        MgmtTxComplete c;
        c.seen = true;
        c.descId = id(i);
        c.status = status;
        t.complete(c, false);
      };
      auto observe = [&](PairCheck &t, uint32_t stop, uint64_t now) {
        packet(ack, 74, stop, true, 0x10);
        t.observe(*rt, ack, 74, now);
      };
      for (unsigned i = 0; i < 17; ++i) {
        packet(a, kAwdlEthMax, position(i), false, 0x10);
        packet(b, kAwdlEthMax, position(i) + 1440, false, 0x18);
        CHECK(rt->enqueueTxEth(a, kAwdlEthMax, 106) && rt->enqueueTxEth(b, kAwdlEthMax, 106));
      }
      auto send = [&](unsigned i) {
        const unsigned now = 110 + i;
        CHECK(series.page() == i % kAwdlPairPages);
        auto dst = page + series.page() * kAwdlPairDmaBytes;
        CHECK(series.offset() + 2u <= rt->txCount);
        CHECK(series.prepare(*rt, p, now, dst, kAwdlPairDmaBytes, i, 1) == 3088);
        CHECK(series.intact(*rt));
        series.submit(1, id(i), now);
        CHECK(series.intact(*rt) && series.posted == i + 1);
      };
      send(0);
      CHECK(!series.canAppend() && !series.candidate(*rt, 110));
      done(series, 0);
      observe(series, position(1), 111);
      series.turn(*rt, p, 111, true);
      CHECK(series.delivered == 1 && series.used == 0 && rt->txCount == 32);
      send(1);
      CHECK(series.canAppend());
      ++rt->roc.txInFlightCount;
      send(2);
      send(3);
      --rt->roc.txInFlightCount;
      CHECK(series.used == 3 && series.peak == 3 && !series.canAppend() && !series.candidate(*rt, 113));
      for (unsigned i = 1; i <= 3; ++i) {
        auto f = page + (i % kAwdlPairPages) * kAwdlPairDmaBytes;
        CHECK(AwdlTxPair::valid(f, 3088) && (getLe16(f + 22) >> 4) == i);
      }
      for (unsigned k = 0; k < 6; ++k) {
        auto &slot = rt->txRing[(rt->txHead + k) % kAwdlTxRingSlots];
        slot.frame[58] ^= 1;
        CHECK(!series.intact(*rt));
        slot.frame[58] ^= 1;
      }
      auto lost = series;
      done(lost, 3);
      done(lost, 2, 3);
      CHECK(lost.failed == 1 && lost.state == PairCheck::Refused && lost.intact(*rt));
      CHECK(lost.arm(*rt, p, 0, 118) && lost.blocked);
      CHECK(lost.arm(*rt, p, 0, 119) && lost.blocked);
      CHECK(!lost.arm(*rt, p, selection, 120, 2));
      auto timed = series;
      timed.turn(*rt, p, 261, true);
      CHECK(timed.state == PairCheck::Expired && timed.intact(*rt));
      observe(series, position(4) + 1, 113);
      observe(series, position(3) - 1, 113);
      observe(series, position(5), 113);
      observe(series, position(4), 112);
      CHECK(series.confirmed == 1 && series.ackEvents == 1);
      observe(series, position(4), 113);
      observe(series, position(3), 113);
      CHECK(series.confirmed == 4 && series.ackEvents == 2);
      done(series, 3); done(series, 3);
      series.turn(*rt, p, 113, true);
      CHECK(series.completed == 2 && series.delivered == 1 && rt->txCount == 32);
      done(series, 1);
      series.turn(*rt, p, 114, true);
      CHECK(series.delivered == 2 && rt->txCount == 30 && series.canAppend());
      send(4);
      done(series, 4);
      done(series, 2);
      series.turn(*rt, p, 115, true);
      CHECK(series.used == 1 && series.delivered == 4 && series.intact(*rt));
      observe(series, position(5), 115);
      series.turn(*rt, p, 115, true);
      CHECK(series.state == PairCheck::Armed && series.delivered == 5 && !series.used);
      for (unsigned i = 5; i < 16; ++i) {
        send(i);
        done(series, i);
        if (series.used == 3 || i == 15) {
          observe(series, position(i+1), 110+i);
          series.turn(*rt, p, 110+i, true);
        }
      }
      CHECK(series.state == PairCheck::Delivered && series.completed == series.limit);
      CHECK(series.ackEvents == 7 && series.confirmed == 16 && series.delivered == 16);
      CHECK(series.payloadBytes == 2880u * 16 && series.longestMs == 3 && rt->txCount == 2);
      CHECK(ackWord(rt->txRing[rt->txHead].frame + 58) == position(16));
      rt->removeTxAt(0);
      rt->removeTxAt(0);
      CHECK(series.arm(*rt, p, 0, 135) && !series.blocked);
      CHECK(!lost.arm(*rt, p, selection, 136, 2));
    }
    {
      // Independent multi-MSDU selector. Keep the original high port
      // for the pair tests and use a different, 12-bit index here.
      constexpr unsigned index = 4095u;
      unsigned local = 49151u + index;
      constexpr unsigned cap = 2u * kAwdlPairDmaBytes;
      auto selector = [&](unsigned value) {
        return (selection & 0xffffffffffffULL) | (uint64_t(value) << 48);
      };
      auto segment = [&](uint8_t *out, unsigned n, uint32_t pos, bool back, uint8_t flags) {
        packet(out, n, pos, back, flags);
        auto field = out + (back ? 56 : 54);
        field[0] = uint8_t(local >> 8);
        field[1] = uint8_t(local);
      };
      PairCheck sample;
      auto &rx = rt->rxStats;
      rx.hasVht = true;
      rx.vht = entry.vht_caps;
      rx.vhtRx = entry.vht_rx_mcs;
      rx.types[3] = 32;
      rx.lastRate = 0x83000300u;
      p.report.matches = 32;
      {
        PairCheck chosen;
        DirectPeer current = p;
        const uint64_t address = selector(0);
        CHECK(!chosen.arm(*rt, current, address, 105, 10, 8));
        current.mappedMs = 99;
        current.received.full2 = 31;
        CHECK(!chosen.arm(*rt, current, address, 105, 10, 8));
        ++current.received.full2;
        CHECK(!chosen.arm(*rt, current, address ^ 1u, 105, 10, 8));
        CHECK(!chosen.arm(*rt, current, selector(1), 105, 10, 8));
        CHECK(!chosen.arm(*rt, current, address, 105, 11, 8));
        CHECK(chosen.arm(*rt, current, address, 105, 10, 8));
        CHECK(chosen.learning() && !chosen.port && chosen.limit == 1 && chosen.parts == 5 && chosen.recovery.guard);
        // Wire-format ACK with an independently computed IPv6 TCP checksum.
        auto feedback = [&](uint32_t next) {
          packet(ack, 74, next, true, 0x10);
          ack[70] = ack[71] = 0;
          uint32_t sum = 26;
          for (unsigned i = 22; i < 74; i += 2) {
            sum += (unsigned(ack[i]) << 8u) + ack[i + 1u];
            sum = (sum >> 16u) + (sum & 65535u);
          }
          ack[70] = uint8_t((~sum) >> 8u);
          ack[71] = uint8_t(~sum);
        };
        uint32_t here = seq;
        rt->localWindow = {};
        packet(auth, 74, seq-1u, false, 0x12);
        rt->localWindow.inspect(auth, 74, 105);
        rt->txHead = rt->txTail = kAwdlTxRingSlots - 34u;
        for (unsigned i = 0; i < 32; ++i) {
          packet(a, kAwdlEthMax, here, false, 0x10);
          CHECK(rt->enqueueTxEth(a, kAwdlEthMax, 106 + i));
          auto &s = rt->txRing[rt->txHead];
          s.retried = true;
          chosen.learn(*rt, s, 106 + i);
          s.retried = false;
          CHECK(chosen.flow.ordinary == i);
          chosen.learn(*rt, s, 106 + i);
          rt->removeTxAt(0);
          here += kAwdlEthMax - 74u;
          CHECK(chosen.flow.ordinary == i + 1u && chosen.port == port && chosen.remote == remote);
          if ((i & 7u) == 7u) {
            feedback(here + 1u);
            chosen.observe(*rt, ack, 74, 106 + i);
            feedback(here);
            for (unsigned pos : {0u, 6u, 18u, 22u, 38u, 54u, 56u, 61u, 65u, 66u, 67u, 70u, 73u}) {
              ack[pos] ^= 1;
              chosen.observe(*rt, ack, 74, 106 + i);
              ack[pos] ^= 1;
            }
            CHECK(chosen.flow.acknowledged == i - 7 && !chosen.flow.ready());
            chosen.observe(*rt, ack, 74, 106 + i);
            chosen.observe(*rt, ack, 74, 106 + i);
            CHECK(chosen.flow.acknowledged == i + 1 && chosen.flow.reports == (i + 1) / 8u);
          }
        }
        CHECK(chosen.flow.ready());
        for (unsigned i = 0; i < 5; ++i) {
          packet(a, kAwdlEthMax, here, false, 0x10);
          CHECK(rt->enqueueTxEth(a, kAwdlEthMax, 138));
          here += kAwdlEthMax - 74u;
        }
        CHECK(chosen.candidate(*rt, 139) && !chosen.candidate(*rt, 1137));
        ++rt->roc.dataFailed;
        CHECK(!chosen.candidate(*rt, 139));
        auto restart = chosen;
        restart.learn(*rt, rt->txRing[rt->txHead], 139);
        CHECK(restart.flow.ordinary == 1 && !restart.flow.ready() && !restart.flow.reports);
        --rt->roc.dataFailed;
        auto replaced = chosen;
        ++current.mappedMs;
        CHECK(!replaced.prepare(*rt, current, 139, page, cap, 79, 2));
        replaced.turn(*rt, current, 139, true);
        CHECK(replaced.state == PairCheck::Cancelled && rt->txCount == 5);
        --current.mappedMs;
        CHECK(chosen.prepare(*rt, current, 139, page, cap, 79, 2) == AwdlTxPair::kVhtLimit);
        chosen.submit(1, 0x181, 139, 139000);
        CHECK(!chosen.learning() && chosen.state == PairCheck::Waiting);
        event.descId = 0x181;
        event.seen = true;
        event.status = 0;
        chosen.complete(event, false, false, 140300);
        feedback(here);
        ack[70] ^= 1;
        chosen.observe(*rt, ack, 74, 141);
        chosen.turn(*rt, current, 141, true);
        CHECK(!chosen.confirmed && !chosen.delivered && rt->txCount == 5);
        ack[70] ^= 1;
        chosen.observe(*rt, ack, 74, 142);
        chosen.turn(*rt, current, 142, true);
        CHECK(chosen.state == PairCheck::Delivered && chosen.delivered == 1 && rt->txCount == 0);
        CHECK(chosen.arm(*rt, current, 0, 143, 10, 8) && !chosen.flow.mapping && !chosen.flow.reports);
        // New selector has two lengths, neither encodes a TCP port.
        auto savedRoc = rt->roc;
        rt->roc.state = RocState::kRocOnChannel;
        rt->roc.foreignOpen = true;
        rt->roc.activeFreqMhz = 5745;
        rt->roc.dwellEndMs = 420;
        {
          const auto originalFilter = rt->filter;
          const auto originalEnabled = rt->proto.enabled;
          const auto originalRx = rx;
          rx = {};
          rt->proto.enabled = true;
          rt->filter.mode = RxFilter::kVhtStation;
          rt->roc.opens.begin(103);
          DirectPeer inactive;
          PairCheck cold;
          CHECK(!cold.arm(*rt, inactive, selector(0), 105, 12, 8));
          CHECK(!cold.arm(*rt, inactive, selector(4), 105, 12, 8));
          CHECK(!cold.arm(*rt, inactive, selector(2) ^ 1u, 105, 12, 8));
          for (unsigned id = 1; id <= 3; ++id) {
            CHECK(cold.arm(*rt, inactive, selector(id), 105, 12, 8));
            CHECK(cold.state == PairCheck::Listening && !cold.port && !cold.remote && !cold.flow.mapping);
            CHECK(cold.limit == (id == 1 ? 1u : id == 2 ? 16u : 4096u));
            CHECK(!cold.candidate(*rt, 105) && !cold.checkContact());
            auto stale = cold;
            stale.turn(*rt, inactive, 22105, true);
            CHECK(stale.state == PairCheck::Expired);
            auto moved = cold;
            ++rt->roc.opens.session;
            moved.turn(*rt, inactive, 106, true);
            CHECK(moved.state == PairCheck::Cancelled);
            --rt->roc.opens.session;
            auto gone = cold;
            ++rt->proto.peer_count;
            gone.turn(*rt, inactive, 106, true);
            CHECK(gone.state == PairCheck::Cancelled);
            --rt->proto.peer_count;
            auto mapped = current;
            mapped.received = {};
            mapped.mappedMs = 106;
            cold.turn(*rt, mapped, 107, true);
            CHECK(cold.state == PairCheck::Listening);
            AwdlEthSlot received = {};
            received.len = 74;
            received.queuedMs = 107;
            received.rxPhy = 0x03020327u;
            auto mark = [&](uint32_t value, bool valid) {
              feedback(value);
              if (!valid) ack[70] ^= 1;
              std::memcpy(received.frame, ack, 74);
              StreamPolicy::noteRate(mapped, *rt, received, 108);
            };
            for (unsigned i = 0; i < 32u; ++i) mark(seq+i, false);
            CHECK(mapped.received.ack2 == 32 && !mapped.received.valid2);
            for (unsigned i = 0; i < 31u; ++i) mark(seq+32u+i, true);
            CHECK(mapped.received.valid2 == 31);
            cold.turn(*rt, mapped, 108, true);
            CHECK(cold.state == PairCheck::Listening);
            mark(seq+63u, true);
            CHECK(mapped.received.valid2 == 32 && !mapped.received.full);
            auto replacement = mapped;
            replacement.received.rxMap ^= 1u;
            cold.turn(*rt, replacement, 109, true);
            CHECK(cold.state == PairCheck::Listening);
            cold.turn(*rt, mapped, 109, true);
            CHECK(cold.state == PairCheck::Armed && cold.learning() && cold.checkContact());
            CHECK(cold.flow.mapping == 106u && !cold.flow.ready() && !cold.contact.last);
            CHECK(!PairCheck::capable(*rt, mapped, mapped.target, 110, true, 5u));
            CHECK(PairCheck::capable(*rt, mapped, mapped.target, 110, true, 5u, true));
            CHECK(!PairCheck::capable(*rt, mapped, mapped.target, 110, true, 6u, true));
            {
              auto quiet = std::make_unique<AwdlHwRuntime>();
              quiet->resetAll(kPrimaryMac);
              quiet->roc.opens = rt->roc.opens;
              StreamGroups policy;
              PairCheck picked;
              CHECK(quiet->filterIdle());
              CHECK(!policy.configure(picked, *quiet, inactive, 1, 8, true));
              quiet->filter.mode = RxFilter::kVhtStation;
              for (uint32_t bad : {2u, 8u, 15u, 17u, 4095u, 4097u, ~0u})
                CHECK(!policy.configure(picked, *quiet, inactive, bad, 8, true));
              CHECK(!policy.configure(picked, *quiet, mapped, 1, 8, true));
              CHECK(!policy.configure(picked, *quiet, inactive, 1, 8, false));
              CHECK(!policy.configure(picked, *quiet, inactive, 1, 0, true));
              CHECK(!policy.configure(picked, *rt, inactive, 1, 8, true));
              packet(auth, 74, seq-1u, false, 0x12);
              rt->localWindow = {};
              rt->localWindow.inspect(auth, 74, 107);
              packet(a, kAwdlEthMax, seq, false, 0x10);
              CHECK(rt->enqueueTxEth(a, kAwdlEthMax, 108));
              auto &head = rt->txRing[rt->txHead];
              CHECK(!policy.begin(picked, *rt, mapped, head, 110, 8, true));
              CHECK(policy.configure(picked, *quiet, inactive, cold.limit, 8, true));
              CHECK(!policy.configure(picked, *quiet, inactive, 16, 8, true));
              CHECK(!policy.begin(picked, *rt, mapped, head, 110, 8, false));
              CHECK(!policy.begin(picked, *rt, mapped, head, 110, 0, true));
              CHECK(!policy.begin(picked, *rt, mapped, head, 107, 8, true));
              CHECK(!policy.begin(picked, *rt, replacement, head, 110, 8, true));
              auto wrong = mapped;
              wrong.received.valid2 = 31;
              CHECK(!policy.begin(picked, *rt, wrong, head, 110, 8, true));
              wrong = mapped;
              wrong.mappedMs = 102;
              CHECK(!policy.begin(picked, *rt, wrong, head, 110, 8, true));
              for (unsigned pos : {0u, 6u, 22u, 38u, 54u, 56u, 67u}) {
                head.frame[pos] ^= 1;
                CHECK(!policy.begin(picked, *rt, mapped, head, 110, 8, true));
                head.frame[pos] ^= 1;
              }
              head.retried = true;
              CHECK(!policy.begin(picked, *rt, mapped, head, 110, 8, true));
              head.retried = false;
              ++rt->proto.peer_count;
              CHECK(!policy.begin(picked, *rt, mapped, head, 110, 8, true));
              --rt->proto.peer_count;
              for (unsigned count : {2u, 3u, 4u, 5u, 6u, 7u}) {
                if (cold.limit != 1u && count < 5u) continue;
                const uint32_t v = StreamGroups::kData | (count << 16u) | cold.limit;
                StreamGroups off;
                PairCheck selected;
                CHECK(!off.configure(selected, *quiet, inactive, v, 4, true));
                CHECK(off.configure(selected, *quiet, inactive, v, 8, true));
                CHECK(off.value() == v && off.parts == count && off.limit == cold.limit && off.dataSeries);
                CHECK(!off.begin(selected, *rt, mapped, head, 110, 4, true, 2u));
                CHECK(!off.begin(selected, *rt, mapped, head, 110, 8, true, 0u));
                auto stale = mapped;
                stale.received.valid2 = 31;
                CHECK(!off.begin(selected, *rt, stale, head, 110, 8, true, 2u));
                CHECK(off.begin(selected, *rt, mapped, head, 110, 8, true, 2u));
                CHECK(selected.parts == count && selected.dataSeries && selected.isolated == (count > 5));
                selected.turn(*rt, mapped, 110, true);
                CHECK(selected.learning() && selected.checkContact() && !selected.candidate(*rt, 110));
                CHECK(off.configure(selected, *quiet, inactive, 0, 0, false));
                CHECK(!off.value() && !off.dataSeries && !selected.state && !selected.dataSeries);
              }
              for (unsigned count : {6u, 7u}) {
                const uint32_t v = (count << 16u) | cold.limit;
                StreamGroups large;
                PairCheck selected;
                CHECK(!large.configure(selected, *quiet, inactive, v, 4, true));
                CHECK(large.configure(selected, *quiet, inactive, v, 8, true));
                CHECK(large.value() == v && large.parts == count && large.limit == cold.limit);
                CHECK(!large.begin(selected, *rt, mapped, head, 110, 4, true, 2u));
                for (unsigned cap : {0u, 1u, 3u})
                  CHECK(!large.begin(selected, *rt, mapped, head, 110, 8, true, cap));
                const auto savedCaps = entry.vht_caps;
                auto shorter = mapped;
                entry.vht_caps = shorter.received.advertised = 1;
                CHECK(!large.begin(selected, *rt, shorter, head, 110, 8, true, 2u));
                entry.vht_caps = savedCaps;
                CHECK(large.begin(selected, *rt, mapped, head, 110, 8, true, 2u));
                CHECK(selected.parts == count && selected.depth == cold.depth && selected.isolated);
                selected.turn(*rt, mapped, 110, true);
                CHECK(selected.learning() && selected.checkContact() && !selected.candidate(*rt, 110));
                CHECK(large.configure(selected, *quiet, inactive, 0, 0, false));
                CHECK(!large.value() && large.parts == 5u && !selected.state);
              }
              for (unsigned bound : {0u, 1u, 16u, 4096u}) {
                StreamGroups paced;
                PairCheck q;
                const uint32_t v = StreamGroups::kPaced | (5u << 16u) | bound;
                CHECK(!paced.configure(q, *quiet, inactive, v, 4, true));
                CHECK(!paced.configure(q, *quiet, inactive, v, 8, false));
                CHECK(paced.configure(q, *quiet, inactive, v, 8, true));
                CHECK(paced.value() == v && paced.paced && paced.limit == bound);
                CHECK(!paced.configure(q, *quiet, inactive, 1, 8, true));
                CHECK(paced.begin(q, *rt, mapped, head, 110, 8, true, 2) == !!bound);
                CHECK(q.learning() == !!bound && !q.attempts);
                auto test = std::make_unique<AwdlHwRuntime>(*rt);
                auto &r = test->roc;
                r.txInFlightCount = 1;
                auto wait = [&] { return paced.defer(*test, mapped, 110000); };
                auto &s = test->txRing[test->txHead];
                CHECK(wait() && r.opens.bulk.serial == 1);
                s.retried = 1;
                CHECK(wait());
                s.retried = 0;
                s.len = 74;
                CHECK(!wait());
                s.len = kAwdlEthMax;
                for (unsigned pos : {0u,6u,22u,38u,67u}) {
                  s.frame[pos] ^= 1;
                  CHECK(!wait());
                  s.frame[pos] ^= 1;
                }
                test->proto.peer_count = 2;
                CHECK(!wait());
                test->proto.peer_count = 1;
                r.offchanPauseUntilUs = 110001;
                CHECK(!wait());
                r.offchanPauseUntilUs = 110000;
                r.txInFlightCount = 0;
                CHECK(!wait());
                r.opens.bulk.result(r.opens.tick(109),3,0,false,false,false);
                CHECK(wait() && r.opens.bulk.holds == 1);
                r.opens.bulk.proof(r.opens.tick(110),r.scanSeq,r.dwellEndMs);
                CHECK(!wait());
                CHECK(paced.configure(q, *quiet, inactive, 0, 0, false));
                CHECK(!paced.paced && !paced.value() && !q.state && !wait());
              }
              if (id == 3) for (unsigned bound : {32u, 256u, 4096u}) {
                StreamGroups batches;
                PairCheck q;
                const uint32_t v = StreamGroups::kBatches | (5u << 16u) | bound;
                CHECK(!batches.configure(q,*quiet,inactive,v,4,true));
                CHECK(batches.configure(q,*quiet,inactive,v,8,true) && batches.value() == v);
                CHECK(!batches.begin(q,*rt,mapped,head,110,4,true,2));
                CHECK(!batches.begin(q,*rt,mapped,head,110,8,true,0));
                CHECK(batches.begin(q,*rt,mapped,head,110,8,true,2));
                CHECK(q.batches.valid(bound) && q.learning() && !q.batches.proved);
                const unsigned blocks = bound == 4096 ? 8 : 2;
                CHECK(q.batches.maximum() == blocks && !q.batches.first);
                auto test = std::make_unique<AwdlHwRuntime>(*rt);
                uint32_t next = seq;
                constexpr unsigned piece = kAwdlEthMax - 74;
                unsigned time = 111;
                auto enqueue = [&] {
                  packet(a,kAwdlEthMax,next,false,0x10);
                  CHECK(test->enqueueTxEth(a,kAwdlEthMax,time));
                };
                for (unsigned block = 0; block < blocks; ++block) {
                  auto &s = test->txRing[test->txHead];
                  if (block) {
                    auto again = [&](PairCheck &p) { return batches.begin(p,*test,mapped,s,time,8,true,2); };
                    CHECK(!again(q) && q.state == PairCheck::Delivered);
                    enqueue();
                    CHECK(!batches.begin(q,*test,mapped,s,time,8,false,2));
                    CHECK(!batches.begin(q,*test,mapped,s,time+150,8,true,2));
                    for (auto pos : {54u,56u,58u,62u}) {
                      s.frame[pos] ^= 1;
                      CHECK(!again(q));
                      s.frame[pos] ^= 1;
                    }
                    for (unsigned i = 0; i < 14; ++i) {
                      auto bad = q;
                      switch (i) {
                      case 0: ++bad.flow.mapping; break;
                      case 1: ++bad.flow.activation; break;
                      case 2: ++bad.used; break;
                      case 3: ++bad.failed; break;
                      case 4: ++bad.recovery.cycles; break;
                      case 5: ++bad.feedback.deadlines; break;
                      case 6: --bad.completed; break;
                      case 7: --bad.confirmed; break;
                      case 8: --bad.delivered; break;
                      case 9: bad.radio.invalid = true; break;
                      case 10: bad.blocked = true; break;
                      case 11: bad.deadline = time; break;
                      case 12: ++bad.batches.first; break;
                      case 13: --bad.batches.proved; break;
                      }
                      CHECK(!again(bad) && bad.state == PairCheck::Delivered);
                    }
                    CHECK(again(q) && q.state == PairCheck::Armed && q.learning());
                    CHECK(!q.contact.last && !q.contact.n && !q.flow.ready() && !q.flow.ordinary);
                    CHECK(q.recovery.baseline == q.delivered && !q.candidate(*test,time));
                    auto interrupted = q;
                    ++test->roc.dataFailed;
                    interrupted.learn(*test,s,time);
                    CHECK(interrupted.state == PairCheck::Cancelled && !interrupted.flow.ordinary);
                    --test->roc.dataFailed;
                  }
                  CHECK(q.limit == (block+1)*bound && q.batches.first == block*bound && q.batches.proved == block);
                  for (unsigned j = 0; j < 32; ++j) {
                    if (j) enqueue();
                    auto &h = test->txRing[test->txHead];
                    CHECK(!q.flow.ready());
                    q.learn(*test,h,time);
                    q.noteOrdinary(*test,h,time);
                    CHECK(q.contact.n == j+1 && q.flow.ordinary == j+1 && q.end == next+piece);
                    test->removeTxAt(0);
                    next += piece;
                    if (j%8 == 7u) {
                      feedback(next);
                      q.observe(*test,ack,74,time);
                      ++time;
                    }
                  }
                  CHECK(q.flow.ready() && q.contact.current(test->roc,time) && q.learning());
                  // Compress simulated clock time, but post, confirm and
                  // retire every frame, even at the maximum batch count.
                  for (unsigned j = 0; j < bound; ++j) {
                    for (unsigned k = 0; k < 5; ++k) { enqueue(); next += piece; }
                    CHECK(q.prepare(*test,mapped,time,page,cap,q.posted,2) == AwdlTxPair::kVhtLimit);
                    const auto sent = time*1000u + 3u*(j%256);
                    q.submit(1,0x181,time,sent);
                    CHECK(q.batches.proved == block+1 && !q.learning() && (j || !q.canAppend()));
                    event.descId = 0x181;
                    event.seen = true;
                    event.status = 0;
                    q.complete(event,false,false,sent+2);
                    feedback(next);
                    q.observe(*test,ack,74,time);
                    q.turn(*test,mapped,time,true);
                    if ((j%256) == 255 || j+1 == bound) ++time;
                    CHECK(!q.used && !test->txCount);
                  }
                  CHECK(q.batches.valid(q.limit) && q.radio.samples == q.limit && q.radio.busyUs == 2*q.limit);
                  CHECK(q.payloadBytes == piece*5*q.limit && !q.radio.invalid && !q.pauses.invalid);
                  CHECK(q.state == PairCheck::Delivered && q.batches.proved == block+1);
                  CHECK(q.completed == q.limit && q.confirmed == q.limit && q.delivered == q.limit);
                }
                enqueue();
                CHECK(!batches.begin(q,*test,mapped,test->txRing[test->txHead],time,8,true,2));
                CHECK(q.batches.count == blocks && q.batches.valid(bound*blocks));
                CHECK(batches.configure(q,*quiet,inactive,0,0,false));
                CHECK(!batches.value() && !q.batches.count && !q.batches.size && !q.state);
              }
              if (id == 3) for (unsigned count : {5u, 6u, 7u}) for (unsigned size : {17u, 32u, 4096u}) {
                const bool mix = count == 5;
                const unsigned cap = !mix || size == 4096u ? size : size == 17u ? 3u : 16u;
                const uint32_t value = (mix ? StreamGroups::kMix : StreamGroups::kStep) | (count << 16u) | cap;
                StreamGroups rule;
                PairCheck stepped;
                CHECK(!rule.configure(stepped, *quiet, inactive, value, 4, true));
                CHECK(rule.configure(stepped, *quiet, inactive, value, 8, true));
                CHECK(rule.value() == value && rule.staged == !mix && rule.mixed == mix && rule.parts == count);
                CHECK(!rule.begin(stepped, *rt, mapped, head, 110, 4, true, 2));
                CHECK(!rule.begin(stepped, *rt, mapped, head, 110, 8, true, mix ? 0 : 1));
                CHECK(rule.begin(stepped, *rt, mapped, head, 110, 8, true, 2));
                CHECK(stepped.parts == 5 && !stepped.isolated && stepped.step.target == (mix ? 0 : count));
                CHECK(stepped.mix.enabled == mix && !stepped.dataSeries && !stepped.nextDataCommand());
                CHECK(stepped.learning() && stepped.limit == cap && !stepped.step.posted);
                auto test = std::make_unique<AwdlHwRuntime>(*rt);
                auto pages = std::make_unique<uint8_t[]>(MsduPages::kBytes);
                constexpr unsigned piece = kAwdlEthMax - 74u;
                uint32_t next = seq;
                for (unsigned j = 0; j < 32; ++j) {
                  const uint64_t tm = 110+j;
                  if (j) {
                    packet(a, kAwdlEthMax, next, false, 0x10);
                    CHECK(test->enqueueTxEth(a, kAwdlEthMax, tm));
                  }
                  auto &h = test->txRing[test->txHead];
                  stepped.learn(*test, h, tm);
                  stepped.noteOrdinary(*test, h, tm);
                  test->removeTxAt(0);
                  next += piece;
                  if (j%8 == 7u) {
                    feedback(next);
                    stepped.observe(*test, ack, 74, tm);
                  }
                }
                CHECK(stepped.flow.ready() && stepped.contact.current(test->roc, 142));
                const unsigned segments = 16*5 + 16*count;
                for (unsigned j = 0; j < segments; ++j) {
                  packet(a, kAwdlEthMax, next+j*piece, false, 0x10);
                  CHECK(test->enqueueTxEth(a, kAwdlEthMax, 142));
                }
                unsigned tm = 143;
                auto send = [&] {
                  const unsigned index = stepped.posted;
                  const unsigned stride = stepped.isolated ? AwdlTxPair::kIsolatedBytes : MsduPages::kStride;
                  auto *dst = pages.get() + stride*stepped.page();
                  const auto id = kTxDescBase+index;
                  CHECK(stepped.prepare(*test, mapped, tm, dst, stride, 65530u-index, 2) ==
                        AwdlTxPair::limit(stepped.parts));
                  const bool data = mix && index >= 2 && !(index % 2);
                  CHECK(stepped.nextDataCommand() == data);
                  stepped.submit(1,id,tm,tm*1000u);
                  CHECK(stepped.at(stepped.used-1).dataCommand == data);
                  next += piece*stepped.parts;
                  CHECK(stepped.intact(*test) && stepped.posted == index+1);
                };
                auto complete = [&](PairCheck &q, unsigned index, unsigned status = 0) {
                  MgmtTxComplete c;
                  c.seen = true;
                  c.descId = kTxDescBase+index;
                  c.status = status;
                  const bool data = mix && index >= 2 && !(index % 2);
                  const auto before = q.completed + q.failed;
                  q.complete(c, !data, false, tm*1000u+400u);
                  CHECK(q.completed + q.failed == before);
                  q.complete(c, data, false, tm*1000u+500u);
                  q.complete(c, data, false, tm*1000u+510u);
                  CHECK(q.completed + q.failed == before+1);
                };
                auto confirm = [&] {
                  feedback(next);
                  stepped.observe(*test, ack, 74, tm+1);
                  while (stepped.completed < stepped.posted) complete(stepped, stepped.completed);
                  stepped.turn(*test, mapped, tm+1, true);
                  CHECK(!stepped.used && stepped.delivered == stepped.posted);
                  tm += 2;
                };
                if (mix) {
                  auto invalid = stepped;
                  invalid.dataSeries = true;
                  CHECK(!invalid.candidate(*test, tm));
                  invalid = stepped;
                  invalid.step.target = 6;
                  CHECK(!invalid.candidate(*test, tm));
                  send();
                  CHECK(!stepped.canAppend());
                  confirm();
                  send();
                  CHECK(stepped.canAppend());
                  send();
                  CHECK(!stepped.canAppend() && stepped.mix.data == 1 && stepped.mix.overlap == 1);
                  auto lost = stepped;
                  complete(lost,2,3);
                  CHECK(lost.state == PairCheck::Refused && lost.mix.fail == 1 && !lost.mix.ok);
                  CHECK(lost.intact(*test) && lost.arm(*test,mapped,0,tm) && lost.blocked);
                  complete(stepped,2);
                  CHECK(stepped.mix.reordered == 1 && !stepped.at(0).radio && stepped.at(1).radio);
                  feedback(next);
                  stepped.observe(*test, ack, 74, tm+1);
                  stepped.turn(*test,mapped,tm+1,true);
                  CHECK(stepped.used == 2 && stepped.intact(*test) && !stepped.mix.delivered);
                  complete(stepped,1);
                  stepped.turn(*test,mapped,tm+1,true);
                  CHECK(!stepped.used && stepped.delivered == 3 && stepped.mix.delivered == 1);
                  tm += 2;
                  const unsigned end = cap == 4096 ? 32 : cap;
                  while (stepped.posted < end) {
                    send();
                    if (!stepped.canAppend() || stepped.posted == end) confirm();
                  }
                  CHECK(stepped.state == (cap == 4096 ? PairCheck::Armed : PairCheck::Delivered));
                  CHECK(stepped.mix.data == (end-1)/2 && stepped.mix.ok == stepped.mix.data);
                  CHECK(!stepped.mix.fail && stepped.mix.delivered == stepped.mix.ok);
                  CHECK(stepped.mix.reordered == 1 && stepped.payloadBytes == piece*5*end);
                  CHECK(rule.configure(stepped,*quiet,inactive,0,0,false));
                  CHECK(!rule.value() && !rule.mixed && !stepped.mix.enabled && !stepped.mix.data);
                  continue;
                }
                for (unsigned index = 0; index < 16; ++index) {
                  CHECK(stepped.parts == 5 && !stepped.isolated && !stepped.step.advanced);
                  send();
                  if (index == 15) {
                    CHECK(!stepped.canAppend() && !stepped.candidate(*test,tm));
                    auto missed = stepped;
                    complete(missed,index,3);
                    CHECK(missed.state == PairCheck::Refused && !missed.step.advanced && missed.intact(*test));
                  }
                  if (!stepped.canAppend()) confirm();
                }
                CHECK(stepped.state == PairCheck::Armed && stepped.step.advanced && stepped.isolated);
                CHECK(stepped.parts == count && stepped.delivered == 16 && !stepped.step.posted);
                CHECK(stepped.payloadBytes == 80*piece && test->txCount == 16*count);
                send();
                CHECK(!stepped.canAppend() && !stepped.step.delivered && stepped.step.posted == 1);
                if (cap > 17) {
                  for (unsigned status : {0u,3u}) {
                    auto missing = stepped;
                    complete(missing,16,status);
                    missing.turn(*test, mapped, tm + (status ? 1 : 150), true);
                    CHECK(missing.state == PairCheck::Armed && !missing.used && missing.recovery.pending());
                    CHECK(missing.parts == 5 && !missing.isolated && missing.step.reverted);
                    CHECK(missing.recovery.groups == 1 && !missing.step.delivered);
                    CHECK(test->txCount == 16*count && !missing.candidate(*test,tm+151));
                    auto back = std::make_unique<AwdlHwRuntime>(*test);
                    const uint32_t now = tm + (status ? 2 : 151);
                    for (unsigned j = 0; j < count + 4; ++j) {
                      auto &normal = back->txRing[back->txHead];
                      const auto end = ackWord(normal.frame+58)+piece;
                      missing.noteOrdinary(*back,normal,now);
                      missing.ordinary(*back,normal);
                      back->removeTxAt(0);
                      feedback(end);
                      missing.observe(*back,ack,74,now);
                      CHECK(missing.recovery.pending() == (j+1 < count+4));
                    }
                    CHECK(missing.contact.current(back->roc,now));
                    CHECK(!missing.recovery.pending() && missing.recovery.ordinary());
                    CHECK(missing.prepare(*back,mapped,now,pages.get(),MsduPages::kStride,15,2) ==
                          AwdlTxPair::kVhtLimit);
                    missing.submit(1,kTxDescBase+17,now,now*1000u);
                    CHECK(missing.state == PairCheck::Waiting && !missing.canAppend());
                    CHECK(missing.step.posted == 1 && missing.recovery.resumed == 1);
                    MgmtTxComplete resumed;
                    resumed.seen = true;
                    resumed.descId = kTxDescBase+17;
                    resumed.status = 0;
                    missing.complete(resumed,false,false,now*1000u+500u);
                    feedback(missing.end);
                    missing.observe(*back,ack,74,now+1u);
                    missing.turn(*back,mapped,now+1u,true);
                    CHECK(missing.parts == 5 && !missing.isolated && missing.step.reverted);
                    CHECK(missing.delivered == 17 && !missing.step.delivered && !missing.used);
                  }
                  auto inFlight = stepped;
                  inFlight.turn(*test,mapped,tm+150,true);
                  CHECK(inFlight.state == PairCheck::Expired && inFlight.isolated && !inFlight.step.reverted);
                  CHECK(inFlight.arm(*test,mapped,0,tm+151) && inFlight.blocked);
                }
                confirm();
                if (cap > 17) {
                  for (unsigned j = 1; j < 16; ++j) {
                    send();
                    if (j==1) CHECK(stepped.canAppend());
                    if (!stepped.canAppend() || j==15) confirm();
                  }
                  CHECK(stepped.step.delivered == 16 && !test->txCount);
                }
                CHECK(stepped.state == (cap == 4096 ? PairCheck::Armed : PairCheck::Delivered));
                CHECK(stepped.step.delivered == stepped.step.posted && !stepped.step.reverted);
                CHECK(stepped.step.payload == stepped.step.delivered*piece*count);
                CHECK(stepped.payloadBytes == 80*piece + stepped.step.payload);
                CHECK(rule.configure(stepped,*quiet,inactive,0,0,false));
                CHECK(!rule.value() && !rule.staged && !stepped.step.target);
              }
              CHECK(policy.begin(picked, *rt, mapped, head, 110, 8, true));
              CHECK(picked.learning() && !picked.attempts && picked.flow.activation == rt->roc.opens.session);
              CHECK(!picked.flow.ordinary && !picked.port && picked.parts == 5u && picked.depth == cold.depth);
              picked.learn(*rt, head, 110);
              CHECK(picked.flow.ordinary == 1 && picked.port == port && picked.remote == remote);
              CHECK(!picked.candidate(*rt, 110) && !policy.begin(picked, *rt, mapped, head, 110, 8, true));
              rt->removeTxAt(0);
              picked.turn(*rt, mapped, 111, false);
              CHECK(picked.state == PairCheck::Cancelled);
              auto failed = picked;
              failed.state = PairCheck::Refused;
              policy.beforeEnable(failed, *quiet, inactive);
              CHECK(failed.state == PairCheck::Refused);
              policy.beforeEnable(picked, *rt, inactive);
              CHECK(picked.state == PairCheck::Cancelled);
              policy.beforeEnable(picked, *quiet, inactive);
              CHECK(picked.state == PairCheck::Off && !picked.flow.mapping && policy.limit == cold.limit);
              auto unresolved = failed;
              unresolved.attempts = unresolved.posted = 1;
              unresolved.state = PairCheck::Waiting;
              CHECK(!policy.configure(unresolved, *quiet, inactive, 0, 8, true));
              unresolved.state = PairCheck::Cancelled;
              policy.beforeEnable(unresolved, *quiet, inactive);
              CHECK(unresolved.posted == 1);
              CHECK(policy.configure(unresolved, *quiet, inactive, 0, 8, false));
              CHECK(!policy.limit && unresolved.blocked);
              CHECK(!policy.configure(unresolved, *quiet, inactive, 1, 8, true));
            }
            ++mapped.mappedMs;
            cold.turn(*rt, mapped, 110, true);
            CHECK(cold.state == PairCheck::Cancelled);
            CHECK(cold.arm(*rt, inactive, 0, 111, 12, 8));
            CHECK(!cold.flow.activation && !cold.contact.last && cold.state == PairCheck::Off);
          }
          ++rt->roc.opens.syn.count;
          CHECK(!cold.arm(*rt, inactive, selector(1), 105, 12, 8));
          --rt->roc.opens.syn.count;
          rt->filter = originalFilter;
          rt->proto.enabled = originalEnabled;
          rx = originalRx;
        }
        CHECK(!chosen.arm(*rt, current, selector(1), 105, 11, 0));
        CHECK(!chosen.arm(*rt, current, selector(1), 105, 12, 8));
        CHECK(!chosen.arm(*rt, current, selector(3), 105, 11, 8));
        CHECK(!chosen.arm(*rt, current, selector(2) ^ 1u, 105, 11, 8));
        for (unsigned length : {1u,2u}) {
          CHECK(chosen.arm(*rt, current, selector(length), 105, 11, 4));
          CHECK(!chosen.port && !chosen.remote && chosen.checkContact() && chosen.learning());
          CHECK(chosen.recovery.enabled && chosen.recovery.guard && chosen.depth == 4);
          CHECK(chosen.limit == (length == 1 ? 16u : 4096u) && chosen.deadline == 45105);
          // Each case starts a fresh SYN and an independent clock.
          rt->localWindow = {};
          packet(auth, 74, seq-1u, false, 0x12);
          rt->localWindow.inspect(auth, 74, 105);
          here = seq;
          auto ordinary = [&](unsigned t) {
            packet(a, kAwdlEthMax, here, false, 0x10);
            CHECK(rt->enqueueTxEth(a, kAwdlEthMax, t));
            auto &s = rt->txRing[rt->txHead];
            chosen.learn(*rt, s, t);
            chosen.noteOrdinary(*rt, s, t);
            CHECK(chosen.port == port && chosen.remote == remote);
            rt->removeTxAt(0);
            here += kAwdlEthMax - 74u;
          };
          for (unsigned i = 0; i < 32; ++i) {
            ordinary(106+i);
            if ((i & 7u) == 7u) {
              feedback(here);
              chosen.observe(*rt, ack, 74, 106+i);
              chosen.observe(*rt, ack, 74, 106+i);
            }
          }
          CHECK(chosen.flow.ready() && chosen.contact.normalProofs == 4);
          CHECK(chosen.contact.current(rt->roc, 148) && !chosen.contact.current(rt->roc, 149));
          ++rt->roc.scanSeq;
          CHECK(!chosen.contact.current(rt->roc, 138));
          --rt->roc.scanSeq;
          auto five = [&](unsigned t) {
            for (unsigned i = 0; i < 5; ++i) {
              packet(a, kAwdlEthMax, here, false, 0x10);
              CHECK(rt->enqueueTxEth(a, kAwdlEthMax, t));
              here += kAwdlEthMax - 74u;
            }
          };
          five(138);
          CHECK(chosen.candidate(*rt, 139));
          ++rt->roc.dwellEndMs;
          CHECK(!chosen.candidate(*rt, 139));
          --rt->roc.dwellEndMs;
          ++rt->roc.dataFailed;
          CHECK(!chosen.candidate(*rt, 139));
          --rt->roc.dataFailed;
          CHECK(chosen.prepare(*rt, current, 139, page, cap, 80, 2) == AwdlTxPair::kVhtLimit);
          chosen.submit(1, 0x182, 139, 139000);
          CHECK(!chosen.contact.n && !chosen.canAppend());
          event.descId = 0x182;
          chosen.complete(event, false, false, 140500);
          {
            auto gap = chosen;
            const auto head = gap.at(0).sequence;
            for (const uint32_t position : {head-1412u, head, head+1u, here+1u}) {
              feedback(position);
              gap.observe(*rt, ack, 74, 141);
            }
            CHECK(!gap.confirmed && gap.intact(*rt));
            CHECK(gap.feedback.current.before == 1 && gap.feedback.current.head == 1);
            CHECK(gap.feedback.current.inside == 1 && gap.feedback.current.beyond == 1);
            feedback(head-1u);
            ack[70] ^= 1;
            gap.observe(*rt, ack, 74, 142);
            CHECK(gap.feedback.current.missing == 1412);
            gap.until = 143;
            gap.turn(*rt, current, 143, true);
            CHECK(gap.state == PairCheck::Expired && gap.intact(*rt));
            CHECK(gap.feedback.deadlines == 1 && gap.feedback.outstanding == 1);
            CHECK(!gap.feedback.pendingRadio && gap.feedback.last.missing == 1412);
          }
          feedback(here);
          auto delayed = chosen;
          delayed.observe(*rt, ack, 74, 151);
          CHECK(delayed.confirmed && !delayed.contact.renewals);
          auto different = chosen;
          ++rt->roc.scanSeq;
          different.observe(*rt, ack, 74, 141);
          CHECK(different.confirmed && !different.contact.renewals && !different.contact.current(rt->roc, 141));
          --rt->roc.scanSeq;
          chosen.observe(*rt, ack, 74, 141);
          chosen.turn(*rt, current, 141, true);
          CHECK(chosen.delivered == 1 && chosen.contact.renewals == 1 && !rt->txCount);
          CHECK(chosen.contact.current(rt->roc, 152));
          ++rt->roc.dwellEndMs;
          CHECK(!chosen.contact.current(rt->roc, 152));
          chosen.measure(*rt, 152000, 5200, false, true, false);
          CHECK(chosen.pauses.why == PairCheck::Pauses::NoQueue);
          CHECK(chosen.pauses.snapshots == 1);
          {
            unsigned slots = 0;
            for (auto amount : chosen.pauses.plan) slots += amount;
            CHECK(slots == NW_AWDL_CHANSEQ_LEN);
          }
          ordinary(153);
          feedback(here);
          chosen.observe(*rt, ack, 74, 154);
          CHECK(!chosen.contact.current(rt->roc, 154));
          ordinary(155);
          feedback(here);
          ack[70] ^= 1;
          chosen.observe(*rt, ack, 74, 156);
          CHECK(!chosen.contact.current(rt->roc, 156));
          ack[70] ^= 1;
          auto changed = chosen;
          ++rt->roc.dwellEndMs;
          changed.observe(*rt, ack, 74, 156);
          CHECK(!changed.contact.current(rt->roc, 156));
          --rt->roc.dwellEndMs;
          chosen.observe(*rt, ack, 74, 156);
          CHECK(chosen.contact.current(rt->roc, 156) && chosen.contact.normalProofs == 5);
          five(157);
          chosen.measure(*rt, 157000, 5200, true, false, false);
          CHECK(chosen.pauses.why == PairCheck::Pauses::PeerAway);
          CHECK(chosen.candidate(*rt, 158));
          CHECK(chosen.prepare(*rt, current, 158, page, cap, 81, 2) == AwdlTxPair::kVhtLimit);
          chosen.submit(1, 0x183, 158, 158000);
          event.descId = 0x183;
          chosen.complete(event, false, false, 159500);
          CHECK(!chosen.pauses.invalid && chosen.pauses.posts[1] == 1);
          CHECK(chosen.pauses.total[0] == 11500 && chosen.pauses.total[1] == 5000 &&
                chosen.pauses.total[2] == 1000 && chosen.radio.gapsUs == 17500);
          feedback(here);
          chosen.observe(*rt, ack, 74, 160);
          chosen.turn(*rt, current, 160, true);
          CHECK(chosen.delivered == 2 && !rt->txCount && chosen.contact.renewals == 2);
          CHECK(chosen.arm(*rt, current, 0, 161, 11, 4));
          CHECK(!chosen.contact.last && !chosen.pauses.posts[1]);
        }
        rt->roc = savedRoc;
      }
      for (unsigned i = 0; i < 9; ++i) {
        auto saved = rx;
        switch (i) {
          case 0: rx.hasVht = false; break;
          case 1: --rx.vht; break;
          case 2: --rx.vhtRx; break;
          case 3: --rx.types[3]; break;
          case 4: rx.lastRate ^= 1u << 8; break;
          case 5: rx.lastRate |= 1u << 18; break;
          case 6: rx.lastRate ^= 1u << 25; break;
          case 7: --p.report.matches; break;
          default: ++rt->proto.peer_count; break;
        }
        CHECK(!sample.arm(*rt, p, selector(index), 105, 3));
        rx = saved;
        p.report.matches = 32;
        rt->proto.peer_count = 1;
      }
      CHECK(!sample.arm(*rt, p, selector(index), 105, 4));
      for (unsigned val : {0u, 4096u, 8192u, 12288u, 12289u, 32767u, 32768u, 65535u})
        CHECK(!sample.arm(*rt, p, selector(val), 105, 3));
      for (unsigned n : {0u, 1u, 8u, 9u, ~0u}) {
        CHECK(!AwdlTxPair::limit(n) && !AwdlTxPair::valid(page, 3088, n));
        CHECK(!AwdlTxPair::pairBus(base, kAwdlTxDmaBytes, 0, n));
      }
      for (unsigned val : {0u, 4096u, 8192u, 8193u, 12289u, 16385u, 32767u})
        CHECK(!sample.arm(*rt, p, selector(val), 105, 8, 8));
      for (unsigned kind : {3u, 4u, 5u, 6u, 7u})
        CHECK(!sample.arm(*rt, p, selector(12288u | index), 105, kind, 8));
      for (unsigned n : {3u, 4u, 5u, 6u, 7u}) {
        const bool isolated = n > AwdlTxPair::kWindowParts;
        const unsigned validCap = isolated ? 2u : 1u;
        const uint32_t capacity = isolated ? AwdlTxPair::kIsolatedBytes : cap;
        const uint64_t normal = AwdlTxPair::pairBus(base, kAwdlTxDmaBytes, 0, n);
        const uint64_t bus = isolated ? base + 0x10000u : normal;
        if (isolated) CHECK(!normal);
        else CHECK(bus == base + kAwdlPairDmaOff && bus + cap <= base + kAwdlTxDmaBytes);
        auto isolatedMemory = std::make_unique<uint8_t[]>(capacity + 32u);
        auto *dest = isolated ? isolatedMemory.get() + 16u : page;
        const auto choice = selector(((n-(isolated ? 6u : 3u)) << 12u) | index);
        if (isolated) {
          CHECK(!sample.arm(*rt, p, choice, 105, 8));
          for (unsigned code : {0u, 1u, 3u}) {
            entry.vht_caps = rx.vht = code;
            CHECK(!sample.arm(*rt, p, choice, 105, 8, 8));
          }
          entry.vht_caps = rx.vht = 2u;
        }
        CHECK(!AwdlTxPair::pairBus(base, kAwdlTxDmaBytes, 1, n));
        CHECK(!AwdlTxPair::pairBus(base, kAwdlTxDmaBytes, 2, n));
        CHECK(AwdlTxPair::limit(n) == 3088 + (n - 2u) * 1532u);
        for (unsigned step : {0u, 1u, 2u, 3u, 780u}) {
          CHECK(sample.arm(*rt, p, choice, 105, isolated ? 8u : 3u, 8u));
          CHECK(sample.isolated == isolated && !sample.recovery.enabled && !sample.multiWindow);
          CHECK(sample.recovery.guard == isolated);
          CHECK(sample.port == local && sample.parts == n && sample.page() == 0 && sample.extended);
          CHECK(sample.limit == 1 && sample.depth == 1 && !sample.canAppend());
          rt->txHead = rt->txTail = kAwdlTxRingSlots - 2u;
          rt->localWindow = {};
          segment(auth, 74, seq-1u, false, 0x12);
          rt->localWindow.inspect(auth, 74, 105);
          uint32_t next = seq;
          uint32_t expected = 26;
          for (unsigned i = 0; i < n; ++i) {
            CHECK(!sample.candidate(*rt, 106));
            const unsigned size = kAwdlEthMax - (i & 1 ? step : step / 2);
            segment(a, size, next, false, i + 1u == n ? 0x18 : 0x10);
            CHECK(rt->enqueueTxEth(a, size, 106));
            next += size - 74u;
            expected += i + 1u < n ? (size + 19u) & ~3u : size + 16u;
          }
          CHECK(sample.candidate(*rt, 106));
          auto slot = [&](unsigned i) -> AwdlEthSlot& { return rt->txRing[(rt->txHead+i) % kAwdlTxRingSlots]; };
          rt->txCopiedSlot = rt->txHead;
          rt->txCopiedCount = n;
          for (unsigned i = 0; i < n + 1; ++i)
            CHECK(rt->copying((rt->txHead + i) % kAwdlTxRingSlots) == (i < n));
          CHECK(!sample.candidate(*rt, 106));
          rt->txCopiedSlot = kAwdlTxRingSlots;
          rt->txCopiedCount = 1;
          for (unsigned i = 0; i < n; ++i) {
            auto &s = slot(i);
            s.retried = true; CHECK(!sample.candidate(*rt, 106)); s.retried = false;
            for (unsigned k : {0u, 6u, 18u, 22u, 38u, 54u, 56u, 61u, 65u, 67u}) {
              s.frame[k] ^= 1; CHECK(!sample.candidate(*rt, 106)); s.frame[k] ^= 1;
            }
          }
          std::memset(pageMem.get(), 0x5a, kAwdlTxDmaBytes);
          std::memset(isolatedMemory.get(), 0x5a, capacity+32u);
          if (isolated) {
            CHECK(!sample.prepare(*rt, p, 106, dest, cap, 4094, 2));
            CHECK(!sample.prepare(*rt, p, 106, dest, capacity - 1u, 4094, 2));
            CHECK(!sample.prepare(*rt, p, 106, dest, capacity, 4094, 1));
            CHECK(!sample.prepare(*rt, p, 106, dest, capacity, 4094, 3));
          }
          CHECK(!sample.prepare(*rt, p, 106, dest, expected - 1u, 4094, 1));
          CHECK(!sample.prepare(*rt, p, 106, dest, capacity, 4094, 0));
          CHECK(!sample.prepare(*rt, p, 106, dest, capacity, 65536, validCap));
          CHECK(dest[0] == 0x5a && !sample.attempts);
          CHECK(sample.prepare(*rt, p, 106, dest, capacity, 4094, validCap) == expected);
          CHECK(sample.intact(*rt) && sample.end == next && sample.sequence == seq);
          CHECK(AwdlTxPair::valid(dest, expected, n) && !AwdlTxPair::valid(dest, expected));
          for (unsigned k = 0; k < expected; ++k) CHECK(!AwdlTxPair::valid(dest, k, n));
          CHECK(!AwdlTxPair::valid(dest, expected+1u, n));
          for (unsigned k = 0; k < kAwdlPairDmaOff; ++k) CHECK(pageMem[k] == 0x5a);
          if (isolated) {
            for (unsigned k = 0; k < 16u; ++k) CHECK(isolatedMemory[k] == 0x5a);
            for (unsigned k = expected; k < capacity + 16u; ++k) CHECK(dest[k] == 0x5a);
            for (unsigned k = 0; k < kAwdlTxDmaBytes; ++k) CHECK(pageMem[k] == 0x5a);
          } else {
            for (unsigned k = expected; k < kAwdlPairDmaBytes * kAwdlPairPages; ++k) CHECK(dest[k] == 0x5a);
          }
          unsigned off = 26u;
          for (unsigned i = 0; i < n; ++i) {
            auto &s = slot(i);
            CHECK(getLe16(dest + off + 24u) == 4094u + i);
            CHECK(!std::memcmp(dest + off + 28u, s.frame + 12u, s.len - 12u));
            for (unsigned k : {0u, 6u, 13u, 22u, 24u, 26u, 28u, 35u, 36u}) {
              dest[off + k] ^= 1; CHECK(!AwdlTxPair::valid(dest, expected, n)); dest[off + k] ^= 1;
            }
            off += s.len + 16u;
            if (i + 1u < n) while ((off - 26u) & 3u) {
              CHECK(!dest[off]);
              ++dest[off]; CHECK(!AwdlTxPair::valid(dest, expected, n)); dest[off++] = 0;
            }
          }
          CHECK(off == expected);
          WmiWriter w;
          uint8_t out[160] = {};
          auto emit = [&](uint64_t addr, unsigned count) {
            return buildAwdlOffchanData(w, out, sizeof out, 3, 0x181, 5745, addr, dest,
                                        expected, true, 2, 2, 18, true, count, isolated);
          };
          CHECK(!emit(bus, n-1) && !emit(bus+1, n) && !emit(~uint64_t(4095), n));
          if (isolated) {
            CHECK(!emit(bus + 4096u, n) && !emit(bus + 8192u, n) && !emit(~uint64_t(16383), n));
            CHECK(!buildAwdlOffchanData(w, out, sizeof out, 3, 0x181, 5745, bus, dest,
                                        expected, true, 2, 2, 18, true, n));
          }
          CHECK(emit(bus, n) == 128 && wmiGet(out, 7) == expected && wmiGet(out, 8) == 64);
          auto data = [&](bool management, bool selected, unsigned rate, uint64_t addr) {
            return buildAwdlOffchanData(w, out, sizeof out, rate, 0x181, 5745, addr, dest, expected,
                                        management, 2, 2, 18, true, n, isolated, selected);
          };
          CHECK(!data(true, true, 3, bus) && !data(false, false, 3, bus));
          CHECK(!data(false, true, 2, bus) && !data(false, true, 3, bus + 1));
          CHECK(data(false, true, 3, bus) == 120 && wmiGet(out, 0) == kWmiCmdOffchanDataTxSend);
          CHECK(wmiGet(out, 7) == expected && wmiGet(out, 8) == 64 && !std::memcmp(out + 44, dest, 64));
          sample.submit(1, 0x181, 107);
          CHECK(!sample.canAppend() && !sample.arm(*rt, p, 0, 108));
          CHECK(rt->enqueueTxEth(auth, 74, 108));
          for (unsigned i = 0; i < n; ++i) {
            auto &s = slot(i);
            s.frame[65] ^= 1; CHECK(!sample.intact(*rt)); s.frame[65] ^= 1;
            auto wrong = sample;
            --wrong.at(0).lengths[i]; CHECK(!wrong.intact(*rt));
            segment(ack, 74, ackWord(s.frame + 58), true, 0x10);
            sample.observe(*rt, ack, 74, 108);
            CHECK(!sample.confirmed && sample.intact(*rt));
          }
          auto missing = sample;
          missing.turn(*rt, p, 257, true);
          CHECK(missing.state == PairCheck::Expired && missing.intact(*rt));
          CHECK(missing.arm(*rt, p, 0, 258) && missing.blocked);
          auto failed = sample;
          event.descId = 0x181;
          event.status = 3;
          failed.complete(event, false);
          CHECK(failed.state == PairCheck::Refused && failed.failed == 1 && failed.intact(*rt));
          segment(ack, 74, next, true, 0x10);
          sample.observe(*rt, ack, 74, 109);
          sample.turn(*rt, p, 109, true);
          CHECK(sample.confirmed == 1 && sample.intact(*rt) && rt->txCount == n + 1);
          event.status = 0;
          auto alternate = sample;
          alternate.dataSeries = true;
          alternate.at(0).dataCommand = true;
          alternate.complete(event, false);
          CHECK(!alternate.at(0).radio && !alternate.completed);
          alternate.complete(event, true);
          CHECK(alternate.at(0).radio && alternate.completed == 1u && alternate.intact(*rt));
          alternate.complete(event, true);
          CHECK(alternate.completed == 1u && !alternate.failed);
          sample.complete(event, false);
          sample.turn(*rt, p, 110, true);
          CHECK(sample.state == PairCheck::Delivered && sample.delivered == 1 && sample.completed == 1);
          CHECK(sample.payloadBytes == next-seq && rt->txCount == 1 && !std::memcmp(slot(0).frame, auth, 74));
          rt->removeTxAt(0);
          CHECK(sample.arm(*rt, p, 0, 111) && !sample.blocked && sample.parts == 2);
        }
      }
      // Exercise the series after the isolated proof, including rollover
      // of TCP and AWDL sequences, DMA slot ownership and cumulative ACKs.
      auto pages = std::make_unique<uint8_t[]>(MsduPages::kBytes);
      for (unsigned n : {3u, 4u, 5u, 6u, 7u}) {
        const bool large = n > AwdlTxPair::kWindowParts;
        const unsigned value = ((n-(large ? 6u : 3u)) << 12u) | index;
        const unsigned kind = large ? 9u : 4u;
        const unsigned stride = large ? AwdlTxPair::kIsolatedBytes : MsduPages::kStride;
        PairCheck series;
        CHECK(!series.arm(*rt, p, selector(value), 105, 4));
        CHECK(!series.arm(*rt, p, selector(value), 105, 5, false));
        CHECK(!series.arm(*rt, p, selector(value), 105, 6, false));
        CHECK(!series.arm(*rt, p, selector(value), 105, 7, 4));
        CHECK(!series.arm(*rt, p, selector(value), 105, 7, 7));
        CHECK(!series.arm(*rt, p, selector(value), 105, 10, 8));
        CHECK(!series.arm(*rt, p, selector(value), 105, 9, 4));
        CHECK(!series.arm(*rt, p, selector(value | 8192u), 105, 9, 8));
        CHECK(!series.arm(*rt, p, selector(value & ~4095u), 105, 9, 8));
        if (large) {
          const auto features = entry.vht_caps;
          for (unsigned code : {0u, 1u, 3u}) {
            entry.vht_caps = rx.vht = code;
            CHECK(!series.arm(*rt, p, selector(value), 105, 9, 8));
          }
          entry.vht_caps = rx.vht = features;
        }
        CHECK(!series.arm(*rt, p, selector(value & ~1023u), 105, 7, 8));
        CHECK(!series.arm(*rt, p, selector(value | 16384u), 105, 3, 8));
        CHECK(!series.arm(*rt, p, selector(3u << 12u | index), 105, 4, 8));
        CHECK(series.arm(*rt, p, selector(value | 16384u), 105, kind, 8));
        CHECK(series.limit == 4096 && series.multiWindow && series.parts == n && series.depth == 4);
        CHECK(series.arm(*rt, p, 0, 105, kind) && !series.multiWindow);
        CHECK(series.arm(*rt, p, selector(value), 105, kind, 8) && series.limit == 16);
        CHECK(series.isolated == large && series.recovery.enabled == large && series.recovery.guard == large);
        rt->localWindow = {};
        rt->txHead = rt->txTail = kAwdlTxRingSlots - n - 1u;
        segment(auth, 74, seq - 1u, false, 0x12);
        rt->localWindow.inspect(auth, 74, 105);
        auto pos = [&](unsigned i) { return seq + i * n * 1440u; };
        auto id = [](unsigned i) { return kTxDescBase | ((i+126u) & kTxDescSeqMask); };
        for (unsigned i = 0; i < 16u * n + 1u; ++i) {
          segment(a, kAwdlEthMax, seq + i * 1440u, false, 0x10);
          CHECK(rt->enqueueTxEth(a, kAwdlEthMax, 106));
        }
        auto next = [&](unsigned i) {
          const uint32_t slot = series.page();
          CHECK(slot == i % MsduPages::kBase);
          uint8_t *dst = pages.get() + slot * stride;
          uint16_t sequence = uint16_t(4093u + i*n);
          if (large) {
            CHECK(!series.prepare(*rt, p, 108+i, dst, MsduPages::kStride, sequence, 2));
            CHECK(!series.prepare(*rt, p, 108+i, dst, stride, sequence, 1));
          }
          CHECK(series.prepare(*rt, p, 108+i, dst, stride, sequence, large ? 2 : 1) == AwdlTxPair::limit(n));
          series.submit(1, id(i), 108+i);
          CHECK(series.intact(*rt) && series.posted == i+1u);
          for (unsigned j = series.delivered; j <= i; ++j) {
            uint8_t *live = pages.get() + (j % MsduPages::kBase) * stride;
            CHECK(AwdlTxPair::valid(live, AwdlTxPair::limit(n), n));
            CHECK(getLe16(live + 22) >> 4 == int((4093u + j*n) & 4095u));
            CHECK(getLe16(live + 50) == uint16_t(4093u + j*n));
            CHECK(ackWord(live + 26u + 28u + 58u - 12u) == pos(j));
          }
        };
        auto done = [&](PairCheck &s, unsigned i, unsigned status = 0u, bool edge = false) {
          MgmtTxComplete c;
          c.seen = true;
          c.descId = id(i);
          c.status = status;
          s.complete(c, false, edge);
        };
        auto seen = [&](unsigned i, uint64_t now) {
          segment(ack, 74, pos(i), true, 0x10);
          series.observe(*rt, ack, 74, now);
        };
        next(0);
        CHECK(!series.canAppend() && !series.candidate(*rt, 108));
        done(series, 0);
        seen(1, 109);
        series.turn(*rt, p, 109, true);
        CHECK(series.delivered == 1 && rt->txCount == 15u*n+1);
        for (unsigned i = 1; i <= 4; ++i) next(i);
        CHECK(!series.canAppend() && series.used == 4 && !series.candidate(*rt, 113));
        for (unsigned code : {1u, 2u, 3u}) {
          auto fail = series;
          done(fail, 2, code, true);
          done(fail, 2, code, true);
          CHECK(fail.state == PairCheck::Refused && fail.failed == 1 && fail.nearEnd == 1);
          CHECK(fail.discarded == (code == 1) && fail.other == (code == 2) && fail.noAck == (code == 3));
          CHECK(fail.intact(*rt) && fail.arm(*rt, p, 0, 114) && fail.blocked);
          CHECK(!fail.arm(*rt, p, selector(value), 115, 4, 4));
        }
        seen(5, 112);
        CHECK(series.confirmed == 5 && series.ackEvents == 2);
        done(series, 4); done(series, 3); done(series, 1);
        series.turn(*rt, p, 112, true);
        CHECK(series.delivered == 2 && series.used == 3 && series.canAppend());
        next(5);
        done(series, 2);
        series.turn(*rt, p, 113, true);
        CHECK(series.delivered == 5 && series.used == 1 && series.intact(*rt));
        done(series, 5);
        for (unsigned i = 6; i < 16; ++i) {
          next(i);
          done(series, i);
          if (series.used == 4 || i == 15) {
            seen(i+1, 108+i);
            series.turn(*rt, p, 108+i, true);
          }
        }
        CHECK(series.delivered == 16 && series.peak == 4 && series.state == PairCheck::Delivered);
        CHECK(series.confirmed == 16 && series.completed == 16 && series.payloadBytes == 16*n*1440u);
        CHECK(rt->txCount == 1 && ackWord(rt->txRing[rt->txHead].frame + 58) == pos(16));
        rt->removeTxAt(0);
        CHECK(series.arm(*rt, p, 0, 125) && !series.blocked);
      }
      // Fail one selected frame with other DMA buffers still in use.
      // The full ordinary sequence, plus four fresh segments, must be
      // corroborated by the reverse TCP flow before the next trial.
      for (unsigned n : {3u, 4u, 5u, 6u, 7u}) for (unsigned depth : {4u, 5u, 6u, 7u, 8u}) {
        const bool large = n > AwdlTxPair::kWindowParts;
        if (large && depth != 4u) continue;
        const unsigned stride = large ? AwdlTxPair::kIsolatedBytes : MsduPages::kStride;
        const unsigned choice = ((n-(large ? 6u : 3u)) << 12u) | index | 16384u;
        const unsigned key = depth == 4 ? choice : (choice & ~3072u) | ((depth - 5u) << 10u);
        const auto normalPort = local;
        local = 49151u + (depth == 4u ? index : (index & 1023u));
        PairCheck probe;
        CHECK(probe.arm(*rt, p, selector(key), 105, large ? 9 : depth == 4 ? 5 : 7, 8));
        CHECK(probe.recovery.enabled && probe.limit == 4096u && probe.depth == depth && probe.port == local);
        rt->localWindow = {};
        rt->txHead = rt->txTail = kAwdlTxRingSlots - 18u * n;
        const uint32_t start = 0u - 1440u * (18u * n);
        segment(auth, 74, start - 1u, false, 0x12);
        rt->localWindow.inspect(auth, 74, 105);
        for (unsigned i = 0; i < 9u * ((16u + depth) * n + 24u); ++i) {
          segment(a, kAwdlEthMax, start + i * 1440u, false, 0x10);
          CHECK(rt->enqueueTxEth(a, kAwdlEthMax, 106));
        }
        auto post = [&](unsigned now) {
          uint8_t *dst = pages.get() + probe.page() * stride;
          CHECK(probe.candidate(*rt, now));
          const uint32_t id = kTxDescBase | ((126u + probe.posted) & kTxDescSeqMask);
          CHECK(probe.prepare(*rt, p, now, dst, stride, id, large ? 2 : 1) == AwdlTxPair::limit(n));
          CHECK(probe.page() == probe.posted % depth);
          const bool expanding = probe.canAppend();
          CHECK(probe.appendLimit(4, 8, NW_AWDL_SYNC_NONE) == (expanding ? depth : 4u));
          CHECK(probe.appendLimit(4, 4, NW_AWDL_SYNC_NONE) == 4u);
          CHECK(probe.appendLimit(4, 8, NW_AWDL_SYNC_MIF) == 4u);
          CHECK(probe.appendLimit(4, 8, NW_AWDL_SYNC_PSF) == 4u);
          probe.submit(1, id, now, uint64_t(now)*1000u);
          CHECK(probe.intact(*rt) && probe.state == PairCheck::Waiting);
        };
        auto signal = [](PairCheck &q, unsigned i, unsigned status) {
          MgmtTxComplete c;
          c.seen = true; c.descId = q.at(i).desc; c.status = status;
          const uint64_t completion = q.at(i).startedUs + 758u;
          const auto samples = q.radio.samples;
          q.complete(c, true, false, completion);
          CHECK(q.radio.samples == samples);
          q.complete(c, false, false, completion);
          q.complete(c, false, false, completion + 1u);
          CHECK(q.radio.samples == q.completed + q.failed && q.radio.longestUs == 758u);
          CHECK(q.radio.totalUs == q.radio.samples * 758u);
        };
        auto progress = [&](PairCheck &q, uint32_t pos, unsigned now, unsigned corrupt = 0u) {
          segment(ack, 74, pos, true, 0x10);
          if (corrupt) ack[corrupt] ^= 1;
          q.observe(*rt, ack, 74, now);
        };
        unsigned now = 107;
        for (unsigned cycle = 0; cycle <= 8; ++cycle) {
          for (unsigned i = 0; i < 16u; ++i) {
            post(now);
            CHECK(probe.recovery.resumed == cycle);
            CHECK(probe.canAppend() == (i != 0));
            if (i == 0 || i == 15) {
              auto early = probe;
              signal(early, 0, 3);
              CHECK(early.state == PairCheck::Refused && !early.recovery.draining);
            }
            signal(probe, 0, 0);
            progress(probe, probe.end, ++now);
            probe.turn(*rt, p, now, true);
            CHECK(!probe.used && probe.delivered == 16*cycle + i + 1);
          }
          const uint32_t head = rt->txHead, count = rt->txCount;
          for (unsigned i = 0; i < depth; ++i) post(now);
          CHECK(probe.radio.peak == depth && probe.peak == depth && !probe.canAppend());
          auto pre = probe;
          if (!cycle) {
            auto guarded = probe;
            guarded.recovery.guard = true;
            const auto original = rt->roc;
            const auto peer = entry;
            rt->roc.state = RocState::kRocOnChannel;
            rt->roc.foreignOpen = true;
            rt->roc.activeFreqMhz = 5745;
            rt->roc.dwellEndMs = 80;
            std::memset(entry.chanseq, 149, sizeof entry.chanseq);
            CHECK(probe.room(*rt, 60000u) == (depth == 4u && !large));
            CHECK(!guarded.room(*rt, 60000u));
            CHECK(guarded.room(*rt, 59000u));
            entry.chanseq[nw_awdl_proto_slot_at(&rt->proto, 79000u)] = 6;
            CHECK(!guarded.room(*rt, 59000u));
            entry = peer;
            rt->roc = original;
            for (unsigned i = 0; i + 1 < depth; ++i) signal(guarded, i, 0);
            auto missing = guarded;
            missing.turn(*rt, p, now+150, true);
            CHECK(missing.state == PairCheck::Expired && !missing.recovery.cycles);
            CHECK(missing.arm(*rt, p, 0, now+151) && missing.blocked);
            signal(guarded, depth - 1u, 0);
            auto limits = guarded;
            limits.recovery.lateWindows = 2;
            limits.turn(*rt, p, now+150, true);
            CHECK(limits.state == PairCheck::Expired && !limits.recovery.cycles);
            limits = guarded;
            limits.deadline = now + 150u;
            limits.turn(*rt, p, now+150, true);
            CHECK(limits.state == PairCheck::Expired);
            limits = guarded;
            limits.recovery.guard = false;
            limits.turn(*rt, p, now+150, true);
            CHECK(limits.state == PairCheck::Expired && !limits.recovery.cycles);
            guarded.turn(*rt, p, now+149, true);
            CHECK(guarded.state == PairCheck::Waiting);
            progress(guarded, guarded.end, now+150);
            guarded.turn(*rt, p, now+150, true);
            CHECK(guarded.state == PairCheck::Armed && guarded.recovery.pending());
            CHECK(guarded.recovery.lateWindows == 1u && guarded.recovery.lateGroups == depth);
            CHECK(guarded.confirmed == 16u && guarded.completed == 16u + depth && !guarded.failed);
            CHECK(guarded.recovery.groups == depth && !guarded.used && !guarded.candidate(*rt, now+151u));
            CHECK(rt->txHead == head && rt->txCount == count);
            CHECK(guarded.arm(*rt, p, 0, now+151) && !guarded.blocked);
          }
          signal(probe, cycle % depth, cycle % 2 ? 3 : 1);
          if (cycle == 8u) {
            CHECK(probe.state == PairCheck::Refused && !probe.recovery.draining);
            CHECK(probe.recovery.cycles == 8u && probe.recovery.resumed == 8u);
            CHECK(probe.arm(*rt, p, 0, now) && probe.blocked && !probe.recovery.enabled);
            break;
          }
          CHECK(probe.recovery.draining && !probe.canAppend() && !probe.candidate(*rt, now));
          CHECK(!probe.arm(*rt, p, 0, now));
          auto lost = probe;
          lost.turn(*rt, p, now + 150, true);
          CHECK(lost.state == PairCheck::Expired && lost.arm(*rt, p, 0, now+150) && lost.blocked);
          auto unknown = probe;
          signal(unknown, (cycle+1) % depth, 2);
          CHECK(unknown.other == 1 && unknown.state == PairCheck::Refused);
          auto moved = probe;
          p.cancel = true;
          moved.turn(*rt, p, now, true);
          p.cancel = false;
          CHECK(moved.state == PairCheck::Cancelled && !moved.recovery.ordinary());
          auto changed = probe;
          rt->txRing[head].frame[58] ^= 1u;
          changed.turn(*rt, p, now, true);
          rt->txRing[head].frame[58] ^= 1u;
          CHECK(changed.state == PairCheck::Cancelled && rt->txCount == count);
          for (unsigned i = 1; i < depth; ++i) {
            progress(probe, probe.end, now);
            signal(probe, (cycle+i) % depth, cycle%2 ? 3 : 0);
            probe.turn(*rt, p, now, true);
            CHECK(rt->txCount == count && rt->txHead == head);
            CHECK(!probe.candidate(*rt, now) && !probe.canAppend());
            CHECK(probe.state == (i+1 == depth ? PairCheck::Armed : PairCheck::Waiting));
          }
          CHECK(probe.failed == pre.failed + (cycle%2 ? depth : 1u));
          CHECK(probe.recovery.cycles == cycle+1 && probe.recovery.proofs == cycle);
          CHECK(probe.posted == probe.delivered + probe.recovery.groups && !probe.used);
          CHECK(probe.completed + probe.failed == probe.posted && probe.recovery.groups == (cycle+1)*depth);
          CHECK(!probe.radio.invalid && probe.radio.span() > 0);
          CHECK(probe.radio.busyUs == (cycle+1)*17u*758u);
          CHECK(probe.radio.span() == probe.radio.busyUs + probe.radio.gapsUs);
          CHECK(probe.radio.gaps == (cycle+1)*17u - 1u);
          CHECK(probe.confirmed == probe.delivered && probe.payloadBytes == probe.delivered * n * 1440u);
          CHECK(probe.recovery.next == pre.at(0).sequence);
          auto &first = rt->txRing[head];
          first.retried = 1; probe.ordinary(*rt, first); first.retried = 0;
          for (unsigned offset : {0u,6u,22u,38u,54u,56u,58u,62u}) {
            first.frame[offset] ^= 1u;
            probe.ordinary(*rt, first);
            first.frame[offset] ^= 1u;
          }
          CHECK(probe.recovery.next == pre.at(0).sequence);
          for (unsigned j = 0; j < n*depth+24u; ++j) {
            const uint32_t next = probe.recovery.next;
            probe.ordinary(*rt, rt->txRing[rt->txHead]);
            probe.ordinary(*rt, rt->txRing[rt->txHead]);
            rt->removeTxAt(0);
            CHECK(probe.recovery.next == next + 1440u);
            if (j < n * depth + 3u) progress(probe, probe.recovery.next, now);
            CHECK(probe.recovery.pending() && !probe.candidate(*rt, now));
          }
          CHECK(probe.recovery.fresh == 24u);
          progress(probe, probe.end, now);
          progress(probe, probe.end + 4u*1440u, now);
          progress(probe, probe.recovery.next + 1u, now);
          for (unsigned offset : {1u,6u,12u,18u,20u,22u,38u,54u,56u,58u,66u,67u})
            progress(probe, probe.recovery.next, now, offset);
          CHECK(probe.recovery.pending() && !probe.canAppend());
          progress(probe, probe.recovery.next - 1440u, now);
          progress(probe, probe.recovery.next, now);
          CHECK(!probe.recovery.pending() && probe.recovery.proofs == cycle + 1u);
          CHECK(probe.candidate(*rt, now) && probe.recovery.resumed == cycle);
          rt->roc.txInFlightCount = 1;
          CHECK(!probe.prepare(*rt, p, now, pages.get(), MsduPages::kStride, 0, 1));
          rt->roc.txInFlightCount = 0;
          // The simulated last radio callback is 758 us past this tick.
          ++now;
        }
        while (rt->txCount) rt->removeTxAt(0);
        local = normalPort;
        PairCheck opt;
        CHECK(opt.arm(*rt, p, selector(choice), now, large ? 9 : 6, 8));
        CHECK(opt.recovery.guard && opt.recovery.enabled && opt.multiWindow && opt.depth == 4u);
        CHECK(opt.arm(*rt, p, 0, now) && !opt.recovery.guard);
      }
      rx = {};
      p.report.matches = 1;
    }
    rt->localWindow = {};
    rt->filter.mode = 0;
    entry.vht_caps = 0;
  }
  for (unsigned n : {512u, 700u, 701u, 702u, 703u, 740u, 741u}) {
    packet(a, n, seq, false, 0x10);
    packet(b, 740, seq + n - 74, false, 0x18);
    const unsigned m = 26u + ((n + 19u) & ~3u);
    const unsigned len = m + 756u;
    std::memset(raw, 0x7d, sizeof raw);
    CHECK(AwdlTxPair::encode(raw, len, a, n, b, 740, 4095) == len && raw[len] == 0x7d);
    CHECK(AwdlTxPair::valid(raw, len) && !isAwdlDataFrame(raw, len));
    CHECK(raw[0] == 0x88 && raw[24] == 128 && getLe16(raw + 22) == 65520);
    CHECK(PairCheck::be16(raw + 38) == n + 2 && PairCheck::be16(raw + m + 12) == 742);
    CHECK(getLe16(raw + 50) == 4095 && getLe16(raw + m + 24) == 4096);
    CHECK(!std::memcmp(raw + 54, a + 12, n - 12) && !std::memcmp(raw + m + 28, b + 12, 728));
    for (unsigned k = 26u + n + 16u; k < m; ++k) {
      CHECK(raw[k] == 0);
      ++raw[k]; CHECK(!AwdlTxPair::valid(raw, len)); --raw[k];
    }
    CHECK(!AwdlTxPair::encode(raw, len - 1, a, n, b, 740, 4095));
    CHECK(!AwdlTxPair::encode(raw, len, a, n, b, 740, 65536));
    for (unsigned first : {4096u, 8191u, 32768u, 65534u, 65535u, 4095u}) {
      CHECK(AwdlTxPair::encode(raw, len, a, n, b, 740, first) == len);
      CHECK(getLe16(raw + 50) == first && getLe16(raw + m + 24) == uint16_t(first + 1u));
      CHECK((getLe16(raw + 22) >> 4) == int(first & 4095u));
      CHECK(AwdlTxPair::valid(raw, len));
      raw[m+25] ^= 0x10;
      CHECK(!AwdlTxPair::valid(raw, len));
      raw[m+25] ^= 0x10;
    }
    for (unsigned k = 0; k < len; ++k) CHECK(!AwdlTxPair::valid(raw, k));
    CHECK(!AwdlTxPair::valid(raw, len + 1));
    for (unsigned k : {0u,1u,4u,10u,16u,22u,23u,24u,25u,26u,38u,39u,40u,48u,50u,52u,54u,60u,62u,
                       m,m+12,m+13,m+14,m+22,m+24,m+27,m+29,m+35,m+36}) {
      raw[k] ^= 1; CHECK(!AwdlTxPair::valid(raw, len)); raw[k] ^= 1;
    }
    uint8_t out[160] = {};
    WmiWriter w;
    auto build = [&](bool trial, bool mgmt, unsigned rate, unsigned streams, unsigned chains) {
      return buildAwdlOffchanData(w, out, sizeof out, rate, 0x181, 5745, 0x12340000u,
                                  raw, len, mgmt, streams, chains, 18, trial);
    };
    CHECK(!build(false,true,3,2,2) && !build(true,false,3,2,2) && !build(true,true,2,2,2));
    CHECK(buildAwdlOffchanData(w, out, sizeof out, 3, 0x181, 5745, 0x12340000u, raw, len, false,
                               2, 2, 18, true, 2, false, true) == 120u);
    CHECK(!buildAwdlOffchanData(w, out, sizeof out, 3, 0x181, 5745, 0x12340000u, raw, len, false,
                                2, 2, 18, false, 2, false, true));
    CHECK(!build(true,true,3,1,2) && !build(true,true,3,2,1));
    CHECK(build(true,true,3,2,2) == 128u && wmiGet(out, 0) == 0x7008 && wmiGet(out, 7) == len);
    CHECK(!std::memcmp(out + 52, raw, 64));
  }
  CHECK(!AwdlTxPair::encode(raw, sizeof raw, a, 741, b, 741, 0));
  CHECK(!AwdlTxPair::encode(raw, sizeof raw, a, 73, b, 740, 0));
  CHECK(!AwdlTxPair::encode(raw, sizeof raw, a, 740, b, ~0u, 0));
  CHECK(!AwdlTxPair::encode(nullptr, sizeof raw, a, 740, b, 740, 0));
  CHECK(!AwdlTxPair::valid(nullptr, 88));
  b[0] ^= 1;
  CHECK(!AwdlTxPair::encode(raw, sizeof raw, a, 740, b, 740, 0));

  rt->txHead = rt->txTail = kAwdlTxRingSlots - 1;
  packet(a, 700, seq, false, 0x10);
  packet(b, 701, seq + 626, false, 0x18);
  packet(ack, 74, seq + 1253, true, 0x10);
  CHECK(rt->enqueueTxEth(a, 700, 106));
  auto attempt = [&] { return t.prepare(*rt, p, 108, raw, sizeof raw, 9); };
  CHECK(!attempt());
  CHECK(rt->enqueueTxEth(b, 701, 107) && !attempt());  // no local SYN yet
  PairCheck busy;
  CHECK(!busy.arm(*rt, p, selection, 107));
  uint8_t syn[80] = {};
  packet(syn, 74, seq - 1u, false, 0x12);
  rt->localWindow.inspect(syn, 74, 107);
  CHECK(rt->localWindow.scale(a, 700, 108) == 0);
  auto &last = rt->txRing[0];
  rt->roc.txInFlightCount = 1; CHECK(!attempt()); rt->roc.txInFlightCount = 0;
  rt->txCopiedSlot = rt->txHead;
  CHECK(rt->copying(rt->txHead) && !rt->copying(0) && !attempt());
  rt->txCopiedCount = 2;
  CHECK(rt->copying(rt->txHead) && rt->copying(0) && !rt->copying(1));
  CHECK(!t.arm(*rt, p, 0, 108));
  rt->txCopiedSlot = kAwdlTxRingSlots;
  rt->txCopiedCount = 1;
  last.retried = 1; CHECK(!attempt()); last.retried = 0;
  ++t.port; CHECK(!attempt()); --t.port;
  for (unsigned k : {0u,6u,12u,18u,20u,22u,37u,38u,53u,54u,57u,58u,61u,62u,65u,66u,67u}) {
    last.frame[k] ^= 1; CHECK(!attempt()); last.frame[k] ^= 1;
  }
  CHECK(attempt() == 1459 && t.attempts == 1 && !attempt());
  CHECK(t.sequence == seq && t.end == seq + 1253 && t.reply == reverse);
  for (int rc : {-1,0}) {
    auto f = t;
    f.submit(rc, 0x181, 110);
    CHECK(f.state == PairCheck::Refused && f.intact(*rt) && !f.posted);
  }
  t.submit(1, 0x181, 110);
  CHECK(t.state == PairCheck::Waiting && t.posted == 1 && !t.arm(*rt, p, 0, 111));
  MgmtTxComplete c;
  c.descId = 0x181;
  t.complete(c, false);
  c.seen = true;
  t.complete(c, true);
  ++c.descId; t.complete(c, false); --c.descId;
  CHECK(!t.completed && t.intact(*rt));
  for (unsigned k : {0u,6u,12u,13u,18u,20u,22u,37u,38u,53u,54u,57u,58u,61u,62u,65u,66u,67u}) {
    ack[k] ^= 1; t.observe(*rt, ack, 74, 111); ack[k] ^= 1;
    CHECK(!t.confirmed);
  }
  t.observe(*rt, ack, 73, 111);
  t.observe(*rt, ack, 74, 260);
  CHECK(!t.confirmed && t.intact(*rt));
  auto fail = t;
  c.status = 1;
  fail.complete(c, false);
  CHECK(fail.state == PairCheck::Refused && fail.failed && fail.intact(*rt));
  c.status = 0;
  auto missing = t;
  missing.complete(c, false);
  missing.turn(*rt, p, 259, true);
  CHECK(missing.completed && !missing.confirmed && missing.state == PairCheck::Waiting);
  missing.turn(*rt, p, 260, true);
  CHECK(missing.state == PairCheck::Expired && missing.intact(*rt));
  auto cancelled = t;
  cancelled.turn(*rt, p, 112, false);
  CHECK(cancelled.state == PairCheck::Cancelled && cancelled.intact(*rt));
  auto altered = t;
  last.frame[62] ^= 1; altered.turn(*rt, p, 112, true); last.frame[62] ^= 1;
  CHECK(altered.state == PairCheck::Cancelled && altered.intact(*rt));
  CHECK(!std::memcmp(a, rt->txRing[rt->txHead].frame, 700) && !std::memcmp(b, last.frame, 701));
  CHECK(rt->enqueueTxEth(syn, 74, 114));
  for (bool ackFirst : {true, false}) {
    auto success = t;
    if (ackFirst) success.observe(*rt, ack, 74, 115);
    else success.complete(c, false);
    success.turn(*rt, p, 115, true);
    CHECK(success.state == PairCheck::Waiting && rt->txCount == 3);
    if (ackFirst) success.complete(c, false);
    else success.observe(*rt, ack, 74, 115);
    success.turn(*rt, p, 116, true);
    CHECK(success.state == PairCheck::Delivered && success.completed == 1 && success.confirmed == 1);
    CHECK(rt->txCount == 1 && rt->txHead == 1 && !std::memcmp(rt->txRing[1].frame, syn, 74));
    CHECK(success.arm(*rt, p, 0, 117) && success.state == PairCheck::Off);
    if (ackFirst) {
      rt->txHead = rt->txTail = kAwdlTxRingSlots - 1;
      rt->txCount = 0;
      CHECK(rt->enqueueTxEth(a, 700, 106) && rt->enqueueTxEth(b, 701, 107) && rt->enqueueTxEth(syn, 74, 114));
    }
  }
}

void testStreamPolicy()
{
  {
    auto rt = std::make_unique<AwdlHwRuntime>();
    auto &o = rt->roc.opens;
    auto &proto = rt->proto;
    auto &peer = proto.peers[0];
    auto start = [&]() {
      rt->resetAll(kPrimaryMac);
      rt->configuredEnabled = true;
      rt->operMode = kModeUserBridge;
      rt->configureProto(true, kModeUserBridge, 100);
      rt->setCountryHint("CN");
      rt->filter.mode = RxFilter::kOpenWindow;
      o.begin(100);
      proto.peer_count = 1;
      peer.in_use = peer.has_sync = peer.has_chanseq = true;
      peer.last_seen_ms = 112;
      std::memcpy(peer.mac, kPeerMacA, 6);
      std::memset(peer.chanseq, 149, sizeof peer.chanseq);
    };
    for (unsigned i = 0; i <= 22; ++i) {
      start();
      bool idle = true;
      uint64_t now = 150;
      switch (i) {
      case 0: o.session = 0; break;
      case 1: o.syn.add(1); break;
      case 2: o.queued.add(1); break;
      case 3: rt->configuredEnabled = false; break;
      case 4: rt->quiescing = true; break;
      case 5: rt->filter.mode = 0; break;
      case 6: now = 99; break;
      case 7: now = 8100; peer.last_seen_ms = now; break;
      case 8: proto.enabled = false; break;
      case 9: proto.sync_enabled = false; break;
      case 10: proto.peer_count = 2; break;
      case 11: peer.last_seen_ms = 99; break;
      case 12: peer.last_seen_ms = 151; break;
      case 13: now = 362; break;
      case 14: peer.has_sync = false; break;
      case 15: peer.has_chanseq = false; break;
      case 16: std::memcpy(proto.election.master_addr, peer.mac, 6); break;
      case 17: std::memset(peer.chanseq, 6, sizeof peer.chanseq); break;
      case 18: idle = false; break;
      case 19: rt->txCount = 1; break;
      case 20: rt->afCount = 1; break;
      case 21: rt->roc.dataTimeouts = 1; break;
      case 22: rt->roc.teardownWanted = true; break;
      }
      StreamPolicy::firstWindow(*rt, now * 1000u, idle);
      CHECK(!o.early && !proto.escalate_until_ms);
    }
    start();
    rt->filter.mode = 176;
    StreamPolicy::firstWindow(*rt, 150000u, true);
    CHECK(!o.early && !o.active && o.synced == 51u && o.common == 51u && o.dwellMs && !proto.escalate_until_ms);
    start();
    proto.escalate_until_ms = 220;
    StreamPolicy::firstWindow(*rt, 150000u, true);
    CHECK(o.active == 51u && !o.early && proto.escalate_until_ms == 220);
    StreamPolicy::firstWindow(*rt, 250000u, true);
    CHECK(!o.early && proto.escalate_until_ms == 220);
    for (bool follower : {false, true}) {
      start();
      std::memset(peer.chanseq, 6, sizeof peer.chanseq);
      StreamPolicy::firstWindow(*rt, 120000u, true);
      CHECK(o.synced == 21u && !o.common && !o.early);
      if (follower) {
        std::memcpy(proto.election.master_addr, peer.mac, 6);
        proto.has_master_sync = true;
      }
      peer.chanseq[2] = 149;
      StreamPolicy::firstWindow(*rt, 135000u, true);
      CHECK(!o.common);
      StreamPolicy::firstWindow(*rt, 136000u, true);
      CHECK(o.common == 37u && o.early == 37u && o.active == 37u && o.waitMs && o.dwellMs);
      CHECK(proto.escalate_until_ms == 136u + NW_AWDL_ESCALATION_HOLD_MS);
      CHECK(nw_awdl_proto_is_escalated(&proto, proto.escalate_until_ms-1));
      peer.last_seen_ms = proto.escalate_until_ms;
      StreamPolicy::firstWindow(*rt, peer.last_seen_ms * 1000u, true);
      CHECK(!nw_awdl_proto_is_escalated(&proto, peer.last_seen_ms));
      CHECK(!rt->txCount && !rt->afCount && !rt->roc.txInFlightCount);
      o.begin(15000);
      CHECK(!o.early && !o.synced && !o.nextCheck && !o.active && !o.common && !o.waitMs && !o.dwellMs);
    }
  }
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->resetAll(kPrimaryMac);
  rt->configuredEnabled = true;
  rt->operMode = kModeUserBridge;
  auto &proto = rt->proto;
  auto &other = proto.peers[0];
  proto.peer_count = 1;
  other.in_use = other.has_sync = other.has_chanseq = true;
  other.last_seen_ms = 100;
  std::memcpy(other.mac, kPeerMacA, 6);
  StreamPolicy s;
  DirectPeer p;
  DirectQueues arena{};
  ReoPool station;
  auto mem = std::make_unique<uint8_t[]>(kReoPoolBytes);
  reoPoolInit(station, mem.get(), 0x100000, kReoPoolBytes);
  CHECK(arena.hasRoom(station, 17) && !arena.pool.va && station.bytes == kReoPoolBytes);
  ++station.wraps;
  CHECK(!arena.hasRoom(station, 17));
  --station.wraps;
  CHECK(arena.reserve(station) && arena.hasRoom(station, 17));
  arena.pool.used = arena.pool.bytes - 16u * kReoPoolStep;
  CHECK(!arena.hasRoom(station, 17) && arena.hasRoom(station, 16));
  auto ip = [](uint8_t *address, const uint8_t *mac) {
    address[0] = 0xfe; address[1] = 0x80;
    std::memcpy(address + 8, mac, 3);
    address[8] ^= 2; address[11] = 0xff; address[12] = 0xfe;
    std::memcpy(address + 13, mac + 3, 3);
  };
  uint8_t f[100] = {};
  buildIpv6Eth(f, kPeerMacA, rt->selfMac, 6, 20, 0, 5100, 8770, 0x10);
  ip(f + 22, f + 6);
  ip(f + 38, f);
  f[66] = 0x50;
  auto post = [&](uint64_t now) {
    CHECK(rt->enqueueTxEth(f, 74, now));
    return s.note(*rt, f, 74, now);
  };
  CHECK(!post(100)); // no SYN
  f[67] = 0x12;
  CHECK(post(101) && s.provisional);
  CHECK(s.turn(p, proto, 101, true, true) && p.expires == 1101);
  CHECK(post(102) && !s.turn(p, proto, 102, true, true) && p.expires == 1101);
  f[67] = 0x10;
  CHECK(post(102) && !s.turn(p, proto, 102, true, true) && p.expires == 15102);
  s = StreamPolicy{};
  p = DirectPeer{};
  f[67] = 0x10;
  CHECK(!s.note(*rt, nullptr, 74, 102));
  for (unsigned i = 0; i < 74; ++i) CHECK(!s.note(*rt, f, i, 102));
  for (int i : {0, 5, 6, 12, 18, 19, 20, 22, 24, 32, 37, 38, 52, 53, 54, 57, 67}) {
    f[i] ^= 1;
    CHECK(!s.note(*rt, f, 74, 102));
    f[i] ^= 1;
  }
  proto.peer_count = 2;
  CHECK(!post(103));
  proto.peer_count = 1;
  other.has_sync = false;
  CHECK(!post(104));
  other.has_sync = true;
  CHECK(post(105) && !s.turn(p, proto, 105, false, true) && !s.pending);
  CHECK(post(106) && !s.turn(p, proto, 1107, true, true));
  CHECK(post(1108) && !s.turn(p, proto, 1107, true, true) && s.pending);
  CHECK(s.turn(p, proto, 1108, true, true));
  CHECK(p.state == DirectPeer::Armed && p.managed && p.orderWaitMs == 48 && p.mode == 6);
  CHECK(s.active(p, 1108) && !s.active(p, 16108) && s.starts == 1);
  auto &ba = rt->ba;
  auto &ev = ba.rxQ[ba.rxHead];
  ba.rxCount = 1;
  ev.receivedMs = 1200;
  ev.immediate = true;
  ev.action = kBaActReq;
  CHECK(!s.waitForSetup(p, ev, proto, 1201));
  std::memcpy(ev.sa, kPeerMacA, 6);
  CHECK(!s.waitForSetup(p, ev, proto, 1199) &&
        s.waitForSetup(p, ev, proto, 1200 + StreamPolicy::kSetupHoldMs - 1) &&
        !s.waitForSetup(p, ev, proto, 1200 + StreamPolicy::kSetupHoldMs));
  DirectPeer idle;
  CHECK(s.waitForSetup(idle, ev, proto, 1201) && idle.state == DirectPeer::Idle);
  other.has_chanseq = false;
  CHECK(!s.waitForSetup(idle, ev, proto, 1201));
  other.has_chanseq = true;
  ev.action = kBaActDelba;
  CHECK(!s.waitForSetup(idle, ev, proto, 1201));
  ev.action = kBaActReq;
  p.state = DirectPeer::Mapped;
  p.seenMap = true;
  p.report.indexed = p.report.matches = 1;
  p.report.queues = 9;
  CHECK(p.readyForBa(kPeerMacA) && !s.waitForSetup(p, ev, proto, 1201));
  for (unsigned i = 1; i < 45; ++i) {
    const unsigned now = i * 10000;
    other.last_seen_ms = now;
    CHECK(post(now) && !s.turn(p, proto, now, true, false));
    CHECK(s.active(p, now) && p.expires == now + 15000);
  }
  CHECK(s.renewals == 44 && s.starts == 1);
  other.last_seen_ms = 455000;
  CHECK(post(455000) && !s.turn(p, proto, 455000, true, true));
  CHECK(!s.active(p, 455000) && p.expires == 455000);
  s.clear(p);
  CHECK(p.cancel);
  p.finish(false);
  CHECK(!p.managed && post(455100) && !s.turn(p, proto, 455100, true, false) && s.noSpace == 1);
  CHECK(post(455101) && !s.turn(p, proto, 455101, true, true));
  other.last_seen_ms = 490000;
  CHECK(post(490000) && s.turn(p, proto, 490000, true, true));
  CHECK(!s.turn(p, proto, 490001, false, true) && p.cancel && !s.active(p, 490001));
  p.finish(false);
  p.state = DirectPeer::Observe;
  p.cancel = false;
  CHECK(post(490002) && !s.turn(p, proto, 490002, true, true) && !p.cancel && !s.pending);
  f[67] = 0x11;
  CHECK(!post(490003));
  f[67] = 0x10;
  CHECK(!post(490004));

  // Outgoing SYN and incoming RX SYN both pre-arm provisional DirectPeer setup,
  // and a managed DirectPeer admits ADDBA immediately once its 9 REO queues exist.
  s = StreamPolicy{};
  p = DirectPeer{};
  other.last_seen_ms = 500000;
  uint8_t rxSyn[100] = {};
  buildIpv6Eth(rxSyn, rt->selfMac, kPeerMacA, 6, 20, 0, 52000, 8770, 0x02);
  ip(rxSyn + 22, rxSyn + 6);
  ip(rxSyn + 38, rxSyn);
  rxSyn[66] = 0x50;
  CHECK(s.noteRxSyn(*rt, rxSyn, 74, 500010) && s.provisional && s.pending);
  CHECK(s.turn(p, proto, 500010, true, true, RxFilter{4272}) && p.managed && p.expires == 501010);
  CHECK(p.orderWaitMs == 16u);
  p.state = DirectPeer::Mapped;
  p.seenMap = true;
  p.report.indexed = 1;
  p.report.queues = 9;
  CHECK(p.readyForBa(kPeerMacA));
  {
    AwdlEthSlot r = {};
    r.len = 74;
    std::memcpy(r.frame, rxSyn, r.len);
    r.frame[67] = 0x10;
    r.rxPhy = 0x03020327;
    r.queuedMs = 500010;
    auto count = [&](uint64_t stamp) { StreamPolicy::noteRate(p, *rt, r, stamp); };
    count(500011); // no map timestamp
    p.mappedMs = 500011;
    count(500011); // packet predates the map
    r.queuedMs = 500011;
    count(500010);
    count(501010); // lease ended
    for (unsigned i : {0u, 6u, 12u, 14u, 19u, 20u, 22u, 37u, 38u, 53u, 66u, 67u}) {
      r.frame[i] ^= 0x10;
      count(500012);
      r.frame[i] ^= 0x10;
    }
    CHECK(!p.received.packets);
    count(500012);
    CHECK(p.received.packets == 1 && p.received.vht == 1 && p.received.ack2 == 1);
    for (uint32_t rate : {0u, 0x03020227u, 0x03060327u, 0x01020327u}) {
      r.rxPhy = rate;
      count(500012);
    }
    CHECK(p.received.packets == 5 && p.received.acks == 5 && p.received.vht == 2 && p.received.ack2 == 1);
    r.rxPhy = 0x03020327;
    r.len = 1200;
    r.frame[18] = 4;
    r.frame[19] = 122;
    count(500012);
    CHECK(p.received.packets == 6 && p.received.full2 == 1 && p.received.acks == 5);
    p.cancel = true;
    count(500012);
    CHECK(p.received.full == 1);
    p.cancel = false;
  }
  // Cumulative ACK superseding an unsent 1-block SACK once the gap is closed.
  rt->resetAll(kPrimaryMac);
  uint8_t openSyn[100] = {};
  buildIpv6Eth(openSyn, kPeerMacA, rt->selfMac, 6, 24, 0, 52000, 8770, 0x12);
  openSyn[66] = 0x60;
  openSyn[74] = 1; openSyn[75] = 3; openSyn[76] = 3; openSyn[77] = 6;
  CHECK(rt->enqueueTxEth(openSyn, 78, 500011, true, true));
  uint8_t sackPkt[100] = {}, cumAck[100] = {};
  buildIpv6Eth(sackPkt, kPeerMacA, rt->selfMac, 6, 32, 0, 52000, 8770, 0x10);
  sackPkt[65] = 100; sackPkt[66] = 0x80; sackPkt[69] = 120;
  sackPkt[74] = sackPkt[75] = 1; sackPkt[76] = 5; sackPkt[77] = 10;
  sackPkt[81] = 120; sackPkt[85] = 180;
  CHECK(rt->enqueueTxEth(sackPkt, 86, 500012, true, true) && rt->txCount == 2);
  buildIpv6Eth(cumAck, kPeerMacA, rt->selfMac, 6, 20, 0, 52000, 8770, 0x10);
  cumAck[65] = 160; cumAck[66] = 0x50; cumAck[69] = 120;
  CHECK(rt->enqueueTxEth(cumAck, 74, 500013, true, true) && rt->txCount == 3); // below SACK right edge
  CHECK(rt->enqueueTxEth(sackPkt, 86, 500014, true, true) && rt->txCount == 4);
  cumAck[65] = 200; // >= 180: supersedes trailing SACK in-place!
  CHECK(rt->enqueueTxEth(cumAck, 74, 500015, true, true) && rt->txCount == 4);
  CHECK(rt->txRing[3].len == 74 && rt->txRing[3].frame[65] == 200);

  // Bystander Apple peer coexistence, out-of-order DISCARD requeue ordering,
  // extended TLV 0x07 parsing, and peer-aligned 5 GHz social ROC scheduling.
  rt->resetAll(kPrimaryMac);
  rt->configuredEnabled = true;
  rt->operMode = kModeUserBridge;
  rt->ensureProtoInit(1000u);
  nw_awdl_proto_set_enabled(&rt->proto, true, NW_AWDL_OPER_MODE_USER_BRIDGE, 1000u);
  nw_awdl_proto_set_country(&rt->proto, "CN");
  auto &pa = rt->proto.peers[0];
  auto &pb = rt->proto.peers[1];
  rt->proto.peer_count = 2u;
  pa.in_use = pa.has_sync = pa.has_chanseq = true;
  pb.in_use = pb.has_sync = pb.has_chanseq = true;
  pa.last_seen_ms = pb.last_seen_ms = 1000u;
  std::memcpy(pa.mac, kPeerMacA, 6);
  std::memcpy(pb.mac, kPeerMacB, 6);
  for (unsigned i = 0; i < NW_AWDL_CHANSEQ_LEN; ++i) {
    pa.chanseq[i] = (i % 4u == 0u) ? 40u : 149u;
    pb.chanseq[i] = 149u;
    rt->proto.active_chanseq[i] = (i == 8u) ? 6u : 149u;
  }
  CHECK(DirectPeer::live(rt->proto, kPeerMacA, 1200u) && DirectPeer::live(rt->proto, kPeerMacB, 1200u));
  s = StreamPolicy{};
  p = DirectPeer{};
  CHECK(s.noteRxSyn(*rt, rxSyn, 74, 1200u) && s.turn(p, rt->proto, 1200u, true, true));
  CHECK(s.active(p, 1200u) && bytesEqual(p.target, kPeerMacA, 6));

  uint32_t winFreq = 0u, winWait = 0u;
  const uint64_t epochUs = rt->proto.aw_epoch_us;
  // Slot 0 (ch 40) at +10 ms: 55.5 ms left -> wait ~51 ms on en0 before 3-slot 149 burst (~196 ms).
  uint32_t winDwell = nw_awdl_proto_peer_social_window(&rt->proto, kPeerMacA, epochUs + 10000ULL, false, &winFreq, &winWait);
  CHECK(winFreq == 5745u && winWait == 51u && winDwell >= 196u && winDwell <= 197u);
  // Slot 0 (ch 40) at +62 ms: 3.5 ms before slot 1 -> pre-launch immediately (wait 0).
  winDwell = nw_awdl_proto_peer_social_window(&rt->proto, kPeerMacA, epochUs + 62000ULL, false, &winFreq, &winWait);
  CHECK(winFreq == 5745u && winWait == 0u && winDwell >= 196u && winDwell <= 197u);
  // Slot 3 (last 149 slot before ch 40) with only 8 ms left when !on_chan -> skip tail, wait for slot 5.
  winDwell = nw_awdl_proto_peer_social_window(&rt->proto, kPeerMacA, epochUs + 4ULL * NW_AWDL_SLOT_US - 8000ULL,
                                              false, &winFreq, &winWait);
  CHECK(winFreq == 5745u && winWait >= 69u && winDwell >= 196u);

  // Extended 28-byte TLV 0x07 populates HT capabilities.
  nw_awdl_rx_meta extMeta = {};
  std::memcpy(extMeta.sa, kPeerMacA, 6u);
  uint8_t extRate[31] = {NW_AWDL_TLV_ENH_DATA_RATE_CAPS, 28, 0, 0, 0, 0x6e, 0x01, 3, 0xff, 0xff};
  extMeta.tlv_len = sizeof extRate;
  CHECK(nw_awdl_proto_ingest_rx(&rt->proto, &extMeta, extRate, sizeof extRate, 1250u) >= 0);
  CHECK(pa.has_ht && pa.ht_caps == 0x016eu && pa.ht_rx_mcs == 0xffffu);
  CHECK(pa.ht_len == 28u && !pa.has_vht && pa.ht_ampdu == 3u);
  // Two trailing bytes are padding, never an extra spatial stream.
  uint8_t compact[] = {NW_AWDL_TLV_ENH_DATA_RATE_CAPS, 8, 0, 0, 0, 0x2c, 0, 2, 0x7f, 0xff, 0xff};
  auto ingest = [&](const uint8_t *tlv, uint32_t length) {
    extMeta.tlv_len = uint16_t(length);
    CHECK(nw_awdl_proto_ingest_rx(&rt->proto, &extMeta, tlv, length, 1251u) >= 0);
  };
  {
    using G = PairCheck::Pauses;
    const auto saved = rt->proto;
    uint8_t schedule[41] = {NW_AWDL_TLV_CHANSEQ, 38, 0, 15, NW_AWDL_CHANSEQ_ENC_OPCLASS, 0, 3};
    for (unsigned i = 0; i < 16; ++i) {
      schedule[9 + i * 2] = 40;
      schedule[10 + i * 2] = 115;
    }
    ingest(schedule, sizeof schedule);
    CHECK(pa.chanseq_standard && pa.chanseq_ms == 1251 && pa.chanseq[15] == 40 && pa.chanseq_class[15] == 115);
    CHECK(!pb.chanseq_standard && pb.chanseq[0] == 149 && !pb.chanseq_class[0]);
    auto &proto = rt->proto;
    std::memcpy(proto.election.master_addr, pa.mac, 6);
    std::memcpy(proto.election.sync_addr, pa.mac, 6);
    proto.sync_enabled = proto.has_master_sync = true;
    proto.aw_epoch_us = pa.last_sync_rx_ts_us = 1251000;
    proto.aw_base = 0;
    proto.last_diff_sync_seq = pa.last_sync_seq = 1;
    CHECK(!G::fresh(proto, pa, 1252000));
    pb.in_use = false;
    proto.peer_count = 1;
    CHECK(G::fresh(proto, pa, 1252000) && !G::fresh(proto, pa, 1250999));
    CHECK(G::fresh(proto, pa, 1500999) && !G::fresh(proto, pa, 1501000));
    CHECK(!G::shared(proto, kPeerMacB, 1252000, 5200));
    CHECK(!G::shared(proto, kPeerMacA, 1252000, 5180));
    CHECK(G::shared(proto, kPeerMacA, 1252000, 5200));
    pa.chanseq_class[1] = 128;
    CHECK(G::shared(proto, kPeerMacA, 1296535, 5200));
    CHECK(!G::shared(proto, kPeerMacA, 1296536, 5200));
    pa.chanseq_class[1] = 115;
    pa.chanseq[1] = 149;
    CHECK(!G::shared(proto, kPeerMacA, 1296536, 5200));
    pa.chanseq[1] = 40;
    pa.chanseq_class[1] = 128;
    pa.chanseq_class[2] = 116;
    pa.chanseq_class[3] = 117;
    pa.chanseq_class[4] = 0;
    pa.chanseq_class[5] = 81;
    G g;
    g.schedule(proto, pa.mac, 1252000, 5200, true);
    g.schedule(proto, pa.mac, 1253000, 5200, true);
    CHECK(g.snapshots == 1 && g.standard == 1 && g.recent == 1 && g.allowed == 1 && g.possible == 11);
    CHECK(g.aligned == 1 && pa.chanseq_shape == 0);
    for (auto n : g.shape) CHECK(n == 0);
    for (auto n : g.social) CHECK(n == 0);
    CHECK(g.plan[1] == 16 && g.classes[0] == 1 && g.classes[1] == 11 && g.classes[2] == 1 &&
          g.classes[3] == 2 && g.classes[4] == 1);
    g.schedule(proto, pa.mac, 1284000, 5200, false);
    CHECK(g.snapshots == 2 && g.possible == 11 && g.allowed == 1 && g.recent == 2);
    pa.last_sync_rx_ts_us = 1001000;
    CHECK(!G::fresh(proto, pa, 1252000));
    pa.last_sync_rx_ts_us = 1251000;
    ++pa.last_sync_seq;
    CHECK(!G::fresh(proto, pa, 1252000));
    --pa.last_sync_seq;
    ++proto.election.sync_addr[3];
    CHECK(!G::fresh(proto, pa, 1252000));
    --proto.election.sync_addr[3];
    pa.chanseq_ms = 900;
    CHECK(!G::fresh(proto, pa, 1252000));
    RegChannel r;
    r.freq = 5200;
    CHECK(!G::permitted(r, 5200));
    r.allowed = true;
    CHECK(G::permitted(r, 5200) && !G::permitted(r, 5180));
    r.radar = true;
    CHECK(!G::permitted(r, 5200));
    r.radar = false;
    r.passive = true;
    CHECK(!G::permitted(r, 5200));
    r.passive = false;
    r.maxBwMhz = 10;
    CHECK(!G::permitted(r, 5200));
    r.maxBwMhz = 20;
    for (uint32_t f : {2412u, 2437u, 5220u, 5745u, 5350u, 0u}) {
      r.freq = f;
      CHECK(!G::permitted(r, f));
    }
    rt->proto = saved;
    {
      // An additional byte does not qualify a fresh shared slot, even
      // if the epoch itself is synchronized and the channels match.
      uint8_t padded[43] = {};
      std::memcpy(padded, schedule, sizeof schedule);
      padded[1] = 39;
      ingest(padded, 42);
      CHECK(!pa.chanseq_standard && pa.chanseq_shape == (16 | 32));
      padded[41] = 7;
      ingest(padded, 42);
      CHECK(!pa.chanseq_standard && pa.chanseq_shape == 16);
      padded[41] = 0;
      padded[1] = 40;
      ingest(padded, 43);
      CHECK(!pa.chanseq_standard && pa.chanseq_shape == 16);
      padded[1] = 39;
      for (unsigned i = 0; i < 16; ++i) {
        padded[9 + i * 2] = 149;
        padded[10 + i * 2] = 125;
      }
      padded[10] = 0;
      padded[12] = 128;
      padded[14] = 124;
      padded[16] = 116;
      ingest(padded, 42);
      std::memcpy(proto.election.master_addr, pa.mac, 6);
      std::memcpy(proto.election.sync_addr, pa.mac, 6);
      proto.sync_enabled = proto.has_master_sync = true;
      proto.aw_epoch_us = pa.last_sync_rx_ts_us = 1251000;
      proto.last_diff_sync_seq = pa.last_sync_seq = 1;
      pb.in_use = false;
      proto.peer_count = 1;
      G diag;
      diag.schedule(proto, pa.mac, 1252000, 5200, true);
      CHECK(diag.aligned == 1 && !diag.standard && !diag.recent && !diag.possible);
      CHECK(!G::fresh(proto, pa, 1252000));
      CHECK(diag.plan[0] == 16 && diag.social[0] == 1 && diag.social[1] == 12 &&
            diag.social[2] == 1 && diag.social[3] == 1 && diag.social[4] == 1);
      CHECK(!diag.shape[0] && diag.shape[5] == 1 && diag.shape[6] == 1);
      padded[1] = 3;
      ingest(padded, 6);
      diag.schedule(proto, pa.mac, 1284000, 5200, true);
      CHECK(diag.shape[0] == 1 && diag.shape[5] == 1 && diag.shape[6] == 1 && diag.aligned == 1);
      CHECK(!pa.chanseq_shape && !pa.chanseq_standard && pa.chanseq_encoding == 0xffu);
      rt->proto = saved;
    }
    for (auto bad : {1u, 2u, 4u, 5u, 6u, 7u, 37u}) {
      schedule[1] = 38;
      ingest(schedule, sizeof schedule);
      CHECK(pa.chanseq_standard);
      schedule[1] = uint8_t(bad);
      ingest(schedule, bad + 3);
      CHECK(!pa.chanseq_standard && !pa.chanseq_ms && !pa.chanseq_class[0]);
    }
    schedule[1] = 38;
    schedule[3] = 255;
    ingest(schedule, sizeof schedule);
    CHECK(!pa.chanseq_standard && !pa.chanseq_ms && pa.chanseq_encoding == 0xffu);
    schedule[3] = 15;
    schedule[5] = 1;
    ingest(schedule, sizeof schedule);
    CHECK(!pa.chanseq_standard && pa.chanseq_class[0] == 115);
    CHECK(pa.chanseq_shape == 4u);
    schedule[5] = 0;
    schedule[6] = 2;
    ingest(schedule, sizeof schedule);
    CHECK(!pa.chanseq_standard && pa.chanseq_ms == 1251);
    CHECK(pa.chanseq_shape == 8u);
    schedule[6] = 3;
    schedule[4] = NW_AWDL_CHANSEQ_ENC_LEGACY;
    schedule[9] = 0x80;
    schedule[10] = 149;
    ingest(schedule, sizeof schedule);
    CHECK(!pa.chanseq_standard && pa.chanseq[0] == 149 && !pa.chanseq_class[0] && !pa.chanseq_class[15]);
    CHECK(pa.chanseq_shape == 2u);
    schedule[1] = 8;
    schedule[3] = 1;
    schedule[4] = NW_AWDL_CHANSEQ_ENC_SIMPLE;
    schedule[9] = 6;
    ingest(schedule, 11);
    CHECK(!pa.chanseq_standard && pa.chanseq[0] == 6 && pa.chanseq[1] == 149 && !pa.chanseq[2]);
    CHECK(pa.chanseq_shape == 3u);
    rt->proto = saved;
  }
  ingest(compact, sizeof compact);
  CHECK(pa.ht_len == 8u && pa.ht_caps == 0x002cu && pa.ht_rx_mcs == 0x7fu && pa.ht_ampdu == 2u);
  compact[1] = 7;
  compact[5] = 0;
  ingest(compact, sizeof compact - 1u);
  CHECK(pa.ht_len == 8u && pa.ht_caps == 0x002cu);
  uint8_t two[] = {NW_AWDL_TLV_ENH_DATA_RATE_CAPS, 9, 0, 0, 0, 0x6c, 0, 3, 0xff, 0x7f, 0, 0};
  ingest(two, sizeof two);
  CHECK(pa.ht_len == 9u && pa.ht_caps == 0x006cu && pa.ht_rx_mcs == 0x7fffu && pa.ht_ampdu == 3u);
  uint8_t container[33] = {NW_AWDL_TLV_IEEE80211_CONTAINER, 16, 0, 1, 0, 191, 12, 0xb2, 0x01, 0x80, 3,
                            0xfa, 0xff, 0, 0, 0xf5, 0xff, 0, 0};
  for (unsigned size = 1; size < 16; ++size) {
    container[1] = uint8_t(size);
    ingest(container, size + 3u);
    CHECK(!pa.has_vht);
  }
  std::memcpy(container + 19, container + 5, 14);
  container[1] = 30;
  ingest(container, 33);
  CHECK(!pa.has_vht);
  container[1] = 17;
  ingest(container, 20);
  CHECK(!pa.has_vht);
  container[1] = 16;
  ingest(container, 19);
  CHECK(pa.has_vht && pa.vht_caps == 0x038001b2u && pa.vht_rx_mcs == 0xfffau);
  CHECK(!pb.has_vht);
  uint8_t sourceFrame[24]{};
  DataRxStats observed{};
  std::memcpy(sourceFrame + 10, kPeerMacA, 6);
  observed.record(sourceFrame, 0u, rt->proto);
  CHECK(observed.htLen == 9u && observed.ampdu == 3u && observed.hasVht &&
        observed.vht == pa.vht_caps && observed.vhtRx == pa.vht_rx_mcs);
  std::memcpy(sourceFrame + 10, kPeerMacB, 6);
  observed.record(sourceFrame, 0u, rt->proto);
  CHECK(!observed.hasVht && !observed.vht && !observed.vhtRx && !observed.htLen);

  // Out-of-order firmware DISCARD completions re-insert TCP payload segments in strict sequence order.
  rt->txHead = rt->txTail = rt->txCount = 0u;
  auto makeSeg = [&](uint32_t seqNum, uint8_t *ethOut, uint8_t *dotOut) {
    buildIpv6Eth(ethOut, kPeerMacA, rt->selfMac, 6, 120, 0, 52000, 8770, 0x10);
    ethOut[58] = uint8_t(seqNum >> 24);
    ethOut[59] = uint8_t(seqNum >> 16);
    ethOut[60] = uint8_t(seqNum >> 8);
    ethOut[61] = uint8_t(seqNum);
    ethOut[66] = 0x50u;
    ethOut[74] = uint8_t(seqNum & 0xffu);
    return encapEthToDot11Data(ethOut, 174, rt->selfMac, 1, dotOut, 256, true);
  };
  uint8_t e3[180] = {}, e4[180] = {}, e5[180] = {}, d3[256] = {}, d4[256] = {};
  const uint32_t dl3 = makeSeg(3000u, e3, d3);
  const uint32_t dl4 = makeSeg(4000u, e4, d4);
  (void)makeSeg(5000u, e5, d3 + 0); // build e5
  (void)encapEthToDot11Data(e3, 174, rt->selfMac, 1, d3, 256, true);
  CHECK(rt->enqueueTxEth(e5, 174, 1300u) && rt->txCount == 1u);
  CHECK(rt->requeueDiscardedDot11(d4, dl4, 1301u) && rt->txCount == 2u);
  CHECK(rt->requeueDiscardedDot11(d3, dl3, 1301u) && rt->txCount == 3u);
  for (uint32_t i = 0; i < 3; ++i) {
    const auto &slot = rt->txRing[(rt->txHead + i) % kAwdlTxRingSlots];
    CHECK(ackWord(slot.frame + 58) == (3u + i) * 1000u && slot.retried == (i < 2u));
  }

  // Multi-block SACK (2-block 106B & 3-block 114B with timestamps) extends block 0 and supersedes cleanly.
  uint8_t s2a[114] = {}, s2b[114] = {}, cack[86] = {};
  buildIpv6Eth(s2a, kPeerMacA, rt->selfMac, 6, 52, 0, 52000, 8770, 0x10);
  s2a[65] = 10;
  s2a[66] = 52 * 4;
  s2a[68] = 2;
  s2a[74] = s2a[75] = 1; s2a[76] = 8; s2a[77] = 10; s2a[81] = s2a[85] = 9;
  s2a[86] = s2a[87] = 1; s2a[88] = 5; s2a[89] = 18; // 2 SACK blocks
  s2a[93] = 40; s2a[97] = 50;   // block 0: [40, 50)
  s2a[101] = 20; s2a[105] = 30; // block 1: [20, 30)
  std::memcpy(s2b, s2a, 106);
  s2b[97] = 60; // block 0 grows to [40, 60)
  CHECK(extendsSack(s2a, s2b, 106) && !extendsSack(s2b, s2a, 106));
  s2b[105] = 31; // trailing block changed -> must not collapse
  CHECK(!extendsSack(s2a, s2b, 106));
  s2b[105] = 30;
  buildIpv6Eth(cack, kPeerMacA, rt->selfMac, 6, 32, 0, 52000, 8770, 0x10);
  cack[65] = 59; // below block 0 right edge 60 -> cannot supersede
  cack[66] = 32 * 4;
  cack[68] = 2;
  cack[74] = cack[75] = 1; cack[76] = 8; cack[77] = 10; cack[81] = cack[85] = 10;
  CHECK(!supersedesSack(s2b, 106, cack, 86, 7));
  cack[65] = 60; // covers both [40,60) and [20,30) -> supersedes!
  CHECK(supersedesSack(s2b, 106, cack, 86, 7));

  // Proven VHT20 link tolerates a 4-frame TBTT blink NO_ACK burst without tripping a 3 s pause.
  P2pRocEngine provenRoc;
  provenRoc.state = RocState::kRocOnChannel;
  provenRoc.foreignOpen = true;
  provenRoc.dwellEndMs = 500u;
  provenRoc.offchanOk = 32u;
  P2pRocEngine::Action paAct;
  paAct.kind = P2pRocEngine::Action::Kind::kSendUserTx;
  paAct.txSlot = 0u;
  MgmtTxComplete pc;
  pc.status = 3u;
  for (unsigned i = 0; i < 4u; ++i) {
    pc.descId = paAct.descId = provenRoc.nextDescId();
    provenRoc.onCommandSent(paAct, 100u);
    provenRoc.markDataFlight(paAct, 100000u, true, true, 1498u, 1528u, false);
    uint8_t ds = 0xffu;
    uint16_t dl = 0u;
    CHECK(provenRoc.onMgmtTxComplete(pc, 101000u, true, &ds, &dl));
    CHECK(ds == 0u && dl == 1528u);
  }
  CHECK(provenRoc.offchanReady(101000u) && provenRoc.offchanStreak == 4u);
}

void testDirectPeer()
{
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->resetAll(kPrimaryMac);
  rt->configuredEnabled = true;
  rt->ensureProtoInit(1000u);
  auto &proto = rt->proto;
  auto &other = proto.peers[0];
  auto rx = std::make_unique<HttRx>();
  DirectPeer p;
  uint64_t key = 0;
  for (uint8_t v : kPeerMacA) key = (key << 8u) | v;
  const uint64_t observe = (1ull << 48) | key, install = (2ull << 48) | key;
  CHECK(!p.request(install, proto, 1000));
  proto.peer_count = 1;
  other.in_use = true;
  other.last_seen_ms = 900;
  std::memcpy(other.mac, kPeerMacA, 6);
  CHECK(!p.request(install, proto, 1000));
  other.has_sync = other.has_chanseq = true;
  CHECK(!p.request(install, proto, 4000));
  CHECK(!p.request(install ^ 1, proto, 1000));
  CHECK(!p.request(install | (8ull << 48), proto, 1000));
  for (uint64_t i = 0; i < 256; ++i) {
    DirectPeer sample;
    CHECK(!sample.request((i << 56) | (5ull << 48) | key, proto, 1000));
    CHECK(sample.request((i << 56) | (6ull << 48) | key, proto, 1000) == (!i || i == 16 || i == 48));
    if (!i || i == 16 || i == 48) CHECK(sample.orderWaitMs == (i ? i : 5u));
  }
  proto.peer_count = 2;
  CHECK(!p.request(install, proto, 1000));
  proto.peer_count = 1;
  CHECK(p.request(observe, proto, 1000));
  CHECK(!p.request(install, proto, 1000));
  CHECK(p.step(*rx, 1001, true, true) == DirectPeer::None && p.state == DirectPeer::Observe);
  CHECK(p.step(*rx, 46000, true, true) == DirectPeer::None && p.state == DirectPeer::Idle);
  CHECK(p.request(install, proto, 1000));
  CHECK(p.step(*rx, 1001, true, false) == DirectPeer::None);
  CHECK(p.step(*rx, 1002, true, true) == DirectPeer::Create);
  p.posted(DirectPeer::Create, 0, 0, 1002);
  CHECK(p.state == DirectPeer::Armed && !p.report.creates);
  auto event = [&](unsigned dev, unsigned id, bool unmap) {
    auto &e = rx->peer[rx->peerEvents++ % kHttPeerMapsKept];
    e = HttPeerMap{};
    std::memcpy(e.mac, kPeerMacA, 6);
    e.vdevId = dev;
    e.peerId = id;
    e.unmapped = unmap;
    e.hasSearch = true;
  };
  rx->peerEvents = 0xfffffffeu;
  event(kAwdlVdevId, 2, false); // old map must not be used
  p.posted(DirectPeer::Create, 1, rx->peerEvents, 1003);
  event(0, 1, false);
  CHECK(p.step(*rx, 1004, true, true) == DirectPeer::None && p.state == DirectPeer::Creating);
  event(kAwdlVdevId, 3, false);
  CHECK(p.step(*rx, 1005, true, true) == DirectPeer::None && p.state == DirectPeer::Mapped);
  CHECK(p.blocksVdevDelete() && p.report.maps == 1 && p.report.indexed == 1 && p.peerId == 3);
  event(0, 1, true);
  CHECK(p.step(*rx, 1006, true, false) == DirectPeer::None && !p.seenUnmap);

  uint8_t desc[kRxDescBytes] = {}, eth[110] = {}, dot[200] = {}, decapped[118] = {};
  std::memcpy(eth, rt->selfMac, 6);
  std::memcpy(eth + 6, kPeerMacA, 6);
  eth[12] = 0x86;
  eth[13] = 0xdd;
  eth[14] = 0x60;
  eth[19] = sizeof eth - 54;
  const auto n = encapEthToDot11Data(eth, sizeof eth, kPeerMacA, 42, dot, sizeof dot, true);
  CHECK(n == sizeof(eth) + 28);
  std::memcpy(desc + kRxMpduFc, dot, 24);
  std::memcpy(desc + kRxMpduQos, dot + 24, 2);
  putLe16(desc + kRxMpduInfo3, kRxMpduAstValid);
  putLe16(desc + kRxMpduInfo4, kRxMpduHeaderValid | 0x80u);
  putLe16(desc + kRxDescPeerId, 3);
  CHECK(!p.receive(*rt, desc, dot, n, kRxDecapRaw, true, 1007));
  CHECK(p.report.matches == 1 && p.report.full == 1 && !rt->rxCount);
  std::memcpy(decapped, eth, 12);
  std::memcpy(decapped + 12, dot + 32, n - 32);
  auto checkEth = [&] { return p.receive(*rt, desc, decapped, sizeof decapped, kRxDecapEthernet, false, 1009); };
  CHECK(checkEth() && p.report.delivered == 1 && rt->rxCount == 1);
  CHECK(rt->rxRing[0].len == sizeof eth && !std::memcmp(rt->rxRing[0].frame, eth, sizeof eth));
  for (unsigned offset : {kRxMpduAddr1, kRxMpduAddr2, kRxMpduAddr3, kRxDescPeerId, kRxMpduInfo4, kRxMpduFc}) {
    desc[offset] ^= 1;
    CHECK(checkEth() && rt->rxCount == 1);
    desc[offset] ^= 1;
  }
  for (unsigned offset : {0u, 6u, 12u, 13u, 14u, 15u, 18u, 19u, 20u, 21u}) {
    decapped[offset] ^= 1;
    CHECK(checkEth() && rt->rxCount == 1);
    decapped[offset] ^= 1;
  }
  for (unsigned cap = 0; cap < n; ++cap)
    CHECK(!DirectPeer::reconstruct(desc, decapped, sizeof decapped, dot, cap));
  uint8_t sta[kRxDescBytes] = {}, otherEth[48] = {};
  CHECK(!p.receive(*rt, sta, otherEth, sizeof otherEth, kRxDecapEthernet, false, 1010));
  CHECK(p.request(0, proto, 1010));
  CHECK(checkEth() && rt->rxCount == 1);
  CHECK(p.step(*rx, 1011, true, true) == DirectPeer::Delete && p.blocksVdevDelete());
  p.posted(DirectPeer::Delete, 1, rx->peerEvents, 1011);
  CHECK(!p.onDelete(0, kPeerMacA) && !p.onDelete(kAwdlVdevId, kPeerMacB));
  CHECK(p.onDelete(kAwdlVdevId, kPeerMacA) && p.onDelete(kAwdlVdevId, kPeerMacA));
  CHECK(p.step(*rx, 1012, false, false) == DirectPeer::None && p.blocksVdevDelete());
  event(0, 3, true);
  CHECK(p.step(*rx, 1013, false, false) == DirectPeer::None && !p.blocksVdevDelete());
  CHECK(p.state == DirectPeer::Idle && p.report.deleted == 1 && p.report.unmaps == 1 && !p.report.failures);
  CHECK(checkEth() && rt->rxCount == 1);
  CHECK(p.request(install, proto, 1200));
  p.posted(DirectPeer::Create, 1, rx->peerEvents, 1200);
  CHECK(p.step(*rx, 2200, true, false) == DirectPeer::Delete && p.report.failures);
  p.posted(DirectPeer::Delete, 0, rx->peerEvents, 2200);
  CHECK(p.step(*rx, 2320, true, false) == DirectPeer::None && p.state == DirectPeer::Fault);
  CHECK(p.blocksVdevDelete() && !p.request(install, proto, 2321));
}

void testDirectReorder(uint8_t mode)
{
  std::vector<uint8_t> storage(kReoPoolBytes, 0x5a);
  ReoPool sta;
  reoPoolInit(sta, storage.data(), 0x800000, uint32_t(storage.size()));
  DirectQueues q;
  DirectPeer p;
  CHECK(!q.take(1, 16, 2));
  sta.wraps = 1;
  CHECK(!q.reserve(sta));
  sta.wraps = 0;
  sta.used = sta.bytes;
  CHECK(!q.reserve(sta));
  sta.used = 8192;
  p.mode = mode;
  p.state = DirectPeer::Mapped;
  p.seenMap = true;
  p.expires = 4000;
  std::memcpy(p.target, kPeerMacA, sizeof p.target);
  unsigned routes = 0, posts = 0;
  auto route = [&]() { return ++routes == 1 ? 0 : 1; };
  uint64_t last = 0, held = 0;
  auto setup = [&](uint32_t tid, uint64_t bus, uint32_t window) {
    CHECK(bus >= sta.bus + sta.bytes && bus + kReoPoolStep <= sta.bus + storage.size());
    CHECK((bus & 127u) == 0 && bus > last);
    if (!held) { held = bus; return 0; }
    if (!posts) CHECK(bus == held);
    if (posts < 9) CHECK(tid == (posts < 8 ? posts : kStaNonQosTid) && window == 1);
    else CHECK(tid == 1 && window == 16);
    last = bus;
    ++posts;
    return 1;
  };
  p.routeTurn(q, sta, 1000, route, setup);
  CHECK(!routes && sta.bytes == storage.size());
  p.report.indexed = 1;
  for (unsigned t = 1001; t <= 1040; ++t) p.routeTurn(q, sta, t, route, setup);
  CHECK(routes == 2 && posts == 9 && p.report.queues == 9 && p.report.routing == 1);
  CHECK(q.pool.takes == posts && !q.pool.wraps && sta.used == 8192);
  CHECK(!p.setupBa(q, kPeerMacA, 1, 16, 1234, 1041, setup)); // no AST hit yet
  p.report.matches = 1;
  CHECK(!p.setupBa(q, kPeerMacB, 1, 16, 1234, 1041, setup));
  CHECK(!p.setupBa(q, kPeerMacA, 8, 16, 1234, 1041, setup));
  CHECK(!p.setupBa(q, kPeerMacA, 1, 65, 1234, 1041, setup));
  CHECK(!p.setupBa(q, kPeerMacA, 1, 16, 4096, 1041, setup));
  CHECK(!p.setupBa(q, kPeerMacA, 1, 16, 1234, 4000, setup));
  p.mode = 3;
  CHECK(!p.setupBa(q, kPeerMacA, 1, 16, 1234, 1041, setup));
  p.mode = 5;
  CHECK(!p.readyForBa(kPeerMacA));
  p.mode = mode;
  CHECK(p.readyForBa(kPeerMacA));
  CHECK(p.setupBa(q, kPeerMacA, 1, 16, 1234, 1042, setup));
  CHECK(p.setupBa(q, kPeerMacA, 1, 16, 1234, 1043, setup) && posts == 10);
  CHECK(p.setupBa(q, kPeerMacA, 1, 16, 1235, 1043, setup) && posts == 11);
  CHECK(p.setupBa(q, kPeerMacA, 1, 16, 1235, 1600, setup) && posts == 12);
  CHECK(!p.setupBa(q, kPeerMacA, 1, 16, 1236, 1650, [](auto...) { return 0; }));
  CHECK(posts == 12 && p.report.negotiated == 3);
  p.endBa(kPeerMacB, 1);
  p.endBa(kPeerMacA, 8);
  CHECK(p.setupBa(q, kPeerMacA, 1, 16, 1235, 1651, setup) && posts == 12);
  p.endBa(kPeerMacA, 1);
  CHECK(p.setupBa(q, kPeerMacA, 1, 16, 1235, 1652, setup) && posts == 13);
  // Exercise the radio gate through a real ADDBA frame, setup and reply completion.
  auto rt = std::make_unique<AwdlHwRuntime>();
  rt->resetAll(kPrimaryMac);
  rt->configuredEnabled = true;
  auto &ba = rt->ba;
  const int index = ba.ensurePeer(kPeerMacA, false, 1);
  CHECK(index >= 0);
  uint8_t frame[kBaAddbaFrameBytes] = {};
  uint16_t seq = 7;
  uint64_t hold = 0;
  const auto n = AwdlBaManager::buildAddbaAction(frame, kPrimaryMac, kPeerMacA, kPianoAwdlBssid,
      kBaActReq, 4, 0, 1, 16, 1236, 1);
  CHECK(ba.enqueueRxFrame(frame, n, 1653, hold, kPrimaryMac));
  const uint32_t originalTakes = q.pool.takes;
  for (unsigned loop = 0; loop < 3; ++loop) {
    ba.drainRxEvents(1653, true, seq, kPrimaryMac,
        [&](const uint8_t *mac) { return ba.findPeer(mac); },
        [&](const uint8_t *mac, uint8_t tid, uint16_t window, uint16_t ssn) {
          bool defer = false;
          CHECK(!p.setupBa(q, mac, tid, window, ssn, 1653, [](auto...) { return 0; }, &defer));
          CHECK(defer && loop);
          return defer ? -1 : 0;
        }, [](const uint8_t *, uint32_t) { CHECK(false); return false; }, true, AwdlBaManager::NoRelease{},
        [&](const AwdlBaRxEvent &) { return !loop; });
    CHECK(ba.rxCount == 1 && !ba.reqRx && !ba.respTx && ba.deferredSetup == loop);
    CHECK(q.pool.takes == originalTakes + unsigned(loop != 0));
  }
  ba.drainRxEvents(1654, true, seq, kPrimaryMac,
      [&](const uint8_t *mac) { return ba.findPeer(mac); },
      [&](const uint8_t *mac, uint8_t tid, uint16_t window, uint16_t ssn) {
        return p.setupBa(q, mac, tid, window, ssn, 1654, setup);
      },
      [&](const uint8_t *resp, uint32_t len) {
        CHECK(len == kBaAddbaFrameBytes && getLe16(resp + 27) == kBaStatusSuccess);
        return ba.reserveReply(85);
      }, true, [](const uint8_t *, uint8_t) {});
  CHECK(posts == 14 && !p.orderedPeer(*rt, 1654));
  CHECK(q.pool.takes == originalTakes + 1 && !p.unsentBus && ba.lastReplyMs == 1 &&
        ba.requestsOther == 1 && ba.acceptsOther == 1 && !ba.requests0 && !ba.accepts0);
  CHECK(ba.completeReply(85, true) && ba.peers[index].baRxOk == 2);
  CHECK(p.orderedPeer(*rt, 1655) == (mode == 6 ? &ba.peers[index] : nullptr));
  CHECK(!p.orderedPeer(*rt, p.expires));
  rt->quiescing = true;
  CHECK(!p.orderedPeer(*rt, 1656));
  for (unsigned n = q.pool.used; n < q.pool.bytes; n += kReoPoolStep) CHECK(q.take(0, 1, 0));
  CHECK(!q.take(0, 1, 0) && !q.pool.wraps && !q.reserve(sta));
  CHECK(!p.setupBa(q, kPeerMacA, 1, 16, 1256, 1800, setup) && p.report.exhausted == 1);
  for (unsigned i = 0; i < sta.bytes; ++i)
    if (storage[i] != 0x5a) { CHECK(false); break; }
}

}  // namespace

int main()
{
  testIoucRing();
  testCoreIoctlsAndServices();
  testReceiveFilter();
  testFiltersWithoutMonitorVdev();
  testEngineProtocolAndMachines();
  testCleanRoomBaSessionAndDeadline();
  testRxAgreementsFollowCompletions();
  testIcmpv6AndBlindBreath();
  testApple80211En0Gating();
  testAwdlV2InterfaceAndRoleContract();
  testRocTransmitWindow();
  testAwdlThroughputAndCoChannelPipeline();
  testRadioFeedback();
  testMonitorOrder();
  testInputBatch();
  testSelectiveFeedback();
  testQueuedTcpSemantics();
  testWrappedTransmitQueue();
  testContiguousTxScheduling();
  testOffchannelData();
  testScaledAckWindow();
  testConcurrentWindowScaling();
  testSubmittedAck();
  testSelectedPair();
  testStreamPolicy();
  testDedicatedQueues();
  testVhtAdvertisement();
  testStreamScheduling();
  testEndDirectRx();
  testDirectPeer();
  testDirectReorder(4);
  testDirectReorder(6);

  if (gFailures == 0) {
    std::printf("awdl_host: ALL PASS (%d checks across 12 suites, 0 failures)\n", gChecks);
    return 0;
  }
  std::printf("awdl_host: FAILED (%d/%d checks failed)\n", gFailures, gChecks);
  return 1;
}
