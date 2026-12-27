/* SPDX-License-Identifier: MIT */
/*
 * d3d11_shader.c - SM 5.0 VS/HS/DS/GS/PS/CS shader bytecode reflection, executable BO allocation,
 * dynamic shader linkage hooks, and D3D11.1 CB offset/count bindings.
 */
#include "d3d11_modules.h"
#include <stdlib.h>
#include <string.h>

static void InitShader11(MaliD3D11Device *dev, MaliD3D11Shader *sh, const UINT *pCode, MaliShaderStage stage)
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
    MaliD3D11Device *owner = (dev && dev->is_deferred && dev->parent_immediate) ? dev->parent_immediate : dev;
    MaliValhallCompiledShader compiled;
    if (MaliShaderCacheCompileOrLookup(owner ? &owner->shader_cache : NULL,
                                       pCode, bytes, stage, &compiled)) {
        sh->valhall_insns = compiled.insn_count;
        if (dev && dev->bridge) {
            MaliValhallUploadCompiledShader(dev->bridge, &compiled, &sh->shader_bo,
                                            &sh->spd_va, &sh->code_va);
        }
    }
}

SIZE_T APIENTRY MaliD3D11CalcPrivateShaderSize(D3D10DDI_HDEVICE h, const UINT *c, const D3D10DDIARG_STAGE_IO_SIGNATURES *s) { (void)h; (void)c; (void)s; return sizeof(MaliD3D11Shader); }
SIZE_T APIENTRY MaliD3D11_1CalcPrivateShaderSize(D3D10DDI_HDEVICE h, const UINT *c, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s) { (void)h; (void)c; (void)s; return sizeof(MaliD3D11Shader); }
SIZE_T APIENTRY MaliD3D11CalcPrivateTessShaderSize(D3D10DDI_HDEVICE h, const UINT *c, const D3D11DDIARG_TESSELLATION_IO_SIGNATURES *s) { (void)h; (void)c; (void)s; return sizeof(MaliD3D11Shader); }
SIZE_T APIENTRY MaliD3D11_1CalcPrivateTessShaderSize(D3D10DDI_HDEVICE h, const UINT *c, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *s) { (void)h; (void)c; (void)s; return sizeof(MaliD3D11Shader); }
SIZE_T APIENTRY MaliD3D11CalcPrivateGsWithSoSize(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *p, const D3D10DDIARG_STAGE_IO_SIGNATURES *s) { (void)h; (void)p; (void)s; return sizeof(MaliD3D11Shader); }
SIZE_T APIENTRY MaliD3D11_1CalcPrivateGsWithSoSize(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *p, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s) { (void)h; (void)p; (void)s; return sizeof(MaliD3D11Shader); }

VOID APIENTRY MaliD3D11CreateVs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D10DDIARG_STAGE_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_VERTEX); }
VOID APIENTRY MaliD3D11_1CreateVs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_VERTEX); }
VOID APIENTRY MaliD3D11CreateGs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D10DDIARG_STAGE_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_GEOMETRY); }
VOID APIENTRY MaliD3D11_1CreateGs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_GEOMETRY); }
VOID APIENTRY MaliD3D11CreatePs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D10DDIARG_STAGE_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_PIXEL); }
VOID APIENTRY MaliD3D11_1CreatePs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_PIXEL); }
VOID APIENTRY MaliD3D11CreateGsWithSo(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *p, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D10DDIARG_STAGE_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, p ? p->pShaderCode : NULL, MALI_SHADER_STAGE_GEOMETRY); }
VOID APIENTRY MaliD3D11_1CreateGsWithSo(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *p, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, p ? p->pShaderCode : NULL, MALI_SHADER_STAGE_GEOMETRY); }
VOID APIENTRY MaliD3D11CreateHs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D11DDIARG_TESSELLATION_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_HULL); }
VOID APIENTRY MaliD3D11_1CreateHs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_HULL); }
VOID APIENTRY MaliD3D11CreateDomainShader(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D11DDIARG_TESSELLATION_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_DOMAIN); }
VOID APIENTRY MaliD3D11_1CreateDs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *s) { (void)hrt; (void)s; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_DOMAIN); }
VOID APIENTRY MaliD3D11CreateCs(D3D10DDI_HDEVICE h, const UINT *c, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER hrt) { (void)hrt; InitShader11(D3D11CastDevice(h), (MaliD3D11Shader *)hs.pDrvPrivate, c, MALI_SHADER_STAGE_COMPUTE); }

