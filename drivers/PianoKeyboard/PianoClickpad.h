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
  uint32_t releaseRetries = 0;
  uint32_t releaseAbandoned = 0;
  uint32_t resets = 0;
};

namespace detail {
template <typename T>
struct IsBool {
  static constexpr bool value = false;
};
template <>
struct IsBool<bool> {
  static constexpr bool value = true;
};
template <typename Dispatch>
inline bool invokeDispatch(Dispatch &&dispatch, uint32_t mask)
{
  if constexpr (IsBool<decltype(dispatch(mask))>::value) {
    return dispatch(mask);
  } else {
    dispatch(mask);
    return true;
  }
}
}  // namespace detail

// Encodes a 7-byte Kind::pointer (kPointerDescriptor) HID input report carrying only the button mask.
inline void encodeButtonReport(uint32_t mask, uint8_t out[kPointerBytes])
{
  zero(out, kPointerBytes);
  out[0] = uint8_t(mask & 3u);
}

// Counts confident, actively touching fingers across an assembled logical WN8030 touchpad frame,
// matching Wn8030Piano.h Pointer's resting-thumb (bottom fifth y >= kRestY after invertY while another finger
// is above) and wide-separation (> 45 mm) rules so thumb-rest + index physical clicks register as Left.
inline uint32_t countConfidentFingers(const mt2::TpFrame &f, bool restingThumb = true, bool invertY = false)
{
  int32_t xs[mt2::TpFrame::kMaxSlots] = {};
  int32_t ys[mt2::TpFrame::kMaxSlots] = {};
  uint32_t seen = 0;
  bool aboveRest = false;
  for (unsigned i = 0; i < f.count && i < mt2::TpFrame::kMaxSlots; ++i) {
    if (!f.c[i].tip || !f.c[i].confident) continue;
    int32_t cy = f.c[i].y;
    if (cy < 0) cy = 0;
    if (cy > int32_t(kTouchYMax)) cy = int32_t(kTouchYMax);
    xs[seen] = f.c[i].x;
    ys[seen] = invertY ? (int32_t(kTouchYMax) - cy) : cy;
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

// Holds active contact coordinates steady for 50 ms across mechanical clickpad press/release edges
// (matching PointerConfig::pressSettleMs) so microswitch deflection does not slip the cursor,
// while releasing immediately if the user deliberately drags beyond kBreakoutCounts (~3.5 mm).
class PressSettler {
 public:
  static constexpr uint64_t kDefaultSettleUs = 50000ull;
  static constexpr int32_t kBreakoutCounts = 120;

  void configure(uint64_t settleUs) { settleUs_ = settleUs; }

  void filter(mt2::TpFrame &f, uint64_t tsUs, uint32_t phys)
  {
    phys &= 3u;
    if (phys != prevPhys_) {
      prevPhys_ = phys;
      clearAnchors();
      if (settleUs_ > 0ull) {
        settleUntilUs_ = tsUs + settleUs_;
        active_ = true;
        for (unsigned i = 0; i < f.count && i < mt2::TpFrame::kMaxSlots; ++i) {
          if (!f.c[i].tip) continue;
          anchors_[i] = {f.c[i].id, true, f.c[i].x, f.c[i].y};
        }
      } else {
        active_ = false;
      }
      return;
    }
    if (!active_) return;
    if (tsUs >= settleUntilUs_) {
      active_ = false;
      clearAnchors();
      return;
    }
    bool frozeAny = false;
    for (unsigned i = 0; i < f.count && i < mt2::TpFrame::kMaxSlots; ++i) {
      if (!f.c[i].tip) continue;
      Anchor *a = findAnchor(f.c[i].id);
      if (!a) {
        recordAnchor(f.c[i].id, f.c[i].x, f.c[i].y);
        continue;
      }
      const int32_t dx = f.c[i].x >= a->x ? (f.c[i].x - a->x) : (a->x - f.c[i].x);
      const int32_t dy = (f.c[i].y >= a->y ? (f.c[i].y - a->y) : (a->y - f.c[i].y)) * kYNum / kYDen;
      if (dx + dy >= kBreakoutCounts) {
        active_ = false;
        clearAnchors();
        return;
      }
      f.c[i].x = a->x;
      f.c[i].y = a->y;
      frozeAny = true;
    }
    if (frozeAny) ++settledFrames_;
  }

  void reset()
  {
    prevPhys_ = 0u;
    settleUntilUs_ = 0ull;
    active_ = false;
    clearAnchors();
  }

  bool active() const { return active_; }
  uint32_t settledFrames() const { return settledFrames_; }

 private:
  struct Anchor {
    uint8_t id = 0;
    bool valid = false;
    int32_t x = 0, y = 0;
  };
  void clearAnchors()
  {
    for (unsigned i = 0; i < mt2::TpFrame::kMaxSlots; ++i) anchors_[i] = Anchor{};
  }
  Anchor *findAnchor(uint8_t id)
  {
    for (unsigned i = 0; i < mt2::TpFrame::kMaxSlots; ++i)
      if (anchors_[i].valid && anchors_[i].id == id) return &anchors_[i];
    return nullptr;
  }
  void recordAnchor(uint8_t id, int32_t x, int32_t y)
  {
    for (unsigned i = 0; i < mt2::TpFrame::kMaxSlots; ++i) {
      if (!anchors_[i].valid) {
        anchors_[i] = {id, true, x, y};
        return;
      }
    }
  }

  uint64_t settleUs_ = kDefaultSettleUs;
  uint64_t settleUntilUs_ = 0ull;
  uint32_t prevPhys_ = 0u;
  bool active_ = false;
  Anchor anchors_[mt2::TpFrame::kMaxSlots] = {};
  uint32_t settledFrames_ = 0u;
};

// Latches click separation on press edge so button transitions stay symmetric even if a runtime
// toggle changes mid-drag or fingers lift while holding the mechanical clickpad button down.
// Retries failed release dispatches so a transient companion HID failure cannot leave a button stuck.
class Clickpad {
 public:
  static constexpr uint8_t kMaxReleaseRetries = 8u;

  template <typename Dispatch>
  bool retryRelease(Dispatch &&dispatch)
  {
    if (!releasePending_) return true;
    ++stats_.pointerDispatches;
    ++stats_.releaseRetries;
    if (detail::invokeDispatch(dispatch, 0u)) {
      releasePending_ = false;
      releaseRetryCount_ = 0u;
      forwarded_ = 0u;
      if (!pressed_) separate_ = false;
      return true;
    }
    if (++releaseRetryCount_ >= kMaxReleaseRetries) {
      // Companion HID is persistently closed/unavailable (e.g. session teardown/sleep): stop 125 Hz polling.
      releasePending_ = false;
      releaseRetryCount_ = 0u;
      forwarded_ = 0u;
      if (!pressed_) separate_ = false;
      ++stats_.releaseAbandoned;
    }
    return false;
  }

  template <typename Dispatch>
  uint32_t frame(uint32_t physical, uint32_t confidentFingers, bool enabled, Dispatch &&dispatch)
  {
    const uint32_t phys = physical & 3u;
    if (releasePending_) (void)retryRelease(dispatch);
    if (!pressed_ && !releasePending_ && phys) separate_ = enabled;
    if (!separate_) {
      pressed_ = phys;
      if (phys) ++stats_.passthroughFrames;
      return phys;
    }
    if (phys != pressed_) {
      const uint32_t nextMask = (phys == 1u && confidentFingers >= 2u) ? 2u : phys;
      ++stats_.pointerDispatches;
      const bool ok = detail::invokeDispatch(dispatch, nextMask);
      if (nextMask == 0u) {
        if (ok) {
          forwarded_ = 0u;
          releasePending_ = false;
          releaseRetryCount_ = 0u;
        } else if (forwarded_ != 0u) {
          // Keep forwarded_ non-zero and retry release on subsequent frames/ticks (bounded by kMaxReleaseRetries).
          if (!releasePending_) releaseRetryCount_ = 0u;
          releasePending_ = true;
        }
      } else if (ok) {
        forwarded_ = nextMask;
        releasePending_ = false;
        releaseRetryCount_ = 0u;
        ++stats_.separatedPresses;
        if (forwarded_ == 2u) ++stats_.rightClicks;
      } else {
        // Press failure: if an earlier press is still latched on the companion HID (forwarded_ != 0),
        // preserve forwarded_ and releasePending_ instead of dropping its pending release.
        if (forwarded_ != 0u) {
          if (!releasePending_) releaseRetryCount_ = 0u;
          releasePending_ = true;
        } else {
          releasePending_ = false;
          releaseRetryCount_ = 0u;
        }
      }
      pressed_ = phys;
    }
    if (!phys && !releasePending_) separate_ = false;
    return 0u;
  }

  template <typename Dispatch>
  void reset(Dispatch &&dispatch)
  {
    const bool hadButton = forwarded_ != 0u || releasePending_;
    if (hadButton) {
      ++stats_.pointerDispatches;
      if (detail::invokeDispatch(dispatch, 0u)) {
        forwarded_ = 0u;
        releasePending_ = false;
        releaseRetryCount_ = 0u;
      } else if (++releaseRetryCount_ >= kMaxReleaseRetries) {
        forwarded_ = 0u;
        releasePending_ = false;
        releaseRetryCount_ = 0u;
        ++stats_.releaseAbandoned;
      } else {
        releasePending_ = true;
      }
    }
    if (pressed_ || hadButton || separate_) ++stats_.resets;
    pressed_ = 0u;
    if (!releasePending_) separate_ = false;
  }

  uint32_t pressed() const { return pressed_; }
  uint32_t forwarded() const { return forwarded_; }
  bool separate() const { return separate_; }
  bool releasePending() const { return releasePending_; }
  uint8_t releaseRetryCount() const { return releaseRetryCount_; }
  const ClickpadStats &stats() const { return stats_; }

 private:
  uint32_t pressed_ = 0u;
  uint32_t forwarded_ = 0u;
  bool separate_ = false;
  bool releasePending_ = false;
  uint8_t releaseRetryCount_ = 0u;
  ClickpadStats stats_{};
};

}  // namespace clickpad
}  // namespace pianokeyboard
#endif
