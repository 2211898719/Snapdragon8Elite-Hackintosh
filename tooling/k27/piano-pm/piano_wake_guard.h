/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Suspend wake policy. No bus access, writes or synthetic samples on the normal path. */
#ifndef PIANO_WAKE_GUARD_H
#define PIANO_WAKE_GUARD_H

#include "piano_pm_policy.h"

#define PIANO_WAKE_TEST_KEY   10
#define PIANO_WAKE_READ_ERROR 11

/* A requested power button must work even when other sources are available. A timer
 * alone is legitimate for a bounded test. Unknown mask bits cannot wake the CPU. */
static inline bool
piano_wake_can_arm(uint32_t wanted, uint32_t armed, uint32_t max_s)
{
	const uint32_t known = PIANO_SRC_POWER | PIANO_SRC_VOLUME_DOWN | PIANO_SRC_USB |
	    PIANO_SRC_LID | PIANO_SRC_KEYBOARD;
	return ((wanted & PIANO_SRC_POWER) == 0 || (armed & PIANO_SRC_POWER) != 0) &&
	       ((armed & wanted & known) != 0 || max_s != 0);
}

struct piano_wake_guard {
	uint64_t bad_since;
	uint64_t samples, errors;
	bool failing;
};

/* No busy retries. Give a transient PON failure the next scheduled sample. If the
 * required source stays unreadable for one second, resume with a separate reason. */
static inline bool
piano_wake_read_lost(struct piano_wake_guard *g, uint32_t armed, bool pon_ok, bool usb_ok,
    uint64_t now, uint64_t ticks_per_second)
{
	g->samples++;
	bool any_gpio = (armed & (PIANO_SRC_LID | PIANO_SRC_KEYBOARD)) != 0;
	bool volume = (armed & PIANO_SRC_VOLUME_DOWN) != 0;
	bool usb = (armed & PIANO_SRC_USB) != 0;
	bool failed = (armed & PIANO_SRC_POWER) ? !pon_ok :
	    (!any_gpio && (volume || usb) && !(volume && pon_ok) && !(usb && usb_ok));
	if (!failed) {
		g->failing = false;
		return false;
	}
	g->errors++;
	if (!g->failing) {
		g->bad_since = now;
		g->failing = true;
	}
	return now - g->bad_since >= ticks_per_second;
}

/* Require an exact, bounded, opt-in diagnostic profile. Never modify the real
 * edge detector or charge the synthetic press to the hardware counter. */
static inline bool
piano_wake_test_enabled(uint32_t delay_ms, uint32_t sim, uint32_t mask,
    uint32_t max_s, uint32_t poll_ms, bool watchdog)
{
	return delay_ms == 1600 && sim == 1 && mask == PIANO_SRC_POWER && max_s == 8 &&
	       poll_ms == 20 && watchdog;
}

static inline int
piano_wake_trial_edge(const struct piano_pm_wake *real, bool pon_ok, uint8_t pon)
{
	if (real->src != PIANO_SRC_POWER || !pon_ok || real->power_down || (pon & PIANO_PON_KPDPWR)) {
		return 0;
	}
	struct piano_pm_wake test = *real;
	int why = piano_pm_wake_check(&test, true, (uint8_t)(pon | PIANO_PON_KPDPWR), 0, 0, false, 0);
	return why == PIANO_PM_WAKE_POWER_KEY ? PIANO_WAKE_TEST_KEY : 0;
}

#endif
