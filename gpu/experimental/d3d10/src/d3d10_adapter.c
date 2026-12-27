/* SPDX-License-Identifier: MIT */
/*
 * d3d10_adapter.c - DLL entry point & D3D10/10.1 WDDM adapter handshake.
 */
#include "d3d10_modules.h"
#include <stdlib.h>
#include <string.h>

static const UINT64 g_d3d10_supported_versions[] = {
    D3D10_0_DDI_SUPPORTED,
    D3D10_0_x_DDI_SUPPORTED,
    D3D10_0_7_DDI_SUPPORTED,
    D3D10_1_DDI_SUPPORTED,
    D3D10_1_x_DDI_SUPPORTED,
    D3D10_1_7_DDI_SUPPORTED
};

static HRESULT APIENTRY MaliD3D10CloseAdapter(D3D10DDI_HADAPTER hAdapter)
{
    MaliD3D10Adapter *adapter = D3D10CastAdapter(hAdapter);
    if (!adapter)
        return E_INVALIDARG;
    if (adapter->bridge) {
        MaliGpuBridgeDestroy(adapter->bridge);
        adapter->bridge = NULL;
    }
    free(adapter);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D10GetSupportedVersions(D3D10DDI_HADAPTER hAdapter,
                                                      UINT32 *puEntries,
                                                      UINT64 *pSupportedVersions)
{
    (void)hAdapter;
    if (!puEntries)
        return E_INVALIDARG;
    const UINT32 count = (UINT32)(sizeof(g_d3d10_supported_versions) / sizeof(g_d3d10_supported_versions[0]));
    if (pSupportedVersions && *puEntries < count)
        return E_OUTOFMEMORY;
    *puEntries = count;
    if (pSupportedVersions)
        memcpy(pSupportedVersions, g_d3d10_supported_versions, sizeof(g_d3d10_supported_versions));
    return S_OK;
}

static HRESULT APIENTRY MaliD3D10GetCaps(D3D10DDI_HADAPTER hAdapter,
                                         const D3D10_2DDIARG_GETCAPS *pData)
{
    (void)hAdapter;
    if (!pData || (!pData->pData && pData->DataSize))
        return E_INVALIDARG;
    if (pData->pData && pData->DataSize)
        memset(pData->pData, 0, pData->DataSize);

    switch ((UINT)pData->Type) {
    case D3D11DDICAPS_3DPIPELINESUPPORT:
        if (pData->DataSize >= sizeof(D3D11DDI_3DPIPELINESUPPORT_CAPS)) {
            UINT caps = D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_0) |
                        D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_1);
            ((D3D11DDI_3DPIPELINESUPPORT_CAPS *)pData->pData)->Caps = caps;
        }
        return S_OK;
    case 132u: /* D3D11_1DDICAPS_ARCHITECTURE_INFO */
        if (pData->DataSize >= sizeof(BOOL))
            *(BOOL *)pData->pData = TRUE; /* Mali-G57 TBDR */
        return S_OK;
    case 145u: /* D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE */
        if (pData->DataSize >= 2u * sizeof(BOOL)) {
            BOOL *mem = (BOOL *)pData->pData;
            mem[0] = TRUE;  /* UMA */
            mem[1] = FALSE; /* Non-cache-coherent WC aperture */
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

static HRESULT OpenAdapterInternal(D3D10DDIARG_OPENADAPTER *pOpenData, bool is_10_2)
{
    if (!pOpenData || !pOpenData->pAdapterFuncs)
        return E_INVALIDARG;

    MaliD3D10Adapter *adapter = (MaliD3D10Adapter *)calloc(1, sizeof(*adapter));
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
    if (is_10_2 && pOpenData->pAdapterFuncs_2) {
        pOpenData->pAdapterFuncs_2->pfnCalcPrivateDeviceSize = MaliD3D10CalcPrivateDeviceSize;
        pOpenData->pAdapterFuncs_2->pfnCreateDevice = MaliD3D10CreateDevice;
        pOpenData->pAdapterFuncs_2->pfnCloseAdapter = MaliD3D10CloseAdapter;
        pOpenData->pAdapterFuncs_2->pfnGetSupportedVersions = MaliD3D10GetSupportedVersions;
        pOpenData->pAdapterFuncs_2->pfnGetCaps = MaliD3D10GetCaps;
    } else {
        pOpenData->pAdapterFuncs->pfnCalcPrivateDeviceSize = MaliD3D10CalcPrivateDeviceSize;
        pOpenData->pAdapterFuncs->pfnCreateDevice = MaliD3D10CreateDevice;
        pOpenData->pAdapterFuncs->pfnCloseAdapter = MaliD3D10CloseAdapter;
    }
    return S_OK;
}

HRESULT APIENTRY OpenAdapter10(D3D10DDIARG_OPENADAPTER *pOpenData)
{
    if (!pOpenData)
        return E_INVALIDARG;
    switch (pOpenData->Interface) {
    case D3D10_0_DDI_INTERFACE_VERSION:
    case D3D10_0_x_DDI_INTERFACE_VERSION:
    case D3D10_0_7_DDI_INTERFACE_VERSION:
    case D3D10_1_DDI_INTERFACE_VERSION:
    case D3D10_1_x_DDI_INTERFACE_VERSION:
    case D3D10_1_7_DDI_INTERFACE_VERSION:
        break;
    default:
        return E_FAIL;
    }
    return OpenAdapterInternal(pOpenData, false);
}

HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *pOpenData)
{
    return OpenAdapterInternal(pOpenData, true);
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
