/* SPDX-License-Identifier: MIT */
/*
 * d3d11_views.c - SRV, RTV, DSV, UAV lifecycle + ClearRTV / ClearDSV / ClearUAV / ClearView / CopyStructureCount.
 */
#include "d3d11_modules.h"
#include <string.h>

static uint8_t FloatToU8(float v)
{
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    return (uint8_t)(v * 255.0f + 0.5f);
}

static uint32_t PackColor(DXGI_FORMAT fmt, const FLOAT c[4])
{
    const uint8_t r = FloatToU8(c[0]), g = FloatToU8(c[1]), b = FloatToU8(c[2]), a = FloatToU8(c[3]);
    if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
        fmt == DXGI_FORMAT_B8G8R8X8_UNORM || fmt == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB) {
        return (uint32_t)b | ((uint32_t)g << 8) | ((uint32_t)r << 16) | ((uint32_t)a << 24);
    }
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

SIZE_T APIENTRY MaliD3D11CalcPrivateSrvSize(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATESHADERRESOURCEVIEW *p) { (void)h; (void)p; return sizeof(MaliD3D11Srv); }
VOID   APIENTRY MaliD3D11CreateSrv(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATESHADERRESOURCEVIEW *p, D3D10DDI_HSHADERRESOURCEVIEW hv, D3D10DDI_HRTSHADERRESOURCEVIEW hrt)
{
    (void)h; (void)hrt;
    MaliD3D11Srv *s = (MaliD3D11Srv *)hv.pDrvPrivate;
    if (!s || !p) return;
    memset(s, 0, sizeof(*s));
    s->resource = (MaliD3D11Resource *)p->hDrvResource.pDrvPrivate;
    s->format = p->Format;
    s->most_detailed_mip = p->Tex2D.MostDetailedMip;
    s->mip_levels = p->Tex2D.MipLevels;
}
VOID   APIENTRY MaliD3D11DestroySrv(D3D10DDI_HDEVICE h, D3D10DDI_HSHADERRESOURCEVIEW hv) { (void)h; if (hv.pDrvPrivate) memset(hv.pDrvPrivate, 0, sizeof(MaliD3D11Srv)); }

SIZE_T APIENTRY MaliD3D11CalcPrivateRtvSize(D3D10DDI_HDEVICE h, const D3D10DDIARG_CREATERENDERTARGETVIEW *p) { (void)h; (void)p; return sizeof(MaliD3D11Rtv); }
VOID   APIENTRY MaliD3D11CreateRtv(D3D10DDI_HDEVICE h, const D3D10DDIARG_CREATERENDERTARGETVIEW *p, D3D10DDI_HRENDERTARGETVIEW hv, D3D10DDI_HRTRENDERTARGETVIEW hrt)
{
    (void)h; (void)hrt;
    MaliD3D11Rtv *r = (MaliD3D11Rtv *)hv.pDrvPrivate;
    if (!r || !p) return;
    memset(r, 0, sizeof(*r));
    r->resource = (MaliD3D11Resource *)p->hDrvResource.pDrvPrivate;
    r->format = p->Format;
    r->mip_slice = p->Tex2D.MipSlice;
}
VOID   APIENTRY MaliD3D11DestroyRtv(D3D10DDI_HDEVICE h, D3D10DDI_HRENDERTARGETVIEW hv) { (void)h; if (hv.pDrvPrivate) memset(hv.pDrvPrivate, 0, sizeof(MaliD3D11Rtv)); }

SIZE_T APIENTRY MaliD3D11CalcPrivateDsvSize(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *p) { (void)h; (void)p; return sizeof(MaliD3D11Dsv); }
VOID   APIENTRY MaliD3D11CreateDsv(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *p, D3D10DDI_HDEPTHSTENCILVIEW hv, D3D10DDI_HRTDEPTHSTENCILVIEW hrt)
{
    (void)h; (void)hrt;
    MaliD3D11Dsv *d = (MaliD3D11Dsv *)hv.pDrvPrivate;
    if (!d || !p) return;
    memset(d, 0, sizeof(*d));
    d->resource = (MaliD3D11Resource *)p->hDrvResource.pDrvPrivate;
    d->format = p->Format;
    d->mip_slice = p->Tex2D.MipSlice;
    d->flags = p->Flags;
}
VOID   APIENTRY MaliD3D11DestroyDsv(D3D10DDI_HDEVICE h, D3D10DDI_HDEPTHSTENCILVIEW hv) { (void)h; if (hv.pDrvPrivate) memset(hv.pDrvPrivate, 0, sizeof(MaliD3D11Dsv)); }

