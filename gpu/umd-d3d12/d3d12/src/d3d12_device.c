/* SPDX-License-Identifier: MIT */
/*
 * d3d12_device.c - D3D12 Device lifecycle, format/MSAA/node queries,
 * serialization stubs, and D3D12DDI_DEVICE_FUNCS_CORE_0003 table wiring.
 */
#include "d3d12_modules.h"
#include <string.h>

SIZE_T APIENTRY MaliD3D12CalcPrivateDeviceSize(
    D3D12DDI_HADAPTER hAdapter, CONST D3D12DDIARG_CALCPRIVATEDEVICESIZE *pArgs)
{
    (void)hAdapter;
    (void)pArgs;
    return sizeof(MaliD3D12Device);
}

HRESULT APIENTRY MaliD3D12CreateDevice(
    D3D12DDI_HADAPTER hAdapter, CONST D3D12DDIARG_CREATEDEVICE_0003 *pArgs)
{
    MaliD3D12Adapter *ad = (MaliD3D12Adapter *)hAdapter.pDrvPrivate;
    if (!ad || !pArgs || !pArgs->hDrvDevice.pDrvPrivate)
        return E_INVALIDARG;

    MaliD3D12Device *dev = (MaliD3D12Device *)pArgs->hDrvDevice.pDrvPrivate;
    memset(dev, 0, sizeof(*dev));
    dev->adapter           = ad;
    dev->bridge            = ad->bridge;
    dev->rt_device         = pArgs->hRTDevice;
    dev->interface_version = pArgs->Interface;
    dev->runtime_version   = pArgs->Version;
    dev->flags             = pArgs->Flags;
    if (pArgs->pKTCallbacks)
        dev->kt_callbacks = *pArgs->pKTCallbacks;
    MaliWddmRuntimeInit(&dev->rt_ctx, dev->bridge, pArgs->hRTDevice.handle, pArgs->pKTCallbacks, &ad->scanout);
    if (pArgs->p12UMCallbacks)
        dev->um_callbacks = *pArgs->p12UMCallbacks;
    if (!MaliV9BlitterInit(&dev->blitter, dev->bridge))
        return E_OUTOFMEMORY;
    MaliShaderCacheInit(&dev->shader_cache, NULL);
    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyDevice(D3D12DDI_HDEVICE hDevice)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    if (!dev)
        return;
    if (dev->bridge) {
        MaliWddmRuntimeDestroy(&dev->rt_ctx);
        MaliGpuBridgeFlushBatch(dev->bridge);
        MaliGpuBridgeDrain(dev->bridge, 3000u);
        MaliV9BlitterDestroy(&dev->blitter);
    }
    MaliShaderCacheDestroy(&dev->shader_cache);
    memset(dev, 0, sizeof(*dev));
}

static VOID APIENTRY MaliD3D12CheckFormatSupport(
    D3D12DDI_HDEVICE hDevice, DXGI_FORMAT format, UINT *pSupport)
{
    (void)hDevice;
    if (!pSupport)
        return;
    const MaliDxgiFormatInfo *info = MaliDxgiGetFormatInfo((uint32_t)format);
    if (!info) {
        *pSupport = 0u;
        return;
    }

    UINT bits = 0u;
    if (info->caps & MALI_FMT_CAP_TEXTURE)
        bits |= D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER;
    if (info->caps & MALI_FMT_CAP_RENDERABLE)
        bits |= D3D12DDI_FORMAT_SUPPORT_RENDERTARGET;
    if (info->caps & MALI_FMT_CAP_BLENDABLE)
        bits |= D3D12DDI_FORMAT_SUPPORT_BLENDABLE;
    if (info->caps & MALI_FMT_CAP_MSAA_4X)
        bits |= D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
    if (info->caps & MALI_FMT_CAP_VERTEX)
        bits |= D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
    if (info->caps & MALI_FMT_CAP_BUFFER)
        bits |= D3D12DDI_FORMAT_SUPPORT_BUFFER;
    if (info->caps & MALI_FMT_CAP_UAV_TYPED)
        bits |= D3D12DDI_FORMAT_SUPPORT_UAV_WRITES | D3D12DDI_FORMAT_SUPPORT_UAV_READS;
    if (info->caps & MALI_FMT_CAP_DISPLAY)
        bits |= D3D12DDI_FORMAT_SUPPORT_DISPLAY;
    *pSupport = bits;
}