VOID APIENTRY MaliD3D11DestroyShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs)
{
    MaliD3D11Device *dev = D3D11CastDevice(h);
    MaliD3D11Shader *sh = (MaliD3D11Shader *)hs.pDrvPrivate;
    if (!sh) return;
    if (dev && dev->bridge && sh->shader_bo.handle)
        MaliGpuBridgeFreeBo(dev->bridge, &sh->shader_bo);
    free(sh->bytecode_copy);
    memset(sh, 0, sizeof(*sh));
}

VOID APIENTRY MaliD3D11_1AssignDebugBinary(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs, UINT Size, const VOID *pBin)
{
    (void)h; (void)pBin;
    MaliD3D11Shader *sh = (MaliD3D11Shader *)hs.pDrvPrivate;
    if (sh) sh->debug_binary_size = Size;
}

static void SetCbs11(MaliD3D11StageBindings *b, UINT s, UINT n, const D3D10DDI_HRESOURCE *p, const UINT *first, const UINT *cnt)
{
    for (UINT i = 0; i < n && (s + i) < D3D11_MALI_MAX_CBS; ++i) {
        b->cbs[s + i] = p ? (MaliD3D11Resource *)p[i].pDrvPrivate : NULL;
        b->cb_first[s + i] = first ? first[i] : 0u;
        b->cb_num[s + i] = cnt ? cnt[i] : 4096u;
    }
}
static void SetSrvs11(MaliD3D11StageBindings *b, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p)
{
    for (UINT i = 0; i < n && (s + i) < D3D11_MALI_MAX_SRVS; ++i)
        b->srvs[s + i] = p ? (MaliD3D11Srv *)p[i].pDrvPrivate : NULL;
}
static void SetSamplers11(MaliD3D11StageBindings *b, UINT s, UINT n, const D3D10DDI_HSAMPLER *p)
{
    for (UINT i = 0; i < n && (s + i) < D3D11_MALI_MAX_SAMPLERS; ++i)
        b->samplers[s + i] = p ? (MaliD3D11Sampler *)p[i].pDrvPrivate : NULL;
}

VOID APIENTRY MaliD3D11VsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { D3D11CastDevice(h)->vs.shader = (MaliD3D11Shader *)s.pDrvPrivate; }
VOID APIENTRY MaliD3D11HsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { D3D11CastDevice(h)->hs.shader = (MaliD3D11Shader *)s.pDrvPrivate; }
VOID APIENTRY MaliD3D11DsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { D3D11CastDevice(h)->ds.shader = (MaliD3D11Shader *)s.pDrvPrivate; }
VOID APIENTRY MaliD3D11GsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { D3D11CastDevice(h)->gs.shader = (MaliD3D11Shader *)s.pDrvPrivate; }
VOID APIENTRY MaliD3D11PsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { D3D11CastDevice(h)->ps.shader = (MaliD3D11Shader *)s.pDrvPrivate; }
VOID APIENTRY MaliD3D11CsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { D3D11CastDevice(h)->cs.shader = (MaliD3D11Shader *)s.pDrvPrivate; }

VOID APIENTRY MaliD3D11VsSetShaderIfaces(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s, UINT n, const UINT *i, const D3D11DDIARG_POINTERDATA *p) { (void)n; (void)i; (void)p; MaliD3D11VsSetShader(h, s); }
VOID APIENTRY MaliD3D11HsSetShaderIfaces(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s, UINT n, const UINT *i, const D3D11DDIARG_POINTERDATA *p) { (void)n; (void)i; (void)p; MaliD3D11HsSetShader(h, s); }
VOID APIENTRY MaliD3D11DsSetShaderIfaces(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s, UINT n, const UINT *i, const D3D11DDIARG_POINTERDATA *p) { (void)n; (void)i; (void)p; MaliD3D11DsSetShader(h, s); }
VOID APIENTRY MaliD3D11GsSetShaderIfaces(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s, UINT n, const UINT *i, const D3D11DDIARG_POINTERDATA *p) { (void)n; (void)i; (void)p; MaliD3D11GsSetShader(h, s); }
VOID APIENTRY MaliD3D11PsSetShaderIfaces(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s, UINT n, const UINT *i, const D3D11DDIARG_POINTERDATA *p) { (void)n; (void)i; (void)p; MaliD3D11PsSetShader(h, s); }
VOID APIENTRY MaliD3D11CsSetShaderIfaces(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s, UINT n, const UINT *i, const D3D11DDIARG_POINTERDATA *p) { (void)n; (void)i; (void)p; MaliD3D11CsSetShader(h, s); }

