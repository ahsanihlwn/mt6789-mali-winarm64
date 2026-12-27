/* SPDX-License-Identifier: MIT */
/*
 * d3d9_device.c - Direct3D 9Ex Device lifecycle, render-state tracking, and
 * D3DDDI_DEVICEFUNCS table population.
 */
#include "d3d9_modules.h"
#include <stdlib.h>
#include <string.h>

static HRESULT APIENTRY MaliD3D9SetRenderState(HANDLE hDev, CONST D3DDDIARG_RENDERSTATE *pRs)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !pRs) return E_INVALIDARG;
    switch (pRs->State) {
    case D3DDDIRS_ZENABLE:          dev->depth_enable     = (pRs->Value != 0u); break;
    case D3DDDIRS_ZWRITEENABLE:     dev->depth_write      = (pRs->Value != 0u); break;
    case D3DDDIRS_ZFUNC:            dev->depth_func       = pRs->Value; break;
    case D3DDDIRS_CULLMODE:         dev->cull_mode        = pRs->Value; break;
    case D3DDDIRS_ALPHABLENDENABLE: dev->blend_enable     = (pRs->Value != 0u); break;
    case D3DDDIRS_SCISSORTESTENABLE:dev->scissor_enable   = (pRs->Value != 0u); break;
    case D3DDDIRS_COLORWRITEENABLE: dev->color_write_mask = (uint8_t)(pRs->Value & 0xFu); break;
    default: break;
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9ValidateDevice(HANDLE hDev, D3DDDIARG_VALIDATETEXTURESTAGESTATE *pVal)
{
    (void)hDev;
    if (pVal) pVal->NumPasses = 1u;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9SetTexture(HANDLE hDev, UINT stage, HANDLE hTex)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev) return E_INVALIDARG;
    if (stage < MALI_D3D9_MAX_TEXTURES)
        dev->textures[stage] = (MaliD3D9Resource *)hTex;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9SetTextureStageState(HANDLE hDev, CONST D3DDDIARG_TEXTURESTAGESTATE *p)
{ (void)hDev; (void)p; return S_OK; }

static HRESULT APIENTRY MaliD3D9SetRenderTarget(HANDLE hDev, CONST D3DDDIARG_SETRENDERTARGET *p)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !p) return E_INVALIDARG;
    if (p->RenderTargetIndex < MALI_D3D9_MAX_RTS)
        dev->rts[p->RenderTargetIndex] = (MaliD3D9Resource *)p->hRenderTarget;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9SetDepthStencil(HANDLE hDev, CONST D3DDDIARG_SETDEPTHSTENCIL *p)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !p) return E_INVALIDARG;
    dev->dsv = (MaliD3D9Resource *)p->hZBuffer;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9SetStreamSource(HANDLE hDev, CONST D3DDDIARG_SETSTREAMSOURCE *p)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !p) return E_INVALIDARG;
    if (p->Stream < MALI_D3D9_MAX_STREAMS) {
        dev->streams[p->Stream]        = (MaliD3D9Resource *)p->hVertexBuffer;
        dev->stream_offsets[p->Stream] = p->Offset;
        dev->stream_strides[p->Stream] = p->Stride;
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9SetIndices(HANDLE hDev, CONST D3DDDIARG_SETINDICES *p)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !p) return E_INVALIDARG;
    dev->index_buf    = (MaliD3D9Resource *)p->hIndexBuffer;
    dev->index_stride = p->Stride;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9SetViewport(HANDLE hDev, CONST D3DDDIARG_VIEWPORTINFO *p)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !p) return E_INVALIDARG;
    dev->viewport = *p;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9SetScissorRect(HANDLE hDev, CONST RECT *p)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !p) return E_INVALIDARG;
    dev->scissor = *p;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9SetVSConst(HANDLE hDev, CONST D3DDDIARG_SETVERTEXSHADERCONST *p, CONST VOID *pData)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !p || !pData) return E_INVALIDARG;
    if (p->Register < MALI_D3D9_MAX_CONSTS) {
        UINT n = p->Count;
        if (p->Register + n > MALI_D3D9_MAX_CONSTS) n = MALI_D3D9_MAX_CONSTS - p->Register;
        memcpy(&dev->vs_const_f[p->Register * 4u], pData, (size_t)n * 16u);
        if (dev->const_bo.cpu_va && p->Register + n <= 64u) {
            memcpy((uint8_t *)dev->const_bo.cpu_va + (size_t)p->Register * 16u, pData, (size_t)n * 16u);
            MaliGpuBridgeMarkDirty(dev->bridge, dev->const_bo.handle, (uint64_t)p->Register * 16ull, (uint64_t)n * 16ull);
        }
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9SetPSConst(HANDLE hDev, CONST D3DDDIARG_SETPIXELSHADERCONST *p, CONST FLOAT *pData)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !p || !pData) return E_INVALIDARG;
    if (p->Register < MALI_D3D9_MAX_CONSTS) {
        UINT n = p->Count;
        if (p->Register + n > MALI_D3D9_MAX_CONSTS) n = MALI_D3D9_MAX_CONSTS - p->Register;
        memcpy(&dev->ps_const_f[p->Register * 4u], pData, (size_t)n * 16u);
        if (dev->const_bo.cpu_va && p->Register + n <= 64u) {
            memcpy((uint8_t *)dev->const_bo.cpu_va + 1024u + (size_t)p->Register * 16u, pData, (size_t)n * 16u);
            MaliGpuBridgeMarkDirty(dev->bridge, dev->const_bo.handle, 1024ull + (uint64_t)p->Register * 16ull, (uint64_t)n * 16ull);
        }
    }
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9Flush(HANDLE hDev)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;
    if (!dev || !dev->bridge) return E_INVALIDARG;
    MaliGpuBridgeFlushBatch(dev->bridge);
    dev->flush_count++;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D9Flush1(HANDLE hDev, UINT flags)
{
    (void)flags;
    return MaliD3D9Flush(hDev);
}