SIZE_T APIENTRY MaliD3D11CalcPrivateUavSize(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *p) { (void)h; (void)p; return sizeof(MaliD3D11Uav); }
VOID   APIENTRY MaliD3D11CreateUav(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *p, D3D11DDI_HUNORDEREDACCESSVIEW hv, D3D11DDI_HRTUNORDEREDACCESSVIEW hrt)
{
    (void)h; (void)hrt;
    MaliD3D11Uav *u = (MaliD3D11Uav *)hv.pDrvPrivate;
    if (!u || !p) return;
    memset(u, 0, sizeof(*u));
    u->resource = (MaliD3D11Resource *)p->hDrvResource.pDrvPrivate;
    u->format = p->Format;
    u->first_element = p->Buffer.FirstElement;
    u->num_elements = p->Buffer.NumElements;
    u->flags = p->Buffer.Flags;
}
VOID   APIENTRY MaliD3D11DestroyUav(D3D10DDI_HDEVICE h, D3D11DDI_HUNORDEREDACCESSVIEW hv) { (void)h; if (hv.pDrvPrivate) memset(hv.pDrvPrivate, 0, sizeof(MaliD3D11Uav)); }

VOID APIENTRY MaliD3D11ClearRtv(D3D10DDI_HDEVICE h, D3D10DDI_HRENDERTARGETVIEW hRTV, FLOAT ColorRGBA[4])
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    MaliD3D11Rtv *rtv = (MaliD3D11Rtv *)hRTV.pDrvPrivate;
    if (!dev || !rtv || !ColorRGBA)
        return;
    if (dev->is_deferred) {
        MaliD3D11DeferredOp op = {0};
        op.kind = MALI_D3D11_OP_CLEAR_RTV;
        op.target = rtv;
        memcpy(op.rgba, ColorRGBA, sizeof(op.rgba));
        MaliD3D11RecordDeferredOp(dev, &op);
        return;
    }
    if (!rtv->resource || !rtv->resource->bo.gpu_va)
        return;
    MaliD3D11Resource *res = rtv->resource;
    const uint32_t packed = PackColor(rtv->format, ColorRGBA);
    if (MaliV9BlitFill2D(&dev->blitter, &res->bo, res->width, res->height,
                         res->row_pitch, packed, &res->last_fence)) {
        dev->last_submit_fence = res->last_fence;
        return;
    }
    if (res->bo.cpu_va) {
        for (uint32_t y = 0; y < res->height; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)res->bo.cpu_va + (size_t)y * res->row_pitch);
            for (uint32_t x = 0; x < res->width; ++x)
                row[x] = packed;
        }
        MaliGpuBridgeMarkDirty(dev->bridge, res->bo.handle, 0ull, res->bo.size);
    }
}

VOID APIENTRY MaliD3D11ClearDsv(D3D10DDI_HDEVICE h, D3D10DDI_HDEPTHSTENCILVIEW hDSV, UINT Flags, FLOAT Depth, UINT8 Stencil)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    MaliD3D11Dsv *dsv = (MaliD3D11Dsv *)hDSV.pDrvPrivate;
    if (!dev || dev->is_deferred || !dsv || !dsv->resource || !dsv->resource->bo.gpu_va)
        return;
    MaliD3D11Resource *res = dsv->resource;
    uint32_t word = 0u;
    if (dsv->format == DXGI_FORMAT_D32_FLOAT) {
        if (Flags & D3D10_DDI_CLEAR_DEPTH)
            memcpy(&word, &Depth, sizeof(word));
    } else {
        const float c = Depth < 0.0f ? 0.0f : (Depth > 1.0f ? 1.0f : Depth);
        word = ((Flags & D3D10_DDI_CLEAR_DEPTH) ? ((uint32_t)(c * 16777215.0f + 0.5f) & 0xFFFFFFu) : 0u) |
               ((Flags & D3D10_DDI_CLEAR_STENCIL) ? ((uint32_t)Stencil << 24) : 0u);
    }
    if (MaliV9BlitFill2D(&dev->blitter, &res->bo, res->width, res->height,
                         res->row_pitch, word, &res->last_fence)) {
        dev->last_submit_fence = res->last_fence;
        return;
    }
    if (res->bo.cpu_va) {
        for (uint32_t y = 0; y < res->height; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)res->bo.cpu_va + (size_t)y * res->row_pitch);
            for (uint32_t x = 0; x < res->width; ++x)
                row[x] = word;
        }
        MaliGpuBridgeMarkDirty(dev->bridge, res->bo.handle, 0ull, res->bo.size);
    }
}

