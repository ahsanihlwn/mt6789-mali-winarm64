/* SPDX-License-Identifier: MIT */
/*
 * d3d10_modules.h - Modular inter-unit declarations for experimental D3D10/10.1 UMD.
 */
#ifndef MALI_EXP_D3D10_MODULES_H
#define MALI_EXP_D3D10_MODULES_H

#include "d3d10_mali.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- d3d10_device.c ---- */
SIZE_T  APIENTRY MaliD3D10CalcPrivateDeviceSize(D3D10DDI_HADAPTER hAdapter,
                                                const D3D10DDIARG_CALCPRIVATEDEVICESIZE *pData);
HRESULT APIENTRY MaliD3D10CreateDevice(D3D10DDI_HADAPTER hAdapter,
                                       D3D10DDIARG_CREATEDEVICE *pCreateData);
VOID    APIENTRY MaliD3D10DestroyDevice(D3D10DDI_HDEVICE hDevice);
VOID    APIENTRY MaliD3D10Flush(D3D10DDI_HDEVICE hDevice);
VOID    APIENTRY MaliD3D10RelocateDeviceFuncs(D3D10DDI_HDEVICE hDevice, D3D10DDI_DEVICEFUNCS *pFuncs);
VOID    APIENTRY MaliD3D10_1RelocateDeviceFuncs(D3D10DDI_HDEVICE hDevice, D3D10_1DDI_DEVICEFUNCS *pFuncs);
VOID    APIENTRY MaliD3D10CheckFormatSupport(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format, UINT *pFormatCaps);
VOID    APIENTRY MaliD3D10CheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format,
                                                        UINT SampleCount, UINT *pNumQualityLevels);
VOID    APIENTRY MaliD3D10CheckCounterInfo(D3D10DDI_HDEVICE hDevice, D3D10DDI_COUNTER_INFO *pCounterInfo);
VOID    APIENTRY MaliD3D10CheckCounter(D3D10DDI_HDEVICE hDevice, D3D10DDI_QUERY Query,
                                       D3D10DDI_COUNTER_TYPE *pCounterType, UINT *pActiveCounters,
                                       LPSTR pName, UINT *pNameLength,
                                       LPSTR pUnits, UINT *pUnitsLength,
                                       LPSTR pDescription, UINT *pDescriptionLength);
VOID    APIENTRY MaliD3D10SetTextFilterSize(D3D10DDI_HDEVICE hDevice, UINT Width, UINT Height);

/* ---- d3d10_resource.c ---- */
SIZE_T  APIENTRY MaliD3D10CalcPrivateResourceSize(D3D10DDI_HDEVICE hDevice,
                                                  const D3D10DDIARG_CREATERESOURCE *pCreateResource);
SIZE_T  APIENTRY MaliD3D10CalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE hDevice,
                                                        const D3D10DDIARG_OPENRESOURCE *pOpenResource);
VOID    APIENTRY MaliD3D10CreateResource(D3D10DDI_HDEVICE hDevice,
                                         const D3D10DDIARG_CREATERESOURCE *pCreateResource,
                                         D3D10DDI_HRESOURCE hResource,
                                         D3D10DDI_HRTRESOURCE hRTResource);
VOID    APIENTRY MaliD3D10OpenResource(D3D10DDI_HDEVICE hDevice,
                                       const D3D10DDIARG_OPENRESOURCE *pOpenResource,
                                       D3D10DDI_HRESOURCE hResource,
                                       D3D10DDI_HRTRESOURCE hRTResource);
VOID    APIENTRY MaliD3D10DestroyResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource);
VOID    APIENTRY MaliD3D10ResourceMap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                                      UINT Subresource, D3D10_DDI_MAP DDIMap, UINT Flags,
                                      D3D10DDI_MAPPED_SUBRESOURCE *pMappedSubResource);
VOID    APIENTRY MaliD3D10ResourceUnmap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                                        UINT Subresource);
BOOL    APIENTRY MaliD3D10ResourceIsStagingBusy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource);
VOID    APIENTRY MaliD3D10ResourceCopy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst,
                                       D3D10DDI_HRESOURCE hSrc);
VOID    APIENTRY MaliD3D10ResourceCopyRegion(D3D10DDI_HDEVICE hDevice,
                                             D3D10DDI_HRESOURCE hDst, UINT DstSubresource,
                                             UINT DstX, UINT DstY, UINT DstZ,
                                             D3D10DDI_HRESOURCE hSrc, UINT SrcSubresource,
                                             const D3D10_DDI_BOX *pSrcBox);
