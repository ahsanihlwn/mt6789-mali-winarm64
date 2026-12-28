/* SPDX-License-Identifier: MIT */
/*
 * mali_valhall_blitter.h - Native GPU-accelerated ARM Mali-G57 MC2 (Valhall v9)
 * Compute Blitter for zero-CPU-copy ClearRTV / ClearDSV / ClearUAV / CopyBuffer /
 * CopyResource / CopyTexture2D / ResolveSubresource across D3D10 / D3D11 / D3D12.
 *
 * Eliminates expensive uncached Write-Combined (WC) CPU memory loops & memcpy
 * stalls on ARM Cortex-A76/A55 by uploading 4 silicon-verified 64-bit Valhall v9
 * Compute kernels ONCE per device into an executable GPU BO and submitting
 * 32-wide Compute JM jobs directly to Node 1 (JS1) using the exact FAU/Workgroup
 * ABI verified in wddm/src/PresentCopyJob.c & wddm/src/capture-scale.inc.
 */
#ifndef MALI_EXP_VALHALL_BLITTER_H
#define MALI_EXP_VALHALL_BLITTER_H

#include "mali_gpu_bridge.h"
#include "mali_valhall_desc.h"
#include "mali_valhall_isa.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MALI_BLITTER_WORKGROUP_X  32u
#define MALI_BLITTER_SLICE_BYTES  256u /* +0x00 FAU(64B), +0x40 TLS(32B), +0x80 Compute JC(128B) */

typedef struct MaliV9Blitter {
    MaliGpuBridge *bridge;
    MaliGpuBo      kernel_bo;      /* 4 KiB MALI_BO_FLAG_EXECUTABLE: 4 SPDs + 4 Valhall ISA kernels */
    MaliGpuBo      ring_bo;        /* 64 KiB MALI_BO_FLAG_CPU_VISIBLE: FAU + TLS + Compute JC ring */
    MaliGpuBo      tiler_bo;       /* 320 KiB dedicated Tiler Heap (256 KiB) + Polygon List (64 KiB) */
    uint32_t       ring_cursor;
    MaliGpuFence   last_fence;
    uint64_t       spd_fill32_va;
    uint64_t       spd_copy32_va;
    uint64_t       spd_fill2d_va;
    uint64_t       spd_copy2d_va;
    uint64_t       spd_nv12_va;
    uint64_t       tls_scratch_va;
    uint64_t       tiler_heap_va;
    uint32_t       tiler_heap_bytes;
    uint64_t       polygon_list_va;
    uint64_t       gpu_clears;
    uint64_t       gpu_copies;
    bool           initialized;
} MaliV9Blitter;

/* Allocate executable kernel BO + ring BO once per D3D10/11/12 device. */
bool MaliV9BlitterInit(MaliV9Blitter *blt, MaliGpuBridge *bridge);

/* Drain and release kernel BO + ring BO cleanly (zero BO leaks). */
void MaliV9BlitterDestroy(MaliV9Blitter *blt);

/* GPU-accelerated 1D 32-bit fill (ClearUAV / Buffer clear / linear RT clear).
 * On real WDDM hardware: runs 100% on Mali-G57 JS1 (ZERO CPU pixel writes).
 * On Mock backend: builds & submits real Valhall Compute JM job + mirrors effect for unit tests. */
bool MaliV9BlitFill32(MaliV9Blitter *blt, const MaliGpuBo *dst_bo,
                      uint64_t dst_byte_offset, uint32_t dword_count,
                      uint32_t value32, MaliGpuFence *out_fence);

/* GPU-accelerated 2D strided 32bpp clear (ClearRenderTargetView / ClearDepthStencilView). */
bool MaliV9BlitFill2D(MaliV9Blitter *blt, const MaliGpuBo *dst_bo,
                      uint32_t width_px, uint32_t height_px,
                      uint32_t dst_row_pitch, uint32_t value32,
                      MaliGpuFence *out_fence);

/* GPU-accelerated 1D buffer/resource copy (CopyBufferRegion / CopyResource). */
bool MaliV9BlitCopy32(MaliV9Blitter *blt, const MaliGpuBo *dst_bo, uint64_t dst_byte_offset,
                      const MaliGpuBo *src_bo, uint64_t src_byte_offset,
                      uint64_t byte_len, MaliGpuFence *out_fence);

/* GPU-accelerated 2D strided texture/subresource copy (CopyTextureRegion / CopySubresourceRegion). */
bool MaliV9BlitCopy2D(MaliV9Blitter *blt,
                      const MaliGpuBo *dst_bo, uint32_t dst_x, uint32_t dst_y, uint32_t dst_pitch,
                      const MaliGpuBo *src_bo, uint32_t src_x, uint32_t src_y, uint32_t src_pitch,
                      uint32_t width_px, uint32_t height_px, uint32_t bpp,
                      MaliGpuFence *out_fence);

/* GPU-accelerated NV12 (Y8 + interleaved UV) -> BGRA8 video presentation compute shader on JS1. */
bool MaliV9BlitNv12ToBgra(MaliV9Blitter *blt,
                          const MaliGpuBo *dst_bgra_bo, uint32_t dst_pitch,
                          const MaliGpuBo *src_nv12_bo, uint32_t y_pitch, uint64_t uv_byte_offset,
                          uint32_t width_px, uint32_t height_px,
                          MaliGpuFence *out_fence);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_VALHALL_BLITTER_H */
