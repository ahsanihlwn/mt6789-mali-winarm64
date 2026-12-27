/* SPDX-License-Identifier: MIT */
/*
 * d3d11_resource.c - D3D11 / D3D11.1 resources, structured/raw buffers, Discard, MinLOD, and copies.
 */
#include "d3d11_modules.h"
#include <string.h>

static uint32_t MinU32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static uint64_t MinU64(uint64_t a, uint64_t b) { return a < b ? a : b; }

SIZE_T APIENTRY MaliD3D11CalcPrivateResourceSize(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE *pCreate)
{
    (void)hDevice; (void)pCreate;
    return sizeof(MaliD3D11Resource);
}

SIZE_T APIENTRY MaliD3D11CalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE *pOpen)
{
    (void)hDevice; (void)pOpen;
    return sizeof(MaliD3D11Resource);
}

VOID APIENTRY MaliD3D11CreateResource(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE *pCreate,
                                      D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRTResource)
{
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    MaliD3D11Resource *res = (MaliD3D11Resource *)hResource.pDrvPrivate;
    if (!dev || !pCreate || !res)
        return;

    memset(res, 0, sizeof(*res));
    res->rt_resource = hRTResource;
    res->dimension = pCreate->ResourceDimension;
    res->format = pCreate->Format;
    res->byte_stride = pCreate->ByteStride;
    res->usage = pCreate->Usage;
    res->bind_flags = pCreate->BindFlags;
    res->map_flags = pCreate->MapFlags;
    res->misc_flags = pCreate->MiscFlags;
    res->mip_levels = pCreate->MipLevels ? pCreate->MipLevels : 1u;
    res->array_size = pCreate->ArraySize ? pCreate->ArraySize : 1u;
    res->is_primary = (pCreate->pPrimaryDesc != NULL);
    res->is_shared = (pCreate->MiscFlags & (D3D10_DDI_RESOURCE_MISC_SHARED | D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE)) != 0u;

    res->width = pCreate->pMipInfoList ? pCreate->pMipInfoList[0].TexelWidth : 1u;
    res->height = pCreate->pMipInfoList ? pCreate->pMipInfoList[0].TexelHeight : 1u;
    res->depth = pCreate->pMipInfoList ? pCreate->pMipInfoList[0].TexelDepth : 1u;
    if (!res->width) res->width = 1u;
    if (!res->height) res->height = 1u;
    if (!res->depth) res->depth = 1u;

    MaliSubresourceLayout lay = {0};
    if (res->dimension == D3D10DDIRESOURCE_BUFFER) {
        res->row_pitch = res->width;
        res->slice_pitch = res->width;
    } else if (MaliDxgiCalcSubresourceLayout((uint32_t)res->format, res->width, res->height, res->depth, 0u, 64u, &lay)) {
        res->row_pitch = lay.row_pitch;
        res->slice_pitch = lay.slice_pitch;
    } else {
        res->row_pitch = res->width * 4u;
        res->slice_pitch = (uint64_t)res->row_pitch * res->height;
    }

    bool ok = false;
    const bool wants_wddm_surface =
        (res->is_shared || res->is_primary || (res->bind_flags & D3D10_DDI_BIND_PRESENT) != 0u) &&
        res->dimension == D3D10DDIRESOURCE_TEXTURE2D &&
        MaliDxgiIsWddmSharedSurfaceFormat((uint32_t)res->format);
    if (wants_wddm_surface) {
        ok = MaliWddmRuntimeAllocSurface(&dev->rt_ctx, hRTResource.handle,
                                         res->width, res->height, (uint32_t)res->format,
                                         res->is_primary, true, &res->bo);
        if (!ok) {
            ok = MaliGpuBridgeAllocSharedSurface(dev->bridge, res->width, res->height,
                                                 (uint32_t)res->format, &res->bo);
        }
        if (ok && res->bo.row_pitch) {
            res->row_pitch = res->bo.row_pitch;
            res->slice_pitch = (uint64_t)res->row_pitch * res->height;
        }
    } else {
        const uint64_t total = (res->dimension == D3D10DDIRESOURCE_BUFFER)
                                   ? (uint64_t)res->width
                                   : MaliDxgiCalcResourceBytes((uint32_t)res->format, res->width,
                                                               res->height, res->depth,
                                                               res->mip_levels, res->array_size, 64u);
        ok = MaliGpuBridgeAllocBo(dev->bridge, total,
                                  MALI_BO_FLAG_CPU_VISIBLE | (res->is_primary ? MALI_BO_FLAG_SCANOUT : 0u),
                                  &res->bo);
    }

    if (!ok) {
        D3D11SetDeviceError(dev, E_OUTOFMEMORY);
        return;
    }

    if (pCreate->pInitialDataUP && pCreate->pInitialDataUP[0].pSysMem && res->bo.cpu_va) {
        const D3D10_DDIARG_SUBRESOURCE_UP *init = &pCreate->pInitialDataUP[0];
        if (res->dimension == D3D10DDIRESOURCE_BUFFER) {
            memcpy(res->bo.cpu_va, init->pSysMem, (size_t)MinU64(res->width, res->bo.size));
        } else {
            const uint32_t row = MinU32(init->SysMemPitch ? init->SysMemPitch : res->row_pitch, res->row_pitch);
            for (uint32_t y = 0; y < res->height; ++y) {
                memcpy((uint8_t *)res->bo.cpu_va + (size_t)y * res->row_pitch,
                       (const uint8_t *)init->pSysMem + (size_t)y * (init->SysMemPitch ? init->SysMemPitch : row),
                       row);
            }
        }
        MaliGpuBridgeMarkDirty(dev->bridge, res->bo.handle, 0ull, res->bo.size);
    }
}

