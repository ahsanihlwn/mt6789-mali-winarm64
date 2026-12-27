/* SPDX-License-Identifier: MIT */
/*
 * d3d12_adapter.c - OpenAdapter12 entry point, DDI version/capability reporting,
 * and modular DDI table dispatch for ARM Mali-G57 MC2 (Valhall v9, JM).
 */
#include "d3d12_modules.h"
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

static HRESULT APIENTRY MaliD3D12CloseAdapter(D3D12DDI_HADAPTER hAdapter)
{
    MaliD3D12Adapter *ad = (MaliD3D12Adapter *)hAdapter.pDrvPrivate;
    if (!ad)
        return S_OK;
    if (ad->bridge) {
        MaliGpuBridgeDestroy(ad->bridge);
        ad->bridge = NULL;
    }
    free(ad);
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12GetSupportedVersions(
    D3D12DDI_HADAPTER hAdapter, UINT32 *puEntries, UINT64 *pSupportedVersions)
{
    static const UINT64 kVersions[] = {
        D3D12DDI_SUPPORTED_0050,
        D3D12DDI_SUPPORTED_0022,
        D3D12DDI_SUPPORTED_0003
    };
    const UINT32 total = (UINT32)(sizeof(kVersions) / sizeof(kVersions[0]));
    (void)hAdapter;
    if (!puEntries)
        return E_INVALIDARG;
    if (!pSupportedVersions) {
        *puEntries = total;
        return S_OK;
    }
    if (*puEntries < total) {
        *puEntries = total;
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }
    memcpy(pSupportedVersions, kVersions, sizeof(kVersions));
    *puEntries = total;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12GetCaps(
    D3D12DDI_HADAPTER hAdapter, CONST D3D12DDIARG_GETCAPS *pCaps)
{
    MaliD3D12Adapter *ad = (MaliD3D12Adapter *)hAdapter.pDrvPrivate;
    if (!ad || !pCaps || !pCaps->pData)
        return E_INVALIDARG;

    switch (pCaps->Type) {
    case D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE:
        if (pCaps->DataSize < sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS))
            return E_INVALIDARG;
        {
            /* Mali-G57 MC2 on MT6789 is UMA with non-cache-coherent WC aperture. */
            D3D12DDI_MEMORY_ARCHITECTURE_CAPS *m =
                (D3D12DDI_MEMORY_ARCHITECTURE_CAPS *)pCaps->pData;
            m->UMA = TRUE;
            m->IOCoherent = FALSE;
            m->CacheCoherent = FALSE;
        }
        return S_OK;

    case D3D12DDICAPS_TYPE_ARCHITECTURE_INFO:
        if (pCaps->DataSize < sizeof(D3D12DDI_ARCHITECTURE_INFO_DATA))
            return E_INVALIDARG;
        {
            D3D12DDI_ARCHITECTURE_INFO_DATA *a =
                (D3D12DDI_ARCHITECTURE_INFO_DATA *)pCaps->pData;
            a->TileBasedDeferredRenderer = TRUE;
        }
        return S_OK;

    case D3D12DDICAPS_TYPE_GPUVA_CAPS:
        if (pCaps->DataSize < sizeof(D3D12DDI_GPUVA_CAPS_0004))
            return E_INVALIDARG;
        {
            D3D12DDI_GPUVA_CAPS_0004 *v = (D3D12DDI_GPUVA_CAPS_0004 *)pCaps->pData;
            v->MaxGPUVirtualAddressBitsPerResource =
                ad->gpu_props.gpu_va_bits ? ad->gpu_props.gpu_va_bits : MALI_GPU_VA_BITS;
        }
        return S_OK;

    case D3D12DDICAPS_TYPE_SHADER:
        if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0042)) {
            D3D12DDI_SHADER_CAPS_0042 *s = (D3D12DDI_SHADER_CAPS_0042 *)pCaps->pData;
            memset(s, 0, sizeof(*s));
            s->MinPrecision     = D3D12DDI_SHADER_MIN_PRECISION_16_BIT;
            s->DoubleOps        = FALSE;
            s->WaveOps          = TRUE;
            s->WaveLaneCountMin = 16u; /* Mali-G57 Valhall v9 16-wide warps */
            s->WaveLaneCountMax = 16u;
            s->TotalLaneCount   = 32u; /* 2 shader cores x 16 lanes */
            s->Int64Ops         = TRUE;
            s->Native16BitOps   = TRUE; /* Valhall native FP16/INT16 ALU (DirectML ready) */
            return S_OK;
        }
        if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0015)) {
            D3D12DDI_SHADER_CAPS_0015 *s = (D3D12DDI_SHADER_CAPS_0015 *)pCaps->pData;
            memset(s, 0, sizeof(*s));
            s->MinPrecision     = D3D12DDI_SHADER_MIN_PRECISION_16_BIT;
            s->WaveOps          = TRUE;
            s->WaveLaneCountMin = 16u;
            s->WaveLaneCountMax = 16u;
            s->TotalLaneCount   = 32u;
            s->Int64Ops         = TRUE;
            return S_OK;
        }
        if (pCaps->DataSize < sizeof(D3D12DDI_SHADER_CAPS_0003))
            return E_INVALIDARG;
        {
            D3D12DDI_SHADER_CAPS_0003 *s = (D3D12DDI_SHADER_CAPS_0003 *)pCaps->pData;
            memset(s, 0, sizeof(*s));
            s->MinPrecision = D3D12DDI_SHADER_MIN_PRECISION_16_BIT;
            s->Doubles = FALSE;
        }
        return S_OK;

    case D3D12DDICAPS_TYPE_D3D12_OPTIONS:
        if (pCaps->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0041)) {
            D3D12DDI_D3D12_OPTIONS_DATA_0041 *o = (D3D12DDI_D3D12_OPTIONS_DATA_0041 *)pCaps->pData;
            memset(o, 0, sizeof(*o));
            o->ResourceBindingTier = D3D12DDI_RESOURCE_BINDING_TIER_2;
            o->ResourceHeapTier    = D3D12DDI_RESOURCE_HEAP_TIER_2;
            o->TiledResourcesTier  = D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED;
            o->ConservativeRasterizationTier = D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
            o->CrossNodeSharingTier = D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
            return S_OK;
        }
        if (pCaps->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0025)) {
            D3D12DDI_D3D12_OPTIONS_DATA_0025 *o = (D3D12DDI_D3D12_OPTIONS_DATA_0025 *)pCaps->pData;
            memset(o, 0, sizeof(*o));
            o->ResourceBindingTier = D3D12DDI_RESOURCE_BINDING_TIER_2;
            o->ResourceHeapTier    = D3D12DDI_RESOURCE_HEAP_TIER_2;
            o->TiledResourcesTier  = D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED;
            o->ConservativeRasterizationTier = D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
            o->CrossNodeSharingTier = D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
            return S_OK;
        }
        if (pCaps->DataSize < sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003))
            return E_INVALIDARG;
        {
            D3D12DDI_D3D12_OPTIONS_DATA_0003 *o =
                (D3D12DDI_D3D12_OPTIONS_DATA_0003 *)pCaps->pData;
            memset(o, 0, sizeof(*o));
            o->ResourceBindingTier = D3D12DDI_RESOURCE_BINDING_TIER_2;
            o->ConservativeRasterizationTier =
                D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
            o->TiledResourcesTier = D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED;
            o->CrossNodeSharingTier = D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
            o->ResourceHeapTier = D3D12DDI_RESOURCE_HEAP_TIER_2;
        }
        return S_OK;

    case D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS:
        if (pCaps->DataSize < sizeof(D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050))
            return E_INVALIDARG;
        ((D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050 *)pCaps->pData)->ComputeQueuesPer3DQueue = 0u;
        return S_OK;

    case D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES:
        memset(pCaps->pData, 0, pCaps->DataSize);
        return S_OK;

    case D3D12DDICAPS_TYPE_3DPIPELINESUPPORT:
        if (pCaps->DataSize < sizeof(D3D12DDI_3DPIPELINELEVEL))
            return E_INVALIDARG;
        *(D3D12DDI_3DPIPELINELEVEL *)pCaps->pData = D3D12DDI_3DPIPELINELEVEL_12_0;
        return S_OK;

    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT:
        if (pCaps->DataSize >= sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001)) {
            D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 *tl =
                (D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 *)pCaps->pData;
            memset(tl, 0, sizeof(*tl));
            tl->SupportsRowMajorTexture = TRUE;
            return S_OK;
        }
        if (pCaps->DataSize >= sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS)) {
            D3D12DDI_TEXTURE_LAYOUT_CAPS *tl = (D3D12DDI_TEXTURE_LAYOUT_CAPS *)pCaps->pData;
            memset(tl, 0, sizeof(*tl));
            return S_OK;
        }
        return E_INVALIDARG;

    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS:
        if (pCaps->DataSize < sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS))
            return E_INVALIDARG;
        {
            D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *rm =
                (D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *)pCaps->pData;
            memset(rm, 0, sizeof(*rm));
            rm->SubCaps[0].MaxElementSize = 16u;
            rm->SubCaps[0].BaseOffsetAlignment = 64u;
            rm->SubCaps[0].PitchAlignment = 64u;
            rm->SubCaps[0].DepthPitchAlignment = 64u;
            rm->SubCaps[1] = rm->SubCaps[0];
        }
        return S_OK;

    default:
        return E_NOTIMPL;
    }
}

