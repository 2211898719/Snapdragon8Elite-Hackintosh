// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room WCN7860 / QCC2072 software AWDL engine for PianoWifi:
//   - P2P Device VDEV (vdev 1) + Time-Sliced ROC state machine (compact 9-bit descId 0x180..0x1ff)
//   - Monitor VDEV (vdev 2) + HTT 0x0c filter (flags1=0x7e00, flags3=(1<<20)|(1<<23) MO data only)
//   - SW2WBM release ring (kUnitWbm+0x37c/+0x3010, rel info0 0x44) + kHttErrDst drain + ReinjectDedup
//   - Ethernet <-> 802.11 LLC/SNAP codec (aa:aa:03:00:17:f2:08:00 + 0x0304, MTU 1484 TX / 1500 RX)
//   - PSF/MIF frame parser/builder with synced service TLVs (0x06/0x10/0x02) & 16-peer table
//   - Clean-room 802.11 Block-Ack (ADDBA Req/Resp + DELBA) & REO-before-Resp state machine
//   - Clean-room ICMPv6 wake protection (128/129 only, ignoring 130..143 NDP/MLD) & 8s on-demand coex
//   - Blind-channel 4.5 s breath-sync (250 ms social channel refresh pause) & < 45 ms sleep quiesce
//
// Freestanding C++20, zero STL, zero heap allocation inside this header, no static SYSCTL_* macros.
// Hardware register/WMI/HTT facts: WifiHw.h, WifiWmi.h, WifiAssoc.h, WifiDp.h, WifiHtt.h.
// Behavioral clean-room BA & ICMPv6 wake specs: Snapdragon-Hackintosh design specs (BSD-2-Clause-Patent).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "NwAwdlProto.h"
#include "PianoWifiNet.h"
#include "WifiAwdlCore.h"
#include "WifiAwdlProbe.h"
#include "WifiAssoc.h"
#include "WifiDp.h"
#include "WifiHtt.h"
#include "WifiHw.h"
#include "WifiWmi.h"

namespace pianowifi {
namespace awdl {

#if defined(__clang__)
#define PIANO_AWDL_ENG_NOINLINE __attribute__((noinline, minsize))
#elif defined(__GNUC__)
#define PIANO_AWDL_ENG_NOINLINE __attribute__((noinline))
#else
#define PIANO_AWDL_ENG_NOINLINE
#endif

// ---- WCN7860 / QCC2072 AWDL VDEV, Monitor, WBM & ROC Constants ----
constexpr uint32_t kAwdlVdevId = 1u;
constexpr uint32_t kVdevSubtypeP2pDevice = 1u;
constexpr uint32_t kMonVdevId = 2u;
constexpr uint32_t kWmiVdevTypeMonitor = 4u;
constexpr uint32_t kWmiVdevSubtypeMonitor = 0u;
constexpr uint32_t kMonFallbackFreqMhz = 5745u;
constexpr uint32_t kMonSettleMs = 25u;
constexpr uint32_t kMonCmdTimeoutMs = 250u;
constexpr uint32_t kMonUrgentTimeoutMs = 15u;
constexpr uint32_t kMonMaxErrDrain = 256u;
constexpr uint32_t kMonMaxLinkChain = 4u;
constexpr uint32_t kReinjectDedupSlots = 64u;
constexpr uint32_t kReinjectDedupWindowMs = 250u;

constexpr uint32_t kSw2WbmR0 = kUnitWbm + 0x37cu;
constexpr uint32_t kSw2WbmR2 = kUnitWbm + 0x3010u;
constexpr uint32_t kSw2WbmEntries = 128u;
constexpr uint32_t kSw2WbmEntryWords = 8u;
constexpr uint32_t kWbmRelInfo0SwIdleMsduLink = 0x44u;

constexpr uint32_t kHttSelWordInfo2 = 11u;
constexpr uint32_t kHttSelWordInfo3 = 16u;
constexpr uint32_t kHttRxSelFlags1ActionAll = 0x7e00u;
constexpr uint32_t kHttRxSelFlags3MoData = (1u << 20) | (1u << 23);
constexpr uint32_t kHttRxSelMonStatusTlvs =
    (1u << 0) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 12);
constexpr uint32_t kHttRxSelInfo1MgmtDataLen = (7u << 16) | (7u << 22);
constexpr uint32_t kHttRxSelInfo2LogMgmtData = (1u << 17) | (1u << 19);
constexpr uint32_t kHttRxSelInfo3PktTlvOff1 = 1u | (1u << 1);

// Restrict monitor requests independently of the station's filter-pass data
// and BAR subscription. Never change receive offsets, buffer sizes or the
// firmware's 18-word selection format. Zero reproduces the original requests.
struct RxFilter {
  static constexpr uint32_t kVhtStation = 128u | 32u | 16u;
  static constexpr uint32_t kOpenWindow = 2048u | kVhtStation;
  static constexpr uint32_t kShortOrder = 4096u | kVhtStation;
  uint32_t mode = 0;
  static bool valid(uint32_t candidate)
  {
    return candidate <= 2047u || candidate == kOpenWindow || candidate == kShortOrder;
  }
  bool openWindow() const { return mode == kOpenWindow; }
  uint32_t orderHold() const { return mode == kShortOrder ? 16u : 48u; }
  uint32_t host() const { return mode & 3u; }
  bool monitorData() const { return !(mode & 64u); }
  bool monitorLog() const { return monitorData() && !(mode & 4u); }
  bool scanPromisc() const { return !(mode & 8u); }
  bool vht20() const { return (mode & 16u) != 0u; }
  bool filtersOnly() const { return (mode & 32u) != 0u; }
  bool renewStation() const { return (mode & 128u) != 0u; }
  // HTT ring selection word 3 has one FP/MD/MO triplet per action
  // subtype. Keep Monitor Other for discovery, even in the smallest
  // filter. The normal station data and BAR bits live in other words.
  uint32_t actionFlags() const
  {
    const uint32_t fp = (1u << 9) | (1u << 12);
    const uint32_t md = (1u << 10) | (1u << 13);
    return kHttRxSelFlags1ActionAll & ~((mode & 256u ? fp : 0u) | (mode & 512u ? md : 0u));
  }
  bool hostActionLog() const { return !(mode & 1024u); }
  static uint32_t length(bool data) { return data ? kHttRxSelInfo1MgmtDataLen : 7u << 16; }
  static uint32_t logging(bool data) { return data ? kHttRxSelInfo2LogMgmtData : 1u << 17; }
};

constexpr uint32_t kMonRxFlag = 0x80000000u;
constexpr uint32_t kRxDescFcsErrBit = 1u << 31;
constexpr uint32_t kRxdmaEcodeOverflow = 0u;
constexpr uint32_t kRxdmaEcodeMpduLen = 1u;
constexpr uint32_t kRxdmaEcodeFlushReq = 13u;

constexpr uint32_t kRocScanIdBase = 0xa030u;
constexpr uint32_t kTxDescBase = 0x180u;
constexpr uint32_t kTxDescMask = 0x380u;
constexpr uint32_t kTxDescSeqMask = 0x7fu;

constexpr uint32_t kWmiScanFlagPromisc = 0x0100u;
constexpr uint32_t kWmiScanFlagOffchanMgmtTx = 0x2000u;
constexpr uint32_t kWmiScanFlagOffchanDataTx = 0x4000u;

constexpr uint32_t kMinDwellMs = 16u;
constexpr uint32_t kMaxDwellMs = 5000u;
constexpr uint32_t kDefaultDwellMs = 150u;
constexpr uint32_t kRocFwGraceMs = 100u;
constexpr uint32_t kVdevSettleMs = 40u;
constexpr uint32_t kRocGapAssocMs = 200u;
constexpr uint32_t kRocGapIdleMs = 150u;
constexpr uint32_t kPreemptCooldownMs = 80u;
constexpr uint32_t kRocStartTimeoutMs = 500u;
constexpr uint32_t kRocStopTimeoutMs = 200u;
constexpr uint32_t kVdevDeleteTimeoutMs = 300u;
constexpr uint32_t kUrgentStopTimeoutMs = 20u;
constexpr uint32_t kUrgentDeleteTimeoutMs = 20u;
constexpr uint32_t kQuiesceBudgetMs = 45u;
constexpr uint32_t kPsfMinIntervalMs = 110u;
constexpr uint32_t kTxTimeoutMs = 500u;
constexpr uint32_t kMaxPrefTtlMs = 10000u;
constexpr uint32_t kWmiOutCap = 256u;
constexpr uint32_t kPsfFrameBytes = 120u;
constexpr uint32_t kLogIntervalMs = 10000u;
constexpr uint32_t kLogBurstLimit = 32u;

// ---- Protocol, BA, Coex & Runtime Ring Sizes ----
constexpr uint32_t kAwdlFrameMax = 1600u;
constexpr uint32_t kAwdlTxMtuDefault = 1484u;
constexpr uint32_t kAwdlTxMtuMax = 1500u;
constexpr uint32_t kAwdlEthMax = 1514u;
constexpr uint32_t kAwdlDataHdrBytes = 6u;   // {0x03, 0x04, seq_le16[2], 0x00, 0x00} + 2B ethertype = 8B Apple subheader
constexpr uint32_t kAwdlLlcSnapBytes = 8u;
constexpr uint32_t kAwdlActionDedupSlots = 16u;
constexpr uint64_t kAwdlActionDedupWindowMs = 50u;
constexpr uint32_t kAwdlRxDataDedupSlots = 32u;
constexpr uint64_t kAwdlRxDataDedupWindowMs = 100u;
constexpr uint32_t kAwdlTxRingSlots = 4096u;
constexpr uint32_t kAwdlRxRingSlots = 1024u;
constexpr uint32_t kAwdlRxBatchSlots = 64u;
constexpr uint32_t kAwdlTxPipelineSlots = 8u;
// Remain asleep at the normal STA cadence unless an actual unicast transfer
// has just used the off-channel path. Discovery alone never enters this mode.
constexpr uint32_t kAwdlBurstPollUs = 160u;
constexpr uint32_t kAwdlBurstHoldMs = 48u;
constexpr uint32_t kAwdlIdlePollUs = 2000u;
constexpr uint32_t kAwdlTxDmaSlotBytes = 2048u;
constexpr uint32_t kAwdlBaDmaSlotIdx = kAwdlTxPipelineSlots;
// Preserve the eight ordinary slots and one BlockAck slot. Each pending
// pair owns a distinct page. The arena still rounds to the same 32 KiB.
constexpr uint32_t kAwdlOrdinaryDmaBytes = (kAwdlTxPipelineSlots + 1u) * kAwdlTxDmaSlotBytes;
constexpr uint32_t kAwdlPairDmaBytes = 4096u;
constexpr uint32_t kAwdlPairDmaOff = (kAwdlOrdinaryDmaBytes + 4095u) & ~4095u;
constexpr uint32_t kAwdlPairPages = 3u;
constexpr uint32_t kAwdlTxDmaBytes = kAwdlPairDmaOff + kAwdlPairPages * kAwdlPairDmaBytes;
static_assert(kAwdlPairDmaOff >= (kAwdlBaDmaSlotIdx + 1u) * kAwdlTxDmaSlotBytes &&
              kAwdlTxDmaBytes <= 32768u);
constexpr uint32_t kAwdlAfTxSlots = 16u;
constexpr uint32_t kAwdlPeerStaleMs = 20000u;

constexpr uint8_t kBaCategory = 3u;
constexpr uint8_t kBaActReq = 0u;
constexpr uint8_t kBaActResp = 1u;
constexpr uint8_t kBaActDelba = 2u;
constexpr uint32_t kBaAddbaFrameBytes = 33u;
constexpr uint32_t kBaDelbaFrameBytes = 30u;
constexpr uint32_t kBaRxQueueSlots = 16u;
constexpr uint32_t kBaRxExpiryMs = 400u;
constexpr uint32_t kBaGateDeadlineMs = 400u;
constexpr uint32_t kBaDedupWindowMs = 1000u;
constexpr uint32_t kBaBackoffFastMs = 300u;
constexpr uint32_t kBaBackoffMedMs = 1500u;
constexpr uint32_t kBaBackoffSlowMs = 4000u;
constexpr uint16_t kBaStatusSuccess = 0u;
constexpr uint16_t kBaStatusDeclined = 37u;

constexpr uint32_t kCoexHoldMs = 8000u;
constexpr uint32_t kBaReqHoldMs = 4000u;
constexpr uint32_t kActivePeerBoostMs = 6000u;
constexpr uint32_t kXferLockMs = 2500u;
constexpr uint32_t kBlindChanStallMs = 4500u;
constexpr uint32_t kBlindChanNoMgmtMs = 3500u;
constexpr uint32_t kBlindChanPauseMs = 250u;
constexpr uint32_t kStaleTxDropMs = 2500u;

enum HwdpMode : uint32_t {
  kHwdpModeOff = 0u,
  kHwdpModeActive = 1u,
  kHwdpModeMcsTest = 2u,
  kHwdpModeCoex = 4u,
};

constexpr uint32_t kSocialFreqs[3] = {2437u, 5220u, 5745u};
constexpr uint8_t kSocialChans[3] = {6u, 44u, 149u};
constexpr uint8_t kAllSocialMask = 0x07u;
constexpr uint8_t kAwdlLlcSnap[8] = {0xaau, 0xaau, 0x03u, 0x00u, 0x17u, 0xf2u, 0x08u, 0x00u};

enum Mode : uint32_t {
  kModeOff = 0u,
  kModePassiveRx = 1u,
  kModeActivePsf = 2u,
  kModeUserBridge = 3u,
};

enum RocFlagProfile : uint8_t {
  kRocProfileFull = 0u,
  kRocProfileOffchan = 1u,
  kRocProfileLegacy = 2u,
};

enum class RocState : uint8_t {
  kDisabled = 0,
  kCreatePending = 1,
  kVdevSettle = 2,
  kReadyIdle = 3,
  kRocStarting = 4,
  kRocOnChannel = 5,
  kRocStopping = 6,
  kDeletePending = 7,
  kDeletingVdev = 8,
};

enum class PreemptReason : uint8_t {
  kNone = 0,
  kStaData = 1,
  kStaScan = 2,
  kStaJoin = 3,
  kSleepOrStop = 4,
  kModeOff = 5,
};

enum class MonState : uint8_t {
  kOff = 0,
  kCreatePending = 1,
  kVdevSettle = 2,
  kStartPending = 3,
  kUpPending = 4,
  kHttCfgHost0 = 5,
  kHttCfgHost1 = 6,
  kHttCfgMon0 = 7,
  kHttCfgMon1 = 8,
  kActive = 9,
  kHttRestoreHost0 = 10,
  kHttRestoreHost1 = 11,
  kHttRestoreMon0 = 12,
  kHttRestoreMon1 = 13,
  kStopPending = 14,
  kDownPending = 15,
  kDeletePending = 16,
  kDeleting = 17,
  kFailed = 18,
};

inline void putLe16(uint8_t *p, uint16_t v)
{
  p[0] = uint8_t(v & 0xffu);
  p[1] = uint8_t((v >> 8u) & 0xffu);
}

inline void putLe32(uint8_t *p, uint32_t v)
{
  p[0] = uint8_t(v & 0xffu);
  p[1] = uint8_t((v >> 8u) & 0xffu);
  p[2] = uint8_t((v >> 16u) & 0xffu);
  p[3] = uint8_t((v >> 24u) & 0xffu);
}

inline uint16_t getLe16(const uint8_t *p)
{
  return uint16_t(uint16_t(p[0]) | (uint16_t(p[1]) << 8u));
}

inline bool bytesEqual(const uint8_t *a, const uint8_t *b, uint32_t n)
{
  if (!a || !b) return false;
  for (uint32_t i = 0u; i < n; ++i) {
    if (a[i] != b[i]) return false;
  }
  return true;
}

inline bool isSocialFreq(uint32_t freqMhz)
{
  return freqMhz == kSocialFreqs[0] || freqMhz == kSocialFreqs[1] || freqMhz == kSocialFreqs[2];
}

inline uint8_t socialIndexOfFreq(uint32_t freqMhz)
{
  for (uint8_t i = 0u; i < 3u; ++i) {
    if (kSocialFreqs[i] == freqMhz) return i;
  }
  return 0xffu;
}

inline uint8_t socialIndexOfChannel(uint8_t ch)
{
  for (uint8_t i = 0u; i < 3u; ++i) {
    if (kSocialChans[i] == ch) return i;
  }
  return 0xffu;
}

inline uint8_t opClassOfSocialChannel(uint8_t ch)
{
  if (ch >= 1u && ch <= 13u) return 81u;
  if (ch >= 36u && ch <= 48u) return 115u;
  if (ch >= 149u && ch <= 165u) return 125u;
  return 0u;
}

// Toggle locally-administered unicast bits so secondary VDEV MACs never collide with en0.
inline bool deriveP2pMac(const uint8_t primaryMac[6], uint8_t slotId, uint8_t outMac[6])
{
  if (!primaryMac || !outMac || slotId < 1u || slotId > 3u) return false;
  if (!wmiMacUsable(primaryMac)) return false;
  for (uint32_t i = 0u; i < 6u; ++i) outMac[i] = primaryMac[i];
  outMac[0] = uint8_t(((outMac[0] | 0x02u) & ~0x01u) ^ uint8_t(slotId << 2u));
  return true;
}

// ---- Clean-Room ICMPv6 Wake Protection & Coex Predicates ----
struct AwdlCoexPolicy {
  // Returns true for background ICMPv6 NDP/MLD traffic (types != 128/129, e.g. RS/RA/NS/NA/MLD
  // 130..143, unicast or multicast) so idle neighbor probes never arm discoveryBoost or HWDP coex.
  static PIANO_AWDL_ENG_NOINLINE bool isBackgroundIcmpv6NdpMld(const uint8_t *eth, uint32_t ethLen)
  {
    if (!eth || ethLen < 14u + 40u + 4u) return false;
    if (eth[12] != 0x86u || eth[13] != 0xddu) return false;
    const uint8_t *ip6 = eth + 14u;
    if ((ip6[0] >> 4u) != 6u || ip6[6] != 58u) return false;
    const uint8_t icmpType = ip6[40];
    return icmpType != 128u && icmpType != 129u;
  }

  // Returns true only for unicast IPv6 TCP/UDP (with payload) or ICMPv6 Echo Req/Rep (128/129).
  // Strictly ignores background NDP/MLD (types 130..143) so neighbor probes never wake/extend timers.
  static PIANO_AWDL_ENG_NOINLINE bool isActiveIpv6UnicastSession(const uint8_t *eth, uint32_t ethLen,
                                                                 const uint8_t selfMac[6], bool checkDa)
  {
    if (!eth || ethLen < 14u + 40u) return false;
    if ((eth[0] & 0x01u) != 0u) return false;
    if (checkDa && selfMac && !bytesEqual(eth, selfMac, 6u)) return false;
    if (eth[12] != 0x86u || eth[13] != 0xddu) return false;
    const uint8_t *ip6 = eth + 14u;
    if ((ip6[0] >> 4u) != 6u) return false;
    const uint16_t ip6Plen = uint16_t((uint16_t(ip6[4]) << 8u) | ip6[5]);
    const uint8_t nh = ip6[6];
    if (nh == 58u) {
      if (ethLen < 14u + 40u + 4u || ip6Plen < 4u) return false;
      const uint8_t icmpType = ip6[40];
      return icmpType == 128u || icmpType == 129u;
    }
    return ip6Plen > 0u && (nh == 6u || nh == 17u);
  }

  static PIANO_AWDL_ENG_NOINLINE bool isFastHandshakeEth(const uint8_t *eth, uint32_t len)
  {
    if (!eth || len < 14u + 40u) return true;
    if (eth[12] != 0x86u || eth[13] != 0xddu) return len <= 128u;
    const uint8_t *ip6 = eth + 14u;
    if ((ip6[0] >> 4u) != 6u) return len <= 128u;
    const uint8_t nh = ip6[6];
    if (nh == 58u) return true;
    if (nh == 6u && len >= 14u + 40u + 20u) {
      const uint8_t *tcp = ip6 + 40u;
      const uint16_t sport = uint16_t((uint16_t(tcp[0]) << 8u) | tcp[1]);
      const uint16_t dport = uint16_t((uint16_t(tcp[2]) << 8u) | tcp[3]);
      const uint8_t flags = tcp[13];
      if ((flags & 0x07u) != 0u || sport == 8770u || dport == 8770u) return true;
    } else if (nh == 17u && len >= 14u + 40u + 8u) {
      const uint8_t *udp = ip6 + 40u;
      const uint16_t sport = uint16_t((uint16_t(udp[0]) << 8u) | udp[1]);
      const uint16_t dport = uint16_t((uint16_t(udp[2]) << 8u) | udp[3]);
      if (sport == 5353u || dport == 5353u) return true;
      if (len >= 14u + 40u + 13u && (udp[8] & 0x80u) != 0u) return true;
    }
    return len <= 128u;
  }

  static PIANO_AWDL_ENG_NOINLINE bool isXferTriggerEth(const uint8_t *eth, uint32_t len)
  {
    if (!eth || len < 14u + 40u || (eth[0] & 0x01u) != 0u) return false;
    if (eth[12] != 0x86u || eth[13] != 0xddu) return false;
    const uint8_t *ip6 = eth + 14u;
    if ((ip6[0] >> 4u) != 6u) return false;
    if (ip6[6] == 6u && len >= 14u + 40u + 20u) {
      const uint8_t *tcp = ip6 + 40u;
      const uint16_t sport = uint16_t((uint16_t(tcp[0]) << 8u) | tcp[1]);
      const uint16_t dport = uint16_t((uint16_t(tcp[2]) << 8u) | tcp[3]);
      const uint8_t flags = tcp[13];
      if ((flags & 0x02u) != 0u || sport == 8770u || dport == 8770u || len > 512u) return true;
    } else if (ip6[6] == 17u) {
      if (len > 512u) return true;
      if (len >= 14u + 40u + 13u && (ip6[48] & 0x80u) != 0u) return true;
    }
    return false;
  }
};

// ---- Ethernet <-> 802.11 AWDL Data Frame Encap/Decap ----
inline bool isAwdlDataFrame(const uint8_t *frame, uint32_t length)
{
  if (!frame || length < 32u || length > kAwdlFrameMax) return false;
  if ((frame[0] & 0x0cu) != 0x08u) return false;
  const uint8_t sub = frame[0] & 0xf0u;
  if (sub != 0x00u && sub != 0x80u) return false;
  if ((frame[1] & 0x43u) != 0u) return false;
  if (!bytesEqual(frame + 16u, kPianoAwdlBssid, 6u)) return false;
  const uint32_t hdrBytes = (sub == 0x80u) ? 26u : 24u;
  if (length < hdrBytes + kAwdlLlcSnapBytes || (sub == 0x80u && (frame[24] & 0x80u))) return false;
  if (bytesEqual(frame + hdrBytes, kAwdlLlcSnap, kAwdlLlcSnapBytes)) {
    return length >= hdrBytes + kAwdlLlcSnapBytes + NW_AWDL_DATA_SUBHDR_LEN;
  }
  const uint8_t *llc = frame + hdrBytes;
  return llc[0] == 0xaau && llc[1] == 0xaau && llc[2] == 0x03u &&
         llc[3] == 0x00u && llc[4] == 0x00u && llc[5] == 0x00u;
}

// The same SNAP and AWDL headers are required for each individual MSDU.
// Callers guarantee ethLen >= 14 and space for ethLen + 2 bytes.
inline void writeAwdlBody(uint8_t *out, const uint8_t *eth, uint32_t ethLen, uint16_t sequence)
{
  piano_awdl_memcpy(out, kAwdlLlcSnap, kAwdlLlcSnapBytes);
  uint8_t *p = out + kAwdlLlcSnapBytes;
  p[0] = 0x03u;
  p[1] = 0x04u;
  putLe16(p + 2u, sequence);
  p[4] = p[5] = 0u;
  piano_awdl_memcpy(p + 6u, eth + 12u, ethLen - 12u);
}

inline PIANO_AWDL_ENG_NOINLINE uint32_t encapEthToDot11Data(const uint8_t *eth,
                                                             uint32_t ethLen,
                                                             const uint8_t selfMac[6],
                                                             uint16_t seq12,
                                                             uint8_t *out,
                                                             uint32_t cap,
                                                             bool qos = true)
{
  if (!eth || !selfMac || !out || ethLen < 14u || ethLen > kAwdlEthMax) return 0u;
  const uint32_t hdrBytes = qos ? 26u : 24u;
  const uint32_t payloadLen = ethLen - 14u;
  const uint32_t total = hdrBytes + kAwdlLlcSnapBytes + kAwdlDataHdrBytes + 2u + payloadLen;
  if (total > cap) return 0u;

  piano_awdl_memset(out, 0, hdrBytes);
  out[0] = qos ? 0x88u : 0x08u;
  out[1] = 0x00u;
  piano_awdl_memcpy(out + 4u, eth, 6u);
  piano_awdl_memcpy(out + 10u, selfMac, 6u);
  piano_awdl_memcpy(out + 16u, kPianoAwdlBssid, 6u);
  putLe16(out + 22u, uint16_t((seq12 & 0x0fffu) << 4u));
  if (qos) {
    out[24] = 0x00u;
    out[25] = 0x00u;
  }

  writeAwdlBody(out + hdrBytes, eth, ethLen, seq12);
  return total;
}

// TX only. Keep aggregation out of the ordinary RX parser and the
// single-MSDU retry path. A pair fits within the short HT limit.
// Longer frames require explicit VHT capability checks. The 11454
// length class has a separate, isolated four-page reservation.
struct AwdlTxPair {
  struct Part { const uint8_t *data; uint32_t size; };
  static constexpr unsigned kWindowParts = 5u, kMaxParts = 7u;
  static constexpr uint32_t kLimit = 26u + kAwdlEthMax + 2u;
  static constexpr uint32_t kPadded = (kAwdlEthMax + 19u) & ~3u;
  static constexpr uint32_t kPairLimit = 26u + kPadded + kAwdlEthMax + 16u;
  static constexpr uint32_t kVhtLimit = kPairLimit + (kWindowParts - 2u) * kPadded;
  static constexpr uint32_t kLargest = kPairLimit + (kMaxParts - 2u) * kPadded;
  static constexpr uint32_t kIsolatedBytes = 4u * kAwdlPairDmaBytes;
  static_assert(kLimit <= kAwdlFrameMax && kLimit <= kAwdlTxDmaSlotBytes);
  static_assert(kPairLimit == 3088u && kPairLimit + 4u <= kAwdlPairDmaBytes && kPairLimit - 26u < 3839u);
  static_assert(kVhtLimit == 7684u && kVhtLimit + 4u <= 7935u && kVhtLimit + 4u < 2u * kAwdlPairDmaBytes);
  static_assert(kLargest == 10748u && kLargest + 4u <= 11454u && kLargest + 4u < kIsolatedBytes);

