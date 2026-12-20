// SPDX-License-Identifier: BSD-2-Clause-Patent
// POD telemetry payload queried from PianoDpu by NativeGopDisplay via "PianoDpuTelemetry".
#pragma once
#include <stdint.h>

constexpr uint32_t kPianoDpuTelemetryVersion = 1u;

struct PianoDpuTelemetry {
    uint32_t version = kPianoDpuTelemetryVersion;
    uint32_t activeHz = 0;
    uint32_t measuredMilliHz = 0;
    uint32_t intf1Frames = 0;
    uint32_t intf2Frames = 0;
    uint64_t sampleNs = 0;
    uint64_t underrunTotal = 0;
    uint32_t lastUnderrunMask = 0;
    bool lockstep = false;
};
