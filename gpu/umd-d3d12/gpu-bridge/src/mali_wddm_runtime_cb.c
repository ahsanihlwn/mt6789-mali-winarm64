/* SPDX-License-Identifier: MIT */
/*
 * mali_wddm_runtime_cb.c - WDDM 2.9 runtime callback bridge (AllocateCb,
 * PagingQueue/MapGpuVirtualAddress/MakeResident, OpenResource, Lock2/Unlock2,
 * and zero-CPU-stall async monitored fence ordering for DXGI/D3D9 Present).
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef WIN32_NO_STATUS
#define WIN32_NO_STATUS
#endif
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <winternl.h>
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
#define _PHYSICAL_ADDRESS_DEFINED
#include <d3d9types.h>
#include <d3d9caps.h>
#include <d3dumddi.h>
#include <string.h>

#include "mali_wddm_runtime_cb.h"
#include "mali_dxgi_formats.h"
#include "../../../wddm/include/mali_wddm_allocation.h"

bool MaliWddmRuntimeQueryScanout(HANDLE hRTAdapter,
                                 const D3DDDI_ADAPTERCALLBACKS *pAdapterCallbacks,
                                 MaliWddmScanoutInfo *out_info)
{
    if (!out_info)
        return false;
    memset(out_info, 0, sizeof(*out_info));
    if (!hRTAdapter || !pAdapterCallbacks || !pAdapterCallbacks->pfnQueryAdapterInfoCb)
        return false;

    MALI_WDDM_UMD_PRIVATE_INFO priv;
    memset(&priv, 0, sizeof(priv));
    D3DDDICB_QUERYADAPTERINFO query;
    memset(&query, 0, sizeof(query));
    query.pPrivateDriverData = &priv;
    query.PrivateDriverDataSize = sizeof(priv);

    if (FAILED(pAdapterCallbacks->pfnQueryAdapterInfoCb(hRTAdapter, &query)))
        return false;
    if (priv.Size != sizeof(priv) || priv.ScanoutMagic != MALI_WDDM_SCANOUT_INFO_MAGIC ||
        priv.Width == 0u || priv.Height == 0u)
        return false;

    out_info->valid       = true;
    out_info->width       = priv.Width;
    out_info->height      = priv.Height;
    out_info->pitch       = priv.Pitch;
    out_info->refresh_num = priv.RefreshNumerator;
    out_info->refresh_den = priv.RefreshDenominator;
    return true;
}

void MaliWddmRuntimeInit(MaliWddmRuntimeCtx *ctx,
                         MaliGpuBridge *bridge,
                         HANDLE hRTDevice,
                         const D3DDDI_DEVICECALLBACKS *pKTCallbacks,
                         const MaliWddmScanoutInfo *scanout)
{
    if (!ctx)
        return;
    memset(ctx, 0, sizeof(*ctx));
    InitializeSRWLock(&ctx->lock);
    ctx->bridge    = bridge;
    ctx->rt_device = hRTDevice;
    if (pKTCallbacks)
        ctx->kt = *pKTCallbacks;
    if (scanout)
        ctx->scanout = *scanout;

    ctx->has_alloc_cb = (hRTDevice != NULL &&
                         ctx->kt.pfnAllocateCb != NULL &&
                         ctx->kt.pfnDeallocateCb != NULL);
    ctx->has_paging_cb = (hRTDevice != NULL &&
                          ctx->kt.pfnCreatePagingQueueCb != NULL &&
                          ctx->kt.pfnDestroyPagingQueueCb != NULL &&
                          ctx->kt.pfnMapGpuVirtualAddressCb != NULL &&
                          ctx->kt.pfnFreeGpuVirtualAddressCb != NULL &&
                          ctx->kt.pfnMakeResidentCb != NULL);
    ctx->has_context_cb = (hRTDevice != NULL &&
                           ctx->kt.pfnCreateContextVirtualCb != NULL &&
                           ctx->kt.pfnDestroyContextCb != NULL);
}

void MaliWddmRuntimeDestroy(MaliWddmRuntimeCtx *ctx)
{
    if (!ctx)
        return;
    if (ctx->bridge) {
        MaliGpuBridgeFlushBatch(ctx->bridge);
        MaliGpuBridgeDrain(ctx->bridge, 3000u);
    }

    if (ctx->kmt_present_sync && ctx->bridge) {
        MaliGpuBridgeDestroyExternalSync(ctx->bridge, ctx->kmt_present_sync);
        ctx->kmt_present_sync = 0u;
    }
    if (ctx->rt_present_sync && ctx->rt_device && ctx->kt.pfnDestroySynchronizationObjectCb) {
        D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT ds;
        memset(&ds, 0, sizeof(ds));
        ds.hSyncObject = ctx->rt_present_sync;
        (void)ctx->kt.pfnDestroySynchronizationObjectCb(ctx->rt_device, &ds);
        ctx->rt_present_sync = 0u;
    }
    if (ctx->present_context && ctx->rt_device && ctx->kt.pfnDestroyContextCb) {
        D3DDDICB_DESTROYCONTEXT dc;
        memset(&dc, 0, sizeof(dc));
        dc.hContext = ctx->present_context;
        (void)ctx->kt.pfnDestroyContextCb(ctx->rt_device, &dc);
        ctx->present_context = NULL;
    }
    if (ctx->paging.hPagingQueue && ctx->rt_device && ctx->kt.pfnDestroyPagingQueueCb) {
        D3DDDI_DESTROYPAGINGQUEUE dp;
        memset(&dp, 0, sizeof(dp));
        dp.hPagingQueue = ctx->paging.hPagingQueue;
        (void)ctx->kt.pfnDestroyPagingQueueCb(ctx->rt_device, &dp);
        memset(&ctx->paging, 0, sizeof(ctx->paging));
    }
    ctx->present_sync_cpu = NULL;
    ctx->present_sync_value = 0ull;
}

static bool EnsureRuntimePaging(MaliWddmRuntimeCtx *ctx)
{
    if (!ctx || !ctx->has_paging_cb)
        return false;

    AcquireSRWLockExclusive(&ctx->lock);
    if (!ctx->paging.hPagingQueue) {
        D3DDDICB_CREATEPAGINGQUEUE create;
        memset(&create, 0, sizeof(create));
        create.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
        HRESULT hr = ctx->kt.pfnCreatePagingQueueCb(ctx->rt_device, &create);
        if (SUCCEEDED(hr) && create.hPagingQueue && create.FenceValueCPUVirtualAddress) {
            ctx->paging = create;
        } else if (SUCCEEDED(hr) && create.hPagingQueue) {
            D3DDDI_DESTROYPAGINGQUEUE destroy;
            memset(&destroy, 0, sizeof(destroy));
            destroy.hPagingQueue = create.hPagingQueue;
            (void)ctx->kt.pfnDestroyPagingQueueCb(ctx->rt_device, &destroy);
        }
    }
    const bool ready = (ctx->paging.hPagingQueue != 0u);
    ReleaseSRWLockExclusive(&ctx->lock);
    return ready;
}

static bool WaitRuntimePaging(MaliWddmRuntimeCtx *ctx, uint64_t ticket)
{
    const volatile uint64_t *completed =
        (const volatile uint64_t *)ctx->paging.FenceValueCPUVirtualAddress;
    if (!ticket)
        return true;
    if (!completed)
        return false;
    if (*completed >= ticket)
        return true;

    for (uint32_t spin = 0u; spin < 4000u; ++spin) {
        if (*completed >= ticket)
            return true;
        YieldProcessor();
    }

    if (ctx->kt.pfnWaitForSynchronizationObjectFromCpuCb && ctx->paging.hSyncObject) {
        HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!ev)
            return *completed >= ticket;
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w;
        memset(&w, 0, sizeof(w));
        w.ObjectCount = 1u;
        w.ObjectHandleArray = &ctx->paging.hSyncObject;
        w.FenceValueArray = &ticket;
        w.hAsyncEvent = ev;
        HRESULT hr = ctx->kt.pfnWaitForSynchronizationObjectFromCpuCb(ctx->rt_device, &w);
        if (SUCCEEDED(hr))
            WaitForSingleObject(ev, 5000u);
        CloseHandle(ev);
        return *completed >= ticket;
    }

    const ULONGLONG until = GetTickCount64() + 5000ull;
    while (*completed < ticket && GetTickCount64() < until)
        Sleep(1u);
    return *completed >= ticket;
}

static bool MapAndMakeResident(MaliWddmRuntimeCtx *ctx,
                               D3DKMT_HANDLE hAllocation,
                               uint64_t alloc_size,
                               uint32_t alignment,
                               bool map_cpu,
                               uint64_t *out_gpu_va,
                               void **out_cpu_va)
{
    if (!EnsureRuntimePaging(ctx) || !hAllocation || alloc_size == 0ull)
        return false;

    const uint64_t page_sz = alignment ? (uint64_t)alignment : MALI_GPU_PAGE_SIZE;
    D3DDDI_MAPGPUVIRTUALADDRESS map;
    memset(&map, 0, sizeof(map));
    map.hPagingQueue = ctx->paging.hPagingQueue;
    map.hAllocation  = hAllocation;
    map.SizeInPages  = (alloc_size + page_sz - 1ull) / page_sz;
    map.Protection.Write = TRUE;

    HRESULT hr_map = ctx->kt.pfnMapGpuVirtualAddressCb(ctx->rt_device, &map);
    if ((FAILED(hr_map) && hr_map != E_PENDING) || !map.VirtualAddress)
        return false;

    D3DDDI_MAKERESIDENT res;
    memset(&res, 0, sizeof(res));
    res.hPagingQueue   = ctx->paging.hPagingQueue;
    res.NumAllocations = 1u;
    res.AllocationList = &hAllocation;
    HRESULT hr_res = ctx->kt.pfnMakeResidentCb(ctx->rt_device, &res);
    if (FAILED(hr_res) && hr_res != E_PENDING) {
        D3DDDICB_FREEGPUVIRTUALADDRESS unmap;
        memset(&unmap, 0, sizeof(unmap));
        unmap.BaseAddress = map.VirtualAddress;
        unmap.Size        = alloc_size;
        (void)ctx->kt.pfnFreeGpuVirtualAddressCb(ctx->rt_device, &unmap);
        return false;
    }

    const uint64_t ticket = (map.PagingFenceValue > res.PagingFenceValue)
                                ? map.PagingFenceValue
                                : res.PagingFenceValue;
    if (!WaitRuntimePaging(ctx, ticket)) {
        D3DDDICB_FREEGPUVIRTUALADDRESS unmap;
        memset(&unmap, 0, sizeof(unmap));
        unmap.BaseAddress = map.VirtualAddress;
        unmap.Size        = alloc_size;
        (void)ctx->kt.pfnFreeGpuVirtualAddressCb(ctx->rt_device, &unmap);
        return false;
    }

    void *cpu_ptr = NULL;
    if (map_cpu && ctx->kt.pfnLock2Cb) {
        D3DDDICB_LOCK2 lk;
        memset(&lk, 0, sizeof(lk));
        lk.hAllocation = hAllocation;
        if (SUCCEEDED(ctx->kt.pfnLock2Cb(ctx->rt_device, &lk)))
            cpu_ptr = lk.pData;
    }

    *out_gpu_va = map.VirtualAddress;
    if (out_cpu_va)
        *out_cpu_va = cpu_ptr;
    return true;
}

static D3DDDIFORMAT DxgiToPrimaryD3dFmt(uint32_t dxgi_format)
{
    switch (dxgi_format) {
    case 28u: /* DXGI_FORMAT_R8G8B8A8_UNORM */
    case 29u: /* DXGI_FORMAT_R8G8B8A8_UNORM_SRGB */
        return D3DDDIFMT_A8B8G8R8;
    case 88u: /* DXGI_FORMAT_B8G8R8X8_UNORM */
    case 93u: /* DXGI_FORMAT_B8G8R8X8_UNORM_SRGB */
        return D3DDDIFMT_X8R8G8B8;
    default:
        return D3DDDIFMT_A8R8G8B8;
    }
}

