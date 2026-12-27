/* SPDX-License-Identifier: MIT */
/*
 * d3d10_shader.c - VS/GS/PS shader bytecode reflection (mali_shader_ir) & stage bindings.
 */
#include "d3d10_modules.h"
#include <stdlib.h>
#include <string.h>

static void InitShader(MaliD3D10Device *dev, MaliD3D10Shader *sh, const UINT *pCode,
                       MaliShaderStage stage)
{
    memset(sh, 0, sizeof(*sh));
    if (!pCode)
        return;

    size_t bytes = 8u;
    if (pCode[0] == 0x43425844u /* 'DXBC' */) {
        const uint32_t dxbc_len = pCode[6];
        if (dxbc_len >= 32u && dxbc_len < (16u << 20))
            bytes = (size_t)dxbc_len;
    } else {
        const uint32_t dwords = pCode[1];
        if (dwords >= 2u && dwords < (1u << 20))
            bytes = (size_t)dwords * 4u;
    }
    MaliShaderParseBytecode(pCode, bytes, stage, &sh->info);

    sh->bytecode_copy = (uint8_t *)malloc(bytes);
    if (sh->bytecode_copy) {
        memcpy(sh->bytecode_copy, pCode, bytes);
        sh->bytecode_size = (uint32_t)bytes;
    }

    /* Two-tier L1 RAM + L2 Disk cached native Valhall v9 ISA compilation + SPD upload. */
    MaliValhallCompiledShader compiled;
    if (MaliShaderCacheCompileOrLookup(dev ? &dev->shader_cache : NULL,
                                       pCode, bytes, stage, &compiled)) {
        sh->valhall_insns = compiled.insn_count;
        if (dev && dev->bridge) {
            MaliValhallUploadCompiledShader(dev->bridge, &compiled, &sh->shader_bo,
                                            &sh->spd_va, &sh->code_va);
        }
    }
}

SIZE_T APIENTRY MaliD3D10CalcPrivateShaderSize(D3D10DDI_HDEVICE hDevice, const UINT *pCode,
                                               const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)
{
    (void)hDevice; (void)pCode; (void)pSignatures;
    return sizeof(MaliD3D10Shader);
}

VOID APIENTRY MaliD3D10CreateVs(D3D10DDI_HDEVICE hDevice, const UINT *pCode, D3D10DDI_HSHADER hShader,
                                D3D10DDI_HRTSHADER hRTShader, const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)
{
    (void)hRTShader; (void)pSignatures;
    InitShader(D3D10CastDevice(hDevice), (MaliD3D10Shader *)hShader.pDrvPrivate, pCode, MALI_SHADER_STAGE_VERTEX);
}

VOID APIENTRY MaliD3D10CreateGs(D3D10DDI_HDEVICE hDevice, const UINT *pCode, D3D10DDI_HSHADER hShader,
                                D3D10DDI_HRTSHADER hRTShader, const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)
{
    (void)hRTShader; (void)pSignatures;
    InitShader(D3D10CastDevice(hDevice), (MaliD3D10Shader *)hShader.pDrvPrivate, pCode, MALI_SHADER_STAGE_GEOMETRY);
}

VOID APIENTRY MaliD3D10CreatePs(D3D10DDI_HDEVICE hDevice, const UINT *pCode, D3D10DDI_HSHADER hShader,
                                D3D10DDI_HRTSHADER hRTShader, const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)
{
    (void)hRTShader; (void)pSignatures;
    InitShader(D3D10CastDevice(hDevice), (MaliD3D10Shader *)hShader.pDrvPrivate, pCode, MALI_SHADER_STAGE_PIXEL);
}

SIZE_T APIENTRY MaliD3D10CalcPrivateGsWithSoSize(D3D10DDI_HDEVICE hDevice,
                                                 const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pCreate,
                                                 const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)
{
    (void)hDevice; (void)pCreate; (void)pSignatures;
    return sizeof(MaliD3D10Shader);
}