static VOID APIENTRY MaliD3D12CheckMultisampleQualityLevels(
    D3D12DDI_HDEVICE hDevice, DXGI_FORMAT format, UINT sampleCount,
    D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags, UINT *pNumQualityLevels)
{
    (void)hDevice;
    if (!pNumQualityLevels)
        return;
    if (flags & D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_TILED_RESOURCE) {
        *pNumQualityLevels = 0u;
        return;
    }
    const MaliDxgiFormatInfo *info = MaliDxgiGetFormatInfo((uint32_t)format);
    if (!info) {
        *pNumQualityLevels = 0u;
        return;
    }
    if (sampleCount == 1u) {
        *pNumQualityLevels = 1u;
    } else if ((sampleCount == 2u || sampleCount == 4u) && (info->caps & MALI_FMT_CAP_MSAA_4X)) {
        *pNumQualityLevels = 1u;
    } else {
        *pNumQualityLevels = 0u;
    }
}

static VOID APIENTRY MaliD3D12GetMipPacking(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HRESOURCE hTiledResource,
    UINT *pNumPackedMips, UINT *pNumTilesForPackedMips)
{
    (void)hDevice;
    (void)hTiledResource;
    if (pNumPackedMips)
        *pNumPackedMips = 0u;
    if (pNumTilesForPackedMips)
        *pNumTilesForPackedMips = 0u;
}

static HRESULT APIENTRY MaliD3D12SerializeObject(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HANDLETYPE handleType,
    HANDLE hObject, SIZE_T *pBlobSize, const UINT **ppBlob)
{
    (void)hDevice;
    (void)handleType;
    (void)hObject;
    if (pBlobSize)
        *pBlobSize = 0u;
    if (ppBlob)
        *ppBlob = NULL;
    return E_NOTIMPL;
}

static VOID APIENTRY MaliD3D12DestroyObjectSerialization(
    D3D12DDI_HDEVICE hDevice, SIZE_T blobSize, CONST UINT *pBlob)
{
    (void)hDevice;
    (void)blobSize;
    (void)pBlob;
}

static SIZE_T APIENTRY MaliD3D12CalcPrivateDeserializedObjectSize(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HANDLETYPE handleType,
    SIZE_T blobSize, CONST UINT *pBlob)
{
    (void)hDevice;
    (void)handleType;
    (void)blobSize;
    (void)pBlob;
    return 0u;
}

static HRESULT APIENTRY MaliD3D12CreateDeserializedObject(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HANDLETYPE handleType,
    SIZE_T blobSize, CONST UINT *pBlob, VOID *hObject, VOID *hRTObject)
{
    (void)hDevice;
    (void)handleType;
    (void)blobSize;
    (void)pBlob;
    (void)hObject;
    (void)hRTObject;
    return E_NOTIMPL;
}

static UINT APIENTRY MaliD3D12GetImplicitPhysicalAdapterMask(D3D12DDI_HDEVICE hDevice)
{
    (void)hDevice;
    return 0x1u;
}

static UINT APIENTRY MaliD3D12GetPresentPrivateDriverDataSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_PRESENT_0001 *pPresent)
{
    (void)hDevice;
    (void)pPresent;
    return 0u;
}

static VOID APIENTRY MaliD3D12QueryNodeMap(
    D3D12DDI_HDEVICE hDevice, UINT numPhysicalAdapters, UINT *pMap)
{
    (void)hDevice;
    if (!pMap)
        return;
    for (UINT i = 0; i < numPhysicalAdapters; ++i)
        pMap[i] = i;
}

static HRESULT APIENTRY MaliD3D12RetrieveShaderComment(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HPIPELINESTATE hPSO,
    WCHAR *pBuffer, SIZE_T *pCharCount)
{
    static const WCHAR kTag[] = L"Mali-G57 Valhall v9 ExpD3D12";
    const SIZE_T needed = sizeof(kTag) / sizeof(kTag[0]);
    (void)hDevice;
    (void)hPSO;
    if (!pCharCount)
        return E_INVALIDARG;
    if (!pBuffer || *pCharCount < needed) {
        *pCharCount = needed;
        return pBuffer ? HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) : S_OK;
    }
    memcpy(pBuffer, kTag, sizeof(kTag));
    *pCharCount = needed;
    return S_OK;
}

