/* SPDX-License-Identifier: MIT */
/*
 * d3d12_heap_resource.c - D3D12 Heaps, Committed/Placed Resources, GPU VA
 * allocation, CPU WC mapping, MakeResident/Evict, and Offer/Reclaim.
 */
#include "d3d12_modules.h"
#include <string.h>

static uint64_t CalcD3D12ResourceSize(const D3D12DDIARG_CREATERESOURCE_0003 *desc, uint32_t *out_pitch)
{
    if (!desc) {
        if (out_pitch) *out_pitch = 0u;
        return MALI_GPU_PAGE_SIZE;
    }
    if (desc->ResourceType == D3D12DDI_RT_BUFFER) {
        uint64_t bytes = desc->Width ? desc->Width : MALI_GPU_PAGE_SIZE;
        uint64_t aligned = (bytes + (MALI_GPU_PAGE_SIZE - 1ull)) & ~(MALI_GPU_PAGE_SIZE - 1ull);
        if (out_pitch) *out_pitch = (uint32_t)desc->Width;
        return aligned;
    }

    uint32_t w = (uint32_t)(desc->Width ? desc->Width : 1ull);
    uint32_t h = desc->Height ? desc->Height : 1u;
    uint32_t d = (desc->ResourceType == D3D12DDI_RT_TEXTURE3D) ? (uint32_t)(desc->DepthOrArraySize ? desc->DepthOrArraySize : 1u) : 1u;
    uint32_t arr = (desc->ResourceType == D3D12DDI_RT_TEXTURE3D) ? 1u : (uint32_t)(desc->DepthOrArraySize ? desc->DepthOrArraySize : 1u);
    uint32_t mips = desc->MipLevels ? (uint32_t)desc->MipLevels : 1u;
    uint32_t row_align = 64u;

    MaliSubresourceLayout sub0;
    memset(&sub0, 0, sizeof(sub0));
    if (MaliDxgiCalcSubresourceLayout((uint32_t)desc->Format, w, h, d, 0u, row_align, &sub0)) {
        if (out_pitch)
            *out_pitch = desc->pRowMajorLayout ? desc->pRowMajorLayout->RowPitch : sub0.row_pitch;
    } else if (out_pitch) {
        *out_pitch = w * 4u;
    }

    return MaliDxgiCalcResourceBytes((uint32_t)desc->Format, w, h, d, mips, arr, row_align);
}

D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY MaliD3D12CalcPrivateHeapAndResourceSizes(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATEHEAP_0001 *pHeap,
    CONST D3D12DDIARG_CREATERESOURCE_0003 *pRes)
{
    D3D12DDI_HEAP_AND_RESOURCE_SIZES sz;
    (void)hDevice;
    sz.Heap     = pHeap ? sizeof(MaliD3D12Heap) : 0u;
    sz.Resource = pRes  ? sizeof(MaliD3D12Resource) : 0u;
    return sz;
}