  static uint32_t limit(unsigned count)
  {
    return count >= 2 && count <= kMaxParts ? kPairLimit + (count - 2u) * kPadded : 0u;
  }

  static bool extendedCap(uint32_t vht, unsigned count = 2u)
  {
    // IEEE VHT capabilities bits 0:1 (max MPDU). Decline both the
    // lowest length class and the reserved encoding.
    return limit(count) && (((vht & 3u) == 1u && count <= kWindowParts) || (vht & 3u) == 2u);
  }

  static uint64_t pairBus(uint64_t base, uint32_t bytes, uint32_t page = 0u, unsigned count = 2u)
  {
    if (!base || (base & 4095u) || base > ~uint64_t(0) - kAwdlTxDmaBytes ||
        bytes < kAwdlTxDmaBytes || page >= kAwdlPairPages || !limit(count) ||
        count > kWindowParts || (count > 2 && page)) return 0;
    return base + kAwdlPairDmaOff + page * kAwdlPairDmaBytes;
  }

  static uint32_t encodeParts(uint8_t *out, uint32_t cap, const Part *parts, unsigned count,
                              uint32_t seq, bool extended, bool isolated = false)
  {
    if (!out || !parts || !limit(count) || seq > 65535u || (!extended && count != 2)) return 0;
    if (isolated != (count > kWindowParts) || (isolated && cap < kIsolatedBytes)) return 0;
    const uint8_t *a = parts[0].data;
    uint32_t total = 26u;
    for (unsigned i = 0; i < count; ++i) {
      const Part &part = parts[i];
      if (!part.data || part.size < 74u || part.size > kAwdlEthMax ||
          !bytesEqual(part.data, a, 12u)) return 0;
      total += i + 1u == count ? part.size + 16u : (part.size + 19u) & ~3u;
    }
    if ((a[0] & 3u) != 2u || (a[6] & 3u) != 2u || bytesEqual(a, a + 6u, 6u) ||
        total > (extended ? limit(count) : kLimit) || total > cap) return 0;
    piano_awdl_memset(out, 0, 26u);
    out[0] = 0x88u;
    piano_awdl_memcpy(out + 4u, a, 12u);
    piano_awdl_memcpy(out + 16u, kPianoAwdlBssid, 6u);
    // Sequence Control carries 12 bits. Each inner AWDL data header
    // carries a full little-endian 16-bit sequence, like ordinary data.
    putLe16(out + 22u, uint16_t((seq & 4095u) << 4));
    out[24] = 0x80u;
    uint32_t off = 26u;
    for (unsigned i = 0; i < count; ++i) {
      const uint32_t n = parts[i].size;
      uint8_t *p = out + off;
      piano_awdl_memcpy(p, parts[i].data, 12u);
      p[12] = uint8_t((n + 2u) >> 8);
      p[13] = uint8_t(n + 2u);
      writeAwdlBody(p + 14u, parts[i].data, n, uint16_t(seq + i));
      off += n + 16u;
      if (i + 1u < count) while ((off - 26u) & 3u) out[off++] = 0;
    }
    return off;
  }

  static uint32_t encode(uint8_t *out, uint32_t cap, const uint8_t *a, uint32_t na,
                         const uint8_t *b, uint32_t nb, uint32_t sequence, bool extended = false)
  {
    const Part pair[] = {{a, na}, {b, nb}};
    return encodeParts(out, cap, pair, 2, sequence, extended);
  }

  static bool valid(const uint8_t *f, uint32_t n, unsigned count = 2u)
  {
    if (!f || n < 26u || n > limit(count) || f[0] != 0x88u || f[1] || f[24] != 0x80u || f[25] ||
        (f[4] & 3u) != 2u || (f[10] & 3u) != 2u || bytesEqual(f + 4, f + 10, 6u) ||
        !bytesEqual(f + 16u, kPianoAwdlBssid, 6u) || (f[22] & 15u)) return false;
    const uint32_t outer = getLe16(f + 22u) >> 4;
    uint32_t seq = 0;
    uint32_t off = 26u;
    for (uint32_t i = 0; i < count; ++i) {
      if (off > n || n - off < 14u) return false;
      const uint8_t *s = f + off;
      const uint32_t len = (uint32_t(s[12]) << 8) | s[13];
      if (len < 76u || len > n - off - 14u) return false;
      if (!i) {
        seq = getLe16(s + 24u);
        if ((seq & 4095u) != outer) return false;
      }
      if (len > kAwdlEthMax + 2u || !bytesEqual(s, f + 4u, 12u) ||
          !bytesEqual(s + 14u, kAwdlLlcSnap, 8u) || s[22] != 3 || s[23] != 4 ||
          getLe16(s + 24u) != uint16_t(seq + i) || s[26] || s[27] ||
          s[28] != 0x86 || s[29] != 0xdd || (s[30] >> 4) != 6u || s[36] != 6u ||
          ((uint32_t(s[34]) << 8) | s[35]) != len - 56u) return false;
      off += 14u + len;
      if (i + 1u < count) while ((off - 26u) & 3u) {
        if (off >= n || f[off]) return false;
        ++off;
      }
    }
    return off == n;
  }
};

inline PIANO_AWDL_ENG_NOINLINE uint32_t decapDot11DataToEth(const uint8_t *frame,
                                                             uint32_t length,
                                                             uint8_t *ethOut,
                                                             uint32_t cap)
{
  if (!frame || !ethOut || length < 32u || length > kAwdlFrameMax) return 0u;
  size_t outLen = 0u;
  if (nw_awdl_data_decap(frame, length, ethOut, cap, &outLen) != 0) return 0u;
  return uint32_t(outLen);
}

// ---- Clean-Room 802.11 Block-Ack (ADDBA / DELBA) & Deadline State Machine ----
struct AwdlBaPeer {
  static constexpr uint8_t kRxTids = 8;
  struct Acceptance {
    uint64_t posted;
    uint16_t ssn, window;
    uint8_t token;
  };
  uint8_t used = 0;
  uint8_t isVht80 = 0;
  uint8_t nss = 1;
  uint8_t baTxSent = 0;
  uint8_t baTxOk = 0;
  uint8_t baRxOk = 0, baRxPending = 0;  // separate bits for user priorities 0..7
  uint8_t baTxToken = 0;
  uint8_t baAttempts = 0;
  uint8_t kickoutPending = 0;
  uint8_t mac[6] = {};
  uint64_t baTxFirstMs = 0;
  uint64_t baTxLastMs = 0;
  uint64_t baAttemptMs = 0;
  Acceptance rx[kRxTids] = {};

  void forgetRx(uint8_t tid)
  {
    if (tid >= kRxTids) return;
    baRxOk &= ~(1u << tid);
    baRxPending &= ~(1u << tid);
    rx[tid] = Acceptance{};
  }
};

struct AwdlBaRxEvent {
  uint8_t action = 0;
  uint8_t token = 0;
  uint8_t tid = 0;
  uint8_t immediate = 0;
  uint8_t initiator = 0;
  uint16_t status = 0;
  uint16_t winSz = 0;
  uint16_t ssn = 0;
  uint8_t sa[6] = {};
  uint8_t bssid[6] = {};
  uint64_t receivedMs = 0;
};

struct AwdlBaManager {
  AwdlBaPeer peers[PIANO_WIFI_AWDL_MAX_PEERS];
  AwdlBaRxEvent rxQ[kBaRxQueueSlots];
  uint32_t rxHead = 0;
  uint32_t rxTail = 0;
  uint32_t rxCount = 0;
  uint8_t nextToken = 0;

  uint32_t reqRx = 0;
  uint32_t respTx = 0;
  uint32_t reqTx = 0;
  uint32_t respRx = 0;
  uint32_t delbaRx = 0;
  uint32_t pendingReply = 0;
  uint32_t replyOk = 0, replyFailed = 0, replyUnmatched = 0, replyBusy = 0;
  uint32_t lastReqTid = 0, lastReqWindow = 0;
  uint32_t requests0 = 0, accepts0 = 0, requestsOther = 0, acceptsOther = 0;
  uint32_t deferredSetup = 0, lastReplyMs = 0;
  uint64_t baListenUntilMs = 0;
  uint64_t baListenAfterMs = 0;

  void reset() { *this = AwdlBaManager{}; }

  // One DMA slot is reserved exclusively for Block Ack management frames.
  // A scan ending or an outstanding reply timing out does not release it.
  // Only a matching completion, a local send failure or a radio reset does.
  bool reserveReply(uint32_t id)
  {
    if (!id || pendingReply) return false;
    pendingReply = id;
    return true;
  }

  void cancelReply(uint32_t id)
  {
    if (id && pendingReply == id) {
      pendingReply = 0;
      ++replyBusy;
      for (auto &peer : peers) peer.baRxPending = 0;
    }
  }

  bool completeReply(uint32_t id, bool ok)
  {
    if (!id || pendingReply != id) { ++replyUnmatched; return false; }
    pendingReply = 0;
    // Only one reply can own the DMA slot. A DELBA, unmap or peer reset
    // may already have withdrawn its candidate while waiting for firmware.
    for (auto &peer : peers) {
      if (ok && peer.used && !peer.kickoutPending) peer.baRxOk |= peer.baRxPending;
      peer.baRxPending = 0;
    }
    if (ok) ++replyOk;
    else ++replyFailed;
    return true;
  }

  void resetPeersOnly()
  {
    rxHead = rxTail = rxCount = 0;
    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) peers[i] = AwdlBaPeer{};
    baListenUntilMs = 0u;
    baListenAfterMs = 0u;
  }

  static bool isBaActionFrame(const uint8_t *frame, uint32_t len)
  {
    return frame && len >= kBaDelbaFrameBytes && (frame[0] & 0xfcu) == 0xd0u && frame[24] == kBaCategory;
  }

  uint32_t baTxOkCount() const
  {
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
      if (peers[i].used && peers[i].baTxOk) ++cnt;
    }
    return cnt;
  }

  uint32_t baRxOkCount() const
  {
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
      if (peers[i].used && peers[i].baRxOk) ++cnt;
    }
    return cnt;
  }

  int findPeer(const uint8_t mac[6]) const
  {
    if (!mac) return -1;
    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
      if (peers[i].used && bytesEqual(peers[i].mac, mac, 6u)) return int(i);
    }
    return -1;
  }

  uint32_t activePeerCount() const
  {
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
      if (peers[i].used) ++cnt;
    }
    return cnt;
  }

  int ensurePeer(const uint8_t mac[6], bool isVht80, uint8_t nss)
  {
    if (!mac || (mac[0] & 0x01u) != 0u) return -22;
    const int idx = findPeer(mac);
    const uint8_t wantVht = isVht80 ? 1u : 0u;
    const uint8_t wantNss = nss >= 2u ? 2u : 1u;
    if (idx >= 0) {
      if (peers[idx].isVht80 == wantVht && peers[idx].nss >= wantNss) {
        return peers[idx].kickoutPending ? -35 : idx;
      }
      peers[idx].isVht80 = wantVht;
      peers[idx].nss = wantNss;
      return peers[idx].kickoutPending ? -35 : idx;
    }
    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
      if (!peers[i].used) {
        peers[i] = AwdlBaPeer{};
        peers[i].used = 1u;
        peers[i].isVht80 = wantVht;
        peers[i].nss = wantNss;
        piano_awdl_memcpy(peers[i].mac, mac, 6u);
        return int(i);
      }
    }
    return -28;
  }

  void dropPeer(const uint8_t mac[6])
  {
    const int idx = findPeer(mac);
    if (idx >= 0) peers[idx] = AwdlBaPeer{};
  }

  static PIANO_AWDL_ENG_NOINLINE uint32_t buildAddbaAction(uint8_t out[kBaAddbaFrameBytes],
                                                           const uint8_t da[6],
                                                           const uint8_t sa[6],
                                                           const uint8_t bssid[6],
                                                           uint8_t action,
                                                           uint8_t token,
                                                           uint16_t status,
                                                           uint8_t tid,
                                                           uint16_t winSz,
                                                           uint16_t ssn,
                                                           uint16_t mgmtSeq)
  {
    piano_awdl_memset(out, 0, kBaAddbaFrameBytes);
    out[0] = 0xd0u;
    out[1] = 0x00u;
    piano_awdl_memcpy(out + 4u, da, 6u);
    piano_awdl_memcpy(out + 10u, sa, 6u);
    piano_awdl_memcpy(out + 16u, bssid, 6u);
    putLe16(out + 22u, uint16_t((mgmtSeq & 0x0fffu) << 4u));
    out[24] = kBaCategory;
    out[25] = action;
    out[26] = token;
    const uint16_t bap = uint16_t(0x0002u | ((uint16_t(tid) & 0x0fu) << 2u) | ((winSz & 0x3ffu) << 6u));
    if (action == kBaActReq) {
      putLe16(out + 27u, bap);
      putLe16(out + 29u, 0u);
      putLe16(out + 31u, uint16_t((ssn & 0x0fffu) << 4u));
    } else {
      putLe16(out + 27u, status);
      putLe16(out + 29u, bap);
      putLe16(out + 31u, 0u);
    }
    return kBaAddbaFrameBytes;
  }

  static PIANO_AWDL_ENG_NOINLINE uint32_t buildDelbaAction(uint8_t out[kBaDelbaFrameBytes],
                                                           const uint8_t da[6],
                                                           const uint8_t sa[6],
                                                           const uint8_t bssid[6],
                                                           bool initiator,
                                                           uint8_t tid,
                                                           uint16_t reason,
                                                           uint16_t mgmtSeq)
  {
    piano_awdl_memset(out, 0, kBaDelbaFrameBytes);
    out[0] = 0xd0u;
    out[1] = 0x00u;
    piano_awdl_memcpy(out + 4u, da, 6u);
    piano_awdl_memcpy(out + 10u, sa, 6u);
    piano_awdl_memcpy(out + 16u, bssid, 6u);
    putLe16(out + 22u, uint16_t((mgmtSeq & 0x0fffu) << 4u));
    out[24] = kBaCategory;
    out[25] = kBaActDelba;
    const uint16_t param = uint16_t(((initiator ? 1u : 0u) << 11u) | ((uint16_t(tid) & 0x0fu) << 12u));
    putLe16(out + 26u, param);
    putLe16(out + 28u, reason);
    return kBaDelbaFrameBytes;
  }

  // Enqueues valid AWDL Category-3 BA frames; expires entries older than 400 ms.
  // Sets holdExtendMsOut (+4000 ms) on ADDBA Req so coex remains held during transfer setup.
  bool enqueueRxFrame(const uint8_t *frame, uint32_t len, uint64_t nowMs, uint64_t &holdUntilMsOut,
                      const uint8_t selfMac[6])
  {
    // The monitor and WMI see traffic for multiple interfaces. Only accept
    // unprotected, unfragmented AWDL actions addressed to this interface,
    // including responses. Leave infrastructure Block Ack to the STA.
    if (!isBaActionFrame(frame, len) || !selfMac || !wmiMacUsable(selfMac) ||
        (frame[1] & 0xc7u) != 0u || (frame[22] & 15u) ||
        !bytesEqual(frame + 4u, selfMac, 6u) || !bytesEqual(frame + 16u, kPianoAwdlBssid, 6u) ||
        !wmiMacUsable(frame + 10u) || bytesEqual(frame + 10u, selfMac, 6u)) return false;

    while (rxCount > 0u && nowMs >= rxQ[rxHead].receivedMs &&
           (nowMs - rxQ[rxHead].receivedMs) > kBaRxExpiryMs) {
      rxHead = (rxHead + 1u) % kBaRxQueueSlots;
      --rxCount;
    }

    const uint8_t act = frame[25];
    if (act != kBaActReq && act != kBaActResp && act != kBaActDelba) return true;
    if ((act == kBaActReq || act == kBaActResp) && len < kBaAddbaFrameBytes) return true;
    if (rxCount >= kBaRxQueueSlots) return true;

    AwdlBaRxEvent &ev = rxQ[rxTail];
    ev = AwdlBaRxEvent{};
    ev.action = act;
    ev.receivedMs = nowMs;
    piano_awdl_memcpy(ev.sa, frame + 10u, 6u);
    piano_awdl_memcpy(ev.bssid, frame + 16u, 6u);
    if (act == kBaActDelba) {
      const uint16_t param = getLe16(frame + 26u);
      ev.status = getLe16(frame + 28u);
      ev.initiator = ((param >> 11u) & 1u) != 0u ? 1u : 0u;
      ev.tid = uint8_t((param >> 12u) & 0x0fu);
    } else {
      ev.token = frame[26];
      const uint32_t paramOff = (act == kBaActReq) ? 27u : 29u;
      const uint16_t bap = getLe16(frame + paramOff);
      ev.immediate = (bap & 2u) != 0u ? 1u : 0u;
      if (act == kBaActResp) ev.status = getLe16(frame + 27u);
      ev.tid = uint8_t((bap >> 2u) & 0x0fu);
      ev.winSz = uint16_t((bap >> 6u) & 0x3ffu);
      if (act == kBaActReq) {
        const uint16_t ssc = getLe16(frame + 31u);
        ev.ssn = uint16_t(ssc >> 4u);
        const uint64_t reqHold = nowMs + kBaReqHoldMs;
        if (holdUntilMsOut < reqHold) holdUntilMsOut = reqHold;
      }
    }
    rxTail = (rxTail + 1u) % kBaRxQueueSlots;
    ++rxCount;
    return true;
  }

  struct NoRelease { void operator()(const uint8_t *, uint8_t) const {} };
  struct NoHold { bool operator()(const AwdlBaRxEvent &) const { return false; } };
  template <class EnsurePeerFn, class SetupReoFn, class TxMgmtFn, class ReleaseFn = NoRelease, class HoldFn = NoHold>
  void drainRxEvents(uint64_t nowMs, bool protoEnabled, uint16_t &actionSeq, const uint8_t selfMac[6],
                     EnsurePeerFn ensurePeerHook, SetupReoFn setupReo, TxMgmtFn txMgmt, bool canReply = true,
                     ReleaseFn release = {}, HoldFn hold = {})
  {
    while (rxCount > 0u) {
      const AwdlBaRxEvent ev = rxQ[rxHead];
      if (protoEnabled && ev.action == kBaActReq && nowMs >= ev.receivedMs &&
          nowMs - ev.receivedMs <= kBaRxExpiryMs && (pendingReply || !canReply || hold(ev))) return;
      rxHead = (rxHead + 1u) % kBaRxQueueSlots;
      --rxCount;
      if (!protoEnabled || nowMs < ev.receivedMs || (nowMs - ev.receivedMs) > kBaRxExpiryMs) {
        continue;
      }
      if (ev.action == kBaActResp) {
        ++respRx;
        const int pidx = findPeer(ev.sa);
        if (pidx >= 0 && ev.tid == 0u && ev.immediate && ev.winSz > 0u && ev.winSz <= 64u &&
            ev.status == kBaStatusSuccess) {
          AwdlBaPeer &peer = peers[pidx];
          if (!peer.kickoutPending && peer.baTxSent && ev.token == peer.baTxToken &&
              ev.receivedMs >= peer.baTxLastMs && (ev.receivedMs - peer.baTxLastMs) <= kBaRxExpiryMs) {
            peer.baTxOk = 1u;
          }
        }
        continue;
      }
      if (ev.action == kBaActDelba) {
        ++delbaRx;
        const int pidx = findPeer(ev.sa);
        if (pidx >= 0) {
          AwdlBaPeer &peer = peers[pidx];
          if (ev.initiator) {
            peer.forgetRx(ev.tid);
            release(ev.sa, ev.tid);
          } else if (ev.tid == 0u) {
            peer.baTxOk = 0u;
            peer.baTxSent = 0u;
            peer.baAttempts = 0u;
            peer.baTxFirstMs = 0u;
          }
        }
        continue;
      }
      // ADDBA Request: verify unicast/immediate/REO setup BEFORE building ADDBA Response.
      ++reqRx;
      lastReqTid = ev.tid;
      lastReqWindow = ev.winSz;
      if ((ev.sa[0] & 0x01u) != 0u) continue;
      const uint16_t win = (ev.winSz > 0u && ev.winSz < 64u) ? ev.winSz : 64u;
      const int pidx = ensurePeerHook(ev.sa);
      const bool validPeer = pidx >= 0 && uint32_t(pidx) < PIANO_WIFI_AWDL_MAX_PEERS;
      bool ready = ev.immediate && ev.tid < AwdlBaPeer::kRxTids && validPeer && !peers[pidx].kickoutPending;
      bool duplicate = false;
      if (ready) {
        const AwdlBaPeer &peer = peers[pidx];
        const auto &a = peer.rx[ev.tid];
        duplicate = (peer.baRxOk & (1u << ev.tid)) && a.token == ev.token &&
                    a.ssn == ev.ssn && a.window == win &&
                    nowMs >= a.posted && (nowMs - a.posted) < kBaDedupWindowMs;
      }
      if (ready && !duplicate) {
        // A negative result means the command was never posted for
        // lack of credit. Keep the original timestamp and retry later.
        const int result = setupReo(ev.sa, ev.tid, win, ev.ssn);
        if (result < 0 && nowMs - ev.receivedMs < 100u && rxCount < kBaRxQueueSlots) {
          rxHead = (rxHead + kBaRxQueueSlots - 1u) % kBaRxQueueSlots;
          rxQ[rxHead] = ev;
          ++rxCount;
          --reqRx;
          ++deferredSetup;
          return;
        }
        ready = result > 0;
        if (ready && findPeer(ev.sa) == pidx) peers[pidx].forgetRx(ev.tid);
      }
      const int pidxCheck = findPeer(ev.sa);
      ready = ready && (pidxCheck >= 0) && (pidxCheck == pidx) && !peers[pidxCheck].kickoutPending;
      uint8_t resp[kBaAddbaFrameBytes];
      const uint16_t seq = actionSeq & 0x0fffu;
      actionSeq = uint16_t((actionSeq + 1u) & 0x0fffu);
      const uint16_t status = ready ? kBaStatusSuccess : kBaStatusDeclined;
      const uint32_t rlen = buildAddbaAction(resp, ev.sa, selfMac, ev.bssid, kBaActResp,
                                             ev.token, status, ev.tid, win, 0u, seq);
      if (txMgmt(resp, rlen)) {
        ++respTx;
        lastReplyMs = uint32_t(nowMs - ev.receivedMs);
        if (!ev.tid) { ++requests0; if (ready) ++accepts0; }
        else { ++requestsOther; if (ready) ++acceptsOther; }
        if (ready && !duplicate && pendingReply && findPeer(ev.sa) == pidx && !peers[pidx].kickoutPending) {
          AwdlBaPeer &peer = peers[pidx];
          peer.rx[ev.tid] = {nowMs, ev.ssn, win, ev.token};
          peer.baRxPending = uint8_t(1u << ev.tid);
        }
      } else if (rxCount < kBaRxQueueSlots) {
        // No WMI credit. Retain the original deadline, and retry at most
        // once per turn without overwriting an arrival while unlocked.
        rxHead = (rxHead + kBaRxQueueSlots - 1u) % kBaRxQueueSlots;
        rxQ[rxHead] = ev;
        ++rxCount;
        --reqRx;
        return;
      }
    }
  }

  template <class TxMgmtFn>
  bool pollInitiatorAddba(const uint8_t da[6], uint64_t nowMs, bool onActionOkChan,
                          const uint8_t selfMac[6], uint16_t &actionSeq, TxMgmtFn txMgmt)
  {
    const int pidx = findPeer(da);
    if (pidx < 0) return false;
    AwdlBaPeer &peer = peers[pidx];
    if (peer.kickoutPending || peer.baTxOk) return false;
    const uint32_t backoffMs = (peer.baAttempts < 3u) ? kBaBackoffFastMs
                             : (peer.baAttempts < 6u ? kBaBackoffMedMs : kBaBackoffSlowMs);
    const bool due = (peer.baAttempts == 0u) ||
                     (onActionOkChan && nowMs >= peer.baAttemptMs && (nowMs - peer.baAttemptMs) >= backoffMs);
    if (!due) return false;

    if (peer.baAttempts < 250u) ++peer.baAttempts;
    peer.baAttemptMs = nowMs;
    if (++nextToken == 0u) ++nextToken;
    const uint8_t token = nextToken;
    const uint8_t sentBefore = peer.baTxSent;
    uint8_t daCopy[6];
    piano_awdl_memcpy(daCopy, da, 6u);
    const uint16_t seq = actionSeq & 0x0fffu;
    actionSeq = uint16_t((actionSeq + 1u) & 0x0fffu);
    peer.baTxToken = token;
    peer.baTxLastMs = nowMs;

    uint8_t req[kBaAddbaFrameBytes];
    const uint32_t rlen = buildAddbaAction(req, daCopy, selfMac, kPianoAwdlBssid, kBaActReq,
                                           token, 0u, 0u, 64u, 0u, seq);
    if (!txMgmt(req, rlen)) return false;

    // Re-validate peer identity after txMgmt() (which may drop/reacquire gAwdlLock around WMI send),
    // matching Snapdragon-Hackintosh Ath12kWifi-awdl-ba-deadline.patch:46-52.
    if (findPeer(daCopy) == pidx && !peers[pidx].kickoutPending && peers[pidx].baTxSent == sentBefore) {
      AwdlBaPeer &p2 = peers[pidx];
      if (sentBefore == 0u) p2.baTxFirstMs = nowMs;
      p2.baTxSent = (sentBefore < 250u) ? uint8_t(sentBefore + 1u) : 1u;
      p2.baTxLastMs = nowMs;
      p2.baTxToken = token;
    }
    baListenAfterMs = nowMs;
    const uint64_t listenEnd = nowMs + kBaRxExpiryMs;
    if (baListenUntilMs < listenEnd) baListenUntilMs = listenEnd;
    ++reqTx;
    return true;
  }

  bool isPeerBaReady(int pidx, uint64_t nowMs) const
  {
    if (pidx < 0 || uint32_t(pidx) >= PIANO_WIFI_AWDL_MAX_PEERS) return false;
    const AwdlBaPeer &p = peers[pidx];
    if (!p.used) return false;
    if (p.baTxOk || p.baRxOk) return true;
    return p.baTxSent && p.baTxFirstMs > 0u && nowMs >= p.baTxFirstMs &&
           (nowMs - p.baTxFirstMs) >= kBaGateDeadlineMs;
  }

  bool isAnyPeerBaReady(uint64_t nowMs) const
  {
    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
      if (isPeerBaReady(int(i), nowMs)) return true;
    }
    return false;
  }
};

