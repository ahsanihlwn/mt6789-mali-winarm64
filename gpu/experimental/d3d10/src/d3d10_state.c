/* SPDX-License-Identifier: MIT */
/*
 * d3d10_state.c - Blend, DepthStencil, Rasterizer, Sampler, ElementLayout,
 * Viewports, ScissorRects, and OMSetRenderTargets state management.
 */
#include "d3d10_modules.h"
#include <string.h>

SIZE_T APIENTRY MaliD3D10CalcPrivateElementLayoutSize(D3D10DDI_HDEVICE hDevice,
                                                      const D3D10DDIARG_CREATEELEMENTLAYOUT *pCreate)
{
    (void)hDevice; (void)pCreate;
    return sizeof(MaliD3D10ElementLayout);
}

VOID APIENTRY MaliD3D10CreateElementLayout(D3D10DDI_HDEVICE hDevice,
                                           const D3D10DDIARG_CREATEELEMENTLAYOUT *pCreate,
                                           D3D10DDI_HELEMENTLAYOUT hLayout,
                                           D3D10DDI_HRTELEMENTLAYOUT hRTLayout)
{
    (void)hDevice; (void)hRTLayout;
    MaliD3D10ElementLayout *lay = (MaliD3D10ElementLayout *)hLayout.pDrvPrivate;
    if (!lay || !pCreate)
        return;
    memset(lay, 0, sizeof(*lay));
    const uint32_t n = pCreate->NumElements > 32u ? 32u : pCreate->NumElements;
    lay->num_elements = n;
    if (n && pCreate->pVertexElements)
        memcpy(lay->elements, pCreate->pVertexElements, n * sizeof(lay->elements[0]));
}

VOID APIENTRY MaliD3D10DestroyElementLayout(D3D10DDI_HDEVICE hDevice, D3D10DDI_HELEMENTLAYOUT hLayout)
{
    (void)hDevice;
    if (hLayout.pDrvPrivate)
        memset(hLayout.pDrvPrivate, 0, sizeof(MaliD3D10ElementLayout));
}

VOID APIENTRY MaliD3D10IaSetInputLayout(D3D10DDI_HDEVICE hDevice, D3D10DDI_HELEMENTLAYOUT hLayout)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (dev)
        dev->input_layout = (MaliD3D10ElementLayout *)hLayout.pDrvPrivate;
}

SIZE_T APIENTRY MaliD3D10CalcPrivateBlendStateSize(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_BLEND_DESC *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D10BlendState);
}

VOID APIENTRY MaliD3D10CreateBlendState(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_BLEND_DESC *pDesc,
                                        D3D10DDI_HBLENDSTATE hState, D3D10DDI_HRTBLENDSTATE hRTState)
{
    (void)hDevice; (void)hRTState;
    MaliD3D10BlendState *st = (MaliD3D10BlendState *)hState.pDrvPrivate;
    if (!st || !pDesc)
        return;
    memset(st, 0, sizeof(*st));
    st->desc.AlphaToCoverageEnable = pDesc->AlphaToCoverageEnable;
    st->desc.IndependentBlendEnable = TRUE;
    for (uint32_t i = 0; i < D3D10_MALI_MAX_RTS; ++i) {
        st->desc.RenderTarget[i].BlendEnable = pDesc->BlendEnable[i];
        st->desc.RenderTarget[i].SrcBlend = pDesc->SrcBlend;
        st->desc.RenderTarget[i].DestBlend = pDesc->DestBlend;
        st->desc.RenderTarget[i].BlendOp = pDesc->BlendOp;
        st->desc.RenderTarget[i].SrcBlendAlpha = pDesc->SrcBlendAlpha;
        st->desc.RenderTarget[i].DestBlendAlpha = pDesc->DestBlendAlpha;
        st->desc.RenderTarget[i].BlendOpAlpha = pDesc->BlendOpAlpha;
        st->desc.RenderTarget[i].RenderTargetWriteMask = pDesc->RenderTargetWriteMask[i];
    }
}

SIZE_T APIENTRY MaliD3D10_1CalcPrivateBlendStateSize(D3D10DDI_HDEVICE hDevice, const D3D10_1_DDI_BLEND_DESC *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D10BlendState);
}

VOID APIENTRY MaliD3D10_1CreateBlendState(D3D10DDI_HDEVICE hDevice, const D3D10_1_DDI_BLEND_DESC *pDesc,
                                          D3D10DDI_HBLENDSTATE hState, D3D10DDI_HRTBLENDSTATE hRTState)
{
    (void)hDevice; (void)hRTState;
    MaliD3D10BlendState *st = (MaliD3D10BlendState *)hState.pDrvPrivate;
    if (st && pDesc)
        st->desc = *pDesc;
}

VOID APIENTRY MaliD3D10DestroyBlendState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HBLENDSTATE hState)
{
    (void)hDevice;
    if (hState.pDrvPrivate)
        memset(hState.pDrvPrivate, 0, sizeof(MaliD3D10BlendState));
}

VOID APIENTRY MaliD3D10SetBlendState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HBLENDSTATE hState,
                                     const FLOAT BlendFactor[4], UINT SampleMask)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    dev->blend_state = (MaliD3D10BlendState *)hState.pDrvPrivate;
    if (BlendFactor)
        memcpy(dev->blend_factor, BlendFactor, sizeof(dev->blend_factor));
    dev->sample_mask = SampleMask;
}