HRESULT APIENTRY MaliD3D12CreateHeapAndResource(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATEHEAP_0001 *pHeap, D3D12DDI_HHEAP hHeap,
    D3D12DDI_HRTRESOURCE hRTRes, CONST D3D12DDIARG_CREATERESOURCE_0003 *pRes,
    CONST D3D12DDI_CLEAR_VALUES *pClear, D3D12DDI_HRESOURCE hRes)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    if (!dev || !dev->bridge)
        return E_INVALIDARG;

    MaliD3D12Heap *heap = (pHeap && hHeap.pDrvPrivate) ? (MaliD3D12Heap *)hHeap.pDrvPrivate : NULL;
    MaliD3D12Resource *res = (pRes && hRes.pDrvPrivate) ? (MaliD3D12Resource *)hRes.pDrvPrivate : NULL;

    uint32_t pitch = 0u;
    uint64_t res_bytes = pRes ? CalcD3D12ResourceSize(pRes, &pitch) : 0ull;
    uint64_t alloc_bytes = 0ull;
    if (pHeap && pHeap->ByteSize)
        alloc_bytes = pHeap->ByteSize;
    if (res_bytes > alloc_bytes)
        alloc_bytes = res_bytes;
    if (alloc_bytes == 0ull)
        alloc_bytes = MALI_GPU_PAGE_SIZE;

    if (heap) {
        memset(heap, 0, sizeof(*heap));
        heap->dev = dev;
        heap->rt_resource = hRTRes.handle;
        heap->desc = *pHeap;
        heap->resident = true;

        bool shared_primary =
            ((pHeap->Flags & (D3D12DDI_HEAP_FLAG_PRIMARY | D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE)) != 0u) &&
            pRes && pRes->ResourceType == D3D12DDI_RT_TEXTURE2D &&
            MaliDxgiIsWddmSharedSurfaceFormat((uint32_t)pRes->Format);
        bool ok = false;
        if (shared_primary) {
            ok = MaliWddmRuntimeAllocSurface(&dev->rt_ctx, hRTRes.handle,
                                             (uint32_t)pRes->Width, pRes->Height,
                                             (uint32_t)pRes->Format,
                                             (pHeap->Flags & D3D12DDI_HEAP_FLAG_PRIMARY) != 0u,
                                             true, &heap->bo);
            if (!ok) {
                ok = MaliGpuBridgeAllocSharedSurface(
                    dev->bridge, (uint32_t)pRes->Width, pRes->Height, (uint32_t)pRes->Format, &heap->bo);
            }
        } else {
            uint32_t bo_flags = MALI_BO_FLAG_CPU_VISIBLE;
            if (pHeap->Flags & D3D12DDI_HEAP_FLAG_PRIMARY)
                bo_flags |= MALI_BO_FLAG_SCANOUT;
            ok = MaliGpuBridgeAllocBo(dev->bridge, alloc_bytes, bo_flags, &heap->bo);
        }
        if (!ok)
            return E_OUTOFMEMORY;
        heap->owns_bo = true;
    }

    if (res) {
        memset(res, 0, sizeof(*res));
        res->dev           = dev;
        res->heap          = heap;
        res->rt_resource   = hRTRes;
        res->desc          = *pRes;
        res->total_bytes   = res_bytes;
        res->row_pitch     = pitch;
        res->current_state = pRes->InitialResourceState;
        res->resident      = true;
        if (pClear) {
            res->clear_value     = *pClear;
            res->has_clear_value = true;
        }

        if (heap) {
            /* Committed resource shares the heap's GPU BO. */
            res->bo      = heap->bo;
            res->owns_bo = false;
            if (heap->bo.row_pitch)
                res->row_pitch = heap->bo.row_pitch;
        } else if (pRes->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate) {
            /* Placed resource reusing an existing heap/resource BO at offset. */
            MaliD3D12Resource *base =
                (MaliD3D12Resource *)pRes->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate;
            res->heap_offset = pRes->ReuseBufferGPUVA.BaseAddress.UMD.Offset;
            res->bo          = base->bo;
            res->bo.gpu_va   = base->bo.gpu_va + res->heap_offset;
            res->bo.cpu_va   = base->bo.cpu_va ? ((uint8_t *)base->bo.cpu_va + res->heap_offset) : NULL;
            res->owns_bo     = false;
        } else {
            /* Standalone resource without explicit heap. */
            if (!MaliGpuBridgeAllocBo(dev->bridge, res_bytes, MALI_BO_FLAG_CPU_VISIBLE, &res->bo))
                return E_OUTOFMEMORY;
            res->owns_bo = true;
        }
    }

    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyHeapAndResource(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap, D3D12DDI_HRESOURCE hRes)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12Resource *res = (MaliD3D12Resource *)hRes.pDrvPrivate;
    MaliD3D12Heap *heap = (MaliD3D12Heap *)hHeap.pDrvPrivate;

    if (res) {
        if (res->owns_bo && dev && dev->bridge && res->bo.handle) {
            if (res->bo.flags & MALI_BO_FLAG_RUNTIME_OWNED)
                MaliWddmRuntimeFreeSurface(&dev->rt_ctx, &res->bo, res->rt_resource.handle);
            else
                MaliGpuBridgeFreeBo(dev->bridge, &res->bo);
        }
        memset(res, 0, sizeof(*res));
    }
    if (heap) {
        if (heap->owns_bo && dev && dev->bridge && heap->bo.handle) {
            if (heap->bo.flags & MALI_BO_FLAG_RUNTIME_OWNED)
                MaliWddmRuntimeFreeSurface(&dev->rt_ctx, &heap->bo, heap->rt_resource);
            else
                MaliGpuBridgeFreeBo(dev->bridge, &heap->bo);
        }
        memset(heap, 0, sizeof(*heap));
    }
}