VOID MaliD3D12FillDeviceCoreTable(D3D12DDI_DEVICE_FUNCS_CORE_0003 *t)
{
    if (!t)
        return;
    memset(t, 0, sizeof(*t));

    t->pfnCheckFormatSupport                       = MaliD3D12CheckFormatSupport;
    t->pfnCheckMultisampleQualityLevels            = MaliD3D12CheckMultisampleQualityLevels;
    t->pfnGetMipPacking                            = MaliD3D12GetMipPacking;

    t->pfnCalcPrivateElementLayoutSize             = MaliD3D12CalcPrivateElementLayoutSize;
    t->pfnCreateElementLayout                      = MaliD3D12CreateElementLayout;
    t->pfnDestroyElementLayout                     = MaliD3D12DestroyElementLayout;

    t->pfnCalcPrivateBlendStateSize                = MaliD3D12CalcPrivateBlendStateSize;
    t->pfnCreateBlendState                         = MaliD3D12CreateBlendState;
    t->pfnDestroyBlendState                        = MaliD3D12DestroyBlendState;

    t->pfnCalcPrivateDepthStencilStateSize         = MaliD3D12CalcPrivateDepthStencilStateSize;
    t->pfnCreateDepthStencilState                  = MaliD3D12CreateDepthStencilState;
    t->pfnDestroyDepthStencilState                 = MaliD3D12DestroyDepthStencilState;

    t->pfnCalcPrivateRasterizerStateSize           = MaliD3D12CalcPrivateRasterizerStateSize;
    t->pfnCreateRasterizerState                    = MaliD3D12CreateRasterizerState;
    t->pfnDestroyRasterizerState                   = MaliD3D12DestroyRasterizerState;

    t->pfnCalcPrivateShaderSize                    = MaliD3D12CalcPrivateShaderSize;
    t->pfnCreateVertexShader                       = MaliD3D12CreateVertexShader;
    t->pfnCreatePixelShader                        = MaliD3D12CreatePixelShader;
    t->pfnCreateGeometryShader                     = MaliD3D12CreateGeometryShader;
    t->pfnCreateComputeShader                      = MaliD3D12CreateComputeShader;

    t->pfnCalcPrivateGeometryShaderWithStreamOutput = MaliD3D12CalcPrivateGSWithSOSize;
    t->pfnCreateGeometryShaderWithStreamOutput     = MaliD3D12CreateGSWithSO;

    t->pfnCalcPrivateTessellationShaderSize        = MaliD3D12CalcPrivateTessShaderSize;
    t->pfnCreateHullShader                         = MaliD3D12CreateHullShader;
    t->pfnCreateDomainShader                       = MaliD3D12CreateDomainShader;

    t->pfnDestroyShader                            = MaliD3D12DestroyShader;

    t->pfnCalcPrivateCommandQueueSize              = MaliD3D12CalcPrivateCommandQueueSize;
    t->pfnCreateCommandQueue                       = MaliD3D12CreateCommandQueue;
    t->pfnDestroyCommandQueue                      = MaliD3D12DestroyCommandQueue;

    t->pfnCalcPrivateCommandAllocatorSize          = MaliD3D12CalcPrivateCommandAllocatorSize;
    t->pfnCreateCommandAllocator                   = MaliD3D12CreateCommandAllocator;
    t->pfnDestroyCommandAllocator                  = MaliD3D12DestroyCommandAllocator;
    t->pfnResetCommandAllocator                    = MaliD3D12ResetCommandAllocator;

    t->pfnCalcPrivatePipelineStateSize             = MaliD3D12CalcPrivatePipelineStateSize;
    t->pfnCreatePipelineState                      = MaliD3D12CreatePipelineState;
    t->pfnDestroyPipelineState                     = MaliD3D12DestroyPipelineState;

    t->pfnCalcPrivateCommandListSize               = MaliD3D12CalcPrivateCommandListSize;
    t->pfnCreateCommandList                        = MaliD3D12CreateCommandList;
    t->pfnDestroyCommandList                       = MaliD3D12DestroyCommandList;

    t->pfnCalcPrivateFenceSize                     = MaliD3D12CalcPrivateFenceSize;
    t->pfnCreateFence                              = MaliD3D12CreateFence;
    t->pfnDestroyFence                             = MaliD3D12DestroyFence;

    t->pfnCalcPrivateDescriptorHeapSize            = MaliD3D12CalcPrivateDescriptorHeapSize;
    t->pfnCreateDescriptorHeap                     = MaliD3D12CreateDescriptorHeap;
    t->pfnDestroyDescriptorHeap                    = MaliD3D12DestroyDescriptorHeap;
    t->pfnGetDescriptorSizeInBytes                 = MaliD3D12GetDescriptorSizeInBytes;
    t->pfnGetCPUDescriptorHandleForHeapStart       = MaliD3D12GetCPUDescriptorHandleForHeapStart;
    t->pfnGetGPUDescriptorHandleForHeapStart       = MaliD3D12GetGPUDescriptorHandleForHeapStart;
    t->pfnCreateShaderResourceView                 = MaliD3D12CreateShaderResourceView;
    t->pfnCreateConstantBufferView                 = MaliD3D12CreateConstantBufferView;
    t->pfnCreateSampler                            = MaliD3D12CreateSampler;
    t->pfnCreateUnorderedAccessView                = MaliD3D12CreateUnorderedAccessView;
    t->pfnCreateRenderTargetView                   = MaliD3D12CreateRenderTargetView;
    t->pfnCreateDepthStencilView                   = MaliD3D12CreateDepthStencilView;

    t->pfnCalcPrivateRootSignatureSize             = MaliD3D12CalcPrivateRootSignatureSize;
    t->pfnCreateRootSignature                      = MaliD3D12CreateRootSignature;
    t->pfnDestroyRootSignature                     = MaliD3D12DestroyRootSignature;

    t->pfnSerializeObject                          = MaliD3D12SerializeObject;
    t->pfnDestroyObjectSerialization               = MaliD3D12DestroyObjectSerialization;
    t->pfnCalcPrivateDeserializedObjectSize        = MaliD3D12CalcPrivateDeserializedObjectSize;
    t->pfnCreateDeserializedObject                 = MaliD3D12CreateDeserializedObject;

    t->pfnMapHeap                                  = MaliD3D12MapHeap;
    t->pfnUnmapHeap                                = MaliD3D12UnmapHeap;
    t->pfnCalcPrivateHeapAndResourceSizes          = MaliD3D12CalcPrivateHeapAndResourceSizes;
    t->pfnCreateHeapAndResource                    = MaliD3D12CreateHeapAndResource;
    t->pfnDestroyHeapAndResource                   = MaliD3D12DestroyHeapAndResource;

    t->pfnMakeResident                             = MaliD3D12MakeResident;
    t->pfnEvict                                    = MaliD3D12Evict;
    t->pfnCalcPrivateOpenedHeapAndResourceSizes    = MaliD3D12CalcPrivateOpenedHeapAndResourceSizes;
    t->pfnOpenHeapAndResource                      = MaliD3D12OpenHeapAndResource;

    t->pfnCopyDescriptors                          = MaliD3D12CopyDescriptors;
    t->pfnCopyDescriptorsSimple                    = MaliD3D12CopyDescriptorsSimple;

    t->pfnCalcPrivateQueryHeapSize                 = MaliD3D12CalcPrivateQueryHeapSize;
    t->pfnCreateQueryHeap                          = MaliD3D12CreateQueryHeap;
    t->pfnDestroyQueryHeap                         = MaliD3D12DestroyQueryHeap;

    t->pfnCalcPrivateCommandSignatureSize          = MaliD3D12CalcPrivateCommandSignatureSize;
    t->pfnCreateCommandSignature                   = MaliD3D12CreateCommandSignature;
    t->pfnDestroyCommandSignature                  = MaliD3D12DestroyCommandSignature;

    t->pfnCheckResourceVirtualAddress              = MaliD3D12CheckResourceVirtualAddress;
    t->pfnCheckResourceAllocationInfo              = MaliD3D12CheckResourceAllocationInfo;
    t->pfnCheckSubresourceInfo                     = MaliD3D12CheckSubresourceInfo;
    t->pfnCheckExistingResourceAllocationInfo      = MaliD3D12CheckExistingResourceAllocationInfo;

    t->pfnOfferResources                           = MaliD3D12OfferResources;
    t->pfnReclaimResources                         = MaliD3D12ReclaimResources;

    t->pfnGetImplicitPhysicalAdapterMask           = MaliD3D12GetImplicitPhysicalAdapterMask;
    t->pfnGetPresentPrivateDriverDataSize          = MaliD3D12GetPresentPrivateDriverDataSize;
    t->pfnQueryNodeMap                             = MaliD3D12QueryNodeMap;
    t->pfnRetrieveShaderComment                    = MaliD3D12RetrieveShaderComment;
    t->pfnCheckResourceAllocationHandle            = MaliD3D12CheckResourceAllocationHandle;
}