static uint32_t PrimaryD3dFmtToDxgi(uint32_t d3d_fmt)
{
    switch (d3d_fmt) {
    case D3DDDIFMT_A8B8G8R8: return 28u; /* DXGI_FORMAT_R8G8B8A8_UNORM */
    case D3DDDIFMT_X8R8G8B8: return 88u; /* DXGI_FORMAT_B8G8R8X8_UNORM */
    default:                 return 87u; /* DXGI_FORMAT_B8G8R8A8_UNORM */
    }
}

bool MaliWddmRuntimeAllocSurface(MaliWddmRuntimeCtx *ctx,
                                 HANDLE hRTResource,
                                 uint32_t width,
                                 uint32_t height,
                                 uint32_t dxgi_format,
                                 bool is_primary,
                                 bool map_cpu,
                                 MaliGpuBo *out_bo)
{
    if (!ctx || !ctx->has_alloc_cb || !ctx->has_paging_cb || !hRTResource || !out_bo)
        return false;
    if (!MaliDxgiIsWddmSharedSurfaceFormat(dxgi_format))
        return false;

    MALI_WDDM_PRIMARY_ALLOCATION primary_desc;
    MALI_WDDM_BGRA_ALLOCATION bgra_desc;
    void *priv_ptr = NULL;
    uint32_t priv_size = 0u;
    uint64_t alloc_size = 0ull;
    uint32_t alignment = 4096u;
    uint32_t row_pitch = 0u;
    bool use_scanout_primary = false;

    if (is_primary && ctx->scanout.valid &&
        width == ctx->scanout.width && height == ctx->scanout.height &&
        ctx->scanout.pitch >= width * 4u &&
        ctx->scanout.refresh_num != 0u && ctx->scanout.refresh_den != 0u) {
        memset(&primary_desc, 0, sizeof(primary_desc));
        const uint64_t bytes = ((uint64_t)ctx->scanout.pitch * (uint64_t)height + 4095ull) & ~4095ull;
        primary_desc.Base.Size           = sizeof(primary_desc);
        primary_desc.Base.SegmentId      = MALI_WDDM_SCANOUT_SEGMENT;
        primary_desc.Base.Flags          = MTK_ALLOC_FLAG_CPU_VISIBLE;
        primary_desc.Base.Alignment      = 4096u;
        primary_desc.Base.AllocationSize = bytes;
        primary_desc.Width               = width;
        primary_desc.Height              = height;
        primary_desc.Pitch               = ctx->scanout.pitch;
        primary_desc.Format              = (uint32_t)DxgiToPrimaryD3dFmt(dxgi_format);
        primary_desc.RefreshNumerator    = ctx->scanout.refresh_num;
        primary_desc.RefreshDenominator  = ctx->scanout.refresh_den;
        priv_ptr   = &primary_desc;
        priv_size  = sizeof(primary_desc);
        alloc_size = bytes;
        alignment  = primary_desc.Base.Alignment;
        row_pitch  = primary_desc.Pitch;
        use_scanout_primary = true;
    } else {
        memset(&bgra_desc, 0, sizeof(bgra_desc));
        if (!MaliWddmDescribeBgra(width, height, &bgra_desc))
            return false;
        if (dxgi_format != 87u /* DXGI_FORMAT_B8G8R8A8_UNORM */)
            bgra_desc.Reserved = dxgi_format;
        priv_ptr   = &bgra_desc;
        priv_size  = sizeof(bgra_desc);
        alloc_size = bgra_desc.Base.AllocationSize;
        alignment  = bgra_desc.Base.Alignment;
        row_pitch  = bgra_desc.RowPitch;
    }

    D3DDDI_ALLOCATIONINFO2 info;
    memset(&info, 0, sizeof(info));
    info.pPrivateDriverData    = priv_ptr;
    info.PrivateDriverDataSize = priv_size;
    if (use_scanout_primary)
        info.Flags.Primary = 1u;

    D3DDDICB_ALLOCATE alloc;
    memset(&alloc, 0, sizeof(alloc));
    alloc.hResource       = hRTResource;
    alloc.NumAllocations  = 1u;
    alloc.pAllocationInfo2 = &info;

    HRESULT hr = ctx->kt.pfnAllocateCb(ctx->rt_device, &alloc);
    if (FAILED(hr) || !info.hAllocation)
        return false;

    uint64_t gpu_va = 0ull;
    void *cpu_va = NULL;
    if (!MapAndMakeResident(ctx, info.hAllocation, alloc_size,
                            alignment, map_cpu, &gpu_va, &cpu_va)) {
        D3DDDICB_DEALLOCATE dealloc;
        memset(&dealloc, 0, sizeof(dealloc));
        dealloc.hResource = hRTResource;
        (void)ctx->kt.pfnDeallocateCb(ctx->rt_device, &dealloc);
        return false;
    }

    memset(out_bo, 0, sizeof(*out_bo));
    out_bo->handle          = info.hAllocation;
    out_bo->resource_handle = alloc.hKMResource;
    out_bo->size            = alloc_size;
    out_bo->row_pitch       = row_pitch;
    out_bo->gpu_va          = gpu_va;
    out_bo->cpu_va          = cpu_va;
    out_bo->flags           = MALI_BO_FLAG_CPU_VISIBLE |
                              MALI_BO_FLAG_SHARED_BGRA |
                              MALI_BO_FLAG_RUNTIME_OWNED |
                              (use_scanout_primary ? MALI_BO_FLAG_SCANOUT : 0u);
    return true;
}