VOID APIENTRY MaliD3D11OpenResource(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE *pOpen,
                                    D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRTResource)
{
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    MaliD3D11Resource *res = (MaliD3D11Resource *)hResource.pDrvPrivate;
    if (!dev || !pOpen || !res)
        return;
    memset(res, 0, sizeof(*res));
    res->rt_resource = hRTResource;
    res->is_shared = true;
    res->dimension = D3D10DDIRESOURCE_TEXTURE2D;
    res->format = DXGI_FORMAT_B8G8R8A8_UNORM;
    res->width = 64u;
    res->height = 64u;
    res->depth = 1u;
    res->mip_levels = 1u;
    res->array_size = 1u;
    bool opened = false;
    if (pOpen->NumAllocations > 0u && pOpen->pOpenAllocationInfo2) {
        uint32_t w = 0u, h = 0u, dxgi_fmt = 87u;
        opened = MaliWddmRuntimeOpenSurface(&dev->rt_ctx,
                                            pOpen->pOpenAllocationInfo2[0].hAllocation,
                                            pOpen->pOpenAllocationInfo2[0].pPrivateDriverData,
                                            pOpen->pOpenAllocationInfo2[0].PrivateDriverDataSize,
                                            true, &res->bo, &w, &h, &dxgi_fmt);
        if (opened) {
            res->width = w;
            res->height = h;
            res->format = (DXGI_FORMAT)dxgi_fmt;
            res->row_pitch = res->bo.row_pitch;
            res->slice_pitch = (uint64_t)res->row_pitch * res->height;
        }
    }
    if (!opened) {
        if (MaliGpuBridgeAllocSharedSurface(dev->bridge, res->width, res->height, (uint32_t)res->format, &res->bo)) {
            res->row_pitch = res->bo.row_pitch;
            res->slice_pitch = (uint64_t)res->row_pitch * res->height;
        } else {
            D3D11SetDeviceError(dev, E_OUTOFMEMORY);
        }
    }
}

VOID APIENTRY MaliD3D11DestroyResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    MaliD3D11Resource *res = (MaliD3D11Resource *)hResource.pDrvPrivate;
    if (!dev || !res)
        return;
    if (res->bo.handle) {
        if (res->last_fence.node_value[0] || res->last_fence.node_value[1])
            MaliGpuBridgeWaitFence(dev->bridge, &res->last_fence, 3000u);
        if (res->bo.flags & MALI_BO_FLAG_RUNTIME_OWNED)
            MaliWddmRuntimeFreeSurface(&dev->rt_ctx, &res->bo, res->rt_resource.handle);
        else
            MaliGpuBridgeFreeBo(dev->bridge, &res->bo);
    }
    memset(res, 0, sizeof(*res));
}

