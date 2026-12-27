/* SPDX-License-Identifier: MIT */
/*
 * mali_gpu_bridge_wddm.c - Direct WDDM KMT -> ARM Mali-G57 MC2 KMD transport.
 *
 * Speaks the exact same WDDM 2.9 kernel-mode protocol as PanVK's mali_wddm_kmt.c:
 *   1. D3DKMTEnumAdapters2 + KMTQAITYPE_PHYSICALADAPTERPNPKEY (ACPI\SANI0062 / SANI0004)
 *      with pointer-free WoW64 fallback KMTQAITYPE_ADAPTERREGISTRYINFO ("Mali"/"MT6789").
 *   2. D3DKMTEscape(MALI_WDDM_FEATURES_MAGIC 'MSWF') verifying GPU_ID == 0x90930010.
 *   3. D3DKMTEscape(MALI_WDDM_RENDER_PAIR_CAP_MAGIC 'MLPC') probing ISR_CHAIN & BATCH.
 *   4. D3DKMTCreateDevice + D3DKMTCreatePagingQueue + D3DKMTCreateContextVirtual
 *      on Node 0 (JS0 Fragment / Render Pair) and Node 1 (JS1 Vertex/Tiler/Compute).
 *   5. D3DDDI_MONITORED_FENCE per node + adaptive 0.5 ms QPC spin + CPU wait event.
 *   6. Segment 1 (Aperture) 4 KiB-aligned GPU BOs with 48-bit GPU VA & WC CPU mapping,
 *      plus shared BGRA/RGBA WDDM surfaces (D3DKMTShareObjects / OpenResourceFromNtHandle).
 *   7. Single-job, Atomic Render Pair ('MLPR'), and 16-pair ISR Batch ('MLPB') submission.
 *
 * Also hosts the process-wide MaliGpuBridgeCreate() factory and default-backend selector.
 */
#include "mali_gpu_bridge.h"
#include "mali_dxgi_formats.h"
#include "../../../wddm/include/mali_wddm_allocation.h"
#include "../../../wddm/include/mali_wddm_features.h"

#include <winternl.h>
#include <d3dkmthk.h>
#include <stdlib.h>
#include <string.h>

#define WDDM_JOB_HEADER_BYTES 32u

static volatile LONG g_default_backend = (LONG)MALI_BRIDGE_BACKEND_AUTO;

void MaliGpuBridgeSetDefaultBackend(MaliBridgeBackendKind kind)
{
    InterlockedExchange(&g_default_backend, (LONG)kind);
}

MaliBridgeBackendKind MaliGpuBridgeGetDefaultBackend(void)
{
    return (MaliBridgeBackendKind)InterlockedCompareExchange(&g_default_backend, 0, 0);
}

/* Dynamically resolved gdi32 WDDM KMT entry points (no link-time gdi32 thunk fragility). */
typedef struct WddmKmtApi {
    HMODULE                                         gdi32;
    PFND3DKMT_ENUMADAPTERS2                         EnumAdapters2;
    PFND3DKMT_CLOSEADAPTER                          CloseAdapter;
    PFND3DKMT_QUERYADAPTERINFO                      QueryAdapterInfo;
    PFND3DKMT_ESCAPE                                Escape;
    PFND3DKMT_CREATEDEVICE                          CreateDevice;
    PFND3DKMT_DESTROYDEVICE                         DestroyDevice;
    PFND3DKMT_CREATEPAGINGQUEUE                     CreatePagingQueue;
    PFND3DKMT_DESTROYPAGINGQUEUE                    DestroyPagingQueue;
    PFND3DKMT_CREATECONTEXTVIRTUAL                  CreateContextVirtual;
    PFND3DKMT_DESTROYCONTEXT                        DestroyContext;
    PFND3DKMT_CREATEALLOCATION                      CreateAllocation;
    PFND3DKMT_CREATEALLOCATION2                     CreateAllocation2;
    PFND3DKMT_DESTROYALLOCATION2                    DestroyAllocation2;
    PFND3DKMT_MAKERESIDENT                          MakeResident;
    PFND3DKMT_MAPGPUVIRTUALADDRESS                  MapGpuVirtualAddress;
    PFND3DKMT_FREEGPUVIRTUALADDRESS                 FreeGpuVirtualAddress;
    PFND3DKMT_LOCK2                                 Lock2;
    PFND3DKMT_UNLOCK2                               Unlock2;
    PFND3DKMT_INVALIDATECACHE                       InvalidateCache;
    PFND3DKMT_SUBMITCOMMAND                         SubmitCommand;
    PFND3DKMT_CREATESYNCHRONIZATIONOBJECT2          CreateSync2;
    PFND3DKMT_DESTROYSYNCHRONIZATIONOBJECT          DestroySync;
    PFND3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2   SignalFromGpu2;
    PFND3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU   WaitFromCpu;
    PFND3DKMT_SHAREOBJECTS                          ShareObjects;
    PFND3DKMT_QUERYRESOURCEINFOFROMNTHANDLE         QueryResourceFromNt;
    PFND3DKMT_OPENRESOURCEFROMNTHANDLE              OpenResourceFromNt;
    PFND3DKMT_OPENSYNCOBJECTFROMNTHANDLE2           OpenSyncFromNt2;
} WddmKmtApi;

typedef struct WddmFence {
    D3DKMT_HANDLE          object;
    const volatile UINT64 *completed;
    UINT64                 next_value;
} WddmFence;

typedef struct WddmBoEntry {
    struct WddmBoEntry *next;
    D3DKMT_HANDLE       allocation;
    D3DKMT_HANDLE       resource;
    UINT64              gpu_va;
    UINT64              size;
    void               *cpu_va;
    BOOL                locked;
} WddmBoEntry;

typedef struct WddmBridgeState {
    WddmKmtApi               api;
    D3DKMT_HANDLE            adapter;
    LUID                     luid;
    D3DKMT_HANDLE            device;
    D3DKMT_CREATEPAGINGQUEUE paging;
    D3DKMT_HANDLE            contexts[MALI_GPU_NODE_COUNT];
    WddmFence                fences[MALI_GPU_NODE_COUNT];
    UINT64                   submitted_fence[MALI_GPU_NODE_COUNT];
    MALI_WDDM_GPU_FEATURES   features;
    BOOL                     supports_atomic_pair;
    BOOL                     supports_batch_pair;
    MALI_WDDM_RENDER_PAIR_ENTRY batch_pairs[MALI_WDDM_RENDER_PAIR_BATCH_MAX];
    UINT32                   batch_count;
    D3DKMT_HANDLE            dirty_handle;
    UINT64                   dirty_start;
    UINT64                   dirty_end;
    WddmBoEntry             *bos;
    SRWLOCK                  lock;
    LARGE_INTEGER            qpc_freq;
    LONGLONG                 spin_ticks;
} WddmBridgeState;

#define RESOLVE_KMT(api, field, sym) \
    do { (api)->field = (void *)GetProcAddress((api)->gdi32, sym); if (!(api)->field) return false; } while (0)

