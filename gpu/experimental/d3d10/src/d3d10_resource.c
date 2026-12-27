/* SPDX-License-Identifier: MIT */
/*
 * d3d10_resource.c - Resource BO allocation, mapping, copies, and subresource uploads.
 */
#include "d3d10_modules.h"
#include <string.h>

static uint32_t MinU32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static uint64_t MinU64(uint64_t a, uint64_t b) { return a < b ? a : b; }

SIZE_T APIENTRY MaliD3D10CalcPrivateResourceSize(D3D10DDI_HDEVICE hDevice,
                                                 const D3D10DDIARG_CREATERESOURCE *pCreate)
{
    (void)hDevice;
    (void)pCreate;
    return sizeof(MaliD3D10Resource);
}

SIZE_T APIENTRY MaliD3D10CalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE hDevice,
                                                       const D3D10DDIARG_OPENRESOURCE *pOpen)
{
    (void)hDevice;
    (void)pOpen;
    return sizeof(MaliD3D10Resource);
}

VOID APIENTRY MaliD3D10CreateResource(D3D10DDI_HDEVICE hDevice,
                                      const D3D10DDIARG_CREATERESOURCE *pCreate,
                                      D3D10DDI_HRESOURCE hResource,
                                      D3D10DDI_HRTRESOURCE hRTResource)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Resource *res = (MaliD3D10Resource *)hResource.pDrvPrivate;
    if (!dev || !pCreate || !res)
        return;

    memset(res, 0, sizeof(*res));
    res->rt_resource = hRTResource;
    res->dimension = pCreate->ResourceDimension;
    res->format = pCreate->Format;
    res->usage = pCreate->Usage;
    res->bind_flags = pCreate->BindFlags;
    res->map_flags = pCreate->MapFlags;
    res->misc_flags = pCreate->MiscFlags;
    res->mip_levels = pCreate->MipLevels ? pCreate->MipLevels : 1u;
    res->array_size = pCreate->ArraySize ? pCreate->ArraySize : 1u;
    res->is_primary = (pCreate->pPrimaryDesc != NULL);
    res->is_shared = (pCreate->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0u;

    res->width = pCreate->pMipInfoList ? pCreate->pMipInfoList[0].TexelWidth : 1u;
    res->height = pCreate->pMipInfoList ? pCreate->pMipInfoList[0].TexelHeight : 1u;
    res->depth = pCreate->pMipInfoList ? pCreate->pMipInfoList[0].TexelDepth : 1u;
    if (res->width == 0u) res->width = 1u;
    if (res->height == 0u) res->height = 1u;
    if (res->depth == 0u) res->depth = 1u;

    MaliSubresourceLayout lay = {0};
    if (res->dimension == D3D10DDIRESOURCE_BUFFER) {
        res->row_pitch = res->width;
        res->slice_pitch = res->width;
    } else if (MaliDxgiCalcSubresourceLayout((uint32_t)res->format, res->width, res->height, res->depth,
                                             0u, 64u, &lay)) {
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
        const uint32_t bo_flags = MALI_BO_FLAG_CPU_VISIBLE |
                                  (res->is_primary ? MALI_BO_FLAG_SCANOUT : 0u);
        ok = MaliGpuBridgeAllocBo(dev->bridge, total, bo_flags, &res->bo);
    }

    if (!ok) {
        D3D10SetDeviceError(dev, E_OUTOFMEMORY);
        return;
    }

    if (pCreate->pInitialDataUP && pCreate->pInitialDataUP[0].pSysMem && res->bo.cpu_va) {
        const D3D10_DDIARG_SUBRESOURCE_UP *init = &pCreate->pInitialDataUP[0];
        if (res->dimension == D3D10DDIRESOURCE_BUFFER) {
            memcpy(res->bo.cpu_va, init->pSysMem, (size_t)MinU64(res->width, res->bo.size));
        } else {
            const uint32_t copy_row = MinU32(init->SysMemPitch ? init->SysMemPitch : res->row_pitch,
                                             res->row_pitch);
            for (uint32_t y = 0; y < res->height; ++y) {
                memcpy((uint8_t *)res->bo.cpu_va + (size_t)y * res->row_pitch,
                       (const uint8_t *)init->pSysMem + (size_t)y * (init->SysMemPitch ? init->SysMemPitch : copy_row),
                       copy_row);
            }
        }
        MaliGpuBridgeMarkDirty(dev->bridge, res->bo.handle, 0ull, res->bo.size);
    }
}

VOID APIENTRY MaliD3D10OpenResource(D3D10DDI_HDEVICE hDevice,
                                    const D3D10DDIARG_OPENRESOURCE *pOpen,
                                    D3D10DDI_HRESOURCE hResource,
                                    D3D10DDI_HRTRESOURCE hRTResource)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Resource *res = (MaliD3D10Resource *)hResource.pDrvPrivate;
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
        if (!MaliGpuBridgeAllocSharedSurface(dev->bridge, res->width, res->height,
                                             (uint32_t)res->format, &res->bo)) {
            D3D10SetDeviceError(dev, E_OUTOFMEMORY);
            return;
        }
        res->row_pitch = res->bo.row_pitch;
        res->slice_pitch = (uint64_t)res->row_pitch * res->height;
    }
}

VOID APIENTRY MaliD3D10DestroyResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Resource *res = (MaliD3D10Resource *)hResource.pDrvPrivate;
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

