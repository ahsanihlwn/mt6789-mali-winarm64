/*
 * Memory.c - VidMm-managed allocations for Mali-G57.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ntddk.h>
#include "mtk_wddm.h"
#include "../../display/include/mtk_disp_soc.h"

#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
#include <TraceLoggingProvider.h>
#include "mali_present_job.h"
TRACELOGGING_DECLARE_PROVIDER(MaliWddmProvider);
#endif

#define MALI_ALLOCATION_TAG 'AdwM'
#define MALI_OPEN_TAG 'OdwM'
#define MALI_OPEN_MAGIC 0x4F414C4Du

typedef struct _MALI_WDDM_ALLOCATION {
    SIZE_T Bytes;
    UINT Width;
    UINT Height;
    D3DDDIFORMAT Format;
    UINT DisplayPitch;
    D3DDDI_RATIONAL RefreshRate;
    DXGK_ALLOCATIONUSAGEHINT UsageHint;
#ifdef MALI_WDDM_PRESENT_RESIDENCY
    volatile LONG64 PrimaryResidency;
#endif
#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
    UINT64 PresentTraceId;
#endif
} MALI_WDDM_ALLOCATION;

typedef struct _MALI_WDDM_OPEN_ALLOCATION {
    UINT32 Magic;
    const MTK_WDDM_LOGICAL_DEVICE *Device;
    D3DKMT_HANDLE Allocation;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    MALI_WDDM_ALLOCATION *KmdAllocation;
    BOOLEAN Primary;
    UINT Width;
    UINT Height;
    UINT Pitch;
    D3DDDIFORMAT Format;
    UINT64 Bytes;
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
    LIST_ENTRY PresentTraceLink;
#endif
#endif
} MALI_WDDM_OPEN_ALLOCATION;

#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
static VOID MaliWddmLinkTraceAllocation(MTK_WDDM_LOGICAL_DEVICE *device,
                                        MALI_WDDM_OPEN_ALLOCATION *allocation, BOOLEAN insert)
{
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&device->PresentTraceLock);
    if (insert)
        InsertTailList(&device->PresentTraceAllocations, &allocation->PresentTraceLink);
    else
        RemoveEntryList(&allocation->PresentTraceLink);
    ExReleasePushLockExclusive(&device->PresentTraceLock);
    KeLeaveCriticalRegion();
}

/* The lock protects the record's lifetime. Treat a candidate operand as an
 * identity to look up. It can contain other fields when interpreted using
 * the wrong WDK layout and must never be dereferenced as a pointer. */
static BOOLEAN MaliWddmFindTraceAllocation(MTK_WDDM_LOGICAL_DEVICE *device, HANDLE candidate,
                                            MALI_WDDM_OPEN_ALLOCATION *copy)
{
    if (!candidate)
        return FALSE;
    BOOLEAN found = FALSE;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&device->PresentTraceLock);
    const LIST_ENTRY *head = &device->PresentTraceAllocations;
    for (const LIST_ENTRY *entry = head->Flink; entry != head; entry = entry->Flink) {
        const MALI_WDDM_OPEN_ALLOCATION *record = CONTAINING_RECORD(entry, MALI_WDDM_OPEN_ALLOCATION, PresentTraceLink);
        if ((const VOID *)record == candidate) {
            *copy = *record;
            found = TRUE;
            break;
        }
    }
    ExReleasePushLockShared(&device->PresentTraceLock);
    KeLeaveCriticalRegion();
    return found;
}
#endif

static D3DDDIFORMAT
MaliWddmBgraFormatFromReserved(UINT32 reserved)
{
    switch (reserved) {
    case 28u: /* DXGI_FORMAT_R8G8B8A8_UNORM */
    case 29u: /* DXGI_FORMAT_R8G8B8A8_UNORM_SRGB */
        return D3DDDIFMT_A8B8G8R8;
    case 88u: /* DXGI_FORMAT_B8G8R8X8_UNORM */
    case 93u: /* DXGI_FORMAT_B8G8R8X8_UNORM_SRGB */
        return D3DDDIFMT_X8R8G8B8;
    default:
        return D3DDDIFMT_A8R8G8B8;
    }
}

static BOOLEAN
MaliWddmValidBgraReserved(UINT32 reserved)
{
    return reserved == 0u ||
           reserved == 28u || /* DXGI_FORMAT_R8G8B8A8_UNORM */
           reserved == 29u || /* DXGI_FORMAT_R8G8B8A8_UNORM_SRGB */
           reserved == 87u || /* DXGI_FORMAT_B8G8R8A8_UNORM */
           reserved == 88u || /* DXGI_FORMAT_B8G8R8X8_UNORM */
           reserved == 91u || /* DXGI_FORMAT_B8G8R8A8_UNORM_SRGB */
           reserved == 93u;   /* DXGI_FORMAT_B8G8R8X8_UNORM_SRGB */
}

static BOOLEAN
MaliWddmValidBgra(const VOID *data, UINT size)
{
    const MALI_WDDM_BGRA_ALLOCATION *surface = data;
    UINT64 bytes;

    if (!surface || size != sizeof(*surface) || surface->Base.Size != size ||
        !MaliWddmValidBgraReserved(surface->Reserved) ||
        !surface->Width || !surface->Height ||
        surface->Width > MALI_WDDM_BGRA_MAX_DIMENSION ||
        surface->Height > MALI_WDDM_BGRA_MAX_DIMENSION ||
        surface->RowPitch != MaliWddmBgraRowPitch(surface->Width) ||
        surface->Base.SegmentId != MALI_WDDM_APERTURE_SEGMENT ||
        surface->Base.Flags != MTK_ALLOC_FLAG_CPU_VISIBLE ||
        (surface->Base.Alignment && surface->Base.Alignment != PAGE_SIZE))
        return FALSE;

    bytes = (UINT64)surface->RowPitch * surface->Height;
    return surface->Base.AllocationSize == ALIGN_UP_BY(bytes, PAGE_SIZE);
}

static UINT64
MaliWddmPrimaryBytes(const MALI_WDDM_PRIMARY_MODE *mode)
{
    return ALIGN_UP_BY((UINT64)mode->Pitch * mode->Height, PAGE_SIZE);
}

BOOLEAN
MaliWddmPrimaryModeReady(const MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter)
        return FALSE;

    const MALI_WDDM_PRIMARY_MODE *mode = &adapter->PrimaryMode;
    const UINT64 bytes = MaliWddmPrimaryBytes(mode);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (!adapter->DirectSegmentCpu || mode->ApertureBase != adapter->DirectSegmentAddress.QuadPart ||
        mode->ApertureBytes != MALI_WDDM_DIRECT_SEGMENT_BYTES)
        return FALSE;
    const UINT64 alignment = PAGE_SIZE;
#else
    const UINT64 alignment = 1u << 20;
#endif
    return mode->ApertureBase && mode->ApertureBytes &&
           !((mode->ApertureBase | mode->ApertureBytes) & (alignment - 1u)) &&
           (UINT64)mode->ApertureBase + mode->ApertureBytes <= (1ull << 32) &&
           mode->Width && mode->Width <= 0xfffu && mode->Height && mode->Height <= 0xfffu &&
           mode->Pitch >= mode->Width * 4u && mode->Pitch <= 0xffffu && !(mode->Pitch & 3u) &&
           bytes <= mode->ApertureBytes && mode->ApertureBytes <= adapter->GpuAccessibleRam &&
           mode->RefreshRate.Numerator && mode->RefreshRate.Denominator;
}

static BOOLEAN
MaliWddmPrimaryFormat(D3DDDIFORMAT Format)
{
    return Format == D3DDDIFMT_X8R8G8B8 ||
           Format == D3DDDIFMT_A8R8G8B8 ||
           Format == D3DDDIFMT_A8B8G8R8;
}

static BOOLEAN
MaliWddmPrimarySizeSupported(
    const MTK_WDDM_DEVICE_EXTENSION *adapter, UINT Width, UINT Height,
    UINT *ExpectedPitch, UINT64 *ExpectedBytes)
{
    if (!MaliWddmPrimaryModeReady(adapter) || !Width || !Height)
        return FALSE;

    const MALI_WDDM_PRIMARY_MODE *mode = &adapter->PrimaryMode;
    UINT pitch = 0;
    if (Width == mode->Width && Height == mode->Height) {
        pitch = mode->Pitch;
    } else {
#ifdef MALI_WDDM_DISPLAY_CONTROL
        if (!adapter->DisplayMode || !adapter->DisplayMode->ScalingReady ||
            !MtkDispVidPnIsSupportedSourceSize(mode->Width, mode->Height, Width, Height))
            return FALSE;
        pitch = MtkDispVidPnSourceStride(mode->Width, mode->Pitch, Width);
#else
        return FALSE;
#endif
    }
    const UINT64 bytes = ALIGN_UP_BY((UINT64)pitch * Height, PAGE_SIZE);
    if (!bytes || bytes > mode->ApertureBytes)
        return FALSE;
    if (ExpectedPitch)
        *ExpectedPitch = pitch;
    if (ExpectedBytes)
        *ExpectedBytes = bytes;
    return TRUE;
}

