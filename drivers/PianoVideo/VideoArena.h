// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
// Copyright (c) 2026 Leo Zhang. The same V3 bank, with independent backed session pages and invalid guards.
#pragma once
#include "VideoOps.h"
#include "VideoBuffers.h"
#include "VideoSmmu.h"
namespace pianovideo
{
namespace session
{
inline bool buildArena(vsmmu::Tables &t, const Layout &layout, const uint64_t *pages, uint32_t backingBytes = 0)
{
  const uint32_t arenaBytes = layout.arenaBytes();
  if (!backingBytes) backingBytes = arenaBytes;
  if (!t.cpu || !pages || (t.pa & 4095) || !t.usedPages || t.usedPages > t.pageCount ||
      !arenaBytes || layout.bytes > arenaBytes || arenaBytes > backingBytes ||
      (backingBytes & 4095u) || backingBytes > kArenaBytes ||
      t.pageCount < vsmmu::tablePagesForRange(kIovaBase, uint64_t(kArenaBase) + backingBytes))
    return false;
  const unsigned activePages = backingBytes / 4096u;
  static_assert(uint64_t(kArenaBase) + kArenaBytes == kIovaLimit, "arena ends at Iris dma_mask");
  for (unsigned i = 0; i < activePages; ++i)
    if (layout.mapped(i) && ((pages[i] & 4095) || !managedPage(pages[i])))
      return false;
  vsmmu::unmap(t, kArenaBase, kArenaPages);
  for (unsigned i = 0; i < activePages; ++i)
    if (layout.mapped(i) && !vsmmu::map(t, kArenaBase + 4096u * i, pages[i]))
      return false;
  for (unsigned i = 0; i < activePages; ++i)
    if (vsmmu::walk(t, kArenaBase + 4096u * i) != (layout.mapped(i) ? pages[i] : 0))
      return false;
  return vsmmu::walk(t, kArenaBase + 4096u * activePages) == 0;
}

inline void clearArena(vsmmu::Tables &t)
{
  vsmmu::unmap(t, kArenaBase, kArenaPages);
}

constexpr uint32_t kIovaChunk = 2u * 1024u * 1024u;
constexpr uint32_t kReclaimArenaBase = kCpStart + kCpSize;
constexpr uint32_t kReclaimArenaBytes = vsmmu::kZeroCopyBase - kReclaimArenaBase;

inline bool arenaRangeValid(uint32_t base, uint32_t bytes, uint32_t tablePages)
{
  if (!bytes || (base & (kIovaChunk - 1u)) || (bytes & 4095u)) return false;
  const uint64_t end = uint64_t(base) + bytes;
  const bool inPrimary = (base >= kArenaBase && end <= kIovaLimit);
  const bool inReclaim = (base >= kReclaimArenaBase && end <= vsmmu::kZeroCopyBase);
  if (!inPrimary && !inReclaim) return false;
  if (inReclaim && tablePages < vsmmu::tablePagesForRange(kReclaimArenaBase, kIovaLimit)) return false;
  return tablePages >= vsmmu::tablePagesForRange(kIovaBase, inPrimary ? end : uint64_t(kArenaBase));
}

inline bool buildArenaAt(vsmmu::Tables &t, uint32_t base, const Layout &layout, const uint64_t *pages,
                         uint32_t backingBytes = 0)
{
  const uint32_t arenaBytes = layout.arenaBytes();
  if (!backingBytes) backingBytes = arenaBytes;
  if (!t.cpu || !pages || (t.pa & 4095) || !t.usedPages || t.usedPages > t.pageCount ||
      !arenaBytes || layout.bytes > arenaBytes || arenaBytes > backingBytes ||
      !arenaRangeValid(base, backingBytes, t.pageCount))
    return false;
  const unsigned activePages = backingBytes / 4096u;
  for (unsigned i = 0; i < activePages; ++i)
    if (layout.mapped(i) && ((pages[i] & 4095) || !managedPage(pages[i])))
      return false;
  vsmmu::unmap(t, base, activePages);
  for (unsigned i = 0; i < activePages; ++i)
    if (layout.mapped(i) && !vsmmu::map(t, base + 4096u * i, pages[i]))
      return false;
  for (unsigned i = 0; i < activePages; ++i)
    if (vsmmu::walk(t, base + 4096u * i) != (layout.mapped(i) ? pages[i] : 0))
      return false;
  return true;
}

inline void clearArenaAt(vsmmu::Tables &t, uint32_t base, uint32_t backingBytes)
{
  if (!backingBytes || !arenaRangeValid(base, backingBytes, t.pageCount)) return;
  vsmmu::unmap(t, base, backingBytes / 4096u);
}

// 2 MiB-aligned first-fit SMMU IOVA sub-allocator over [0x80400000, 0xe0000000) (1,532 MiB)
// and optional reclaimed [0x25800000, 0x40000000) (424 MiB -> 1,956 MiB total).
struct IovaAllocator {
  struct Range {
    uint32_t base = 0;
    uint32_t size = 0;
  };
  static constexpr unsigned kMaxRanges = 16;
  Range freeRanges[kMaxRanges] = {};
  unsigned count = 0;
  bool reclaimEnabled = false;
  bool initialized = false;