static bool LoadWddmKmtApi(WddmKmtApi *api)
{
    memset(api, 0, sizeof(*api));
    api->gdi32 = GetModuleHandleW(L"gdi32.dll");
    if (!api->gdi32)
        api->gdi32 = LoadLibraryW(L"gdi32.dll");
    if (!api->gdi32)
        return false;

    RESOLVE_KMT(api, EnumAdapters2,        "D3DKMTEnumAdapters2");
    RESOLVE_KMT(api, CloseAdapter,         "D3DKMTCloseAdapter");
    RESOLVE_KMT(api, QueryAdapterInfo,     "D3DKMTQueryAdapterInfo");
    RESOLVE_KMT(api, Escape,               "D3DKMTEscape");
    RESOLVE_KMT(api, CreateDevice,         "D3DKMTCreateDevice");
    RESOLVE_KMT(api, DestroyDevice,        "D3DKMTDestroyDevice");
    RESOLVE_KMT(api, CreatePagingQueue,    "D3DKMTCreatePagingQueue");
    RESOLVE_KMT(api, DestroyPagingQueue,   "D3DKMTDestroyPagingQueue");
    RESOLVE_KMT(api, CreateContextVirtual, "D3DKMTCreateContextVirtual");
    RESOLVE_KMT(api, DestroyContext,       "D3DKMTDestroyContext");
    RESOLVE_KMT(api, CreateAllocation,     "D3DKMTCreateAllocation");
    api->CreateAllocation2 = (void *)GetProcAddress(api->gdi32, "D3DKMTCreateAllocation2");
    RESOLVE_KMT(api, DestroyAllocation2,   "D3DKMTDestroyAllocation2");
    RESOLVE_KMT(api, MakeResident,         "D3DKMTMakeResident");
    RESOLVE_KMT(api, MapGpuVirtualAddress, "D3DKMTMapGpuVirtualAddress");
    RESOLVE_KMT(api, FreeGpuVirtualAddress,"D3DKMTFreeGpuVirtualAddress");
    RESOLVE_KMT(api, Lock2,                "D3DKMTLock2");
    RESOLVE_KMT(api, Unlock2,              "D3DKMTUnlock2");
    api->InvalidateCache   = (void *)GetProcAddress(api->gdi32, "D3DKMTInvalidateCache");
    RESOLVE_KMT(api, SubmitCommand,        "D3DKMTSubmitCommand");
    RESOLVE_KMT(api, CreateSync2,          "D3DKMTCreateSynchronizationObject2");
    RESOLVE_KMT(api, DestroySync,          "D3DKMTDestroySynchronizationObject");
    RESOLVE_KMT(api, SignalFromGpu2,       "D3DKMTSignalSynchronizationObjectFromGpu2");
    RESOLVE_KMT(api, WaitFromCpu,          "D3DKMTWaitForSynchronizationObjectFromCpu");
    api->ShareObjects        = (void *)GetProcAddress(api->gdi32, "D3DKMTShareObjects");
    api->QueryResourceFromNt = (void *)GetProcAddress(api->gdi32, "D3DKMTQueryResourceInfoFromNtHandle");
    api->OpenResourceFromNt  = (void *)GetProcAddress(api->gdi32, "D3DKMTOpenResourceFromNtHandle");
    api->OpenSyncFromNt2     = (void *)GetProcAddress(api->gdi32, "D3DKMTOpenSyncObjectFromNtHandle2");
    return true;
}

static UINT32 LookupFeatureReg(const MALI_WDDM_GPU_FEATURES *f, UINT32 offset)
{
    for (UINT i = 0; i < MALI_WDDM_FEATURE_COUNT; ++i) {
        if (MaliWddmFeatureOffsets[i] == offset)
            return f->Values[i];
    }
    return 0u;
}

static bool ProbeMaliAdapter(const WddmKmtApi *api, D3DKMT_HANDLE adapter,
                             MALI_WDDM_GPU_FEATURES *out_features)
{
    WCHAR key[512] = {0};
    UINT length = (UINT)(sizeof(key) / sizeof(key[0]));
    D3DKMT_QUERY_PHYSICAL_ADAPTER_PNP_KEY path = {0};
    D3DKMT_QUERYADAPTERINFO query = {0};
    BOOL matched = FALSE;

    path.PnPKeyType = D3DKMT_PNP_KEY_HARDWARE;
    path.pDest = key;
    path.pCchDest = &length;
    query.hAdapter = adapter;
    query.Type = KMTQAITYPE_PHYSICALADAPTERPNPKEY;
    query.pPrivateDriverData = &path;
    query.PrivateDriverDataSize = sizeof(path);
    if (api->QueryAdapterInfo(&query) >= 0) {
        key[511] = 0;
        matched =
            FindStringOrdinal(FIND_ENDSWITH, key, -1, L"\\Enum\\ACPI\\SANI0062\\0", -1, TRUE) >= 0 ||
            FindStringOrdinal(FIND_ENDSWITH, key, -1, L"\\Enum\\ACPI\\SANI0062\\0\\Device Parameters", -1, TRUE) >= 0 ||
            FindStringOrdinal(FIND_ENDSWITH, key, -1, L"\\Enum\\ACPI\\SANI0004\\0", -1, TRUE) >= 0 ||
            FindStringOrdinal(FIND_ENDSWITH, key, -1, L"\\Enum\\ACPI\\SANI0004\\0\\Device Parameters", -1, TRUE) >= 0;
    } else {
        D3DKMT_ADAPTERREGISTRYINFO regInfo = {0};
        D3DKMT_QUERYADAPTERINFO regQuery = {0};
        regQuery.hAdapter = adapter;
        regQuery.Type = KMTQAITYPE_ADAPTERREGISTRYINFO;
        regQuery.pPrivateDriverData = &regInfo;
        regQuery.PrivateDriverDataSize = sizeof(regInfo);
        if (api->QueryAdapterInfo(&regQuery) >= 0) {
            matched = wcsstr(regInfo.AdapterString, L"Mali") != NULL ||
                      wcsstr(regInfo.BiosString, L"MT6789") != NULL;
        }
    }
    if (!matched)
        return false;

    memset(out_features, 0, sizeof(*out_features));
    out_features->Magic = MALI_WDDM_FEATURES_MAGIC;
    out_features->Version = MALI_WDDM_FEATURES_VERSION;
    D3DKMT_ESCAPE esc = {0};
    esc.hAdapter = adapter;
    esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    esc.pPrivateDriverData = out_features;
    esc.PrivateDriverDataSize = sizeof(*out_features);
    return api->Escape(&esc) >= 0 &&
           out_features->Magic == MALI_WDDM_FEATURES_MAGIC &&
           out_features->Version == MALI_WDDM_FEATURES_VERSION &&
           out_features->Values[0] == MALI_GPU_ID_G57_VALHALL_R0P0;
}

static bool WaitPagingFence(const WddmBridgeState *st, UINT64 fence)
{
    const volatile UINT64 *completed = st->paging.FenceValueCPUVirtualAddress;
    if (!fence)
        return true;
    if (!completed)
        return false;
    if (*completed >= fence)
        return true;
    for (UINT spin = 0; spin < 4000u; ++spin) {
        if (*completed >= fence)
            return true;
        YieldProcessor();
    }
    if (!st->paging.hSyncObject)
        return *completed >= fence;

    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!ev)
        return *completed >= fence;
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {0};
    w.hDevice = st->device;
    w.ObjectCount = 1u;
    w.ObjectHandleArray = &st->paging.hSyncObject;
    w.FenceValueArray = &fence;
    w.hAsyncEvent = ev;
    if (*completed < fence && st->api.WaitFromCpu(&w) >= 0)
        WaitForSingleObject(ev, 5000u);
    CloseHandle(ev);
    return *completed >= fence;
}