VOID    APIENTRY MaliD3D10ResourceUpdateSubresourceUP(D3D10DDI_HDEVICE hDevice,
                                                      D3D10DDI_HRESOURCE hDst, UINT DstSubresource,
                                                      const D3D10_DDI_BOX *pDstBox,
                                                      const VOID *pSysMemUP, UINT RowPitch, UINT DepthPitch);
VOID    APIENTRY MaliD3D10ResourceResolveSubresource(D3D10DDI_HDEVICE hDevice,
                                                     D3D10DDI_HRESOURCE hDst, UINT DstSubresource,
                                                     D3D10DDI_HRESOURCE hSrc, UINT SrcSubresource,
                                                     DXGI_FORMAT ResolveFormat);
VOID    APIENTRY MaliD3D10GenMips(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hSRV);
VOID    APIENTRY MaliD3D10ResourceReadAfterWriteHazard(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hRes);
VOID    APIENTRY MaliD3D10SrvReadAfterWriteHazard(D3D10DDI_HDEVICE hDevice,
                                                  D3D10DDI_HSHADERRESOURCEVIEW hSRV,
                                                  D3D10DDI_HRESOURCE hRes);

/* ---- d3d10_views.c ---- */
SIZE_T  APIENTRY MaliD3D10CalcPrivateSrvSize(D3D10DDI_HDEVICE hDevice,
                                             const D3D10DDIARG_CREATESHADERRESOURCEVIEW *pCreate);
VOID    APIENTRY MaliD3D10CreateSrv(D3D10DDI_HDEVICE hDevice,
                                    const D3D10DDIARG_CREATESHADERRESOURCEVIEW *pCreate,
                                    D3D10DDI_HSHADERRESOURCEVIEW hView,
                                    D3D10DDI_HRTSHADERRESOURCEVIEW hRTView);
SIZE_T  APIENTRY MaliD3D10_1CalcPrivateSrvSize(D3D10DDI_HDEVICE hDevice,
                                               const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *pCreate);
VOID    APIENTRY MaliD3D10_1CreateSrv(D3D10DDI_HDEVICE hDevice,
                                      const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *pCreate,
                                      D3D10DDI_HSHADERRESOURCEVIEW hView,
                                      D3D10DDI_HRTSHADERRESOURCEVIEW hRTView);
VOID    APIENTRY MaliD3D10DestroySrv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hView);
SIZE_T  APIENTRY MaliD3D10CalcPrivateRtvSize(D3D10DDI_HDEVICE hDevice,
                                             const D3D10DDIARG_CREATERENDERTARGETVIEW *pCreate);
VOID    APIENTRY MaliD3D10CreateRtv(D3D10DDI_HDEVICE hDevice,
                                    const D3D10DDIARG_CREATERENDERTARGETVIEW *pCreate,
                                    D3D10DDI_HRENDERTARGETVIEW hView,
                                    D3D10DDI_HRTRENDERTARGETVIEW hRTView);
VOID    APIENTRY MaliD3D10DestroyRtv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRENDERTARGETVIEW hView);
SIZE_T  APIENTRY MaliD3D10CalcPrivateDsvSize(D3D10DDI_HDEVICE hDevice,
                                             const D3D10DDIARG_CREATEDEPTHSTENCILVIEW *pCreate);
VOID    APIENTRY MaliD3D10CreateDsv(D3D10DDI_HDEVICE hDevice,
                                    const D3D10DDIARG_CREATEDEPTHSTENCILVIEW *pCreate,
                                    D3D10DDI_HDEPTHSTENCILVIEW hView,
                                    D3D10DDI_HRTDEPTHSTENCILVIEW hRTView);
VOID    APIENTRY MaliD3D10DestroyDsv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HDEPTHSTENCILVIEW hView);
VOID    APIENTRY MaliD3D10ClearRtv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRENDERTARGETVIEW hRTV, FLOAT ColorRGBA[4]);
VOID    APIENTRY MaliD3D10ClearDsv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HDEPTHSTENCILVIEW hDSV,
                                   UINT Flags, FLOAT Depth, UINT8 Stencil);

/* ---- d3d10_state.c ---- */
SIZE_T  APIENTRY MaliD3D10CalcPrivateElementLayoutSize(D3D10DDI_HDEVICE hDevice,
                                                       const D3D10DDIARG_CREATEELEMENTLAYOUT *pCreate);
VOID    APIENTRY MaliD3D10CreateElementLayout(D3D10DDI_HDEVICE hDevice,
                                              const D3D10DDIARG_CREATEELEMENTLAYOUT *pCreate,
                                              D3D10DDI_HELEMENTLAYOUT hLayout,
                                              D3D10DDI_HRTELEMENTLAYOUT hRTLayout);
VOID    APIENTRY MaliD3D10DestroyElementLayout(D3D10DDI_HDEVICE hDevice, D3D10DDI_HELEMENTLAYOUT hLayout);
VOID    APIENTRY MaliD3D10IaSetInputLayout(D3D10DDI_HDEVICE hDevice, D3D10DDI_HELEMENTLAYOUT hLayout);

