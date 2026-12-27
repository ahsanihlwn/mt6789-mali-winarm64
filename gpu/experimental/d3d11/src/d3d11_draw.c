/* SPDX-License-Identifier: MIT */
/*
 * d3d11_draw.c - Graphics draws (Direct, Indexed, Instanced, Indirect, Auto)
 * routed to Valhall v9 Atomic Render Pairs ('MLPR') or deferred Command Lists.
 */
#include "d3d11_modules.h"
#include <string.h>

VOID APIENTRY MaliD3D11IaSetTopology(D3D10DDI_HDEVICE h, D3D10_DDI_PRIMITIVE_TOPOLOGY Topo)
{
    D3D11CastDevice(h)->topology = Topo;
}

VOID APIENTRY MaliD3D11IaSetVertexBuffers(D3D10DDI_HDEVICE h, UINT StartSlot, UINT NumBuffers,
                                          const D3D10DDI_HRESOURCE *phBufs,
                                          const UINT *pStrides, const UINT *pOffsets)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    for (UINT i = 0; i < NumBuffers && (StartSlot + i) < D3D11_MALI_MAX_VBS; ++i) {
        dev->vbs[StartSlot + i] = phBufs ? (MaliD3D11Resource *)phBufs[i].pDrvPrivate : NULL;
        dev->vb_strides[StartSlot + i] = pStrides ? pStrides[i] : 0u;
        dev->vb_offsets[StartSlot + i] = pOffsets ? pOffsets[i] : 0u;
    }
}

VOID APIENTRY MaliD3D11IaSetIndexBuffer(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hBuf, DXGI_FORMAT Fmt, UINT Offset)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    dev->index_buffer = (MaliD3D11Resource *)hBuf.pDrvPrivate;
    dev->index_format = Fmt;
    dev->index_offset = Offset;
}

VOID APIENTRY MaliD3D11SoSetTargets(D3D10DDI_HDEVICE h, UINT Num, UINT Clear,
                                    const D3D10DDI_HRESOURCE *phBufs, const UINT *pOffsets)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    for (UINT i = 0; i < Num && i < D3D11_MALI_MAX_SO_TARGETS; ++i) {
        dev->so_targets[i] = phBufs ? (MaliD3D11Resource *)phBufs[i].pDrvPrivate : NULL;
        dev->so_offsets[i] = pOffsets ? pOffsets[i] : 0u;
    }
    for (UINT i = Num; i < Num + Clear && i < D3D11_MALI_MAX_SO_TARGETS; ++i) {
        dev->so_targets[i] = NULL;
        dev->so_offsets[i] = 0u;
    }
}

static uint8_t MapD3D11IndexType(DXGI_FORMAT fmt, uint32_t *out_elem_bytes)
{
    if (fmt == DXGI_FORMAT_R32_UINT) { *out_elem_bytes = 4u; return 3u; }
    if (fmt == DXGI_FORMAT_R16_UINT) { *out_elem_bytes = 2u; return 2u; }
    *out_elem_bytes = 2u;
    return 0u;
}

