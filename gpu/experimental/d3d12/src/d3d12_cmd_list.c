/* SPDX-License-Identifier: MIT */
/*
 * d3d12_cmd_list.c - D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 implementation.
 *
 * Records explicit D3D12 graphics, compute, copy, clear, barrier, and query
 * command packets cleanly into the command list for deferred Valhall v9 JM
 * translation at ExecuteCommandLists time.
 */
#include "d3d12_modules.h"
#include <stdlib.h>
#include <string.h>

static MaliD3D12CmdPacket *CmdListPush(MaliD3D12CommandList *cl, MaliD3D12CmdOp op)
{
    if (!cl || cl->closed)
        return NULL;
    if (cl->packet_count >= cl->packet_cap) {
        uint32_t new_cap = cl->packet_cap ? (cl->packet_cap * 2u) : 64u;
        MaliD3D12CmdPacket *nb = (MaliD3D12CmdPacket *)realloc(
            cl->packets, (size_t)new_cap * sizeof(MaliD3D12CmdPacket));
        if (!nb)
            return NULL;
        cl->packets    = nb;
        cl->packet_cap = new_cap;
    }
    MaliD3D12CmdPacket *pkt = &cl->packets[cl->packet_count++];
    memset(pkt, 0, sizeof(*pkt));
    pkt->op = op;
    return pkt;
}

static uint16_t ComputeMaxTile(float extent)
{
    if (extent <= 16.0f) return 0u;
    uint32_t tiles = ((uint32_t)extent + 15u) / 16u;
    return (uint16_t)(tiles > 0u ? (tiles - 1u) : 0u);
}

static VOID APIENTRY MaliD3D12CloseCommandList(D3D12DDI_HCOMMANDLIST hList)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl)
        cl->closed = true;
}

static VOID APIENTRY MaliD3D12ResetCommandList(
    D3D12DDI_HCOMMANDLIST hList, CONST D3D12DDIARG_RESETCOMMANDLIST *pReset)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl)
        return;
    cl->packet_count = 0u;
    cl->closed       = false;
    cl->pso          = NULL;
    memset(&cl->gfx_root, 0, sizeof(cl->gfx_root));
    memset(&cl->cmp_root, 0, sizeof(cl->cmp_root));
    cl->num_desc_heaps = 0u;
    cl->num_viewports  = 0u;
    cl->num_scissors   = 0u;
    cl->num_rtvs       = 0u;
    cl->dsv            = NULL;
    cl->topology       = D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED;
    if (pReset) {
        cl->allocator = (MaliD3D12CommandAllocator *)pReset->hDrvCommandAllocator.pDrvPrivate;
        cl->id        = pReset->ID;
        cl->flags     = pReset->CommandListFlags;
    }
}

static void SnapshotDrawState(MaliD3D12CommandList *cl, MaliD3D12CmdPacket *pkt, bool is_indexed)
{
    pkt->u.draw.pso      = cl->pso;
    pkt->u.draw.num_rtvs = (uint8_t)(cl->num_rtvs > 8u ? 8u : cl->num_rtvs);
    pkt->u.draw.rtv0     = (cl->num_rtvs > 0u && cl->rtvs[0]) ? cl->rtvs[0]->entry.resource : NULL;
    for (uint8_t i = 1u; i < pkt->u.draw.num_rtvs; ++i)
        pkt->u.draw.extra_rtvs[i - 1u] = cl->rtvs[i] ? cl->rtvs[i]->entry.resource : NULL;
    if (cl->dsv && cl->dsv->entry.resource) {
        pkt->u.draw.dsv        = cl->dsv->entry.resource;
        pkt->u.draw.dsv_format = cl->dsv->entry.format;
    }
    pkt->u.draw.topology   = cl->topology;
    pkt->u.draw.vb0_va     = cl->vb_views[0].BufferLocation;
    pkt->u.draw.vb0_stride = cl->vb_views[0].StrideInBytes;
    pkt->u.draw.vb0_size   = cl->vb_views[0].SizeInBytes;
    if (is_indexed && cl->ib_view.BufferLocation) {
        pkt->u.draw.ib_va     = cl->ib_view.BufferLocation;
        pkt->u.draw.ib_format = cl->ib_view.Format;
    }
    if (cl->num_scissors > 0u && cl->scissors[0].right > cl->scissors[0].left &&
        cl->scissors[0].bottom > cl->scissors[0].top) {
        pkt->u.draw.has_scissor = true;
        pkt->u.draw.scissor     = cl->scissors[0];
    }
    pkt->u.draw.max_tile_x = cl->num_viewports ? ComputeMaxTile(cl->viewports[0].Width) : 15u;
    pkt->u.draw.max_tile_y = cl->num_viewports ? ComputeMaxTile(cl->viewports[0].Height) : 15u;
    pkt->u.draw.fau_va     = cl->gfx_root.root_va[0];
}

