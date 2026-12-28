/* SPDX-License-Identifier: MIT */
/*
 * mali_gpu_bridge.h - Modular Mali-G57 MC2 GPU transport interface.
 *
 * Mirrors the exact hardware transport proven by the PanVK Vulkan 1.3 ICD
 * against the MT6789 WDDM 2.9 miniport (RennsProject_arm_mali.sys):
 *   - Adapter discovery: ACPI\SANI0062 (fallback AdapterString "Mali"/"MT6789")
 *   - Feature escape:    MALI_WDDM_FEATURES_MAGIC ('MSWF', gpu_id 0x90930010)
 *   - Render pair cap:   MALI_WDDM_RENDER_PAIR_CAP_MAGIC ('MLPC', ISR_CHAIN|BATCH)
 *   - Memory segment:    Segment 1 (Aperture, 48-bit GPU VA, 4 KiB pages, WC CPU map)
 *   - Hardware nodes:    Node 0 = JS0 Fragment / Atomic Render Pair ('MLPR'/'MLPB')
 *                        Node 1 = JS1 Vertex / Tiler / Compute
 *   - Sync primitives:   WDDM2 D3DDDI_MONITORED_FENCE with adaptive QPC spin wait
 *   - Shared surfaces:   MALI_WDDM_BGRA_ALLOCATION + NT handle cross-device sharing
 *
 * All three experimental UMDs (d3d10, d3d11, d3d12) share this transport via a
 * clean backend vtable supporting:
 *   1. MALI_BRIDGE_BACKEND_WDDM_KMT  - Direct WDDM KMT -> Mali-G57 KMD (production path)
 *   2. MALI_BRIDGE_BACKEND_PANVK     - Dynamic PanVK Vulkan 1.3 ICD dispatch (optional)
 *   3. MALI_BRIDGE_BACKEND_MOCK      - Deterministic host validation backend (unit tests)
 */
#ifndef MALI_EXP_GPU_BRIDGE_H
#define MALI_EXP_GPU_BRIDGE_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MALI_GPU_ID_G57_VALHALL_R0P0      0x90930010u
#define MALI_GPU_PAGE_SIZE                4096ull
#define MALI_GPU_VA_BITS                  48u
#define MALI_GPU_TIMESTAMP_HZ             26000000ull
#define MALI_GPU_NODE_FRAGMENT            0u
#define MALI_GPU_NODE_COMPUTE_TILER       1u
#define MALI_GPU_NODE_COUNT               2u
#define MALI_GPU_MAX_BATCH_PAIRS          16u
#define MALI_GPU_JC_ALIGNMENT             128u

/* Allocation creation flags (mapped cleanly to MTK_ALLOC_FLAG_*). */
#define MALI_BO_FLAG_CPU_VISIBLE          0x00000001u
#define MALI_BO_FLAG_EXECUTABLE           0x00000002u
#define MALI_BO_FLAG_SHARED_BGRA          0x00000004u
#define MALI_BO_FLAG_SCANOUT              0x00000008u
#define MALI_BO_FLAG_COHERENT             0x00000010u
#define MALI_BO_FLAG_RUNTIME_OWNED        0x00000020u
#define MALI_BO_FLAG_RUNTIME_OPENED       0x00000040u

typedef enum MaliBridgeBackendKind {
    MALI_BRIDGE_BACKEND_AUTO     = 0,
    MALI_BRIDGE_BACKEND_WDDM_KMT = 1,
    MALI_BRIDGE_BACKEND_PANVK    = 2,
    MALI_BRIDGE_BACKEND_MOCK     = 3
} MaliBridgeBackendKind;

typedef enum MaliBridgeWaitResult {
    MALI_BRIDGE_WAIT_OK    = 0,
    MALI_BRIDGE_WAIT_BUSY  = 1,
    MALI_BRIDGE_WAIT_ERROR = 2
} MaliBridgeWaitResult;

