/* SPDX-License-Identifier: MIT */
/*
 * d3d11_device.c - D3D11 / D3D11.1 device creation, DDI table wiring, Flush/Flush1, and caps.
 */
#include "d3d11_modules.h"
#include <stdlib.h>
#include <string.h>

VOID MaliD3D11PopulateFuncs11_0(D3D11DDI_DEVICEFUNCS *f)
{
    memset(f, 0, sizeof(*f));
    f->pfnDefaultConstantBufferUpdateSubresourceUP = MaliD3D11ResourceUpdateSubresourceUP;
    f->pfnVsSetConstantBuffers                     = MaliD3D11VsSetCbs;
    f->pfnPsSetShaderResources                     = MaliD3D11PsSetSrvs;
    f->pfnPsSetShader                              = MaliD3D11PsSetShader;
    f->pfnPsSetSamplers                            = MaliD3D11PsSetSamplers;
    f->pfnVsSetShader                              = MaliD3D11VsSetShader;
    f->pfnDrawIndexed                              = MaliD3D11DrawIndexed;
    f->pfnDraw                                     = MaliD3D11Draw;
    f->pfnDynamicIABufferMapNoOverwrite            = MaliD3D11ResourceMap;
    f->pfnDynamicIABufferUnmap                     = MaliD3D11ResourceUnmap;
    f->pfnDynamicConstantBufferMapDiscard          = MaliD3D11ResourceMap;
    f->pfnDynamicIABufferMapDiscard                = MaliD3D11ResourceMap;
    f->pfnDynamicConstantBufferUnmap               = MaliD3D11ResourceUnmap;
    f->pfnPsSetConstantBuffers                     = MaliD3D11PsSetCbs;
    f->pfnIaSetInputLayout                         = MaliD3D11IaSetInputLayout;
    f->pfnIaSetVertexBuffers                       = MaliD3D11IaSetVertexBuffers;
    f->pfnIaSetIndexBuffer                         = MaliD3D11IaSetIndexBuffer;

    f->pfnDrawIndexedInstanced                     = MaliD3D11DrawIndexedInstanced;
    f->pfnDrawInstanced                            = MaliD3D11DrawInstanced;
    f->pfnDynamicResourceMapDiscard                = MaliD3D11ResourceMap;
    f->pfnDynamicResourceUnmap                     = MaliD3D11ResourceUnmap;
    f->pfnGsSetConstantBuffers                     = MaliD3D11GsSetCbs;
    f->pfnGsSetShader                              = MaliD3D11GsSetShader;
    f->pfnIaSetTopology                            = MaliD3D11IaSetTopology;
    f->pfnStagingResourceMap                       = MaliD3D11ResourceMap;
    f->pfnStagingResourceUnmap                     = MaliD3D11ResourceUnmap;
    f->pfnVsSetShaderResources                     = MaliD3D11VsSetSrvs;
    f->pfnVsSetSamplers                            = MaliD3D11VsSetSamplers;
    f->pfnGsSetShaderResources                     = MaliD3D11GsSetSrvs;
    f->pfnGsSetSamplers                            = MaliD3D11GsSetSamplers;
    f->pfnSetRenderTargets                         = MaliD3D11SetRenderTargets;
    f->pfnShaderResourceViewReadAfterWriteHazard   = MaliD3D11SrvHazard;
    f->pfnResourceReadAfterWriteHazard             = MaliD3D11ResourceHazard;
    f->pfnSetBlendState                            = MaliD3D11SetBlend;
    f->pfnSetDepthStencilState                     = MaliD3D11SetDs;
    f->pfnSetRasterizerState                       = MaliD3D11SetRs;
    f->pfnQueryEnd                                 = MaliD3D11QueryEnd;
    f->pfnQueryBegin                               = MaliD3D11QueryBegin;
    f->pfnResourceCopyRegion                       = MaliD3D11ResourceCopyRegion;
    f->pfnResourceUpdateSubresourceUP              = MaliD3D11ResourceUpdateSubresourceUP;
    f->pfnSoSetTargets                             = MaliD3D11SoSetTargets;
    f->pfnDrawAuto                                 = MaliD3D11DrawAuto;
    f->pfnSetViewports                             = MaliD3D11SetViewports;
    f->pfnSetScissorRects                          = MaliD3D11SetScissors;
    f->pfnClearRenderTargetView                    = MaliD3D11ClearRtv;
    f->pfnClearDepthStencilView                    = MaliD3D11ClearDsv;
    f->pfnSetPredication                           = MaliD3D11SetPredication;
    f->pfnQueryGetData                             = MaliD3D11QueryGetData;
    f->pfnFlush                                    = MaliD3D11Flush;
    f->pfnGenMips                                  = MaliD3D11GenMips;
    f->pfnResourceCopy                             = MaliD3D11ResourceCopy;
    f->pfnResourceResolveSubresource               = MaliD3D11ResourceResolveSubresource;

    f->pfnResourceMap                              = MaliD3D11ResourceMap;
    f->pfnResourceUnmap                            = MaliD3D11ResourceUnmap;
    f->pfnResourceIsStagingBusy                    = MaliD3D11ResourceIsStagingBusy;
    f->pfnRelocateDeviceFuncs                      = MaliD3D11RelocateFuncs;
    f->pfnCalcPrivateResourceSize                  = MaliD3D11CalcPrivateResourceSize;
    f->pfnCalcPrivateOpenedResourceSize            = MaliD3D11CalcPrivateOpenedResourceSize;
    f->pfnCreateResource                           = MaliD3D11CreateResource;
    f->pfnOpenResource                             = MaliD3D11OpenResource;
    f->pfnDestroyResource                          = MaliD3D11DestroyResource;
    f->pfnCalcPrivateShaderResourceViewSize        = MaliD3D11CalcPrivateSrvSize;
    f->pfnCreateShaderResourceView                 = MaliD3D11CreateSrv;
    f->pfnDestroyShaderResourceView                = MaliD3D11DestroySrv;
    f->pfnCalcPrivateRenderTargetViewSize          = MaliD3D11CalcPrivateRtvSize;
    f->pfnCreateRenderTargetView                   = MaliD3D11CreateRtv;
    f->pfnDestroyRenderTargetView                  = MaliD3D11DestroyRtv;
    f->pfnCalcPrivateDepthStencilViewSize          = MaliD3D11CalcPrivateDsvSize;
    f->pfnCreateDepthStencilView                   = MaliD3D11CreateDsv;
    f->pfnDestroyDepthStencilView                  = MaliD3D11DestroyDsv;
    f->pfnCalcPrivateElementLayoutSize             = MaliD3D11CalcPrivateElementLayoutSize;
    f->pfnCreateElementLayout                      = MaliD3D11CreateElementLayout;
    f->pfnDestroyElementLayout                     = MaliD3D11DestroyElementLayout;
    f->pfnCalcPrivateBlendStateSize                = MaliD3D11CalcPrivateBlendSize;
    f->pfnCreateBlendState                         = MaliD3D11CreateBlend;
    f->pfnDestroyBlendState                        = MaliD3D11DestroyBlend;
    f->pfnCalcPrivateDepthStencilStateSize         = MaliD3D11CalcPrivateDsSize;
    f->pfnCreateDepthStencilState                  = MaliD3D11CreateDs;
    f->pfnDestroyDepthStencilState                 = MaliD3D11DestroyDs;
    f->pfnCalcPrivateRasterizerStateSize           = MaliD3D11CalcPrivateRsSize;
    f->pfnCreateRasterizerState                    = MaliD3D11CreateRs;
    f->pfnDestroyRasterizerState                   = MaliD3D11DestroyRs;
    f->pfnCalcPrivateShaderSize                    = MaliD3D11CalcPrivateShaderSize;
    f->pfnCreateVertexShader                       = MaliD3D11CreateVs;
    f->pfnCreateGeometryShader                     = MaliD3D11CreateGs;
    f->pfnCreatePixelShader                        = MaliD3D11CreatePs;
    f->pfnCalcPrivateGeometryShaderWithStreamOutput= MaliD3D11CalcPrivateGsWithSoSize;
    f->pfnCreateGeometryShaderWithStreamOutput     = MaliD3D11CreateGsWithSo;
    f->pfnDestroyShader                            = MaliD3D11DestroyShader;
    f->pfnCalcPrivateSamplerSize                   = MaliD3D11CalcPrivateSamplerSize;
    f->pfnCreateSampler                            = MaliD3D11CreateSampler;
    f->pfnDestroySampler                           = MaliD3D11DestroySampler;
    f->pfnCalcPrivateQuerySize                     = MaliD3D11CalcPrivateQuerySize;
    f->pfnCreateQuery                              = MaliD3D11CreateQuery;
    f->pfnDestroyQuery                             = MaliD3D11DestroyQuery;
    f->pfnCheckFormatSupport                       = MaliD3D11CheckFormatSupport;
    f->pfnCheckMultisampleQualityLevels            = MaliD3D11CheckMultisampleQualityLevels;
    f->pfnCheckCounterInfo                         = MaliD3D11CheckCounterInfo;
    f->pfnCheckCounter                             = MaliD3D11CheckCounter;
    f->pfnDestroyDevice                            = MaliD3D11DestroyDevice;
    f->pfnSetTextFilterSize                        = MaliD3D11SetTextFilterSize;
    f->pfnResourceConvert                          = MaliD3D11ResourceCopy;
    f->pfnResourceConvertRegion                    = MaliD3D11ResourceCopyRegion;

    /* D3D11.0 Compute / Tessellation / Indirect / Deferred Command List entries */
    f->pfnDrawIndexedInstancedIndirect             = MaliD3D11DrawIndexedInstancedIndirect;
    f->pfnDrawInstancedIndirect                    = MaliD3D11DrawInstancedIndirect;
    f->pfnCommandListExecute                       = MaliD3D11CommandListExecute;
    f->pfnHsSetShaderResources                     = MaliD3D11HsSetSrvs;
    f->pfnHsSetShader                              = MaliD3D11HsSetShader;
    f->pfnHsSetSamplers                            = MaliD3D11HsSetSamplers;
    f->pfnHsSetConstantBuffers                     = MaliD3D11HsSetCbs;
    f->pfnDsSetShaderResources                     = MaliD3D11DsSetSrvs;
    f->pfnDsSetShader                              = MaliD3D11DsSetShader;
    f->pfnDsSetSamplers                            = MaliD3D11DsSetSamplers;
    f->pfnDsSetConstantBuffers                     = MaliD3D11DsSetCbs;
    f->pfnCreateHullShader                         = MaliD3D11CreateHs;
    f->pfnCreateDomainShader                       = MaliD3D11CreateDomainShader;
    f->pfnCheckDeferredContextHandleSizes          = MaliD3D11CheckDeferredContextHandleSizes;
    f->pfnCalcDeferredContextHandleSize            = MaliD3D11CalcDeferredContextHandleSize;
    f->pfnCalcPrivateDeferredContextSize           = MaliD3D11CalcPrivateDeferredContextSize;
    f->pfnCreateDeferredContext                    = MaliD3D11CreateDeferredContext;
    f->pfnAbandonCommandList                       = MaliD3D11AbandonCommandList;
    f->pfnCalcPrivateCommandListSize               = MaliD3D11CalcPrivateCommandListSize;
    f->pfnCreateCommandList                        = MaliD3D11CreateCommandList;
    f->pfnDestroyCommandList                       = MaliD3D11DestroyCommandList;
    f->pfnCalcPrivateTessellationShaderSize        = MaliD3D11CalcPrivateTessShaderSize;
    f->pfnPsSetShaderWithIfaces                    = MaliD3D11PsSetShaderIfaces;
    f->pfnVsSetShaderWithIfaces                    = MaliD3D11VsSetShaderIfaces;
    f->pfnGsSetShaderWithIfaces                    = MaliD3D11GsSetShaderIfaces;
    f->pfnHsSetShaderWithIfaces                    = MaliD3D11HsSetShaderIfaces;
    f->pfnDsSetShaderWithIfaces                    = MaliD3D11DsSetShaderIfaces;
    f->pfnCsSetShaderWithIfaces                    = MaliD3D11CsSetShaderIfaces;
    f->pfnCreateComputeShader                      = MaliD3D11CreateCs;
    f->pfnCsSetShader                              = MaliD3D11CsSetShader;
    f->pfnCsSetShaderResources                     = MaliD3D11CsSetSrvs;
    f->pfnCsSetSamplers                            = MaliD3D11CsSetSamplers;
    f->pfnCsSetConstantBuffers                     = MaliD3D11CsSetCbs;
    f->pfnCalcPrivateUnorderedAccessViewSize       = MaliD3D11CalcPrivateUavSize;
    f->pfnCreateUnorderedAccessView                = MaliD3D11CreateUav;
    f->pfnDestroyUnorderedAccessView               = MaliD3D11DestroyUav;
    f->pfnClearUnorderedAccessViewUint             = MaliD3D11ClearUavUint;
    f->pfnClearUnorderedAccessViewFloat            = MaliD3D11ClearUavFloat;
    f->pfnCsSetUnorderedAccessViews                = MaliD3D11CsSetUavs;
    f->pfnDispatch                                 = MaliD3D11Dispatch;
    f->pfnDispatchIndirect                         = MaliD3D11DispatchIndirect;
    f->pfnSetResourceMinLOD                        = MaliD3D11SetResourceMinLOD;
    f->pfnCopyStructureCount                       = MaliD3D11CopyStructureCount;
    f->pfnRecycleCommandList                       = MaliD3D11RecycleCommandList;
    f->pfnRecycleCreateCommandList                 = MaliD3D11RecycleCreateCommandList;
    f->pfnRecycleCreateDeferredContext             = MaliD3D11RecycleCreateDeferredContext;
    f->pfnRecycleDestroyCommandList                = MaliD3D11DestroyCommandList;
}

