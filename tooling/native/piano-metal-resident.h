// SPDX-License-Identifier: BSD-2-Clause-Patent
// Query only the current process's live GPU client. Emit no names or PIDs.
#pragma once
#include <sys/types.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
static int footprint(const char *phase) {
    const size_t capacity = 256 * 1024;
    size_t n = capacity;
    char *p = calloc(1, capacity+1);
    if (!p) return 8;
    if (sysctlbyname("machdep.piano_gpu_refusals", p, &n, NULL, 0) || n > capacity) {
        free(p);
        return 9;
    }
    char key[48] = {0};
    snprintf(key, sizeof(key), " pid=%d ", (int)getpid());
    uint64_t bytes = 0, peak = 0;
    unsigned hits = 0;
    char *save = NULL;
    for (char *row=strtok_r(p, "\n", &save); row; row=strtok_r(NULL,"\n",&save)) {
        if (strncmp(row,"residency ",10) || !strstr(row,key) || !strstr(row," state=live ")) continue;
        char *values = strstr(row," resident=");
        unsigned long long b, h;
        if (!values || sscanf(values, " resident=%llu peak-resident=%llu", &b, &h) != 2 ||
            b > h || h > (16ULL << 30) || hits != 0) {
            free(p);
            return 10;
        }
        bytes = b;
        peak = h;
        ++hits;
    }
    free(p);
    if (hits != 1) return 11;
    printf("memory phase=%s resident=%llu peak=%llu\n",phase,(unsigned long long)bytes,(unsigned long long)peak);
    return 0;
}