static VOID APIENTRY MaliD3D12DrawInstanced(
    D3D12DDI_HCOMMANDLIST hList, UINT vertexCount, UINT instanceCount,
    UINT startVertex, UINT startInstance)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_DRAW);
    if (!pkt) return;
    SnapshotDrawState(cl, pkt, false);
    pkt->u.draw.vertex_or_index_count = vertexCount;
    pkt->u.draw.instance_count        = instanceCount ? instanceCount : 1u;
    pkt->u.draw.start_vertex_or_index = startVertex;
    pkt->u.draw.base_vertex           = (INT)startVertex;
    pkt->u.draw.start_instance        = startInstance;
}

static VOID APIENTRY MaliD3D12DrawIndexedInstanced(
    D3D12DDI_HCOMMANDLIST hList, UINT indexCount, UINT instanceCount,
    UINT startIndex, INT baseVertex, UINT startInstance)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_DRAW_INDEXED);
    if (!pkt) return;
    SnapshotDrawState(cl, pkt, true);
    pkt->u.draw.vertex_or_index_count = indexCount;
    pkt->u.draw.instance_count        = instanceCount ? instanceCount : 1u;
    pkt->u.draw.start_vertex_or_index = startIndex;
    pkt->u.draw.base_vertex           = baseVertex;
    pkt->u.draw.start_instance        = startInstance;
}

static VOID APIENTRY MaliD3D12Dispatch(
    D3D12DDI_HCOMMANDLIST hList, UINT gx, UINT gy, UINT gz)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_DISPATCH);
    if (!pkt) return;
    pkt->u.dispatch.pso      = cl->pso;
    pkt->u.dispatch.groups_x = gx;
    pkt->u.dispatch.groups_y = gy;
    pkt->u.dispatch.groups_z = gz;
    pkt->u.dispatch.fau_va   = cl->cmp_root.root_va[0];
}

static VOID APIENTRY MaliD3D12ClearUAVUint(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_GPU_DESCRIPTOR_HANDLE gpuHandle,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE cpuHandle, D3D12DDI_HRESOURCE hRes,
    CONST UINT values[4], UINT numRects, CONST D3D12DDI_RECT *pRects)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)gpuHandle; (void)cpuHandle; (void)numRects; (void)pRects;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_CLEAR_UAV_UINT);
    if (!pkt) return;
    pkt->u.clear_uav.uav_res = (MaliD3D12Resource *)hRes.pDrvPrivate;
    if (values) memcpy(pkt->u.clear_uav.values_u, values, sizeof(pkt->u.clear_uav.values_u));
}

static VOID APIENTRY MaliD3D12ClearUAVFloat(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_GPU_DESCRIPTOR_HANDLE gpuHandle,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE cpuHandle, D3D12DDI_HRESOURCE hRes,
    CONST FLOAT values[4], UINT numRects, CONST D3D12DDI_RECT *pRects)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)gpuHandle; (void)cpuHandle; (void)numRects; (void)pRects;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_CLEAR_UAV_FLOAT);
    if (!pkt) return;
    pkt->u.clear_uav.uav_res = (MaliD3D12Resource *)hRes.pDrvPrivate;
    if (values) memcpy(pkt->u.clear_uav.values_f, values, sizeof(pkt->u.clear_uav.values_f));
}

