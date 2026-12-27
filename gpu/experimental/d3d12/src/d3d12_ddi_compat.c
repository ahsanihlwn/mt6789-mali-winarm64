/* SPDX-License-Identifier: MIT */
/*
 * d3d12_ddi_compat.c - Multi-version D3D12 UMD DDI compatibility layer supporting
 * D3D12DDI_SUPPORTED_0022 (WDDM 2.3/RS3) and D3D12DDI_SUPPORTED_0050 (WDDM 2.6/19H1+)
 * alongside the 0003 baseline for Windows 11 Build 26100 d3d12core.dll negotiation.
 */
#include "d3d12_modules.h"
#include <stdlib.h>
#include <string.h>

typedef struct MaliD3D12PipelineLibrary {
    uint32_t magic;
    uint32_t count;
} MaliD3D12PipelineLibrary;

typedef struct MaliD3D12CommandPool {
    MaliD3D12Device            *dev;
    D3D12DDI_COMMAND_POOL_FLAGS flags;
    uint32_t                    reset_count;
} MaliD3D12CommandPool;

typedef struct MaliD3D12CommandRecorder {
    MaliD3D12Device                 *dev;
    D3D12DDI_COMMAND_QUEUE_FLAGS     queue_flags;
    D3D12DDI_COMMAND_RECORDER_FLAGS  flags;
    MaliD3D12CommandPool            *target_pool;
    MaliD3D12CommandAllocator        compat_alloc;
} MaliD3D12CommandRecorder;

typedef struct MaliD3D12SchedulingGroup {
    MaliD3D12Device *dev;
    UINT             node_mask;
} MaliD3D12SchedulingGroup;

/* --- 0010 / 0021 / 0025 / 0026 / 0033 state & pipeline wrappers --- */

static SIZE_T APIENTRY CalcElemLayout0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *p)
{
    D3D12DDIARG_CREATEELEMENTLAYOUT base = { p ? p->pVertexElements : NULL, p ? p->NumElements : 0u };
    return MaliD3D12CalcPrivateElementLayoutSize(h, &base);
}

static VOID APIENTRY CreateElemLayout0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *p,
                                          D3D12DDI_HELEMENTLAYOUT hl)
{
    D3D12DDIARG_CREATEELEMENTLAYOUT base = { p ? p->pVertexElements : NULL, p ? p->NumElements : 0u };
    MaliD3D12CreateElementLayout(h, &base, hl);
}

static SIZE_T APIENTRY CalcBlend0010(D3D12DDI_HDEVICE h, CONST D3D12DDI_BLEND_DESC_0010 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12BlendState);
}

static VOID APIENTRY CreateBlend0010(D3D12DDI_HDEVICE h, CONST D3D12DDI_BLEND_DESC_0010 *p, D3D12DDI_HBLENDSTATE hb)
{
    D3D12DDI_BLEND_DESC base;
    memset(&base, 0, sizeof(base));
    if (p) {
        base.AlphaToCoverageEnable  = p->AlphaToCoverageEnable;
        base.IndependentBlendEnable = p->IndependentBlendEnable;
        memcpy(base.RenderTarget, p->RenderTarget, sizeof(base.RenderTarget));
    }
    MaliD3D12CreateBlendState(h, &base, hb);
}

static SIZE_T APIENTRY CalcDS0010(D3D12DDI_HDEVICE h, CONST D3D12DDI_DEPTH_STENCIL_DESC_0010 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12DepthStencilState);
}

static VOID APIENTRY CreateDS0010(D3D12DDI_HDEVICE h, CONST D3D12DDI_DEPTH_STENCIL_DESC_0010 *p,
                                  D3D12DDI_HDEPTHSTENCILSTATE hd)
{
    D3D12DDI_DEPTH_STENCIL_DESC base;
    memset(&base, 0, sizeof(base));
    if (p) {
        base.DepthEnable      = p->DepthEnable;
        base.DepthWriteMask   = p->DepthWriteMask;
        base.DepthFunc        = p->DepthFunc;
        base.StencilEnable    = p->StencilEnable;
        base.FrontEnable      = p->FrontEnable;
        base.BackEnable       = p->BackEnable;
        base.StencilReadMask  = p->StencilReadMask;
        base.StencilWriteMask = p->StencilWriteMask;
        base.FrontFace        = p->FrontFace;
        base.BackFace         = p->BackFace;
    }
    MaliD3D12CreateDepthStencilState(h, &base, hd);
}

static SIZE_T APIENTRY CalcDS0025(D3D12DDI_HDEVICE h, CONST D3D12DDI_DEPTH_STENCIL_DESC_0025 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12DepthStencilState);
}

static VOID APIENTRY CreateDS0025(D3D12DDI_HDEVICE h, CONST D3D12DDI_DEPTH_STENCIL_DESC_0025 *p,
                                  D3D12DDI_HDEPTHSTENCILSTATE hd)
{
    D3D12DDI_DEPTH_STENCIL_DESC base;
    memset(&base, 0, sizeof(base));
    if (p) {
        base.DepthEnable      = p->DepthEnable;
        base.DepthWriteMask   = p->DepthWriteMask;
        base.DepthFunc        = p->DepthFunc;
        base.StencilEnable    = p->StencilEnable;
        base.FrontEnable      = p->FrontEnable;
        base.BackEnable       = p->BackEnable;
        base.StencilReadMask  = p->StencilReadMask;
        base.StencilWriteMask = p->StencilWriteMask;
        base.FrontFace        = p->FrontFace;
        base.BackFace         = p->BackFace;
    }
    MaliD3D12CreateDepthStencilState(h, &base, hd);
}

static SIZE_T APIENTRY CalcRS0010(D3D12DDI_HDEVICE h, CONST D3D12DDI_RASTERIZER_DESC_0010 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12RasterizerState);
}

