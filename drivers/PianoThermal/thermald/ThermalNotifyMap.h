// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ERHAI_THERMAL_SERVICE_CLASS "PianoThermal"
#define ERHAI_THERMAL_STATE_PROP "thermal-state"
#define ERHAI_THERMAL_NOTIFY_NAME "com.apple.system.thermalpressurelevel"

// Delay only transitions into Fair from Nominal. Higher pressure is
// reported on the first sample. Relaxation requires a stable lower level.
#define ERHAI_THERMAL_ESCALATE_HOLD_NS 3000000000ULL
#define ERHAI_THERMAL_RELAX_HOLD_NS    1500000000ULL

// macOS TARGET_OS_OSX OSThermalPressureLevel values (<libkern/OSThermalNotification.h>),
// consumed by powerd and Foundation NSProcessInfo.processInfo.thermalState:
//   0 Nominal  -> NSProcessInfoThermalStateNominal  (0)
//   1 Moderate -> NSProcessInfoThermalStateFair     (1)
//   3 Trapping -> NSProcessInfoThermalStateSerious  (2)
//   4 Sleeping -> NSProcessInfoThermalStateCritical (3)
enum {
    ERHAI_OSX_THERMAL_PRESSURE_NOMINAL = 0,
    ERHAI_OSX_THERMAL_PRESSURE_MODERATE = 1,
    ERHAI_OSX_THERMAL_PRESSURE_HEAVY = 2,
    ERHAI_OSX_THERMAL_PRESSURE_TRAPPING = 3,
    // libkern/OSThermalNotification.h: kOSThermalPressureLevelSleeping (4).
    ERHAI_OSX_THERMAL_PRESSURE_SLEEPING = 4,
};

static inline uint64_t erhai_thermal_pressure_from_state(int64_t state)
{
    if (state <= 0)
        return ERHAI_OSX_THERMAL_PRESSURE_NOMINAL;
    if (state == 1)
        return ERHAI_OSX_THERMAL_PRESSURE_MODERATE;
    if (state == 2)
        return ERHAI_OSX_THERMAL_PRESSURE_TRAPPING;
    return ERHAI_OSX_THERMAL_PRESSURE_SLEEPING;
}

typedef struct ErhaiThermalDebounce {
    bool initialized;
    uint64_t published_pressure;
    int64_t published_state;
    bool pending;
    uint64_t candidate_pressure;
    int64_t candidate_state;
    uint64_t candidate_since_ns;
} ErhaiThermalDebounce;

// Pure state-machine step: returns true and updates both output values when a new
// OSThermalPressureLevel should be published at monotonic timestamp `now_ns`.
static inline bool erhai_thermal_debounce_step(ErhaiThermalDebounce *db,
                                               int64_t raw_state,
                                               uint64_t now_ns,
                                               uint64_t *out_pressure,
                                               int64_t *out_state)
{
    if (!db)
        return false;
    const uint64_t target = erhai_thermal_pressure_from_state(raw_state);
    const bool first = !db->initialized;
    if (first) {
        db->initialized = true;
        db->published_pressure = ERHAI_OSX_THERMAL_PRESSURE_NOMINAL;
        db->published_state = 0;
        db->pending = false;
    }
    if (target == db->published_pressure) {
        db->pending = false;
        if (!first) return false;
    } else {
        const bool rising = target > db->published_pressure;
        const uint64_t hold = !rising ? ERHAI_THERMAL_RELAX_HOLD_NS :
            (target == ERHAI_OSX_THERMAL_PRESSURE_MODERATE ? ERHAI_THERMAL_ESCALATE_HOLD_NS : 0);
        if (!db->pending || db->candidate_pressure != target || now_ns < db->candidate_since_ns) {
            db->pending = true;
            db->candidate_pressure = target;
            db->candidate_state = raw_state;
            db->candidate_since_ns = now_ns;
        }
        if (now_ns - db->candidate_since_ns >= hold) {
            db->published_pressure = target;
            db->published_state = raw_state;
            db->pending = false;
        } else if (!first) {
            return false;
        }
    }
    if (out_pressure) *out_pressure = db->published_pressure;
    if (out_state) *out_state = db->published_state;
    return true;
}

#ifdef __cplusplus
}
#endif
