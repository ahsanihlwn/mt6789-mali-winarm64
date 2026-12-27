/* SPDX-License-Identifier: MIT */
/*
 * d3d11_compute.c - Direct3D 11 Compute Shader dispatch -> Valhall v9 Compute JM on Node 1 (JS1).
 */
#include "d3d11_modules.h"
#include <string.h>

VOID APIENTRY MaliD3D11CsSetUavs(D3D10DDI_HDEVICE h, UINT StartSlot, UINT NumViews,
                                 const D3D11DDI_HUNORDEREDACCESSVIEW *phUAV, const UINT *pInitCounts)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    if (!dev)
        return;
    for (UINT i = 0; i < NumViews && (StartSlot + i) < D3D11_MALI_MAX_UAVS; ++i) {
        MaliD3D11Uav *u = phUAV ? (MaliD3D11Uav *)phUAV[i].pDrvPrivate : NULL;
        dev->cs_uavs[StartSlot + i] = u;
        if (u && pInitCounts && pInitCounts[i] != (UINT)-1)
            u->structure_count = pInitCounts[i];
    }
}

VOID APIENTRY MaliD3D11Dispatch(D3D10DDI_HDEVICE h, UINT GroupX, UINT GroupY, UINT GroupZ)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    if (!dev || !GroupX || !GroupY || !GroupZ)
        return;

    if (dev->is_deferred) {
        MaliD3D11DeferredOp op = {0};
        op.kind = MALI_D3D11_OP_DISPATCH;
        op.a = GroupX;
        op.b = GroupY;
        op.c = GroupZ;
        MaliD3D11RecordDeferredOp(dev, &op);
        return;
    }

    if (!dev->bridge || !dev->cmd_bo.cpu_va)
        return;

    if (dev->cmd_cursor + MALI_V9_COMPUTE_BUNDLE_BYTES > dev->cmd_bo.size) {
        MaliGpuBridgeDrain(dev->bridge, 3000u);
        dev->cmd_cursor = 0u;
    }

    uint8_t *slot_cpu = (uint8_t *)dev->cmd_bo.cpu_va + dev->cmd_cursor;
    const uint64_t slot_va = dev->cmd_bo.gpu_va + dev->cmd_cursor;
    dev->cmd_cursor += MALI_V9_COMPUTE_BUNDLE_BYTES;

    MaliV9ComputeBundleArgs cb = {0};
    cb.wg_x = 1u; cb.wg_y = 1u; cb.wg_z = 1u;
    cb.groups_x = GroupX;
    cb.groups_y = GroupY;
    cb.groups_z = GroupZ;
    if (dev->cs.shader) {
        if (dev->cs.shader->info.threadgroup_x) cb.wg_x = dev->cs.shader->info.threadgroup_x;
        if (dev->cs.shader->info.threadgroup_y) cb.wg_y = dev->cs.shader->info.threadgroup_y;
        if (dev->cs.shader->info.threadgroup_z) cb.wg_z = dev->cs.shader->info.threadgroup_z;
        cb.cs_spd_va = dev->cs.shader->spd_va;
    }
    if (dev->cs.cbs[0])
        cb.fau_va = dev->cs.cbs[0]->bo.gpu_va;
    if (dev->cs_uavs[0] && dev->cs_uavs[0]->resource && dev->cs_uavs[0]->resource->bo.gpu_va)
        cb.uav0_va = dev->cs_uavs[0]->resource->bo.gpu_va;
    else if (dev->blitter.tls_scratch_va)
        cb.uav0_va = dev->blitter.tls_scratch_va;
    if (dev->cs.srvs[0] && dev->cs.srvs[0]->resource && dev->cs.srvs[0]->resource->bo.gpu_va)
        cb.srv0_va = dev->cs.srvs[0]->resource->bo.gpu_va;
    else if (dev->blitter.tls_scratch_va)
        cb.srv0_va = dev->blitter.tls_scratch_va;

    uint64_t jc_va = 0ull;
    if (!MaliV9BuildComputeBundle(slot_cpu, slot_va, &cb, &jc_va))
        return;

    MaliGpuBridgeMarkDirty(dev->bridge, dev->cmd_bo.handle, slot_va - dev->cmd_bo.gpu_va, MALI_V9_COMPUTE_BUNDLE_BYTES);

    uint32_t handles[4];
    uint32_t hcount = 0u;
    handles[hcount++] = dev->cmd_bo.handle;
    if (dev->cs.shader && dev->cs.shader->shader_bo.handle) handles[hcount++] = dev->cs.shader->shader_bo.handle;
    if (dev->cs.cbs[0] && dev->cs.cbs[0]->bo.handle) handles[hcount++] = dev->cs.cbs[0]->bo.handle;
    if (dev->cs_uavs[0] && dev->cs_uavs[0]->resource && dev->cs_uavs[0]->resource->bo.handle)
        handles[hcount++] = dev->cs_uavs[0]->resource->bo.handle;

    MaliGpuFence fence = {0};
    if (MaliGpuBridgeSubmitNode(dev->bridge, MALI_GPU_NODE_COMPUTE_TILER,
                                jc_va, handles, hcount, &fence)) {
        dev->last_submit_fence = fence;
        dev->dispatch_count++;
        for (uint32_t i = 0; i < D3D11_MALI_MAX_UAVS; ++i) {
            if (dev->cs_uavs[i] && dev->cs_uavs[i]->resource)
                dev->cs_uavs[i]->resource->last_fence = fence;
        }
    }
}

VOID APIENTRY MaliD3D11DispatchIndirect(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hBuf, UINT ByteOffset)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    MaliD3D11Resource *arg = (MaliD3D11Resource *)hBuf.pDrvPrivate;
    if (!dev || !arg || !arg->bo.cpu_va || (uint64_t)ByteOffset + 12ull > arg->bo.size)
        return;
    uint32_t dims[3] = {0};
    memcpy(dims, (const uint8_t *)arg->bo.cpu_va + ByteOffset, sizeof(dims));
    if (dims[0] && dims[1] && dims[2])
        MaliD3D11Dispatch(h, dims[0], dims[1], dims[2]);
}