static VOID APIENTRY CreateRS0010(D3D12DDI_HDEVICE h, CONST D3D12DDI_RASTERIZER_DESC_0010 *p,
                                  D3D12DDI_HRASTERIZERSTATE hr)
{
    D3D12DDI_RASTERIZER_DESC base;
    memset(&base, 0, sizeof(base));
    if (p) {
        base.FillMode              = p->FillMode;
        base.CullMode              = p->CullMode;
        base.FrontCounterClockwise = p->FrontCounterClockwise;
        base.DepthBias             = p->DepthBias;
        base.DepthBiasClamp        = p->DepthBiasClamp;
        base.SlopeScaledDepthBias  = p->SlopeScaledDepthBias;
        base.DepthClipEnable       = p->DepthClipEnable;
        base.ScissorEnable         = p->ScissorEnable;
        base.MultisampleEnable     = p->MultisampleEnable;
        base.AntialiasedLineEnable = p->AntialiasedLineEnable;
        base.ForcedSampleCount     = p->ForcedSampleCount;
        base.ConservativeRasterizationMode = p->ConservativeRasterizationMode;
    }
    MaliD3D12CreateRasterizerState(h, &base, hr);
}

static SIZE_T APIENTRY CalcShader0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0010 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12Shader);
}
static VOID APIENTRY CreateVS0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0010 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateVertexShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Standard, p->Flags);
}
static VOID APIENTRY CreatePS0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0010 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreatePixelShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Standard, p->Flags);
}
static VOID APIENTRY CreateGS0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0010 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateGeometryShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Standard, p->Flags);
}
static VOID APIENTRY CreateCS0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0010 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateComputeShader(h, p->pShaderCode, p->hRootSignature, hs, p->Flags);
}
static VOID APIENTRY CreateHS0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0010 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateHullShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Tessellation, p->Flags);
}
static VOID APIENTRY CreateDS0010_Shader(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0010 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateDomainShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Tessellation, p->Flags);
}
static SIZE_T APIENTRY CalcGSSO0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0010 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12Shader);
}
static VOID APIENTRY CreateGSSO0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0010 *p,
                                    D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateGeometryShader(h, p->CreateShader.pShaderCode, p->CreateShader.hRootSignature,
                                         hs, p->CreateShader.IOSignatures.Standard, p->CreateShader.Flags);
}

static SIZE_T APIENTRY CalcShader0026(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0026 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12Shader);
}
static VOID APIENTRY CreateVS0026(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0026 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateVertexShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Standard, p->Flags);
}
static VOID APIENTRY CreatePS0026(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0026 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreatePixelShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Standard, p->Flags);
}
static VOID APIENTRY CreateGS0026(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0026 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateGeometryShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Standard, p->Flags);
}
static VOID APIENTRY CreateCS0026(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0026 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateComputeShader(h, p->pShaderCode, p->hRootSignature, hs, p->Flags);
}
static VOID APIENTRY CreateHS0026(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0026 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateHullShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Tessellation, p->Flags);
}
static VOID APIENTRY CreateDS0026_Shader(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_SHADER_0026 *p, D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateDomainShader(h, p->pShaderCode, p->hRootSignature, hs, p->IOSignatures.Tessellation, p->Flags);
}
static SIZE_T APIENTRY CalcGSSO0026(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12Shader);
}
static VOID APIENTRY CreateGSSO0026(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *p,
                                    D3D12DDI_HSHADER hs)
{
    if (p) MaliD3D12CreateGeometryShader(h, p->CreateShader.pShaderCode, p->CreateShader.hRootSignature,
                                         hs, p->CreateShader.IOSignatures.Standard, p->CreateShader.Flags);
}

static SIZE_T APIENTRY CalcPso0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_PIPELINE_STATE_0010 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12PipelineState);
}

static HRESULT APIENTRY CreatePso0021(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_PIPELINE_STATE_0010 *p,
                                      D3D12DDI_HPIPELINESTATE hPso, D3D12DDI_HRTPIPELINESTATE hRtPso)
{
    (void)hRtPso;
    if (!p) return E_INVALIDARG;
    D3D12DDIARG_CREATE_PIPELINE_STATE_0001 base;
    memset(&base, 0, sizeof(base));
    base.hComputeShader        = p->hComputeShader;
    base.hVertexShader         = p->hVertexShader;
    base.hPixelShader          = p->hPixelShader;
    base.hDomainShader         = p->hDomainShader;
    base.hHullShader           = p->hHullShader;
    base.hGeometryShader       = p->hGeometryShader;
    base.hRootSignature        = p->hRootSignature;
    base.hBlendState           = p->hBlendState;
    base.SampleMask            = p->SampleMask;
    base.hRasterizerState      = p->hRasterizerState;
    base.hDepthStencilState    = p->hDepthStencilState;
    base.hElementLayout        = p->hElementLayout;
    base.IBStripCutValue       = p->IBStripCutValue;
    base.PrimitiveTopologyType = p->PrimitiveTopologyType;
    base.NumRenderTargets      = p->NumRenderTargets;
    memcpy(base.RTVFormats, p->RTVFormats, sizeof(base.RTVFormats));
    base.DSVFormat             = p->DSVFormat;
    base.SampleDesc            = p->SampleDesc;
    base.NodeMask              = p->NodeMask;
    base.hDrvPipelineState     = hPso;
    return MaliD3D12CreatePipelineState(h, &base);
}

static SIZE_T APIENTRY CalcPso0033(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12PipelineState);
}

static HRESULT APIENTRY CreatePso0033(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *p,
                                      D3D12DDI_HPIPELINESTATE hPso, D3D12DDI_HRTPIPELINESTATE hRtPso)
{
    if (!p) return E_INVALIDARG;
    D3D12DDIARG_CREATE_PIPELINE_STATE_0010 p10;
    memset(&p10, 0, sizeof(p10));
    p10.hComputeShader        = p->hComputeShader;
    p10.hVertexShader         = p->hVertexShader;
    p10.hPixelShader          = p->hPixelShader;
    p10.hDomainShader         = p->hDomainShader;
    p10.hHullShader           = p->hHullShader;
    p10.hGeometryShader       = p->hGeometryShader;
    p10.hRootSignature        = p->hRootSignature;
    p10.hBlendState           = p->hBlendState;
    p10.SampleMask            = p->SampleMask;
    p10.hRasterizerState      = p->hRasterizerState;
    p10.hDepthStencilState    = p->hDepthStencilState;
    p10.hElementLayout        = p->hElementLayout;
    p10.IBStripCutValue       = p->IBStripCutValue;
    p10.PrimitiveTopologyType = p->PrimitiveTopologyType;
    p10.NumRenderTargets      = p->NumRenderTargets;
    memcpy(p10.RTVFormats, p->RTVFormats, sizeof(p10.RTVFormats));
    p10.DSVFormat             = p->DSVFormat;
    p10.SampleDesc            = p->SampleDesc;
    p10.NodeMask              = p->NodeMask;
    return CreatePso0021(h, &p10, hPso, hRtPso);
}