HRESULT APIENTRY MaliD3D12MapHeap(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap, VOID **ppData)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12Heap *heap = (MaliD3D12Heap *)hHeap.pDrvPrivate;
    if (!dev || !heap || !ppData)
        return E_INVALIDARG;
    if (dev->bridge && heap->bo.handle)
        MaliGpuBridgeSyncCpuRead(dev->bridge, heap->bo.handle, 0ull, heap->bo.size);
    heap->map_count++;
    *ppData = heap->bo.cpu_va;
    return heap->bo.cpu_va ? S_OK : E_FAIL;
}

VOID APIENTRY MaliD3D12UnmapHeap(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12Heap *heap = (MaliD3D12Heap *)hHeap.pDrvPrivate;
    if (!dev || !heap)
        return;
    if (dev->bridge && heap->bo.handle)
        MaliGpuBridgeMarkDirty(dev->bridge, heap->bo.handle, 0ull, heap->bo.size);
    if (heap->map_count > 0u)
        heap->map_count--;
}

D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY MaliD3D12CalcPrivateOpenedHeapAndResourceSizes(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_OPENHEAP_0003 *pOpen)
{
    D3D12DDI_HEAP_AND_RESOURCE_SIZES sz;
    (void)hDevice;
    (void)pOpen;
    sz.Heap     = sizeof(MaliD3D12Heap);
    sz.Resource = sizeof(MaliD3D12Resource);
    return sz;
}

HRESULT APIENTRY MaliD3D12OpenHeapAndResource(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_OPENHEAP_0003 *pOpen,
    D3D12DDI_HHEAP hHeap, D3D12DDI_HRTRESOURCE hRTRes, D3D12DDI_HRESOURCE hRes)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    if (!dev || !dev->bridge || !pOpen)
        return E_INVALIDARG;

    MaliD3D12Heap *heap = (MaliD3D12Heap *)hHeap.pDrvPrivate;
    MaliD3D12Resource *res = (MaliD3D12Resource *)hRes.pDrvPrivate;

    MaliGpuBo bo;
    memset(&bo, 0, sizeof(bo));
    if (!MaliGpuBridgeAllocBo(dev->bridge, MALI_GPU_PAGE_SIZE, MALI_BO_FLAG_CPU_VISIBLE, &bo))
        return E_OUTOFMEMORY;

    if (heap) {
        memset(heap, 0, sizeof(*heap));
        heap->dev      = dev;
        heap->bo       = bo;
        heap->owns_bo  = true;
        heap->resident = true;
    }
    if (res) {
        memset(res, 0, sizeof(*res));
        res->dev           = dev;
        res->heap          = heap;
        res->rt_resource   = hRTRes;
        res->bo            = bo;
        res->owns_bo       = (heap == NULL);
        res->total_bytes   = bo.size;
        res->current_state = pOpen->InitialResourceState;
        res->resident      = true;
    }
    return S_OK;
}

