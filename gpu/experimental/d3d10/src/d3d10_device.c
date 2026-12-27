/* SPDX-License-Identifier: MIT */
/*
 * d3d10_device.c - Device lifecycle, DDI table wiring (10.0 & 10.1), Flush, and format/MSAA caps.
 */
#include "d3d10_modules.h"
#include <string.h>

static void PopulateD3D10Funcs(D3D10DDI_DEVICEFUNCS *f)
{
    memset(f, 0, sizeof(*f));
    f->pfnDefaultConstantBufferUpdateSubresourceUP = MaliD3D10ResourceUpdateSubresourceUP;
    f->pfnVsSetConstantBuffers                     = MaliD3D10VsSetCbs;
    f->pfnPsSetShaderResources                     = MaliD3D10PsSetSrvs;
    f->pfnPsSetShader                              = MaliD3D10PsSetShader;
    f->pfnPsSetSamplers                            = MaliD3D10PsSetSamplers;
    f->pfnVsSetShader                              = MaliD3D10VsSetShader;
    f->pfnDrawIndexed                              = MaliD3D10DrawIndexed;
    f->pfnDraw                                     = MaliD3D10Draw;
    f->pfnDynamicIABufferMapNoOverwrite            = MaliD3D10ResourceMap;
    f->pfnDynamicIABufferUnmap                     = MaliD3D10ResourceUnmap;
    f->pfnDynamicConstantBufferMapDiscard          = MaliD3D10ResourceMap;
    f->pfnDynamicIABufferMapDiscard                = MaliD3D10ResourceMap;
    f->pfnDynamicConstantBufferUnmap               = MaliD3D10ResourceUnmap;
    f->pfnPsSetConstantBuffers                     = MaliD3D10PsSetCbs;
    f->pfnIaSetInputLayout                         = MaliD3D10IaSetInputLayout;
    f->pfnIaSetVertexBuffers                       = MaliD3D10IaSetVertexBuffers;
    f->pfnIaSetIndexBuffer                         = MaliD3D10IaSetIndexBuffer;

    f->pfnDrawIndexedInstanced                     = MaliD3D10DrawIndexedInstanced;
    f->pfnDrawInstanced                            = MaliD3D10DrawInstanced;
    f->pfnDynamicResourceMapDiscard                = MaliD3D10ResourceMap;
    f->pfnDynamicResourceUnmap                     = MaliD3D10ResourceUnmap;
    f->pfnGsSetConstantBuffers                     = MaliD3D10GsSetCbs;
    f->pfnGsSetShader                              = MaliD3D10GsSetShader;
    f->pfnIaSetTopology                            = MaliD3D10IaSetTopology;
    f->pfnStagingResourceMap                       = MaliD3D10ResourceMap;
    f->pfnStagingResourceUnmap                     = MaliD3D10ResourceUnmap;
    f->pfnVsSetShaderResources                     = MaliD3D10VsSetSrvs;
    f->pfnVsSetSamplers                            = MaliD3D10VsSetSamplers;
    f->pfnGsSetShaderResources                     = MaliD3D10GsSetSrvs;
    f->pfnGsSetSamplers                            = MaliD3D10GsSetSamplers;
    f->pfnSetRenderTargets                         = MaliD3D10SetRenderTargets;
    f->pfnShaderResourceViewReadAfterWriteHazard   = MaliD3D10SrvReadAfterWriteHazard;
    f->pfnResourceReadAfterWriteHazard             = MaliD3D10ResourceReadAfterWriteHazard;
    f->pfnSetBlendState                            = MaliD3D10SetBlendState;
    f->pfnSetDepthStencilState                     = MaliD3D10SetDsState;
    f->pfnSetRasterizerState                       = MaliD3D10SetRsState;
    f->pfnQueryEnd                                 = MaliD3D10QueryEnd;
    f->pfnQueryBegin                               = MaliD3D10QueryBegin;
    f->pfnResourceCopyRegion                       = MaliD3D10ResourceCopyRegion;
    f->pfnResourceUpdateSubresourceUP              = MaliD3D10ResourceUpdateSubresourceUP;
    f->pfnSoSetTargets                             = MaliD3D10SoSetTargets;
    f->pfnDrawAuto                                 = MaliD3D10DrawAuto;
    f->pfnSetViewports                             = MaliD3D10SetViewports;
    f->pfnSetScissorRects                          = MaliD3D10SetScissorRects;
    f->pfnClearRenderTargetView                    = MaliD3D10ClearRtv;
    f->pfnClearDepthStencilView                    = MaliD3D10ClearDsv;
    f->pfnSetPredication                           = MaliD3D10SetPredication;
    f->pfnQueryGetData                             = MaliD3D10QueryGetData;
    f->pfnFlush                                    = MaliD3D10Flush;
    f->pfnGenMips                                  = MaliD3D10GenMips;
    f->pfnResourceCopy                             = MaliD3D10ResourceCopy;
    f->pfnResourceResolveSubresource               = MaliD3D10ResourceResolveSubresource;

    f->pfnResourceMap                              = MaliD3D10ResourceMap;
    f->pfnResourceUnmap                            = MaliD3D10ResourceUnmap;
    f->pfnResourceIsStagingBusy                    = MaliD3D10ResourceIsStagingBusy;
    f->pfnRelocateDeviceFuncs                      = MaliD3D10RelocateDeviceFuncs;
    f->pfnCalcPrivateResourceSize                  = MaliD3D10CalcPrivateResourceSize;
    f->pfnCalcPrivateOpenedResourceSize            = MaliD3D10CalcPrivateOpenedResourceSize;
    f->pfnCreateResource                           = MaliD3D10CreateResource;
    f->pfnOpenResource                             = MaliD3D10OpenResource;
    f->pfnDestroyResource                          = MaliD3D10DestroyResource;
    f->pfnCalcPrivateShaderResourceViewSize        = MaliD3D10CalcPrivateSrvSize;
    f->pfnCreateShaderResourceView                 = MaliD3D10CreateSrv;
    f->pfnDestroyShaderResourceView                = MaliD3D10DestroySrv;
    f->pfnCalcPrivateRenderTargetViewSize          = MaliD3D10CalcPrivateRtvSize;
    f->pfnCreateRenderTargetView                   = MaliD3D10CreateRtv;
    f->pfnDestroyRenderTargetView                  = MaliD3D10DestroyRtv;
    f->pfnCalcPrivateDepthStencilViewSize          = MaliD3D10CalcPrivateDsvSize;
    f->pfnCreateDepthStencilView                   = MaliD3D10CreateDsv;
    f->pfnDestroyDepthStencilView                  = MaliD3D10DestroyDsv;
    f->pfnCalcPrivateElementLayoutSize             = MaliD3D10CalcPrivateElementLayoutSize;
    f->pfnCreateElementLayout                      = MaliD3D10CreateElementLayout;
    f->pfnDestroyElementLayout                     = MaliD3D10DestroyElementLayout;
    f->pfnCalcPrivateBlendStateSize                = MaliD3D10CalcPrivateBlendStateSize;
    f->pfnCreateBlendState                         = MaliD3D10CreateBlendState;
    f->pfnDestroyBlendState                        = MaliD3D10DestroyBlendState;
    f->pfnCalcPrivateDepthStencilStateSize         = MaliD3D10CalcPrivateDsStateSize;
    f->pfnCreateDepthStencilState                  = MaliD3D10CreateDsState;
    f->pfnDestroyDepthStencilState                 = MaliD3D10DestroyDsState;
    f->pfnCalcPrivateRasterizerStateSize           = MaliD3D10CalcPrivateRsStateSize;
    f->pfnCreateRasterizerState                    = MaliD3D10CreateRsState;
    f->pfnDestroyRasterizerState                   = MaliD3D10DestroyRsState;
    f->pfnCalcPrivateShaderSize                    = MaliD3D10CalcPrivateShaderSize;
    f->pfnCreateVertexShader                       = MaliD3D10CreateVs;
    f->pfnCreateGeometryShader                     = MaliD3D10CreateGs;
    f->pfnCreatePixelShader                        = MaliD3D10CreatePs;
    f->pfnCalcPrivateGeometryShaderWithStreamOutput= MaliD3D10CalcPrivateGsWithSoSize;
    f->pfnCreateGeometryShaderWithStreamOutput     = MaliD3D10CreateGsWithSo;
    f->pfnDestroyShader                            = MaliD3D10DestroyShader;
    f->pfnCalcPrivateSamplerSize                   = MaliD3D10CalcPrivateSamplerSize;
    f->pfnCreateSampler                            = MaliD3D10CreateSampler;
    f->pfnDestroySampler                           = MaliD3D10DestroySampler;
    f->pfnCalcPrivateQuerySize                     = MaliD3D10CalcPrivateQuerySize;
    f->pfnCreateQuery                              = MaliD3D10CreateQuery;
    f->pfnDestroyQuery                             = MaliD3D10DestroyQuery;
    f->pfnCheckFormatSupport                       = MaliD3D10CheckFormatSupport;
    f->pfnCheckMultisampleQualityLevels            = MaliD3D10CheckMultisampleQualityLevels;
    f->pfnCheckCounterInfo                         = MaliD3D10CheckCounterInfo;
    f->pfnCheckCounter                             = MaliD3D10CheckCounter;
    f->pfnDestroyDevice                            = MaliD3D10DestroyDevice;
    f->pfnSetTextFilterSize                        = MaliD3D10SetTextFilterSize;
}

