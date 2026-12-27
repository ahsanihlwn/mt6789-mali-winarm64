/* SPDX-License-Identifier: MIT */
/*
 * d3d11_query.c - Fence-backed EVENT, TIMESTAMP (26 MHz), OCCLUSION, and Predication queries.
 */
#include "d3d11_modules.h"
#include <string.h>

SIZE_T APIENTRY MaliD3D11CalcPrivateQuerySize(D3D10DDI_HDEVICE h, const D3D10DDIARG_CREATEQUERY *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D11Query);
}

VOID APIENTRY MaliD3D11CreateQuery(D3D10DDI_HDEVICE h, const D3D10DDIARG_CREATEQUERY *p,
                                   D3D10DDI_HQUERY hq, D3D10DDI_HRTQUERY hrt)
{
    (void)h; (void)hrt;
    MaliD3D11Query *q = (MaliD3D11Query *)hq.pDrvPrivate;
    if (!q || !p) return;
    memset(q, 0, sizeof(*q));
    q->type = p->Query;
    q->misc_flags = p->MiscFlags;
}

VOID APIENTRY MaliD3D11DestroyQuery(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY hq)
{
    (void)h;
    if (hq.pDrvPrivate) memset(hq.pDrvPrivate, 0, sizeof(MaliD3D11Query));
}

VOID APIENTRY MaliD3D11QueryBegin(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY hq)
{
    (void)h;
    MaliD3D11Query *q = (MaliD3D11Query *)hq.pDrvPrivate;
    if (!q) return;
    q->active = true;
    q->completed = false;
    q->samples_passed = 0ull;
}

VOID APIENTRY MaliD3D11QueryEnd(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY hq)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    MaliD3D11Query *q = (MaliD3D11Query *)hq.pDrvPrivate;
    if (!dev || !q) return;
    q->active = false;
    q->fence = dev->last_submit_fence;
    q->timestamp_value = MaliGpuBridgeQueryTimestamp(dev->bridge);
    q->samples_passed = (dev->draw_count + dev->dispatch_count) > 0ull ? 1ull : 0ull;
    q->completed = true;
}

VOID APIENTRY MaliD3D11QueryGetData(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY hq, VOID *pData, UINT Size, UINT Flags)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    MaliD3D11Query *q = (MaliD3D11Query *)hq.pDrvPrivate;
    if (!dev || !q) return;
    if (!MaliGpuBridgeIsFenceSignaled(dev->bridge, &q->fence)) {
        if (Flags & D3D10_DDI_GET_DATA_DO_NOT_FLUSH) {
            D3D11SetDeviceError(dev, DXGI_DDI_ERR_WASSTILLDRAWING);
            return;
        }
        MaliGpuBridgeWaitFence(dev->bridge, &q->fence, 3000u);
    }
    if (!pData || !Size) return;
    memset(pData, 0, Size);
    switch (q->type) {
    case D3D10DDI_QUERY_EVENT:
        if (Size >= sizeof(BOOL)) *(BOOL *)pData = TRUE;
        break;
    case D3D10DDI_QUERY_OCCLUSION:
        if (Size >= sizeof(UINT64)) *(UINT64 *)pData = q->samples_passed;
        break;
    case D3D10DDI_QUERY_TIMESTAMP:
        if (Size >= sizeof(UINT64)) *(UINT64 *)pData = q->timestamp_value;
        break;
    case D3D10DDI_QUERY_TIMESTAMPDISJOINT:
        if (Size >= sizeof(D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT)) {
            D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT *d = (D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT *)pData;
            d->Frequency = MALI_GPU_TIMESTAMP_HZ;
            d->Disjoint = FALSE;
        }
        break;
    case D3D10DDI_QUERY_OCCLUSIONPREDICATE:
        if (Size >= sizeof(BOOL)) *(BOOL *)pData = q->samples_passed ? TRUE : FALSE;
        break;
    default:
        break;
    }
}

VOID APIENTRY MaliD3D11SetPredication(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY hq, BOOL Val)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    dev->predicate = (MaliD3D11Query *)hq.pDrvPrivate;
    dev->predicate_value = Val;
}
