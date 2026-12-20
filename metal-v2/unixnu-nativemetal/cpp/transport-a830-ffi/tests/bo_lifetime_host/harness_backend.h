/* Test-only backend for the active F1 transport/FFI sources. Not production. */
#ifndef BO_LIFETIME_HARNESS_BACKEND_H
#define BO_LIFETIME_HARNESS_BACKEND_H
#include "nmv2_transport.h"
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Create a transport whose ops are the harness backend. The caller owns it;
 * destroy via nmv2_transport_close_ex()/nmv2_transport_close(). */
nmv2_status_t harness_open(nmv2_transport_t **out_transport);
/* Like harness_open but skips nmv2_transport_init_m3_state: t->m3 == NULL
 * until the first ensure_m3 call. For concurrent-init tests. */
nmv2_status_t harness_open_lazy_m3(nmv2_transport_t **out_transport);
void harness_set_retired(nmv2_transport_t *t, uint32_t retired);
void harness_set_auto_retire(nmv2_transport_t *t, bool on);
void harness_fail_next_bo_free(nmv2_transport_t *t);
void harness_fail_all_bo_free(nmv2_transport_t *t, bool on);
void harness_fail_next_cpu_map(nmv2_transport_t *t);
uint32_t harness_live_bos(nmv2_transport_t *t);
uint32_t harness_bo_free_syscalls(nmv2_transport_t *t);
uint32_t harness_last_fence(nmv2_transport_t *t);
void harness_seed_fence(nmv2_transport_t *t, uint32_t last, uint32_t retired);
void harness_set_fence_page_flags_epoch(nmv2_transport_t *t, uint32_t flags, uint32_t epoch);
/* Independent (transport-lifetime-free) free accounting. Capture a serial
 * while the transport is live with harness_bo_serial(); query success /
 * attempt counts by serial after the transport has been destroyed. */
uint32_t harness_bo_serial(nmv2_transport_t *t, uint64_t handle);
uint32_t harness_serial_free_successes(uint32_t serial);
uint32_t harness_serial_free_attempts(uint32_t serial);
uint32_t harness_free_attempts_total(void);
uint32_t harness_free_successes_total(void);
#ifdef __cplusplus
}
#endif
#endif