static SIZE_T APIENTRY CalcRootSig0013(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12RootSignature);
}

static HRESULT APIENTRY CreateRootSig0013(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *p,
                                          D3D12DDI_HROOTSIGNATURE hRs)
{
    if (!hRs.pDrvPrivate) return E_INVALIDARG;
    MaliD3D12RootSignature *rs = (MaliD3D12RootSignature *)hRs.pDrvPrivate;
    memset(rs, 0, sizeof(*rs));
    rs->dev = (MaliD3D12Device *)h.pDrvPrivate;
    if (p && p->pRootSignature_1_1) {
        rs->num_params          = p->pRootSignature_1_1->NumParameters;
        rs->num_static_samplers = p->pRootSignature_1_1->NumStaticSamplers;
        rs->flags               = p->pRootSignature_1_1->Flags;
        rs->node_mask           = p->NodeMask;
    }
    return S_OK;
}

static VOID APIENTRY CheckResAlloc0022(
    D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATERESOURCE_0003 *pDesc,
    D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags, UINT32 align, UINT nodeMask,
    D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *pOut)
{
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    D3D12DDI_RESOURCE_ALLOCATION_INFO info;
    memset(&info, 0, sizeof(info));
    MaliD3D12CheckResourceAllocationInfo(h, pDesc, flags, (UINT64)align, nodeMask, &info);
    pOut->ResourceDataSize      = info.ResourceDataSize;
    pOut->ResourceDataAlignment = (UINT32)(info.ResourceDataAlignment ? info.ResourceDataAlignment : 4096u);
    pOut->Layout                = D3D12DDI_TL_ROW_MAJOR;
}

static VOID APIENTRY CheckExistResAlloc0022(
    D3D12DDI_HDEVICE h, D3D12DDI_HRESOURCE hRes, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *pOut)
{
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    D3D12DDI_RESOURCE_ALLOCATION_INFO info;
    D3DKMT_HANDLE alloc = 0u;
    memset(&info, 0, sizeof(info));
    MaliD3D12CheckExistingResourceAllocationInfo(h, hRes, &info, &alloc);
    pOut->ResourceDataSize      = info.ResourceDataSize;
    pOut->ResourceDataAlignment = (UINT32)(info.ResourceDataAlignment ? info.ResourceDataAlignment : 4096u);
    pOut->Layout                = D3D12DDI_TL_ROW_MAJOR;
}

/* --- Pipeline Library 0010 + Debug Alloc Info 0014 --- */

static SIZE_T APIENTRY CalcPipeLib0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12PipelineLibrary);
}
static HRESULT APIENTRY CreatePipeLib0010(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 *p,
                                          D3D12DDI_HPIPELINELIBRARY hLib)
{
    (void)h; (void)p;
    if (!hLib.pDrvPrivate) return E_INVALIDARG;
    MaliD3D12PipelineLibrary *lib = (MaliD3D12PipelineLibrary *)hLib.pDrvPrivate;
    lib->magic = 0x4C504D41u;
    lib->count = 0u;
    return S_OK;
}
static VOID APIENTRY DestroyPipeLib0010(D3D12DDI_HDEVICE h, D3D12DDI_HPIPELINELIBRARY hLib)
{
    (void)h;
    if (hLib.pDrvPrivate) memset(hLib.pDrvPrivate, 0, sizeof(MaliD3D12PipelineLibrary));
}
static HRESULT APIENTRY AddPsoToLib0010(D3D12DDI_HDEVICE h, D3D12DDI_HPIPELINELIBRARY hLib,
                                        D3D12DDI_HPIPELINESTATE hPso, UINT idx)
{
    (void)h; (void)hPso; (void)idx;
    if (hLib.pDrvPrivate) ((MaliD3D12PipelineLibrary *)hLib.pDrvPrivate)->count++;
    return S_OK;
}
static SIZE_T APIENTRY CalcSerLibSize0010(D3D12DDI_HDEVICE h, D3D12DDI_HPIPELINELIBRARY hLib)
{
    (void)h; (void)hLib;
    return sizeof(MaliD3D12PipelineLibrary);
}
static HRESULT APIENTRY SerLib0010(D3D12DDI_HDEVICE h, D3D12DDI_HPIPELINELIBRARY hLib, VOID *pBlob)
{
    (void)h;
    if (!pBlob || !hLib.pDrvPrivate) return E_INVALIDARG;
    memcpy(pBlob, hLib.pDrvPrivate, sizeof(MaliD3D12PipelineLibrary));
    return S_OK;
}
static VOID APIENTRY GetDebugAllocInfo0014(
    D3D12DDI_HDEVICE h, D3D12DDI_HANDLE_AND_TYPE obj,
    UINT *pNumVa, D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012 *pVa,
    UINT *pNumKmt, D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014 *pKmt)
{
    (void)h; (void)obj; (void)pVa; (void)pKmt;
    if (pNumVa)  *pNumVa  = 0u;
    if (pNumKmt) *pNumKmt = 0u;
}