SIZE_T  APIENTRY MaliD3D10CalcPrivateBlendStateSize(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_BLEND_DESC *pDesc);
VOID    APIENTRY MaliD3D10CreateBlendState(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_BLEND_DESC *pDesc,
                                           D3D10DDI_HBLENDSTATE hState, D3D10DDI_HRTBLENDSTATE hRTState);
SIZE_T  APIENTRY MaliD3D10_1CalcPrivateBlendStateSize(D3D10DDI_HDEVICE hDevice, const D3D10_1_DDI_BLEND_DESC *pDesc);
VOID    APIENTRY MaliD3D10_1CreateBlendState(D3D10DDI_HDEVICE hDevice, const D3D10_1_DDI_BLEND_DESC *pDesc,
                                             D3D10DDI_HBLENDSTATE hState, D3D10DDI_HRTBLENDSTATE hRTState);
VOID    APIENTRY MaliD3D10DestroyBlendState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HBLENDSTATE hState);
VOID    APIENTRY MaliD3D10SetBlendState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HBLENDSTATE hState,
                                        const FLOAT BlendFactor[4], UINT SampleMask);

SIZE_T  APIENTRY MaliD3D10CalcPrivateDsStateSize(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_DEPTH_STENCIL_DESC *pDesc);
VOID    APIENTRY MaliD3D10CreateDsState(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_DEPTH_STENCIL_DESC *pDesc,
                                        D3D10DDI_HDEPTHSTENCILSTATE hState, D3D10DDI_HRTDEPTHSTENCILSTATE hRTState);
VOID    APIENTRY MaliD3D10DestroyDsState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HDEPTHSTENCILSTATE hState);
VOID    APIENTRY MaliD3D10SetDsState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HDEPTHSTENCILSTATE hState, UINT StencilRef);

SIZE_T  APIENTRY MaliD3D10CalcPrivateRsStateSize(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_RASTERIZER_DESC *pDesc);
VOID    APIENTRY MaliD3D10CreateRsState(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_RASTERIZER_DESC *pDesc,
                                        D3D10DDI_HRASTERIZERSTATE hState, D3D10DDI_HRTRASTERIZERSTATE hRTState);
VOID    APIENTRY MaliD3D10DestroyRsState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRASTERIZERSTATE hState);
VOID    APIENTRY MaliD3D10SetRsState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRASTERIZERSTATE hState);

SIZE_T  APIENTRY MaliD3D10CalcPrivateSamplerSize(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_SAMPLER_DESC *pDesc);
VOID    APIENTRY MaliD3D10CreateSampler(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_SAMPLER_DESC *pDesc,
                                        D3D10DDI_HSAMPLER hSampler, D3D10DDI_HRTSAMPLER hRTSampler);
VOID    APIENTRY MaliD3D10DestroySampler(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSAMPLER hSampler);

VOID    APIENTRY MaliD3D10SetViewports(D3D10DDI_HDEVICE hDevice, UINT NumViewports, UINT ClearViewports,
                                       const D3D10_DDI_VIEWPORT *pViewports);
VOID    APIENTRY MaliD3D10SetScissorRects(D3D10DDI_HDEVICE hDevice, UINT NumRects, UINT ClearRects,
                                          const D3D10_DDI_RECT *pRects);
VOID    APIENTRY MaliD3D10SetRenderTargets(D3D10DDI_HDEVICE hDevice, const D3D10DDI_HRENDERTARGETVIEW *phRTV,
                                           UINT NumViews, UINT ClearSlots, D3D10DDI_HDEPTHSTENCILVIEW hDSV);

/* ---- d3d10_shader.c ---- */
SIZE_T  APIENTRY MaliD3D10CalcPrivateShaderSize(D3D10DDI_HDEVICE hDevice, const UINT *pCode,
                                                const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);
VOID    APIENTRY MaliD3D10CreateVs(D3D10DDI_HDEVICE hDevice, const UINT *pCode, D3D10DDI_HSHADER hShader,
                                   D3D10DDI_HRTSHADER hRTShader, const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);
VOID    APIENTRY MaliD3D10CreateGs(D3D10DDI_HDEVICE hDevice, const UINT *pCode, D3D10DDI_HSHADER hShader,
                                   D3D10DDI_HRTSHADER hRTShader, const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);
VOID    APIENTRY MaliD3D10CreatePs(D3D10DDI_HDEVICE hDevice, const UINT *pCode, D3D10DDI_HSHADER hShader,
                                   D3D10DDI_HRTSHADER hRTShader, const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);