bool MaliWddmRuntimeOpenSurface(MaliWddmRuntimeCtx *ctx,
                                D3DKMT_HANDLE hAllocation,
                                const void *pPrivateDriverData,
                                uint32_t private_size,
                                bool map_cpu,
                                MaliGpuBo *out_bo,
                                uint32_t *out_width,
                                uint32_t *out_height,
                                uint32_t *out_dxgi_format)
{
    if (!ctx || !ctx->has_paging_cb || !hAllocation || !pPrivateDriverData || !out_bo)
        return false;

    uint64_t alloc_size = 0ull;
    uint32_t alignment = 4096u;
    uint32_t width = 0u, height = 0u, row_pitch = 0u, dxgi_fmt = 87u;
    bool is_scanout = false;

    if (private_size == sizeof(MALI_WDDM_PRIMARY_ALLOCATION)) {
        MALI_WDDM_PRIMARY_ALLOCATION pdesc;
        memcpy(&pdesc, pPrivateDriverData, sizeof(pdesc));
        if (pdesc.Base.Size != sizeof(pdesc) || pdesc.Base.AllocationSize == 0ull ||
            pdesc.Width == 0u || pdesc.Height == 0u || pdesc.Pitch == 0u)
            return false;
        alloc_size = pdesc.Base.AllocationSize;
        alignment  = pdesc.Base.Alignment;
        width      = pdesc.Width;
        height     = pdesc.Height;
        row_pitch  = pdesc.Pitch;
        dxgi_fmt   = PrimaryD3dFmtToDxgi(pdesc.Format);
        is_scanout = (pdesc.Base.SegmentId == MALI_WDDM_SCANOUT_SEGMENT);
    } else if (private_size >= sizeof(MALI_WDDM_BGRA_ALLOCATION)) {
        MALI_WDDM_BGRA_ALLOCATION desc;
        memcpy(&desc, pPrivateDriverData, sizeof(desc));
        if (desc.Base.Size < sizeof(desc) || desc.Base.AllocationSize == 0ull ||
            desc.Width == 0u || desc.Height == 0u || desc.RowPitch == 0u)
            return false;
        alloc_size = desc.Base.AllocationSize;
        alignment  = desc.Base.Alignment;
        width      = desc.Width;
        height     = desc.Height;
        row_pitch  = desc.RowPitch;
        dxgi_fmt   = desc.Reserved ? desc.Reserved : 87u;
    } else {
        return false;
    }

    uint64_t gpu_va = 0ull;
    void *cpu_va = NULL;
    if (!MapAndMakeResident(ctx, hAllocation, alloc_size,
                            alignment, map_cpu, &gpu_va, &cpu_va))
        return false;

    memset(out_bo, 0, sizeof(*out_bo));
    out_bo->handle    = hAllocation;
    out_bo->size      = alloc_size;
    out_bo->row_pitch = row_pitch;
    out_bo->gpu_va    = gpu_va;
    out_bo->cpu_va    = cpu_va;
    out_bo->flags     = MALI_BO_FLAG_CPU_VISIBLE |
                        MALI_BO_FLAG_SHARED_BGRA |
                        MALI_BO_FLAG_RUNTIME_OWNED |
                        MALI_BO_FLAG_RUNTIME_OPENED |
                        (is_scanout ? MALI_BO_FLAG_SCANOUT : 0u);

    if (out_width)       *out_width = width;
    if (out_height)      *out_height = height;
    if (out_dxgi_format) *out_dxgi_format = dxgi_fmt;
    return true;
}