static HRESULT APIENTRY MaliD3D12GetOptionalDDITables(
    D3D12DDI_HADAPTER hAdapter, UINT32 *puEntries, D3D12DDI_TABLE_REQUEST *pRequests)
{
    (void)hAdapter;
    (void)pRequests;
    if (!puEntries)
        return E_INVALIDARG;
    *puEntries = 0u;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12FillDDITable(
    D3D12DDI_HADAPTER hAdapter, D3D12DDI_TABLE_TYPE tableType,
    VOID *pTable, SIZE_T tableSize, UINT ddiVersion, D3D12DDI_HRTTABLE hRTTable)
{
    (void)hAdapter;
    (void)ddiVersion;
    (void)hRTTable;
    if (!pTable || tableSize == 0u)
        return E_INVALIDARG;

    switch (tableType) {
    case D3D12DDI_TABLE_TYPE_DEVICE_CORE:
        if (tableSize >= sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0050)) {
            MaliD3D12FillDeviceCoreTable0050((D3D12DDI_DEVICE_FUNCS_CORE_0050 *)pTable);
            return S_OK;
        }
        if (tableSize >= sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0022)) {
            MaliD3D12FillDeviceCoreTable0022((D3D12DDI_DEVICE_FUNCS_CORE_0022 *)pTable);
            return S_OK;
        }
        if (tableSize < sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0003))
            return E_INVALIDARG;
        MaliD3D12FillDeviceCoreTable((D3D12DDI_DEVICE_FUNCS_CORE_0003 *)pTable);
        return S_OK;

    case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D:
        if (tableSize >= sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0040)) {
            MaliD3D12FillCommandList3DTable0040((D3D12DDI_COMMAND_LIST_FUNCS_3D_0040 *)pTable);
            return S_OK;
        }
        if (tableSize >= sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0022)) {
            MaliD3D12FillCommandList3DTable0022((D3D12DDI_COMMAND_LIST_FUNCS_3D_0022 *)pTable);
            return S_OK;
        }
        if (tableSize < sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0003))
            return E_INVALIDARG;
        MaliD3D12FillCommandList3DTable((D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 *)pTable);
        return S_OK;

    case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D:
        if (tableSize < sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001))
            return E_INVALIDARG;
        MaliD3D12FillCommandQueueCoreTable((D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *)pTable);
        return S_OK;

    case D3D12DDI_TABLE_TYPE_DXGI:
        return MaliD3D12FillDxgiTable(pTable, tableSize);

    default:
        return E_NOTIMPL;
    }
}

