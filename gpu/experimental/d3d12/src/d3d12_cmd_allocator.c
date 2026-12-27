/* SPDX-License-Identifier: MIT */
/*
 * d3d12_cmd_allocator.c - D3D12 Command Allocator, Command List lifecycle,
 * Query Heap, and Command Signature management.
 */
#include "d3d12_modules.h"
#include <stdlib.h>
#include <string.h>

/* --- Command Allocator --- */

SIZE_T APIENTRY MaliD3D12CalcPrivateCommandAllocatorSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATECOMMANDALLOCATOR *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12CommandAllocator);
}

HRESULT APIENTRY MaliD3D12CreateCommandAllocator(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATECOMMANDALLOCATOR *pDesc)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    if (!dev || !dev->bridge || !pDesc || !pDesc->hDrvCommandAllocator.pDrvPrivate)
        return E_INVALIDARG;

    MaliD3D12CommandAllocator *ca =
        (MaliD3D12CommandAllocator *)pDesc->hDrvCommandAllocator.pDrvPrivate;
    memset(ca, 0, sizeof(*ca));
    ca->dev         = dev;
    ca->type        = pDesc->Type;
    ca->queue_flags = pDesc->QueueFlags;

    if (!MaliGpuBridgeAllocBo(dev->bridge, MALI_D3D12_JC_ARENA_BYTES,
                              MALI_BO_FLAG_CPU_VISIBLE, &ca->jc_bo)) {
        return E_OUTOFMEMORY;
    }
    ca->has_jc_bo = true;
    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyCommandAllocator(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDALLOCATOR hAlloc)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12CommandAllocator *ca = (MaliD3D12CommandAllocator *)hAlloc.pDrvPrivate;
    if (!ca)
        return;
    free(ca->packets);
    if (ca->has_jc_bo && dev && dev->bridge)
        MaliGpuBridgeFreeBo(dev->bridge, &ca->jc_bo);
    memset(ca, 0, sizeof(*ca));
}

VOID APIENTRY MaliD3D12ResetCommandAllocator(D3D12DDI_HCOMMANDALLOCATOR hAlloc)
{
    MaliD3D12CommandAllocator *ca = (MaliD3D12CommandAllocator *)hAlloc.pDrvPrivate;
    if (!ca)
        return;
    ca->packet_used = 0u;
    ca->jc_cursor   = 0u;
}

/* --- Command List Lifecycle --- */

SIZE_T APIENTRY MaliD3D12CalcPrivateCommandListSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_COMMAND_LIST_0001 *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12CommandList);
}

HRESULT APIENTRY MaliD3D12CreateCommandList(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_COMMAND_LIST_0001 *pDesc)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    if (!dev || !pDesc || !pDesc->hDrvCommandList.pDrvPrivate)
        return E_INVALIDARG;

    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)pDesc->hDrvCommandList.pDrvPrivate;
    memset(cl, 0, sizeof(*cl));
    cl->dev         = dev;
    cl->rt_cmd_list = pDesc->hRTCommandList;
    cl->allocator   = (MaliD3D12CommandAllocator *)pDesc->hDrvCommandAllocator.pDrvPrivate;
    cl->type        = pDesc->Type;
    cl->queue_flags = pDesc->QueueFlags;
    cl->id          = pDesc->ID;
    cl->flags       = pDesc->CommandListFlags;
    cl->node_mask   = pDesc->NodeMask;
    cl->closed      = false;
    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyCommandList(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDLIST hList)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)hDevice;
    if (!cl)
        return;
    free(cl->packets);
    memset(cl, 0, sizeof(*cl));
}

/* --- Query Heap --- */

SIZE_T APIENTRY MaliD3D12CalcPrivateQueryHeapSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_QUERY_HEAP_0001 *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12QueryHeap);
}

HRESULT APIENTRY MaliD3D12CreateQueryHeap(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_QUERY_HEAP_0001 *pDesc,
    D3D12DDI_HQUERYHEAP hHeap)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12QueryHeap *qh = (MaliD3D12QueryHeap *)hHeap.pDrvPrivate;
    if (!dev || !dev->bridge || !pDesc || !qh)
        return E_INVALIDARG;

    memset(qh, 0, sizeof(*qh));
    qh->dev       = dev;
    qh->type      = pDesc->Type;
    qh->count     = pDesc->Count ? pDesc->Count : 1u;
    qh->node_mask = pDesc->NodeMask;

    uint64_t bytes = (uint64_t)qh->count * sizeof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS);
    if (!MaliGpuBridgeAllocBo(dev->bridge, bytes, MALI_BO_FLAG_CPU_VISIBLE, &qh->results_bo))
        return E_OUTOFMEMORY;
    qh->has_bo = true;
    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyQueryHeap(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HQUERYHEAP hHeap)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12QueryHeap *qh = (MaliD3D12QueryHeap *)hHeap.pDrvPrivate;
    if (!qh)
        return;
    if (qh->has_bo && dev && dev->bridge)
        MaliGpuBridgeFreeBo(dev->bridge, &qh->results_bo);
    memset(qh, 0, sizeof(*qh));
}

/* --- Command Signature (ExecuteIndirect) --- */

SIZE_T APIENTRY MaliD3D12CalcPrivateCommandSignatureSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12CommandSignature);
}

HRESULT APIENTRY MaliD3D12CreateCommandSignature(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *pDesc,
    D3D12DDI_HCOMMANDSIGNATURE hSig)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12CommandSignature *cs = (MaliD3D12CommandSignature *)hSig.pDrvPrivate;
    if (!dev || !pDesc || !cs)
        return E_INVALIDARG;

    memset(cs, 0, sizeof(*cs));
    cs->dev         = dev;
    cs->byte_stride = pDesc->ByteStride;
    cs->root_sig    = (MaliD3D12RootSignature *)pDesc->hRootSignature.pDrvPrivate;
    cs->node_mask   = pDesc->NodeMask;

    if (pDesc->NumArgumentDescs > 0u && pDesc->pArgumentDescs) {
        cs->args = (D3D12DDI_INDIRECT_ARGUMENT_DESC *)calloc(
            pDesc->NumArgumentDescs, sizeof(D3D12DDI_INDIRECT_ARGUMENT_DESC));
        if (!cs->args)
            return E_OUTOFMEMORY;
        memcpy(cs->args, pDesc->pArgumentDescs,
               pDesc->NumArgumentDescs * sizeof(D3D12DDI_INDIRECT_ARGUMENT_DESC));
        cs->num_args = pDesc->NumArgumentDescs;
    }
    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyCommandSignature(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDSIGNATURE hSig)
{
    MaliD3D12CommandSignature *cs = (MaliD3D12CommandSignature *)hSig.pDrvPrivate;
    (void)hDevice;
    if (!cs)
        return;
    free(cs->args);
    memset(cs, 0, sizeof(*cs));
}
