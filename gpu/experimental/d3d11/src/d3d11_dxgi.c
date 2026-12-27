/* SPDX-License-Identifier: MIT */
/*
 * d3d11_dxgi.c - DXGI1_3_DDI_BASE_FUNCTIONS (Present, Present1, Blt, Blt1, Offer/Reclaim, ResolveShared).
 */
#include "d3d11_modules.h"
#include <string.h>

static HRESULT APIENTRY MaliD3D11DxgiPresent(DXGI_DDI_ARG_PRESENT *p)
{
    if (!p) return E_INVALIDARG;
    MaliD3D11Device *dev = (MaliD3D11Device *)(uintptr_t)p->hDevice;
    if (!dev || !dev->bridge) return E_INVALIDARG;
    dev->present_count++;
    if (dev->dxgi_callbacks && dev->dxgi_callbacks->pfnPresentCb) {
        HANDLE hCtx = NULL;
        HRESULT ord = MaliWddmRuntimeOrderPresent(&dev->rt_ctx, &hCtx);
        if (FAILED(ord)) return ord;
        MaliD3D11Resource *src = (MaliD3D11Resource *)(uintptr_t)p->hSurfaceToPresent;
        MaliD3D11Resource *dst = (MaliD3D11Resource *)(uintptr_t)p->hDstResource;
        DXGIDDICB_PRESENT cb = {0};
        cb.hSrcAllocation = src ? src->bo.handle : 0u;
        cb.hDstAllocation = dst ? dst->bo.handle : 0u;
        cb.hContext = hCtx;
        cb.pDXGIContext = p->pDXGIContext;
        return dev->dxgi_callbacks->pfnPresentCb(dev->rt_device.handle, &cb);
    }
    MaliGpuBridgeFlushBatch(dev->bridge);
    MaliGpuBridgeDrain(dev->bridge, 3000u);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiPresent1(DXGI_DDI_ARG_PRESENT1 *p)
{
    if (!p) return E_INVALIDARG;
    MaliD3D11Device *dev = (MaliD3D11Device *)(uintptr_t)p->hDevice;
    if (!dev || !dev->bridge) return E_INVALIDARG;
    dev->present_count++;
    if (dev->dxgi_callbacks && dev->dxgi_callbacks->pfnPresentCb && p->phSurfacesToPresent && p->SurfacesToPresent > 0u) {
        HANDLE hCtx = NULL;
        HRESULT ord = MaliWddmRuntimeOrderPresent(&dev->rt_ctx, &hCtx);
        if (FAILED(ord)) return ord;
        MaliD3D11Resource *src = (MaliD3D11Resource *)(uintptr_t)p->phSurfacesToPresent[0].hSurface;
        MaliD3D11Resource *dst = (MaliD3D11Resource *)(uintptr_t)p->hDstResource;
        DXGIDDICB_PRESENT cb = {0};
        cb.hSrcAllocation = src ? src->bo.handle : 0u;
        cb.hDstAllocation = dst ? dst->bo.handle : 0u;
        cb.hContext = hCtx;
        cb.pDXGIContext = p->pDXGIContext;
        return dev->dxgi_callbacks->pfnPresentCb(dev->rt_device.handle, &cb);
    }
    MaliGpuBridgeFlushBatch(dev->bridge);
    MaliGpuBridgeDrain(dev->bridge, 3000u);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiGetGammaCaps(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *p)
{
    if (!p || !p->pGammaCapabilities) return E_INVALIDARG;
    memset(p->pGammaCapabilities, 0, sizeof(*p->pGammaCapabilities));
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE *p) { (void)p; return S_OK; }

static HRESULT APIENTRY MaliD3D11DxgiSetResourcePriority(DXGI_DDI_ARG_SETRESOURCEPRIORITY *p)
{
    if (!p) return E_INVALIDARG;
    MaliD3D11Resource *r = (MaliD3D11Resource *)(uintptr_t)p->hResource;
    if (r) r->priority = p->Priority;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiQueryResourceResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *p)
{
    if (!p || !p->pStatus) return E_INVALIDARG;
    for (UINT i = 0; i < p->Resources; ++i)
        p->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiRotateResourceIdentities(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *p)
{
    if (!p || p->Resources < 2u || !p->pResources) return S_OK;
    MaliD3D11Resource *first = (MaliD3D11Resource *)(uintptr_t)p->pResources[0];
    if (!first) return S_OK;
    MaliGpuBo saved = first->bo;
    for (UINT i = 0; i + 1u < p->Resources; ++i) {
        MaliD3D11Resource *a = (MaliD3D11Resource *)(uintptr_t)p->pResources[i];
        MaliD3D11Resource *b = (MaliD3D11Resource *)(uintptr_t)p->pResources[i + 1u];
        if (a && b) a->bo = b->bo;
    }
    MaliD3D11Resource *last = (MaliD3D11Resource *)(uintptr_t)p->pResources[p->Resources - 1u];
    if (last) last->bo = saved;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiBlt(DXGI_DDI_ARG_BLT *p)
{
    if (!p) return E_INVALIDARG;
    D3D10DDI_HDEVICE hDev = { (void *)(uintptr_t)p->hDevice };
    D3D10DDI_HRESOURCE hDst = { (void *)(uintptr_t)p->hDstResource };
    D3D10DDI_HRESOURCE hSrc = { (void *)(uintptr_t)p->hSrcResource };
    MaliD3D11ResourceCopy(hDev, hDst, hSrc);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiBlt1(DXGI_DDI_ARG_BLT1 *p)
{
    if (!p) return E_INVALIDARG;
    D3D10DDI_HDEVICE hDev = { (void *)(uintptr_t)p->hDevice };
    D3D10DDI_HRESOURCE hDst = { (void *)(uintptr_t)p->hDstResource };
    D3D10DDI_HRESOURCE hSrc = { (void *)(uintptr_t)p->hSrcResource };
    MaliD3D11ResourceCopy(hDev, hDst, hSrc);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiResolveShared(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *p)
{
    if (!p) return E_INVALIDARG;
    MaliD3D11Device *dev = (MaliD3D11Device *)(uintptr_t)p->hDevice;
    if (dev && dev->bridge) MaliGpuBridgeFlushBatch(dev->bridge);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiOfferResources(DXGI_DDI_ARG_OFFERRESOURCES *p)
{
    if (!p) return E_INVALIDARG;
    for (UINT i = 0; i < p->Resources; ++i) {
        MaliD3D11Resource *r = (MaliD3D11Resource *)(uintptr_t)p->pResources[i];
        if (r) r->offered = true;
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiReclaimResources(DXGI_DDI_ARG_RECLAIMRESOURCES *p)
{
    if (!p) return E_INVALIDARG;
    for (UINT i = 0; i < p->Resources; ++i) {
        MaliD3D11Resource *r = (MaliD3D11Resource *)(uintptr_t)p->pResources[i];
        if (r) r->offered = false;
        if (p->pDiscarded) p->pDiscarded[i] = FALSE;
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11DxgiCheckPresentDuration(DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT *p)
{
    if (!p) return E_INVALIDARG;
    p->ClosestSmallerDuration = 0u;
    p->ClosestLargerDuration = 0u;
    return S_OK;
}

VOID MaliD3D11FillDxgiFunctions(DXGI_DDI_BASE_ARGS *pDxgiArgs, UINT interface_version)
{
    if (!pDxgiArgs || !pDxgiArgs->pDXGIDDIBaseFunctions)
        return;

    /* DXGI_DDI_BASE_ARGS holds a union of pointer types sharing the same base prefix. */
    DXGI1_1_DDI_BASE_FUNCTIONS *f1 = pDxgiArgs->pDXGIDDIBaseFunctions2;
    f1->pfnPresent                  = MaliD3D11DxgiPresent;
    f1->pfnGetGammaCaps             = MaliD3D11DxgiGetGammaCaps;
    f1->pfnSetDisplayMode           = MaliD3D11DxgiSetDisplayMode;
    f1->pfnSetResourcePriority      = MaliD3D11DxgiSetResourcePriority;
    f1->pfnQueryResourceResidency   = MaliD3D11DxgiQueryResourceResidency;
    f1->pfnRotateResourceIdentities = MaliD3D11DxgiRotateResourceIdentities;
    f1->pfnBlt                      = MaliD3D11DxgiBlt;
    f1->pfnResolveSharedResource    = MaliD3D11DxgiResolveShared;

    if (interface_version == D3DWDDM1_3_DDI_INTERFACE_VERSION ||
        interface_version == D3DWDDM2_0_DDI_INTERFACE_VERSION) {
        DXGI1_3_DDI_BASE_FUNCTIONS *f3 = pDxgiArgs->pDXGIDDIBaseFunctions4;
        f3->pfnBlt1                        = MaliD3D11DxgiBlt1;
        f3->pfnOfferResources              = MaliD3D11DxgiOfferResources;
        f3->pfnReclaimResources            = MaliD3D11DxgiReclaimResources;
        f3->pfnPresent1                    = MaliD3D11DxgiPresent1;
        f3->pfnCheckPresentDurationSupport = MaliD3D11DxgiCheckPresentDuration;
    }
}
