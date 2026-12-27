/* SPDX-License-Identifier: MIT */
/*
 * d3d10_draw.c - Input Assembly bindings & Valhall v9 Atomic Render Pair ('MLPR') draw submission.
 */
#include "d3d10_modules.h"
#include <string.h>

VOID APIENTRY MaliD3D10IaSetTopology(D3D10DDI_HDEVICE hDevice, D3D10_DDI_PRIMITIVE_TOPOLOGY Topology)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (dev)
        dev->topology = Topology;
}

VOID APIENTRY MaliD3D10IaSetVertexBuffers(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumBuffers,
                                          const D3D10DDI_HRESOURCE *phBuffers,
                                          const UINT *pStrides, const UINT *pOffsets)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    for (UINT i = 0; i < NumBuffers && (StartSlot + i) < D3D10_MALI_MAX_VBS; ++i) {
        dev->vbs[StartSlot + i] = phBuffers ? (MaliD3D10Resource *)phBuffers[i].pDrvPrivate : NULL;
        dev->vb_strides[StartSlot + i] = pStrides ? pStrides[i] : 0u;
        dev->vb_offsets[StartSlot + i] = pOffsets ? pOffsets[i] : 0u;
    }
}

VOID APIENTRY MaliD3D10IaSetIndexBuffer(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hBuffer,
                                        DXGI_FORMAT Format, UINT Offset)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    dev->index_buffer = (MaliD3D10Resource *)hBuffer.pDrvPrivate;
    dev->index_format = Format;
    dev->index_offset = Offset;
}

VOID APIENTRY MaliD3D10SoSetTargets(D3D10DDI_HDEVICE hDevice, UINT NumBuffers, UINT ClearTargets,
                                    const D3D10DDI_HRESOURCE *phBuffers, const UINT *pOffsets)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    if (!dev)
        return;
    for (UINT i = 0; i < NumBuffers && i < D3D10_MALI_MAX_SO_TARGETS; ++i) {
        dev->so_targets[i] = phBuffers ? (MaliD3D10Resource *)phBuffers[i].pDrvPrivate : NULL;
        dev->so_offsets[i] = pOffsets ? pOffsets[i] : 0u;
    }
    for (UINT i = NumBuffers; i < NumBuffers + ClearTargets && i < D3D10_MALI_MAX_SO_TARGETS; ++i) {
        dev->so_targets[i] = NULL;
        dev->so_offsets[i] = 0u;
    }
}

/* Emit a hardware-accurate Valhall v9 1 KiB Draw Descriptor Bundle (Framebuffer,
 * RGB Render Target, Depth/Stencil, Blend, Draw DCD, Tiler Context/Heap + JS1/JS0 chains)
 * into dev->cmd_bo and submit atomically via WDDM KMT ('MLPR'). */
static uint8_t MapD3D10IndexType(DXGI_FORMAT fmt, uint32_t *out_elem_bytes)
{
    if (fmt == DXGI_FORMAT_R32_UINT) { *out_elem_bytes = 4u; return 3u; }
    if (fmt == DXGI_FORMAT_R16_UINT) { *out_elem_bytes = 2u; return 2u; }
    *out_elem_bytes = 2u;
    return 0u;
}