static VOID APIENTRY MaliD3D12ClearRTV(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_CPU_DESCRIPTOR_HANDLE rtvHandle,
    CONST FLOAT color[4], UINT numRects, CONST D3D12DDI_RECT *pRects)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12DescriptorSlot *slot = (MaliD3D12DescriptorSlot *)(uintptr_t)rtvHandle.ptr;
    (void)numRects; (void)pRects;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_CLEAR_RTV);
    if (!pkt || !slot) return;
    pkt->u.clear_rtv.rtv_res = slot->entry.resource;
    pkt->u.clear_rtv.format  = slot->entry.format;
    if (color) memcpy(pkt->u.clear_rtv.color, color, sizeof(pkt->u.clear_rtv.color));
}

static VOID APIENTRY MaliD3D12ClearDSV(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_CPU_DESCRIPTOR_HANDLE dsvHandle,
    UINT clearFlags, FLOAT depth, UINT8 stencil, UINT numRects, CONST D3D12DDI_RECT *pRects)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12DescriptorSlot *slot = (MaliD3D12DescriptorSlot *)(uintptr_t)dsvHandle.ptr;
    (void)numRects; (void)pRects;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_CLEAR_DSV);
    if (!pkt || !slot) return;
    pkt->u.clear_dsv.dsv_res     = slot->entry.resource;
    pkt->u.clear_dsv.clear_flags = clearFlags;
    pkt->u.clear_dsv.depth       = depth;
    pkt->u.clear_dsv.stencil     = stencil;
}

static VOID APIENTRY MaliD3D12DiscardResource(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HRESOURCE hRes,
    CONST D3D12DDIARG_DISCARD_RESOURCE_0003 *pDiscard)
{
    (void)hList; (void)hRes; (void)pDiscard;
}

static VOID APIENTRY MaliD3D12CopyTextureRegion(
    D3D12DDI_HCOMMANDLIST hList,
    CONST D3D12DDIARG_BUFFER_PLACEMENT *pDst, D3D12DDIARG_PLACED_RESOURCE dstLayout,
    UINT dstX, UINT dstY, UINT dstZ,
    CONST D3D12DDIARG_BUFFER_PLACEMENT *pSrc, D3D12DDIARG_PLACED_RESOURCE srcLayout,
    CONST D3D12DDI_BOX *pSrcBox)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)dstLayout; (void)srcLayout; (void)pSrcBox;
    if (!pDst || !pSrc) return;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_COPY_TEXTURE);
    if (!pkt) return;
    pkt->u.copy_tex.dst   = (MaliD3D12Resource *)pDst->BaseAddress.UMD.hResource.pDrvPrivate;
    pkt->u.copy_tex.src   = (MaliD3D12Resource *)pSrc->BaseAddress.UMD.hResource.pDrvPrivate;
    pkt->u.copy_tex.dst_x = dstX;
    pkt->u.copy_tex.dst_y = dstY;
    pkt->u.copy_tex.dst_z = dstZ;
}

static VOID APIENTRY MaliD3D12ResourceCopy(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HRESOURCE hDst, D3D12DDI_HRESOURCE hSrc)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_COPY_RESOURCE);
    if (!pkt) return;
    pkt->u.copy_buf.dst = (MaliD3D12Resource *)hDst.pDrvPrivate;
    pkt->u.copy_buf.src = (MaliD3D12Resource *)hSrc.pDrvPrivate;
}

static VOID APIENTRY MaliD3D12CopyTiles(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HRESOURCE hRes,
    const D3D12DDI_TILED_RESOURCE_COORDINATE *pCoord, const D3D12DDI_TILE_REGION_SIZE *pSize,
    D3D12DDI_HRESOURCE hBuf, UINT64 bufOff, D3D12DDI_TILE_COPY_FLAGS flags)
{
    (void)hList; (void)hRes; (void)pCoord; (void)pSize; (void)hBuf; (void)bufOff; (void)flags;
}

static VOID APIENTRY MaliD3D12CopyBufferRegion(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDIARG_BUFFER_PLACEMENT dst,
    D3D12DDIARG_BUFFER_PLACEMENT src, UINT64 numBytes)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_COPY_BUFFER);
    if (!pkt) return;
    pkt->u.copy_buf.dst        = (MaliD3D12Resource *)dst.BaseAddress.UMD.hResource.pDrvPrivate;
    pkt->u.copy_buf.dst_offset = dst.BaseAddress.UMD.Offset;
    pkt->u.copy_buf.src        = (MaliD3D12Resource *)src.BaseAddress.UMD.hResource.pDrvPrivate;
    pkt->u.copy_buf.src_offset = src.BaseAddress.UMD.Offset;
    pkt->u.copy_buf.num_bytes  = numBytes;
}

