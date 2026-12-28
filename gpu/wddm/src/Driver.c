/*
 * Driver.c  -  WDDM render-only miniport driver entry for Mali-G57 (MT6789).
 *
 * This is a pure WDDM miniport now. DxgkInitialize takes ownership of
 * DriverObject->DriverExtension->AddDevice and calls DxgkDdiAddDevice for the
 * ACPI\SANI0004 PDO. A KMDF device here would race with that registration and
 * leave the adapter without a valid MiniportDeviceContext, which is why the
 * previous build never reached QueryAdapterInfo.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ntifs.h>
#include <bugcodes.h>
#include "mtk_wddm.h"
#include "mtk_wddm_soc.h"
#include "mali_wddm_diag.h"
#ifdef MALI_WDDM_DISPLAY_PROBE
#include "../../display/include/mtk_disp_present.h"
#endif
#ifdef MALI_WDDM_DIRECT_MEMORY
#include "mtk_disp_soc.h"
#endif

#ifdef MALI_WDDM_START_ONCE
#include <TraceLoggingProvider.h>
TRACELOGGING_DEFINE_PROVIDER(MaliWddmProvider, "RennsProject.Mali.WDDM",
    (0xebf58fc1, 0x4e2d, 0x4a27, 0xa9, 0x9f, 0x0e, 0x18, 0x9f, 0xa3, 0xbe, 0xaa));
#define MALI_WDDM_TRACE(name, phase, code, size, status) \
    TraceLoggingWrite(MaliWddmProvider, name, TraceLoggingUInt32((phase), "Phase"), \
        TraceLoggingUInt32((code), "Code"), TraceLoggingUInt32((size), "Size"), \
        TraceLoggingNTStatus((status), "Status"))
#else
#define MALI_WDDM_TRACE(name, phase, code, size, status) ((void)0)
#endif

#if defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY) && defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL)
/* An informational session can capture mode transitions without also
 * recording each verbose VidMm paging callback. */
#define MALI_WDDM_DISPLAY_EVENT(name, ...) do { \
    if (KeGetCurrentIrql() <= DISPATCH_LEVEL) \
        TraceLoggingWrite(MaliWddmProvider, name, TraceLoggingLevel(4), __VA_ARGS__); \
} while (0)
#else
#define MALI_WDDM_DISPLAY_EVENT(name, ...) ((void)0)
#endif

#ifdef MALI_WDDM_STARTUP_TRACE
#define MALI_WDDM_STRING(value) #value
#define MALI_WDDM_EXPAND_STRING(value) MALI_WDDM_STRING(value)
#define MALI_WDDM_START_TRACE_PATH \
    L"\\??\\C:\\ProgramData\\RennsProject\\MaliWddmTrace" MALI_WDDM_EXPAND_STRING(MALI_WDDM_STARTUP_TRACE_VARIANT) L"\\start.bin"

typedef enum _MALI_WDDM_START_PHASE {
    MaliStartDriverEntry = 1,
    MaliStartEtwRegister,
    MaliStartDxgkInitialize,
    MaliDoneDxgkInitialize,
    MaliStartAddDevice,
    MaliDoneAdapterInitialize,
    MaliStartDevice,
    MaliDoneResources,
    MaliDoneLease,
    MaliStartPlatformMap,
    MaliDonePlatformMap,
    MaliStartPlatformPower,
    MaliDonePlatformPower,
    MaliDoneEngineWorker,
    MaliStartAdapterQuery,
    MaliDoneAdapterQuery,
    MaliStartNodeMetadata,
    MaliDoneNodeMetadata,
    MaliStartPaging,
    MaliDonePaging,
    MaliDisplayProbeMap,
    MaliDisplayProbeClocks,
    MaliDisplayProbeAddress,
    MaliDisplayProbeMode,
    MaliDisplayProbeGeometry,
    MaliDisplayProbeRoot,
    MaliDisplayProbeRelease,
    MaliDisplayProbePostGeometry,
    MaliDisplayProbePostAddressLow,
    MaliDisplayProbePostAddressHigh,
    MaliDisplayProbePostPitch,
    MaliDisplayProbePostFormat,
    MaliDisplayProbePostTarget,
    MaliDisplayProbeSpmStatus,
    MaliDisplayProbeSpmStatus2nd,
    MaliDisplayProbeRequesters,
    MaliDisplayProbeGceGates,
    MaliDisplayProbeGceCfg0,
    MaliDisplayProbeDsiArm,
    MaliDisplayProbeDsiCount,
    MaliDisplayProbeDsiMinUs,
    MaliDisplayProbeDsiMaxUs,
    MaliDisplayProbeDsiMask,
    MaliDisplayProbeDirectDmaAdapter,
    MaliDisplayProbeDirectSurface0,
    MaliDisplayProbeDirectSurface1,
    MaliDisplayProbeDirectSurfaceBytes,
    MaliDisplayProbeTrialPrepare,
    MaliDisplayProbeTrialObserved,
    MaliDisplayProbeTrialRestored,
    MaliDisplayProbeGpuMap,
    MaliDisplayProbeGpuPower,
    MaliDisplayProbeGpuWords,
    MaliDisplayProbeGpuOff,
    MaliDisplayProbeGpuRelease,
    MaliDirectSegmentAllocated,
    MaliDirectSegmentReleased,
    MaliDirectSegmentPte,
    MaliDirectSegmentProbeWords,
    MaliDirectDisplayMapped,
    MaliDirectDisplayPost,
    MaliDirectDisplayArmed,
    MaliDirectDisplayReleased,
    MaliPagingSystemContext,
    MaliStartPagingSubmitVirtual,
    MaliDonePagingSubmitVirtual,
    MaliDirectInheritedAddress,
    MaliDirectInheritedGeometry,
    MaliDirectInheritedPitch,
    MaliPanelChildRelations,
    MaliPanelChildStatus,
    MaliPanelDescriptor,
    MaliPanelVidPnSupported,
    MaliPanelVidPnRecommend,
    MaliPanelVidPnTopology,
    MaliPanelVidPnEnum,
    MaliPanelVidPnHwCapability,
    MaliPanelMonitorModes,
    MaliPanelVidPnCommit,
    MaliPanelVidPnUpdate,
    MaliPanelMonitorLink,
    MaliSegmentQueryInputCount,
    MaliSegmentQueryOutputCount,
    MaliPanelPresentCopy,
    MaliPanelPresentCopySource,
    MaliPanelPresentCopyDestination
} MALI_WDDM_START_PHASE;

static BOOLEAN MaliStartupTraceEnabled;

static VOID
MaliEnableStartupTrace(VOID)
{
#ifdef MALI_WDDM_COLD_DISPLAY_PROBE
    MaliStartupTraceEnabled = TRUE;
#else
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    HANDLE lease;

    RtlInitUnicodeString(&name, MALI_WDDM_START_LEASE_PATH);
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&lease, KEY_QUERY_VALUE, &attributes))) {
        MaliStartupTraceEnabled = TRUE;
        ZwClose(lease);
    }
#endif
}

#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
static VOID
MaliStartupMark(MALI_WDDM_START_PHASE phase, ULONG detail, NTSTATUS status)
{
    const KIRQL irql = KeGetCurrentIrql();
    if (!MaliStartupTraceEnabled || irql > DISPATCH_LEVEL)
        return;

    TraceLoggingWrite(MaliWddmProvider, "StartupMark",
        TraceLoggingUInt32((ULONG)phase, "Phase"),
        TraceLoggingUInt32(detail, "Detail"),
        TraceLoggingUInt8(irql, "Irql"),
        TraceLoggingNTStatus(status, "Status"));
}
#else
/* One-shot diagnostic with a pre-created file on the verified Windows
 * volume. Append write-through records from the system process at PASSIVE. */
static VOID
MaliStartupMark(MALI_WDDM_START_PHASE phase, ULONG detail, NTSTATUS status)
{
    const ULONG record[] = {0x53333150u, (ULONG)phase, detail, (ULONG)status};
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    FILE_STANDARD_INFORMATION fileInfo;
    IO_STATUS_BLOCK io;
    HANDLE file;
    LARGE_INTEGER endOfFile;

    if (!MaliStartupTraceEnabled || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        KeAreAllApcsDisabled() || PsGetCurrentProcess() != PsInitialSystemProcess)
        return;

    RtlInitUnicodeString(&name, MALI_WDDM_START_TRACE_PATH);
    InitializeObjectAttributes(&attributes, &name,
                               OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE,
                               NULL, NULL);
    if (!NT_SUCCESS(ZwOpenFile(&file, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                              &attributes, &io, FILE_SHARE_READ,
                              FILE_WRITE_THROUGH | FILE_NON_DIRECTORY_FILE |
                              FILE_SYNCHRONOUS_IO_NONALERT)))
        return;

    if (NT_SUCCESS(ZwQueryInformationFile(file, &io, &fileInfo, sizeof(fileInfo),
                                          FileStandardInformation)) &&
        fileInfo.NumberOfLinks == 1 && fileInfo.EndOfFile.QuadPart <= (LONGLONG)(4096 - sizeof(record))) {
        endOfFile.HighPart = -1;
        endOfFile.LowPart = FILE_WRITE_TO_END_OF_FILE;
        ZwWriteFile(file, NULL, NULL, NULL, &io, (PVOID)record, sizeof(record), &endOfFile, NULL);
    }
    ZwClose(file);
}
#endif
#else
#define MaliStartupMark(phase, detail, status) ((void)0)
#endif

#ifdef MALI_WDDM_DIRECT_MEMORY
static NTSTATUS MaliWddmAllocateDirectSegment(MTK_WDDM_DEVICE_EXTENSION *ctx)
{
    const ULONG bytes = MALI_WDDM_DIRECT_SEGMENT_BYTES;
    DEVICE_DESCRIPTION description = {0};
    description.Version = DEVICE_DESCRIPTION_VERSION3;
    description.Master = TRUE;
    description.DmaAddressWidth = 32;
    description.InterfaceType = InterfaceTypeUndefined;
    description.MaximumLength = bytes;
    ULONG mapRegisters = 0;
    PDMA_ADAPTER dma = IoGetDmaAdapter(ctx->PhysicalDeviceObject, &description, &mapRegisters);
    if (!dma)
        return STATUS_INSUFFICIENT_RESOURCES;

    const DMA_OPERATIONS *ops = dma->DmaOperations;
    PHYSICAL_ADDRESS limit = {.QuadPart = MAXULONG};
    PHYSICAL_ADDRESS address = {0};
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    if (ops->Size >= FIELD_OFFSET(DMA_OPERATIONS, AllocateCommonBufferEx) + sizeof(ops->AllocateCommonBufferEx) &&
        ops->AllocateCommonBufferEx && ops->FreeCommonBuffer) {
        PUCHAR cpu = ops->AllocateCommonBufferEx(dma, &limit, bytes, &address, FALSE, 0);
        if (cpu) {
            BOOLEAN identity = !((ULONG_PTR)cpu & (PAGE_SIZE - 1u)) &&
                address.QuadPart > 0 && (UINT64)address.QuadPart <= (1ull << 32) - bytes &&
                !(address.QuadPart & (PAGE_SIZE - 1u));
            for (ULONG offset = 0; identity && offset < bytes; offset += PAGE_SIZE)
                identity = MmGetPhysicalAddress(cpu + offset).QuadPart == address.QuadPart + offset;

            if (identity) {
                RtlZeroMemory(cpu, bytes);
                KeMemoryBarrier();
                ctx->DirectSegmentDma = dma;
                ctx->DirectSegmentCpu = cpu;
                ctx->DirectSegmentAddress = address;
                return STATUS_SUCCESS;
            }
            ops->FreeCommonBuffer(dma, bytes, address, cpu, FALSE);
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
        } else {
            status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    ops->PutDmaAdapter(dma);
    return status;
}

/* Called after Dxgkrnl stops paging and after the hardware has powered down. */
static VOID MaliWddmReleaseDirectSegment(MTK_WDDM_DEVICE_EXTENSION *ctx)
{
    PDMA_ADAPTER dma = ctx->DirectSegmentDma;
    MaliWddmClearDirectFills(ctx, NULL);
#ifdef MALI_WDDM_PAGING_COPY
    MaliWddmReleasePagingCopy(ctx);
#endif
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    MaliCaptureShutdown(&ctx->Capture);
    MaliWddmReleaseScanoutScale(ctx);
    MaliWddmReleasePresentCopy(ctx);
#endif
    if (!dma)
        return;
    dma->DmaOperations->FreeCommonBuffer(dma, MALI_WDDM_DIRECT_SEGMENT_BYTES,
        ctx->DirectSegmentAddress, ctx->DirectSegmentCpu, FALSE);
    dma->DmaOperations->PutDmaAdapter(dma);
    ctx->DirectSegmentDma = NULL;
    ctx->DirectSegmentCpu = NULL;
    ctx->DirectSegmentAddress.QuadPart = 0;
    MaliStartupMark(MaliDirectSegmentReleased, 0, STATUS_SUCCESS);
}
#endif

#ifdef MALI_WDDM_DISPLAY_PROBE
#ifdef MALI_WDDM_DISPLAY_IRQ_PROBE
static BOOLEAN MaliWddmArmDsiProbe(PVOID context)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = context;
    const MTK_DISP_DSI_ARM_RESULT result = MtkDispArmDsiFrameInterrupt(&ctx->DisplayProbeRegisters,
                                                                     ctx->DsiProbe.Mode);
    if (result != MtkDispDsiArmRejected)
        InterlockedExchange(&ctx->DsiProbe.Armed, 1);
    return result == MtkDispDsiArmActive;
}

static BOOLEAN MaliWddmMaskDsiProbe(PVOID context)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = context;
    if (!InterlockedCompareExchange(&ctx->DsiProbe.Armed, 0, 0))
        return TRUE;
    if (!MtkDispMaskDsiFrameInterrupt(&ctx->DisplayProbeRegisters.Region[MTK_DISP_REGION_DSI0]))
        return FALSE;
    InterlockedExchange(&ctx->DsiProbe.Armed, 0);
    return TRUE;
}

BOOLEAN MaliWddmSampleDsiInterrupt(MTK_WDDM_DEVICE_EXTENSION *ctx)
{
    MALI_DSI_PROBE *capture = &ctx->DsiProbe;
    if (!InterlockedCompareExchange(&capture->Armed, 0, 0) ||
        InterlockedCompareExchange(&capture->Busy, 1, 0))
        return FALSE;

    const BOOLEAN handled = MtkDispAcknowledgeDsiFrameInterrupt(
        &ctx->DisplayProbeRegisters.Region[MTK_DISP_REGION_DSI0]);
    if (handled) {
        const LONG index = InterlockedCompareExchange(&capture->Count, 0, 0);
        if (index < MALI_DSI_PROBE_SAMPLES)
            capture->Ticks[index] = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
        BOOLEAN pending = FALSE;
#ifdef MALI_WDDM_DIRECT_FLIP_PROBE
        MtkDispAdvanceDirectTrial(&ctx->DisplayProbeRegisters, &capture->Trial);
        pending = MtkDispDirectTrialReferencesBuffer(&capture->Trial);
        InterlockedExchange(&capture->TrialPending, pending ? 1 : 0);
#endif
        if (index + 1 >= MALI_DSI_PROBE_SAMPLES && !pending)
            MaliWddmMaskDsiProbe(ctx);
        if (index < MALI_DSI_PROBE_SAMPLES)
            InterlockedIncrement(&capture->Count);
    }
    InterlockedExchange(&capture->Busy, 0);
    return handled;
}

static NTSTATUS MaliWddmStopDsiProbe(MTK_WDDM_DEVICE_EXTENSION *ctx)
{
    if (!InterlockedCompareExchange(&ctx->DsiProbe.Armed, 0, 0))
        return STATUS_SUCCESS;
    const DXGKRNL_INTERFACE *dxgk = &ctx->DxgkInterface;
    BOOLEAN masked = FALSE;
    const NTSTATUS status = dxgk->DxgkCbSynchronizeExecution(
        dxgk->DeviceHandle, MaliWddmMaskDsiProbe, ctx, 0, &masked);
    return NT_SUCCESS(status) && !masked ? STATUS_DEVICE_HARDWARE_ERROR : status;
}