static void SubmitDraw11Ex(MaliD3D11Device *dev, uint32_t vcount, uint32_t icount,
                           bool is_indexed, uint32_t start_idx, int32_t base_vtx, uint32_t start_inst)
{
    if (!dev || !vcount || !icount)
        return;

    if (dev->is_deferred) {
        MaliD3D11DeferredOp op = {0};
        op.kind = MALI_D3D11_OP_DRAW;
        op.a = vcount;
        op.b = icount;
        MaliD3D11RecordDeferredOp(dev, &op);
        return;
    }

    if (!dev->bridge || !dev->cmd_bo.cpu_va)
        return;

    if (dev->cmd_cursor + MALI_V9_DRAW_BUNDLE_BYTES > dev->cmd_bo.size) {
        MaliGpuBridgeDrain(dev->bridge, 3000u);
        dev->cmd_cursor = 0u;
    }

    uint8_t *slice_cpu = (uint8_t *)dev->cmd_bo.cpu_va + dev->cmd_cursor;
    const uint64_t slice_va = dev->cmd_bo.gpu_va + dev->cmd_cursor;
    dev->cmd_cursor += MALI_V9_DRAW_BUNDLE_BYTES;

    MaliV9DrawBundleArgs b = {0};
    b.vertex_count        = vcount;
    b.instance_count      = icount;
    b.d3d_topology        = (uint32_t)dev->topology;
    b.base_vertex_offset  = base_vtx;
    b.instance_offset     = start_inst;
    b.rt_count            = (uint8_t)(dev->num_rtvs ? dev->num_rtvs : 1u);
    b.rt_width            = 64u;
    b.rt_height           = 64u;
    b.rt_dxgi_format      = 87u;
    b.color_write_mask    = 0xFu;
    b.tiler_heap_bo_va    = dev->blitter.tiler_heap_va;
    b.tiler_heap_bo_bytes = dev->blitter.tiler_heap_bytes;
    b.polygon_list_bo_va  = dev->blitter.polygon_list_va;

    if (is_indexed && dev->index_buffer && dev->index_buffer->bo.gpu_va) {
        uint32_t eb = 2u;
        b.index_type = MapD3D11IndexType(dev->index_format, &eb);
        if (b.index_type)
            b.indices_va = dev->index_buffer->bo.gpu_va + dev->index_offset + (uint64_t)start_idx * eb;
    }

    if (dev->num_rtvs > 0u && dev->rtvs[0] && dev->rtvs[0]->resource) {
        MaliD3D11Resource *rt0 = dev->rtvs[0]->resource;
        /* Cross-node sync: if Node 1 blitter/CS recently cleared or wrote RT0, wait before Node 0 Draw! */
        if (rt0->last_fence.node_value[1] != 0ull) {
            MaliGpuFence n1f = { { 0ull, rt0->last_fence.node_value[1] } };
            MaliGpuBridgeWaitFence(dev->bridge, &n1f, 3000u);
            rt0->last_fence.node_value[1] = 0ull;
        }
        b.rt_width       = (uint16_t)(rt0->width ? rt0->width : 64u);
        b.rt_height      = (uint16_t)(rt0->height ? rt0->height : 64u);
        b.rt_dxgi_format = (uint32_t)dev->rtvs[0]->format;
        b.rt_row_stride  = rt0->row_pitch;
        b.rt_base_va     = rt0->bo.gpu_va;
        for (uint32_t i = 1u; i < dev->num_rtvs && i < 8u; ++i) {
            if (dev->rtvs[i] && dev->rtvs[i]->resource) {
                b.extra_rt_base_va[i - 1u]     = dev->rtvs[i]->resource->bo.gpu_va;
                b.extra_rt_dxgi_format[i - 1u] = (uint32_t)dev->rtvs[i]->format;
                b.extra_rt_row_stride[i - 1u]  = dev->rtvs[i]->resource->row_pitch;
            }
        }
    }
    if (dev->dsv && dev->dsv->resource && dev->dsv->resource->bo.gpu_va) {
        b.zs_base_va     = dev->dsv->resource->bo.gpu_va;
        b.zs_row_stride  = dev->dsv->resource->row_pitch;
        b.zs_dxgi_format = (uint32_t)dev->dsv->format;
    }
    if (dev->vbs[0]) {
        b.vb0_va         = dev->vbs[0]->bo.gpu_va + dev->vb_offsets[0];
        b.vb0_stride     = dev->vb_strides[0];
        b.vb0_size_bytes = (uint32_t)(dev->vbs[0]->bo.size > dev->vb_offsets[0]
                                      ? (dev->vbs[0]->bo.size - dev->vb_offsets[0]) : 0ull);
    }
    if (dev->ps.srvs[0] && dev->ps.srvs[0]->resource && dev->ps.srvs[0]->resource->bo.gpu_va) {
        MaliD3D11Resource *sr = dev->ps.srvs[0]->resource;
        b.srv0_base_va     = sr->bo.gpu_va;
        b.srv0_width       = (uint16_t)(sr->width ? sr->width : 64u);
        b.srv0_height      = (uint16_t)(sr->height ? sr->height : 64u);
        b.srv0_row_stride  = sr->row_pitch;
        b.srv0_dxgi_format = (uint32_t)dev->ps.srvs[0]->format;
        if (dev->ps.samplers[0])
            b.sampler0_nearest = (dev->ps.samplers[0]->desc.Filter == D3D10_DDI_FILTER_MIN_MAG_MIP_POINT);
    }
    if (dev->num_scissors > 0u && dev->scissors[0].right > dev->scissors[0].left &&
        dev->scissors[0].bottom > dev->scissors[0].top) {
        b.use_scissor   = true;
        b.scissor_min_x = (uint16_t)(dev->scissors[0].left > 0 ? dev->scissors[0].left : 0);
        b.scissor_min_y = (uint16_t)(dev->scissors[0].top > 0 ? dev->scissors[0].top : 0);
        b.scissor_max_x = (uint16_t)(dev->scissors[0].right - 1);
        b.scissor_max_y = (uint16_t)(dev->scissors[0].bottom - 1);
    }
    if (dev->vs.shader)
        b.vs_spd_va = dev->vs.shader->spd_va;
    if (dev->ps.shader)
        b.ps_spd_va = dev->ps.shader->spd_va;
    if (dev->vs.cbs[0])
        b.fau_va = dev->vs.cbs[0]->bo.gpu_va;
    if (dev->ps.cbs[0])
        b.ps_fau_va = dev->ps.cbs[0]->bo.gpu_va;

    if (dev->blend_state) {
        b.blend_enable     = dev->blend_state->desc.RenderTarget[0].BlendEnable != FALSE;
        b.color_write_mask = (uint8_t)dev->blend_state->desc.RenderTarget[0].RenderTargetWriteMask;
    }
    if (dev->ds_state) {
        b.depth_enable       = dev->ds_state->desc.DepthEnable != FALSE;
        b.depth_write_enable = dev->ds_state->desc.DepthWriteMask != 0;
        b.d3d_depth_func     = (uint32_t)dev->ds_state->desc.DepthFunc;
    }
    if (dev->rs_state) {
        b.cull_front = (dev->rs_state->desc.CullMode == D3D10_DDI_CULL_FRONT);
        b.cull_back  = (dev->rs_state->desc.CullMode == D3D10_DDI_CULL_BACK);
        b.front_ccw  = dev->rs_state->desc.FrontCounterClockwise != FALSE;
    }

    uint64_t tiler_va = 0ull, frag_va = 0ull;
    if (!MaliV9BuildDrawBundle(slice_cpu, slice_va, &b, &tiler_va, &frag_va))
        return;

    MaliGpuBridgeMarkDirty(dev->bridge, dev->cmd_bo.handle, slice_va - dev->cmd_bo.gpu_va, MALI_V9_DRAW_BUNDLE_BYTES);

    uint32_t handles[20];
    uint32_t hcount = 0u;
    handles[hcount++] = dev->cmd_bo.handle;
    if (dev->blitter.tiler_bo.handle) handles[hcount++] = dev->blitter.tiler_bo.handle;
    for (uint32_t i = 0u; i < dev->num_rtvs && i < 8u; ++i) {
        if (dev->rtvs[i] && dev->rtvs[i]->resource && dev->rtvs[i]->resource->bo.handle)
            handles[hcount++] = dev->rtvs[i]->resource->bo.handle;
    }
    if (dev->dsv && dev->dsv->resource && dev->dsv->resource->bo.handle)
        handles[hcount++] = dev->dsv->resource->bo.handle;
    if (is_indexed && dev->index_buffer && dev->index_buffer->bo.handle)
        handles[hcount++] = dev->index_buffer->bo.handle;
    if (dev->vbs[0] && dev->vbs[0]->bo.handle) handles[hcount++] = dev->vbs[0]->bo.handle;
    if (dev->ps.srvs[0] && dev->ps.srvs[0]->resource && dev->ps.srvs[0]->resource->bo.handle)
        handles[hcount++] = dev->ps.srvs[0]->resource->bo.handle;
    if (dev->vs.shader && dev->vs.shader->shader_bo.handle) handles[hcount++] = dev->vs.shader->shader_bo.handle;
    if (dev->ps.shader && dev->ps.shader->shader_bo.handle) handles[hcount++] = dev->ps.shader->shader_bo.handle;
    if (dev->vs.cbs[0] && dev->vs.cbs[0]->bo.handle) handles[hcount++] = dev->vs.cbs[0]->bo.handle;
    if (dev->ps.cbs[0] && dev->ps.cbs[0]->bo.handle) handles[hcount++] = dev->ps.cbs[0]->bo.handle;

    MaliGpuFence fence = {0};
    if (MaliGpuBridgeSubmitRenderPair(dev->bridge, tiler_va, frag_va,
                                      handles, hcount, &fence)) {
        dev->last_submit_fence = fence;
        dev->draw_count++;
        for (uint32_t i = 0; i < dev->num_rtvs; ++i) {
            if (dev->rtvs[i] && dev->rtvs[i]->resource)
                dev->rtvs[i]->resource->last_fence = fence;
        }
    }
}