// ---- WMI P2P / Monitor VDEV & HTT 0x0c Builders ----
inline uint32_t buildP2pVdevCreate(WmiWriter &w, uint8_t *buf, uint32_t cap, uint32_t vdevId,
                                    const uint8_t mac[6], uint32_t pdevId, uint32_t chains)
{
  if (!mac || !wmiMacUsable(mac)) return 0u;
  wmiBegin(w, buf, cap, kWmiCmdVdevCreate);
  uint8_t *cmd = wmiStruct(w, kWmiTagVdevCreateCmd, 11u);
  if (cmd) {
    wmiPut(cmd, 0u, vdevId);
    wmiPut(cmd, 1u, kWmiVdevTypeStation);
    wmiPut(cmd, 2u, kVdevSubtypeP2pDevice);
    for (uint32_t i = 0u; i < 6u; ++i) cmd[3u * 4u + i] = mac[i];
    wmiPut(cmd, 5u, kWmiBandCount);
    wmiPut(cmd, 6u, pdevId);
    wmiPut(cmd, 9u, 0u);
    wmiPut(cmd, 10u, kWmiVdevStatsIdInvalid);
  }
  uint8_t *arr = wmiTlv(w, kWmiTagArrayStruct, kWmiBandCount * 16u);
  if (arr) {
    const uint32_t nss = chains ? chains : 1u;
    for (uint32_t band = 0u; band < kWmiBandCount; ++band) {
      uint8_t *entry = arr + band * 16u;
      const uint32_t hdr = (3u * 4u) | ((uint32_t(kWmiTagVdevTxrxStreams) & 0xffffu) << kWmiTlvTagShift);
      putLe32(entry, hdr);
      wmiPut(entry + 4u, 0u, band);
      wmiPut(entry + 4u, 1u, nss);
      wmiPut(entry + 4u, 2u, nss);
    }
  }
  return wmiEnd(w);
}

inline uint32_t buildP2pVdevDelete(WmiWriter &w, uint8_t *buf, uint32_t cap, uint32_t vdevId)
{
  return wmiBuildVdevDelete(w, buf, cap, vdevId);
}

inline uint32_t buildRocStartScan(WmiWriter &w, uint8_t *buf, uint32_t cap, uint32_t scanId,
                                  uint32_t vdevId, uint32_t freqMhz, uint32_t dwellMs,
                                  uint8_t flagProfile = kRocProfileFull, RxFilter filter = {})
{
  if (!RxFilter::valid(filter.mode) || !isSocialFreq(freqMhz) || dwellMs < kMinDwellMs || dwellMs > kMaxDwellMs) return 0u;
  const bool useFull = (flagProfile == kRocProfileFull);
  const bool useOffchan = (flagProfile <= kRocProfileOffchan);
  const uint32_t numBssids = useFull ? 2u : 1u;
  wmiBegin(w, buf, cap, kWmiCmdStartScan);
  uint8_t *cmd = wmiStruct(w, kWmiTagStartScanCmd, kWmiStartScanWords);
  if (cmd) {
    constexpr uint32_t kEvents = kWmiScanEvStarted | kWmiScanEvCompleted | kWmiScanEvBssChannel |
                                 kWmiScanEvForeignChannel | kWmiScanEvDequeued | kWmiScanEvPreempted |
                                 kWmiScanEvStartFailed | kWmiScanEvForeignChannelExit;
    uint32_t flags = kWmiScanFlagPassive | kWmiScanFlagChanStatEvent;
    if (useOffchan) flags |= kWmiScanFlagOffchanMgmtTx;
    if (useFull) flags |= kWmiScanFlagOffchanDataTx | (filter.scanPromisc() ? kWmiScanFlagPromisc : 0u);
    wmiPut(cmd, 0u, scanId);
    wmiPut(cmd, 1u, kWmiScanRequestorId);
    wmiPut(cmd, 2u, vdevId);
    wmiPut(cmd, 3u, kWmiScanPriorityZero);
    wmiPut(cmd, 4u, kEvents);
    wmiPut(cmd, 5u, dwellMs);
    wmiPut(cmd, 6u, dwellMs);
    wmiPut(cmd, 7u, 0u);
    wmiPut(cmd, 8u, 0u);
    wmiPut(cmd, 12u, dwellMs + 250u);
    wmiPut(cmd, 13u, 0u);
    wmiPut(cmd, 14u, flags);
    wmiPut(cmd, 16u, 1u);
    wmiPut(cmd, 17u, numBssids);
    wmiPut(cmd, 18u, 0u);
    wmiPut(cmd, 19u, 0u);
    wmiPut(cmd, 20u, 0u);
    wmiPut(cmd, 34u, 0u);
    wmiPut(cmd, 35u, kWmiScanDwellActive2GhzMs);
    wmiPut(cmd, 36u, kWmiScanDwell6GhzMs);
    wmiPut(cmd, 37u, kWmiScanDwell6GhzMs);
  }
  uint8_t *chans = wmiTlv(w, kWmiTagArrayUint32, 4u);
  if (chans) wmiPut(chans, 0u, freqMhz);
  (void)wmiTlv(w, kWmiTagArrayFixedStruct, 0u);
  uint8_t *bssid = wmiTlv(w, kWmiTagArrayFixedStruct, numBssids * 8u);
  if (bssid) {
    for (uint32_t i = 0u; i < 6u; ++i) bssid[i] = 0xffu;
    if (useFull) {
      for (uint32_t i = 0u; i < 6u; ++i) bssid[8u + i] = kPianoAwdlBssid[i];
    }
  }
  (void)wmiTlv(w, kWmiTagArrayByte, 0u);
  return wmiEnd(w);
}

inline uint32_t buildRocStopScan(WmiWriter &w, uint8_t *buf, uint32_t cap, uint32_t scanId)
{
  if (!scanId) return 0u;
  wmiBegin(w, buf, cap, kWmiCmdStopScan);
  uint8_t *cmd = wmiStruct(w, kWmiTagStopScanCmd, 5u);
  if (cmd) {
    wmiPut(cmd, 0u, 0u);
    wmiPut(cmd, 1u, scanId);
    wmiPut(cmd, 2u, kWmiStopScanOne);
    wmiPut(cmd, 3u, 0u);
    wmiPut(cmd, 4u, kWmiPdevIdSoc);
  }
  return wmiEnd(w);
}

inline bool parseVdevDeleteResp(uint32_t &vdevIdOut, const uint8_t *payload, uint32_t length)
{
  uint32_t size = 0u;
  const uint8_t *ev = wmiFind(payload, length, kWmiTagVdevDeleteRespEvent, &size);
  if (!ev || size < 4u) return false;
  vdevIdOut = wmiGet(ev, 0u);
  return true;
}

inline uint32_t buildAwdlPsfFrame(uint8_t *buf, uint32_t cap, const uint8_t sa[6], uint16_t dot11Seq,
                                  uint8_t channel, uint16_t txCounter, uint16_t awSeq,
                                  uint32_t phyTxTimeUs,
                                  const uint8_t *extraTlvs = nullptr, uint32_t extraLen = 0u)
{
  const uint32_t need = kPsfFrameBytes + extraLen;
  if (!buf || cap < need || !sa || !wmiMacUsable(sa)) return 0u;
  static constexpr uint8_t kSocialSeq[16] = {6u, 6u, 44u, 44u, 149u, 149u, 44u, 44u,
                                             6u, 6u, 149u, 149u, 44u, 44u, 149u, 6u};
  piano_awdl_memset(buf, 0, kPsfFrameBytes);

  buf[0] = awdlp2a::kDot11FcTypeMgmtAction;
  buf[1] = 0x00u;
  for (uint32_t i = 0u; i < 6u; ++i) {
    buf[4u + i] = 0xffu;
    buf[10u + i] = sa[i];
    buf[16u + i] = kPianoAwdlBssid[i];
  }
  putLe16(buf + 22u, uint16_t((dot11Seq & 0x0fffu) << 4u));

  buf[24] = awdlp2a::kDot11CategoryVendorSpecific;
  buf[25] = awdlp2a::kAppleOui[0];
  buf[26] = awdlp2a::kAppleOui[1];
  buf[27] = awdlp2a::kAppleOui[2];
  buf[28] = awdlp2a::kAwdlHdrType;
  buf[29] = awdlp2a::kAwdlVersion10;
  buf[30] = awdlp2a::kAwdlSubtypePsf;
  buf[31] = 0x00u;
  putLe32(buf + 32u, phyTxTimeUs);
  putLe32(buf + 36u, phyTxTimeUs);

  // SyncParams (type 0x04, len 31)
  buf[40] = 0x04u;
  putLe16(buf + 41u, 31u);
  uint8_t *sp = buf + 43u;
  sp[0] = channel;
  putLe16(sp + 1u, txCounter);
  sp[3] = channel;
  putLe16(sp + 5u, 16u);
  putLe16(sp + 7u, 110u);
  putLe16(sp + 9u, 0x1800u);
  putLe16(sp + 11u, 16u);
  putLe16(sp + 13u, 16u);
  sp[17] = 3u;
  sp[18] = 3u;
  sp[19] = 3u;
  sp[20] = 3u;
  piano_awdl_memcpy(sp + 21u, sa, 6u);
  sp[27] = 4u;
  putLe16(sp + 29u, awSeq);

  // ChannelSeq (type 0x12, len 38)
  buf[74] = 0x12u;
  putLe16(buf + 75u, 38u);
  uint8_t *cs = buf + 77u;
  cs[0] = 15u;
  cs[1] = 3u;
  cs[2] = 0u;
  cs[3] = 3u;
  putLe16(cs + 4u, 0xffffu);
  for (uint32_t i = 0u; i < 16u; ++i) {
    cs[6u + i * 2u] = kSocialSeq[i];
    cs[6u + i * 2u + 1u] = opClassOfSocialChannel(kSocialSeq[i]);
  }

  // Version (type 0x15, len 2 -> AWDL v10.2 macOS)
  buf[115] = 0x15u;
  putLe16(buf + 116u, 2u);
  buf[118] = 0xa2u;
  buf[119] = 0x01u;
  if (extraTlvs && extraLen > 0u) {
    piano_awdl_memcpy(buf + kPsfFrameBytes, extraTlvs, extraLen);
  }
  return need;
}

inline uint32_t buildMonVdevCreate(WmiWriter &w, uint8_t *buf, uint32_t cap, uint32_t vdevId,
                                   const uint8_t mac[6], uint32_t pdevId, uint32_t chains)
{
  if (!mac || !wmiMacUsable(mac)) return 0u;
  wmiBegin(w, buf, cap, kWmiCmdVdevCreate);
  uint8_t *cmd = wmiStruct(w, kWmiTagVdevCreateCmd, 11u);
  if (cmd) {
    wmiPut(cmd, 0u, vdevId);
    wmiPut(cmd, 1u, kWmiVdevTypeMonitor);
    wmiPut(cmd, 2u, kWmiVdevSubtypeMonitor);
    for (uint32_t i = 0u; i < 6u; ++i) cmd[3u * 4u + i] = mac[i];
    wmiPut(cmd, 5u, kWmiBandCount);
    wmiPut(cmd, 6u, pdevId);
    wmiPut(cmd, 9u, kWmiMbssidNonMbssidAp);
    wmiPut(cmd, 10u, kWmiVdevStatsIdInvalid);
  }
  uint8_t *arr = wmiTlv(w, kWmiTagArrayStruct, kWmiBandCount * 16u);
  if (arr) {
    const uint32_t nss = chains ? chains : 1u;
    for (uint32_t band = 0u; band < kWmiBandCount; ++band) {
      uint8_t *entry = arr + band * 16u;
      const uint32_t hdr = (3u * 4u) | ((uint32_t(kWmiTagVdevTxrxStreams) & 0xffffu) << kWmiTlvTagShift);
      putLe32(entry, hdr);
      wmiPut(entry + 4u, 0u, band);
      wmiPut(entry + 4u, 1u, nss);
      wmiPut(entry + 4u, 2u, nss);
    }
  }
  return wmiEnd(w);
}

inline uint32_t buildMonVdevStart(WmiWriter &w, uint8_t *buf, uint32_t cap, uint32_t vdevId,
                                  uint32_t freqMhz, uint32_t chains, bool passive = false, bool radar = false)
{
  if (!freqMhz) return 0u;
  VdevStart s;
  s.vdevId = vdevId;
  s.freq = freqMhz;
  s.centerFreq = freqMhz;
  s.mode = (freqMhz >= 5000u) ? kWmiModeHt20 : kWmiModeHt20G;
  s.allowHt = true;
  s.allowVht = (freqMhz >= 5000u);
  s.txStreams = chains ? chains : 1u;
  s.rxStreams = chains ? chains : 1u;
  s.maxPowerDbm = 20;
  s.passive = passive;
  s.radar = radar;
  return assocBuildVdevStart(w, buf, cap, s);
}

inline uint32_t buildAwdlRxSelectionHostBuf(uint8_t *at, uint32_t cap, uint32_t radio, bool enableAwdl,
                                            RxFilter filter = {})
{
  if (enableAwdl && !RxFilter::valid(filter.mode)) return 0u;
  const uint32_t n = httBuildRxSelection(at, cap, radio);
  if (!n || !enableAwdl || filter.host() == 3u) return n;
  const bool dataLog = filter.host() == 0u;
  const uint32_t length = RxFilter::length(dataLog) & (filter.hostActionLog() ? ~0u : ~(7u << 16));
  const uint32_t logging = RxFilter::logging(dataLog) & (filter.hostActionLog() ? ~0u : ~(1u << 17));
  dpdetail::put32(at + 4u, dpdetail::get32(at + 4u) | length);
  dpdetail::put32(at + 4u * 3u, filter.actionFlags());
  if (filter.host() < 2u)
    dpdetail::put32(at + 4u * 5u, dpdetail::get32(at + 4u * 5u) | kHttRxSelFlags3MoData);
  dpdetail::put32(at + 4u * kHttSelWordInfo2, logging);
  return n;
}

inline uint32_t buildAwdlRxSelectionMonStatus(uint8_t *at, uint32_t cap, uint32_t radio, bool enableAwdl,
                                              RxFilter filter = {})
{
  const uint32_t bytes = kHttRxSelectionWords * 4u;
  if (!at || cap < bytes || (enableAwdl && !RxFilter::valid(filter.mode))) return 0u;
  piano_awdl_memset(at, 0, bytes);
  dpdetail::put32(at + 0u,
                  kHttMsgRxRingSelectionCfg | ((radio + 1u) & 0xffu) << 8u |
                      kHttRingRxdmaMonitorStatus << 16u | kHttRxSelRxMon);
  dpdetail::put32(at + 4u, (kRxBufferBytes & 0xffffu) | (enableAwdl ? RxFilter::length(filter.monitorLog()) : 0u));
  dpdetail::put32(at + 4u * 3u, enableAwdl ? filter.actionFlags() : 0u);
  dpdetail::put32(at + 4u * 5u, enableAwdl && filter.monitorData() ? kHttRxSelFlags3MoData : 0u);
  dpdetail::put32(at + 4u * 6u, enableAwdl ? kHttRxSelMonStatusTlvs : 0u);
  dpdetail::put32(at + 4u * kHttSelWordInfo2, enableAwdl ? RxFilter::logging(filter.monitorLog()) : 0u);
  dpdetail::put32(at + 4u * kHttSelWordInfo3, enableAwdl ? kHttRxSelInfo3PktTlvOff1 : 0u);
  return bytes;
}

struct ReinjectDedup {
  struct Slot {
    uint64_t tsMs = 0;
    uint16_t peerId = 0;
    uint16_t seq = 0;
    uint8_t tid = 0;
    uint8_t valid = 0;
  };
  Slot slots[kReinjectDedupSlots];
  uint32_t cursor = 0;

  void reset() { *this = ReinjectDedup{}; }

  bool isDuplicate(uint16_t peerId, uint8_t tid, uint16_t seq, uint64_t nowMs)
  {
    for (uint32_t i = 0u; i < kReinjectDedupSlots; ++i) {
      const Slot &e = slots[i];
      if (e.valid && e.peerId == peerId && e.tid == tid && e.seq == seq &&
          nowMs >= e.tsMs && (nowMs - e.tsMs) < kReinjectDedupWindowMs) {
        return true;
      }
    }
    Slot &w = slots[cursor % kReinjectDedupSlots];
    ++cursor;
    w.tsMs = nowMs;
    w.peerId = peerId;
    w.tid = tid;
    w.seq = seq;
    w.valid = 1u;
    return false;
  }
};

struct MonitorVdevEngine {
  struct Action {
    enum class Kind : uint8_t {
      kNone = 0,
      kSendVdevCreate = 1,
      kSendVdevStart = 2,
      kSendVdevUp = 3,
      kSendHttCfg = 4,
      kSendVdevStop = 5,
      kSendVdevDown = 6,
      kSendVdevDelete = 7,
    };
    Kind kind = Kind::kNone;
    uint32_t freqMhz = 0;
    uint8_t radio = 0;
    bool isMonStatus = false;
    bool enableAwdl = false;
  };

  MonState state = MonState::kOff;
  uint8_t monMac[6] = {};
  bool macReady = false;
  bool vdevCreated = false;
  bool vdevStarted = false;
  bool vdevUp = false;
  bool httEnabled = false;
  bool cmdInFlight = false;
  bool triedFallback = false;
  bool teardownToFail = false;

  uint32_t activeFreqMhz = 0;
  uint64_t settleUntilMs = 0;
  uint64_t cmdSentAtMs = 0;

  uint32_t creates = 0;
  uint32_t starts = 0;
  uint32_t startFails = 0;
  uint32_t fallbacks = 0;
  uint32_t deletes = 0;
  uint32_t lastStartStatus = 0;
  uint32_t httCfgSent = 0;
  uint32_t httRestoreSent = 0;
  uint32_t httFailed = 0;
  uint32_t errEntries = 0;
  uint32_t errLinks = 0;
  uint32_t errBufs = 0;
  uint32_t errDrops = 0;
  uint32_t reinjectOk = 0;
  uint32_t reinjectDup = 0;
  uint32_t rawToAwdl = 0;
  uint32_t sw2wbmReturned = 0;
  uint32_t sw2wbmFull = 0;

  void reset() { *this = MonitorVdevEngine{}; }

  bool configure(const uint8_t primaryMac[6])
  {
    if (!deriveP2pMac(primaryMac, 2u, monMac)) {
      macReady = false;
      return false;
    }
    macReady = true;
    return true;
  }

  bool isActive() const { return state != MonState::kOff && state != MonState::kFailed; }
  bool ownsErrDst() const { return (vdevCreated && vdevUp) || httEnabled; }

  void forceOff()
  {
    state = MonState::kOff;
    vdevCreated = false;
    vdevStarted = false;
    vdevUp = false;
    httEnabled = false;
    cmdInFlight = false;
    triedFallback = false;
    teardownToFail = false;
    activeFreqMhz = 0u;
    settleUntilMs = 0u;
    cmdSentAtMs = 0u;
  }

  bool onVdevStartResp(uint32_t vdevId, uint32_t status, uint64_t nowMs)
  {
    if (vdevId != kMonVdevId) return false;
    if (state != MonState::kStartPending) return true;
    cmdInFlight = false;
    lastStartStatus = status;
    if (status == kWmiVdevStartOk) {
      vdevStarted = true;
      state = MonState::kUpPending;
      return true;
    }
    ++startFails;
    if (!triedFallback && activeFreqMhz != kMonFallbackFreqMhz) {
      triedFallback = true;
      ++fallbacks;
      activeFreqMhz = kMonFallbackFreqMhz;
      cmdSentAtMs = nowMs;
      state = MonState::kStartPending;
      return true;
    }
    teardownToFail = true;
    state = MonState::kDeletePending;
    return true;
  }

  bool onVdevStopped(uint32_t vdevId)
  {
    if (vdevId != kMonVdevId) return false;
    if (state == MonState::kStopPending) {
      cmdInFlight = false;
      vdevStarted = false;
      state = vdevUp ? MonState::kDownPending : MonState::kDeletePending;
    }
    return true;
  }

  bool onVdevDeleteResp(uint32_t vdevId)
  {
    if (vdevId != kMonVdevId) return false;
    if (!vdevCreated) return true;
    const bool toFail = teardownToFail;
    forceOff();
    if (toFail) state = MonState::kFailed;
    return true;
  }

  PIANO_AWDL_ENG_NOINLINE Action step(bool wantEnable, bool urgentTeardown, uint32_t prefFreqMhz, uint64_t nowMs,
                                     bool filtersOnly = false)
  {
    Action act;
    if (state == MonState::kFailed) {
      if (!wantEnable) state = MonState::kOff;
      return act;
    }
    if (!wantEnable || urgentTeardown) {
      if (state == MonState::kOff) return act;
      if (httEnabled && state < MonState::kHttRestoreHost0) {
        cmdInFlight = false;
        state = MonState::kHttRestoreHost0;
      } else if (!httEnabled && state < MonState::kStopPending) {
        cmdInFlight = false;
        if (vdevStarted) state = MonState::kStopPending;
        else if (vdevUp) state = MonState::kDownPending;
        else if (vdevCreated) state = MonState::kDeletePending;
        else {
          forceOff();
          return act;
        }
      }
    }

    const uint32_t timeoutMs = urgentTeardown ? kMonUrgentTimeoutMs : kMonCmdTimeoutMs;
    switch (state) {
    case MonState::kOff:
      if (!wantEnable || urgentTeardown || !macReady) return act;
      triedFallback = false;
      teardownToFail = false;
      // HTT selection is per radio. Isolate it from the monitor vdev
      // lifecycle. Only claim the error ring once a request was posted.
      // The normal four matching restore requests still run on teardown.
      // kDeletePending already handles a missing vdev without a command.
      if (filtersOnly) {
        state = MonState::kHttCfgHost0;
        return {Action::Kind::kSendHttCfg, 0u, 0u, false, true};
      }
      activeFreqMhz = prefFreqMhz ? prefFreqMhz : kMonFallbackFreqMhz;
      state = MonState::kCreatePending;
      act.kind = Action::Kind::kSendVdevCreate;
      return act;
    case MonState::kCreatePending:
      act.kind = Action::Kind::kSendVdevCreate;
      return act;
    case MonState::kVdevSettle:
      if (nowMs < settleUntilMs) return act;
      state = MonState::kStartPending;
      cmdInFlight = false;
      act.kind = Action::Kind::kSendVdevStart;
      act.freqMhz = activeFreqMhz ? activeFreqMhz : kMonFallbackFreqMhz;
      return act;
    case MonState::kStartPending:
      if (!cmdInFlight) {
        act.kind = Action::Kind::kSendVdevStart;
        act.freqMhz = activeFreqMhz ? activeFreqMhz : kMonFallbackFreqMhz;
        return act;
      }
      if (nowMs >= cmdSentAtMs + kMonCmdTimeoutMs) {
        cmdInFlight = false;
        ++startFails;
        if (!triedFallback && activeFreqMhz != kMonFallbackFreqMhz) {
          triedFallback = true;
          ++fallbacks;
          activeFreqMhz = kMonFallbackFreqMhz;
          act.kind = Action::Kind::kSendVdevStart;
          act.freqMhz = activeFreqMhz;
          return act;
        }
        teardownToFail = true;
        state = MonState::kDeletePending;
        act.kind = Action::Kind::kSendVdevDelete;
      }
      return act;
    case MonState::kUpPending:
      act.kind = Action::Kind::kSendVdevUp;
      return act;
    case MonState::kHttCfgHost0:
      act = {Action::Kind::kSendHttCfg, 0u, 0u, false, true};
      return act;
    case MonState::kHttCfgHost1:
      act = {Action::Kind::kSendHttCfg, 0u, 1u, false, true};
      return act;
    case MonState::kHttCfgMon0:
      act = {Action::Kind::kSendHttCfg, 0u, 0u, true, true};
      return act;
    case MonState::kHttCfgMon1:
      act = {Action::Kind::kSendHttCfg, 0u, 1u, true, true};
      return act;
    case MonState::kActive:
      return act;
    case MonState::kHttRestoreHost0:
      act = {Action::Kind::kSendHttCfg, 0u, 0u, false, false};
      return act;
    case MonState::kHttRestoreHost1:
      act = {Action::Kind::kSendHttCfg, 0u, 1u, false, false};
      return act;
    case MonState::kHttRestoreMon0:
      act = {Action::Kind::kSendHttCfg, 0u, 0u, true, false};
      return act;
    case MonState::kHttRestoreMon1:
      act = {Action::Kind::kSendHttCfg, 0u, 1u, true, false};
      return act;
    case MonState::kStopPending:
      if (!vdevStarted) {
        state = vdevUp ? MonState::kDownPending : MonState::kDeletePending;
        act.kind = vdevUp ? Action::Kind::kSendVdevDown : Action::Kind::kSendVdevDelete;
        return act;
      }
      if (!cmdInFlight) {
        act.kind = Action::Kind::kSendVdevStop;
        return act;
      }
      if (nowMs >= cmdSentAtMs + timeoutMs) {
        cmdInFlight = false;
        vdevStarted = false;
        state = vdevUp ? MonState::kDownPending : MonState::kDeletePending;
        act.kind = vdevUp ? Action::Kind::kSendVdevDown : Action::Kind::kSendVdevDelete;
      }
      return act;
    case MonState::kDownPending:
      if (!vdevUp) {
        state = vdevCreated ? MonState::kDeletePending : MonState::kOff;
        if (state == MonState::kDeletePending) act.kind = Action::Kind::kSendVdevDelete;
        return act;
      }
      act.kind = Action::Kind::kSendVdevDown;
      return act;
    case MonState::kDeletePending:
      if (!vdevCreated) {
        const bool toFail = teardownToFail;
        forceOff();
        if (toFail) state = MonState::kFailed;
        return act;
      }
      act.kind = Action::Kind::kSendVdevDelete;
      return act;
    case MonState::kDeleting:
      if (nowMs >= cmdSentAtMs + timeoutMs) {
        const bool toFail = teardownToFail;
        forceOff();
        if (toFail) state = MonState::kFailed;
      }
      return act;
    case MonState::kFailed:
    default:
      return act;
    }
  }