VOID APIENTRY MaliD3D10ResourceMap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                                   UINT Subresource, D3D10_DDI_MAP DDIMap, UINT Flags,
                                   D3D10DDI_MAPPED_SUBRESOURCE *pMapped)
{
    (void)Subresource;
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Resource *res = (MaliD3D10Resource *)hResource.pDrvPrivate;
    if (!dev || !res || !pMapped)
        return;

    if ((DDIMap == D3D10_DDI_MAP_READ || DDIMap == D3D10_DDI_MAP_READWRITE) &&
        !(Flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)) {
        MaliGpuBridgeSyncCpuRead(dev->bridge, res->bo.handle, 0ull, res->bo.size);
    }
    res->mapped = true;
    pMapped->pData = res->bo.cpu_va;
    pMapped->RowPitch = res->row_pitch;
    pMapped->DepthPitch = (UINT)res->slice_pitch;
}

VOID APIENTRY MaliD3D10ResourceUnmap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                                     UINT Subresource)
{
    (void)Subresource;
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Resource *res = (MaliD3D10Resource *)hResource.pDrvPrivate;
    if (!dev || !res)
        return;
    res->mapped = false;
    if (res->bo.handle)
        MaliGpuBridgeMarkDirty(dev->bridge, res->bo.handle, 0ull, res->bo.size);
}

BOOL APIENTRY MaliD3D10ResourceIsStagingBusy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Resource *res = (MaliD3D10Resource *)hResource.pDrvPrivate;
    if (!dev || !res)
        return FALSE;
    return MaliGpuBridgeIsFenceSignaled(dev->bridge, &res->last_fence) ? FALSE : TRUE;
}

VOID APIENTRY MaliD3D10ResourceCopy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst,
                                    D3D10DDI_HRESOURCE hSrc)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Resource *dst = (MaliD3D10Resource *)hDst.pDrvPrivate;
    MaliD3D10Resource *src = (MaliD3D10Resource *)hSrc.pDrvPrivate;
    if (!dev || !dst || !src || !dst->bo.gpu_va || !src->bo.gpu_va)
        return;
    const uint64_t bytes = MinU64(dst->bo.size, src->bo.size);
    /* Native Valhall v9 GPU Compute Copy on Node 1 (JS1) — eliminates slow CPU WC reads! */
    if (MaliV9BlitCopy32(&dev->blitter, &dst->bo, 0ull, &src->bo, 0ull, bytes, &dst->last_fence)) {
        dev->last_submit_fence = dst->last_fence;
        return;
    }
}

VOID APIENTRY MaliD3D10ResourceCopyRegion(D3D10DDI_HDEVICE hDevice,
                                          D3D10DDI_HRESOURCE hDst, UINT DstSubresource,
                                          UINT DstX, UINT DstY, UINT DstZ,
                                          D3D10DDI_HRESOURCE hSrc, UINT SrcSubresource,
                                          const D3D10_DDI_BOX *pSrcBox)
{
    (void)DstSubresource; (void)SrcSubresource; (void)DstZ;
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Resource *dst = (MaliD3D10Resource *)hDst.pDrvPrivate;
    MaliD3D10Resource *src = (MaliD3D10Resource *)hSrc.pDrvPrivate;
    if (!dev || !dst || !src || !dst->bo.gpu_va || !src->bo.gpu_va)
        return;

    if (!pSrcBox) {
        MaliD3D10ResourceCopy(hDevice, hDst, hSrc);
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

VOID APIENTRY MaliD3D10ResourceUpdateSubresourceUP(D3D10DDI_HDEVICE hDevice,
                                                   D3D10DDI_HRESOURCE hDst, UINT DstSubresource,
                                                   const D3D10_DDI_BOX *pDstBox,
                                                   const VOID *pSysMemUP, UINT RowPitch, UINT DepthPitch)
{
    (void)DstSubresource; (void)DepthPitch;
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Resource *dst = (MaliD3D10Resource *)hDst.pDrvPrivate;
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

    const uint32_t copy_row = MinU32(RowPitch ? RowPitch : dst->row_pitch, dst->row_pitch);
    const uint32_t rows = pDstBox ? (uint32_t)(pDstBox->bottom - pDstBox->top) : dst->height;
    const uint32_t top = pDstBox ? (uint32_t)pDstBox->top : 0u;
    for (uint32_t y = 0; y < rows && (top + y) < dst->height; ++y) {
        memcpy((uint8_t *)dst->bo.cpu_va + (size_t)(top + y) * dst->row_pitch,
               (const uint8_t *)pSysMemUP + (size_t)y * (RowPitch ? RowPitch : copy_row),
               copy_row);
    }
    MaliGpuBridgeMarkDirty(dev->bridge, dst->bo.handle, 0ull, dst->bo.size);
}

VOID APIENTRY MaliD3D10ResourceResolveSubresource(D3D10DDI_HDEVICE hDevice,
                                                  D3D10DDI_HRESOURCE hDst, UINT DstSubresource,
                                                  D3D10DDI_HRESOURCE hSrc, UINT SrcSubresource,
                                                  DXGI_FORMAT ResolveFormat)
{
    (void)DstSubresource; (void)SrcSubresource; (void)ResolveFormat;
    MaliD3D10ResourceCopy(hDevice, hDst, hSrc);
}

VOID APIENTRY MaliD3D10GenMips(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hSRV)
{
    (void)hDevice;
    (void)hSRV;
}

VOID APIENTRY MaliD3D10ResourceReadAfterWriteHazard(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hRes)
{
    (void)hRes;
    MaliD3D10Flush(hDevice);
}

VOID APIENTRY MaliD3D10SrvReadAfterWriteHazard(D3D10DDI_HDEVICE hDevice,
                                               D3D10DDI_HSHADERRESOURCEVIEW hSRV,
                                               D3D10DDI_HRESOURCE hRes)
{
    (void)hSRV;
    MaliD3D10ResourceReadAfterWriteHazard(hDevice, hRes);
}