typedef struct MaliGpuProps {
    uint32_t gpu_id;
    uint32_t arch_major;
    uint32_t arch_minor;
    uint32_t l2_features;
    uint32_t core_features;
    uint32_t tiler_features;
    uint32_t mem_features;
    uint32_t mmu_features;
    uint32_t max_threads;
    uint32_t max_workgroup_size;
    uint32_t max_barrier_size;
    uint32_t thread_features;
    uint32_t texture_features[4];
    uint64_t shader_present;
    uint64_t l2_present;
    uint32_t coherency_features;
    uint32_t thread_tls_alloc;
    uint64_t timestamp_hz;
    uint32_t gpu_va_bits;
    uint32_t supports_atomic_pair;
    uint32_t supports_batch_pair;
    uint32_t supports_async_submit;
    uint32_t panvk_available;
    uint32_t panvk_api_version;
    LUID     adapter_luid;
} MaliGpuProps;

typedef struct MaliGpuBo {
    uint32_t handle;          /* D3DKMT_HANDLE or backend BO handle */
    uint32_t resource_handle; /* D3DKMT_HANDLE for shared resource (0 if standalone) */
    uint32_t flags;           /* MALI_BO_FLAG_* */
    uint32_t row_pitch;       /* Non-zero for linear BGRA/RGBA shared surfaces */
    uint64_t size;            /* Page-rounded byte size */
    uint64_t gpu_va;          /* 48-bit GPU virtual address */
    void    *cpu_va;          /* Write-combined CPU mapping */
    HANDLE   shared_nt_handle;/* Optional NT shared handle (caller owns) */
} MaliGpuBo;

typedef struct MaliGpuFence {
    uint64_t node_value[MALI_GPU_NODE_COUNT];
} MaliGpuFence;

typedef struct MaliGpuRenderPair {
    uint64_t tiler_jc_va;     /* 0 = fragment-only on JS0 */
    uint64_t fragment_jc_va;  /* 0 = tiler/compute-only on JS1 */
} MaliGpuRenderPair;

typedef struct MaliGpuBridgeStats {
    uint64_t bos_allocated;
    uint64_t bos_freed;
    uint64_t bytes_live;
    uint64_t bytes_peak;
    uint64_t jobs_submitted;
    uint64_t render_pairs_submitted;
    uint64_t batches_flushed;
    uint64_t fences_signaled;
    uint64_t fences_waited;
    uint64_t external_syncs_signaled;
    uint64_t cache_syncs;
} MaliGpuBridgeStats;

typedef struct MaliGpuBridge MaliGpuBridge;

typedef struct MaliGpuBridgeOps {
    const char *name;
    void (*destroy)(MaliGpuBridge *bridge);
    bool (*get_props)(const MaliGpuBridge *bridge, MaliGpuProps *out_props);
    bool (*alloc_bo)(MaliGpuBridge *bridge, uint64_t bytes, uint32_t flags, MaliGpuBo *out_bo);
    bool (*alloc_shared_surface)(MaliGpuBridge *bridge, uint32_t width, uint32_t height,
                                 uint32_t dxgi_format, MaliGpuBo *out_bo);
    bool (*open_shared_surface)(MaliGpuBridge *bridge, HANDLE nt_handle,
                                uint32_t width, uint32_t height, uint32_t dxgi_format,
                                MaliGpuBo *out_bo);
    bool (*free_bo)(MaliGpuBridge *bridge, MaliGpuBo *bo);
    bool (*mark_dirty)(MaliGpuBridge *bridge, uint32_t handle, uint64_t offset, uint64_t bytes);
    bool (*sync_cpu_read)(MaliGpuBridge *bridge, uint32_t handle, uint64_t offset, uint64_t bytes);
    bool (*submit_node)(MaliGpuBridge *bridge, uint32_t node, uint64_t jc_va,
                        const uint32_t *bo_handles, uint32_t bo_count,
                        MaliGpuFence *out_fence);
    bool (*submit_render_pair)(MaliGpuBridge *bridge, uint64_t tiler_jc_va, uint64_t fragment_jc_va,
                               const uint32_t *bo_handles, uint32_t bo_count,
                               MaliGpuFence *out_fence);
    bool (*submit_render_batch)(MaliGpuBridge *bridge, const MaliGpuRenderPair *pairs,
                                uint32_t pair_count, MaliGpuFence *out_fence);
    bool (*flush_batch)(MaliGpuBridge *bridge);
    bool (*is_fence_signaled)(const MaliGpuBridge *bridge, const MaliGpuFence *fence);
    MaliBridgeWaitResult (*wait_fence)(MaliGpuBridge *bridge, const MaliGpuFence *fence,
                                       uint32_t timeout_ms);
    MaliBridgeWaitResult (*drain)(MaliGpuBridge *bridge, uint32_t timeout_ms);
    uint32_t (*bridge_external_sync)(MaliGpuBridge *bridge, uint32_t external_sync_handle);
    bool (*signal_external_sync)(MaliGpuBridge *bridge, uint32_t bridged_sync, uint64_t value);
    void (*destroy_external_sync)(MaliGpuBridge *bridge, uint32_t bridged_sync);
    uint64_t (*query_gpu_timestamp)(const MaliGpuBridge *bridge);
} MaliGpuBridgeOps;