static NTSTATUS MaliWddmRunDsiProbe(MTK_WDDM_DEVICE_EXTENSION *ctx, UINT32 mode)
{
    const DXGKRNL_INTERFACE *dxgk = &ctx->DxgkInterface;
    if (!ctx->DsiProbe.Assigned || !dxgk->DxgkCbSynchronizeExecution)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    LARGE_INTEGER frequency;
    KeQueryPerformanceCounter(&frequency);
    if (frequency.QuadPart <= 0 || frequency.QuadPart > MAXULONG)
        return STATUS_NOT_SUPPORTED;

    ctx->DsiProbe.Mode = mode;
    InterlockedExchange(&ctx->DsiProbe.Count, 0);
    BOOLEAN armed = FALSE;
    NTSTATUS status = dxgk->DxgkCbSynchronizeExecution(
        dxgk->DeviceHandle, MaliWddmArmDsiProbe, ctx, 0, &armed);
    if (NT_SUCCESS(status) && !armed)
        status = STATUS_DEVICE_NOT_READY;
    MaliStartupMark(MaliDisplayProbeDsiArm, mode, status);
    if (NT_SUCCESS(status)) {
        const ULONG64 start = KeQueryInterruptTime();
        LARGE_INTEGER delay = {.QuadPart = -20000};
        while (KeQueryInterruptTime() - start < 2000000ull) {
            BOOLEAN pending = InterlockedCompareExchange(&ctx->DsiProbe.Count, 0, 0) < MALI_DSI_PROBE_SAMPLES;
#ifdef MALI_WDDM_DIRECT_FLIP_PROBE
            pending = pending || InterlockedCompareExchange(&ctx->DsiProbe.TrialPending, 0, 0) != 0;
#endif
            if (!pending)
                break;
            KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
    }

    const NTSTATUS mask = MaliWddmStopDsiProbe(ctx);
    MaliStartupMark(MaliDisplayProbeDsiMask, 0, mask);
    if (!NT_SUCCESS(mask))
        return mask;
    const LONG count = InterlockedCompareExchange(&ctx->DsiProbe.Count, 0, 0);
    if (NT_SUCCESS(status) && count != MALI_DSI_PROBE_SAMPLES)
        status = STATUS_IO_TIMEOUT;
    MaliStartupMark(MaliDisplayProbeDsiCount, (ULONG)count, status);
    if (!NT_SUCCESS(status))
        return status;

    ULONG minUs = MAXULONG;
    ULONG maxUs = 0;
    for (ULONG index = 1; index < MALI_DSI_PROBE_SAMPLES; ++index) {
        const ULONG64 before = ctx->DsiProbe.Ticks[index - 1u];
        const ULONG64 after = ctx->DsiProbe.Ticks[index];
        if (after <= before || after - before > (ULONG64)frequency.QuadPart)
            return STATUS_DEVICE_DATA_ERROR;
        const ULONG usec = (ULONG)((after - before) * 1000000ull / (ULONG64)frequency.QuadPart);
        minUs = min(minUs, usec);
        maxUs = max(maxUs, usec);
    }

    status = minUs >= 8000u && maxUs <= 35000u ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
    MaliStartupMark(MaliDisplayProbeDsiMinUs, minUs, status);
    MaliStartupMark(MaliDisplayProbeDsiMaxUs, maxUs, status);
    return status;
}
#endif

#ifdef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
static NTSTATUS MaliWddmFinishScanoutFill(MTK_WDDM_DEVICE_EXTENSION *ctx)
{
    const NTSTATUS status = MaliWddmPlatformPowerDown(ctx);
    if (!NT_SUCCESS(status))
        return status;

    if (ctx->DsiProbe.GpuPages) {
        PDMA_ADAPTER adapter = ctx->DsiProbe.TrialSurfaces.DmaAdapter;
        adapter->DmaOperations->FreeCommonBuffer(adapter, MALI_DIRECT_PROBE_GPU_BYTES,
            ctx->DsiProbe.GpuPagesAddress, ctx->DsiProbe.GpuPages, FALSE);
        ctx->DsiProbe.GpuPages = NULL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS MaliWddmRunScanoutFill(MTK_WDDM_DEVICE_EXTENSION *ctx)
{
    const MTK_DISP_DIRECT_SURFACES *surfaces = &ctx->DsiProbe.TrialSurfaces;
    PDMA_ADAPTER adapter = surfaces->DmaAdapter;
    PHYSICAL_ADDRESS limit = {.QuadPart = MAXULONG};
    PHYSICAL_ADDRESS address = {0};
    PVOID pages = adapter->DmaOperations->AllocateCommonBufferEx(adapter, &limit,
        MALI_DIRECT_PROBE_GPU_BYTES, &address, FALSE, 0);
    if (!pages)
        return STATUS_INSUFFICIENT_RESOURCES;
    ctx->DsiProbe.GpuPages = pages;
    ctx->DsiProbe.GpuPagesAddress = address;

    if (((ULONG_PTR)pages & (PAGE_SIZE - 1u)) || address.QuadPart <= 0 ||
        (address.QuadPart & (PAGE_SIZE - 1u)) ||
        address.QuadPart > (LONGLONG)MAXULONG - MALI_DIRECT_PROBE_GPU_BYTES + 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (ULONG offset = 0; offset < MALI_DIRECT_PROBE_GPU_BYTES; offset += PAGE_SIZE) {
        if (MmGetPhysicalAddress((PUCHAR)pages + offset).QuadPart != address.QuadPart + offset)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    RtlZeroMemory(pages, MALI_DIRECT_PROBE_GPU_BYTES);
    NTSTATUS status = MaliWddmPlatformPowerUp(ctx, TRUE);
    MaliStartupMark(MaliDisplayProbeGpuPower, ctx->GpuId, status);
    if (NT_SUCCESS(status)) {
        ULONG verified = 0;
        status = MaliWddmRenderScanoutProbe(ctx, pages, (UINT64)address.QuadPart,
            surfaces->CpuAddress, surfaces->Primary[0].DisplayAddress, &verified);
        MaliStartupMark(MaliDisplayProbeGpuWords, verified, status);
    }
    return status;
}
#endif

#ifdef MALI_WDDM_DIRECT_SCANOUT_PROBE
static NTSTATUS MaliWddmProbeDirectSurfaces(MTK_WDDM_DEVICE_EXTENSION *ctx, const MTK_DISP_PRIMARY *post, UINT32 mode)
{
    if (!post->MappedBytes || post->MappedBytes > MAXULONG / 2u)
        return STATUS_INVALID_PARAMETER;

    DEVICE_DESCRIPTION description = {0};
    description.Version = DEVICE_DESCRIPTION_VERSION3;
    description.Master = TRUE;
    description.DmaAddressWidth = 32;
    description.InterfaceType = InterfaceTypeUndefined;
    description.MaximumLength = (ULONG)(post->MappedBytes * 2u);
    ULONG maps = 0;
    PDMA_ADAPTER adapter = IoGetDmaAdapter(ctx->PhysicalDeviceObject, &description, &maps);
    MaliStartupMark(MaliDisplayProbeDirectDmaAdapter, maps,
                    adapter ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES);
    if (!adapter)
        return STATUS_INSUFFICIENT_RESOURCES;

#ifdef MALI_WDDM_DIRECT_FLIP_PROBE
    MTK_DISP_DIRECT_SURFACES *surfaces = &ctx->DsiProbe.TrialSurfaces;
#else
    MTK_DISP_DIRECT_SURFACES allocated = {0};
    MTK_DISP_DIRECT_SURFACES *surfaces = &allocated;
    UNREFERENCED_PARAMETER(mode);
#endif
    NTSTATUS status = MtkDispAllocateDirectSurfaces(adapter, post, surfaces);
    MaliStartupMark(MaliDisplayProbeDirectSurface0, (ULONG)surfaces->Primary[0].DisplayAddress, status);
    MaliStartupMark(MaliDisplayProbeDirectSurface1, (ULONG)surfaces->Primary[1].DisplayAddress, status);
    MaliStartupMark(MaliDisplayProbeDirectSurfaceBytes, (ULONG)surfaces->Primary[0].MappedBytes, status);
#ifdef MALI_WDDM_DIRECT_FLIP_PROBE
    if (NT_SUCCESS(status)) {
        MTK_DISP_DIRECT_TRIAL *trial = &ctx->DsiProbe.Trial;
#ifdef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
        status = MaliWddmRunScanoutFill(ctx);
        const NTSTATUS off = MaliWddmFinishScanoutFill(ctx);
        MaliStartupMark(MaliDisplayProbeGpuOff, 0, off);
        if (!NT_SUCCESS(off))
            return off;
        if (!NT_SUCCESS(status))
            goto FreeSurfaces;
#else
        RtlFillMemoryUlong(surfaces->CpuAddress, (SIZE_T)post->MappedBytes, 0x00184468u);
#endif
        KeMemoryBarrier();
        status = MtkDispPrepareDirectTrial(&ctx->DisplayProbeRegisters, post, &surfaces->Primary[0], mode, trial) ?
                 STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
        MaliStartupMark(MaliDisplayProbeTrialPrepare, mode, status);
        if (NT_SUCCESS(status))
            status = MaliWddmRunDsiProbe(ctx, mode);
        if (InterlockedCompareExchange(&ctx->DsiProbe.Armed, 0, 0))
            return STATUS_DEVICE_BUSY;
        const BOOLEAN restored = trial->Phase == MtkDispTrialRestored;
        MaliStartupMark(MaliDisplayProbeTrialObserved, trial->ObservedAddress,
                        trial->ObservedAddress ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR);
        MaliStartupMark(MaliDisplayProbeTrialRestored, restored ? (ULONG)post->DisplayAddress : 0,
                        restored ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY);
        if (MtkDispDirectTrialReferencesBuffer(trial))
            return STATUS_DEVICE_BUSY;
        if (NT_SUCCESS(status) && (!restored || !trial->ObservedAddress))
            status = STATUS_DEVICE_DATA_ERROR;
    }
#endif
#ifdef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
FreeSurfaces:
#endif
    MtkDispFreeDirectSurfaces(surfaces);
    adapter->DmaOperations->PutDmaAdapter(adapter);
    return status;
}
#endif

static NTSTATUS MaliWddmCleanupDisplayProbe(MTK_WDDM_DEVICE_EXTENSION *ctx)
{
#ifdef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
    const NTSTATUS off = MaliWddmFinishScanoutFill(ctx);
    if (!NT_SUCCESS(off))
        return off;
#endif
#ifdef MALI_WDDM_DISPLAY_IRQ_PROBE
    const NTSTATUS mask = MaliWddmStopDsiProbe(ctx);
    if (!NT_SUCCESS(mask))
        return mask;
#endif
#ifdef MALI_WDDM_DIRECT_FLIP_PROBE
    if (MtkDispDirectTrialReferencesBuffer(&ctx->DsiProbe.Trial))
        return STATUS_DEVICE_BUSY;
    if (ctx->DsiProbe.TrialSurfaces.CpuAddress) {
        PDMA_ADAPTER adapter = ctx->DsiProbe.TrialSurfaces.DmaAdapter;
        MtkDispFreeDirectSurfaces(&ctx->DsiProbe.TrialSurfaces);
        adapter->DmaOperations->PutDmaAdapter(adapter);
    }
#endif
    if (!ctx->DxgkInterface.DxgkCbUnmapMemory)
        return STATUS_SUCCESS;
    const NTSTATUS status = MtkDispUnmapVideoRegisters(&ctx->DxgkInterface, &ctx->DisplayProbeRegisters);
#ifdef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
    if (NT_SUCCESS(status) && ctx->Hardware) {
        const NTSTATUS released = MaliWddmPlatformRelease(ctx);
        MaliStartupMark(MaliDisplayProbeGpuRelease, 0, released);
        return released;
    }
#endif
    return status;
}

static NTSTATUS MaliWddmRunDisplayProbe(MTK_WDDM_DEVICE_EXTENSION *ctx, const DXGKRNL_INTERFACE *Dxgk,
                                      PHYSICAL_ADDRESS registers, ULONG length)
{
#ifndef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
    UNREFERENCED_PARAMETER(registers);
    UNREFERENCED_PARAMETER(length);
#endif
    NTSTATUS status = MaliWddmCleanupDisplayProbe(ctx);
    if (!NT_SUCCESS(status))
        return status;

    ctx->DxgkInterface = *Dxgk;
    status = MtkDispMapVideoRegisters(Dxgk, ctx->PhysicalDeviceObject, &ctx->DisplayProbeRegisters);
    MaliStartupMark(MaliDisplayProbeMap, 0, status);
    MALI_WDDM_TRACE("InheritedDisplayMap", 0, 0, 0, status);
    if (NT_SUCCESS(status)) {
        const MTK_DISP_PANEL_DESC *panel = MtkDispGetPanelByName("m100t_ft8205_jt130wuf001a01_pen_wuxga");
        MTK_DISP_INHERITED_VIDEO link = {0};
        status = MtkDispInspectInheritedVideo(&ctx->DisplayProbeRegisters, panel, &link)
            ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
        MaliStartupMark(MaliDisplayProbeClocks, link.ClockGates, status);
        MaliStartupMark(MaliDisplayProbeAddress, (ULONG)link.Primary.DisplayAddress, status);
        MaliStartupMark(MaliDisplayProbeMode, link.DsiMode | ((ULONG)link.Route << 24), status);
        MaliStartupMark(MaliDisplayProbeGeometry, (link.Primary.Width << 16) | link.Primary.Height, status);
        MaliStartupMark(MaliDisplayProbeRoot, link.RawM4uRoot, status);
        MALI_WDDM_TRACE("InheritedDisplayRoute", link.Route, link.ClockGates, link.RawM4uRoot, status);
        MALI_WDDM_TRACE("InheritedDisplayPrimary", link.DsiMode, (ULONG)link.Primary.DisplayAddress,
                       link.Primary.Pitch, status);
        MALI_WDDM_TRACE("InheritedDisplayVertical", link.VActive, link.VSyncLines,
                       (link.VBackPorch << 16) | link.VFrontPorch, status);
        MALI_WDDM_TRACE("InheritedDisplayHorizontal", link.HSyncBytes, link.HBackPorchBytes,
                       link.HFrontPorchBytes, status);
#ifdef MALI_WDDM_POST_OWNERSHIP_PROBE
        if (NT_SUCCESS(status)) {
            DXGK_DISPLAY_INFORMATION post = {0};
            MTK_DISP_PRIMARY primary = {0};
            status = MtkDispAcquirePostPrimary(Dxgk, &ctx->DisplayProbeRegisters, &post, &primary);
            MaliStartupMark(MaliDisplayProbePostGeometry, (post.Width << 16) | post.Height, status);
            MaliStartupMark(MaliDisplayProbePostAddressLow, post.PhysicAddress.LowPart, status);
            MaliStartupMark(MaliDisplayProbePostAddressHigh, (ULONG)post.PhysicAddress.HighPart, status);
            MaliStartupMark(MaliDisplayProbePostPitch, post.Pitch, status);
            MaliStartupMark(MaliDisplayProbePostFormat, (ULONG)post.ColorFormat, status);
            MaliStartupMark(MaliDisplayProbePostTarget, post.TargetId, status);
            MALI_WDDM_TRACE("PostDisplayPrimary", post.Pitch, post.Width, post.Height, status);
            MALI_WDDM_TRACE("PostDisplayAddress", (ULONG)post.PhysicAddress.HighPart, post.PhysicAddress.LowPart,
                           (ULONG)post.ColorFormat, status);
            MALI_WDDM_TRACE("PostDisplayTarget", post.TargetId, post.AcpiId, (ULONG)primary.MappedBytes, status);
#ifdef MALI_WDDM_DISPLAY_IRQ_PROBE
            if (NT_SUCCESS(status))
                status = MaliWddmRunDsiProbe(ctx, link.DsiMode);
#endif
#ifdef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
            if (NT_SUCCESS(status)) {
                status = MaliWddmPlatformInitialize(ctx, Dxgk, registers, length);
                MaliStartupMark(MaliDisplayProbeGpuMap, length, status);
            }
#endif
#ifdef MALI_WDDM_DIRECT_SCANOUT_PROBE
            if (NT_SUCCESS(status))
                status = MaliWddmProbeDirectSurfaces(ctx, &primary, link.DsiMode);
#endif
        }
#endif
    }

    const NTSTATUS released = MaliWddmCleanupDisplayProbe(ctx);
    MaliStartupMark(MaliDisplayProbeRelease, 0, released);
    if (!NT_SUCCESS(released))
        return released;
    return NT_SUCCESS(status) ? STATUS_DEVICE_NOT_READY : status;
}
#endif

/* ------------------------------------------------------------------ */
/* Forward declarations                                                 */
/* ------------------------------------------------------------------ */
DRIVER_INITIALIZE DriverEntry;
DXGKDDI_GETROOTPAGETABLESIZE MaliWddmGetRootPageTableSize;
DXGKDDI_SETROOTPAGETABLE MaliWddmSetRootPageTable;
DXGKDDI_SUBMITCOMMANDVIRTUAL MaliWddmSubmitCommandVirtual;


NTSTATUS APIENTRY MtkWddmDxgkAddDevice(
    IN_CONST_PDEVICE_OBJECT PhysicalDeviceObject,
    OUT_PPVOID MiniportDeviceContext
);
static NTSTATUS
MaliWddmCheckResources(
    MTK_WDDM_DEVICE_EXTENSION *ctx,
    const DXGKRNL_INTERFACE *dxgk,
    PHYSICAL_ADDRESS *registers,
    ULONG *length)
{
    DXGK_DEVICE_INFO info;
    const CM_PARTIAL_RESOURCE_LIST *resources;
    const MTK_WDDM_SOC_DESC *soc = ctx->Adapter.pSocDesc;
    ULONG matchingMemory = 0;
    ULONG interrupts = 0;
    NTSTATUS status;

#ifdef MALI_WDDM_DISPLAY_CONTROL
    ctx->DsiInterruptAssigned = FALSE;
#endif
#ifdef MALI_WDDM_DISPLAY_IRQ_PROBE
    ctx->DsiProbe.Assigned = FALSE;
#endif
    if (!dxgk->DxgkCbGetDeviceInformation || !soc)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&info, sizeof(info));
    status = dxgk->DxgkCbGetDeviceInformation(dxgk->DeviceHandle, &info);
    if (!NT_SUCCESS(status))
        return status;
    if (info.PhysicalDeviceObject != ctx->PhysicalDeviceObject ||
        !info.TranslatedResourceList || info.TranslatedResourceList->Count != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    resources = &info.TranslatedResourceList->List[0].PartialResourceList;
    for (ULONG i = 0; i < resources->Count; ++i) {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *entry = &resources->PartialDescriptors[i];
        if (entry->Type == CmResourceTypeMemory &&
            entry->u.Memory.Start.QuadPart == (LONGLONG)soc->GpuRegisterBase &&
            entry->u.Memory.Length == soc->GpuRegisterLength) {
            matchingMemory++;
            *registers = entry->u.Memory.Start;
            *length = entry->u.Memory.Length;
        }
        if (entry->Type == CmResourceTypeInterrupt)
            interrupts++;
    }
#if defined(MALI_WDDM_DISPLAY_CONTROL) || defined(MALI_WDDM_DISPLAY_POWER_PROBE) || \
    defined(MALI_WDDM_DISPLAY_IRQ_PROBE) || defined(MALI_WDDM_DIRECT_SEGMENT_PROBE)
    if (matchingMemory == 1 && interrupts == soc->GpuInterruptCount + 1u) {
        status = MtkDispValidateDsiInterruptResources(dxgk, resources);
#ifdef MALI_WDDM_DISPLAY_CONTROL
        ctx->DsiInterruptAssigned = NT_SUCCESS(status);
#endif
#ifdef MALI_WDDM_DISPLAY_IRQ_PROBE
        ctx->DsiProbe.Assigned = NT_SUCCESS(status);
#endif
        return status;
    }
#endif
#if defined(MALI_WDDM_DISPLAY_CONTROL) || defined(MALI_WDDM_DISPLAY_IRQ_PROBE)
    /* Full display startup requires the panel IRQ before claiming power. */
    return STATUS_DEVICE_CONFIGURATION_ERROR;
#else
    if (matchingMemory != 1 || interrupts != soc->GpuInterruptCount)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
#endif
}

NTSTATUS APIENTRY MtkWddmDxgkStartDevice(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_PDXGK_START_INFO DxgkStartInfo,
    IN_PDXGKRNL_INTERFACE DxgkInterface,
    OUT_PULONG NumberOfVideoPresentSources,
    OUT_PULONG NumberOfChildren
);
NTSTATUS APIENTRY MtkWddmDxgkStopDevice(IN_CONST_PVOID MiniportDeviceContext);
NTSTATUS APIENTRY MtkWddmDxgkRemoveDevice(IN_CONST_PVOID MiniportDeviceContext);
NTSTATUS APIENTRY MtkWddmDxgkQueryChildRelations(
    IN_CONST_PVOID MiniportDeviceContext,
    _Inout_updates_bytes_(ChildRelationsSize) PDXGK_CHILD_DESCRIPTOR ChildRelations,
    _In_ ULONG ChildRelationsSize
);
NTSTATUS APIENTRY MtkWddmDxgkQueryChildStatus(
    IN_CONST_PVOID MiniportDeviceContext,
    INOUT_PDXGK_CHILD_STATUS ChildStatus,
    IN_BOOLEAN NonDestructiveOnly
);
NTSTATUS APIENTRY MtkWddmDxgkQueryDeviceDescriptor(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_ULONG ChildUid,
    INOUT_PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor
);
NTSTATUS APIENTRY MtkWddmDxgkSetPowerState(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_ULONG DeviceUid,
    IN_DEVICE_POWER_STATE DevicePowerState,
    IN_POWER_ACTION ActionType
);
NTSTATUS APIENTRY MtkWddmDxgkNotifyAcpiEvent(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_DXGK_EVENT_TYPE EventType,
    IN_ULONG Event,
    IN_PVOID Argument,
    OUT_PULONG AcpiFlags
);
VOID APIENTRY MtkWddmDxgkResetDevice(IN_CONST_PVOID MiniportDeviceContext);
NTSTATUS APIENTRY MtkWddmDxgkQueryInterface(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_PQUERY_INTERFACE QueryInterface
);
VOID APIENTRY MtkWddmDxgkControlEtwLogging(
    IN_BOOLEAN Enable,
    IN_ULONG Flags,
    IN_UCHAR Level
);
VOID APIENTRY MtkWddmDxgkUnload(VOID);

/* Adapter / memory / scheduler DDIs (implemented further down) */
NTSTATUS APIENTRY MtkWddmDxgkQueryAdapterInfo(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_QUERYADAPTERINFO pQueryAdapterInfo
);
NTSTATUS APIENTRY MtkWddmDxgkCreateDevice(
    IN_CONST_HANDLE hAdapter,
    _Inout_ DXGKARG_CREATEDEVICE* pCreateDevice
);
NTSTATUS APIENTRY MtkWddmDxgkDestroyDevice(IN_CONST_HANDLE hDevice);
NTSTATUS APIENTRY MtkWddmDxgkOpenAllocation(
    IN_CONST_HANDLE hDevice,
    IN_CONST_PDXGKARG_OPENALLOCATION pOpenAllocation
);
NTSTATUS APIENTRY MtkWddmDxgkCloseAllocation(
    IN_CONST_HANDLE hDevice,
    IN_CONST_PDXGKARG_CLOSEALLOCATION pCloseAllocation
);
NTSTATUS APIENTRY MtkWddmDxgkCreateAllocation(
    IN_CONST_HANDLE hAdapter,
    _Inout_ DXGKARG_CREATEALLOCATION* pCreateAllocation
);
NTSTATUS APIENTRY MtkWddmDxgkDestroyAllocation(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_DESTROYALLOCATION pDestroyAllocation
);
NTSTATUS APIENTRY MtkWddmDxgkSubmitCommand(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_SUBMITCOMMAND pSubmitCommand
);
NTSTATUS APIENTRY MtkWddmDxgkBuildPagingBuffer(
    IN_CONST_HANDLE hAdapter,
    IN_PDXGKARG_BUILDPAGINGBUFFER pBuildPagingBuffer
);
NTSTATUS APIENTRY MtkWddmDxgkRenderKm(
    IN_CONST_HANDLE hContext,
    INOUT_PDXGKARG_RENDER pRenderKmArgs
);
NTSTATUS APIENTRY MtkWddmDxgkQueryCurrentFence(
    IN_CONST_HANDLE hAdapter,
    INOUT_PDXGKARG_QUERYCURRENTFENCE pCurrentFence
);

/* ------------------------------------------------------------------ */
/* Global state                                                         */
/* ------------------------------------------------------------------ */
#define MALI_WDDM_POOL_TAG  'DdwM'

static MTK_WDDM_DEVICE_EXTENSION g_DeviceContext;
MTK_WDDM_DEVICE_EXTENSION *g_pDeviceContext = &g_DeviceContext;
static PDRIVER_OBJECT g_DriverObject = NULL;
static PUNICODE_STRING g_RegistryPath = NULL;

/* The DDI wrappers below can recover the real adapter context from hAdapter;
 * hDevice/hContext callbacks still use the single-adapter global. */
static MTK_WDDM_DEVICE_EXTENSION *MtkWddmCtxFromAdapter(HANDLE hAdapter)
{
    return hAdapter ? (MTK_WDDM_DEVICE_EXTENSION *)hAdapter : g_pDeviceContext;
}


#ifdef MALI_WDDM_DISPLAY_CONTROL
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
static BOOLEAN MaliWddmArmDirectFrames(PVOID context)
{
    MALI_WDDM_SCANOUT *scanout = context;
    const MTK_DISP_DSI_ARM_RESULT result = MtkDispArmDsiFrameInterrupt(
        &scanout->Registers, scanout->Present.DsiMode);
    scanout->DsiInterruptOwned = result != MtkDispDsiArmRejected;
    return result == MtkDispDsiArmActive;
}

static NTSTATUS MaliWddmStartDirectScanout(MTK_WDDM_DEVICE_EXTENSION *ctx)
{
    if (!ctx->DsiInterruptAssigned || !ctx->DirectSegmentCpu || ctx->Scanout)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    MALI_WDDM_SCANOUT *scanout = &ctx->DirectScanout;
    RtlZeroMemory(scanout, sizeof(*scanout));
    ctx->Scanout = scanout;

    const DXGKRNL_INTERFACE *dxgk = &ctx->DxgkInterface;
    NTSTATUS status = MtkDispMapVideoRegisters(dxgk, ctx->PhysicalDeviceObject, &scanout->Registers);
    MaliStartupMark(MaliDirectDisplayMapped, 0, status);
    if (!NT_SUCCESS(status))
        return status;

    const MTK_DISP_PANEL_DESC *panel = MtkDispGetPanelByName("m100t_ft8205_jt130wuf001a01_pen_wuxga");
    MTK_DISP_INHERITED_VIDEO video = {0};
    MTK_DISP_PRIMARY *post = &scanout->Takeover.Primary;
    if (!MtkDispInspectInheritedVideo(&scanout->Registers, panel, &video) || video.Route != MtkDispOvlRouteDirect)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    MaliStartupMark(MaliDirectInheritedAddress, (ULONG)video.Primary.DisplayAddress, STATUS_SUCCESS);
    MaliStartupMark(MaliDirectInheritedGeometry, (video.Primary.Width << 16) | video.Primary.Height,
                    STATUS_SUCCESS);
    MaliStartupMark(MaliDirectInheritedPitch, video.Primary.Pitch, STATUS_SUCCESS);
    status = MtkDispAcquirePostPrimary(dxgk, &scanout->Registers, &scanout->PostDisplay, post);
    MaliStartupMark(MaliDirectDisplayPost, (ULONG)post->DisplayAddress, status);
    MaliStartupMark(MaliDisplayProbePostGeometry,
                    (scanout->PostDisplay.Width << 16) | scanout->PostDisplay.Height, status);
    MaliStartupMark(MaliDisplayProbePostAddressLow, scanout->PostDisplay.PhysicAddress.LowPart, status);
    MaliStartupMark(MaliDisplayProbePostAddressHigh, (ULONG)scanout->PostDisplay.PhysicAddress.HighPart, status);
    MaliStartupMark(MaliDisplayProbePostPitch, scanout->PostDisplay.Pitch, status);
    MaliStartupMark(MaliDisplayProbePostFormat, (ULONG)scanout->PostDisplay.ColorFormat, status);
    MaliStartupMark(MaliDisplayProbePostTarget, scanout->PostDisplay.TargetId, status);
    if (!NT_SUCCESS(status))
        return status;

    const UINT64 base = (UINT64)ctx->DirectSegmentAddress.QuadPart;
    scanout->Io.Ovl = &scanout->Registers.Region[MTK_DISP_REGION_OVL0];
    scanout->Io.Dsi = &scanout->Registers.Region[MTK_DISP_REGION_DSI0];
    if ((base < post->DisplayAddress + post->MappedBytes && post->DisplayAddress < base + MALI_WDDM_DIRECT_SEGMENT_BYTES) ||
        !MtkDispTrackInitialPrimary(scanout->Io.Ovl, post, &scanout->Present) ||
        !MtkDispInitFixedVidPn(&scanout->FixedMode, panel, post, 0))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    ctx->PrimaryMode = (MALI_WDDM_PRIMARY_MODE){post->Width, post->Height, post->Pitch,
        (UINT32)base, MALI_WDDM_DIRECT_SEGMENT_BYTES, scanout->FixedMode.Signal.VSyncFreq};
    if (!MaliWddmPrimaryModeReady(ctx))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    /* Non-fatal: lower-resolution GPU scaling uses two native shadow buffers.
     * If contiguous memory is unavailable, native rotation still works cleanly. */
    const NTSTATUS scaleStatus = MaliWddmAllocateScanoutScale(ctx, post);
    scanout->FixedMode.ScalingReady = NT_SUCCESS(scaleStatus);
    MALI_WDDM_TRACE("ScanoutScaleAlloc", scanout->FixedMode.ScalingReady,
                    (ULONG)scanout->Scale.ShadowPrimary[0].DisplayAddress,
                    (ULONG)scanout->Scale.ShadowPrimary[1].DisplayAddress, scaleStatus);

    scanout->Present.DsiMode = video.DsiMode;
    ctx->DisplayMode = &scanout->FixedMode;
    BOOLEAN armed = FALSE;
    status = dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, MaliWddmArmDirectFrames, scanout, 0, &armed);
    if (NT_SUCCESS(status) && (!armed || InterlockedCompareExchange(&scanout->DsiFrameFaulted, 0, 0)))
        status = STATUS_DEVICE_HARDWARE_ERROR;
    MaliStartupMark(MaliDirectDisplayArmed, video.DsiMode, status);
    return status;
}
#endif

static const MTK_DISP_FIXED_VIDPN *MaliWddmFixedVidPn(const MTK_WDDM_DEVICE_EXTENSION *ctx)
{
    if (!MaliWddmPrimaryModeReady(ctx) || !ctx->DsiInterruptAssigned || !ctx->DisplayMode || !ctx->Scanout ||
        InterlockedCompareExchange(&ctx->Scanout->Stopping, 0, 0) || !ctx->Scanout->DsiInterruptOwned)
        return NULL;

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (InterlockedCompareExchange(&ctx->Scanout->DsiFrameFaulted, 0, 0))
        return NULL;
#endif
    const MALI_WDDM_PRIMARY_MODE *primary = &ctx->PrimaryMode;
    const MTK_DISP_FIXED_VIDPN *mode = ctx->DisplayMode;
    const D3DDDI_RATIONAL refresh = mode->Signal.VSyncFreq;
    if (mode->Rendering.PrimSurfSize.cx != primary->Width ||
        mode->Rendering.PrimSurfSize.cy != primary->Height ||
        mode->Rendering.Stride != primary->Pitch || !refresh.Denominator ||
#ifndef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        ctx->Scanout->Arena.Aperture.Base != primary->ApertureBase ||
        ctx->Scanout->Arena.Aperture.Bytes != primary->ApertureBytes ||
#endif
        (UINT64)refresh.Numerator * primary->RefreshRate.Denominator !=
        (UINT64)primary->RefreshRate.Numerator * refresh.Denominator)
        return NULL;
    return mode;
}

static DXGKDDI_ISSUPPORTEDVIDPN MaliWddmIsSupportedVidPn;
static NTSTATUS APIENTRY MaliWddmIsSupportedVidPn(IN_CONST_HANDLE Adapter, INOUT_PDXGKARG_ISSUPPORTEDVIDPN Args)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
    if (!Args) {
        return STATUS_INVALID_PARAMETER;
    }
    NTSTATUS status = STATUS_SUCCESS;
    if (mode)
        status = MtkDispVidPnIsSupported(mode, ctx->DxgkInterface.DxgkCbQueryVidPnInterface, Args);
    else
        Args->IsVidPnSupported = Args->hDesiredVidPn == NULL;
    MaliStartupMark(MaliPanelVidPnSupported, NT_SUCCESS(status) && Args->IsVidPnSupported, status);
    return status;
}

static DXGKDDI_RECOMMENDFUNCTIONALVIDPN MaliWddmRecommendVidPn;
static NTSTATUS APIENTRY MaliWddmRecommendVidPn(
    IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_RECOMMENDFUNCTIONALVIDPN_CONST Args)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
    const NTSTATUS status = mode ?
        MtkDispVidPnRecommendFunctional(mode, ctx->DxgkInterface.DxgkCbQueryVidPnInterface, Args, TRUE) :
        STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    MaliStartupMark(MaliPanelVidPnRecommend, mode != NULL, status);
    return status;
}

static DXGKDDI_RECOMMENDVIDPNTOPOLOGY MaliWddmRecommendVidPnTopology;
static NTSTATUS APIENTRY MaliWddmRecommendVidPnTopology(
    IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_RECOMMENDVIDPNTOPOLOGY_CONST Args)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
    const NTSTATUS status = mode ?
        MtkDispVidPnRecommendTopology(mode, ctx->DxgkInterface.DxgkCbQueryVidPnInterface, Args) :
        STATUS_GRAPHICS_NO_RECOMMENDED_VIDPN_TOPOLOGY;
    MaliStartupMark(MaliPanelVidPnTopology, mode != NULL, status);
    return status;
}

static DXGKDDI_QUERYVIDPNHWCAPABILITY MaliWddmQueryVidPnHwCapability;
static NTSTATUS APIENTRY MaliWddmQueryVidPnHwCapability(
    IN_CONST_HANDLE Adapter, INOUT_PDXGKARG_QUERYVIDPNHWCAPABILITY Args)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
    const NTSTATUS status = mode ?
        MtkDispVidPnQueryHwCapability(mode, ctx->DxgkInterface.DxgkCbQueryVidPnInterface, Args) :
        STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY;
    MaliStartupMark(MaliPanelVidPnHwCapability, mode != NULL, status);
    return status;
}