/* --- 0030 / 0040 / 0043 / 0050 Heap, Pool, Recorder, Queue, SchedulingGroup --- */

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY CalcHeapRes0030(
    D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATEHEAP_0001 *pHeap,
    CONST D3D12DDIARG_CREATERESOURCE_0003 *pRes, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProt)
{
    (void)hProt;
    return MaliD3D12CalcPrivateHeapAndResourceSizes(h, pHeap, pRes);
}
static HRESULT APIENTRY CreateHeapRes0030(
    D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATEHEAP_0001 *pHeap, D3D12DDI_HHEAP hHeap,
    D3D12DDI_HRTRESOURCE hRTRes, CONST D3D12DDIARG_CREATERESOURCE_0003 *pRes,
    CONST D3D12DDI_CLEAR_VALUES *pClear, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProt, D3D12DDI_HRESOURCE hRes)
{
    (void)hProt;
    return MaliD3D12CreateHeapAndResource(h, pHeap, hHeap, hRTRes, pRes, pClear, hRes);
}
static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY CalcOpenHeapRes0043(
    D3D12DDI_HDEVICE h, CONST D3D12DDIARG_OPENHEAP_0003 *pOpen, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProt)
{
    (void)hProt;
    return MaliD3D12CalcPrivateOpenedHeapAndResourceSizes(h, pOpen);
}
static HRESULT APIENTRY OpenHeapRes0043(
    D3D12DDI_HDEVICE h, CONST D3D12DDIARG_OPENHEAP_0003 *pOpen, D3D12DDI_HHEAP hHeap,
    D3D12DDI_HRTRESOURCE hRTRes, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProt, D3D12DDI_HRESOURCE hRes)
{
    (void)hProt;
    return MaliD3D12OpenHeapAndResource(h, pOpen, hHeap, hRTRes, hRes);
}

static SIZE_T APIENTRY CalcCmdList0040(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_COMMAND_LIST_0040 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12CommandList);
}
static HRESULT APIENTRY CreateCmdList0040(
    D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_COMMAND_LIST_0040 *p,
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRTCOMMANDLIST hRtCl)
{
    if (!p) return E_INVALIDARG;
    D3D12DDIARG_CREATE_COMMAND_LIST_0001 base;
    memset(&base, 0, sizeof(base));
    base.Type             = p->Type;
    base.QueueFlags       = p->QueueFlags;
    base.ID               = p->ID;
    base.CommandListFlags = p->CommandListFlags;
    base.NodeMask         = p->NodeMask;
    base.hDrvCommandList  = hCl;
    base.hRTCommandList   = hRtCl;
    return MaliD3D12CreateCommandList(h, &base);
}

static SIZE_T APIENTRY CalcCmdPool0040(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_COMMAND_POOL_0040 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12CommandPool);
}
static HRESULT APIENTRY CreateCmdPool0040(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_COMMAND_POOL_0040 *p,
                                          D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
    if (!hPool.pDrvPrivate) return E_INVALIDARG;
    MaliD3D12CommandPool *pool = (MaliD3D12CommandPool *)hPool.pDrvPrivate;
    memset(pool, 0, sizeof(*pool));
    pool->dev   = (MaliD3D12Device *)h.pDrvPrivate;
    pool->flags = p ? p->PoolFlags : D3D12DDI_COMMAND_POOL_FLAG_NONE;
    return S_OK;
}
static VOID APIENTRY DestroyCmdPool0040(D3D12DDI_HDEVICE h, D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
    (void)h;
    if (hPool.pDrvPrivate) memset(hPool.pDrvPrivate, 0, sizeof(MaliD3D12CommandPool));
}
static VOID APIENTRY ResetCmdPool0040(D3D12DDI_HDEVICE h, D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
    (void)h;
    if (hPool.pDrvPrivate) ((MaliD3D12CommandPool *)hPool.pDrvPrivate)->reset_count++;
}

static SIZE_T APIENTRY CalcCmdRec0040(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12CommandRecorder);
}
static HRESULT APIENTRY CreateCmdRec0040(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *p,
                                         D3D12DDI_HCOMMANDRECORDER_0040 hRec)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)h.pDrvPrivate;
    if (!dev || !hRec.pDrvPrivate) return E_INVALIDARG;
    MaliD3D12CommandRecorder *rec = (MaliD3D12CommandRecorder *)hRec.pDrvPrivate;
    memset(rec, 0, sizeof(*rec));
    rec->dev         = dev;
    rec->queue_flags = p ? p->QueueFlags : 0;
    rec->flags       = p ? p->RecorderFlags : D3D12DDI_COMMAND_RECORDER_FLAG_NONE;
    rec->compat_alloc.dev = dev;
    if (dev->bridge && MaliGpuBridgeAllocBo(dev->bridge, MALI_D3D12_JC_ARENA_BYTES,
                                            MALI_BO_FLAG_CPU_VISIBLE, &rec->compat_alloc.jc_bo)) {
        rec->compat_alloc.has_jc_bo = true;
    }
    return S_OK;
}
static VOID APIENTRY DestroyCmdRec0040(D3D12DDI_HDEVICE h, D3D12DDI_HCOMMANDRECORDER_0040 hRec)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)h.pDrvPrivate;
    MaliD3D12CommandRecorder *rec = (MaliD3D12CommandRecorder *)hRec.pDrvPrivate;
    if (!rec) return;
    if (rec->compat_alloc.has_jc_bo && dev && dev->bridge)
        MaliGpuBridgeFreeBo(dev->bridge, &rec->compat_alloc.jc_bo);
    memset(rec, 0, sizeof(*rec));
}
static VOID APIENTRY SetCmdPoolTarget0040(D3D12DDI_HDEVICE h, D3D12DDI_HCOMMANDRECORDER_0040 hRec,
                                          D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
    (void)h;
    if (hRec.pDrvPrivate) {
        MaliD3D12CommandRecorder *rec = (MaliD3D12CommandRecorder *)hRec.pDrvPrivate;
        rec->target_pool = (MaliD3D12CommandPool *)hPool.pDrvPrivate;
        rec->compat_alloc.jc_cursor = 0u;
    }
}

static SIZE_T APIENTRY CalcCmdQueue0050(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATECOMMANDQUEUE_0050 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12CommandQueue);
}
static HRESULT APIENTRY CreateCmdQueue0050(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATECOMMANDQUEUE_0050 *p,
                                           D3D12DDI_HCOMMANDQUEUE hQ, D3D12DDI_HRTCOMMANDQUEUE hRtQ)
{
    if (!p) return E_INVALIDARG;
    D3D12DDIARG_CREATECOMMANDQUEUE_0001 base;
    memset(&base, 0, sizeof(base));
    base.QueueFlags         = p->QueueFlags;
    base.NodeMask           = p->NodeMask;
    base.hDrvCommandQueue   = hQ;
    base.hRTCommandQueue    = hRtQ;
    return MaliD3D12CreateCommandQueue(h, &base);
}

