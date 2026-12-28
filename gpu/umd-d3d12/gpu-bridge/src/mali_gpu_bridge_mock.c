/* SPDX-License-Identifier: MIT */
/*
 * mali_gpu_bridge_mock.c - Deterministic Mali-G57 MC2 validation backend.
 *
 * Simulates the exact WDDM KMT + Valhall v9 JM contract on the host PC so
 * experimental d3d10, d3d11, and d3d12 UMDs can be exhaustively verified without
 * touching live hardware:
 *   - Publishes real Mali-G57 MC2 r0p0 features (gpu_id=0x90930010, 48-bit VA,
 *     26 MHz timestamp, Node 0 JS0 Fragment + Node 1 JS1 Compute/Tiler,
 *     atomic render pair + 16-pair ISR batching).
 *   - Allocates real page-aligned host-backed BOs with unique 48-bit GPU VAs.
 *   - Validates every submitted Valhall JM job chain for strict 128-byte
 *     descriptor alignment, valid job_type, monotonic next_job, and bounds.
 *   - Executes WRITE_VALUE ZERO descriptors directly against the bound GPU VA
 *     and writes Valhall completion status (word 0 = 1 DONE) into each job.
 */
#include "mali_gpu_bridge.h"
#include "mali_valhall_jm.h"
#include "mali_dxgi_formats.h"
#include <stdlib.h>
#include <string.h>

#define MOCK_MAX_BOS 512u
#define MOCK_VA_BASE 0x0000001000000000ull

typedef struct MockBoSlot {
    bool     in_use;
    uint32_t handle;
    uint32_t resource_handle;
    uint32_t flags;
    uint32_t row_pitch;
    uint64_t size;
    uint64_t gpu_va;
    void    *raw_alloc;
    void    *cpu_va;
    uint64_t last_fence[MALI_GPU_NODE_COUNT];
} MockBoSlot;

typedef struct MockBridgeState {
    SRWLOCK     lock;
    MockBoSlot  bos[MOCK_MAX_BOS];
    uint32_t    next_handle;
    uint64_t    next_va;
    uint64_t    completed_fence[MALI_GPU_NODE_COUNT];
    uint64_t    external_sync_values[64];
    uint32_t    next_external_sync;
    MaliGpuRenderPair batch_pairs[MALI_GPU_MAX_BATCH_PAIRS];
    uint32_t    batch_count;
} MockBridgeState;

static void FillG57MockProps(MaliGpuProps *p)
{
    memset(p, 0, sizeof(*p));
    p->gpu_id = MALI_GPU_ID_G57_VALHALL_R0P0;
    p->arch_major = 9u;
    p->arch_minor = 0u;
    p->l2_features = 0x07120206u;
    p->core_features = 0x00000000u;
    p->tiler_features = 0x00000809u;
    p->mem_features = 0x00000001u;
    p->mmu_features = 0x00002830u; /* 48-bit VA, 40-bit PA */
    p->max_threads = 512u;
    p->max_workgroup_size = 512u;
    p->max_barrier_size = 512u;
    p->shader_present = 0x03ull;   /* MC2: 2 shader cores */
    p->l2_present = 0x01ull;
    p->timestamp_hz = MALI_GPU_TIMESTAMP_HZ;
    p->gpu_va_bits = MALI_GPU_VA_BITS;
    p->supports_atomic_pair = 1u;
    p->supports_batch_pair = 1u;
    p->supports_async_submit = 1u;
    p->adapter_luid.LowPart = 0x67899093u;
    p->adapter_luid.HighPart = 0;
}

static MockBoSlot *FindBoByVaLocked(MockBridgeState *st, uint64_t va, uint64_t len)
{
    for (uint32_t i = 0; i < MOCK_MAX_BOS; ++i) {
        MockBoSlot *b = &st->bos[i];
        if (!b->in_use)
            continue;
        if (va >= b->gpu_va && len <= b->size && (va - b->gpu_va) <= (b->size - len))
            return b;
    }
    return NULL;
}

