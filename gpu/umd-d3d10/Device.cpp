/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * Device.cpp --
 *    Functions that provide the 3D device functionality.
 */


#include "Draw.h"
#include "DxgiFns.h"
#include "InputAssembly.h"
#include "OutputMerger.h"
#include "Query.h"
#include "Rasterizer.h"
#include "Resource.h"
#include "Shader.h"
#include "State.h"
#include "Format.h"

#include "Debug.h"

#include "util/u_sampler.h"
#include "util/u_framebuffer.h"

extern "C" void __cdecl mali_drm_close_wddm_sync(uint32_t sync_handle);


static void APIENTRY DestroyDevice(D3D10DDI_HDEVICE hDevice);
static void APIENTRY RelocateDeviceFuncs(D3D10DDI_HDEVICE hDevice,
                                __in struct D3D10DDI_DEVICEFUNCS *pDeviceFunctions);
static void APIENTRY RelocateDeviceFuncs1(D3D10DDI_HDEVICE hDevice,
                                __in struct D3D10_1DDI_DEVICEFUNCS *pDeviceFunctions);
static void APIENTRY RelocateDeviceFuncs11(D3D10DDI_HDEVICE hDevice,
                                __in struct D3D11DDI_DEVICEFUNCS *pDeviceFunctions);
static void APIENTRY Flush(D3D10DDI_HDEVICE hDevice);
static void APIENTRY CheckFormatSupport(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format,
                               __out UINT *pFormatCaps);
static void APIENTRY CheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice,
                                          DXGI_FORMAT Format,
                                          UINT SampleCount,
                                          __out UINT *pNumQualityLevels);
static void APIENTRY SetTextFilterSize(D3D10DDI_HDEVICE hDevice, UINT Width, UINT Height);


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateDeviceSize --
 *
 *    The CalcPrivateDeviceSize function determines the size of a memory
 *    region that the user-mode display driver requires from the Microsoft
 *    Direct3D runtime to store frequently-accessed data.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateDeviceSize(D3D10DDI_HADAPTER hAdapter,                          // IN
                      __in const D3D10DDIARG_CALCPRIVATEDEVICESIZE *pData) // IN
{
   return sizeof(Device);
}

/*
 * ----------------------------------------------------------------------
 *
 * CreateDevice --
 *
 *    The CreateDevice function creates a graphics context that is
 *    referenced in subsequent calls.
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
CreateDevice(D3D10DDI_HADAPTER hAdapter,                 // IN
             __in D3D10DDIARG_CREATEDEVICE *pCreateData) // IN
{
   LOG_ENTRYPOINT();

   if (0) {
      DebugPrintf("hAdapter = %p\n", hAdapter);
      DebugPrintf("pKTCallbacks = %p\n", pCreateData->pKTCallbacks);
      DebugPrintf("p10_1DeviceFuncs = %p\n", pCreateData->p10_1DeviceFuncs);
      DebugPrintf("hDrvDevice = %p\n", pCreateData->hDrvDevice);
      DebugPrintf("DXGIBaseDDI = %p\n", pCreateData->DXGIBaseDDI);
      DebugPrintf("hRTCoreLayer = %p\n", pCreateData->hRTCoreLayer);
      DebugPrintf("pUMCallbacks = %p\n", pCreateData->pUMCallbacks);
   }

   switch (pCreateData->Interface) {
   case D3D10_0_DDI_INTERFACE_VERSION:
   case D3D10_0_x_DDI_INTERFACE_VERSION:
   case D3D10_0_7_DDI_INTERFACE_VERSION:
#if SUPPORT_D3D10_1
   case D3D10_1_DDI_INTERFACE_VERSION:
   case D3D10_1_x_DDI_INTERFACE_VERSION:
   case D3D10_1_7_DDI_INTERFACE_VERSION:
#endif
#if SUPPORT_D3D11
   case D3D11_0_DDI_INTERFACE_VERSION:
   case D3D11_0_7_DDI_INTERFACE_VERSION:
#endif
      break;
   default:
      DebugPrintf("%s: unsupported interface version 0x%08x\n",
                  __func__, pCreateData->Interface);
      return E_FAIL;
   }

   Adapter *pAdapter = CastAdapter(hAdapter);

   Device *pDevice = CastDevice(pCreateData->hDrvDevice);
   memset(pDevice, 0, sizeof *pDevice);
   InitializeSRWLock(&pDevice->shared_paging_lock);

   struct pipe_screen *screen = pAdapter->screen;
   struct pipe_context *pipe = screen->context_create(screen, NULL, 0);
   if (!pipe) {
      fputs("MALI_D3D_DEVICE_INIT Gallium context creation failed\n", stderr);
      return E_OUTOFMEMORY;
   }
   pDevice->pipe = pipe;
   pDevice->cso = cso_create_context(pipe, CSO_NO_VBUF);
   if (!pDevice->cso) {
      fputs("MALI_D3D_DEVICE_INIT CSO creation failed\n", stderr);
      pipe->destroy(pipe);
      pDevice->pipe = NULL;
      return E_OUTOFMEMORY;
   }

   pDevice->empty_vs = CreateEmptyShader(pDevice, MESA_SHADER_VERTEX);
   pDevice->empty_fs = CreateEmptyShader(pDevice, MESA_SHADER_FRAGMENT);
   if (!pDevice->empty_vs || !pDevice->empty_fs) {
      fprintf(stderr, "MALI_D3D_DEVICE_INIT default shader creation failed vs=%u fs=%u\n",
              pDevice->empty_vs != NULL, pDevice->empty_fs != NULL);
      if (pDevice->empty_fs)
         DeleteEmptyShader(pDevice, MESA_SHADER_FRAGMENT, pDevice->empty_fs);
      if (pDevice->empty_vs)
         DeleteEmptyShader(pDevice, MESA_SHADER_VERTEX, pDevice->empty_vs);
      cso_unbind_context(pDevice->cso);
      cso_destroy_context(pDevice->cso);
      pipe->destroy(pipe);
      pDevice->pipe = NULL;
      pDevice->cso = NULL;
      pDevice->empty_vs = pDevice->empty_fs = NULL;
      return E_OUTOFMEMORY;
   }

   pipe->bind_vs_state(pipe, pDevice->empty_vs);
   pipe->bind_fs_state(pipe, pDevice->empty_fs);

   pDevice->max_dual_source_render_targets =
         screen->caps.max_dual_source_render_targets;

   pDevice->hRTCoreLayer = pCreateData->hRTCoreLayer;
   pDevice->hDevice = (HANDLE)pCreateData->hRTDevice.handle;
   pDevice->scanout = pAdapter->scanout;
   pDevice->KTCallbacks = *pCreateData->pKTCallbacks;
   pDevice->UMCallbacks = *pCreateData->pUMCallbacks;
   pDevice->pDXGIBaseCallbacks = pCreateData->DXGIBaseDDI.pDXGIBaseCallbacks;

   pDevice->draw_so_target = NULL;
   pDevice->velems_changed = true;

   if (0) {
      DebugPrintf("pDevice = %p\n", pDevice);
   }

   st_debug_parse();

   /*
    * Fill in the D3D10 / D3D10.1 / D3D11 DDI functions
    */