static DXGKDDI_ENUMVIDPNCOFUNCMODALITY MaliWddmEnumVidPn;
static NTSTATUS APIENTRY MaliWddmEnumVidPn(
    IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_ENUMVIDPNCOFUNCMODALITY_CONST Args)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
    const NTSTATUS status = mode ?
        MtkDispVidPnEnumCofuncModality(mode, ctx->DxgkInterface.DxgkCbQueryVidPnInterface, Args) :
        STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    MaliStartupMark(MaliPanelVidPnEnum, mode != NULL, status);
    return status;
}

static DXGKDDI_RECOMMENDMONITORMODES MaliWddmRecommendMonitorModes;
static NTSTATUS APIENTRY MaliWddmRecommendMonitorModes(
    IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_RECOMMENDMONITORMODES_CONST Args)
{
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(Adapter);
    const NTSTATUS status = mode ? MtkDispVidPnRecommendMonitorMode(mode, Args) : STATUS_NOT_SUPPORTED;
    MaliStartupMark(MaliPanelMonitorModes, mode != NULL, status);
    return status;
}

#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_1
static DXGKDDI_UPDATEMONITORLINKINFO MaliWddmUpdateMonitorLinkInfo;
static NTSTATUS APIENTRY MaliWddmUpdateMonitorLinkInfo(
    IN_CONST_HANDLE Adapter, INOUT_PDXGKARG_UPDATEMONITORLINKINFO Args)
{
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(Adapter);
    const NTSTATUS status = mode ? MtkDispVidPnUpdateMonitorLink(mode, Args) : STATUS_DEVICE_NOT_READY;
    MaliStartupMark(MaliPanelMonitorLink, Args ? Args->VideoPresentTargetId : MAXULONG, status);
    return status;
}
#endif

#define MALI_WDDM_SCANOUT_STOP_100NS 2500000ull

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
/* VidPN control callbacks run at PASSIVE_LEVEL and may yield to the
 * frame interrupt. The MMIO flip callback still takes Busy without waiting. */
static BOOLEAN MaliWddmAcquireDirectScanout(MALI_WDDM_SCANOUT *scanout, ULONG64 start)
{
    LARGE_INTEGER interval = {.QuadPart = -10000};
    while (InterlockedCompareExchange(&scanout->Busy, 1, 0) != 0) {
        if (KeQueryInterruptTime() - start >= MALI_WDDM_SCANOUT_STOP_100NS)
            return FALSE;
        KeDelayExecutionThread(KernelMode, FALSE, &interval);
    }
    return TRUE;
}

static NTSTATUS MaliWddmWaitDirectUpdate(MALI_WDDM_SCANOUT *scanout, ULONG64 start);
#endif

typedef struct _MALI_VIDPN_PUBLICATION {
    MTK_WDDM_DEVICE_EXTENSION *Adapter;
    const MTK_DISP_VIDPN_COMMIT *Next;
} MALI_VIDPN_PUBLICATION;

static BOOLEAN MaliWddmPublishVidPn(PVOID context)
{
    const MALI_VIDPN_PUBLICATION *publication = context;
    MTK_WDDM_DEVICE_EXTENSION *ctx = publication->Adapter;
    MALI_WDDM_SCANOUT *scanout = ctx->Scanout;
    if (InterlockedCompareExchange(&scanout->Stopping, 0, 0))
        return FALSE;

    /* Publish the path in the same interrupt synchronization context as VSync. */
    ctx->CommittedDisplay = *publication->Next;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (ctx->CommittedDisplay.HasPath && !ctx->CommittedDisplay.Flags.PathPoweredOff) {
        MtkDispSetOvlRgbSwap(&scanout->Registers.Region[MTK_DISP_REGION_OVL0],
                             ctx->CommittedDisplay.Rendering.PixelFormat == D3DDDIFMT_A8B8G8R8);
    }
#endif
    return TRUE;
}

static DXGKDDI_COMMITVIDPN MaliWddmCommitVidPn;
static NTSTATUS APIENTRY MaliWddmCommitVidPn(IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_COMMITVIDPN_CONST Args)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = (MTK_WDDM_DEVICE_EXTENSION *)Adapter;
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
    if (!mode) {
        MaliStartupMark(MaliPanelVidPnCommit, 0, STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    MTK_DISP_VIDPN_COMMIT next;
    NTSTATUS status = MtkDispVidPnResolveCommit(mode, ctx->DxgkInterface.DxgkCbQueryVidPnInterface,
                                               Args, TRUE, &next);
    if (!NT_SUCCESS(status)) {
        MaliStartupMark(MaliPanelVidPnCommit, 1, status);
        return status;
    }

    MALI_WDDM_SCANOUT *scanout = ctx->Scanout;
    BOOLEAN ownsBusy = TRUE;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    const ULONG64 start = KeQueryInterruptTime();
    if (!MaliWddmAcquireDirectScanout(scanout, start)) {
        MaliStartupMark(MaliPanelVidPnCommit, 2, STATUS_DEVICE_BUSY);
        return STATUS_DEVICE_BUSY;
    }
    if (InterlockedCompareExchange(&scanout->Stopping, 0, 0)) {
        status = STATUS_DEVICE_NOT_READY;
    } else {
        status = MaliWddmWaitDirectUpdate(scanout, start);
        ownsBusy = status != STATUS_DEVICE_BUSY;
    }
#else
    if (InterlockedCompareExchange(&scanout->Busy, 1, 0) != 0) {
        MaliStartupMark(MaliPanelVidPnCommit, 2, STATUS_DEVICE_BUSY);
        return STATUS_DEVICE_BUSY;
    }
    if (InterlockedCompareExchange(&scanout->Stopping, 0, 0) ||
        scanout->Present.Phase != MtkDispVideoIdle || scanout->Present.VisibilityPhase != MtkDispVisibilityIdle)
        status = STATUS_DEVICE_BUSY;
#endif
    if (NT_SUCCESS(status)) {
        MALI_VIDPN_PUBLICATION publication = {ctx, &next};
        const DXGKRNL_INTERFACE *dxgk = &ctx->DxgkInterface;
        BOOLEAN committed = FALSE;
        status = dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, MaliWddmPublishVidPn,
                                                  &publication, 0, &committed);
        if (NT_SUCCESS(status) && !committed)
            status = STATUS_DEVICE_NOT_READY;
    }
    if (ownsBusy)
        InterlockedExchange(&scanout->Busy, 0);
    MaliStartupMark(MaliPanelVidPnCommit, next.HasPath ? 4 : 3, status);
    MALI_WDDM_DISPLAY_EVENT("DisplayCommit",
        TraceLoggingBoolean(next.HasPath, "HasPath"),
        TraceLoggingBoolean(next.Flags.PathPowerTransition != 0, "PowerTransition"),
        TraceLoggingBoolean(next.Flags.PathPoweredOff != 0, "PoweredOff"),
        TraceLoggingBoolean(Args->hPrimaryAllocation != NULL, "HasPrimary"),
        TraceLoggingUInt32(next.Rotation, "Rotation"),
        TraceLoggingNTStatus(status, "Status"));
    if (NT_SUCCESS(status))
        InterlockedIncrement((volatile LONG *)&ctx->DispDiag.CommitOk);
    else
        InterlockedIncrement((volatile LONG *)&ctx->DispDiag.CommitFail);
    ctx->DispDiag.LastCommitStatus = (UINT32)status;
    return status;
}

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
static DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH MaliWddmUpdateActiveVidPn;
static NTSTATUS APIENTRY MaliWddmUpdateActiveVidPn(
    IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST Args)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    if (mode && Args) {
        MALI_WDDM_SCANOUT *scanout = ctx->Scanout;
        status = STATUS_DEVICE_BUSY;
        if (MaliWddmAcquireDirectScanout(scanout, KeQueryInterruptTime())) {
            status = STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY;
            if (ctx->CommittedDisplay.HasPath && !InterlockedCompareExchange(&scanout->Stopping, 0, 0)) {
                status = MtkDispVidPnValidateActivePath(mode, &Args->VidPnPresentPathInfo);
                if (NT_SUCCESS(status)) {
                    MTK_DISP_VIDPN_COMMIT next = ctx->CommittedDisplay;
                    next.Rotation = Args->VidPnPresentPathInfo.ContentTransformation.Rotation;
                    next.Scaling = Args->VidPnPresentPathInfo.ContentTransformation.Scaling;
                    MALI_VIDPN_PUBLICATION publication = {ctx, &next};
                    const DXGKRNL_INTERFACE *dxgk = &ctx->DxgkInterface;
                    BOOLEAN committed = FALSE;
                    status = dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, MaliWddmPublishVidPn,
                                                              &publication, 0, &committed);
                    if (NT_SUCCESS(status) && !committed)
                        status = STATUS_DEVICE_NOT_READY;
                }
            }
            InterlockedExchange(&scanout->Busy, 0);
        }
    }
    MaliStartupMark(MaliPanelVidPnUpdate, mode != NULL, status);
    if (Args) {
        MALI_WDDM_DISPLAY_EVENT("DisplayPath",
            TraceLoggingUInt32(Args->VidPnPresentPathInfo.ContentTransformation.Rotation, "Rotation"),
            TraceLoggingNTStatus(status, "Status"));
    }
    return status;
}

/* The adapter advertises no hardware cursor. The compositor draws it. */
static DXGKDDI_SETPOINTERPOSITION MaliWddmSetPointerPosition;
static NTSTATUS APIENTRY MaliWddmSetPointerPosition(
    IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_SETPOINTERPOSITION Args)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    if (!ctx || !Args || Args->VidPnSourceId != 0) {
        return STATUS_INVALID_PARAMETER;
    }

    /* PointerCaps is zero and SetPointerShape returns STATUS_NOT_SUPPORTED so
     * DWM draws a software cursor. Dxgkrnl's DdiSetPointerPosition treats any
     * non-zero NTSTATUS as an invalid driver status code. */
    return STATUS_SUCCESS;
}

static DXGKDDI_SETPOINTERSHAPE MaliWddmSetPointerShape;
static NTSTATUS APIENTRY MaliWddmSetPointerShape(
    IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_SETPOINTERSHAPE Args)
{
    if (!Args || Args->VidPnSourceId != 0) {
        return STATUS_INVALID_PARAMETER;
    }
    const NTSTATUS status = MaliWddmFixedVidPn(Adapter) ? STATUS_NOT_SUPPORTED : STATUS_NO_MEMORY;
    return status;
}

static DXGKDDI_GETSCANLINE MaliWddmGetScanLine;
static NTSTATUS APIENTRY MaliWddmGetScanLine(IN_CONST_HANDLE Adapter, INOUT_PDXGKARG_GETSCANLINE Args)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    if (!ctx || !Args) {
        return STATUS_INVALID_PARAMETER;
    }

    Args->InVerticalBlank = TRUE;
    Args->ScanLine = 0;

    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
    MALI_WDDM_SCANOUT *scanout = ctx->Scanout;
    if (!mode || Args->VidPnTargetId != mode->TargetId || !scanout ||
        InterlockedCompareExchange(&scanout->Stopping, 0, 0)) {
        return STATUS_SUCCESS;
    }

    /* Stock MT6789 mtk_disp_ovl.c + MtkDispPresent.c:
     * MM0_CLOCK_GATES (0x100) bit 1 = APB, bit 11 = DISP_OVL0;
     * OVL_FLOW_CTRL_DBG (0x240) bit 10 = addcon_idle and bits [9:0] == 0x20 = eng_act;
     * OVL_ADDCON_DBG (0x244) bits [28:16] = active ROI_Y raster scanline. */
    const MTK_DISP_MMIO *config = &scanout->Registers.Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *ovl = &scanout->Registers.Region[MTK_DISP_REGION_OVL0];
    if (config->Read && ovl->Read &&
        !(config->Read(config->Context, 0x100u) & ((1u << 1) | (1u << 11)))) {
        const UINT32 enable = ovl->Read(ovl->Context, 0x00cu);
        if (enable != 0xffffffffu && (enable & 1u)) {
            const UINT32 flow = ovl->Read(ovl->Context, 0x240u);
            const UINT32 addcon = ovl->Read(ovl->Context, 0x244u);
            if (flow != 0xffffffffu && addcon != 0xffffffffu &&
                !(flow & (1u << 10)) && (flow & 0x3ffu) == 0x20u) {
                UINT line = (addcon >> 16) & 0x1fffu;
                const UINT height = mode->Rendering.VisibleRegionSize.cy;
                if (height && line >= height)
                    line = height - 1u;
                Args->InVerticalBlank = FALSE;
                Args->ScanLine = line;
            }
        }
    }
    return STATUS_SUCCESS;
}


static DXGKDDI_SYSTEM_DISPLAY_ENABLE MaliWddmSystemDisplayEnable;
static NTSTATUS APIENTRY MaliWddmSystemDisplayEnable(
    _In_ PVOID MiniportDeviceContext,
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
    _In_ PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS Flags,
    _Out_ UINT *Width,
    _Out_ UINT *Height,
    _Out_ D3DDDIFORMAT *ColorFormat)
{
    UNREFERENCED_PARAMETER(Flags);
    MTK_WDDM_DEVICE_EXTENSION *ctx = MiniportDeviceContext;
    if (!ctx || !Width || !Height || !ColorFormat)
        return STATUS_INVALID_PARAMETER;

    /* Bugcheck display takeover must stay idempotent and succeed even if
     * Stopping or DsiFrameFaulted was already set before the crash. */
    const MTK_DISP_FIXED_VIDPN *mode = ctx->DisplayMode;
    MALI_WDDM_SCANOUT *scanout = ctx->Scanout;
    if (!mode || !scanout || !ctx->DirectSegmentCpu || ctx->DirectSegmentAddress.QuadPart <= 0 ||
        (TargetId != D3DDDI_ID_UNINITIALIZED && TargetId != mode->TargetId))
        return STATUS_UNSUCCESSFUL;

    const UINT width = ctx->PrimaryMode.Width;
    const UINT height = ctx->PrimaryMode.Height;
    const UINT pitch = ctx->PrimaryMode.Pitch;
    const UINT64 frameBytes = (UINT64)pitch * height;
    if (!width || !height || pitch != width * 4u || frameBytes > MALI_WDDM_DIRECT_SEGMENT_BYTES)
        return STATUS_UNSUCCESSFUL;

    /* Match MtkDispPresent.c MM0_INHERITED_GATES: APB(1), SMI/OVL/LARB(2,11,17,22,24), DSI0(19). */
    const UINT32 mm0InheritedGates = (1u << 1) | (1u << 2) | (1u << 11) |
                                     (1u << 17) | (1u << 19) | (1u << 22) | (1u << 24);
    const MTK_DISP_MMIO *config = &scanout->Registers.Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *ovl = &scanout->Registers.Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_MMIO *dsi = &scanout->Registers.Region[MTK_DISP_REGION_DSI0];
    if (!config->Read || !ovl->Read || !ovl->Write ||
        (config->Read(config->Context, 0x100u) & mm0InheritedGates))
        return STATUS_UNSUCCESSFUL;
    if (!(ovl->Read(ovl->Context, 0x00cu) & 1u))
        return STATUS_UNSUCCESSFUL;

    InterlockedExchange(&scanout->Stopping, 1);
    InterlockedExchange(&scanout->VsyncRequested, 0);
    if (dsi->Read && dsi->Write)
        (VOID)MtkDispMaskDsiFrameInterrupt(dsi);

    const UINT32 enabled = ovl->Read(ovl->Context, 0x02cu);
    const UINT32 layerMask = scanout->Present.HiddenLayerMask ? scanout->Present.HiddenLayerMask : enabled;
    UINT32 layer = 4u;
    for (UINT32 i = 0; i < 4u; ++i) {
        if (layerMask == (1u << i)) {
            layer = i;
            break;
        }
    }
    if (layer >= 4u)
        layer = 0u;

    RtlZeroMemory(ctx->DirectSegmentCpu, (SIZE_T)frameBytes);
    KeMemoryBarrier();
    ovl->Write(ovl->Context, 0x0f40u + layer * 0x20u, (UINT32)ctx->DirectSegmentAddress.QuadPart);
    if (enabled != (1u << layer))
        ovl->Write(ovl->Context, 0x02cu, 1u << layer);
    scanout->Present.HiddenLayerMask = 0;
    (VOID)ovl->Read(ovl->Context, 0x0f40u + layer * 0x20u);

    *Width = width;
    *Height = height;
    *ColorFormat = D3DDDIFMT_A8R8G8B8;
    return STATUS_SUCCESS;
}