VOID APIENTRY MaliD3D11ClearUavUint(D3D10DDI_HDEVICE h, D3D11DDI_HUNORDEREDACCESSVIEW hUAV, const UINT Values[4])
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    MaliD3D11Uav *uav = (MaliD3D11Uav *)hUAV.pDrvPrivate;
    if (!dev || !uav || !Values)
        return;
    if (dev->is_deferred) {
        MaliD3D11DeferredOp op = {0};
        op.kind = MALI_D3D11_OP_CLEAR_UAV_UINT;
        op.target = uav;
        memcpy(op.uval, Values, sizeof(op.uval));
        MaliD3D11RecordDeferredOp(dev, &op);
        return;
    }
    if (!uav->resource || !uav->resource->bo.gpu_va)
        return;
    const uint32_t count = (uint32_t)(uav->resource->bo.size / 4ull);
    if (MaliV9BlitFill32(&dev->blitter, &uav->resource->bo, 0ull, count, Values[0], &uav->resource->last_fence)) {
        dev->last_submit_fence = uav->resource->last_fence;
        return;
    }
    if (uav->resource->bo.cpu_va) {
        uint32_t *words = (uint32_t *)uav->resource->bo.cpu_va;
        for (uint32_t i = 0u; i < count; ++i)
            words[i] = Values[0];
        MaliGpuBridgeMarkDirty(dev->bridge, uav->resource->bo.handle, 0ull, uav->resource->bo.size);
    }
}

VOID APIENTRY MaliD3D11ClearUavFloat(D3D10DDI_HDEVICE h, D3D11DDI_HUNORDEREDACCESSVIEW hUAV, const FLOAT Values[4])
{
    if (!Values)
        return;
    UINT raw[4] = {0};
    memcpy(raw, Values, sizeof(raw));
    MaliD3D11ClearUavUint(h, hUAV, raw);
}

VOID APIENTRY MaliD3D11_1ClearView(D3D10DDI_HDEVICE h, D3D11DDI_HANDLETYPE viewType, VOID *hView,
                                   const FLOAT Color[4], const D3D10_DDI_RECT *pRects, UINT NumRects)
{
    (void)pRects; (void)NumRects;
    if (!hView || !Color)
        return;
    FLOAT copy[4] = { Color[0], Color[1], Color[2], Color[3] };
    if (viewType == D3D10DDI_HT_RENDERTARGETVIEW) {
        D3D10DDI_HRENDERTARGETVIEW hr = { hView };
        MaliD3D11ClearRtv(h, hr, copy);
    } else if (viewType == D3D11DDI_HT_UNORDEREDACCESSVIEW) {
        D3D11DDI_HUNORDEREDACCESSVIEW hu = { hView };
        MaliD3D11ClearUavFloat(h, hu, copy);
    }
}

VOID APIENTRY MaliD3D11CopyStructureCount(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hDstBuf, UINT DstByteOff,
                                          D3D11DDI_HUNORDEREDACCESSVIEW hSrcUav)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    MaliD3D11Resource *dst = (MaliD3D11Resource *)hDstBuf.pDrvPrivate;
    MaliD3D11Uav *uav = (MaliD3D11Uav *)hSrcUav.pDrvPrivate;
    if (!dev || !dst || !uav || !dst->bo.cpu_va || (uint64_t)DstByteOff + 4ull > dst->bo.size)
        return;
    memcpy((uint8_t *)dst->bo.cpu_va + DstByteOff, &uav->structure_count, 4u);
    MaliGpuBridgeMarkDirty(dev->bridge, dst->bo.handle, DstByteOff, 4u);
}
