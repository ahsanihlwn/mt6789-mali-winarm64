/*
 * Adapter.c  -  WDDM Adapter callbacks (QueryAdapterInfo, CreateDevice, etc.)
 *
 * This is where the GPU advertises its capabilities to DXGI/OS.
 * Key: DXGK_QAITYPE_* queries must return correct data for Task Manager
 * to show "Mali-G57" with 3D/Compute engines.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ntddk.h>
#include <wdf.h>
#include "mtk_wddm.h"
#include "mtk_wddm_soc.h"
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
#include "mali_job_root.h"
#endif

/* External reference to global device context from Driver.c */
extern MTK_WDDM_DEVICE_EXTENSION *g_pDeviceContext;

#ifdef _M_ARM64
NTKERNELAPI UCHAR *NTAPI PsGetProcessImageFileName(_In_ PEPROCESS Process);
#endif

/* ------------------------------------------------------------------ */
/* Helper: Initialize Adapter Capabilities (DXGK_DRIVERCAPS)           */
/* ------------------------------------------------------------------ */
static VOID MtkWddmInitDriverCaps(_Inout_ DXGK_DRIVERCAPS *pCaps)
{
    RtlZeroMemory(pCaps, sizeof(DXGK_DRIVERCAPS));
    pCaps->HighestAcceptableAddress.QuadPart = MALI_WDDM_MAX_PA;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    pCaps->MaxAllocationListSlotId = DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
    pCaps->MaxQueuedFlipOnVSync = 1u;
#endif
    /* WDDM requires this flag for render-only drivers as well. StartDevice
     * exposes zero VidPn sources and children on the Mali render adapter. */
    pCaps->FlipCaps.FlipOnVSyncMmIo = TRUE;

    /* The queue can discard pending packets at the running packet boundary. */
    pCaps->SchedulingCaps.MultiEngineAware = TRUE;
    pCaps->SchedulingCaps.VSyncPowerSaveAware = FALSE;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WIN8)
    pCaps->SchedulingCaps.PreemptionAware = TRUE;
    pCaps->SchedulingCaps.NoDmaPatching = TRUE;
    pCaps->SchedulingCaps.CancelCommandAware = FALSE;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_0)
    pCaps->SchedulingCaps.No64BitAtomics = FALSE;
    pCaps->SchedulingCaps.LowIrqlPreemptCommand = FALSE;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    /* Allow VidSch to pre-queue multiple command packets per node into
     * Engine.Pending[] (64 slots) so back-to-back DWM/game jobs launch
     * without waiting for a full VidSch roundtrip between every batch. */
    pCaps->SchedulingCaps.HwQueuePacketCap = 8;
#endif

    /* DXGK_VIDMMCAPS - Memory management capabilities */
    pCaps->MemoryManagementCaps.OutOfOrderLock = TRUE;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WIN7)
    pCaps->MemoryManagementCaps.DedicatedPagingEngine = FALSE;
    pCaps->MemoryManagementCaps.PagingEngineCanSwizzle = FALSE;
    pCaps->MemoryManagementCaps.SectionBackedPrimary = FALSE;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM1_3)
    pCaps->MemoryManagementCaps.CrossAdapterResource = FALSE;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_0)
    pCaps->MemoryManagementCaps.VirtualAddressingSupported = TRUE;
    pCaps->MemoryManagementCaps.GpuMmuSupported = TRUE;
    pCaps->MemoryManagementCaps.IoMmuSupported = FALSE;
    pCaps->MemoryManagementCaps.ReplicateGdiContent = FALSE;
    pCaps->MemoryManagementCaps.NonCpuVisiblePrimary = FALSE;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_2)
    pCaps->MemoryManagementCaps.ParavirtualizationSupported = FALSE;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_4)
    pCaps->MemoryManagementCaps.IoMmuSecureModeSupported = FALSE;
    pCaps->MemoryManagementCaps.DisableSelfRefreshVRAMInS3 = FALSE;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_7)
    pCaps->MemoryManagementCaps.IoMmuSecureModeRequired = FALSE;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_9)
    pCaps->MemoryManagementCaps.MapAperture2Supported = FALSE;
    pCaps->MemoryManagementCaps.CrossAdapterResourceTexture = FALSE;
    pCaps->MemoryManagementCaps.CrossAdapterResourceScanout = FALSE;
#endif

    /* DXGK_GPUENGINETOPOLOGY - Engine topology */
    pCaps->GpuEngineTopology.NbAsymetricProcessingNodes = MTK_WDDM_NODE_COUNT;

    /* WDDM Version.
     * 2.9 is deliberate: 3.x would make Dxgkrnl ask for DDI sets this
     * render-only bring-up driver does not implement yet (dirty-bit tracking,
     * segment5, MMU enumerate, native fence, ...). 2.9 is still modern enough
     * for Task Manager and CASO later. */
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_9)
    pCaps->WDDMVersion = DXGKDDI_WDDMv2_9;
#elif (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WIN7)
    pCaps->WDDMVersion = DXGKDDI_WDDMv2_0;
#endif

    /* WDDM 2.0+ boolean capabilities */
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WIN8)
    pCaps->SupportNonVGA = TRUE;
    pCaps->SupportSmoothRotation = TRUE;
    pCaps->SupportPerEngineTDR = FALSE;  /* no DxgkDdiResetEngine stub */
    pCaps->SupportDirectFlip = FALSE;    /* Render-only */
    pCaps->SupportMultiPlaneOverlay = FALSE;
    pCaps->SupportRuntimePowerManagement = FALSE;  /* 0 power components */
    pCaps->SupportSurpriseRemovalInHibernation = FALSE;
#endif

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM1_3)
    pCaps->HybridDiscrete = FALSE;
    pCaps->MaxOverlayPlanes = 0;
