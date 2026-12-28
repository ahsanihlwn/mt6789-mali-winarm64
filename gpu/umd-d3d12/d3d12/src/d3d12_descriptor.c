/* SPDX-License-Identifier: MIT */
/*
 * d3d12_descriptor.c - D3D12 Descriptor Heaps (CBV/SRV/UAV, Sampler, RTV, DSV),
 * CPU/GPU descriptor handle ranges, view creation, and CopyDescriptors.
 */
#include "d3d12_modules.h"
#include <stdlib.h>
#include <string.h>

SIZE_T APIENTRY MaliD3D12CalcPrivateDescriptorHeapSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *pDesc)
{
    (void)hDevice;
    (void)pDesc;
    return sizeof(MaliD3D12DescriptorHeap);
}

HRESULT APIENTRY MaliD3D12CreateDescriptorHeap(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *pDesc,
    D3D12DDI_HDESCRIPTORHEAP hHeap)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12DescriptorHeap *heap = (MaliD3D12DescriptorHeap *)hHeap.pDrvPrivate;
    if (!dev || !dev->bridge || !pDesc || !heap)
        return E_INVALIDARG;

    memset(heap, 0, sizeof(*heap));
    heap->dev             = dev;
    heap->type            = pDesc->Type;
    heap->num_descriptors = pDesc->NumDescriptors ? pDesc->NumDescriptors : 1u;
    heap->flags           = pDesc->Flags;
    heap->node_mask       = pDesc->NodeMask;

    uint64_t bytes = (uint64_t)heap->num_descriptors * MALI_D3D12_DESCRIPTOR_BYTES;
    if (pDesc->Flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) {
        if (!MaliGpuBridgeAllocBo(dev->bridge, bytes, MALI_BO_FLAG_CPU_VISIBLE, &heap->gpu_bo))
            return E_OUTOFMEMORY;
        heap->has_gpu_bo = true;
        heap->slots      = (MaliD3D12DescriptorSlot *)heap->gpu_bo.cpu_va;
        if (heap->slots)
            memset(heap->slots, 0, (size_t)bytes);
    } else {
        heap->slots = (MaliD3D12DescriptorSlot *)calloc(heap->num_descriptors, sizeof(MaliD3D12DescriptorSlot));
        if (!heap->slots)
            return E_OUTOFMEMORY;
    }
    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyDescriptorHeap(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HDESCRIPTORHEAP hHeap)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12DescriptorHeap *heap = (MaliD3D12DescriptorHeap *)hHeap.pDrvPrivate;
    if (!heap)
        return;
    if (heap->has_gpu_bo && dev && dev->bridge) {
        MaliGpuBridgeFreeBo(dev->bridge, &heap->gpu_bo);
    } else if (heap->slots) {
        free(heap->slots);
    }
    memset(heap, 0, sizeof(*heap));
}

UINT APIENTRY MaliD3D12GetDescriptorSizeInBytes(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
    (void)hDevice;
    (void)type;
    return MALI_D3D12_DESCRIPTOR_BYTES;
}

D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY MaliD3D12GetCPUDescriptorHandleForHeapStart(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HDESCRIPTORHEAP hHeap)
{
    MaliD3D12DescriptorHeap *heap = (MaliD3D12DescriptorHeap *)hHeap.pDrvPrivate;
    D3D12DDI_CPU_DESCRIPTOR_HANDLE out;
    (void)hDevice;
    out.ptr = (heap && heap->slots) ? (SIZE_T)(uintptr_t)heap->slots : 0u;
    return out;
}

D3D12DDI_GPU_DESCRIPTOR_HANDLE APIENTRY MaliD3D12GetGPUDescriptorHandleForHeapStart(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HDESCRIPTORHEAP hHeap)
{
    MaliD3D12DescriptorHeap *heap = (MaliD3D12DescriptorHeap *)hHeap.pDrvPrivate;
    D3D12DDI_GPU_DESCRIPTOR_HANDLE out;
    (void)hDevice;
    out.ptr = (heap && heap->has_gpu_bo) ? heap->gpu_bo.gpu_va : 0ull;
    return out;
}

VOID APIENTRY MaliD3D12CreateConstantBufferView(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    MaliD3D12DescriptorSlot *slot = (MaliD3D12DescriptorSlot *)(uintptr_t)dest.ptr;
    (void)hDevice;
    if (!slot)
        return;
    memset(slot, 0, sizeof(*slot));
    slot->entry.kind = MALI_D3D12_DESC_CBV;
    if (pDesc) {
        slot->entry.gpu_va     = pDesc->BufferLocation;
        slot->entry.size_bytes = pDesc->SizeInBytes;
    }
}

