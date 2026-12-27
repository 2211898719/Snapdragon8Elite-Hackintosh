/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include "piano_wake_guard.h"

int
main(void)
{
	for (unsigned wanted = 0; wanted < 64; wanted++) {
		for (unsigned armed = 0; armed < 64; armed++) {
			bool key_missing = (wanted & PIANO_SRC_POWER) && !(armed & PIANO_SRC_POWER);
			assert(piano_wake_can_arm(wanted, armed, 8) == !key_missing);
			assert(piano_wake_can_arm(wanted, armed, 0) ==
			    (!key_missing && (armed & wanted & 31) != 0));
		}
	}
	struct piano_wake_guard g = { 0 };
	for (unsigned i = 0; i < 50; i++) {
		assert(!piano_wake_read_lost(&g, PIANO_SRC_POWER, false, false, i * 20, 1000));
	}
	assert(!piano_wake_read_lost(&g, PIANO_SRC_POWER, true, false, 1000, 1000));
	assert(!piano_wake_read_lost(&g, PIANO_SRC_POWER, false, false, 1020, 1000));
	assert(!piano_wake_read_lost(&g, PIANO_SRC_POWER, false, false, 2019, 1000));
	assert(piano_wake_read_lost(&g, PIANO_SRC_POWER | PIANO_SRC_USB, false, true, 2020, 1000));
	assert(g.samples == 54 && g.errors == 53);
	assert(!piano_wake_read_lost(&g, 0, false, false, 3000, 1000));
	assert(!piano_wake_read_lost(&g, PIANO_SRC_USB, false, false, 4000, 1000));
	assert(!piano_wake_read_lost(&g, PIANO_SRC_USB | PIANO_SRC_VOLUME_DOWN, true, false, 5000, 1000));
	assert(!piano_wake_read_lost(&g, PIANO_SRC_USB, false, false, UINT64_MAX - 499, 1000));
	assert(piano_wake_read_lost(&g, PIANO_SRC_USB, false, false, 500, 1000));
	for (int i = 0; i < 64; i++) {
		assert(piano_wake_test_enabled(i & 1 ? 1600 : 0, (i >> 1) & 1, i & 4 ? 1 : 3, i & 8 ? 8 : 0,
		    i & 16 ? 20 : 50, (i & 32) != 0) == (i == 63));
	}
	struct piano_pm_wake b = { .src = PIANO_SRC_POWER };
	assert(!piano_wake_trial_edge(&b, false, 0));
	assert(!piano_wake_trial_edge(&b, true, PIANO_PON_KPDPWR));
	assert(piano_wake_trial_edge(&b, true, 0x10) == PIANO_WAKE_TEST_KEY);
	assert(!b.power_down);
	assert(piano_pm_wake_check(&b, true, 0x90, 0, 0, false, 0) == PIANO_PM_WAKE_POWER_KEY);
	assert(!piano_wake_trial_edge(&b, true, 0x10));
	assert(!piano_pm_wake_check(&b, true, 0x10, 0, 0, false, 0));
	b.src |= PIANO_SRC_VOLUME_DOWN;
	assert(!piano_wake_trial_edge(&b, true, 0x10));
	puts("test_piano_wake_guard: all checks passed");
	return 0;
}