#endif

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_0)
    pCaps->HybridIntegrated = FALSE;
    pCaps->SupportSurpriseRemoval = FALSE;
#endif

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_1)
    pCaps->SupportMultiPlaneOverlayImmediateFlip = FALSE;
    pCaps->CursorScaledWithMultiPlaneOverlayPlane0 = FALSE;
    pCaps->HybridAcpiChainingRequired = FALSE;
    pCaps->MaxQueuedMultiPlaneOverlayFlipVSync = 0;
#endif

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_4)
    pCaps->MiscCaps.SupportContextlessPresent = FALSE;
    pCaps->MiscCaps.Detachable = FALSE;
    /*
     * FALSE is essential: VirtualGpuOnly=TRUE tells Dxgkrnl this is a synthetic
     * adapter (like the Basic Render Driver), so Task Manager hides it.
     */
    pCaps->MiscCaps.VirtualGpuOnly = FALSE;
    pCaps->MiscCaps.ComputeOnly = FALSE;    /* We have 3D too */
#endif

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_8)
    pCaps->MiscCaps.NoHybridDiscreteDListDllSupport = TRUE;
#endif

    pCaps->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    pCaps->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
}

/* ------------------------------------------------------------------ */
/* Helper: Initialize GPU MMU Caps                                      */
/* ------------------------------------------------------------------ */
static VOID MtkWddmInitGpuMmuCaps(_In_ const MTK_WDDM_SOC_DESC *pSoc, _Out_ DXGK_GPUMMUCAPS *pMmuCaps)
{
    RtlZeroMemory(pMmuCaps, sizeof(DXGK_GPUMMUCAPS));

    pMmuCaps->VirtualAddressBitCount = pSoc->PageTable.VaBits;
    pMmuCaps->PageTableLevelCount = pSoc->PageTable.Levels;
    pMmuCaps->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
    pMmuCaps->ReadOnlyMemorySupported = TRUE;
    pMmuCaps->NoExecuteMemorySupported = TRUE;
    pMmuCaps->ExplicitPageTableInvalidation = TRUE;
    pMmuCaps->PageTableUpdateRequireAddressSpaceIdle = TRUE;
}

/* ------------------------------------------------------------------ */
/* Internal adapter pointer accessor                                    */
/* ------------------------------------------------------------------ */
NTSTATUS MtkWddmAdapterInitialize(
    _In_ MTK_WDDM_DEVICE_EXTENSION *DevExt,
    _In_ const MTK_WDDM_SOC_DESC *pSocDesc)
{
    MTK_WDDM_ADAPTER *pAdapter;
    PPHYSICAL_MEMORY_RANGE ranges;
    const UINT64 maxAddress = MALI_WDDM_MAX_PA + 1;

    if (!DevExt || !pSocDesc) {
        return STATUS_INVALID_PARAMETER;
    }

    ranges = MmGetPhysicalMemoryRangesEx2(NULL, 0);
    if (!ranges)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (PPHYSICAL_MEMORY_RANGE range = ranges; range->NumberOfBytes.QuadPart; ++range) {
        UINT64 base = range->BaseAddress.QuadPart;
        if (base < maxAddress)
            DevExt->GpuAccessibleRam += min((UINT64)range->NumberOfBytes.QuadPart,
                                          maxAddress - base);
    }
    ExFreePool(ranges);
    if (!DevExt->GpuAccessibleRam)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    pAdapter = &DevExt->Adapter;
    RtlZeroMemory(pAdapter, sizeof(*pAdapter));
    pAdapter->pSocDesc = pSocDesc;
    pAdapter->WdfDevice = DevExt;   /* legacy name: now the DXGK device context */

    MtkWddmInitDriverCaps(&pAdapter->DriverCaps);
    pAdapter->DriverCaps.ApertureSegmentCommitLimit = DevExt->GpuAccessibleRam;
    MtkWddmInitGpuMmuCaps(pSocDesc, &pAdapter->GpuMmuCaps);

    /* Older code paths still cast KmdInterface to MTK_WDDM_ADAPTER. */
    DevExt->KmdInterface = pAdapter;

    DbgPrint("MaliWddm: Adapter initialized - %s, %u engines, %u segments\n",
             pSocDesc->Name, pSocDesc->EngineCount, pSocDesc->SegmentCount);
    return STATUS_SUCCESS;
}

static MTK_WDDM_ADAPTER *MtkWddmGetAdapter(VOID)
{
    if (!g_pDeviceContext) {
        return NULL;
    }
    return &g_pDeviceContext->Adapter;
}

