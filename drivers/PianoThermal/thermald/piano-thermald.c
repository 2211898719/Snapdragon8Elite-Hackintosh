// SPDX-License-Identifier: BSD-2-Clause-Patent
// piano-thermald: root LaunchDaemon bridging PianoThermal's IORegistry thermal property to
// macOS's root-owned "com.apple.system.thermalpressurelevel" notify(3) token consumed by
// Foundation ProcessInfo.thermalState and powerd. It reads both contracts of the kext:
// the numeric "thermal-state" (0..3) on a property-change notification, and the string
// "ThermalState" (the kext's own ladder names, or the NSProcessInfo names) when the numeric
// property is absent -- IOService::setProperty does not post kIOMessageServicePropertyChange
// by itself, so a low-frequency re-read keeps the published level from staying stuck.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <libkern/OSThermalNotification.h>
#include <notify.h>
#include <os/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ThermalNotifyMap.h"

// The kext's string property and the re-read interval (seconds): cheap enough to stay responsive
// without a notification, which IOService::setProperty alone never sends. While a debounced
// transition is pending, re-sample every 0.5 s so sustained pressure publishes right on schedule.
#define ERHAI_THERMAL_STATE_PROP_ALT "ThermalState"
#define ERHAI_THERMAL_SYNC_SECONDS 5.0
#define ERHAI_THERMAL_PENDING_SYNC_SECONDS 0.5

_Static_assert((int)kOSThermalPressureLevelNominal == ERHAI_OSX_THERMAL_PRESSURE_NOMINAL,
               "Nominal OSThermalPressureLevel mismatch");
_Static_assert((int)kOSThermalPressureLevelModerate == ERHAI_OSX_THERMAL_PRESSURE_MODERATE,
               "Moderate OSThermalPressureLevel mismatch");
_Static_assert((int)kOSThermalPressureLevelTrapping == ERHAI_OSX_THERMAL_PRESSURE_TRAPPING,
               "Trapping OSThermalPressureLevel mismatch");
_Static_assert((int)kOSThermalPressureLevelSleeping == ERHAI_OSX_THERMAL_PRESSURE_SLEEPING,
               "Sleeping OSThermalPressureLevel mismatch");

static os_log_t gLog;
static IONotificationPortRef gPort = NULL;
static io_iterator_t gMatchIter = 0;
static io_service_t gService = 0;
static io_object_t gInterest = 0;
static int gNotifyToken = NOTIFY_TOKEN_INVALID;
static uint64_t gLastPressure = UINT64_MAX;
static ErhaiThermalDebounce gDebounce = { false, 0, 0, false, 0, 0, 0 };
static bool gImmediateMode = false;
static bool gStderr = false;
static CFRunLoopTimerRef gTimer = NULL;

static uint64_t monotonic_now_ns(void)
{
    struct timespec ts = { 0, 0 };
    if (clock_gettime(CLOCK_UPTIME_RAW, &ts) != 0)
        clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void publish_pressure_level(int64_t rawState, uint64_t pressure)
{
    if (gNotifyToken == NOTIFY_TOKEN_INVALID || pressure == gLastPressure)
        return;
    const char *key = kOSThermalNotificationPressureLevelName ? kOSThermalNotificationPressureLevelName
                                                              : ERHAI_THERMAL_NOTIFY_NAME;
    const uint32_t setRc = notify_set_state(gNotifyToken, pressure);
    const uint32_t postRc = notify_post(key);
    if (setRc == NOTIFY_STATUS_OK && postRc == NOTIFY_STATUS_OK) {
        gLastPressure = pressure;
        if (gLog)
            os_log(gLog, "thermal-state %lld -> OSThermalPressureLevel %llu",
                   (long long)rawState, (unsigned long long)pressure);
        if (gStderr)
            fprintf(stderr, "piano-thermald: thermal-state %lld -> pressure %llu\n",
                    (long long)rawState, (unsigned long long)pressure);
    } else {
        if (gLog)
            os_log_error(gLog, "notify update failed (set=%u post=%u)", setRc, postRc);
        if (gStderr)
            fprintf(stderr, "piano-thermald: notify update failed (set=%u post=%u)\n", setRc, postRc);
    }
}

// The kext's string ladder ("normal", "warm", "PASSIVE", "CRITICAL") and the NSProcessInfo
// names (Nominal/Fair/Serious/Critical), case-insensitive, onto the numeric 0..3 states.
static bool thermal_state_from_string(CFStringRef value, int64_t *state)
{
    static const struct { const char *name; int64_t state; } kNames[] = {
        { "nominal", 0 }, { "normal", 0 },
        { "fair", 1 }, { "warm", 1 }, { "moderate", 1 },
        { "serious", 2 }, { "passive", 2 }, { "trapping", 2 },
        { "critical", 3 }, { "sleeping", 3 },
    };
    for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); ++i) {
        CFStringRef want = CFStringCreateWithCString(kCFAllocatorDefault, kNames[i].name,
                                                     kCFStringEncodingUTF8);
        if (!want)
            return false;
        const bool eq = CFStringCompare(value, want, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
        CFRelease(want);
        if (eq) {
            *state = kNames[i].state;
            return true;
        }
    }
    return false;
}