VOID APIENTRY MaliD3D12CreateShaderResourceView(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    MaliD3D12DescriptorSlot *slot = (MaliD3D12DescriptorSlot *)(uintptr_t)dest.ptr;
    (void)hDevice;
    if (!slot)
        return;
    memset(slot, 0, sizeof(*slot));
    slot->entry.kind = MALI_D3D12_DESC_SRV;
    if (pDesc) {
        MaliD3D12Resource *res = (MaliD3D12Resource *)pDesc->hDrvResource.pDrvPrivate;
        slot->entry.resource          = res;
        slot->entry.format            = pDesc->Format;
        slot->entry.dimension         = (uint32_t)pDesc->ResourceDimension;
        slot->entry.component_mapping = pDesc->Shader4ComponentMapping;
        if (res) {
            slot->entry.gpu_va     = res->bo.gpu_va;
            slot->entry.size_bytes = res->total_bytes;
        }
        if (pDesc->ResourceDimension == D3D12DDI_RD_BUFFER) {
            slot->entry.stride_or_filter = pDesc->Buffer.StructureByteStride;
            slot->entry.flags            = (uint32_t)pDesc->Buffer.Flags;
        } else if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE2D) {
            slot->entry.mip_slice   = pDesc->Tex2D.MostDetailedMip;
            slot->entry.first_array = pDesc->Tex2D.FirstArraySlice;
            slot->entry.array_size  = pDesc->Tex2D.ArraySize;
        }
    }
}

VOID APIENTRY MaliD3D12CreateUnorderedAccessView(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    MaliD3D12DescriptorSlot *slot = (MaliD3D12DescriptorSlot *)(uintptr_t)dest.ptr;
    (void)hDevice;
    if (!slot)
        return;
    memset(slot, 0, sizeof(*slot));
    slot->entry.kind = MALI_D3D12_DESC_UAV;
    if (pDesc) {
        MaliD3D12Resource *res = (MaliD3D12Resource *)pDesc->hDrvResource.pDrvPrivate;
        slot->entry.resource  = res;
        slot->entry.format    = pDesc->Format;
        slot->entry.dimension = (uint32_t)pDesc->ResourceDimension;
        if (res) {
            slot->entry.gpu_va     = res->bo.gpu_va;
            slot->entry.size_bytes = res->total_bytes;
        }
        if (pDesc->ResourceDimension == D3D12DDI_RD_BUFFER) {
            slot->entry.stride_or_filter = pDesc->Buffer.StructureByteStride;
            slot->entry.flags            = (uint32_t)pDesc->Buffer.Flags;
        } else if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE2D) {
            slot->entry.mip_slice   = pDesc->Tex2D.MipSlice;
            slot->entry.first_array = pDesc->Tex2D.FirstArraySlice;
            slot->entry.array_size  = pDesc->Tex2D.ArraySize;
        }
    }
}

VOID APIENTRY MaliD3D12CreateSampler(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_SAMPLER *pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    MaliD3D12DescriptorSlot *slot = (MaliD3D12DescriptorSlot *)(uintptr_t)dest.ptr;
    (void)hDevice;
    if (!slot)
        return;
    memset(slot, 0, sizeof(*slot));
    slot->entry.kind = MALI_D3D12_DESC_SAMPLER;
    if (pDesc && pDesc->pSamplerDesc) {
        slot->entry.stride_or_filter = (uint32_t)pDesc->pSamplerDesc->Filter;
        slot->entry.flags =
            ((uint32_t)pDesc->pSamplerDesc->AddressU & 0xFu) |
            (((uint32_t)pDesc->pSamplerDesc->AddressV & 0xFu) << 4) |
            (((uint32_t)pDesc->pSamplerDesc->AddressW & 0xFu) << 8) |
            (((uint32_t)pDesc->pSamplerDesc->MaxAnisotropy & 0xFFu) << 16);
    }
}