static SIZE_T APIENTRY CalcSchedGrp0050(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATESCHEDULINGGROUP_0050 *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D12SchedulingGroup);
}
static HRESULT APIENTRY CreateSchedGrp0050(D3D12DDI_HDEVICE h, CONST D3D12DDIARG_CREATESCHEDULINGGROUP_0050 *p,
                                           D3D12DDI_HSCHEDULINGGROUP_0050 hGrp, D3D12DDI_HRTSCHEDULINGGROUP_0050 hRtGrp)
{
    (void)hRtGrp;
    if (!hGrp.pDrvPrivate) return E_INVALIDARG;
    MaliD3D12SchedulingGroup *g = (MaliD3D12SchedulingGroup *)hGrp.pDrvPrivate;
    g->dev       = (MaliD3D12Device *)h.pDrvPrivate;
    g->node_mask = p ? p->NodeMask : 1u;
    return S_OK;
}
static VOID APIENTRY DestroySchedGrp0050(D3D12DDI_HDEVICE h, D3D12DDI_HSCHEDULINGGROUP_0050 hGrp)
{
    (void)h;
    if (hGrp.pDrvPrivate) memset(hGrp.pDrvPrivate, 0, sizeof(MaliD3D12SchedulingGroup));
}

/* --- Command List 0022 / 0040 extra callbacks --- */

static VOID APIENTRY CmdListBarrier0022(D3D12DDI_HCOMMANDLIST hList, UINT count,
                                        CONST D3D12DDIARG_RESOURCE_BARRIER_0022 *pBarriers)
{
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 base;
    MaliD3D12FillCommandList3DTable(&base);
    if (!pBarriers || !count || !base.pfnResourceBarrier) return;
    for (UINT i = 0u; i < count; ++i) {
        D3D12DDIARG_RESOURCE_BARRIER_0003 b03;
        memset(&b03, 0, sizeof(b03));
        b03.Type  = pBarriers[i].Type;
        b03.Flags = pBarriers[i].Flags;
        if (b03.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION)
            b03.Transition = pBarriers[i].Transition;
        else if (b03.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_UAV)
            b03.UAV = pBarriers[i].UAV;
        base.pfnResourceBarrier(hList, 1u, &b03);
    }
}

static VOID APIENTRY CmdListClearRootArgs(D3D12DDI_HCOMMANDLIST hList)
{
    MaliD3D12CommandList *cl = (MaliD3D12CommandList *)hList.pDrvPrivate;
    if (!cl) return;
    memset(&cl->gfx_root, 0, sizeof(cl->gfx_root));
    memset(&cl->cmp_root, 0, sizeof(cl->cmp_root));
}

static VOID APIENTRY CmdListReset0040(D3D12DDI_HCOMMANDLIST hList, CONST D3D12DDIARG_RESETCOMMANDLIST_0040 *pReset)
{
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 base;
    MaliD3D12FillCommandList3DTable(&base);
    D3D12DDIARG_RESETCOMMANDLIST r03;
    memset(&r03, 0, sizeof(r03));
    if (pReset) {
        MaliD3D12CommandRecorder *rec = (MaliD3D12CommandRecorder *)pReset->hDrvCommandRecorder.pDrvPrivate;
        r03.hDrvCommandAllocator.pDrvPrivate = rec ? &rec->compat_alloc : NULL;
        r03.ID               = pReset->ID;
        r03.CommandListFlags = pReset->CommandListFlags;
    }
    if (base.pfnResetCommandList)
        base.pfnResetCommandList(hList, &r03);
}

static VOID APIENTRY CmdListSetDepthBounds0025(D3D12DDI_HCOMMANDLIST hList, FLOAT minZ, FLOAT maxZ)
{ (void)hList; (void)minZ; (void)maxZ; }

static VOID APIENTRY CmdListSetSamplePos0027(D3D12DDI_HCOMMANDLIST hList, UINT nSamp, UINT nPx, D3D12DDI_SAMPLE_POSITION *pPos)
{ (void)hList; (void)nSamp; (void)nPx; (void)pPos; }

static VOID APIENTRY CmdListResolveRegion0027(
    D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HRESOURCE hDst, UINT dSub, UINT dx, UINT dy,
    D3D12DDI_HRESOURCE hSrc, UINT sSub, D3D12DDI_RECT *pRect, DXGI_FORMAT fmt, D3D12DDI_RESOLVE_MODE mode)
{
    (void)dx; (void)dy; (void)pRect; (void)mode;
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 base;
    MaliD3D12FillCommandList3DTable(&base);
    if (base.pfnResourceResolveSubresource)
        base.pfnResourceResolveSubresource(hList, hDst, dSub, hSrc, sSub, fmt);
}

static VOID APIENTRY CmdListSetProtSession0030(D3D12DDI_HCOMMANDLIST hList, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hS)
{ (void)hList; (void)hS; }

static VOID APIENTRY CmdListWriteBufImm0032(
    D3D12DDI_HCOMMANDLIST hList, UINT count,
    CONST D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *pParams,
    CONST D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *pModes)
{ (void)hList; (void)count; (void)pParams; (void)pModes; }

static VOID APIENTRY CmdListSetViewInstMask0033(D3D12DDI_HCOMMANDLIST hList, UINT mask)
{ (void)hList; (void)mask; }

/* --- Public Multi-Version Table Fillers --- */

