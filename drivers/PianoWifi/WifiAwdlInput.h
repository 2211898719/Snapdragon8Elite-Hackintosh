// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "PianoWifiNet.h"

namespace pianowifi::awdl {

// Build an ordered chain only from complete, independently owned packets.
// ifnet_input takes ownership of the entire chain even on failure.
template<class Packet, class Copy, class Link, class Submit>
uint32_t inputBatch(const piano_awdl_rx_frame *frames, uint32_t count, Copy copy, Link link, Submit submit)
{
  if (!frames || !count || count > PIANO_WIFI_AWDL_RX_BATCH_MAX) return 0;
  Packet head = nullptr, tail = nullptr;
  uint32_t good = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const auto &f = frames[i];
    if (!f.data || f.length < 14u || f.length > 1514u) continue;
    Packet m = copy(f.data, f.length);
    if (!m) continue;
    if (tail) link(tail, m);
    else head = m;
    tail = m;
    ++good;
  }
  if (!head) return 0;
  link(tail, nullptr);
  return submit(head) == 0 ? good : 0u;
}

}  // namespace pianowifi::awdl