static DXGKDDI_SYSTEM_DISPLAY_WRITE MaliWddmSystemDisplayWrite;
static VOID APIENTRY MaliWddmSystemDisplayWrite(
    _In_ PVOID MiniportDeviceContext,
    _In_reads_bytes_(SourceHeight * SourceStride) PVOID Source,
    _In_ UINT SourceWidth,
    _In_ UINT SourceHeight,
    _In_ UINT SourceStride,
    _In_ UINT PositionX,
    _In_ UINT PositionY)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = MiniportDeviceContext;
    if (!ctx || !Source || !ctx->DirectSegmentCpu || !SourceWidth || !SourceHeight)
        return;

    const UINT width = ctx->PrimaryMode.Width;
    const UINT height = ctx->PrimaryMode.Height;
    const UINT pitch = ctx->PrimaryMode.Pitch;
    if (!width || !height || pitch != width * 4u || PositionX >= width || PositionY >= height)
        return;

    const UINT copyWidth = (SourceWidth <= width - PositionX) ? SourceWidth : (width - PositionX);
    const UINT copyHeight = (SourceHeight <= height - PositionY) ? SourceHeight : (height - PositionY);
    const SIZE_T rowBytes = (SIZE_T)copyWidth * 4u;
    if (SourceStride < rowBytes)
        return;

    const UCHAR *src = (const UCHAR *)Source;
    UCHAR *dst = (UCHAR *)ctx->DirectSegmentCpu + (SIZE_T)PositionY * pitch + (SIZE_T)PositionX * 4u;
    for (UINT row = 0; row < copyHeight; ++row) {
        RtlCopyMemory(dst + (SIZE_T)row * pitch, src + (SIZE_T)row * SourceStride, rowBytes);
    }
    KeMemoryBarrier();
}
#endif

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
static NTSTATUS MaliWddmWaitDirectUpdate(MALI_WDDM_SCANOUT *scanout, ULONG64 start);

VOID MaliWddmQueueScaledShadowFlip(MTK_WDDM_DEVICE_EXTENSION *ctx,
                                  UINT32 shadowIndex, LONG seq, BOOLEAN flipOnNextVSync)
{
    if (!ctx || !ctx->Scanout || shadowIndex >= 2u)
        return;
    MALI_WDDM_SCANOUT *scanout = ctx->Scanout;
    MALI_WDDM_SCANOUT_SCALE_STATE *scale = &scanout->Scale;
    const ULONG64 start = KeQueryInterruptTime();
    if (MaliWddmAcquireDirectScanout(scanout, start)) {
        const BOOLEAN allowPipeline =
            scanout->Present.Phase == MtkDispVideoWaitFrame &&
            scanout->Present.VisibilityPhase == MtkDispVisibilityIdle;
        NTSTATUS waitSt = STATUS_SUCCESS;
        if (!allowPipeline &&
            (scanout->Present.Phase != MtkDispVideoIdle ||
             scanout->Present.VisibilityPhase != MtkDispVisibilityIdle)) {
            waitSt = MaliWddmWaitDirectUpdate(scanout, start);
        }
        if (NT_SUCCESS(waitSt) &&
            !InterlockedCompareExchange(&scanout->Stopping, 0, 0) &&
            !InterlockedCompareExchange(&scanout->DsiFrameFaulted, 0, 0) &&
            scanout->Present.Phase != MtkDispVideoUncertain &&
            ctx->CommittedDisplay.HasPath && !ctx->CommittedDisplay.Flags.PathPoweredOff) {
            const MTK_DISP_PRIMARY *shadow = &scale->ShadowPrimary[shadowIndex];
            const MTK_DISP_VIDEO_RESULT result =
                (scanout->Present.Phase == MtkDispVideoWaitFrame)
                    ? MtkDispQueueDirectPipelinedPresent(&scanout->Registers, &scanout->Present, shadow)
                    : MtkDispQueueDirectVideoPresent(&scanout->Registers, &scanout->Present, shadow,
                        flipOnNextVSync &&
                        scanout->Present.Current.DisplayAddress != scanout->Takeover.Primary.DisplayAddress);
            if (result == MtkDispVideoPending) {
                scanout->AddressMayHaveChanged = TRUE;
                scale->LastQueuedShadowIdx = shadowIndex;
            }
        }
        if (waitSt != STATUS_DEVICE_BUSY)
            InterlockedExchange(&scanout->Busy, 0);
    }
    InterlockedExchange(&scale->CompletedSeq, seq);
    KeSetEvent(&scale->ModeChangeDone, IO_NO_INCREMENT, FALSE);
}
#endif

static __inline UCHAR MaliCaptureRotFromVidPn(D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot)
{
    if (rot >= D3DKMDT_VPPR_IDENTITY && rot <= D3DKMDT_VPPR_ROTATE270_OFFSET270) {
        const UINT32 v = (UINT32)rot - (UINT32)D3DKMDT_VPPR_IDENTITY;
        return (UCHAR)(((v & 3u) + ((v >> 2) & 3u)) & 3u);
    }
    return 0u;
}

static DXGKDDI_SETVIDPNSOURCEADDRESS MaliWddmSetVidPnSourceAddress;
static NTSTATUS APIENTRY MaliWddmSetVidPnSourceAddress(
    IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS Args)
{
    MTK_WDDM_DEVICE_EXTENSION *mutCtx = (MTK_WDDM_DEVICE_EXTENSION *)Adapter;
    const MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    if (mutCtx && Args) {
        mutCtx->DispDiag.LastSetAddrFlags = Args->Flags.Value;
        mutCtx->DispDiag.LastSetAddrSegment = Args->PrimarySegment;
        mutCtx->DispDiag.LastSetAddrPhys = (UINT64)Args->PrimaryAddress.QuadPart;
    }
    if (!MaliWddmFixedVidPn(ctx)) {
        if (mutCtx) {
            InterlockedIncrement((volatile LONG *)&mutCtx->DispDiag.SetAddrFail);
            mutCtx->DispDiag.LastSetAddrStatus = (UINT32)STATUS_INVALID_PARAMETER;
        }
        return STATUS_INVALID_PARAMETER;
    }

    MTK_DISP_PRIMARY next;
    NTSTATUS status = MaliWddmResolveSourceAddress(ctx, Args, &next);
    if (Args && (Args->Flags.ModeChange || !NT_SUCCESS(status))) {
        MALI_WDDM_DISPLAY_EVENT("DisplayPrimaryResolve",
            TraceLoggingUInt32(Args->Flags.Value, "Flags"),
            TraceLoggingUInt32(Args->PrimarySegment, "Segment"),
            TraceLoggingBoolean(Args->hAllocation != NULL, "HasAllocation"),
            TraceLoggingNTStatus(status, "Status"));
    }
    if (!NT_SUCCESS(status)) {
        if (mutCtx) {
            InterlockedIncrement((volatile LONG *)&mutCtx->DispDiag.SetAddrFail);
            mutCtx->DispDiag.LastSetAddrStatus = (UINT32)status;
        }
        return status;
    }

    MALI_WDDM_SCANOUT *scanout = ctx->Scanout;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    const BOOLEAN needsScale = next.Width != ctx->PrimaryMode.Width || next.Height != ctx->PrimaryMode.Height;
    if (needsScale) {
        MALI_WDDM_SCANOUT_SCALE_STATE *scale = &scanout->Scale;
        if (!scale->Ready ||
            InterlockedCompareExchange(&scanout->Stopping, 0, 0) ||
            InterlockedCompareExchange(&scanout->DsiFrameFaulted, 0, 0)) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            BOOLEAN locked = FALSE;
            for (UINT spin = 0; spin < 4096u; ++spin) {
                if (InterlockedCompareExchange(&scale->PendingLock, 1, 0) == 0) {
                    locked = TRUE;
                    break;
                }
                YieldProcessor();
            }
            if (!locked) {
                status = STATUS_NO_MEMORY;
            } else {
                const BOOLEAN passiveScale = KeGetCurrentIrql() == PASSIVE_LEVEL;
                scale->PendingSource = next;
                D3DKMDT_VIDPN_PRESENT_PATH_SCALING scalingPref = ctx->CommittedDisplay.Scaling;
                if (mutCtx) {
                    MALI_CTRL_TUNING_CONFIG ctrlCfg = {0};
                    MaliControlGetTuning(&mutCtx->Control, &ctrlCfg);
                    if (ctrlCfg.ScalingPref == (UINT32)MaliCtrlScalingAspectFit)
                        scalingPref = D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX;
                    else if (ctrlCfg.ScalingPref == (UINT32)MaliCtrlScalingStretch)
                        scalingPref = D3DKMDT_VPPS_STRETCHED;
                    else if (ctrlCfg.ScalingPref == (UINT32)MaliCtrlScalingCentered)
                        scalingPref = D3DKMDT_VPPS_CENTERED;
                }
                scale->PendingScaling = scalingPref;
                scale->PendingFlipOnNextVSync = (Args->Flags.FlipOnNextVSync && !Args->Flags.ModeChange) ? TRUE : FALSE;
                const LONG reqSeq = InterlockedIncrement(&scale->RequestSeq);
                if (Args->Flags.ModeChange && passiveScale)
                    KeClearEvent(&scale->ModeChangeDone);
                InterlockedExchange(&scale->PendingLock, 0);

                if (KeGetCurrentIrql() <= DISPATCH_LEVEL)
                    KeSetEvent(&mutCtx->Engine.WakeWorker, IO_NO_INCREMENT, FALSE);
                else
                    mutCtx->DxgkInterface.DxgkCbQueueDpc(mutCtx->DxgkInterface.DeviceHandle);

                if (Args->Flags.ModeChange && passiveScale) {
                    const ULONG64 waitStart = KeQueryInterruptTime();
                    LARGE_INTEGER step = {.QuadPart = -100000}; /* 10 ms */
                    while ((LONG)(InterlockedCompareExchange(&scale->CompletedSeq, 0, 0) - reqSeq) < 0 &&
                           KeQueryInterruptTime() - waitStart < 2500000ull) {
                        KeWaitForSingleObject(&scale->ModeChangeDone, Executive, KernelMode, FALSE, &step);
                    }
                }
                status = STATUS_SUCCESS;
            }
        }
        if (mutCtx) {
            if (NT_SUCCESS(status)) {
                InterlockedIncrement((volatile LONG *)&mutCtx->DispDiag.SetAddrOk);
                const BOOLEAN rgbSwap = ctx->CommittedDisplay.Rendering.PixelFormat == D3DDDIFMT_A8B8G8R8;
                if (MaliCaptureNotifyFrameEx(&mutCtx->Capture, next.DisplayAddress,
                                             next.Width, next.Height, next.Pitch,
                                             next.MappedBytes, rgbSwap,
                                             MaliCaptureRotFromVidPn(ctx->CommittedDisplay.Rotation))) {
                    if (KeGetCurrentIrql() <= DISPATCH_LEVEL)
                        KeSetEvent(&mutCtx->Engine.WakeWorker, IO_NO_INCREMENT, FALSE);
                    else
                        mutCtx->DxgkInterface.DxgkCbQueueDpc(mutCtx->DxgkInterface.DeviceHandle);
                }
            } else {
                InterlockedIncrement((volatile LONG *)&mutCtx->DispDiag.SetAddrFail);
            }
            mutCtx->DispDiag.LastSetAddrStatus = (UINT32)status;
        }
        return status;
    }
    if (Args->Flags.ModeChange && scanout->Scale.Ready) {
        const LONG curSeq = InterlockedCompareExchange(&scanout->Scale.RequestSeq, 0, 0);
        InterlockedExchange(&scanout->Scale.DispatchedSeq, curSeq);
        InterlockedExchange(&scanout->Scale.PendingOvlFlip, 0);
    }
#endif
    BOOLEAN acquired = FALSE;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    const BOOLEAN passive = KeGetCurrentIrql() == PASSIVE_LEVEL;
    const ULONG64 start = passive ? KeQueryInterruptTime() : 0;
    if (passive) {
        acquired = MaliWddmAcquireDirectScanout(scanout, start);
    } else {
        for (UINT spin = 0; spin < 4096u; ++spin) {
            if (InterlockedCompareExchange(&scanout->Busy, 1, 0) == 0) {
                acquired = TRUE;
                break;
            }
            YieldProcessor();
        }
    }
#else
    acquired = InterlockedCompareExchange(&scanout->Busy, 1, 0) == 0;
#endif
    if (!acquired) {
        return STATUS_NO_MEMORY;
    }

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    const BOOLEAN allowPipeline = !Args->Flags.ModeChange &&
                                  scanout->Present.Phase == MtkDispVideoWaitFrame &&
                                  scanout->Present.VisibilityPhase == MtkDispVisibilityIdle;
    if (passive && !allowPipeline &&
        (scanout->Present.Phase != MtkDispVideoIdle ||
         scanout->Present.VisibilityPhase != MtkDispVisibilityIdle)) {
        const NTSTATUS waited = MaliWddmWaitDirectUpdate(scanout, start);
        if (waited == STATUS_DEVICE_BUSY) {
            return STATUS_NO_MEMORY;
        }
    }
    /* At DIRQL/DISPATCH_LEVEL, an unlatched flip in WaitDsiWrite has not yet
     * been written to OVL0 and can safely be superseded by the newer surface. */
    if (!passive && scanout->Present.Phase == MtkDispVideoWaitDsiWrite &&
        scanout->Present.VisibilityPhase == MtkDispVisibilityIdle) {
        scanout->Present.Pending = (MTK_DISP_PRIMARY){0};
        scanout->Present.RestoreAlternate = (MTK_DISP_PRIMARY){0};
        scanout->Present.Queued = (MTK_DISP_PRIMARY){0};
        scanout->Present.Phase = MtkDispVideoIdle;
    }
#endif

    if (InterlockedCompareExchange(&scanout->Stopping, 0, 0)) {
        status = STATUS_INVALID_PARAMETER;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    } else if (InterlockedCompareExchange(&scanout->DsiFrameFaulted, 0, 0)) {
        status = STATUS_INVALID_PARAMETER;
#endif
    } else if (scanout->Present.Phase == MtkDispVideoUncertain) {
        status = STATUS_INVALID_PARAMETER;
    } else if (scanout->Present.VisibilityPhase != MtkDispVisibilityIdle ||
               (scanout->Present.Phase != MtkDispVideoIdle
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
                && !( !Args->Flags.ModeChange && scanout->Present.Phase == MtkDispVideoWaitFrame )
#endif
               )) {
        status = STATUS_NO_MEMORY;
    } else {
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        MTK_DISP_VIDEO_RESULT result = MtkDispVideoRejected;
        if (ctx->CommittedDisplay.HasPath && !ctx->CommittedDisplay.Flags.PathPoweredOff) {
            result = (!Args->Flags.ModeChange && scanout->Present.Phase == MtkDispVideoWaitFrame)
                ? MtkDispQueueDirectPipelinedPresent(&scanout->Registers, &scanout->Present, &next)
                : MtkDispQueueDirectVideoPresent(&scanout->Registers, &scanout->Present, &next,
                    Args->Flags.FlipOnNextVSync && !Args->Flags.ModeChange &&
                    scanout->Present.Current.DisplayAddress != scanout->Takeover.Primary.DisplayAddress);
            if (result == MtkDispVideoPending)
                scanout->AddressMayHaveChanged = TRUE;
        }
#else
        const MTK_DISP_VIDEO_RESULT result = MtkDispQueueMappedVideoPresent(
            &scanout->Io, scanout->Larb0, scanout->M4u, &scanout->Arena, &ctx->CommittedDisplay,
            &scanout->Present, &scanout->Buffer, &scanout->Present.Current, &next, MTK_DISP_GCE_CFG0_PRIORITY);
#endif
        status = (result == MtkDispVideoPending || result == MtkDispVideoAlreadyCurrent) ?
                 STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    }
    InterlockedExchange(&scanout->Busy, 0);
    if (mutCtx) {
        if (NT_SUCCESS(status)) {
            InterlockedIncrement((volatile LONG *)&mutCtx->DispDiag.SetAddrOk);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
            const BOOLEAN rgbSwap = ctx->CommittedDisplay.Rendering.PixelFormat == D3DDDIFMT_A8B8G8R8;
            if (MaliCaptureNotifyFrameEx(&mutCtx->Capture, next.DisplayAddress,
                                         next.Width, next.Height, next.Pitch,
                                         next.MappedBytes, rgbSwap,
                                         MaliCaptureRotFromVidPn(ctx->CommittedDisplay.Rotation))) {
                if (KeGetCurrentIrql() <= DISPATCH_LEVEL)
                    KeSetEvent(&mutCtx->Engine.WakeWorker, IO_NO_INCREMENT, FALSE);
                else
                    mutCtx->DxgkInterface.DxgkCbQueueDpc(mutCtx->DxgkInterface.DeviceHandle);
            }
#endif
        } else {
            InterlockedIncrement((volatile LONG *)&mutCtx->DispDiag.SetAddrFail);
        }
        mutCtx->DispDiag.LastSetAddrStatus = (UINT32)status;
        /* Preserve raw Args->PrimaryAddress.QuadPart captured on entry in LastSetAddrPhys. */
    }
    return status;
}

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
/* dxgmms2!VidSchiExecuteMmIoFlip falls back to MPO1 at DIRQL even when
 * SupportMultiPlaneOverlay is FALSE (e.g., plane-disable / blanking flip),
 * and ADAPTER_DISPLAY::DdiSetVidPnSourceAddressWithMultiPlaneOverlay jumps
 * directly to the function pointer without a NULL check. Provide a DIRQL-safe
 * single-plane / plane-disable handler so this path never jumps to 0. */
static DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY MaliWddmSetVidPnSourceAddressWithMultiPlaneOverlay;
static NTSTATUS APIENTRY MaliWddmSetVidPnSourceAddressWithMultiPlaneOverlay(
    IN_CONST_HANDLE Adapter,
    IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY Args)
{
    if (!Adapter || !Args || Args->VidPnSourceId != 0) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!Args->PlaneCount || !Args->pPlanes) {
        return STATUS_SUCCESS;
    }

    const DXGK_MULTIPLANE_OVERLAY_PLANE *active = NULL;
    UINT enabledCount = 0;
    for (UINT i = 0; i < Args->PlaneCount; ++i) {
        if (Args->pPlanes[i].Enabled) {
            active = &Args->pPlanes[i];
            ++enabledCount;
        }
    }
    if (enabledCount == 0) {
        /* Plane-disable / blanking flip: nothing active to scan out. */
        return STATUS_SUCCESS;
    }
    if (enabledCount > 1) {
        return STATUS_INVALID_PARAMETER;
    }

    DXGKARG_SETVIDPNSOURCEADDRESS single;
    RtlZeroMemory(&single, sizeof(single));
    single.VidPnSourceId = Args->VidPnSourceId;
    single.PrimarySegment = active->AllocationSegment;
    single.PrimaryAddress = active->AllocationAddress;
    single.hAllocation = active->hAllocation;
    const DXGK_SETVIDPNSOURCEADDRESS_FLAGS allowed = {
        .ModeChange = 1, .FlipImmediate = 1, .FlipOnNextVSync = 1, .SharedPrimaryTransition = 1,
        .IndependentFlipExclusive = 1, .MoveFlip = 1
    };
    single.Flags.Value = Args->Flags.Value & allowed.Value;
    if (single.Flags.FlipImmediate && single.Flags.FlipOnNextVSync)
        single.Flags.FlipOnNextVSync = 0;
    if (!single.Flags.ModeChange && !single.Flags.FlipImmediate && !single.Flags.FlipOnNextVSync)
        single.Flags.FlipOnNextVSync = 1;
    if (!single.Flags.ModeChange) {
        single.ContextCount = Args->ContextCount <= ARRAYSIZE(single.Context)
            ? Args->ContextCount : ARRAYSIZE(single.Context);
        for (UINT i = 0; i < single.ContextCount; ++i)
            single.Context[i] = Args->Context[i];
    }

    const NTSTATUS status = MaliWddmSetVidPnSourceAddress(Adapter, &single);
    return status;
}
#endif

static BOOLEAN MaliWddmStopVsyncAtInterrupt(PVOID context)
{
    MALI_WDDM_SCANOUT *scanout = context;
    InterlockedExchange(&scanout->VsyncRequested, 0);
    if (!MtkDispMaskDsiFrameInterrupt(scanout->Io.Dsi))
        return FALSE;
    scanout->DsiInterruptOwned = FALSE;
    return TRUE;
}

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
/* A passive caller owns Busy. Allow the DSI ISR to run between samples.
 * STATUS_DEVICE_BUSY means Busy could not be reacquired, all other results
 * leave it owned by the caller. */
static NTSTATUS MaliWddmWaitDirectUpdate(MALI_WDDM_SCANOUT *scanout, ULONG64 start)
{
    LARGE_INTEGER interval = {.QuadPart = -10000};
    for (;;) {
        if (scanout->Present.Phase == MtkDispVideoUncertain ||
            InterlockedCompareExchange(&scanout->DsiFrameFaulted, 0, 0))
            return STATUS_DEVICE_HARDWARE_ERROR;
        if (scanout->Present.Phase == MtkDispVideoIdle &&
            scanout->Present.VisibilityPhase == MtkDispVisibilityIdle)
            return STATUS_SUCCESS;
        if (KeQueryInterruptTime() - start >= MALI_WDDM_SCANOUT_STOP_100NS)
            return STATUS_IO_TIMEOUT;
        InterlockedExchange(&scanout->Busy, 0);
        KeDelayExecutionThread(KernelMode, FALSE, &interval);
        if (!MaliWddmAcquireDirectScanout(scanout, start))
            return STATUS_DEVICE_BUSY;
    }
}