VOID MaliD3D12FillDeviceCoreTable0022(D3D12DDI_DEVICE_FUNCS_CORE_0022 *t)
{
    if (!t) return;
    D3D12DDI_DEVICE_FUNCS_CORE_0003 base;
    MaliD3D12FillDeviceCoreTable(&base);
    memset(t, 0, sizeof(*t));

    t->pfnCheckFormatSupport                       = base.pfnCheckFormatSupport;
    t->pfnCheckMultisampleQualityLevels            = base.pfnCheckMultisampleQualityLevels;
    t->pfnGetMipPacking                            = base.pfnGetMipPacking;
    t->pfnCalcPrivateElementLayoutSize             = CalcElemLayout0010;
    t->pfnCreateElementLayout                      = CreateElemLayout0010;
    t->pfnDestroyElementLayout                     = base.pfnDestroyElementLayout;
    t->pfnCalcPrivateBlendStateSize                = CalcBlend0010;
    t->pfnCreateBlendState                         = CreateBlend0010;
    t->pfnDestroyBlendState                        = base.pfnDestroyBlendState;
    t->pfnCalcPrivateDepthStencilStateSize         = CalcDS0010;
    t->pfnCreateDepthStencilState                  = CreateDS0010;
    t->pfnDestroyDepthStencilState                 = base.pfnDestroyDepthStencilState;
    t->pfnCalcPrivateRasterizerStateSize           = CalcRS0010;
    t->pfnCreateRasterizerState                    = CreateRS0010;
    t->pfnDestroyRasterizerState                   = base.pfnDestroyRasterizerState;
    t->pfnCalcPrivateShaderSize                    = CalcShader0010;
    t->pfnCreateVertexShader                       = CreateVS0010;
    t->pfnCreatePixelShader                        = CreatePS0010;
    t->pfnCreateGeometryShader                     = CreateGS0010;
    t->pfnCreateComputeShader                      = CreateCS0010;
    t->pfnCalcPrivateGeometryShaderWithStreamOutput = CalcGSSO0010;
    t->pfnCreateGeometryShaderWithStreamOutput     = CreateGSSO0010;
    t->pfnCalcPrivateTessellationShaderSize        = CalcShader0010;
    t->pfnCreateHullShader                         = CreateHS0010;
    t->pfnCreateDomainShader                       = CreateDS0010_Shader;
    t->pfnDestroyShader                            = base.pfnDestroyShader;
    t->pfnCalcPrivateCommandQueueSize              = base.pfnCalcPrivateCommandQueueSize;
    t->pfnCreateCommandQueue                       = base.pfnCreateCommandQueue;
    t->pfnDestroyCommandQueue                      = base.pfnDestroyCommandQueue;
    t->pfnCalcPrivateCommandAllocatorSize          = base.pfnCalcPrivateCommandAllocatorSize;
    t->pfnCreateCommandAllocator                   = base.pfnCreateCommandAllocator;
    t->pfnDestroyCommandAllocator                  = base.pfnDestroyCommandAllocator;
    t->pfnResetCommandAllocator                    = base.pfnResetCommandAllocator;
    t->pfnCalcPrivatePipelineStateSize             = CalcPso0010;
    t->pfnCreatePipelineState                      = CreatePso0021;
    t->pfnDestroyPipelineState                     = base.pfnDestroyPipelineState;
    t->pfnCalcPrivateCommandListSize               = base.pfnCalcPrivateCommandListSize;
    t->pfnCreateCommandList                        = base.pfnCreateCommandList;
    t->pfnDestroyCommandList                       = base.pfnDestroyCommandList;
    t->pfnCalcPrivateFenceSize                     = base.pfnCalcPrivateFenceSize;
    t->pfnCreateFence                              = base.pfnCreateFence;
    t->pfnDestroyFence                             = base.pfnDestroyFence;
    t->pfnCalcPrivateDescriptorHeapSize            = base.pfnCalcPrivateDescriptorHeapSize;
    t->pfnCreateDescriptorHeap                     = base.pfnCreateDescriptorHeap;
    t->pfnDestroyDescriptorHeap                    = base.pfnDestroyDescriptorHeap;
    t->pfnGetDescriptorSizeInBytes                 = base.pfnGetDescriptorSizeInBytes;
    t->pfnGetCPUDescriptorHandleForHeapStart       = base.pfnGetCPUDescriptorHandleForHeapStart;
    t->pfnGetGPUDescriptorHandleForHeapStart       = base.pfnGetGPUDescriptorHandleForHeapStart;
    t->pfnCreateShaderResourceView                 = base.pfnCreateShaderResourceView;
    t->pfnCreateConstantBufferView                 = base.pfnCreateConstantBufferView;
    t->pfnCreateSampler                            = base.pfnCreateSampler;
    t->pfnCreateUnorderedAccessView                = base.pfnCreateUnorderedAccessView;
    t->pfnCreateRenderTargetView                   = base.pfnCreateRenderTargetView;
    t->pfnCreateDepthStencilView                   = base.pfnCreateDepthStencilView;
    t->pfnCalcPrivateRootSignatureSize             = CalcRootSig0013;
    t->pfnCreateRootSignature                      = CreateRootSig0013;
    t->pfnDestroyRootSignature                     = base.pfnDestroyRootSignature;
    t->pfnMapHeap                                  = base.pfnMapHeap;
    t->pfnUnmapHeap                                = base.pfnUnmapHeap;
    t->pfnCalcPrivateHeapAndResourceSizes          = base.pfnCalcPrivateHeapAndResourceSizes;
    t->pfnCreateHeapAndResource                    = base.pfnCreateHeapAndResource;
    t->pfnDestroyHeapAndResource                   = base.pfnDestroyHeapAndResource;
    t->pfnMakeResident                             = base.pfnMakeResident;
    t->pfnEvict                                    = base.pfnEvict;
    t->pfnCalcPrivateOpenedHeapAndResourceSizes    = base.pfnCalcPrivateOpenedHeapAndResourceSizes;
    t->pfnOpenHeapAndResource                      = base.pfnOpenHeapAndResource;
    t->pfnCopyDescriptors                          = base.pfnCopyDescriptors;
    t->pfnCopyDescriptorsSimple                    = base.pfnCopyDescriptorsSimple;
    t->pfnCalcPrivateQueryHeapSize                 = base.pfnCalcPrivateQueryHeapSize;
    t->pfnCreateQueryHeap                          = base.pfnCreateQueryHeap;
    t->pfnDestroyQueryHeap                         = base.pfnDestroyQueryHeap;
    t->pfnCalcPrivateCommandSignatureSize          = base.pfnCalcPrivateCommandSignatureSize;
    t->pfnCreateCommandSignature                   = base.pfnCreateCommandSignature;
    t->pfnDestroyCommandSignature                  = base.pfnDestroyCommandSignature;
    t->pfnCheckResourceVirtualAddress              = base.pfnCheckResourceVirtualAddress;
    t->pfnCheckResourceAllocationInfo              = CheckResAlloc0022;
    t->pfnCheckSubresourceInfo                     = base.pfnCheckSubresourceInfo;
    t->pfnCheckExistingResourceAllocationInfo      = CheckExistResAlloc0022;
    t->pfnOfferResources                           = base.pfnOfferResources;
    t->pfnReclaimResources                         = base.pfnReclaimResources;
    t->pfnGetImplicitPhysicalAdapterMask           = base.pfnGetImplicitPhysicalAdapterMask;
    t->pfnGetPresentPrivateDriverDataSize          = base.pfnGetPresentPrivateDriverDataSize;
    t->pfnQueryNodeMap                             = base.pfnQueryNodeMap;
    t->pfnRetrieveShaderComment                    = base.pfnRetrieveShaderComment;
    t->pfnCheckResourceAllocationHandle            = base.pfnCheckResourceAllocationHandle;
    t->pfnCalcPrivatePipelineLibrarySize           = CalcPipeLib0010;
    t->pfnCreatePipelineLibrary                    = CreatePipeLib0010;
    t->pfnDestroyPipelineLibrary                   = DestroyPipeLib0010;
    t->pfnAddPipelineStateToLibrary                = AddPsoToLib0010;
    t->pfnCalcSerializedLibrarySize                = CalcSerLibSize0010;
    t->pfnSerializeLibrary                         = SerLib0010;
    t->pfnGetDebugAllocationInfo                   = GetDebugAllocInfo0014;
}

