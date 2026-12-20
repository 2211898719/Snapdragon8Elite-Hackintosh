#include <pthread.h>
/* Test-only ops backend: an in-process kernel peer with a controllable fence
 * page. BO table capacity is harness-only (1024), independent of any
 * production mock. No production source is modified.
 *
 * Free accounting is kept in static (transport-independent) tables keyed by
 * a per-BO serial, so tests can verify exactly-once release per handle
 * after the transport has been destroyed by a successful close. */
#include "harness_backend.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define HARNESS_MAX_BOS 1024u
#define HARNESS_MAX_SERIALS 8192u

typedef struct {
    bool live, imported;
    uint64_t handle, bytes, iova;
    uint32_t serial;
    uint32_t submitted_fence; /* 0 = never submitted; else last fence that used it */
    void *backing;
} harness_bo_t;

typedef struct {
    harness_bo_t bos[HARNESS_MAX_BOS];
    uint64_t next_handle;
    uint32_t next_iova;
    uint32_t last_fence;      /* last issued fence (zero-skipping) */
    uint32_t fail_next_bo_free;
    bool fail_all_bo_free;
    bool fail_next_cpu_map;
    uint32_t bo_free_syscalls;
    NativeAdrenoAbiFencePage fence_page;
    bool auto_retire;
} harness_impl_t;

static uint32_t g_next_serial = 1u;
static uint32_t g_serial_handle[HARNESS_MAX_SERIALS];
static uint32_t g_serial_attempts[HARNESS_MAX_SERIALS];
static uint32_t g_serial_successes[HARNESS_MAX_SERIALS];
static uint32_t g_free_attempts_total;
static uint32_t g_free_successes_total;

static uint32_t harness_alloc_serial(uint64_t handle) {
    uint32_t s = g_next_serial++;
    if (s < HARNESS_MAX_SERIALS) g_serial_handle[s] = (uint32_t)handle;
    return s;
}

static uint32_t harness_next_fence(uint32_t f) { return f == 0xFFFFFFFFu ? 1u : f + 1u; }
static harness_bo_t *harness_find(harness_impl_t *m, uint64_t handle) {
    for (uint32_t i = 0; i < HARNESS_MAX_BOS; i++)
        if (m->bos[i].live && m->bos[i].handle == handle) return &m->bos[i];
    return NULL;
}