VOID MaliD3D11PopulateFuncs11_1(D3D11_1DDI_DEVICEFUNCS *f)
{
    D3D11DDI_DEVICEFUNCS base;
    MaliD3D11PopulateFuncs11_0(&base);
    memset(f, 0, sizeof(*f));
    memcpy(f, &base, sizeof(base));

    /* Override signatures changed or added in D3D11.1 */
    f->pfnDefaultConstantBufferUpdateSubresourceUP = MaliD3D11_1ResourceUpdateSubresourceUP;
    f->pfnVsSetConstantBuffers                     = MaliD3D11_1VsSetCbs;
    f->pfnPsSetConstantBuffers                     = MaliD3D11_1PsSetCbs;
    f->pfnGsSetConstantBuffers                     = MaliD3D11_1GsSetCbs;
    f->pfnHsSetConstantBuffers                     = MaliD3D11_1HsSetCbs;
    f->pfnDsSetConstantBuffers                     = MaliD3D11_1DsSetCbs;
    f->pfnCsSetConstantBuffers                     = MaliD3D11_1CsSetCbs;
    f->pfnResourceCopyRegion                       = MaliD3D11_1ResourceCopyRegion;
    f->pfnResourceUpdateSubresourceUP              = MaliD3D11_1ResourceUpdateSubresourceUP;
    f->pfnFlush                                    = MaliD3D11_1Flush;
    f->pfnRelocateDeviceFuncs                      = MaliD3D11_1RelocateFuncs;
    f->pfnCalcPrivateBlendStateSize                = MaliD3D11_1CalcPrivateBlendSize;
    f->pfnCreateBlendState                         = MaliD3D11_1CreateBlend;
    f->pfnCalcPrivateRasterizerStateSize           = MaliD3D11_1CalcPrivateRsSize;
    f->pfnCreateRasterizerState                    = MaliD3D11_1CreateRs;
    f->pfnCalcPrivateShaderSize                    = MaliD3D11_1CalcPrivateShaderSize;
    f->pfnCreateVertexShader                       = MaliD3D11_1CreateVs;
    f->pfnCreateGeometryShader                     = MaliD3D11_1CreateGs;
    f->pfnCreatePixelShader                        = MaliD3D11_1CreatePs;
    f->pfnCalcPrivateGeometryShaderWithStreamOutput= MaliD3D11_1CalcPrivateGsWithSoSize;
    f->pfnCreateGeometryShaderWithStreamOutput     = MaliD3D11_1CreateGsWithSo;
    f->pfnCalcPrivateTessellationShaderSize        = MaliD3D11_1CalcPrivateTessShaderSize;
    f->pfnCreateHullShader                         = MaliD3D11_1CreateHs;
    f->pfnCreateDomainShader                       = MaliD3D11_1CreateDs;
    f->pfnResourceConvertRegion                    = MaliD3D11_1ResourceCopyRegion;

    f->pfnDiscard                                  = MaliD3D11_1Discard;
    f->pfnAssignDebugBinary                        = MaliD3D11_1AssignDebugBinary;
    f->pfnDynamicConstantBufferMapNoOverwrite      = MaliD3D11ResourceMap;
    f->pfnCheckDirectFlipSupport                   = MaliD3D11_1CheckDirectFlipSupport;
    f->pfnClearView                                = MaliD3D11_1ClearView;
}

