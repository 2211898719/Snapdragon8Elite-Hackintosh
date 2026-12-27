// SPDX-License-Identifier: BSD-2-Clause-Patent
// D6 timings for a future IOAV/WindowServer publisher. No allocation or I/O.
#pragma once
#include "DpFake.h"
#include "DpLinkTrain.h"
#include "DpHdmiBranch.h"
#include "DpEdidQuirks.h"

namespace pianodp {

enum class DpPixelFormat : uint8_t { Rgb8, Rgb10, Ycbcr420 };

struct DpExternalAxis {
  uint16_t total, active, syncWidth, backPorch, frontPorch;
  bool positiveSync;
  constexpr bool operator==(const DpExternalAxis &) const = default;
};

struct DpExternalTiming {
  DpExternalAxis horizontal, vertical;
  uint32_t pixelHz, refresh16_16;
  constexpr bool operator==(const DpExternalTiming &) const = default;
};

struct DpExternalModes {
  static constexpr size_t kMaxModes = 16;
  static constexpr uint32_t kFirstTimingId = 1000;
  size_t count = 0;
  DpExternalTiming modes[kMaxModes]{};

  constexpr uint32_t timingId(size_t index) const { return index < count ? kFirstTimingId + uint32_t(index) : 0; }
};

constexpr uint32_t kDpExternalMaxPixelKhz = 594000;  // CTA UHD at 60 Hz

// Keep detailed timings (including the base preferred timing) before VICs, in EDID
// order within each group. Identical rasters, clocks and syncs share an ID.
inline DpExternalModes buildDpExternalModes(const EdidInfo &edid, DpLink link, DpPixelFormat format)
{
  DpExternalModes table;
  if (format != DpPixelFormat::Rgb8 || !validDpLink(link) || link.rateKhz > kPianoDpMaxRateKhz ||
      edid.modeCount > EdidInfo::kMaxModes || edid.tile.multiTile()) return table;

  for (unsigned source = 0; source < 2; ++source) {
    for (size_t i = 0; i < edid.modeCount; ++i) {
      const EdidMode &mode = edid.modes[i];
      const DpTiming &t = mode.timing;
      if (unsigned(mode.vic != 0) != source || !mode.rgb || !validFakeRaster(t.hActive, t.vActive) ||
          t.pixelKhz > kDpExternalMaxPixelKhz)
        continue;
      DpMsaTu stream;
      if (!computeDpMsaTu(t, link, stream)) continue;

      const uint32_t pixelHz = t.pixelKhz * 1000;
      const uint32_t framePixels = uint32_t(stream.hTotal) * stream.vTotal;
      if (pixelHz < uint64_t(framePixels) * kFakeMinRefreshHz || pixelHz > uint64_t(framePixels) * kFakeMaxRefreshHz)
        continue;
      const uint32_t refresh = uint32_t(((uint64_t(pixelHz) << 16) + framePixels / 2) / framePixels);
      const DpExternalTiming timing{
        {stream.hTotal, t.hActive, t.hSyncWidth, uint16_t(stream.hStart - t.hSyncWidth), t.hSyncOffset, t.hSyncPositive},
        {stream.vTotal, t.vActive, t.vSyncWidth, uint16_t(stream.vStart - t.vSyncWidth), t.vSyncOffset, t.vSyncPositive},
        pixelHz, refresh,
      };
      size_t index = 0;
      while (index < table.count && table.modes[index] != timing) ++index;
      if (index != table.count) continue;
      table.modes[table.count++] = timing;
      if (table.count == DpExternalModes::kMaxModes) return table;
    }
  }
  return table;
}

// Policy-ranked external mode builder (CTA-861, WhateverGreen RGB8 priority, Pin D 8.64 Gbps fallback).
inline DpExternalModes buildDpExternalModesWithPolicy(const EdidInfo &edid,
                                                      const edid_quirks::CtaEdidCaps &cta,
                                                      const branch::BranchCaps &branch,
                                                      DpLink link,
                                                      bool allowY420,
                                                      DpPixelFormat &outFormat,
                                                      edid_quirks::ModeDecision &outDecision)
{
  outFormat = DpPixelFormat::Rgb8;
  outDecision = edid_quirks::ModeDecision{};
  DpExternalModes table;
  if (!validDpLink(link) || link.rateKhz > kPianoDpMaxRateKhz ||
      edid.modeCount > EdidInfo::kMaxModes || edid.tile.multiTile() || !edid.modeCount) {
    return table;
  }

  edid_quirks::LinkBudget budget{};
  budget.dpRateKhz = link.rateKhz;
  budget.dpLanes = link.lanes;
  budget.isHdmiPath = branch.isHdmiLike();
  budget.branchMaxTmdsKhz = branch.effectiveMaxTmdsKhz();
  budget.sinkMaxTmdsKhz = cta.maxSinkTmdsKhz();
  budget.branchSupportsY420 =
      branch.ports[branch.activePortIndex].valid &&
      (branch.ports[branch.activePortIndex].ycbcr420PassThrough ||
       branch.ports[branch.activePortIndex].ycbcr444To420Conv);
  budget.allowY420Fallback = allowY420;
  budget.mmcxTurboReady = true;
  budget.maxDpuPipes = 2u;

  edid_quirks::ModeCandidate cands[EdidInfo::kMaxModes]{};
  for (size_t i = 0; i < edid.modeCount; ++i) {
    const DpTiming &t = edid.modes[i].timing;
    const uint32_t framePixels = uint32_t(t.hActive + t.hBlank) * uint32_t(t.vActive + t.vBlank);
    const uint16_t hz = framePixels
                            ? uint16_t((uint64_t(t.pixelKhz) * 1000ull + framePixels / 2u) / framePixels)
                            : 60u;
    cands[i] = edid_quirks::ModeCandidate{
        t.pixelKhz, t.hActive, t.hBlank, t.hSyncWidth, t.vActive, t.vBlank, hz, edid.modes[i].vic, t.interlaced};
  }

  const int best = edid_quirks::selectBestExternalMode(cands, edid.modeCount, cta, budget, outDecision);
  if (best < 0 || !outDecision.accepted) {
    return table;
  }
  outFormat = (outDecision.encoding == edid_quirks::PixelEncoding::Ycbcr420)
                  ? DpPixelFormat::Ycbcr420
                  : DpPixelFormat::Rgb8;

  auto appendFromEdid = [&](size_t idx) {
    if (table.count >= DpExternalModes::kMaxModes) return;
    const DpTiming &t = edid.modes[idx].timing;
    if (!validDpTiming(t) || t.interlaced || !t.separateSync || !validFakeRaster(t.hActive, t.vActive)) return;
    const edid_quirks::ModeDecision dec = edid_quirks::evaluateMode(cands[idx], cta, budget);
    if (!dec.accepted || dec.encoding != outDecision.encoding) return;
    const uint16_t hTotal = uint16_t(t.hActive + t.hBlank);
    const uint16_t vTotal = uint16_t(t.vActive + t.vBlank);
    const uint16_t hStart = uint16_t(t.hBlank - t.hSyncOffset);
    const uint16_t vStart = uint16_t(t.vBlank - t.vSyncOffset);
    const uint32_t pixelHz = t.pixelKhz * 1000u;
    const uint32_t framePixels = uint32_t(hTotal) * vTotal;
    if (!framePixels || pixelHz < uint64_t(framePixels) * kFakeMinRefreshHz ||
        pixelHz > uint64_t(framePixels) * kFakeMaxRefreshHz) return;
    const uint32_t refresh = uint32_t(((uint64_t(pixelHz) << 16) + framePixels / 2u) / framePixels);
    const DpExternalTiming timing{
        {hTotal, t.hActive, t.hSyncWidth, uint16_t(hStart - t.hSyncWidth), t.hSyncOffset, t.hSyncPositive},
        {vTotal, t.vActive, t.vSyncWidth, uint16_t(vStart - t.vSyncWidth), t.vSyncOffset, t.vSyncPositive},
        pixelHz,
        refresh,
    };
    for (size_t k = 0; k < table.count; ++k) {
      if (table.modes[k] == timing) return;
    }
    table.modes[table.count++] = timing;
  };

  appendFromEdid(static_cast<size_t>(best));
  for (size_t i = 0; i < edid.modeCount && table.count < DpExternalModes::kMaxModes; ++i) {
    if (i != static_cast<size_t>(best)) appendFromEdid(i);
  }
  return table;
}

} // namespace pianodp
