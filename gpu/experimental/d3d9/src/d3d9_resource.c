/* SPDX-License-Identifier: MIT */
/*
 * d3d9_resource.c - Direct3D 9Ex resources, GPU Compute Blitter Clear/ColorFill/
 * DepthFill/Blt, and real WDDM Present forwarding.
 */
#include "d3d9_modules.h"
#include <stdlib.h>
#include <string.h>

HRESULT APIENTRY MaliD3D9CreateResource(HANDLE hDevice, D3DDDIARG_CREATERESOURCE *pRes)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !dev->bridge || !pRes) return E_INVALIDARG;

    MaliD3D9Resource *r = (MaliD3D9Resource *)calloc(1u, sizeof(*r));
    if (!r) return E_OUTOFMEMORY;

    r->dev         = dev;
    r->rt_resource = pRes->hResource;
    r->format      = pRes->Format;
    r->flags       = pRes->Flags;
    r->dxgi_format = MaliD3D9FormatToDxgi(pRes->Format, &r->bpp);

    const uint32_t w = (pRes->pSurfList && pRes->SurfCount > 0u && pRes->pSurfList[0].Width)  ? pRes->pSurfList[0].Width  : 64u;
    const uint32_t h = (pRes->pSurfList && pRes->SurfCount > 0u && pRes->pSurfList[0].Height) ? pRes->pSurfList[0].Height : 1u;
    r->width       = w;
    r->height      = h;
    r->row_pitch   = (h > 1u) ? ((w * r->bpp + 63u) & ~63u) : w;
    r->total_bytes = (uint64_t)r->row_pitch * (uint64_t)h;
    if (r->total_bytes < 4096ull) r->total_bytes = 4096ull;

    bool ok = false;
    if ((pRes->Flags.Primary || pRes->Flags.SharedResource) && h > 1u &&
        MaliDxgiIsWddmSharedSurfaceFormat(r->dxgi_format)) {
        ok = MaliWddmRuntimeAllocSurface(&dev->rt_ctx, r->rt_resource, w, h,
                                         r->dxgi_format, pRes->Flags.Primary != 0u, true, &r->bo);
        if (ok && r->bo.row_pitch) {
            r->row_pitch   = r->bo.row_pitch;
            r->total_bytes = r->bo.size;
        }
    }
    if (!ok) {
        ok = MaliGpuBridgeAllocBo(dev->bridge, r->total_bytes, MALI_BO_FLAG_CPU_VISIBLE, &r->bo);
    }
    if (!ok) {
        free(r);
        return E_OUTOFMEMORY;
    }
    if (pRes->pSurfList && pRes->SurfCount > 0u && pRes->pSurfList[0].pSysMem && r->bo.cpu_va) {
        const uint32_t sp = pRes->pSurfList[0].SysMemPitch ? pRes->pSurfList[0].SysMemPitch : (w * r->bpp);
        for (uint32_t y = 0u; y < h; ++y) {
            const uint32_t copy_w = (w * r->bpp <= r->row_pitch) ? (w * r->bpp) : r->row_pitch;
            memcpy((uint8_t *)r->bo.cpu_va + (size_t)y * r->row_pitch,
                   (const uint8_t *)pRes->pSurfList[0].pSysMem + (size_t)y * sp, copy_w);
        }
        MaliGpuBridgeMarkDirty(dev->bridge, r->bo.handle, 0ull, r->total_bytes);
    }

    pRes->hResource = (HANDLE)r;
    return S_OK;
}

HRESULT APIENTRY MaliD3D9DestroyResource(HANDLE hDevice, HANDLE hRes)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    MaliD3D9Resource *r = (MaliD3D9Resource *)hRes;
    if (!r) return S_OK;
    if (dev && dev->bridge && r->bo.handle) {
        MaliGpuBridgeWaitFence(dev->bridge, &r->last_fence, 2000u);
        if (r->bo.flags & MALI_BO_FLAG_RUNTIME_OWNED)
            MaliWddmRuntimeFreeSurface(&dev->rt_ctx, &r->bo, r->rt_resource);
        else
            MaliGpuBridgeFreeBo(dev->bridge, &r->bo);
    }
    free(r);
    return S_OK;
}