void MaliWddmRuntimeFreeSurface(MaliWddmRuntimeCtx *ctx,
                                MaliGpuBo *bo,
                                HANDLE hRTResource)
{
    if (!ctx || !bo || !bo->handle)
        return;

    if (ctx->bridge) {
        MaliGpuBridgeFlushBatch(ctx->bridge);
        MaliGpuBridgeDrain(ctx->bridge, 3000u);
    }

    if (bo->cpu_va && ctx->rt_device && ctx->kt.pfnUnlock2Cb) {
        D3DDDICB_UNLOCK2 ulk;
        memset(&ulk, 0, sizeof(ulk));
        ulk.hAllocation = bo->handle;
        (void)ctx->kt.pfnUnlock2Cb(ctx->rt_device, &ulk);
    }

    if (bo->gpu_va && bo->size && ctx->rt_device && ctx->kt.pfnFreeGpuVirtualAddressCb) {
        D3DDDICB_FREEGPUVIRTUALADDRESS unmap;
        memset(&unmap, 0, sizeof(unmap));
        unmap.BaseAddress = bo->gpu_va;
        unmap.Size        = bo->size;
        (void)ctx->kt.pfnFreeGpuVirtualAddressCb(ctx->rt_device, &unmap);
    }

    if (!(bo->flags & MALI_BO_FLAG_RUNTIME_OPENED) &&
        hRTResource && ctx->rt_device && ctx->kt.pfnDeallocateCb) {
        D3DDDICB_DEALLOCATE dealloc;
        memset(&dealloc, 0, sizeof(dealloc));
        dealloc.hResource = hRTResource;
        (void)ctx->kt.pfnDeallocateCb(ctx->rt_device, &dealloc);
    }

    memset(bo, 0, sizeof(*bo));
}