static bool thermal_state_from_property(CFTypeRef prop, int64_t *state)
{
    if (!prop)
        return false;
    if (CFGetTypeID(prop) == CFNumberGetTypeID())
        return CFNumberGetValue((CFNumberRef)prop, kCFNumberSInt64Type, state);
    if (CFGetTypeID(prop) == CFStringGetTypeID())
        return thermal_state_from_string((CFStringRef)prop, state);
    return false;
}

static bool read_thermal_state(io_service_t service, const char *name, int64_t *state)
{
    CFStringRef keyStr = CFStringCreateWithCString(kCFAllocatorDefault, name, kCFStringEncodingUTF8);
    if (!keyStr)
        return false;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(service, keyStr, kCFAllocatorDefault, 0);
    CFRelease(keyStr);
    if (!prop)
        return false;
    const bool ok = thermal_state_from_property(prop, state);
    CFRelease(prop);
    return ok;
}

static void sync_from_service(io_service_t service)
{
    if (!service)
        return;
    int64_t state = 0;
    // The numeric contract first; the kext's string ladder only when it is absent or not numeric.
    if (!read_thermal_state(service, ERHAI_THERMAL_STATE_PROP, &state) &&
        !read_thermal_state(service, ERHAI_THERMAL_STATE_PROP_ALT, &state))
        return;
    if (gImmediateMode) {
        publish_pressure_level(state, erhai_thermal_pressure_from_state(state));
        return;
    }
    uint64_t nextPressure = 0;
    int64_t nextState = 0;
    if (erhai_thermal_debounce_step(&gDebounce, state, monotonic_now_ns(), &nextPressure, &nextState)) {
        publish_pressure_level(nextState, nextPressure);
    }
    if (gTimer) {
        const CFAbsoluteTime delay = gDebounce.pending ? ERHAI_THERMAL_PENDING_SYNC_SECONDS
                                                       : ERHAI_THERMAL_SYNC_SECONDS;
        CFRunLoopTimerSetNextFireDate(gTimer, CFAbsoluteTimeGetCurrent() + delay);
    }
}

static void detach_service(void)
{
    if (gInterest) {
        IOObjectRelease(gInterest);
        gInterest = 0;
    }
    if (gService) {
        IOObjectRelease(gService);
        gService = 0;
    }
}

static void on_service_interest(void *refcon, io_service_t service, uint32_t messageType, void *messageArgument)
{
    (void)refcon;
    (void)messageArgument;
    if (messageType == kIOMessageServicePropertyChange) {
        sync_from_service(service);
    } else if (messageType == kIOMessageServiceIsTerminated) {
        detach_service();
        gDebounce = (ErhaiThermalDebounce){ true, ERHAI_OSX_THERMAL_PRESSURE_NOMINAL, 0, false, 0, 0, 0 };
        publish_pressure_level(0, ERHAI_OSX_THERMAL_PRESSURE_NOMINAL);
    }
}