VOID APIENTRY MaliD3D11VsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p) { SetCbs11(&D3D11CastDevice(h)->vs, s, n, p, NULL, NULL); }
VOID APIENTRY MaliD3D11HsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p) { SetCbs11(&D3D11CastDevice(h)->hs, s, n, p, NULL, NULL); }
VOID APIENTRY MaliD3D11DsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p) { SetCbs11(&D3D11CastDevice(h)->ds, s, n, p, NULL, NULL); }
VOID APIENTRY MaliD3D11GsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p) { SetCbs11(&D3D11CastDevice(h)->gs, s, n, p, NULL, NULL); }
VOID APIENTRY MaliD3D11PsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p) { SetCbs11(&D3D11CastDevice(h)->ps, s, n, p, NULL, NULL); }
VOID APIENTRY MaliD3D11CsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p) { SetCbs11(&D3D11CastDevice(h)->cs, s, n, p, NULL, NULL); }

VOID APIENTRY MaliD3D11_1VsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p, const UINT *f, const UINT *c) { SetCbs11(&D3D11CastDevice(h)->vs, s, n, p, f, c); }
VOID APIENTRY MaliD3D11_1HsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p, const UINT *f, const UINT *c) { SetCbs11(&D3D11CastDevice(h)->hs, s, n, p, f, c); }
VOID APIENTRY MaliD3D11_1DsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p, const UINT *f, const UINT *c) { SetCbs11(&D3D11CastDevice(h)->ds, s, n, p, f, c); }
VOID APIENTRY MaliD3D11_1GsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p, const UINT *f, const UINT *c) { SetCbs11(&D3D11CastDevice(h)->gs, s, n, p, f, c); }
VOID APIENTRY MaliD3D11_1PsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p, const UINT *f, const UINT *c) { SetCbs11(&D3D11CastDevice(h)->ps, s, n, p, f, c); }
VOID APIENTRY MaliD3D11_1CsSetCbs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HRESOURCE *p, const UINT *f, const UINT *c) { SetCbs11(&D3D11CastDevice(h)->cs, s, n, p, f, c); }

VOID APIENTRY MaliD3D11VsSetSrvs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p) { SetSrvs11(&D3D11CastDevice(h)->vs, s, n, p); }
VOID APIENTRY MaliD3D11HsSetSrvs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p) { SetSrvs11(&D3D11CastDevice(h)->hs, s, n, p); }
VOID APIENTRY MaliD3D11DsSetSrvs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p) { SetSrvs11(&D3D11CastDevice(h)->ds, s, n, p); }
VOID APIENTRY MaliD3D11GsSetSrvs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p) { SetSrvs11(&D3D11CastDevice(h)->gs, s, n, p); }
VOID APIENTRY MaliD3D11PsSetSrvs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p) { SetSrvs11(&D3D11CastDevice(h)->ps, s, n, p); }
VOID APIENTRY MaliD3D11CsSetSrvs(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *p) { SetSrvs11(&D3D11CastDevice(h)->cs, s, n, p); }

VOID APIENTRY MaliD3D11VsSetSamplers(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSAMPLER *p) { SetSamplers11(&D3D11CastDevice(h)->vs, s, n, p); }
VOID APIENTRY MaliD3D11HsSetSamplers(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSAMPLER *p) { SetSamplers11(&D3D11CastDevice(h)->hs, s, n, p); }
VOID APIENTRY MaliD3D11DsSetSamplers(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSAMPLER *p) { SetSamplers11(&D3D11CastDevice(h)->ds, s, n, p); }
VOID APIENTRY MaliD3D11GsSetSamplers(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSAMPLER *p) { SetSamplers11(&D3D11CastDevice(h)->gs, s, n, p); }
VOID APIENTRY MaliD3D11PsSetSamplers(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSAMPLER *p) { SetSamplers11(&D3D11CastDevice(h)->ps, s, n, p); }
VOID APIENTRY MaliD3D11CsSetSamplers(D3D10DDI_HDEVICE h, UINT s, UINT n, const D3D10DDI_HSAMPLER *p) { SetSamplers11(&D3D11CastDevice(h)->cs, s, n, p); }