SIZE_T APIENTRY MaliD3D11CalcPrivateDeviceSize(D3D10DDI_HADAPTER hAdapter,
                                               const D3D10DDIARG_CALCPRIVATEDEVICESIZE *pData)
{
    (void)hAdapter; (void)pData;
    return sizeof(MaliD3D11Device);
}

HRESULT APIENTRY MaliD3D11CreateDevice(D3D10DDI_HADAPTER hAdapter, D3D10DDIARG_CREATEDEVICE *pCreate)
{
    MaliD3D11Adapter *adapter = D3D11CastAdapter(hAdapter);
    if (!adapter || !pCreate || !pCreate->hDrvDevice.pDrvPrivate)
        return E_INVALIDARG;

    MaliD3D11Device *dev = D3D11CastDevice(pCreate->hDrvDevice);
    memset(dev, 0, sizeof(*dev));
    dev->adapter = adapter;
    dev->bridge = adapter->bridge;
    dev->rt_device = pCreate->hRTDevice;
    dev->rt_core_layer = pCreate->hRTCoreLayer;
    dev->interface_version = pCreate->Interface;
    dev->runtime_version = pCreate->Version;
    dev->sample_mask = 0xFFFFFFFFu;
    if (pCreate->pKTCallbacks)
        dev->kt_callbacks = *pCreate->pKTCallbacks;
    MaliWddmRuntimeInit(&dev->rt_ctx, dev->bridge, pCreate->hRTDevice.handle, pCreate->pKTCallbacks, &adapter->scanout);
    if (pCreate->p11UMCallbacks)
        dev->um_callbacks = *pCreate->p11UMCallbacks;
    dev->dxgi_callbacks = pCreate->DXGIBaseDDI.pDXGIBaseCallbacks;

    if (!MaliGpuBridgeAllocBo(dev->bridge, D3D11_MALI_CMD_BO_BYTES,
                              MALI_BO_FLAG_CPU_VISIBLE, &dev->cmd_bo)) {
        return E_OUTOFMEMORY;
    }
    if (!MaliV9BlitterInit(&dev->blitter, dev->bridge)) {
        MaliGpuBridgeFreeBo(dev->bridge, &dev->cmd_bo);
        return E_OUTOFMEMORY;
    }
    MaliShaderCacheInit(&dev->shader_cache, NULL);

    const bool is_11_1_plus =
        (pCreate->Interface == D3D11_1_DDI_INTERFACE_VERSION) ||
        (pCreate->Interface == D3DWDDM1_3_DDI_INTERFACE_VERSION) ||
        (pCreate->Interface == D3DWDDM2_0_DDI_INTERFACE_VERSION);

    if (is_11_1_plus && pCreate->p11_1DeviceFuncs)
        MaliD3D11PopulateFuncs11_1(pCreate->p11_1DeviceFuncs);
    else if (pCreate->p11DeviceFuncs)
        MaliD3D11PopulateFuncs11_0(pCreate->p11DeviceFuncs);
    else {
        MaliGpuBridgeFreeBo(dev->bridge, &dev->cmd_bo);
        return E_INVALIDARG;
    }

    MaliD3D11FillDxgiFunctions(&pCreate->DXGIBaseDDI, pCreate->Interface);
    return S_OK;
}

