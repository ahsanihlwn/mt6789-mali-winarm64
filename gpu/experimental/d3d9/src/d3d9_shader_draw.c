/* SPDX-License-Identifier: MIT */
/*
 * d3d9_shader_draw.c - Direct3D 9Ex SM 2.0/3.0 shader compilation (cached via
 * Two-Tier MaliShaderCache) and Valhall v9 2304B IDVS Draw Bundle submission.
 */
#include "d3d9_modules.h"
#include <stdlib.h>
#include <string.h>

static uint32_t PrimCountToVertices(D3DPRIMITIVETYPE pt, uint32_t prim_count, uint32_t *out_d3d_topo)
{
    switch (pt) {
    case D3DPT_POINTLIST:     *out_d3d_topo = 1u; return prim_count;
    case D3DPT_LINELIST:      *out_d3d_topo = 2u; return prim_count * 2u;
    case D3DPT_LINESTRIP:     *out_d3d_topo = 3u; return prim_count + 1u;
    case D3DPT_TRIANGLELIST:  *out_d3d_topo = 4u; return prim_count * 3u;
    case D3DPT_TRIANGLESTRIP: *out_d3d_topo = 5u; return prim_count + 2u;
    case D3DPT_TRIANGLEFAN:   *out_d3d_topo = 5u; return prim_count + 2u;
    default:                  *out_d3d_topo = 4u; return prim_count * 3u;
    }
}

static MaliD3D9Shader *CreateShaderCommon(MaliD3D9Device *dev, MaliShaderStage stage,
                                          const void *code, uint32_t code_bytes)
{
    if (!dev || !dev->bridge) return NULL;
    MaliD3D9Shader *sh = (MaliD3D9Shader *)calloc(1u, sizeof(*sh));
    if (!sh) return NULL;
    sh->dev        = dev;
    sh->stage      = stage;
    sh->code_bytes = code_bytes;

    MaliValhallCompiledShader compiled;
    if (MaliShaderCacheCompileOrLookup(&dev->shader_cache, code, code_bytes, stage, &compiled)) {
        if (MaliValhallUploadCompiledShader(dev->bridge, &compiled, &sh->shader_bo, &sh->spd_va, &sh->code_va))
            sh->valhall_insns = compiled.insn_count;
    }
    return sh;
}

HRESULT APIENTRY MaliD3D9CreateVertexShaderFunc(HANDLE hDevice, D3DDDIARG_CREATEVERTEXSHADERFUNC *pArg, CONST UINT *pCode)
{
    if (!pArg) return E_INVALIDARG;
    MaliD3D9Shader *sh = CreateShaderCommon((MaliD3D9Device *)hDevice, MALI_SHADER_STAGE_VERTEX, pCode, pArg->Size);
    if (!sh) return E_OUTOFMEMORY;
    pArg->ShaderHandle = (HANDLE)sh;
    return S_OK;
}

HRESULT APIENTRY MaliD3D9DeleteVertexShaderFunc(HANDLE hDevice, HANDLE hShader)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    MaliD3D9Shader *sh = (MaliD3D9Shader *)hShader;
    if (!sh) return S_OK;
    if (dev && dev->vs == sh) dev->vs = NULL;
    if (dev && dev->bridge && sh->shader_bo.handle)
        MaliGpuBridgeFreeBo(dev->bridge, &sh->shader_bo);
    free(sh);
    return S_OK;
}

HRESULT APIENTRY MaliD3D9SetVertexShaderFunc(HANDLE hDevice, HANDLE hShader)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev) return E_INVALIDARG;
    dev->vs = (MaliD3D9Shader *)hShader;
    return S_OK;
}

HRESULT APIENTRY MaliD3D9CreateVertexShaderDecl(HANDLE hDevice, D3DDDIARG_CREATEVERTEXSHADERDECL *pArg, CONST D3DDDIVERTEXELEMENT *pElems)
{
    (void)hDevice;
    if (!pArg) return E_INVALIDARG;
    MaliD3D9VertexDecl *d = (MaliD3D9VertexDecl *)calloc(1u, sizeof(*d));
    if (!d) return E_OUTOFMEMORY;
    d->num_elements = pArg->NumVertexElements < 32u ? pArg->NumVertexElements : 32u;
    if (pElems && d->num_elements > 0u)
        memcpy(d->elements, pElems, (size_t)d->num_elements * sizeof(D3DDDIVERTEXELEMENT));
    pArg->ShaderHandle = (HANDLE)d;
    return S_OK;
}

HRESULT APIENTRY MaliD3D9DeleteVertexShaderDecl(HANDLE hDevice, HANDLE hDecl)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    MaliD3D9VertexDecl *d = (MaliD3D9VertexDecl *)hDecl;
    if (!d) return S_OK;
    if (dev && dev->vdecl == d) dev->vdecl = NULL;
    free(d);
    return S_OK;
}