static VOID APIENTRY MaliD3D12ResolveSubresource(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HRESOURCE hDst, UINT dstSub,
    D3D12DDI_HRESOURCE hSrc, UINT srcSub, DXGI_FORMAT fmt)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)dstSub; (void)srcSub; (void)fmt;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_RESOLVE);
    if (!pkt) return;
    pkt->u.copy_buf.dst = (MaliD3D12Resource *)hDst.pDrvPrivate;
    pkt->u.copy_buf.src = (MaliD3D12Resource *)hSrc.pDrvPrivate;
}

static VOID APIENTRY MaliD3D12ExecuteBundle(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HCOMMANDLIST hBundle)
{
    MaliD3D12CommandList *dst = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CommandList *src = (MaliD3D12CommandList *)hBundle.pDrvPrivate;
    if (!dst || !src || dst->closed) return;
    for (uint32_t i = 0; i < src->packet_count; ++i) {
        MaliD3D12CmdPacket *pkt = CmdListPush(dst, src->packets[i].op);
        if (pkt) *pkt = src->packets[i];
    }
}

static VOID APIENTRY MaliD3D12ExecuteIndirect(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HCOMMANDSIGNATURE hSig, UINT maxCount,
    D3D12DDIARG_BUFFER_PLACEMENT argBuf, D3D12DDIARG_BUFFER_PLACEMENT countBuf)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)countBuf;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_EXECUTE_INDIRECT);
    if (!pkt) return;
    pkt->u.indirect.sig        = (MaliD3D12CommandSignature *)hSig.pDrvPrivate;
    pkt->u.indirect.max_count  = maxCount;
    pkt->u.indirect.arg_res    = (MaliD3D12Resource *)argBuf.BaseAddress.UMD.hResource.pDrvPrivate;
    pkt->u.indirect.arg_offset = argBuf.BaseAddress.UMD.Offset;
}

static VOID APIENTRY MaliD3D12ResourceBarrier(
    D3D12DDI_HCOMMANDLIST hList, UINT count, CONST D3D12DDIARG_RESOURCE_BARRIER_0003 *pBarriers)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl || !pBarriers) return;
    for (UINT i = 0; i < count; ++i) {
        MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_BARRIER);
        if (!pkt) break;
        pkt->u.barrier.type = pBarriers[i].Type;
        if (pBarriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION) {
            pkt->u.barrier.resource     = (MaliD3D12Resource *)pBarriers[i].Transition.hResource.pDrvPrivate;
            pkt->u.barrier.state_before = pBarriers[i].Transition.StateBefore;
            pkt->u.barrier.state_after  = pBarriers[i].Transition.StateAfter;
        } else if (pBarriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_UAV) {
            pkt->u.barrier.resource = (MaliD3D12Resource *)pBarriers[i].UAV.hResource.pDrvPrivate;
        } else if (pBarriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING) {
            pkt->u.barrier.resource = (MaliD3D12Resource *)pBarriers[i].Aliasing.hResourceAfter.pDrvPrivate;
        }
    }
}

static VOID APIENTRY MaliD3D12CmdBlt(D3D12DDI_HCOMMANDLIST hList, CONST D3D12DDIARG_BLT *pBlt)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!pBlt) return;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_BLT);
    if (!pkt) return;
    pkt->u.copy_buf.dst = (MaliD3D12Resource *)pBlt->hDstResource.pDrvPrivate;
    pkt->u.copy_buf.src = (MaliD3D12Resource *)pBlt->hSrcResource.pDrvPrivate;
}