VOID MaliD3D12FillDeviceCoreTable0050(D3D12DDI_DEVICE_FUNCS_CORE_0050 *t)
{
    if (!t) return;
    D3D12DDI_DEVICE_FUNCS_CORE_0022 t22;
    MaliD3D12FillDeviceCoreTable0022(&t22);
    memset(t, 0, sizeof(*t));

    t->pfnCheckFormatSupport                       = t22.pfnCheckFormatSupport;
    t->pfnCheckMultisampleQualityLevels            = t22.pfnCheckMultisampleQualityLevels;
    t->pfnGetMipPacking                            = t22.pfnGetMipPacking;
    t->pfnCalcPrivateElementLayoutSize             = t22.pfnCalcPrivateElementLayoutSize;
    t->pfnCreateElementLayout                      = t22.pfnCreateElementLayout;
    t->pfnDestroyElementLayout                     = t22.pfnDestroyElementLayout;
    t->pfnCalcPrivateBlendStateSize                = t22.pfnCalcPrivateBlendStateSize;
    t->pfnCreateBlendState                         = t22.pfnCreateBlendState;
    t->pfnDestroyBlendState                        = t22.pfnDestroyBlendState;
    t->pfnCalcPrivateDepthStencilStateSize         = CalcDS0025;
    t->pfnCreateDepthStencilState                  = CreateDS0025;
    t->pfnDestroyDepthStencilState                 = t22.pfnDestroyDepthStencilState;
    t->pfnCalcPrivateRasterizerStateSize           = t22.pfnCalcPrivateRasterizerStateSize;
    t->pfnCreateRasterizerState                    = t22.pfnCreateRasterizerState;
    t->pfnDestroyRasterizerState                   = t22.pfnDestroyRasterizerState;
    t->pfnCalcPrivateShaderSize                    = CalcShader0026;
    t->pfnCreateVertexShader                       = CreateVS0026;
    t->pfnCreatePixelShader                        = CreatePS0026;
    t->pfnCreateGeometryShader                     = CreateGS0026;
    t->pfnCreateComputeShader                      = CreateCS0026;
    t->pfnCalcPrivateGeometryShaderWithStreamOutput = CalcGSSO0026;
    t->pfnCreateGeometryShaderWithStreamOutput     = CreateGSSO0026;
    t->pfnCalcPrivateTessellationShaderSize        = CalcShader0026;
    t->pfnCreateHullShader                         = CreateHS0026;
    t->pfnCreateDomainShader                       = CreateDS0026_Shader;
    t->pfnDestroyShader                            = t22.pfnDestroyShader;
    t->pfnCalcPrivateCommandQueueSize              = CalcCmdQueue0050;
    t->pfnCreateCommandQueue                       = CreateCmdQueue0050;
    t->pfnDestroyCommandQueue                      = t22.pfnDestroyCommandQueue;
    t->pfnCalcPrivateCommandPoolSize               = CalcCmdPool0040;
    t->pfnCreateCommandPool                        = CreateCmdPool0040;
    t->pfnDestroyCommandPool                       = DestroyCmdPool0040;
    t->pfnResetCommandPool                         = ResetCmdPool0040;
    t->pfnCalcPrivatePipelineStateSize             = CalcPso0033;
    t->pfnCreatePipelineState                      = CreatePso0033;
    t->pfnDestroyPipelineState                     = t22.pfnDestroyPipelineState;
    t->pfnCalcPrivateCommandListSize               = CalcCmdList0040;
    t->pfnCreateCommandList                        = CreateCmdList0040;
    t->pfnDestroyCommandList                       = t22.pfnDestroyCommandList;
    t->pfnCalcPrivateFenceSize                     = t22.pfnCalcPrivateFenceSize;
    t->pfnCreateFence                              = t22.pfnCreateFence;
    t->pfnDestroyFence                             = t22.pfnDestroyFence;
    t->pfnCalcPrivateDescriptorHeapSize            = t22.pfnCalcPrivateDescriptorHeapSize;
    t->pfnCreateDescriptorHeap                     = t22.pfnCreateDescriptorHeap;
    t->pfnDestroyDescriptorHeap                    = t22.pfnDestroyDescriptorHeap;
    t->pfnGetDescriptorSizeInBytes                 = t22.pfnGetDescriptorSizeInBytes;
    t->pfnGetCPUDescriptorHandleForHeapStart       = t22.pfnGetCPUDescriptorHandleForHeapStart;
    t->pfnGetGPUDescriptorHandleForHeapStart       = t22.pfnGetGPUDescriptorHandleForHeapStart;
    t->pfnCreateShaderResourceView                 = t22.pfnCreateShaderResourceView;
    t->pfnCreateConstantBufferView                 = t22.pfnCreateConstantBufferView;
    t->pfnCreateSampler                            = t22.pfnCreateSampler;
    t->pfnCreateUnorderedAccessView                = t22.pfnCreateUnorderedAccessView;
    t->pfnCreateRenderTargetView                   = t22.pfnCreateRenderTargetView;
    t->pfnCreateDepthStencilView                   = t22.pfnCreateDepthStencilView;
    t->pfnCalcPrivateRootSignatureSize             = t22.pfnCalcPrivateRootSignatureSize;
    t->pfnCreateRootSignature                      = t22.pfnCreateRootSignature;
    t->pfnDestroyRootSignature                     = t22.pfnDestroyRootSignature;
    t->pfnMapHeap                                  = t22.pfnMapHeap;
    t->pfnUnmapHeap                                = t22.pfnUnmapHeap;
    t->pfnCalcPrivateHeapAndResourceSizes          = CalcHeapRes0030;
    t->pfnCreateHeapAndResource                    = CreateHeapRes0030;
    t->pfnDestroyHeapAndResource                   = t22.pfnDestroyHeapAndResource;
    t->pfnMakeResident                             = t22.pfnMakeResident;
    t->pfnEvict                                    = t22.pfnEvict;
    t->pfnCalcPrivateOpenedHeapAndResourceSizes    = CalcOpenHeapRes0043;
    t->pfnOpenHeapAndResource                      = OpenHeapRes0043;
    t->pfnCopyDescriptors                          = t22.pfnCopyDescriptors;
    t->pfnCopyDescriptorsSimple                    = t22.pfnCopyDescriptorsSimple;
    t->pfnCalcPrivateQueryHeapSize                 = t22.pfnCalcPrivateQueryHeapSize;
    t->pfnCreateQueryHeap                          = t22.pfnCreateQueryHeap;
    t->pfnDestroyQueryHeap                         = t22.pfnDestroyQueryHeap;
    t->pfnCalcPrivateCommandSignatureSize          = t22.pfnCalcPrivateCommandSignatureSize;
    t->pfnCreateCommandSignature                   = t22.pfnCreateCommandSignature;
    t->pfnDestroyCommandSignature                  = t22.pfnDestroyCommandSignature;
    t->pfnCheckResourceVirtualAddress              = t22.pfnCheckResourceVirtualAddress;
    t->pfnCheckResourceAllocationInfo              = t22.pfnCheckResourceAllocationInfo;
    t->pfnCheckSubresourceInfo                     = t22.pfnCheckSubresourceInfo;
    t->pfnCheckExistingResourceAllocationInfo      = t22.pfnCheckExistingResourceAllocationInfo;
    t->pfnOfferResources                           = t22.pfnOfferResources;
    t->pfnReclaimResources                         = t22.pfnReclaimResources;
    t->pfnGetImplicitPhysicalAdapterMask           = t22.pfnGetImplicitPhysicalAdapterMask;
    t->pfnGetPresentPrivateDriverDataSize          = t22.pfnGetPresentPrivateDriverDataSize;
    t->pfnQueryNodeMap                             = t22.pfnQueryNodeMap;
    t->pfnRetrieveShaderComment                    = t22.pfnRetrieveShaderComment;
    t->pfnCheckResourceAllocationHandle            = t22.pfnCheckResourceAllocationHandle;
    t->pfnCalcPrivatePipelineLibrarySize           = t22.pfnCalcPrivatePipelineLibrarySize;
    t->pfnCreatePipelineLibrary                    = t22.pfnCreatePipelineLibrary;
    t->pfnDestroyPipelineLibrary                   = t22.pfnDestroyPipelineLibrary;
    t->pfnAddPipelineStateToLibrary                = t22.pfnAddPipelineStateToLibrary;
    t->pfnCalcSerializedLibrarySize                = t22.pfnCalcSerializedLibrarySize;
    t->pfnSerializeLibrary                         = t22.pfnSerializeLibrary;
    t->pfnGetDebugAllocationInfo                   = t22.pfnGetDebugAllocationInfo;
    t->pfnCalcPrivateCommandRecorderSize           = CalcCmdRec0040;
    t->pfnCreateCommandRecorder                    = CreateCmdRec0040;
    t->pfnDestroyCommandRecorder                   = DestroyCmdRec0040;
    t->pfnCommandRecorderSetCommandPoolAsTarget    = SetCmdPoolTarget0040;
    t->pfnCalcPrivateSchedulingGroupSize           = CalcSchedGrp0050;
    t->pfnCreateSchedulingGroup                    = CreateSchedGrp0050;
    t->pfnDestroySchedulingGroup                   = DestroySchedGrp0050;
}