HRESULT APIENTRY MaliD3D9SetVertexShaderDecl(HANDLE hDevice, HANDLE hDecl)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev) return E_INVALIDARG;
    dev->vdecl = (MaliD3D9VertexDecl *)hDecl;
    return S_OK;
}

HRESULT APIENTRY MaliD3D9CreatePixelShader(HANDLE hDevice, D3DDDIARG_CREATEPIXELSHADER *pArg, CONST UINT *pCode)
{
    if (!pArg) return E_INVALIDARG;
    MaliD3D9Shader *sh = CreateShaderCommon((MaliD3D9Device *)hDevice, MALI_SHADER_STAGE_PIXEL, pCode, pArg->CodeSize);
    if (!sh) return E_OUTOFMEMORY;
    pArg->ShaderHandle = (HANDLE)sh;
    return S_OK;
}

HRESULT APIENTRY MaliD3D9DeletePixelShader(HANDLE hDevice, HANDLE hShader)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    MaliD3D9Shader *sh = (MaliD3D9Shader *)hShader;
    if (!sh) return S_OK;
    if (dev && dev->ps == sh) dev->ps = NULL;
    if (dev && dev->bridge && sh->shader_bo.handle)
        MaliGpuBridgeFreeBo(dev->bridge, &sh->shader_bo);
    free(sh);
    return S_OK;
}

HRESULT APIENTRY MaliD3D9SetPixelShader(HANDLE hDevice, HANDLE hShader)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev) return E_INVALIDARG;
    dev->ps = (MaliD3D9Shader *)hShader;
    return S_OK;
}