void MaliWddmRuntimeSyncCpuRead(MaliWddmRuntimeCtx *ctx, const MaliGpuBo *bo)
{
    if (!ctx || !bo || !bo->handle)
        return;
    if (ctx->rt_device && ctx->kt.pfnInvalidateCacheCb) {
        D3DDDICB_INVALIDATECACHE inv;
        memset(&inv, 0, sizeof(inv));
        inv.hAllocation = bo->handle;
        inv.Offset      = 0u;
        inv.Length      = (SIZE_T)bo->size;
        (void)ctx->kt.pfnInvalidateCacheCb(ctx->rt_device, &inv);
    }
}

static bool EnsureRuntimePresentContext(MaliWddmRuntimeCtx *ctx)
{
    if (!ctx || !ctx->has_context_cb)
        return false;
    if (ctx->present_context)
        return true;

    D3DDDICB_CREATECONTEXTVIRTUAL cc;
    memset(&cc, 0, sizeof(cc));
    cc.NodeOrdinal    = 0u;
    cc.EngineAffinity = 1u;
    HRESULT hr = ctx->kt.pfnCreateContextVirtualCb(ctx->rt_device, &cc);
    if (FAILED(hr) || !cc.hContext)
        return false;
    ctx->present_context = cc.hContext;
    return true;
}