HRESULT APIENTRY OpenAdapter12(D3D12DDIARG_OPENADAPTER *pOpen)
{
    if (!pOpen || !pOpen->pAdapterFuncs)
        return E_INVALIDARG;

    MaliD3D12Adapter *ad = (MaliD3D12Adapter *)calloc(1u, sizeof(*ad));
    if (!ad)
        return E_OUTOFMEMORY;

    ad->rt_adapter = pOpen->hRTAdapter;
    if (pOpen->pAdapterCallbacks)
        ad->callbacks = *pOpen->pAdapterCallbacks;

    ad->bridge = MaliGpuBridgeCreate(MaliGpuBridgeGetDefaultBackend());
    if (!ad->bridge) {
        free(ad);
        return DXGI_ERROR_UNSUPPORTED;
    }
    MaliGpuBridgeGetProps(ad->bridge, &ad->gpu_props);
    MaliWddmRuntimeQueryScanout(pOpen->hRTAdapter.handle, pOpen->pAdapterCallbacks, &ad->scanout);

    pOpen->hAdapter.pDrvPrivate = ad;
    pOpen->pAdapterFuncs->pfnCalcPrivateDeviceSize = MaliD3D12CalcPrivateDeviceSize;
    pOpen->pAdapterFuncs->pfnCreateDevice          = MaliD3D12CreateDevice;
    pOpen->pAdapterFuncs->pfnCloseAdapter          = MaliD3D12CloseAdapter;
    pOpen->pAdapterFuncs->pfnGetSupportedVersions  = MaliD3D12GetSupportedVersions;
    pOpen->pAdapterFuncs->pfnGetCaps               = MaliD3D12GetCaps;
    pOpen->pAdapterFuncs->pfnGetOptionalDDITables  = MaliD3D12GetOptionalDDITables;
    pOpen->pAdapterFuncs->pfnFillDDITable          = MaliD3D12FillDDITable;
    pOpen->pAdapterFuncs->pfnDestroyDevice         = MaliD3D12DestroyDevice;
    return S_OK;
}