static HRESULT SubmitD3D9Draw(MaliD3D9Device *dev, D3DPRIMITIVETYPE pt, uint32_t prim_count,
                              bool is_indexed, uint32_t start_idx, int32_t base_vtx)
{
    if (!dev || !dev->bridge || !dev->cmd_bo.cpu_va || !prim_count) return S_OK;
    if (dev->cmd_cursor + MALI_V9_DRAW_BUNDLE_BYTES > dev->cmd_bo.size) {
        MaliGpuBridgeDrain(dev->bridge, 3000u);
        dev->cmd_cursor = 0u;
    }

    uint8_t *slice_cpu = (uint8_t *)dev->cmd_bo.cpu_va + dev->cmd_cursor;
    const uint64_t slice_va = dev->cmd_bo.gpu_va + dev->cmd_cursor;
    dev->cmd_cursor += MALI_V9_DRAW_BUNDLE_BYTES;

    uint32_t d3d_topo = 4u;
    const uint32_t vcount = PrimCountToVertices(pt, prim_count, &d3d_topo);

    MaliV9DrawBundleArgs b = {0};
    b.vertex_count        = vcount;
    b.instance_count      = 1u;
    b.d3d_topology        = d3d_topo;
    b.base_vertex_offset  = base_vtx;
    b.rt_width            = 64u;
    b.rt_height           = 64u;
    b.rt_dxgi_format      = 87u;
    b.color_write_mask    = dev->color_write_mask ? dev->color_write_mask : 0xFu;
    b.blend_enable        = dev->blend_enable;
    b.depth_enable        = dev->depth_enable;
    b.depth_write_enable  = dev->depth_write;
    b.d3d_depth_func      = dev->depth_func;
    b.cull_front          = (dev->cull_mode == D3DCULL_CW);
    b.cull_back           = (dev->cull_mode == D3DCULL_CCW);
    b.tiler_heap_bo_va    = dev->blitter.tiler_heap_va;
    b.tiler_heap_bo_bytes = dev->blitter.tiler_heap_bytes;
    b.polygon_list_bo_va  = dev->blitter.polygon_list_va;
    b.fau_va              = dev->const_bo.gpu_va;

    uint8_t active_rts = 0u;
    if (dev->rts[0]) {
        MaliD3D9Resource *rt0 = dev->rts[0];
        b.rt_width       = (uint16_t)(rt0->width ? rt0->width : 64u);
        b.rt_height      = (uint16_t)(rt0->height ? rt0->height : 64u);
        b.rt_dxgi_format = rt0->dxgi_format;
        b.rt_row_stride  = rt0->row_pitch;
        b.rt_base_va     = rt0->bo.gpu_va;
        active_rts = 1u;
        for (uint8_t i = 1u; i < MALI_D3D9_MAX_RTS; ++i) {
            if (dev->rts[i]) {
                b.extra_rt_base_va[i - 1u]     = dev->rts[i]->bo.gpu_va;
                b.extra_rt_dxgi_format[i - 1u] = dev->rts[i]->dxgi_format;
                b.extra_rt_row_stride[i - 1u]  = dev->rts[i]->row_pitch;
                active_rts = (uint8_t)(i + 1u);
            }
        }
    }
    b.rt_count = active_rts ? active_rts : 1u;

    if (dev->dsv && dev->dsv->bo.gpu_va) {
        b.zs_base_va     = dev->dsv->bo.gpu_va;
        b.zs_row_stride  = dev->dsv->row_pitch;
        b.zs_dxgi_format = dev->dsv->dxgi_format;
    }
    if (is_indexed && dev->index_buf && dev->index_buf->bo.gpu_va) {
        const uint32_t eb = (dev->index_stride == 4u) ? 4u : 2u;
        b.index_type = (eb == 4u) ? 3u : 2u;
        b.indices_va = dev->index_buf->bo.gpu_va + (uint64_t)start_idx * eb;
    }
    if (dev->streams[0] && dev->streams[0]->bo.gpu_va) {
        b.vb0_va         = dev->streams[0]->bo.gpu_va + dev->stream_offsets[0];
        b.vb0_stride     = dev->stream_strides[0];
        b.vb0_size_bytes = (uint32_t)dev->streams[0]->bo.size;
    }
    if (dev->textures[0] && dev->textures[0]->bo.gpu_va) {
        b.srv0_base_va     = dev->textures[0]->bo.gpu_va;
        b.srv0_width       = (uint16_t)dev->textures[0]->width;
        b.srv0_height      = (uint16_t)dev->textures[0]->height;
        b.srv0_row_stride  = dev->textures[0]->row_pitch;
        b.srv0_dxgi_format = dev->textures[0]->dxgi_format;
    }
    if (dev->scissor_enable && dev->scissor.right > dev->scissor.left && dev->scissor.bottom > dev->scissor.top) {
        b.use_scissor   = true;
        b.scissor_min_x = (uint16_t)(dev->scissor.left > 0 ? dev->scissor.left : 0);
        b.scissor_min_y = (uint16_t)(dev->scissor.top > 0 ? dev->scissor.top : 0);
        b.scissor_max_x = (uint16_t)(dev->scissor.right - 1);
        b.scissor_max_y = (uint16_t)(dev->scissor.bottom - 1);
    }
    if (dev->vs) b.vs_spd_va = dev->vs->spd_va;
    if (dev->ps) b.ps_spd_va = dev->ps->spd_va;

    uint64_t tiler_va = 0ull, frag_va = 0ull;
    if (!MaliV9BuildDrawBundle(slice_cpu, slice_va, &b, &tiler_va, &frag_va))
        return E_FAIL;

    MaliGpuBridgeMarkDirty(dev->bridge, dev->cmd_bo.handle, slice_va - dev->cmd_bo.gpu_va, MALI_V9_DRAW_BUNDLE_BYTES);

    uint32_t handles[16];
    uint32_t hcount = 0u;
    handles[hcount++] = dev->cmd_bo.handle;
    if (dev->blitter.tiler_bo.handle) handles[hcount++] = dev->blitter.tiler_bo.handle;
    if (dev->const_bo.handle)         handles[hcount++] = dev->const_bo.handle;
    for (uint8_t i = 0u; i < MALI_D3D9_MAX_RTS; ++i) {
        if (dev->rts[i] && dev->rts[i]->bo.handle) handles[hcount++] = dev->rts[i]->bo.handle;
    }
    if (dev->dsv && dev->dsv->bo.handle) handles[hcount++] = dev->dsv->bo.handle;
    if (dev->streams[0] && dev->streams[0]->bo.handle) handles[hcount++] = dev->streams[0]->bo.handle;
    if (is_indexed && dev->index_buf && dev->index_buf->bo.handle) handles[hcount++] = dev->index_buf->bo.handle;
    if (dev->textures[0] && dev->textures[0]->bo.handle) handles[hcount++] = dev->textures[0]->bo.handle;
    if (dev->vs && dev->vs->shader_bo.handle) handles[hcount++] = dev->vs->shader_bo.handle;
    if (dev->ps && dev->ps->shader_bo.handle) handles[hcount++] = dev->ps->shader_bo.handle;

    if (MaliGpuBridgeSubmitRenderPair(dev->bridge, tiler_va, frag_va, handles, hcount, &dev->last_fence)) {
        dev->draw_count++;
        if (dev->rts[0]) dev->rts[0]->last_fence = dev->last_fence;
    }
    return S_OK;
}

HRESULT APIENTRY MaliD3D9DrawPrimitive(HANDLE hDevice, CONST D3DDDIARG_DRAWPRIMITIVE *pDraw, CONST UINT *pFlagBuffer)
{
    (void)pFlagBuffer;
    if (!pDraw) return E_INVALIDARG;
    return SubmitD3D9Draw((MaliD3D9Device *)hDevice, pDraw->PrimitiveType, pDraw->PrimitiveCount,
                          false, 0u, (int32_t)pDraw->VStart);
}

HRESULT APIENTRY MaliD3D9DrawIndexedPrimitive(HANDLE hDevice, CONST D3DDDIARG_DRAWINDEXEDPRIMITIVE *pDraw)
{
    if (!pDraw) return E_INVALIDARG;
    return SubmitD3D9Draw((MaliD3D9Device *)hDevice, pDraw->PrimitiveType, pDraw->PrimitiveCount,
                          true, pDraw->StartIndex, pDraw->BaseVertexIndex);
}