static void PopulateD3D10_1Funcs(D3D10_1DDI_DEVICEFUNCS *f)
{
    D3D10DDI_DEVICEFUNCS base;
    PopulateD3D10Funcs(&base);
    memset(f, 0, sizeof(*f));
    memcpy(f, &base, sizeof(base));
    f->pfnRelocateDeviceFuncs               = MaliD3D10_1RelocateDeviceFuncs;
    f->pfnCalcPrivateShaderResourceViewSize = MaliD3D10_1CalcPrivateSrvSize;
    f->pfnCreateShaderResourceView          = MaliD3D10_1CreateSrv;
    f->pfnCalcPrivateBlendStateSize         = MaliD3D10_1CalcPrivateBlendStateSize;
    f->pfnCreateBlendState                  = MaliD3D10_1CreateBlendState;
    f->pfnResourceConvert                   = MaliD3D10ResourceCopy;
    f->pfnResourceConvertRegion             = MaliD3D10ResourceCopyRegion;
}

SIZE_T APIENTRY MaliD3D10CalcPrivateDeviceSize(D3D10DDI_HADAPTER hAdapter,
                                               const D3D10DDIARG_CALCPRIVATEDEVICESIZE *pData)
{
    (void)hAdapter;
    (void)pData;
    return sizeof(MaliD3D10Device);
}