static MaliBridgeWaitResult WaitNodeFence(const WddmBridgeState *st, UINT node,
                                          UINT64 val, UINT32 timeout_ms)
{
    if (!val)
        return MALI_BRIDGE_WAIT_OK;
    const WddmFence *f = &st->fences[node];
    if (!f->object || !f->completed)
        return MALI_BRIDGE_WAIT_OK;
    if (*f->completed >= val)
        return MALI_BRIDGE_WAIT_OK;
    if (timeout_ms == 0u)
        return MALI_BRIDGE_WAIT_BUSY;

    if (st->spin_ticks > 0 && st->qpc_freq.QuadPart > 0) {
        LARGE_INTEGER t0 = {0}, now = {0};
        QueryPerformanceCounter(&t0);
        for (UINT spin = 0u;; ++spin) {
            if (*f->completed >= val)
                return MALI_BRIDGE_WAIT_OK;
            YieldProcessor();
            if ((spin & 63u) == 63u) {
                QueryPerformanceCounter(&now);
                if (now.QuadPart - t0.QuadPart >= st->spin_ticks)
                    break;
            }
        }
    }
    if (*f->completed >= val)
        return MALI_BRIDGE_WAIT_OK;

    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!ev)
        return (*f->completed >= val) ? MALI_BRIDGE_WAIT_OK : MALI_BRIDGE_WAIT_ERROR;
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {0};
    w.hDevice = st->device;
    w.ObjectCount = 1u;
    w.ObjectHandleArray = &f->object;
    w.FenceValueArray = &val;
    w.hAsyncEvent = ev;
    if (st->api.WaitFromCpu(&w) < 0) {
        CloseHandle(ev);
        return MALI_BRIDGE_WAIT_ERROR;
    }
    const DWORD wr = WaitForSingleObject(ev, timeout_ms);
    CloseHandle(ev);
    if (*f->completed >= val)
        return MALI_BRIDGE_WAIT_OK;
    return (wr == WAIT_TIMEOUT) ? MALI_BRIDGE_WAIT_BUSY : MALI_BRIDGE_WAIT_ERROR;
}

static void ReleaseWddmBo(const WddmBridgeState *st, WddmBoEntry *e)
{
    if (!e)
        return;
    if (e->locked) {
        D3DKMT_UNLOCK2 ul = {st->device, e->allocation};
        st->api.Unlock2(&ul);
    }
    if (e->gpu_va) {
        D3DKMT_FREEGPUVIRTUALADDRESS fva = {st->adapter, e->gpu_va, e->size};
        st->api.FreeGpuVirtualAddress(&fva);
    }
    if (e->allocation || e->resource) {
        D3DKMT_DESTROYALLOCATION2 da = {0};
        da.hDevice = st->device;
        da.hResource = e->resource;
        if (!e->resource) {
            da.phAllocationList = &e->allocation;
            da.AllocationCount = 1u;
        }
        st->api.DestroyAllocation2(&da);
    }
    free(e);
}

static bool SignalNodeFenceLocked(WddmBridgeState *st, UINT node, UINT64 *out_val)
{
    WddmFence *f = &st->fences[node];
    if (!f->object) {
        *out_val = 0ull;
        return true;
    }
    const UINT64 next = ++f->next_value;
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = {0};
    sig.ObjectCount = 1u;
    sig.ObjectHandleArray = &f->object;
    sig.BroadcastContextCount = 1u;
    sig.BroadcastContextArray = &st->contexts[node];
    sig.MonitoredFenceValueArray = &next;
    if (st->api.SignalFromGpu2(&sig) < 0) {
        --f->next_value;
        return false;
    }
    st->submitted_fence[node] = next;
    *out_val = next;
    return true;
}

static bool WddmInvalidateRangeLocked(const WddmBridgeState *st, const WddmBoEntry *e,
                                      uint64_t offset, uint64_t bytes);

static bool WddmFlushDirtyLocked(MaliGpuBridge *bridge, WddmBridgeState *st)
{
    if (!st->dirty_handle)
        return true;
    const D3DKMT_HANDLE h = st->dirty_handle;
    const UINT64 s = st->dirty_start;
    const UINT64 e_off = st->dirty_end;
    st->dirty_handle = 0u;
    st->dirty_start = 0ull;
    st->dirty_end = 0ull;
    const WddmBoEntry *bo = st->bos;
    while (bo && bo->allocation != h)
        bo = bo->next;
    bool ok = true;
    if (bo && e_off > s)
        ok = WddmInvalidateRangeLocked(st, bo, s, e_off - s);
    if (ok && bridge)
        bridge->stats.cache_syncs++;
    return ok;
}

static bool WddmFlushBatchLocked(MaliGpuBridge *bridge, WddmBridgeState *st)
{
    if (st->batch_count == 0u)
        return WddmFlushDirtyLocked(bridge, st);
    WddmFlushDirtyLocked(bridge, st);
    MemoryBarrier();
    MALI_WDDM_RENDER_PAIR_BATCH_CMD cmd = {0};
    cmd.Magic = MALI_WDDM_RENDER_PAIR_BATCH_MAGIC;
    cmd.Version = MALI_WDDM_RENDER_PAIR_BATCH_VERSION;
    cmd.Count = st->batch_count;
    memcpy(cmd.Pairs, st->batch_pairs, st->batch_count * sizeof(st->batch_pairs[0]));

    D3DKMT_SUBMITCOMMAND sub = {0};
    sub.Commands = cmd.Pairs[0].TilerAddress ? cmd.Pairs[0].TilerAddress : cmd.Pairs[0].FragmentAddress;
    sub.CommandLength = WDDM_JOB_HEADER_BYTES;
    sub.BroadcastContextCount = 1u;
    sub.BroadcastContext[0] = st->contexts[0];
    sub.pPrivateDriverData = &cmd;
    sub.PrivateDriverDataSize = sizeof(cmd);
    st->batch_count = 0u;
    if (st->api.SubmitCommand(&sub) < 0)
        return false;
    UINT64 fv = 0ull;
    if (!SignalNodeFenceLocked(st, 0u, &fv))
        return false;
    bridge->stats.batches_flushed++;
    bridge->stats.fences_signaled++;
    return true;
}

static void WddmDestroy(MaliGpuBridge *bridge)
{
    if (!bridge)
        return;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    if (st) {
        AcquireSRWLockExclusive(&st->lock);
        WddmFlushBatchLocked(bridge, st);
        WaitNodeFence(st, 0u, st->submitted_fence[0], 5000u);
        WaitNodeFence(st, 1u, st->submitted_fence[1], 5000u);
        while (st->bos) {
            WddmBoEntry *e = st->bos;
            st->bos = e->next;
            ReleaseWddmBo(st, e);
        }
        for (UINT i = 0; i < MALI_GPU_NODE_COUNT; ++i) {
            if (st->contexts[i]) {
                D3DKMT_DESTROYCONTEXT dc = {st->contexts[i]};
                st->api.DestroyContext(&dc);
            }
            if (st->fences[i].object) {
                D3DKMT_DESTROYSYNCHRONIZATIONOBJECT ds = {st->fences[i].object};
                st->api.DestroySync(&ds);
            }
        }
        if (st->paging.hPagingQueue) {
            D3DDDI_DESTROYPAGINGQUEUE dp = {st->paging.hPagingQueue};
            st->api.DestroyPagingQueue(&dp);
        }
        if (st->device) {
            D3DKMT_DESTROYDEVICE dd = {st->device};
            st->api.DestroyDevice(&dd);
        }
        if (st->adapter) {
            D3DKMT_CLOSEADAPTER ca = {st->adapter};
            st->api.CloseAdapter(&ca);
        }
        ReleaseSRWLockExclusive(&st->lock);
        free(st);
    }
    free(bridge);
}

