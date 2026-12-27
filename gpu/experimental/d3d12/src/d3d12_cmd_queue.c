/* SPDX-License-Identifier: MIT */
/*
 * d3d12_cmd_queue.c - D3D12 Command Queue execution engine translating recorded
 * command lists into 128-byte aligned Valhall v9 JM job chains on Mali-G57 MC2:
 *   - Direct queue  -> Atomic Render Pair ('MLPR') on Node 0 (Fragment) + Node 1 (Tiler)
 *   - Compute queue -> Compute JM chain on Node 1 (JS1)
 *   - Copy queue    -> WC aperture transfer + dirty/read cache maintenance
 *   - Barriers      -> Valhall CACHE_FLUSH job descriptor
 *   - Fences        -> Queue-ordered fence signal & wait
 */
#include "d3d12_modules.h"
#include <string.h>

static uint8_t ClampU8(float v)
{
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    return (uint8_t)(v * 255.0f + 0.5f);
}

static uint32_t PackClearColor32(DXGI_FORMAT fmt, const float c[4])
{
    uint32_t r = ClampU8(c[0]);
    uint32_t g = ClampU8(c[1]);
    uint32_t b = ClampU8(c[2]);
    uint32_t a = ClampU8(c[3]);
    /* BGRA / BGRX swapchain formats vs RGBA */
    if (fmt == 87 || fmt == 88 || fmt == 91 || fmt == 93)
        return (a << 24) | (r << 16) | (g << 8) | b;
    return (a << 24) | (b << 16) | (g << 8) | r;
}

static bool AllocJcSlice(MaliGpuBridge *bridge, MaliD3D12CommandAllocator *ca, uint32_t bytes,
                         void **out_cpu, uint64_t *out_va)
{
    if (!ca || !ca->has_jc_bo || !ca->jc_bo.cpu_va)
        return false;
    uint32_t aligned = (bytes + (MALI_VALHALL_JC_STRIDE - 1u)) & ~(MALI_VALHALL_JC_STRIDE - 1u);
    if (ca->jc_cursor + aligned > ca->jc_bo.size) {
        if (bridge)
            MaliGpuBridgeDrain(bridge, 3000u);
        ca->jc_cursor = 0u;
    }
    if (aligned > ca->jc_bo.size)
        return false;
    *out_cpu = (uint8_t *)ca->jc_bo.cpu_va + ca->jc_cursor;
    *out_va  = ca->jc_bo.gpu_va + ca->jc_cursor;
    ca->jc_cursor += aligned;
    return true;
}

