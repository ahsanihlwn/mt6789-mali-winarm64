/* SPDX-License-Identifier: MIT */
/*
 * d3d12_pipeline.c - D3D12 ElementLayout, Blend/DS/RS states, DXBC+DXIL
 * shader reflection, and Graphics/Compute Pipeline State Objects (PSOs).
 */
#include "d3d12_modules.h"
#include <stdlib.h>
#include <string.h>

/* --- Input Element Layout --- */

SIZE_T APIENTRY MaliD3D12CalcPrivateElementLayoutSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATEELEMENTLAYOUT *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12ElementLayout);
}

VOID APIENTRY MaliD3D12CreateElementLayout(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATEELEMENTLAYOUT *pDesc,
    D3D12DDI_HELEMENTLAYOUT hLayout)
{
    MaliD3D12ElementLayout *el = (MaliD3D12ElementLayout *)hLayout.pDrvPrivate;
    (void)hDevice;
    if (!el) return;
    memset(el, 0, sizeof(*el));
    if (pDesc && pDesc->NumElements > 0u && pDesc->pVertexElements) {
        el->elements = (D3D12DDIARG_INPUT_ELEMENT_DESC *)calloc(
            pDesc->NumElements, sizeof(D3D12DDIARG_INPUT_ELEMENT_DESC));
        if (el->elements) {
            memcpy(el->elements, pDesc->pVertexElements,
                   pDesc->NumElements * sizeof(D3D12DDIARG_INPUT_ELEMENT_DESC));
            el->num_elements = pDesc->NumElements;
        }
    }
}

VOID APIENTRY MaliD3D12DestroyElementLayout(D3D12DDI_HDEVICE hDevice, D3D12DDI_HELEMENTLAYOUT hLayout)
{
    MaliD3D12ElementLayout *el = (MaliD3D12ElementLayout *)hLayout.pDrvPrivate;
    (void)hDevice;
    if (!el) return;
    free(el->elements);
    memset(el, 0, sizeof(*el));
}

/* --- Blend / DepthStencil / Rasterizer States --- */

SIZE_T APIENTRY MaliD3D12CalcPrivateBlendStateSize(D3D12DDI_HDEVICE hDevice, CONST D3D12DDI_BLEND_DESC *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12BlendState);
}

VOID APIENTRY MaliD3D12CreateBlendState(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDI_BLEND_DESC *pDesc, D3D12DDI_HBLENDSTATE hBlend)
{
    MaliD3D12BlendState *bs = (MaliD3D12BlendState *)hBlend.pDrvPrivate;
    (void)hDevice;
    if (!bs) return;
    memset(bs, 0, sizeof(*bs));
    if (pDesc) bs->desc = *pDesc;
}

VOID APIENTRY MaliD3D12DestroyBlendState(D3D12DDI_HDEVICE hDevice, D3D12DDI_HBLENDSTATE hBlend)
{
    MaliD3D12BlendState *bs = (MaliD3D12BlendState *)hBlend.pDrvPrivate;
    (void)hDevice;
    if (bs) memset(bs, 0, sizeof(*bs));
}

SIZE_T APIENTRY MaliD3D12CalcPrivateDepthStencilStateSize(D3D12DDI_HDEVICE hDevice, CONST D3D12DDI_DEPTH_STENCIL_DESC *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12DepthStencilState);
}

VOID APIENTRY MaliD3D12CreateDepthStencilState(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDI_DEPTH_STENCIL_DESC *pDesc, D3D12DDI_HDEPTHSTENCILSTATE hDS)
{
    MaliD3D12DepthStencilState *ds = (MaliD3D12DepthStencilState *)hDS.pDrvPrivate;
    (void)hDevice;
    if (!ds) return;
    memset(ds, 0, sizeof(*ds));
    if (pDesc) ds->desc = *pDesc;
}

VOID APIENTRY MaliD3D12DestroyDepthStencilState(D3D12DDI_HDEVICE hDevice, D3D12DDI_HDEPTHSTENCILSTATE hDS)
{
    MaliD3D12DepthStencilState *ds = (MaliD3D12DepthStencilState *)hDS.pDrvPrivate;
    (void)hDevice;
    if (ds) memset(ds, 0, sizeof(*ds));
}

SIZE_T APIENTRY MaliD3D12CalcPrivateRasterizerStateSize(D3D12DDI_HDEVICE hDevice, CONST D3D12DDI_RASTERIZER_DESC *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12RasterizerState);
}