VOID APIENTRY MaliD3D11DestroyDevice(D3D10DDI_HDEVICE hDevice)
{
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    if (!dev)
        return;
    if (dev->is_deferred) {
        free(dev->deferred_ops);
        memset(dev, 0, sizeof(*dev));
        return;
    }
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

VOID APIENTRY MaliD3D11Flush(D3D10DDI_HDEVICE hDevice)
{
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    if (!dev || dev->is_deferred || !dev->bridge)
        return;
    MaliGpuBridgeFlushBatch(dev->bridge);
    dev->flush_count++;
}

BOOL APIENTRY MaliD3D11_1Flush(D3D10DDI_HDEVICE hDevice, UINT FlushFlags)
{
    (void)FlushFlags;
    MaliD3D11Flush(hDevice);
    return TRUE;
}

VOID APIENTRY MaliD3D11RelocateFuncs(D3D10DDI_HDEVICE hDevice, D3D11DDI_DEVICEFUNCS *pFuncs)
{
    (void)hDevice;
    if (pFuncs)
        MaliD3D11PopulateFuncs11_0(pFuncs);
}

VOID APIENTRY MaliD3D11_1RelocateFuncs(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_DEVICEFUNCS *pFuncs)
{
    (void)hDevice;
    if (pFuncs)
        MaliD3D11PopulateFuncs11_1(pFuncs);
}

VOID APIENTRY MaliD3D11CheckFormatSupport(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format, UINT *pCaps)
{
    (void)hDevice;
    if (pCaps)
        *pCaps = MaliDxgiFormatSupportD3D11((uint32_t)Format);
}

VOID APIENTRY MaliD3D11CheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format,
                                                     UINT SampleCount, UINT *pNumQualityLevels)
{
    (void)hDevice;
    if (!pNumQualityLevels)
        return;
    const MaliDxgiFormatInfo *info = MaliDxgiGetFormatInfo((uint32_t)Format);
    if (!info)
        *pNumQualityLevels = 0u;
    else if (SampleCount == 1u || ((SampleCount == 2u || SampleCount == 4u) && (info->caps & MALI_FMT_CAP_MSAA_4X)))
        *pNumQualityLevels = 1u;
    else
        *pNumQualityLevels = 0u;
}

