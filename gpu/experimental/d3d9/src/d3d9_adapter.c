/* SPDX-License-Identifier: MIT */
/*
 * d3d9_adapter.c - Direct3D 9 / 9Ex OpenAdapter entry point and Mali-G57 MC2
 * D3DCAPS9 / FormatOps capability reporting (100% native direct WDDM KMT).
 */
#include "d3d9_modules.h"
#include <stdlib.h>
#include <string.h>

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved)
{
    (void)hInst;
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(hInst);
    return TRUE;
}

uint32_t MaliD3D9FormatToDxgi(D3DDDIFORMAT fmt, uint32_t *out_bpp)
{
    uint32_t bpp = 4u, dxgi = 87u;
    switch (fmt) {
    case D3DDDIFMT_A8R8G8B8:    dxgi = 87u; bpp = 4u; break; /* B8G8R8A8_UNORM */
    case D3DDDIFMT_X8R8G8B8:    dxgi = 88u; bpp = 4u; break; /* B8G8R8X8_UNORM */
    case D3DDDIFMT_A8B8G8R8:    dxgi = 28u; bpp = 4u; break; /* R8G8B8A8_UNORM */
    case D3DDDIFMT_R5G6B5:      dxgi = 85u; bpp = 2u; break; /* B5G6R5_UNORM */
    case D3DDDIFMT_A2B10G10R10: dxgi = 24u; bpp = 4u; break; /* R10G10B10A2_UNORM */
    case D3DDDIFMT_A16B16G16R16F: dxgi = 10u; bpp = 8u; break;
    case D3DDDIFMT_R32F:        dxgi = 41u; bpp = 4u; break;
    case D3DDDIFMT_A32B32G32R32F: dxgi = 2u; bpp = 16u; break;
    case D3DDDIFMT_D16:         dxgi = 55u; bpp = 2u; break;
    case D3DDDIFMT_D24S8:
    case D3DDDIFMT_D24X8:       dxgi = 45u; bpp = 4u; break;
    case D3DDDIFMT_D32F_LOCKABLE: dxgi = 40u; bpp = 4u; break;
    case D3DDDIFMT_L8:
    case D3DDDIFMT_A8:          dxgi = 61u; bpp = 1u; break;
    default:                    dxgi = 87u; bpp = 4u; break;
    }
    if (out_bpp) *out_bpp = bpp;
    return dxgi;
}

static const FORMATOP kMaliD3D9Formats[] = {
    { D3DDDIFMT_X8R8G8B8, FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_VOLUMETEXTURE |
                          FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET |
                          FORMATOP_DISPLAYMODE | FORMATOP_3DACCELERATION | FORMATOP_OFFSCREENPLAIN |
                          FORMATOP_CONVERT_TO_ARGB | FORMATOP_SRGBREAD, 0u, 0u, 0u },
    { D3DDDIFMT_A8R8G8B8, FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_VOLUMETEXTURE |
                          FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET |
                          FORMATOP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET | FORMATOP_DISPLAYMODE |
                          FORMATOP_3DACCELERATION | FORMATOP_OFFSCREENPLAIN | FORMATOP_SRGBREAD, 0u, 0u, 0u },
    { D3DDDIFMT_A8B8G8R8, FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET |
                          FORMATOP_SAME_FORMAT_RENDERTARGET | FORMATOP_SRGBREAD, 0u, 0u, 0u },
    { D3DDDIFMT_R5G6B5,   FORMATOP_TEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET |
                          FORMATOP_SAME_FORMAT_RENDERTARGET | FORMATOP_DISPLAYMODE | FORMATOP_3DACCELERATION, 0u, 0u, 0u },
    { D3DDDIFMT_A2B10G10R10, FORMATOP_TEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET, 0u, 0u, 0u },
    { D3DDDIFMT_A16B16G16R16F, FORMATOP_TEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET, 0u, 0u, 0u },
    { D3DDDIFMT_R32F,     FORMATOP_TEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET, 0u, 0u, 0u },
    { D3DDDIFMT_D24S8,    FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH | FORMATOP_TEXTURE, 0u, 0u, 0u },
    { D3DDDIFMT_D24X8,    FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH, 0u, 0u, 0u },
    { D3DDDIFMT_D16,      FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH, 0u, 0u, 0u },
    { D3DDDIFMT_DXT1,     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_SRGBREAD, 0u, 0u, 0u },
    { D3DDDIFMT_DXT3,     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_SRGBREAD, 0u, 0u, 0u },
    { D3DDDIFMT_DXT5,     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_SRGBREAD, 0u, 0u, 0u }
};

static const D3DDDIQUERYTYPE kMaliD3D9Queries[] = {
    D3DDDIQUERYTYPE_EVENT,
    D3DDDIQUERYTYPE_OCCLUSION,
    D3DDDIQUERYTYPE_TIMESTAMP,
    D3DDDIQUERYTYPE_TIMESTAMPDISJOINT,
    D3DDDIQUERYTYPE_TIMESTAMPFREQ
};

