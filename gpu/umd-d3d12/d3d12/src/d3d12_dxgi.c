/* SPDX-License-Identifier: MIT */
/*
 * d3d12_dxgi.c - D3D12DDI_TABLE_TYPE_DXGI populating DXGI1_4_DDI_BASE_FUNCTIONS
 * (and earlier DXGI DDI tables according to TableSize).
 */
#include "d3d12_modules.h"
#include <string.h>

static HRESULT APIENTRY MaliD3D12DxgiPresent(DXGI_DDI_ARG_PRESENT *p)
{
    if (!p) return E_INVALIDARG;
    MaliD3D12Device *dev = (MaliD3D12Device *)(uintptr_t)p->hDevice;
    if (dev && dev->bridge) {
        dev->present_count++;
        if (dev->kt_callbacks.pfnPresentCb && p->hSurfaceToPresent) {
            HANDLE hCtx = NULL;
            HRESULT ord = MaliWddmRuntimeOrderPresent(&dev->rt_ctx, &hCtx);
            if (FAILED(ord)) return ord;
            MaliD3D12Resource *src = (MaliD3D12Resource *)(uintptr_t)p->hSurfaceToPresent;
            MaliD3D12Resource *dst = (MaliD3D12Resource *)(uintptr_t)p->hDstResource;
            D3DDDICB_PRESENT cb = {0};
            cb.hSrcAllocation = src ? src->bo.handle : 0u;
            cb.hDstAllocation = dst ? dst->bo.handle : 0u;
            cb.hContext = hCtx;
            return dev->kt_callbacks.pfnPresentCb(dev->rt_device.handle, &cb);
        }
        MaliGpuBridgeFlushBatch(dev->bridge);
        MaliGpuBridgeDrain(dev->bridge, 3000u);
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiPresent1(DXGI_DDI_ARG_PRESENT1 *p)
{
    if (!p) return E_INVALIDARG;
    MaliD3D12Device *dev = (MaliD3D12Device *)(uintptr_t)p->hDevice;
    if (dev && dev->bridge) {
        dev->present_count++;
        if (dev->kt_callbacks.pfnPresentCb && p->phSurfacesToPresent && p->SurfacesToPresent > 0u) {
            HANDLE hCtx = NULL;
            HRESULT ord = MaliWddmRuntimeOrderPresent(&dev->rt_ctx, &hCtx);
            if (FAILED(ord)) return ord;
            MaliD3D12Resource *src = (MaliD3D12Resource *)(uintptr_t)p->phSurfacesToPresent[0].hSurface;
            MaliD3D12Resource *dst = (MaliD3D12Resource *)(uintptr_t)p->hDstResource;
            D3DDDICB_PRESENT cb = {0};
            cb.hSrcAllocation = src ? src->bo.handle : 0u;
            cb.hDstAllocation = dst ? dst->bo.handle : 0u;
            cb.hContext = hCtx;
            return dev->kt_callbacks.pfnPresentCb(dev->rt_device.handle, &cb);
        }
        MaliGpuBridgeFlushBatch(dev->bridge);
        MaliGpuBridgeDrain(dev->bridge, 3000u);
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiGetGammaCaps(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *p)
{
    if (!p || !p->pGammaCapabilities) return E_INVALIDARG;
    memset(p->pGammaCapabilities, 0, sizeof(*p->pGammaCapabilities));
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE *p)
{
    (void)p;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiSetResourcePriority(DXGI_DDI_ARG_SETRESOURCEPRIORITY *p)
{
    (void)p;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiQueryResourceResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *p)
{
    if (!p || !p->pStatus) return E_INVALIDARG;
    for (UINT i = 0; i < p->Resources; ++i)
        p->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiRotateResourceIdentities(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *p)
{
    if (!p || p->Resources < 2u || !p->pResources) return S_OK;
    MaliD3D12Resource *first = (MaliD3D12Resource *)(uintptr_t)p->pResources[0];
    if (!first) return S_OK;
    MaliGpuBo saved = first->bo;
    for (UINT i = 0; i + 1u < p->Resources; ++i) {
        MaliD3D12Resource *a = (MaliD3D12Resource *)(uintptr_t)p->pResources[i];
        MaliD3D12Resource *b = (MaliD3D12Resource *)(uintptr_t)p->pResources[i + 1u];
        if (a && b) a->bo = b->bo;
    }
    MaliD3D12Resource *last = (MaliD3D12Resource *)(uintptr_t)p->pResources[p->Resources - 1u];
    if (last) last->bo = saved;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiBlt(DXGI_DDI_ARG_BLT *p)
{
    if (!p) return E_INVALIDARG;
    MaliD3D12Resource *dst = (MaliD3D12Resource *)(uintptr_t)p->hDstResource;
    MaliD3D12Resource *src = (MaliD3D12Resource *)(uintptr_t)p->hSrcResource;
    if (dst && src && dst->dev) {
        uint64_t n = dst->total_bytes < src->total_bytes ? dst->total_bytes : src->total_bytes;
        if (n > dst->bo.size) n = dst->bo.size;
        if (n > src->bo.size) n = src->bo.size;
        if (n > 0ull)
            MaliV9BlitCopy32(&dst->dev->blitter, &dst->bo, 0ull, &src->bo, 0ull, n, NULL);
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiBlt1(DXGI_DDI_ARG_BLT1 *p)
{
    if (!p) return E_INVALIDARG;
    MaliD3D12Resource *dst = (MaliD3D12Resource *)(uintptr_t)p->hDstResource;
    MaliD3D12Resource *src = (MaliD3D12Resource *)(uintptr_t)p->hSrcResource;
    if (dst && src && dst->dev) {
        uint64_t n = dst->total_bytes < src->total_bytes ? dst->total_bytes : src->total_bytes;
        if (n > dst->bo.size) n = dst->bo.size;
        if (n > src->bo.size) n = src->bo.size;
        if (n > 0ull)
            MaliV9BlitCopy32(&dst->dev->blitter, &dst->bo, 0ull, &src->bo, 0ull, n, NULL);
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiResolveShared(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *p)
{
    if (!p) return E_INVALIDARG;
    MaliD3D12Device *dev = (MaliD3D12Device *)(uintptr_t)p->hDevice;
    if (dev && dev->bridge) MaliGpuBridgeFlushBatch(dev->bridge);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiOfferResources(DXGI_DDI_ARG_OFFERRESOURCES *p)
{
    if (!p) return E_INVALIDARG;
    for (UINT i = 0; i < p->Resources; ++i) {
        MaliD3D12Resource *r = (MaliD3D12Resource *)(uintptr_t)p->pResources[i];
        if (r) r->offered = true;
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiReclaimResources(DXGI_DDI_ARG_RECLAIMRESOURCES *p)
{
    if (!p) return E_INVALIDARG;
    for (UINT i = 0; i < p->Resources; ++i) {
        MaliD3D12Resource *r = (MaliD3D12Resource *)(uintptr_t)p->pResources[i];
        if (r) r->offered = false;
        if (p->pDiscarded) p->pDiscarded[i] = FALSE;
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiCheckPresentDuration(DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT *p)
{
    if (!p) return E_INVALIDARG;
    p->ClosestSmallerDuration = 0u;
    p->ClosestLargerDuration  = 0u;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12DxgiTrimResidencySet(DXGI_DDI_ARG_TRIMRESIDENCYSET *p)
{
    (void)p;
    return S_OK;
}

HRESULT MaliD3D12FillDxgiTable(VOID *pTable, SIZE_T tableSize)
{
    if (!pTable || tableSize < sizeof(DXGI_DDI_BASE_FUNCTIONS))
        return E_INVALIDARG;

    memset(pTable, 0, tableSize);

    DXGI_DDI_BASE_FUNCTIONS *f0 = (DXGI_DDI_BASE_FUNCTIONS *)pTable;
    f0->pfnPresent                  = MaliD3D12DxgiPresent;
    f0->pfnGetGammaCaps             = MaliD3D12DxgiGetGammaCaps;
    f0->pfnSetDisplayMode           = MaliD3D12DxgiSetDisplayMode;
    f0->pfnSetResourcePriority      = MaliD3D12DxgiSetResourcePriority;
    f0->pfnQueryResourceResidency   = MaliD3D12DxgiQueryResourceResidency;
    f0->pfnRotateResourceIdentities = MaliD3D12DxgiRotateResourceIdentities;
    f0->pfnBlt                      = MaliD3D12DxgiBlt;

    if (tableSize >= sizeof(DXGI1_1_DDI_BASE_FUNCTIONS)) {
        DXGI1_1_DDI_BASE_FUNCTIONS *f1 = (DXGI1_1_DDI_BASE_FUNCTIONS *)pTable;
        f1->pfnResolveSharedResource = MaliD3D12DxgiResolveShared;
    }
    if (tableSize >= sizeof(DXGI1_3_DDI_BASE_FUNCTIONS)) {
        DXGI1_3_DDI_BASE_FUNCTIONS *f3 = (DXGI1_3_DDI_BASE_FUNCTIONS *)pTable;
        f3->pfnBlt1                        = MaliD3D12DxgiBlt1;
        f3->pfnOfferResources              = MaliD3D12DxgiOfferResources;
        f3->pfnReclaimResources            = MaliD3D12DxgiReclaimResources;
        f3->pfnPresent1                    = MaliD3D12DxgiPresent1;
        f3->pfnCheckPresentDurationSupport = MaliD3D12DxgiCheckPresentDuration;
    }
    if (tableSize >= sizeof(DXGI1_4_DDI_BASE_FUNCTIONS)) {
        DXGI1_4_DDI_BASE_FUNCTIONS *f4 = (DXGI1_4_DDI_BASE_FUNCTIONS *)pTable;
        f4->pfnTrimResidencySet = MaliD3D12DxgiTrimResidencySet;
    }
    return S_OK;
}
