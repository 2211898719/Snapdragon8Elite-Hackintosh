// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room Qualcomm SM8750 (8-core: 0x03f 6E + 0x0c0 2P) CPUCP SCMI Vendor Protocol (0x80) MEMLAT client.
// Communicates via PianoThermal's existing scmi::Channel under scmiLock_ (sharing 0x16430000 / 0x17b4e000 safely).
#ifndef PIANO_THERMAL_MEMLAT_H
#define PIANO_THERMAL_MEMLAT_H

#include <stdint.h>
#include <stddef.h>
#include "Scmi.h"

namespace pianothermal::memlat {

constexpr uint8_t  kProtoBase                = scmi::kProtocolBase;
constexpr uint8_t  kProtoQcomGeneric         = scmi::kProtocolQcomGeneric;
constexpr uint8_t  kMsgVersion               = 0x00u;
constexpr uint8_t  kMsgSetParam              = 0x10u;
constexpr uint8_t  kMsgGetParam              = 0x11u;
constexpr uint8_t  kMsgStartActivity         = 0x12u;
constexpr uint8_t  kMsgStopActivity          = 0x13u;

constexpr uint32_t kAlgoMemlatLow            = 0x4d4c4154u; // "LATM" LE
constexpr uint32_t kAlgoMemlatHigh           = 0x00004d45u; // "ME"   LE

constexpr uint32_t kParamSetMemGroup         = 16u;
constexpr uint32_t kParamSetMonitor          = 17u;
constexpr uint32_t kParamSetCommonEvMap      = 18u;
constexpr uint32_t kParamSetGrpEvMap         = 19u;
constexpr uint32_t kParamSetIpmCeil          = 23u;
constexpr uint32_t kParamSetBeStallFloor     = 25u;
constexpr uint32_t kParamSetSampleMs         = 31u;
constexpr uint32_t kParamSetFreqMap          = 32u;
constexpr uint32_t kParamSetMinFreq          = 33u;
constexpr uint32_t kParamSetMaxFreq          = 34u;
constexpr uint32_t kParamGetCurFreq          = 35u;
constexpr uint32_t kParamStartTimer          = 36u;
constexpr uint32_t kParamStopTimer           = 37u;
constexpr uint32_t kParamSetLegacyFreqMethod = 39u;

constexpr uint32_t kHwDdr                    = 0u;
constexpr uint32_t kHwLlcc                   = 1u;
constexpr uint32_t kHwDdrQosCompute          = 2u;
constexpr uint32_t kHwInvalid                = 0xffu;

// SM8750 topology: CPU0..5 = Cluster 0 (6E @ 3.53 GHz -> 0x03f), CPU6..7 = Cluster 1 (2P @ 4.32 GHz -> 0x0c0)
constexpr uint32_t kCluster0Mask             = 0x03fu;
constexpr uint32_t kCluster1Mask             = 0x0c0u;
constexpr uint32_t kAllCpuMask               = 0x0ffu;
constexpr uint32_t kMaxMapRows               = 10u;
constexpr uint32_t kSampleMsDefault          = 4u;
constexpr uint32_t kLegacyFreqMethod         = 1u;

struct FreqMapRow {
  uint16_t cpuMhz;
  uint16_t memMhz;
};

struct MonitorSpec {
  const char *name;
  uint32_t cpuMask;
  uint32_t ipmCeil;
  uint32_t beStallFloor;
  uint32_t mapLen;
  FreqMapRow map[kMaxMapRows];
};

struct GroupSpec {
  const char *name;
  uint32_t hwType;
  uint32_t minKhz;
  uint32_t maxKhz;
  uint32_t grpEv[3];
  uint32_t monCount;
  const MonitorSpec *monitors;
};

constexpr uint32_t kSm8750CommonEv[5] = { 0x2u, 0x0u, 0x1u, 0xffu, 0x3u };

constexpr MonitorSpec kSm8750DdrMonitors[3] = {
  { "mon_0", kCluster0Mask, 20000000u, 1u, 6u, { {960, 547}, {1363, 768}, {1785, 1555}, {2400, 2092}, {2918, 3187}, {3532, 4224} } },
  { "mon_1", kCluster1Mask, 20000000u, 1u, 6u, { {1017, 547}, {1689, 768}, {2246, 1555}, {2841, 2092}, {3513, 3187}, {4320, 4224} } },
  { "mon_2", kAllCpuMask,   0u,        0u, 4u, { {1363, 547}, {2246, 768}, {2918, 1555}, {4089, 2092} } },
};

constexpr MonitorSpec kSm8750LlccMonitors[2] = {
  { "mon_0", kCluster0Mask, 20000000u, 1u, 6u, { {960, 300}, {1363, 466}, {1785, 600}, {2400, 806}, {2918, 933}, {3532, 1066} } },
  { "mon_1", kCluster1Mask, 20000000u, 1u, 6u, { {1017, 300}, {1689, 466}, {2246, 600}, {2841, 806}, {3513, 933}, {4320, 1066} } },
};

constexpr MonitorSpec kSm8750DdrQosMonitors[2] = {
  { "mon_0", kCluster0Mask, 20000000u, 1u, 2u, { {2400, 0}, {3532, 1} } },
  { "mon_1", kCluster1Mask, 20000000u, 1u, 2u, { {2246, 0}, {4089, 1} } },
};

constexpr GroupSpec kSm8750Groups[3] = {
  { "ddr",     kHwDdr,           547000u, 4224000u, { 0x5u, 0xffu, 0xffu }, 3u, kSm8750DdrMonitors    },
  { "llcc",    kHwLlcc,          300000u, 1066000u, { 0x5u, 0xffu, 0xffu }, 2u, kSm8750LlccMonitors   },
  { "ddr-qos", kHwDdrQosCompute, 0u,      1u,       { 0x5u, 0xffu, 0xffu }, 2u, kSm8750DdrQosMonitors },
};

struct State {
  bool     baseProbed = false;
  bool     has0x80 = false;
  uint32_t protoVer = 0;
  int32_t  verRc = 0;
  bool     timerInitialized = false;
  uint8_t  configuredMask = 0;
  bool     running = false;
  uint32_t failedStep = 0;
  uint32_t failedParam = 0;
  int32_t  lastRc = 0;
  uint32_t txCount = 0;
  uint32_t ddrKhz[3] = {};
  uint32_t llccKhz[2] = {};
  uint32_t qosVal[2] = {};
  int32_t  queryRc = 0;
};

inline int32_t vendorXfer(
    scmi::Channel &ch,
    uint8_t msgId,
    uint32_t paramId,
    const uint32_t *payloadWords,
    uint32_t payloadCount,
    uint32_t *outWords = nullptr,
    unsigned *outCount = nullptr)
{
  uint32_t words[24]{};
  if (payloadCount > 20u) return -2;
  words[0] = 0u;
  words[1] = kAlgoMemlatLow;
  words[2] = kAlgoMemlatHigh;
  words[3] = paramId;
  for (uint32_t i = 0; i < payloadCount; ++i) words[4u + i] = payloadWords[i];
  // Never poison Performance protocol (0x13) channel_.lastError with vendor 0x80 protocol errors.
  return ch.callProto(kProtoQcomGeneric, msgId, words, 4u + payloadCount, outWords, outCount, false);
}

inline void packNodeMsg(uint32_t outWords[9], uint32_t cpuMask, uint32_t hwType,
                        uint32_t monType, uint32_t monIdx, const char *name)
{
  for (uint32_t i = 0; i < 9u; ++i) outWords[i] = 0u;
  outWords[0] = cpuMask;
  outWords[1] = hwType;
  outWords[2] = monType;
  outWords[3] = monIdx;
  if (name && name[0]) {
    uint8_t dst[20]{};
    for (uint32_t i = 0; i < 19u && name[i] != '\0'; ++i) dst[i] = static_cast<uint8_t>(name[i]);
    for (uint32_t w = 0; w < 5u; ++w) {
      outWords[4u + w] =
          static_cast<uint32_t>(dst[w * 4u + 0u]) |
          (static_cast<uint32_t>(dst[w * 4u + 1u]) << 8) |
          (static_cast<uint32_t>(dst[w * 4u + 2u]) << 16) |
          (static_cast<uint32_t>(dst[w * 4u + 3u]) << 24);
    }
  }
}

inline void packFreqMapMsg(uint32_t outWords[13], uint32_t hwType, uint32_t monIdx,
                           const FreqMapRow *rows, uint32_t nrRows)
{
  for (uint32_t i = 0; i < 13u; ++i) outWords[i] = 0u;
  if (nrRows > kMaxMapRows) nrRows = kMaxMapRows;
  outWords[0] = hwType;
  outWords[1] = monIdx;
  outWords[2] = nrRows;
  for (uint32_t i = 0; i < nrRows; ++i) {
    outWords[3u + i] = static_cast<uint32_t>(rows[i].cpuMhz) |
                       (static_cast<uint32_t>(rows[i].memMhz) << 16);
  }
}

inline int32_t probeBaseHas0x80(scmi::Channel &ch, bool &has0x80)
{
  has0x80 = false;
  uint32_t skip = 0;
  for (unsigned round = 0; round < 8; ++round) {
    uint32_t out[16]{};
    unsigned n = 16;
    const int32_t rc = ch.callProto(kProtoBase, scmi::kBaseDiscoverListProtocols, &skip, 1u, out, &n, false);
    if (rc != 0) return rc;
    if (n < 1u) return scmi::kErrShort;
    const uint32_t num = out[0];
    if (num == 0u) break;
    const unsigned availWords = n - 1u;
    for (uint32_t i = 0; i < num && (i / 4u) < availWords; ++i) {
      const uint8_t proto = static_cast<uint8_t>((out[1u + i / 4u] >> (8u * (i % 4u))) & 0xffu);
      if (proto == kProtoQcomGeneric) {
        has0x80 = true;
        return 0;
      }
    }
    skip += num;
  }
  return 0;
}

inline int32_t probeVersion(scmi::Channel &ch, State &st)
{
  if (!st.baseProbed) {
    st.baseProbed = true;
    (void)probeBaseHas0x80(ch, st.has0x80);
  }
  uint32_t out[4]{};
  unsigned n = 4;
  const int32_t rc = ch.callProto(kProtoQcomGeneric, kMsgVersion, nullptr, 0u, out, &n, false);
  st.verRc = rc;
  st.protoVer = (rc == 0 && n >= 1u) ? out[0] : 0u;
  if (rc == 0) st.has0x80 = true;
  return rc;
}

inline int32_t queryCurFreq(scmi::Channel &ch, uint32_t hwType, uint32_t monIdx, uint32_t &outVal)
{
  const uint32_t req[3] = { hwType, monIdx, 0u };
  uint32_t out[4]{};
  unsigned n = 4;
  const int32_t rc = vendorXfer(ch, kMsgGetParam, kParamGetCurFreq, req, 3u, out, &n);
  if (rc == 0 && n >= 1u) {
    outVal = out[0];
    return 0;
  }
  outVal = 0u;
  return (rc != 0) ? rc : scmi::kErrShort;
}

inline int32_t queryAllCurFreqs(scmi::Channel &ch, State &st, bool includeQos)
{
  int32_t firstErr = 0;
  for (uint32_t m = 0; m < kSm8750Groups[0].monCount; ++m) {
    const int32_t rc = queryCurFreq(ch, kHwDdr, m, st.ddrKhz[m]);
    if (rc != 0 && firstErr == 0) firstErr = rc;
  }
  for (uint32_t m = 0; m < kSm8750Groups[1].monCount; ++m) {
    const int32_t rc = queryCurFreq(ch, kHwLlcc, m, st.llccKhz[m]);
    if (rc != 0 && firstErr == 0) firstErr = rc;
  }
  if (includeQos || (st.configuredMask & (1u << 2))) {
    for (uint32_t m = 0; m < kSm8750Groups[2].monCount; ++m) {
      const int32_t rc = queryCurFreq(ch, kHwDdrQosCompute, m, st.qosVal[m]);
      if (rc != 0 && firstErr == 0) firstErr = rc;
    }
  }
  st.queryRc = firstErr;
  return firstErr;
}

inline int32_t configureGroup(scmi::Channel &ch, uint32_t g, State &st)
{
  const GroupSpec &grp = kSm8750Groups[g];
  const uint32_t stepBase = 10u + g * 20u;
  auto check = [&](uint32_t step, uint32_t param, int32_t rc) -> bool {
    ++st.txCount;
    st.lastRc = rc;
    if (rc != 0) {
      st.failedStep = step;
      st.failedParam = param;
      return false;
    }
    return true;
  };

  uint32_t grpNode[9];
  packNodeMsg(grpNode, kAllCpuMask, grp.hwType, 0u, 0u, nullptr);
  if (!check(stepBase + 1u, kParamSetMemGroup,
             vendorXfer(ch, kMsgSetParam, kParamSetMemGroup, grpNode, 9u)))
    return st.lastRc;

  const uint32_t gev[7] = { 3u, grp.hwType, grp.grpEv[0], grp.grpEv[1], grp.grpEv[2], 0u, 0u };
  if (!check(stepBase + 2u, kParamSetGrpEvMap,
             vendorXfer(ch, kMsgSetParam, kParamSetGrpEvMap, gev, 7u)))
    return st.lastRc;

  for (uint32_t m = 0; m < grp.monCount; ++m) {
    const MonitorSpec &mon = grp.monitors[m];
    const uint32_t monType = (mon.ipmCeil == 0u) ? 1u : 0u;

    uint32_t monNode[9];
    packNodeMsg(monNode, mon.cpuMask, grp.hwType, monType, m, mon.name);
    if (!check(stepBase + 3u + m, kParamSetMonitor,
               vendorXfer(ch, kMsgSetParam, kParamSetMonitor, monNode, 9u)))
      return st.lastRc;

    const uint32_t ipmMsg[3] = { grp.hwType, m, mon.ipmCeil };
    if (!check(stepBase + 8u + m, kParamSetIpmCeil,
               vendorXfer(ch, kMsgSetParam, kParamSetIpmCeil, ipmMsg, 3u)))
      return st.lastRc;

    const uint32_t stallMsg[3] = { grp.hwType, m, mon.beStallFloor };
    if (!check(stepBase + 12u + m, kParamSetBeStallFloor,
               vendorXfer(ch, kMsgSetParam, kParamSetBeStallFloor, stallMsg, 3u)))
      return st.lastRc;

    uint32_t fmap[13];
    packFreqMapMsg(fmap, grp.hwType, m, mon.map, mon.mapLen);
    if (!check(stepBase + 16u, kParamSetFreqMap,
               vendorXfer(ch, kMsgSetParam, kParamSetFreqMap, fmap, 13u)))
      return st.lastRc;

    const uint32_t minMsg[3] = { grp.hwType, m, grp.minKhz };
    if (!check(stepBase + 17u, kParamSetMinFreq,
               vendorXfer(ch, kMsgSetParam, kParamSetMinFreq, minMsg, 3u)))
      return st.lastRc;

    const uint32_t maxMsg[3] = { grp.hwType, m, grp.maxKhz };
    if (!check(stepBase + 18u, kParamSetMaxFreq,
               vendorXfer(ch, kMsgSetParam, kParamSetMaxFreq, maxMsg, 3u)))
      return st.lastRc;
  }
  st.configuredMask |= static_cast<uint8_t>(1u << g);
  return 0;
}

inline int32_t startSm8750(scmi::Channel &ch, State &st, bool enableQos, uint32_t sampleMs = kSampleMsDefault)
{
  st.failedStep = 0u;
  st.failedParam = 0u;
  st.lastRc = 0;

  if (st.verRc != 0 || st.protoVer == 0u) {
    if (probeVersion(ch, st) != 0) {
      st.failedStep = 1u;
      st.lastRc = st.verRc;
      return st.verRc;
    }
  }

  auto check = [&](uint32_t step, uint32_t param, int32_t rc) -> bool {
    ++st.txCount;
    st.lastRc = rc;
    if (rc != 0) {
      st.failedStep = step;
      st.failedParam = param;
      return false;
    }
    return true;
  };

  if (!st.timerInitialized) {
    const uint32_t ev[7] = {
      5u, kHwInvalid,
      kSm8750CommonEv[0], kSm8750CommonEv[1], kSm8750CommonEv[2], kSm8750CommonEv[3], kSm8750CommonEv[4]
    };
    if (!check(2u, kParamSetCommonEvMap,
               vendorXfer(ch, kMsgSetParam, kParamSetCommonEvMap, ev, 7u)))
      return st.lastRc;
  }

  const uint32_t wantGroups = enableQos ? 3u : 2u;
  for (uint32_t g = 0; g < wantGroups; ++g) {
    if (st.configuredMask & (1u << g)) continue;
    const int32_t rc = configureGroup(ch, g, st);
    if (rc != 0) return rc;
  }

  if (!st.timerInitialized) {
    const uint32_t sms = (sampleMs >= 1u && sampleMs <= 100u) ? sampleMs : kSampleMsDefault;
    if (!check(80u, kParamSetSampleMs,
               vendorXfer(ch, kMsgSetParam, kParamSetSampleMs, &sms, 1u)))
      return st.lastRc;

    uint32_t legacy = kLegacyFreqMethod;
    if (!check(81u, kParamSetLegacyFreqMethod,
               vendorXfer(ch, kMsgSetParam, kParamSetLegacyFreqMethod, &legacy, 1u)))
      return st.lastRc;

    st.timerInitialized = true;
  }

  if (!st.running) {
    if (!check(82u, kParamStartTimer,
               vendorXfer(ch, kMsgStartActivity, kParamStartTimer, nullptr, 0u)))
      return st.lastRc;
    st.running = true;
  }
  return 0;
}

inline int32_t stopSm8750(scmi::Channel &ch, State &st)
{
  const int32_t rc = vendorXfer(ch, kMsgStopActivity, kParamStopTimer, nullptr, 0u);
  st.lastRc = rc;
  if (rc == 0) st.running = false;
  return rc;
}

}  // namespace pianothermal::memlat

#endif