static BOOLEAN
MaliWddmValidPrimary(const MTK_WDDM_DEVICE_EXTENSION *adapter, const VOID *Data, UINT Size)
{
    const MALI_WDDM_PRIMARY_ALLOCATION *primary = Data;
    if (!MaliWddmPrimaryModeReady(adapter) || !primary || Size != sizeof(*primary))
        return FALSE;

    UINT expectedPitch = 0;
    UINT64 expectedBytes = 0;
    if (!MaliWddmPrimarySizeSupported(adapter, primary->Width, primary->Height,
                                      &expectedPitch, &expectedBytes))
        return FALSE;

    const MALI_WDDM_PRIMARY_MODE *mode = &adapter->PrimaryMode;
    return primary->Base.Size == Size && primary->Base.SegmentId == MALI_WDDM_SCANOUT_SEGMENT &&
           primary->Base.Alignment == PAGE_SIZE && primary->Base.Flags == MTK_ALLOC_FLAG_CPU_VISIBLE &&
           primary->Base.AllocationSize == expectedBytes &&
           primary->Pitch == expectedPitch &&
           MaliWddmPrimaryFormat(primary->Format) &&
           primary->RefreshNumerator == mode->RefreshRate.Numerator &&
           primary->RefreshDenominator == mode->RefreshRate.Denominator;
}

NTSTATUS APIENTRY
MaliWddmDescribeAllocation(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_DESCRIBEALLOCATION args)
{
    const MTK_WDDM_DEVICE_EXTENSION *device = adapter;
    const MALI_WDDM_ALLOCATION *allocation;

    if (!device || !args || !args->hAllocation)
        return STATUS_INVALID_PARAMETER;
    allocation = args->hAllocation;
    if (allocation->Bytes > MAXULONG || args->Flags.Reserved ||
        (args->Flags.CheckDisplayMode && !allocation->DisplayPitch))
        return STATUS_NOT_SUPPORTED;

    args->Width = allocation->Width;
    args->Height = allocation->Height;
    args->Format = allocation->Format;
    RtlZeroMemory(&args->MultisampleMethod, sizeof(args->MultisampleMethod));
    args->RefreshRate = allocation->RefreshRate;
    args->PrivateDriverFormatAttribute = 0;
    D3DDDI_ROTATION rotation = D3DDDI_ROTATION_IDENTITY;
#ifdef MALI_WDDM_DISPLAY_CONTROL
    if (allocation->DisplayPitch && device->CommittedDisplay.HasPath) {
        switch (device->CommittedDisplay.Rotation) {
        case D3DKMDT_VPPR_ROTATE90:  rotation = D3DDDI_ROTATION_90;  break;
        case D3DKMDT_VPPR_ROTATE180: rotation = D3DDDI_ROTATION_180; break;
        case D3DKMDT_VPPR_ROTATE270: rotation = D3DDDI_ROTATION_270; break;
        default:                     rotation = D3DDDI_ROTATION_IDENTITY; break;
        }
    }
#endif
    args->Rotation = rotation;
#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
    if (allocation->DisplayPitch && TraceLoggingProviderEnabled(MaliWddmProvider, 4, 0)) {
        TraceLoggingWrite(MaliWddmProvider, "DescribePrimaryAllocation",
            TraceLoggingLevel(4),
            TraceLoggingUInt64(allocation->PresentTraceId, "AllocationId"),
            TraceLoggingBoolean(args->Flags.CheckDisplayMode != 0, "CheckDisplayMode"),
            TraceLoggingUInt32(args->Width, "Width"),
            TraceLoggingUInt32(args->Height, "Height"),
            TraceLoggingUInt32(args->Rotation, "Rotation"),
            TraceLoggingUInt32(device->CommittedDisplay.Rotation, "CommittedRotation"));
    }
#endif
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY
MaliWddmGetStandardAllocationData(IN_CONST_HANDLE adapter,
                                 INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA args)
{
    const MTK_WDDM_DEVICE_EXTENSION *device = adapter;
    if (!device || !args)
        return STATUS_INVALID_PARAMETER;
    if (!MaliWddmPrimaryModeReady(device) || args->PhysicalAdapterIndex)
        return STATUS_NOT_SUPPORTED;

    if (args->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE) {
        const D3DKMDT_SHAREDPRIMARYSURFACEDATA *requested = args->pCreateSharedPrimarySurfaceData;
        const MALI_WDDM_PRIMARY_MODE *mode = &device->PrimaryMode;
        UINT pitch = 0;
        UINT64 bytes = 0;
        if (!requested || requested->VidPnSourceId ||
            !MaliWddmPrimarySizeSupported(device, requested->Width, requested->Height, &pitch, &bytes) ||
            !MaliWddmPrimaryFormat(requested->Format))
            return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        if (requested->RefreshRate.Numerator && (!requested->RefreshRate.Denominator ||
            (UINT64)requested->RefreshRate.Numerator * mode->RefreshRate.Denominator !=
                (UINT64)mode->RefreshRate.Numerator * requested->RefreshRate.Denominator))
            return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;

        const MALI_WDDM_PRIMARY_ALLOCATION data = {
            {sizeof(data), MALI_WDDM_SCANOUT_SEGMENT, MTK_ALLOC_FLAG_CPU_VISIBLE, PAGE_SIZE,
             bytes},
            requested->Width, requested->Height, pitch, requested->Format,
            mode->RefreshRate.Numerator, mode->RefreshRate.Denominator
        };
        args->AllocationPrivateDriverDataSize = sizeof(data);
        args->ResourcePrivateDriverDataSize = 0;
        if (args->pAllocationPrivateDriverData)
            RtlCopyMemory(args->pAllocationPrivateDriverData, &data, sizeof(data));
        return STATUS_SUCCESS;
    }

    UINT width = 0;
    UINT height = 0;
    UINT *pitchOut = NULL;
    if (args->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE) {
        D3DKMDT_SHADOWSURFACEDATA *shadow = args->pCreateShadowSurfaceData;
        if (!shadow || !MaliWddmPrimaryFormat(shadow->Format))
            return STATUS_NOT_SUPPORTED;
        width = shadow->Width;
        height = shadow->Height;
        pitchOut = &shadow->Pitch;
    } else if (args->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE) {
        D3DKMDT_STAGINGSURFACEDATA *staging = args->pCreateStagingSurfaceData;
        if (!staging)
            return STATUS_NOT_SUPPORTED;
        width = staging->Width;
        height = staging->Height;
        pitchOut = &staging->Pitch;
    } else if (args->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_GDISURFACE) {
        D3DKMDT_GDISURFACEDATA *gdi = args->pCreateGdiSurfaceData;
        if (!gdi || !MaliWddmPrimaryFormat(gdi->Format))
            return STATUS_NOT_SUPPORTED;
        width = gdi->Width;
        height = gdi->Height;
        pitchOut = &gdi->Pitch;
    } else {
        return STATUS_NOT_SUPPORTED;
    }

    MALI_WDDM_BGRA_ALLOCATION bgra = {0};
    if (!MaliWddmDescribeBgra(width, height, &bgra) ||
        bgra.Base.AllocationSize > device->GpuAccessibleRam)
        return STATUS_INVALID_PARAMETER;
    *pitchOut = bgra.RowPitch;
    args->AllocationPrivateDriverDataSize = sizeof(bgra);
    args->ResourcePrivateDriverDataSize = 0;
    if (args->pAllocationPrivateDriverData)
        RtlCopyMemory(args->pAllocationPrivateDriverData, &bgra, sizeof(bgra));
    return STATUS_SUCCESS;
}

NTSTATUS
MtkWddmMemoryCreateAllocation(PVOID deviceContext, DXGKARG_CREATEALLOCATION *args)
{
    const MTK_WDDM_DEVICE_EXTENSION *adapter = deviceContext;
    NTSTATUS status = STATUS_SUCCESS;
    UINT created = 0;
    BOOLEAN surface;

    if (!adapter || !args || !args->NumAllocations || !args->pAllocationInfo)
        return STATUS_INVALID_PARAMETER;
    if (args->Flags.Reserved || args->hResource)
        return STATUS_NOT_SUPPORTED;
    surface = args->Flags.Resource != 0;
    if (surface && (args->NumAllocations != 1 || args->PrivateDriverDataSize))
        return STATUS_NOT_SUPPORTED;

    for (; created < args->NumAllocations; ++created) {
        DXGK_ALLOCATIONINFO *info = &args->pAllocationInfo[created];
        const MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA *desc = info->pPrivateDriverData;
        MALI_WDDM_ALLOCATION *allocation;
        UINT surfacePitch = 0;
        const BOOLEAN primary = args->NumAllocations == 1 && !args->PrivateDriverDataSize &&
            MaliWddmValidPrimary(adapter, desc, info->PrivateDriverDataSize);
        const BOOLEAN bgraStandard = !primary && !surface && args->NumAllocations == 1 &&
            !args->PrivateDriverDataSize && MaliWddmValidBgra(desc, info->PrivateDriverDataSize);
#ifdef MALI_WDDM_DIRECT_SEGMENT_PROBE
        const BOOLEAN local = adapter->DirectSegmentCpu && !surface && desc &&
            info->PrivateDriverDataSize == sizeof(*desc) && desc->Size == sizeof(*desc) &&
            desc->SegmentId == MALI_WDDM_SCANOUT_SEGMENT && desc->AllocationSize == PAGE_SIZE &&
            desc->Flags == MTK_ALLOC_FLAG_CPU_VISIBLE;
#else
        const BOOLEAN local = FALSE;
#endif

        if (!primary && !bgraStandard && ((surface && !MaliWddmValidBgra(desc, info->PrivateDriverDataSize)) ||
            (!surface && (!desc || info->PrivateDriverDataSize != sizeof(*desc) ||
                          desc->Size != sizeof(*desc))) ||
            (desc->SegmentId != MALI_WDDM_APERTURE_SEGMENT && !local) ||
            (desc->Flags & ~(MTK_ALLOC_FLAG_CPU_VISIBLE | MTK_ALLOC_FLAG_EXECUTABLE | MTK_ALLOC_FLAG_CACHED)) ||
            ((desc->Flags & MTK_ALLOC_FLAG_CACHED) && !(desc->Flags & MTK_ALLOC_FLAG_CPU_VISIBLE)) ||
            (desc->Alignment && desc->Alignment != PAGE_SIZE) ||
            !desc->AllocationSize || (desc->AllocationSize & (PAGE_SIZE - 1u)) ||
            desc->AllocationSize > adapter->GpuAccessibleRam)) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }

        allocation = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*allocation), MALI_ALLOCATION_TAG);
        if (!allocation) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        allocation->Bytes = (SIZE_T)desc->AllocationSize;