static void ExecutePacket(MaliD3D12CommandQueue *q, MaliD3D12CommandList *cl,
                          const MaliD3D12CmdPacket *pkt)
{
    MaliD3D12Device *dev = q->dev;
    MaliGpuBridge *bridge = dev->bridge;

    switch (pkt->op) {
    case MALI_D3D12_CMD_BARRIER:
        if (pkt->u.barrier.resource) {
            if (pkt->u.barrier.type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION)
                pkt->u.barrier.resource->current_state = pkt->u.barrier.state_after;
            if (pkt->u.barrier.resource->bo.handle) {
                MaliGpuBridgeMarkDirty(bridge, pkt->u.barrier.resource->bo.handle,
                                       0ull, pkt->u.barrier.resource->bo.size);
            }
        }
        if (cl->allocator) {
            void *cpu = NULL; uint64_t va = 0ull;
            if (AllocJcSlice(bridge, cl->allocator, MALI_VALHALL_JC_STRIDE, &cpu, &va)) {
                MaliValhallChain ch;
                if (MaliValhallChainInit(&ch, cpu, va, MALI_VALHALL_JC_STRIDE) &&
                    MaliValhallEmitCacheFlush(&ch, 0u, true)) {
                    MaliGpuBridgeMarkDirty(bridge, cl->allocator->jc_bo.handle,
                                           va - cl->allocator->jc_bo.gpu_va, MALI_VALHALL_JC_STRIDE);
                    uint32_t h = cl->allocator->jc_bo.handle;
                    MaliGpuBridgeSubmitNode(bridge, MALI_GPU_NODE_COMPUTE_TILER,
                                            MaliValhallChainHeadVa(&ch), &h, 1u, &q->last_fence);
                }
            }
        }
        q->barriers_flushed++;
        break;

    case MALI_D3D12_CMD_CLEAR_RTV:
        if (pkt->u.clear_rtv.rtv_res && pkt->u.clear_rtv.rtv_res->bo.gpu_va) {
            MaliD3D12Resource *res = pkt->u.clear_rtv.rtv_res;
            uint32_t px = PackClearColor32(pkt->u.clear_rtv.format, pkt->u.clear_rtv.color);
            if (res->desc.ResourceType == D3D12DDI_RT_TEXTURE2D && res->desc.Width && res->desc.Height) {
                MaliV9BlitFill2D(&dev->blitter, &res->bo, (uint32_t)res->desc.Width,
                                 res->desc.Height, res->row_pitch, px, &q->last_fence);
            } else {
                MaliV9BlitFill32(&dev->blitter, &res->bo, 0ull,
                                 (uint32_t)(res->total_bytes / 4ull), px, &q->last_fence);
            }
        }
        break;

    case MALI_D3D12_CMD_CLEAR_DSV:
        if (pkt->u.clear_dsv.dsv_res && pkt->u.clear_dsv.dsv_res->bo.gpu_va) {
            MaliD3D12Resource *res = pkt->u.clear_dsv.dsv_res;
            uint32_t depth_u32 = 0u;
            memcpy(&depth_u32, &pkt->u.clear_dsv.depth, sizeof(depth_u32));
            if (res->desc.ResourceType == D3D12DDI_RT_TEXTURE2D && res->desc.Width && res->desc.Height) {
                MaliV9BlitFill2D(&dev->blitter, &res->bo, (uint32_t)res->desc.Width,
                                 res->desc.Height, res->row_pitch, depth_u32, &q->last_fence);
            } else {
                MaliV9BlitFill32(&dev->blitter, &res->bo, 0ull,
                                 (uint32_t)(res->total_bytes / 4ull), depth_u32, &q->last_fence);
            }
        }
        break;

    case MALI_D3D12_CMD_CLEAR_UAV_UINT:
        if (pkt->u.clear_uav.uav_res && pkt->u.clear_uav.uav_res->bo.gpu_va) {
            MaliD3D12Resource *res = pkt->u.clear_uav.uav_res;
            MaliV9BlitFill32(&dev->blitter, &res->bo, 0ull,
                             (uint32_t)(res->total_bytes / 4ull),
                             pkt->u.clear_uav.values_u[0], &q->last_fence);
        }
        break;

    case MALI_D3D12_CMD_CLEAR_UAV_FLOAT:
        if (pkt->u.clear_uav.uav_res && pkt->u.clear_uav.uav_res->bo.gpu_va) {
            MaliD3D12Resource *res = pkt->u.clear_uav.uav_res;
            uint32_t fbits = 0u;
            memcpy(&fbits, &pkt->u.clear_uav.values_f[0], sizeof(fbits));
            MaliV9BlitFill32(&dev->blitter, &res->bo, 0ull,
                             (uint32_t)(res->total_bytes / 4ull), fbits, &q->last_fence);
        }
        break;

    case MALI_D3D12_CMD_COPY_BUFFER:
        if (pkt->u.copy_buf.dst && pkt->u.copy_buf.src &&
            pkt->u.copy_buf.dst->bo.gpu_va && pkt->u.copy_buf.src->bo.gpu_va) {
            MaliD3D12Resource *dst = pkt->u.copy_buf.dst;
            MaliD3D12Resource *src = pkt->u.copy_buf.src;
            uint64_t len = pkt->u.copy_buf.num_bytes;
            if (MaliV9BlitCopy32(&dev->blitter, &dst->bo, pkt->u.copy_buf.dst_offset,
                                 &src->bo, pkt->u.copy_buf.src_offset, len, &q->last_fence)) {
                q->submitted_copies++;
            }
        }
        break;

    case MALI_D3D12_CMD_COPY_TEXTURE:
    case MALI_D3D12_CMD_COPY_RESOURCE:
    case MALI_D3D12_CMD_RESOLVE:
    case MALI_D3D12_CMD_BLT:
        {
            MaliD3D12Resource *dst = (pkt->op == MALI_D3D12_CMD_COPY_TEXTURE) ? pkt->u.copy_tex.dst : pkt->u.copy_buf.dst;
            MaliD3D12Resource *src = (pkt->op == MALI_D3D12_CMD_COPY_TEXTURE) ? pkt->u.copy_tex.src : pkt->u.copy_buf.src;
            if (dst && src && dst->bo.gpu_va && src->bo.gpu_va) {
                uint64_t len = dst->total_bytes < src->total_bytes ? dst->total_bytes : src->total_bytes;
                if (len > dst->bo.size) len = dst->bo.size;
                if (len > src->bo.size) len = src->bo.size;
                if (MaliV9BlitCopy32(&dev->blitter, &dst->bo, 0ull, &src->bo, 0ull, len, &q->last_fence))
                    q->submitted_copies++;
            }
        }
        break;

    case MALI_D3D12_CMD_DRAW:
    case MALI_D3D12_CMD_DRAW_INDEXED:
        if (cl->allocator) {
            void *slice_cpu = NULL;
            uint64_t slice_va = 0ull;
            if (AllocJcSlice(bridge, cl->allocator, MALI_V9_DRAW_BUNDLE_BYTES, &slice_cpu, &slice_va)) {
                MaliV9DrawBundleArgs b;
                memset(&b, 0, sizeof(b));
                b.vertex_count     = pkt->u.draw.vertex_or_index_count;
                b.instance_count   = pkt->u.draw.instance_count ? pkt->u.draw.instance_count : 1u;
                b.d3d_topology     = (uint32_t)pkt->u.draw.topology;
                b.rt_width         = (uint16_t)(((uint32_t)pkt->u.draw.max_tile_x + 1u) * 16u);
                b.rt_count            = pkt->u.draw.num_rtvs ? pkt->u.draw.num_rtvs : 1u;
                b.rt_height           = (uint16_t)(((uint32_t)pkt->u.draw.max_tile_y + 1u) * 16u);
                b.rt_dxgi_format      = 87u;
                b.color_write_mask    = 0xFu;
                b.base_vertex_offset  = pkt->u.draw.base_vertex;
                b.instance_offset     = pkt->u.draw.start_instance;
                b.vb0_va              = pkt->u.draw.vb0_va;
                b.vb0_stride          = pkt->u.draw.vb0_stride;
                b.vb0_size_bytes      = pkt->u.draw.vb0_size;
                b.fau_va              = pkt->u.draw.fau_va;
                b.tiler_heap_bo_va    = dev->blitter.tiler_heap_va;
                b.tiler_heap_bo_bytes = dev->blitter.tiler_heap_bytes;
                b.polygon_list_bo_va  = dev->blitter.polygon_list_va;

                if (pkt->op == MALI_D3D12_CMD_DRAW_INDEXED && pkt->u.draw.ib_va) {
                    const uint32_t eb = (pkt->u.draw.ib_format == DXGI_FORMAT_R32_UINT) ? 4u : 2u;
                    b.index_type = (pkt->u.draw.ib_format == DXGI_FORMAT_R32_UINT) ? 3u : 2u;
                    b.indices_va = pkt->u.draw.ib_va + (uint64_t)pkt->u.draw.start_vertex_or_index * eb;
                }
                if (pkt->u.draw.has_scissor) {
                    b.use_scissor   = true;
                    b.scissor_min_x = (uint16_t)(pkt->u.draw.scissor.left > 0 ? pkt->u.draw.scissor.left : 0);
                    b.scissor_min_y = (uint16_t)(pkt->u.draw.scissor.top > 0 ? pkt->u.draw.scissor.top : 0);
                    b.scissor_max_x = (uint16_t)(pkt->u.draw.scissor.right - 1);
                    b.scissor_max_y = (uint16_t)(pkt->u.draw.scissor.bottom - 1);
                }

                if (pkt->u.draw.rtv0) {
                    MaliD3D12Resource *rt0 = pkt->u.draw.rtv0;
                    if (rt0->desc.Width)  b.rt_width  = (uint16_t)rt0->desc.Width;
                    if (rt0->desc.Height) b.rt_height = (uint16_t)rt0->desc.Height;
                    b.rt_dxgi_format = (uint32_t)rt0->desc.Format;
                    b.rt_row_stride  = rt0->row_pitch;
                    b.rt_base_va     = rt0->bo.gpu_va;
                    for (uint8_t i = 1u; i < pkt->u.draw.num_rtvs && i < 8u; ++i) {
                        MaliD3D12Resource *rti = pkt->u.draw.extra_rtvs[i - 1u];
                        if (rti) {
                            b.extra_rt_base_va[i - 1u]     = rti->bo.gpu_va;
                            b.extra_rt_dxgi_format[i - 1u] = (uint32_t)rti->desc.Format;
                            b.extra_rt_row_stride[i - 1u]  = rti->row_pitch;
                        }
                    }
                }
                if (pkt->u.draw.dsv && pkt->u.draw.dsv->bo.gpu_va) {
                    b.zs_base_va     = pkt->u.draw.dsv->bo.gpu_va;
                    b.zs_row_stride  = pkt->u.draw.dsv->row_pitch;
                    b.zs_dxgi_format = (uint32_t)(pkt->u.draw.dsv_format ? pkt->u.draw.dsv_format : pkt->u.draw.dsv->desc.Format);
                }
                if (pkt->u.draw.pso) {
                    MaliD3D12PipelineState *pso = pkt->u.draw.pso;
                    if (pso->vs) b.vs_spd_va = pso->vs->spd_va;
                    if (pso->ps) b.ps_spd_va = pso->ps->spd_va;
                    if (pso->blend) {
                        b.blend_enable     = pso->blend->desc.RenderTarget[0].BlendEnable != FALSE;
                        b.color_write_mask = (uint8_t)pso->blend->desc.RenderTarget[0].RenderTargetWriteMask;
                    }
                    if (pso->depth_stencil) {
                        b.depth_enable       = pso->depth_stencil->desc.DepthEnable != FALSE;
                        b.depth_write_enable = pso->depth_stencil->desc.DepthWriteMask != 0;
                        b.d3d_depth_func     = (uint32_t)pso->depth_stencil->desc.DepthFunc;
                    }
                    if (pso->rasterizer) {
                        b.cull_front = (pso->rasterizer->desc.CullMode == D3D12DDI_CULL_MODE_FRONT);
                        b.cull_back  = (pso->rasterizer->desc.CullMode == D3D12DDI_CULL_MODE_BACK);
                        b.front_ccw  = pso->rasterizer->desc.FrontCounterClockwise != FALSE;
                    }
                }

                /* Never submit a Draw Bundle with null VS/PS SPD to real silicon (would MMU-fault at VA 0). */
                if (!b.vs_spd_va || !b.ps_spd_va) {
                    q->submitted_draws++;
                    dev->draw_count++;
                    break;
                }

                uint64_t tiler_va = 0ull, frag_va = 0ull;
                if (MaliV9BuildDrawBundle(slice_cpu, slice_va, &b, &tiler_va, &frag_va)) {
                    MaliGpuBridgeMarkDirty(bridge, cl->allocator->jc_bo.handle,
                                           slice_va - cl->allocator->jc_bo.gpu_va, MALI_V9_DRAW_BUNDLE_BYTES);
                    uint32_t handles[16];
                    uint32_t hcount = 0u;
                    handles[hcount++] = cl->allocator->jc_bo.handle;
                    if (dev->blitter.tiler_bo.handle)
                        handles[hcount++] = dev->blitter.tiler_bo.handle;
                    if (pkt->u.draw.rtv0 && pkt->u.draw.rtv0->bo.handle)
                        handles[hcount++] = pkt->u.draw.rtv0->bo.handle;
                    for (uint8_t i = 1u; i < pkt->u.draw.num_rtvs && i < 8u; ++i) {
                        if (pkt->u.draw.extra_rtvs[i - 1u] && pkt->u.draw.extra_rtvs[i - 1u]->bo.handle)
                            handles[hcount++] = pkt->u.draw.extra_rtvs[i - 1u]->bo.handle;
                    }
                    if (pkt->u.draw.dsv && pkt->u.draw.dsv->bo.handle)
                        handles[hcount++] = pkt->u.draw.dsv->bo.handle;
                    if (pkt->u.draw.pso) {
                        if (pkt->u.draw.pso->vs && pkt->u.draw.pso->vs->shader_bo.handle)
                            handles[hcount++] = pkt->u.draw.pso->vs->shader_bo.handle;
                        if (pkt->u.draw.pso->ps && pkt->u.draw.pso->ps->shader_bo.handle)
                            handles[hcount++] = pkt->u.draw.pso->ps->shader_bo.handle;
                    }
                    MaliGpuBridgeSubmitRenderPair(bridge, tiler_va, frag_va,
                                                  handles, hcount, &q->last_fence);
                    q->submitted_draws++;
                    dev->draw_count++;
                }
            }
        }
        break;

    case MALI_D3D12_CMD_DISPATCH:
        if (cl->allocator && pkt->u.dispatch.groups_x && pkt->u.dispatch.groups_y && pkt->u.dispatch.groups_z) {
            void *cpu = NULL; uint64_t va = 0ull;
            if (AllocJcSlice(bridge, cl->allocator, MALI_V9_COMPUTE_BUNDLE_BYTES, &cpu, &va)) {
                MaliV9ComputeBundleArgs cb;
                memset(&cb, 0, sizeof(cb));
                cb.wg_x     = (pkt->u.dispatch.pso && pkt->u.dispatch.pso->cs && pkt->u.dispatch.pso->cs->info.threadgroup_x)
                            ? pkt->u.dispatch.pso->cs->info.threadgroup_x : 8u;
                cb.wg_y     = (pkt->u.dispatch.pso && pkt->u.dispatch.pso->cs && pkt->u.dispatch.pso->cs->info.threadgroup_y)
                            ? pkt->u.dispatch.pso->cs->info.threadgroup_y : 8u;
                cb.wg_z     = (pkt->u.dispatch.pso && pkt->u.dispatch.pso->cs && pkt->u.dispatch.pso->cs->info.threadgroup_z)
                            ? pkt->u.dispatch.pso->cs->info.threadgroup_z : 1u;
                cb.groups_x = pkt->u.dispatch.groups_x;
                cb.groups_y = pkt->u.dispatch.groups_y;
                cb.groups_z = pkt->u.dispatch.groups_z;
                cb.cs_spd_va = (pkt->u.dispatch.pso && pkt->u.dispatch.pso->cs)
                             ? pkt->u.dispatch.pso->cs->spd_va : 0ull;
                cb.fau_va    = pkt->u.dispatch.fau_va;

                /* Never submit a Compute Job with null CS SPD to real silicon (would MMU-fault at VA 0). */
                if (!cb.cs_spd_va) {
                    q->submitted_dispatches++;
                    dev->dispatch_count++;
                    break;
                }

                uint64_t jc_va = 0ull;
                if (MaliV9BuildComputeBundle(cpu, va, &cb, &jc_va)) {
                    MaliGpuBridgeMarkDirty(bridge, cl->allocator->jc_bo.handle,
                                           va - cl->allocator->jc_bo.gpu_va, MALI_V9_COMPUTE_BUNDLE_BYTES);
                    uint32_t handles[2];
                    uint32_t hcount = 0u;
                    handles[hcount++] = cl->allocator->jc_bo.handle;
                    if (pkt->u.dispatch.pso && pkt->u.dispatch.pso->cs && pkt->u.dispatch.pso->cs->shader_bo.handle)
                        handles[hcount++] = pkt->u.dispatch.pso->cs->shader_bo.handle;
                    MaliGpuBridgeSubmitNode(bridge, MALI_GPU_NODE_COMPUTE_TILER,
                                            jc_va, handles, hcount, &q->last_fence);
                    q->submitted_dispatches++;
                    dev->dispatch_count++;
                }
            }
        }
        break;

    case MALI_D3D12_CMD_QUERY_RESOLVE:
        if (pkt->u.query.dst_buf && pkt->u.query.dst_buf->bo.cpu_va && pkt->u.query.count > 0u) {
            MaliD3D12Resource *dst = pkt->u.query.dst_buf;
            uint64_t ts = MaliGpuBridgeQueryTimestamp(bridge);
            if (pkt->u.query.type == D3D12DDI_QUERY_TYPE_TIMESTAMP ||
                pkt->u.query.type == D3D12DDI_QUERY_TYPE_OCCLUSION ||
                pkt->u.query.type == D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION) {
                uint64_t val = (pkt->u.query.type == D3D12DDI_QUERY_TYPE_TIMESTAMP) ? ts : 1ull;
                uint64_t need = (uint64_t)pkt->u.query.count * sizeof(uint64_t);
                if (pkt->u.query.dst_offset + need <= dst->bo.size) {
                    uint64_t *out = (uint64_t *)((uint8_t *)dst->bo.cpu_va + pkt->u.query.dst_offset);
                    for (UINT i = 0; i < pkt->u.query.count; ++i)
                        out[i] = val;
                    MaliGpuBridgeMarkDirty(bridge, dst->bo.handle, pkt->u.query.dst_offset, need);
                }
            }
        }
        break;

    case MALI_D3D12_CMD_EXECUTE_INDIRECT:
        if (pkt->u.indirect.sig && pkt->u.indirect.arg_res && pkt->u.indirect.arg_res->bo.cpu_va) {
            uint64_t stride = pkt->u.indirect.sig->byte_stride ? pkt->u.indirect.sig->byte_stride : 16ull;
            for (UINT c = 0; c < pkt->u.indirect.max_count; ++c) {
                uint64_t off = pkt->u.indirect.arg_offset + (uint64_t)c * stride;
                if (off + sizeof(D3D12DDI_DISPATCH_ARGUMENTS) > pkt->u.indirect.arg_res->bo.size)
                    break;
                if (pkt->u.indirect.sig->num_args > 0u &&
                    pkt->u.indirect.sig->args[0].Type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH) {
                    const D3D12DDI_DISPATCH_ARGUMENTS *da =
                        (const D3D12DDI_DISPATCH_ARGUMENTS *)((const uint8_t *)pkt->u.indirect.arg_res->bo.cpu_va + off);
                    MaliD3D12CmdPacket sub;
                    memset(&sub, 0, sizeof(sub));
                    sub.op = MALI_D3D12_CMD_DISPATCH;
                    sub.u.dispatch.pso = cl->pso;
                    sub.u.dispatch.groups_x = da->ThreadGroupCountX;
                    sub.u.dispatch.groups_y = da->ThreadGroupCountY;
                    sub.u.dispatch.groups_z = da->ThreadGroupCountZ;
                    ExecutePacket(q, cl, &sub);
                } else {
                    const D3D12DDI_DRAW_ARGUMENTS *da =
                        (const D3D12DDI_DRAW_ARGUMENTS *)((const uint8_t *)pkt->u.indirect.arg_res->bo.cpu_va + off);
                    MaliD3D12CmdPacket sub;
                    memset(&sub, 0, sizeof(sub));
                    sub.op = MALI_D3D12_CMD_DRAW;
                    sub.u.draw.pso = cl->pso;
                    sub.u.draw.vertex_or_index_count = da->VertexCountPerInstance;
                    sub.u.draw.instance_count = da->InstanceCount ? da->InstanceCount : 1u;
                    sub.u.draw.max_tile_x = 15u;
                    sub.u.draw.max_tile_y = 15u;
                    ExecutePacket(q, cl, &sub);
                }
            }
        }
        break;

    default:
        break;
    }
}

