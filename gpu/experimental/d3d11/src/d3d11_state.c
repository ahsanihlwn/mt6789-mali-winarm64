/* SPDX-License-Identifier: MIT */
/*
 * d3d11_state.c - D3D11 / D3D11.1 Blend (with LogicOp), DepthStencil, Rasterizer
 * (with ForcedSampleCount), Sampler, ElementLayout, Viewports, Scissors, and RTV+UAV binding.
 */
#include "d3d11_modules.h"
#include <string.h>

SIZE_T APIENTRY MaliD3D11CalcPrivateElementLayoutSize(D3D10DDI_HDEVICE h, const D3D10DDIARG_CREATEELEMENTLAYOUT *p) { (void)h; (void)p; return sizeof(MaliD3D11ElementLayout); }
VOID   APIENTRY MaliD3D11CreateElementLayout(D3D10DDI_HDEVICE h, const D3D10DDIARG_CREATEELEMENTLAYOUT *p, D3D10DDI_HELEMENTLAYOUT hl, D3D10DDI_HRTELEMENTLAYOUT hrt)
{
    (void)h; (void)hrt;
    MaliD3D11ElementLayout *lay = (MaliD3D11ElementLayout *)hl.pDrvPrivate;
    if (!lay || !p) return;
    memset(lay, 0, sizeof(*lay));
    const uint32_t n = p->NumElements > 32u ? 32u : p->NumElements;
    lay->num_elements = n;
    if (n && p->pVertexElements)
        memcpy(lay->elements, p->pVertexElements, n * sizeof(lay->elements[0]));
}
VOID   APIENTRY MaliD3D11DestroyElementLayout(D3D10DDI_HDEVICE h, D3D10DDI_HELEMENTLAYOUT hl) { (void)h; if (hl.pDrvPrivate) memset(hl.pDrvPrivate, 0, sizeof(MaliD3D11ElementLayout)); }
VOID   APIENTRY MaliD3D11IaSetInputLayout(D3D10DDI_HDEVICE h, D3D10DDI_HELEMENTLAYOUT hl) { D3D11CastDevice(h)->input_layout = (MaliD3D11ElementLayout *)hl.pDrvPrivate; }

SIZE_T APIENTRY MaliD3D11CalcPrivateBlendSize(D3D10DDI_HDEVICE h, const D3D10_1_DDI_BLEND_DESC *p) { (void)h; (void)p; return sizeof(MaliD3D11BlendState); }
VOID   APIENTRY MaliD3D11CreateBlend(D3D10DDI_HDEVICE h, const D3D10_1_DDI_BLEND_DESC *p, D3D10DDI_HBLENDSTATE hs, D3D10DDI_HRTBLENDSTATE hrt)
{
    (void)h; (void)hrt;
    MaliD3D11BlendState *b = (MaliD3D11BlendState *)hs.pDrvPrivate;
    if (!b || !p) return;
    memset(b, 0, sizeof(*b));
    b->desc.AlphaToCoverageEnable = p->AlphaToCoverageEnable;
    b->desc.IndependentBlendEnable = p->IndependentBlendEnable;
    for (uint32_t i = 0; i < D3D11_MALI_MAX_RTS; ++i) {
        b->desc.RenderTarget[i].BlendEnable = p->RenderTarget[i].BlendEnable;
        b->desc.RenderTarget[i].SrcBlend = p->RenderTarget[i].SrcBlend;
        b->desc.RenderTarget[i].DestBlend = p->RenderTarget[i].DestBlend;
        b->desc.RenderTarget[i].BlendOp = p->RenderTarget[i].BlendOp;
        b->desc.RenderTarget[i].SrcBlendAlpha = p->RenderTarget[i].SrcBlendAlpha;
        b->desc.RenderTarget[i].DestBlendAlpha = p->RenderTarget[i].DestBlendAlpha;
        b->desc.RenderTarget[i].BlendOpAlpha = p->RenderTarget[i].BlendOpAlpha;
        b->desc.RenderTarget[i].RenderTargetWriteMask = p->RenderTarget[i].RenderTargetWriteMask;
    }
}
SIZE_T APIENTRY MaliD3D11_1CalcPrivateBlendSize(D3D10DDI_HDEVICE h, const D3D11_1_DDI_BLEND_DESC *p) { (void)h; (void)p; return sizeof(MaliD3D11BlendState); }
VOID   APIENTRY MaliD3D11_1CreateBlend(D3D10DDI_HDEVICE h, const D3D11_1_DDI_BLEND_DESC *p, D3D10DDI_HBLENDSTATE hs, D3D10DDI_HRTBLENDSTATE hrt)
{
    (void)h; (void)hrt;
    MaliD3D11BlendState *b = (MaliD3D11BlendState *)hs.pDrvPrivate;
    if (b && p) b->desc = *p;
}
VOID   APIENTRY MaliD3D11DestroyBlend(D3D10DDI_HDEVICE h, D3D10DDI_HBLENDSTATE hs) { (void)h; if (hs.pDrvPrivate) memset(hs.pDrvPrivate, 0, sizeof(MaliD3D11BlendState)); }
VOID   APIENTRY MaliD3D11SetBlend(D3D10DDI_HDEVICE h, D3D10DDI_HBLENDSTATE hs, const FLOAT Factor[4], UINT Mask)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    dev->blend_state = (MaliD3D11BlendState *)hs.pDrvPrivate;
    if (Factor) memcpy(dev->blend_factor, Factor, sizeof(dev->blend_factor));
    dev->sample_mask = Mask;
}