static HRESULT APIENTRY MaliD3D9QueryResResidency(HANDLE hDev, CONST D3DDDIARG_QUERYRESOURCERESIDENCY *p)
{
    (void)hDev; (void)p;
    return S_OK;
}

VOID MaliD3D9FillDeviceFuncs(D3DDDI_DEVICEFUNCS *f)
{
    memset(f, 0, sizeof(*f));
    f->pfnSetRenderState         = MaliD3D9SetRenderState;
    f->pfnValidateDevice         = MaliD3D9ValidateDevice;
    f->pfnSetTextureStageState   = MaliD3D9SetTextureStageState;
    f->pfnSetTexture             = MaliD3D9SetTexture;
    f->pfnSetPixelShader         = MaliD3D9SetPixelShader;
    f->pfnSetPixelShaderConst    = MaliD3D9SetPSConst;
    f->pfnSetIndices             = MaliD3D9SetIndices;
    f->pfnDrawPrimitive          = MaliD3D9DrawPrimitive;
    f->pfnDrawIndexedPrimitive   = MaliD3D9DrawIndexedPrimitive;
    f->pfnBufBlt                 = MaliD3D9BufBlt;
    f->pfnTexBlt                 = MaliD3D9TexBlt;
    f->pfnClear                  = MaliD3D9Clear;
    f->pfnSetVertexShaderConst   = MaliD3D9SetVSConst;
    f->pfnSetViewport            = MaliD3D9SetViewport;
    f->pfnLock                   = MaliD3D9Lock;
    f->pfnUnlock                 = MaliD3D9Unlock;
    f->pfnCreateResource         = MaliD3D9CreateResource;
    f->pfnDestroyResource        = MaliD3D9DestroyResource;
    f->pfnPresent                = MaliD3D9Present;
    f->pfnFlush                  = MaliD3D9Flush;
    f->pfnCreateVertexShaderFunc = MaliD3D9CreateVertexShaderFunc;
    f->pfnDeleteVertexShaderFunc = MaliD3D9DeleteVertexShaderFunc;
    f->pfnSetVertexShaderFunc    = MaliD3D9SetVertexShaderFunc;
    f->pfnCreateVertexShaderDecl = MaliD3D9CreateVertexShaderDecl;
    f->pfnDeleteVertexShaderDecl = MaliD3D9DeleteVertexShaderDecl;
    f->pfnSetVertexShaderDecl    = MaliD3D9SetVertexShaderDecl;
    f->pfnSetScissorRect         = MaliD3D9SetScissorRect;
    f->pfnSetStreamSource        = MaliD3D9SetStreamSource;
    f->pfnBlt                    = MaliD3D9Blt;
    f->pfnColorFill              = MaliD3D9ColorFill;
    f->pfnDepthFill              = MaliD3D9DepthFill;
    f->pfnSetRenderTarget        = MaliD3D9SetRenderTarget;
    f->pfnSetDepthStencil        = MaliD3D9SetDepthStencil;
    f->pfnCreatePixelShader      = MaliD3D9CreatePixelShader;
    f->pfnDeletePixelShader      = MaliD3D9DeletePixelShader;
    f->pfnDestroyDevice          = MaliD3D9DestroyDevice;
    f->pfnQueryResourceResidency = MaliD3D9QueryResResidency;
    f->pfnFlush1                 = MaliD3D9Flush1;
    f->pfnPresent1               = MaliD3D9Present1;
}