/* ------------------------------------------------------------------ */
/* DxgkQueryAdapterInfo - THE KEY FOR TASK MANAGER DETECTION           */
/* ------------------------------------------------------------------ */
NTSTATUS MtkWddmAdapterQueryAdapterInfo(
    _In_opt_ PVOID DeviceContext,
    _In_ const DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo
)
{
    const MTK_WDDM_DEVICE_EXTENSION *device = DeviceContext;
    const MTK_WDDM_ADAPTER *pAdapter;

    if (!device || !pQueryAdapterInfo || !pQueryAdapterInfo->pOutputData)
        return STATUS_INVALID_PARAMETER;
    pAdapter = &device->Adapter;

    switch (pQueryAdapterInfo->Type) {
        case DXGKQAITYPE_UMDRIVERPRIVATE:
        {
            /* Return the UMD<->KMD interface version + private data */
            DXGK_UMD_DRIVER_PRIVATE_DATA *pData = (DXGK_UMD_DRIVER_PRIVATE_DATA*)pQueryAdapterInfo->pOutputData;
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_UMD_DRIVER_PRIVATE_DATA)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            pData->Version = MTK_WDDM_UMD_KMD_INTERFACE_VERSION;
            pData->Size = sizeof(MTK_WDDM_UMD_KMD_INTERFACE);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
            if (pQueryAdapterInfo->OutputDataSize >= sizeof(MALI_WDDM_UMD_PRIVATE_INFO)) {
                MALI_WDDM_UMD_PRIVATE_INFO *info = pQueryAdapterInfo->pOutputData;
                RtlZeroMemory(&info->ScanoutMagic, sizeof(*info) - FIELD_OFFSET(MALI_WDDM_UMD_PRIVATE_INFO, ScanoutMagic));
                if (MaliWddmPrimaryModeReady(device) && device->DisplayMode && device->Scanout &&
                    device->Scanout->DsiInterruptOwned && !InterlockedCompareExchange(&device->Scanout->Stopping, 0, 0)) {
                    const MALI_WDDM_PRIMARY_MODE *mode = &device->PrimaryMode;
                    info->Size = sizeof(*info);
                    info->ScanoutMagic = MALI_WDDM_SCANOUT_INFO_MAGIC;
                    info->Width = mode->Width;
                    info->Height = mode->Height;
                    info->Pitch = mode->Pitch;
                    info->RefreshNumerator = mode->RefreshRate.Numerator;
                    info->RefreshDenominator = mode->RefreshRate.Denominator;
                }
            }
#endif
            DbgPrint("MaliWddm: QueryAdapterInfo - UMDriverPrivate (version %u)\n", pData->Version);
            break;
        }

        case DXGKQAITYPE_DRIVERCAPS:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DRIVERCAPS)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlCopyMemory(pQueryAdapterInfo->pOutputData, &pAdapter->DriverCaps, sizeof(DXGK_DRIVERCAPS));
#ifndef MALI_WDDM_DIRECT_DISPLAY_CONTROL
            if (MaliWddmPrimaryModeReady(device)) {
                DXGK_DRIVERCAPS *caps = pQueryAdapterInfo->pOutputData;
                caps->MemoryManagementCaps.SectionBackedPrimary = TRUE;
            }
#endif
            DbgPrint("MaliWddm: QueryAdapterInfo - DriverCaps\n");
            break;
        }

        case DXGKQAITYPE_GPUMMUCAPS:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_GPUMMUCAPS)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlCopyMemory(pQueryAdapterInfo->pOutputData, &pAdapter->GpuMmuCaps, sizeof(DXGK_GPUMMUCAPS));
            DbgPrint("MaliWddm: QueryAdapterInfo - GpuMmuCaps\n");
            break;
        }

#if defined(MALI_WDDM_DISPLAY_CONTROL) && DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_0
        case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DISPLAY_DRIVERCAPS_EXTENSION))
                return STATUS_BUFFER_TOO_SMALL;

            /* The fixed SDR panel uses a mode-specific primary and has no
             * secure display, virtual modes, HDR, or virtual refresh rate. */
            DXGK_DISPLAY_DRIVERCAPS_EXTENSION *caps = pQueryAdapterInfo->pOutputData;
            caps->Value = 0;
            break;
        }
#endif

#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3
        case DXGKQAITYPE_DISPLAYID_DESCRIPTOR:
        {
#ifdef MALI_WDDM_DISPLAY_CONTROL
            if (!device->DisplayMode)
                return STATUS_NOT_IMPLEMENTED;
            if (!pQueryAdapterInfo->pInputData ||
                pQueryAdapterInfo->InputDataSize < sizeof(DXGK_QUERYDISPLAYIDIN) ||
                pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_QUERYDISPLAYIDOUT))
                return STATUS_INVALID_PARAMETER;

            const DXGK_QUERYDISPLAYIDIN *request = pQueryAdapterInfo->pInputData;
            if (request->TargetId != device->DisplayMode->TargetId)
                return STATUS_INVALID_PARAMETER;

            /* The fixed DSI panel supplies its timing through VidPn. */
            DXGK_QUERYDISPLAYIDOUT *descriptor = pQueryAdapterInfo->pOutputData;
            descriptor->Length = 0;
#endif
            return STATUS_NOT_IMPLEMENTED;
        }