SIZE_T APIENTRY MaliD3D10CalcPrivateDsStateSize(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_DEPTH_STENCIL_DESC *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D10DepthStencilState);
}

VOID APIENTRY MaliD3D10CreateDsState(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_DEPTH_STENCIL_DESC *pDesc,
                                     D3D10DDI_HDEPTHSTENCILSTATE hState, D3D10DDI_HRTDEPTHSTENCILSTATE hRTState)
{
    (void)hDevice; (void)hRTState;
    MaliD3D10DepthStencilState *st = (MaliD3D10DepthStencilState *)hState.pDrvPrivate;
    if (st && pDesc)
        st->desc = *pDesc;
}

VOID APIENTRY MaliD3D10DestroyDsState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HDEPTHSTENCILSTATE hState)
{
    (void)hDevice;
    if (hState.pDrvPrivate)
        memset(hState.pDrvPrivate, 0, sizeof(MaliD3D10DepthStencilState));
}

VOID APIENTRY MaliD3D10SetDsState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HDEPTHSTENCILSTATE hState, UINT StencilRef)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    dev->ds_state = (MaliD3D10DepthStencilState *)hState.pDrvPrivate;
    dev->stencil_ref = StencilRef;
}

SIZE_T APIENTRY MaliD3D10CalcPrivateRsStateSize(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_RASTERIZER_DESC *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D10RasterizerState);
}

VOID APIENTRY MaliD3D10CreateRsState(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_RASTERIZER_DESC *pDesc,
                                     D3D10DDI_HRASTERIZERSTATE hState, D3D10DDI_HRTRASTERIZERSTATE hRTState)
{
    (void)hDevice; (void)hRTState;
    MaliD3D10RasterizerState *st = (MaliD3D10RasterizerState *)hState.pDrvPrivate;
    if (st && pDesc)
        st->desc = *pDesc;
}

VOID APIENTRY MaliD3D10DestroyRsState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRASTERIZERSTATE hState)
{
    (void)hDevice;
    if (hState.pDrvPrivate)
        memset(hState.pDrvPrivate, 0, sizeof(MaliD3D10RasterizerState));
}

VOID APIENTRY MaliD3D10SetRsState(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRASTERIZERSTATE hState)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (dev)
        dev->rs_state = (MaliD3D10RasterizerState *)hState.pDrvPrivate;
}

SIZE_T APIENTRY MaliD3D10CalcPrivateSamplerSize(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_SAMPLER_DESC *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D10Sampler);
}

VOID APIENTRY MaliD3D10CreateSampler(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_SAMPLER_DESC *pDesc,
                                     D3D10DDI_HSAMPLER hSampler, D3D10DDI_HRTSAMPLER hRTSampler)
{
    (void)hDevice; (void)hRTSampler;
    MaliD3D10Sampler *s = (MaliD3D10Sampler *)hSampler.pDrvPrivate;
    if (s && pDesc)
        s->desc = *pDesc;
}

VOID APIENTRY MaliD3D10DestroySampler(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSAMPLER hSampler)
{
    (void)hDevice;
    if (hSampler.pDrvPrivate)
        memset(hSampler.pDrvPrivate, 0, sizeof(MaliD3D10Sampler));
}

VOID APIENTRY MaliD3D10SetViewports(D3D10DDI_HDEVICE hDevice, UINT NumViewports, UINT ClearViewports,
                                    const D3D10_DDI_VIEWPORT *pViewports)
{
    (void)ClearViewports;
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    const uint32_t n = NumViewports > D3D10_MALI_MAX_VIEWPORTS ? D3D10_MALI_MAX_VIEWPORTS : NumViewports;
    dev->num_viewports = n;
    if (n && pViewports)
        memcpy(dev->viewports, pViewports, n * sizeof(dev->viewports[0]));
}

VOID APIENTRY MaliD3D10SetScissorRects(D3D10DDI_HDEVICE hDevice, UINT NumRects, UINT ClearRects,
                                       const D3D10_DDI_RECT *pRects)
{
    (void)ClearRects;
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    const uint32_t n = NumRects > D3D10_MALI_MAX_VIEWPORTS ? D3D10_MALI_MAX_VIEWPORTS : NumRects;
    dev->num_scissors = n;
    if (n && pRects)
        memcpy(dev->scissors, pRects, n * sizeof(dev->scissors[0]));
}

VOID APIENTRY MaliD3D10SetRenderTargets(D3D10DDI_HDEVICE hDevice, const D3D10DDI_HRENDERTARGETVIEW *phRTV,
                                        UINT NumViews, UINT ClearSlots, D3D10DDI_HDEPTHSTENCILVIEW hDSV)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    const uint32_t n = NumViews > D3D10_MALI_MAX_RTS ? D3D10_MALI_MAX_RTS : NumViews;
    for (uint32_t i = 0; i < n; ++i)
        dev->rtvs[i] = phRTV ? (MaliD3D10Rtv *)phRTV[i].pDrvPrivate : NULL;
    for (uint32_t i = n; i < n + ClearSlots && i < D3D10_MALI_MAX_RTS; ++i)
        dev->rtvs[i] = NULL;
    dev->num_rtvs = n;
    dev->dsv = (MaliD3D10Dsv *)hDSV.pDrvPrivate;
}