SIZE_T APIENTRY MaliD3D11CalcPrivateDsSize(D3D10DDI_HDEVICE h, const D3D10_DDI_DEPTH_STENCIL_DESC *p) { (void)h; (void)p; return sizeof(MaliD3D11DepthStencilState); }
VOID   APIENTRY MaliD3D11CreateDs(D3D10DDI_HDEVICE h, const D3D10_DDI_DEPTH_STENCIL_DESC *p, D3D10DDI_HDEPTHSTENCILSTATE hs, D3D10DDI_HRTDEPTHSTENCILSTATE hrt)
{
    (void)h; (void)hrt;
    MaliD3D11DepthStencilState *d = (MaliD3D11DepthStencilState *)hs.pDrvPrivate;
    if (d && p) d->desc = *p;
}
VOID   APIENTRY MaliD3D11DestroyDs(D3D10DDI_HDEVICE h, D3D10DDI_HDEPTHSTENCILSTATE hs) { (void)h; if (hs.pDrvPrivate) memset(hs.pDrvPrivate, 0, sizeof(MaliD3D11DepthStencilState)); }
VOID   APIENTRY MaliD3D11SetDs(D3D10DDI_HDEVICE h, D3D10DDI_HDEPTHSTENCILSTATE hs, UINT Ref)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    dev->ds_state = (MaliD3D11DepthStencilState *)hs.pDrvPrivate;
    dev->stencil_ref = Ref;
}

SIZE_T APIENTRY MaliD3D11CalcPrivateRsSize(D3D10DDI_HDEVICE h, const D3D10_DDI_RASTERIZER_DESC *p) { (void)h; (void)p; return sizeof(MaliD3D11RasterizerState); }
VOID   APIENTRY MaliD3D11CreateRs(D3D10DDI_HDEVICE h, const D3D10_DDI_RASTERIZER_DESC *p, D3D10DDI_HRASTERIZERSTATE hs, D3D10DDI_HRTRASTERIZERSTATE hrt)
{
    (void)h; (void)hrt;
    MaliD3D11RasterizerState *r = (MaliD3D11RasterizerState *)hs.pDrvPrivate;
    if (!r || !p) return;
    memset(r, 0, sizeof(*r));
    r->desc.FillMode = p->FillMode;
    r->desc.CullMode = p->CullMode;
    r->desc.FrontCounterClockwise = p->FrontCounterClockwise;
    r->desc.DepthBias = p->DepthBias;
    r->desc.DepthBiasClamp = p->DepthBiasClamp;
    r->desc.SlopeScaledDepthBias = p->SlopeScaledDepthBias;
    r->desc.DepthClipEnable = p->DepthClipEnable;
    r->desc.ScissorEnable = p->ScissorEnable;
    r->desc.MultisampleEnable = p->MultisampleEnable;
    r->desc.AntialiasedLineEnable = p->AntialiasedLineEnable;
}
SIZE_T APIENTRY MaliD3D11_1CalcPrivateRsSize(D3D10DDI_HDEVICE h, const D3D11_1_DDI_RASTERIZER_DESC *p) { (void)h; (void)p; return sizeof(MaliD3D11RasterizerState); }
VOID   APIENTRY MaliD3D11_1CreateRs(D3D10DDI_HDEVICE h, const D3D11_1_DDI_RASTERIZER_DESC *p, D3D10DDI_HRASTERIZERSTATE hs, D3D10DDI_HRTRASTERIZERSTATE hrt)
{
    (void)h; (void)hrt;
    MaliD3D11RasterizerState *r = (MaliD3D11RasterizerState *)hs.pDrvPrivate;
    if (r && p) r->desc = *p;
}
VOID   APIENTRY MaliD3D11DestroyRs(D3D10DDI_HDEVICE h, D3D10DDI_HRASTERIZERSTATE hs) { (void)h; if (hs.pDrvPrivate) memset(hs.pDrvPrivate, 0, sizeof(MaliD3D11RasterizerState)); }
VOID   APIENTRY MaliD3D11SetRs(D3D10DDI_HDEVICE h, D3D10DDI_HRASTERIZERSTATE hs) { D3D11CastDevice(h)->rs_state = (MaliD3D11RasterizerState *)hs.pDrvPrivate; }