/* --- Command Queue Lifecycle & DDI Table --- */

SIZE_T APIENTRY MaliD3D12CalcPrivateCommandQueueSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATECOMMANDQUEUE_0001 *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12CommandQueue);
}

HRESULT APIENTRY MaliD3D12CreateCommandQueue(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATECOMMANDQUEUE_0001 *pDesc)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    if (!dev || !pDesc || !pDesc->hDrvCommandQueue.pDrvPrivate)
        return E_INVALIDARG;

    MaliD3D12CommandQueue *q = (MaliD3D12CommandQueue *)pDesc->hDrvCommandQueue.pDrvPrivate;
    memset(q, 0, sizeof(*q));
    q->dev         = dev;
    q->rt_queue    = pDesc->hRTCommandQueue;
    q->queue_flags = pDesc->QueueFlags;
    q->node_mask   = pDesc->NodeMask;
    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyCommandQueue(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDQUEUE hQueue)
{
    MaliD3D12CommandQueue *q = (MaliD3D12CommandQueue *)hQueue.pDrvPrivate;
    (void)hDevice;
    if (!q) return;
    if (q->dev && q->dev->bridge)
        MaliGpuBridgeDrain(q->dev->bridge, 3000u);
    memset(q, 0, sizeof(*q));
}