HRESULT APIENTRY MaliD3D12MakeResident(
    D3D12DDI_HDEVICE hDevice, D3D12DDIARG_MAKERESIDENT_0001 *pArgs)
{
    (void)hDevice;
    if (!pArgs)
        return E_INVALIDARG;
    for (UINT i = 0; i < pArgs->NumObjects; ++i) {
        if (pArgs->pObjects[i].Type == D3D12DDI_HT_HEAP && pArgs->pObjects[i].Handle)
            ((MaliD3D12Heap *)pArgs->pObjects[i].Handle)->resident = true;
        else if (pArgs->pObjects[i].Type == D3D12DDI_HT_0012_RESOURCE && pArgs->pObjects[i].Handle)
            ((MaliD3D12Resource *)pArgs->pObjects[i].Handle)->resident = true;
    }
    if (pArgs->pPagingFenceValue) {
        for (UINT i = 0; i < pArgs->NumAdapters; ++i)
            pArgs->pPagingFenceValue[i] = 1ull;
    }
    pArgs->WaitMask = 0u;
    return S_OK;
}

HRESULT APIENTRY MaliD3D12Evict(D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_EVICT *pArgs)
{
    (void)hDevice;
    if (!pArgs)
        return E_INVALIDARG;
    for (UINT i = 0; i < pArgs->NumObjects; ++i) {
        if (pArgs->pObjects[i].Type == D3D12DDI_HT_HEAP && pArgs->pObjects[i].Handle)
            ((MaliD3D12Heap *)pArgs->pObjects[i].Handle)->resident = false;
        else if (pArgs->pObjects[i].Type == D3D12DDI_HT_0012_RESOURCE && pArgs->pObjects[i].Handle)
            ((MaliD3D12Resource *)pArgs->pObjects[i].Handle)->resident = false;
    }
    return S_OK;
}

HRESULT APIENTRY MaliD3D12OfferResources(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_OFFERRESOURCES *pArgs)
{
    (void)hDevice;
    if (!pArgs)
        return E_INVALIDARG;
    for (UINT i = 0; i < pArgs->NumObjects; ++i) {
        if (pArgs->pObjects[i].Type == D3D12DDI_HT_HEAP && pArgs->pObjects[i].Handle)
            ((MaliD3D12Heap *)pArgs->pObjects[i].Handle)->offered = true;
        else if (pArgs->pObjects[i].Type == D3D12DDI_HT_0012_RESOURCE && pArgs->pObjects[i].Handle)
            ((MaliD3D12Resource *)pArgs->pObjects[i].Handle)->offered = true;
    }
    return S_OK;
}

HRESULT APIENTRY MaliD3D12ReclaimResources(
    D3D12DDI_HDEVICE hDevice, D3D12DDIARG_RECLAIMRESOURCES_0001 *pArgs)
{
    (void)hDevice;
    if (!pArgs)
        return E_INVALIDARG;
    for (UINT i = 0; i < pArgs->NumObjects; ++i) {
        if (pArgs->pObjects[i].Type == D3D12DDI_HT_HEAP && pArgs->pObjects[i].Handle)
            ((MaliD3D12Heap *)pArgs->pObjects[i].Handle)->offered = false;
        else if (pArgs->pObjects[i].Type == D3D12DDI_HT_0012_RESOURCE && pArgs->pObjects[i].Handle)
            ((MaliD3D12Resource *)pArgs->pObjects[i].Handle)->offered = false;
        if (pArgs->pDiscarded)
            pArgs->pDiscarded[i] = FALSE;
    }
    pArgs->WaitMask = 0u;
    return S_OK;
}

D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY MaliD3D12CheckResourceVirtualAddress(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HRESOURCE hRes)
{
    MaliD3D12Resource *res = (MaliD3D12Resource *)hRes.pDrvPrivate;
    (void)hDevice;
    return res ? res->bo.gpu_va : 0ull;
}

