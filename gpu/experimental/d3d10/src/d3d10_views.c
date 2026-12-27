/* SPDX-License-Identifier: MIT */
/*
 * d3d10_views.c - RTV/DSV/SRV creation and GPU/WC render-target clear execution.
 */
#include "d3d10_modules.h"
#include <string.h>

static uint8_t FloatToUnorm8(float v)
{
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    return (uint8_t)(v * 255.0f + 0.5f);
}

static uint32_t PackClearPixel(DXGI_FORMAT fmt, const FLOAT c[4])
{
    const uint8_t r = FloatToUnorm8(c[0]);
    const uint8_t g = FloatToUnorm8(c[1]);
    const uint8_t b = FloatToUnorm8(c[2]);
    const uint8_t a = FloatToUnorm8(c[3]);
    if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
        fmt == DXGI_FORMAT_B8G8R8X8_UNORM || fmt == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB) {
        return (uint32_t)b | ((uint32_t)g << 8) | ((uint32_t)r << 16) | ((uint32_t)a << 24);
    }
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

SIZE_T APIENTRY MaliD3D10CalcPrivateSrvSize(D3D10DDI_HDEVICE hDevice,
                                            const D3D10DDIARG_CREATESHADERRESOURCEVIEW *pCreate)
{
    (void)hDevice; (void)pCreate;
    return sizeof(MaliD3D10Srv);
}

VOID APIENTRY MaliD3D10CreateSrv(D3D10DDI_HDEVICE hDevice,
                                 const D3D10DDIARG_CREATESHADERRESOURCEVIEW *pCreate,
                                 D3D10DDI_HSHADERRESOURCEVIEW hView,
                                 D3D10DDI_HRTSHADERRESOURCEVIEW hRTView)
{
    (void)hDevice; (void)hRTView;
    MaliD3D10Srv *srv = (MaliD3D10Srv *)hView.pDrvPrivate;
    if (!srv || !pCreate)
        return;
    memset(srv, 0, sizeof(*srv));
    srv->resource = (MaliD3D10Resource *)pCreate->hDrvResource.pDrvPrivate;
    srv->format = pCreate->Format;
    srv->most_detailed_mip = pCreate->Tex2D.MostDetailedMip;
    srv->mip_levels = pCreate->Tex2D.MipLevels;
}

SIZE_T APIENTRY MaliD3D10_1CalcPrivateSrvSize(D3D10DDI_HDEVICE hDevice,
                                              const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *pCreate)
{
    (void)hDevice; (void)pCreate;
    return sizeof(MaliD3D10Srv);
}

VOID APIENTRY MaliD3D10_1CreateSrv(D3D10DDI_HDEVICE hDevice,
                                   const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *pCreate,
                                   D3D10DDI_HSHADERRESOURCEVIEW hView,
                                   D3D10DDI_HRTSHADERRESOURCEVIEW hRTView)
{
    (void)hDevice; (void)hRTView;
    MaliD3D10Srv *srv = (MaliD3D10Srv *)hView.pDrvPrivate;
    if (!srv || !pCreate)
        return;
    memset(srv, 0, sizeof(*srv));
    srv->resource = (MaliD3D10Resource *)pCreate->hDrvResource.pDrvPrivate;
    srv->format = pCreate->Format;
    srv->most_detailed_mip = pCreate->Tex2D.MostDetailedMip;
    srv->mip_levels = pCreate->Tex2D.MipLevels;
}

VOID APIENTRY MaliD3D10DestroySrv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hView)
{
    (void)hDevice;
    if (hView.pDrvPrivate)
        memset(hView.pDrvPrivate, 0, sizeof(MaliD3D10Srv));
}

SIZE_T APIENTRY MaliD3D10CalcPrivateRtvSize(D3D10DDI_HDEVICE hDevice,
                                            const D3D10DDIARG_CREATERENDERTARGETVIEW *pCreate)
{
    (void)hDevice; (void)pCreate;
    return sizeof(MaliD3D10Rtv);
}

VOID APIENTRY MaliD3D10CreateRtv(D3D10DDI_HDEVICE hDevice,
                                 const D3D10DDIARG_CREATERENDERTARGETVIEW *pCreate,
                                 D3D10DDI_HRENDERTARGETVIEW hView,
                                 D3D10DDI_HRTRENDERTARGETVIEW hRTView)
{
    (void)hDevice; (void)hRTView;
    MaliD3D10Rtv *rtv = (MaliD3D10Rtv *)hView.pDrvPrivate;
    if (!rtv || !pCreate)
        return;
    memset(rtv, 0, sizeof(*rtv));
    rtv->resource = (MaliD3D10Resource *)pCreate->hDrvResource.pDrvPrivate;
    rtv->format = pCreate->Format;
    rtv->mip_slice = pCreate->Tex2D.MipSlice;
    rtv->first_array_slice = pCreate->Tex2D.FirstArraySlice;
    rtv->array_size = pCreate->Tex2D.ArraySize ? pCreate->Tex2D.ArraySize : 1u;
}

VOID APIENTRY MaliD3D10DestroyRtv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRENDERTARGETVIEW hView)
{
    (void)hDevice;
    if (hView.pDrvPrivate)
        memset(hView.pDrvPrivate, 0, sizeof(MaliD3D10Rtv));
}