SIZE_T  APIENTRY MaliD3D10CalcPrivateGsWithSoSize(D3D10DDI_HDEVICE hDevice,
                                                  const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pCreate,
                                                  const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);
VOID    APIENTRY MaliD3D10CreateGsWithSo(D3D10DDI_HDEVICE hDevice,
                                         const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pCreate,
                                         D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
                                         const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);
VOID    APIENTRY MaliD3D10DestroyShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);
VOID    APIENTRY MaliD3D10VsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);
VOID    APIENTRY MaliD3D10GsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);
VOID    APIENTRY MaliD3D10PsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);
VOID    APIENTRY MaliD3D10VsSetCbs(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumBuffers, const D3D10DDI_HRESOURCE *phBuffers);
VOID    APIENTRY MaliD3D10GsSetCbs(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumBuffers, const D3D10DDI_HRESOURCE *phBuffers);
VOID    APIENTRY MaliD3D10PsSetCbs(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumBuffers, const D3D10DDI_HRESOURCE *phBuffers);
VOID    APIENTRY MaliD3D10VsSetSrvs(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumViews, const D3D10DDI_HSHADERRESOURCEVIEW *phViews);
VOID    APIENTRY MaliD3D10GsSetSrvs(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumViews, const D3D10DDI_HSHADERRESOURCEVIEW *phViews);
VOID    APIENTRY MaliD3D10PsSetSrvs(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumViews, const D3D10DDI_HSHADERRESOURCEVIEW *phViews);
VOID    APIENTRY MaliD3D10VsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumSamplers, const D3D10DDI_HSAMPLER *phSamplers);
VOID    APIENTRY MaliD3D10GsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumSamplers, const D3D10DDI_HSAMPLER *phSamplers);
VOID    APIENTRY MaliD3D10PsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumSamplers, const D3D10DDI_HSAMPLER *phSamplers);

/* ---- d3d10_draw.c ---- */
VOID    APIENTRY MaliD3D10IaSetTopology(D3D10DDI_HDEVICE hDevice, D3D10_DDI_PRIMITIVE_TOPOLOGY Topology);
VOID    APIENTRY MaliD3D10IaSetVertexBuffers(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumBuffers,
                                             const D3D10DDI_HRESOURCE *phBuffers,
                                             const UINT *pStrides, const UINT *pOffsets);
VOID    APIENTRY MaliD3D10IaSetIndexBuffer(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hBuffer,
                                           DXGI_FORMAT Format, UINT Offset);
VOID    APIENTRY MaliD3D10SoSetTargets(D3D10DDI_HDEVICE hDevice, UINT NumBuffers, UINT ClearTargets,
                                       const D3D10DDI_HRESOURCE *phBuffers, const UINT *pOffsets);
VOID    APIENTRY MaliD3D10Draw(D3D10DDI_HDEVICE hDevice, UINT VertexCount, UINT StartVertexLocation);
VOID    APIENTRY MaliD3D10DrawIndexed(D3D10DDI_HDEVICE hDevice, UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation);
VOID    APIENTRY MaliD3D10DrawInstanced(D3D10DDI_HDEVICE hDevice, UINT VertexCountPerInstance, UINT InstanceCount,
                                        UINT StartVertexLocation, UINT StartInstanceLocation);
VOID    APIENTRY MaliD3D10DrawIndexedInstanced(D3D10DDI_HDEVICE hDevice, UINT IndexCountPerInstance, UINT InstanceCount,
                                               UINT StartIndexLocation, INT BaseVertexLocation, UINT StartInstanceLocation);
VOID    APIENTRY MaliD3D10DrawAuto(D3D10DDI_HDEVICE hDevice);

/* ---- d3d10_query.c ---- */
SIZE_T  APIENTRY MaliD3D10CalcPrivateQuerySize(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_CREATEQUERY *pCreate);
VOID    APIENTRY MaliD3D10CreateQuery(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_CREATEQUERY *pCreate,
                                      D3D10DDI_HQUERY hQuery, D3D10DDI_HRTQUERY hRTQuery);
VOID    APIENTRY MaliD3D10DestroyQuery(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery);
VOID    APIENTRY MaliD3D10QueryBegin(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery);
VOID    APIENTRY MaliD3D10QueryEnd(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery);
VOID    APIENTRY MaliD3D10QueryGetData(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery,
                                       VOID *pData, UINT DataSize, UINT Flags);
VOID    APIENTRY MaliD3D10SetPredication(D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY hQuery, BOOL PredicateValue);

/* ---- d3d10_dxgi.c ---- */
VOID    MaliD3D10FillDxgiFunctions(DXGI_DDI_BASE_ARGS *pDxgiArgs, bool is_10_1);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_D3D10_MODULES_H */