static VOID APIENTRY MaliD3D12CmdPresent(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HCOMMANDQUEUE hQueue,
    CONST D3D12DDIARG_PRESENT_0001 *pPresent, D3D12DDI_PRESENT_0003 *pOut)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CommandQueue *q = (MaliD3D12CommandQueue *)hQueue.pDrvPrivate;
    if (pOut) {
        memset(pOut, 0, sizeof(*pOut));
        if (pPresent && pPresent->SurfacesToPresent > 0u && pPresent->phSurfacesToPresent) {
            MaliD3D12Resource *src =
                (MaliD3D12Resource *)pPresent->phSurfacesToPresent[0].hSurface.pDrvPrivate;
            if (src) pOut->hSrcAllocation = src->bo.handle;
        }
        if (pPresent && pPresent->hDstResource.pDrvPrivate) {
            MaliD3D12Resource *dst = (MaliD3D12Resource *)pPresent->hDstResource.pDrvPrivate;
            pOut->hDstAllocation = dst->bo.handle;
        }
        pOut->AddedGpuWork = FALSE;
        pOut->BackBufferMultiplicity = 1u;
    }
    MaliD3D12Device *dev = cl ? cl->dev : (q ? q->dev : NULL);
    if (dev && dev->bridge) {
        MaliGpuBridgeFlushBatch(dev->bridge);
        MaliGpuBridgeDrain(dev->bridge, 3000u);
        dev->present_count++;
    }
}

static VOID APIENTRY MaliD3D12BeginQuery(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HQUERYHEAP hHeap, D3D12DDI_QUERY_TYPE type, UINT idx)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_QUERY_BEGIN);
    if (!pkt) return;
    pkt->u.query.heap        = (MaliD3D12QueryHeap *)hHeap.pDrvPrivate;
    pkt->u.query.type        = type;
    pkt->u.query.start_index = idx;
}

static VOID APIENTRY MaliD3D12EndQuery(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HQUERYHEAP hHeap, D3D12DDI_QUERY_TYPE type, UINT idx)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_QUERY_END);
    if (!pkt) return;
    pkt->u.query.heap        = (MaliD3D12QueryHeap *)hHeap.pDrvPrivate;
    pkt->u.query.type        = type;
    pkt->u.query.start_index = idx;
}

static VOID APIENTRY MaliD3D12ResolveQueryData(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HQUERYHEAP hHeap, D3D12DDI_QUERY_TYPE type,
    UINT startElement, UINT elementCount, D3D12DDI_HRESOURCE hDstBuf, UINT64 dstOffset)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    MaliD3D12CmdPacket *pkt = CmdListPush(cl, MALI_D3D12_CMD_QUERY_RESOLVE);
    if (!pkt) return;
    pkt->u.query.heap        = (MaliD3D12QueryHeap *)hHeap.pDrvPrivate;
    pkt->u.query.type        = type;
    pkt->u.query.start_index = startElement;
    pkt->u.query.count       = elementCount;
    pkt->u.query.dst_buf     = (MaliD3D12Resource *)hDstBuf.pDrvPrivate;
    pkt->u.query.dst_offset  = dstOffset;
}

static VOID APIENTRY MaliD3D12SetPredication(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HRESOURCE hBuf, UINT64 off, D3D12DDI_PREDICATION_OP op)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    cl->pred_res    = (MaliD3D12Resource *)hBuf.pDrvPrivate;
    cl->pred_offset = off;
    cl->pred_op     = op;
}

/* --- Pipeline, IA, RS, OM, Root Binding State Setters --- */

static VOID APIENTRY MaliD3D12IASetTopology(D3D12DDI_HCOMMANDLIST hList, D3D12DDI_PRIMITIVE_TOPOLOGY topo)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl) cl->topology = topo;
}

static VOID APIENTRY MaliD3D12RSSetViewports(D3D12DDI_HCOMMANDLIST hList, UINT count, CONST D3D12DDI_VIEWPORT *pVP)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    UINT n = count < MALI_D3D12_MAX_VIEWPORTS ? count : MALI_D3D12_MAX_VIEWPORTS;
    if (pVP && n) memcpy(cl->viewports, pVP, n * sizeof(D3D12DDI_VIEWPORT));
    cl->num_viewports = n;
}

static VOID APIENTRY MaliD3D12RSSetScissorRects(D3D12DDI_HCOMMANDLIST hList, UINT count, CONST D3D12DDI_RECT *pRects)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    UINT n = count < MALI_D3D12_MAX_VIEWPORTS ? count : MALI_D3D12_MAX_VIEWPORTS;
    if (pRects && n) memcpy(cl->scissors, pRects, n * sizeof(D3D12DDI_RECT));
    cl->num_scissors = n;
}