VOID APIENTRY MaliD3D12CheckResourceAllocationInfo(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATERESOURCE_0003 *pDesc,
    D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags, UINT64 align, UINT nodeMask,
    D3D12DDI_RESOURCE_ALLOCATION_INFO *pOut)
{
    (void)hDevice;
    (void)flags;
    (void)nodeMask;
    if (!pOut)
        return;
    memset(pOut, 0, sizeof(*pOut));
    uint32_t pitch = 0u;
    uint64_t bytes = CalcD3D12ResourceSize(pDesc, &pitch);
    uint64_t req_align = align ? align : 65536ull;
    if (pDesc && pDesc->ResourceType == D3D12DDI_RT_BUFFER && align == 0ull)
        req_align = 65536ull;
    pOut->ResourceDataSize      = (bytes + req_align - 1ull) & ~(req_align - 1ull);
    pOut->ResourceDataAlignment = req_align;
    pOut->Layout                = pDesc ? pDesc->Layout : D3D12DDI_TL_ROW_MAJOR;
}

VOID APIENTRY MaliD3D12CheckSubresourceInfo(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HRESOURCE hRes, UINT subres, D3D12DDI_SUBRESOURCE_INFO *pOut)
{
    MaliD3D12Resource *res = (MaliD3D12Resource *)hRes.pDrvPrivate;
    (void)hDevice;
    if (!pOut)
        return;
    memset(pOut, 0, sizeof(*pOut));
    if (!res)
        return;

    uint32_t mips = res->desc.MipLevels ? (uint32_t)res->desc.MipLevels : 1u;
    uint32_t mip  = subres % mips;
    uint32_t arr  = subres / mips;
    uint32_t w = (uint32_t)(res->desc.Width ? res->desc.Width : 1ull);
    uint32_t h = res->desc.Height ? res->desc.Height : 1u;
    uint32_t d = (res->desc.ResourceType == D3D12DDI_RT_TEXTURE3D) ? (uint32_t)(res->desc.DepthOrArraySize ? res->desc.DepthOrArraySize : 1u) : 1u;

    uint64_t off = 0ull;
    MaliSubresourceLayout cur;
    memset(&cur, 0, sizeof(cur));
    for (uint32_t m = 0; m <= mip; ++m) {
        MaliDxgiCalcSubresourceLayout((uint32_t)res->desc.Format, w, h, d, m, 64u, &cur);
        if (m < mip)
            off += (cur.total_bytes + 63ull) & ~63ull;
    }
    if (arr > 0u) {
        uint64_t slice_chain = MaliDxgiCalcResourceBytes((uint32_t)res->desc.Format, w, h, d, mips, 1u, 64u);
        off += (uint64_t)arr * slice_chain;
    }
    pOut->Offset      = off;
    pOut->RowStride   = cur.row_pitch ? cur.row_pitch : res->row_pitch;
    pOut->DepthStride = cur.slice_pitch;
}

VOID APIENTRY MaliD3D12CheckExistingResourceAllocationInfo(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HRESOURCE hRes,
    D3D12DDI_RESOURCE_ALLOCATION_INFO *pOut, D3DKMT_HANDLE *phAlloc)
{
    MaliD3D12Resource *res = (MaliD3D12Resource *)hRes.pDrvPrivate;
    (void)hDevice;
    if (pOut) {
        memset(pOut, 0, sizeof(*pOut));
        if (res) {
            pOut->ResourceDataSize      = res->total_bytes;
            pOut->ResourceDataAlignment = MALI_GPU_PAGE_SIZE;
            pOut->Layout                = res->desc.Layout;
        }
    }
    if (phAlloc)
        *phAlloc = res ? res->bo.handle : 0u;
}

D3DKMT_HANDLE APIENTRY MaliD3D12CheckResourceAllocationHandle(
    D3D12DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hRes)
{
    MaliD3D12Resource *res = (MaliD3D12Resource *)hRes.pDrvPrivate;
    (void)hDevice;
    return res ? res->bo.handle : 0u;
}