static pthread_mutex_t g_raw_call_lock = PTHREAD_MUTEX_INITIALIZER;
static nmv2_status_t harness_raw_call_locked(nmv2_transport_t *t, uint32_t method,
                                      const void *in_buf, size_t in_size,
                                      void *out_buf, size_t out_size) {
    harness_impl_t *m = (harness_impl_t *)t->impl;
    if (!m) return NMV2_ERR_INVALID_ARG;
    switch (method) {
    case NativeAdrenoMethodQuery: {
        if (!out_buf || out_size != sizeof(NativeAdrenoAbiParams)) return NMV2_ERR_INVALID_ARG;
        NativeAdrenoAbiParams *p = (NativeAdrenoAbiParams *)out_buf;
        memset(p, 0, sizeof(*p));
        p->abi_version = 2u; p->input_bits = 32u; p->output_bits = 36u;
        p->flags = 1u | 4u; /* HostImport | GpuPrivate */
        p->max_bo_bytes = UINT64_C(1) << 32;
        return NMV2_OK;
    }
    case NativeAdrenoMethodGetDeviceInfo: {
        if (!out_buf || out_size != sizeof(NativeAdrenoAbiDeviceInfo)) return NMV2_ERR_INVALID_ARG;
        NativeAdrenoAbiDeviceInfo *d = (NativeAdrenoAbiDeviceInfo *)out_buf;
        memset(d, 0, sizeof(*d));
        d->chip_id = 0x44050001u; d->va_start = UINT64_C(0x10000000);
        d->va_size = UINT64_C(1) << 32;
        return NMV2_OK;
    }
    case NativeAdrenoMethodBoAlloc: {
        if (in_size != sizeof(NativeAdrenoAbiBoAlloc) || !out_buf ||
            out_size != sizeof(NativeAdrenoAbiBoAllocReply)) return NMV2_ERR_INVALID_ARG;
        const NativeAdrenoAbiBoAlloc *r = (const NativeAdrenoAbiBoAlloc *)in_buf;
        if (r->bytes == 0u || (r->bytes & 4095u) || r->align_log2 < 12u) return NMV2_ERR_INVALID_ARG;
        for (uint32_t i = 0; i < HARNESS_MAX_BOS; i++) if (!m->bos[i].live) {
            m->bos[i].live = true; m->bos[i].imported = false;
            m->bos[i].handle = ++m->next_handle; m->bos[i].bytes = r->bytes;
            m->bos[i].serial = harness_alloc_serial(m->bos[i].handle);
            m->bos[i].iova = (uint64_t)m->next_iova; m->next_iova += (uint32_t)(r->bytes + 4095u) & ~4095u;
            m->bos[i].backing = calloc(1, (size_t)r->bytes);
            if (!m->bos[i].backing) { m->bos[i].live = false; return NMV2_ERR_OOM; }
            ((NativeAdrenoAbiBoAllocReply *)out_buf)->handle = m->bos[i].handle;
            return NMV2_OK;
        }
        return NMV2_ERR_OOM;
    }
    case NativeAdrenoMethodBoImport: {
        if (in_size != sizeof(NativeAdrenoAbiBoImport) || !out_buf ||
            out_size != sizeof(NativeAdrenoAbiBoAllocReply)) return NMV2_ERR_INVALID_ARG;
        const NativeAdrenoAbiBoImport *r = (const NativeAdrenoAbiBoImport *)in_buf;
        if (r->address == 0u || (r->address & 4095u) || (r->bytes & 4095u) || r->bytes == 0u) return NMV2_ERR_INVALID_ARG;
        for (uint32_t i = 0; i < HARNESS_MAX_BOS; i++) if (!m->bos[i].live) {
            m->bos[i].live = true; m->bos[i].imported = true;
            m->bos[i].handle = ++m->next_handle; m->bos[i].bytes = r->bytes;
            m->bos[i].serial = harness_alloc_serial(m->bos[i].handle);
            m->bos[i].iova = (uint64_t)m->next_iova; m->next_iova += (uint32_t)(r->bytes + 4095u) & ~4095u;
            m->bos[i].backing = (void *)(uintptr_t)r->address;
            ((NativeAdrenoAbiBoAllocReply *)out_buf)->handle = m->bos[i].handle;
            return NMV2_OK;
        }
        return NMV2_ERR_OOM;
    }
    case NativeAdrenoMethodBoMap: {
        if (in_size != sizeof(NativeAdrenoAbiBoMap) || !out_buf ||
            out_size != sizeof(NativeAdrenoAbiBoMapReply)) return NMV2_ERR_INVALID_ARG;
        if (!harness_find(m, ((const NativeAdrenoAbiBoMap *)in_buf)->handle)) return NMV2_ERR_INVALID_ARG;
        ((NativeAdrenoAbiBoMapReply *)out_buf)->iova = ((const NativeAdrenoAbiBoMap *)in_buf)->iova;
        return NMV2_OK;
    }
    case NativeAdrenoMethodBoCpuMap: {
        if (in_size != sizeof(NativeAdrenoAbiBoCpuMap) || !out_buf ||
            out_size != sizeof(NativeAdrenoAbiBoCpuMapReply)) return NMV2_ERR_INVALID_ARG;
        harness_bo_t *b = harness_find(m, ((const NativeAdrenoAbiBoCpuMap *)in_buf)->handle);
        if (!b) return NMV2_ERR_INVALID_ARG;
        NativeAdrenoAbiBoCpuMapReply *r = (NativeAdrenoAbiBoCpuMapReply *)out_buf;
        r->token = 1u; r->reserved = 0u; r->bytes = b->bytes;
        return NMV2_OK;
    }
    case NativeAdrenoMethodBoCpuUnmap:
        return NMV2_OK;
    case NativeAdrenoMethodBoFree: {
        if (in_size != sizeof(NativeAdrenoAbiBoFree)) return NMV2_ERR_INVALID_ARG;
        const NativeAdrenoAbiBoFree *r = (const NativeAdrenoAbiBoFree *)in_buf;
        harness_bo_t *b = harness_find(m, r->handle);
        if (!b) return NMV2_ERR_INVALID_ARG;
        /* Count every attempt against a live handle, success or failure. */
        g_free_attempts_total++;
        if (b->serial < HARNESS_MAX_SERIALS) g_serial_attempts[b->serial]++;
        /* Kernel gating model: a submitted BO cannot be freed before its
         * fence retires (wrap-safe half-range comparison). */
        if (b->submitted_fence != 0u) {
            uint32_t retired = __atomic_load_n(&m->fence_page.retired, __ATOMIC_ACQUIRE);
            if (retired == 0u || (int32_t)(retired - b->submitted_fence) < 0)
                return NMV2_ERR_NOT_READY;
        }
        if (m->fail_all_bo_free) return NMV2_ERR_NOT_READY;
        if (m->fail_next_bo_free) { m->fail_next_bo_free = 0; return NMV2_ERR_NOT_READY; }
        if (!b->imported) free(b->backing);
        b->live = false; b->backing = NULL; m->bo_free_syscalls++;
        g_free_successes_total++;
        if (b->serial < HARNESS_MAX_SERIALS) g_serial_successes[b->serial]++;
        return NMV2_OK;
    }
    case NativeAdrenoMethodSubmit: {
        if (in_size != sizeof(NativeAdrenoAbiSubmit) || !out_buf ||
            out_size != sizeof(NativeAdrenoAbiSubmitReply)) return NMV2_ERR_INVALID_ARG;
        m->last_fence = harness_next_fence(m->last_fence);
        {
            const NativeAdrenoAbiSubmit *sub = (const NativeAdrenoAbiSubmit *)in_buf;
            for (uint32_t i = 0u; i < sub->buffer_count && i < NativeAdrenoAbiMaxBuffers; i++) {
                harness_bo_t *sb = harness_find(m, sub->buffers[i].handle);
                if (sb) sb->submitted_fence = m->last_fence;
            }
        }
        if (m->auto_retire)
            __atomic_store_n(&m->fence_page.retired, m->last_fence, __ATOMIC_RELEASE);
        ((NativeAdrenoAbiSubmitReply *)out_buf)->fence = m->last_fence;
        return NMV2_OK;
    }
    case NativeAdrenoMethodWaitFence: {
        if (in_size != sizeof(NativeAdrenoAbiWaitFence)) return NMV2_ERR_INVALID_ARG;
        const NativeAdrenoAbiWaitFence *r = (const NativeAdrenoAbiWaitFence *)in_buf;
        if (r->fence == 0u || r->fence > 0xFFFFFFFFULL) return NMV2_ERR_INVALID_ARG;
        /* Wrap-safe: a fence at or before the retired word in zero-skipping
         * 32-bit sequence order is complete (e.g. retired=1 after the wrap
         * completes UINT32_MAX); an unissued fence is not. */
        /* Kernel model: flags != 0 or an epoch mismatch never completes. */
        if (__atomic_load_n(&m->fence_page.flags, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&m->fence_page.epoch, __ATOMIC_ACQUIRE) != t->last_fence_epoch)
            return NMV2_ERR_TIMEOUT;
        uint32_t retired = __atomic_load_n(&m->fence_page.retired, __ATOMIC_ACQUIRE);
        return (retired != 0u && (int32_t)(retired - r->fence) >= 0)
                   ? NMV2_OK : NMV2_ERR_TIMEOUT;
    }
    case NativeAdrenoMethodCreateQueue: {
        if (!out_buf || out_size != sizeof(NativeAdrenoAbiQueueReply)) return NMV2_ERR_INVALID_ARG;
        ((NativeAdrenoAbiQueueReply *)out_buf)->queue = 1u;
        return NMV2_OK;
    }
    case NativeAdrenoMethodCloseQueue:
        return NMV2_OK;
    case NativeAdrenoMethodGetTimestamp: {
        if (!out_buf || out_size != sizeof(NativeAdrenoAbiTimestamp)) return NMV2_ERR_INVALID_ARG;
        ((NativeAdrenoAbiTimestamp *)out_buf)->ticks = m->last_fence;
        return NMV2_OK;
    }
    default:
        return NMV2_ERR_UNSUPPORTED;
    }
}