  void onCommandSent(const Action &act, uint64_t nowMs)
  {
    switch (act.kind) {
    case Action::Kind::kSendVdevCreate:
      vdevCreated = true;
      ++creates;
      settleUntilMs = nowMs + kMonSettleMs;
      state = MonState::kVdevSettle;
      break;
    case Action::Kind::kSendVdevStart:
      cmdInFlight = true;
      cmdSentAtMs = nowMs;
      ++starts;
      break;
    case Action::Kind::kSendVdevUp:
      vdevUp = true;
      state = MonState::kHttCfgHost0;
      break;
    case Action::Kind::kSendHttCfg:
      if (act.enableAwdl) {
        httEnabled = true;
        ++httCfgSent;
        if (state == MonState::kHttCfgHost0) state = MonState::kHttCfgHost1;
        else if (state == MonState::kHttCfgHost1) state = MonState::kHttCfgMon0;
        else if (state == MonState::kHttCfgMon0) state = MonState::kHttCfgMon1;
        else if (state == MonState::kHttCfgMon1) state = MonState::kActive;
      } else {
        ++httRestoreSent;
        if (state == MonState::kHttRestoreHost0) state = MonState::kHttRestoreHost1;
        else if (state == MonState::kHttRestoreHost1) state = MonState::kHttRestoreMon0;
        else if (state == MonState::kHttRestoreMon0) state = MonState::kHttRestoreMon1;
        else if (state == MonState::kHttRestoreMon1) {
          httEnabled = false;
          state = vdevStarted ? MonState::kStopPending : (vdevUp ? MonState::kDownPending : MonState::kDeletePending);
        }
      }
      break;
    case Action::Kind::kSendVdevStop:
      cmdInFlight = true;
      cmdSentAtMs = nowMs;
      break;
    case Action::Kind::kSendVdevDown:
      vdevUp = false;
      state = MonState::kDeletePending;
      break;
    case Action::Kind::kSendVdevDelete:
      cmdInFlight = true;
      cmdSentAtMs = nowMs;
      ++deletes;
      state = MonState::kDeleting;
      break;
    case Action::Kind::kNone:
    default:
      break;
    }
  }

  void onCommandFailed(const Action &act, uint64_t nowMs)
  {
    cmdInFlight = false;
    (void)nowMs;
    if (act.kind == Action::Kind::kSendVdevCreate || act.kind == Action::Kind::kSendVdevStart ||
        act.kind == Action::Kind::kSendVdevUp) {
      teardownToFail = true;
      if (vdevUp) state = MonState::kDownPending;
      else if (vdevCreated) state = MonState::kDeletePending;
      else state = MonState::kFailed;
      return;
    }
    if (act.kind == Action::Kind::kSendHttCfg) {
      ++httFailed;
      if (act.enableAwdl) {
        teardownToFail = true;
        state = httEnabled ? MonState::kHttRestoreHost0
                           : (vdevStarted ? MonState::kStopPending : MonState::kDeletePending);
      } else {
        if (state == MonState::kHttRestoreHost0) state = MonState::kHttRestoreHost1;
        else if (state == MonState::kHttRestoreHost1) state = MonState::kHttRestoreMon0;
        else if (state == MonState::kHttRestoreMon0) state = MonState::kHttRestoreMon1;
        else {
          httEnabled = false;
          state = vdevStarted ? MonState::kStopPending : (vdevUp ? MonState::kDownPending : MonState::kDeletePending);
        }
      }
      return;
    }
    if (act.kind == Action::Kind::kSendVdevStop) {
      vdevStarted = false;
      state = vdevUp ? MonState::kDownPending : MonState::kDeletePending;
    } else if (act.kind == Action::Kind::kSendVdevDown) {
      vdevUp = false;
      state = MonState::kDeletePending;
    } else if (act.kind == Action::Kind::kSendVdevDelete) {
      const bool toFail = teardownToFail;
      forceOff();
      if (toFail) state = MonState::kFailed;
    }
  }
};

inline bool sw2wbmPlan(CeRing &r, Arena &arena)
{
  uint64_t tpBus = 0u;
  uint8_t *tp = arenaAlloc(arena, 4u, &tpBus);
  if (!tp) return false;
  uint32_t index = 0u;
  return dpdetail::plan(r, arena, kSw2WbmEntries, kSw2WbmEntryWords, kSw2WbmR0, kSw2WbmR2, 0u,
                        tp, tpBus, index);
}

inline void sw2wbmProgram(Dp &dp, const ChipIo &io, CeRing &r)
{
  dpdetail::program(dp, io, r, true, false);
}

inline bool sw2wbmReturnLinkDesc(Dp &dp, const ChipIo &io, CeRing &r, uint64_t paddr, uint32_t cookie)
{
  if (!r.va || !r.entries || !paddr) return false;
  const uint32_t theirs = dpdetail::slotOf(r, dpdetail::load(r.theirs));
  const uint32_t next = (r.ours + 1u) % r.entries;
  if (next == theirs) return false;
  uint8_t *e = r.va + r.ours * r.words * 4u;
  dpdetail::put32(e + 0u, uint32_t(paddr & 0xffffffffu));
  dpdetail::put32(e + 4u, uint32_t((paddr >> 32u) & 0xffu) | (kDpRbmIdleDescDev0 << 8u) |
                              ((cookie & 0xfffffu) << 12u));
  dpdetail::put32(e + 8u, kWbmRelInfo0SwIdleMsduLink);
  for (uint32_t w = 3u; w < 8u; ++w) dpdetail::put32(e + w * 4u, 0u);
  r.ours = next;
  dmaWmb();
  dpdetail::write(dp, io, r.r2, r.ours * r.words);
  return true;
}

inline bool monitorErrPending(const HttRx &rx)
{
  if (!rx.errDstOwned) return false;
  const HttRing &errors = rx.ring[kHttErrDst];
  return errors.announced && errors.va && errors.entries &&
         errors.ours != httdetail::slotOf(errors, dpdetail::load(errors.head));
}

// Only the access point's complete unicast QoS frames can advance a
// station receive window. Neither a raw AWDL frame nor another peer's
// packet may select a station queue.
inline bool stationQos(const uint8_t *desc, const uint8_t *own, const uint8_t *ap,
                       uint32_t peer, uint32_t &tid, uint16_t &sn)
{
  if (!desc || !own || !ap || peer > 0xffffu || peer != getLe16(desc + kRxDescPeerId)) return false;
  const uint32_t flags = dpdetail::get32(desc + kRxMpduInfo4);
  constexpr uint32_t need = kRxMpduHeaderValid | 0x80u;
  if ((flags & need) != need || !(getLe16(desc + kRxMpduInfo3) & kRxMpduAstValid) ||
      desc[kRxMpduFc] != 0x88u || (desc[kRxMpduFc + 1u] & 7u) != 2u ||
      (desc[kRxMpduSeqCtrl] & 15u) || (desc[kRxMpduQos] & 0x80u) ||
      !bytesEqual(desc + kRxMpduAddr1, own, 6u) || !bytesEqual(desc + kRxMpduAddr2, ap, 6u)) return false;
  tid = desc[kRxMpduQos] & 15u;
  sn = getLe16(desc + kRxMpduSeqCtrl) >> 4;
  return tid < 8u;
}

template <class DeliverEth, class OnRaw>
inline PIANO_AWDL_ENG_NOINLINE uint32_t drainMonitorErrDst(Dp &dp, HttRx &rx, const ChipIo &io,
                                                            CeRing &sw2wbm, MonitorVdevEngine &mon,
                                                            ReinjectDedup &dedup, uint64_t nowMs,
                                                            DeliverEth deliverEth, OnRaw onRaw,
                                                            void (*onStation)(const uint8_t *) = nullptr)
{
  HttRing &errors = rx.ring[kHttErrDst];
  if (!errors.announced || !errors.va || !errors.entries || !dp.linkVa) return 0u;
  const uint32_t head = httdetail::slotOf(errors, dpdetail::load(errors.head));
  uint32_t processed = 0u;
  bool moved = false;

  while (errors.ours != head && processed < kMonMaxErrDrain) {
    const uint8_t *ent = errors.va + errors.ours * errors.entryWords * 4u;
    uint64_t curPaddr = dpdetail::addrOf(ent);
    uint32_t curCookie = dpdetail::cookieOf(ent);
    const uint32_t info1 = dpdetail::get32(ent + 24u);
    const uint32_t pushReason = info1 & 0x3u;
    const uint32_t rxdmaErr = (info1 >> 2u) & 0x1fu;
    const uint16_t mpduSeq = uint16_t((info1 >> 19u) & 0xfffu);
    const bool dropMpdu = (pushReason == 0u) &&
                          (rxdmaErr == kRxdmaEcodeOverflow || rxdmaErr == kRxdmaEcodeMpduLen ||
                           rxdmaErr == kRxdmaEcodeFlushReq);

    errors.ours = (errors.ours + 1u) % errors.entries;
    moved = true;
    ++processed;
    ++mon.errEntries;
    ++rx.errorsSeen;
    if (dropMpdu) ++mon.errDrops;

    uint32_t hops = 0u;
    while (curPaddr && curCookie < dp.linkDescs &&
           curPaddr == dp.linkBus + uint64_t(curCookie) * kDpLinkDescBytes &&
           hops < kMonMaxLinkChain) {
      ++hops;
      ++mon.errLinks;
      const uint8_t *link = dp.linkVa + uint64_t(curCookie) * kDpLinkDescBytes;
      const uint64_t nextPaddr = dpdetail::addrOf(link + 4u);
      const uint32_t nextCookie = dpdetail::cookieOf(link + 4u);

      for (uint32_t m = 0u; m < kDpMsdusPerLink; ++m) {
        const uint8_t *info = link + kDpLinkMsduAt + m * kDpLinkMsduBytes;
        const uint64_t bufBus = dpdetail::addrOf(info);
        if (!bufBus) break;
        const uint32_t bufCookie = dpdetail::cookieOf(info);
        const uint32_t msduInfo0 = dpdetail::get32(info + 8u);
        ++mon.errBufs;
        if (bufCookie + 1u >= kRxRefillEntries || bufBus != rx.refillBus[bufCookie] || !rx.refillVa[bufCookie]) {
          continue;
        }
        if (!dropMpdu) {
          const uint8_t *va = rx.refillVa[bufCookie];
          const uint32_t info5 = dpdetail::get16(va + kRxDescInfo5);
          const uint32_t info10 = dpdetail::get32(va + kRxDescInfo10);
          const uint32_t info11 = dpdetail::get32(va + kRxDescInfo11);
          const uint32_t info13 = dpdetail::get32(va + kRxDescInfo13);
          const uint32_t info14 = dpdetail::get32(va + kRxDescInfo14);
          const uint32_t decap = (info11 >> kRxDescDecapShift) & kRxDescDecapMask;

          if (decap == kRxDecapEthernet && (info14 & kRxDescMsduDone)) {
            bool dup = false;
            if (!(info13 & kRxDescMcbc)) {
              const uint16_t peerId = uint16_t(dpdetail::get16(va + kRxDescPeerId));
              const uint8_t tid = uint8_t((dpdetail::get32(va + kRxDescMpduInfo2) >> kRxDescTidShift) & kRxDescTidMask);
              dup = dedup.isDuplicate(peerId, tid, mpduSeq, nowMs);
            }
            if (dup) {
              ++mon.reinjectDup;
            } else if (dpdetail::deliverBuffer(dp, va, (info5 & kRxDescFirstMsdu) != 0u,
                                               (info5 & kRxDescLastMsdu) != 0u, false, deliverEth)) {
              ++mon.reinjectOk;
              if (onStation && !(info13 & kRxDescMcbc)) onStation(va);
            }
          } else if ((decap == kRxDecapRaw || decap == kRxDecapNativeWifi) && !(info13 & kRxDescFcsErrBit)) {
            const uint32_t pad = (info5 >> kRxDescL3PadShift) & kRxDescL3PadMask;
            uint32_t len = info10 & kRxDescMsduLenMask;
            if (!len) len = (msduInfo0 >> kDpMsduLenShift) & kDpMsduLenMask;
            if (len >= kDot11HeaderBytes && kRxDescBytes + pad + len <= kRxBufferBytes) {
              if (decap == kRxDecapRaw && len > 4u) len -= 4u;
              if (len >= kDot11HeaderBytes) {
                const uint8_t *frame = va + kRxDescBytes + pad;
                if (!dp.directRx || !dp.directRx(va, frame, len, decap, true))
                  onRaw(frame, len, dpdetail::get32(va + kRxDescInfo12));
                ++mon.rawToAwdl;
              }
            }
          }
        }
        (void)httRefillReturn(rx, bufCookie, bufBus);
      }

      if (sw2wbmReturnLinkDesc(dp, io, sw2wbm, curPaddr, curCookie)) ++mon.sw2wbmReturned;
      else ++mon.sw2wbmFull;

      curPaddr = nextPaddr;
      curCookie = nextCookie;
    }
  }

  if (rx.returnCount) (void)httRefillFlush(rx);
  if (moved) {
    dmaMb();
    httdetail::store(errors.tail, errors.ours * errors.entryWords);
  }
  return processed;
}

inline uint32_t buildAwdlMgmtTx(WmiWriter &w, uint8_t *buf, uint32_t cap, uint32_t vdevId,
                                uint32_t descId, uint32_t freqMhz, uint64_t busAddr,
                                const uint8_t *frame, uint32_t frameBytes)
{
  if (!frame || frameBytes < 30u || !busAddr) return 0u;
  MgmtTx tx;
  tx.vdevId = vdevId;
  tx.descId = descId;
  tx.freq = freqMhz;
  tx.bus = busAddr;
  tx.frame = frame;
  tx.bytes = frameBytes;
  return assocBuildMgmtTx(w, buf, cap, tx);
}

// Explicitly selected 5 GHz diagnostic modes. Only use the data WMI
// command inside a data-enabled ROC with a known peer. Neither discovery
// frames nor group traffic use the rate selection below.
constexpr uint32_t kOffchanOfdm24 = 1, kOffchanHtMcs5 = 2, kOffchanVhtMcs8 = 3;

// The radio has finite management resources in addition to HTC credits.
// Keep the ordinary setting at zero. The next two bits independently
// bound the DMA pipeline for latency/throughput comparison on hardware.
struct TxPolicy {
  uint8_t rate = 0;
  bool useMgmtQueue = false;
  bool qos = false;
  bool rxTwoStreams = false;
  bool rxAmpdu64 = false;
  uint8_t depth = kAwdlTxPipelineSlots;

  bool advertiseHt2(unsigned chains) const { return rxTwoStreams && chains == 2u; }
};

inline bool decodeTxPolicy(uint32_t mode, TxPolicy &out)
{
  const uint32_t channel = mode & 7u;
  if (mode >= 256u || (mode & 192u) == 128u || channel > 6u) return false;
  out.useMgmtQueue = channel > kOffchanVhtMcs8;
  out.rate = uint8_t(out.useMgmtQueue ? channel - kOffchanVhtMcs8 : channel);
  out.qos = (mode & 8u) != 0;
  out.rxTwoStreams = (mode & 64u) != 0;
  out.rxAmpdu64 = (mode & 128u) != 0;
  const uint32_t depth = (mode >> 4) & 3u;
  out.depth = depth ? uint8_t(1u << (depth - 1u)) : uint8_t(kAwdlTxPipelineSlots);
  return true;
}

inline bool allowOffchanData(const awdlp2a::WmiP2pCaps &caps, const RegChannel &channel,
                             uint8_t profile, bool peerPresent)
{
  return caps.offchanTxWmi && caps.offchanDataTid && peerPresent && profile == kRocProfileFull &&
         channel.allowed && !channel.radar && !channel.passive && channel.maxBwMhz >= 20u &&
         channel.powerDbm >= 0 && channel.freq >= 5000u && isSocialFreq(channel.freq);
}

inline uint32_t buildAwdlOffchanData(WmiWriter &w, uint8_t *buf, uint32_t cap, uint32_t mode,
                                     uint32_t descId, uint32_t freqMhz, uint64_t busAddr,
                                     const uint8_t *frame, uint32_t frameBytes, bool useMgmtQueue = false,
                                     uint32_t txStreams = 1u, uint32_t rfChains = 0u, int32_t regPowerDbm = 0,
                                     bool pair = false, unsigned parts = 2u, bool isolated = false,
                                     bool dataSeries = false)
{
  // The two WMI commands have different completion events. Only a
  // separately selected raw data series may use the data command for
  // an aggregate. An ordinary data request cannot opt into this path.
  if (dataSeries != (pair && !useMgmtQueue)) return 0;
  if (isolated != (pair && parts > AwdlTxPair::kWindowParts)) return 0;
  if (isolated && ((busAddr & (AwdlTxPair::kIsolatedBytes - 1u)) ||
                   busAddr > ~uint64_t(0) - AwdlTxPair::kIsolatedBytes)) return 0;
  if (pair && (mode != kOffchanVhtMcs8 || txStreams != 2u || rfChains != 2u ||
               (busAddr & 4095u) || busAddr > ~uint64_t(0) - (parts > 2 ? 2u : 1u) * kAwdlPairDmaBytes)) return 0;
  if (!(pair ? AwdlTxPair::valid(frame, frameBytes, parts) : isAwdlDataFrame(frame, frameBytes)) || (frame[4] & 1u) || !busAddr ||
      frameBytes > (pair ? AwdlTxPair::limit(parts) : kAwdlTxDmaSlotBytes) || !isSocialFreq(freqMhz) || freqMhz < 5000u ||
      descId < kTxDescBase || descId > (kTxDescBase | kTxDescSeqMask)) return 0;
  // Default arguments preserve legacy single-stream 0 dBm host test vectors;
  // live hardware callers pass regulatory power (0.5 dBm units), active RF
  // chain mask, and 2x2 MIMO spatial stream selection within QCC2072's
  // single-MCS / single-NSS WAL off-channel target rule.
  uint32_t mcs = 0, preamble = 0;
  switch (mode) {
    case kOffchanOfdm24: mcs = 1u << 8; preamble = 1u; break;
    case kOffchanHtMcs5: mcs = 1u << 5; preamble = 1u << 2; break;
    case kOffchanVhtMcs8: mcs = 1u << 8; preamble = 1u << 3; break;
    default: return 0;
  }
  const int32_t clampedDbm = regPowerDbm > 20 ? 20 : regPowerDbm;
  const uint32_t pwrHalfDbm = clampedDbm > 0 ? (uint32_t(clampedDbm * 2) & 0xffu) : 0u;
  const uint32_t nssMask = (mode == kOffchanVhtMcs8 && txStreams >= 2u) ? 2u : 1u;
  const uint32_t retries = (rfChains > 0u || clampedDbm > 0) ? 7u : 3u;
  const uint32_t chainMask = rfChains >= 2u ? 3u : (rfChains == 1u ? 1u : 0u);
  OffchanTxParams txp;
  txp.useMgmtQueue = useMgmtQueue;
  txp.rate = pwrHalfDbm | (mcs << 8) | (nssMask << 20) | (retries << 28);
  txp.format = chainMask | (4u << 8) | (preamble << 15) | (1u << 20);
  MgmtTx tx;
  tx.vdevId = kAwdlVdevId;
  tx.descId = descId;
  tx.freq = freqMhz;
  tx.bus = busAddr;
  tx.frame = frame;
  tx.bytes = frameBytes;
  return assocBuildFrameTx(w, buf, cap, tx, &txp);
}

// First inbound TCP open per interface activation. Only elapsed times
// and counts are retained. Concurrent clients cannot be distinguished,
// so compare the first times only in a controlled single-peer test.
struct OpeningStats {
  struct Mark {
    uint32_t count = 0, first = 0;
    void add(uint32_t tick)
    {
      if (!tick) return;
      if (!count) first = tick;
      if (count != ~0u) ++count;
    }
  };
  uint64_t start = 0;
  uint32_t session = 0;
  Mark ns, na, syn, queued, posted, ok, fail;
  // Ordinary large data commands in this activation. Elapsed ticks only.
  // Retries are separate commands. A wireless success does not establish
  // that the peer received the payload at the TCP layer.
  struct Bulk {
    Mark queued, posted, ok, fail, paused;
    uint32_t beforeGroup = 0, noAck = 0, discard = 0, retried = 0;
    uint32_t entry = 0, edge = 0, recent = 0, stale = 0, unseen = 0;
    uint32_t run = 0, longest = 0, firstRecovery = 0;
    uint32_t lastProof = 0, proofScan = 0;
    uint64_t proofDwell = 0;
    bool grouped = false;
    // A loss can precede the first usable feedback in a new dwell.
    // Avoid immediately filling the radio with more ordinary data for
    // the absent peer. This only defers selection of the queue head.
    // It cannot clear a radio error, change its timeout or release data.
    uint32_t lastMiss = 0, heldMiss = 0;
    uint32_t checks = 0, serial = 0, holds = 0, episodes = 0, latest = 0;

    bool defer(uint32_t at, uint32_t mapped, uint32_t scan, uint64_t dwell, bool pending)
    {
      if (!mapped || mapped > at || !dwell || at == ~0u) return false;
      if (checks == ~0u) return false;
      ++checks;
      const bool missing = run && lastMiss >= mapped && lastMiss <= at;
      if (age(at, scan, dwell) == 1u && lastProof >= mapped &&
          (!missing || lastProof > lastMiss)) return false;
      if (missing && at - lastMiss < (run > 1u ? 48u : 16u)) {
        ++holds;
        if (heldMiss != lastMiss) {
          ++episodes;
          heldMiss = lastMiss;
        }
        if (at - lastMiss > latest) latest = at - lastMiss;
        return true;
      }
      // With no current proof let the first frame go immediately and
      // wait only for the normal radio event. Waiting for a TCP ACK
      // here could prevent transmission of a second TCP segment.
      if (pending) ++serial;
      return pending;
    }

    void proof(uint32_t at, uint32_t scan, uint64_t dwell)
    {
      if (!at || !dwell) return;
      lastProof = at;
      proofScan = scan;
      proofDwell = dwell;
    }

    // Classify at submission. Subsequent RX, a foreign-channel close
    // and a change of dwell cannot alter this sample retroactively.
    uint8_t age(uint32_t at, uint32_t scan, uint64_t dwell) const
    {
      if (!lastProof || at < lastProof || proofScan != scan || proofDwell != dwell) return 0;
      return at - lastProof < 12u ? 1u : 2u;
    }

    void result(uint32_t t, uint32_t status, uint8_t proofAge, bool head, bool tail, bool retry)
    {
      if (!t) return;
      if (status == kWmiMgmtTxStatusOk) {
        ok.add(t);
        if (run && !firstRecovery) firstRecovery = t;
        run = 0;
        return;
      }
      if (fail.count == ~0u) return;
      fail.add(t);
      lastMiss = (status == 1u || status == 3u) ? t : 0u;
      beforeGroup += !grouped;
      noAck += status == 3u;
      discard += status == 1u;
      retried += retry;
      entry += head;
      edge += tail;
      recent += proofAge == 1u;
      stale += proofAge == 2u;
      unseen += !proofAge;
      if (++run > longest) longest = run;
    }
  } bulk;
  // First synchronized peer, compatible 5 GHz schedule, optional early
  // schedule start and first observed escalation. All local ticks.
  uint32_t synced = 0, common = 0, early = 0, active = 0;
  uint32_t waitMs = 0, dwellMs = 0;
  uint64_t nextCheck = 0;
  void begin(uint64_t now)
  {
    const uint32_t next = session + 1u;
    *this = {};
    session = next ? next : 1u;
    start = now;
  }
  // Milliseconds since enable, plus one. Zero means no observation.
  uint32_t tick(uint64_t now) const
  {
    if (!session || now < start) return 0;
    return now - start < 0xfffffffeu ? uint32_t(now - start) + 1u : ~0u;
  }
  static bool ipv6(const uint8_t *f, uint32_t n)
  {
    return f && n >= 54u && n <= kAwdlEthMax && f[12] == 0x86u && f[13] == 0xddu &&
           (f[14] >> 4) == 6u && uint32_t(f[18])*256u + f[19] == n - 54u;
  }
  static bool open(const uint8_t *f, uint32_t n, bool response)
  {
    return n >= 74u && n <= 114u && ipv6(f, n) && !(f[0] & 1u) && !(f[6] & 1u) && f[20] == 6u &&
           (f[54] | f[55]) && (f[56] | f[57]) && (f[66] & 15u) == 0u &&
           (f[66] >> 4) * 4u == n - 54u && (f[67] & 0x3fu) == (response ? 0x12u : 2u);
  }
  void packet(const uint8_t *f, uint32_t n, bool tx, uint64_t now)
  {
    if (!session || n > 256u || !ipv6(f, n)) return;
    if (f[20] == 58u && n >= 78u && f[21] == 255u && !f[55]) {
      if (tx && f[54] == 136u) na.add(tick(now));
      if (!tx && f[54] == 135u) ns.add(tick(now));
    } else if (open(f, n, tx)) {
      (tx ? queued : syn).add(tick(now));
    }
  }
};