static MockBoSlot *FindBoByHandleLocked(MockBridgeState *st, uint32_t handle)
{
    for (uint32_t i = 0; i < MOCK_MAX_BOS; ++i) {
        if (st->bos[i].in_use && st->bos[i].handle == handle)
            return &st->bos[i];
    }
    return NULL;
}

static bool ExecuteMockChainLocked(MockBridgeState *st, uint64_t jc_va)
{
    if (!jc_va)
        return true;
    MockBoSlot *jc_bo = FindBoByVaLocked(st, jc_va, MALI_VALHALL_JC_STRIDE);
    if (!jc_bo)
        return false;

    const uint64_t rel = jc_va - jc_bo->gpu_va;
    const uint32_t rem = (uint32_t)((jc_bo->size - rel) > 0xFFFFFFFFull ? 0xFFFFFFFFull : (jc_bo->size - rel));
    uint8_t *base = (uint8_t *)jc_bo->cpu_va + rel;

    uint32_t job_count = 0u;
    if (!MaliValhallValidateChain(base, jc_va, rem, &job_count))
        return false;

    /* Walk validated chain: execute WRITE_VALUE ZERO and mark each job DONE (1). */
    uint64_t cur = jc_va;
    while (cur != 0ull) {
        uint8_t *slot = (uint8_t *)jc_bo->cpu_va + (cur - jc_bo->gpu_va);
        uint32_t word4 = 0u;
        uint64_t next = 0ull;
        memcpy(&word4, slot + 16u, 4u);
        memcpy(&next, slot + 24u, 8u);
        const uint32_t job_type = (word4 >> 1) & 0x7Fu;
        if (job_type == MALI_VALHALL_JOB_WRITE_VALUE) {
            uint64_t dst_va = 0ull;
            uint32_t wv_desc = 0u;
            memcpy(&dst_va, slot + 32u, 8u);
            memcpy(&wv_desc, slot + 40u, 4u);
            if (wv_desc == MALI_VALHALL_WV_ZERO) {
                MockBoSlot *dst = FindBoByVaLocked(st, dst_va, 8u);
                if (!dst)
                    return false;
                memset((uint8_t *)dst->cpu_va + (dst_va - dst->gpu_va), 0, 8u);
            }
        }
        const uint32_t done = MALI_VALHALL_JOB_STATUS_DONE;
        memcpy(slot, &done, sizeof(done));
        cur = next;
    }
    return true;
}

static void MockDestroy(MaliGpuBridge *bridge)
{
    if (!bridge)
        return;
    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    if (st) {
        for (uint32_t i = 0; i < MOCK_MAX_BOS; ++i) {
            if (st->bos[i].in_use) {
                free(st->bos[i].raw_alloc);
                st->bos[i].in_use = false;
            }
        }
        free(st);
    }
    free(bridge);
}

static bool MockGetProps(const MaliGpuBridge *bridge, MaliGpuProps *out_props)
{
    if (!bridge || !out_props)
        return false;
    *out_props = bridge->props;
    return true;
}