#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
        static volatile LONG64 displayAllocationSerial;
        if (primary || surface || bgraStandard)
            allocation->PresentTraceId = InterlockedIncrement64(&displayAllocationSerial);
#endif
        allocation->RefreshRate.Denominator = 1;
        if (primary) {
            const MALI_WDDM_PRIMARY_ALLOCATION *display = info->pPrivateDriverData;
            allocation->Width = display->Width;
            allocation->Height = display->Height;
            allocation->Format = display->Format;
            allocation->DisplayPitch = display->Pitch;
            allocation->RefreshRate = (D3DDDI_RATIONAL){display->RefreshNumerator, display->RefreshDenominator};
            surfacePitch = display->Pitch;
        } else if (surface || bgraStandard) {
            const MALI_WDDM_BGRA_ALLOCATION *bgra = info->pPrivateDriverData;
            allocation->Width = bgra->Width;
            allocation->Height = bgra->Height;
            allocation->Format = MaliWddmBgraFormatFromReserved(bgra->Reserved);
            surfacePitch = bgra->RowPitch;
        } else {
            allocation->Width = (UINT)allocation->Bytes;
            allocation->Height = 1;
            allocation->Format = D3DDDIFMT_VERTEXDATA;
        }

        /* VidMm owns the backing pages and supplies their addresses through
         * UpdatePageTable. The miniport owns only this allocation record. */
        info->hAllocation = allocation;
        info->Size = allocation->Bytes;
        info->Alignment = PAGE_SIZE;
        info->PitchAlignedSize = 0;
        info->HintedBank.Value = 0;
        info->PreferredSegment.Value = 0;
        const UINT segmentSet = primary || local ? MALI_WDDM_SCANOUT_SET : MALI_WDDM_APERTURE_SET;
        info->PreferredSegment.SegmentId0 = desc->SegmentId;
        info->SupportedReadSegmentSet = segmentSet;
        info->SupportedWriteSegmentSet = segmentSet;
        info->EvictionSegmentSet = local ? MALI_WDDM_APERTURE_SET : segmentSet;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (primary)
            info->EvictionSegmentSet = MALI_WDDM_APERTURE_SET;
#endif
        info->PhysicalAdapterIndex = 0;
        info->FlagsWddm2.Value = 0;
        info->FlagsWddm2.CpuVisible = !!(desc->Flags & MTK_ALLOC_FLAG_CPU_VISIBLE);
        info->FlagsWddm2.Cached = (!primary && !local && (desc->Flags & MTK_ALLOC_FLAG_CACHED)) ? 1 : 0;
        info->FlagsWddm2.DisableLargePageMapping = TRUE;
#ifdef MALI_WDDM_PRESENT_RESIDENCY
        if (primary) {
            info->FlagsWddm2.AccessedPhysically = TRUE;
            info->FlagsWddm2.ExplicitResidencyNotification = TRUE;
        }
#endif
        info->pAllocationUsageHint = NULL;
        if (surfacePitch) {
            allocation->UsageHint.Version = 1;
            allocation->UsageHint.v1.Format = allocation->Format;
            allocation->UsageHint.v1.Width = allocation->Width;
            allocation->UsageHint.v1.Height = allocation->Height;
            allocation->UsageHint.v1.Pitch = surfacePitch;
            info->pAllocationUsageHint = &allocation->UsageHint;
        }
        info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    }

    if (!NT_SUCCESS(status)) {
        while (created) {
            DXGK_ALLOCATIONINFO *info = &args->pAllocationInfo[--created];

            ExFreePoolWithTag(info->hAllocation, MALI_ALLOCATION_TAG);
            info->hAllocation = NULL;
            info->pAllocationUsageHint = NULL;
        }
    }
    return status;
}

static BOOLEAN
MaliWddmNormalizeScanoutOffset(
    const MALI_WDDM_PRIMARY_MODE *mode, UINT64 segmentAddress, UINT64 *offset)
{
    UINT64 relative = segmentAddress;
    if (!mode || !offset || !mode->ApertureBytes)
        return FALSE;
    /* VidMm passes BaseAddress + SegmentOffset when SegmentDescriptor4.BaseAddress
     * is non-zero; accept both BaseAddress-relative and 0-based segment offsets. */
    if (mode->ApertureBase >= mode->ApertureBytes &&
        relative >= mode->ApertureBase &&
        relative - mode->ApertureBase < mode->ApertureBytes)
        relative -= mode->ApertureBase;
    if ((relative & (PAGE_SIZE - 1u)) || relative >= mode->ApertureBytes)
        return FALSE;
    *offset = relative;
    return TRUE;
}

BOOLEAN
MaliWddmResolvePrimaryMemory(
    const MTK_WDDM_DEVICE_EXTENSION *adapter, HANDLE Allocation, UINT SegmentId,
    UINT64 SegmentOffset, MTK_DISP_PRIMARY *Primary)
{
    const MALI_WDDM_ALLOCATION *allocation = Allocation;
    if (!Primary || !allocation || SegmentId != MALI_WDDM_SCANOUT_SEGMENT ||
        !MaliWddmPrimaryModeReady(adapter))
        return FALSE;

    const MALI_WDDM_PRIMARY_MODE *mode = &adapter->PrimaryMode;
    UINT64 offset = 0;
    UINT expectedPitch = 0;
    UINT64 expectedBytes = 0;
    if (!MaliWddmNormalizeScanoutOffset(mode, SegmentOffset, &offset))
        return FALSE;
    if (!MaliWddmPrimarySizeSupported(adapter, allocation->Width, allocation->Height,
                                      &expectedPitch, &expectedBytes) ||
        allocation->DisplayPitch != expectedPitch ||
        !MaliWddmPrimaryFormat(allocation->Format) ||
        allocation->Bytes != expectedBytes ||
        allocation->Bytes > mode->ApertureBytes - offset)
        return FALSE;

    *Primary = (MTK_DISP_PRIMARY){mode->ApertureBase + offset, allocation->Bytes,
                                 allocation->Width, allocation->Height, allocation->DisplayPitch};
    return TRUE;
}

#ifdef MALI_WDDM_PRESENT_RESIDENCY
/* VidMm reports a segment and an offset. Reuse the native scanout address
 * contract, including bounds for the entire primary. Each notification
 * changes the token, including an eviction followed by reuse of the offset.
 * BuildPagingBuffer serializes these writes under the engine submit mutex. */
NTSTATUS MaliWddmNotifyPrimaryResidency(const MTK_WDDM_DEVICE_EXTENSION *adapter,
                                         const DXGK_BUILDPAGINGBUFFER_NOTIFYRESIDENCY *notify)
{
    if (!adapter || !notify || !notify->hAllocation)
        return STATUS_INVALID_PARAMETER;
    MALI_WDDM_ALLOCATION *allocation = notify->hAllocation;
    if (!allocation->DisplayPitch)
        return STATUS_INVALID_PARAMETER;

    MTK_DISP_PRIMARY primary;
    /* WDK declares Reserved as an overlapping union bitfield. The valid
     * operation bit is Resident; the Reserved member is not an extra check. */
    const BOOLEAN valid = notify->Resident &&
        MaliWddmResolvePrimaryMemory(adapter, allocation, notify->PhysicalAddress.SegmentId,
                                     notify->PhysicalAddress.SegmentOffset, &primary);
    const UINT64 old = (UINT64)InterlockedCompareExchange64(&allocation->PrimaryResidency, 0, 0);
    const UINT32 generation = (UINT32)(old >> 32) + 1u;
    /* Scanout is restricted to an aligned physical address below 4 GiB. */
    const UINT32 address = valid ? (UINT32)primary.DisplayAddress | 1u : 0u;
    InterlockedExchange64(&allocation->PrimaryResidency, (LONG64)(((UINT64)generation << 32) | address));

#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
    if (TraceLoggingProviderEnabled(MaliWddmProvider, 4, 0)) {
        TraceLoggingWrite(MaliWddmProvider, "PresentPrimaryResidency",
            TraceLoggingLevel(4),
            TraceLoggingUInt64(allocation->PresentTraceId, "AllocationId"),
            TraceLoggingUInt32(generation, "Generation"),
            TraceLoggingUInt32(notify->PhysicalAddress.SegmentId, "Segment"),
            TraceLoggingBoolean(notify->Resident, "Resident"),
            TraceLoggingBoolean(valid, "ValidScanoutSpan"));
    }
#endif
    return STATUS_SUCCESS;
}