// ---- P2P Time-Sliced ROC Engine (vdev 1) ----
struct P2pRocEngine {
  struct Action {
    enum class Kind : uint8_t {
      kNone = 0,
      kSendVdevCreate = 1,
      kSendRocStart = 2,
      kSendRocStop = 3,
      kSendPsfTx = 4,
      kSendVdevDelete = 5,
      kSendUserTx = 6,
      kSendMifTx = 7,
    };
    Kind kind = Kind::kNone;
    uint32_t freqMhz = 0;
    uint32_t dwellMs = 0;
    uint32_t scanId = 0;
    uint32_t descId = 0;
    uint32_t userSeq = 0;
    uint16_t dot11Seq = 0;
    uint16_t txCounter = 0;
    uint16_t awSeq = 0;
    uint8_t channel = 0;
    uint8_t socialIdx = 0;
    uint8_t flagProfile = kRocProfileFull;
    uint8_t txSlot = 0;
    PreemptReason stopReason = PreemptReason::kNone;
    bool stopIsTimeout = false;
  };

  struct TickContext {
    uint32_t wantedMode = kModeOff;
    bool staAssociated = false;
    bool hasTxBuf = false;
    bool hasUserTx = false;
    bool discoveryBoost = false;
    bool hasActivePeers = false;
    bool escalated = false;
    bool staHighThroughput = false;
    bool staBulkTransfer = false;
    uint8_t rxSocialMask = kAllSocialMask;
    uint8_t txSocialMask = 0u;
    uint8_t staSocialIdx = 0xffu;
    uint8_t syncDueKind = NW_AWDL_SYNC_NONE;
    uint8_t maxTxInFlight = uint8_t(kAwdlTxPipelineSlots);
    PreemptReason preempt = PreemptReason::kNone;
    uint32_t userTxFreq = 0u;
    uint32_t userTxSeq = 0u;
    uint32_t protoSlotFreqMhz = 0u;
    uint32_t slotDwellMs = 0u;
    uint32_t peerWaitMs = 0u;
    bool peerReadyNow = false;
    bool peerOffChan = false;
    uint64_t nowMs = 0;
  };

  struct TxFlightSlot {
    bool active = false;
    uint32_t descId = 0u;
    uint32_t userSeq = 0u;
    uint64_t sentAtMs = 0u;
    bool offchan = false;
    bool rateRequested = false;
    bool large = false;
    bool retried = false;
    bool paired = false;
    bool openReply = false;
    uint8_t proofAge = 0;
    bool entry = false;
    uint32_t bulkSession = 0;
    uint16_t dot11Bytes = 0u;
    uint64_t dataSentUs = 0u; // Nonzero only on a successfully submitted data packet.
  };

  RocState state = RocState::kDisabled;
  bool macReady = false;
  bool teardownWanted = false;
  bool urgentTeardown = false;
  bool psfSentThisRoc = false;
  bool txInFlight = false;
  bool lastStaAssoc = false;

  uint8_t p2pMac[6] = {};
  uint8_t socialCursor = 0;
  uint8_t activeSocialIdx = 0;
  uint8_t preferredSocialIdx = 0xffu;
  uint8_t rocFlagProfile = kRocProfileFull;
  uint8_t consecStartFails = 0;
  uint8_t lastSubtype = 0;
  uint8_t lastTlvCount = 0;
  uint8_t lastSa[6] = {};

  uint16_t dot11Seq = 1u;
  uint16_t txCounter = 1u;
  uint16_t awSeq = 0u;

  uint32_t dwellMs = kDefaultDwellMs;
  uint32_t activeDwellMs = kDefaultDwellMs;
  uint32_t lastPacingGapMs = NW_AWDL_ROC_DISCOVERY_GAP_MS;
  uint32_t activeFreqMhz = 0;
  uint32_t currentScanId = 0;
  uint32_t scanSeq = 0;
  uint32_t txSeq = 0;
  uint32_t lastTxDescId = 0;
  uint32_t syncTxDescId = 0;
  uint32_t activeUserTxDescId = 0;
  uint32_t activeUserTxSeq = 0;
  uint8_t txInFlightCount = 0;
  TxFlightSlot txSlots[kAwdlTxPipelineSlots] = {};

  uint64_t vdevSettleUntilMs = 0;
  uint64_t nextRocAtMs = 0;
  uint64_t rocDeadlineMs = 0;
  uint64_t dwellEndMs = 0;
  bool foreignOpen = false;
  uint64_t stopSentAtMs = 0;
  uint64_t deleteSentAtMs = 0;
  uint64_t lastPsfTxMs = 0;
  uint64_t lastMifTxMs = 0;
  uint64_t lastCh6RocMs = 0;
  uint64_t txSentAtMs = 0;
  uint64_t preferredUntilMs = 0;

  uint32_t vdevCreates = 0;
  uint32_t vdevDeletes = 0;
  uint32_t vdevDeleteResp = 0;
  uint32_t vdevDeleteTimeouts = 0;
  uint32_t rocStarts = 0;
  uint32_t rocOnChan = 0;
  uint32_t rocCompleted = 0;
  uint32_t rocStopsSent = 0;
  uint32_t rocPreempted = 0;
  uint32_t rocFwPreempted = 0;
  uint32_t rocStartFailed = 0;
  uint32_t rocProfileFallbacks = 0;
  uint32_t rocTimeouts = 0;
  uint32_t staleScanEvents = 0;
  uint32_t cmdFailures = 0;
  uint32_t quiesceTimeouts = 0;
  uint32_t ch6Throttled = 0;
  uint32_t txSent = 0;
  uint32_t txAcked = 0;
  uint32_t txFailed = 0;
  uint32_t txTimeouts = 0;
  uint32_t txStale = 0, dataTimeouts = 0;
  uint32_t dataOk = 0, dataFailed = 0, dataBusy = 0;
  uint32_t dataDiscard = 0, dataNoAck = 0, dataLarge = 0, dataFast = 0;
  uint64_t dataLargeUs = 0, rateCompletionUs = 0;
  struct TxRateReport {
    uint32_t missing = 0, unknown = 0, known = 0, lastKbps = 0, lastPhy = 0;
    uint64_t kbpsSum = 0, retries = 0;
    void record(const MgmtTxComplete &c)
    {
      if (!c.hasRateInfo) { ++missing; return; }
      if (!c.rateKbps || c.rateKbps > 1000000u) { ++unknown; return; }
      ++known;
      lastKbps = c.rateKbps;
      lastPhy = c.phy;
      kbpsSum += c.rateKbps;
      retries += c.retries;
    }
  } txPhy;
  uint32_t offchanSent = 0, offchanOk = 0, offchanFail = 0, offchanTimeout = 0;
  uint32_t offchanDiscard = 0, offchanNoAck = 0, offchanStreak = 0;
  uint64_t offchanPauseUntilUs = 0;
  uint32_t dataNoCredit = 0, dataPeakFlight = 0;
  uint64_t dataCompletionUs = 0;
  uint32_t dataSlow = 0; // Firmware completion took at least 2 ms.
  OpeningStats opens;

  void reset() { *this = P2pRocEngine{}; }

  bool configure(const uint8_t primaryMac[6], uint32_t reqDwellMs = kDefaultDwellMs)
  {
    if (!deriveP2pMac(primaryMac, 1u, p2pMac)) {
      macReady = false;
      return false;
    }
    dwellMs = (reqDwellMs < kMinDwellMs) ? kMinDwellMs : (reqDwellMs > kMaxDwellMs ? kMaxDwellMs : reqDwellMs);
    macReady = true;
    return true;
  }

  void setDirectMac(const uint8_t mac[6], uint32_t reqDwellMs = kDefaultDwellMs)
  {
    if (!mac || !wmiMacUsable(mac)) return;
    piano_awdl_memcpy(p2pMac, mac, 6u);
    dwellMs = (reqDwellMs < kMinDwellMs) ? kMinDwellMs : (reqDwellMs > kMaxDwellMs ? kMaxDwellMs : reqDwellMs);
    macReady = true;
  }

  bool isActive() const { return state != RocState::kDisabled; }
  bool isRocActive() const
  {
    return state == RocState::kRocStarting || state == RocState::kRocOnChannel || state == RocState::kRocStopping;
  }

  // A scan can still be active after leaving the foreign channel. The
  // extra firmware grace period is for the completion event only.
  bool canSend(uint64_t nowMs, uint32_t reserveMs = 0) const
  {
    return state == RocState::kRocOnChannel && foreignOpen && nowMs < dwellEndMs &&
           dwellEndMs - nowMs > reserveMs;
  }

  uint32_t nextDescId() const
  {
    // The wire sequence is only seven bits. Do not alias an old outstanding
    // DMA buffer when younger frames have cycled through the entire range.
    static_assert(kAwdlTxPipelineSlots < kTxDescSeqMask, "descriptor namespace");
    for (uint32_t i = 1u; i <= kAwdlTxPipelineSlots + 1u; ++i) {
      const uint32_t id = kTxDescBase | ((txSeq + i) & kTxDescSeqMask);
      bool busy = false;
      for (const auto &slot : txSlots)
        if (slot.active && slot.descId == id) { busy = true; break; }
      if (!busy) return id;
    }
    return 0u; // Unreachable with fewer slots than IDs.
  }

  void clearRocState()
  {
    currentScanId = 0u;
    activeFreqMhz = 0u;
    dwellEndMs = 0;
    foreignOpen = false;
    psfSentThisRoc = false;
  }

  void clearTxFlights()
  {
    for (uint32_t i = 0u; i < kAwdlTxPipelineSlots; ++i) txSlots[i] = TxFlightSlot{};
    txInFlightCount = 0u;
    txInFlight = false;
    lastTxDescId = 0u;
    syncTxDescId = 0u;
    activeUserTxDescId = 0u;
    activeUserTxSeq = 0u;
  }

  uint8_t clampTxLimit(uint8_t limit) const
  {
    if (limit == 0u) return 1u;
    return limit > uint8_t(kAwdlTxPipelineSlots) ? uint8_t(kAwdlTxPipelineSlots) : limit;
  }

  uint8_t findFreeTxSlot(uint8_t limit = uint8_t(kAwdlTxPipelineSlots)) const
  {
    const uint8_t eff = clampTxLimit(limit);
    if (txInFlightCount >= eff) return 0xffu;
    for (uint8_t i = 0u; i < eff; ++i) {
      if (!txSlots[i].active) return i;
    }
    return 0xffu;
  }

  bool hasFreeTxSlot(uint8_t limit = uint8_t(kAwdlTxPipelineSlots)) const
  {
    return findFreeTxSlot(limit) < uint8_t(kAwdlTxPipelineSlots);
  }

  void expireTimedOutTx(uint64_t nowMs)
  {
    bool hadSlotEntry = false;
    bool anySlotActive = false;
    for (uint32_t i = 0u; i < kAwdlTxPipelineSlots; ++i) {
      if (!txSlots[i].active) continue;
      hadSlotEntry = true;
      if (nowMs >= txSlots[i].sentAtMs + kTxTimeoutMs) {
        if (txSlots[i].dataSentUs) ++dataTimeouts;
        if (txSlots[i].rateRequested) ++offchanTimeout;
        if (txSlots[i].descId == syncTxDescId) syncTxDescId = 0u;
        if (txSlots[i].descId == activeUserTxDescId) {
          activeUserTxDescId = 0u;
          activeUserTxSeq = 0u;
        }
        txSlots[i] = TxFlightSlot{};
        if (txInFlightCount > 0u) --txInFlightCount;
        ++txTimeouts;
      } else {
        anySlotActive = true;
      }
    }
    if (hadSlotEntry) {
      txInFlight = anySlotActive;
    } else if (txInFlight && txInFlightCount == 0u && nowMs >= txSentAtMs + kTxTimeoutMs) {
      txInFlight = false;
      syncTxDescId = 0u;
      activeUserTxDescId = 0u;
      activeUserTxSeq = 0u;
      ++txTimeouts;
    }
  }

  void recordTxSlotSent(uint8_t slot, uint32_t descId, uint32_t userSeq, bool isSync, uint64_t nowMs)
  {
    const uint8_t idx = slot < uint8_t(kAwdlTxPipelineSlots) ? slot : 0u;
    if (!txSlots[idx].active) ++txInFlightCount;
    txSlots[idx].active = true;
    txSlots[idx].descId = descId;
    txSlots[idx].userSeq = userSeq;
    txSlots[idx].sentAtMs = nowMs;
    txSlots[idx].dataSentUs = 0u;
    txSlots[idx].offchan = false;
    txSlots[idx].rateRequested = false;
    txSlots[idx].large = false;
    txSlots[idx].retried = false;
    txSlots[idx].paired = false;
    txSlots[idx].dot11Bytes = 0u;
    // onCommandSent increments the full sequence after reserving this ID.
    txSeq += (descId - (txSeq + 1u)) & kTxDescSeqMask;
    txInFlight = true;
    lastTxDescId = descId;
    txSentAtMs = nowMs;
    if (isSync) {
      syncTxDescId = descId;
    } else {
      activeUserTxDescId = descId;
      activeUserTxSeq = userSeq;
    }
  }

  void forceDisabled()
  {
    state = RocState::kDisabled;
    teardownWanted = false;
    urgentTeardown = false;
    clearTxFlights();
    clearRocState();
  }

  uint8_t peekSocialIndex(uint8_t mask, uint8_t staIdx, uint8_t txNeedIdx, uint8_t protoSlotIdx,
                          uint64_t nowMs, bool *throttledCh6 = nullptr) const
  {
    const uint8_t avail = mask & kAllSocialMask;
    if (avail == 0u) return 0xffu;
    if (txNeedIdx < 3u && (avail & uint8_t(1u << txNeedIdx)) != 0u) return txNeedIdx;

    const bool has5g = (avail & 0x06u) != 0u;
    const bool ch6Cooling = has5g && lastCh6RocMs > 0u && nowMs >= lastCh6RocMs &&
                            (nowMs - lastCh6RocMs) < NW_AWDL_ROC_CH6_MIN_GAP_MS;
    const uint8_t effMask = ch6Cooling ? uint8_t(avail & ~0x01u) : avail;
    if (ch6Cooling && (avail & 0x01u) != 0u && throttledCh6) *throttledCh6 = true;

    if (protoSlotIdx < 3u && (effMask & uint8_t(1u << protoSlotIdx)) != 0u) return protoSlotIdx;
    if (preferredSocialIdx < 3u && nowMs < preferredUntilMs &&
        (effMask & uint8_t(1u << preferredSocialIdx)) != 0u) {
      return preferredSocialIdx;
    }
    if (scanSeq == 0u && staIdx < 3u && (effMask & uint8_t(1u << staIdx)) != 0u) return staIdx;
    for (uint8_t step = 0u; step < 3u; ++step) {
      const uint8_t idx = uint8_t((socialCursor + step) % 3u);
      if ((effMask & uint8_t(1u << idx)) != 0u) return idx;
    }
    return 0xffu;
  }

  uint32_t computeGapMs(const TickContext &ctx, uint8_t socialIdx) const
  {
    nw_awdl_roc_pacing_input in = {};
    in.sta_associated = ctx.staAssociated;
    in.sta_high_throughput = ctx.staHighThroughput;
    in.sta_bulk_transfer = ctx.staBulkTransfer;
    in.discovery_boost = ctx.discoveryBoost;
    in.has_pending_tx = ctx.hasUserTx;
    in.has_active_peers = ctx.hasActivePeers;
    in.escalated = ctx.escalated;
    in.same_channel_as_sta = (socialIdx < 3u && ctx.staSocialIdx == socialIdx);
    in.slot_dwell_ms = ctx.slotDwellMs;
    return nw_awdl_compute_roc_pacing(&in).gap_ms;
  }

  Action makeStopAction(PreemptReason why, bool timedOut) const
  {
    Action a;
    a.kind = Action::Kind::kSendRocStop;
    a.scanId = currentScanId;
    a.stopReason = why;
    a.stopIsTimeout = timedOut;
    return a;
  }

  PIANO_AWDL_ENG_NOINLINE Action step(const TickContext &ctx)
  {
    lastStaAssoc = ctx.staAssociated;
    if (!macReady) return Action{};
    expireTimedOutTx(ctx.nowMs);

    const bool wantStop = (ctx.wantedMode == kModeOff) || (ctx.preempt == PreemptReason::kSleepOrStop);
    if (wantStop) {
      if (state == RocState::kDisabled) return Action{};
      teardownWanted = true;
      if (ctx.preempt == PreemptReason::kSleepOrStop) urgentTeardown = true;
      if (state == RocState::kCreatePending) {
        forceDisabled();
        return Action{};
      }
      if (state == RocState::kVdevSettle || state == RocState::kReadyIdle) {
        state = RocState::kDeletePending;
      } else if (state == RocState::kRocStarting || state == RocState::kRocOnChannel) {
        return makeStopAction(urgentTeardown ? PreemptReason::kSleepOrStop : PreemptReason::kModeOff, false);
      } else if (state == RocState::kRocStopping) {
        const uint32_t limit = urgentTeardown ? kUrgentStopTimeoutMs : kRocStopTimeoutMs;
        if (ctx.nowMs < stopSentAtMs + limit) return Action{};
        ++rocTimeouts;
        clearRocState();
        state = RocState::kDeletePending;
      }
      if (state == RocState::kDeletePending) {
        Action a;
        a.kind = Action::Kind::kSendVdevDelete;
        return a;
      }
      if (state == RocState::kDeletingVdev) {
        const uint32_t dlimit = urgentTeardown ? kUrgentDeleteTimeoutMs : kVdevDeleteTimeoutMs;
        if (ctx.nowMs >= deleteSentAtMs + dlimit) {
          ++vdevDeleteTimeouts;
          if (urgentTeardown) ++quiesceTimeouts;
          forceDisabled();
        }
      }
      return Action{};
    }

    if (state == RocState::kDeletePending) {
      Action a;
      a.kind = Action::Kind::kSendVdevDelete;
      return a;
    }
    if (state == RocState::kDeletingVdev) {
      if (ctx.nowMs >= deleteSentAtMs + kVdevDeleteTimeoutMs) {
        ++vdevDeleteTimeouts;
        forceDisabled();
      }
      return Action{};
    }
    if (state == RocState::kRocStopping) {
      if (ctx.nowMs >= stopSentAtMs + kRocStopTimeoutMs) {
        ++rocTimeouts;
        clearRocState();
        if (teardownWanted) {
          state = RocState::kDeletePending;
          Action a;
          a.kind = Action::Kind::kSendVdevDelete;
          return a;
        }
        state = RocState::kReadyIdle;
        nextRocAtMs = ctx.nowMs + (lastPacingGapMs ? lastPacingGapMs : (ctx.staAssociated ? kRocGapAssocMs : kRocGapIdleMs));
      }
      return Action{};
    }

    if (state == RocState::kDisabled) state = RocState::kCreatePending;
    if (state == RocState::kCreatePending) {
      Action a;
      a.kind = Action::Kind::kSendVdevCreate;
      return a;
    }
    if (state == RocState::kVdevSettle) {
      if (ctx.nowMs < vdevSettleUntilMs) return Action{};
      state = RocState::kReadyIdle;
    }
    if (state == RocState::kReadyIdle) {
      if (ctx.preempt != PreemptReason::kNone) {
        const uint64_t hold = ctx.nowMs + kPreemptCooldownMs;
        if (hold > nextRocAtMs) nextRocAtMs = hold;
        return Action{};
      }
      if (ctx.peerWaitMs > 0u && ctx.syncDueKind == NW_AWDL_SYNC_NONE && !ctx.hasUserTx) {
        return Action{};
      }
      if (ctx.peerReadyNow && !ctx.staHighThroughput && !ctx.staBulkTransfer && nextRocAtMs > ctx.nowMs) {
        nextRocAtMs = ctx.nowMs;
      }
      if (ctx.nowMs < nextRocAtMs) return Action{};
      const uint8_t txNeedIdx = (ctx.wantedMode == kModeUserBridge && ctx.hasUserTx)
                                    ? socialIndexOfFreq(ctx.userTxFreq)
                                    : 0xffu;
      const uint8_t protoSlotIdx = ctx.protoSlotFreqMhz ? socialIndexOfFreq(ctx.protoSlotFreqMhz) : 0xffu;
      bool throttledCh6 = false;
      const uint8_t idx = peekSocialIndex(ctx.rxSocialMask, ctx.staSocialIdx, txNeedIdx, protoSlotIdx,
                                          ctx.nowMs, &throttledCh6);
      if (throttledCh6) ++ch6Throttled;
      if (idx >= 3u) return Action{};

      nw_awdl_roc_pacing_input pin = {};
      pin.sta_associated = ctx.staAssociated;
      pin.sta_high_throughput = ctx.staHighThroughput;
      pin.sta_bulk_transfer = ctx.staBulkTransfer;
      pin.discovery_boost = ctx.discoveryBoost;
      pin.has_pending_tx = ctx.hasUserTx;
      pin.has_active_peers = ctx.hasActivePeers;
      pin.escalated = ctx.escalated;
      pin.same_channel_as_sta = (ctx.staSocialIdx == idx);
      pin.slot_dwell_ms = ctx.slotDwellMs;
      const nw_awdl_roc_pacing_plan plan = nw_awdl_compute_roc_pacing(&pin);
      lastPacingGapMs = plan.gap_ms;

      Action a;
      a.kind = Action::Kind::kSendRocStart;
      a.freqMhz = kSocialFreqs[idx];
      a.channel = kSocialChans[idx];
      a.socialIdx = idx;
      a.dwellMs = (ctx.slotDwellMs > 0u || ctx.wantedMode == kModeUserBridge) ? plan.dwell_ms : dwellMs;
      a.scanId = kRocScanIdBase + (scanSeq & 1u);
      a.flagProfile = rocFlagProfile;
      return a;
    }
    if (state == RocState::kRocStarting || state == RocState::kRocOnChannel) {
      if (ctx.preempt != PreemptReason::kNone) return makeStopAction(ctx.preempt, false);
      if (ctx.nowMs >= rocDeadlineMs) return makeStopAction(PreemptReason::kNone, true);
      if (state == RocState::kRocOnChannel && ctx.peerOffChan && txInFlightCount == 0u &&
          ctx.syncDueKind == NW_AWDL_SYNC_NONE && !ctx.hasUserTx) {
        return makeStopAction(PreemptReason::kNone, false);
      }
      if (!canSend(ctx.nowMs)) return Action{};
      const uint8_t freeSlot = findFreeTxSlot(ctx.maxTxInFlight);
      if (ctx.hasTxBuf && freeSlot < uint8_t(kAwdlTxPipelineSlots) &&
          activeSocialIdx < 3u && (ctx.txSocialMask & uint8_t(1u << activeSocialIdx)) != 0u) {
        if ((ctx.wantedMode == kModeUserBridge || ctx.wantedMode == kModeActivePsf) && syncTxDescId == 0u) {
          if (ctx.syncDueKind == NW_AWDL_SYNC_PSF && (lastPsfTxMs == 0u || ctx.nowMs > lastPsfTxMs)) {
            Action a;
            a.kind = Action::Kind::kSendPsfTx;
            a.freqMhz = activeFreqMhz;
            a.channel = kSocialChans[activeSocialIdx];
            a.txSlot = freeSlot;
            a.descId = nextDescId();
            a.dot11Seq = dot11Seq;
            a.txCounter = txCounter;
            a.awSeq = awSeq;
            return a;
          }
          if (ctx.syncDueKind == NW_AWDL_SYNC_MIF && (lastMifTxMs == 0u || ctx.nowMs > lastMifTxMs)) {
            Action a;
            a.kind = Action::Kind::kSendMifTx;
            a.freqMhz = activeFreqMhz;
            a.channel = kSocialChans[activeSocialIdx];
            a.txSlot = freeSlot;
            a.descId = nextDescId();
            a.dot11Seq = dot11Seq;
            a.txCounter = txCounter;
            a.awSeq = awSeq;
            return a;
          }
        }
        if (ctx.wantedMode == kModeUserBridge && ctx.hasUserTx && ctx.userTxFreq == activeFreqMhz) {
          Action a;
          a.kind = Action::Kind::kSendUserTx;
          a.freqMhz = activeFreqMhz;
          a.channel = kSocialChans[activeSocialIdx];
          a.txSlot = freeSlot;
          a.descId = nextDescId();
          a.userSeq = ctx.userTxSeq;
          return a;
        }
        if (ctx.wantedMode == kModeActivePsf && !txInFlight && !psfSentThisRoc &&
            (lastPsfTxMs == 0u || ctx.nowMs >= lastPsfTxMs + kPsfMinIntervalMs)) {
          Action a;
          a.kind = Action::Kind::kSendPsfTx;
          a.freqMhz = activeFreqMhz;
          a.channel = kSocialChans[activeSocialIdx];
          a.txSlot = freeSlot;
          a.descId = nextDescId();
          a.dot11Seq = dot11Seq;
          a.txCounter = txCounter;
          a.awSeq = awSeq;
          return a;
        }
      }
    }
    return Action{};
  }