HRESULT APIENTRY MaliD3D10CreateDevice(D3D10DDI_HADAPTER hAdapter,
                                       D3D10DDIARG_CREATEDEVICE *pCreateData)
{
    MaliD3D10Adapter *adapter = D3D10CastAdapter(hAdapter);
    if (!adapter || !pCreateData || !pCreateData->hDrvDevice.pDrvPrivate)
        return E_INVALIDARG;

    MaliD3D10Device *dev = D3D10CastDevice(pCreateData->hDrvDevice);
    memset(dev, 0, sizeof(*dev));
    dev->adapter = adapter;
    dev->bridge = adapter->bridge;
    dev->rt_device = pCreateData->hRTDevice;
    dev->rt_core_layer = pCreateData->hRTCoreLayer;
    dev->interface_version = pCreateData->Interface;
    dev->runtime_version = pCreateData->Version;
    dev->sample_mask = 0xFFFFFFFFu;
    if (pCreateData->pKTCallbacks)
        dev->kt_callbacks = *pCreateData->pKTCallbacks;
    MaliWddmRuntimeInit(&dev->rt_ctx, dev->bridge, pCreateData->hRTDevice.handle, pCreateData->pKTCallbacks, &adapter->scanout);
    if (pCreateData->pUMCallbacks)
        dev->um_callbacks = *pCreateData->pUMCallbacks;
    dev->dxgi_callbacks = pCreateData->DXGIBaseDDI.pDXGIBaseCallbacks;

    if (!MaliGpuBridgeAllocBo(dev->bridge, D3D10_MALI_CMD_BO_BYTES,
                              MALI_BO_FLAG_CPU_VISIBLE, &dev->cmd_bo)) {
        return E_OUTOFMEMORY;
    }
    if (!MaliV9BlitterInit(&dev->blitter, dev->bridge)) {
        MaliGpuBridgeFreeBo(dev->bridge, &dev->cmd_bo);
        return E_OUTOFMEMORY;
    }
    MaliShaderCacheInit(&dev->shader_cache, NULL);

    const bool is_10_1 =
        (pCreateData->Interface == D3D10_1_DDI_INTERFACE_VERSION) ||
        (pCreateData->Interface == D3D10_1_x_DDI_INTERFACE_VERSION) ||
        (pCreateData->Interface == D3D10_1_7_DDI_INTERFACE_VERSION);

    if (is_10_1 && pCreateData->p10_1DeviceFuncs)
        PopulateD3D10_1Funcs(pCreateData->p10_1DeviceFuncs);
    else if (pCreateData->pDeviceFuncs)
        PopulateD3D10Funcs(pCreateData->pDeviceFuncs);
    else {
        MaliGpuBridgeFreeBo(dev->bridge, &dev->cmd_bo);
        return E_INVALIDARG;
    }

    MaliD3D10FillDxgiFunctions(&pCreateData->DXGIBaseDDI, is_10_1);
    return S_OK;
}