UINT64 MaliWddmReadPrimaryResidency(HANDLE handle, UINT64 *displayAddress)
{
    MALI_WDDM_ALLOCATION *allocation = handle;
    if (!allocation || !displayAddress)
        return 0;
    const UINT64 token = (UINT64)InterlockedCompareExchange64(&allocation->PrimaryResidency, 0, 0);
    if (!(token & 1u))
        return 0;
    *displayAddress = (UINT32)token & ~1u;
    return token;
}
#endif

#ifdef MALI_WDDM_DISPLAY_CONTROL
NTSTATUS MaliWddmResolveSourceAddress(
    const MTK_WDDM_DEVICE_EXTENSION *adapter, const DXGKARG_SETVIDPNSOURCEADDRESS *args,
    MTK_DISP_PRIMARY *primary)
{
    if (!args || !primary || !adapter || args->VidPnSourceId != 0 ||
        args->PrimaryAddress.QuadPart < 0 || args->ContextCount > ARRAYSIZE(args->Context) ||
        (args->Flags.ModeChange && args->ContextCount))
        return STATUS_INVALID_PARAMETER;

    const DXGK_SETVIDPNSOURCEADDRESS_FLAGS allowed = {
        .ModeChange = 1, .FlipImmediate = 1, .FlipOnNextVSync = 1, .SharedPrimaryTransition = 1,
        .IndependentFlipExclusive = 1, .MoveFlip = 1
    };
    const BOOLEAN hasAction = args->Flags.ModeChange || args->Flags.FlipImmediate ||
                              args->Flags.FlipOnNextVSync;
    if ((args->Flags.Value & ~allowed.Value) != 0 || !hasAction ||
        (args->Flags.FlipImmediate && args->Flags.FlipOnNextVSync))
        return STATUS_INVALID_PARAMETER;
    if (args->hAllocation)
        return MaliWddmResolvePrimaryMemory(adapter, args->hAllocation, args->PrimarySegment,
                                            args->PrimaryAddress.QuadPart, primary) ?
               STATUS_SUCCESS : STATUS_INVALID_PARAMETER;

    /* Some flips omit the allocation handle. The OS only supplies primaries
     * compatible with the fixed committed mode. Require the scanout segment
     * and let the table owner verify every page before accessing the surface. */
    if (!MaliWddmPrimaryModeReady(adapter) || args->PrimarySegment != MALI_WDDM_SCANOUT_SEGMENT)
        return STATUS_INVALID_PARAMETER;
    const MALI_WDDM_PRIMARY_MODE *mode = &adapter->PrimaryMode;
    UINT width = mode->Width;
    UINT height = mode->Height;
    UINT pitch = mode->Pitch;
    UINT64 bytes = MaliWddmPrimaryBytes(mode);
    if (adapter->CommittedDisplay.HasPath &&
        adapter->CommittedDisplay.Rendering.PrimSurfSize.cx &&
        adapter->CommittedDisplay.Rendering.PrimSurfSize.cy &&
        MaliWddmPrimarySizeSupported(adapter,
            adapter->CommittedDisplay.Rendering.PrimSurfSize.cx,
            adapter->CommittedDisplay.Rendering.PrimSurfSize.cy, &pitch, &bytes)) {
        width = adapter->CommittedDisplay.Rendering.PrimSurfSize.cx;
        height = adapter->CommittedDisplay.Rendering.PrimSurfSize.cy;
    }
    UINT64 offset = 0;
    if (!MaliWddmNormalizeScanoutOffset(mode, (UINT64)args->PrimaryAddress.QuadPart, &offset) ||
        bytes > mode->ApertureBytes - offset)
        return STATUS_INVALID_PARAMETER;

    *primary = (MTK_DISP_PRIMARY){mode->ApertureBase + offset, bytes, width, height, pitch};
    return STATUS_SUCCESS;
}