  void onCommandSent(const Action &act, uint64_t nowMs)
  {
    switch (act.kind) {
    case Action::Kind::kSendVdevCreate:
      state = RocState::kVdevSettle;
      vdevSettleUntilMs = nowMs + kVdevSettleMs;
      nextRocAtMs = vdevSettleUntilMs;
      teardownWanted = false;
      urgentTeardown = false;
      ++vdevCreates;
      return;
    case Action::Kind::kSendRocStart:
      state = RocState::kRocStarting;
      currentScanId = act.scanId;
      activeSocialIdx = act.socialIdx;
      socialCursor = uint8_t((act.socialIdx + 1u) % 3u);
      activeFreqMhz = act.freqMhz;
      activeDwellMs = act.dwellMs ? act.dwellMs : dwellMs;
      foreignOpen = false;
      dwellEndMs = 0;
      rocDeadlineMs = nowMs + kRocStartTimeoutMs;
      psfSentThisRoc = false;
      if (act.socialIdx == 0u) lastCh6RocMs = nowMs;
      ++scanSeq;
      ++rocStarts;
      return;
    case Action::Kind::kSendRocStop:
      state = RocState::kRocStopping;
      stopSentAtMs = nowMs;
      ++rocStopsSent;
      if (act.stopIsTimeout) ++rocTimeouts;
      if (act.stopReason != PreemptReason::kNone) ++rocPreempted;
      return;
    case Action::Kind::kSendPsfTx:
      recordTxSlotSent(act.txSlot, act.descId, 0u, true, nowMs);
      lastPsfTxMs = nowMs;
      psfSentThisRoc = true;
      ++txSeq;
      ++txSent;
      ++dot11Seq;
      ++txCounter;
      ++awSeq;
      return;
    case Action::Kind::kSendMifTx:
      recordTxSlotSent(act.txSlot, act.descId, 0u, true, nowMs);
      lastMifTxMs = nowMs;
      ++txSeq;
      ++txSent;
      ++dot11Seq;
      return;
    case Action::Kind::kSendUserTx:
      recordTxSlotSent(act.txSlot, act.descId, act.userSeq, false, nowMs);
      ++txSeq;
      ++txSent;
      return;
    case Action::Kind::kSendVdevDelete:
      state = RocState::kDeletingVdev;
      deleteSentAtMs = nowMs;
      ++vdevDeletes;
      return;
    case Action::Kind::kNone:
    default:
      return;
    }
  }

  void onCommandFailed(const Action &act, uint64_t nowMs)
  {
    ++cmdFailures;
    switch (act.kind) {
    case Action::Kind::kSendVdevCreate:
      state = RocState::kDisabled;
      return;
    case Action::Kind::kSendRocStart:
      clearRocState();
      state = RocState::kReadyIdle;
      nextRocAtMs = nowMs + (lastPacingGapMs ? lastPacingGapMs : (lastStaAssoc ? kRocGapAssocMs : kRocGapIdleMs));
      return;
    case Action::Kind::kSendRocStop:
      clearRocState();
      state = teardownWanted ? RocState::kDeletePending : RocState::kReadyIdle;
      nextRocAtMs = nowMs + kRocGapIdleMs;
      return;
    case Action::Kind::kSendPsfTx:
    case Action::Kind::kSendMifTx:
    case Action::Kind::kSendUserTx:
      ++txFailed;
      if (act.kind == Action::Kind::kSendPsfTx) psfSentThisRoc = true;
      return;
    case Action::Kind::kSendVdevDelete:
      if (urgentTeardown) ++quiesceTimeouts;
      forceDisabled();
      return;
    case Action::Kind::kNone:
    default:
      return;
    }
  }

  bool onScanEvent(const WmiScanEvent &ev, uint64_t nowMs)
  {
    if (!isActive() || (ev.scanId != kRocScanIdBase && ev.scanId != kRocScanIdBase + 1u)) return false;
    if (!isRocActive() || ev.scanId != currentScanId) {
      ++staleScanEvents;
      return true;
    }
    if ((ev.type & (kWmiScanEvCompleted | kWmiScanEvDequeued | kWmiScanEvStartFailed | kWmiScanEvPreempted)) != 0u) {
      if ((ev.type & kWmiScanEvPreempted) != 0u || ev.reason == kWmiScanReasonPreempted) {
        ++rocFwPreempted;
        consecStartFails = 0u;
      } else if ((ev.type & kWmiScanEvStartFailed) != 0u) {
        ++rocStartFailed;
        if (++consecStartFails >= 2u && rocFlagProfile < kRocProfileLegacy) {
          ++rocFlagProfile;
          ++rocProfileFallbacks;
          consecStartFails = 0u;
        }
      } else {
        ++rocCompleted;
        consecStartFails = 0u;
      }
      clearRocState();
      if (teardownWanted) {
        state = RocState::kDeletePending;
      } else {
        state = RocState::kReadyIdle;
        nextRocAtMs = nowMs + (lastPacingGapMs ? lastPacingGapMs : (lastStaAssoc ? kRocGapAssocMs : kRocGapIdleMs));
      }
    } else if (ev.type & (kWmiScanEvForeignChannelExit | kWmiScanEvBssChannel)) {
      // Only FOREIGN_CHANNEL carries a valid frequency. Keep the scan,
      // watchdog and outstanding DMA slots until their normal completions.
      foreignOpen = false;
    } else if (ev.type & kWmiScanEvForeignChannel) {
      if (state == RocState::kRocStarting && nowMs < rocDeadlineMs &&
          (!ev.freq || ev.freq == activeFreqMhz)) {
        state = RocState::kRocOnChannel;
        foreignOpen = true;
        dwellEndMs = nowMs + (activeDwellMs ? activeDwellMs : dwellMs);
        rocDeadlineMs = dwellEndMs + kRocFwGraceMs;
        consecStartFails = 0u;
        ++rocOnChan;
      } else if (state == RocState::kRocOnChannel) {
        // A return to the requested channel can use the remainder of
        // this dwell. A duplicate event cannot restart either timer.
        foreignOpen = nowMs < dwellEndMs && (ev.freq ? ev.freq == activeFreqMhz : foreignOpen);
      }
    }
    return true;
  }

  bool onVdevDeleteResp(uint32_t vdevId)
  {
    if (!isActive() || vdevId != kAwdlVdevId) return false;
    ++vdevDeleteResp;
    if (state == RocState::kDeletingVdev || state == RocState::kDeletePending) forceDisabled();
    return true;
  }

  bool offchanReady(uint64_t atUs) const
  {
    return offchanTimeout == 0 && atUs >= offchanPauseUntilUs;
  }

  void markDataFlight(const Action &act, uint64_t sentUs, bool offchan = false,
                      bool requested = false, uint32_t bytes = 0, uint32_t dot11Len = 0,
                      bool wasRetried = false, bool paired = false, bool openReply = false)
  {
    if (act.txSlot >= kAwdlTxPipelineSlots || act.kind != Action::Kind::kSendUserTx) return;
    auto &slot = txSlots[act.txSlot];
    if (!slot.active || slot.descId != act.descId) return;
    slot.dataSentUs = sentUs ? sentUs : 1u;
    slot.offchan = offchan;
    slot.rateRequested = offchan || requested;
    slot.large = bytes >= 1200u;
    slot.retried = wasRetried;
    slot.paired = paired;
    slot.openReply = openReply && !paired;
    if (slot.large && opens.session) {
      const auto ms = sentUs / 1000u;
      const auto t = opens.tick(ms);
      if (paired && t) opens.bulk.grouped = true;
      if (!paired && t) {
        slot.bulkSession = opens.session;
        opens.bulk.posted.add(t);
        slot.proofAge = opens.bulk.age(t, scanSeq, dwellEndMs);
        const uint32_t duration = activeDwellMs ? activeDwellMs : dwellMs;
        slot.entry = foreignOpen && ms < dwellEndMs && dwellEndMs - ms <= duration &&
                     duration - (dwellEndMs - ms) < 14u;
      }
    }
    if (slot.openReply) opens.posted.add(opens.tick(sentUs / 1000u));
    slot.dot11Bytes = uint16_t(!paired && dot11Len <= kAwdlTxDmaSlotBytes ? dot11Len : 0u);
    if (slot.rateRequested) ++offchanSent;
    if (txInFlightCount > dataPeakFlight) dataPeakFlight = txInFlightCount;
  }

  bool onMgmtTxComplete(const MgmtTxComplete &c, uint64_t completedUs = 0u, bool offchan = false,
                        uint8_t *outDiscardedSlot = nullptr, uint16_t *outDiscardedDot11Len = nullptr,
                        bool *outPaired = nullptr)
  {
    if (outPaired) *outPaired = false;
    if (outDiscardedSlot) *outDiscardedSlot = 0xffu;
    if (outDiscardedDot11Len) *outDiscardedDot11Len = 0u;
    if (!isActive() || c.descId < kTxDescBase || c.descId > (kTxDescBase | kTxDescSeqMask)) return false;
    for (uint8_t sidx = 0u; sidx < kAwdlTxPipelineSlots; ++sidx) {
      auto &slot = txSlots[sidx];
      if (!slot.active || slot.descId != c.descId || slot.offchan != offchan) continue;
      if (outPaired) *outPaired = slot.paired;
      const bool ok = c.status == kWmiMgmtTxStatusOk;
      if (slot.openReply && slot.dataSentUs / 1000u >= opens.start)
        (ok ? opens.ok : opens.fail).add(opens.tick(completedUs / 1000u));
      const bool atDwellEdge =
          dwellEndMs > 0u && (!foreignOpen || (completedUs / 1000ULL) + 14ULL >= dwellEndMs);
      const bool ordinary = slot.bulkSession && slot.bulkSession == opens.session &&
                            slot.dataSentUs && completedUs >= slot.dataSentUs;
      if (ordinary)
        opens.bulk.result(opens.tick(completedUs / 1000u), c.status, slot.proofAge,
                          slot.entry, atDwellEdge, slot.retried);
      if (ok) ++txAcked;
      else ++txFailed;
      if (slot.rateRequested) {
        if (ok) {
          ++offchanOk;
          offchanStreak = 0;
        } else {
          ++offchanFail;
          if (c.status == 1u) ++offchanDiscard;
          if (c.status == 3u) ++offchanNoAck;
          // Status 1 (DISCARD) or a NO_ACK right at the end of a timed foreign
          // dwell happens when the peer transitions off-slot, not when VHT fails.
          // Once VHT20 is proven (offchanOk >= 16), tolerate a single 4-frame
          // burst hitting a firmware 102 ms STA TBTT blink without a 3 s penalty.
          const uint32_t pauseThresh = (offchanOk >= 16u) ? 8u : 4u;
          const uint64_t pauseDurUs = (offchanOk >= 16u) ? 500000u : 3000000u;
          if (c.status != 1u && !atDwellEdge && ++offchanStreak >= pauseThresh) {
            offchanPauseUntilUs = completedUs + pauseDurUs;
            if (ordinary) opens.bulk.paused.add(opens.tick(completedUs / 1000u));
            offchanStreak = 0;
          }
        }
      }
      if (slot.dataSentUs) {
        if ((c.status == 1u || (c.status == 3u && (atDwellEdge || offchanOk >= 16u))) &&
            !slot.retried && slot.dot11Bytes >= 32u) {
          if (outDiscardedSlot) *outDiscardedSlot = sidx;
          if (outDiscardedDot11Len) *outDiscardedDot11Len = slot.dot11Bytes;
        }
        if (ok && slot.rateRequested && slot.large) txPhy.record(c);
        if (ok) ++dataOk;
        else {
          ++dataFailed;
          if (c.status == 1u) ++dataDiscard;
          if (c.status == 3u) ++dataNoAck;
        }
        if (completedUs >= slot.dataSentUs) {
          const uint64_t elapsed = completedUs - slot.dataSentUs;
          dataCompletionUs += elapsed;
          if (slot.rateRequested) rateCompletionUs += elapsed;
          if (ok && slot.large) {
            ++dataLarge;
            dataLargeUs += elapsed;
            if (elapsed < 1000u) ++dataFast;
          }
          if (elapsed >= 2000u) ++dataSlow;
        }
      }
      if (c.descId == syncTxDescId) syncTxDescId = 0u;
      if (c.descId == activeUserTxDescId) {
        activeUserTxDescId = 0u;
        activeUserTxSeq = 0u;
      }
      slot = TxFlightSlot{};
      if (txInFlightCount > 0u) --txInFlightCount;
      txInFlight = (txInFlightCount > 0u);
      return true;
    }
    // A duplicate or late completion belongs to this engine but cannot
    // complete a second frame or inflate firmware success statistics.
    ++txStale;
    return true;
  }
};

// ---- Heap-Allocated Kernel Runtime Container for PianoWifi.cpp ----
struct AwdlEthSlot {
  uint16_t len = 0;
  uint8_t ackReplacements = 0;
  uint8_t retried = 0;
  uint32_t rxPhy = 0;  // RX only, uses the padding before the timestamp.
  uint64_t queuedMs = 0;
  uint8_t frame[kAwdlEthMax];
};

struct AwdlAfTxSlot {
  uint32_t freqMhz = 0;
  uint16_t len = 0;
  uint8_t dstMac[6] = {};
  uint8_t body[PIANO_WIFI_AWDL_SERVICE_TLVS_MAX];
};

struct AwdlHwPeer {
  uint8_t inUse = 0;
  uint8_t version = 0;
  int8_t rssiDbm = -60;
  uint8_t mac[6] = {};
  uint32_t lastFreqMhz = 0;
  uint32_t metric = 60u;
  uint64_t lastSeenMs = 0;
};

struct AwdlActionDedupSlot {
  uint8_t valid = 0;
  uint8_t subtype = 0;
  uint16_t seqNum = 0;
  uint32_t phyTxUs = 0;
  uint64_t seenMs = 0;
  uint8_t sa[6] = {};
};

struct AwdlRxDataDedupSlot {
  uint8_t tid = 0;
  uint8_t valid = 0;
  uint8_t sa[6] = {};
  uint16_t seqCtrl = 0;
  uint64_t seenMs = 0;
};

// Data retries are distinct unless every byte matches. ACKs have
// separate rules below because even identical ACKs can signal loss.
inline bool isUcTcpData(const uint8_t *eth, uint32_t len)
{
  if (!eth || len <= 14u + 40u + 20u || (eth[0] & 1u) ||
      eth[12] != 0x86u || eth[13] != 0xddu) return false;
  const uint8_t *ip6 = eth + 14u;
  if ((ip6[0] >> 4u) != 6u || ip6[6] != 6u) return false;
  const uint32_t ip6Plen = (uint32_t(ip6[4]) << 8u) | ip6[5];
  if (ip6Plen != len - 54u) return false;
  const uint8_t *tcp = ip6 + 40u;
  const uint32_t tcpHlen = uint32_t(tcp[12] >> 4u) * 4u;
  return tcpHlen >= 20u && tcpHlen < ip6Plen && (tcp[13] & 0x07u) == 0u;
}

inline uint32_t ackWord(const uint8_t *p)
{
  return (uint32_t(p[0]) << 24u) | (uint32_t(p[1]) << 16u) | (uint32_t(p[2]) << 8u) | p[3];
}

// A local SYN advertises an upper bound on the scale of subsequent local
// TCP windows: either this shift was negotiated, or the peer declined and
// the effective shift is zero. No remote traffic can populate this cache.
// A miss uses strict raw windows.
struct LocalWindow {
  static constexpr unsigned kUnknown = 15;
  static constexpr uint64_t kIdleMs = 120000;
  uint8_t link[12] = {}, tuple[36] = {};  // both MACs, both IPv6 addresses and ports
  uint64_t seen = 0;
  uint8_t shift = 0;
  bool valid = false;

  bool matches(const uint8_t *eth) const
  {
    return valid && bytesEqual(link, eth, 12) && bytesEqual(tuple, eth + 22, 36);
  }

  void inspect(const uint8_t *eth, uint32_t n, uint64_t now)
  {
    if (n < 74 || (eth[0] & 1) || eth[12] != 0x86 || eth[13] != 0xdd ||
        (eth[14] >> 4) != 6 || eth[20] != 6 || eth[38] == 0xff) return;
    const auto *tcp = eth + 54;
    if (!(tcp[13] & 7)) return;
    if (matches(eth)) valid = false;
    if ((tcp[13] & 0x2fu) != 2u || (tcp[12] & 15u) || eth[18] || eth[19] != n - 54u ||
        (tcp[12] >> 4) * 4u != n - 54u) return;
    bool found = false;
    uint8_t amount = 0;
    for (uint32_t i = 20; i < n - 54u;) {
      if (tcp[i] == 0) break;
      if (tcp[i] == 1) { ++i; continue; }
      if (i + 1 >= n - 54u || tcp[i + 1] < 2 || tcp[i + 1] > n - 54u - i) return;
      if (tcp[i] == 3) {
        if (found || tcp[i + 1] != 3 || tcp[i + 2] > 14) return;
        found = true;
        amount = tcp[i + 2];
      }
      i += tcp[i + 1];
    }
    piano_awdl_memcpy(link, eth, 12);
    piano_awdl_memcpy(tuple, eth + 22, 36);
    seen = now;
    shift = amount;
    valid = true;
  }

  unsigned scale(const uint8_t *eth, uint32_t n, uint64_t now) const
  {
    return n >= 74 && now >= seen && now - seen <= kIdleMs && matches(eth) ? shift : kUnknown;
  }
};

// AirDrop can open a control connection and a payload stream at the
// same time. A live payload connection can run for many minutes. Track
// the window bound per outgoing tuple and expire on inactivity. Only
// the local SYN/SYN-ACK can create or replace a bound. A full table
// simply sends an evicted stream through the strict raw-window checks.
struct LocalWindows {
  static constexpr unsigned kCount = 8;
  LocalWindow entries[kCount] = {};

  void inspect(const uint8_t *eth, uint32_t n, uint64_t now)
  {
    if (!eth || n < 74 || (eth[0] & 1) || eth[12] != 0x86 || eth[13] != 0xdd ||
        (eth[14] >> 4) != 6 || eth[20] != 6 || eth[38] == 0xff) return;
    const uint8_t flags = eth[67];
    LocalWindow *oldest = &entries[0];
    for (auto &w : entries) {
      if (w.valid && now >= w.seen && now - w.seen > LocalWindow::kIdleMs) w.valid = false;
      if (w.matches(eth)) {
        if (flags & 7u) {
          // This also forgets stale state on a malformed re-open, FIN or RST.
          w.inspect(eth, n, now);
        } else {
          const uint32_t hlen = uint32_t(eth[66] >> 4) * 4u;
          if ((flags & 0x10u) && now >= w.seen && hlen >= 20u && hlen <= n - 54u &&
              ((uint32_t(eth[18]) << 8) | eth[19]) == n - 54u) w.seen = now;
        }
        return;
      }
      if (oldest->valid && (!w.valid || w.seen < oldest->seen)) oldest = &w;
    }
    if (flags & 2u) oldest->inspect(eth, n, now);
  }

  unsigned scale(const uint8_t *eth, uint32_t n, uint64_t now) const
  {
    if (eth && n >= 74)
      for (const auto &w : entries) {
        const unsigned shift = w.scale(eth, n, now);
        if (shift != LocalWindow::kUnknown) return shift;
      }
    return LocalWindow::kUnknown;
  }
};

struct AckStats {
  uint32_t checked = 0, known = 0, reduced = 0, blocked = 0, other = 0, limited = 0;
  uint32_t sackRuns = 0, sackExtends = 0, sackReplaced = 0;
  uint32_t anchored = 0;
  uint32_t copied = 0, aged = 0, capped = 0;
};

// The last successfully submitted ordinary TCP ACK can be the first
// retained ACK of a short run. Never hold a packet to wait for a newer
// one. Retain only the header, never payload, selective ACKs or data.
struct SubmittedAck {
  uint8_t frame[86] = {};
  uint32_t len = 0;
  uint64_t posted = 0;

  void record(const AwdlEthSlot &slot, uint64_t now)
  {
    const uint8_t *eth = slot.frame;
    const uint32_t n = slot.len;
    len = 0;
    if ((n != 74u && n != 86u) || (eth[0] & 1) || eth[12] != 0x86 || eth[13] != 0xdd ||
        (eth[14] >> 4) != 6 || eth[18] || eth[19] != n - 54u || eth[20] != 6 ||
        eth[66] != (n - 54u) * 4u || eth[67] != 0x10u ||
        (n == 86u && ackWord(eth + 74) != 0x0101080au)) return;
    piano_awdl_memcpy(frame, eth, n);
    len = n;
    posted = now;
  }
};

// Count TCP feedback before the queue can drop or combine packets. Never
// expose a tuple, sequence number or the contents of a SACK block.
struct TxClasses {
  uint32_t payload = 0, simple = 0, timestamp = 0, sack = 0, otherAck = 0, other = 0;

  void record(const uint8_t *eth, uint32_t len)
  {
    if (len < 74u || (eth[0] & 1u) || eth[12] != 0x86 || eth[13] != 0xdd ||
        (eth[14] >> 4) != 6 || eth[20] != 6 || (uint32_t(eth[18]) * 256u + eth[19]) != len - 54u) {
      ++other;
      return;
    }
    const auto *tcp = eth + 54;
    const uint32_t h = uint32_t(tcp[12] >> 4) * 4u;
    if (h < 20u || h > len - 54u) { ++other; return; }
    if (h < len - 54u) { ++payload; return; }
    if (tcp[13] != 0x10u) { ++other; return; }
    if (h == 20u) { ++simple; return; }
    if (h == 32u && ackWord(tcp + 20) == 0x0101080au) { ++timestamp; return; }
    for (uint32_t i = 20; i < h;) {
      const uint8_t kind = tcp[i];
      if (!kind) break;
      if (kind == 1) { ++i; continue; }
      if (h - i < 2 || tcp[i + 1] < 2u || tcp[i + 1] > h - i) break;
      if (kind == 5 && tcp[i + 1] >= 10u && tcp[i + 1] % 8u == 2u) { ++sack; return; }
      i += tcp[i + 1];
    }
    ++otherAck;
  }
};

// Compare the TCP receive window's right edge (RFC 7323), not just its
// 16-bit size. No packet is edited. Preserve duplicate ACKs, loss feedback,
// every zero window, ECN, SACK, unknown options and timestamp regressions.
inline bool advancesAck(const uint8_t *old, const uint8_t *next, uint32_t len,
                        unsigned shift = LocalWindow::kUnknown, AckStats *stats = nullptr)
{
  if ((len != 74u && len != 86u) || !bytesEqual(old, next, 62u) ||
      (old[0] & 1u) || old[12] != 0x86 || old[13] != 0xdd || (old[14] >> 4u) != 6 ||
      old[18] || old[19] != len - 54u || old[20] != 6u || old[38] == 0xff) return false;
  old += 54u;
  next += 54u;
  if (old[12] != (len - 54u) * 4u || next[12] != old[12] ||
      old[13] != 0x10u || next[13] != 0x10u || old[18] || old[19] || next[18] || next[19]) return false;
  const unsigned before = (unsigned(old[14]) << 8u) | old[15];
  const unsigned after = (unsigned(next[14]) << 8u) | next[15];
  if (!before || !after) return false;
  if (len == 86u) {
    // Only the standard two NOPs followed by the TCP timestamp option.
    if (ackWord(old + 20) != 0x0101080au || !bytesEqual(old + 20, next + 20, 4u) ||
        ackWord(next + 24) - ackWord(old + 24) >= 0x80000000u ||
        ackWord(next + 28) - ackWord(old + 28) >= 0x80000000u) return false;
  }
  const uint32_t advance = ackWord(next + 8) - ackWord(old + 8);
  if (!advance || advance > 65535u) return false;
  if (before <= after) return true;
  if (shift > 14u || ((before - after) << shift) > advance) {
    if (stats) ++stats->blocked;
    return false;
  }
  if (stats) ++stats->reduced;
  return true;
}

inline bool isSackFrameLen(uint32_t len)
{
  return (len >= 86u && len <= 110u && ((len - 78u) & 7u) == 0u) ||
         (len >= 98u && len <= 114u && ((len - 90u) & 7u) == 0u);
}

// RFC 2018. The active selective range (block 0) may grow to the right,
// while trailing blocks (if any), all holes and the cumulative ACK remain
// fixed. Supports 1..4 SACK blocks without timestamps or 1..3 with standard
// timestamps. A changed window, duplicate, DSACK or new loss must survive.
inline bool extendsSack(const uint8_t *old, const uint8_t *next, uint32_t len)
{
  const bool hasTs = (len >= 98u && len <= 114u && ((len - 90u) & 7u) == 0u);
  const bool noTs = (len >= 86u && len <= 110u && ((len - 78u) & 7u) == 0u);
  if ((!hasTs && !noTs) || (old[0] & 1u) || old[12] != 0x86 || old[13] != 0xdd ||
      (old[14] >> 4) != 6 || old[18] || old[19] != len - 54u || old[20] != 6u || old[38] == 0xff ||
      !bytesEqual(old, next, 70u) || old[66] != (len - 54u) * 4u || old[67] != 0x10u ||
      !(old[68] | old[69]) || old[72] || old[73] || next[72] || next[73]) return false;
  if (hasTs && (ackWord(old + 74) != 0x0101080au || !bytesEqual(old + 74, next + 74, 4u) ||
                ackWord(next + 78) - ackWord(old + 78) >= 0x80000000u ||
                ackWord(next + 82) - ackWord(old + 82) >= 0x80000000u)) return false;
  const uint32_t sackOff = hasTs ? 86u : 74u;
  const uint32_t blocks = (len - sackOff - 4u) / 8u;
  const uint32_t optWord = 0x01010500u | uint32_t(2u + 8u * blocks);
  const auto *a = old + sackOff;
  const auto *b = next + sackOff;
  if (ackWord(a) != optWord || !bytesEqual(a, b, 8u)) return false;
  const uint32_t ack = ackWord(old + 62);
  if (blocks > 1u) {
    if (!bytesEqual(a + 12u, b + 12u, (blocks - 1u) * 8u)) return false;
    for (uint32_t k = 1u; k < blocks; ++k) {
      const uint32_t ts = ackWord(a + 4u + 8u * k) - ack;
      const uint32_t te = ackWord(a + 8u + 8u * k) - ack;
      if (!ts || ts >= te || te >= 0x80000000u) return false;
    }
  }
  const uint32_t start = ackWord(a + 4) - ack;
  const uint32_t before = ackWord(a + 8) - ack;
  const uint32_t after = ackWord(b + 8) - ack;
  return start && start < before && before < after && after < 0x80000000u && after - before <= 65535u;
}