static DXGKDDI_SETVIDPNSOURCEVISIBILITY MaliWddmSetVidPnSourceVisibility;
static NTSTATUS APIENTRY MaliWddmSetVidPnSourceVisibility(
    IN_CONST_HANDLE Adapter, IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY Args)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = Adapter;
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
    if (!mode || !Args || Args->VidPnSourceId != 0) {
        return STATUS_NO_MEMORY;
    }

#ifdef MALI_WDDM_DISPLAY_POWER_CLIENT
    MTK_WDDM_DEVICE_EXTENSION *powerOwner = (MTK_WDDM_DEVICE_EXTENSION *)Adapter;
    NTSTATUS powerStatus = STATUS_NOT_SUPPORTED;
    if (!Args->Visible)
        powerStatus = MaliDisplayPowerSetVisibility(&powerOwner->DisplayPower, FALSE);
#endif
    MALI_WDDM_SCANOUT *scanout = ctx->Scanout;
    const ULONG64 start = KeQueryInterruptTime();
    if (!MaliWddmAcquireDirectScanout(scanout, start)) {
        return STATUS_NO_MEMORY;
    }

    NTSTATUS status = MaliWddmWaitDirectUpdate(scanout, start);
    if (NT_SUCCESS(status)) {
        if (InterlockedCompareExchange(&scanout->Stopping, 0, 0)) {
            status = STATUS_NO_MEMORY;
        } else {
            const MTK_DISP_VIDEO_RESULT queued =
                MtkDispQueueDirectVisibility(&scanout->Registers, &scanout->Present, Args->Visible);
            if (queued == MtkDispVideoPending)
                status = MaliWddmWaitDirectUpdate(scanout, start);
            else if (queued != MtkDispVideoAlreadyCurrent)
                status = STATUS_NO_MEMORY;
        }
    }
    if (status != STATUS_DEVICE_BUSY)
        InterlockedExchange(&scanout->Busy, 0);
    const NTSTATUS result = NT_SUCCESS(status) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
#ifdef MALI_WDDM_DISPLAY_POWER_CLIENT
    if (Args->Visible && NT_SUCCESS(result))
        powerStatus = MaliDisplayPowerSetVisibility(&powerOwner->DisplayPower, TRUE);
    MALI_WDDM_DISPLAY_EVENT("DisplayPowerVisibility",
        TraceLoggingBoolean(Args->Visible != FALSE, "Visible"),
        TraceLoggingNTStatus(powerStatus, "ProviderStatus"),
        TraceLoggingNTStatus(result, "ScanoutStatus"));
    UNREFERENCED_PARAMETER(powerStatus);
#endif
    MALI_WDDM_DISPLAY_EVENT("DisplayVisibility",
        TraceLoggingBoolean(Args->Visible != FALSE, "Visible"),
        TraceLoggingUInt32(Args->VidPnSourceId, "Source"),
        TraceLoggingNTStatus(status, "InternalStatus"),
        TraceLoggingNTStatus(result, "Status"));
    {
        MTK_WDDM_DEVICE_EXTENSION *mutCtx = (MTK_WDDM_DEVICE_EXTENSION *)Adapter;
        if (mutCtx) {
            if (NT_SUCCESS(result)) {
                if (Args->Visible)
                    InterlockedIncrement((volatile LONG *)&mutCtx->DispDiag.SetVisShow);
                else
                    InterlockedIncrement((volatile LONG *)&mutCtx->DispDiag.SetVisHide);
#ifdef MALI_WDDM_MT6789_DVFS
                MaliMt6789DvfsSetDisplayHidden(mutCtx, !Args->Visible);
#endif
            } else {
                InterlockedIncrement((volatile LONG *)&mutCtx->DispDiag.SetVisFail);
            }
            mutCtx->DispDiag.LastVisStatus = (UINT32)result;
        }
    }
    return result;
}

/* Stopping prevents new Windows work. Restore POST's address even when
 * the layer is hidden, then prove that POST is visible before releasing it. */
static NTSTATUS MaliWddmAwaitDirectPost(MALI_WDDM_SCANOUT *scanout, ULONG64 start)
{
    if (scanout->Present.VisibilityPhase != MtkDispVisibilityIdle) {
        const NTSTATUS waiting = MaliWddmWaitDirectUpdate(scanout, start);
        if (!NT_SUCCESS(waiting))
            return waiting;
    }
    if (scanout->AddressMayHaveChanged) {
        const MTK_DISP_PRIMARY *post = &scanout->Takeover.Primary;
        if (!scanout->DsiInterruptOwned ||
            !MtkDispQueueDirectPostRestore(&scanout->Registers, &scanout->Present, post))
            return STATUS_DEVICE_HARDWARE_ERROR;
        const NTSTATUS waiting = MaliWddmWaitDirectUpdate(scanout, start);
        if (!NT_SUCCESS(waiting))
            return waiting;
        if (scanout->Present.Current.DisplayAddress != post->DisplayAddress)
            return STATUS_DEVICE_HARDWARE_ERROR;
        scanout->AddressMayHaveChanged = FALSE;
    }
    if (scanout->Present.HiddenLayerMask) {
        if (!scanout->DsiInterruptOwned ||
            MtkDispQueueDirectVisibility(&scanout->Registers, &scanout->Present, TRUE) != MtkDispVideoPending)
            return STATUS_DEVICE_HARDWARE_ERROR;
        return MaliWddmWaitDirectUpdate(scanout, start);
    }
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS MaliWddmStopScanout(MTK_WDDM_DEVICE_EXTENSION *ctx)
{
    MALI_WDDM_SCANOUT *scanout = ctx->Scanout;
    if (!scanout)
        return STATUS_SUCCESS;

    const DXGKRNL_INTERFACE *dxgk = &ctx->DxgkInterface;
    InterlockedExchange(&scanout->Stopping, 1);
    const ULONG64 start = KeQueryInterruptTime();
    LARGE_INTEGER interval = {.QuadPart = -10000};
    while (InterlockedCompareExchange(&scanout->Busy, 1, 0) != 0) {
        if (KeQueryInterruptTime() - start >= MALI_WDDM_SCANOUT_STOP_100NS)
            return STATUS_IO_TIMEOUT;
        KeDelayExecutionThread(KernelMode, FALSE, &interval);
    }

    NTSTATUS status = STATUS_SUCCESS;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    status = MaliWddmAwaitDirectPost(scanout, start);
    if (status == STATUS_DEVICE_BUSY)
        return status;
#endif
    if (scanout->DsiInterruptOwned) {
        BOOLEAN stopped = FALSE;
        NTSTATUS irqStatus = dxgk->DxgkCbSynchronizeExecution ? dxgk->DxgkCbSynchronizeExecution(
            dxgk->DeviceHandle, MaliWddmStopVsyncAtInterrupt, scanout, 0, &stopped) : STATUS_NOT_SUPPORTED;
        if (NT_SUCCESS(irqStatus) && !stopped)
            irqStatus = STATUS_DEVICE_HARDWARE_ERROR;
        if (NT_SUCCESS(status))
            status = irqStatus;
    }

#ifndef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (NT_SUCCESS(status) && scanout->Takeover.Route.MayBeTranslated && !scanout->Takeover.Pause.MayBePaused) {
        MTK_DISP_VIDEO_RESULT result;
        do {
            result = MtkDispReturnToMappedPostPrimary(&scanout->Io, scanout->Larb0, scanout->M4u,
                &scanout->Arena, &scanout->Takeover, &scanout->Present, &scanout->Buffer);
            if (result != MtkDispVideoPending)
                break;
            if (KeQueryInterruptTime() - start >= MALI_WDDM_SCANOUT_STOP_100NS)
                break;
            KeDelayExecutionThread(KernelMode, FALSE, &interval);
        } while (TRUE);
        if (result == MtkDispVideoPending)
            status = STATUS_IO_TIMEOUT;
        else if (result != MtkDispVideoAlreadyCurrent && result != MtkDispVideoScanoutObserved)
            status = STATUS_DEVICE_HARDWARE_ERROR;
    }

    if (NT_SUCCESS(status) && scanout->Takeover.Primary.MappedBytes &&
        MtkDispRestorePostScanout(&scanout->Registers, &scanout->Arena.Lease,
                                  &scanout->Takeover, &scanout->Present) != MtkDispPostRestored)
        status = STATUS_DEVICE_HARDWARE_ERROR;

    if (NT_SUCCESS(status))
        status = MtkDispGceReleaseBuffer(&scanout->Buffer);
    if (NT_SUCCESS(status))
        status = MtkDispM4uReleaseArena(&scanout->Arena);
#endif
    if (NT_SUCCESS(status))
        status = MtkDispUnmapVideoRegisters(dxgk, &scanout->Registers);
    if (NT_SUCCESS(status)) {
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        MaliWddmReleaseScanoutScale(ctx);
#endif
        ctx->DisplayMode = NULL;
        ctx->Scanout = NULL;
        ctx->DsiInterruptAssigned = FALSE;
        RtlZeroMemory(&ctx->PrimaryMode, sizeof(ctx->PrimaryMode));
        RtlZeroMemory(&ctx->CommittedDisplay, sizeof(ctx->CommittedDisplay));
    }
    InterlockedExchange(&scanout->Busy, 0);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    MaliStartupMark(MaliDirectDisplayReleased, 0, status);
#endif
    return status;
}

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
static NTSTATUS MaliWddmClearPostFrame(const DXGK_DISPLAY_INFORMATION *post,
                                      const MTK_DISP_PRIMARY *primary)
{
    const UINT64 bytes = (UINT64)post->Pitch * post->Height;
    const UINT64 address = primary->DisplayAddress;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!post->Width || (UINT64)post->Width * sizeof(UINT32) > post->Pitch ||
        !bytes || bytes != primary->MappedBytes || (bytes & (PAGE_SIZE - 1u)) ||
        (address & (PAGE_SIZE - 1u)) || address > MAXULONG ||
        bytes - 1u > MAXULONG - address)
        return STATUS_INVALID_PARAMETER;

    /* Only map the linear framebuffer acquired from Dxgkrnl and matched
     * to the hardware POST primary. It remains owned until stop returns. */
    PVOID frame = MmMapIoSpaceEx(post->PhysicAddress, (SIZE_T)bytes,
                                 PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!frame)
        frame = MmMapIoSpaceEx(post->PhysicAddress, (SIZE_T)bytes,
                              PAGE_READWRITE | PAGE_NOCACHE);
    if (!frame)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(frame, (SIZE_T)bytes);
    KeMemoryBarrier();
    MmUnmapIoSpace(frame, (SIZE_T)bytes);
    return STATUS_SUCCESS;
}
#endif

static DXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP MaliWddmReleasePostDisplay;
static NTSTATUS APIENTRY MaliWddmReleasePostDisplay(
    PVOID deviceContext, D3DDDI_VIDEO_PRESENT_TARGET_ID target, PDXGK_DISPLAY_INFORMATION displayInfo)
{
    const MTK_WDDM_DEVICE_EXTENSION *ctx = deviceContext;
    if (!displayInfo) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!ctx || !ctx->Scanout || !ctx->DisplayMode || ctx->DisplayMode->TargetId != target) {
        return STATUS_NOT_SUPPORTED;
    }

    DXGK_DISPLAY_INFORMATION post = ctx->Scanout->PostDisplay;
    const MTK_DISP_PRIMARY *primary = &ctx->Scanout->Takeover.Primary;
    if (!primary->MappedBytes || post.PhysicAddress.QuadPart <= 0 ||
        (UINT64)post.PhysicAddress.QuadPart != primary->DisplayAddress ||
        post.Pitch != primary->Pitch || post.Width != primary->Width || post.Height != primary->Height ||
        (post.ColorFormat != D3DDDIFMT_A8R8G8B8 && post.ColorFormat != D3DDDIFMT_X8R8G8B8)) {
        return STATUS_DEVICE_NOT_READY;
    }
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    /* A stopped adapter returns the same framebuffer to BasicDisplay.
     * Clear it before stop can make the inherited primary visible. If the
     * clear fails, still release the valid fallback for the next owner. */
    const NTSTATUS clearStatus = MaliWddmClearPostFrame(&post, primary);
    MALI_WDDM_DISPLAY_EVENT("DisplayPostClear", TraceLoggingNTStatus(clearStatus, "Status"));
    UNREFERENCED_PARAMETER(clearStatus);
#endif
    const NTSTATUS status = MtkWddmDxgkStopDevice(deviceContext);
    if (NT_SUCCESS(status)) {
        post.TargetId = target;
        *displayInfo = post;
    }
    return status;
}
#endif

static DXGKDDI_DISPATCH_IO_REQUEST MaliWddmDispatchIoRequest;

static NTSTATUS
MaliWddmDispatchIoRequest(IN_CONST_PVOID deviceContext, IN_ULONG sourceId,
                         IN_PVIDEO_REQUEST_PACKET request)
{
    UNREFERENCED_PARAMETER(deviceContext);
    UNREFERENCED_PARAMETER(sourceId);
    UNREFERENCED_PARAMETER(request);
    return STATUS_NOT_SUPPORTED;
}

static UINT32
MaliReadPhysU32(UINT64 physicalAddress)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || (physicalAddress & 3u))
        return 0xDEAD0001u;
    PHYSICAL_ADDRESS pagePa = {.QuadPart = (LONGLONG)(physicalAddress & ~(UINT64)(PAGE_SIZE - 1u))};
    const ULONG pageOff = (ULONG)(physicalAddress & (PAGE_SIZE - 1u));
    PUCHAR base = MmMapIoSpaceEx(pagePa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!base)
        return 0xDEAD0002u;
    const UINT32 value = READ_REGISTER_ULONG((PULONG)(base + pageOff));
    MmUnmapIoSpace(base, PAGE_SIZE);
    return value;
}

C_ASSERT(sizeof(MALI_WDDM_DISP_DIAG_INFO) == 272);

#if defined(MALI_WDDM_COLD_DISPLAY_PROBE) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
#include "mali_mt6789_clock.h"

static NTSTATUS MaliWddmSnapshotClockDiag(MALI_WDDM_CLOCK_DIAG_INFO *clock)
{
    if (clock->Magic != MALI_WDDM_CLOCK_DIAG_MAGIC || clock->Version != MALI_WDDM_CLOCK_DIAG_VERSION ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_NOT_SUPPORTED;

    const UINT32 cfg4 = MaliReadPhysU32(0x10000050ull);
    /* MT6789 vendor clk-mt6789.c APMIXEDSYS MAINPLL and MFGPLL registers. */
    const UINT32 mainControl = MaliReadPhysU32(0x1000C340ull);
    const UINT32 mainDivider = MaliReadPhysU32(0x1000C344ull);
    const UINT32 gpuControl = MaliReadPhysU32(0x1000C268ull);
    const UINT32 gpuDivider = MaliReadPhysU32(0x1000C26Cull);
    const UINT32 power = MaliReadPhysU32(0x1000616Cull);
    const UINT32 power2 = MaliReadPhysU32(0x10006170ull);
    const UINT32 control = (1u << 2) | (1u << 3);
    const BOOLEAN powered = (power & control) == control && (power2 & control) == control &&
                            power != MAXULONG && power2 != MAXULONG;
    const UINT32 gate = powered ? MaliReadPhysU32(0x13FBF000ull) : MAXULONG;
    const BOOLEAN stable = cfg4 == MaliReadPhysU32(0x10000050ull);
    clock->TopClockCfg4 = cfg4;
    clock->MainPllHz = MaliMt6789PllHz(mainControl, mainDivider);
    clock->MfgPllHz = MaliMt6789PllHz(gpuControl, gpuDivider);
    clock->SelectedParentHz = stable ? MaliMt6789GpuClockHz(cfg4, clock->MainPllHz, clock->MfgPllHz) : 0;
    clock->GpuGateReg = gate;
    clock->StableMux = stable;
    clock->GpuPowered = powered;
    return STATUS_SUCCESS;
}
#endif

static VOID
MaliWddmSnapshotDisplayDiag(const MTK_WDDM_DEVICE_EXTENSION *ctx, MALI_WDDM_DISP_DIAG_INFO *out)
{
    *out = ctx->DispDiag;
    out->Magic = MALI_WDDM_DISP_DIAG_MAGIC;
    out->Version = MALI_WDDM_DISP_DIAG_VERSION;
    out->LastDdiSeq = 0;
#ifdef MALI_WDDM_DISPLAY_CONTROL
    out->CommittedHasPath = ctx->CommittedDisplay.HasPath ? 1u : 0u;
    if (ctx->Scanout && !InterlockedCompareExchange(&ctx->Scanout->Stopping, 0, 0)) {
        const MALI_WDDM_SCANOUT *s = ctx->Scanout;
        out->PresentPhase = (UINT32)s->Present.Phase;
        out->VisibilityPhase = (UINT32)s->Present.VisibilityPhase;
        out->HiddenLayerMask = s->Present.HiddenLayerMask;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        out->DsiFrameFaulted = (UINT32)InterlockedCompareExchange((volatile LONG *)&s->DsiFrameFaulted, 0, 0);
#endif
        out->VsyncRequested = (UINT32)InterlockedCompareExchange((volatile LONG *)&s->VsyncRequested, 0, 0);
        out->CurrentPrimaryAddr = s->Present.Current.DisplayAddress;
        out->PendingPrimaryAddr = s->Present.Pending.DisplayAddress;
        out->PostPrimaryAddr = s->Takeover.Primary.DisplayAddress;

        const MTK_DISP_MMIO *mm = &s->Registers.Region[MTK_DISP_REGION_SYS_CONFIG];
        const MTK_DISP_MMIO *ovl = &s->Registers.Region[MTK_DISP_REGION_OVL0];
        const MTK_DISP_MMIO *dsi = &s->Registers.Region[MTK_DISP_REGION_DSI0];
        if (mm->Read) {
            const UINT32 gates = mm->Read(mm->Context, 0x100u);
            out->Mm0ClockGates = gates;
            /* MM0_OVL_LARB_GATES = bits 1,2,11,17,22,24 = 0x01420806 */
            if (ovl->Read && !(gates & 0x01420806u)) {
                out->OvlEnable = ovl->Read(ovl->Context, 0x00Cu);
                out->OvlSrcCon = ovl->Read(ovl->Context, 0x02Cu);
                out->OvlIrqStatus = ovl->Read(ovl->Context, 0x008u);
                out->OvlFlowStatus = ovl->Read(ovl->Context, 0x240u);
                for (UINT i = 0; i < 4u; ++i)
                    out->OvlLayerAddr[i] = ovl->Read(ovl->Context, 0xF40u + i * 0x20u);
            }
            /* MM0_DSI_REG_GATES = bits 1,19 = 0x00080002 */
            if (dsi->Read && !(gates & 0x00080002u)) {
                out->DsiIrqEnable = dsi->Read(dsi->Context, 0x008u);
                out->DsiIrqStatus = dsi->Read(dsi->Context, 0x00Cu);
                out->DsiMode = dsi->Read(dsi->Context, 0x014u);
            }
        }
    }
#endif
#ifdef MALI_WDDM_DIRECT_MEMORY
    out->DirectSegmentAddr = (UINT64)ctx->DirectSegmentAddress.QuadPart;
    if (ctx->DirectSegmentCpu && ctx->PrimaryMode.Pitch && ctx->PrimaryMode.Height) {
        const SIZE_T frameBytes = (SIZE_T)ctx->PrimaryMode.Pitch * ctx->PrimaryMode.Height;
        const volatile UINT32 *px = NULL;
        SIZE_T totalPixels = frameBytes / sizeof(UINT32);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (ctx->Scanout && ctx->Scanout->Scale.Ready) {
            for (UINT s = 0; s < 2u; ++s) {
                if (out->CurrentPrimaryAddr == ctx->Scanout->Scale.ShadowPrimary[s].DisplayAddress &&
                    ctx->Scanout->Scale.ShadowCpu[s]) {
                    px = (const volatile UINT32 *)ctx->Scanout->Scale.ShadowCpu[s];
                    break;
                }
            }
        }
#endif
        if (!px) {
            SIZE_T fbOff = 0u;
            if (out->CurrentPrimaryAddr >= out->DirectSegmentAddr &&
                out->CurrentPrimaryAddr - out->DirectSegmentAddr + frameBytes <= MALI_WDDM_DIRECT_SEGMENT_BYTES) {
                fbOff = (SIZE_T)(out->CurrentPrimaryAddr - out->DirectSegmentAddr);
            }
            if (frameBytes >= 32u && fbOff + frameBytes <= MALI_WDDM_DIRECT_SEGMENT_BYTES)
                px = (const volatile UINT32 *)((const UCHAR *)ctx->DirectSegmentCpu + fbOff);
        }
        if (px && frameBytes >= 32u) {
            const UINT samples = 8u;
            UINT nonZero = 0u;
            out->DirectTotalSamples = samples;
            for (UINT i = 0; i < samples; ++i) {
                const SIZE_T idx = ((SIZE_T)(i + 1u) * totalPixels) / (samples + 1u);
                const UINT32 val = px[idx];
                if (val & 0x00FFFFFFu)
                    ++nonZero;
                if (i < 4u)
                    out->DirectSamples[i] = val;
            }
            out->DirectNonZeroSamples = nonZero;
        }
    }
#endif
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        out->SpmPwrStatus = MaliReadPhysU32(0x1000616Cull);
        out->SpmPwrStatus2nd = MaliReadPhysU32(0x10006170ull);
        out->TopClkCfg4 = MaliReadPhysU32(0x10000050ull);
        out->MfgPllCon0 = MaliReadPhysU32(0x1000C268ull);
        out->MfgPllCon1 = MaliReadPhysU32(0x1000C26Cull);
        out->MfgPllCon3 = MaliReadPhysU32(0x1000C274ull);
        out->MfgTopCgCon = ((out->SpmPwrStatus & 0xCu) == 0xCu && (out->SpmPwrStatus2nd & 0xCu) == 0xCu)
            ? MaliReadPhysU32(0x13FBF000ull) : 0xDEAD0003u;
        out->InfraBcrmWayEn = MaliReadPhysU32(0x1021504Cull);
        out->InfraProtSta1 = MaliReadPhysU32(0x10001228ull);
        out->InfraProtSta1_1 = MaliReadPhysU32(0x10001258ull);
        out->InfraProtSta1_2 = MaliReadPhysU32(0x10001724ull);
    }
}