VOID MaliD3D12FillCommandList3DTable0022(D3D12DDI_COMMAND_LIST_FUNCS_3D_0022 *t)
{
    if (!t) return;
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 base;
    MaliD3D12FillCommandList3DTable(&base);
    memcpy(t, &base, sizeof(base));
    t->pfnResourceBarrier        = CmdListBarrier0022;
    t->pfnClearRootArguments     = CmdListClearRootArgs;
    t->pfnAtomicCopyBufferRegion = base.pfnCopyBufferRegion;
}

VOID MaliD3D12FillCommandList3DTable0040(D3D12DDI_COMMAND_LIST_FUNCS_3D_0040 *t)
{
    if (!t) return;
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0022 t22;
    MaliD3D12FillCommandList3DTable0022(&t22);
    memset(t, 0, sizeof(*t));
    memcpy(t, &t22, sizeof(t22));
    t->pfnResetCommandList                = CmdListReset0040;
    t->pfnOMSetDepthBounds                = CmdListSetDepthBounds0025;
    t->pfnSetSamplePositions              = CmdListSetSamplePos0027;
    t->pfnResourceResolveSubresourceRegion = CmdListResolveRegion0027;
    t->pfnSetProtectedResourceSession     = CmdListSetProtSession0030;
    t->pfnWriteBufferImmediate            = CmdListWriteBufImm0032;
    t->pfnSetViewInstanceMask             = CmdListSetViewInstMask0033;
}