  void init(bool reclaimLow = false)
  {
    initialized = true;
    reclaimEnabled = reclaimLow;
    count = 0;
    freeRanges[count++] = Range{kArenaBase, kArenaBytes};
    if (reclaimLow) freeRanges[count++] = Range{kReclaimArenaBase, kReclaimArenaBytes};
  }
  uint32_t totalFreeBytes() const
  {
    uint32_t sum = 0;
    for (unsigned i = 0; i < count; ++i) sum += freeRanges[i].size;
    return sum;
  }
  uint32_t alloc(uint32_t bytes)
  {
    if (!bytes) return 0;
    const uint64_t rounded = (uint64_t(bytes) + kIovaChunk - 1ull) & ~uint64_t(kIovaChunk - 1u);
    if (!rounded || rounded > 0xffffffffu) return 0;
    const uint32_t need = uint32_t(rounded);
    for (unsigned i = 0; i < count; ++i) {
      if (freeRanges[i].size < need) continue;
      const uint32_t base = freeRanges[i].base;
      if (freeRanges[i].size == need) {
        for (unsigned j = i + 1; j < count; ++j) freeRanges[j - 1] = freeRanges[j];
        --count;
      } else {
        freeRanges[i].base += need;
        freeRanges[i].size -= need;
      }
      return base;
    }
    return 0;
  }
  bool free(uint32_t base, uint32_t bytes)
  {
    if (!base || !bytes || (base & (kIovaChunk - 1u))) return false;
    const uint64_t rounded = (uint64_t(bytes) + kIovaChunk - 1ull) & ~uint64_t(kIovaChunk - 1u);
    if (!rounded || rounded > 0xffffffffu) return false;
    const uint32_t span = uint32_t(rounded);
    if (count >= kMaxRanges) return false;
    unsigned pos = 0;
    while (pos < count && freeRanges[pos].base < base) ++pos;
    if (pos > 0 && uint64_t(freeRanges[pos - 1].base) + freeRanges[pos - 1].size > base) return false;
    if (pos < count && uint64_t(base) + span > freeRanges[pos].base) return false;
    for (unsigned j = count; j > pos; --j) freeRanges[j] = freeRanges[j - 1];
    freeRanges[pos] = Range{base, span};
    ++count;
    unsigned w = 0;
    for (unsigned r = 0; r < count; ++r) {
      if (w > 0 && uint64_t(freeRanges[w - 1].base) + freeRanges[w - 1].size == freeRanges[r].base)
        freeRanges[w - 1].size += freeRanges[r].size;
      else
        freeRanges[w++] = freeRanges[r];
    }
    count = w;
    return true;
  }
};

} // namespace session
} // namespace pianovideo