#endif

        case DXGKQAITYPE_QUERYSEGMENT:
        case DXGKQAITYPE_QUERYSEGMENT2:
        case DXGKQAITYPE_QUERYSEGMENT3:
            return STATUS_NOT_SUPPORTED;

        case DXGKQAITYPE_QUERYSEGMENT4:
        {
            const DXGK_QUERYSEGMENTIN4 *in = pQueryAdapterInfo->pInputData;
            DXGK_QUERYSEGMENTOUT4 *out = pQueryAdapterInfo->pOutputData;
            DXGK_SEGMENTDESCRIPTOR4 *segment;
#ifdef MALI_WDDM_DIRECT_SEGMENT_PROBE
            const BOOLEAN scanout = device->DirectSegmentCpu != NULL;
#else
            const BOOLEAN scanout = MaliWddmPrimaryModeReady(device);
#endif

            if (!in || pQueryAdapterInfo->InputDataSize < sizeof(*in) ||
                pQueryAdapterInfo->OutputDataSize < sizeof(out->NbSegment))
                return STATUS_BUFFER_TOO_SMALL;
            if (in->PhysicalAdapterIndex)
                return STATUS_INVALID_PARAMETER;

            /* Windows defines only NbSegment on the first query. */
            const UINT count = scanout ? 2u : 1u;
            if (!out->NbSegment) {
                out->NbSegment = count;
                return STATUS_SUCCESS;
            }
            if (pQueryAdapterInfo->OutputDataSize < sizeof(*out))
                return STATUS_BUFFER_TOO_SMALL;
            if (out->NbSegment != count || !out->pSegmentDescriptor)
                return STATUS_INVALID_PARAMETER;
            if (out->SegmentDescriptorStride < sizeof(*segment))
                return STATUS_BUFFER_TOO_SMALL;

            /* VidMm uses this aperture ID for pageable system allocations.
             * The GPU accesses them through its per-process 4 KiB tables. */
            segment = (DXGK_SEGMENTDESCRIPTOR4 *)out->pSegmentDescriptor;
            RtlZeroMemory(segment, sizeof(*segment));
            segment->Flags.Aperture = TRUE;
            segment->Flags.LocalBudgetGroup = TRUE;
            segment->Size = device->GpuAccessibleRam;
            segment->CommitLimit = device->GpuAccessibleRam;
            if (scanout) {
                segment = (DXGK_SEGMENTDESCRIPTOR4 *)(out->pSegmentDescriptor + out->SegmentDescriptorStride);
                RtlZeroMemory(segment, sizeof(*segment));
#ifdef MALI_WDDM_DIRECT_MEMORY
                segment->Flags.CpuVisible = TRUE;
                segment->Flags.PopulatedFromSystemMemory = TRUE;
                segment->Flags.LocalBudgetGroup = TRUE;
                segment->BaseAddress = device->DirectSegmentAddress;
                segment->CpuTranslatedAddress = device->DirectSegmentAddress;
                segment->Size = MALI_WDDM_DIRECT_SEGMENT_BYTES;
#else
                segment->Flags.Aperture = TRUE;
                segment->Flags.LocalBudgetGroup = TRUE;
                segment->BaseAddress.QuadPart = device->PrimaryMode.ApertureBase;
                segment->Size = device->PrimaryMode.ApertureBytes;
                segment->CommitLimit = segment->Size;
#endif
            }
            /* CPU page table maintenance emits no GPU paging DMA. Keep its
             * bookkeeping buffer in contiguous system memory. */
            out->PagingBufferSegmentId = 0;
            out->PagingBufferSize = PAGE_SIZE;
#ifdef MALI_WDDM_PAGING_COPY
            out->PagingBufferPrivateDataSize = sizeof(MALI_WDDM_COPY_PACKET);
#else
            out->PagingBufferPrivateDataSize = 0;
#endif
            return STATUS_SUCCESS;
        }

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM3_2)
        case DXGKQAITYPE_QUERYSEGMENTCOUNT:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(UINT32)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            *(PUINT32)pQueryAdapterInfo->pOutputData = pAdapter->pSocDesc->SegmentCount +
                (MaliWddmPrimaryModeReady(device) ? 1u : 0u);
            break;
        }
#endif

        /* Power management: advertise no F0/F1 components. This keeps the
         * OS from waiting for DxgkDdiSetPowerComponentFState callbacks that a
         * render-only bring-up driver intentionally does not implement. */
        case DXGKQAITYPE_NUMPOWERCOMPONENTS:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(UINT32)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            *(PUINT32)pQueryAdapterInfo->pOutputData = 0;
            break;
        }

        case DXGKQAITYPE_POWERCOMPONENTINFO:
        case DXGKQAITYPE_POWERCOMPONENTPSTATEINFO:
            return STATUS_NOT_SUPPORTED;

        case DXGKQAITYPE_PREFERREDGPUNODE:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(UINT32)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            *(PUINT32)pQueryAdapterInfo->pOutputData = MTK_WDDM_NODE_3D;
            break;
        }

        case DXGKQAITYPE_HISTORYBUFFERPRECISION:
        {
            DXGKARG_HISTORYBUFFERPRECISION *precision = pQueryAdapterInfo->pOutputData;
            const UINT nodes = pAdapter->DriverCaps.GpuEngineTopology.NbAsymetricProcessingNodes;
            const UINT bytes = nodes * sizeof(*precision);

            if (!precision || pQueryAdapterInfo->OutputDataSize < bytes) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            for (UINT node = 0; node < nodes; ++node) {
                precision[node].PrecisionBits = MALI_WDDM_TIMESTAMP_BITS;
            }
            break;
        }

        case DXGKQAITYPE_SEGMENTMEMORYSTATE:
        {
            DXGK_QUERYSEGMENTMEMORYSTATE *pState =
                (DXGK_QUERYSEGMENTMEMORYSTATE*)pQueryAdapterInfo->pOutputData;
            if (pQueryAdapterInfo->OutputDataSize < sizeof(*pState)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            pState->NumInvalidMemoryRanges = 0;
            pState->pMemoryRanges = NULL;
            break;
        }

        case DXGKQAITYPE_FRAMEBUFFERSAVESIZE:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(ULONGLONG)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            *(PULONGLONG)pQueryAdapterInfo->pOutputData = 0;
            break;
        }

        case DXGKQAITYPE_HARDWARERESERVEDRANGES:
        {
            DXGK_HARDWARERESERVEDRANGES *pRanges =
                (DXGK_HARDWARERESERVEDRANGES*)pQueryAdapterInfo->pOutputData;
            if (pQueryAdapterInfo->OutputDataSize < sizeof(*pRanges)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlZeroMemory(pRanges, sizeof(*pRanges));
            pRanges->NumRanges = 0;
            pRanges->pPhysicalRanges = NULL;
            break;
        }

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_4)
        case DXGKQAITYPE_NODEPERFDATA:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_NODE_PERFDATA))
                return STATUS_BUFFER_TOO_SMALL;
            if (pQueryAdapterInfo->pInputData &&
                pQueryAdapterInfo->InputDataSize >= sizeof(UINT32) &&
                *(const UINT32 *)pQueryAdapterInfo->pInputData >= MTK_WDDM_NODE_COUNT)
                return STATUS_INVALID_PARAMETER;

            DXGK_NODE_PERFDATA *pPerf = (DXGK_NODE_PERFDATA *)pQueryAdapterInfo->pOutputData;
            RtlZeroMemory(pPerf, sizeof(*pPerf));