static VOID APIENTRY MaliD3D12OMSetBlendFactor(D3D12DDI_HCOMMANDLIST hList, CONST FLOAT factor[4])
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl && factor) memcpy(cl->blend_factor, factor, sizeof(cl->blend_factor));
}

static VOID APIENTRY MaliD3D12OMSetStencilRef(D3D12DDI_HCOMMANDLIST hList, UINT ref)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl) cl->stencil_ref = ref;
}

static VOID APIENTRY MaliD3D12SetPipelineState(D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HPIPELINESTATE hPSO)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl) cl->pso = (MaliD3D12PipelineState *)hPSO.pDrvPrivate;
}

static VOID APIENTRY MaliD3D12SetDescriptorHeaps(
    D3D12DDI_HCOMMANDLIST hList, UINT count, D3D12DDI_HDESCRIPTORHEAP *pHeaps)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    UINT n = count < 2u ? count : 2u;
    for (UINT i = 0; i < n; ++i)
        cl->desc_heaps[i] = pHeaps ? (MaliD3D12DescriptorHeap *)pHeaps[i].pDrvPrivate : NULL;
    cl->num_desc_heaps = n;
}

static VOID APIENTRY MaliD3D12SetComputeRootSignature(D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HROOTSIGNATURE hRS)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl) cl->cmp_root.root_sig = (MaliD3D12RootSignature *)hRS.pDrvPrivate;
}

static VOID APIENTRY MaliD3D12SetGraphicsRootSignature(D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HROOTSIGNATURE hRS)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl) cl->gfx_root.root_sig = (MaliD3D12RootSignature *)hRS.pDrvPrivate;
}

static VOID APIENTRY MaliD3D12SetComputeRootDescriptorTable(
    D3D12DDI_HCOMMANDLIST hList, UINT idx, D3D12DDI_GPU_DESCRIPTOR_HANDLE base)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl && idx < MALI_D3D12_MAX_ROOT_PARAMS) cl->cmp_root.tables[idx] = base;
}

static VOID APIENTRY MaliD3D12SetGraphicsRootDescriptorTable(
    D3D12DDI_HCOMMANDLIST hList, UINT idx, D3D12DDI_GPU_DESCRIPTOR_HANDLE base)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl && idx < MALI_D3D12_MAX_ROOT_PARAMS) cl->gfx_root.tables[idx] = base;
}

static VOID APIENTRY MaliD3D12SetComputeRoot32BitConstant(
    D3D12DDI_HCOMMANDLIST hList, UINT idx, UINT srcData, UINT destOffset)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)idx;
    if (cl && destOffset < MALI_D3D12_MAX_ROOT_CONSTANTS) cl->cmp_root.constants[destOffset] = srcData;
}

static VOID APIENTRY MaliD3D12SetGraphicsRoot32BitConstant(
    D3D12DDI_HCOMMANDLIST hList, UINT idx, UINT srcData, UINT destOffset)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)idx;
    if (cl && destOffset < MALI_D3D12_MAX_ROOT_CONSTANTS) cl->gfx_root.constants[destOffset] = srcData;
}

static VOID APIENTRY MaliD3D12SetComputeRoot32BitConstants(
    D3D12DDI_HCOMMANDLIST hList, UINT idx, UINT count, CONST void *pSrc, UINT destOffset)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)idx;
    if (!cl || !pSrc || destOffset >= MALI_D3D12_MAX_ROOT_CONSTANTS) return;
    UINT n = (destOffset + count <= MALI_D3D12_MAX_ROOT_CONSTANTS) ? count : (MALI_D3D12_MAX_ROOT_CONSTANTS - destOffset);
    memcpy(&cl->cmp_root.constants[destOffset], pSrc, n * sizeof(uint32_t));
}

static VOID APIENTRY MaliD3D12SetGraphicsRoot32BitConstants(
    D3D12DDI_HCOMMANDLIST hList, UINT idx, UINT count, CONST void *pSrc, UINT destOffset)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    (void)idx;
    if (!cl || !pSrc || destOffset >= MALI_D3D12_MAX_ROOT_CONSTANTS) return;
    UINT n = (destOffset + count <= MALI_D3D12_MAX_ROOT_CONSTANTS) ? count : (MALI_D3D12_MAX_ROOT_CONSTANTS - destOffset);
    memcpy(&cl->gfx_root.constants[destOffset], pSrc, n * sizeof(uint32_t));
}