VOID APIENTRY MaliD3D11ResourceMap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT Subresource,
                                   D3D10_DDI_MAP MapType, UINT Flags, D3D10DDI_MAPPED_SUBRESOURCE *pMapped)
{
    (void)Subresource;
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    MaliD3D11Resource *res = (MaliD3D11Resource *)hResource.pDrvPrivate;
    if (!dev || !res || !pMapped)
        return;
    if ((MapType == D3D10_DDI_MAP_READ || MapType == D3D10_DDI_MAP_READWRITE) &&
        !(Flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)) {
        if (res->last_fence.node_value[0] || res->last_fence.node_value[1])
            MaliGpuBridgeWaitFence(dev->bridge, &res->last_fence, 3000u);
        if (res->bo.flags & MALI_BO_FLAG_RUNTIME_OWNED)
            MaliWddmRuntimeSyncCpuRead(&dev->rt_ctx, &res->bo);
        else
            MaliGpuBridgeSyncCpuRead(dev->bridge, res->bo.handle, 0ull, res->bo.size);
    }
    res->mapped = true;
    pMapped->pData = res->bo.cpu_va;
    pMapped->RowPitch = res->row_pitch;
    pMapped->DepthPitch = (UINT)res->slice_pitch;
}

VOID APIENTRY MaliD3D11ResourceUnmap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT Subresource)
{
    (void)Subresource;
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    MaliD3D11Resource *res = (MaliD3D11Resource *)hResource.pDrvPrivate;
    if (!dev || !res)
        return;
    res->mapped = false;
    if (res->bo.handle)
        MaliGpuBridgeMarkDirty(dev->bridge, res->bo.handle, 0ull, res->bo.size);
}

BOOL APIENTRY MaliD3D11ResourceIsStagingBusy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    MaliD3D11Resource *res = (MaliD3D11Resource *)hResource.pDrvPrivate;
    if (!dev || !res)
        return FALSE;
    return MaliGpuBridgeIsFenceSignaled(dev->bridge, &res->last_fence) ? FALSE : TRUE;
}

VOID APIENTRY MaliD3D11ResourceCopy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc)
{
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    MaliD3D11Resource *dst = (MaliD3D11Resource *)hDst.pDrvPrivate;
    MaliD3D11Resource *src = (MaliD3D11Resource *)hSrc.pDrvPrivate;
    if (!dev || !dst || !src || !dst->bo.gpu_va || !src->bo.gpu_va)
        return;
    const uint64_t bytes = MinU64(dst->bo.size, src->bo.size);
    if (MaliV9BlitCopy32(&dev->blitter, &dst->bo, 0ull, &src->bo, 0ull, bytes, &dst->last_fence))
        dev->last_submit_fence = dst->last_fence;
}

VOID APIENTRY MaliD3D11ResourceCopyRegion(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT DstSub,
                                          UINT DstX, UINT DstY, UINT DstZ, D3D10DDI_HRESOURCE hSrc, UINT SrcSub,
                                          const D3D10_DDI_BOX *pSrcBox)
{
    MaliD3D11_1ResourceCopyRegion(hDevice, hDst, DstSub, DstX, DstY, DstZ, hSrc, SrcSub, pSrcBox, 0u);
}

VOID APIENTRY MaliD3D11_1ResourceCopyRegion(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT DstSub,
                                            UINT DstX, UINT DstY, UINT DstZ, D3D10DDI_HRESOURCE hSrc, UINT SrcSub,
                                            const D3D10_DDI_BOX *pSrcBox, UINT CopyFlags)
{
    (void)DstSub; (void)SrcSub; (void)DstZ; (void)CopyFlags;
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    MaliD3D11Resource *dst = (MaliD3D11Resource *)hDst.pDrvPrivate;
    MaliD3D11Resource *src = (MaliD3D11Resource *)hSrc.pDrvPrivate;
    if (!dev || !dst || !src || !dst->bo.gpu_va || !src->bo.gpu_va)
        return;
    if (!pSrcBox) {
        MaliD3D11ResourceCopy(hDevice, hDst, hSrc);
        return;
    }
    if (dst->dimension == D3D10DDIRESOURCE_BUFFER) {
        if (pSrcBox->right <= pSrcBox->left)
            return;
        const uint64_t len = (uint64_t)(pSrcBox->right - pSrcBox->left);
        if (MaliV9BlitCopy32(&dev->blitter, &dst->bo, (uint64_t)DstX,
                             &src->bo, (uint64_t)pSrcBox->left, len, &dst->last_fence)) {
            dev->last_submit_fence = dst->last_fence;
        }
        return;
    }
    const MaliDxgiFormatInfo *fi = MaliDxgiGetFormatInfo((uint32_t)dst->format);
    const uint32_t bpp = fi ? fi->block_bytes : 4u;
    const uint32_t copy_w = (pSrcBox->right > pSrcBox->left) ? (uint32_t)(pSrcBox->right - pSrcBox->left) : 0u;
    const uint32_t copy_h = (pSrcBox->bottom > pSrcBox->top) ? (uint32_t)(pSrcBox->bottom - pSrcBox->top) : 0u;
    if (copy_w && copy_h &&
        MaliV9BlitCopy2D(&dev->blitter,
                         &dst->bo, DstX, DstY, dst->row_pitch,
                         &src->bo, (uint32_t)pSrcBox->left, (uint32_t)pSrcBox->top, src->row_pitch,
                         copy_w, copy_h, bpp, &dst->last_fence)) {
        dev->last_submit_fence = dst->last_fence;
    }
}