#ifdef MALI_WDDM_MT6789_DVFS
            pPerf->Frequency = (ULONGLONG)MaliMt6789DvfsGetLiveHz(device);
            pPerf->Voltage = MaliMt6789DvfsGetLiveRailMv(device);
#else
            pPerf->Voltage = 850u;
#endif
            pPerf->MaxFrequency = 990000000ULL;
            pPerf->MaxFrequencyOC = 1100000000ULL;
            pPerf->VoltageMax = 850u;
            pPerf->VoltageMaxOC = 900u;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_5)
            pPerf->MaxTransitionLatency = 1000ULL; /* 100 us FHCTL hop */
#endif
            break;
        }

        case DXGKQAITYPE_ADAPTERPERFDATA:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_ADAPTER_PERFDATA))
                return STATUS_BUFFER_TOO_SMALL;
            if (pQueryAdapterInfo->pInputData &&
                pQueryAdapterInfo->InputDataSize >= sizeof(UINT32) &&
                *(const UINT32 *)pQueryAdapterInfo->pInputData != 0u)
                return STATUS_INVALID_PARAMETER;

            DXGK_ADAPTER_PERFDATA *pPerf = (DXGK_ADAPTER_PERFDATA *)pQueryAdapterInfo->pOutputData;
            RtlZeroMemory(pPerf, sizeof(*pPerf));
            /* MT6789 LPDDR4X-4266 unified memory clock (2133 MHz bus = 4266 MT/s).
             * MemoryBandwidth and PCIEBandwidth remain 0 because WDDM defines them
             * as cumulative live transfer byte counters rather than static caps. */
            pPerf->MemoryFrequency = 2133000000ULL;
            pPerf->MaxMemoryFrequency = 2133000000ULL;
            pPerf->MaxMemoryFrequencyOC = 2133000000ULL;
#ifdef MALI_WDDM_MT6789_DVFS
            pPerf->Temperature = MaliMt6789DvfsGetLiveTempDeciC(device);
#endif
            break;
        }

        case DXGKQAITYPE_ADAPTERPERFDATA_CAPS:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_ADAPTER_PERFDATACAPS))
                return STATUS_BUFFER_TOO_SMALL;
            if (pQueryAdapterInfo->pInputData &&
                pQueryAdapterInfo->InputDataSize >= sizeof(UINT32) &&
                *(const UINT32 *)pQueryAdapterInfo->pInputData != 0u)
                return STATUS_INVALID_PARAMETER;

            DXGK_ADAPTER_PERFDATACAPS *pCaps = (DXGK_ADAPTER_PERFDATACAPS *)pQueryAdapterInfo->pOutputData;
            RtlZeroMemory(pCaps, sizeof(*pCaps));
            /* Dual-16-bit LPDDR4X-4266 peak memory bandwidth: 4 B * 4266.67 MT/s = 17.06 GB/s. */
            pCaps->MaxMemoryBandwidth = 17066666667ULL;
            pCaps->TemperatureWarning = 750u; /* 75.0 C throttle warning */
            pCaps->TemperatureMax = 850u;     /* 85.0 C thermal limit */
            break;
        }

        case DXGKQAITYPE_GPUVERSION:
        {
            DXGK_GPUVERSION *pVersion = (DXGK_GPUVERSION*)pQueryAdapterInfo->pOutputData;
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_GPUVERSION)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlZeroMemory(pVersion, sizeof(*pVersion));
            RtlCopyMemory(pVersion->BiosVersion, L"MT6789", sizeof(L"MT6789"));
            RtlCopyMemory(pVersion->GpuArchitecture, L"Mali-G57 MC2 Valhall",
                          sizeof(L"Mali-G57 MC2 Valhall"));
            break;
        }
#endif

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_6)
        case DXGKQAITYPE_GPUPCAPS:
        {
            /* No GPU partitioning / live migration / hot driver update. */
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_GPUPCAPS)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlZeroMemory(pQueryAdapterInfo->pOutputData, sizeof(DXGK_GPUPCAPS));
            break;
        }

        case DXGKQAITYPE_SCANOUT_CAPS:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_QUERY_SCANOUT_CAPS_OUT)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            DXGK_QUERY_SCANOUT_CAPS_OUT *pOut =
                (DXGK_QUERY_SCANOUT_CAPS_OUT*)pQueryAdapterInfo->pOutputData;
            RtlZeroMemory(pOut, sizeof(*pOut));
            pOut->Caps = 0;  /* render-only: no scan-out on this adapter */
            break;
        }

        case DXGKQAITYPE_QUERYTARGETGAMMACAPS:
            return STATUS_NOT_IMPLEMENTED;
#endif

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_9)
        case DXGKQAITYPE_PHYSICAL_MEMORY_CAPS:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_PHYSICAL_MEMORY_CAPS)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            DXGK_PHYSICAL_MEMORY_CAPS *pCaps =
                (DXGK_PHYSICAL_MEMORY_CAPS*)pQueryAdapterInfo->pOutputData;
            RtlZeroMemory(pCaps, sizeof(*pCaps));
            pCaps->HighestVisibleAddress.QuadPart = MALI_WDDM_MAX_PA;
            break;
        }

        case DXGKQAITYPE_IOMMU_CAPS:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_IOMMU_CAPS)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlZeroMemory(pQueryAdapterInfo->pOutputData, sizeof(DXGK_IOMMU_CAPS));
            break;
        }