HRESULT APIENTRY MaliD3D9Lock(HANDLE hDevice, D3DDDIARG_LOCK *pLock)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !pLock) return E_INVALIDARG;
    MaliD3D9Resource *r = (MaliD3D9Resource *)pLock->hResource;
    if (!r || !r->bo.cpu_va) return E_INVALIDARG;
    if (!pLock->Flags.DoNotWait) {
        if (r->last_fence.node_value[0] || r->last_fence.node_value[1])
            MaliGpuBridgeWaitFence(dev->bridge, &r->last_fence, 2000u);
        if (r->bo.flags & MALI_BO_FLAG_RUNTIME_OWNED)
            MaliWddmRuntimeSyncCpuRead(&dev->rt_ctx, &r->bo);
        else
            MaliGpuBridgeSyncCpuRead(dev->bridge, r->bo.handle, 0ull, r->total_bytes);
    }
    pLock->pSurfData  = r->bo.cpu_va;
    pLock->Pitch      = r->row_pitch;
    pLock->SlicePitch = (UINT)r->total_bytes;
    r->lock_count++;
    return S_OK;
}

HRESULT APIENTRY MaliD3D9Unlock(HANDLE hDevice, CONST D3DDDIARG_UNLOCK *pUnlock)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !pUnlock) return E_INVALIDARG;
    MaliD3D9Resource *r = (MaliD3D9Resource *)pUnlock->hResource;
    if (!r) return E_INVALIDARG;
    if (r->lock_count > 0u) r->lock_count--;
    MaliGpuBridgeMarkDirty(dev->bridge, r->bo.handle, 0ull, r->total_bytes);
    return S_OK;
}

HRESULT APIENTRY MaliD3D9Clear(HANDLE hDevice, CONST D3DDDIARG_CLEAR *pClear, UINT numRects, CONST RECT *pRects)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    (void)numRects; (void)pRects;
    if (!dev || !pClear) return E_INVALIDARG;

    if ((pClear->Flags & D3DCLEAR_TARGET) && dev->rts[0] && dev->rts[0]->bo.gpu_va) {
        MaliD3D9Resource *rt = dev->rts[0];
        MaliV9BlitFill2D(&dev->blitter, &rt->bo, rt->width, rt->height, rt->row_pitch,
                         pClear->FillColor, &rt->last_fence);
    }
    if ((pClear->Flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && dev->dsv && dev->dsv->bo.gpu_va) {
        MaliD3D9Resource *ds = dev->dsv;
        const uint32_t d24 = (uint32_t)(pClear->FillDepth * 16777215.0f) & 0x00FFFFFFu;
        const uint32_t zpack = (d24 << 8) | (pClear->FillStencil & 0xFFu);
        MaliV9BlitFill2D(&dev->blitter, &ds->bo, ds->width, ds->height, ds->row_pitch,
                         zpack, &ds->last_fence);
    }
    dev->clear_count++;
    return S_OK;
}

HRESULT APIENTRY MaliD3D9ColorFill(HANDLE hDevice, CONST D3DDDIARG_COLORFILL *pFill)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !pFill) return E_INVALIDARG;
    MaliD3D9Resource *r = (MaliD3D9Resource *)pFill->hResource;
    if (r && r->bo.gpu_va) {
        MaliV9BlitFill2D(&dev->blitter, &r->bo, r->width, r->height, r->row_pitch,
                         (uint32_t)pFill->Color, &r->last_fence);
        dev->clear_count++;
    }
    return S_OK;
}

HRESULT APIENTRY MaliD3D9DepthFill(HANDLE hDevice, CONST D3DDDIARG_DEPTHFILL *pFill)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !pFill) return E_INVALIDARG;
    MaliD3D9Resource *r = (MaliD3D9Resource *)pFill->hResource;
    if (r && r->bo.gpu_va) {
        MaliV9BlitFill2D(&dev->blitter, &r->bo, r->width, r->height, r->row_pitch,
                         pFill->Depth, &r->last_fence);
        dev->clear_count++;
    }
    return S_OK;
}

HRESULT APIENTRY MaliD3D9Blt(HANDLE hDevice, CONST D3DDDIARG_BLT *pBlt)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !pBlt) return E_INVALIDARG;
    MaliD3D9Resource *dst = (MaliD3D9Resource *)pBlt->hDstResource;
    MaliD3D9Resource *src = (MaliD3D9Resource *)pBlt->hSrcResource;
    if (dst && src && dst->bo.gpu_va && src->bo.gpu_va) {
        const uint32_t w = dst->width < src->width ? dst->width : src->width;
        const uint32_t h = dst->height < src->height ? dst->height : src->height;
        MaliV9BlitCopy2D(&dev->blitter, &dst->bo, 0u, 0u, dst->row_pitch,
                         &src->bo, 0u, 0u, src->row_pitch, w, h, dst->bpp, &dst->last_fence);
        dev->blt_count++;
    }
    return S_OK;
}