static VOID
MaliWddmSnapshot(const MTK_WDDM_DEVICE_EXTENSION *ctx, MALI_WDDM_DIAG_INFO *info)
{
    info->Magic = MALI_WDDM_DIAG_MAGIC;
    info->Version = MALI_WDDM_DIAG_VERSION;
    info->GpuId = ctx->GpuId;
    info->ShaderPresent = ctx->ShaderPresent;
    info->NodeCount = ctx->EngineCount;
    info->EngineState = ctx->Engine.State;
    info->CompletedFence[0] = ctx->Engine.CompletedFence[0];
    info->CompletedFence[1] = ctx->Engine.CompletedFence[1];
}

static DXGKDDI_ESCAPE MaliWddmEscape;
static NTSTATUS APIENTRY
MaliWddmEscape(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_ESCAPE args)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = adapter;
    MALI_WDDM_DIAG_INFO *info;
    NTSTATUS status = STATUS_NOT_SUPPORTED;

    if (!ctx || !args || !args->pPrivateDriverData || args->Flags.Value) {
        return STATUS_NOT_SUPPORTED;
    }
    {
        const NTSTATUS ctrlStatus = MaliControlHandleEscape(
            &ctx->Control, args->pPrivateDriverData, args->PrivateDriverDataSize);
        if (ctrlStatus != STATUS_NOT_SUPPORTED)
            return ctrlStatus;
    }
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    {
        const NTSTATUS capStatus = MaliCaptureHandleEscape(
            &ctx->Capture, args->pPrivateDriverData, args->PrivateDriverDataSize);
        if (capStatus != STATUS_NOT_SUPPORTED) {
            if (NT_SUCCESS(capStatus) &&
                args->PrivateDriverDataSize == sizeof(MALI_CAPTURE_START_ESCAPE) &&
                *(const UINT32 *)args->pPrivateDriverData == MALI_CAPTURE_MAGIC_START &&
                ctx->Scanout && ctx->Scanout->Present.Current.DisplayAddress != 0) {
                const MTK_DISP_PRIMARY cur = ctx->Scanout->Present.Current;
                const BOOLEAN rgbSwap = ctx->CommittedDisplay.Rendering.PixelFormat == D3DDDIFMT_A8B8G8R8;
                if (MaliCaptureNotifyFrameEx(&ctx->Capture, cur.DisplayAddress,
                                             cur.Width, cur.Height, cur.Pitch,
                                             cur.MappedBytes, rgbSwap,
                                             MaliCaptureRotFromVidPn(ctx->CommittedDisplay.Rotation))) {
                    KeSetEvent(&ctx->Engine.WakeWorker, IO_NO_INCREMENT, FALSE);
                }
            }
            return capStatus;
        }
    }
#endif
#if defined(MALI_WDDM_COLD_DISPLAY_PROBE) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
    if (args->PrivateDriverDataSize == sizeof(MALI_WDDM_CLOCK_DIAG_INFO))
        return MaliWddmSnapshotClockDiag(args->pPrivateDriverData);
#endif
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
    if (args->PrivateDriverDataSize == sizeof(MALI_WDDM_LOAD_DIAG_INFO)) {
        MALI_WDDM_LOAD_DIAG_INFO *load = args->pPrivateDriverData;
        if (load->Magic == MALI_WDDM_LOAD_DIAG_MAGIC && load->Version == MALI_WDDM_LOAD_DIAG_VERSION)
            return MaliWddmSnapshotLoad(ctx, load);
    }
#endif
#ifdef MALI_WDDM_MT6789_DVFS
    if (args->PrivateDriverDataSize == sizeof(MALI_WDDM_DVFS_DIAG_INFO)) {
        MALI_WDDM_DVFS_DIAG_INFO *clock = args->pPrivateDriverData;
        if (clock->Magic == MALI_WDDM_DVFS_DIAG_MAGIC && clock->Version == MALI_WDDM_DVFS_DIAG_VERSION)
            return MaliMt6789DvfsQuery(ctx, clock);
    }
#endif
    if (args->PrivateDriverDataSize == sizeof(MALI_WDDM_DISP_DIAG_INFO)) {
        MALI_WDDM_DISP_DIAG_INFO *dd = args->pPrivateDriverData;
        if (dd->Magic == MALI_WDDM_DISP_DIAG_MAGIC &&
            dd->Version == MALI_WDDM_DISP_DIAG_VERSION) {
            MaliWddmSnapshotDisplayDiag(ctx, dd);
            status = STATUS_SUCCESS;
        }
        return status;
    }
    if (args->PrivateDriverDataSize == sizeof(MALI_WDDM_JOB_DIAG_INFO)) {
        MALI_WDDM_JOB_DIAG_INFO *jd = args->pPrivateDriverData;
        if (jd->Magic == MALI_WDDM_JOB_DIAG_MAGIC &&
            jd->Version == MALI_WDDM_JOB_DIAG_VERSION) {
            *jd = ctx->Engine.JobDiag;
            jd->Magic = MALI_WDDM_JOB_DIAG_MAGIC;
            jd->Version = MALI_WDDM_JOB_DIAG_VERSION;
            status = STATUS_SUCCESS;
        }
        return status;
    }
    if (args->PrivateDriverDataSize == sizeof(MALI_WDDM_RENDER_DIAG_INFO)) {
        MALI_WDDM_RENDER_DIAG_INFO *render = args->pPrivateDriverData;
        if (render->Magic == MALI_WDDM_RENDER_DIAG_MAGIC &&
            render->Version == MALI_WDDM_RENDER_DIAG_VERSION) {
            render->CompositorCreations = InterlockedCompareExchange64(&ctx->Engine.CompositorCreations, 0, 0);
            render->CompositorGraphicsCompleted =
                InterlockedCompareExchange64(&ctx->Engine.CompositorGraphicsCompleted, 0, 0);
            status = STATUS_SUCCESS;
        }
        return status;
    }
    if (args->PrivateDriverDataSize == sizeof(MALI_WDDM_RENDER_PAIR_CAP)) {
        MALI_WDDM_RENDER_PAIR_CAP *cap = args->pPrivateDriverData;
        if (cap->Magic == MALI_WDDM_RENDER_PAIR_CAP_MAGIC &&
            cap->Version == MALI_WDDM_RENDER_PAIR_CAP_VERSION) {
            cap->Flags = MALI_WDDM_RENDER_PAIR_CAP_ISR_CHAIN | MALI_WDDM_RENDER_PAIR_CAP_BATCH;
            cap->Reserved = 0u;
            status = STATUS_SUCCESS;
        }
        return status;
    }
    if (args->PrivateDriverDataSize == sizeof(MALI_WDDM_GPU_FEATURES)) {
        MALI_WDDM_GPU_FEATURES *features = args->pPrivateDriverData;

        if (features->Magic == MALI_WDDM_FEATURES_MAGIC &&
            features->Version == MALI_WDDM_FEATURES_VERSION &&
            ctx->GpuFeatures.Version == MALI_WDDM_FEATURES_VERSION) {
            *features = ctx->GpuFeatures;
            status = STATUS_SUCCESS;
        }
        return status;
    }
    if (args->PrivateDriverDataSize != sizeof(*info)) {
        return STATUS_NOT_SUPPORTED;
    }

    info = args->pPrivateDriverData;
    if (info->Magic == MALI_WDDM_DIAG_MAGIC && info->Version == MALI_WDDM_DIAG_VERSION) {
        MaliWddmSnapshot(ctx, info);
        status = STATUS_SUCCESS;
    }
    return status;
}

static DXGKDDI_COLLECTDBGINFO MaliWddmCollectDebugInfo;
static NTSTATUS APIENTRY
MaliWddmCollectDebugInfo(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_COLLECTDBGINFO args)
{
    MALI_WDDM_DIAG_INFO *info;

    if (!adapter || !args || !args->pBuffer || args->BufferSize < sizeof(MALI_WDDM_DIAG_INFO))
        return STATUS_BUFFER_TOO_SMALL;
    info = args->pBuffer;
    MaliWddmSnapshot(adapter, info);
    if ((args->Reason == VIDEO_TDR_TIMEOUT_DETECTED || args->Reason == VIDEO_ENGINE_TIMEOUT_DETECTED) &&
        KeGetCurrentIrql() == PASSIVE_LEVEL &&
        args->BufferSize >= sizeof(*info) + sizeof(MALI_WDDM_TDR_INFO)) {
        MALI_WDDM_TDR_INFO timeout;

        /* The interrupt-synchronized callback writes only to resident stack. */
        MaliWddmCaptureTimeout(adapter, &timeout);
        RtlCopyMemory(info + 1, &timeout, sizeof(timeout));
    }
    return STATUS_SUCCESS;
}

#ifdef MALI_WDDM_DISPLAY_CONTROL
typedef struct _MALI_VSYNC_CONTROL {
    const MTK_WDDM_DEVICE_EXTENSION *Adapter;
    BOOLEAN Enable;
} MALI_VSYNC_CONTROL;

static BOOLEAN MaliWddmControlVsyncAtInterrupt(PVOID context)
{
    const MALI_VSYNC_CONTROL *control = context;
    MALI_WDDM_SCANOUT *scanout = control->Adapter->Scanout;
    if (!scanout || InterlockedCompareExchange(&scanout->Stopping, 0, 0) || !scanout->DsiInterruptOwned)
        return FALSE;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (InterlockedCompareExchange(&scanout->DsiFrameFaulted, 0, 0))
        return FALSE;
#endif

    InterlockedExchange(&scanout->VsyncRequested, control->Enable != FALSE);
    return TRUE;
}
#endif

static DXGKDDI_CONTROLINTERRUPT MaliWddmControlInterrupt;
static NTSTATUS APIENTRY
MaliWddmControlInterrupt(IN_CONST_PVOID deviceContext, DXGK_INTERRUPT_TYPE interruptType,
                         IN_BOOLEAN enable)
{
#ifdef MALI_WDDM_DISPLAY_CONTROL
    const MTK_WDDM_DEVICE_EXTENSION *ctx = deviceContext;
    if (interruptType != DXGK_INTERRUPT_CRTC_VSYNC || !MaliWddmFixedVidPn(ctx)) {
        return STATUS_NOT_IMPLEMENTED;
    }

    /* Keep the frame IRQ for flip retirement. Serialize the reporting gate
     * with the ISR so an in-flight frame cannot reopen the disabled queue. */
    MALI_VSYNC_CONTROL control = {ctx, enable};
    const DXGKRNL_INTERFACE *dxgk = &ctx->DxgkInterface;
    if (!dxgk->DxgkCbSynchronizeExecution) {
        return STATUS_NOT_IMPLEMENTED;
    }
    BOOLEAN applied = FALSE;
    const NTSTATUS status = dxgk->DxgkCbSynchronizeExecution(
        dxgk->DeviceHandle, MaliWddmControlVsyncAtInterrupt, &control, 0, &applied);
    const NTSTATUS result = NT_SUCCESS(status) && applied ? STATUS_SUCCESS : STATUS_NOT_IMPLEMENTED;
    return result;
#else
    UNREFERENCED_PARAMETER(deviceContext);
    UNREFERENCED_PARAMETER(interruptType);
    UNREFERENCED_PARAMETER(enable);

    /* The Mali PDO has no display interrupt. It owns job IRQs in Engine.c. */
    return STATUS_NOT_IMPLEMENTED;
#endif
}

/* ------------------------------------------------------------------ */
/* DriverEntry                                                          */
/* ------------------------------------------------------------------ */
#ifdef MALI_WDDM_STARTUP_TRACE
static DXGKDDI_GETNODEMETADATA MaliWddmTraceNodeMetadata;

static NTSTATUS APIENTRY
MaliWddmTraceNodeMetadata(IN_CONST_HANDLE hAdapter, UINT nodeAndAdapter,
                         OUT_PDXGKARG_GETNODEMETADATA metadata)
{
    NTSTATUS status;

    MaliStartupMark(MaliStartNodeMetadata, nodeAndAdapter, STATUS_PENDING);
    status = MtkWddmDxgkGetNodeMetadata(hAdapter, nodeAndAdapter, metadata);
    MaliStartupMark(MaliDoneNodeMetadata, nodeAndAdapter, status);
    return status;
}

static DXGKDDI_SUBMITCOMMANDVIRTUAL MaliWddmTracePagingSubmitVirtual;

static NTSTATUS APIENTRY
MaliWddmTracePagingSubmitVirtual(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL args)
{
    const BOOLEAN paging = args && args->Flags.Paging;
    if (paging)
        MaliStartupMark(MaliStartPagingSubmitVirtual, args->Flags.Value, STATUS_PENDING);
    const NTSTATUS status = MaliWddmSubmitCommandVirtual(hAdapter, args);
    if (paging)
        MaliStartupMark(MaliDonePagingSubmitVirtual, args->DmaBufferSize, status);
    return status;
}
#endif

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
static DXGKDDI_CREATEPROCESS MaliWddmDiagCreateProcess;
static NTSTATUS APIENTRY MaliWddmDiagCreateProcess(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_CREATEPROCESS args)
{
    const NTSTATUS st = MaliWddmCreateProcess(adapter, args);
    return st;
}

static DXGKDDI_DESTROYPROCESS MaliWddmDiagDestroyProcess;
static NTSTATUS APIENTRY MaliWddmDiagDestroyProcess(IN_CONST_HANDLE adapter, IN_CONST_HANDLE processHandle)
{
    const NTSTATUS st = MaliWddmDestroyProcess(adapter, processHandle);
    return st;
}

static DXGKDDI_CREATECONTEXT MaliWddmDiagCreateContext;
static NTSTATUS APIENTRY MaliWddmDiagCreateContext(IN_CONST_HANDLE hDevice, INOUT_PDXGKARG_CREATECONTEXT args)
{
    return MtkWddmDxgkCreateContext(hDevice, args);
}

static DXGKDDI_DESTROYCONTEXT MaliWddmDiagDestroyContext;
static NTSTATUS APIENTRY MaliWddmDiagDestroyContext(IN_CONST_HANDLE hContext)
{
    const NTSTATUS st = MtkWddmDxgkDestroyContext(hContext);
    return st;
}

static DXGKDDI_DESCRIBEALLOCATION MaliWddmDiagDescribeAllocation;
static NTSTATUS APIENTRY MaliWddmDiagDescribeAllocation(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_DESCRIBEALLOCATION args)
{
    const NTSTATUS st = MaliWddmDescribeAllocation(adapter, args);
    return st;
}

static DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA MaliWddmDiagGetStandardAllocationData;
static NTSTATUS APIENTRY MaliWddmDiagGetStandardAllocationData(
    IN_CONST_HANDLE adapter, INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA args)
{
    const NTSTATUS st = MaliWddmGetStandardAllocationData(adapter, args);
    return st;
}

static DXGKDDI_PRESENT MaliWddmDiagPresent;
static NTSTATUS APIENTRY MaliWddmDiagPresent(IN_CONST_HANDLE hContext, INOUT_PDXGKARG_PRESENT args)
{
    const NTSTATUS st = MaliWddmPresent(hContext, args);
    if (g_pDeviceContext) {
        if (NT_SUCCESS(st))
            InterlockedIncrement((volatile LONG *)&g_pDeviceContext->DispDiag.PresentOk);
        else
            InterlockedIncrement((volatile LONG *)&g_pDeviceContext->DispDiag.PresentFail);
        g_pDeviceContext->DispDiag.LastPresentStatus = (UINT32)st;
        if (args) {
            g_pDeviceContext->DispDiag.LastPresentFlags = args->Flags.Value;
            g_pDeviceContext->DispDiag.LastPresentHasDma = args->pDmaBuffer != NULL ? 1u : 0u;
            if (args->Flags.Blt) {
                const ULONG info = args->Flags.Value |
                    ((USHORT)g_pDeviceContext->CommittedDisplay.Rotation << 16);
                MaliStartupMark(MaliPanelPresentCopy, info, st);
                const ULONG source = (ULONG)args->SrcRect.right - (ULONG)args->SrcRect.left;
                const ULONG sourceHeight = (ULONG)args->SrcRect.bottom - (ULONG)args->SrcRect.top;
                const ULONG destination = (ULONG)args->DstRect.right - (ULONG)args->DstRect.left;
                const ULONG destinationHeight = (ULONG)args->DstRect.bottom - (ULONG)args->DstRect.top;
                MaliStartupMark(MaliPanelPresentCopySource, (source << 16) | (sourceHeight & 0xffffu), st);
                MaliStartupMark(MaliPanelPresentCopyDestination,
                                (destination << 16) | (destinationHeight & 0xffffu), st);
            }
        }
    }
    return st;
}

static DXGKDDI_GETROOTPAGETABLESIZE MaliWddmDiagGetRootPageTableSize;
static SIZE_T APIENTRY MaliWddmDiagGetRootPageTableSize(
    IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_GETROOTPAGETABLESIZE args)
{
    const SIZE_T sz = MaliWddmGetRootPageTableSize(hAdapter, args);
    return sz;
}

static DXGKDDI_SETROOTPAGETABLE MaliWddmDiagSetRootPageTable;
static VOID APIENTRY MaliWddmDiagSetRootPageTable(
    IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETROOTPAGETABLE args)
{
    MaliWddmSetRootPageTable(hAdapter, args);
}

static DXGKDDI_CALIBRATEGPUCLOCK MaliWddmDiagCalibrateGpuClock;
static NTSTATUS APIENTRY MaliWddmDiagCalibrateGpuClock(
    IN_CONST_HANDLE hAdapter, UINT32 node, UINT32 engineOrdinal, OUT_PDXGKARG_CALIBRATEGPUCLOCK calibration)
{
    const NTSTATUS st = MaliWddmCalibrateGpuClock(hAdapter, node, engineOrdinal, calibration);
    return st;
}

static DXGKDDI_PREEMPTCOMMAND MaliWddmDiagPreemptCommand;
static NTSTATUS APIENTRY MaliWddmDiagPreemptCommand(
    IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_PREEMPTCOMMAND args)
{
    const NTSTATUS st = MaliWddmPreemptCommand(hAdapter, args);
    return st;
}
#endif

static DXGKDDI_PATCH MaliWddmPatch;
static NTSTATUS APIENTRY MaliWddmPatch(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_PATCH pPatch)
{
    const NTSTATUS st = (hAdapter && pPatch) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    return st;
}

static DXGKDDI_CANCELCOMMAND MaliWddmCancelCommand;
static NTSTATUS APIENTRY MaliWddmCancelCommand(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_CANCELCOMMAND pCancelCommand)
{
    const NTSTATUS st = (hAdapter && pCancelCommand) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    return st;
}

static DXGKDDI_SETPALETTE MaliWddmSetPalette;
static NTSTATUS APIENTRY MaliWddmSetPalette(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_SETPALETTE pSetPalette)
{
    const NTSTATUS st = (hAdapter && pSetPalette) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    return st;
}

static DXGKDDI_RENDERGDI MaliWddmRenderGdi;
static NTSTATUS APIENTRY MaliWddmRenderGdi(
    IN_CONST_HANDLE hContext,
    INOUT_PDXGKARG_RENDERGDI pRenderGdi)
{
    UNREFERENCED_PARAMETER(hContext);
    UNREFERENCED_PARAMETER(pRenderGdi);
    return STATUS_NOT_SUPPORTED;
}

static DXGKDDI_QUERYENGINESTATUS MaliWddmQueryEngineStatus;
static NTSTATUS APIENTRY MaliWddmQueryEngineStatus(
    IN_CONST_HANDLE hAdapter,
    INOUT_PDXGKARG_QUERYENGINESTATUS pQueryEngineStatus)
{
    if (!hAdapter || !pQueryEngineStatus) {
        return STATUS_INVALID_PARAMETER;
    }
    pQueryEngineStatus->EngineStatus.Value = 0;
    pQueryEngineStatus->EngineStatus.Responsive = 1;
    return STATUS_SUCCESS;
}

static DXGKDDI_RESETENGINE MaliWddmResetEngine;
static NTSTATUS APIENTRY MaliWddmResetEngine(
    IN_CONST_HANDLE hAdapter,
    INOUT_PDXGKARG_RESETENGINE pResetEngine)
{
    if (!hAdapter || !pResetEngine) {
        return STATUS_INVALID_PARAMETER;
    }
    const MTK_WDDM_DEVICE_EXTENSION *adapter = hAdapter;
    pResetEngine->LastAbortedFenceId =
        (adapter->Engine.State == MaliEngineRunning &&
         adapter->Engine.ActiveNode == pResetEngine->NodeOrdinal)
            ? adapter->Engine.ActiveFence
            : 0u;
    NTSTATUS st = MaliWddmResetFromTimeout(hAdapter);
    if (NT_SUCCESS(st))
        st = MaliWddmRestartFromTimeout(hAdapter);
    return st;
}

static DXGKDDI_QUERYDEPENDENTENGINEGROUP MaliWddmQueryDependentEngineGroup;
static NTSTATUS APIENTRY MaliWddmQueryDependentEngineGroup(
    IN_CONST_HANDLE hAdapter,
    INOUT_DXGKARG_QUERYDEPENDENTENGINEGROUP pQueryDependentEngineGroup)
{
    if (!hAdapter || !pQueryDependentEngineGroup) {
        return STATUS_INVALID_PARAMETER;
    }
    const MTK_WDDM_DEVICE_EXTENSION *adapter = hAdapter;
    const UINT count = (adapter->EngineCount > 0u && adapter->EngineCount < 32u) ? adapter->EngineCount : 1u;
    pQueryDependentEngineGroup->DependentNodeOrdinalMask = (1u << count) - 1u;
    return STATUS_SUCCESS;
}

static DXGKDDI_RESETFROMTIMEOUT MaliWddmDiagResetFromTimeout;
static NTSTATUS APIENTRY MaliWddmDiagResetFromTimeout(IN_CONST_HANDLE hAdapter)
{
    const NTSTATUS st = MaliWddmResetFromTimeout(hAdapter);
    return st;
}