#endif

        case DXGKQAITYPE_PAGETABLELEVELDESC:
        {
            const DXGK_QUERYPAGETABLELEVELDESCIN *in = pQueryAdapterInfo->pInputData;
            DXGK_PAGE_TABLE_LEVEL_DESC *out = pQueryAdapterInfo->pOutputData;

            if (!in || !out || pQueryAdapterInfo->InputDataSize < sizeof(*in) ||
                pQueryAdapterInfo->OutputDataSize < sizeof(*out)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            if (in->PhysicalAdapterIndex || in->LevelIndex >= pAdapter->pSocDesc->PageTable.Levels) {
                return STATUS_INVALID_PARAMETER;
            }

            RtlZeroMemory(out, sizeof(*out));
            out->PageTableIndexBitCount = 9;
            out->PageTableSizeInBytes = pAdapter->pSocDesc->PageTable.PageSize;
            out->PageTableAlignmentInBytes = pAdapter->pSocDesc->PageTable.PageSize;
            break;
        }

        case DXGKQAITYPE_PHYSICALADAPTERCAPS:
        {
            /* Physical adapter capabilities */
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_PHYSICALADAPTERCAPS)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            if (!device->DxgkInterface.DeviceHandle) {
                return STATUS_DEVICE_NOT_READY;
            }
            DXGK_PHYSICALADAPTERCAPS *pPhysCaps = pQueryAdapterInfo->pOutputData;
            RtlZeroMemory(pPhysCaps, sizeof(*pPhysCaps));
            pPhysCaps->DxgkPhysicalAdapterHandle = device->DxgkInterface.DeviceHandle;
            pPhysCaps->NumExecutionNodes = MTK_WDDM_NODE_COUNT;
            pPhysCaps->PagingNodeIndex = 0;
            pPhysCaps->Flags.GpuMmuSupported = TRUE;
            pPhysCaps->Flags.IoMmuSupported = FALSE;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_1)
            pPhysCaps->VPRPagingNode = 0;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_7)
            pPhysCaps->VirtualCopyNodeIndex = 0;
#endif
            DbgPrint("MaliWddm: QueryAdapterInfo - PhysicalAdapterCaps\n");
            break;
        }

        case DXGKQAITYPE_WDDMDEVICECAPS:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_WDDMDEVICECAPS)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            DXGK_WDDMDEVICECAPS *pWddmCaps = (DXGK_WDDMDEVICECAPS*)pQueryAdapterInfo->pOutputData;
            RtlZeroMemory(pWddmCaps, sizeof(*pWddmCaps));
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_9)
            pWddmCaps->WDDMVersion = DXGKDDI_WDDMv2_9;
#else
            pWddmCaps->WDDMVersion = DXGKDDI_WDDMv2_0;
#endif
            DbgPrint("MaliWddm: QueryAdapterInfo - WddmDeviceCaps\n");
            break;
        }

        case DXGKQAITYPE_DEVICE_TYPE_CAPS:
        {
            /* This is an integrated/render-only adapter, not a discrete card.
             * Writing 0x1 here used to set Discrete=TRUE, which is wrong for
             * Task Manager's adapter classification. */
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DEVICE_TYPE_CAPS)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            DXGK_DEVICE_TYPE_CAPS *pTypeCaps = (DXGK_DEVICE_TYPE_CAPS*)pQueryAdapterInfo->pOutputData;
            RtlZeroMemory(pTypeCaps, sizeof(*pTypeCaps));
            pTypeCaps->Discrete = 0;
            pTypeCaps->Detachable = 0;
            break;
        }

        case DXGKQAITYPE_64BITONLYCAPS:
        {
            /* Advertise WoW64 (32-bit x86) UMD support alongside native ARM64. */
            if (pQueryAdapterInfo->OutputDataSize < sizeof(UINT32)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            *(PUINT32)pQueryAdapterInfo->pOutputData = 0;
            break;
        }

        default:
            DbgPrint("MaliWddm: QueryAdapterInfo - Unsupported type %d\n", pQueryAdapterInfo->Type);
            return STATUS_NOT_IMPLEMENTED;
    }

    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* DxgkGetNodeMetadata - Separate DDI for node metadata               */