static bool EnsureAsyncPresentSync(MaliWddmRuntimeCtx *ctx)
{
    if (!ctx || !ctx->bridge || !ctx->rt_device)
        return false;
    if (ctx->rt_present_sync && ctx->kmt_present_sync)
        return true;
    if (ctx->present_sync_failed)
        return false;
    if (!ctx->kt.pfnCreateSynchronizationObject2Cb ||
        !ctx->kt.pfnWaitForSynchronizationObjectFromGpuCb ||
        !ctx->kt.pfnDestroySynchronizationObjectCb) {
        ctx->present_sync_failed = true;
        return false;
    }

    D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 cs;
    memset(&cs, 0, sizeof(cs));
    cs.Info.Type = D3DDDI_MONITORED_FENCE;
    cs.Info.Flags.Shared = 1u;
    cs.Info.Flags.NtSecuritySharing = 1u;
    cs.Info.MonitoredFence.InitialFenceValue = 0ull;

    HRESULT hr = ctx->kt.pfnCreateSynchronizationObject2Cb(ctx->rt_device, &cs);
    if (FAILED(hr) || !cs.hSyncObject) {
        ctx->present_sync_failed = true;
        return false;
    }

    const uint32_t kmt_sync = MaliGpuBridgeBridgeExternalSync(ctx->bridge, cs.hSyncObject);
    if (!kmt_sync) {
        D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT ds;
        memset(&ds, 0, sizeof(ds));
        ds.hSyncObject = cs.hSyncObject;
        (void)ctx->kt.pfnDestroySynchronizationObjectCb(ctx->rt_device, &ds);
        ctx->present_sync_failed = true;
        return false;
    }

    ctx->rt_present_sync    = cs.hSyncObject;
    ctx->kmt_present_sync   = kmt_sync;
    ctx->present_sync_cpu   = (const volatile uint64_t *)cs.Info.MonitoredFence.FenceValueCPUVirtualAddress;
    ctx->present_sync_value = 0ull;
    return true;
}