SIZE_T APIENTRY MaliD3D10CalcPrivateDsvSize(D3D10DDI_HDEVICE hDevice,
                                            const D3D10DDIARG_CREATEDEPTHSTENCILVIEW *pCreate)
{
    (void)hDevice; (void)pCreate;
    return sizeof(MaliD3D10Dsv);
}

VOID APIENTRY MaliD3D10CreateDsv(D3D10DDI_HDEVICE hDevice,
                                 const D3D10DDIARG_CREATEDEPTHSTENCILVIEW *pCreate,
                                 D3D10DDI_HDEPTHSTENCILVIEW hView,
                                 D3D10DDI_HRTDEPTHSTENCILVIEW hRTView)
{
    (void)hDevice; (void)hRTView;
    MaliD3D10Dsv *dsv = (MaliD3D10Dsv *)hView.pDrvPrivate;
    if (!dsv || !pCreate)
        return;
    memset(dsv, 0, sizeof(*dsv));
    dsv->resource = (MaliD3D10Resource *)pCreate->hDrvResource.pDrvPrivate;
    dsv->format = pCreate->Format;
    dsv->mip_slice = pCreate->Tex2D.MipSlice;
    dsv->first_array_slice = pCreate->Tex2D.FirstArraySlice;
    dsv->array_size = pCreate->Tex2D.ArraySize ? pCreate->Tex2D.ArraySize : 1u;
}

VOID APIENTRY MaliD3D10DestroyDsv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HDEPTHSTENCILVIEW hView)
{
    (void)hDevice;
    if (hView.pDrvPrivate)
        memset(hView.pDrvPrivate, 0, sizeof(MaliD3D10Dsv));
}

VOID APIENTRY MaliD3D10ClearRtv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRENDERTARGETVIEW hRTV, FLOAT ColorRGBA[4])
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Rtv *rtv = (MaliD3D10Rtv *)hRTV.pDrvPrivate;
    if (!dev || !rtv || !rtv->resource || !rtv->resource->bo.cpu_va || !ColorRGBA)
        return;

    MaliD3D10Resource *res = rtv->resource;
    const uint32_t packed = PackClearPixel(rtv->format, ColorRGBA);

    /* Fast Valhall GPU WRITE_VALUE ZERO path when clearing small/aligned black targets. */
    if (packed == 0u && dev->cmd_bo.cpu_va && res->bo.size <= 2048u && (res->bo.size & 7u) == 0u) {
        MaliValhallChain chain;
        if (MaliValhallChainInit(&chain, dev->cmd_bo.cpu_va, dev->cmd_bo.gpu_va, (uint32_t)dev->cmd_bo.size)) {
            uint16_t dep = 0u;
            bool built = true;
            for (uint64_t off = 0ull; off < res->bo.size; off += 8ull) {
                dep = MaliValhallEmitWriteValueZero(&chain, res->bo.gpu_va + off, dep, false);
                if (!dep) {
                    built = false;
                    break;
                }
            }
            if (built && MaliGpuBridgeSubmitNode(dev->bridge, MALI_GPU_NODE_FRAGMENT,
                                                 MaliValhallChainHeadVa(&chain),
                                                 &res->bo.handle, 1u, &res->last_fence)) {
                dev->last_submit_fence = res->last_fence;
                return;
            }
        }
    }

    /* Native Valhall v9 GPU Compute 2D Clear on Node 1 (JS1) — zero CPU WC pixel loop! */
    if (MaliV9BlitFill2D(&dev->blitter, &res->bo, res->width, res->height,
                         res->row_pitch, packed, &res->last_fence)) {
        dev->last_submit_fence = res->last_fence;
        return;
    }

    /* Fallback for non-32bpp experimental targets. */
    for (uint32_t y = 0; y < res->height; ++y) {
        uint32_t *row = (uint32_t *)((uint8_t *)res->bo.cpu_va + (size_t)y * res->row_pitch);
        for (uint32_t x = 0; x < res->width; ++x)
            row[x] = packed;
    }
    MaliGpuBridgeMarkDirty(dev->bridge, res->bo.handle, 0ull, res->bo.size);
}

VOID APIENTRY MaliD3D10ClearDsv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HDEPTHSTENCILVIEW hDSV,
                                UINT Flags, FLOAT Depth, UINT8 Stencil)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Dsv *dsv = (MaliD3D10Dsv *)hDSV.pDrvPrivate;
    if (!dev || !dsv || !dsv->resource || !dsv->resource->bo.gpu_va)
        return;

    MaliD3D10Resource *res = dsv->resource;
    uint32_t word = 0u;
    if (dsv->format == DXGI_FORMAT_D32_FLOAT) {
        if (Flags & D3D10_DDI_CLEAR_DEPTH)
            memcpy(&word, &Depth, sizeof(word));
    } else {
        const float clamped = (Depth < 0.0f) ? 0.0f : (Depth > 1.0f ? 1.0f : Depth);
        const uint32_t d24 = (uint32_t)(clamped * 16777215.0f + 0.5f) & 0xFFFFFFu;
        word = ((Flags & D3D10_DDI_CLEAR_DEPTH) ? d24 : 0u) |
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