VOID APIENTRY MaliD3D11Draw(D3D10DDI_HDEVICE h, UINT VCount, UINT StartV) { SubmitDraw11Ex(D3D11CastDevice(h), VCount, 1u, false, 0u, (int32_t)StartV, 0u); }
VOID APIENTRY MaliD3D11DrawIndexed(D3D10DDI_HDEVICE h, UINT ICount, UINT StartI, INT BaseV) { SubmitDraw11Ex(D3D11CastDevice(h), ICount, 1u, true, StartI, BaseV, 0u); }
VOID APIENTRY MaliD3D11DrawInstanced(D3D10DDI_HDEVICE h, UINT VPerInst, UINT InstCount, UINT StartV, UINT StartI) { SubmitDraw11Ex(D3D11CastDevice(h), VPerInst, InstCount, false, 0u, (int32_t)StartV, StartI); }
VOID APIENTRY MaliD3D11DrawIndexedInstanced(D3D10DDI_HDEVICE h, UINT IPerInst, UINT InstCount, UINT StartI, INT BaseV, UINT StartInst) { SubmitDraw11Ex(D3D11CastDevice(h), IPerInst, InstCount, true, StartI, BaseV, StartInst); }
VOID APIENTRY MaliD3D11DrawAuto(D3D10DDI_HDEVICE h) { SubmitDraw11Ex(D3D11CastDevice(h), 3u, 1u, false, 0u, 0, 0u); }

VOID APIENTRY MaliD3D11DrawInstancedIndirect(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hBuf, UINT Offset)
{
    MaliD3D11Resource *arg = (MaliD3D11Resource *)hBuf.pDrvPrivate;
    if (!arg || !arg->bo.cpu_va || (uint64_t)Offset + 16ull > arg->bo.size)
        return;
    uint32_t args[4] = {0};
    memcpy(args, (const uint8_t *)arg->bo.cpu_va + Offset, sizeof(args));
    SubmitDraw11Ex(D3D11CastDevice(h), args[0], args[1], false, 0u, (int32_t)args[2], args[3]);
}

VOID APIENTRY MaliD3D11DrawIndexedInstancedIndirect(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hBuf, UINT Offset)
{
    MaliD3D11Resource *arg = (MaliD3D11Resource *)hBuf.pDrvPrivate;
    if (!arg || !arg->bo.cpu_va || (uint64_t)Offset + 20ull > arg->bo.size)
        return;
    uint32_t args[5] = {0};
    memcpy(args, (const uint8_t *)arg->bo.cpu_va + Offset, sizeof(args));
    SubmitDraw11Ex(D3D11CastDevice(h), args[0], args[1], true, args[2], (int32_t)args[3], args[4]);
}