static bool MockAllocBoInternal(MaliGpuBridge *bridge, uint64_t bytes, uint32_t flags,
                                uint32_t row_pitch, MaliGpuBo *out_bo)
{
    if (!bridge || !out_bo || bytes == 0ull)
        return false;

    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    const uint64_t rounded = (bytes + MALI_GPU_PAGE_SIZE - 1ull) & ~(MALI_GPU_PAGE_SIZE - 1ull);
    void *raw = calloc(1, (size_t)rounded + MALI_GPU_PAGE_SIZE);
    if (!raw)
        return false;
    const uintptr_t aligned_ptr =
        ((uintptr_t)raw + (uintptr_t)(MALI_GPU_PAGE_SIZE - 1ull)) &
        ~(uintptr_t)(MALI_GPU_PAGE_SIZE - 1ull);

    AcquireSRWLockExclusive(&st->lock);
    MockBoSlot *slot = NULL;
    for (uint32_t i = 0; i < MOCK_MAX_BOS; ++i) {
        if (!st->bos[i].in_use) {
            slot = &st->bos[i];
            break;
        }
    }
    if (!slot) {
        ReleaseSRWLockExclusive(&st->lock);
        free(raw);
        return false;
    }

    slot->in_use = true;
    slot->handle = ++st->next_handle;
    slot->resource_handle = (flags & MALI_BO_FLAG_SHARED_BGRA) ? (0x80000000u | slot->handle) : 0u;
    slot->flags = flags;
    slot->row_pitch = row_pitch;
    slot->size = rounded;
    slot->gpu_va = st->next_va;
    slot->raw_alloc = raw;
    slot->cpu_va = (void *)aligned_ptr;
    slot->last_fence[0] = 0ull;
    slot->last_fence[1] = 0ull;
    st->next_va += rounded + MALI_GPU_PAGE_SIZE; /* guard page between BOs */

    bridge->stats.bos_allocated++;
    bridge->stats.bytes_live += rounded;
    if (bridge->stats.bytes_live > bridge->stats.bytes_peak)
        bridge->stats.bytes_peak = bridge->stats.bytes_live;

    memset(out_bo, 0, sizeof(*out_bo));
    out_bo->handle = slot->handle;
    out_bo->resource_handle = slot->resource_handle;
    out_bo->flags = slot->flags;
    out_bo->row_pitch = slot->row_pitch;
    out_bo->size = slot->size;
    out_bo->gpu_va = slot->gpu_va;
    out_bo->cpu_va = slot->cpu_va;
    if (flags & MALI_BO_FLAG_SHARED_BGRA)
        out_bo->shared_nt_handle = (HANDLE)(uintptr_t)(0x4D410000u | slot->handle);

    ReleaseSRWLockExclusive(&st->lock);
    return true;
}

static bool MockAllocBo(MaliGpuBridge *bridge, uint64_t bytes, uint32_t flags, MaliGpuBo *out_bo)
{
    return MockAllocBoInternal(bridge, bytes, flags, 0u, out_bo);
}

static bool MockAllocSharedSurface(MaliGpuBridge *bridge, uint32_t width, uint32_t height,
                                   uint32_t dxgi_format, MaliGpuBo *out_bo)
{
    if (!MaliDxgiIsWddmSharedSurfaceFormat(dxgi_format) || !width || !height)
        return false;
    MaliSubresourceLayout lay = {0};
    if (!MaliDxgiCalcSubresourceLayout(dxgi_format, width, height, 1u, 0u, 64u, &lay))
        return false;
    return MockAllocBoInternal(bridge, lay.total_bytes,
                               MALI_BO_FLAG_CPU_VISIBLE | MALI_BO_FLAG_SHARED_BGRA,
                               lay.row_pitch, out_bo);
}

static bool MockOpenSharedSurface(MaliGpuBridge *bridge, HANDLE nt_handle,
                                  uint32_t width, uint32_t height, uint32_t dxgi_format,
                                  MaliGpuBo *out_bo)
{
    if (!nt_handle)
        return false;
    return MockAllocSharedSurface(bridge, width, height, dxgi_format, out_bo);
}

static bool MockFreeBo(MaliGpuBridge *bridge, MaliGpuBo *bo)
{
    if (!bridge || !bo || !bo->handle)
        return false;

    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    MockBoSlot *slot = FindBoByHandleLocked(st, bo->handle);
    if (!slot) {
        ReleaseSRWLockExclusive(&st->lock);
        return false;
    }
    bridge->stats.bos_freed++;
    if (bridge->stats.bytes_live >= slot->size)
        bridge->stats.bytes_live -= slot->size;
    free(slot->raw_alloc);
    memset(slot, 0, sizeof(*slot));
    ReleaseSRWLockExclusive(&st->lock);

    memset(bo, 0, sizeof(*bo));
    return true;
}

