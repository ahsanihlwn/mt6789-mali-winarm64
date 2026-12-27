/* SPDX-License-Identifier: MIT */
/*
 * d3d10_query.c - Fence-backed EVENT, TIMESTAMP (26 MHz), and OCCLUSION queries.
 */
#include "d3d10_modules.h"
#include <string.h>

SIZE_T APIENTRY MaliD3D10CalcPrivateQuerySize(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_CREATEQUERY *pCreate)
{
    (void)hDevice; (void)pCreate;
    return sizeof(MaliD3D10Query);
}

VOID APIENTRY MaliD3D10CreateQuery(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_CREATEQUERY *pCreate,
                                   D3D10DDI_HQUERY hQuery, D3D10DDI_HRTQUERY hRTQuery)
{
    (void)hDevice; (void)hRTQuery;
    MaliD3D10Query *q = (MaliD3D10Query *)hQuery.pDrvPrivate;
    if (!q || !pCreate)
        return;
    memset(q, 0, sizeof(*q));
    q->type = pCreate->Query;
    q->misc_flags = pCreate->MiscFlags;
}

VOID APIENTRY MaliD3D10DestroyQuery(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery)
{
    (void)hDevice;
    if (hQuery.pDrvPrivate)
        memset(hQuery.pDrvPrivate, 0, sizeof(MaliD3D10Query));
}

VOID APIENTRY MaliD3D10QueryBegin(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery)
{
    (void)hDevice;
    MaliD3D10Query *q = (MaliD3D10Query *)hQuery.pDrvPrivate;
    if (!q)
        return;
    q->active = true;
    q->completed = false;
    q->samples_passed = 0ull;
}

VOID APIENTRY MaliD3D10QueryEnd(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Query *q = (MaliD3D10Query *)hQuery.pDrvPrivate;
    if (!dev || !q)
        return;
    q->active = false;
    q->fence = dev->last_submit_fence;
    q->timestamp_value = MaliGpuBridgeQueryTimestamp(dev->bridge);
    q->samples_passed = dev->draw_count > 0ull ? 1ull : 0ull;
    q->completed = true;
}

VOID APIENTRY MaliD3D10QueryGetData(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery,
                                    VOID *pData, UINT DataSize, UINT Flags)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Query *q = (MaliD3D10Query *)hQuery.pDrvPrivate;
    if (!dev || !q)
        return;

    if (!MaliGpuBridgeIsFenceSignaled(dev->bridge, &q->fence)) {
        if (Flags & D3D10_DDI_GET_DATA_DO_NOT_FLUSH) {
            D3D10SetDeviceError(dev, DXGI_DDI_ERR_WASSTILLDRAWING);
            return;
        }
        MaliGpuBridgeWaitFence(dev->bridge, &q->fence, 3000u);
    }

    if (!pData || !DataSize)
        return;

    memset(pData, 0, DataSize);
    switch (q->type) {
    case D3D10DDI_QUERY_EVENT:
        if (DataSize >= sizeof(BOOL))
            *(BOOL *)pData = TRUE;
        break;
    case D3D10DDI_QUERY_OCCLUSION:
        if (DataSize >= sizeof(UINT64))
            *(UINT64 *)pData = q->samples_passed;
        break;
    case D3D10DDI_QUERY_TIMESTAMP:
        if (DataSize >= sizeof(UINT64))
            *(UINT64 *)pData = q->timestamp_value;
        break;
    case D3D10DDI_QUERY_TIMESTAMPDISJOINT:
        if (DataSize >= sizeof(D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT)) {
            D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT *d =
                (D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT *)pData;
            d->Frequency = MALI_GPU_TIMESTAMP_HZ;
            d->Disjoint = FALSE;
        }
        break;
    case D3D10DDI_QUERY_OCCLUSIONPREDICATE:
        if (DataSize >= sizeof(BOOL))
            *(BOOL *)pData = q->samples_passed > 0ull ? TRUE : FALSE;
        break;
    default:
        break;
    }
}

VOID APIENTRY MaliD3D10SetPredication(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery, BOOL PredicateValue)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    dev->predicate = (MaliD3D10Query *)hQuery.pDrvPrivate;
    dev->predicate_value = PredicateValue;
}
