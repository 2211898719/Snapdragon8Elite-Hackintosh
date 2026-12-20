// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room companion pointer physical clickpad split for PianoKeyboard MT2 (piano-keyboard-mt2=1).
// Specification source: reference/Snapdragon-Hackintosh/tools/stage1-kc/native-input/X1EClickpad.h (MIT)
// and SnapI2CHID/pointer.cpp (MIT). Zero GPL-2.0 code.
#ifndef PIANO_KEYBOARD_CLICKPAD_H
#define PIANO_KEYBOARD_CLICKPAD_H

#include <stdint.h>
#include "Wn8030Piano.h"
#include "PianoMt2.h"

namespace pianokeyboard {
namespace clickpad {

struct ClickpadStats {
  uint32_t separatedPresses = 0;
  uint32_t rightClicks = 0;
  uint32_t passthroughFrames = 0;
  uint32_t pointerDispatches = 0;
  uint32_t resets = 0;
};

// Encodes a 7-byte Kind::pointer (kPointerDescriptor) HID input report carrying only the button mask.
inline void encodeButtonReport(uint32_t mask, uint8_t out[kPointerBytes])
{
  zero(out, kPointerBytes);
  out[0] = uint8_t(mask & 3u);
}

// Counts confident, actively touching fingers across an assembled logical WN8030 touchpad frame,
// matching Wn8030Piano.h Pointer's resting-thumb (bottom fifth y >= kRestY while another finger is
// above) and wide-separation (> 45 mm) rules so thumb-rest + index physical clicks register as Left.
inline uint32_t countConfidentFingers(const mt2::TpFrame &f, bool restingThumb = true)
{
  int32_t xs[mt2::TpFrame::kMaxSlots] = {};
  int32_t ys[mt2::TpFrame::kMaxSlots] = {};
  uint32_t seen = 0;
  bool aboveRest = false;
  for (unsigned i = 0; i < f.count && i < mt2::TpFrame::kMaxSlots; ++i) {
    if (!f.c[i].tip || !f.c[i].confident) continue;
    xs[seen] = f.c[i].x;
    ys[seen] = f.c[i].y;
    if (ys[seen] < int32_t(kRestY)) aboveRest = true;
    ++seen;
  }
  uint32_t confident = 0;
  int32_t fx[2] = {}, fy[2] = {};
  for (uint32_t i = 0; i < seen; ++i) {
    if (restingThumb && aboveRest && ys[i] >= int32_t(kRestY)) continue;
    if (confident < 2u) {
      fx[confident] = xs[i];
      fy[confident] = ys[i];
    }
    ++confident;
  }
  if (restingThumb && confident == 2u) {
    const int64_t dx = int64_t(fx[1] - fx[0]);
    const int64_t dy = int64_t(fy[1] - fy[0]) * int64_t(kYNum) / int64_t(kYDen);
    const int64_t far = 45ll * 34ll;  // Wn8030Piano.h PointerConfig::secondaryMm (45 mm @ 34 X counts/mm)
    if (dx * dx + dy * dy > far * far) return 1u;
  }
  return confident;
}

// Latches click separation on press edge so button transitions stay symmetric even if a runtime
// toggle changes mid-drag or fingers lift while holding the mechanical clickpad button down.
class Clickpad {
 public:
  template <typename Dispatch>
  uint32_t frame(uint32_t physical, uint32_t confidentFingers, bool enabled, Dispatch &&dispatch)
  {
    const uint32_t phys = physical & 3u;
    if (!pressed_ && phys) separate_ = enabled;
    if (!separate_) {
      pressed_ = phys;
      if (phys) ++stats_.passthroughFrames;
      return phys;
    }
    if (phys != pressed_) {
      forwarded_ = (phys == 1u && confidentFingers >= 2u) ? 2u : phys;
      if (forwarded_) ++stats_.separatedPresses;
      if (forwarded_ == 2u) ++stats_.rightClicks;
      ++stats_.pointerDispatches;
      dispatch(forwarded_);
      pressed_ = phys;
    }
    if (!phys) separate_ = false;
    return 0u;
  }

  template <typename Dispatch>
  void reset(Dispatch &&dispatch)
  {
    const bool hadButton = forwarded_ != 0u;
    if (hadButton) {
      ++stats_.pointerDispatches;
      dispatch(0u);
    }
    if (pressed_ || hadButton || separate_) ++stats_.resets;
    pressed_ = 0u;
    forwarded_ = 0u;
    separate_ = false;
  }

  uint32_t pressed() const { return pressed_; }
  uint32_t forwarded() const { return forwarded_; }
  bool separate() const { return separate_; }
  const ClickpadStats &stats() const { return stats_; }

 private:
  uint32_t pressed_ = 0u;
  uint32_t forwarded_ = 0u;
  bool separate_ = false;
  ClickpadStats stats_{};
};

}  // namespace clickpad
}  // namespace pianokeyboard
#endif