VOID APIENTRY MaliD3D12CreateRasterizerState(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDI_RASTERIZER_DESC *pDesc, D3D12DDI_HRASTERIZERSTATE hRS)
{
    MaliD3D12RasterizerState *rs = (MaliD3D12RasterizerState *)hRS.pDrvPrivate;
    (void)hDevice;
    if (!rs) return;
    memset(rs, 0, sizeof(*rs));
    if (pDesc) rs->desc = *pDesc;
}

VOID APIENTRY MaliD3D12DestroyRasterizerState(D3D12DDI_HDEVICE hDevice, D3D12DDI_HRASTERIZERSTATE hRS)
{
    MaliD3D12RasterizerState *rs = (MaliD3D12RasterizerState *)hRS.pDrvPrivate;
    (void)hDevice;
    if (rs) memset(rs, 0, sizeof(*rs));
}

/* --- Shaders (DXBC SM 4/5/5.1 & DXIL SM 6.x) --- */

static void InitShaderObject(
    MaliD3D12Device *dev, MaliD3D12Shader *sh, MaliShaderStage stage, CONST UINT *pCode,
    D3D12DDI_HROOTSIGNATURE hRoot, D3D12DDI_CREATE_SHADER_FLAGS flags)
{
    if (!sh) return;
    memset(sh, 0, sizeof(*sh));
    sh->dev      = dev;
    sh->stage    = stage;
    sh->root_sig = (MaliD3D12RootSignature *)hRoot.pDrvPrivate;
    sh->flags    = flags;
    size_t byte_len = 0u;
    if (pCode) {
        /* DXBC container magic ('DXBC') stores total byte length at dword[6];
           raw tokenized DDI shader stores total dword count at dword[1]. */
        if (pCode[0] == 0x43425844u) {
            byte_len = (size_t)pCode[6];
        } else if (pCode[1] >= 2u && pCode[1] < (16u * 1024u * 1024u)) {
            byte_len = (size_t)pCode[1] * sizeof(UINT);
        }
        if (byte_len > 0u)
            MaliShaderParseBytecode(pCode, byte_len, stage, &sh->info);
    }

    /* Two-tier L1 RAM + L2 Disk cached Valhall v9 ISA compile + executable SPD upload. */
    MaliValhallCompiledShader compiled;
    if (MaliShaderCacheCompileOrLookup(dev ? &dev->shader_cache : NULL,
                                       pCode, byte_len, stage, &compiled)) {
        sh->valhall_insns = compiled.insn_count;
        if (dev && dev->bridge) {
            MaliValhallUploadCompiledShader(dev->bridge, &compiled, &sh->shader_bo,
                                            &sh->spd_va, &sh->code_va);
        }
    }
}

SIZE_T APIENTRY MaliD3D12CalcPrivateShaderSize(
    D3D12DDI_HDEVICE hDevice, CONST UINT *pCode, D3D12DDI_HROOTSIGNATURE hRoot,
    CONST D3D12DDIARG_STAGE_IO_SIGNATURES *pSigs)
{
    (void)hDevice; (void)pCode; (void)hRoot; (void)pSigs;
    return sizeof(MaliD3D12Shader);
}

VOID APIENTRY MaliD3D12CreateVertexShader(
    D3D12DDI_HDEVICE hDevice, CONST UINT *pCode, D3D12DDI_HROOTSIGNATURE hRoot,
    D3D12DDI_HSHADER hShader, CONST D3D12DDIARG_STAGE_IO_SIGNATURES *pSigs,
    D3D12DDI_CREATE_SHADER_FLAGS flags)
{
    (void)pSigs;
    InitShaderObject((MaliD3D12Device *)hDevice.pDrvPrivate, (MaliD3D12Shader *)hShader.pDrvPrivate, MALI_SHADER_STAGE_VERTEX, pCode, hRoot, flags);
}

VOID APIENTRY MaliD3D12CreatePixelShader(
    D3D12DDI_HDEVICE hDevice, CONST UINT *pCode, D3D12DDI_HROOTSIGNATURE hRoot,
    D3D12DDI_HSHADER hShader, CONST D3D12DDIARG_STAGE_IO_SIGNATURES *pSigs,
    D3D12DDI_CREATE_SHADER_FLAGS flags)
{
    (void)pSigs;
    InitShaderObject((MaliD3D12Device *)hDevice.pDrvPrivate, (MaliD3D12Shader *)hShader.pDrvPrivate, MALI_SHADER_STAGE_PIXEL, pCode, hRoot, flags);
}