static nmv2_status_t harness_cpu_map(nmv2_transport_t *t, uint64_t handle, uint32_t token,
                                     uint64_t bytes, void **out_ptr) {
    (void)token; (void)bytes;
    harness_impl_t *m = (harness_impl_t *)t->impl;
    if (m && m->fail_next_cpu_map) {
        m->fail_next_cpu_map = false;
        return NMV2_ERR_NOT_READY;
    }
    harness_bo_t *b = harness_find(m, handle);
    if (!b || !out_ptr) return NMV2_ERR_INVALID_ARG;
    *out_ptr = b->backing;
    return NMV2_OK;
}

static void harness_cpu_unmap(nmv2_transport_t *t, uint64_t handle, uint32_t token,
                              void *ptr, uint64_t bytes) { (void)t; (void)handle; (void)token; (void)ptr; (void)bytes; }

static void harness_destroy(nmv2_transport_t *t) {
    harness_impl_t *m = (harness_impl_t *)t->impl;
    if (m) {
        for (uint32_t i = 0; i < HARNESS_MAX_BOS; i++)
            if (m->bos[i].live && !m->bos[i].imported) free(m->bos[i].backing);
        free(m);
    }
    free(t);
}

static nmv2_status_t harness_raw_call(nmv2_transport_t *t, uint32_t method,
                                      const void *in_buf, size_t in_size,
                                      void *out_buf, size_t out_size) {
    /* Serialize the mock's own state so concurrent tests exercise
     * production locking, not mock races. */
    pthread_mutex_lock(&g_raw_call_lock);
    nmv2_status_t st = harness_raw_call_locked(t, method, in_buf, in_size, out_buf, out_size);
    pthread_mutex_unlock(&g_raw_call_lock);
    return st;
}