static DXGKDDI_RESTARTFROMTIMEOUT MaliWddmDiagRestartFromTimeout;
static NTSTATUS APIENTRY MaliWddmDiagRestartFromTimeout(IN_CONST_HANDLE hAdapter)
{
    const NTSTATUS st = MaliWddmRestartFromTimeout(hAdapter);
    return st;
}

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_5)
static DXGKDDI_VALIDATESUBMITCOMMAND MaliWddmValidateSubmitCommand;
static NTSTATUS APIENTRY MaliWddmValidateSubmitCommand(
    IN_CONST_HANDLE hContext,
    INOUT_PDXGKARG_VALIDATESUBMITCOMMAND pArgs)
{
    const NTSTATUS st = (hContext && pArgs) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    return st;
}
#endif

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    DRIVER_INITIALIZATION_DATA initData;
    NTSTATUS status;

#ifdef MALI_WDDM_STARTUP_TRACE
    MaliEnableStartupTrace();
    MaliStartupMark(MaliStartDriverEntry, DXGKDDI_INTERFACE_VERSION, STATUS_SUCCESS);
#endif
    g_DriverObject = DriverObject;
    g_RegistryPath = RegistryPath;
    RtlZeroMemory(&g_DeviceContext, sizeof(g_DeviceContext));
    g_pDeviceContext = &g_DeviceContext;

    RtlZeroMemory(&initData, sizeof(initData));
    initData.Version = DXGKDDI_INTERFACE_VERSION;

    /* Mandatory adapter lifecycle DDIs. */
    initData.DxgkDdiAddDevice = MtkWddmDxgkAddDevice;
    initData.DxgkDdiStartDevice = MtkWddmDxgkStartDevice;
    initData.DxgkDdiStopDevice = MtkWddmDxgkStopDevice;
    initData.DxgkDdiRemoveDevice = MtkWddmDxgkRemoveDevice;
    initData.DxgkDdiDispatchIoRequest = MaliWddmDispatchIoRequest;
    initData.DxgkDdiInterruptRoutine = MaliWddmInterruptRoutine;
    initData.DxgkDdiDpcRoutine = MaliWddmDpcRoutine;
    initData.DxgkDdiResetFromTimeout = MaliWddmDiagResetFromTimeout;
    initData.DxgkDdiRestartFromTimeout = MaliWddmDiagRestartFromTimeout;
    initData.DxgkDdiEscape = MaliWddmEscape;
    initData.DxgkDdiCollectDbgInfo = MaliWddmCollectDebugInfo;
    initData.DxgkDdiQueryChildRelations = MtkWddmDxgkQueryChildRelations;
    initData.DxgkDdiQueryChildStatus = MtkWddmDxgkQueryChildStatus;
    initData.DxgkDdiQueryDeviceDescriptor = MtkWddmDxgkQueryDeviceDescriptor;
#ifdef MALI_WDDM_DISPLAY_CONTROL
    initData.DxgkDdiIsSupportedVidPn = MaliWddmIsSupportedVidPn;
    initData.DxgkDdiRecommendFunctionalVidPn = MaliWddmRecommendVidPn;
    initData.DxgkDdiRecommendVidPnTopology = MaliWddmRecommendVidPnTopology;
    initData.DxgkDdiQueryVidPnHWCapability = MaliWddmQueryVidPnHwCapability;
    initData.DxgkDdiEnumVidPnCofuncModality = MaliWddmEnumVidPn;
    initData.DxgkDdiRecommendMonitorModes = MaliWddmRecommendMonitorModes;
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_1
    initData.DxgkDdiUpdateMonitorLinkInfo = MaliWddmUpdateMonitorLinkInfo;
#endif
    initData.DxgkDdiCommitVidPn = MaliWddmCommitVidPn;
    initData.DxgkDdiSetVidPnSourceAddress = MaliWddmSetVidPnSourceAddress;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    initData.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay =
        MaliWddmSetVidPnSourceAddressWithMultiPlaneOverlay;
    initData.DxgkDdiSetVidPnSourceVisibility = MaliWddmSetVidPnSourceVisibility;
    initData.DxgkDdiUpdateActiveVidPnPresentPath = MaliWddmUpdateActiveVidPn;
    initData.DxgkDdiSetPointerPosition = MaliWddmSetPointerPosition;
    initData.DxgkDdiSetPointerShape = MaliWddmSetPointerShape;
    initData.DxgkDdiGetScanLine = MaliWddmGetScanLine;
    initData.DxgkDdiSystemDisplayEnable = MaliWddmSystemDisplayEnable;
    initData.DxgkDdiSystemDisplayWrite = MaliWddmSystemDisplayWrite;
#endif
    initData.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = MaliWddmReleasePostDisplay;
#endif
    initData.DxgkDdiSetPowerState = MtkWddmDxgkSetPowerState;
    initData.DxgkDdiNotifyAcpiEvent = MtkWddmDxgkNotifyAcpiEvent;
    initData.DxgkDdiResetDevice = MtkWddmDxgkResetDevice;
    initData.DxgkDdiUnload = MtkWddmDxgkUnload;
    initData.DxgkDdiQueryInterface = MtkWddmDxgkQueryInterface;
    initData.DxgkDdiControlEtwLogging = MtkWddmDxgkControlEtwLogging;

    /* Allocation / submission / fence path. */
    initData.DxgkDdiQueryAdapterInfo = MtkWddmDxgkQueryAdapterInfo;
    initData.DxgkDdiCreateDevice = MtkWddmDxgkCreateDevice;
    initData.DxgkDdiCreateAllocation = MtkWddmDxgkCreateAllocation;
    initData.DxgkDdiDestroyAllocation = MtkWddmDxgkDestroyAllocation;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    initData.DxgkDdiDescribeAllocation = MaliWddmDiagDescribeAllocation;
    initData.DxgkDdiGetStandardAllocationDriverData = MaliWddmDiagGetStandardAllocationData;
    initData.DxgkDdiPresent = MaliWddmDiagPresent;
    initData.DxgkDdiCreateProcess = MaliWddmDiagCreateProcess;
    initData.DxgkDdiDestroyProcess = MaliWddmDiagDestroyProcess;
    initData.DxgkDdiGetRootPageTableSize = MaliWddmDiagGetRootPageTableSize;
    initData.DxgkDdiSetRootPageTable = MaliWddmDiagSetRootPageTable;
    initData.DxgkDdiPreemptCommand = MaliWddmDiagPreemptCommand;
    initData.DxgkDdiCreateContext = MaliWddmDiagCreateContext;
    initData.DxgkDdiDestroyContext = MaliWddmDiagDestroyContext;
    initData.DxgkDdiCalibrateGpuClock = MaliWddmDiagCalibrateGpuClock;
#else
    initData.DxgkDdiDescribeAllocation = MaliWddmDescribeAllocation;
    initData.DxgkDdiGetStandardAllocationDriverData = MaliWddmGetStandardAllocationData;
    initData.DxgkDdiPresent = MaliWddmPresent;
    initData.DxgkDdiCreateProcess = MaliWddmCreateProcess;
    initData.DxgkDdiDestroyProcess = MaliWddmDestroyProcess;
    initData.DxgkDdiGetRootPageTableSize = MaliWddmGetRootPageTableSize;
    initData.DxgkDdiSetRootPageTable = MaliWddmSetRootPageTable;
    initData.DxgkDdiPreemptCommand = MaliWddmPreemptCommand;
    initData.DxgkDdiCreateContext = MtkWddmDxgkCreateContext;
    initData.DxgkDdiDestroyContext = MtkWddmDxgkDestroyContext;
    initData.DxgkDdiCalibrateGpuClock = MaliWddmCalibrateGpuClock;
#endif
    initData.DxgkDdiControlInterrupt = MaliWddmControlInterrupt;
    initData.DxgkDdiSubmitCommand = MtkWddmDxgkSubmitCommand;
    initData.DxgkDdiBuildPagingBuffer = MtkWddmDxgkBuildPagingBuffer;
#ifdef MALI_WDDM_STARTUP_TRACE
    initData.DxgkDdiSubmitCommandVirtual = MaliWddmTracePagingSubmitVirtual;
#else
    initData.DxgkDdiSubmitCommandVirtual = MaliWddmSubmitCommandVirtual;
#endif
    initData.DxgkDdiDestroyDevice = MtkWddmDxgkDestroyDevice;
    initData.DxgkDdiOpenAllocation = MtkWddmDxgkOpenAllocation;
    initData.DxgkDdiCloseAllocation = MtkWddmDxgkCloseAllocation;
    initData.DxgkDdiRender = MtkWddmDxgkRenderKm;
    initData.DxgkDdiQueryCurrentFence = MtkWddmDxgkQueryCurrentFence;
    initData.DxgkDdiRenderKm = MtkWddmDxgkRenderKm;
    initData.DxgkDdiPatch = MaliWddmPatch;
    initData.DxgkDdiCancelCommand = MaliWddmCancelCommand;
    initData.DxgkDdiSetPalette = MaliWddmSetPalette;
    initData.DxgkDdiRenderGdi = MaliWddmRenderGdi;
    initData.DxgkDdiQueryEngineStatus = MaliWddmQueryEngineStatus;
    initData.DxgkDdiResetEngine = MaliWddmResetEngine;
    initData.DxgkDdiQueryDependentEngineGroup = MaliWddmQueryDependentEngineGroup;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_5)
    initData.DxgkDdiValidateSubmitCommand = MaliWddmValidateSubmitCommand;
#endif
    initData.DxgkDdiFormatHistoryBuffer = MaliWddmFormatHistoryBuffer;
    initData.DxgkDdiSetStablePowerState = MaliWddmSetStablePowerState;

    /* Node names matter: Task Manager labels GPU Engine rows from this DDI. */
#ifdef MALI_WDDM_STARTUP_TRACE
    initData.DxgkDdiGetNodeMetadata = MaliWddmTraceNodeMetadata;
#else
    initData.DxgkDdiGetNodeMetadata = MtkWddmDxgkGetNodeMetadata;
#endif

    DbgPrint("MaliWddm: DriverEntry - registering Mali-G57 render-only miniport\n");
#ifdef MALI_WDDM_START_ONCE
    MaliStartupMark(MaliStartEtwRegister, 0, STATUS_PENDING);
    status = TraceLoggingRegister(MaliWddmProvider);
    MaliStartupMark(MaliStartDxgkInitialize, sizeof(initData), status);
#endif
    status = DxgkInitialize(DriverObject, RegistryPath, &initData);
    MaliStartupMark(MaliDoneDxgkInitialize, initData.Version, status);
    MALI_WDDM_TRACE("DriverEntry", 1, initData.Version, sizeof(initData), status);
#ifdef MALI_WDDM_START_ONCE
    if (!NT_SUCCESS(status))
        TraceLoggingUnregister(MaliWddmProvider);
#endif
    return status;
}

/* ------------------------------------------------------------------ */
/* Mandatory lifecycle / PnP DDIs                                       */
/* ------------------------------------------------------------------ */
#ifdef MALI_WDDM_COLD_DISPLAY_PROBE
static BOOLEAN MaliWddmHasColdHardwareId(PDEVICE_OBJECT pdo)
{
    UNICODE_STRING required;
    WCHAR ids[256];
    ULONG bytes = 0;

    if (!NT_SUCCESS(IoGetDeviceProperty(pdo, DevicePropertyHardwareID, sizeof(ids), ids, &bytes)) ||
        bytes < 2 * sizeof(WCHAR) || bytes > sizeof(ids) || bytes % sizeof(WCHAR))
        return FALSE;

    const WCHAR *end = ids + bytes / sizeof(WCHAR);
    if (end[-1] || end[-2])
        return FALSE;

    RtlInitUnicodeString(&required, L"ACPI\\SANI0062");
    for (const WCHAR *id = ids; id < end && *id;) {
        UNICODE_STRING entry;
        RtlInitUnicodeString(&entry, id);
        if (RtlEqualUnicodeString(&entry, &required, TRUE))
            return TRUE;
        id += entry.Length / sizeof(WCHAR) + 1;
    }
    return FALSE;
}
#endif

NTSTATUS APIENTRY MtkWddmDxgkAddDevice(
    IN_CONST_PDEVICE_OBJECT PhysicalDeviceObject,
    OUT_PPVOID MiniportDeviceContext
)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = &g_DeviceContext;
    const MTK_WDDM_SOC_DESC *soc;
    NTSTATUS status;

    MaliStartupMark(MaliStartAddDevice, 0, STATUS_PENDING);
    if (!PhysicalDeviceObject || !MiniportDeviceContext) {
        return STATUS_INVALID_PARAMETER;
    }
#ifdef MALI_WDDM_COLD_DISPLAY_PROBE
    if (!MaliWddmHasColdHardwareId(PhysicalDeviceObject))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
#endif
    if (ctx->PhysicalDeviceObject)
        return STATUS_DEVICE_BUSY;

    soc = MtkWddmGetSocDescByName("MT6789");
    if (!soc) {
        DbgPrint("MaliWddm: MT6789 SoC descriptor not found\n");
        return STATUS_NOT_SUPPORTED;
    }

    RtlZeroMemory(ctx, sizeof(*ctx));
    ExInitializeFastMutex(&ctx->Engine.SubmitMutex);
    KeInitializeSpinLock(&ctx->Engine.QueueLock);
#ifdef MALI_WDDM_MT6789_DVFS
    KeInitializeSpinLock(&ctx->Dvfs.Lock);
    KeInitializeEvent(&ctx->Dvfs.StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&ctx->Dvfs.WakeEvent, SynchronizationEvent, FALSE);
#endif
    ctx->Engine.StopWorker = TRUE;
    ctx->PhysicalDeviceObject = PhysicalDeviceObject;
    ctx->Pdo = PhysicalDeviceObject;
    ctx->RegistryPath = g_RegistryPath;

    status = MtkWddmAdapterInitialize(ctx, soc);
    MaliStartupMark(MaliDoneAdapterInitialize, 0, status);
    if (!NT_SUCCESS(status)) {
        DbgPrint("MaliWddm: AdapterInitialize failed 0x%08X\n", status);
        RtlZeroMemory(ctx, sizeof(*ctx));
        return status;
    }

    ctx->VramBase.QuadPart = soc->KmdVramBase;
    ctx->VramSize = (SIZE_T)soc->KmdVramSize;
    ctx->GpuVaBase = soc->VaSpace.UserVaStart;
    ctx->GpuVaLimit = soc->VaSpace.UserVaEnd;
    ctx->EngineCount = soc->EngineCount;
    ctx->TimelineSemaphoresSupported = soc->Caps.SupportsTimelineSemaphores ? TRUE : FALSE;

#ifdef MALI_WDDM_DISPLAY_POWER_CLIENT
    status = MaliDisplayPowerStart(&ctx->DisplayPower, g_DriverObject);
    MALI_WDDM_DISPLAY_EVENT("DisplayPowerDiscovery", TraceLoggingNTStatus(status, "Status"));
#endif
    g_pDeviceContext = ctx;
    *MiniportDeviceContext = ctx;

    DbgPrint("MaliWddm: AddDevice OK - PDO %p, adapter %p\n",
             PhysicalDeviceObject, &ctx->Adapter);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MtkWddmDxgkStartDevice(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_PDXGK_START_INFO DxgkStartInfo,
    IN_PDXGKRNL_INTERFACE DxgkInterface,
    OUT_PULONG NumberOfVideoPresentSources,
    OUT_PULONG NumberOfChildren
)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter((HANDLE)MiniportDeviceContext);

    PHYSICAL_ADDRESS registers;
    ULONG length;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(DxgkStartInfo);

    MaliStartupMark(MaliStartDevice, 0, STATUS_PENDING);
    if (!ctx || !DxgkInterface || !NumberOfVideoPresentSources || !NumberOfChildren) {
        return STATUS_INVALID_PARAMETER;
    }

    *NumberOfVideoPresentSources = 0;
    *NumberOfChildren = 0;
    status = MaliWddmCheckResources(ctx, DxgkInterface, &registers, &length);
    MaliStartupMark(MaliDoneResources, 0, status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

#ifdef MALI_WDDM_START_ONCE
    status = MaliWddmConsumeStartLease();
    MaliStartupMark(MaliDoneLease, 0, status);
    if (!NT_SUCCESS(status)) {
        return status;
    }
#endif

#ifdef MALI_WDDM_DISPLAY_PROBE
    /* This one-shot diagnostic leaves Basic Display in control. */
    status = MaliWddmRunDisplayProbe(ctx, DxgkInterface, registers, length);
    return status;
#else
    MaliStartupMark(MaliStartPlatformMap, length, STATUS_PENDING);
    status = MaliWddmPlatformInitialize(ctx, DxgkInterface, registers, length);
    MaliStartupMark(MaliDonePlatformMap, length, status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

#ifdef MALI_WDDM_POWER_PROBE
    status = MaliWddmPlatformProbe(ctx);
    if (NT_SUCCESS(status))
        status = STATUS_DEVICE_NOT_READY;
#else
#ifdef MALI_WDDM_DIRECT_MEMORY
    status = MaliWddmAllocateDirectSegment(ctx);
    MaliStartupMark(MaliDirectSegmentAllocated, ctx->DirectSegmentAddress.LowPart, status);
#ifdef MALI_WDDM_PAGING_COPY
    if (NT_SUCCESS(status))
        status = MaliWddmAllocatePagingCopy(ctx);
#endif
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (NT_SUCCESS(status)) {
        (VOID)MaliWddmAllocatePresentCopy(ctx); /* Non-fatal: portrait still runs if unavailable. */
        const BOOLEAN capReady = NT_SUCCESS(MaliCaptureInitialize(&ctx->Capture, ctx->DirectSegmentDma));
#ifdef MALI_CAPTURE_NV12_INC
        MaliControlInitialize(&ctx->Control, capReady, capReady);
#else
        MaliControlInitialize(&ctx->Control, capReady, FALSE);
#endif
    }
#else
    MaliControlInitialize(&ctx->Control, FALSE, FALSE);
#endif
    if (NT_SUCCESS(status)) {
#endif
    MaliStartupMark(MaliStartPlatformPower, 0, STATUS_PENDING);
    status = MaliWddmPlatformPowerUp(ctx, TRUE);
    MaliStartupMark(MaliDonePlatformPower, ctx->GpuId, status);
    if (NT_SUCCESS(status))
        status = MaliWddmStartEngineWorker(ctx);
    MaliStartupMark(MaliDoneEngineWorker, ctx->GpuId, status);
    MALI_WDDM_TRACE("StartDevice", 1, ctx->GpuId, length, status);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (NT_SUCCESS(status)) {
        status = MaliWddmStartDirectScanout(ctx);
        if (NT_SUCCESS(status)) {
#ifdef MALI_WDDM_MT6789_DVFS
            MaliMt6789DvfsStart(ctx);
#endif
            *NumberOfVideoPresentSources = 1;
            *NumberOfChildren = 1;
        } else {
            const NTSTATUS unwind = MaliWddmStopScanout(ctx);
            if (!NT_SUCCESS(unwind)) {
                return unwind;
            }
            MaliWddmStopEngineWorker(ctx);
        }
    }
#endif
    if (NT_SUCCESS(status)) {
        return STATUS_SUCCESS;
    }
#ifdef MALI_WDDM_DIRECT_MEMORY
    }
#endif
#endif
    {
        NTSTATUS releaseStatus = MaliWddmPlatformRelease(ctx);
        if (!NT_SUCCESS(releaseStatus)) {
            return releaseStatus;
        }
#ifdef MALI_WDDM_DIRECT_MEMORY
        MaliWddmReleaseDirectSegment(ctx);
#endif
    }
    return status;
#endif
}

NTSTATUS APIENTRY MtkWddmDxgkStopDevice(IN_CONST_PVOID MiniportDeviceContext)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter((HANDLE)MiniportDeviceContext);

#ifdef MALI_WDDM_DISPLAY_PROBE
    const NTSTATUS status = MaliWddmCleanupDisplayProbe(ctx);
    return status;
#else
#ifdef MALI_WDDM_MT6789_DVFS
    if (ctx->Hardware) {
        ExAcquireFastMutex(&ctx->Engine.SubmitMutex);
        const bool quiesced = MaliMt6789DvfsQuiesce(ctx);
        ExReleaseFastMutex(&ctx->Engine.SubmitMutex);
        if (!quiesced)
            return STATUS_DEVICE_NOT_READY;
    }
#endif
#ifdef MALI_WDDM_DISPLAY_CONTROL
    const NTSTATUS status = MaliWddmStopScanout(ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }
#endif
    MaliWddmStopEngineWorker(ctx);
#ifdef MALI_WDDM_DIRECT_MEMORY
    const NTSTATUS release = MaliWddmPlatformRelease(ctx);
    if (NT_SUCCESS(release))
        MaliWddmReleaseDirectSegment(ctx);
    return release;
#else
    const NTSTATUS release = MaliWddmPlatformRelease(ctx);
    return release;
#endif
#endif
}

NTSTATUS APIENTRY MtkWddmDxgkRemoveDevice(IN_CONST_PVOID MiniportDeviceContext)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter((HANDLE)MiniportDeviceContext);

    if (ctx == &g_DeviceContext) {
        NTSTATUS status = MtkWddmDxgkStopDevice(ctx);
        if (!NT_SUCCESS(status))
            return status;
#ifdef MALI_WDDM_DISPLAY_POWER_CLIENT
        MaliDisplayPowerStop(&ctx->DisplayPower);
#endif
        MtkWddmAdapterUnload(ctx);
        RtlZeroMemory(ctx, sizeof(*ctx));
        g_pDeviceContext = &g_DeviceContext;
    }
    DbgPrint("MaliWddm: RemoveDevice\n");
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MtkWddmDxgkQueryChildRelations(
    IN_CONST_PVOID MiniportDeviceContext,
    _Inout_updates_bytes_(ChildRelationsSize) PDXGK_CHILD_DESCRIPTOR ChildRelations,
    _In_ ULONG ChildRelationsSize
)
{
#ifdef MALI_WDDM_DISPLAY_CONTROL
    const NTSTATUS status = MtkDispVidPnQueryChildRelations(MaliWddmFixedVidPn(MiniportDeviceContext),
                                                           ChildRelations, ChildRelationsSize);
    MaliStartupMark(MaliPanelChildRelations, ChildRelationsSize, status);
    return status;
#else
    UNREFERENCED_PARAMETER(MiniportDeviceContext);

    if (ChildRelations && ChildRelationsSize >= sizeof(DXGK_CHILD_DESCRIPTOR)) {
        RtlZeroMemory(ChildRelations, sizeof(DXGK_CHILD_DESCRIPTOR));
    }
    return STATUS_SUCCESS;   /* NumberOfChildren was 0 in StartDevice */
#endif
}

