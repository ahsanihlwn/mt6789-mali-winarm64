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

static void D3D12TraceAppendU32(char *buf, size_t cap, size_t *pos, const char *prefix, uint64_t val, int hex)
{
    while (prefix && *prefix && *pos + 1u < cap)
        buf[(*pos)++] = *prefix++;
    char tmp[24];
    size_t n = 0u;
    if (hex) {
        static const char kHex[] = "0123456789ABCDEF";
        do { tmp[n++] = kHex[val & 0xFu]; val >>= 4; } while (val && n < sizeof(tmp));
    } else {
        do { tmp[n++] = (char)('0' + (val % 10u)); val /= 10u; } while (val && n < sizeof(tmp));
    }
    while (n > 0u && *pos + 1u < cap)
        buf[(*pos)++] = tmp[--n];
}

static void D3D12TraceLog(const char *tag, uint64_t a, uint64_t b, uint64_t c, HRESULT hr)
{
    char env[8];
    if (GetEnvironmentVariableA("MALI_D3D12_TRACE", env, (DWORD)sizeof(env)) == 0u || env[0] == '0')
        return;
    char line[192];
    size_t pos = 0u;
    D3D12TraceAppendU32(line, sizeof(line), &pos, tag, a, 0);
    D3D12TraceAppendU32(line, sizeof(line), &pos, " b=", b, 0);
    D3D12TraceAppendU32(line, sizeof(line), &pos, " c=0x", c, 1);
    D3D12TraceAppendU32(line, sizeof(line), &pos, " hr=0x", (uint32_t)hr, 1);
    if (pos + 2u < sizeof(line)) { line[pos++] = '\r'; line[pos++] = '\n'; }
    HANDLE hf = CreateFileA("C:\\Temp\\mali_d3d12_trace.log", FILE_APPEND_DATA,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD wr = 0u;
        WriteFile(hf, line, (DWORD)pos, &wr, NULL);
        CloseHandle(hf);
    }
}