VOID APIENTRY MaliD3D10DestroyDevice(D3D10DDI_HDEVICE hDevice)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    if (dev->bridge) {
        MaliWddmRuntimeDestroy(&dev->rt_ctx);
        MaliGpuBridgeDrain(dev->bridge, 5000u);
        MaliV9BlitterDestroy(&dev->blitter);
        if (dev->cmd_bo.handle)
            MaliGpuBridgeFreeBo(dev->bridge, &dev->cmd_bo);
    }
    MaliShaderCacheDestroy(&dev->shader_cache);
    memset(dev, 0, sizeof(*dev));
}

VOID APIENTRY MaliD3D10Flush(D3D10DDI_HDEVICE hDevice)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev || !dev->bridge)
        return;
    MaliGpuBridgeFlushBatch(dev->bridge);
    dev->flush_count++;
}

VOID APIENTRY MaliD3D10RelocateDeviceFuncs(D3D10DDI_HDEVICE hDevice, D3D10DDI_DEVICEFUNCS *pFuncs)
{
    (void)hDevice;
    if (pFuncs)
        PopulateD3D10Funcs(pFuncs);
}

VOID APIENTRY MaliD3D10_1RelocateDeviceFuncs(D3D10DDI_HDEVICE hDevice, D3D10_1DDI_DEVICEFUNCS *pFuncs)
{
    (void)hDevice;
    if (pFuncs)
        PopulateD3D10_1Funcs(pFuncs);
}

VOID APIENTRY MaliD3D10CheckFormatSupport(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format, UINT *pFormatCaps)
{
    (void)hDevice;
    if (pFormatCaps)
        *pFormatCaps = MaliDxgiFormatSupportD3D10((uint32_t)Format);
}

VOID APIENTRY MaliD3D10CheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format,
                                                     UINT SampleCount, UINT *pNumQualityLevels)
{
    (void)hDevice;
    if (!pNumQualityLevels)
        return;
    const MaliDxgiFormatInfo *info = MaliDxgiGetFormatInfo((uint32_t)Format);
    if (!info) {
        *pNumQualityLevels = 0u;
    } else if (SampleCount == 1u) {
        *pNumQualityLevels = 1u;
    } else if ((SampleCount == 2u || SampleCount == 4u) && (info->caps & MALI_FMT_CAP_MSAA_4X)) {
        *pNumQualityLevels = 1u;
    } else {
        *pNumQualityLevels = 0u;
    }
}

VOID APIENTRY MaliD3D10CheckCounterInfo(D3D10DDI_HDEVICE hDevice, D3D10DDI_COUNTER_INFO *pCounterInfo)
{
    (void)hDevice;
    if (!pCounterInfo)
        return;
    memset(pCounterInfo, 0, sizeof(*pCounterInfo));
}

VOID APIENTRY MaliD3D10CheckCounter(D3D10DDI_HDEVICE hDevice, D3D10DDI_QUERY Query,
                                    D3D10DDI_COUNTER_TYPE *pCounterType, UINT *pActiveCounters,
                                    LPSTR pName, UINT *pNameLength,
                                    LPSTR pUnits, UINT *pUnitsLength,
                                    LPSTR pDescription, UINT *pDescriptionLength)
{
    (void)Query; (void)pCounterType; (void)pActiveCounters;
    (void)pName; (void)pNameLength; (void)pUnits; (void)pUnitsLength;
    (void)pDescription; (void)pDescriptionLength;
    D3D10SetDeviceError(D3D10CastDevice(hDevice), DXGI_ERROR_UNSUPPORTED);
}

VOID APIENTRY MaliD3D10SetTextFilterSize(D3D10DDI_HDEVICE hDevice, UINT Width, UINT Height)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    dev->text_filter_width = Width;
    dev->text_filter_height = Height;
}
