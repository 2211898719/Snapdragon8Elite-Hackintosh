/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * A bounded, read-only check. No process names or contents are read.
 */
#include <mach/mach.h>
#include <mach/processor_info.h>
#include <sys/sysctl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MaxCpus = 32 };
struct load {
    unsigned count, online, ready;
    uint32_t ticks[MaxCpus][CPU_STATE_MAX], timers[MaxCpus], ipis[MaxCpus];
    uint64_t idle[MaxCpus];
};
static int capture(struct load *out)
{
    host_t host = mach_host_self();
    natural_t n = 0;
    mach_msg_type_number_t count = 0;
    processor_info_array_t p = NULL;
    kern_return_t r = host_processor_info(host, PROCESSOR_BASIC_INFO, &n, &p, &count);
    if (r != KERN_SUCCESS || n > MaxCpus || !n || count < n * PROCESSOR_BASIC_INFO_COUNT) return 2;
    out->count = n;
    processor_basic_info_t b = (processor_basic_info_t)p;
    for (unsigned i = 0; i < n; ++i)
        if (b[i].running) out->online |= 1u << i;
    vm_deallocate(mach_task_self(), (vm_address_t)p, count * sizeof(integer_t));
    p = NULL;
    r = host_processor_info(host, PROCESSOR_CPU_LOAD_INFO, &n, &p, &count);
    if (r != KERN_SUCCESS || n != out->count || count < n * PROCESSOR_CPU_LOAD_INFO_COUNT) return 3;
    processor_cpu_load_info_t load = (processor_cpu_load_info_t)p;
    for (unsigned i = 0; i < n; ++i)
        for (unsigned j = 0; j < CPU_STATE_MAX; ++j) out->ticks[i][j] = load[i].cpu_ticks[j];
    vm_deallocate(mach_task_self(), (vm_address_t)p, count * sizeof(integer_t));
    mach_port_deallocate(mach_task_self(), host);
    char text[8192] = {};
    size_t len = sizeof text - 1;
    if (sysctlbyname("machdep.piano_cpuidle", text, &len, NULL, 0)) return 4;
    unsigned lines = 0;
    for (char *l = strtok(text, "\n"); l; l = strtok(NULL, "\n")) {
        unsigned i;
        if (sscanf(l, "cpu%u state ", &i) != 1 || i >= n) continue;
        unsigned states = 0;
        for (char *c = l; (c = strstr(c, " entries ")) != NULL; ) {
            c += 9;
            out->idle[i] += strtoull(c, NULL, 10);
            ++states;
        }
        if (states) lines |= 1u << i;
        char *irq = strstr(l, " irq-ready=");
        unsigned ready, wfi;
        if (irq && sscanf(irq, " irq-ready=%u startup-wfi=%u timer=%u ipi=%u", &ready, &wfi,
                          &out->timers[i], &out->ipis[i]) == 4 && ready) out->ready |= 1u << i;
    }
    return lines == (UINT32_MAX >> (MaxCpus - n)) ? 0 : 5;
}
int main(void)
{
    struct load a = {}, b = {};
    int err = capture(&a);
    if (err) return err;
    sleep(2);
    err = capture(&b);
    if (err || a.count != b.count) return err ? err : 6;
    unsigned quiet = 0, busy = 0, unverified = 0;
    for (unsigned i = 0; i < b.count; ++i) {
        unsigned delta[CPU_STATE_MAX], sum = 0;
        for (unsigned j = 0; j < CPU_STATE_MAX; ++j) {
            delta[j] = b.ticks[i][j] - a.ticks[i][j];
            sum += delta[j];
        }
        uint64_t entries = b.idle[i] - a.idle[i];
        const unsigned timers = b.timers[i] - a.timers[i], ipis = b.ipis[i] - a.ipis[i];
        printf("cpu%u online=%d ticks=%u user=%u kernel=%u idle=%u nice=%u sleep_entries=%llu total=%llu timer_delta=%u ipi_delta=%u\n",
               i, !!(b.online & (1u << i)), sum, delta[CPU_STATE_USER], delta[CPU_STATE_SYSTEM],
               delta[CPU_STATE_IDLE], delta[CPU_STATE_NICE], entries, b.idle[i], timers, ipis);
        if (!(b.online & (1u << i)) || (!sum && !entries)) quiet |= 1u << i;
        if (!entries) busy |= 1u << i;
        if (!(b.ready & (1u << i)) || !b.timers[i] || !b.ipis[i] || (!timers && !ipis))
            unverified |= 1u << i;
    }
    printf("online_mask=0x%x no_progress=0x%x no_idle_entries=0x%x irq_unverified=0x%x\n",
           b.online, quiet, busy, unverified);
    // XNU can still charge elapsed time to an idle thread on a core
    // that did not resume. Treat a quiet sample as inconclusive.
    return quiet ? 7 : (busy || unverified) ? 8 : 0;
}