#if SUPPORT_D3D11
   if (pCreateData->Interface == D3D11_0_DDI_INTERFACE_VERSION ||
       pCreateData->Interface == D3D11_0_7_DDI_INTERFACE_VERSION) {
      D3D11DDI_DEVICEFUNCS *p11 = pCreateData->p11DeviceFuncs;
      p11->pfnDefaultConstantBufferUpdateSubresourceUP = ResourceUpdateSubResourceUP;
      p11->pfnVsSetConstantBuffers = VsSetConstantBuffers;
      p11->pfnPsSetShaderResources = PsSetShaderResources;
      p11->pfnPsSetShader = PsSetShader;
      p11->pfnPsSetSamplers = PsSetSamplers;
      p11->pfnVsSetShader = VsSetShader;
      p11->pfnDrawIndexed = DrawIndexed;
      p11->pfnDraw = Draw;
      p11->pfnDynamicIABufferMapNoOverwrite = ResourceMap;
      p11->pfnDynamicIABufferUnmap = ResourceUnmap;
      p11->pfnDynamicConstantBufferMapDiscard = ResourceMap;
      p11->pfnDynamicIABufferMapDiscard = ResourceMap;
      p11->pfnDynamicConstantBufferUnmap = ResourceUnmap;
      p11->pfnPsSetConstantBuffers = PsSetConstantBuffers;
      p11->pfnIaSetInputLayout = IaSetInputLayout;
      p11->pfnIaSetVertexBuffers = IaSetVertexBuffers;
      p11->pfnIaSetIndexBuffer = IaSetIndexBuffer;
      p11->pfnDrawIndexedInstanced = DrawIndexedInstanced;
      p11->pfnDrawInstanced = DrawInstanced;
      p11->pfnDynamicResourceMapDiscard = ResourceMap;
      p11->pfnDynamicResourceUnmap = ResourceUnmap;
      p11->pfnGsSetConstantBuffers = GsSetConstantBuffers;
      p11->pfnGsSetShader = GsSetShader;
      p11->pfnIaSetTopology = IaSetTopology;
      p11->pfnStagingResourceMap = ResourceMap;
      p11->pfnStagingResourceUnmap = ResourceUnmap;
      p11->pfnVsSetShaderResources = VsSetShaderResources;
      p11->pfnVsSetSamplers = VsSetSamplers;
      p11->pfnGsSetShaderResources = GsSetShaderResources;
      p11->pfnGsSetSamplers = GsSetSamplers;
      p11->pfnSetRenderTargets = SetRenderTargets11;
      p11->pfnShaderResourceViewReadAfterWriteHazard = ShaderResourceViewReadAfterWriteHazard;
      p11->pfnResourceReadAfterWriteHazard = ResourceReadAfterWriteHazard;
      p11->pfnSetBlendState = SetBlendState;
      p11->pfnSetDepthStencilState = SetDepthStencilState;
      p11->pfnSetRasterizerState = SetRasterizerState;
      p11->pfnQueryEnd = QueryEnd;
      p11->pfnQueryBegin = QueryBegin;
      p11->pfnResourceCopyRegion = ResourceCopyRegion;
      p11->pfnResourceUpdateSubresourceUP = ResourceUpdateSubResourceUP;
      p11->pfnSoSetTargets = SoSetTargets;
      p11->pfnDrawAuto = DrawAuto;
      p11->pfnSetViewports = SetViewports;
      p11->pfnSetScissorRects = SetScissorRects;
      p11->pfnClearRenderTargetView = ClearRenderTargetView;
      p11->pfnClearDepthStencilView = ClearDepthStencilView;
      p11->pfnSetPredication = SetPredication;
      p11->pfnQueryGetData = QueryGetData;
      p11->pfnFlush = Flush;
      p11->pfnGenMips = GenMips;
      p11->pfnResourceCopy = ResourceCopy;
      p11->pfnResourceResolveSubresource = ResourceResolveSubResource;
      p11->pfnResourceMap = ResourceMap;
      p11->pfnResourceUnmap = ResourceUnmap;
      p11->pfnResourceIsStagingBusy = ResourceIsStagingBusy;
      p11->pfnRelocateDeviceFuncs = RelocateDeviceFuncs11;
      p11->pfnCalcPrivateResourceSize = CalcPrivateResourceSize11;
      p11->pfnCalcPrivateOpenedResourceSize = CalcPrivateOpenedResourceSize;
      p11->pfnCreateResource = CreateResource11;
      p11->pfnOpenResource = OpenResource;
      p11->pfnDestroyResource = DestroyResource;
      p11->pfnCalcPrivateShaderResourceViewSize = CalcPrivateShaderResourceViewSize11;
      p11->pfnCreateShaderResourceView = CreateShaderResourceView11;
      p11->pfnDestroyShaderResourceView = DestroyShaderResourceView;
      p11->pfnCalcPrivateRenderTargetViewSize = CalcPrivateRenderTargetViewSize;
      p11->pfnCreateRenderTargetView = CreateRenderTargetView;
      p11->pfnDestroyRenderTargetView = DestroyRenderTargetView;
      p11->pfnCalcPrivateDepthStencilViewSize = CalcPrivateDepthStencilViewSize11;
      p11->pfnCreateDepthStencilView = CreateDepthStencilView11;
      p11->pfnDestroyDepthStencilView = DestroyDepthStencilView;
      p11->pfnCalcPrivateElementLayoutSize = CalcPrivateElementLayoutSize;
      p11->pfnCreateElementLayout = CreateElementLayout;
      p11->pfnDestroyElementLayout = DestroyElementLayout;
      p11->pfnCalcPrivateBlendStateSize = CalcPrivateBlendStateSize1;
      p11->pfnCreateBlendState = CreateBlendState1;
      p11->pfnDestroyBlendState = DestroyBlendState;
      p11->pfnCalcPrivateDepthStencilStateSize = CalcPrivateDepthStencilStateSize;
      p11->pfnCreateDepthStencilState = CreateDepthStencilState;
      p11->pfnDestroyDepthStencilState = DestroyDepthStencilState;
      p11->pfnCalcPrivateRasterizerStateSize = CalcPrivateRasterizerStateSize;
      p11->pfnCreateRasterizerState = CreateRasterizerState;
      p11->pfnDestroyRasterizerState = DestroyRasterizerState;
      p11->pfnCalcPrivateShaderSize = CalcPrivateShaderSize;
      p11->pfnCreateVertexShader = CreateVertexShader;
      p11->pfnCreateGeometryShader = CreateGeometryShader;
      p11->pfnCreatePixelShader = CreatePixelShader;
      p11->pfnCalcPrivateGeometryShaderWithStreamOutput = CalcPrivateGeometryShaderWithStreamOutput11;
      p11->pfnCreateGeometryShaderWithStreamOutput = CreateGeometryShaderWithStreamOutput11;
      p11->pfnDestroyShader = DestroyShader;
      p11->pfnCalcPrivateSamplerSize = CalcPrivateSamplerSize;
      p11->pfnCreateSampler = CreateSampler;
      p11->pfnDestroySampler = DestroySampler;
      p11->pfnCalcPrivateQuerySize = CalcPrivateQuerySize;
      p11->pfnCreateQuery = CreateQuery;
      p11->pfnDestroyQuery = DestroyQuery;
      p11->pfnCheckFormatSupport = CheckFormatSupport;
      p11->pfnCheckMultisampleQualityLevels = CheckMultisampleQualityLevels;
      p11->pfnCheckCounterInfo = CheckCounterInfo;
      p11->pfnCheckCounter = CheckCounter;
      p11->pfnDestroyDevice = DestroyDevice;
      p11->pfnSetTextFilterSize = SetTextFilterSize;
      p11->pfnResourceConvert = ResourceCopy;
      p11->pfnResourceConvertRegion = ResourceCopyRegion;
      p11->pfnDrawIndexedInstancedIndirect = DrawIndexedInstancedIndirect11;
      p11->pfnDrawInstancedIndirect = DrawInstancedIndirect11;
      p11->pfnHsSetShaderResources = StubSetShaderResources;
      p11->pfnHsSetShader = StubSetShader;
      p11->pfnHsSetSamplers = StubSetSamplers;
      p11->pfnHsSetConstantBuffers = StubSetConstantBuffers;
      p11->pfnDsSetShaderResources = StubSetShaderResources;
      p11->pfnDsSetShader = StubSetShader;
      p11->pfnDsSetSamplers = StubSetSamplers;
      p11->pfnDsSetConstantBuffers = StubSetConstantBuffers;
      p11->pfnCreateHullShader = CreateHullShader11;
      p11->pfnCreateDomainShader = CreateDomainShader11;
      p11->pfnCalcPrivateTessellationShaderSize = CalcPrivateTessellationShaderSize11;
      p11->pfnPsSetShaderWithIfaces = PsSetShaderWithIfaces;
      p11->pfnVsSetShaderWithIfaces = VsSetShaderWithIfaces;
      p11->pfnGsSetShaderWithIfaces = GsSetShaderWithIfaces;
      p11->pfnHsSetShaderWithIfaces = StubSetShaderWithIfaces;
      p11->pfnDsSetShaderWithIfaces = StubSetShaderWithIfaces;
      p11->pfnCsSetShaderWithIfaces = StubSetShaderWithIfaces;
      p11->pfnCreateComputeShader = CreateComputeShader11;
      p11->pfnCsSetShader = StubSetShader;
      p11->pfnCsSetShaderResources = StubSetShaderResources;
      p11->pfnCsSetSamplers = StubSetSamplers;
      p11->pfnCsSetConstantBuffers = StubSetConstantBuffers;
      p11->pfnCalcPrivateUnorderedAccessViewSize = CalcPrivateUnorderedAccessViewSize11;
      p11->pfnCreateUnorderedAccessView = CreateUnorderedAccessView11;
      p11->pfnDestroyUnorderedAccessView = DestroyUnorderedAccessView11;
      p11->pfnClearUnorderedAccessViewUint = ClearUnorderedAccessViewUint11;
      p11->pfnClearUnorderedAccessViewFloat = ClearUnorderedAccessViewFloat11;
      p11->pfnCsSetUnorderedAccessViews = CsSetUnorderedAccessViews11;
      p11->pfnDispatch = Dispatch11;
      p11->pfnDispatchIndirect = DispatchIndirect11;
      p11->pfnSetResourceMinLOD = SetResourceMinLOD11;
      p11->pfnCopyStructureCount = CopyStructureCount11;
   } else