static const nmv2_transport_ops_t harness_ops = {
    .destroy = harness_destroy, .raw_call = harness_raw_call,
    .cpu_map_region = harness_cpu_map, .cpu_unmap_region = harness_cpu_unmap,
    .flush_before_submit = NULL, .display_hold_call = NULL,
};

static nmv2_status_t harness_open_impl(nmv2_transport_t **out_transport, bool init_m3) {
    if (!out_transport) return NMV2_ERR_INVALID_ARG;
    nmv2_transport_t *t = (nmv2_transport_t *)calloc(1, sizeof(*t));
    harness_impl_t *m = (harness_impl_t *)calloc(1, sizeof(*m));
    if (!t || !m) { free(t); free(m); return NMV2_ERR_OOM; }
    m->next_iova = 0x10000000u;
    m->fence_page.magic = NMV2_FENCE_PAGE_MAGIC;
    m->fence_page.version = NMV2_FENCE_PAGE_VERSION;
    m->fence_page.epoch = 1u;
    m->auto_retire = true;
    t->ops = &harness_ops; t->impl = m;
    t->fence_page = &m->fence_page;
    t->fence_page_mapped = 1u; t->last_fence_epoch = 1u;
    t->default_queue = 1u; t->is_mock = true;
    nmv2_iova_allocator_init(&t->iova_alloc, UINT64_C(0x10000000), UINT64_C(1) << 32);
    if (init_m3 && nmv2_transport_init_m3_state(t) != NMV2_OK) { harness_destroy(t); return NMV2_ERR_OOM; }
    if (nmv2_transport_query(t, &t->params) != NMV2_OK) { harness_destroy(t); return NMV2_ERR_TRANSPORT; }
    if (nmv2_transport_get_device_info(t, &t->info) != NMV2_OK) { harness_destroy(t); return NMV2_ERR_TRANSPORT; }
    *out_transport = t;
    return NMV2_OK;
}

