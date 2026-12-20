/* Link-time failure injectors for the missing-M3 and overflow-reserve
 * cases (test-only). Linked with -Wl,--wrap=calloc -Wl,--wrap=malloc.
 * When harness_fail_next_calloc is set, the next calloc returns NULL once,
 * so ensure_m3() fails deterministically. When harness_fail_next_malloc
 * is set, the next malloc returns NULL once, so overflow_reserve_locked()
 * fails deterministically and caller ownership must be retained. */
#include <stddef.h>
#include <stdlib.h>
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_malloc(size_t size);
volatile int harness_fail_next_calloc;
volatile int harness_fail_next_malloc;
void *__wrap_calloc(size_t nmemb, size_t size) {
    if (harness_fail_next_calloc) { harness_fail_next_calloc = 0; return NULL; }
    return __real_calloc(nmemb, size);
}
void *__wrap_malloc(size_t size) {
    if (harness_fail_next_malloc) { harness_fail_next_malloc = 0; return NULL; }
    return __real_malloc(size);
}