/* Uses Windows SDK's DXGK_NODEMETADATA (typedef'd as DXGKARG_GETNODEMETADATA) */
/* ------------------------------------------------------------------ */
NTSTATUS APIENTRY MtkWddmDxgkGetNodeMetadata(
    IN_CONST_HANDLE hAdapter,
    UINT NodeOrdinalAndAdapterIndex,
    OUT_PDXGKARG_GETNODEMETADATA pGetNodeMetadata
)
{
    UNREFERENCED_PARAMETER(hAdapter);

    MTK_WDDM_ADAPTER *pAdapter = MtkWddmGetAdapter();
    if (!pAdapter) {
        return STATUS_DEVICE_NOT_READY;
    }

    UINT nodeOrdinal = DXGKNODEMETADATA_GETNODEORDINAL(NodeOrdinalAndAdapterIndex);
    if (!pGetNodeMetadata || nodeOrdinal >= pAdapter->pSocDesc->EngineCount ||
        (NodeOrdinalAndAdapterIndex >> 16) != 0) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(pGetNodeMetadata, sizeof(*pGetNodeMetadata));
    /* Fragment and compute/vertex jobs both walk the per-context GPU tables.
     * VidSch needs the same MMU model in node and adapter capabilities. */
    pGetNodeMetadata->GpuMmuSupported = pAdapter->DriverCaps.MemoryManagementCaps.GpuMmuSupported;
    pGetNodeMetadata->IoMmuSupported = pAdapter->DriverCaps.MemoryManagementCaps.IoMmuSupported;
    if (nodeOrdinal == MTK_WDDM_NODE_3D) {
        pGetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_3D;
    } else {
        pGetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_OTHER;
        RtlCopyMemory(pGetNodeMetadata->FriendlyName, L"Mali-G57 Vertex and Compute",
                      sizeof(L"Mali-G57 Vertex and Compute"));
    }

    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* DxgkCreateDevice / DestroyDevice                                     */
/* ------------------------------------------------------------------ */
#define MALI_PROCESS_MAGIC 0x50524F43u

struct _MTK_WDDM_PROCESS {
    UINT32 Magic;
    MTK_WDDM_DEVICE_EXTENSION *Adapter;
    volatile LONG References;
    BOOLEAN DesktopCompositor;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    KSPIN_LOCK RootMirrorLock;
    UINT64 RootAddress;
    UINT64 RootMirror[MALI_JOB_ROOT_ENTRIES];
    BOOLEAN HasRootMirror;
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
    UINT64 PresentTraceId;
#endif
#endif
};

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
static BOOLEAN
MaliIsProcessReadable(const VOID *ptr)
{
    if (!ptr)
        return FALSE;
#if defined(_KERNEL_MODE)
    const UINT_PTR start = (UINT_PTR)ptr;
    const SIZE_T size = sizeof(MTK_WDDM_PROCESS);
    if (start < (UINT_PTR)MmSystemRangeStart || (start & (sizeof(PVOID) - 1u)) != 0 ||
        start > MAXUINT_PTR - size)
        return FALSE;
    const UINT_PTR end = start + size - 1u;
    for (UINT_PTR page = start & ~(UINT_PTR)(PAGE_SIZE - 1u); ; page += PAGE_SIZE) {
        if (!MmIsAddressValid((PVOID)page))
            return FALSE;
        if (page >= (end & ~(UINT_PTR)(PAGE_SIZE - 1u)))
            break;
    }
#endif
    return TRUE;
}

VOID MaliWddmReferenceProcess(MTK_WDDM_PROCESS *Process)
{
    if (MaliIsProcessReadable(Process) && Process->Magic == MALI_PROCESS_MAGIC)
        InterlockedIncrement(&Process->References);
}

VOID MaliWddmRecordProcessRoot(const MTK_WDDM_DEVICE_EXTENSION *Adapter, HANDLE ProcessHandle,
                              UINT64 RootAddress, const volatile UINT64 *Table)
{
    MTK_WDDM_PROCESS *process = (MTK_WDDM_PROCESS *)ProcessHandle;
    if (!Adapter || !process || !RootAddress || !Table || !MaliPteAddressValid(RootAddress))
        return;
    if (!MaliIsProcessReadable(process))
        return;
    if (process->Magic != MALI_PROCESS_MAGIC || process->Adapter != Adapter)
        return;
    KIRQL oldIrql;
    KeAcquireSpinLock(&process->RootMirrorLock, &oldIrql);
    if (process->Magic == MALI_PROCESS_MAGIC && process->Adapter == Adapter) {
        for (UINT i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i)
            process->RootMirror[i] = Table[i];
        process->RootAddress = RootAddress;
        process->HasRootMirror = TRUE;
    }
    KeReleaseSpinLock(&process->RootMirrorLock, oldIrql);
}

UINT64 MaliWddmGetProcessRootAddress(const MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                    const MTK_WDDM_PROCESS *Process)
{
    if (!Adapter || !Process)
        return 0ull;
    if (!MaliIsProcessReadable(Process))
        return 0ull;
    MTK_WDDM_PROCESS *mutProcess = (MTK_WDDM_PROCESS *)Process;
    if (mutProcess->Magic != MALI_PROCESS_MAGIC || mutProcess->Adapter != Adapter)
        return 0ull;
    UINT64 root = 0ull;
    KIRQL oldIrql;
    KeAcquireSpinLock(&mutProcess->RootMirrorLock, &oldIrql);
    if (mutProcess->Magic == MALI_PROCESS_MAGIC && mutProcess->Adapter == Adapter &&
        mutProcess->HasRootMirror && MaliPteAddressValid(mutProcess->RootAddress))
        root = mutProcess->RootAddress;
    KeReleaseSpinLock(&mutProcess->RootMirrorLock, oldIrql);
    return root;
}

BOOLEAN MaliWddmReadProcessRoot(const MTK_WDDM_DEVICE_EXTENSION *Adapter, HANDLE ProcessHandle,
                               UINT64 ExpectedRoot, UINT64 *MirrorOut)
{
    MTK_WDDM_PROCESS *process = (MTK_WDDM_PROCESS *)ProcessHandle;
    if (!Adapter || !process || !ExpectedRoot || !MirrorOut)
        return FALSE;
    if (!MaliIsProcessReadable(process))
        return FALSE;
    if (process->Magic != MALI_PROCESS_MAGIC || process->Adapter != Adapter)
        return FALSE;
    BOOLEAN ok = FALSE;
    KIRQL oldIrql;
    KeAcquireSpinLock(&process->RootMirrorLock, &oldIrql);
    if (process->Magic == MALI_PROCESS_MAGIC && process->Adapter == Adapter &&
        process->HasRootMirror && process->RootAddress == ExpectedRoot) {
        RtlCopyMemory(MirrorOut, process->RootMirror, sizeof(process->RootMirror));
        ok = TRUE;
    }
    KeReleaseSpinLock(&process->RootMirrorLock, oldIrql);
    return ok;
}
#endif

#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
UINT64 MaliWddmPresentTraceProcessId(const MTK_WDDM_PROCESS *Process)
{
    return Process ? Process->PresentTraceId : 0;
}
#endif

static VOID
MaliWddmReleaseProcess(MTK_WDDM_PROCESS *process)
{
    if (process && InterlockedDecrement(&process->References) == 0) {
        process->Magic = 0;
        ExFreePoolWithTag(process, 'sPwM');
    }
}

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
VOID MaliWddmReleaseProcessHandle(MTK_WDDM_PROCESS *Process)
{
    MaliWddmReleaseProcess(Process);
}
#endif

NTSTATUS APIENTRY
MaliWddmCreateProcess(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_CREATEPROCESS args)
{
    MTK_WDDM_PROCESS *process;

    if (!adapter || !args || !args->hDxgkProcess)
        return STATUS_INVALID_PARAMETER;
    if (args->Flags.VirtualMachineProcess || args->Flags.VirtualMachineWorkerProcess)
        return STATUS_NOT_SUPPORTED;
    process = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*process), 'sPwM');
    if (!process)
        return STATUS_INSUFFICIENT_RESOURCES;
    process->Magic = MALI_PROCESS_MAGIC;
    process->Adapter = adapter;
    process->References = 1;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    KeInitializeSpinLock(&process->RootMirrorLock);