#endif
   {
   D3D10DDI_DEVICEFUNCS *pDeviceFuncs = pCreateData->pDeviceFuncs;
   pDeviceFuncs->pfnDefaultConstantBufferUpdateSubresourceUP = ResourceUpdateSubResourceUP;
   pDeviceFuncs->pfnVsSetConstantBuffers = VsSetConstantBuffers;
   pDeviceFuncs->pfnPsSetShaderResources = PsSetShaderResources;
   pDeviceFuncs->pfnPsSetShader = PsSetShader;
   pDeviceFuncs->pfnPsSetSamplers = PsSetSamplers;
   pDeviceFuncs->pfnVsSetShader = VsSetShader;
   pDeviceFuncs->pfnDrawIndexed = DrawIndexed;
   pDeviceFuncs->pfnDraw = Draw;
   pDeviceFuncs->pfnDynamicIABufferMapNoOverwrite = ResourceMap;
   pDeviceFuncs->pfnDynamicIABufferUnmap = ResourceUnmap;
   pDeviceFuncs->pfnDynamicConstantBufferMapDiscard = ResourceMap;
   pDeviceFuncs->pfnDynamicIABufferMapDiscard = ResourceMap;
   pDeviceFuncs->pfnDynamicConstantBufferUnmap = ResourceUnmap;
   pDeviceFuncs->pfnPsSetConstantBuffers = PsSetConstantBuffers;
   pDeviceFuncs->pfnIaSetInputLayout = IaSetInputLayout;
   pDeviceFuncs->pfnIaSetVertexBuffers = IaSetVertexBuffers;
   pDeviceFuncs->pfnIaSetIndexBuffer = IaSetIndexBuffer;
   pDeviceFuncs->pfnDrawIndexedInstanced = DrawIndexedInstanced;
   pDeviceFuncs->pfnDrawInstanced = DrawInstanced;
   pDeviceFuncs->pfnDynamicResourceMapDiscard = ResourceMap;
   pDeviceFuncs->pfnDynamicResourceUnmap = ResourceUnmap;
   pDeviceFuncs->pfnGsSetConstantBuffers = GsSetConstantBuffers;
   pDeviceFuncs->pfnGsSetShader = GsSetShader;
   pDeviceFuncs->pfnIaSetTopology = IaSetTopology;
   pDeviceFuncs->pfnStagingResourceMap = ResourceMap;
   pDeviceFuncs->pfnStagingResourceUnmap = ResourceUnmap;
   pDeviceFuncs->pfnVsSetShaderResources = VsSetShaderResources;
   pDeviceFuncs->pfnVsSetSamplers = VsSetSamplers;
   pDeviceFuncs->pfnGsSetShaderResources = GsSetShaderResources;
   pDeviceFuncs->pfnGsSetSamplers = GsSetSamplers;
   pDeviceFuncs->pfnSetRenderTargets = SetRenderTargets;
   pDeviceFuncs->pfnShaderResourceViewReadAfterWriteHazard = ShaderResourceViewReadAfterWriteHazard;
   pDeviceFuncs->pfnResourceReadAfterWriteHazard = ResourceReadAfterWriteHazard;
   pDeviceFuncs->pfnSetBlendState = SetBlendState;
   pDeviceFuncs->pfnSetDepthStencilState = SetDepthStencilState;
   pDeviceFuncs->pfnSetRasterizerState = SetRasterizerState;
   pDeviceFuncs->pfnQueryEnd = QueryEnd;
   pDeviceFuncs->pfnQueryBegin = QueryBegin;
   pDeviceFuncs->pfnResourceCopyRegion = ResourceCopyRegion;
   pDeviceFuncs->pfnResourceUpdateSubresourceUP = ResourceUpdateSubResourceUP;
   pDeviceFuncs->pfnSoSetTargets = SoSetTargets;
   pDeviceFuncs->pfnDrawAuto = DrawAuto;
   pDeviceFuncs->pfnSetViewports = SetViewports;
   pDeviceFuncs->pfnSetScissorRects = SetScissorRects;
   pDeviceFuncs->pfnClearRenderTargetView = ClearRenderTargetView;
   pDeviceFuncs->pfnClearDepthStencilView = ClearDepthStencilView;
   pDeviceFuncs->pfnSetPredication = SetPredication;
   pDeviceFuncs->pfnQueryGetData = QueryGetData;
   pDeviceFuncs->pfnFlush = Flush;
   pDeviceFuncs->pfnGenMips = GenMips;
   pDeviceFuncs->pfnResourceCopy = ResourceCopy;
   pDeviceFuncs->pfnResourceResolveSubresource = ResourceResolveSubResource;
   pDeviceFuncs->pfnResourceMap = ResourceMap;
   pDeviceFuncs->pfnResourceUnmap = ResourceUnmap;
   pDeviceFuncs->pfnResourceIsStagingBusy = ResourceIsStagingBusy;
   pDeviceFuncs->pfnRelocateDeviceFuncs = RelocateDeviceFuncs;
   pDeviceFuncs->pfnCalcPrivateResourceSize = CalcPrivateResourceSize;
   pDeviceFuncs->pfnCalcPrivateOpenedResourceSize = CalcPrivateOpenedResourceSize;
   pDeviceFuncs->pfnCreateResource = CreateResource;
   pDeviceFuncs->pfnOpenResource = OpenResource;
   pDeviceFuncs->pfnDestroyResource = DestroyResource;
   pDeviceFuncs->pfnCalcPrivateShaderResourceViewSize = CalcPrivateShaderResourceViewSize;
   pDeviceFuncs->pfnCreateShaderResourceView = CreateShaderResourceView;
   pDeviceFuncs->pfnDestroyShaderResourceView = DestroyShaderResourceView;
   pDeviceFuncs->pfnCalcPrivateRenderTargetViewSize = CalcPrivateRenderTargetViewSize;
   pDeviceFuncs->pfnCreateRenderTargetView = CreateRenderTargetView;
   pDeviceFuncs->pfnDestroyRenderTargetView = DestroyRenderTargetView;
   pDeviceFuncs->pfnCalcPrivateDepthStencilViewSize = CalcPrivateDepthStencilViewSize;
   pDeviceFuncs->pfnCreateDepthStencilView = CreateDepthStencilView;
   pDeviceFuncs->pfnDestroyDepthStencilView = DestroyDepthStencilView;
   pDeviceFuncs->pfnCalcPrivateElementLayoutSize = CalcPrivateElementLayoutSize;
   pDeviceFuncs->pfnCreateElementLayout = CreateElementLayout;
   pDeviceFuncs->pfnDestroyElementLayout = DestroyElementLayout;
   pDeviceFuncs->pfnCalcPrivateBlendStateSize = CalcPrivateBlendStateSize;
   pDeviceFuncs->pfnCreateBlendState = CreateBlendState;
   pDeviceFuncs->pfnDestroyBlendState = DestroyBlendState;
   pDeviceFuncs->pfnCalcPrivateDepthStencilStateSize = CalcPrivateDepthStencilStateSize;
   pDeviceFuncs->pfnCreateDepthStencilState = CreateDepthStencilState;
   pDeviceFuncs->pfnDestroyDepthStencilState = DestroyDepthStencilState;
   pDeviceFuncs->pfnCalcPrivateRasterizerStateSize = CalcPrivateRasterizerStateSize;
   pDeviceFuncs->pfnCreateRasterizerState = CreateRasterizerState;
   pDeviceFuncs->pfnDestroyRasterizerState = DestroyRasterizerState;
   pDeviceFuncs->pfnCalcPrivateShaderSize = CalcPrivateShaderSize;
   pDeviceFuncs->pfnCreateVertexShader = CreateVertexShader;
   pDeviceFuncs->pfnCreateGeometryShader = CreateGeometryShader;
   pDeviceFuncs->pfnCreatePixelShader = CreatePixelShader;
   pDeviceFuncs->pfnCalcPrivateGeometryShaderWithStreamOutput = CalcPrivateGeometryShaderWithStreamOutput;
   pDeviceFuncs->pfnCreateGeometryShaderWithStreamOutput = CreateGeometryShaderWithStreamOutput;
   pDeviceFuncs->pfnDestroyShader = DestroyShader;
   pDeviceFuncs->pfnCalcPrivateSamplerSize = CalcPrivateSamplerSize;
   pDeviceFuncs->pfnCreateSampler = CreateSampler;
   pDeviceFuncs->pfnDestroySampler = DestroySampler;
   pDeviceFuncs->pfnCalcPrivateQuerySize = CalcPrivateQuerySize;
   pDeviceFuncs->pfnCreateQuery = CreateQuery;
   pDeviceFuncs->pfnDestroyQuery = DestroyQuery;
   pDeviceFuncs->pfnCheckFormatSupport = CheckFormatSupport;
   pDeviceFuncs->pfnCheckMultisampleQualityLevels = CheckMultisampleQualityLevels;
   pDeviceFuncs->pfnCheckCounterInfo = CheckCounterInfo;
   pDeviceFuncs->pfnCheckCounter = CheckCounter;
   pDeviceFuncs->pfnDestroyDevice = DestroyDevice;
   pDeviceFuncs->pfnSetTextFilterSize = SetTextFilterSize;
   if (pCreateData->Interface == D3D10_1_DDI_INTERFACE_VERSION ||
       pCreateData->Interface == D3D10_1_x_DDI_INTERFACE_VERSION ||
       pCreateData->Interface == D3D10_1_7_DDI_INTERFACE_VERSION) {
      D3D10_1DDI_DEVICEFUNCS *p10_1DeviceFuncs = pCreateData->p10_1DeviceFuncs;
      p10_1DeviceFuncs->pfnRelocateDeviceFuncs = RelocateDeviceFuncs1;
      p10_1DeviceFuncs->pfnCalcPrivateShaderResourceViewSize = CalcPrivateShaderResourceViewSize1;
      p10_1DeviceFuncs->pfnCreateShaderResourceView = CreateShaderResourceView1;
      p10_1DeviceFuncs->pfnCalcPrivateBlendStateSize = CalcPrivateBlendStateSize1;
      p10_1DeviceFuncs->pfnCreateBlendState = CreateBlendState1;
      p10_1DeviceFuncs->pfnResourceConvert = ResourceCopy;
      p10_1DeviceFuncs->pfnResourceConvertRegion = ResourceCopyRegion;
   }
   }

   /*
    * Fill in DXGI DDI functions
    */
   pCreateData->DXGIBaseDDI.pDXGIDDIBaseFunctions->pfnPresent =
      _Present;
   pCreateData->DXGIBaseDDI.pDXGIDDIBaseFunctions->pfnGetGammaCaps =
      _GetGammaCaps;
   pCreateData->DXGIBaseDDI.pDXGIDDIBaseFunctions->pfnSetDisplayMode =
      _SetDisplayMode;
   pCreateData->DXGIBaseDDI.pDXGIDDIBaseFunctions->pfnSetResourcePriority =
      _SetResourcePriority;
   pCreateData->DXGIBaseDDI.pDXGIDDIBaseFunctions->pfnQueryResourceResidency =
      _QueryResourceResidency;
   pCreateData->DXGIBaseDDI.pDXGIDDIBaseFunctions->pfnRotateResourceIdentities =
      _RotateResourceIdentities;
   pCreateData->DXGIBaseDDI.pDXGIDDIBaseFunctions->pfnBlt =
      _Blt;
   if (IS_DXGI1_1_BASE_FUNCTIONS(pCreateData->Interface, pCreateData->Version))
      pCreateData->DXGIBaseDDI.pDXGIDDIBaseFunctions2->pfnResolveSharedResource =
         _ResolveSharedResource;

   const auto &callbacks = pDevice->KTCallbacks;
   if (callbacks.pfnAllocateCb && callbacks.pfnDeallocateCb &&
       callbacks.pfnCreatePagingQueueCb && callbacks.pfnDestroyPagingQueueCb &&
       callbacks.pfnMapGpuVirtualAddressCb && callbacks.pfnFreeGpuVirtualAddressCb &&
       callbacks.pfnMakeResidentCb) {
      const bool owned_display = pDevice->scanout.ScanoutMagic == MALI_WDDM_SCANOUT_INFO_MAGIC &&
                                 pDevice->pDXGIBaseCallbacks && pDevice->pDXGIBaseCallbacks->pfnPresentCb &&
                                 callbacks.pfnSetDisplayModeCb &&
                                 callbacks.pfnCreateContextVirtualCb && callbacks.pfnDestroyContextCb;
      WCHAR redirect[2] = {};
      const bool render_test =
         GetEnvironmentVariableW(L"MALI_DXGI_REDIRECTION", redirect, ARRAYSIZE(redirect)) == 1 &&
         redirect[0] == L'1';
      if (owned_display || render_test)
         return S_OK;
   }
   return DXGI_STATUS_NO_REDIRECTION;
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyDevice --
 *
 *    The DestroyDevice function destroys a graphics context.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroyDevice(D3D10DDI_HDEVICE hDevice)   // IN
{
   unsigned i;

   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   FlushSharedResources(pDevice);

   for (i = 0; i < PIPE_MAX_SO_BUFFERS; ++i) {
      pipe_so_target_reference(&pDevice->so_targets[i], NULL);
   }
   if (pDevice->draw_so_target) {
      pipe_so_target_reference(&pDevice->draw_so_target, NULL);
   }

   pipe->bind_fs_state(pipe, NULL);
   pipe->bind_vs_state(pipe, NULL);
   if (pDevice->so_vs_handle) {
      pipe->delete_vs_state(pipe, pDevice->so_vs_handle);
      pDevice->so_vs_handle = NULL;
      pDevice->so_vs_key = NULL;
      pDevice->so_gs_key = NULL;
   }
   cso_unbind_context(pDevice->cso);
   cso_destroy_context(pDevice->cso);

   DeleteEmptyShader(pDevice, MESA_SHADER_FRAGMENT, pDevice->empty_fs);
   DeleteEmptyShader(pDevice, MESA_SHADER_VERTEX, pDevice->empty_vs);

   util_unreference_framebuffer_state(&pDevice->fb);

   for (i = 0; i < PIPE_MAX_ATTRIBS; ++i) {
      if (!pDevice->vertex_buffers[i].is_user_buffer) {
         pipe_resource_reference(&pDevice->vertex_buffers[i].buffer.resource, NULL);
      }
   }

   pipe_resource_reference(&pDevice->index_buffer, NULL);
   pipe_resource_reference(&pDevice->null_vertex_buffer, NULL);

   struct pipe_sampler_view *sampler_views[PIPE_MAX_SHADER_SAMPLER_VIEWS] = {};
   pipe->set_sampler_views(pipe, MESA_SHADER_FRAGMENT, 0,
                           PIPE_MAX_SHADER_SAMPLER_VIEWS, 0, sampler_views);
   pipe->set_sampler_views(pipe, MESA_SHADER_VERTEX, 0,
                           PIPE_MAX_SHADER_SAMPLER_VIEWS, 0, sampler_views);
   pipe->set_sampler_views(pipe, MESA_SHADER_GEOMETRY, 0,
                           PIPE_MAX_SHADER_SAMPLER_VIEWS, 0, sampler_views);

   pipe->destroy(pipe);
   if (pDevice->hKmtPresentSync) {
      mali_drm_close_wddm_sync(pDevice->hKmtPresentSync);
      pDevice->hKmtPresentSync = 0;
   }
   if (pDevice->hPresentSync && pDevice->KTCallbacks.pfnDestroySynchronizationObjectCb) {
      D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT destroySync = {pDevice->hPresentSync};
      pDevice->KTCallbacks.pfnDestroySynchronizationObjectCb(pDevice->hDevice, &destroySync);
      pDevice->hPresentSync = 0;
   }
   if (pDevice->hContext) {
      D3DDDICB_DESTROYCONTEXT destroy = {pDevice->hContext};
      const HRESULT hr = pDevice->KTCallbacks.pfnDestroyContextCb(pDevice->hDevice, &destroy);
      if (FAILED(hr))
         fprintf(stderr, "MALI_DXGI destroy context=%08lx\n", (unsigned long)hr);
   }
   if (pDevice->shared_paging.hPagingQueue) {
      D3DDDI_DESTROYPAGINGQUEUE destroy = {};
      destroy.hPagingQueue = pDevice->shared_paging.hPagingQueue;
      const HRESULT hr = pDevice->KTCallbacks.pfnDestroyPagingQueueCb(pDevice->hDevice, &destroy);
      if (FAILED(hr))
         fprintf(stderr, "MALI_SHARED_BGRA destroy paging=%08lx\n", (unsigned long)hr);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * RelocateDeviceFuncs --
 *
 *    The RelocateDeviceFuncs function notifies the user-mode
 *    display driver about the new location of the driver function table.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
RelocateDeviceFuncs(D3D10DDI_HDEVICE hDevice,                           // IN
                    __in struct D3D10DDI_DEVICEFUNCS *pDeviceFunctions) // IN
{
   LOG_ENTRYPOINT();

   /*
    * Nothing to do as we don't store a pointer to this entity.
    */
}


/*
 * ----------------------------------------------------------------------
 *
 * RelocateDeviceFuncs1 --
 *
 *    The RelocateDeviceFuncs1 function notifies the user-mode
 *    display driver about the new location of the driver function table.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
RelocateDeviceFuncs1(D3D10DDI_HDEVICE hDevice,                           // IN
                    __in struct D3D10_1DDI_DEVICEFUNCS *pDeviceFunctions) // IN
{
   LOG_ENTRYPOINT();

   /*
    * Nothing to do as we don't store a pointer to this entity.
    */
}


void APIENTRY
RelocateDeviceFuncs11(D3D10DDI_HDEVICE hDevice,                           // IN
                     __in struct D3D11DDI_DEVICEFUNCS *pDeviceFunctions)  // IN
{
   (void)hDevice;
   (void)pDeviceFunctions;
   LOG_ENTRYPOINT();
}


/*
 * ----------------------------------------------------------------------
 *
 * Flush --
 *
 *    The Flush function submits outstanding hardware commands that
 *    are in the hardware command buffer to the display miniport driver.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
Flush(D3D10DDI_HDEVICE hDevice)  // IN
{
   LOG_ENTRYPOINT();

   FlushSharedResources(CastDevice(hDevice));
}


/*
 * ----------------------------------------------------------------------
 *
 * CheckFormatSupport --
 *
 *    The CheckFormatSupport function retrieves the capabilites that
 *    the device has with the specified format.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CheckFormatSupport(D3D10DDI_HDEVICE hDevice, // IN
                   DXGI_FORMAT Format,       // IN
                   __out UINT *pFormatCaps)  // OUT
{
   //LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_screen *screen = pipe->screen;

   *pFormatCaps = 0;

   enum pipe_format format = FormatTranslate(Format, false);
   if (format == PIPE_FORMAT_NONE) {
      format = FormatTranslate(Format, true);
   }
   if (format == PIPE_FORMAT_NONE) {
      *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED;
      return;
   }

   if (Format == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM) {
      /*
       * We only need to support creation.
       * http://msdn.microsoft.com/en-us/library/windows/hardware/ff552818.aspx
       */
      return;
   }

   if (screen->is_format_supported(screen, format, PIPE_TEXTURE_2D, 0, 0,
                                   PIPE_BIND_RENDER_TARGET)) {
      *pFormatCaps |= D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET;
      *pFormatCaps |= D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
   }

   const bool canSample = screen->is_format_supported(screen, format, PIPE_TEXTURE_2D, 0, 0,
                                                      PIPE_BIND_SAMPLER_VIEW);
   if (canSample) {
      *pFormatCaps |= D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
      *pFormatCaps |= 0x00004000u; /* D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER */
   }
   if (FormatSupportsMsaaColor(screen, format, PIPE_TEXTURE_2D)) {
      *pFormatCaps |= D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
      if (canSample)
         *pFormatCaps |= D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
   }
   if (screen->is_format_supported(screen, format, PIPE_BUFFER, 0, 0,
                                   PIPE_BIND_VERTEX_BUFFER)) {
      *pFormatCaps |= 0x00000100u; /* D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER */
   }
   if (screen->is_format_supported(screen, format, PIPE_BUFFER, 0, 0,
                                   PIPE_BIND_SAMPLER_VIEW)) {
      *pFormatCaps |= 0x00000400u; /* D3D11_1DDI_FORMAT_SUPPORT_BUFFER */
   }
   if (Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
       Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
       Format == DXGI_FORMAT_B8G8R8X8_UNORM ||
       Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB ||
       Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
       Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
      *pFormatCaps |= 0x00200000u; /* D3D11_1DDI_FORMAT_SUPPORT_DISPLAY */
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CheckMultisampleQualityLevels --
 *
 *    The CheckMultisampleQualityLevels function retrieves the number
 *    of quality levels that the device supports for the specified
 *    number of samples.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice,        // IN
                              DXGI_FORMAT Format,              // IN
                              UINT SampleCount,                // IN
                              __out UINT *pNumQualityLevels)   // OUT
{
   //LOG_ENTRYPOINT();

   if (!pNumQualityLevels) {
      SetError(hDevice, E_INVALIDARG);
      return;
   }
   if (SampleCount == 1) {
      *pNumQualityLevels = 1;
      return;
   }
   *pNumQualityLevels = 0;
   if (SampleCount != 4)
      return;
   struct pipe_screen *screen = CastPipeContext(hDevice)->screen;
   const enum pipe_format format = FormatTranslate(Format, false);
   if (format != PIPE_FORMAT_NONE && FormatSupportsMsaaColor(screen, format, PIPE_TEXTURE_2D))
      *pNumQualityLevels = 1;
}


/*
 * ----------------------------------------------------------------------
 *
 * SetTextFilterSize --
 *
 *    The SetTextFilterSize function sets the width and height
 *    of the monochrome convolution filter.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SetTextFilterSize(D3D10DDI_HDEVICE hDevice,  // IN
                  UINT Width,                // IN
                  UINT Height)               // IN
{
   LOG_ENTRYPOINT();

   LOG_UNSUPPORTED(Width != 1 || Height != 1);
}