struct MaliGpuBridge {
    MaliBridgeBackendKind   kind;
    const MaliGpuBridgeOps *ops;
    MaliGpuProps            props;
    MaliGpuBridgeStats      stats;
    void                   *priv;
};

/* Factory functions for each modular backend. */
MaliGpuBridge *MaliGpuBridgeCreate(MaliBridgeBackendKind preferred_kind);
MaliGpuBridge *MaliGpuBridgeCreateWddmKmt(void);
MaliGpuBridge *MaliGpuBridgeCreatePanvk(void);
MaliGpuBridge *MaliGpuBridgeCreateMock(void);
void           MaliGpuBridgeDestroy(MaliGpuBridge *bridge);

/* Process-wide backend override (used by unit tests to force MOCK without env mutation). */
void                  MaliGpuBridgeSetDefaultBackend(MaliBridgeBackendKind kind);
MaliBridgeBackendKind MaliGpuBridgeGetDefaultBackend(void);

/* Convenience inline dispatchers. */
static inline bool MaliGpuBridgeGetProps(const MaliGpuBridge *b, MaliGpuProps *p) {
    return b && b->ops && b->ops->get_props && b->ops->get_props(b, p);
}
static inline bool MaliGpuBridgeAllocBo(MaliGpuBridge *b, uint64_t bytes, uint32_t flags, MaliGpuBo *bo) {
    return b && b->ops && b->ops->alloc_bo && b->ops->alloc_bo(b, bytes, flags, bo);
}
static inline bool MaliGpuBridgeAllocSharedSurface(MaliGpuBridge *b, uint32_t w, uint32_t h,
                                                   uint32_t dxgi_fmt, MaliGpuBo *bo) {
    return b && b->ops && b->ops->alloc_shared_surface &&
           b->ops->alloc_shared_surface(b, w, h, dxgi_fmt, bo);
}
static inline bool MaliGpuBridgeOpenSharedSurface(MaliGpuBridge *b, HANDLE nt_handle,
                                                  uint32_t w, uint32_t h, uint32_t dxgi_fmt,
                                                  MaliGpuBo *bo) {
    return b && b->ops && b->ops->open_shared_surface &&
           b->ops->open_shared_surface(b, nt_handle, w, h, dxgi_fmt, bo);
}
static inline bool MaliGpuBridgeFreeBo(MaliGpuBridge *b, MaliGpuBo *bo) {
    return b && b->ops && b->ops->free_bo && b->ops->free_bo(b, bo);
}
static inline bool MaliGpuBridgeMarkDirty(MaliGpuBridge *b, uint32_t h, uint64_t off, uint64_t len) {
    return b && b->ops && b->ops->mark_dirty && b->ops->mark_dirty(b, h, off, len);
}
static inline bool MaliGpuBridgeSyncCpuRead(MaliGpuBridge *b, uint32_t h, uint64_t off, uint64_t len) {
    return b && b->ops && b->ops->sync_cpu_read && b->ops->sync_cpu_read(b, h, off, len);
}
static inline bool MaliGpuBridgeSubmitNode(MaliGpuBridge *b, uint32_t node, uint64_t jc_va,
                                           const uint32_t *handles, uint32_t count,
                                           MaliGpuFence *fence) {
    return b && b->ops && b->ops->submit_node &&
           b->ops->submit_node(b, node, jc_va, handles, count, fence);
}
static inline bool MaliGpuBridgeSubmitRenderPair(MaliGpuBridge *b, uint64_t tiler_va, uint64_t frag_va,
                                                 const uint32_t *handles, uint32_t count,
                                                 MaliGpuFence *fence) {
    return b && b->ops && b->ops->submit_render_pair &&
           b->ops->submit_render_pair(b, tiler_va, frag_va, handles, count, fence);
}
static inline bool MaliGpuBridgeSubmitRenderBatch(MaliGpuBridge *b, const MaliGpuRenderPair *pairs,
                                                  uint32_t count, MaliGpuFence *fence) {
    return b && b->ops && b->ops->submit_render_batch &&
           b->ops->submit_render_batch(b, pairs, count, fence);
}
static inline bool MaliGpuBridgeFlushBatch(MaliGpuBridge *b) {
    return b && b->ops && b->ops->flush_batch && b->ops->flush_batch(b);
}
static inline bool MaliGpuBridgeIsFenceSignaled(const MaliGpuBridge *b, const MaliGpuFence *f) {
    return b && b->ops && b->ops->is_fence_signaled && b->ops->is_fence_signaled(b, f);
}
static inline MaliBridgeWaitResult MaliGpuBridgeWaitFence(MaliGpuBridge *b, const MaliGpuFence *f,
                                                          uint32_t timeout_ms) {
    return (b && b->ops && b->ops->wait_fence) ? b->ops->wait_fence(b, f, timeout_ms)
                                               : MALI_BRIDGE_WAIT_ERROR;
}
static inline MaliBridgeWaitResult MaliGpuBridgeDrain(MaliGpuBridge *b, uint32_t timeout_ms) {
    return (b && b->ops && b->ops->drain) ? b->ops->drain(b, timeout_ms)
                                          : MALI_BRIDGE_WAIT_ERROR;
}
static inline uint64_t MaliGpuBridgeQueryTimestamp(const MaliGpuBridge *b) {
    return (b && b->ops && b->ops->query_gpu_timestamp) ? b->ops->query_gpu_timestamp(b) : 0ull;
}
static inline uint32_t MaliGpuBridgeBridgeExternalSync(MaliGpuBridge *b, uint32_t ext_sync) {
    return (b && b->ops && b->ops->bridge_external_sync)
               ? b->ops->bridge_external_sync(b, ext_sync)
               : 0u;
}
static inline bool MaliGpuBridgeSignalExternalSync(MaliGpuBridge *b, uint32_t bridged_sync, uint64_t val) {
    return b && b->ops && b->ops->signal_external_sync &&
           b->ops->signal_external_sync(b, bridged_sync, val);
}
static inline void MaliGpuBridgeDestroyExternalSync(MaliGpuBridge *b, uint32_t bridged_sync) {
    if (b && b->ops && b->ops->destroy_external_sync && bridged_sync)
        b->ops->destroy_external_sync(b, bridged_sync);
}

/* PanVK Vulkan 1.3 dynamic probe helper (safe when vulkan-1.dll / vk DLL absent). */
bool MaliPanvkProbeRuntime(uint32_t *out_api_version, char *out_device_name, size_t name_cap);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_GPU_BRIDGE_H */