static void SubmitDrawRenderPair(MaliD3D10Device *dev, uint32_t vertex_count, uint32_t instance_count,
                                 bool is_indexed, uint32_t start_index, int32_t base_vertex, uint32_t start_instance)
{
    if (!dev || !dev->bridge || !dev->cmd_bo.cpu_va || !vertex_count || !instance_count)
        return;

    if (dev->cmd_cursor + MALI_V9_DRAW_BUNDLE_BYTES > dev->cmd_bo.size) {
        MaliGpuBridgeDrain(dev->bridge, 3000u);
        dev->cmd_cursor = 0u;
    }

    uint8_t *slice_cpu = (uint8_t *)dev->cmd_bo.cpu_va + dev->cmd_cursor;
    const uint64_t slice_va = dev->cmd_bo.gpu_va + dev->cmd_cursor;
    dev->cmd_cursor += MALI_V9_DRAW_BUNDLE_BYTES;

    MaliV9DrawBundleArgs b = {0};
    b.vertex_count        = vertex_count;
    b.instance_count      = instance_count;
    b.d3d_topology        = (uint32_t)dev->topology;
    b.base_vertex_offset  = base_vertex;
    b.instance_offset     = start_instance;
    b.rt_count            = (uint8_t)(dev->num_rtvs ? dev->num_rtvs : 1u);
    b.rt_width            = 64u;
    b.rt_height           = 64u;
    b.rt_dxgi_format      = 87u; /* B8G8R8A8_UNORM default */
    b.color_write_mask    = 0xFu;
    b.tiler_heap_bo_va    = dev->blitter.tiler_heap_va;
    b.tiler_heap_bo_bytes = dev->blitter.tiler_heap_bytes;
    b.polygon_list_bo_va  = dev->blitter.polygon_list_va;

    if (is_indexed && dev->index_buffer && dev->index_buffer->bo.gpu_va) {
        uint32_t eb = 2u;
        b.index_type = MapD3D10IndexType(dev->index_format, &eb);
        if (b.index_type)
            b.indices_va = dev->index_buffer->bo.gpu_va + dev->index_offset + (uint64_t)start_index * eb;
    }

    if (dev->num_rtvs > 0u && dev->rtvs[0] && dev->rtvs[0]->resource) {
        MaliD3D10Resource *rt0 = dev->rtvs[0]->resource;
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
        MaliD3D10Resource *sr = dev->ps.srvs[0]->resource;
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
    else if (dev->ps.cbs[0])
        b.fau_va = dev->ps.cbs[0]->bo.gpu_va;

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
    else if (dev->ps.cbs[0] && dev->ps.cbs[0]->bo.handle) handles[hcount++] = dev->ps.cbs[0]->bo.handle;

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

VOID APIENTRY MaliD3D10Draw(D3D10DDI_HDEVICE hDevice, UINT VertexCount, UINT StartVertexLocation)
{
    SubmitDrawRenderPair(D3D10CastDevice(hDevice), VertexCount, 1u, false, 0u, (int32_t)StartVertexLocation, 0u);
}

VOID APIENTRY MaliD3D10DrawIndexed(D3D10DDI_HDEVICE hDevice, UINT IndexCount,
                                   UINT StartIndexLocation, INT BaseVertexLocation)
{
    SubmitDrawRenderPair(D3D10CastDevice(hDevice), IndexCount, 1u, true, StartIndexLocation, BaseVertexLocation, 0u);
}

VOID APIENTRY MaliD3D10DrawInstanced(D3D10DDI_HDEVICE hDevice, UINT VertexCountPerInstance,
                                     UINT InstanceCount, UINT StartVertexLocation, UINT StartInstanceLocation)
{
    SubmitDrawRenderPair(D3D10CastDevice(hDevice), VertexCountPerInstance, InstanceCount,
                         false, 0u, (int32_t)StartVertexLocation, StartInstanceLocation);
}

VOID APIENTRY MaliD3D10DrawIndexedInstanced(D3D10DDI_HDEVICE hDevice, UINT IndexCountPerInstance,
                                            UINT InstanceCount, UINT StartIndexLocation,
                                            INT BaseVertexLocation, UINT StartInstanceLocation)
{
    SubmitDrawRenderPair(D3D10CastDevice(hDevice), IndexCountPerInstance, InstanceCount,
                         true, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
}

VOID APIENTRY MaliD3D10DrawAuto(D3D10DDI_HDEVICE hDevice)
{
    SubmitDrawRenderPair(D3D10CastDevice(hDevice), 3u, 1u, false, 0u, 0, 0u);
}
