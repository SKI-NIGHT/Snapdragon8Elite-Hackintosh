// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared GICv3 SPI 133 (INTID 165, dwc_usb3) atomic interrupt router for dual-role USB on SM8750.
// ArmCpu's armcpu_spi_attach() allows one handler per INTID and has no detach. This mux attaches SPI 133 once
// in ARMPlatformStandIn and atomically routes it between PianoDwc3 (Device mode) and PianoUsbHostNub (Host mode)
// across controller handoffs so BOTH modes run on real hardware SPI 133 interrupts with zero polling.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
namespace pianousb {

constexpr uint32_t kSpiOwnerNone = 0u;
constexpr uint32_t kSpiOwnerDevice = 1u;   // PianoDwc3
constexpr uint32_t kSpiOwnerHost = 2u;     // PianoUsbHostNub / PianoXhciHost

// Pure portable state machine for unit testing and kernel implementation.
// Thread-context claim()/release() are serialized by claimLock; primaryIsr() is strictly lock-free.
struct Spi133MuxState {
  volatile uint32_t claimLock = 0u;
  volatile uint32_t attached = 0u;
  volatile uint32_t tripped = 0u;
  volatile uint32_t owner = kSpiOwnerNone;
  void (*volatile handler)(void *) = nullptr;
  void *volatile ctx = nullptr;
  volatile uint32_t inIsr = 0u;
  volatile uint64_t dispatches = 0u;
  volatile uint64_t orphans = 0u;
  uint32_t readback = 0u;
  uint64_t router = 0u;

  template <class Hal>
  void lockThreads(Hal &h)
  {
    while (__atomic_exchange_n(&claimLock, 1u, __ATOMIC_ACQUIRE) != 0u) h.spinPause();
  }

  void unlockThreads()
  {
    __atomic_store_n(&claimLock, 0u, __ATOMIC_RELEASE);
  }

  template <class Hal>
  int claim(Hal &h, uint32_t who, void (*fn)(void *), void *c, bool unmaskNow, uint32_t *rbOut, uint64_t *rtOut)
  {
    if (who != kSpiOwnerDevice && who != kSpiOwnerHost) return -22;
    if (!fn) return -22;
    lockThreads(h);
    if (__atomic_load_n(&tripped, __ATOMIC_ACQUIRE) != 0u) {
      unlockThreads();
      return -16;
    }
    if (__atomic_load_n(&attached, __ATOMIC_ACQUIRE) == 0u) {
      const int rc = h.attachOnce(&readback, &router);
      if (rc != 0) {
        unlockThreads();
        return rc;
      }
      __atomic_store_n(&attached, 1u, __ATOMIC_RELEASE);
    }
    h.maskGicd();
    __atomic_store_n(&handler, static_cast<void (*)(void *)>(nullptr), __ATOMIC_RELEASE);
    __atomic_store_n(&owner, kSpiOwnerNone, __ATOMIC_RELEASE);
    h.drainIsr(&inIsr);
    // All in-flight ISRs have drained; safe to install ctx before publishing handler (release-acquire pair).
    __atomic_store_n(&ctx, c, __ATOMIC_RELAXED);
    __atomic_store_n(&handler, fn, __ATOMIC_RELEASE);
    __atomic_store_n(&owner, who, __ATOMIC_RELEASE);
    if (rbOut) *rbOut = readback;
    if (rtOut) *rtOut = router;
    if (unmaskNow && __atomic_load_n(&tripped, __ATOMIC_ACQUIRE) == 0u) h.unmaskGicd();
    unlockThreads();
    return 0;
  }

  template <class Hal>
  void release(Hal &h, uint32_t who)
  {
    lockThreads(h);
    if (__atomic_load_n(&owner, __ATOMIC_ACQUIRE) != who) {
      unlockThreads();
      return;
    }
    h.maskGicd();
    __atomic_store_n(&handler, static_cast<void (*)(void *)>(nullptr), __ATOMIC_RELEASE);
    __atomic_store_n(&owner, kSpiOwnerNone, __ATOMIC_RELEASE);
    // Keep ctx valid until every in-flight primaryIsr() that loaded handler has returned.
    h.drainIsr(&inIsr);
    __atomic_store_n(&ctx, static_cast<void *>(nullptr), __ATOMIC_RELEASE);
    unlockThreads();
  }

  template <class Hal>
  void mask(Hal &h, uint32_t who)
  {
    if (__atomic_load_n(&owner, __ATOMIC_ACQUIRE) != who) return;
    h.maskGicd();
  }

  template <class Hal>
  void unmask(Hal &h, uint32_t who)
  {
    if (__atomic_load_n(&tripped, __ATOMIC_ACQUIRE) != 0u) return;
    if (__atomic_load_n(&owner, __ATOMIC_ACQUIRE) != who) return;
    h.unmaskGicd();
  }

  template <class Hal>
  void trip(Hal &h, uint32_t who)
  {
    if (__atomic_load_n(&owner, __ATOMIC_ACQUIRE) != who && who != kSpiOwnerNone) return;
    __atomic_store_n(&tripped, 1u, __ATOMIC_RELEASE);
    h.maskGicd();
  }

  bool liveFor(uint32_t who) const
  {
    return __atomic_load_n(&attached, __ATOMIC_ACQUIRE) != 0u &&
           __atomic_load_n(&tripped, __ATOMIC_ACQUIRE) == 0u &&
           __atomic_load_n(&owner, __ATOMIC_ACQUIRE) == who;
  }

  bool isAttached() const
  {
    return __atomic_load_n(&attached, __ATOMIC_ACQUIRE) != 0u;
  }

  template <class Hal>
  void primaryIsr(Hal &h)
  {
    __atomic_fetch_add(&inIsr, 1u, __ATOMIC_ACQ_REL);
    void (*fn)(void *) = __atomic_load_n(&handler, __ATOMIC_ACQUIRE);
    if (fn && __atomic_load_n(&tripped, __ATOMIC_ACQUIRE) == 0u) {
      void *c = __atomic_load_n(&ctx, __ATOMIC_RELAXED);
      __atomic_fetch_add(&dispatches, 1u, __ATOMIC_RELAXED);
      fn(c);
    } else {
      // Orphan level-high SPI 133 during handoff window or after storm trip: mask immediately so EOI never storms.
      h.maskGicd();
      __atomic_fetch_add(&orphans, 1u, __ATOMIC_RELAXED);
    }
    __atomic_fetch_sub(&inIsr, 1u, __ATOMIC_RELEASE);
  }
};

}  // namespace pianousb

extern "C" {
#endif

int piano_usb_spi133_claim(uint32_t owner, void (*handler)(void *), void *ctx, int unmask_now,
                           uint32_t *readback, uint64_t *router);
void piano_usb_spi133_release(uint32_t owner);
void piano_usb_spi133_mask(uint32_t owner);
void piano_usb_spi133_unmask(uint32_t owner);
void piano_usb_spi133_trip(uint32_t owner);
int piano_usb_spi133_live(uint32_t owner);
uint64_t piano_usb_spi133_count(void);

#ifdef __cplusplus
}
#endif