static VOID APIENTRY MaliD3D12ExecuteCommandLists(
    D3D12DDI_HCOMMANDQUEUE hQueue, UINT count, CONST D3D12DDI_HCOMMANDLIST *pLists)
{
    MaliD3D12CommandQueue *q = (MaliD3D12CommandQueue *)hQueue.pDrvPrivate;
    if (!q || !q->dev || !q->dev->bridge || !pLists)
        return;

    for (UINT i = 0; i < count; ++i) {
        MaliD3D12CommandList *cl = (MaliD3D12CommandList *)pLists[i].pDrvPrivate;
        if (!cl)
            continue;
        for (uint32_t p = 0; p < cl->packet_count; ++p)
            ExecutePacket(q, cl, &cl->packets[p]);
        q->submitted_lists++;
    }
    MaliGpuBridgeFlushBatch(q->dev->bridge);
    q->dev->execute_count++;
}

static VOID APIENTRY MaliD3D12UpdateTileMappings(
    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDI_HRESOURCE hRes, UINT numRegions,
    const D3D12DDI_TILED_RESOURCE_COORDINATE *pCoords, const D3D12DDI_TILE_REGION_SIZE *pSizes,
    D3D12DDI_HHEAP hHeap, UINT numRanges, const D3D12DDI_TILE_RANGE_FLAGS *pFlags,
    const UINT *pHeapOffsets, const UINT *pTileCounts, D3D12DDI_TILE_MAPPING_FLAGS mapFlags)
{
    (void)hQueue; (void)hRes; (void)numRegions; (void)pCoords; (void)pSizes;
    (void)hHeap; (void)numRanges; (void)pFlags; (void)pHeapOffsets; (void)pTileCounts; (void)mapFlags;
}