static bool MockMarkDirty(MaliGpuBridge *bridge, uint32_t handle, uint64_t offset, uint64_t bytes)
{
    (void)offset;
    (void)bytes;
    if (!bridge || !handle)
        return false;
    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    const bool ok = FindBoByHandleLocked(st, handle) != NULL;
    if (ok)
        bridge->stats.cache_syncs++;
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool MockSyncCpuRead(MaliGpuBridge *bridge, uint32_t handle, uint64_t offset, uint64_t bytes)
{
    return MockMarkDirty(bridge, handle, offset, bytes);
}

static bool MockSubmitNode(MaliGpuBridge *bridge, uint32_t node, uint64_t jc_va,
                           const uint32_t *bo_handles, uint32_t bo_count,
                           MaliGpuFence *out_fence)
{
    (void)bo_handles;
    (void)bo_count;
    if (!bridge || node >= MALI_GPU_NODE_COUNT || !jc_va)
        return false;

    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    const bool ok = ExecuteMockChainLocked(st, jc_va);
    if (ok) {
        st->completed_fence[node]++;
        bridge->stats.jobs_submitted++;
        bridge->stats.fences_signaled++;
        if (out_fence) {
            out_fence->node_value[0] = (node == 0u) ? st->completed_fence[0] : 0ull;
            out_fence->node_value[1] = (node == 1u) ? st->completed_fence[1] : 0ull;
        }
    }
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool MockSubmitRenderPair(MaliGpuBridge *bridge, uint64_t tiler_jc_va, uint64_t fragment_jc_va,
                                 const uint32_t *bo_handles, uint32_t bo_count,
                                 MaliGpuFence *out_fence)
{
    (void)bo_handles;
    (void)bo_count;
    if (!bridge || (!tiler_jc_va && !fragment_jc_va))
        return false;

    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    bool ok = true;
    if (tiler_jc_va)
        ok = ExecuteMockChainLocked(st, tiler_jc_va);
    if (ok && fragment_jc_va)
        ok = ExecuteMockChainLocked(st, fragment_jc_va);
    if (ok) {
        st->completed_fence[0]++;
        bridge->stats.jobs_submitted++;
        bridge->stats.render_pairs_submitted++;
        bridge->stats.fences_signaled++;
        if (out_fence) {
            out_fence->node_value[0] = st->completed_fence[0];
            out_fence->node_value[1] = 0ull;
        }
    }
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool MockSubmitRenderBatch(MaliGpuBridge *bridge, const MaliGpuRenderPair *pairs,
                                  uint32_t pair_count, MaliGpuFence *out_fence)
{
    if (!bridge || !pairs || !pair_count || pair_count > MALI_GPU_MAX_BATCH_PAIRS)
        return false;

    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    bool ok = true;
    for (uint32_t i = 0; i < pair_count && ok; ++i) {
        if (pairs[i].tiler_jc_va)
            ok = ExecuteMockChainLocked(st, pairs[i].tiler_jc_va);
        if (ok && pairs[i].fragment_jc_va)
            ok = ExecuteMockChainLocked(st, pairs[i].fragment_jc_va);
    }
    if (ok) {
        st->completed_fence[0]++;
        bridge->stats.jobs_submitted += pair_count;
        bridge->stats.render_pairs_submitted += pair_count;
        bridge->stats.batches_flushed++;
        bridge->stats.fences_signaled++;
        if (out_fence) {
            out_fence->node_value[0] = st->completed_fence[0];
            out_fence->node_value[1] = 0ull;
        }
    }
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool MockFlushBatch(MaliGpuBridge *bridge)
{
    if (!bridge)
        return false;
    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    if (st->batch_count > 0u) {
        st->batch_count = 0u;
        bridge->stats.batches_flushed++;
    }
    ReleaseSRWLockExclusive(&st->lock);
    return true;
}

static bool MockIsFenceSignaled(const MaliGpuBridge *bridge, const MaliGpuFence *fence)
{
    if (!bridge || !fence)
        return true;
    const MockBridgeState *st = (const MockBridgeState *)bridge->priv;
    return st->completed_fence[0] >= fence->node_value[0] &&
           st->completed_fence[1] >= fence->node_value[1];
}

static MaliBridgeWaitResult MockWaitFence(MaliGpuBridge *bridge, const MaliGpuFence *fence,
                                          uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!bridge)
        return MALI_BRIDGE_WAIT_ERROR;
    bridge->stats.fences_waited++;
    return MockIsFenceSignaled(bridge, fence) ? MALI_BRIDGE_WAIT_OK : MALI_BRIDGE_WAIT_BUSY;
}

static MaliBridgeWaitResult MockDrain(MaliGpuBridge *bridge, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!bridge)
        return MALI_BRIDGE_WAIT_ERROR;
    MockFlushBatch(bridge);
    return MALI_BRIDGE_WAIT_OK;
}

static uint32_t MockBridgeExternalSync(MaliGpuBridge *bridge, uint32_t external_sync_handle)
{
    (void)external_sync_handle;
    if (!bridge)
        return 0u;
    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    const uint32_t id = (st->next_external_sync < 64u) ? (++st->next_external_sync) : 0u;
    ReleaseSRWLockExclusive(&st->lock);
    return id;
}

static bool MockSignalExternalSync(MaliGpuBridge *bridge, uint32_t bridged_sync, uint64_t value)
{
    if (!bridge || bridged_sync == 0u || bridged_sync > 64u)
        return false;
    MockBridgeState *st = (MockBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    st->external_sync_values[bridged_sync - 1u] = value;
    bridge->stats.external_syncs_signaled++;
    ReleaseSRWLockExclusive(&st->lock);
    return true;
}

static void MockDestroyExternalSync(MaliGpuBridge *bridge, uint32_t bridged_sync)
{
    (void)bridge;
    (void)bridged_sync;
}

static uint64_t MockQueryTimestamp(const MaliGpuBridge *bridge)
{
    (void)bridge;
    LARGE_INTEGER qpc = {0}, freq = {0};
    QueryPerformanceCounter(&qpc);
    QueryPerformanceFrequency(&freq);
    if (freq.QuadPart <= 0)
        return 0ull;
    return (uint64_t)((qpc.QuadPart * (LONGLONG)MALI_GPU_TIMESTAMP_HZ) / freq.QuadPart);
}

static const MaliGpuBridgeOps g_mock_ops = {
    .name                  = "Mali-G57-Mock-JM",
    .destroy               = MockDestroy,
    .get_props             = MockGetProps,
    .alloc_bo              = MockAllocBo,
    .alloc_shared_surface  = MockAllocSharedSurface,
    .open_shared_surface   = MockOpenSharedSurface,
    .free_bo               = MockFreeBo,
    .mark_dirty            = MockMarkDirty,
    .sync_cpu_read         = MockSyncCpuRead,
    .submit_node           = MockSubmitNode,
    .submit_render_pair    = MockSubmitRenderPair,
    .submit_render_batch   = MockSubmitRenderBatch,
    .flush_batch           = MockFlushBatch,
    .is_fence_signaled     = MockIsFenceSignaled,
    .wait_fence            = MockWaitFence,
    .drain                 = MockDrain,
    .bridge_external_sync  = MockBridgeExternalSync,
    .signal_external_sync  = MockSignalExternalSync,
    .destroy_external_sync = MockDestroyExternalSync,
    .query_gpu_timestamp   = MockQueryTimestamp,
};

MaliGpuBridge *MaliGpuBridgeCreateMock(void)
{
    MaliGpuBridge *bridge = (MaliGpuBridge *)calloc(1, sizeof(*bridge));
    if (!bridge)
        return NULL;
    MockBridgeState *st = (MockBridgeState *)calloc(1, sizeof(*st));
    if (!st) {
        free(bridge);
        return NULL;
    }
    InitializeSRWLock(&st->lock);
    st->next_va = MOCK_VA_BASE;

    bridge->kind = MALI_BRIDGE_BACKEND_MOCK;
    bridge->ops = &g_mock_ops;
    bridge->priv = st;
    FillG57MockProps(&bridge->props);
    return bridge;
}