HRESULT MaliWddmRuntimeOrderPresent(MaliWddmRuntimeCtx *ctx, HANDLE *out_hContext)
{
    if (out_hContext)
        *out_hContext = NULL;
    if (!ctx || !ctx->bridge)
        return E_INVALIDARG;

    const bool have_ctx = EnsureRuntimePresentContext(ctx);
    if (out_hContext)
        *out_hContext = ctx->present_context;

    /* Preferred zero-CPU-stall path: order runtime DXGI Present behind Node 0
     * via shared WDDM2 monitored fence with <= 2-frame latency bound. */
    if (have_ctx && EnsureAsyncPresentSync(ctx)) {
        if (ctx->present_sync_cpu && ctx->present_sync_value >= 2ull &&
            ctx->kt.pfnWaitForSynchronizationObjectFromCpuCb) {
            const uint64_t target = ctx->present_sync_value - 2ull;
            if (*ctx->present_sync_cpu < target) {
                HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
                if (ev) {
                    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU cw;
                    memset(&cw, 0, sizeof(cw));
                    cw.ObjectCount = 1u;
                    cw.ObjectHandleArray = &ctx->rt_present_sync;
                    cw.FenceValueArray = &target;
                    cw.hAsyncEvent = ev;
                    if (SUCCEEDED(ctx->kt.pfnWaitForSynchronizationObjectFromCpuCb(ctx->rt_device, &cw)))
                        WaitForSingleObject(ev, 500u);
                    CloseHandle(ev);
                }
            }
        }

        MaliGpuBridgeFlushBatch(ctx->bridge);
        const uint64_t val = ctx->present_sync_value + 1ull;
        if (MaliGpuBridgeSignalExternalSync(ctx->bridge, ctx->kmt_present_sync, val)) {
            ctx->present_sync_value = val;
            D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU gw;
            memset(&gw, 0, sizeof(gw));
            gw.hContext = ctx->present_context;
            gw.ObjectCount = 1u;
            gw.ObjectHandleArray = &ctx->rt_present_sync;
            gw.MonitoredFenceValueArray = &val;
            if (SUCCEEDED(ctx->kt.pfnWaitForSynchronizationObjectFromGpuCb(ctx->rt_device, &gw)))
                return S_OK;
        }
    }

    /* Fallback synchronous drain (standalone D3DKMT / mock / older runtime). */
    MaliGpuBridgeFlushBatch(ctx->bridge);
    MaliGpuBridgeDrain(ctx->bridge, 3000u);
    return S_OK;
}
