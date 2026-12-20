// SPDX-License-Identifier: BSD-2-Clause-Patent
// Build: clang++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -I.. schedutil_busy_host.cpp -o /tmp/schedutil_busy_host && /tmp/schedutil_busy_host
#include <cstdio>
#include "Schedutil.h"
using namespace pianothermal;
static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
int main()
{
  static const uint32_t k[] = {1017600, 1209600, 1401600, 1689600, 1958400, 2246400, 2438400, 2649600,
                               2841600, 3072000, 3283200, 3513600, 3801600, 4089600, 4204800, 4320000};
  scmi::Domain d{};
  d.count = 16;
  for (unsigned i = 0; i < 16; ++i) d.levels[i].khz = k[i];
  CHECK(schedutil::busyFloorKhz(d, 0, 1000) == 4320000);
  CHECK(schedutil::busyFloorKhz(d, 0, 900) == 4320000);
  CHECK(schedutil::busyFloorKhz(d, 0, -1) == 0);
  CHECK(schedutil::busyFloorKhz(d, 0, 0) == 1017600);
  CHECK(schedutil::busyFloorKhz(d, 13, 400) == 2246400);
  std::printf(failures ? "schedutil_busy_host: %d FAILED\n" : "schedutil_busy_host: all passed\n", failures);
  return failures != 0;
}