static VOID APIENTRY MaliD3D12SetComputeRootBufferView(
    D3D12DDI_HCOMMANDLIST hList, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl && idx < MALI_D3D12_MAX_ROOT_PARAMS) cl->cmp_root.root_va[idx] = va;
}

static VOID APIENTRY MaliD3D12SetGraphicsRootBufferView(
    D3D12DDI_HCOMMANDLIST hList, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl && idx < MALI_D3D12_MAX_ROOT_PARAMS) cl->gfx_root.root_va[idx] = va;
}

static VOID APIENTRY MaliD3D12IASetIndexBuffer(
    D3D12DDI_HCOMMANDLIST hList, CONST D3D12DDI_INDEX_BUFFER_VIEW *pDesc)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    if (pDesc) cl->ib_view = *pDesc;
    else memset(&cl->ib_view, 0, sizeof(cl->ib_view));
}

static VOID APIENTRY MaliD3D12IASetVertexBuffers(
    D3D12DDI_HCOMMANDLIST hList, UINT startSlot, UINT numViews,
    CONST D3D12DDI_VERTEX_BUFFER_VIEW *pViews)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    for (UINT i = 0; i < numViews && (startSlot + i) < MALI_D3D12_MAX_VBS; ++i) {
        if (pViews) cl->vb_views[startSlot + i] = pViews[i];
        else memset(&cl->vb_views[startSlot + i], 0, sizeof(cl->vb_views[0]));
    }
}

static VOID APIENTRY MaliD3D12SOSetTargets(
    D3D12DDI_HCOMMANDLIST hList, UINT startSlot, UINT numViews,
    CONST D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *pViews)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    for (UINT i = 0; i < numViews && (startSlot + i) < MALI_D3D12_MAX_SO_TARGETS; ++i) {
        if (pViews) cl->so_views[startSlot + i] = pViews[i];
        else memset(&cl->so_views[startSlot + i], 0, sizeof(cl->so_views[0]));
    }
}

static VOID APIENTRY MaliD3D12OMSetRenderTargets(
    D3D12DDI_HCOMMANDLIST hList, UINT numRTVs,
    CONST D3D12DDI_CPU_DESCRIPTOR_HANDLE *pRTVs, BOOL singleRange,
    CONST D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDSV)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    UINT n = numRTVs < MALI_D3D12_MAX_RTVS ? numRTVs : MALI_D3D12_MAX_RTVS;
    cl->num_rtvs = n;
    for (UINT i = 0; i < n; ++i) {
        if (!pRTVs) {
            cl->rtvs[i] = NULL;
        } else if (singleRange) {
            cl->rtvs[i] = (MaliD3D12DescriptorSlot *)((uintptr_t)pRTVs[0].ptr + (size_t)i * MALI_D3D12_DESCRIPTOR_BYTES);
        } else {
            cl->rtvs[i] = (MaliD3D12DescriptorSlot *)(uintptr_t)pRTVs[i].ptr;
        }
    }
    cl->dsv = (pDSV && pDSV->ptr) ? (MaliD3D12DescriptorSlot *)(uintptr_t)pDSV->ptr : NULL;
}

static VOID APIENTRY MaliD3D12SetMarker(D3D12DDI_HCOMMANDLIST hList, UINT64 marker)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (cl) cl->last_marker = marker;
}

static VOID APIENTRY MaliD3D12ClearRootArguments(D3D12DDI_HCOMMANDLIST hList)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    memset(&cl->gfx_root, 0, sizeof(cl->gfx_root));
    memset(&cl->cmp_root, 0, sizeof(cl->cmp_root));
}