#ifndef MALI_WDDM_DIRECT_DISPLAY_CONTROL
NTSTATUS MaliWddmPageScanout(
    MTK_WDDM_DEVICE_EXTENSION *adapter, const DXGKARG_BUILDPAGINGBUFFER *args)
{
    if (!adapter || !args || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    if (args->Operation != DXGK_OPERATION_MAP_APERTURE_SEGMENT &&
        args->Operation != DXGK_OPERATION_UNMAP_APERTURE_SEGMENT)
        return STATUS_NOT_SUPPORTED;

    const UINT segment = args->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT ?
        args->MapApertureSegment.SegmentId : args->UnmapApertureSegment.SegmentId;
    if (segment != MALI_WDDM_SCANOUT_SEGMENT)
        return STATUS_NOT_SUPPORTED;

    MALI_WDDM_SCANOUT *scanout = adapter->Scanout;
    const MALI_WDDM_PRIMARY_MODE *mode = &adapter->PrimaryMode;
    if (!MaliWddmPrimaryModeReady(adapter) || !scanout || !scanout->M4u ||
        scanout->Arena.Aperture.Base != mode->ApertureBase ||
        scanout->Arena.Aperture.Bytes != mode->ApertureBytes)
        return STATUS_DEVICE_NOT_READY;

    if (InterlockedCompareExchange(&scanout->Busy, 1, 0) != 0)
        return STATUS_GRAPHICS_ALLOCATION_BUSY;

    NTSTATUS status = STATUS_DEVICE_HARDWARE_ERROR;
    if (InterlockedCompareExchange(&scanout->Stopping, 0, 0)) {
        status = STATUS_DEVICE_NOT_READY;
    } else if (scanout->Present.Phase != MtkDispVideoUncertain) {
        const MTK_DISP_M4U_RESULT result = MtkDispM4uApplyVidMmAperture(
            scanout->M4u, &scanout->Arena, segment, args, &scanout->Present);
        if (result == MtkDispM4uPublished)
            status = STATUS_SUCCESS;
        else if (result == MtkDispM4uBusy)
            status = STATUS_GRAPHICS_ALLOCATION_BUSY;
        else if (result == MtkDispM4uUncertain)
            scanout->Present.Phase = MtkDispVideoUncertain;
        else
            status = STATUS_INVALID_PARAMETER;
    }
    InterlockedExchange(&scanout->Busy, 0);
    return status;
}
#endif
#endif

NTSTATUS
MtkWddmMemoryDestroyAllocation(PVOID deviceContext, IN_CONST_PDXGKARG_DESTROYALLOCATION args)
{
    UNREFERENCED_PARAMETER(deviceContext);

    if (!args || (args->NumAllocations && !args->pAllocationList))
        return STATUS_INVALID_PARAMETER;

    for (UINT i = 0; i < args->NumAllocations; ++i) {
        if (args->pAllocationList[i])
            ExFreePoolWithTag(args->pAllocationList[i], MALI_ALLOCATION_TAG);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
MtkWddmMemoryOpenAllocation(PVOID deviceContext, const DXGKARG_OPENALLOCATION *args)
{
    MTK_WDDM_LOGICAL_DEVICE *device = deviceContext;
    UINT opened = 0;
    NTSTATUS status = STATUS_SUCCESS;

    if (!device || !args || !args->NumAllocations || !args->pOpenAllocation)
        return STATUS_INVALID_PARAMETER;
    if (args->Flags.Reserved || (!args->Flags.Create &&
        (args->NumAllocations != 1 ||
         (!MaliWddmValidBgra(args->pOpenAllocation[0].pPrivateDriverData,
                            args->pOpenAllocation[0].PrivateDriverDataSize) &&
          !MaliWddmValidPrimary(device->Adapter, args->pOpenAllocation[0].pPrivateDriverData,
                               args->pOpenAllocation[0].PrivateDriverDataSize)))))
        return STATUS_NOT_SUPPORTED;

    for (; opened < args->NumAllocations; ++opened) {
        DXGK_OPENALLOCATIONINFO *info = &args->pOpenAllocation[opened];
        MALI_WDDM_OPEN_ALLOCATION *allocation;

        allocation = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*allocation), MALI_OPEN_TAG);
        if (!allocation) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }

        allocation->Magic = MALI_OPEN_MAGIC;
        allocation->Device = device;
        allocation->Allocation = info->hAllocation;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (info->hAllocation && device->Adapter &&
            device->Adapter->DxgkInterface.DxgkCbGetHandleData) {
            const DXGKARGCB_GETHANDLEDATA hdata = {
                .hObject = info->hAllocation,
                .Type = DXGK_HANDLE_ALLOCATION,
                .Flags = {0}
            };
            allocation->KmdAllocation =
                (MALI_WDDM_ALLOCATION *)device->Adapter->DxgkInterface.DxgkCbGetHandleData(&hdata);
        }
        allocation->Primary = MaliWddmValidPrimary(device->Adapter, info->pPrivateDriverData,
                                                    info->PrivateDriverDataSize);
        if (allocation->Primary) {
            const MALI_WDDM_PRIMARY_ALLOCATION *surface = info->pPrivateDriverData;
            allocation->Width = surface->Width;
            allocation->Height = surface->Height;
            allocation->Pitch = surface->Pitch;
            allocation->Format = surface->Format;
            allocation->Bytes = surface->Base.AllocationSize;
        } else if (MaliWddmValidBgra(info->pPrivateDriverData, info->PrivateDriverDataSize)) {
            const MALI_WDDM_BGRA_ALLOCATION *surface = info->pPrivateDriverData;
            allocation->Width = surface->Width;
            allocation->Height = surface->Height;
            allocation->Pitch = surface->RowPitch;
            allocation->Format = MaliWddmBgraFormatFromReserved(surface->Reserved);
            allocation->Bytes = surface->Base.AllocationSize;
        }
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
        MaliWddmLinkTraceAllocation(device, allocation, TRUE);
#endif
#endif
        info->hDeviceSpecificAllocation = allocation;
    }

    if (!NT_SUCCESS(status)) {
        while (opened) {
            DXGK_OPENALLOCATIONINFO *info = &args->pOpenAllocation[--opened];
#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
            MaliWddmLinkTraceAllocation(device, info->hDeviceSpecificAllocation, FALSE);
#endif

            ExFreePoolWithTag(info->hDeviceSpecificAllocation, MALI_OPEN_TAG);
            info->hDeviceSpecificAllocation = NULL;
        }
    }
    return status;
}

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
static BOOLEAN
MaliIsKernelStructReadable(const VOID *ptr, SIZE_T size)
{
    if (!ptr || !size)
        return FALSE;
#if defined(_KERNEL_MODE)
    const UINT_PTR start = (UINT_PTR)ptr;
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

static BOOLEAN
MaliWddmLookupOpenAlloc(const MTK_WDDM_LOGICAL_DEVICE *device, HANDLE handle,
                        MALI_WDDM_OPEN_ALLOCATION *out)
{
    if (!device || !handle || !out)
        return FALSE;
#if defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
    /* Look up the handle identity under the device's open-allocation list lock
     * instead of dereferencing an unvalidated union operand (prevents ARM64
     * PAN 0xC0000005 / 0x3B crashes and concurrent CloseAllocation UAF). */
    if (KeGetCurrentIrql() <= APC_LEVEL) {
        if (!MaliWddmFindTraceAllocation((MTK_WDDM_LOGICAL_DEVICE *)device, handle, out))
            return FALSE;
        return out->Magic == MALI_OPEN_MAGIC && out->Device == device && out->Allocation != 0;
    }
#endif
    if (!MaliIsKernelStructReadable(handle, sizeof(*out)))
        return FALSE;
    const MALI_WDDM_OPEN_ALLOCATION *opened = (const MALI_WDDM_OPEN_ALLOCATION *)handle;
    if (opened->Magic != MALI_OPEN_MAGIC || opened->Device != device || !opened->Allocation)
        return FALSE;
    *out = *opened;
    return TRUE;
}

static MALI_WDDM_ALLOCATION *MaliWddmGetPresentAllocation(const MTK_WDDM_LOGICAL_DEVICE *device,
                                                          const MALI_WDDM_OPEN_ALLOCATION *opened)
{
    if (!opened)
        return NULL;
    if (opened->KmdAllocation)
        return opened->KmdAllocation;
    const DXGKRNL_INTERFACE *dxgk = &device->Adapter->DxgkInterface;
    if (!opened->Allocation || !dxgk->DxgkCbGetHandleData)
        return NULL;
    const DXGKARGCB_GETHANDLEDATA data = {.hObject = opened->Allocation, .Type = DXGK_HANDLE_ALLOCATION};
    return dxgk->DxgkCbGetHandleData(&data);
}

#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
/* Only log mappings from the supported page-table update contract.
 * Neither a KMD cookie nor a CPU pointer is published in the event. */
VOID MaliWddmTracePrimaryGpuMapping(const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update)
{
    if (update->PageTableLevel || !update->hAllocation || !update->hProcess ||
        !TraceLoggingProviderEnabled(MaliWddmProvider, 4, 0))
        return;

    const MALI_WDDM_ALLOCATION *allocation = update->hAllocation;
    if (!allocation->PresentTraceId || !allocation->DisplayPitch)
        return;

    UINT writable = 0;
    for (UINT i = 0; i < update->NumPageTableEntries; ++i) {
        const DXGK_PTE *page = update->pPageTableEntries + (update->Flags.Repeat ? 0 : i);
        if (page->Valid && !page->ReadOnly && page->Segment == MALI_WDDM_SCANOUT_SEGMENT)
            ++writable;
    }

    TraceLoggingWrite(MaliWddmProvider, "PresentPrimaryGpuMapping",
        TraceLoggingLevel(4),
        TraceLoggingUInt64(MaliWddmPresentTraceProcessId(update->hProcess), "ProcessId"),
        TraceLoggingUInt64(allocation->PresentTraceId, "AllocationId"),
        TraceLoggingUInt64(allocation->Bytes, "AllocationBytes"),
        TraceLoggingUInt64(update->FirstPteVirtualAddress, "FirstGpuVa"),
        TraceLoggingUInt64(update->AllocationOffsetInBytes, "AllocationOffset"),
        TraceLoggingUInt32(update->NumPageTableEntries, "PageCount"),
        TraceLoggingUInt32(writable, "WritableScanoutPages"));
}

static VOID MaliWddmTracePresentCopyPass(const MTK_WDDM_LOGICAL_DEVICE *device, const DXGKARG_PRESENT *args,
                                      const MALI_WDDM_OPEN_ALLOCATION *source,
                                      const MALI_WDDM_OPEN_ALLOCATION *destination)
{
    if (!args->Flags.Rotate || !destination->Primary || !MaliWddmPrimaryFormat(source->Format) ||
        !MaliWddmPrimaryFormat(destination->Format) || source->Allocation == destination->Allocation)
        return;

    const D3DKMDT_VIDPN_PRESENT_PATH_ROTATION path = device->Adapter->CommittedDisplay.Rotation;
    MTK_DISP_COPY_ROTATION rotation;
    switch (path) {
    case D3DKMDT_VPPR_ROTATE90:  rotation = MtkDispCopyRotate90;  break;
    case D3DKMDT_VPPR_ROTATE180: rotation = MtkDispCopyRotate180; break;
    case D3DKMDT_VPPR_ROTATE270: rotation = MtkDispCopyRotate270; break;
    default: return;
    }

    const MTK_DISP_COPY_SURFACE from = {source->Width, source->Height, source->Pitch,
                                       (UINT64)source->Pitch * source->Height};
    const MTK_DISP_COPY_SURFACE to = {destination->Width, destination->Height, destination->Pitch,
                                     (UINT64)destination->Pitch * destination->Height};
    MALI_PRESENT_COPY_PASS pass = {0};
    const MALI_PRESENT_PASS_RESULT result = MaliPlanPresentCopyPass(
        &from, &args->SrcRect, &to, &args->DstRect, args->pDstSubRects, args->SubRectCnt,
        args->MultipassOffset, rotation, args->DmaSize, &pass);
    const UINT commandBytes = pass.Count ? MALI_PRESENT_CHAIN_BYTES(pass.Count) : 0;
    TraceLoggingWrite(MaliWddmProvider, "PresentCopyPass",
        TraceLoggingLevel(4),
        TraceLoggingUInt32(path, "Rotation"),
        TraceLoggingUInt32(result, "PlanResult"),
        TraceLoggingUInt32(args->SubRectCnt, "DirtyCount"),
        TraceLoggingUInt32(args->MultipassOffset, "FirstRect"),
        TraceLoggingUInt32(pass.Count, "PlanCount"),
        TraceLoggingUInt32(pass.NextRect, "NextRect"),
        TraceLoggingUInt32(commandBytes, "CommandBytes"));
}

/* Only inspect the prefix whose size is guaranteed by the documented three
 * legacy entries. In the alternate WDK structure this covers the entire
 * source record and the destination handle, but no destination address. */
static VOID
MaliWddmTracePresentInfoLayout(MTK_WDDM_LOGICAL_DEVICE *device, const DXGKARG_PRESENT *args)
{
    _Static_assert((DXGK_PRESENT_SOURCE_INDEX + 1u) * sizeof(DXGK_PRESENTALLOCATIONINFO) <=
                   (DXGK_PRESENT_DESTINATION_INDEX + 1u) * sizeof(DXGK_ALLOCATIONLIST),
                   "The alternate source record must fit in the legacy allocation list");
    _Static_assert(DXGK_PRESENT_DESTINATION_INDEX * sizeof(DXGK_PRESENTALLOCATIONINFO) +
                   FIELD_OFFSET(DXGK_PRESENTALLOCATIONINFO, hDeviceSpecificAllocation) + sizeof(HANDLE) <=
                   (DXGK_PRESENT_DESTINATION_INDEX + 1u) * sizeof(DXGK_ALLOCATIONLIST),
                   "The alternate destination handle must fit in the legacy allocation list");

    const DXGK_PRESENTALLOCATIONINFO *info = args->pAllocationInfo;
    const DXGK_PRESENTALLOCATIONINFO *src = &info[DXGK_PRESENT_SOURCE_INDEX];
    const HANDLE destHandle = info[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation;
    MALI_WDDM_OPEN_ALLOCATION source = {0}, destination = {0};
    const BOOLEAN haveSource = MaliWddmFindTraceAllocation(device, src->hDeviceSpecificAllocation, &source);
    const BOOLEAN haveDestination = MaliWddmFindTraceAllocation(device, destHandle, &destination);
    MALI_WDDM_ALLOCATION *sourceAlloc = MaliWddmGetPresentAllocation(device, &source);
    MALI_WDDM_ALLOCATION *destAlloc = MaliWddmGetPresentAllocation(device, &destination);
    TraceLoggingWrite(MaliWddmProvider, "PresentBltInfoLayout",
        TraceLoggingLevel(4),
        TraceLoggingUInt64(MaliWddmPresentTraceProcessId(device->Process), "ProcessId"),
        TraceLoggingUInt64(sourceAlloc ? sourceAlloc->PresentTraceId : 0, "SourceAllocationId"),
        TraceLoggingUInt64(destAlloc ? destAlloc->PresentTraceId : 0, "DestinationAllocationId"),
        TraceLoggingBoolean(src->hDeviceSpecificAllocation != NULL, "SourceHandlePresent"),
        TraceLoggingBoolean(destHandle != NULL, "DestinationHandlePresent"),
        TraceLoggingBoolean(haveSource, "SourceDriverHandle"),
        TraceLoggingBoolean(haveDestination, "DestinationDriverHandle"),
        TraceLoggingBoolean(haveSource && haveDestination && source.Allocation != destination.Allocation, "Distinct"),
        TraceLoggingBoolean(haveSource && src->AllocationVirtualAddress != 0, "SourceHasGpuVa"),
        TraceLoggingBoolean(haveSource && src->PhysicalAddress.QuadPart != 0, "SourceHasPhysical"),
        TraceLoggingUInt16(haveSource ? src->SegmentId : 0, "SourceSegment"),
        TraceLoggingUInt16(haveSource ? src->PhysicalAdapterIndex : 0, "SourceAdapterIndex"),
        TraceLoggingUInt32(source.Width, "SourceWidth"),
        TraceLoggingUInt32(source.Height, "SourceHeight"),
        TraceLoggingUInt32(source.Pitch, "SourcePitch"),
        TraceLoggingUInt32(source.Format, "SourceFormat"),
        TraceLoggingBoolean(destination.Primary, "DestinationPrimary"),
        TraceLoggingUInt32(destination.Width, "DestinationWidth"),
        TraceLoggingUInt32(destination.Height, "DestinationHeight"),
        TraceLoggingUInt32(destination.Pitch, "DestinationPitch"),
        TraceLoggingUInt32(destination.Format, "DestinationFormat"));
#ifdef MALI_WDDM_PRESENT_RESIDENCY
    if (destAlloc && destination.Primary) {
        UINT64 displayAddress = 0;
        const UINT64 token = MaliWddmReadPrimaryResidency(destAlloc, &displayAddress);
        TraceLoggingWrite(MaliWddmProvider, "PresentPrimaryResidencyAtPresent",
            TraceLoggingLevel(4),
            TraceLoggingUInt64(destAlloc->PresentTraceId, "AllocationId"),
            TraceLoggingUInt32((UINT32)(token >> 32), "Generation"),
            TraceLoggingBoolean(token != 0, "ValidScanoutSpan"));
    }
#endif
    if (haveSource && haveDestination)
        MaliWddmTracePresentCopyPass(device, args, &source, &destination);
}

static VOID
MaliWddmTraceBlt(const MTK_WDDM_LOGICAL_DEVICE *device, const DXGKARG_PRESENT *args)
{
    const DXGK_PRESENTFLAGS bltFlags = {.Blt = 1, .Rotate = 1};
    if (!args->Flags.Blt || (args->Flags.Value & ~bltFlags.Value) ||
        KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !TraceLoggingProviderEnabled(MaliWddmProvider, 4, 0))
        return;

    const DXGK_ALLOCATIONLIST *list = args->pAllocationList;
    const BOOLEAN haveList = args->pDmaBuffer && args->DmaSize && list &&
        !list[0].hDeviceSpecificAllocation;
    TraceLoggingWrite(MaliWddmProvider, "PresentBlt",
        TraceLoggingLevel(4),
        TraceLoggingUInt32(args->Flags.Value, "Flags"),
        TraceLoggingBoolean(haveList, "HasDmaAllocationList"),
        TraceLoggingUInt32(args->DmaSize, "DmaBytes"),
        TraceLoggingUInt32(args->DmaBufferSegmentId, "DmaSegment"),
        TraceLoggingBoolean(args->DmaBufferGpuVirtualAddress != 0, "HasDmaGpuVa"),
        TraceLoggingUInt32(args->DmaBufferPrivateDataSize, "DmaPrivateBytes"),
        TraceLoggingUInt32(args->NumSrcAllocations, "NumSrcAllocations"),
        TraceLoggingUInt32(args->NumDstAllocations, "NumDstAllocations"),
        TraceLoggingUInt32(args->SubRectCnt, "SubRectCount"),
        TraceLoggingUInt32(args->MultipassOffset, "MultipassOffset"),
        TraceLoggingInt32(args->SrcRect.left, "SrcLeft"),
        TraceLoggingInt32(args->SrcRect.top, "SrcTop"),
        TraceLoggingInt32(args->SrcRect.right, "SrcRight"),
        TraceLoggingInt32(args->SrcRect.bottom, "SrcBottom"),
        TraceLoggingInt32(args->DstRect.left, "DstLeft"),
        TraceLoggingInt32(args->DstRect.top, "DstTop"),
        TraceLoggingInt32(args->DstRect.right, "DstRight"),
        TraceLoggingInt32(args->DstRect.bottom, "DstBottom"));
    if (!haveList)
        return;

    MTK_WDDM_LOGICAL_DEVICE *traceDevice = (MTK_WDDM_LOGICAL_DEVICE *)device;
    const UINT indices[] = {DXGK_PRESENT_SOURCE_INDEX, DXGK_PRESENT_DESTINATION_INDEX};
    for (UINT role = 0; role < RTL_NUMBER_OF(indices); ++role) {
        const DXGK_ALLOCATIONLIST *entry = &list[indices[role]];
        MALI_WDDM_OPEN_ALLOCATION surface = {0};
        const BOOLEAN haveSurface = MaliWddmFindTraceAllocation(traceDevice, entry->hDeviceSpecificAllocation, &surface);
        TraceLoggingWrite(MaliWddmProvider, "PresentBltAllocation",
            TraceLoggingLevel(4),
            TraceLoggingBoolean(role != 0, "Destination"),
            TraceLoggingBoolean(entry->hDeviceSpecificAllocation != NULL, "HasHandle"),
            TraceLoggingBoolean(haveSurface, "DriverHandle"),
            TraceLoggingUInt32(haveSurface ? entry->SegmentId : 0, "Segment"),
            TraceLoggingBoolean(haveSurface && entry->WriteOperation, "WriteOperation"),
            TraceLoggingBoolean(haveSurface && entry->VirtualAddress, "HasAddressValue"),
            TraceLoggingBoolean(surface.Primary, "Primary"),
            TraceLoggingUInt32(surface.Width, "Width"),
            TraceLoggingUInt32(surface.Height, "Height"),
            TraceLoggingUInt32(surface.Pitch, "Pitch"),
            TraceLoggingUInt32(surface.Format, "Format"));
    }
    if (args->DmaBufferGpuVirtualAddress &&
        !list[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation &&
        !list[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation)
        MaliWddmTracePresentInfoLayout(traceDevice, args);
}
#endif

static NTSTATUS
MaliWddmBuildPresentRotateBlt(const MTK_WDDM_LOGICAL_DEVICE *device, DXGKARG_PRESENT *args, UINT32 detail)
{
    MTK_WDDM_DEVICE_EXTENSION *mutAdapter = (MTK_WDDM_DEVICE_EXTENSION *)device->Adapter;
    const DXGK_PRESENTFLAGS allowedBlt = {.Blt = 1, .Rotate = 1, .LinearToSrgb = 1};
    if (!args->Flags.Blt || (args->Flags.Value & ~allowedBlt.Value) != 0) {
        if (mutAdapter)
            mutAdapter->DispDiag.LastPresentDetail = detail | (10u << 8);
        return STATUS_NOT_SUPPORTED;
    }
    if (!mutAdapter || !mutAdapter->PresentCopy.Cpu) {
        if (mutAdapter)
            mutAdapter->DispDiag.LastPresentDetail = detail | (18u << 8);
        return STATUS_NOT_SUPPORTED;
    }
    if (!args->pDmaBuffer || !args->pDmaBufferPrivateData || !args->pAllocationInfo ||
        !args->DmaBufferGpuVirtualAddress || (args->SubRectCnt && !args->pDstSubRects)) {
        if (mutAdapter)
            mutAdapter->DispDiag.LastPresentDetail = detail | (11u << 8);
        return STATUS_INVALID_PARAMETER;
    }
    if (args->DmaSize < 64u || args->DmaBufferPrivateDataSize < sizeof(MALI_WDDM_PRESENT_PACKET))
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;

    const DXGK_PRESENTALLOCATIONINFO *info = args->pAllocationInfo;
    MALI_WDDM_OPEN_ALLOCATION srcOpenCopy = {0};
    MALI_WDDM_OPEN_ALLOCATION dstOpenCopy = {0};
    const MALI_WDDM_OPEN_ALLOCATION *srcOpen =
        MaliWddmLookupOpenAlloc(device, info[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation, &srcOpenCopy)
            ? &srcOpenCopy : NULL;
    const MALI_WDDM_OPEN_ALLOCATION *dstOpen =
        MaliWddmLookupOpenAlloc(device, info[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation, &dstOpenCopy)
            ? &dstOpenCopy : NULL;
    const UINT64 srcVa = srcOpen ? info[DXGK_PRESENT_SOURCE_INDEX].AllocationVirtualAddress : 0ull;
    const UINT64 dstVa = dstOpen ? info[DXGK_PRESENT_DESTINATION_INDEX].AllocationVirtualAddress : 0ull;
    if (srcOpen && dstOpen)
        detail |= (1u << 17);

    if (!srcOpen || !dstOpen || srcOpen->Allocation == dstOpen->Allocation ||
        !srcOpen->Width || !srcOpen->Height || !srcOpen->Pitch || !srcOpen->Bytes ||
        !dstOpen->Width || !dstOpen->Height || !dstOpen->Pitch || !dstOpen->Bytes ||
        !MaliWddmPrimaryFormat(srcOpen->Format) || !MaliWddmPrimaryFormat(dstOpen->Format) ||
        !srcVa) {
        mutAdapter->DispDiag.LastPresentDetail = detail | (12u << 8);
        return STATUS_INVALID_PARAMETER;
    }

    UINT64 dstPa = 0ull;
    UINT32 dstPaSource = 0u;
    BOOLEAN useDestPa = FALSE;
    if (dstOpen->Primary) {
        MALI_WDDM_ALLOCATION *destAlloc = MaliWddmGetPresentAllocation(device, dstOpen);
#ifdef MALI_WDDM_PRESENT_RESIDENCY
        BOOLEAN haveDstPa = destAlloc && MaliWddmReadPrimaryResidency(destAlloc, &dstPa) != 0;
        if (haveDstPa)
            dstPaSource = 1u;
#else
        BOOLEAN haveDstPa = FALSE;
#endif
        if (!haveDstPa && mutAdapter->Scanout) {
            const UINT64 segBase = (UINT64)mutAdapter->DirectSegmentAddress.QuadPart;
            const MTK_DISP_PRIMARY *cand[2] = {
                &mutAdapter->Scanout->Present.Current,
                &mutAdapter->Scanout->Present.Pending
            };
            for (UINT ci = 0; ci < 2u && !haveDstPa; ++ci) {
                const MTK_DISP_PRIMARY *p = cand[ci];
                if (p->DisplayAddress >= segBase &&
                    p->DisplayAddress - segBase < MALI_WDDM_DIRECT_SEGMENT_BYTES &&
                    p->Width == dstOpen->Width && p->Height == dstOpen->Height &&
                    p->Pitch == dstOpen->Pitch && p->MappedBytes >= dstOpen->Bytes &&
                    p->MappedBytes <= MALI_WDDM_DIRECT_SEGMENT_BYTES - (p->DisplayAddress - segBase)) {
                    dstPa = p->DisplayAddress;
                    haveDstPa = TRUE;
                    dstPaSource = 2u + ci;
                }
            }
        }
        if (!haveDstPa) {
            mutAdapter->DispDiag.LastPresentDetail = detail | (13u << 8);
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
            if (TraceLoggingProviderEnabled(MaliWddmProvider, 4, 0)) {
                TraceLoggingWrite(MaliWddmProvider, "PresentRotateBuild",
                    TraceLoggingLevel(4),
                    TraceLoggingUInt32(0u, "DstPaSource"),
                    TraceLoggingUInt32(13u, "RejectStep"),
                    TraceLoggingBoolean(destAlloc != NULL, "HasDestAlloc"),
                    TraceLoggingUInt64(mutAdapter->Scanout ? mutAdapter->Scanout->Present.Current.DisplayAddress : 0ull, "CurrentPa"));
            }
#endif
            return STATUS_INVALID_DEVICE_STATE;
        }
        useDestPa = TRUE;
    } else {
        /* Non-primary destination (e.g. DWM window redirection surface for
         * windowed DXGI BitBlt / D3D9 Present): blit directly via GPU VA. */
        if (args->Flags.Rotate) {
            mutAdapter->DispDiag.LastPresentDetail = detail | (15u << 8);
            return STATUS_INVALID_PARAMETER;
        }
        if (!dstVa) {
            mutAdapter->DispDiag.LastPresentDetail = detail | (14u << 8);
            return STATUS_INVALID_DEVICE_STATE;
        }
        useDestPa = FALSE;
    }

    MTK_DISP_COPY_ROTATION rotation = MtkDispCopyIdentity;
    if (args->Flags.Rotate) {
        switch (device->Adapter->CommittedDisplay.Rotation) {
        case D3DKMDT_VPPR_IDENTITY:  rotation = MtkDispCopyIdentity;  break;
        case D3DKMDT_VPPR_ROTATE90:  rotation = MtkDispCopyRotate90;  break;
        case D3DKMDT_VPPR_ROTATE180: rotation = MtkDispCopyRotate180; break;
        case D3DKMDT_VPPR_ROTATE270: rotation = MtkDispCopyRotate270; break;
        default:
            mutAdapter->DispDiag.LastPresentDetail = detail | (15u << 8);
            return STATUS_INVALID_PARAMETER;
        }
    }

    const MTK_DISP_COPY_SURFACE from = {
        srcOpen->Width, srcOpen->Height, srcOpen->Pitch, srcOpen->Bytes
    };
    const MTK_DISP_COPY_SURFACE to = {
        dstOpen->Width, dstOpen->Height, dstOpen->Pitch, dstOpen->Bytes
    };

    MALI_PRESENT_COPY_PASS pass = {0};
    MALI_PRESENT_PASS_RESULT planResult = MaliPresentPassInvalid;
    if (useDestPa) {
        planResult = MaliPlanPresentCopyPass(
            &from, &args->SrcRect, &to, &args->DstRect, args->pDstSubRects, args->SubRectCnt,
            args->MultipassOffset, rotation, PAGE_SIZE, &pass);
    } else {
        /* Clamp windowed BitBlt source/destination rects cleanly so live window
         * resize frames or slightly clipped client rects never fail Present. */
        RECT effSrc = args->SrcRect;
        RECT effDst = args->DstRect;
        if (effSrc.left < 0) {
            effDst.left -= effSrc.left;
            effSrc.left = 0;
        }
        if (effSrc.top < 0) {
            effDst.top -= effSrc.top;
            effSrc.top = 0;
        }
        if (effDst.left < 0) {
            effSrc.left -= effDst.left;
            effDst.left = 0;
        }
        if (effDst.top < 0) {
            effSrc.top -= effDst.top;
            effDst.top = 0;
        }
        if (effSrc.right > (LONG)srcOpen->Width)
            effSrc.right = (LONG)srcOpen->Width;
        if (effSrc.bottom > (LONG)srcOpen->Height)
            effSrc.bottom = (LONG)srcOpen->Height;
        if (effDst.right > (LONG)dstOpen->Width)
            effDst.right = (LONG)dstOpen->Width;
        if (effDst.bottom > (LONG)dstOpen->Height)
            effDst.bottom = (LONG)dstOpen->Height;
        const LONG srcW = effSrc.right - effSrc.left;
        const LONG srcH = effSrc.bottom - effSrc.top;
        const LONG dstW = effDst.right - effDst.left;
        const LONG dstH = effDst.bottom - effDst.top;
        const LONG copyW = (srcW < dstW) ? srcW : dstW;
        const LONG copyH = (srcH < dstH) ? srcH : dstH;
        if (copyW <= 0 || copyH <= 0) {
            mutAdapter->DispDiag.LastPresentDetail = detail | (16u << 8);
            return STATUS_INVALID_PARAMETER;
        }
        effSrc.right = effSrc.left + copyW;
        effSrc.bottom = effSrc.top + copyH;
        effDst.right = effDst.left + copyW;
        effDst.bottom = effDst.top + copyH;

        if (args->SubRectCnt && args->pDstSubRects) {
            RECT clipped[MALI_PRESENT_MAX_RECTS];
            UINT32 clippedCnt = 0u;
            UINT32 cursor = args->MultipassOffset;
            while (cursor < args->SubRectCnt && clippedCnt < MALI_PRESENT_MAX_RECTS) {
                RECT r = args->pDstSubRects[cursor++];
                if (r.left < effDst.left) r.left = effDst.left;
                if (r.top < effDst.top) r.top = effDst.top;
                if (r.right > effDst.right) r.right = effDst.right;
                if (r.bottom > effDst.bottom) r.bottom = effDst.bottom;
                if (r.right > r.left && r.bottom > r.top)
                    clipped[clippedCnt++] = r;
            }
            if (clippedCnt > 0u) {
                planResult = MaliPlanPresentCopyPass(
                    &from, &effSrc, &to, &effDst, clipped, clippedCnt,
                    0u, MtkDispCopyIdentity, PAGE_SIZE, &pass);
                if (planResult == MaliPresentPassComplete && cursor < args->SubRectCnt) {
                    planResult = MaliPresentPassMore;
                    pass.NextRect = cursor;
                }
            } else {
                /* All dirty rects in this slice lay outside the clamped client rect;
                 * fall back to copying the valid client area so presentation stays fresh. */
                planResult = MaliPlanPresentCopyPass(
                    &from, &effSrc, &to, &effDst, NULL, 0u,
                    0u, MtkDispCopyIdentity, PAGE_SIZE, &pass);
            }
        } else {
            planResult = MaliPlanPresentCopyPass(
                &from, &effSrc, &to, &effDst, NULL, 0u,
                0u, MtkDispCopyIdentity, PAGE_SIZE, &pass);
        }
    }

    if (planResult == MaliPresentPassNoSpace)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    if (planResult == MaliPresentPassInvalid || !pass.Count) {
        mutAdapter->DispDiag.LastPresentDetail = detail | (16u << 8);
        return STATUS_INVALID_PARAMETER;
    }

    MALI_WDDM_PRESENT_PACKET packet = {0};
    packet.Signature = MALI_PRESENT_PACKET_SIGNATURE;
    packet.Flags = useDestPa ? MALI_PRESENT_PACKET_FLAG_DEST_PA : 0u;
    packet.SourceVa = srcVa;
    packet.SourceBytes = srcOpen->Bytes;
    packet.DestVa = useDestPa ? 0ull : dstVa;
    packet.DestPa = useDestPa ? dstPa : 0ull;
    packet.DestBytes = dstOpen->Bytes;
    packet.Pass = pass;

    /* Per WDK DXGKARG_PRESENT contract: pDmaBuffer and pDmaBufferPrivateData
     * are [in/out] advanced by written bytes; DmaSize and DmaBufferPrivateDataSize
     * are [in]-only and must not be modified. */
    RtlZeroMemory(args->pDmaBuffer, 64u);
    RtlCopyMemory(args->pDmaBufferPrivateData, &packet, sizeof(packet));
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + 64u;
    args->pDmaBufferPrivateData = (PUCHAR)args->pDmaBufferPrivateData + sizeof(packet);

    mutAdapter->DispDiag.LastPresentDetail = detail;
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
    if (TraceLoggingProviderEnabled(MaliWddmProvider, 4, 0)) {
        TraceLoggingWrite(MaliWddmProvider, "PresentRotateBuild",
            TraceLoggingLevel(4),
            TraceLoggingUInt32(dstPaSource, "DstPaSource"),
            TraceLoggingUInt32(0u, "RejectStep"),
            TraceLoggingUInt64(srcVa, "SrcVa"),
            TraceLoggingUInt64(useDestPa ? dstPa : dstVa, "DstPa"),
            TraceLoggingUInt32((UINT32)rotation, "Rotation"),
            TraceLoggingUInt32(pass.Count, "PlanCount"));
    }
#endif
    if (planResult == MaliPresentPassMore) {
        args->MultipassOffset = pass.NextRect;
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    return STATUS_SUCCESS;
}

NTSTATUS MaliWddmValidateDirectPresent(const MTK_WDDM_LOGICAL_DEVICE *device, DXGKARG_PRESENT *args)
{
    MTK_WDDM_DEVICE_EXTENSION *mutAdapter = device ? (MTK_WDDM_DEVICE_EXTENSION *)device->Adapter : NULL;
    if (!device || !args || !MaliWddmPrimaryModeReady(device->Adapter))
        return STATUS_INVALID_PARAMETER;

#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
    MaliWddmTraceBlt(device, args);
#endif

    UINT32 detail = (args->NumSrcAllocations & 0xFu) |
                    ((args->NumDstAllocations & 0xFu) << 4) |
                    (args->PrivateDriverDataSize ? (1u << 18) : 0u) |
                    (args->DmaSize ? (1u << 24) : 0u) |
                    ((args->SubRectCnt & 0xFu) << 28);

    if (args->Flags.Blt && (args->Flags.Rotate || !args->Flags.Flip))
        return MaliWddmBuildPresentRotateBlt(device, args, detail);

    const DXGK_PRESENTFLAGS allowed = {.Flip = 1, .FlipWithNoWait = 1, .RedirectedFlip = 1};
    UINT32 rejectStep = 0;
    if (!args->Flags.Flip)
        rejectStep = 2u;
    else if ((args->Flags.Value & ~allowed.Value) != 0)
        rejectStep = 3u;
    else if (args->pDmaBuffer)
        rejectStep = 4u;
    else if (args->MultipassOffset)
        rejectStep = 5u;
    else if (!args->pAllocationList)
        rejectStep = 6u;

    if (rejectStep) {
        if (mutAdapter)
            mutAdapter->DispDiag.LastPresentDetail = detail | (rejectStep << 8);
        return STATUS_NOT_SUPPORTED;
    }

    MALI_WDDM_OPEN_ALLOCATION openedCopy = {0};
    const MALI_WDDM_OPEN_ALLOCATION *opened = NULL;
    UINT segId = 0;
    /* WDDM 2.9 (VirtualAddressingSupported=TRUE) populates pAllocationInfo first;
     * probe pAllocationInfo before falling back to legacy pAllocationList. */
    const DXGK_PRESENTALLOCATIONINFO *srcInfo = &args->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX];
    if (MaliWddmLookupOpenAlloc(device, srcInfo->hDeviceSpecificAllocation, &openedCopy)) {
        opened = &openedCopy;
        detail |= (1u << 17);
        segId = srcInfo->SegmentId;
        if (args->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation)
            detail |= (1u << 19);
    } else {
        const DXGK_ALLOCATIONLIST *srcList = &args->pAllocationList[DXGK_PRESENT_SOURCE_INDEX];
        if (MaliWddmLookupOpenAlloc(device, srcList->hDeviceSpecificAllocation, &openedCopy)) {
            opened = &openedCopy;
            detail |= (1u << 16);
            segId = srcList->SegmentId;
            if (args->pAllocationList[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation)
                detail |= (1u << 19);
        }
    }
    detail |= ((segId & 0xFu) << 20);

    if (!opened) {
        if (mutAdapter)
            mutAdapter->DispDiag.LastPresentDetail = detail | (7u << 8);
        return STATUS_INVALID_HANDLE;
    }
    if (!opened->Primary) {
        if (mutAdapter)
            mutAdapter->DispDiag.LastPresentDetail = detail | (9u << 8);
        return STATUS_INVALID_HANDLE;
    }
    if ((detail & (1u << 16)) && segId && segId != MALI_WDDM_SCANOUT_SEGMENT) {
        if (mutAdapter)
            mutAdapter->DispDiag.LastPresentDetail = detail | (8u << 8);
        return STATUS_INVALID_HANDLE;
    }
    if (mutAdapter)
        mutAdapter->DispDiag.LastPresentDetail = detail;
    /* SetVidPnSourceAddress validates the actual resident address and segment. */
    return STATUS_SUCCESS;
}
#endif

NTSTATUS
MtkWddmMemoryCloseAllocation(PVOID deviceContext, IN_CONST_PDXGKARG_CLOSEALLOCATION args)
{
    if (!args || (args->NumAllocations && !args->pOpenHandleList))
        return STATUS_INVALID_PARAMETER;

    for (UINT i = 0; i < args->NumAllocations; ++i) {
        const MALI_WDDM_OPEN_ALLOCATION *opened = args->pOpenHandleList[i];

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (!MaliIsKernelStructReadable(opened, sizeof(*opened)) ||
            opened->Magic != MALI_OPEN_MAGIC || opened->Device != deviceContext)
            return STATUS_INVALID_HANDLE;
#else
        if (!opened || opened->Magic != MALI_OPEN_MAGIC || opened->Device != deviceContext)
            return STATUS_INVALID_HANDLE;
#endif
    }
    for (UINT i = 0; i < args->NumAllocations; ++i) {
        MALI_WDDM_OPEN_ALLOCATION *opened = args->pOpenHandleList[i];
#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
        MaliWddmLinkTraceAllocation(deviceContext, opened, FALSE);
#endif
        opened->Magic = 0;
        ExFreePoolWithTag(opened, MALI_OPEN_TAG);
    }
    return STATUS_SUCCESS;
}