// RFC 2018 + RFC 7323: once gaps are repaired locally, a pure cumulative ACK
// whose acknowledgement number reaches or exceeds every SACK block's right
// edge supersedes that unsent SACK without losing any selective range.
inline bool supersedesSack(const uint8_t *old, uint32_t oldLen, const uint8_t *next, uint32_t nextLen,
                           unsigned shift = LocalWindow::kUnknown)
{
  const bool hasTs = (nextLen == 86u && oldLen >= 98u && oldLen <= 114u && ((oldLen - 90u) & 7u) == 0u);
  const bool noTs = (nextLen == 74u && oldLen >= 86u && oldLen <= 110u && ((oldLen - 78u) & 7u) == 0u);
  if ((!hasTs && !noTs) ||
      (old[0] & 1u) || old[12] != 0x86 || old[13] != 0xdd || (old[14] >> 4u) != 6 ||
      old[18] || old[19] != oldLen - 54u || old[20] != 6u || old[38] == 0xff ||
      next[18] || next[19] != nextLen - 54u ||
      !bytesEqual(old, next, 18u) || !bytesEqual(old + 20u, next + 20u, 42u) ||
      old[66] != (oldLen - 54u) * 4u || next[66] != (nextLen - 54u) * 4u ||
      old[67] != 0x10u || next[67] != 0x10u ||
      old[72] || old[73] || next[72] || next[73]) return false;
  const unsigned before = (unsigned(old[68]) << 8u) | old[69];
  const unsigned after = (unsigned(next[68]) << 8u) | next[69];
  if (!before || !after) return false;
  if (hasTs && (ackWord(old + 74) != 0x0101080au || !bytesEqual(old + 74, next + 74, 4u) ||
                ackWord(next + 78) - ackWord(old + 78) >= 0x80000000u ||
                ackWord(next + 82) - ackWord(old + 82) >= 0x80000000u)) return false;
  const uint32_t blocks = (oldLen - nextLen - 4u) / 8u;
  const uint32_t optWord = 0x01010500u | uint32_t(2u + 8u * blocks);
  const auto *s = old + nextLen;
  if (ackWord(s) != optWord) return false;
  const uint32_t oldAck = ackWord(old + 62);
  const uint32_t advance = ackWord(next + 62) - oldAck;
  if (!advance || advance > 65535u) return false;
  for (uint32_t k = 0u; k < blocks; ++k) {
    const uint32_t sackStart = ackWord(s + 4u + 8u * k) - oldAck;
    const uint32_t sackEnd = ackWord(s + 8u + 8u * k) - oldAck;
    if (!sackStart || sackStart >= sackEnd || sackEnd >= 0x80000000u || advance < sackEnd) return false;
  }
  return before <= after || (shift <= 14u && ((before - after) << shift) <= advance);
}

struct DataRxStats {
  uint32_t packets = 0, qos = 0, retries = 0, multiStream = 0, wide = 0;
  uint32_t types[5] = {}, lastRate = 0;
  uint16_t ht = 0, rxMcs = 0, active = 0, matching = 0;
  uint8_t htLen = 0, ampdu = 0;
  uint16_t vhtRx = 0;
  uint32_t vht = 0;
  bool hasVht = false;

  // Count only full-sized unicast traffic already accepted by our AWDL
  // interface. Store no peer addresses, service data or packet bytes.
  void record(const uint8_t *frame, uint32_t phy, const nw_awdl_proto &protocol)
  {
    ++packets;
    if (frame[0] & 0x80u) ++qos;
    if (frame[1] & 0x08u) ++retries;
    const uint32_t type = (phy >> 8u) & 15u;
    if (type < 5u) ++types[type];
    const uint32_t streams = (phy >> 24u) & 127u;
    if (streams & (streams - 1u)) ++multiStream;
    if ((phy >> 18u) & 7u) ++wide;
    lastRate = phy;
    ht = rxMcs = active = matching = 0;
    htLen = ampdu = 0;
    vht = vhtRx = 0;
    hasVht = false;
    for (const auto &peer : protocol.peers) {
      if (!peer.in_use || !bytesEqual(frame + 10, peer.mac, 6)) continue;
      if (peer.has_ht) {
        ht = peer.ht_caps;
        rxMcs = peer.ht_rx_mcs;
        htLen = peer.ht_len;
        ampdu = peer.ht_ampdu;
      }
      if (peer.has_vht) {
        hasVht = true;
        vht = peer.vht_caps;
        vhtRx = peer.vht_rx_mcs;
      }
      if (peer.has_chanseq) {
        for (unsigned i = 0; i < NW_AWDL_CHANSEQ_LEN; ++i) {
          if (!peer.chanseq[i]) continue;
          ++active;
          if (peer.chanseq[i] == protocol.active_chanseq[i]) ++matching;
        }
      }
      break;
    }
  }
};

struct AwdlHwRuntime {
  bool configuredEnabled = false;
  uint32_t operMode = 0;
  uint32_t dpMode = kHwdpModeCoex;
  bool quiescing = false;
  bool macValid = false;
  bool protoInited = false;
  bool hwdpActive = false;
  uint32_t hwdpFreqMhz = 0;
  uint8_t hwdpBwMhz = 0;
  uint8_t selfMac[6] = {};
  uint8_t masterMac[6] = {};
  uint8_t isMaster = 1;
  uint8_t distToMaster = 0;
  uint32_t masterCounter = 0;
  uint32_t selfMetric = 60u;
  uint32_t masterMetric = 60u;
  uint8_t chanseq[16] = {149u, 0u, 149u, 0u, 0u, 0u, 0u, 0u, 6u, 0u, 149u, 0u, 0u, 0u, 0u, 0u};

  uint16_t actionSeq = 0;
  uint64_t hwdpCoexHoldUntilMs = 0;
  uint64_t hwdpXferStartMs = 0;
  uint64_t hwdpXferPauseUntilMs = 0;
  uint64_t xferLockUntilMs = 0;
  uint64_t activePeerBoostUntilMs = 0;
  uint64_t discoveryBoostUntilMs = 0;
  uint64_t lastMgmtRxMs = 0;

  uint32_t txPsf = 0, txMif = 0, rxPsf = 0, rxMif = 0, txData = 0, rxData = 0, rxDropped = 0;
  uint32_t rxActionDedupDrops = 0, rxRawActions = 0;
  uint32_t txUcCount = 0, txGroupCount = 0, txUcPeerOnCount = 0, txTcpDedupDrops = 0, txDiscardRequeued = 0;
  uint32_t rxSelfEchoDrops = 0, rxThirdPartyDrops = 0, rxRetryDupDrops = 0;
  uint64_t tclTxOk = 0, tclTxErr = 0;
  uint64_t burstPollUntilMs = 0, dataQueueMs = 0;
  uint32_t burstTurns = 0, dataPeakQueued = 0, dataQueueDrops = 0, dataExpired = 0;
  uint32_t dataPeerWait = 0, dataChannelWait = 0, dataFlightWait = 0;
  uint32_t rxPeakBatch = 0;
  DataRxStats rxStats;

  uint32_t pollIntervalUs(uint64_t nowMs) const
  {
    return configuredEnabled && !quiescing && roc.state == RocState::kRocOnChannel &&
           nowMs < burstPollUntilMs ? kAwdlBurstPollUs : kAwdlIdlePollUs;
  }
  uint32_t coexHolds = 0, icmpv6Ignored = 0;

  uint16_t serviceTlvsLen = 0;
  uint8_t serviceTlvs[PIANO_WIFI_AWDL_SERVICE_TLVS_MAX];

  struct nw_awdl_proto proto;
  AwdlActionDedupSlot rxActionDedup[kAwdlActionDedupSlots];
  uint8_t rxActionDedupNext = 0;
  AwdlRxDataDedupSlot rxDataDedup[kAwdlRxDataDedupSlots];
  uint8_t rxDataDedupNext = 0;

  AwdlHwPeer peers[PIANO_WIFI_AWDL_MAX_PEERS];
  AwdlBaManager ba;
  MonitorVdevEngine mon;
  P2pRocEngine roc;
  RxFilter filter;
  // One ladder-thread snapshot for readers. No per-peer identity or payload.
  struct RxPath {
    uint32_t entries = 0, frames = 0, exceptions = 0, unicastReleased = 0, receiveErrors = 0;
  } rxPath;
  struct StaQueues {
    uint32_t seen = 0, eligible = 0, posted = 0, refused = 0, lastMask = 0;
    uint32_t maxPackets = 0, span = 0, window = 0;
  } staQueues;
  ReinjectDedup dedup;
  CeRing sw2wbm;

  AwdlEthSlot txRing[kAwdlTxRingSlots];
  uint32_t txHead = 0, txTail = 0, txCount = 0;
  // Consecutive IPv6/TCP payloads at the tail. All have the same link
  // addresses, tuple and readiness class. No packet bytes are cached.
  uint32_t txRun = 0, txRunPeak = 0;
  uint64_t txComparisonsSaved = 0;
  // Conservative lower bound, including after a retry moves to the
  // head or a retransmission refreshes a non-head slot. Only a complete
  // sweep can raise it while the ring is nonempty.
  uint64_t oldestTxMs = 0;
  uint32_t txCopiedSlot = kAwdlTxRingSlots, txAckReplaced = 0;
  unsigned txCopiedCount = 1u;
  bool copying(uint32_t i) const
  {
    return txCopiedSlot < kAwdlTxRingSlots &&
           i < kAwdlTxRingSlots && (i + kAwdlTxRingSlots - txCopiedSlot) % kAwdlTxRingSlots < txCopiedCount;
  }
  LocalWindows localWindow;
  AckStats ackStats;
  SubmittedAck submitted;
  TxClasses txClasses;

  AwdlEthSlot rxRing[kAwdlRxRingSlots];
  uint32_t rxHead = 0, rxTail = 0, rxCount = 0;

  AwdlAfTxSlot afTxRing[kAwdlAfTxSlots];
  uint32_t afHead = 0, afTail = 0, afCount = 0;

  uint8_t dot11Scratch[kAwdlFrameMax];
  uint8_t rxDeliverScratch[kAwdlEthMax];
  uint8_t ethDecapScratch[kAwdlEthMax];

  bool filterIdle() const
  {
    return !configuredEnabled && !quiescing && mon.state == MonState::kOff && !mon.vdevCreated &&
           !mon.httEnabled && !mon.cmdInFlight && !roc.isActive() && !roc.txInFlightCount &&
           !txCount && !rxCount && !afCount;
  }

  void resetAll(const uint8_t primaryMac[6])
  {
    piano_awdl_memset(this, 0, sizeof(*this));
    txCopiedSlot = kAwdlTxRingSlots;
    txCopiedCount = 1u;
    dpMode = kHwdpModeCoex;
    isMaster = 1u;
    selfMetric = 60u;
    masterMetric = 60u;
    chanseq[0] = 149u; chanseq[2] = 149u; chanseq[8] = 6u; chanseq[10] = 149u;
    if (primaryMac) {
      piano_awdl_derive_mac(primaryMac, selfMac);
      piano_awdl_memcpy(masterMac, selfMac, 6u);
      macValid = wmiMacUsable(selfMac);
      mon.configure(primaryMac);
      roc.setDirectMac(selfMac);
      if (macValid) {
        protoInited = (nw_awdl_proto_init(&proto, selfMac, 0u) == 0);
      }
    }
  }

  void ensureProtoInit(uint64_t nowMs)
  {
    if (!macValid) return;
    if (!protoInited) {
      protoInited = (nw_awdl_proto_init(&proto, selfMac, nowMs) == 0);
    } else if (piano_awdl_memcmp(proto.self_mac, selfMac, 6u) != 0) {
      nw_awdl_proto_set_mac(&proto, selfMac);
    }
  }

  void armDiscoveryBoost(uint64_t nowMs)
  {
    const uint64_t until = nowMs + NW_AWDL_ROC_BOOST_MS;
    if (until > discoveryBoostUntilMs) discoveryBoostUntilMs = until;
  }

  void configureProto(bool enable, uint32_t mode, uint64_t nowMs)
  {
    if (!enable) { localWindow = {}; submitted = {}; }
    ensureProtoInit(nowMs);
    if (!protoInited) return;
    nw_awdl_proto_set_enabled(&proto, enable, mode, nowMs);
    if (enable) armDiscoveryBoost(nowMs);
    syncFromProto();
  }

  void setCountryHint(const char cc[2])
  {
    if (!protoInited || !cc) return;
    nw_awdl_proto_set_country(&proto, cc);
    syncFromProto();
  }

  void setStaFreqHint(uint32_t staFreqMhz)
  {
    if (!protoInited) return;
    nw_awdl_proto_set_sta_freq(&proto, staFreqMhz);
    syncFromProto();
  }

  void setChanseqFreqs(const uint16_t *freqsMhz, uint32_t count)
  {
    piano_awdl_memset(chanseq, 0, sizeof(chanseq));
    const uint32_t limit = count > 16u ? 16u : count;
    for (uint32_t i = 0u; i < limit; ++i) {
      const uint32_t f = freqsMhz[i];
      const uint32_t ch = f <= 200u ? f : nw_awdl_freq_to_chan(f);
      chanseq[i] = uint8_t(ch & 0xffu);
    }
    if (protoInited && count > 0u) {
      (void)nw_awdl_proto_set_chanseq_mhz(&proto, freqsMhz, limit);
      syncFromProto();
    }
  }

  void setServiceTlvs(const uint8_t *tlvs, uint32_t length, uint64_t nowMs)
  {
    serviceTlvsLen = uint16_t(length);
    if (length > 0u && tlvs) piano_awdl_memcpy(serviceTlvs, tlvs, length);
    if (protoInited) {
      (void)nw_awdl_proto_set_service_tlvs(&proto, tlvs, length);
      if (length > 0u) armDiscoveryBoost(nowMs);
    }
  }

  void syncFromProto()
  {
    if (!protoInited) return;
    isMaster = nw_awdl_proto_is_master(&proto) ? 1u : 0u;
    distToMaster = uint8_t(proto.election.dist_to_master & 0xffu);
    masterCounter = proto.election.master_counter;
    selfMetric = proto.election.self_metric;
    masterMetric = proto.election.master_metric;
    piano_awdl_memcpy(masterMac, proto.election.master_addr, 6u);
    const uint8_t *seq = proto.active_chanseq[0] ? proto.active_chanseq : proto.idle_chanseq;
    if (seq[0] != 0u) piano_awdl_memcpy(chanseq, seq, sizeof(chanseq));
  }