VOID APIENTRY MaliD3D12CreateRenderTargetView(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    MaliD3D12DescriptorSlot *slot = (MaliD3D12DescriptorSlot *)(uintptr_t)dest.ptr;
    (void)hDevice;
    if (!slot)
        return;
    memset(slot, 0, sizeof(*slot));
    slot->entry.kind = MALI_D3D12_DESC_RTV;
    if (pDesc) {
        MaliD3D12Resource *res = (MaliD3D12Resource *)pDesc->hDrvResource.pDrvPrivate;
        slot->entry.resource  = res;
        slot->entry.format    = pDesc->Format;
        slot->entry.dimension = (uint32_t)pDesc->ResourceDimension;
        if (res) {
            slot->entry.gpu_va     = res->bo.gpu_va;
            slot->entry.size_bytes = res->total_bytes;
        }
        if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE2D) {
            slot->entry.mip_slice   = pDesc->Tex2D.MipSlice;
            slot->entry.first_array = pDesc->Tex2D.FirstArraySlice;
            slot->entry.array_size  = pDesc->Tex2D.ArraySize;
        }
    }
}

VOID APIENTRY MaliD3D12CreateDepthStencilView(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    MaliD3D12DescriptorSlot *slot = (MaliD3D12DescriptorSlot *)(uintptr_t)dest.ptr;
    (void)hDevice;
    if (!slot)
        return;
    memset(slot, 0, sizeof(*slot));
    slot->entry.kind = MALI_D3D12_DESC_DSV;
    if (pDesc) {
        MaliD3D12Resource *res = (MaliD3D12Resource *)pDesc->hDrvResource.pDrvPrivate;
        slot->entry.resource  = res;
        slot->entry.format    = pDesc->Format;
        slot->entry.dimension = (uint32_t)pDesc->ResourceDimension;
        slot->entry.flags     = (uint32_t)pDesc->Flags;
        if (res) {
            slot->entry.gpu_va     = res->bo.gpu_va;
            slot->entry.size_bytes = res->total_bytes;
        }
        if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE2D) {
            slot->entry.mip_slice   = pDesc->Tex2D.MipSlice;
            slot->entry.first_array = pDesc->Tex2D.FirstArraySlice;
            slot->entry.array_size  = pDesc->Tex2D.ArraySize;
        }
    }
}

VOID APIENTRY MaliD3D12CopyDescriptorsSimple(
    D3D12DDI_HDEVICE hDevice, UINT numDescs,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dstStart, D3D12DDI_CPU_DESCRIPTOR_HANDLE srcStart,
    D3D12DDI_DESCRIPTOR_HEAP_TYPE heapType)
{
    (void)hDevice;
    (void)heapType;
    if (!numDescs || !dstStart.ptr || !srcStart.ptr)
        return;
    memmove((void *)(uintptr_t)dstStart.ptr, (const void *)(uintptr_t)srcStart.ptr,
            (size_t)numDescs * MALI_D3D12_DESCRIPTOR_BYTES);
}

VOID APIENTRY MaliD3D12CopyDescriptors(
    D3D12DDI_HDEVICE hDevice,
    UINT numDstRanges, CONST D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDstStarts, CONST UINT *pDstSizes,
    UINT numSrcRanges, CONST D3D12DDI_CPU_DESCRIPTOR_HANDLE *pSrcStarts, CONST UINT *pSrcSizes,
    D3D12DDI_DESCRIPTOR_HEAP_TYPE heapType)
{
    (void)hDevice;
    (void)heapType;
    if (!pDstStarts || !pSrcStarts)
        return;

    UINT di = 0u, doff = 0u;
    UINT si = 0u, soff = 0u;
    while (di < numDstRanges && si < numSrcRanges) {
        UINT dlen = pDstSizes ? pDstSizes[di] : 1u;
        UINT slen = pSrcSizes ? pSrcSizes[si] : 1u;
        if (doff >= dlen) { di++; doff = 0u; continue; }
        if (soff >= slen) { si++; soff = 0u; continue; }

        UINT drem = dlen - doff;
        UINT srem = slen - soff;
        UINT chunk = drem < srem ? drem : srem;

        uint8_t *dst = (uint8_t *)(uintptr_t)pDstStarts[di].ptr + (size_t)doff * MALI_D3D12_DESCRIPTOR_BYTES;
        const uint8_t *src = (const uint8_t *)(uintptr_t)pSrcStarts[si].ptr + (size_t)soff * MALI_D3D12_DESCRIPTOR_BYTES;
        if (pDstStarts[di].ptr && pSrcStarts[si].ptr)
            memmove(dst, src, (size_t)chunk * MALI_D3D12_DESCRIPTOR_BYTES);

        doff += chunk;
        soff += chunk;
    }
}
