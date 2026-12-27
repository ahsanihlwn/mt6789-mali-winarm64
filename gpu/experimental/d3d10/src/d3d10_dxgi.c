/* SPDX-License-Identifier: MIT */
/*
 * d3d10_dxgi.c - DXGI_DDI_BASE_FUNCTIONS / DXGI1_1_DDI_BASE_FUNCTIONS for D3D10/10.1.
 */
#include "d3d10_modules.h"
#include <string.h>

static HRESULT APIENTRY MaliD3D10DxgiPresent(DXGI_DDI_ARG_PRESENT *pPresent)
{
    if (!pPresent)
        return E_INVALIDARG;
    MaliD3D10Device *dev = (MaliD3D10Device *)(uintptr_t)pPresent->hDevice;
    if (!dev || !dev->bridge)
        return E_INVALIDARG;

    dev->present_count++;

    if (dev->dxgi_callbacks && dev->dxgi_callbacks->pfnPresentCb) {
        HANDLE hCtx = NULL;
        HRESULT ord = MaliWddmRuntimeOrderPresent(&dev->rt_ctx, &hCtx);
        if (FAILED(ord))
            return ord;
        MaliD3D10Resource *src = (MaliD3D10Resource *)(uintptr_t)pPresent->hSurfaceToPresent;
        MaliD3D10Resource *dst = (MaliD3D10Resource *)(uintptr_t)pPresent->hDstResource;
        DXGIDDICB_PRESENT cb;
        memset(&cb, 0, sizeof(cb));
        cb.hSrcAllocation = src ? src->bo.handle : 0u;
        cb.hDstAllocation = dst ? dst->bo.handle : 0u;
        cb.hContext = hCtx;
        cb.pDXGIContext = pPresent->pDXGIContext;
        return dev->dxgi_callbacks->pfnPresentCb(dev->rt_device.handle, &cb);
    }
    MaliGpuBridgeFlushBatch(dev->bridge);
    MaliGpuBridgeDrain(dev->bridge, 3000u);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D10DxgiGetGammaCaps(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *pGamma)
{
    if (!pGamma || !pGamma->pGammaCapabilities)
        return E_INVALIDARG;
    memset(pGamma->pGammaCapabilities, 0, sizeof(*pGamma->pGammaCapabilities));
    return S_OK;
}

static HRESULT APIENTRY MaliD3D10DxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE *pMode)
{
    (void)pMode;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D10DxgiSetResourcePriority(DXGI_DDI_ARG_SETRESOURCEPRIORITY *pPrio)
{
    if (!pPrio)
        return E_INVALIDARG;
    MaliD3D10Resource *res = (MaliD3D10Resource *)(uintptr_t)pPrio->hResource;
    if (res)
        res->priority = pPrio->Priority;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D10DxgiQueryResourceResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *pRes)
{
    if (!pRes || !pRes->pStatus)
        return E_INVALIDARG;
    for (UINT i = 0; i < pRes->Resources; ++i)
        pRes->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D10DxgiRotateResourceIdentities(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *pRot)
{
    if (!pRot || pRot->Resources < 2u || !pRot->pResources)
        return S_OK;
    MaliD3D10Resource *first = (MaliD3D10Resource *)(uintptr_t)pRot->pResources[0];
    if (!first)
        return S_OK;
    MaliGpuBo saved = first->bo;
    for (UINT i = 0; i + 1u < pRot->Resources; ++i) {
        MaliD3D10Resource *a = (MaliD3D10Resource *)(uintptr_t)pRot->pResources[i];
        MaliD3D10Resource *b = (MaliD3D10Resource *)(uintptr_t)pRot->pResources[i + 1u];
        if (a && b)
            a->bo = b->bo;
    }
    MaliD3D10Resource *last = (MaliD3D10Resource *)(uintptr_t)pRot->pResources[pRot->Resources - 1u];
    if (last)
        last->bo = saved;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D10DxgiBlt(DXGI_DDI_ARG_BLT *pBlt)
{
    if (!pBlt)
        return E_INVALIDARG;
    D3D10DDI_HDEVICE hDev = { (void *)(uintptr_t)pBlt->hDevice };
    D3D10DDI_HRESOURCE hDst = { (void *)(uintptr_t)pBlt->hDstResource };
    D3D10DDI_HRESOURCE hSrc = { (void *)(uintptr_t)pBlt->hSrcResource };
    MaliD3D10ResourceCopy(hDev, hDst, hSrc);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D10DxgiResolveSharedResource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *pRes)
{
    if (!pRes)
        return E_INVALIDARG;
    MaliD3D10Device *dev = (MaliD3D10Device *)(uintptr_t)pRes->hDevice;
    if (dev && dev->bridge)
        MaliGpuBridgeFlushBatch(dev->bridge);
    return S_OK;
}

VOID MaliD3D10FillDxgiFunctions(DXGI_DDI_BASE_ARGS *pDxgiArgs, bool is_10_1)
{
    if (!pDxgiArgs || !pDxgiArgs->pDXGIDDIBaseFunctions)
        return;

    DXGI_DDI_BASE_FUNCTIONS *f = pDxgiArgs->pDXGIDDIBaseFunctions;
    f->pfnPresent                  = MaliD3D10DxgiPresent;
    f->pfnGetGammaCaps             = MaliD3D10DxgiGetGammaCaps;
    f->pfnSetDisplayMode           = MaliD3D10DxgiSetDisplayMode;
    f->pfnSetResourcePriority      = MaliD3D10DxgiSetResourcePriority;
    f->pfnQueryResourceResidency   = MaliD3D10DxgiQueryResourceResidency;
    f->pfnRotateResourceIdentities = MaliD3D10DxgiRotateResourceIdentities;
    f->pfnBlt                      = MaliD3D10DxgiBlt;

    if (is_10_1 && pDxgiArgs->pDXGIDDIBaseFunctions2) {
        pDxgiArgs->pDXGIDDIBaseFunctions2->pfnResolveSharedResource =
            MaliD3D10DxgiResolveSharedResource;
    }
}
