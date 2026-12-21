// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdio>
#include <thread>
#include "NubInterrupt.h"
#include "XhciPeripheralPower.h"

namespace {
struct FakeTarget { int id = 0; };
struct FakeNub { int id = 0; };
int gHits = 0;
FakeNub *gLastNub = nullptr;
void fakeAction(FakeTarget *, void *ref, FakeNub *nub, int)
{
  auto *cnt = static_cast<int *>(ref);
  ++(*cnt);
  gLastNub = nub;
}
void noopSleep(unsigned) {}
}  // namespace

int main()
{
  using namespace pianousbhost;
  FakeTarget t{1};
  FakeNub n1{1}, n2{2};
  NubSource<void (*)(FakeTarget *, void *, FakeNub *, int), FakeTarget, FakeNub> s;

  // Closed on boot: open() clears state.
  if (s.enable(&n1) || s.deliver()) return 1;
  s.open();
  if (!s.install(&t, fakeAction, &gHits, &n1)) return 2;
  if (s.install(&t, fakeAction, &gHits, &n1)) return 3;   // duplicate rejected
  if (s.deliver()) return 4;   // disabled until enable()
  if (!s.enable(&n1)) return 5;
  if (!s.deliver() || gHits != 1 || gLastNub != &n1) return 6;

  // Foreign nub calls must be ignored cleanly.
  if (s.enable(&n2) || s.stale != 1) return 7;
  s.disable(&n2);
  if (!s.live() || s.stale != 2) return 8;
  if (!s.remove(&n2, noopSleep, 10) || !s.registered()) return 9;

  // Apple xHCI register -> unregister -> re-register sequence.
  s.disable(&n1);
  if (s.deliver()) return 10;
  if (!s.remove(&n1, noopSleep, 10) || s.registered()) return 11;
  if (!s.install(&t, fakeAction, &gHits, &n1) || !s.enable(&n1)) return 12;
  if (!s.deliver() || gHits != 2) return 13;

  // Session close refuses further deliveries and enables; new session open() works on n2.
  if (!s.close(noopSleep, 10)) return 14;
  if (s.enable(&n1) || s.deliver()) return 15;
  s.open();
  if (!s.install(&t, fakeAction, &gHits, &n2) || !s.enable(&n2)) return 16;
  if (!s.deliver() || gHits != 3 || gLastNub != &n2) return 17;

  // Close waits for in-flight handler.
  std::thread worker([&] {
    while (__atomic_load_n(&s.inFlight, __ATOMIC_SEQ_CST) == 0) {}
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  });
  __atomic_add_fetch(&s.inFlight, 1u, __ATOMIC_SEQ_CST);
  std::thread closer([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    __atomic_sub_fetch(&s.inFlight, 1u, __ATOMIC_SEQ_CST);
  });
  if (!s.close([](unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }, 200)) return 18;
  worker.join();
  closer.join();

  // IRQ latency policy sanity check.
  const auto spi = analyzeIrqDelivery(true, false, false);
  const auto poll = analyzeIrqDelivery(false, false, true);
  if (!spi.spi133Attached || !spi.isochAudioSafe || spi.worstCaseLatencyUs != 25) return 19;
  if (!poll.polled1Khz || poll.isochAudioSafe || poll.worstCaseLatencyUs != 1000) return 20;

  std::printf("PASS: nub_interrupt_host\n");
  return 0;
}