static bool WddmGetProps(const MaliGpuBridge *bridge, MaliGpuProps *out_props)
{
    if (!bridge || !out_props)
        return false;
    *out_props = bridge->props;
    return true;
}

static bool WddmMapAndTrackBoLocked(MaliGpuBridge *bridge, WddmBridgeState *st,
                                    WddmBoEntry *e, uint32_t flags, uint32_t row_pitch,
                                    HANDLE shared_nt, MaliGpuBo *out_bo)
{
    /* Match silicon-proven mali_wddm_kmt.c order: MapGpuVirtualAddress -> MakeResident
     * -> Wait max(paging fences) -> Lock2 -> initial D3DKMTInvalidateCache. */
    D3DDDI_MAPGPUVIRTUALADDRESS map = {0};
    map.hPagingQueue = st->paging.hPagingQueue;
    map.hAllocation = e->allocation;
    map.SizeInPages = e->size / MALI_GPU_PAGE_SIZE;
    map.Protection.Write = 1u;
    map.Protection.Execute = (flags & MALI_BO_FLAG_EXECUTABLE) ? 1u : 0u;
    if (st->api.MapGpuVirtualAddress(&map) < 0 || !map.VirtualAddress)
        return false;
    e->gpu_va = map.VirtualAddress;

    D3DDDI_MAKERESIDENT mr = {0};
    mr.hPagingQueue = st->paging.hPagingQueue;
    mr.NumAllocations = 1u;
    mr.AllocationList = &e->allocation;
    if (st->api.MakeResident(&mr) < 0)
        return false;
    const UINT64 wait_pf = (map.PagingFenceValue > mr.PagingFenceValue)
                               ? map.PagingFenceValue : mr.PagingFenceValue;
    if (!WaitPagingFence(st, wait_pf))
        return false;

    D3DKMT_LOCK2 lk = {0};
    lk.hDevice = st->device;
    lk.hAllocation = e->allocation;
    if (st->api.Lock2(&lk) < 0 || !lk.pData)
        return false;
    e->cpu_va = lk.pData;
    e->locked = TRUE;

    /* Clean & invalidate freshly zeroed pages once so non-coherent ARM64 Mali DMA
     * never observes stale dirty CPU cache lines (matches mali_wddm_kmt.c:496). */
    if (st->api.InvalidateCache) {
        D3DKMT_INVALIDATECACHE ic = {0};
        ic.hDevice = st->device;
        ic.hAllocation = e->allocation;
        ic.Offset = 0u;
        ic.Length = (SIZE_T)e->size;
        if (st->api.InvalidateCache(&ic) < 0)
            return false;
    }

    e->next = st->bos;
    st->bos = e;
    bridge->stats.bos_allocated++;
    bridge->stats.bytes_live += e->size;
    if (bridge->stats.bytes_live > bridge->stats.bytes_peak)
        bridge->stats.bytes_peak = bridge->stats.bytes_live;

    memset(out_bo, 0, sizeof(*out_bo));
    out_bo->handle = e->allocation;
    out_bo->resource_handle = e->resource;
    out_bo->flags = flags;
    out_bo->row_pitch = row_pitch;
    out_bo->size = e->size;
    out_bo->gpu_va = e->gpu_va;
    out_bo->cpu_va = e->cpu_va;
    out_bo->shared_nt_handle = shared_nt;
    return true;
}