HRESULT APIENTRY MaliD3D9CreateDevice(HANDLE hAdapter, D3DDDIARG_CREATEDEVICE *pCreate)
{
    MaliD3D9Adapter *ad = (MaliD3D9Adapter *)hAdapter;
    if (!ad || !pCreate || !pCreate->pDeviceFuncs)
        return E_INVALIDARG;

    MaliD3D9Device *dev = (MaliD3D9Device *)calloc(1u, sizeof(*dev));
    if (!dev) return E_OUTOFMEMORY;

    dev->adapter           = ad;
    dev->bridge            = ad->bridge;
    dev->rt_device         = pCreate->hDevice;
    dev->interface_version = pCreate->Interface;
    dev->runtime_version   = pCreate->Version;
    dev->color_write_mask  = 0xFu;
    dev->depth_func        = D3DCMP_LESSEQUAL;
    dev->cull_mode         = D3DCULL_CCW;
    if (pCreate->pCallbacks)
        dev->callbacks = *pCreate->pCallbacks;
    MaliWddmRuntimeInit(&dev->rt_ctx, dev->bridge, dev->rt_device, pCreate->pCallbacks, &ad->scanout);

    if (!MaliGpuBridgeAllocBo(dev->bridge, MALI_D3D9_CMD_BO_BYTES, MALI_BO_FLAG_CPU_VISIBLE, &dev->cmd_bo) ||
        !MaliGpuBridgeAllocBo(dev->bridge, 4096ull, MALI_BO_FLAG_CPU_VISIBLE, &dev->const_bo) ||
        !MaliV9BlitterInit(&dev->blitter, dev->bridge)) {
        MaliD3D9DestroyDevice((HANDLE)dev);
        return E_OUTOFMEMORY;
    }
    MaliShaderCacheInit(&dev->shader_cache, NULL);

    pCreate->hDevice = (HANDLE)dev;
    MaliD3D9FillDeviceFuncs(pCreate->pDeviceFuncs);
    return S_OK;
}

HRESULT APIENTRY MaliD3D9DestroyDevice(HANDLE hDevice)
{
    MaliD3D9Device *dev = (MaliD3D9Device *)hDevice;
    if (!dev) return S_OK;
    if (dev->bridge) {
        MaliWddmRuntimeDestroy(&dev->rt_ctx);
        MaliGpuBridgeFlushBatch(dev->bridge);
        MaliGpuBridgeDrain(dev->bridge, 3000u);
        MaliV9BlitterDestroy(&dev->blitter);
        if (dev->const_bo.handle) MaliGpuBridgeFreeBo(dev->bridge, &dev->const_bo);
        if (dev->cmd_bo.handle)   MaliGpuBridgeFreeBo(dev->bridge, &dev->cmd_bo);
    }
    MaliShaderCacheDestroy(&dev->shader_cache);
    free(dev);
    return S_OK;
}