VOID APIENTRY MaliD3D12CreateGeometryShader(
    D3D12DDI_HDEVICE hDevice, CONST UINT *pCode, D3D12DDI_HROOTSIGNATURE hRoot,
    D3D12DDI_HSHADER hShader, CONST D3D12DDIARG_STAGE_IO_SIGNATURES *pSigs,
    D3D12DDI_CREATE_SHADER_FLAGS flags)
{
    (void)pSigs;
    InitShaderObject((MaliD3D12Device *)hDevice.pDrvPrivate, (MaliD3D12Shader *)hShader.pDrvPrivate, MALI_SHADER_STAGE_GEOMETRY, pCode, hRoot, flags);
}

VOID APIENTRY MaliD3D12CreateComputeShader(
    D3D12DDI_HDEVICE hDevice, CONST UINT *pCode, D3D12DDI_HROOTSIGNATURE hRoot,
    D3D12DDI_HSHADER hShader, D3D12DDI_CREATE_SHADER_FLAGS flags)
{
    InitShaderObject((MaliD3D12Device *)hDevice.pDrvPrivate, (MaliD3D12Shader *)hShader.pDrvPrivate, MALI_SHADER_STAGE_COMPUTE, pCode, hRoot, flags);
}

SIZE_T APIENTRY MaliD3D12CalcPrivateGSWithSOSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT *pDesc,
    CONST D3D12DDIARG_STAGE_IO_SIGNATURES *pSigs)
{
    (void)hDevice; (void)pDesc; (void)pSigs;
    return sizeof(MaliD3D12Shader);
}

VOID APIENTRY MaliD3D12CreateGSWithSO(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT *pDesc,
    D3D12DDI_HSHADER hShader, CONST D3D12DDIARG_STAGE_IO_SIGNATURES *pSigs,
    D3D12DDI_CREATE_SHADER_FLAGS flags)
{
    MaliD3D12Shader *sh = (MaliD3D12Shader *)hShader.pDrvPrivate;
    (void)pSigs;
    if (!sh || !pDesc) return;
    InitShaderObject((MaliD3D12Device *)hDevice.pDrvPrivate, sh, MALI_SHADER_STAGE_GEOMETRY, pDesc->pShaderCode, pDesc->hRootSignature, flags);
    sh->so_num_entries       = pDesc->NumEntries;
    sh->so_rasterized_stream = pDesc->RasterizedStream;
}

SIZE_T APIENTRY MaliD3D12CalcPrivateTessShaderSize(
    D3D12DDI_HDEVICE hDevice, CONST UINT *pCode, D3D12DDI_HROOTSIGNATURE hRoot,
    CONST D3D12DDIARG_TESSELLATION_IO_SIGNATURES *pSigs)
{
    (void)hDevice; (void)pCode; (void)hRoot; (void)pSigs;
    return sizeof(MaliD3D12Shader);
}

VOID APIENTRY MaliD3D12CreateHullShader(
    D3D12DDI_HDEVICE hDevice, CONST UINT *pCode, D3D12DDI_HROOTSIGNATURE hRoot,
    D3D12DDI_HSHADER hShader, CONST D3D12DDIARG_TESSELLATION_IO_SIGNATURES *pSigs,
    D3D12DDI_CREATE_SHADER_FLAGS flags)
{
    (void)pSigs;
    InitShaderObject((MaliD3D12Device *)hDevice.pDrvPrivate, (MaliD3D12Shader *)hShader.pDrvPrivate, MALI_SHADER_STAGE_HULL, pCode, hRoot, flags);
}

VOID APIENTRY MaliD3D12CreateDomainShader(
    D3D12DDI_HDEVICE hDevice, CONST UINT *pCode, D3D12DDI_HROOTSIGNATURE hRoot,
    D3D12DDI_HSHADER hShader, CONST D3D12DDIARG_TESSELLATION_IO_SIGNATURES *pSigs,
    D3D12DDI_CREATE_SHADER_FLAGS flags)
{
    (void)pSigs;
    InitShaderObject((MaliD3D12Device *)hDevice.pDrvPrivate, (MaliD3D12Shader *)hShader.pDrvPrivate, MALI_SHADER_STAGE_DOMAIN, pCode, hRoot, flags);
}

