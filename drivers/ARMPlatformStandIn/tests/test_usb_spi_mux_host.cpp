// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdio>
#include <stdint.h>
#include "../../include/PianoUsbSpiMux.h"

namespace {

int gFailures = 0;
#define CHECK(cond)                                                                         \
  do {                                                                                      \
    if (!(cond)) {                                                                          \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
      ++gFailures;                                                                          \
    }                                                                                       \
  } while (0)

struct FakeHal {
  int attachCalls = 0;
  int attachRet = 0;
  bool gicdEnabled = false;
  int masks = 0, unmasks = 0, drains = 0;
  void (*onDrain)(void *) = nullptr;
  void *onDrainArg = nullptr;

  void spinPause() {}

  int attachOnce(uint32_t *rb, uint64_t *rt)
  {
    ++attachCalls;
    if (attachRet != 0) return attachRet;
    if (rb) *rb = 0xa003u;
    if (rt) *rt = 0u;
    gicdEnabled = false;
    return 0;
  }
  void maskGicd() { gicdEnabled = false; ++masks; }
  void unmaskGicd() { gicdEnabled = true; ++unmasks; }
  void drainIsr(volatile uint32_t *inIsr)
  {
    ++drains;
    if (onDrain) onDrain(onDrainArg);
    CHECK(*inIsr == 0u);
  }
};

int gDevHits = 0, gHostHits = 0;
void devHandler(void *c) { gDevHits += *static_cast<int *>(c); }
void hostHandler(void *c) { gHostHits += *static_cast<int *>(c); }

}  // namespace

int main()
{
  using namespace pianousb;
  Spi133MuxState mux;
  FakeHal h;
  int devArg = 1, hostArg = 10;
  uint32_t rb = 0;
  uint64_t rt = 99;

  // 1. Device claims first: attaches once and unmasks immediately.
  CHECK(mux.claim(h, kSpiOwnerDevice, devHandler, &devArg, true, &rb, &rt) == 0);
  CHECK(h.attachCalls == 1 && h.gicdEnabled && rb == 0xa003u && rt == 0u);
  CHECK(mux.liveFor(kSpiOwnerDevice) && !mux.liveFor(kSpiOwnerHost));

  // 2. Primary ISR dispatches to Device.
  mux.primaryIsr(h);
  CHECK(gDevHits == 1 && gHostHits == 0 && mux.dispatches == 1 && mux.orphans == 0);

  // 3. Foreign Host mask/unmask/release ignored while Device owns SPI 133.
  mux.mask(h, kSpiOwnerHost);
  CHECK(h.gicdEnabled);
  mux.release(h, kSpiOwnerHost);
  CHECK(mux.liveFor(kSpiOwnerDevice));

  // 4. Device releases -> GICD masked, orphan ISR masks cleanly without crashing.
  mux.release(h, kSpiOwnerDevice);
  CHECK(!h.gicdEnabled && !mux.liveFor(kSpiOwnerDevice));
  h.gicdEnabled = true;  // simulate spurious level arrival during handoff
  mux.primaryIsr(h);
  CHECK(!h.gicdEnabled && mux.orphans == 1 && gDevHits == 1 && gHostHits == 0);

  // 5. Host claims -> reuses single armcpu_spi_attach slot, starts masked until unmask().
  CHECK(mux.claim(h, kSpiOwnerHost, hostHandler, &hostArg, false, &rb, &rt) == 0);
  CHECK(h.attachCalls == 1 && !h.gicdEnabled && mux.liveFor(kSpiOwnerHost));
  mux.unmask(h, kSpiOwnerHost);
  CHECK(h.gicdEnabled);
  mux.primaryIsr(h);
  CHECK(gHostHits == 10 && gDevHits == 1 && mux.dispatches == 2);
  mux.mask(h, kSpiOwnerHost);
  CHECK(!h.gicdEnabled);

  // 6. Host releases -> Device re-claims after unplug (zero polling across repeated handoffs!).
  mux.release(h, kSpiOwnerHost);
  CHECK(!mux.liveFor(kSpiOwnerHost));
  CHECK(mux.claim(h, kSpiOwnerDevice, devHandler, &devArg, true, &rb, &rt) == 0);
  CHECK(h.attachCalls == 1 && h.gicdEnabled && mux.liveFor(kSpiOwnerDevice));
  mux.primaryIsr(h);
  CHECK(gDevHits == 2 && gHostHits == 10);

  // 7. release() preserves non-null ctx until drainIsr() completes (no fn(nullptr) race).
  {
    void *ctxObservedDuringDrain = nullptr;
    struct DrainCtx { Spi133MuxState *m; void **out; } dctx{&mux, &ctxObservedDuringDrain};
    h.onDrain = [](void *p) {
      auto *dc = static_cast<DrainCtx *>(p);
      *dc->out = __atomic_load_n(&dc->m->ctx, __ATOMIC_ACQUIRE);
    };
    h.onDrainArg = &dctx;
    mux.release(h, kSpiOwnerDevice);
    h.onDrain = nullptr;
    h.onDrainArg = nullptr;
    CHECK(ctxObservedDuringDrain == &devArg);
    CHECK(__atomic_load_n(&mux.ctx, __ATOMIC_ACQUIRE) == nullptr);
    CHECK(mux.claim(h, kSpiOwnerDevice, devHandler, &devArg, true, &rb, &rt) == 0);
  }

  // 8. Storm trip disables permanently and refuses unmask/reclaim.
  mux.trip(h, kSpiOwnerDevice);
  CHECK(!h.gicdEnabled && !mux.liveFor(kSpiOwnerDevice));
  mux.unmask(h, kSpiOwnerDevice);
  CHECK(!h.gicdEnabled);
  CHECK(mux.claim(h, kSpiOwnerHost, hostHandler, &hostArg, true, &rb, &rt) != 0);

  if (gFailures) {
    std::printf("test_usb_spi_mux_host: %d failure(s)\n", gFailures);
    return 1;
  }
  std::printf("test_usb_spi_mux_host: all 8 scenarios passed\n");
  return 0;
}