HRESULT APIENTRY MaliD3D9TexBlt(HANDLE hDevice, CONST D3DDDIARG_TEXBLT *pBlt)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !pBlt) return E_INVALIDARG;
    MaliD3D9Resource *dst = (MaliD3D9Resource *)pBlt->hDstResource;
    MaliD3D9Resource *src = (MaliD3D9Resource *)pBlt->hSrcResource;
    if (dst && src && dst->bo.gpu_va && src->bo.gpu_va) {
        const uint64_t n = dst->total_bytes < src->total_bytes ? dst->total_bytes : src->total_bytes;
        MaliV9BlitCopy32(&dev->blitter, &dst->bo, 0ull, &src->bo, 0ull, n, &dst->last_fence);
        dev->blt_count++;
    }
    return S_OK;
}

HRESULT APIENTRY MaliD3D9BufBlt(HANDLE hDevice, CONST D3DDDIARG_BUFFERBLT *pBlt)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !pBlt) return E_INVALIDARG;
    MaliD3D9Resource *dst = (MaliD3D9Resource *)pBlt->hDstResource;
    MaliD3D9Resource *src = (MaliD3D9Resource *)pBlt->hSrcResource;
    if (dst && src && dst->bo.gpu_va && src->bo.gpu_va) {
        const uint64_t n = pBlt->SrcRange.Size ? (uint64_t)pBlt->SrcRange.Size
                           : (dst->total_bytes < src->total_bytes ? dst->total_bytes : src->total_bytes);
        MaliV9BlitCopy32(&dev->blitter, &dst->bo, pBlt->Offset, &src->bo, pBlt->SrcRange.Offset, n, &dst->last_fence);
        dev->blt_count++;
    }
    return S_OK;
}

HRESULT APIENTRY MaliD3D9Present(HANDLE hDevice, CONST D3DDDIARG_PRESENT *pPres)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !dev->bridge || !pPres) return E_INVALIDARG;
    dev->present_count++;
    if (dev->callbacks.pfnPresentCb && pPres->hSrcResource) {
        HANDLE hCtx = NULL;
        HRESULT ord = MaliWddmRuntimeOrderPresent(&dev->rt_ctx, &hCtx);
        if (FAILED(ord)) return ord;
        MaliD3D9Resource *src = (MaliD3D9Resource *)pPres->hSrcResource;
        MaliD3D9Resource *dst = (MaliD3D9Resource *)pPres->hDstResource;
        D3DDDICB_PRESENT cb = {0};
        cb.hSrcAllocation = src ? src->bo.handle : 0u;
        cb.hDstAllocation = dst ? dst->bo.handle : 0u;
        cb.hContext = hCtx;
        return dev->callbacks.pfnPresentCb(dev->rt_device, &cb);
    }
    MaliGpuBridgeFlushBatch(dev->bridge);
    MaliGpuBridgeDrain(dev->bridge, 3000u);
    return S_OK;
}

HRESULT APIENTRY MaliD3D9Present1(HANDLE hDevice, CONST D3DDDIARG_PRESENT1 *pPres)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev || !dev->bridge || !pPres) return E_INVALIDARG;
    dev->present_count++;
    if (dev->callbacks.pfnPresentCb && pPres->phSrcResources && pPres->SrcResources > 0u) {
        HANDLE hCtx = NULL;
        HRESULT ord = MaliWddmRuntimeOrderPresent(&dev->rt_ctx, &hCtx);
        if (FAILED(ord)) return ord;
        MaliD3D9Resource *src = (MaliD3D9Resource *)pPres->phSrcResources[0].hResource;
        MaliD3D9Resource *dst = (MaliD3D9Resource *)pPres->hDstResource;
        D3DDDICB_PRESENT cb = {0};
        cb.hSrcAllocation = src ? src->bo.handle : 0u;
        cb.hDstAllocation = dst ? dst->bo.handle : 0u;
        cb.hContext = hCtx;
        return dev->callbacks.pfnPresentCb(dev->rt_device, &cb);
    }
    MaliGpuBridgeFlushBatch(dev->bridge);
    MaliGpuBridgeDrain(dev->bridge, 3000u);
    return S_OK;
}