VOID APIENTRY MaliD3D12DestroyShader(D3D12DDI_HDEVICE hDevice, D3D12DDI_HSHADER hShader)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12Shader *sh = (MaliD3D12Shader *)hShader.pDrvPrivate;
    if (!sh) return;
    if (!dev) dev = sh->dev;
    if (dev && dev->bridge && sh->shader_bo.handle)
        MaliGpuBridgeFreeBo(dev->bridge, &sh->shader_bo);
    memset(sh, 0, sizeof(*sh));
}

/* --- Pipeline State Objects (Graphics + Compute) --- */

SIZE_T APIENTRY MaliD3D12CalcPrivatePipelineStateSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_PIPELINE_STATE_0001 *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12PipelineState);
}

HRESULT APIENTRY MaliD3D12CreatePipelineState(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_PIPELINE_STATE_0001 *pDesc)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    if (!dev || !pDesc || !pDesc->hDrvPipelineState.pDrvPrivate)
        return E_INVALIDARG;

    MaliD3D12PipelineState *pso = (MaliD3D12PipelineState *)pDesc->hDrvPipelineState.pDrvPrivate;
    memset(pso, 0, sizeof(*pso));
    pso->dev           = dev;
    pso->cs            = (MaliD3D12Shader *)pDesc->hComputeShader.pDrvPrivate;
    pso->vs            = (MaliD3D12Shader *)pDesc->hVertexShader.pDrvPrivate;
    pso->ps            = (MaliD3D12Shader *)pDesc->hPixelShader.pDrvPrivate;
    pso->ds            = (MaliD3D12Shader *)pDesc->hDomainShader.pDrvPrivate;
    pso->hs            = (MaliD3D12Shader *)pDesc->hHullShader.pDrvPrivate;
    pso->gs            = (MaliD3D12Shader *)pDesc->hGeometryShader.pDrvPrivate;
    pso->root_sig      = (MaliD3D12RootSignature *)pDesc->hRootSignature.pDrvPrivate;
    pso->blend         = (MaliD3D12BlendState *)pDesc->hBlendState.pDrvPrivate;
    pso->rasterizer    = (MaliD3D12RasterizerState *)pDesc->hRasterizerState.pDrvPrivate;
    pso->depth_stencil = (MaliD3D12DepthStencilState *)pDesc->hDepthStencilState.pDrvPrivate;
    pso->layout        = (MaliD3D12ElementLayout *)pDesc->hElementLayout.pDrvPrivate;
    pso->is_compute    = (pso->cs != NULL);
    pso->sample_mask   = pDesc->SampleMask;
    pso->ib_strip_cut  = pDesc->IBStripCutValue;
    pso->topology_type = pDesc->PrimitiveTopologyType;
    pso->num_render_targets = pDesc->NumRenderTargets < MALI_D3D12_MAX_RTVS
                            ? pDesc->NumRenderTargets : MALI_D3D12_MAX_RTVS;
    for (UINT i = 0; i < pso->num_render_targets; ++i)
        pso->rtv_formats[i] = pDesc->RTVFormats[i];
    pso->dsv_format  = pDesc->DSVFormat;
    pso->sample_desc = pDesc->SampleDesc;
    pso->node_mask   = pDesc->NodeMask;

    /* Compute composite PSO cache hash from bound shader hashes. */
    uint64_t hashes[6] = {
        pso->cs ? pso->cs->info.bytecode_hash : 0ull,
        pso->vs ? pso->vs->info.bytecode_hash : 0ull,
        pso->ps ? pso->ps->info.bytecode_hash : 0ull,
        pso->gs ? pso->gs->info.bytecode_hash : 0ull,
        pso->hs ? pso->hs->info.bytecode_hash : 0ull,
        pso->ds ? pso->ds->info.bytecode_hash : 0ull
    };
    pso->pso_hash = MaliShaderHashBytes(hashes, sizeof(hashes));
    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyPipelineState(D3D12DDI_HDEVICE hDevice, D3D12DDI_HPIPELINESTATE hPSO)
{
    MaliD3D12PipelineState *pso = (MaliD3D12PipelineState *)hPSO.pDrvPrivate;
    (void)hDevice;
    if (pso) memset(pso, 0, sizeof(*pso));
}