NTSTATUS APIENTRY MtkWddmDxgkQueryChildStatus(
    IN_CONST_PVOID MiniportDeviceContext,
    INOUT_PDXGK_CHILD_STATUS ChildStatus,
    IN_BOOLEAN NonDestructiveOnly
)
{
    UNREFERENCED_PARAMETER(NonDestructiveOnly);

#ifdef MALI_WDDM_DISPLAY_CONTROL
    const NTSTATUS status = MtkDispVidPnQueryChildStatus(MaliWddmFixedVidPn(MiniportDeviceContext), ChildStatus);
    MaliStartupMark(MaliPanelChildStatus, ChildStatus ? ChildStatus->Type : MAXULONG, status);
    return status;
#else
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    if (ChildStatus) {
        RtlZeroMemory(ChildStatus, sizeof(*ChildStatus));
    }
    return STATUS_SUCCESS;
#endif
}

NTSTATUS APIENTRY MtkWddmDxgkQueryDeviceDescriptor(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_ULONG ChildUid,
    INOUT_PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor
)
{
#ifdef MALI_WDDM_DISPLAY_CONTROL
    const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(MiniportDeviceContext);
    /* The board's fixed DSI panel has no EDID. Report timing as a VidPN mode. */
    const NTSTATUS status = DeviceDescriptor && mode && ChildUid == mode->TargetId ?
        STATUS_MONITOR_NO_DESCRIPTOR : STATUS_INVALID_PARAMETER;
    MaliStartupMark(MaliPanelDescriptor, ChildUid, status);
    return status;
#else
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(ChildUid);

    if (DeviceDescriptor) {
        RtlZeroMemory(DeviceDescriptor, sizeof(*DeviceDescriptor));
    }
    return STATUS_NOT_SUPPORTED;   /* render-only adapter has no EDID children */
#endif
}

NTSTATUS APIENTRY MtkWddmDxgkSetPowerState(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_ULONG DeviceUid,
    IN_DEVICE_POWER_STATE DevicePowerState,
    IN_POWER_ACTION ActionType
)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter((HANDLE)MiniportDeviceContext);
    NTSTATUS status = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(ActionType);
    if (DeviceUid != DISPLAY_ADAPTER_HW_ID) {
#if defined(MALI_WDDM_DISPLAY_CONTROL) && defined(MALI_WDDM_DISPLAY_POWER_CLIENT)
        const MTK_DISP_FIXED_VIDPN *mode = MaliWddmFixedVidPn(ctx);
        if (mode && DeviceUid == mode->TargetId &&
            (DevicePowerState == PowerDeviceD0 || DevicePowerState == PowerDeviceD3)) {
            const BOOLEAN on = (DevicePowerState == PowerDeviceD0);
            (VOID)MaliDisplayPowerSetVisibility(&ctx->DisplayPower, on);
#ifdef MALI_WDDM_MT6789_DVFS
            MaliMt6789DvfsSetDisplayHidden(ctx, !on);
#endif
        }
#endif
        return STATUS_SUCCESS;
    }
    if (!ctx->Hardware) {
        return STATUS_SUCCESS;
    }
    if (DevicePowerState < PowerDeviceD0 || DevicePowerState > PowerDeviceD3) {
        return STATUS_INVALID_PARAMETER;
    }

    if (DevicePowerState != PowerDeviceD0) {
        /* Bounded drain for any tail in-flight GPU job before locking SubmitMutex
         * and powering down MFG0..MFG3 so ISR/DPC can retire it cleanly. */
        LARGE_INTEGER step = {.QuadPart = -10000}; /* 1 ms */
        for (UINT waitMs = 0; waitMs < 150u; ++waitMs) {
            if (!ctx->Engine.Registers ||
                InterlockedCompareExchange(&ctx->Engine.State, MaliEngineRunning, MaliEngineRunning) != MaliEngineRunning) {
                break;
            }
            KeDelayExecutionThread(KernelMode, FALSE, &step);
        }
#ifdef MALI_WDDM_MT6789_DVFS
        /* Relax PMIC rails outside SubmitMutex if current OPP is safe at 850 mV. */
        MaliMt6789DvfsRelaxRailForPowerDown(ctx);
#endif
    }

    KeEnterCriticalRegion();
    ExAcquireFastMutexUnsafe(&ctx->Engine.SubmitMutex);
#ifdef MALI_WDDM_MT6789_DVFS
    const bool clockReady = DevicePowerState == PowerDeviceD0 ?
        MaliMt6789DvfsClockKnown(ctx) : MaliMt6789DvfsQuiesce(ctx);
    if (!clockReady) {
        status = STATUS_DEVICE_NOT_READY;
        goto done;
    }
#endif
    if (DevicePowerState == PowerDeviceD0) {
        status = MaliWddmPlatformPowerUp(ctx, TRUE);
        if (!NT_SUCCESS(status)) {
            MaliWddmPlatformPowerDown(ctx);
        } else {
            InterlockedExchange(&ctx->Engine.PageTableDirty, TRUE);
#ifdef MALI_WDDM_MT6789_DVFS
            MaliMt6789DvfsResume(ctx);
#endif
            if (ctx->Engine.Worker && !ctx->Engine.StopWorker)
                KeSetEvent(&ctx->Engine.WakeWorker, IO_NO_INCREMENT, FALSE);
        }
    } else {
        InterlockedExchange(&ctx->Engine.NextReady, 0);
#ifdef MALI_WDDM_DISPLAY_CONTROL
        if (ActionType == PowerActionShutdown ||
            ActionType == PowerActionShutdownReset ||
            ActionType == PowerActionShutdownOff)
            status = MaliWddmStopScanout(ctx);
#endif
        if (NT_SUCCESS(status))
            status = MaliWddmPlatformPowerDown(ctx);
    }
#ifdef MALI_WDDM_MT6789_DVFS
done:
#endif
    ExReleaseFastMutexUnsafe(&ctx->Engine.SubmitMutex);
    KeLeaveCriticalRegion();
    return status;
}

NTSTATUS APIENTRY MtkWddmDxgkNotifyAcpiEvent(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_DXGK_EVENT_TYPE EventType,
    IN_ULONG Event,
    IN_PVOID Argument,
    OUT_PULONG AcpiFlags
)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(Event);
    UNREFERENCED_PARAMETER(Argument);

    if (AcpiFlags) {
        *AcpiFlags = 0;
    }
    return STATUS_SUCCESS;
}

VOID APIENTRY MtkWddmDxgkResetDevice(IN_CONST_PVOID MiniportDeviceContext)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
}

#ifdef MALI_WDDM_DISPLAY_POWER_CLIENT
static const GUID MaliBrightnessInterface1Guid = {
    0xFDE5BBA4u, 0xB3F9u, 0x46FBu, { 0xBDu, 0xAAu, 0x07u, 0x28u, 0xCEu, 0x31u, 0x00u, 0xB4u }
};
static const GUID MaliBrightnessInterface2Guid = {
    0x148A3C98u, 0x0ECDu, 0x465Au, { 0xB6u, 0x34u, 0xB0u, 0x5Fu, 0x19u, 0x5Fu, 0x77u, 0x39u }
};

static VOID MaliBrightnessRef(PVOID Context) { UNREFERENCED_PARAMETER(Context); }
static VOID MaliBrightnessDeref(PVOID Context) { UNREFERENCED_PARAMETER(Context); }

static NTSTATUS MaliBrightnessGetPossible(
    _In_ PVOID Context,
    _In_ ULONG BufferSize,
    _Out_ PUCHAR LevelCount,
    _Out_writes_bytes_to_(BufferSize, *LevelCount) PUCHAR BrightnessLevels)
{
    UNREFERENCED_PARAMETER(Context);
    if (!LevelCount || !BrightnessLevels)
        return STATUS_INVALID_PARAMETER;
    if (BufferSize < 99u) {
        *LevelCount = 0;
        return STATUS_BUFFER_TOO_SMALL;
    }
    for (ULONG i = 0; i < 99u; ++i)
        BrightnessLevels[i] = (UCHAR)(i + 2u);
    *LevelCount = 99u;
    return STATUS_SUCCESS;
}

static NTSTATUS MaliBrightnessSet(_In_ PVOID Context, _In_ UCHAR Brightness)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter((HANDLE)Context);
    if (!ctx)
        return STATUS_INVALID_PARAMETER;
    return MaliDisplayPowerSetBrightness(&ctx->DisplayPower, Brightness);
}

static NTSTATUS MaliBrightnessGet(_In_ PVOID Context, _Out_ PUCHAR Brightness)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter((HANDLE)Context);
    if (!ctx || !Brightness)
        return STATUS_INVALID_PARAMETER;
    return MaliDisplayPowerGetBrightness(&ctx->DisplayPower, Brightness);
}

static NTSTATUS MaliBrightnessGetCaps(_In_ PVOID Context, _Out_ DXGK_BRIGHTNESS_CAPS *BrightnessCaps)
{
    UNREFERENCED_PARAMETER(Context);
    if (!BrightnessCaps)
        return STATUS_INVALID_PARAMETER;
    BrightnessCaps->Value = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS MaliBrightnessSetState(_In_ PVOID Context, _In_ DXGK_BRIGHTNESS_STATE *BrightnessState)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(BrightnessState);
    return STATUS_SUCCESS;
}

static NTSTATUS MaliBrightnessSetOptimization(
    _In_ PVOID Context, _In_ DXGK_BACKLIGHT_OPTIMIZATION_LEVEL OptimizationLevel)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(OptimizationLevel);
    return STATUS_SUCCESS;
}

static NTSTATUS MaliBrightnessGetReduction(_In_ PVOID Context, _Out_ DXGK_BACKLIGHT_INFO *BacklightInfo)
{
    UNREFERENCED_PARAMETER(Context);
    if (!BacklightInfo)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(BacklightInfo, sizeof(*BacklightInfo));
    return STATUS_SUCCESS;
}
#endif

NTSTATUS APIENTRY MtkWddmDxgkQueryInterface(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_PQUERY_INTERFACE QueryInterface
)
{
#ifdef MALI_WDDM_DISPLAY_POWER_CLIENT
    MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter((HANDLE)MiniportDeviceContext);
    if (ctx && QueryInterface && QueryInterface->InterfaceType && QueryInterface->Interface) {
        if (RtlEqualMemory(QueryInterface->InterfaceType, &MaliBrightnessInterface2Guid, sizeof(GUID)) &&
            QueryInterface->Version == DXGK_BRIGHTNESS_INTERFACE_VERSION_2 &&
            QueryInterface->Size >= sizeof(DXGK_BRIGHTNESS_INTERFACE_2)) {
            DXGK_BRIGHTNESS_INTERFACE_2 *iface = (DXGK_BRIGHTNESS_INTERFACE_2 *)QueryInterface->Interface;
            iface->Size = sizeof(*iface);
            iface->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_2;
            iface->Context = ctx;
            iface->InterfaceReference = MaliBrightnessRef;
            iface->InterfaceDereference = MaliBrightnessDeref;
            iface->GetPossibleBrightness = MaliBrightnessGetPossible;
            iface->SetBrightness = MaliBrightnessSet;
            iface->GetBrightness = MaliBrightnessGet;
            iface->GetBrightnessCaps = MaliBrightnessGetCaps;
            iface->SetBrightnessState = MaliBrightnessSetState;
            iface->SetBacklightOptimization = MaliBrightnessSetOptimization;
            iface->GetBacklightReduction = MaliBrightnessGetReduction;
            return STATUS_SUCCESS;
        }
        if (RtlEqualMemory(QueryInterface->InterfaceType, &MaliBrightnessInterface1Guid, sizeof(GUID)) &&
            QueryInterface->Version == DXGK_BRIGHTNESS_INTERFACE_VERSION_1 &&
            QueryInterface->Size >= sizeof(DXGK_BRIGHTNESS_INTERFACE)) {
            DXGK_BRIGHTNESS_INTERFACE *iface = (DXGK_BRIGHTNESS_INTERFACE *)QueryInterface->Interface;
            iface->Size = sizeof(*iface);
            iface->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_1;
            iface->Context = ctx;
            iface->InterfaceReference = MaliBrightnessRef;
            iface->InterfaceDereference = MaliBrightnessDeref;
            iface->GetPossibleBrightness = MaliBrightnessGetPossible;
            iface->SetBrightness = MaliBrightnessSet;
            iface->GetBrightness = MaliBrightnessGet;
            return STATUS_SUCCESS;
        }
    }
#else
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(QueryInterface);
#endif
    return STATUS_NOT_SUPPORTED;
}

VOID APIENTRY MtkWddmDxgkControlEtwLogging(
    IN_BOOLEAN Enable,
    IN_ULONG Flags,
    IN_UCHAR Level
)
{
    UNREFERENCED_PARAMETER(Enable);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(Level);
}

/* ------------------------------------------------------------------ */
/* DXGKRNL DDI wrappers                                                 */
/* ------------------------------------------------------------------ */
NTSTATUS APIENTRY MtkWddmDxgkQueryAdapterInfo(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_QUERYADAPTERINFO pQueryAdapterInfo
)
{
    MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter(hAdapter);
    NTSTATUS status;

#ifdef MALI_WDDM_STARTUP_TRACE
    const DXGK_QUERYSEGMENTOUT4 *segments =
        pQueryAdapterInfo->Type == DXGKQAITYPE_QUERYSEGMENT4 &&
        pQueryAdapterInfo->OutputDataSize >= sizeof(UINT) ? pQueryAdapterInfo->pOutputData : NULL;
    if (segments)
        MaliStartupMark(MaliSegmentQueryInputCount, segments->NbSegment, STATUS_PENDING);
#endif
    MaliStartupMark(MaliStartAdapterQuery, pQueryAdapterInfo->Type, STATUS_PENDING);
    MALI_WDDM_TRACE("QueryAdapterInfo", 0, pQueryAdapterInfo->Type,
                    pQueryAdapterInfo->OutputDataSize, STATUS_PENDING);
    status = MtkWddmAdapterQueryAdapterInfo(ctx, pQueryAdapterInfo);
    MALI_WDDM_TRACE("QueryAdapterInfo", 1, pQueryAdapterInfo->Type,
                    pQueryAdapterInfo->OutputDataSize, status);
    MaliStartupMark(MaliDoneAdapterQuery, pQueryAdapterInfo->Type, status);
#ifdef MALI_WDDM_STARTUP_TRACE
    if (segments)
        MaliStartupMark(MaliSegmentQueryOutputCount, segments->NbSegment, status);
#endif
    return status;
}

NTSTATUS APIENTRY MtkWddmDxgkCreateDevice(
    IN_CONST_HANDLE hAdapter,
    _Inout_ DXGKARG_CREATEDEVICE* pCreateDevice
)
{
    const NTSTATUS st = MtkWddmAdapterCreateDevice(MtkWddmCtxFromAdapter(hAdapter), pCreateDevice);
    return st;
}

NTSTATUS APIENTRY MtkWddmDxgkDestroyDevice(IN_CONST_HANDLE hDevice)
{
    const NTSTATUS st = MtkWddmAdapterDestroyDevice(hDevice);
    return st;
}

NTSTATUS APIENTRY MtkWddmDxgkOpenAllocation(
    IN_CONST_HANDLE hDevice,
    IN_CONST_PDXGKARG_OPENALLOCATION pOpenAllocation
)
{
    const MTK_WDDM_LOGICAL_DEVICE *device = hDevice;

    if (!device) {
        return STATUS_INVALID_HANDLE;
    }
    const NTSTATUS st = MtkWddmMemoryOpenAllocation((PVOID)device, pOpenAllocation);
    return st;
}

NTSTATUS APIENTRY MtkWddmDxgkCloseAllocation(
    IN_CONST_HANDLE hDevice,
    IN_CONST_PDXGKARG_CLOSEALLOCATION pCloseAllocation
)
{
    const MTK_WDDM_LOGICAL_DEVICE *device = hDevice;

    if (!device) {
        return STATUS_INVALID_HANDLE;
    }
    const NTSTATUS st = MtkWddmMemoryCloseAllocation((PVOID)device, pCloseAllocation);
    return st;
}

NTSTATUS APIENTRY MtkWddmDxgkCreateAllocation(
    IN_CONST_HANDLE hAdapter,
    _Inout_ DXGKARG_CREATEALLOCATION* pCreateAllocation
)
{
    const NTSTATUS st = MtkWddmMemoryCreateAllocation(MtkWddmCtxFromAdapter(hAdapter), pCreateAllocation);
    return st;
}

NTSTATUS APIENTRY MtkWddmDxgkDestroyAllocation(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_DESTROYALLOCATION pDestroyAllocation
)
{
    const NTSTATUS st = MtkWddmMemoryDestroyAllocation(MtkWddmCtxFromAdapter(hAdapter), pDestroyAllocation);
    return st;
}

NTSTATUS APIENTRY MtkWddmDxgkSubmitCommand(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_SUBMITCOMMAND pSubmitCommand
)
{
    NTSTATUS status = MtkWddmSchedulerSubmitCommand(MtkWddmCtxFromAdapter(hAdapter), pSubmitCommand);

    MALI_WDDM_TRACE("SubmitCommandPhysical", 1, pSubmitCommand->Flags.Value, 0, status);
    return status;
}

NTSTATUS APIENTRY MtkWddmDxgkBuildPagingBuffer(
    IN_CONST_HANDLE hAdapter,
    IN_PDXGKARG_BUILDPAGINGBUFFER pBuildPagingBuffer
)
{
    NTSTATUS status;

    MaliStartupMark(MaliStartPaging, pBuildPagingBuffer->Operation, STATUS_PENDING);
    if (pBuildPagingBuffer->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER)
        MaliStartupMark(MaliPagingSystemContext, pBuildPagingBuffer->hSystemContext != NULL,
                        STATUS_SUCCESS);
    MALI_WDDM_TRACE("BuildPagingBuffer", 0, pBuildPagingBuffer->Operation,
                    pBuildPagingBuffer->DmaSize, STATUS_PENDING);
#ifdef MALI_WDDM_DISPLAY_CONTROL
    MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter(hAdapter);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    status = MtkWddmGpuVaBuildPagingBuffer(ctx, pBuildPagingBuffer);
#else
    const BOOLEAN aperture = pBuildPagingBuffer->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT ||
                             pBuildPagingBuffer->Operation == DXGK_OPERATION_UNMAP_APERTURE_SEGMENT;
    status = aperture ? MaliWddmPageScanout(ctx, pBuildPagingBuffer) :
                        MtkWddmGpuVaBuildPagingBuffer(ctx, pBuildPagingBuffer);
#endif
#else
    status = MtkWddmGpuVaBuildPagingBuffer(MtkWddmCtxFromAdapter(hAdapter), pBuildPagingBuffer);
#endif
#ifdef MALI_WDDM_DIRECT_SEGMENT_PROBE
    if (NT_SUCCESS(status) && pBuildPagingBuffer->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE) {
        const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update = &pBuildPagingBuffer->UpdatePageTable;
        const UINT count = update->Flags.Repeat ? 1 : update->NumPageTableEntries;
        for (UINT index = 0; index < count; ++index) {
            const DXGK_PTE *entry = &update->pPageTableEntries[index];
            if (entry->Valid && entry->Segment == MALI_WDDM_SCANOUT_SEGMENT) {
                MaliStartupMark(MaliDirectSegmentPte, (ULONG)entry->PageAddress, status);
                break;
            }
        }
    }
    if (NT_SUCCESS(status) && pBuildPagingBuffer->Operation == DXGK_OPERATION_DISCARD_CONTENT) {
#ifndef MALI_WDDM_PAGING_COPY
        const MTK_WDDM_DEVICE_EXTENSION *ctx = MtkWddmCtxFromAdapter(hAdapter);
        const UINT64 offset = pBuildPagingBuffer->DiscardContent.SegmentAddress.QuadPart -
                              ctx->DirectSegmentAddress.QuadPart;
        const volatile ULONG *pixels = (const ULONG *)((const UCHAR *)ctx->DirectSegmentCpu + offset);
        /* The test submits the fill, waits for GPU idle and destroys this
         * allocation. Observe its pinned DMA alias before VidMm returns it. */
        ULONG matching = 0;
        while (matching < 256u && pixels[matching] == 0xc0ffee01u)
            ++matching;
        MaliStartupMark(MaliDirectSegmentProbeWords, matching,
                        matching == 256u ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR);
#endif
    }
#endif
    MALI_WDDM_TRACE("BuildPagingBuffer", 1, pBuildPagingBuffer->Operation,
                    pBuildPagingBuffer->DmaSize, status);
    MaliStartupMark(MaliDonePaging, pBuildPagingBuffer->Operation, status);
    return status;
}

NTSTATUS APIENTRY MtkWddmDxgkRenderKm(
    IN_CONST_HANDLE hContext,
    INOUT_PDXGKARG_RENDER pRenderKmArgs
)
{
    UNREFERENCED_PARAMETER(hContext);
    UNREFERENCED_PARAMETER(pRenderKmArgs);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS APIENTRY MtkWddmDxgkQueryCurrentFence(
    IN_CONST_HANDLE hAdapter,
    INOUT_PDXGKARG_QUERYCURRENTFENCE pCurrentFence
)
{
    const NTSTATUS st = MtkWddmSchedulerQueryCurrentFence(MtkWddmCtxFromAdapter(hAdapter), pCurrentFence);
    return st;
}

VOID APIENTRY MtkWddmDxgkUnload(VOID)
{
#ifdef MALI_WDDM_START_ONCE
    TraceLoggingUnregister(MaliWddmProvider);
#endif
    DbgPrint("MaliWddm: DxgkUnload called\n");
    if (g_pDeviceContext) {
        MtkWddmAdapterUnload(g_pDeviceContext);
    }
}
