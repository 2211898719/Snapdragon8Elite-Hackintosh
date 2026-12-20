// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdio>
#include <cstdlib>
#include "BitI2c.h"
#include "PianoI2cRecovery.h"

#define CHECK(cond) do { \
  if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    std::abort(); \
  } \
} while (0)

struct FakeLines {
  bool sdaOut = true, sclOut = true;
  bool slaveSdaLow = false, slaveSclLow = false;
  unsigned sclToggles = 0;
  bool sda() const { return sdaOut && !slaveSdaLow; }
  bool scl() const { return sclOut && !slaveSclLow; }
};

using namespace pianokeyboard;
static LineIo makeIo(FakeLines *f) {
  return LineIo{
    f,
    [](void *c, bool rel) { static_cast<FakeLines *>(c)->sdaOut = rel; },
    [](void *c, bool rel) { auto *x = static_cast<FakeLines *>(c); x->sclOut = rel; ++x->sclToggles; },
    [](void *c) { return static_cast<FakeLines *>(c)->sda(); },
    [](void *c) { return static_cast<FakeLines *>(c)->scl(); },
    [](void *, unsigned) {},
  };
}

int main() {
  using namespace pianokeyboard;

  // 1. BitI2c::recover releases SCL open-drain first and fails fast if slave holds SCL low.
  FakeLines stuckScl{};
  stuckScl.sclOut = false;
  stuckScl.slaveSclLow = true;
  stuckScl.slaveSdaLow = true;
  BitI2c bus;
  bus.configure(makeIo(&stuckScl), 5, 100);
  CHECK(!bus.recover());
  CHECK(stuckScl.sclOut);  // released even though slave kept SCL low

  // 2. BitI2c::recover clocks until SDA frees and finishes with STOP.
  FakeLines stuckSda{};
  stuckSda.sdaOut = false;
  stuckSda.slaveSdaLow = true;
  stuckSda.sclOut = false;
  LineIo io{
    &stuckSda,
    [](void *c, bool rel) { static_cast<FakeLines *>(c)->sdaOut = rel; },
    [](void *c, bool rel) {
      auto *x = static_cast<FakeLines *>(c);
      x->sclOut = rel;
      if (rel && ++x->sclToggles >= 4) x->slaveSdaLow = false;
    },
    [](void *c) { return static_cast<FakeLines *>(c)->sda(); },
    [](void *c) { return static_cast<FakeLines *>(c)->scl(); },
    [](void *, unsigned) {},
  };
  bus.configure(io, 5, 100);
  CHECK(bus.recover());

  // 3. I2cRecovery escalation: sleepNudge at streak 8 (2s cooldown) -> hardReload at 20 -> quiesced after 3 hard fails -> edge/healthy clear.
  I2cRecovery rec;
  uint64_t t = 1000;
  for (int i = 1; i <= 7; ++i) CHECK(rec.onFailure(t += 50, true) == I2cRecovery::Action::none);
  CHECK(rec.onFailure(t += 50, true) == I2cRecovery::Action::sleepNudge);
  CHECK(rec.softResets() == 1);
  // Cooldown prevents repeated sleepNudge before 2000ms
  CHECK(rec.onFailure(t += 50, true) == I2cRecovery::Action::none);
  for (int i = 0; i < 10; ++i) CHECK(rec.onFailure(t += 50, true) == I2cRecovery::Action::none);
  // Streak reaches 20 -> hardReload #1
  CHECK(rec.onFailure(t += 50, true) == I2cRecovery::Action::hardReload);
  rec.recordHardAttempt(t, false);
  CHECK(rec.hardResets() == 1 && !rec.isQuiesced());
  // Exponential backoff (500ms after #1): blocked before 500ms, fires at +500ms -> hardReload #2
  CHECK(rec.onFailure(t + 400, true) == I2cRecovery::Action::none);
  t += 500;
  CHECK(rec.onFailure(t, true) == I2cRecovery::Action::hardReload);
  rec.recordHardAttempt(t, true);
  // Healthy >= 30s clears hardRecoveries_
  rec.onHealthy(t + 1000);
  CHECK(rec.hardRecoveries() == 2);
  rec.onHealthy(t + 1000 + 30000);
  CHECK(rec.hardRecoveries() == 0);
  // Exhaust 3 failed hard attempts -> quiesced -> wake/cover edge unlocks
  for (unsigned k = 0; k < 3; ++k) {
    while (rec.onFailure(t += 10000, true) != I2cRecovery::Action::hardReload) {}
    rec.recordHardAttempt(t, false);
  }
  CHECK(rec.isQuiesced());
  CHECK(rec.onFailure(t + 50000, true) == I2cRecovery::Action::quiesced);
  rec.onWakeOrCoverEdge(true);
  CHECK(!rec.isQuiesced() && rec.hardRecoveries() == 0);

  std::puts("PASS test_i2c_recovery_host: all checks passed");
  return 0;
}