SIZE_T APIENTRY MaliD3D11CalcPrivateSamplerSize(D3D10DDI_HDEVICE h, const D3D10_DDI_SAMPLER_DESC *p) { (void)h; (void)p; return sizeof(MaliD3D11Sampler); }
VOID   APIENTRY MaliD3D11CreateSampler(D3D10DDI_HDEVICE h, const D3D10_DDI_SAMPLER_DESC *p, D3D10DDI_HSAMPLER hs, D3D10DDI_HRTSAMPLER hrt)
{
    (void)h; (void)hrt;
    MaliD3D11Sampler *s = (MaliD3D11Sampler *)hs.pDrvPrivate;
    if (s && p) s->desc = *p;
}
VOID   APIENTRY MaliD3D11DestroySampler(D3D10DDI_HDEVICE h, D3D10DDI_HSAMPLER hs) { (void)h; if (hs.pDrvPrivate) memset(hs.pDrvPrivate, 0, sizeof(MaliD3D11Sampler)); }

VOID APIENTRY MaliD3D11SetViewports(D3D10DDI_HDEVICE h, UINT Num, UINT Clear, const D3D10_DDI_VIEWPORT *p)
{
    (void)Clear;
    MaliD3D11Device *dev = D3D11CastDevice(h);
    const uint32_t n = Num > D3D11_MALI_MAX_VIEWPORTS ? D3D11_MALI_MAX_VIEWPORTS : Num;
    dev->num_viewports = n;
    if (n && p) memcpy(dev->viewports, p, n * sizeof(dev->viewports[0]));
}

VOID APIENTRY MaliD3D11SetScissors(D3D10DDI_HDEVICE h, UINT Num, UINT Clear, const D3D10_DDI_RECT *p)
{
    (void)Clear;
    MaliD3D11Device *dev = D3D11CastDevice(h);
    const uint32_t n = Num > D3D11_MALI_MAX_VIEWPORTS ? D3D11_MALI_MAX_VIEWPORTS : Num;
    dev->num_scissors = n;
    if (n && p) memcpy(dev->scissors, p, n * sizeof(dev->scissors[0]));
}

VOID APIENTRY MaliD3D11SetRenderTargets(D3D10DDI_HDEVICE h, const D3D10DDI_HRENDERTARGETVIEW *phRTV,
                                        UINT NumRTVs, UINT ClearSlots, D3D10DDI_HDEPTHSTENCILVIEW hDSV,
                                        const D3D11DDI_HUNORDEREDACCESSVIEW *phUAV, const UINT *pInitialCounts,
                                        UINT UAVStart, UINT NumUAVs, UINT UAVRangeStart, UINT UAVRangeSize)
{
    (void)UAVRangeStart; (void)UAVRangeSize;
    MaliD3D11Device *dev = D3D11CastDevice(h);
    if (!dev) return;

    const uint32_t nr = NumRTVs > D3D11_MALI_MAX_RTS ? D3D11_MALI_MAX_RTS : NumRTVs;
    for (uint32_t i = 0; i < nr; ++i)
        dev->rtvs[i] = phRTV ? (MaliD3D11Rtv *)phRTV[i].pDrvPrivate : NULL;
    for (uint32_t i = nr; i < nr + ClearSlots && i < D3D11_MALI_MAX_RTS; ++i)
        dev->rtvs[i] = NULL;
    dev->num_rtvs = nr;
    dev->dsv = (MaliD3D11Dsv *)hDSV.pDrvPrivate;

    for (UINT i = 0; i < NumUAVs && (UAVStart + i) < D3D11_MALI_MAX_UAVS; ++i) {
        MaliD3D11Uav *u = phUAV ? (MaliD3D11Uav *)phUAV[i].pDrvPrivate : NULL;
        dev->om_uavs[UAVStart + i] = u;
        if (u && pInitialCounts && pInitialCounts[i] != (UINT)-1)
            u->structure_count = pInitialCounts[i];
    }
}