static void FillD3D9Caps(D3DCAPS9 *c)
{
    memset(c, 0, sizeof(*c));
    c->DeviceType               = D3DDEVTYPE_HAL;
    c->Caps                     = D3DCAPS_READ_SCANLINE;
    c->Caps2                    = D3DCAPS2_DYNAMICTEXTURES | D3DCAPS2_FULLSCREENGAMMA | D3DCAPS2_CANAUTOGENMIPMAP;
    c->Caps3                    = D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD | D3DCAPS3_COPY_TO_VIDMEM | D3DCAPS3_COPY_TO_SYSTEMMEM;
    c->PresentationIntervals    = D3DPRESENT_INTERVAL_ONE | D3DPRESENT_INTERVAL_IMMEDIATE;
    c->DevCaps                  = D3DDEVCAPS_EXECUTESYSTEMMEMORY | D3DDEVCAPS_EXECUTEVIDEOMEMORY |
                                  D3DDEVCAPS_TLVERTEXSYSTEMMEMORY | D3DDEVCAPS_TLVERTEXVIDEOMEMORY |
                                  D3DDEVCAPS_TEXTUREVIDEOMEMORY | D3DDEVCAPS_DRAWPRIMTLVERTEX |
                                  D3DDEVCAPS_PUREDEVICE | D3DDEVCAPS_HWTRANSFORMANDLIGHT |
                                  D3DDEVCAPS_HWRASTERIZATION;
    c->PrimitiveMiscCaps        = D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW |
                                  D3DPMISCCAPS_CULLCCW | D3DPMISCCAPS_COLORWRITEENABLE |
                                  D3DPMISCCAPS_BLENDOP | D3DPMISCCAPS_INDEPENDENTWRITEMASKS |
                                  D3DPMISCCAPS_SEPARATEALPHABLEND | D3DPMISCCAPS_MRTINDEPENDENTBITDEPTHS;
    c->RasterCaps               = D3DPRASTERCAPS_DITHER | D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_SCISSORTEST |
                                  D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS | D3DPRASTERCAPS_DEPTHBIAS |
                                  D3DPRASTERCAPS_ANISOTROPY | D3DPRASTERCAPS_MIPMAPLODBIAS;
    c->ZCmpCaps                 = 0xFFu;
    c->AlphaCmpCaps             = 0xFFu;
    c->SrcBlendCaps             = 0x3FFFu;
    c->DestBlendCaps            = 0x3FFFu;
    c->ShadeCaps                = D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB |
                                  D3DPSHADECAPS_ALPHAGOURAUDBLEND | D3DPSHADECAPS_FOGGOURAUD;
    c->TextureCaps              = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA |
                                  D3DPTEXTURECAPS_MIPMAP | D3DPTEXTURECAPS_CUBEMAP | D3DPTEXTURECAPS_VOLUMEMAP;
    c->TextureFilterCaps        = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MINFANISOTROPIC |
                                  D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR |
                                  D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR;
    c->TextureAddressCaps       = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR | D3DPTADDRESSCAPS_CLAMP |
                                  D3DPTADDRESSCAPS_BORDER | D3DPTADDRESSCAPS_INDEPENDENTUV;
    c->MaxTextureWidth          = 16384u;
    c->MaxTextureHeight         = 16384u;
    c->MaxVolumeExtent          = 2048u;
    c->MaxTextureRepeat         = 8192u;
    c->MaxTextureAspectRatio    = 16384u;
    c->MaxAnisotropy            = 16u;
    c->MaxVertexW               = 1e10f;
    c->MaxTextureBlendStages    = 8u;
    c->MaxSimultaneousTextures  = 8u;
    c->MaxActiveLights          = 8u;
    c->MaxUserClipPlanes        = 6u;
    c->MaxVertexBlendMatrices   = 4u;
    c->MaxVertexBlendMatrixIndex = 255u;
    c->MaxPrimitiveCount        = 0x00FFFFFFu;
    c->MaxVertexIndex           = 0x00FFFFFFu;
    c->MaxStreams               = MALI_D3D9_MAX_STREAMS;
    c->MaxStreamStride          = 256u;
    c->VertexShaderVersion      = D3DVS_VERSION(3, 0);
    c->MaxVertexShaderConst     = MALI_D3D9_MAX_CONSTS;
    c->PixelShaderVersion       = D3DPS_VERSION(3, 0);
    c->PixelShader1xMaxValue    = 65504.0f;
    c->DevCaps2                 = D3DDEVCAPS2_STREAMOFFSET | D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES |
                                  D3DDEVCAPS2_VERTEXELEMENTSCANSHARESTREAMOFFSET;
    c->NumSimultaneousRTs       = MALI_D3D9_MAX_RTS;
    c->DeclTypes                = 0x3FFu;
    c->VS20Caps.Caps            = D3DVS20CAPS_PREDICATION;
    c->VS20Caps.DynamicFlowControlDepth = 24;
    c->VS20Caps.NumTemps        = 32;
    c->VS20Caps.StaticFlowControlDepth  = 4;
    c->PS20Caps.Caps            = D3DPS20CAPS_ARBITRARYSWIZZLE | D3DPS20CAPS_GRADIENTINSTRUCTIONS |
                                  D3DPS20CAPS_PREDICATION | D3DPS20CAPS_NODEPENDENTREADLIMIT |
                                  D3DPS20CAPS_NOTEXINSTRUCTIONLIMIT;
    c->PS20Caps.DynamicFlowControlDepth = 24;
    c->PS20Caps.NumTemps        = 32;
    c->PS20Caps.StaticFlowControlDepth  = 4;
    c->PS20Caps.NumInstructionSlots     = 512;
    c->MaxVShaderInstructionsExecuted   = 65535u;
    c->MaxPShaderInstructionsExecuted   = 65535u;
    c->MaxVertexShader30InstructionSlots = 512u;
    c->MaxPixelShader30InstructionSlots  = 512u;
}