static bool WddmAllocBo(MaliGpuBridge *bridge, uint64_t bytes, uint32_t flags, MaliGpuBo *out_bo)
{
    if (!bridge || !out_bo || !bytes)
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    const UINT64 rounded = (bytes + MALI_GPU_PAGE_SIZE - 1ull) & ~(MALI_GPU_PAGE_SIZE - 1ull);

    MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA priv = {0};
    priv.Size = sizeof(priv);
    priv.SegmentId = (flags & MALI_BO_FLAG_SCANOUT) ? MALI_WDDM_SCANOUT_SEGMENT : MALI_WDDM_APERTURE_SEGMENT;
    priv.Flags = MTK_ALLOC_FLAG_CPU_VISIBLE |
                 ((flags & MALI_BO_FLAG_EXECUTABLE) ? MTK_ALLOC_FLAG_EXECUTABLE : 0u);
    priv.Alignment = (UINT32)MALI_GPU_PAGE_SIZE;
    priv.AllocationSize = rounded;

    D3DDDI_ALLOCATIONINFO2 info = {0};
    info.pPrivateDriverData = &priv;
    info.PrivateDriverDataSize = sizeof(priv);

    D3DKMT_CREATEALLOCATION ca = {0};
    ca.hDevice = st->device;
    ca.NumAllocations = 1u;
    ca.pAllocationInfo2 = &info;

    WddmBoEntry *e = (WddmBoEntry *)calloc(1, sizeof(*e));
    if (!e)
        return false;

    AcquireSRWLockExclusive(&st->lock);
    bool ok = (st->api.CreateAllocation(&ca) >= 0 && info.hAllocation != 0u);
    if (ok) {
        e->allocation = info.hAllocation;
        e->size = rounded;
        ok = WddmMapAndTrackBoLocked(bridge, st, e, flags, 0u, NULL, out_bo);
    }
    if (!ok)
        ReleaseWddmBo(st, e);
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool WddmAllocSharedSurface(MaliGpuBridge *bridge, uint32_t width, uint32_t height,
                                   uint32_t dxgi_format, MaliGpuBo *out_bo)
{
    if (!bridge || !out_bo || !MaliDxgiIsWddmSharedSurfaceFormat(dxgi_format))
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    if (!st->api.ShareObjects)
        return false;

    MALI_WDDM_BGRA_ALLOCATION desc = {0};
    if (!MaliWddmDescribeBgra(width, height, &desc))
        return false;
    desc.Reserved = (dxgi_format == 87u) ? 0u : dxgi_format;

    D3DDDI_ALLOCATIONINFO2 info = {0};
    info.pPrivateDriverData = &desc;
    info.PrivateDriverDataSize = sizeof(desc);

    D3DKMT_CREATEALLOCATION ca = {0};
    ca.hDevice = st->device;
    ca.NumAllocations = 1u;
    ca.pAllocationInfo2 = &info;
    ca.Flags.CreateResource = 1u;
    ca.Flags.CreateShared = 1u;
    ca.Flags.NtSecuritySharing = 1u;

    WddmBoEntry *e = (WddmBoEntry *)calloc(1, sizeof(*e));
    if (!e)
        return false;

    AcquireSRWLockExclusive(&st->lock);
    HANDLE nt = NULL;
    OBJECT_ATTRIBUTES attr = {0};
    attr.Length = sizeof(attr);
    bool ok = (st->api.CreateAllocation(&ca) >= 0 && info.hAllocation && ca.hResource);
    if (ok) {
        e->allocation = info.hAllocation;
        e->resource = ca.hResource;
        e->size = desc.Base.AllocationSize;
        ok = (st->api.ShareObjects(1u, &e->resource, &attr, GENERIC_ALL, &nt) >= 0 && nt != NULL);
    }
    if (ok) {
        ok = WddmMapAndTrackBoLocked(bridge, st, e, MALI_BO_FLAG_CPU_VISIBLE | MALI_BO_FLAG_SHARED_BGRA,
                                     desc.RowPitch, nt, out_bo);
    }
    if (!ok) {
        if (nt)
            CloseHandle(nt);
        ReleaseWddmBo(st, e);
    }
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool WddmOpenSharedSurface(MaliGpuBridge *bridge, HANDLE nt_handle,
                                  uint32_t width, uint32_t height, uint32_t dxgi_format,
                                  MaliGpuBo *out_bo)
{
    if (!bridge || !nt_handle || !out_bo || !MaliDxgiIsWddmSharedSurfaceFormat(dxgi_format))
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    if (!st->api.QueryResourceFromNt || !st->api.OpenResourceFromNt)
        return false;

    MALI_WDDM_BGRA_ALLOCATION expected = {0};
    if (!MaliWddmDescribeBgra(width, height, &expected))
        return false;

    D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE q = {0};
    q.hDevice = st->device;
    q.hNtHandle = nt_handle;
    if (st->api.QueryResourceFromNt(&q) < 0 || q.NumAllocations != 1u ||
        q.TotalPrivateDriverDataSize != sizeof(MALI_WDDM_BGRA_ALLOCATION)) {
        return false;
    }

    D3DDDI_OPENALLOCATIONINFO2 info = {0};
    MALI_WDDM_BGRA_ALLOCATION actual = {0};
    D3DKMT_OPENRESOURCEFROMNTHANDLE op = {0};
    op.hDevice = st->device;
    op.hNtHandle = nt_handle;
    op.NumAllocations = 1u;
    op.pOpenAllocationInfo2 = &info;
    op.pTotalPrivateDriverDataBuffer = &actual;
    op.TotalPrivateDriverDataBufferSize = sizeof(actual);

    WddmBoEntry *e = (WddmBoEntry *)calloc(1, sizeof(*e));
    if (!e)
        return false;

    AcquireSRWLockExclusive(&st->lock);
    bool ok = (st->api.OpenResourceFromNt(&op) >= 0 && op.hResource && info.hAllocation);
    if (ok) {
        e->resource = op.hResource;
        e->allocation = info.hAllocation;
        e->size = expected.Base.AllocationSize;
        ok = WddmMapAndTrackBoLocked(bridge, st, e, MALI_BO_FLAG_CPU_VISIBLE | MALI_BO_FLAG_SHARED_BGRA,
                                     expected.RowPitch, NULL, out_bo);
    }
    if (!ok)
        ReleaseWddmBo(st, e);
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool WddmInvalidateRangeLocked(const WddmBridgeState *st, const WddmBoEntry *e,
                                      uint64_t offset, uint64_t bytes)
{
    if (!st || !e)
        return false;
    MemoryBarrier();
    if (!st->api.InvalidateCache || offset >= e->size)
        return true;
    const uint64_t max_len = e->size - offset;
    const uint64_t raw_len = (bytes == 0ull || bytes > max_len) ? max_len : bytes;
    const uint64_t start_pg = offset & ~(MALI_GPU_PAGE_SIZE - 1ull);
    const uint64_t end_raw = offset + raw_len;
    const uint64_t end_pg = (end_raw + MALI_GPU_PAGE_SIZE - 1ull) & ~(MALI_GPU_PAGE_SIZE - 1ull);
    const uint64_t clamped_end = (end_pg > e->size) ? e->size : end_pg;
    if (clamped_end <= start_pg)
        return true;
    D3DKMT_INVALIDATECACHE ic = {0};
    ic.hDevice = st->device;
    ic.hAllocation = e->allocation;
    ic.Offset = (SIZE_T)start_pg;
    ic.Length = (SIZE_T)(clamped_end - start_pg);
    return st->api.InvalidateCache(&ic) >= 0;
}

static bool WddmFreeBo(MaliGpuBridge *bridge, MaliGpuBo *bo)
{
    if (!bridge || !bo || !bo->handle)
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    /* Never unmap GPU VA while any submitted job could still reference this BO
     * (prevents 0xC01E0200 TRANSLATION_FAULT_3 under rapid alloc/free churn). */
    if (st->batch_count > 0u)
        WddmFlushBatchLocked(bridge, st);
    const UINT64 f0 = st->submitted_fence[0];
    const UINT64 f1 = st->submitted_fence[1];
    const bool busy = (f0 && st->fences[0].completed && *st->fences[0].completed < f0) ||
                      (f1 && st->fences[1].completed && *st->fences[1].completed < f1);
    if (busy) {
        ReleaseSRWLockExclusive(&st->lock);
        WaitNodeFence(st, 0u, f0, 5000u);
        WaitNodeFence(st, 1u, f1, 5000u);
        AcquireSRWLockExclusive(&st->lock);
    }
    WddmBoEntry **pp = &st->bos;
    while (*pp && (*pp)->allocation != bo->handle)
        pp = &(*pp)->next;
    WddmBoEntry *e = *pp;
    if (!e) {
        ReleaseSRWLockExclusive(&st->lock);
        return false;
    }
    if (st->dirty_handle == bo->handle) {
        st->dirty_handle = 0u;
        st->dirty_start = 0ull;
        st->dirty_end = 0ull;
    }
    *pp = e->next;
    bridge->stats.bos_freed++;
    if (bridge->stats.bytes_live >= e->size)
        bridge->stats.bytes_live -= e->size;
    ReleaseWddmBo(st, e);
    ReleaseSRWLockExclusive(&st->lock);
    if (bo->shared_nt_handle)
        CloseHandle(bo->shared_nt_handle);
    memset(bo, 0, sizeof(*bo));
    return true;
}

static bool WddmMarkDirty(MaliGpuBridge *bridge, uint32_t handle, uint64_t offset, uint64_t bytes)
{
    if (!bridge)
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    bool ok = true;
    AcquireSRWLockExclusive(&st->lock);
    if (!handle) {
        ok = WddmFlushDirtyLocked(bridge, st);
        MemoryBarrier();
    } else if (st->dirty_handle == handle) {
        if (offset < st->dirty_start)
            st->dirty_start = offset;
        if (offset + bytes > st->dirty_end)
            st->dirty_end = offset + bytes;
    } else {
        if (st->dirty_handle)
            ok = WddmFlushDirtyLocked(bridge, st);
        st->dirty_handle = handle;
        st->dirty_start  = offset;
        st->dirty_end    = offset + bytes;
    }
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool WddmSyncCpuRead(MaliGpuBridge *bridge, uint32_t handle, uint64_t offset, uint64_t bytes)
{
    if (!bridge)
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    WddmFlushBatchLocked(bridge, st);
    const UINT64 f0 = st->submitted_fence[0];
    const UINT64 f1 = st->submitted_fence[1];
    ReleaseSRWLockExclusive(&st->lock);
    bool ok = WaitNodeFence(st, 0u, f0, 5000u) == MALI_BRIDGE_WAIT_OK &&
              WaitNodeFence(st, 1u, f1, 5000u) == MALI_BRIDGE_WAIT_OK;
    if (ok && handle) {
        AcquireSRWLockShared(&st->lock);
        const WddmBoEntry *e = st->bos;
        while (e && e->allocation != handle)
            e = e->next;
        if (e)
            ok = WddmInvalidateRangeLocked(st, e, offset, bytes);
        ReleaseSRWLockShared(&st->lock);
    }
    if (ok)
        bridge->stats.cache_syncs++;
    return ok;
}

static bool WddmSubmitNode(MaliGpuBridge *bridge, uint32_t node, uint64_t jc_va,
                           const uint32_t *bo_handles, uint32_t bo_count,
                           MaliGpuFence *out_fence)
{
    (void)bo_handles;
    (void)bo_count;
    if (!bridge || node >= MALI_GPU_NODE_COUNT || !jc_va)
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    if (st->batch_count > 0u)
        WddmFlushBatchLocked(bridge, st);
    else
        WddmFlushDirtyLocked(bridge, st);

    MemoryBarrier();
    D3DKMT_SUBMITCOMMAND sub = {0};
    sub.Commands = jc_va;
    sub.CommandLength = WDDM_JOB_HEADER_BYTES;
    sub.BroadcastContextCount = 1u;
    sub.BroadcastContext[0] = st->contexts[node];
    bool ok = (st->api.SubmitCommand(&sub) >= 0);
    UINT64 fv = 0ull;
    if (ok)
        ok = SignalNodeFenceLocked(st, node, &fv);
    if (ok) {
        bridge->stats.jobs_submitted++;
        bridge->stats.fences_signaled++;
        if (out_fence) {
            out_fence->node_value[0] = (node == 0u) ? fv : 0ull;
            out_fence->node_value[1] = (node == 1u) ? fv : 0ull;
        }
    }
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool WddmSubmitRenderPair(MaliGpuBridge *bridge, uint64_t tiler_jc_va, uint64_t fragment_jc_va,
                                 const uint32_t *bo_handles, uint32_t bo_count,
                                 MaliGpuFence *out_fence)
{
    (void)bo_handles;
    (void)bo_count;
    if (!bridge || (!tiler_jc_va && !fragment_jc_va))
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    MemoryBarrier();

    bool ok = false;
    UINT64 fv = 0ull;
    if (tiler_jc_va && fragment_jc_va && st->supports_batch_pair) {
        /* Auto-batch up to 16 RenderPairs into one 'MLPB' KMD ISR-chained submit! */
        st->batch_pairs[st->batch_count].TilerAddress = tiler_jc_va;
        st->batch_pairs[st->batch_count].FragmentAddress = fragment_jc_va;
        st->batch_count++;
        if (st->batch_count >= MALI_GPU_MAX_BATCH_PAIRS) {
            ok = WddmFlushBatchLocked(bridge, st);
            fv = st->submitted_fence[0];
        } else {
            ok = true;
            fv = st->submitted_fence[0] + 1ull;
        }
        if (ok) {
            bridge->stats.jobs_submitted++;
            bridge->stats.render_pairs_submitted++;
            if (out_fence) {
                out_fence->node_value[0] = fv;
                out_fence->node_value[1] = 0ull;
            }
        }
        ReleaseSRWLockExclusive(&st->lock);
        return ok;
    } else if (tiler_jc_va && fragment_jc_va && st->supports_atomic_pair) {
        WddmFlushDirtyLocked(bridge, st);
        MALI_WDDM_RENDER_PAIR_CMD pair = {
            MALI_WDDM_RENDER_PAIR_CMD_MAGIC,
            MALI_WDDM_RENDER_PAIR_CMD_VERSION,
            fragment_jc_va
        };
        D3DKMT_SUBMITCOMMAND sub = {0};
        sub.Commands = tiler_jc_va;
        sub.CommandLength = WDDM_JOB_HEADER_BYTES;
        sub.BroadcastContextCount = 1u;
        sub.BroadcastContext[0] = st->contexts[0];
        sub.pPrivateDriverData = &pair;
        sub.PrivateDriverDataSize = sizeof(pair);
        ok = (st->api.SubmitCommand(&sub) >= 0) && SignalNodeFenceLocked(st, 0u, &fv);
    } else if (tiler_jc_va && fragment_jc_va) {
        WddmFlushDirtyLocked(bridge, st);
        /* Fallback when KMD lacks 'MLPC' ISR chaining: submit Tiler on JS1, then Fragment on JS0. */
        D3DKMT_SUBMITCOMMAND sub1 = {0};
        sub1.Commands = tiler_jc_va;
        sub1.CommandLength = WDDM_JOB_HEADER_BYTES;
        sub1.BroadcastContextCount = 1u;
        sub1.BroadcastContext[0] = st->contexts[1];
        UINT64 fv1 = 0ull;
        ok = (st->api.SubmitCommand(&sub1) >= 0) && SignalNodeFenceLocked(st, 1u, &fv1);
        if (ok) {
            D3DKMT_SUBMITCOMMAND sub0 = {0};
            sub0.Commands = fragment_jc_va;
            sub0.CommandLength = WDDM_JOB_HEADER_BYTES;
            sub0.BroadcastContextCount = 1u;
            sub0.BroadcastContext[0] = st->contexts[0];
            ok = (st->api.SubmitCommand(&sub0) >= 0) && SignalNodeFenceLocked(st, 0u, &fv);
        }
    } else if (fragment_jc_va && !tiler_jc_va) {
        WddmFlushDirtyLocked(bridge, st);
        D3DKMT_SUBMITCOMMAND sub = {0};
        sub.Commands = fragment_jc_va;
        sub.CommandLength = WDDM_JOB_HEADER_BYTES;
        sub.BroadcastContextCount = 1u;
        sub.BroadcastContext[0] = st->contexts[0];
        ok = (st->api.SubmitCommand(&sub) >= 0) && SignalNodeFenceLocked(st, 0u, &fv);
    } else if (tiler_jc_va && !fragment_jc_va) {
        WddmFlushDirtyLocked(bridge, st);
        D3DKMT_SUBMITCOMMAND sub = {0};
        sub.Commands = tiler_jc_va;
        sub.CommandLength = WDDM_JOB_HEADER_BYTES;
        sub.BroadcastContextCount = 1u;
        sub.BroadcastContext[0] = st->contexts[1];
        ok = (st->api.SubmitCommand(&sub) >= 0) && SignalNodeFenceLocked(st, 1u, &fv);
    }
    if (ok) {
        bridge->stats.jobs_submitted++;
        bridge->stats.render_pairs_submitted++;
        bridge->stats.fences_signaled++;
        if (out_fence) {
            out_fence->node_value[0] = fragment_jc_va ? fv : 0ull;
            out_fence->node_value[1] = (!fragment_jc_va && tiler_jc_va) ? fv : 0ull;
        }
    }
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool WddmSubmitRenderBatch(MaliGpuBridge *bridge, const MaliGpuRenderPair *pairs,
                                  uint32_t pair_count, MaliGpuFence *out_fence)
{
    if (!bridge || !pairs || !pair_count || pair_count > MALI_GPU_MAX_BATCH_PAIRS)
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    if (!st->supports_batch_pair) {
        for (uint32_t i = 0; i < pair_count; ++i) {
            if (!WddmSubmitRenderPair(bridge, pairs[i].tiler_jc_va, pairs[i].fragment_jc_va,
                                      NULL, 0u, (i + 1u == pair_count) ? out_fence : NULL)) {
                return false;
            }
        }
        return true;
    }

    AcquireSRWLockExclusive(&st->lock);
    if (st->batch_count > 0u && !WddmFlushBatchLocked(bridge, st)) {
        ReleaseSRWLockExclusive(&st->lock);
        return false;
    }
    for (uint32_t i = 0; i < pair_count; ++i) {
        st->batch_pairs[i].TilerAddress = pairs[i].tiler_jc_va;
        st->batch_pairs[i].FragmentAddress = pairs[i].fragment_jc_va;
    }
    st->batch_count = pair_count;
    const bool ok = WddmFlushBatchLocked(bridge, st);
    if (ok) {
        bridge->stats.jobs_submitted += pair_count;
        bridge->stats.render_pairs_submitted += pair_count;
        if (out_fence) {
            out_fence->node_value[0] = st->submitted_fence[0];
            out_fence->node_value[1] = 0ull;
        }
    }
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool WddmFlushBatch(MaliGpuBridge *bridge)
{
    if (!bridge)
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    const bool ok = WddmFlushBatchLocked(bridge, st);
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static bool WddmIsFenceSignaled(const MaliGpuBridge *bridge, const MaliGpuFence *fence)
{
    if (!bridge || !fence)
        return true;
    const WddmBridgeState *st = (const WddmBridgeState *)bridge->priv;
    const bool s0 = !fence->node_value[0] || !st->fences[0].completed ||
                    (*st->fences[0].completed >= fence->node_value[0]);
    const bool s1 = !fence->node_value[1] || !st->fences[1].completed ||
                    (*st->fences[1].completed >= fence->node_value[1]);
    return s0 && s1;
}

static MaliBridgeWaitResult WddmWaitFence(MaliGpuBridge *bridge, const MaliGpuFence *fence,
                                          uint32_t timeout_ms)
{
    if (!bridge || !fence)
        return MALI_BRIDGE_WAIT_OK;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    if (st->batch_count > 0u && fence->node_value[0] > st->submitted_fence[0])
        WddmFlushBatchLocked(bridge, st);
    ReleaseSRWLockExclusive(&st->lock);
    bridge->stats.fences_waited++;
    MaliBridgeWaitResult r0 = WaitNodeFence(st, 0u, fence->node_value[0], timeout_ms);
    if (r0 != MALI_BRIDGE_WAIT_OK)
        return r0;
    return WaitNodeFence(st, 1u, fence->node_value[1], timeout_ms);
}

static MaliBridgeWaitResult WddmDrain(MaliGpuBridge *bridge, uint32_t timeout_ms)
{
    if (!bridge)
        return MALI_BRIDGE_WAIT_ERROR;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    WddmFlushBatchLocked(bridge, st);
    const MaliGpuFence f = { { st->submitted_fence[0], st->submitted_fence[1] } };
    ReleaseSRWLockExclusive(&st->lock);
    return WddmWaitFence(bridge, &f, timeout_ms);
}

static uint32_t WddmBridgeExternalSync(MaliGpuBridge *bridge, uint32_t external_sync_handle)
{
    if (!bridge || !external_sync_handle)
        return 0u;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    if (!st->api.ShareObjects || !st->api.OpenSyncFromNt2)
        return 0u;
    HANDLE nt = NULL;
    OBJECT_ATTRIBUTES attr = {0};
    attr.Length = sizeof(attr);
    D3DKMT_HANDLE src = external_sync_handle;
    if (st->api.ShareObjects(1u, &src, &attr, GENERIC_ALL, &nt) < 0 || !nt)
        return 0u;
    D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 op = {0};
    op.hNtHandle = nt;
    op.hDevice = st->device;
    const NTSTATUS status = st->api.OpenSyncFromNt2(&op);
    CloseHandle(nt);
    return (status >= 0) ? op.hSyncObject : 0u;
}

static bool WddmSignalExternalSync(MaliGpuBridge *bridge, uint32_t bridged_sync, uint64_t value)
{
    if (!bridge || !bridged_sync)
        return false;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    AcquireSRWLockExclusive(&st->lock);
    WddmFlushBatchLocked(bridge, st);
    D3DKMT_HANDLE obj = bridged_sync;
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = {0};
    sig.ObjectCount = 1u;
    sig.ObjectHandleArray = &obj;
    sig.BroadcastContextCount = 1u;
    sig.BroadcastContextArray = &st->contexts[0];
    sig.MonitoredFenceValueArray = &value;
    const bool ok = (st->api.SignalFromGpu2(&sig) >= 0);
    if (ok)
        bridge->stats.external_syncs_signaled++;
    ReleaseSRWLockExclusive(&st->lock);
    return ok;
}

static void WddmDestroyExternalSync(MaliGpuBridge *bridge, uint32_t bridged_sync)
{
    if (!bridge || !bridged_sync)
        return;
    WddmBridgeState *st = (WddmBridgeState *)bridge->priv;
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT ds = {bridged_sync};
    st->api.DestroySync(&ds);
}

static uint64_t WddmQueryTimestamp(const MaliGpuBridge *bridge)
{
    (void)bridge;
    LARGE_INTEGER qpc = {0}, freq = {0};
    QueryPerformanceCounter(&qpc);
    QueryPerformanceFrequency(&freq);
    if (freq.QuadPart <= 0)
        return 0ull;
    return (uint64_t)((qpc.QuadPart * (LONGLONG)MALI_GPU_TIMESTAMP_HZ) / freq.QuadPart);
}

static const MaliGpuBridgeOps g_wddm_ops = {
    .name                  = "Mali-G57-WDDM-KMT",
    .destroy               = WddmDestroy,
    .get_props             = WddmGetProps,
    .alloc_bo              = WddmAllocBo,
    .alloc_shared_surface  = WddmAllocSharedSurface,
    .open_shared_surface   = WddmOpenSharedSurface,
    .free_bo               = WddmFreeBo,
    .mark_dirty            = WddmMarkDirty,
    .sync_cpu_read         = WddmSyncCpuRead,
    .submit_node           = WddmSubmitNode,
    .submit_render_pair    = WddmSubmitRenderPair,
    .submit_render_batch   = WddmSubmitRenderBatch,
    .flush_batch           = WddmFlushBatch,
    .is_fence_signaled     = WddmIsFenceSignaled,
    .wait_fence            = WddmWaitFence,
    .drain                 = WddmDrain,
    .bridge_external_sync  = WddmBridgeExternalSync,
    .signal_external_sync  = WddmSignalExternalSync,
    .destroy_external_sync = WddmDestroyExternalSync,
    .query_gpu_timestamp   = WddmQueryTimestamp,
};

MaliGpuBridge *MaliGpuBridgeCreateWddmKmt(void)
{
    MaliGpuBridge *bridge = (MaliGpuBridge *)calloc(1, sizeof(*bridge));
    if (!bridge)
        return NULL;
    WddmBridgeState *st = (WddmBridgeState *)calloc(1, sizeof(*st));
    if (!st) {
        free(bridge);
        return NULL;
    }
    InitializeSRWLock(&st->lock);
    QueryPerformanceFrequency(&st->qpc_freq);
    if (st->qpc_freq.QuadPart > 0)
        st->spin_ticks = st->qpc_freq.QuadPart / 2000; /* 0.5 ms adaptive spin */

    bridge->kind = MALI_BRIDGE_BACKEND_WDDM_KMT;
    bridge->ops = &g_wddm_ops;
    bridge->priv = st;

    if (!LoadWddmKmtApi(&st->api)) {
        WddmDestroy(bridge);
        return NULL;
    }

    D3DKMT_ADAPTERINFO adapters[16] = {0};
    D3DKMT_ENUMADAPTERS2 list = {16u, adapters};
    if (st->api.EnumAdapters2(&list) < 0 || list.NumAdapters > 16u) {
        WddmDestroy(bridge);
        return NULL;
    }

    for (UINT i = 0; i < list.NumAdapters; ++i) {
        D3DKMT_CLOSEADAPTER ca = {adapters[i].hAdapter};
        if (!st->adapter && ProbeMaliAdapter(&st->api, adapters[i].hAdapter, &st->features)) {
            st->adapter = adapters[i].hAdapter;
            st->luid = adapters[i].AdapterLuid;
        } else {
            st->api.CloseAdapter(&ca);
        }
    }
    if (!st->adapter) {
        WddmDestroy(bridge);
        return NULL;
    }

    D3DKMT_CREATEDEVICE cd = {0};
    cd.hAdapter = st->adapter;
    if (st->api.CreateDevice(&cd) < 0) {
        WddmDestroy(bridge);
        return NULL;
    }
    st->device = cd.hDevice;

    st->paging.hDevice = st->device;
    if (st->api.CreatePagingQueue(&st->paging) < 0) {
        WddmDestroy(bridge);
        return NULL;
    }

    for (UINT i = 0; i < MALI_GPU_NODE_COUNT; ++i) {
        D3DKMT_CREATECONTEXTVIRTUAL cv = {0};
        cv.hDevice = st->device;
        cv.NodeOrdinal = i;
        cv.EngineAffinity = 1u;
        cv.ClientHint = D3DKMT_CLIENTHINT_VULKAN;
        if (st->api.CreateContextVirtual(&cv) < 0) {
            WddmDestroy(bridge);
            return NULL;
        }
        st->contexts[i] = cv.hContext;

        D3DKMT_CREATESYNCHRONIZATIONOBJECT2 cs = {0};
        cs.hDevice = st->device;
        cs.Info.Type = D3DDDI_MONITORED_FENCE;
        cs.Info.Flags.NoGPUAccess = 1u;
        cs.Info.Flags.NoSignalMaxValueOnTdr = 1u;
        if (st->api.CreateSync2(&cs) >= 0) {
            st->fences[i].object = cs.hSyncObject;
            st->fences[i].completed = cs.Info.MonitoredFence.FenceValueCPUVirtualAddress;
        }
    }

    MALI_WDDM_RENDER_PAIR_CAP cap = {
        MALI_WDDM_RENDER_PAIR_CAP_MAGIC,
        MALI_WDDM_RENDER_PAIR_CAP_VERSION,
        0u, 0u
    };
    D3DKMT_ESCAPE capEsc = {0};
    capEsc.hAdapter = st->adapter;
    capEsc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    capEsc.pPrivateDriverData = &cap;
    capEsc.PrivateDriverDataSize = sizeof(cap);
    if (st->api.Escape(&capEsc) >= 0) {
        st->supports_atomic_pair = (cap.Flags & MALI_WDDM_RENDER_PAIR_CAP_ISR_CHAIN) != 0u;
        st->supports_batch_pair = (cap.Flags & MALI_WDDM_RENDER_PAIR_CAP_BATCH) != 0u;
    }

    /* Populate normalized MaliGpuProps from real GPU_CONTROL feature registers. */
    MaliGpuProps *p = &bridge->props;
    p->gpu_id             = LookupFeatureReg(&st->features, 0x000u);
    p->arch_major         = (p->gpu_id >> 28) & 0xFu;
    p->arch_minor         = (p->gpu_id >> 24) & 0xFu;
    p->l2_features        = LookupFeatureReg(&st->features, 0x004u);
    p->core_features      = LookupFeatureReg(&st->features, 0x008u);
    p->tiler_features     = LookupFeatureReg(&st->features, 0x00Cu);
    p->mem_features       = LookupFeatureReg(&st->features, 0x010u);
    p->mmu_features       = LookupFeatureReg(&st->features, 0x014u);
    p->max_threads        = LookupFeatureReg(&st->features, 0x0A0u);
    p->max_workgroup_size = LookupFeatureReg(&st->features, 0x0A4u);
    p->max_barrier_size   = LookupFeatureReg(&st->features, 0x0A8u);
    p->thread_features    = LookupFeatureReg(&st->features, 0x0ACu);
    p->texture_features[0]= LookupFeatureReg(&st->features, 0x0B0u);
    p->texture_features[1]= LookupFeatureReg(&st->features, 0x0B4u);
    p->texture_features[2]= LookupFeatureReg(&st->features, 0x0B8u);
    p->texture_features[3]= LookupFeatureReg(&st->features, 0x0BCu);
    p->shader_present     = (uint64_t)LookupFeatureReg(&st->features, 0x100u) |
                            ((uint64_t)LookupFeatureReg(&st->features, 0x104u) << 32);
    p->l2_present         = (uint64_t)LookupFeatureReg(&st->features, 0x120u) |
                            ((uint64_t)LookupFeatureReg(&st->features, 0x124u) << 32);
    p->coherency_features = LookupFeatureReg(&st->features, 0x300u);
    p->thread_tls_alloc   = LookupFeatureReg(&st->features, 0x310u);
    p->timestamp_hz       = MALI_GPU_TIMESTAMP_HZ;
    p->gpu_va_bits        = MALI_GPU_VA_BITS;
    p->supports_atomic_pair = st->supports_atomic_pair ? 1u : 0u;
    p->supports_batch_pair  = st->supports_batch_pair ? 1u : 0u;
    p->supports_async_submit = (st->supports_atomic_pair && st->fences[0].object) ? 1u : 0u;
    p->adapter_luid       = st->luid;
    return bridge;
}

MaliGpuBridge *MaliGpuBridgeCreate(MaliBridgeBackendKind preferred_kind)
{
    MaliBridgeBackendKind kind = preferred_kind;
    if (kind == MALI_BRIDGE_BACKEND_AUTO) {
        kind = MaliGpuBridgeGetDefaultBackend();
        if (kind == MALI_BRIDGE_BACKEND_AUTO) {
            char env[32] = {0};
            if (GetEnvironmentVariableA("MALI_EXP_BACKEND", env, sizeof(env)) > 0) {
                if (_stricmp(env, "mock") == 0)
                    kind = MALI_BRIDGE_BACKEND_MOCK;
                else if (_stricmp(env, "panvk") == 0)
                    kind = MALI_BRIDGE_BACKEND_PANVK;
                else if (_stricmp(env, "wddm") == 0)
                    kind = MALI_BRIDGE_BACKEND_WDDM_KMT;
            }
        }
    }

    if (kind == MALI_BRIDGE_BACKEND_MOCK)
        return MaliGpuBridgeCreateMock();
    if (kind == MALI_BRIDGE_BACKEND_PANVK) {
        MaliGpuBridge *vk = MaliGpuBridgeCreatePanvk();
        if (vk)
            return vk;
    }
    if (kind == MALI_BRIDGE_BACKEND_WDDM_KMT)
        return MaliGpuBridgeCreateWddmKmt();

    /* AUTO order: WDDM KMT directly (fastest, mirrors PanVK transport) -> PanVK probe. */
    MaliGpuBridge *b = MaliGpuBridgeCreateWddmKmt();
    if (b) {
        uint32_t vk_api = 0u;
        char name[128] = {0};
        if (MaliPanvkProbeRuntime(&vk_api, name, sizeof(name))) {
            b->props.panvk_available = 1u;
            b->props.panvk_api_version = vk_api;
        }
        return b;
    }
    return NULL;
}

void MaliGpuBridgeDestroy(MaliGpuBridge *bridge)
{
    if (bridge && bridge->ops && bridge->ops->destroy)
        bridge->ops->destroy(bridge);
}