VOID APIENTRY MaliD3D10CreateGsWithSo(D3D10DDI_HDEVICE hDevice,
                                      const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pCreate,
                                      D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
                                      const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)
{
    (void)hRTShader; (void)pSignatures;
    InitShader(D3D10CastDevice(hDevice), (MaliD3D10Shader *)hShader.pDrvPrivate,
               pCreate ? pCreate->pShaderCode : NULL, MALI_SHADER_STAGE_GEOMETRY);
}

VOID APIENTRY MaliD3D10DestroyShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader)
{
    MaliD3D10Device *dev = D3D10CastDevice(hDevice);
    MaliD3D10Shader *sh = (MaliD3D10Shader *)hShader.pDrvPrivate;
    if (!sh)
        return;
    if (dev && dev->bridge && sh->shader_bo.handle)
        MaliGpuBridgeFreeBo(dev->bridge, &sh->shader_bo);
    free(sh->bytecode_copy);
    memset(sh, 0, sizeof(*sh));
}

static void SetStageCbs(MaliD3D10StageBindings *b, UINT start, UINT count, const D3D10DDI_HRESOURCE *bufs)
{
    for (UINT i = 0; i < count && (start + i) < D3D10_MALI_MAX_CBS; ++i)
        b->cbs[start + i] = bufs ? (MaliD3D10Resource *)bufs[i].pDrvPrivate : NULL;
}

static void SetStageSrvs(MaliD3D10StageBindings *b, UINT start, UINT count, const D3D10DDI_HSHADERRESOURCEVIEW *views)
{
    for (UINT i = 0; i < count && (start + i) < D3D10_MALI_MAX_SRVS; ++i)
        b->srvs[start + i] = views ? (MaliD3D10Srv *)views[i].pDrvPrivate : NULL;
}

static void SetStageSamplers(MaliD3D10StageBindings *b, UINT start, UINT count, const D3D10DDI_HSAMPLER *samps)
{
    for (UINT i = 0; i < count && (start + i) < D3D10_MALI_MAX_SAMPLERS; ++i)
        b->samplers[start + i] = samps ? (MaliD3D10Sampler *)samps[i].pDrvPrivate : NULL;
}

VOID APIENTRY MaliD3D10VsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { D3D10CastDevice(h)->vs.shader = (MaliD3D10Shader *)s.pDrvPrivate; }
VOID APIENTRY MaliD3D10GsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { D3D10CastDevice(h)->gs.shader = (MaliD3D10Shader *)s.pDrvPrivate; }
VOID APIENTRY MaliD3D10PsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { D3D10CastDevice(h)->ps.shader = (MaliD3D10Shader *)s.pDrvPrivate; }

VOID APIENTRY MaliD3D10VsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p) { SetStageCbs(&D3D10CastDevice(h)->vs, s, n, p); }
VOID APIENTRY MaliD3D10GsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p) { SetStageCbs(&D3D10CastDevice(h)->gs, s, n, p); }
VOID APIENTRY MaliD3D10PsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p) { SetStageCbs(&D3D10CastDevice(h)->ps, s, n, p); }

VOID APIENTRY MaliD3D10VsSetSrvs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p) { SetStageSrvs(&D3D10CastDevice(h)->vs, s, n, p); }
VOID APIENTRY MaliD3D10GsSetSrvs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p) { SetStageSrvs(&D3D10CastDevice(h)->gs, s, n, p); }
VOID APIENTRY MaliD3D10PsSetSrvs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p) { SetStageSrvs(&D3D10CastDevice(h)->ps, s, n, p); }

VOID APIENTRY MaliD3D10VsSetSamplers(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSAMPLER *p) { SetStageSamplers(&D3D10CastDevice(h)->vs, s, n, p); }
VOID APIENTRY MaliD3D10GsSetSamplers(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSAMPLER *p) { SetStageSamplers(&D3D10CastDevice(h)->gs, s, n, p); }
VOID APIENTRY MaliD3D10PsSetSamplers(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSAMPLER *p) { SetStageSamplers(&D3D10CastDevice(h)->ps, s, n, p); }