static HRESULT APIENTRY MaliD3D9GetCaps(HANDLE hAdapter, CONST D3DDDIARG_GETCAPS *pCaps)
{
    MaliD3D9Adapter *ad = (MaliD3D9Adapter *)hAdapter;
    if (!ad || !pCaps || !pCaps->pData)
        return E_INVALIDARG;

    switch (pCaps->Type) {
    case D3DDDICAPS_GETFORMATCOUNT:
        if (pCaps->DataSize < sizeof(UINT)) return E_INVALIDARG;
        *(UINT *)pCaps->pData = (UINT)(sizeof(kMaliD3D9Formats) / sizeof(kMaliD3D9Formats[0]));
        return S_OK;

    case D3DDDICAPS_GETFORMATDATA:
        if (pCaps->DataSize < sizeof(kMaliD3D9Formats)) return E_INVALIDARG;
        memcpy(pCaps->pData, kMaliD3D9Formats, sizeof(kMaliD3D9Formats));
        return S_OK;

    case D3DDDICAPS_GETD3DQUERYCOUNT:
        if (pCaps->DataSize < sizeof(UINT)) return E_INVALIDARG;
        *(UINT *)pCaps->pData = (UINT)(sizeof(kMaliD3D9Queries) / sizeof(kMaliD3D9Queries[0]));
        return S_OK;

    case D3DDDICAPS_GETD3DQUERYDATA:
        if (pCaps->DataSize < sizeof(kMaliD3D9Queries)) return E_INVALIDARG;
        memcpy(pCaps->pData, kMaliD3D9Queries, sizeof(kMaliD3D9Queries));
        return S_OK;

    case D3DDDICAPS_GETMULTISAMPLEQUALITYLEVELS:
        if (pCaps->DataSize < sizeof(UINT)) return E_INVALIDARG;
        *(UINT *)pCaps->pData = 1u;
        return S_OK;

    case D3DDDICAPS_GETD3D9CAPS:
        if (pCaps->DataSize < sizeof(D3DCAPS9)) return E_INVALIDARG;
        FillD3D9Caps((D3DCAPS9 *)pCaps->pData);
        return S_OK;

    case D3DDDICAPS_GETDECODEGUIDCOUNT:
    case D3DDDICAPS_GETVIDEOPROCESSORDEVICEGUIDCOUNT:
    case D3DDDICAPS_GETEXTENSIONGUIDCOUNT:
        if (pCaps->DataSize < sizeof(UINT)) return E_INVALIDARG;
        *(UINT *)pCaps->pData = 0u;
        return S_OK;

    default:
        return E_NOTIMPL;
    }
}

static HRESULT APIENTRY MaliD3D9CloseAdapter(HANDLE hAdapter)
{
    MaliD3D9Adapter *ad = (MaliD3D9Adapter *)hAdapter;
    if (!ad) return S_OK;
    if (ad->bridge) {
        MaliGpuBridgeDestroy(ad->bridge);
        ad->bridge = NULL;
    }
    free(ad);
    return S_OK;
}

HRESULT APIENTRY OpenAdapter(D3DDDIARG_OPENADAPTER *pOpen)
{
    if (!pOpen || !pOpen->pAdapterFuncs)
        return E_INVALIDARG;

    MaliD3D9Adapter *ad = (MaliD3D9Adapter *)calloc(1u, sizeof(*ad));
    if (!ad) return E_OUTOFMEMORY;

    ad->rt_adapter = pOpen->hAdapter;
    if (pOpen->pAdapterCallbacks)
        ad->callbacks = *pOpen->pAdapterCallbacks;

    ad->bridge = MaliGpuBridgeCreate(MaliGpuBridgeGetDefaultBackend());
    if (!ad->bridge) {
        free(ad);
        return E_FAIL;
    }
    MaliGpuBridgeGetProps(ad->bridge, &ad->gpu_props);
    MaliWddmRuntimeQueryScanout(ad->rt_adapter, pOpen->pAdapterCallbacks, &ad->scanout);

    pOpen->hAdapter                    = (HANDLE)ad;
    pOpen->DriverVersion               = D3D_UMD_INTERFACE_VERSION;
    pOpen->pAdapterFuncs->pfnGetCaps       = MaliD3D9GetCaps;
    pOpen->pAdapterFuncs->pfnCreateDevice  = MaliD3D9CreateDevice;
    pOpen->pAdapterFuncs->pfnCloseAdapter  = MaliD3D9CloseAdapter;
    return S_OK;
}
