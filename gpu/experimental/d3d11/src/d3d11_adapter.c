/* SPDX-License-Identifier: MIT */
/*
 * d3d11_adapter.c - DLL entry point & D3D11 / D3D11.1 WDDM adapter handshake.
 *
 * Advertises Feature Level 11_0 and 11_1 (plus 10_0/10_1), Compute Shaders +
 * Structured/Raw buffers, Deferred Contexts / Command Lists, TBDR, UMA, and
 * 40-bit GPU VA backed by the shared Mali-G57 GPU bridge.
 */
#include "d3d11_modules.h"
#include <stdlib.h>
#include <string.h>

static const UINT64 g_d3d11_supported_versions[] = {
    D3D11_0_DDI_SUPPORTED,
    D3D11_0_7_DDI_SUPPORTED,
    D3D11_1_DDI_SUPPORTED,
    D3DWDDM1_3_DDI_SUPPORTED,
    D3DWDDM2_0_DDI_SUPPORTED
};

static HRESULT APIENTRY MaliD3D11CloseAdapter(D3D10DDI_HADAPTER hAdapter)
{
    MaliD3D11Adapter *adapter = D3D11CastAdapter(hAdapter);
    if (!adapter)
        return E_INVALIDARG;
    if (adapter->bridge) {
        MaliGpuBridgeDestroy(adapter->bridge);
        adapter->bridge = NULL;
    }
    free(adapter);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11GetSupportedVersions(D3D10DDI_HADAPTER hAdapter,
                                                      UINT32 *puEntries,
                                                      UINT64 *pSupportedVersions)
{
    (void)hAdapter;
    if (!puEntries)
        return E_INVALIDARG;
    const UINT32 count = (UINT32)(sizeof(g_d3d11_supported_versions) / sizeof(g_d3d11_supported_versions[0]));
    if (pSupportedVersions && *puEntries < count)
        return E_OUTOFMEMORY;
    *puEntries = count;
    if (pSupportedVersions)
        memcpy(pSupportedVersions, g_d3d11_supported_versions, sizeof(g_d3d11_supported_versions));
    return S_OK;
}

static HRESULT APIENTRY MaliD3D11GetCaps(D3D10DDI_HADAPTER hAdapter,
                                         const D3D10_2DDIARG_GETCAPS *pData)
{
    (void)hAdapter;
    if (!pData || (!pData->pData && pData->DataSize))
        return E_INVALIDARG;
    if (pData->pData && pData->DataSize)
        memset(pData->pData, 0, pData->DataSize);

    switch ((UINT)pData->Type) {
    case D3D11DDICAPS_THREADING:
        if (pData->DataSize >= sizeof(D3D11DDI_THREADING_CAPS)) {
            D3D11DDI_THREADING_CAPS *tc = (D3D11DDI_THREADING_CAPS *)pData->pData;
            tc->Caps = D3D11DDICAPS_FREETHREADED | D3D11DDICAPS_COMMANDLISTS_BUILD_2;
        }
        return S_OK;
    case D3D11DDICAPS_SHADER:
        if (pData->DataSize >= sizeof(D3D11DDI_SHADER_CAPS)) {
            ((D3D11DDI_SHADER_CAPS *)pData->pData)->Caps =
                D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X;
        }
        return S_OK;
    case D3D11DDICAPS_3DPIPELINESUPPORT:
        if (pData->DataSize >= sizeof(D3D11DDI_3DPIPELINESUPPORT_CAPS)) {
            UINT caps = D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_0) |
                        D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_1) |
                        D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0) |
                        D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_11_1);
            ((D3D11DDI_3DPIPELINESUPPORT_CAPS *)pData->pData)->Caps = caps;
        }
        return S_OK;
    case D3D11_1DDICAPS_D3D11_OPTIONS:
        if (pData->DataSize >= sizeof(D3D11_1DDI_D3D11_OPTIONS_DATA)) {
            D3D11_1DDI_D3D11_OPTIONS_DATA *o = (D3D11_1DDI_D3D11_OPTIONS_DATA *)pData->pData;
            o->OutputMergerLogicOp = FALSE;
            o->AssignDebugBinarySupport = TRUE;
        }
        return S_OK;
    case D3D11_1DDICAPS_ARCHITECTURE_INFO:
        if (pData->DataSize >= sizeof(D3D11_1DDI_ARCHITECTURE_INFO_DATA)) {
            ((D3D11_1DDI_ARCHITECTURE_INFO_DATA *)pData->pData)->TileBasedDeferredRenderer = TRUE;
        }
        return S_OK;
    case D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE:
        if (pData->DataSize >= sizeof(D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS)) {
            D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS *m =
                (D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS *)pData->pData;
            m->UMA = TRUE;
            m->CacheCoherent = FALSE;
        }
        return S_OK;
    case 153u: /* D3DWDDM2_0DDICAPS_GPUVA_CAPS */
        if (pData->DataSize >= sizeof(UINT))
            *(UINT *)pData->pData = 40u;
        return S_OK;
    default:
        return S_OK;
    }
}

HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *pOpenData)
{
    if (!pOpenData || !pOpenData->pAdapterFuncs_2)
        return E_INVALIDARG;

    MaliD3D11Adapter *adapter = (MaliD3D11Adapter *)calloc(1, sizeof(*adapter));
    if (!adapter)
        return E_OUTOFMEMORY;

    adapter->rt_adapter = pOpenData->hRTAdapter;
    adapter->interface_version = pOpenData->Interface;
    adapter->runtime_version = pOpenData->Version;
    if (pOpenData->pAdapterCallbacks)
        adapter->callbacks = *pOpenData->pAdapterCallbacks;

    adapter->bridge = MaliGpuBridgeCreate(MALI_BRIDGE_BACKEND_AUTO);
    if (!adapter->bridge) {
        free(adapter);
        return E_FAIL;
    }
    MaliGpuBridgeGetProps(adapter->bridge, &adapter->gpu_props);
    MaliWddmRuntimeQueryScanout(pOpenData->hRTAdapter.handle, pOpenData->pAdapterCallbacks, &adapter->scanout);

    pOpenData->hAdapter.pDrvPrivate = adapter;
    pOpenData->pAdapterFuncs_2->pfnCalcPrivateDeviceSize = MaliD3D11CalcPrivateDeviceSize;
    pOpenData->pAdapterFuncs_2->pfnCreateDevice = MaliD3D11CreateDevice;
    pOpenData->pAdapterFuncs_2->pfnCloseAdapter = MaliD3D11CloseAdapter;
    pOpenData->pAdapterFuncs_2->pfnGetSupportedVersions = MaliD3D11GetSupportedVersions;
    pOpenData->pAdapterFuncs_2->pfnGetCaps = MaliD3D11GetCaps;
    return S_OK;
}

#ifndef MALI_EXP_STATIC_LINK
BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(hinst);
    return TRUE;
}
#endif
