// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdio>
#include "ControllerLoan.h"
#include "UsbcDrSwapBroker.h"

int main()
{
  using namespace pianousbhost;
  // 1. Attach-scoped loan (budgetMs = 0, test = false): no timeout expiry.
  {
    ControllerLoan l;
    if (!l.begin(1000, 0, false) || l.deadline != 0 || l.diagnostic) return 1;
    l.started();
    if (l.end(10000000ull, true, true, true, false) != LoanEnd::none) return 2;
    if (l.end(10000000ull, false, true, true, false) != LoanEnd::relay) return 3;
    if (l.end(10000000ull, true, false, true, false) != LoanEnd::unplug) return 4;
    if (l.end(10000000ull, true, true, false, false) != LoanEnd::role) return 5;
    if (l.end(10000000ull, true, true, true, false, true) != LoanEnd::failure) return 6;
    if (!l.returning()) return 7;
    l.returned(true, true, true);
    if (!l.latched || l.phase != LoanPhase::device) return 8;
    l.disconnected();
    if (l.latched || !l.canBegin()) return 9;
  }

  // 2. Diagnostic loan: must have non-zero bounded budget <= 3600 s.
  {
    ControllerLoan d;
    if (d.begin(1000, 0, true)) return 10;
    if (!d.begin(1000, 60000, true) || d.deadline != 61000 || !d.diagnostic) return 11;
    d.started();
    if (d.end(2000, true, false, false, false) != LoanEnd::none) return 12;
    if (d.end(3000, true, false, false, true) != LoanEnd::none || !d.sawDevice) return 13;
    if (d.end(4000, true, false, false, false) != LoanEnd::unplug) return 14;
    if (d.end(61000, true, false, false, true) != LoanEnd::timeout) return 15;
  }

  // 3. Explicit bounded loan budgetMs > 0, test = false.
  {
    ControllerLoan t;
    if (!t.begin(1000, 240000, false) || t.deadline != 241000) return 16;
    t.started();
    if (t.end(240999, true, true, true, false) != LoanEnd::none) return 17;
    if (t.end(241000, true, true, true, false) != LoanEnd::timeout) return 18;
  }

  // 4. UsbcDrSwapBroker C1 dead-man & SET_UOR emission.
  {
    pianousbc::UsbcDrSwapBroker b(100);
    pianousbc::DrSwapInputs in{};
    in.nowMs = 1000;
    in.ucsiReady = true;
    in.bootStrict = true;
    in.bootHost = true;
    in.bootDrSwap = true;
    in.plan.epoch = 1;
    in.plan.generation = 1;
    in.plan.valid = 1;
    in.plan.connected = 1;
    in.plan.power = 2;   // sink
    in.plan.partner = 1; // DFP
    in.plan.data = 2;    // UFP mismatch
    auto cmd1 = b.step(in);
    if (cmd1.emit || b.state() != pianousbc::DrSwapState::Armed) return 19;
    in.nowMs = 1100;
    auto cmd2 = b.step(in);
    if (!cmd2.emit || b.state() != pianousbc::DrSwapState::InFlight) return 20;
    // Dead-man expiry cancels immediately.
    in.nowMs = 1200;
    in.policy.expired = 1;
    auto cmd3 = b.step(in);
    if (!cmd3.cancel || b.state() != pianousbc::DrSwapState::Off ||
        b.reason() != pianousbc::DrSwapReason::PolicyExpired)
      return 21;
  }

  std::printf("PASS: session_lifecycle_host\n");
  return 0;
}