static void on_service_matched(void *refcon, io_iterator_t iterator)
{
    (void)refcon;
    for (io_service_t s; (s = IOIteratorNext(iterator)) != 0;) {
        detach_service();
        gService = s;
        if (gPort) {
            const kern_return_t kr = IOServiceAddInterestNotification(
                gPort, gService, kIOGeneralInterest, on_service_interest, NULL, &gInterest);
            if (kr != KERN_SUCCESS && gLog)
                os_log_error(gLog, "IOServiceAddInterestNotification failed: 0x%x", kr);
        }
        sync_from_service(gService);
    }
}

// IOService::setProperty does not post kIOMessageServicePropertyChange on its own, so the kext's string
// property would otherwise be read once at match: a low-frequency re-read on the same run loop keeps the
// published level current (both callbacks run on the main thread; no locking needed).
static void timer_resync(CFRunLoopTimerRef timer, void *info)
{
    (void)timer;
    (void)info;
    if (gService)
        sync_from_service(gService);
}

int main(int argc, char **argv)
{
    bool doOnce = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--once") == 0) {
            doOnce = true;
        } else if (strcmp(argv[i], "--stderr") == 0) {
            gStderr = true;
        } else {
            fprintf(stderr, "usage: piano-thermald [--once] [--stderr]\n");
            return 2;
        }
    }

    gLog = os_log_create("org.piano.thermald", "daemon");
    const char *key = kOSThermalNotificationPressureLevelName ? kOSThermalNotificationPressureLevelName
                                                              : ERHAI_THERMAL_NOTIFY_NAME;
    const uint32_t regRc = notify_register_check(key, &gNotifyToken);
    if (regRc != NOTIFY_STATUS_OK || gNotifyToken == NOTIFY_TOKEN_INVALID) {
        if (gLog)
            os_log_error(gLog, "notify_register_check(%s) failed: %u", key, regRc);
        if (gStderr)
            fprintf(stderr, "piano-thermald: notify_register_check(%s) failed: %u\n", key, regRc);
        return 1;
    }

    if (doOnce) {
        gImmediateMode = true;
        io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault,
                                                       IOServiceMatching(ERHAI_THERMAL_SERVICE_CLASS));
        if (svc) {
            sync_from_service(svc);
            IOObjectRelease(svc);
        } else {
            publish_pressure_level(0, ERHAI_OSX_THERMAL_PRESSURE_NOMINAL);
        }
        notify_cancel(gNotifyToken);
        return 0;
    }

    gDebounce = (ErhaiThermalDebounce){ true, ERHAI_OSX_THERMAL_PRESSURE_NOMINAL, 0, false, 0, 0, 0 };
    publish_pressure_level(0, ERHAI_OSX_THERMAL_PRESSURE_NOMINAL);

    gPort = IONotificationPortCreate(kIOMainPortDefault);
    if (!gPort) {
        notify_cancel(gNotifyToken);
        return 1;
    }
    CFRunLoopAddSource(CFRunLoopGetCurrent(), IONotificationPortGetRunLoopSource(gPort), kCFRunLoopDefaultMode);
    gTimer = CFRunLoopTimerCreate(kCFAllocatorDefault, CFAbsoluteTimeGetCurrent() + ERHAI_THERMAL_SYNC_SECONDS,
                                  ERHAI_THERMAL_SYNC_SECONDS, 0, 0, timer_resync, NULL);
    if (gTimer)
        CFRunLoopAddTimer(CFRunLoopGetCurrent(), gTimer, kCFRunLoopDefaultMode);

    const kern_return_t kr = IOServiceAddMatchingNotification(
        gPort, kIOFirstPublishNotification, IOServiceMatching(ERHAI_THERMAL_SERVICE_CLASS),
        on_service_matched, NULL, &gMatchIter);
    if (kr != KERN_SUCCESS) {
        IONotificationPortDestroy(gPort);
        notify_cancel(gNotifyToken);
        return 1;
    }
    on_service_matched(NULL, gMatchIter);

    CFRunLoopRun();
    return 0;
}