static HRESULT APIENTRY MaliD3D12GetCaps(
    D3D12DDI_HADAPTER hAdapter, CONST D3D12DDIARG_GETCAPS *pCaps)
{
    MaliD3D12Adapter *ad = (MaliD3D12Adapter *)hAdapter.pDrvPrivate;
    if (!ad || !pCaps || !pCaps->pData)
        return E_INVALIDARG;

    HRESULT hr = S_OK;
    switch (pCaps->Type) {
    case D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE:
        if (pCaps->DataSize < sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS)) {
            hr = E_INVALIDARG; break;
        }
        {
            /* Mali-G57 MC2 on MT6789 is UMA with non-cache-coherent WC aperture. */
            D3D12DDI_MEMORY_ARCHITECTURE_CAPS *m =
                (D3D12DDI_MEMORY_ARCHITECTURE_CAPS *)pCaps->pData;
            m->UMA = TRUE;
            m->IOCoherent = FALSE;
            m->CacheCoherent = FALSE;
        }
        break;

    case D3D12DDICAPS_TYPE_ARCHITECTURE_INFO:
        if (pCaps->DataSize < sizeof(D3D12DDI_ARCHITECTURE_INFO_DATA)) {
            hr = E_INVALIDARG; break;
        }
        {
            D3D12DDI_ARCHITECTURE_INFO_DATA *a =
                (D3D12DDI_ARCHITECTURE_INFO_DATA *)pCaps->pData;
            a->TileBasedDeferredRenderer = TRUE;
        }
        break;

    case D3D12DDICAPS_TYPE_GPUVA_CAPS:
        if (pCaps->DataSize < sizeof(D3D12DDI_GPUVA_CAPS_0004)) {
            hr = E_INVALIDARG; break;
        }
        {
            D3D12DDI_GPUVA_CAPS_0004 *v = (D3D12DDI_GPUVA_CAPS_0004 *)pCaps->pData;
            v->MaxGPUVirtualAddressBitsPerResource =
                ad->gpu_props.gpu_va_bits ? ad->gpu_props.gpu_va_bits : MALI_GPU_VA_BITS;
        }
        break;

    case D3D12DDICAPS_TYPE_SHADER:
        memset(pCaps->pData, 0, pCaps->DataSize);
        if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0042)) {
            D3D12DDI_SHADER_CAPS_0042 *s = (D3D12DDI_SHADER_CAPS_0042 *)pCaps->pData;
            s->MinPrecision     = D3D12DDI_SHADER_MIN_PRECISION_16_BIT;
            s->DoubleOps        = FALSE;
            s->WaveOps          = TRUE;
            s->WaveLaneCountMin = 16u; /* Mali-G57 Valhall v9 16-wide warps */
            s->WaveLaneCountMax = 16u;
            s->TotalLaneCount   = 32u; /* 2 shader cores x 16 lanes */
            s->Int64Ops         = TRUE;
            s->Native16BitOps   = TRUE; /* Valhall native FP16/INT16 ALU (DirectML ready) */
        } else if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0015)) {
            D3D12DDI_SHADER_CAPS_0015 *s = (D3D12DDI_SHADER_CAPS_0015 *)pCaps->pData;
            s->MinPrecision     = D3D12DDI_SHADER_MIN_PRECISION_16_BIT;
            s->WaveOps          = TRUE;
            s->WaveLaneCountMin = 16u;
            s->WaveLaneCountMax = 16u;
            s->TotalLaneCount   = 32u;
            s->Int64Ops         = TRUE;
        } else if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0003)) {
            D3D12DDI_SHADER_CAPS_0003 *s = (D3D12DDI_SHADER_CAPS_0003 *)pCaps->pData;
            s->MinPrecision = D3D12DDI_SHADER_MIN_PRECISION_16_BIT;
            s->Doubles = FALSE;
        } else {
            hr = E_INVALIDARG;
        }
        break;

    case D3D12DDICAPS_TYPE_0011_SHADER_MODELS:
        if (pCaps->DataSize < sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011)) {
            hr = E_INVALIDARG; break;
        }
        {
            D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *sm =
                (D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *)pCaps->pData;
            if (!sm->pNumShaderModelsSupported) {
                hr = E_INVALIDARG; break;
            }
            if (!sm->pShaderModelsSupported) {
                *sm->pNumShaderModelsSupported = 1u;
            } else if (*sm->pNumShaderModelsSupported < 1u) {
                *sm->pNumShaderModelsSupported = 1u;
                hr = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
            } else {
                sm->pShaderModelsSupported[0] = D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011;
                *sm->pNumShaderModelsSupported = 1u;
            }
        }
        break;

    case D3D12DDICAPS_TYPE_D3D12_OPTIONS:
        memset(pCaps->pData, 0, pCaps->DataSize);
        if (pCaps->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0041)) {
            D3D12DDI_D3D12_OPTIONS_DATA_0041 *o = (D3D12DDI_D3D12_OPTIONS_DATA_0041 *)pCaps->pData;
            o->ResourceBindingTier = D3D12DDI_RESOURCE_BINDING_TIER_2;
            o->ResourceHeapTier    = D3D12DDI_RESOURCE_HEAP_TIER_2;
            o->TiledResourcesTier  = D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED;
            o->ConservativeRasterizationTier = D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
            o->CrossNodeSharingTier = D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
        } else if (pCaps->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0025)) {
            D3D12DDI_D3D12_OPTIONS_DATA_0025 *o = (D3D12DDI_D3D12_OPTIONS_DATA_0025 *)pCaps->pData;
            o->ResourceBindingTier = D3D12DDI_RESOURCE_BINDING_TIER_2;
            o->ResourceHeapTier    = D3D12DDI_RESOURCE_HEAP_TIER_2;
            o->TiledResourcesTier  = D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED;
            o->ConservativeRasterizationTier = D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
            o->CrossNodeSharingTier = D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
        } else if (pCaps->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003)) {
            D3D12DDI_D3D12_OPTIONS_DATA_0003 *o = (D3D12DDI_D3D12_OPTIONS_DATA_0003 *)pCaps->pData;
            o->ResourceBindingTier = D3D12DDI_RESOURCE_BINDING_TIER_2;
            o->ConservativeRasterizationTier = D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
            o->TiledResourcesTier = D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED;
            o->CrossNodeSharingTier = D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
            o->ResourceHeapTier = D3D12DDI_RESOURCE_HEAP_TIER_2;
        } else {
            hr = E_INVALIDARG;
        }
        break;

    case D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS:
        if (pCaps->DataSize < sizeof(D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050)) {
            hr = E_INVALIDARG; break;
        }
        ((D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050 *)pCaps->pData)->ComputeQueuesPer3DQueue = 0u;
        break;

    case D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES:
    case D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY:
    case D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN:
    case D3D12DDICAPS_TYPE_SWIZZLE_PATTERN:
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1:
    case D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM:
    case D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS:
    case D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT:
        memset(pCaps->pData, 0, pCaps->DataSize);
        break;

    case D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT:
        if (pCaps->DataSize < sizeof(D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030)) {
            hr = E_INVALIDARG; break;
        }
        ((D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030 *)pCaps->pData)->Support =
            D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_FLAG_0030_NONE;
        break;

    case D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY:
        if (pCaps->DataSize < sizeof(BOOL)) {
            hr = E_INVALIDARG; break;
        }
        *(BOOL *)pCaps->pData = FALSE;
        break;

    case D3D12DDICAPS_TYPE_3DPIPELINESUPPORT:
        if (pCaps->DataSize < sizeof(D3D12DDI_3DPIPELINELEVEL)) {
            hr = E_INVALIDARG; break;
        }
        *(D3D12DDI_3DPIPELINELEVEL *)pCaps->pData = D3D12DDI_3DPIPELINELEVEL_12_0;
        break;

    case D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT:
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT:
        memset(pCaps->pData, 0, pCaps->DataSize);
        if (pCaps->pInfo != NULL) {
            break;
        }
        if (pCaps->DataSize >= sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0026)) {
            D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 *tl =
                (D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 *)pCaps->pData;
            tl->SupportsRowMajorTexture = TRUE;
        } else if (pCaps->DataSize >= sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001)) {
            D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 *tl =
                (D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 *)pCaps->pData;
            tl->SupportsRowMajorTexture = TRUE;
        } else if (pCaps->DataSize < sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS)) {
            hr = E_INVALIDARG;
        }
        break;

    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS:
        if (pCaps->DataSize < sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS)) {
            hr = E_INVALIDARG; break;
        }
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
        break;

    default:
        hr = E_NOTIMPL;
        break;
    }

    D3D12TraceLog("GetCaps type=", (uint64_t)pCaps->Type, (uint64_t)pCaps->DataSize,
                  (uint64_t)(uintptr_t)pCaps->pInfo, hr);
    return hr;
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