VOID APIENTRY MaliD3D11CheckCounterInfo(D3D10DDI_HDEVICE hDevice, D3D10DDI_COUNTER_INFO *pInfo)
{
    (void)hDevice;
    if (pInfo)
        memset(pInfo, 0, sizeof(*pInfo));
}

VOID APIENTRY MaliD3D11CheckCounter(D3D10DDI_HDEVICE hDevice, D3D10DDI_QUERY Query,
                                    D3D10DDI_COUNTER_TYPE *pType, UINT *pActive,
                                    LPSTR pName, UINT *pNameLen,
                                    LPSTR pUnits, UINT *pUnitsLen,
                                    LPSTR pDesc, UINT *pDescLen)
{
    (void)Query; (void)pType; (void)pActive;
    (void)pName; (void)pNameLen; (void)pUnits; (void)pUnitsLen; (void)pDesc; (void)pDescLen;
    D3D11SetDeviceError(D3D11CastDevice(hDevice), DXGI_ERROR_UNSUPPORTED);
}

VOID APIENTRY MaliD3D11SetTextFilterSize(D3D10DDI_HDEVICE hDevice, UINT Width, UINT Height)
{
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    if (dev) {
        dev->text_filter_width = Width;
        dev->text_filter_height = Height;
    }
}

VOID APIENTRY MaliD3D11_1CheckDirectFlipSupport(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hRes1,
                                                D3D10DDI_HRESOURCE hRes2, UINT Flags, BOOL *pSupported)
{
    (void)hDevice; (void)hRes1; (void)hRes2; (void)Flags;
    if (pSupported)
        *pSupported = FALSE; /* Honest KMD cap: SupportDirectFlip = FALSE */
}