nmv2_status_t harness_open(nmv2_transport_t **out_transport) {
    return harness_open_impl(out_transport, true);
}
nmv2_status_t harness_open_lazy_m3(nmv2_transport_t **out_transport) {
    return harness_open_impl(out_transport, false);
}

void harness_set_retired(nmv2_transport_t *t, uint32_t retired) {
    __atomic_store_n(&((harness_impl_t *)t->impl)->fence_page.retired, retired, __ATOMIC_RELEASE);
}
void harness_set_auto_retire(nmv2_transport_t *t, bool on) {
    ((harness_impl_t *)t->impl)->auto_retire = on;
}
void harness_fail_next_bo_free(nmv2_transport_t *t) {
    ((harness_impl_t *)t->impl)->fail_next_bo_free = 1u;
}
void harness_fail_all_bo_free(nmv2_transport_t *t, bool on) {
    ((harness_impl_t *)t->impl)->fail_all_bo_free = on;
}
void harness_fail_next_cpu_map(nmv2_transport_t *t) {
    ((harness_impl_t *)t->impl)->fail_next_cpu_map = true;
}
uint32_t harness_live_bos(nmv2_transport_t *t) {
    harness_impl_t *m = (harness_impl_t *)t->impl; uint32_t n = 0;
    for (uint32_t i = 0; i < HARNESS_MAX_BOS; i++) n += m->bos[i].live ? 1u : 0u;
    return n;
}
uint32_t harness_bo_free_syscalls(nmv2_transport_t *t) { return ((harness_impl_t *)t->impl)->bo_free_syscalls; }
uint32_t harness_last_fence(nmv2_transport_t *t) { return ((harness_impl_t *)t->impl)->last_fence; }
void harness_set_fence_page_flags_epoch(nmv2_transport_t *t, uint32_t flags, uint32_t epoch) {
    harness_impl_t *m = (harness_impl_t *)t->impl;
    __atomic_store_n(&m->fence_page.flags, flags, __ATOMIC_RELEASE);
    __atomic_store_n(&m->fence_page.epoch, epoch, __ATOMIC_RELEASE);
}
void harness_seed_fence(nmv2_transport_t *t, uint32_t last, uint32_t retired) {
    harness_impl_t *m = (harness_impl_t *)t->impl;
    m->last_fence = last;
    __atomic_store_n(&m->fence_page.retired, retired, __ATOMIC_RELEASE);
}
uint32_t harness_bo_serial(nmv2_transport_t *t, uint64_t handle) {
    harness_bo_t *b = harness_find((harness_impl_t *)t->impl, handle);
    return b ? b->serial : 0u;
}
uint32_t harness_serial_free_successes(uint32_t serial) {
    return serial < HARNESS_MAX_SERIALS ? g_serial_successes[serial] : UINT32_MAX;
}
uint32_t harness_serial_free_attempts(uint32_t serial) {
    return serial < HARNESS_MAX_SERIALS ? g_serial_attempts[serial] : UINT32_MAX;
}
uint32_t harness_free_attempts_total(void) { return g_free_attempts_total; }
uint32_t harness_free_successes_total(void) { return g_free_successes_total; }