static HRESULT APIENTRY MaliD3D12GetSupportedExtendedFeatures(
    D3D12DDI_HDEVICE hDevice, UINT32 *puFeatures, D3D12DDI_FEATURE_0020 *pFeatures)
{
    (void)hDevice;
    (void)pFeatures;
    if (!puFeatures)
        return E_INVALIDARG;
    *puFeatures = 0u;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12GetSupportedExtendedFeatureVersions(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_FEATURE_0020 feature,
    UINT32 *puFeatureVersions, UINT32 *pFeatureVersions)
{
    (void)hDevice;
    (void)feature;
    (void)pFeatureVersions;
    if (!puFeatureVersions)
        return E_INVALIDARG;
    *puFeatureVersions = 0u;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12EnableExtendedFeature(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_FEATURE_0020 feature, UINT32 featureVersion)
{
    (void)hDevice;
    (void)feature;
    (void)featureVersion;
    return E_NOTIMPL;
}

static HRESULT APIENTRY MaliD3D12SetExtendedFeatureCallbacks(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_TABLE_TYPE table,
    const void *pTable, SIZE_T tableSize)
{
    (void)hDevice;
    (void)table;
    (void)pTable;
    (void)tableSize;
    return S_OK;
}

static HRESULT APIENTRY MaliD3D12FillDDITable(
    D3D12DDI_HADAPTER hAdapter, D3D12DDI_TABLE_TYPE tableType,
    VOID *pTable, SIZE_T tableSize, UINT ddiVersion, D3D12DDI_HRTTABLE hRTTable)
{
    (void)hAdapter;
    (void)hRTTable;
    if (!pTable || tableSize == 0u)
        return E_INVALIDARG;

    HRESULT hr = S_OK;
    switch (tableType) {
    case D3D12DDI_TABLE_TYPE_DEVICE_CORE:
        if (tableSize >= sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0050)) {
            MaliD3D12FillDeviceCoreTable0050((D3D12DDI_DEVICE_FUNCS_CORE_0050 *)pTable);
        } else if (tableSize >= sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0022)) {
            MaliD3D12FillDeviceCoreTable0022((D3D12DDI_DEVICE_FUNCS_CORE_0022 *)pTable);
        } else if (tableSize >= sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0003)) {
            MaliD3D12FillDeviceCoreTable((D3D12DDI_DEVICE_FUNCS_CORE_0003 *)pTable);
        } else {
            hr = E_INVALIDARG;
        }
        break;

    case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D:
        if (tableSize >= sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0040)) {
            MaliD3D12FillCommandList3DTable0040((D3D12DDI_COMMAND_LIST_FUNCS_3D_0040 *)pTable);
        } else if (tableSize >= sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0022)) {
            MaliD3D12FillCommandList3DTable0022((D3D12DDI_COMMAND_LIST_FUNCS_3D_0022 *)pTable);
        } else if (tableSize >= sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0003)) {
            MaliD3D12FillCommandList3DTable((D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 *)pTable);
        } else {
            hr = E_INVALIDARG;
        }
        break;

    case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D:
        if (tableSize < sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001)) {
            hr = E_INVALIDARG;
        } else {
            MaliD3D12FillCommandQueueCoreTable((D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *)pTable);
        }
        break;

    case D3D12DDI_TABLE_TYPE_DXGI:
        hr = MaliD3D12FillDxgiTable(pTable, tableSize);
        break;

    case D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES:
        if (tableSize >= sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0021)) {
            D3D12DDI_EXTENDED_FEATURES_FUNCS_0021 *ef =
                (D3D12DDI_EXTENDED_FEATURES_FUNCS_0021 *)pTable;
            ef->pfnGetSupportedExtendedFeatures        = MaliD3D12GetSupportedExtendedFeatures;
            ef->pfnGetSupportedExtendedFeatureVersions = MaliD3D12GetSupportedExtendedFeatureVersions;
            ef->pfnEnableExtendedFeature               = MaliD3D12EnableExtendedFeature;
            ef->pfnSetExtendedFeatureCallbacks         = MaliD3D12SetExtendedFeatureCallbacks;
        } else if (tableSize >= sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0020)) {
            D3D12DDI_EXTENDED_FEATURES_FUNCS_0020 *ef =
                (D3D12DDI_EXTENDED_FEATURES_FUNCS_0020 *)pTable;
            ef->pfnGetSupportedExtendedFeatures        = MaliD3D12GetSupportedExtendedFeatures;
            ef->pfnGetSupportedExtendedFeatureVersions = MaliD3D12GetSupportedExtendedFeatureVersions;
            ef->pfnEnableExtendedFeature               = MaliD3D12EnableExtendedFeature;
        } else {
            hr = E_INVALIDARG;
        }
        break;

    default:
        hr = E_NOTIMPL;
        break;
    }

    D3D12TraceLog("FillDDITable type=", (uint64_t)tableType, (uint64_t)tableSize,
                  (uint64_t)ddiVersion, hr);
    return hr;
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

    /* Never invoke MaliGpuBridgeCreate(AUTO) inside OpenAdapter12: AUTO calls
     * MaliPanvkProbeRuntime() -> LoadLibrary(RennsProject_arm_mali_vk.dll) while
     * d3d12core holds its adapter lock, deadlocking Taskmgr.exe and WinUI apps. */
    MaliBridgeBackendKind backend = MaliGpuBridgeGetDefaultBackend();
    if (backend == MALI_BRIDGE_BACKEND_AUTO)
        backend = MALI_BRIDGE_BACKEND_WDDM_KMT;
    ad->bridge = MaliGpuBridgeCreate(backend);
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