VOID MaliD3D12FillCommandList3DTable(D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 *t)
{
    if (!t) return;
    memset(t, 0, sizeof(*t));

    t->pfnCloseCommandList                   = MaliD3D12CloseCommandList;
    t->pfnResetCommandList                   = MaliD3D12ResetCommandList;

    t->pfnDrawInstanced                      = MaliD3D12DrawInstanced;
    t->pfnDrawIndexedInstanced               = MaliD3D12DrawIndexedInstanced;
    t->pfnDispatch                           = MaliD3D12Dispatch;
    t->pfnClearUnorderedAccessViewUint       = MaliD3D12ClearUAVUint;
    t->pfnClearUnorderedAccessViewFloat      = MaliD3D12ClearUAVFloat;
    t->pfnClearRenderTargetView              = MaliD3D12ClearRTV;
    t->pfnClearDepthStencilView              = MaliD3D12ClearDSV;
    t->pfnDiscardResource                    = MaliD3D12DiscardResource;
    t->pfnCopyTextureRegion                  = MaliD3D12CopyTextureRegion;
    t->pfnResourceCopy                       = MaliD3D12ResourceCopy;
    t->pfnCopyTiles                          = MaliD3D12CopyTiles;
    t->pfnCopyBufferRegion                   = MaliD3D12CopyBufferRegion;
    t->pfnResourceResolveSubresource         = MaliD3D12ResolveSubresource;
    t->pfnExecuteBundle                      = MaliD3D12ExecuteBundle;
    t->pfnExecuteIndirect                    = MaliD3D12ExecuteIndirect;
    t->pfnResourceBarrier                    = MaliD3D12ResourceBarrier;
    t->pfnBlt                                = MaliD3D12CmdBlt;
    t->pfnPresent                            = MaliD3D12CmdPresent;
    t->pfnBeginQuery                         = MaliD3D12BeginQuery;
    t->pfnEndQuery                           = MaliD3D12EndQuery;
    t->pfnResolveQueryData                   = MaliD3D12ResolveQueryData;
    t->pfnSetPredication                     = MaliD3D12SetPredication;

    t->pfnIaSetTopology                      = MaliD3D12IASetTopology;
    t->pfnRsSetViewports                     = MaliD3D12RSSetViewports;
    t->pfnRsSetScissorRects                  = MaliD3D12RSSetScissorRects;
    t->pfnOmSetBlendFactor                   = MaliD3D12OMSetBlendFactor;
    t->pfnOmSetStencilRef                    = MaliD3D12OMSetStencilRef;
    t->pfnSetPipelineState                   = MaliD3D12SetPipelineState;

    t->pfnSetDescriptorHeaps                 = MaliD3D12SetDescriptorHeaps;
    t->pfnSetComputeRootSignature            = MaliD3D12SetComputeRootSignature;
    t->pfnSetGraphicsRootSignature           = MaliD3D12SetGraphicsRootSignature;
    t->pfnSetComputeRootDescriptorTable      = MaliD3D12SetComputeRootDescriptorTable;
    t->pfnSetGraphicsRootDescriptorTable     = MaliD3D12SetGraphicsRootDescriptorTable;
    t->pfnSetComputeRoot32BitConstant        = MaliD3D12SetComputeRoot32BitConstant;
    t->pfnSetGraphicsRoot32BitConstant       = MaliD3D12SetGraphicsRoot32BitConstant;
    t->pfnSetComputeRoot32BitConstants       = MaliD3D12SetComputeRoot32BitConstants;
    t->pfnSetGraphicsRoot32BitConstants      = MaliD3D12SetGraphicsRoot32BitConstants;
    t->pfnSetComputeRootConstantBufferView   = MaliD3D12SetComputeRootBufferView;
    t->pfnSetGraphicsRootConstantBufferView  = MaliD3D12SetGraphicsRootBufferView;
    t->pfnSetComputeRootShaderResourceView   = MaliD3D12SetComputeRootBufferView;
    t->pfnSetGraphicsRootShaderResourceView  = MaliD3D12SetGraphicsRootBufferView;
    t->pfnSetComputeRootUnorderedAccessView  = MaliD3D12SetComputeRootBufferView;
    t->pfnSetGraphicsRootUnorderedAccessView = MaliD3D12SetGraphicsRootBufferView;

    t->pfnIASetIndexBuffer                   = MaliD3D12IASetIndexBuffer;
    t->pfnIASetVertexBuffers                 = MaliD3D12IASetVertexBuffers;
    t->pfnSOSetTargets                       = MaliD3D12SOSetTargets;
    t->pfnOMSetRenderTargets                 = MaliD3D12OMSetRenderTargets;
    t->pfnSetMarker                          = MaliD3D12SetMarker;
    t->pfnClearRootArguments                 = MaliD3D12ClearRootArguments;
}