static VOID APIENTRY MaliD3D12CopyTileMappings(
    D3D12DDI_HCOMMANDQUEUE hQueue,
    D3D12DDI_HRESOURCE hDst, const D3D12DDI_TILED_RESOURCE_COORDINATE *pDstCoord,
    D3D12DDI_HRESOURCE hSrc, const D3D12DDI_TILED_RESOURCE_COORDINATE *pSrcCoord,
    const D3D12DDI_TILE_REGION_SIZE *pSize, D3D12DDI_TILE_MAPPING_FLAGS flags)
{
    (void)hQueue; (void)hDst; (void)pDstCoord; (void)hSrc; (void)pSrcCoord; (void)pSize; (void)flags;
}

static VOID APIENTRY MaliD3D12SignalFence(
    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDIARG_FENCE_OPERATION *pOp)
{
    MaliD3D12CommandQueue *q = (MaliD3D12CommandQueue *)hQueue.pDrvPrivate;
    if (!q || !pOp) return;
    MaliD3D12Fence *f = (MaliD3D12Fence *)pOp->Fence.pDrvPrivate;
    if (q->dev && q->dev->bridge)
        MaliGpuBridgeFlushBatch(q->dev->bridge);
    if (f) {
        if (pOp->Value > f->signaled_value)
            f->signaled_value = pOp->Value;
        if (q->dev && q->dev->bridge &&
            MaliGpuBridgeWaitFence(q->dev->bridge, &q->last_fence, 3000u) == MALI_BRIDGE_WAIT_OK) {
            f->completed_value = f->signaled_value;
        }
    }
    pOp->PhysicalAdapterMask = 0x1u;
    q->fence_signals++;
}

static VOID APIENTRY MaliD3D12WaitForFence(
    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDIARG_FENCE_OPERATION *pOp)
{
    MaliD3D12CommandQueue *q = (MaliD3D12CommandQueue *)hQueue.pDrvPrivate;
    if (!q || !pOp) return;
    if (q->dev && q->dev->bridge)
        MaliGpuBridgeDrain(q->dev->bridge, 3000u);
    pOp->PhysicalAdapterMask = 0x1u;
    q->fence_waits++;
}

VOID MaliD3D12FillCommandQueueCoreTable(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *t)
{
    if (!t) return;
    memset(t, 0, sizeof(*t));
    t->pfnExecuteCommandLists = MaliD3D12ExecuteCommandLists;
    t->pfnUpdateTileMappings  = MaliD3D12UpdateTileMappings;
    t->pfnCopyTileMappings    = MaliD3D12CopyTileMappings;
    t->pfnSignalFence         = MaliD3D12SignalFence;
    t->pfnWaitForFence        = MaliD3D12WaitForFence;
}