VOID APIENTRY MaliD3D11ResourceUpdateSubresourceUP(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT DstSub,
                                                   const D3D10_DDI_BOX *pDstBox, const VOID *pSysMemUP,
                                                   UINT RowPitch, UINT DepthPitch)
{
    MaliD3D11_1ResourceUpdateSubresourceUP(hDevice, hDst, DstSub, pDstBox, pSysMemUP, RowPitch, DepthPitch, 0u);
}

VOID APIENTRY MaliD3D11_1ResourceUpdateSubresourceUP(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT DstSub,
                                                     const D3D10_DDI_BOX *pDstBox, const VOID *pSysMemUP,
                                                     UINT RowPitch, UINT DepthPitch, UINT CopyFlags)
{
    (void)DstSub; (void)DepthPitch; (void)CopyFlags;
    MaliD3D11Device *dev = D3D11CastDevice(hDevice);
    MaliD3D11Resource *dst = (MaliD3D11Resource *)hDst.pDrvPrivate;
    if (!dev || !dst || !dst->bo.cpu_va || !pSysMemUP)
        return;
    if (dst->dimension == D3D10DDIRESOURCE_BUFFER) {
        const uint64_t off = pDstBox ? (uint64_t)pDstBox->left : 0ull;
        const uint64_t len = pDstBox ? (uint64_t)(pDstBox->right - pDstBox->left) : (uint64_t)dst->width;
        if (off < dst->bo.size) {
            const uint64_t clamped = MinU64(len, dst->bo.size - off);
            memcpy((uint8_t *)dst->bo.cpu_va + off, pSysMemUP, (size_t)clamped);
            MaliGpuBridgeMarkDirty(dev->bridge, dst->bo.handle, off, clamped);
        }
        return;
    }
    const uint32_t row = MinU32(RowPitch ? RowPitch : dst->row_pitch, dst->row_pitch);
    const uint32_t rows = pDstBox ? (uint32_t)(pDstBox->bottom - pDstBox->top) : dst->height;
    const uint32_t top = pDstBox ? (uint32_t)pDstBox->top : 0u;
    for (uint32_t y = 0; y < rows && (top + y) < dst->height; ++y) {
        memcpy((uint8_t *)dst->bo.cpu_va + (size_t)(top + y) * dst->row_pitch,
               (const uint8_t *)pSysMemUP + (size_t)y * (RowPitch ? RowPitch : row),
               row);
    }
    MaliGpuBridgeMarkDirty(dev->bridge, dst->bo.handle, 0ull, dst->bo.size);
}

VOID APIENTRY MaliD3D11ResourceResolveSubresource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT DstSub,
                                                  D3D10DDI_HRESOURCE hSrc, UINT SrcSub, DXGI_FORMAT ResolveFormat)
{
    (void)DstSub; (void)SrcSub; (void)ResolveFormat;
    MaliD3D11ResourceCopy(hDevice, hDst, hSrc);
}

VOID APIENTRY MaliD3D11GenMips(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hSRV)
{
    (void)hDevice; (void)hSRV;
}

VOID APIENTRY MaliD3D11SetResourceMinLOD(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hRes, FLOAT MinLOD)
{
    (void)hDevice;
    MaliD3D11Resource *res = (MaliD3D11Resource *)hRes.pDrvPrivate;
    if (res)
        res->min_lod = MinLOD;
}

VOID APIENTRY MaliD3D11_1Discard(D3D10DDI_HDEVICE hDevice, D3D11DDI_HANDLETYPE HandleType, VOID *hResOrView,
                                 const D3D10_DDI_RECT *pRects, UINT NumRects)
{
    (void)hDevice; (void)HandleType; (void)hResOrView; (void)pRects; (void)NumRects;
}

VOID APIENTRY MaliD3D11ResourceHazard(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hRes)
{
    (void)hRes;
    MaliD3D11Flush(hDevice);
}

VOID APIENTRY MaliD3D11SrvHazard(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hSRV, D3D10DDI_HRESOURCE hRes)
{
    (void)hSRV;
    MaliD3D11ResourceHazard(hDevice, hRes);
}