  uint32_t activePeerCount() const
  {
    if (protoInited && proto.peer_count > 0u) return proto.peer_count;
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
      if (peers[i].inUse) ++cnt;
    }
    return cnt;
  }

  bool isDuplicateAction(const nw_awdl_rx_meta &meta, uint64_t nowMs)
  {
    for (uint32_t i = 0u; i < kAwdlActionDedupSlots; ++i) {
      const AwdlActionDedupSlot &e = rxActionDedup[i];
      if (!e.valid) continue;
      if (e.seqNum == meta.seq_num && e.subtype == meta.awdl_subtype && e.phyTxUs == meta.phy_tx_time_us &&
          bytesEqual(e.sa, meta.sa, 6u) && nowMs >= e.seenMs && (nowMs - e.seenMs) < kAwdlActionDedupWindowMs) {
        ++rxActionDedupDrops;
        return true;
      }
    }
    AwdlActionDedupSlot &dst = rxActionDedup[rxActionDedupNext];
    dst.valid = 1u;
    dst.subtype = meta.awdl_subtype;
    dst.seqNum = meta.seq_num;
    dst.phyTxUs = meta.phy_tx_time_us;
    dst.seenMs = nowMs;
    piano_awdl_memcpy(dst.sa, meta.sa, 6u);
    rxActionDedupNext = uint8_t((rxActionDedupNext + 1u) % kAwdlActionDedupSlots);
    return false;
  }

  PIANO_AWDL_ENG_NOINLINE bool ingestActionFrame(const uint8_t *dot11, uint32_t len, uint32_t freqMhz, int8_t rssiDbm,
                                                 uint64_t nowMs, bool fromMonitorRaw,
                                                 piano_awdl_action_meta &outMeta, uint8_t *outBody,
                                                 uint32_t outBodyCap, uint32_t &outBodyLen)
  {
    outBodyLen = 0u;
    if (!dot11 || len < NW_AWDL_MIN_ACTION_FRAME_LEN || len > NW_AWDL_MAX_FRAME_LEN) return false;
    nw_awdl_rx_meta rxMeta = {};
    const enum nw_mgmt_rx_class cls =
        nw_awdl_classify_rx_frame(dot11, len, freqMhz, rssiDbm, nowMs * 1000ULL, &rxMeta);
    if (cls != NW_MGMT_RX_AWDL_PSF && cls != NW_MGMT_RX_AWDL_MIF && cls != NW_MGMT_RX_AWDL_ACTION) return false;
    if (macValid && bytesEqual(rxMeta.sa, selfMac, 6u)) return false;
    if (isDuplicateAction(rxMeta, nowMs)) return false;

    if (fromMonitorRaw) ++rxRawActions;
    if (cls == NW_MGMT_RX_AWDL_PSF) ++rxPsf;
    else if (cls == NW_MGMT_RX_AWDL_MIF) ++rxMif;
    lastMgmtRxMs = nowMs;

    ensureProtoInit(nowMs);
    if (protoInited) {
      if (configuredEnabled && !proto.enabled) {
        nw_awdl_proto_set_enabled(&proto, true, operMode ? operMode : kModeUserBridge, nowMs);
      }
      if (nw_awdl_proto_ingest_rx(&proto, &rxMeta, dot11, len, nowMs) == 0) {
        syncFromProto();
      }
    }
    touchPeer(rxMeta.sa, rssiDbm, freqMhz, rxMeta.awdl_version, 60u, nowMs);

    const uint8_t sidx = socialIndexOfFreq(freqMhz);
    if (sidx < 3u) {
      roc.preferredSocialIdx = sidx;
      roc.preferredUntilMs = nowMs + kMaxPrefTtlMs;
    }

    if (outBody && len > 24u && (len - 24u) <= outBodyCap) {
      outBodyLen = len - 24u;
      piano_awdl_memcpy(outBody, dot11 + 24u, outBodyLen);
      piano_awdl_memset(&outMeta, 0, sizeof(outMeta));
      piano_awdl_memcpy(outMeta.src_mac, rxMeta.sa, 6u);
      piano_awdl_memcpy(outMeta.bssid, rxMeta.bssid, 6u);
      outMeta.freq_mhz = freqMhz;
      outMeta.rssi_dbm = rssiDbm;
      outMeta.rx_ts_us = nowMs * 1000ULL;
    }
    return true;
  }

  PIANO_AWDL_ENG_NOINLINE uint32_t buildSyncActionFrame(bool isMif, uint64_t nowMs, uint8_t *outBuf, uint32_t outCap)
  {
    ensureProtoInit(nowMs);
    if (!protoInited || !outBuf || outCap < NW_AWDL_MIN_ACTION_FRAME_LEN) return 0u;
    if (configuredEnabled && !proto.enabled) {
      nw_awdl_proto_set_enabled(&proto, true, operMode ? operMode : kModeUserBridge, nowMs);
    }
    size_t flen = 0u;
    const uint64_t nowUs = nowMs * 1000ULL;
    const int rc = isMif ? nw_awdl_proto_build_mif(&proto, nowUs, outBuf, outCap, &flen)
                         : nw_awdl_proto_build_psf(&proto, nowUs, outBuf, outCap, &flen);
    return (rc == 0) ? uint32_t(flen) : 0u;
  }

  // Length >128 and an ACK with no SYN/FIN/RST give the same handshake
  // classification for every member, including the port 8770 exception.
  // Each member consumes at least one TCP sequence number. Even a full
  // ring spans much less than a sequence space, including across wrap.
  bool continuesTxRun(const uint8_t *eth) const
  {
    static_assert(uint64_t(kAwdlTxRingSlots) * kAwdlEthMax < (1ull << 32));
    if (!txRun || txRun > txCount) return false;
    const auto &tail = txRing[(txTail + kAwdlTxRingSlots - 1u) % kAwdlTxRingSlots];
    const auto *prev = tail.frame;
    const uint32_t payload = tail.len - 54u - (uint32_t(prev[66] >> 4) * 4u);
    return ackWord(eth + 58u) == ackWord(prev + 58u) + payload &&
           bytesEqual(eth, prev, 12) && bytesEqual(eth + 22u, prev + 22u, 36);
  }

  // Test the suffix once with the current time, current peer and channel.
  // Do not retain readiness across turns or reuse it for another flow.
  uint32_t txScheduleCount() const
  {
    return txRun > 1 && txRun <= txCount ? txCount - txRun + 1 : txCount;
  }

  PIANO_AWDL_ENG_NOINLINE bool enqueueTxEth(const uint8_t *eth, uint32_t len, uint64_t nowMs,
                                           bool trialFeedback = false, bool managed = false)
  {
    if (!eth || len < 14u || len > kAwdlEthMax) return false;
    if (protoInited) (void)nw_awdl_proto_note_tx_eth(&proto, eth, len, nowMs);
    if (AwdlCoexPolicy::isBackgroundIcmpv6NdpMld(eth, len)) {
      // Background NDP/MLD (RS/RA/NS/NA/MLD types 130..143): transmit normally when on-channel
      // without waking AWDL discoveryBoost or extending HWDP coex timers.
      ++icmpv6Ignored;
    } else {
      armDiscoveryBoost(nowMs);
      if (AwdlCoexPolicy::isActiveIpv6UnicastSession(eth, len, selfMac, false)) {
        activePeerBoostUntilMs = nowMs + kActivePeerBoostMs;
      }
      if (AwdlCoexPolicy::isXferTriggerEth(eth, len) && (hwdpActive || dpMode == kHwdpModeCoex)) {
        hwdpCoexHoldUntilMs = nowMs + kCoexHoldMs;
        ++coexHolds;
      }
    }
    // Keep the first ACK and the most recent of a short, contiguous
    // ascending run. Never overwrite a slot copied into a DMA buffer
    // while the submitter has dropped the lock. Preserve original age.
    txClasses.record(eth, len);
    localWindow.inspect(eth, len, nowMs);
    // Only a mapped and verified direct peer enables this comparison.
    // The first three packets are never replaced. Keep at
    // least one original ACK per eight subsequent extensions, no delay
    // and no edits to the bytes generated by the local TCP stack.
    if (trialFeedback && txCount >= 4u && isSackFrameLen(len)) {
      const uint32_t last = (txTail + kAwdlTxRingSlots - 1u) % kAwdlTxRingSlots;
      auto &tail = txRing[last];
      const unsigned sackLimit = managed ? 31u : 7u;
      ++ackStats.sackRuns;
      if (!copying(last) && tail.len == len && tail.ackReplacements < sackLimit &&
          nowMs >= tail.queuedMs && nowMs - tail.queuedMs < 12u && extendsSack(tail.frame, eth, len)) {
        ++ackStats.sackExtends;
        bool run = true;
        for (unsigned i = 1; i <= 3; ++i) {
          const auto &prev = txRing[(last + kAwdlTxRingSlots - i) % kAwdlTxRingSlots];
          const auto &after = txRing[(last + kAwdlTxRingSlots + 1u - i) % kAwdlTxRingSlots];
          if (prev.len != len || !extendsSack(prev.frame, after.frame, len)) { run = false; break; }
        }
        if (run) {
          piano_awdl_memcpy(tail.frame, eth, len);
          ++tail.ackReplacements;
          ++ackStats.sackReplaced;
          return true;
        }
      }
    }
    if (trialFeedback && managed && txCount >= 2u && (len == 74u || len == 86u)) {
      const uint32_t last = (txTail + kAwdlTxRingSlots - 1u) % kAwdlTxRingSlots;
      auto &tail = txRing[last];
      const unsigned shift = localWindow.scale(eth, len, nowMs);
      if (shift < LocalWindow::kUnknown && !copying(last) && tail.ackReplacements < 31u &&
          nowMs >= tail.queuedMs && nowMs - tail.queuedMs < 20u &&
          supersedesSack(tail.frame, tail.len, eth, len, shift)) {
        piano_awdl_memcpy(tail.frame, eth, len);
        tail.len = uint16_t(len);
        ++tail.ackReplacements;
        ++txAckReplaced;
        ++ackStats.sackReplaced;
        return true;
      }
    }
    const bool anchored = trialFeedback && txCount == 1u && submitted.len == len &&
                          nowMs >= submitted.posted && nowMs - submitted.posted < 12u;
    if ((txCount >= 2u || anchored) && (len == 74u || len == 86u)) {
      const uint32_t last = (txTail + kAwdlTxRingSlots - 1u) % kAwdlTxRingSlots;
      const auto &prev = txRing[(last + kAwdlTxRingSlots - 1u) % kAwdlTxRingSlots];
      const uint8_t *first = anchored ? submitted.frame : prev.frame;
      auto &tail = txRing[last];
      const unsigned shift = localWindow.scale(eth, len, nowMs);
      const bool known = shift < LocalWindow::kUnknown;
      ++ackStats.checked;
      if (known) ++ackStats.known;
      // Only expand short runs on a mapped automatic stream with a
      // locally observed SYN. Never delay a post to build a larger run.
      // The 12/20 ms age and 65535-byte advance bounds still apply.
      const bool stream = trialFeedback && managed && known;
      const unsigned limit = anchored ? (stream ? 7u : 3u) : known && txCount >= 8u ? 31u : stream ? 15u : 7u;
      if (copying(last)) { ++ackStats.limited; ++ackStats.copied; }
      else if (nowMs < tail.queuedMs || nowMs - tail.queuedMs >= 20u) { ++ackStats.limited; ++ackStats.aged; }
      else if (tail.ackReplacements >= limit) { ++ackStats.limited; ++ackStats.capped; }
      else if ((anchored ? known : prev.len == len) && tail.len == len &&
          advancesAck(first, tail.frame, len, shift, &ackStats) &&
          advancesAck(tail.frame, eth, len, shift, &ackStats) &&
          ackWord(eth + 62) - ackWord(first + 62) <= 65535u) {
        piano_awdl_memcpy(tail.frame, eth, len);
        ++tail.ackReplacements;
        ++txAckReplaced;
        if (anchored) ++ackStats.anchored;
        return true;
      } else ++ackStats.other;
    }
    const bool data = isUcTcpData(eth, len);
    const bool bulk = data && len > 128u && (eth[67] & 0x10u);
    const uint32_t skip = bulk && continuesTxRun(eth) ? txRun : 0u;
    if (txCount && data) {
      const uint32_t seq = ackWord(eth + 58);
      for (uint32_t i = 0u; i < txCount - skip; ++i) {
        auto &queued = txRing[(txHead + i) % kAwdlTxRingSlots];
        if (queued.len == len && ackWord(queued.frame + 58) == seq &&
            bytesEqual(queued.frame, eth, len)) {
          if (nowMs < oldestTxMs) oldestTxMs = nowMs;
          queued.queuedMs = nowMs;
          ++txTcpDedupDrops;
          return true;
        }
      }
    }
    if (txCount >= kAwdlTxRingSlots) { ++dataQueueDrops; return false; }
    roc.opens.packet(eth, len, true, nowMs);
    if (bulk && len >= 1200u) roc.opens.bulk.queued.add(roc.opens.tick(nowMs));
    AwdlEthSlot &s = txRing[txTail];
    if (!txCount || nowMs < oldestTxMs) oldestTxMs = nowMs;
    s.len = uint16_t(len);
    s.ackReplacements = 0;
    s.retried = 0;
    s.queuedMs = nowMs;
    piano_awdl_memcpy(s.frame, eth, len);
    txTail = (txTail + 1u) % kAwdlTxRingSlots;
    ++txCount;
    txComparisonsSaved += skip;
    txRun = bulk ? skip + 1u : 0u;
    if (txRun > txRunPeak) txRunPeak = txRun;
    if (txCount > dataPeakQueued) dataPeakQueued = txCount;
    return true;
  }

  // Re-insert a firmware-discarded (never transmitted) unicast TCP payload
  // segment once in ascending TCP sequence order so dwell exits do not cause
  // spurious packet loss or congestion-window halving.
  PIANO_AWDL_ENG_NOINLINE bool requeueDiscardedDot11(const uint8_t *dot11, uint32_t dot11Len, uint64_t nowMs)
  {
    const uint32_t n = decapDot11DataToEth(dot11, dot11Len, ethDecapScratch, sizeof(ethDecapScratch));
    if (!isUcTcpData(ethDecapScratch, n)) return false;
    const uint32_t seq = ackWord(ethDecapScratch + 58u);
    uint32_t insertPos = 0u;
    for (uint32_t i = 0u; i < txCount; ++i) {
      const auto &q = txRing[(txHead + i) % kAwdlTxRingSlots];
      if (q.len == n && ackWord(q.frame + 58u) == seq && bytesEqual(q.frame, ethDecapScratch, n)) {
        return true;
      }
      if (isUcTcpData(q.frame, q.len) && bytesEqual(q.frame + 22u, ethDecapScratch + 22u, 36u)) {
        const uint32_t qSeq = ackWord(q.frame + 58u);
        if (qSeq != seq && (seq - qSeq) < 0x80000000u) insertPos = i + 1u;
      }
    }
    if (txCount >= kAwdlTxRingSlots || txCopiedSlot != kAwdlTxRingSlots) return false;
    // The following original packets remain adjacent after insertion.
    if (txRun > txCount - insertPos) txRun = txCount - insertPos;
    // A dwell-edge retry normally goes at the front. Never shift a
    // multi-megabyte backlog just to restore its first packet.
    if (insertPos < txCount - insertPos) {
      txHead = (txHead + kAwdlTxRingSlots - 1u) % kAwdlTxRingSlots;
      for (uint32_t i = 0; i < insertPos; ++i) {
        const uint32_t dst = (txHead + i) % kAwdlTxRingSlots;
        txRing[dst] = txRing[(dst + 1u) % kAwdlTxRingSlots];
      }
    } else {
      for (uint32_t i = txCount; i > insertPos; --i) {
        const uint32_t dst = (txHead + i) % kAwdlTxRingSlots;
        txRing[dst] = txRing[(dst + kAwdlTxRingSlots - 1u) % kAwdlTxRingSlots];
      }
      txTail = (txTail + 1u) % kAwdlTxRingSlots;
    }
    AwdlEthSlot &dstSlot = txRing[(txHead + insertPos) % kAwdlTxRingSlots];
    dstSlot.len = uint16_t(n);
    dstSlot.ackReplacements = 0;
    dstSlot.retried = 1u;
    dstSlot.queuedMs = nowMs;
    piano_awdl_memcpy(dstSlot.frame, ethDecapScratch, n);
    if (!txCount || nowMs < oldestTxMs) oldestTxMs = nowMs;
    ++txCount;
    if (txCount > dataPeakQueued) dataPeakQueued = txCount;
    ++txDiscardRequeued;
    return true;
  }

  // Filter duplicate 802.11 unicast Data MAC retransmissions (FC Retry bit 0x08) arriving
  // via kHttErrDst raw/NativeWifi decap (which bypasses hardware REO duplicate filtering).
  // Called only for validated data addressed to us, with a free ring slot.
  bool isDuplicateRxDot11Data(const uint8_t *dot11, uint32_t len, uint64_t nowMs)
  {
    if (!dot11 || len < 24u || (dot11[4] & 1u)) return false;
    const bool qos = (dot11[0] & 0x80u) != 0u;
    if (qos && len < 26u) return false;
    const uint8_t tid = qos ? uint8_t(dot11[24] & 15u) : 16u;
    const uint8_t *sa = dot11 + 10u;
    if (macValid && bytesEqual(sa, selfMac, 6u)) return false;
    const uint16_t seqCtrl = getLe16(dot11 + 22u);
    const bool isRetry = (dot11[1] & 0x08u) != 0u;
    for (auto &e : rxDataDedup) {
      if (!e.valid || e.tid != tid || e.seqCtrl != seqCtrl || !bytesEqual(e.sa, sa, 6u)) continue;
      if (isRetry && nowMs >= e.seenMs && nowMs - e.seenMs < kAwdlRxDataDedupWindowMs) {
        ++rxRetryDupDrops;
        return true;
      }
      e.seenMs = nowMs;
      return false;
    }
    AwdlRxDataDedupSlot &dst = rxDataDedup[rxDataDedupNext];
    dst.valid = 1u;
    dst.tid = tid;
    piano_awdl_memcpy(dst.sa, sa, 6u);
    dst.seqCtrl = seqCtrl;
    dst.seenMs = nowMs;
    rxDataDedupNext = uint8_t((rxDataDedupNext + 1u) % kAwdlRxDataDedupSlots);
    return false;
  }

  // Caller holds gAwdlLock. A full queue, a failed decap or a frame for
  // another station must not suppress a future retry to this station.
  bool receiveDot11Data(const uint8_t *dot11, uint32_t len, uint64_t nowMs, uint32_t phy = 0,
                        uint32_t *acceptedBytes = nullptr)
  {
    if (acceptedBytes) *acceptedBytes = 0;
    const uint32_t n = decapDot11DataToEth(dot11, len, ethDecapScratch, sizeof(ethDecapScratch));
    if (!isRxDataAddressedToUs(ethDecapScratch, n)) return false;
    if (rxCount >= kAwdlRxRingSlots) {
      ++rxDropped;
      return false;
    }
    if (isDuplicateRxDot11Data(dot11, len, nowMs)) return false;
    if (!enqueueRxEth(ethDecapScratch, n, nowMs, phy)) return false;
    if (acceptedBytes) *acceptedBytes = n;
    if (n >= 1200u && !(ethDecapScratch[0] & 1u)) rxStats.record(dot11, phy, proto);
    ++rxData;
    return true;
  }

  bool isRxDataAddressedToUs(const uint8_t *eth, uint32_t len)
  {
    if (!eth || len < 14u) return false;
    if (macValid && bytesEqual(eth + 6u, selfMac, 6u)) {
      ++rxSelfEchoDrops;
      return false;
    }
    if ((eth[0] & 0x01u) == 0u && macValid && !bytesEqual(eth, selfMac, 6u)) {
      ++rxThirdPartyDrops;
      return false;
    }
    return true;
  }

  void removeTxAt(uint32_t pick)
  {
    if (pick >= txCount || txCopiedSlot != kAwdlTxRingSlots) return;
    if (txRun > txCount - pick - 1u) txRun = txCount - pick - 1u;
    if (pick < txCount - pick) {
      for (uint32_t i = pick; i > 0u; --i) {
        const uint32_t dst = (txHead + i) % kAwdlTxRingSlots;
        txRing[dst] = txRing[(dst + kAwdlTxRingSlots - 1u) % kAwdlTxRingSlots];
      }
      txHead = (txHead + 1u) % kAwdlTxRingSlots;
    } else {
      for (uint32_t i = pick; i + 1u < txCount; ++i) {
        const uint32_t dst = (txHead + i) % kAwdlTxRingSlots;
        const uint32_t src = (txHead + i + 1u) % kAwdlTxRingSlots;
        txRing[dst] = txRing[src];
      }
      txTail = (txTail + kAwdlTxRingSlots - 1u) % kAwdlTxRingSlots;
    }
    --txCount;
  }

  bool isTxSlotReadyOnFreq(const AwdlEthSlot &slot, uint32_t targetFreq, uint64_t nowUs,
                           const uint8_t *streamPeer = nullptr) const
  {
    if (slot.len < 14u) return true;
    if ((slot.frame[0] & 0x01u) != 0u) return true;
    if (!protoInited) return true;
    const uint64_t nowMs = nowUs / 1000ULL;
    // For an established stream to the automatic peer, leave room to
    // drain the firmware queue even for a short ACK or port 8770. Check
    // before choosing a TX command so fallback traffic obeys both limits.
    const auto *eth = slot.frame;
    const bool stream = streamPeer && slot.len >= 74u && bytesEqual(eth, streamPeer, 6) &&
                         eth[12] == 0x86 && eth[13] == 0xdd && (eth[14] >> 4) == 6 && eth[20] == 6 &&
                         (eth[67] & 0x17u) == 0x10u &&
                         localWindow.scale(eth, slot.len, nowMs) != LocalWindow::kUnknown;
    if (stream && !roc.canSend(nowMs, 6u)) return false;
    const bool strictNext8ms = stream ||
        (xferLockUntilMs > nowMs && !AwdlCoexPolicy::isFastHandshakeEth(eth, slot.len));
    return nw_awdl_proto_peer_ready_on_chan_ex(&proto, slot.frame, targetFreq, nowUs, strictNext8ms);
  }

  // Non-blocking initiator ADDBA negotiation for active unicast TX peers:
  // registers BA peers and initiates ADDBA on non-blind social channels WITHOUT ever blocking
  // unicast TX (no needInitiatorBaWait deadlock). Returns true if an ADDBA Request was sent.
  template <class TxMgmtFn>
  bool pollUnicastBaInitiator(uint64_t nowMs, bool baChanOk, bool staAssoc, uint32_t staFreqMhz,
                              uint32_t baFreqMhz, bool txInFlight, TxMgmtFn txMgmt)
  {
    if (txCount == 0u) return false;
    const bool onActionOkChan = !(staAssoc && staFreqMhz >= 5180u && baFreqMhz == staFreqMhz);
    const uint32_t scanN = txCount < 4u ? txCount : 4u;
    for (uint32_t i = 0u; i < scanN; ++i) {
      const uint32_t idx = (txHead + i) % kAwdlTxRingSlots;
      const AwdlEthSlot &slot = txRing[idx];
      if (slot.len < 14u || (slot.frame[0] & 0x01u) != 0u) continue;
      uint8_t daCopy[6];
      piano_awdl_memcpy(daCopy, slot.frame, 6u);
      const int pidx = ba.ensurePeer(daCopy, hwdpBwMhz >= 80u, 2u);
      if (pidx >= 0 && baChanOk && !txInFlight) {
        if (ba.pollInitiatorAddba(daCopy, nowMs, onActionOkChan, selfMac, actionSeq, txMgmt)) {
          return true;
        }
      }
    }
    return false;
  }

  uint32_t pickReadyTxIndex(uint32_t targetFreq, uint64_t nowUs, const uint8_t *streamPeer = nullptr) const
  {
    const uint32_t scan = txScheduleCount();
    for (uint32_t i = 0u; i < scan; ++i) {
      const uint32_t idx = (txHead + i) % kAwdlTxRingSlots;
      if (isTxSlotReadyOnFreq(txRing[idx], targetFreq, nowUs, streamPeer)) return i;
    }
    return txCount;
  }

  void dropStaleTx(uint32_t targetFreq, uint64_t nowMs, uint64_t nowUs, uint32_t maxAgeMs = kStaleTxDropMs)
  {
    if (!txCount || txCopiedSlot != kAwdlTxRingSlots ||
        nowMs < oldestTxMs || nowMs - oldestTxMs < maxAgeMs) return;
    // FIFO is not equivalent to age order. Keep ready stale packets,
    // skip a leading expired run in place, compact the rest once.
    uint32_t first = txHead, kept = 0u;
    uint64_t oldest = 0;
    for (uint32_t i = 0u; i < txCount; ++i) {
      const uint32_t idx = (txHead + i) % kAwdlTxRingSlots;
      const AwdlEthSlot &slot = txRing[idx];
      const bool stale = nowMs >= slot.queuedMs && (nowMs - slot.queuedMs) >= maxAgeMs;
      if (stale && (!targetFreq || !isTxSlotReadyOnFreq(slot, targetFreq, nowUs))) {
        ++dataExpired;
        if (!kept) first = (idx + 1u) % kAwdlTxRingSlots;
        continue;
      }
      if (!kept || slot.queuedMs < oldest) oldest = slot.queuedMs;
      const uint32_t dst = (first + kept) % kAwdlTxRingSlots;
      if (dst != idx) txRing[dst] = slot;
      ++kept;
    }
    txHead = first;
    if (kept != txCount) txRun = 0;
    txCount = kept;
    txTail = (first + kept) % kAwdlTxRingSlots;
    oldestTxMs = oldest;
  }

  uint32_t preferredTxFreqForHead(uint64_t nowUs, uint8_t staSocialIdx) const
  {
    if (txCount > 0u && protoInited) {
      const AwdlEthSlot &front = txRing[txHead];
      const uint32_t f = nw_awdl_proto_preferred_tx_freq_mhz(&proto, front.frame, nowUs);
      if (isSocialFreq(f)) return f;
    }
    if (roc.isRocActive() && isSocialFreq(roc.activeFreqMhz)) return roc.activeFreqMhz;
    if (roc.preferredSocialIdx < 3u && (nowUs / 1000ULL) < roc.preferredUntilMs) {
      return kSocialFreqs[roc.preferredSocialIdx];
    }
    if (staSocialIdx < 3u) return kSocialFreqs[staSocialIdx];
    return kSocialFreqs[2];
  }

  uint32_t effectiveStatusFreqMhz(uint64_t nowMs) const
  {
    if (!configuredEnabled) return 0u;
    if (roc.activeFreqMhz != 0u) return roc.activeFreqMhz;
    if (hwdpActive && hwdpFreqMhz != 0u) return hwdpFreqMhz;
    if (protoInited) {
      const uint32_t cur = nw_awdl_proto_current_freq_mhz(&proto, nowMs);
      if (cur != 0u) return cur;
      if (proto.preferred_5g_freq_mhz != 0u) return proto.preferred_5g_freq_mhz;
    }
    if (hwdpFreqMhz != 0u) return hwdpFreqMhz;
    return kSocialFreqs[2];
  }

  PIANO_AWDL_ENG_NOINLINE bool enqueueRxEth(const uint8_t *eth, uint32_t len, uint64_t nowMs, uint32_t phy = 0)
  {
    if (!eth || len < 14u || len > kAwdlEthMax) return false;
    if (protoInited) (void)nw_awdl_proto_note_rx_eth(&proto, eth, len, nowMs);
    touchPeer(eth + 6u, -50, hwdpFreqMhz, 0xa2u, 60u, nowMs);
    if (AwdlCoexPolicy::isBackgroundIcmpv6NdpMld(eth, len)) {
      ++icmpv6Ignored;
    } else if (AwdlCoexPolicy::isActiveIpv6UnicastSession(eth, len, selfMac, true)) {
      burstPollUntilMs = nowMs + kAwdlBurstHoldMs;
      activePeerBoostUntilMs = nowMs + kActivePeerBoostMs;
      if (AwdlCoexPolicy::isXferTriggerEth(eth, len) && (hwdpActive || dpMode == kHwdpModeCoex)) {
        hwdpCoexHoldUntilMs = nowMs + kCoexHoldMs;
        ++coexHolds;
      }
    }
    if (rxCount >= kAwdlRxRingSlots) {
      ++rxDropped;
      return false;
    }
    AwdlEthSlot &s = rxRing[rxTail];
    s.len = uint16_t(len);
    s.rxPhy = phy;
    s.queuedMs = nowMs;
    piano_awdl_memcpy(s.frame, eth, len);
    rxTail = (rxTail + 1u) % kAwdlRxRingSlots;
    ++rxCount;
    return true;
  }

  bool enqueueAfTx(const uint8_t dstMac[6], uint32_t freqMhz, const uint8_t *body, uint32_t len, uint64_t nowMs = 0u)
  {
    if (!dstMac || !body || len < 16u || len > PIANO_WIFI_AWDL_SERVICE_TLVS_MAX) return false;
    if (afCount >= kAwdlAfTxSlots) return false;
    AwdlAfTxSlot &s = afTxRing[afTail];
    s.freqMhz = freqMhz;
    s.len = uint16_t(len);
    piano_awdl_memcpy(s.dstMac, dstMac, 6u);
    piano_awdl_memcpy(s.body, body, len);
    afTail = (afTail + 1u) % kAwdlAfTxSlots;
    ++afCount;
    if (nowMs) armDiscoveryBoost(nowMs);
    return true;
  }

  void touchPeer(const uint8_t mac[6], int8_t rssi, uint32_t freqMhz, uint8_t ver, uint32_t metric, uint64_t nowMs)
  {
    if (!mac || (mac[0] & 0x01u) != 0u || bytesEqual(mac, selfMac, 6u)) return;
    int freeIdx = -1;
    int oldestIdx = 0;
    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
      if (peers[i].inUse && bytesEqual(peers[i].mac, mac, 6u)) {
        peers[i].rssiDbm = rssi;
        if (freqMhz) peers[i].lastFreqMhz = freqMhz;
        if (ver) peers[i].version = ver;
        if (metric) peers[i].metric = metric;
        peers[i].lastSeenMs = nowMs;
        return;
      }
      if (!peers[i].inUse && freeIdx < 0) freeIdx = int(i);
      if (peers[i].inUse && peers[i].lastSeenMs < peers[oldestIdx].lastSeenMs) oldestIdx = int(i);
    }
    const uint32_t slot = (freeIdx >= 0) ? uint32_t(freeIdx) : uint32_t(oldestIdx);
    AwdlHwPeer &p = peers[slot];
    p.inUse = 1u;
    piano_awdl_memcpy(p.mac, mac, 6u);
    p.rssiDbm = rssi;
    p.lastFreqMhz = freqMhz;
    p.version = ver;
    p.metric = metric ? metric : 60u;
    p.lastSeenMs = nowMs;
  }

  PIANO_AWDL_ENG_NOINLINE void pruneAndElect(uint64_t nowMs)
  {
    if (protoInited && proto.enabled) {
      (void)nw_awdl_proto_expire_peers(&proto, nowMs);
      syncFromProto();
    }

    uint8_t legacyMaster[6];
    piano_awdl_memcpy(legacyMaster, selfMac, 6u);
    uint32_t legacyMetric = selfMetric;
    uint8_t legacyIsMaster = 1u;
    uint8_t legacyDist = 0u;

    for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
      AwdlHwPeer &p = peers[i];
      if (!p.inUse) continue;
      if (nowMs >= p.lastSeenMs + kAwdlPeerStaleMs) {
        uint8_t staleMac[6];
        piano_awdl_memcpy(staleMac, p.mac, 6u);
        p = AwdlHwPeer{};
        ba.dropPeer(staleMac);
        continue;
      }
      const int cmp = piano_awdl_memcmp(p.mac, legacyMaster, 6u);
      if (p.metric > legacyMetric || (p.metric == legacyMetric && cmp > 0)) {
        legacyMetric = p.metric;
        piano_awdl_memcpy(legacyMaster, p.mac, 6u);
        legacyIsMaster = 0u;
        legacyDist = 1u;
      }
    }

    // Use nw_awdl_proto election when protocol peers exist; fall back to legacy table otherwise.
    if (!(protoInited && proto.peer_count > 0u)) {
      piano_awdl_memcpy(masterMac, legacyMaster, 6u);
      masterMetric = legacyMetric;
      isMaster = legacyIsMaster;
      distToMaster = legacyDist;
    }
  }

  // Returns true if in STA blind channel > 4.5s without MIF/PSF and pauses xfer_lock for 250ms.
  bool stepBlindChannelBreath(bool staConnected, uint32_t staFreqMhz, uint32_t drainedRx, uint64_t nowMs)
  {
    const bool inBlindChan = staConnected && staFreqMhz >= 5180u && hwdpActive && hwdpFreqMhz == staFreqMhz;
    bool xferLockedNow = xferLockUntilMs > nowMs;
    if (xferLockedNow && inBlindChan && hwdpXferStartMs > 0u &&
        nowMs >= hwdpXferStartMs && (nowMs - hwdpXferStartMs) >= kBlindChanStallMs &&
        nowMs >= lastMgmtRxMs && (nowMs - lastMgmtRxMs) >= kBlindChanNoMgmtMs) {
      xferLockUntilMs = 0u;
      hwdpXferStartMs = 0u;
      hwdpXferPauseUntilMs = nowMs + kBlindChanPauseMs;
      return true;
    }
    if (nowMs >= hwdpXferPauseUntilMs) {
      const bool wantEnter = (drainedRx >= 4u || txCount >= 4u);
      const bool wantRenew = xferLockedNow && (drainedRx > 0u || txCount > 0u);
      if (wantEnter || wantRenew) {
        if (!xferLockedNow) hwdpXferStartMs = nowMs;
        xferLockUntilMs = nowMs + kXferLockMs;
        if (dpMode == kHwdpModeCoex && staConnected) {
          hwdpCoexHoldUntilMs = nowMs + kCoexHoldMs;
        }
      }
    }
    return false;
  }

  void fillStatus(piano_awdl_status &out, uint64_t nowMs) const
  {
    piano_awdl_memset(&out, 0, sizeof(out));
    out.enabled = configuredEnabled ? 1u : 0u;
    out.is_master = isMaster;
    out.dist_to_master = distToMaster;
    out.ch6_active = (roc.activeFreqMhz > 0u && roc.activeFreqMhz < 4000u) ? 1u : 0u;
    out.master_counter = masterCounter;
    out.self_metric = selfMetric;
    out.master_metric = masterMetric;
    piano_awdl_memcpy(out.master_mac, masterMac, 6u);
    const uint32_t effFreq = effectiveStatusFreqMhz(nowMs);
    out.current_freq_mhz = uint16_t(effFreq);
    piano_awdl_memcpy(out.chanseq, chanseq, sizeof(out.chanseq));
    uint32_t cnt = 0u;
    if (protoInited && proto.peer_count > 0u) {
      for (uint32_t i = 0u; i < NW_AWDL_MAX_PEERS && cnt < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
        const nw_awdl_peer &pp = proto.peers[i];
        if (!pp.in_use) continue;
        piano_awdl_peer_info &dst = out.peers[cnt++];
        piano_awdl_memcpy(dst.mac, pp.mac, 6u);
        dst.rssi_dbm = pp.rssi_dbm;
        dst.version = pp.version ? pp.version : NW_AWDL_TLV_VERSION_VALUE;
        dst.last_freq_mhz = pp.last_freq_mhz;
        dst.age_ms = nowMs >= pp.last_seen_ms ? uint32_t(nowMs - pp.last_seen_ms) : 0u;
        dst.metric = pp.election.self_metric ? pp.election.self_metric : NW_AWDL_DEFAULT_METRIC;
      }
    } else {
      for (uint32_t i = 0u; i < PIANO_WIFI_AWDL_MAX_PEERS && cnt < PIANO_WIFI_AWDL_MAX_PEERS; ++i) {
        if (!peers[i].inUse) continue;
        piano_awdl_peer_info &dst = out.peers[cnt++];
        piano_awdl_memcpy(dst.mac, peers[i].mac, 6u);
        dst.rssi_dbm = peers[i].rssiDbm;
        dst.version = peers[i].version;
        dst.last_freq_mhz = peers[i].lastFreqMhz;
        dst.age_ms = nowMs >= peers[i].lastSeenMs ? uint32_t(nowMs - peers[i].lastSeenMs) : 0u;
        dst.metric = peers[i].metric;
      }
    }
    out.peer_count = cnt;
    out.tx_psf = txPsf;
    out.tx_mif = txMif;
    out.rx_psf = rxPsf;
    out.rx_mif = rxMif;
    out.tx_data = txData;
    out.rx_data = rxData;
    out.rx_dropped = rxDropped;

    out.dp.dp_mode = dpMode;
    out.dp.vdev_active = hwdpActive ? 1u : (roc.isRocActive() ? 1u : 0u);
    out.dp.vdev_freq_mhz = effFreq;
    out.dp.vdev_bw_mhz = hwdpActive ? hwdpBwMhz : (effFreq ? 20u : 0u);
    out.dp.peers = ba.activePeerCount();
    out.dp.tcl_tx_ok = tclTxOk;
    out.dp.tcl_tx_err = tclTxErr;
    out.dp.tcl_compl_ok = roc.dataOk;
    out.dp.tcl_compl_fail = uint64_t(roc.dataFailed) + roc.dataTimeouts;
    out.dp.ba_req_rx = ba.reqRx;
    out.dp.ba_resp_tx = ba.respTx;
    out.dp.ba_req_tx = ba.reqTx;
    out.dp.ba_resp_rx = ba.respRx;
    out.dp.ba_delba_rx = ba.delbaRx;
    out.dp.mon_err_entries = mon.errEntries;
    out.dp.mon_reinject_ok = mon.reinjectOk;
    out.dp.mon_reinject_dup = mon.reinjectDup;
    out.dp.mon_raw_awdl = mon.rawToAwdl;
    out.dp.sw2wbm_returned = mon.sw2wbmReturned;
    out.dp.sw2wbm_full = mon.sw2wbmFull;
    out.dp.coex_holds = coexHolds;
    out.dp.icmpv6_ignored = icmpv6Ignored;
  }
};

}  // namespace awdl
}  // namespace pianowifi