#endif
#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
    static volatile LONG64 presentProcessSerial;
    process->PresentTraceId = InterlockedIncrement64(&presentProcessSerial);
#endif
    WCHAR compositorText[] = L"dwm.exe";
    const UNICODE_STRING compositorName = {
        sizeof(compositorText) - sizeof(WCHAR), sizeof(compositorText), compositorText
    };
    if (!args->Flags.SystemProcess && args->pProcessName && args->ProcessNameLength > 0) {
        /* Scan forward to the first NUL so both character-count and byte-count
         * lengths safely isolate the basename after the last path separator. */
        const UINT maxLen = args->ProcessNameLength < 1024u ? args->ProcessNameLength : 1024u;
        UINT len = 0;
        while (len < maxLen && args->pProcessName[len] != L'\0')
            ++len;
        UINT start = len;
        while (start > 0 && args->pProcessName[start - 1] != L'\\' &&
               args->pProcessName[start - 1] != L'/')
            --start;
        const UINT baseChars = len - start;
        if (baseChars == compositorName.Length / sizeof(WCHAR)) {
            const UNICODE_STRING name = {
                compositorName.Length, compositorName.Length, args->pProcessName + start
            };
            process->DesktopCompositor = RtlEqualUnicodeString(&name, &compositorName, TRUE);
        }
    }
#ifdef _M_ARM64
    if (!args->Flags.SystemProcess && !process->DesktopCompositor) {
        const UCHAR *img = PsGetProcessImageFileName(IoGetCurrentProcess());
        if (img) {
            static const CHAR dwmAscii[] = "dwm.exe";
            BOOLEAN match = TRUE;
            for (UINT i = 0; i < sizeof(dwmAscii); ++i) {
                UCHAR c = img[i];
                if (c >= 'A' && c <= 'Z')
                    c = (UCHAR)(c + ('a' - 'A'));
                if (c != (UCHAR)dwmAscii[i]) {
                    match = FALSE;
                    break;
                }
            }
            process->DesktopCompositor = match;
        }
    }
#endif
#ifdef MALI_WDDM_DIRECT_MEMORY
    MTK_WDDM_DEVICE_EXTENSION *device = (MTK_WDDM_DEVICE_EXTENSION *)adapter;
    if (args->Flags.SystemProcess)
        (VOID)InterlockedCompareExchangePointer(&device->DirectPagingProcess, process, NULL);
#endif
    if (process->DesktopCompositor) {
        MTK_WDDM_DEVICE_EXTENSION *device = (MTK_WDDM_DEVICE_EXTENSION *)adapter;
        InterlockedIncrement64(&device->Engine.CompositorCreations);
    }
    args->hKmdProcess = process;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY
MaliWddmDestroyProcess(IN_CONST_HANDLE adapter, IN_CONST_HANDLE processHandle)
{
    MTK_WDDM_PROCESS *process = processHandle;

    if (!process || process->Adapter != adapter)
        return STATUS_INVALID_HANDLE;
#ifdef MALI_WDDM_DIRECT_MEMORY
    MTK_WDDM_DEVICE_EXTENSION *device = (MTK_WDDM_DEVICE_EXTENSION *)adapter;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    MaliCaptureStopForProcess(&device->Capture, IoGetCurrentProcess());
#endif
    if (InterlockedCompareExchangePointer(&device->DirectPagingProcess, NULL, process) == process) {
        MaliWddmClearDirectFills(device, process);
#ifdef MALI_WDDM_PAGING_COPY
        MaliWddmForgetPagingRoot(device, process);
#endif
    }
#endif
    MaliWddmReleaseProcess(process);
    return STATUS_SUCCESS;
}

NTSTATUS
MtkWddmAdapterCreateDevice(_In_opt_ PVOID deviceContext, INOUT_PDXGKARG_CREATEDEVICE args)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = deviceContext;
    MTK_WDDM_LOGICAL_DEVICE *device;
    MTK_WDDM_PROCESS *process;

    if (!adapter || !args)
        return STATUS_INVALID_PARAMETER;
    process = args->hKmdProcess;
    if (process && process->Adapter != adapter)
        return STATUS_INVALID_HANDLE;
    device = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*device), 'vDwM');
    if (!device)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (process)
        InterlockedIncrement(&process->References);
    device->Magic = MALI_WDDM_DEVICE_MAGIC;
    device->Adapter = adapter;
    device->Process = process;
    device->DesktopCompositor = process && process->DesktopCompositor;
#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
    InitializeListHead(&device->PresentTraceAllocations);
    ExInitializePushLock(&device->PresentTraceLock);
#endif
    args->hDevice = device;
    return STATUS_SUCCESS;
}

NTSTATUS
MtkWddmAdapterDestroyDevice(IN_CONST_HANDLE hDevice)
{
    MTK_WDDM_LOGICAL_DEVICE *device = hDevice;

    if (!device)
        return STATUS_INVALID_HANDLE;
    device->Magic = 0;
    MaliWddmReleaseProcess(device->Process);
    ExFreePoolWithTag(device, 'vDwM');
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* DxgkUnload (called from Driver.c)                                    */
/* ------------------------------------------------------------------ */
VOID MtkWddmAdapterUnload(_In_opt_ PVOID DeviceContext)
{
    UNREFERENCED_PARAMETER(DeviceContext);
    DbgPrint("MaliWddm: AdapterUnload\n");
}
