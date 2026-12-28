/* SPDX-License-Identifier: MIT */
#include <ntifs.h>
#include "mtk_wddm.h"
#include "mtk_wddm_soc.h"
#include "mali_aarch64_as.h"
#include "mali_aarch64_pte.h"
#include "mali_job.h"
#include "mali_wddm_diag.h"
#include "mali_wddm_features.h"

/* PRESENT, READY, PWRON low words, in power-on order. */
static const struct {
    ULONG Present;
    ULONG Ready;
    ULONG PowerOn;
} MaliCorePower[] = {
    {0x120u, 0x160u, 0x1a0u},   /* L2 */
    {0x110u, 0x150u, 0x190u},   /* tiler */
    {0x100u, 0x140u, 0x180u},   /* shader */
};
#define GPU_SHADER_READY 0x140u
/* Arm kbase JM register map and MT6789 r32p1 kbase backend timing. */
#define GPU_TIMESTAMP_LO 0x098u
#define GPU_TIMESTAMP_HI 0x09cu
#define GPU_TIMESTAMP_HZ 26000000ull

#define GPU_VA_LIMIT                 (1ull << 48)
#define GPU_JOB_DESCRIPTOR_ALIGNMENT 128u
#define GPU_JOB_DESCRIPTOR_HEADER    32u
#define GPU_AS0_MMU_FAULTS (MALI_MMU_PAGE_FAULT(0) | MALI_MMU_BUS_ERROR(0))
#define GPU_CONTROL_FAULTS (MALI_GPU_FAULT | MALI_MULTIPLE_GPU_FAULTS)

/* Driver-specific fault codes outside Mali's job slot exception byte. */
#define MALI_WDDM_JOB_NOT_STARTED 0x100u
#define MALI_WDDM_JOB_IRQ_ERROR   0x101u

static ULONG
MaliRead(const MALI_WDDM_ENGINE_STATE *engine, ULONG offset)
{
    return READ_REGISTER_ULONG((PULONG)(engine->Registers + offset));
}

static VOID
MaliWrite(const MALI_WDDM_ENGINE_STATE *engine, ULONG offset, ULONG value)
{
    WRITE_REGISTER_ULONG((PULONG)(engine->Registers + offset), value);
}

static VOID
MaliWrite64(const MALI_WDDM_ENGINE_STATE *engine, ULONG offset, UINT64 value)
{
    MaliWrite(engine, offset, (ULONG)value);
    MaliWrite(engine, offset + sizeof(ULONG), (ULONG)(value >> 32));
}

#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
C_ASSERT(sizeof(MALI_WDDM_LOAD_DIAG_INFO) == 56);
typedef struct _MALI_LOAD_SAMPLE {
    const MALI_WDDM_ENGINE_STATE *Engine;
    MALI_WDDM_LOAD_DIAG_INFO *Info;
} MALI_LOAD_SAMPLE;

static BOOLEAN
MaliSampleEngineLoad(PVOID context)
{
    const MALI_LOAD_SAMPLE *sample = context;
    const MALI_WDDM_ENGINE_STATE *engine = sample->Engine;
    LARGE_INTEGER frequency;

    if (!engine->Registers || (engine->State != MaliEngineIdle && engine->State != MaliEngineRunning))
        return FALSE;
    sample->Info->SampleQpc = KeQueryPerformanceCounter(&frequency).QuadPart;
    sample->Info->QpcFrequency = frequency.QuadPart;
    sample->Info->BusyQpc = MaliLoadBusyAt(&engine->Load, sample->Info->SampleQpc);
    sample->Info->Epoch = engine->Load.Epoch;
    if (InterlockedCompareExchange((volatile LONG *)&engine->NextReady, 0, 0)) {
        if (sample->Info->QueuedHardwareJobs++ == 0 && engine->NextJob.QueuedQpc)
            sample->Info->OldestQueuedQpc = engine->NextJob.QueuedQpc;
    }
    return TRUE;
}

NTSTATUS
MaliWddmSnapshotLoad(MTK_WDDM_DEVICE_EXTENSION *adapter, MALI_WDDM_LOAD_DIAG_INFO *info)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    const DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    MALI_WDDM_LOAD_DIAG_INFO snapshot = {
        .Magic = MALI_WDDM_LOAD_DIAG_MAGIC,
        .Version = MALI_WDDM_LOAD_DIAG_VERSION
    };
    MALI_LOAD_SAMPLE sample = {engine, &snapshot};
    BOOLEAN sampled = FALSE;
    KIRQL oldIrql;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !dxgk->DxgkCbSynchronizeExecution || !engine->Registers)
        return STATUS_DEVICE_NOT_READY;

    /* The queue has its own spin lock. Keep this sample outside interrupt
     * synchronization and publish its timestamp for callers to bound skew. */
    KeAcquireSpinLock(&engine->QueueLock, &oldIrql);
    snapshot.QueueSampleQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    snapshot.OldestQueuedQpc = InterlockedCompareExchange64(&engine->PreparingQueuedQpc, 0, 0);
    snapshot.QueuedHardwareJobs = snapshot.OldestQueuedQpc != 0;
    for (UINT i = 0; i < engine->PendingCount; ++i) {
        if (!engine->Pending[i].SkipHardware) {
            if (snapshot.QueuedHardwareJobs++ == 0)
                snapshot.OldestQueuedQpc = engine->Pending[i].QueuedQpc;
        }
    }
    KeReleaseSpinLock(&engine->QueueLock, oldIrql);

    status = dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, MaliSampleEngineLoad,
                                              &sample, 0, &sampled);
    if (NT_SUCCESS(status)) {
        if (!sampled)
            return STATUS_DEVICE_NOT_READY;
        *info = snapshot;
    }
    return status;
}
#endif

typedef struct _MALI_CLOCK_SAMPLE {
    const MALI_WDDM_ENGINE_STATE *Engine;
    DXGKARG_CALIBRATEGPUCLOCK *Calibration;
} MALI_CLOCK_SAMPLE;

/* Use the same interrupt synchronization as the power-down detach, so
 * calibration cannot read the GPU register window after MFG powers off. */
static BOOLEAN
MaliSampleGpuClock(PVOID context)
{
    const MALI_CLOCK_SAMPLE *sample = context;
    const MALI_WDDM_ENGINE_STATE *engine = sample->Engine;

    if (!engine->Registers || engine->State == MaliEngineResetRequired ||
        engine->State == MaliEngineResetComplete)
        return FALSE;

    for (UINT attempt = 0; attempt < 4; ++attempt) {
        const UINT64 before = KeQueryPerformanceCounter(NULL).QuadPart;
        const ULONG high = MaliRead(engine, GPU_TIMESTAMP_HI);
        const ULONG low = MaliRead(engine, GPU_TIMESTAMP_LO);
        const ULONG afterHigh = MaliRead(engine, GPU_TIMESTAMP_HI);
        const UINT64 after = KeQueryPerformanceCounter(NULL).QuadPart;
        const UINT64 ticks = ((UINT64)high << 32) | low;

        if (high == afterHigh && ticks != 0 && ticks != MAXUINT64) {
            sample->Calibration->GpuFrequency = GPU_TIMESTAMP_HZ;
            sample->Calibration->GpuClockCounter = ticks;
            sample->Calibration->CpuClockCounter = before + (after - before) / 2;
            return TRUE;
        }
    }
    return FALSE;
}

NTSTATUS APIENTRY
MaliWddmCalibrateGpuClock(IN_CONST_HANDLE hAdapter, UINT32 node, UINT32 engineOrdinal,
                         OUT_PDXGKARG_CALIBRATEGPUCLOCK calibration)
{
    const MTK_WDDM_DEVICE_EXTENSION *adapter = hAdapter;
    BOOLEAN sampled = FALSE;
    NTSTATUS status;

    if (!adapter || !calibration || node >= adapter->EngineCount || engineOrdinal != 0)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(calibration, sizeof(*calibration));
    if (!adapter->DxgkInterface.DxgkCbSynchronizeExecution)
        return STATUS_DEVICE_NOT_READY;

    MALI_CLOCK_SAMPLE sample = {&adapter->Engine, calibration};
    status = adapter->DxgkInterface.DxgkCbSynchronizeExecution(
        adapter->DxgkInterface.DeviceHandle, MaliSampleGpuClock, &sample, 0, &sampled);
    if (!NT_SUCCESS(status))
        return status;
    return sampled ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}

NTSTATUS APIENTRY
MaliWddmFormatHistoryBuffer(IN_CONST_HANDLE hContext, DXGKARG_FORMATHISTORYBUFFER *args)
{
    const UINT headerSize = FIELD_OFFSET(DXGK_HISTORY_BUFFER, DriverPrivateData);
    const DXGK_HISTORY_BUFFER *history;
    UINT privateBytes, payloadBytes, start, count;

    UNREFERENCED_PARAMETER(hContext);
    if (!args || !args->pHistoryBuffer || !args->pFormattedBuffer ||
        args->HistoryBufferSize < headerSize)
        return STATUS_INVALID_PARAMETER;

    history = args->pHistoryBuffer;
    privateBytes = history->Header.PrivateDataSize;
    payloadBytes = args->HistoryBufferSize - headerSize;
    start = args->Offset;
    if (privateBytes > payloadBytes || privateBytes % sizeof(UINT64) || start % sizeof(UINT64) ||
        history->Header.NumTimestamps > (payloadBytes - privateBytes) / sizeof(UINT64) ||
        start / sizeof(UINT64) > history->Header.NumTimestamps)
        return STATUS_INVALID_PARAMETER;

    count = history->Header.NumTimestamps - start / sizeof(UINT64);
    count = min(count, args->FormattedBufferSize / (UINT)sizeof(UINT64));
    if (!count && start / sizeof(UINT64) != history->Header.NumTimestamps)
        return STATUS_BUFFER_TOO_SMALL;

    RtlMoveMemory(args->pFormattedBuffer, history->DriverPrivateData + privateBytes + start,
                  count * sizeof(UINT64));
    args->NumTimestamps = count;
    args->Precision.PrecisionBits = MALI_WDDM_TIMESTAMP_BITS;
    start += count * sizeof(UINT64);
    args->Offset = start / sizeof(UINT64) == history->Header.NumTimestamps ? 0 : start;
    return STATUS_SUCCESS;
}

VOID APIENTRY
MaliWddmSetStablePowerState(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETSTABLEPOWERSTATE args)
{
#ifdef MALI_WDDM_MT6789_DVFS
    MTK_WDDM_DEVICE_EXTENSION *adapter = hAdapter;
    if (adapter && args) {
        ExAcquireFastMutex(&adapter->Engine.SubmitMutex);
        const UINT32 mode = (UINT32)ReadAcquire(&adapter->Dvfs.PowerMode);
        InterlockedExchange(&adapter->Dvfs.PowerMode,
                            (LONG)MaliLoadSetPowerFlag(mode, MaliLoadPowerStable, args->Enabled != 0));
        KeSetEvent(&adapter->Dvfs.WakeEvent, IO_NO_INCREMENT, FALSE);
        ExReleaseFastMutex(&adapter->Engine.SubmitMutex);
    }
#else
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(args);
#endif
}

static uint32_t
MaliAsRead(void *engine, uint32_t offset)
{
    return MaliRead(engine, offset);
}

static int
MaliAsWrite(void *engine, uint32_t offset, uint32_t value)
{
    MaliWrite(engine, offset, value);
    return 1;
}

static void
MaliAsStall(void *engine)
{
    UNREFERENCED_PARAMETER(engine);
    KeStallExecutionProcessor(1);
}

static VOID
MaliRecordJobFault(MALI_WDDM_ENGINE_STATE *engine, UINT32 where, UINT node, UINT slot,
                   UINT fence, UINT64 jobAddr, UINT64 root, UINT32 slotStatus,
                   UINT32 jobIrq, UINT32 mmuIrq, UINT32 mmuFaultStatus,
                   UINT32 gpuIrq, UINT32 gpuFaultStatus, UINT64 faultVa)
{
    MALI_WDDM_JOB_DIAG_INFO *d = &engine->JobDiag;
    d->LastFaultWhere = where;
    d->LastNodeSlot = ((node & 0xFFFFu) << 16) | (slot & 0xFFFFu);
    d->LastSlotStatus = slotStatus;
    d->LastJobIrqRaw = jobIrq;
    d->LastMmuIrqRaw = mmuIrq;
    d->LastMmuFaultStatus = mmuFaultStatus;
    d->LastGpuIrqRaw = gpuIrq;
    d->LastGpuFaultStatus = gpuFaultStatus;
    d->LastJobAddr = jobAddr;
    d->LastRoot = root;
    d->LastMmuFaultAddr = faultVa;
    d->LastFaultFenceAndState = ((UINT64)fence << 32) | (UINT32)engine->State;
}

/* The paging DDI holds SubmitMutex and has verified GPU ownership and idle. */
NTSTATUS
MaliWddmFlushIdleTlb(MALI_WDDM_ENGINE_STATE *engine)
{
    const MALI_AS0_IO as0 = {engine, MaliAsRead, MaliAsWrite, MaliAsStall, 2000};

    if (!engine->LoadedRoot || MaliAs0FlushAll(&as0)) {
        InterlockedExchange(&engine->PageTableDirty, FALSE);
        return STATUS_SUCCESS;
    }
    MaliRecordJobFault(engine, 5u, 0u, 0u, 0u, engine->ActiveJobAddr, engine->LoadedRoot,
                       0u, MaliRead(engine, MALI_JOB_IRQ_RAWSTAT),
                       MaliRead(engine, MALI_MMU_IRQ_RAWSTAT),
                       MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTSTATUS)),
                       MaliRead(engine, MALI_GPU_IRQ_RAWSTAT),
                       MaliRead(engine, MALI_GPU_FAULTSTATUS), 0ull);
    InterlockedExchange(&engine->State, MaliEngineResetRequired);
    return STATUS_GRAPHICS_ALLOCATION_BUSY;
}

static BOOLEAN
MaliHasFault(const MALI_WDDM_ENGINE_STATE *engine)
{
    return (MaliRead(engine, MALI_MMU_IRQ_RAWSTAT) & GPU_AS0_MMU_FAULTS) ||
           (MaliRead(engine, MALI_GPU_IRQ_RAWSTAT) & GPU_CONTROL_FAULTS);
}

static VOID
MaliProgramJob(MALI_WDDM_ENGINE_STATE *engine, UINT slot, ULONG base, UINT64 address, UINT64 shaderMask)
{
    ULONG config = MALI_JS_CONFIG_START_MMU |
                   MALI_JS_CONFIG_START_FLUSH_CLEAN_INVALIDATE |
                   MALI_JS_CONFIG_END_FLUSH_CLEAN_INVALIDATE |
                   MALI_JS_CONFIG_THREAD_PRI(8);
    if (slot < RTL_NUMBER_OF(engine->JobChainFlag)) {
        if (engine->JobChainFlag[slot])
            config |= MALI_JS_CONFIG_JOB_CHAIN_FLAG;
        engine->JobChainFlag[slot] = !engine->JobChainFlag[slot];
    }
    MaliWrite64(engine, base + MALI_JS_HEAD_NEXT_LO, address);
    MaliWrite64(engine, base + MALI_JS_AFFINITY_NEXT_LO, shaderMask);
    MaliWrite(engine, base + MALI_JS_CONFIG_NEXT, config);
}

#ifdef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
static VOID
MaliProbePutAddress(PULONG words, UINT64 address)
{
    words[0] = (ULONG)address;
    words[1] = (ULONG)(address >> 32);
}

static VOID
MaliPrepareScanoutFill(PULONG page, UINT64 va, UINT64 outputVa)
{
    /* Valhall v9 fill from the native MT6789 D3DKMT compute proof. */
    static const UCHAR shader[] = {
        0x3c,0xc9,0xc0,0x11,0x01,0xc0,0xb4,0x00,0x7c,0xcf,0xc0,0x11,0x00,0xc1,0xb4,0x00,
        0x86,0x00,0x00,0x00,0x00,0xc2,0x91,0x00,0x87,0x00,0x00,0x00,0x00,0xc3,0x91,0x00,
        0x42,0x40,0x07,0x00,0x00,0xc0,0xab,0x01,0x8a,0x00,0x00,0x00,0x00,0xc2,0x91,0x00,
        0x8b,0x00,0x00,0x00,0x00,0xc3,0x91,0x00,0x88,0x00,0x00,0x00,0x00,0xc4,0x91,0x00,
        0x89,0x00,0x00,0x00,0x00,0xc5,0x91,0x00,0x42,0x00,0x00,0x00,0x00,0xc6,0x91,0x00,
        0x43,0x00,0x00,0x00,0x00,0xc7,0x91,0x00,0x40,0x00,0x00,0x38,0x08,0x44,0x61,0x78
    };
    PULONG job = page + 0x20;
    PULONG program = page + 0x80;

    RtlCopyMemory((PUCHAR)page + 0x300, shader, sizeof(shader));
    page[0] = 2;
    page[1] = 1;
    page[2] = 1;
    MaliProbePutAddress(page + 4, va + 0x500);
    MaliProbePutAddress(page + 6, outputVa);
    for (UINT index = 8; index < 12; ++index)
        page[index] = 0xc0ffee01u;
    page[0x11] = 0x1f;
    program[0] = 0x80000018u;
    program[1] = 0x1000;
    MaliProbePutAddress(program + 2, va + 0x300);
    job[4] = 0x00010008;
    job[8] = 0x1f;
    job[9] = 1;
    job[10] = 2;
    job[11] = 1;
    job[12] = 1;
    job[17] = 6;
    MaliProbePutAddress(job + 26, va + 0x200);
    MaliProbePutAddress(job + 28, va + 0x40);
    MaliProbePutAddress(job + 30, va);
}

/* StartDevice exclusively owns the GPU, with its worker and IRQs stopped.
 * The caller retains both common buffers until it has powered down the GPU. */
NTSTATUS
MaliWddmRenderScanoutProbe(MTK_WDDM_DEVICE_EXTENSION *adapter, PVOID gpuPages,
                          UINT64 gpuPagesAddress, volatile ULONG *pixels,
                          UINT64 outputAddress, ULONG *verifiedWords)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    const MALI_AS0_IO as0 = {engine, MaliAsRead, MaliAsWrite, MaliAsStall, 2000};
    const UINT64 va = 0x10000u; /* Both pages fit in one four-level table path. */
    const UINT slot = adapter->Adapter.pSocDesc->Engines[MTK_WDDM_ENGINE_COMPUTE].JobSlot;
    if (!engine->Registers || slot >= MALI_JOB_SLOT_MAX ||
        !MaliPteAddressValid(gpuPagesAddress + MALI_DIRECT_PROBE_GPU_BYTES - PAGE_SIZE) ||
        !MaliPteAddressValid(outputAddress))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    const ULONG present = MaliRead(engine, MALI_JS_PRESENT);
    const ULONG shaderMask = MaliRead(engine, GPU_SHADER_READY);
    if ((present & ~0xffffu) || !(present & (1u << slot)) || !shaderMask ||
        shaderMask == MAXULONG || MaliRead(engine, MALI_JOB_IRQ_MASK) != 0)
        return STATUS_DEVICE_NOT_READY;

    const ULONG presentMask = present | (present << 16);
    MaliWrite(engine, MALI_JOB_IRQ_CLEAR, presentMask);
    if (((MaliRead(engine, MALI_JOB_IRQ_JS_STATE) |
          MaliRead(engine, MALI_JOB_IRQ_RAWSTAT)) & presentMask) || MaliHasFault(engine))
        return STATUS_DEVICE_BUSY;

    for (UINT level = 0; level < 4; ++level) {
        UINT64 *table = (UINT64 *)((PUCHAR)gpuPages + level * PAGE_SIZE);
        for (UINT entry = 0; entry < PAGE_SIZE / sizeof(*table); ++entry)
            table[entry] = MALI_PTE_INVALID;
        if (level < 3) {
            table[0] = MaliPteEncodeTable(gpuPagesAddress + (level + 1u) * PAGE_SIZE);
        } else {
            const UINT index = (UINT)(va / PAGE_SIZE);
            table[index] = MaliPteEncodePage(gpuPagesAddress + 4u * PAGE_SIZE, 0, 0);
            table[index + 1u] = MaliPteEncodePage(outputAddress, 0, 1);
        }
    }

    PULONG descriptor = (PULONG)((PUCHAR)gpuPages + 4u * PAGE_SIZE);
    MaliPrepareScanoutFill(descriptor, va, va + PAGE_SIZE);
    const ULONG words = 256;
    for (ULONG index = 0; index < words; ++index) {
        if (pixels[index] != 0)
            return STATUS_DEVICE_DATA_ERROR;
    }
    KeMemoryBarrier();

    if (!MaliAs0Switch(&as0, gpuPagesAddress, MALI_AS0_CACHE_DEFAULT, MALI_AS0_NONCOHERENT_4K))
        return STATUS_IO_DEVICE_ERROR;

    const ULONG base = MALI_JOB_SLOT_BASE + slot * MALI_JOB_SLOT_STRIDE;
    const ULONG done = MALI_JOB_IRQ_SLOT_DONE(slot);
    const ULONG error = MALI_JOB_IRQ_SLOT_ERROR(slot);
    MaliProgramJob(engine, slot, base, va + 0x80u, shaderMask);
    MaliWrite(engine, base + MALI_JS_COMMAND_NEXT, MALI_JS_COMMAND_START);
    for (UINT attempt = 0; attempt < 1000; ++attempt) {
        const ULONG irq = MaliRead(engine, MALI_JOB_IRQ_RAWSTAT);
        if (irq == MAXULONG || (irq & error) || MaliHasFault(engine))
            return STATUS_IO_DEVICE_ERROR;
        if (irq & done) {
            MaliWrite(engine, MALI_JOB_IRQ_CLEAR, done);
            if ((MaliRead(engine, MALI_JOB_IRQ_JS_STATE) & presentMask) ||
                MaliRead(engine, base + MALI_JS_STATUS) != MALI_JS_STATUS_NO_EXCEPTION)
                return STATUS_IO_DEVICE_ERROR;
            KeMemoryBarrier();
            while (*verifiedWords < words && pixels[*verifiedWords] == 0xc0ffee01u)
                ++*verifiedWords;
            return *verifiedWords == words ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
        }
        KeStallExecutionProcessor(10);
    }
    return STATUS_IO_TIMEOUT;
}
#endif

typedef struct _MALI_TIMEOUT_SNAPSHOT {
    const MALI_WDDM_ENGINE_STATE *Engine;
    MALI_WDDM_TDR_INFO *Info;
} MALI_TIMEOUT_SNAPSHOT;

static BOOLEAN
MaliReadTimeoutState(PVOID context)
{
    const MALI_TIMEOUT_SNAPSHOT *snapshot = context;
    const MALI_WDDM_ENGINE_STATE *engine = snapshot->Engine;
    MALI_WDDM_TDR_INFO *info = snapshot->Info;

    info->EngineState = engine->State;
    info->ActiveNode = engine->ActiveNode;
    info->ActiveSlot = engine->ActiveSlot;
    info->ActiveFence = engine->ActiveFence;
    info->CompletedFence[0] = engine->CompletedFence[0];
    info->CompletedFence[1] = engine->CompletedFence[1];
    if (!engine->Registers)
        return FALSE;

    info->JobIrqRaw = MaliRead(engine, MALI_JOB_IRQ_RAWSTAT);
    info->JobIrqMask = MaliRead(engine, MALI_JOB_IRQ_MASK);
    info->MmuIrqRaw = MaliRead(engine, MALI_MMU_IRQ_RAWSTAT);
    info->GpuIrqRaw = MaliRead(engine, MALI_GPU_IRQ_RAWSTAT);
    if (info->JobIrqRaw == MAXULONG || info->JobIrqMask == MAXULONG ||
        info->MmuIrqRaw == MAXULONG || info->GpuIrqRaw == MAXULONG)
        return FALSE;

    if (info->EngineState == MaliEngineRunning && info->ActiveSlot < MALI_JOB_SLOT_MAX)
        info->SlotStatus = MaliRead(engine, MALI_JOB_SLOT_BASE +
                                    info->ActiveSlot * MALI_JOB_SLOT_STRIDE + MALI_JS_STATUS);
    if (info->MmuIrqRaw & GPU_AS0_MMU_FAULTS)
        info->MmuFaultStatus = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTSTATUS));
    if (info->GpuIrqRaw & GPU_CONTROL_FAULTS)
        info->GpuFaultStatus = MaliRead(engine, MALI_GPU_FAULTSTATUS);
    return TRUE;
}

VOID
MaliWddmCaptureTimeout(MTK_WDDM_DEVICE_EXTENSION *adapter, MALI_WDDM_TDR_INFO *info)
{
    const DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    MALI_TIMEOUT_SNAPSHOT snapshot = {&adapter->Engine, info};
    BOOLEAN sampled = FALSE;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;

    RtlZeroMemory(info, sizeof(*info));
    info->Magic = MALI_WDDM_TDR_MAGIC;
    info->Version = MALI_WDDM_TDR_VERSION;
    if (dxgk->DxgkCbSynchronizeExecution) {
        status = dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, MaliReadTimeoutState,
                                                   &snapshot, 0, &sampled);
        if (NT_SUCCESS(status) && !sampled)
            status = STATUS_DEVICE_NOT_READY;
    }
    info->RegisterStatus = status;
}

typedef struct _MALI_START_JOB {
    MALI_WDDM_ENGINE_STATE *Engine;
    const MALI_WDDM_JOB *SourceJob;
    UINT64 Address;
    UINT64 FragmentAddress;
    UINT64 ShaderMask;
    UINT Node;
    UINT Slot;
    UINT FragmentSlot;
    UINT TilerSlot;
    UINT Fence;
    BOOLEAN DesktopCompositor;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    UINT32 PresentCount;
    BOOLEAN InternalScale;
    UINT32 ScaleShadowIdx;
    LONG ScaleSeq;
    UINT64 ScaleSourcePa;
    BOOLEAN ScaleFlipOnNextVSync;
    BOOLEAN InternalCapture;
    UINT32 CaptureSlot;
#endif
} MALI_START_JOB;

static BOOLEAN
MaliStartJob(PVOID context)
{
    const MALI_START_JOB *job = context;
    MALI_WDDM_ENGINE_STATE *engine = job->Engine;
    ULONG mask = MALI_JOB_IRQ_SLOT_DONE(job->Slot) | MALI_JOB_IRQ_SLOT_ERROR(job->Slot);
    ULONG base = MALI_JOB_SLOT_BASE + job->Slot * MALI_JOB_SLOT_STRIDE;

    if (MaliHasFault(engine) || MaliRead(engine, MALI_JOB_IRQ_MASK) != 0)
        return FALSE;
    MaliWrite(engine, MALI_JOB_IRQ_CLEAR, mask);
    if ((MaliRead(engine, MALI_JOB_IRQ_JS_STATE) | MaliRead(engine, MALI_JOB_IRQ_RAWSTAT)) & mask)
        return FALSE;

    MaliProgramJob(engine, job->Slot, base, job->Address, job->ShaderMask);
    engine->ActiveNode = job->Node;
    engine->ActiveSlot = job->Slot;
    engine->ActiveFence = job->Fence;
    engine->ActiveJobAddr = job->Address;
    engine->ActiveDesktopCompositor = job->DesktopCompositor;
    engine->PendingFragmentAddr = job->FragmentAddress;
    engine->PendingFragmentSlot = job->FragmentSlot;
    engine->ActiveTilerSlot = job->TilerSlot;
    if (job->SourceJob && job->SourceJob->BatchCount > 1u &&
        job->SourceJob->BatchCount <= MALI_WDDM_RENDER_PAIR_BATCH_MAX) {
        engine->ActiveBatchCount = job->SourceJob->BatchCount;
        engine->ActiveBatchIndex = 1u;
        RtlCopyMemory(engine->ActiveBatchPairs, job->SourceJob->BatchPairs,
                      job->SourceJob->BatchCount * sizeof(engine->ActiveBatchPairs[0]));
    } else {
        engine->ActiveBatchCount = 0u;
        engine->ActiveBatchIndex = 0u;
    }
    engine->ActiveShaderMask = job->ShaderMask;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    engine->ActivePresentCount = job->PresentCount;
    engine->ActiveInternalScale = job->InternalScale;
    engine->ActiveScaleShadowIdx = job->ScaleShadowIdx;
    engine->ActiveScaleSeq = job->ScaleSeq;
    engine->ActiveScaleSourcePa = job->ScaleSourcePa;
    engine->ActiveScaleFlipOnNextVSync = job->ScaleFlipOnNextVSync;
    engine->ActiveInternalCapture = job->InternalCapture;
    engine->ActiveCaptureSlot = job->CaptureSlot;
#endif
    InterlockedExchange(&engine->State, MaliEngineRunning);
    MaliWrite(engine, MALI_MMU_IRQ_CLEAR, GPU_AS0_MMU_FAULTS);
    MaliWrite(engine, MALI_MMU_IRQ_MASK, GPU_AS0_MMU_FAULTS);
    MaliWrite(engine, MALI_JOB_IRQ_MASK, mask);
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
    MaliLoadStart(&engine->Load, KeQueryPerformanceCounter(NULL).QuadPart);
    InterlockedExchange64(&engine->PreparingQueuedQpc, 0);
#endif
    MaliWrite(engine, base + MALI_JS_COMMAND_NEXT, MALI_JS_COMMAND_START);
    return TRUE;
}

static BOOLEAN
MaliPrepareJobRoot(MALI_WDDM_ENGINE_STATE *engine, const MALI_AS0_IO *as0,
                   UINT64 root, UINT64 pagingSource)
{
    BOOLEAN retain = root && root == engine->LoadedRoot && !pagingSource;
#ifdef MALI_WDDM_PAGING_COPY
    retain = retain && !engine->PagingSourceRoot;
#endif
    /* The powered owner programs one fixed AS configuration. Check that
     * hardware still holds the tracked root before reusing it. Flush memory
     * and translations even when the address-space registers can stay put. */
    retain = retain &&
             as0->Read(as0->Context, MALI_AS0_TRANSTAB) == (UINT32)root &&
             as0->Read(as0->Context, MALI_AS0_TRANSTAB + sizeof(UINT32)) == (UINT32)(root >> 32);
    BOOLEAN ready = FALSE;
    if (root) {
        if (retain && !InterlockedCompareExchange(&engine->PageTableDirty, 0, 0)) {
            /* Same process root and no page-table update since last job.
             * MaliProgramJob already sets START/END_FLUSH_CLEAN_INVALIDATE. */
            ready = TRUE;
        } else if (retain) {
            ready = MaliAs0FlushAll(as0);
            if (ready)
                InterlockedExchange(&engine->PageTableDirty, FALSE);
        } else {
            ready = MaliAs0Switch(as0, root, MALI_AS0_CACHE_DEFAULT, MALI_AS0_NONCOHERENT_4K);
            if (ready)
                InterlockedExchange(&engine->PageTableDirty, FALSE);
        }
    }
    engine->LoadedRoot = ready ? root : 0;
#ifdef MALI_WDDM_PAGING_COPY
    engine->PagingSourceRoot = ready ? pagingSource : 0;
#endif
    return ready;
}

typedef enum {
    MaliJobStarted,
    MaliJobStartRejected,
    MaliJobStartUnconfirmed
} MALI_JOB_START_RESULT;

static BOOLEAN
MaliJobSlotsIdle(MALI_WDDM_ENGINE_STATE *engine, ULONG present)
{
    const ULONG presentMask = present | (present << 16);
    if (MaliRead(engine, MALI_JOB_IRQ_MASK) != 0)
        return FALSE;
    MaliWrite(engine, MALI_JOB_IRQ_CLEAR, presentMask);
    return (MaliRead(engine, MALI_JOB_IRQ_JS_STATE) & presentMask) == 0;
}

#ifdef MALI_WDDM_MT6789_DVFS
/* The caller holds SubmitMutex and has verified that the powered GPU uses MFGPLL. */
BOOLEAN
MaliWddmClockSlotsIdle(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    const ULONG present = MaliRead(engine, MALI_JS_PRESENT);
    return present && !(present & ~0xffffu) && !MaliHasFault(engine) &&
           MaliJobSlotsIdle(engine, present);
}
#endif

static MALI_JOB_START_RESULT
MaliStartHardwareJob(MTK_WDDM_DEVICE_EXTENSION *adapter, const MALI_WDDM_JOB *queued)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    const DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    const MTK_WDDM_SOC_DESC *soc = adapter->Adapter.pSocDesc;
    const MALI_AS0_IO as0 = {engine, MaliAsRead, MaliAsWrite, MaliAsStall, 2000};
    MALI_START_JOB job = {0};
    BOOLEAN started = FALSE;
    ULONG present;
    UINT64 root = queued->Root;
    UINT64 pagingSource = 0;

    job.Engine = engine;
    job.SourceJob = queued;
    job.Address = queued->Address;
    job.Node = queued->Node;
    job.Slot = soc->Engines[job.Node].JobSlot;
    job.TilerSlot = soc->Engines[1].JobSlot;
    job.FragmentSlot = soc->Engines[0].JobSlot;
    job.Fence = queued->Fence;
    job.DesktopCompositor = queued->DesktopCompositor;
    if (queued->BatchCount > 0u) {
        const MALI_WDDM_RENDER_PAIR_ENTRY *first = &queued->BatchPairs[0];
        if (first->TilerAddress) {
            job.Slot = soc->Engines[1].JobSlot;
            job.Address = first->TilerAddress;
            job.FragmentAddress = first->FragmentAddress;
        } else {
            job.Slot = soc->Engines[0].JobSlot;
            job.Address = first->FragmentAddress;
            job.FragmentAddress = 0ull;
        }
    } else if (queued->FragmentAddress) {
        job.Slot = soc->Engines[1].JobSlot;
        job.FragmentAddress = queued->FragmentAddress;
    }
#ifdef MALI_WDDM_PAGING_COPY
    if (queued->Copy.Bytes) {
        /* Windows owns the paging fence on node 0. The GPU executes
         * the actual copy on the physical compute job slot. */
        job.Slot = soc->Engines[1].JobSlot;
        if (!MaliWddmPreparePagingCopy(adapter, &queued->Copy, &job.Address, &root))
            return MaliJobStartRejected;
        pagingSource = queued->Copy.Root;
    }
#endif
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (queued->Present.Signature == MALI_PRESENT_PACKET_SIGNATURE) {
        job.Slot = soc->Engines[1].JobSlot;
        if (!MaliWddmPreparePresentCopy(adapter, queued->PresentProcess, queued->Root,
                                        &queued->Present, &job.Address, &root)) {
            MaliRecordJobFault(engine, 14u, job.Node, job.Slot, job.Fence,
                               queued->Present.SourceVa, queued->Root,
                               queued->Present.Pass.Count, (UINT32)queued->Present.DestPa,
                               0u, 0u, 0u, 0u, queued->Present.DestPa);
            return MaliJobStartRejected;
        }
        pagingSource = queued->Root;
        job.PresentCount = queued->Present.Pass.Count;
    }
#endif
    if (job.Slot >= MALI_JOB_SLOT_MAX ||
        ((job.FragmentAddress || queued->BatchCount > 0u) &&
         (job.FragmentSlot >= MALI_JOB_SLOT_MAX || job.TilerSlot >= MALI_JOB_SLOT_MAX)))
        return MaliJobStartRejected;

    present = MaliRead(engine, MALI_JS_PRESENT);
    job.ShaderMask = MaliRead(engine, GPU_SHADER_READY);
    if ((present & ~0xffffu) || !(present & (1u << job.Slot)) ||
        ((job.FragmentAddress || queued->BatchCount > 0u) &&
         (!(present & (1u << job.FragmentSlot)) || !(present & (1u << job.TilerSlot)))) ||
        !job.ShaderMask || job.ShaderMask == MAXULONG)
        return MaliJobStartRejected;

    /* IRQ_CLEAR snapshots both running and next-pending job slots. The
     * backend owns the GPU and requires every slot idle before evicting AS0. */
    if (!MaliJobSlotsIdle(engine, present))
        return MaliJobStartUnconfirmed;
    if (MaliHasFault(engine) || !MaliPrepareJobRoot(engine, &as0, root, pagingSource)) {
        MaliRecordJobFault(engine, 11u, job.Node, job.Slot, job.Fence, job.Address, root,
                           (UINT32)job.ShaderMask, MaliRead(engine, MALI_JOB_IRQ_RAWSTAT),
                           MaliRead(engine, MALI_MMU_IRQ_RAWSTAT),
                           MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTSTATUS)),
                           MaliRead(engine, MALI_GPU_IRQ_RAWSTAT),
                           MaliRead(engine, MALI_GPU_FAULTSTATUS), 0ull);
        return MaliJobStartRejected;
    }
    engine->ActiveRoot = root;

    const NTSTATUS status = dxgk->DxgkCbSynchronizeExecution(
        dxgk->DeviceHandle, MaliStartJob, &job, 0, &started);
    if (!NT_SUCCESS(status)) {
        MaliRecordJobFault(engine, 12u, job.Node, job.Slot, job.Fence, job.Address, root,
                           (UINT32)status, MaliRead(engine, MALI_JOB_IRQ_RAWSTAT),
                           MaliRead(engine, MALI_MMU_IRQ_RAWSTAT), 0u,
                           MaliRead(engine, MALI_GPU_IRQ_RAWSTAT), 0u, 0ull);
        return MaliJobStartUnconfirmed;
    }
    if (!started) {
        MaliRecordJobFault(engine, 13u, job.Node, job.Slot, job.Fence, job.Address, root,
                           MaliRead(engine, MALI_JOB_IRQ_MASK),
                           MaliRead(engine, MALI_JOB_IRQ_JS_STATE),
                           MaliRead(engine, MALI_MMU_IRQ_RAWSTAT),
                           MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTSTATUS)),
                           MaliRead(engine, MALI_GPU_IRQ_RAWSTAT),
                           MaliRead(engine, MALI_GPU_FAULTSTATUS), 0ull);
        return MaliJobStartRejected;
    }
    return MaliJobStarted;
}

static VOID MaliDrainQueueLocked(MTK_WDDM_DEVICE_EXTENSION *adapter);

static NTSTATUS
MaliQueueJob(MTK_WDDM_DEVICE_EXTENSION *adapter, const MALI_WDDM_JOB *job)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    KIRQL oldIrql;
    NTSTATUS status = STATUS_SUCCESS;

    KeAcquireSpinLock(&engine->QueueLock, &oldIrql);
    if (!engine->Registers || engine->StopWorker) {
        status = STATUS_DEVICE_NOT_READY;
    } else if (engine->PendingCount == RTL_NUMBER_OF(engine->Pending)) {
        status = STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE;
    } else {
        engine->Pending[engine->PendingCount] = *job;
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
        if (!job->SkipHardware) {
            engine->Pending[engine->PendingCount].QueuedQpc = KeQueryPerformanceCounter(NULL).QuadPart;
#ifdef MALI_WDDM_MT6789_DVFS
            InterlockedIncrement(&engine->HardwareAdmissions);
#endif
        }
#endif
        ++engine->PendingCount;
        /* Never synchronously notify interrupts or acquire SubmitMutex inside
         * DxgkDdiSubmitCommandVirtual (dxgmms2 holds VidSch locks); wake the
         * dedicated A76 RT worker immediately with IO_VIDEO_INCREMENT boost. */
        KeSetEvent(&engine->WakeWorker, IO_VIDEO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&engine->QueueLock, oldIrql);
    return status;
}

static BOOLEAN
MaliTakeJob(MALI_WDDM_ENGINE_STATE *engine, MALI_WDDM_JOB *job)
{
    KIRQL oldIrql;
    BOOLEAN available;

    KeAcquireSpinLock(&engine->QueueLock, &oldIrql);
    available = engine->PendingCount != 0;
    if (available) {
        *job = engine->Pending[0];
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
        if (!job->SkipHardware)
            InterlockedExchange64(&engine->PreparingQueuedQpc, job->QueuedQpc);
#endif
        --engine->PendingCount;
        RtlMoveMemory(engine->Pending, engine->Pending + 1,
                      engine->PendingCount * sizeof(engine->Pending[0]));
    }
    KeReleaseSpinLock(&engine->QueueLock, oldIrql);
    return available;
}

static VOID
MaliClearQueue(MALI_WDDM_ENGINE_STATE *engine)
{
    KIRQL oldIrql;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    MTK_WDDM_PROCESS *toRelease[MALI_WDDM_PENDING_JOBS];
    UINT releaseCount = 0;
#endif

    KeAcquireSpinLock(&engine->QueueLock, &oldIrql);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    for (UINT i = 0; i < engine->PendingCount; ++i) {
        if (engine->Pending[i].PresentProcess)
            toRelease[releaseCount++] = (MTK_WDDM_PROCESS *)engine->Pending[i].PresentProcess;
    }
#endif
    engine->PendingCount = 0;
    InterlockedExchange(&engine->NextReady, 0);
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
    InterlockedExchange64(&engine->PreparingQueuedQpc, 0);
#endif
    KeReleaseSpinLock(&engine->QueueLock, oldIrql);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    for (UINT i = 0; i < releaseCount; ++i)
        MaliWddmReleaseProcessHandle(toRelease[i]);
#endif
}

NTSTATUS
MaliWddmSubmitFence(MTK_WDDM_DEVICE_EXTENSION *adapter, UINT node, UINT fence)
{
    const MALI_WDDM_JOB job = {.Node = node, .Fence = fence, .SkipHardware = TRUE};

    return MaliQueueJob(adapter, &job);
}

#ifdef MALI_WDDM_PAGING_COPY
NTSTATUS
MaliWddmSubmitPagingCopy(MTK_WDDM_DEVICE_EXTENSION *adapter, UINT node, UINT fence,
                        const MALI_WDDM_COPY_PACKET *copy)
{
    const MALI_WDDM_JOB job = {.Node = node, .Fence = fence, .Copy = *copy};

    return MaliQueueJob(adapter, &job);
}
#endif

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
NTSTATUS
MaliWddmSubmitPresentCopy(MTK_WDDM_DEVICE_EXTENSION *adapter,
                          UINT node, UINT fence, UINT64 root,
                          MTK_WDDM_PROCESS *process, BOOLEAN desktopCompositor,
                          const MALI_WDDM_PRESENT_PACKET *packet)
{
    if (!adapter || !root || !process || !packet ||
        packet->Signature != MALI_PRESENT_PACKET_SIGNATURE)
        return STATUS_INVALID_PARAMETER;

    MaliWddmReferenceProcess(process);
    MALI_WDDM_JOB job = {0};
    job.Root = root;
    job.Node = node;
    job.Fence = fence;
    job.DesktopCompositor = desktopCompositor;
    job.PresentProcess = process;
    job.Present = *packet;

    InterlockedIncrement((volatile LONG *)&adapter->Engine.JobDiag.JobsQueued);
    const NTSTATUS status = MaliQueueJob(adapter, &job);
    if (!NT_SUCCESS(status))
        MaliWddmReleaseProcessHandle(process);
    return status;
}
#endif

NTSTATUS
MaliWddmSubmitHardwareJob(MTK_WDDM_DEVICE_EXTENSION *adapter,
                         const DXGKARG_SUBMITCOMMANDVIRTUAL *args,
                         UINT64 root, BOOLEAN desktopCompositor)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    DXGK_SUBMITCOMMANDFLAGS flags = args->Flags;
    MALI_WDDM_JOB job = {
        .Address = args->DmaBufferVirtualAddress, .Root = root,
        .Node = args->NodeOrdinal, .Fence = args->SubmissionFenceId
    };

    job.SkipHardware = !!(flags.NullRendering || flags.ContextSwitch);
    job.DesktopCompositor = desktopCompositor && !job.SkipHardware && job.Node == MTK_WDDM_NODE_3D;
    flags.NullRendering = flags.ContextSwitch = flags.Resubmission = 0;
    if (flags.Value || (!job.SkipHardware &&
        (!root || !MaliPteAddressValid(root) || !job.Address ||
         args->DmaBufferSize < GPU_JOB_DESCRIPTOR_HEADER ||
         (job.Address & (GPU_JOB_DESCRIPTOR_ALIGNMENT - 1)) ||
         job.Address > GPU_VA_LIMIT - args->DmaBufferSize)))
        return STATUS_INVALID_PARAMETER;

    if (!job.SkipHardware &&
        args->DmaBufferUmdPrivateDataSize == sizeof(MALI_WDDM_RENDER_PAIR_BATCH_CMD) &&
        args->DmaBufferPrivateDataSize >= sizeof(MALI_WDDM_RENDER_PAIR_BATCH_CMD) &&
        args->pDmaBufferPrivateData != NULL) {
        MALI_WDDM_RENDER_PAIR_BATCH_CMD batch;
        RtlCopyMemory(&batch, args->pDmaBufferPrivateData, sizeof(batch));
        if (batch.Magic == MALI_WDDM_RENDER_PAIR_BATCH_MAGIC &&
            batch.Version == MALI_WDDM_RENDER_PAIR_BATCH_VERSION) {
            if (args->NodeOrdinal != MTK_WDDM_NODE_3D ||
                batch.Count == 0u || batch.Count > MALI_WDDM_RENDER_PAIR_BATCH_MAX)
                return STATUS_INVALID_PARAMETER;
            for (UINT32 i = 0u; i < batch.Count; ++i) {
                const UINT64 tAddr = batch.Pairs[i].TilerAddress;
                const UINT64 fAddr = batch.Pairs[i].FragmentAddress;
                if (!tAddr && !fAddr)
                    return STATUS_INVALID_PARAMETER;
                if (tAddr && ((tAddr & (GPU_JOB_DESCRIPTOR_ALIGNMENT - 1)) ||
                              tAddr > GPU_VA_LIMIT - GPU_JOB_DESCRIPTOR_HEADER))
                    return STATUS_INVALID_PARAMETER;
                if (fAddr && ((fAddr & (GPU_JOB_DESCRIPTOR_ALIGNMENT - 1)) ||
                              fAddr > GPU_VA_LIMIT - GPU_JOB_DESCRIPTOR_HEADER))
                    return STATUS_INVALID_PARAMETER;
            }
            job.BatchCount = batch.Count;
            RtlCopyMemory(job.BatchPairs, batch.Pairs, batch.Count * sizeof(job.BatchPairs[0]));
            if (batch.Pairs[0].TilerAddress) {
                job.Address = batch.Pairs[0].TilerAddress;
                job.FragmentAddress = batch.Pairs[0].FragmentAddress;
            } else {
                job.Address = batch.Pairs[0].FragmentAddress;
                job.FragmentAddress = 0ull;
            }
        }
    } else if (!job.SkipHardware &&
        args->DmaBufferUmdPrivateDataSize == sizeof(MALI_WDDM_RENDER_PAIR_CMD) &&
        args->DmaBufferPrivateDataSize >= sizeof(MALI_WDDM_RENDER_PAIR_CMD) &&
        args->pDmaBufferPrivateData != NULL) {
        MALI_WDDM_RENDER_PAIR_CMD pair;
        RtlCopyMemory(&pair, args->pDmaBufferPrivateData, sizeof(pair));
        if (pair.Magic == MALI_WDDM_RENDER_PAIR_CMD_MAGIC &&
            pair.Version == MALI_WDDM_RENDER_PAIR_CMD_VERSION) {
            if (args->NodeOrdinal != MTK_WDDM_NODE_3D || !pair.FragmentAddress ||
                (pair.FragmentAddress & (GPU_JOB_DESCRIPTOR_ALIGNMENT - 1)) ||
                pair.FragmentAddress > GPU_VA_LIMIT - GPU_JOB_DESCRIPTOR_HEADER)
                return STATUS_INVALID_PARAMETER;
            job.FragmentAddress = pair.FragmentAddress;
        }
    }

    if (!job.SkipHardware)
        InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsQueued);
    return MaliQueueJob(adapter, &job);
}

typedef struct _MALI_FENCE_NOTIFICATION {
    MTK_WDDM_DEVICE_EXTENSION *Adapter;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;
} MALI_FENCE_NOTIFICATION;

static VOID
MaliSetJobFault(DXGKARGCB_NOTIFY_INTERRUPT_DATA *data, UINT node, UINT fence,
                UINT64 virtualAddress, UINT deviceCode)
{
    /* AS0 is shared by both scheduler nodes. Recovery resets the adapter. */
    data->InterruptType = DXGK_INTERRUPT_DMA_PAGE_FAULTED;
    data->DmaPageFaulted.FaultedFenceId = fence;
    /* WDK UNKNOWN sentinels for the per-draw sequence and bind table. */
    data->DmaPageFaulted.FaultedPrimitiveAPISequenceNumber = MAXUINT64;
    data->DmaPageFaulted.FaultedPipelineStage = DXGK_RENDER_PIPELINE_STAGE_UNKNOWN;
    data->DmaPageFaulted.FaultedBindTableEntry = MAXUINT32;
    data->DmaPageFaulted.PageFaultFlags = DXGK_PAGE_FAULT_ADAPTER_RESET_REQUIRED;
    data->DmaPageFaulted.FaultedVirtualAddress = virtualAddress;
    data->DmaPageFaulted.NodeOrdinal = node;
    if (virtualAddress) {
        data->DmaPageFaulted.FaultErrorCode.GeneralErrorCode = DXGK_GENERAL_ERROR_PAGE_FAULT;
    } else {
        data->DmaPageFaulted.FaultErrorCode.IsDeviceSpecificCode = 1;
        data->DmaPageFaulted.FaultErrorCode.DeviceSpecificCode = deviceCode;
    }
}

static BOOLEAN
MaliNotifyFence(PVOID context)
{
    MALI_FENCE_NOTIFICATION *notification = context;
    const DXGKRNL_INTERFACE *dxgk = &notification->Adapter->DxgkInterface;

    if (notification->Data.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED) {
        const UINT node = notification->Data.DmaCompleted.NodeOrdinal;
        notification->Adapter->Engine.CompletedFence[node] = notification->Data.DmaCompleted.SubmissionFenceId;
    } else if (notification->Data.InterruptType == DXGK_INTERRUPT_DMA_PAGE_FAULTED) {
        const UINT node = notification->Data.DmaPageFaulted.NodeOrdinal;
        notification->Adapter->Engine.CompletedFence[node] = notification->Data.DmaPageFaulted.FaultedFenceId;
    }
    dxgk->DxgkCbNotifyInterrupt(dxgk->DeviceHandle, &notification->Data);
    dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
    return TRUE;
}

static BOOLEAN
MaliNotifyFromWorker(MALI_FENCE_NOTIFICATION *notification)
{
    const DXGKRNL_INTERFACE *dxgk = &notification->Adapter->DxgkInterface;
    BOOLEAN notified = FALSE;

    return NT_SUCCESS(dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, MaliNotifyFence,
                                                       notification, 0, &notified)) && notified;
}

/* Keep each node's fences in order while AS0 is shared by both job slots. */
static VOID
MaliProcessPreempts(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;

    for (UINT node = 0; node < adapter->EngineCount; ++node) {
        LONG64 preempt = InterlockedCompareExchange64(&engine->Preempt[node], 0, 0);
        MALI_FENCE_NOTIFICATION notify = {0};
        KIRQL oldIrql;
        UINT kept = 0;

        if (!preempt || (engine->State == MaliEngineRunning && engine->ActiveNode == node))
            continue;

        KeAcquireSpinLock(&engine->QueueLock, &oldIrql);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        MTK_WDDM_PROCESS *toRelease[MALI_WDDM_PENDING_JOBS];
        UINT releaseCount = 0;
#endif
        for (UINT i = 0; i < engine->PendingCount; ++i) {
            if (engine->Pending[i].Node != node)
                engine->Pending[kept++] = engine->Pending[i];
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
            else if (engine->Pending[i].PresentProcess)
                toRelease[releaseCount++] = (MTK_WDDM_PROCESS *)engine->Pending[i].PresentProcess;
#endif
        }
        engine->PendingCount = kept;
        KeReleaseSpinLock(&engine->QueueLock, oldIrql);
        if (InterlockedCompareExchange(&engine->NextReady, 0, 0) && engine->NextJob.Node == node)
            InterlockedExchange(&engine->NextReady, 0);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        for (UINT i = 0; i < releaseCount; ++i)
            MaliWddmReleaseProcessHandle(toRelease[i]);
#endif
        InterlockedCompareExchange64(&engine->Preempt[node], 0, preempt);
        notify.Adapter = adapter;
        notify.Data.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
        notify.Data.DmaPreempted.NodeOrdinal = node;
        notify.Data.DmaPreempted.PreemptionFenceId = (UINT)preempt;
        notify.Data.DmaPreempted.LastCompletedFenceId = engine->CompletedFence[node];
        if (!MaliNotifyFromWorker(&notify))
            InterlockedExchange(&engine->State, MaliEngineResetRequired);
    }
}

NTSTATUS APIENTRY
MaliWddmPreemptCommand(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_PREEMPTCOMMAND args)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = hAdapter;
    MALI_WDDM_ENGINE_STATE *engine;
    LONG64 fence;

    if (!adapter || args->EngineOrdinal || args->NodeOrdinal >= adapter->EngineCount)
        return STATUS_INVALID_PARAMETER;
    engine = &adapter->Engine;
    fence = (1ll << 32) | args->PreemptionFenceId;
    InterlockedExchange64(&engine->Preempt[args->NodeOrdinal], fence);
    KeSetEvent(&engine->WakeWorker, IO_VIDEO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

static VOID
MaliNotifyRejectedJob(MTK_WDDM_DEVICE_EXTENSION *adapter, const MALI_WDDM_JOB *job)
{
    MALI_FENCE_NOTIFICATION notify = {0};
    notify.Adapter = adapter;
    MaliSetJobFault(&notify.Data, job->Node, job->Fence, 0, MALI_WDDM_JOB_NOT_STARTED);
    MaliNotifyFromWorker(&notify);
}

/* Returns TRUE only when a software fence completed and the worker can
 * immediately advance the queue. A hardware job is retired by the ISR. */
static BOOLEAN
MaliDispatchQueuedJob(MTK_WDDM_DEVICE_EXTENSION *adapter, const MALI_WDDM_JOB *job)
{
    BOOLEAN rejected = FALSE;
    if (job->SkipHardware) {
        MALI_FENCE_NOTIFICATION notify = {0};
        notify.Adapter = adapter;
        notify.Data.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
        notify.Data.DmaCompleted.NodeOrdinal = job->Node;
        notify.Data.DmaCompleted.SubmissionFenceId = job->Fence;
        if (MaliNotifyFromWorker(&notify))
            return TRUE;
    } else {
        const MALI_JOB_START_RESULT result = MaliStartHardwareJob(adapter, job);
        if (result == MaliJobStarted)
            return FALSE;
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
        InterlockedExchange64(&adapter->Engine.PreparingQueuedQpc, 0);
#endif
        rejected = result == MaliJobStartRejected;
        InterlockedIncrement((volatile LONG *)&adapter->Engine.JobDiag.JobsRejected);
        if (adapter->Engine.JobDiag.LastFaultWhere == 0u) {
            MaliRecordJobFault(&adapter->Engine, rejected ? 1u : 2u, job->Node, 0u, job->Fence,
                               job->Address, job->Root, 0u,
                               MaliRead(&adapter->Engine, MALI_JOB_IRQ_RAWSTAT),
                               MaliRead(&adapter->Engine, MALI_MMU_IRQ_RAWSTAT), 0u,
                               MaliRead(&adapter->Engine, MALI_GPU_IRQ_RAWSTAT), 0u, 0ull);
        }
    }
    InterlockedExchange(&adapter->Engine.State, MaliEngineResetRequired);
    if (rejected)
        MaliNotifyRejectedJob(adapter, job);
    return FALSE;
}

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
static BOOLEAN
MaliStartPendingScaleJob(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_WDDM_SCANOUT *scanout = adapter->Scanout;
    if (!scanout || !scanout->Scale.Ready ||
        InterlockedCompareExchange(&scanout->Stopping, 0, 0) ||
        InterlockedCompareExchange(&scanout->DsiFrameFaulted, 0, 0))
        return FALSE;

    MALI_WDDM_SCANOUT_SCALE_STATE *scale = &scanout->Scale;
    const LONG reqSeq = InterlockedCompareExchange(&scale->RequestSeq, 0, 0);
    if (reqSeq == InterlockedCompareExchange(&scale->DispatchedSeq, 0, 0))
        return FALSE;

    while (InterlockedCompareExchange(&scale->PendingLock, 1, 0) != 0)
        YieldProcessor();
    const MTK_DISP_PRIMARY srcPrimary = scale->PendingSource;
    const D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling = scale->PendingScaling;
    const BOOLEAN flipOnNextVSync = scale->PendingFlipOnNextVSync;
    const LONG snappedSeq = InterlockedCompareExchange(&scale->RequestSeq, 0, 0);
    InterlockedExchange(&scale->PendingLock, 0);

    if (!srcPrimary.DisplayAddress || !srcPrimary.Width || !srcPrimary.Height) {
        InterlockedExchange(&scale->DispatchedSeq, snappedSeq);
        return FALSE;
    }

    const UINT64 curAddr = scanout->Present.Current.DisplayAddress;
    const UINT64 pendAddr = scanout->Present.Pending.DisplayAddress;
    const UINT32 first = 1u - (scale->LastQueuedShadowIdx & 1u);
    UINT32 chosen = 2u;
    if (scale->ShadowPrimary[first].DisplayAddress != curAddr &&
        scale->ShadowPrimary[first].DisplayAddress != pendAddr) {
        chosen = first;
    } else if (scale->ShadowPrimary[1u - first].DisplayAddress != curAddr &&
               scale->ShadowPrimary[1u - first].DisplayAddress != pendAddr) {
        chosen = 1u - first;
    }
    if (chosen >= 2u)
        return FALSE; /* Wait for next VSync DPC to retire one shadow slot. */

    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    const DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    const MTK_WDDM_SOC_DESC *soc = adapter->Adapter.pSocDesc;
    const MALI_AS0_IO as0 = {engine, MaliAsRead, MaliAsWrite, MaliAsStall, 2000};
    const UINT slot = soc->Engines[1].JobSlot;
    if (slot >= MALI_JOB_SLOT_MAX)
        return FALSE;

    const ULONG present = MaliRead(engine, MALI_JS_PRESENT);
    const ULONG shaderMask = MaliRead(engine, GPU_SHADER_READY);
    if ((present & ~0xffffu) || !(present & (1u << slot)) ||
        !shaderMask || shaderMask == MAXULONG || !MaliJobSlotsIdle(engine, present) ||
        MaliHasFault(engine))
        return FALSE;

    UINT64 jobAddr = 0;
    UINT64 rootAddr = 0;
    if (!MaliWddmPrepareScanoutScaleJob(adapter, &srcPrimary, scaling, chosen, &jobAddr, &rootAddr))
        return FALSE;

    /* Force AS0 reload on the next WDDM job by passing non-zero pagingSource. */
    if (!MaliPrepareJobRoot(engine, &as0, rootAddr, 1ull))
        return FALSE;
    engine->ActiveRoot = rootAddr;

    MALI_START_JOB job = {0};
    job.Engine = engine;
    job.Address = jobAddr;
    job.ShaderMask = shaderMask;
    job.Node = MTK_WDDM_NODE_COMPUTE;
    job.Slot = slot;
    job.Fence = 0u;
    job.DesktopCompositor = TRUE;
    job.InternalScale = TRUE;
    job.ScaleShadowIdx = chosen;
    job.ScaleSeq = snappedSeq;
    job.ScaleSourcePa = srcPrimary.DisplayAddress;
    job.ScaleFlipOnNextVSync = flipOnNextVSync;

    BOOLEAN started = FALSE;
    const NTSTATUS status = dxgk->DxgkCbSynchronizeExecution(
        dxgk->DeviceHandle, MaliStartJob, &job, 0, &started);
    if (NT_SUCCESS(status) && started) {
        InterlockedExchange(&scale->DispatchedSeq, snappedSeq);
        InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsQueued);
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN
MaliStartPendingCaptureJob(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter || !adapter->Capture.Ready)
        return FALSE;

    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    const DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    const MTK_WDDM_SOC_DESC *soc = adapter->Adapter.pSocDesc;
    const MALI_AS0_IO as0 = {engine, MaliAsRead, MaliAsWrite, MaliAsStall, 2000};
    const UINT slot = soc->Engines[1].JobSlot;
    if (slot >= MALI_JOB_SLOT_MAX)
        return FALSE;

    const ULONG present = MaliRead(engine, MALI_JS_PRESENT);
    const ULONG shaderMask = MaliRead(engine, GPU_SHADER_READY);
    if ((present & ~0xffffu) || !(present & (1u << slot)) ||
        !shaderMask || shaderMask == MAXULONG || !MaliJobSlotsIdle(engine, present) ||
        MaliHasFault(engine))
        return FALSE;

    UINT64 jobAddr = 0;
    UINT64 rootAddr = 0;
    UINT32 capSlot = 0;
    if (!MaliCaptureTryPrepareJob(&adapter->Capture, &jobAddr, &rootAddr, &capSlot))
        return FALSE;

    /* Force AS0 reload for capture PT and on next WDDM job. */
    if (!MaliPrepareJobRoot(engine, &as0, rootAddr, 1ull)) {
        MaliCaptureAbortJob(&adapter->Capture, capSlot);
        return FALSE;
    }
    engine->ActiveRoot = rootAddr;

    MALI_START_JOB job = {0};
    job.Engine = engine;
    job.Address = jobAddr;
    job.ShaderMask = shaderMask;
    job.Node = MTK_WDDM_NODE_COMPUTE;
    job.Slot = slot;
    job.Fence = 0u;
    job.DesktopCompositor = FALSE;
    job.InternalCapture = TRUE;
    job.CaptureSlot = capSlot;

    BOOLEAN started = FALSE;
    const NTSTATUS status = dxgk->DxgkCbSynchronizeExecution(
        dxgk->DeviceHandle, MaliStartJob, &job, 0, &started);
    if (NT_SUCCESS(status) && started) {
        InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsQueued);
        return TRUE;
    }
    MaliCaptureAbortJob(&adapter->Capture, capSlot);
    return FALSE;
}
#endif

typedef struct _MALI_PRESTAGE_JOB {
    MALI_WDDM_ENGINE_STATE *Engine;
    const MALI_WDDM_JOB *Job;
    UINT Slot;
    UINT FragmentSlot;
    UINT TilerSlot;
    UINT64 ShaderMask;
    UINT Outcome; /* 0=aborted, 1=staged while running, 2=engine went idle */
} MALI_PRESTAGE_JOB;

static BOOLEAN
MaliStageNextJobAtDirql(PVOID context)
{
    MALI_PRESTAGE_JOB *req = context;
    MALI_WDDM_ENGINE_STATE *engine = req->Engine;

    if (engine->NextReady ||
        engine->State == MaliEngineResetRequired ||
        engine->State == MaliEngineResetComplete) {
        req->Outcome = 0u;
        return FALSE;
    }
    engine->NextJob = *req->Job;
    engine->NextSlot = req->Slot;
    engine->NextFragmentSlot = req->FragmentSlot;
    engine->NextTilerSlot = req->TilerSlot;
    engine->NextShaderMask = req->ShaderMask;
    InterlockedExchange(&engine->NextReady, 1);
    req->Outcome = (engine->State == MaliEngineRunning) ? 1u : 2u;
    return TRUE;
}

static BOOLEAN
MaliCanPrestageSameRoot(const MTK_WDDM_DEVICE_EXTENSION *adapter, const MALI_WDDM_JOB *job)
{
    const MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;

    if (!job || job->SkipHardware || !job->Root || !engine->LoadedRoot ||
        job->Root != engine->LoadedRoot || job->Root != engine->ActiveRoot ||
        InterlockedCompareExchange((volatile LONG *)&engine->PageTableDirty, 0, 0) ||
        engine->StopWorker ||
        InterlockedCompareExchange((volatile LONG *)&engine->PagingWaitActive, 0, 0) ||
        InterlockedCompareExchange64((volatile LONG64 *)&engine->Preempt[0], 0, 0) ||
        InterlockedCompareExchange64((volatile LONG64 *)&engine->Preempt[1], 0, 0))
        return FALSE;
#ifdef MALI_WDDM_PAGING_COPY
    if (job->Copy.Bytes || engine->PagingSourceRoot)
        return FALSE;
#endif
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (job->Present.Signature == MALI_PRESENT_PACKET_SIGNATURE ||
        engine->ActiveInternalScale || engine->ActiveInternalCapture)
        return FALSE;
#endif
#ifdef MALI_WDDM_MT6789_DVFS
    if (adapter->Dvfs.Prepared.ToRate)
        return FALSE;
#endif
    return TRUE;
}

static BOOLEAN
MaliTryPrestageNextJob(MTK_WDDM_DEVICE_EXTENSION *adapter, BOOLEAN *wentIdle)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    const DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    const MTK_WDDM_SOC_DESC *soc = adapter->Adapter.pSocDesc;
    MALI_WDDM_JOB job;
    KIRQL oldIrql;
    BOOLEAN popped = FALSE;

    *wentIdle = FALSE;
    if (engine->StopWorker || engine->State != MaliEngineRunning ||
        InterlockedCompareExchange(&engine->NextReady, 0, 0))
        return FALSE;

    KeAcquireSpinLock(&engine->QueueLock, &oldIrql);
    if (engine->PendingCount != 0 && MaliCanPrestageSameRoot(adapter, &engine->Pending[0])) {
        job = engine->Pending[0];
        --engine->PendingCount;
        RtlMoveMemory(engine->Pending, engine->Pending + 1,
                      engine->PendingCount * sizeof(engine->Pending[0]));
        popped = TRUE;
    }
    KeReleaseSpinLock(&engine->QueueLock, oldIrql);
    if (!popped)
        return FALSE;

    UINT slot = soc->Engines[job.Node].JobSlot;
    UINT fragSlot = soc->Engines[0].JobSlot;
    UINT tilerSlot = soc->Engines[1].JobSlot;
    if (job.BatchCount > 0u) {
        slot = job.BatchPairs[0].TilerAddress ? tilerSlot : fragSlot;
    } else if (job.FragmentAddress) {
        slot = tilerSlot;
    }
    const ULONG present = MaliRead(engine, MALI_JS_PRESENT);
    const ULONG shaderMask = MaliRead(engine, GPU_SHADER_READY);
    if (slot >= MALI_JOB_SLOT_MAX ||
        ((job.FragmentAddress || job.BatchCount > 0u) &&
         (fragSlot >= MALI_JOB_SLOT_MAX || tilerSlot >= MALI_JOB_SLOT_MAX)) ||
        (present & ~0xffffu) || !(present & (1u << slot)) ||
        ((job.FragmentAddress || job.BatchCount > 0u) &&
         (!(present & (1u << fragSlot)) || !(present & (1u << tilerSlot)))) ||
        !shaderMask || shaderMask == MAXULONG) {
        /* Reject via standard idle path by putting into NextJob if idle, or reject now. */
        InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsRejected);
        InterlockedExchange(&engine->State, MaliEngineResetRequired);
        MaliNotifyRejectedJob(adapter, &job);
        return FALSE;
    }

    MALI_PRESTAGE_JOB req = {
        .Engine = engine,
        .Job = &job,
        .Slot = slot,
        .FragmentSlot = fragSlot,
        .TilerSlot = tilerSlot,
        .ShaderMask = shaderMask,
        .Outcome = 0u
    };
    BOOLEAN ok = FALSE;
    const NTSTATUS status = dxgk->DxgkCbSynchronizeExecution(
        dxgk->DeviceHandle, MaliStageNextJobAtDirql, &req, 0, &ok);
    if (!NT_SUCCESS(status) || !ok || req.Outcome == 0u) {
        InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsRejected);
        InterlockedExchange(&engine->State, MaliEngineResetRequired);
        MaliNotifyRejectedJob(adapter, &job);
        return FALSE;
    }
    if (req.Outcome == 2u)
        *wentIdle = TRUE;
    return TRUE;
}

static VOID
MaliDrainQueueLocked(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    if (!engine->Registers || engine->State == MaliEngineResetComplete)
        return;
    /* Even after a job fault or rejection (MaliEngineResetRequired), VidSch may
     * issue DxgkDdiPreemptCommand before calling ResetFromTimeout; acknowledge
     * pending preempts immediately so Windows never stalls 2s on Tdr:9. */
    if (engine->State == MaliEngineResetRequired) {
        MaliProcessPreempts(adapter);
        return;
    }
    /* Do not launch new hardware jobs while DXGK_OPERATION_FLUSH_TLB is draining
     * the GPU to idle; still acknowledge preempts so VidSch cannot stall. */
    if (InterlockedCompareExchange(&engine->PagingWaitActive, 0, 0)) {
        MaliProcessPreempts(adapter);
        return;
    }

    for (UINT pass = 0; pass < 2u; ++pass) {
        MALI_WDDM_JOB job;
        MaliProcessPreempts(adapter);
#ifdef MALI_WDDM_MT6789_DVFS
        if (engine->State == MaliEngineIdle)
            MaliMt6789DvfsCommitPrepared(adapter);
#endif
        if (!engine->StopWorker && engine->State == MaliEngineIdle &&
            InterlockedCompareExchange(&engine->NextReady, 0, 0)) {
            job = engine->NextJob;
            InterlockedExchange(&engine->NextReady, 0);
            (VOID)MaliDispatchQueuedJob(adapter, &job);
        }
        while (!engine->StopWorker && engine->State == MaliEngineIdle &&
               MaliTakeJob(engine, &job)) {
            const BOOLEAN advance = MaliDispatchQueuedJob(adapter, &job);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
            if (job.PresentProcess)
                MaliWddmReleaseProcessHandle((MTK_WDDM_PROCESS *)job.PresentProcess);
#endif
            if (!advance)
                break;
        }
        BOOLEAN wentIdle = FALSE;
        if (!engine->StopWorker && engine->State == MaliEngineRunning) {
            (VOID)MaliTryPrestageNextJob(adapter, &wentIdle);
            if (wentIdle)
                continue;
        }
        break;
    }
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (!engine->StopWorker && engine->State == MaliEngineIdle) {
        if (!MaliStartPendingScaleJob(adapter) && engine->State == MaliEngineIdle)
            (VOID)MaliStartPendingCaptureJob(adapter);
    }
#endif
}

static VOID
MaliEngineWorker(PVOID context)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = context;
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;

    /* Run GPU job dispatcher above normal user-mode threads and prefer the
     * top big cluster cores (CPUs 6-7 on 8-core big.LITTLE) so high-rate
     * DWM Acrylic & gaming bursts never stall behind background A55 work. */
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 2);
    if (KeQueryActiveProcessorCountEx(0) >= 8u) {
        GROUP_AFFINITY aff = {0};
        aff.Mask = ((KAFFINITY)1u << 6) | ((KAFFINITY)1u << 7);
        aff.Group = 0;
        KeSetSystemGroupAffinityThread(&aff, NULL);
    }

    for (;;) {
        KeWaitForSingleObject(&engine->WakeWorker, Executive, KernelMode, FALSE, NULL);
        if (engine->StopWorker)
            break;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (adapter->Scanout && adapter->Scanout->Scale.Ready &&
            InterlockedCompareExchange(&adapter->Scanout->Scale.PendingOvlFlip, 0, 1) == 1) {
            MALI_WDDM_SCANOUT_SCALE_STATE *scale = &adapter->Scanout->Scale;
            MaliWddmQueueScaledShadowFlip(adapter, scale->ReadyShadowIdx,
                                          scale->ReadyShadowSeq, scale->ReadyFlipOnNextVSync);
        }
#endif
        ExAcquireFastMutex(&engine->SubmitMutex);
        MaliDrainQueueLocked(adapter);
        ExReleaseFastMutex(&engine->SubmitMutex);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS
MaliWddmStartEngineWorker(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    OBJECT_ATTRIBUTES attributes;
    NTSTATUS status;

    KeInitializeEvent(&engine->WakeWorker, SynchronizationEvent, FALSE);
    KeInitializeEvent(&engine->PagingJobRetired, NotificationEvent, FALSE);
    InterlockedExchange(&engine->PagingWaitActive, FALSE);
    InterlockedExchange(&engine->StopWorker, FALSE);
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    status = PsCreateSystemThread(&engine->Worker, SYNCHRONIZE, &attributes, NULL,
                                  NULL, MaliEngineWorker, adapter);
    if (!NT_SUCCESS(status))
        InterlockedExchange(&engine->StopWorker, TRUE);
    return status;
}

VOID
MaliWddmStopEngineWorker(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;

    if (engine->Worker) {
        InterlockedExchange(&engine->StopWorker, TRUE);
        KeSetEvent(&engine->WakeWorker, IO_NO_INCREMENT, FALSE);
        ZwWaitForSingleObject(engine->Worker, FALSE, NULL);
        ZwClose(engine->Worker);
        engine->Worker = NULL;
#ifdef MALI_WDDM_MT6789_DVFS
        MaliMt6789DvfsStop(adapter);
#endif
        MaliClearQueue(engine);
        RtlZeroMemory((PVOID)engine->Preempt, sizeof(engine->Preempt));
    }
}

/* Runs on the job interrupt, or via DxgkCbSynchronizeExecution when the
 * scheduler queries a fence that may have been missed. */
static BOOLEAN
MaliServiceJobInterrupt(MTK_WDDM_DEVICE_EXTENSION *adapter, ULONG irqRegister)
{
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    const DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA notify = {0};
    ULONG done, error, pending, slotStatus, mmuStatus;

    if (InterlockedCompareExchange(&engine->State, MaliEngineRunning, MaliEngineRunning) != MaliEngineRunning)
        return FALSE;
    done = MALI_JOB_IRQ_SLOT_DONE(engine->ActiveSlot);
    error = MALI_JOB_IRQ_SLOT_ERROR(engine->ActiveSlot);
    pending = MaliRead(engine, irqRegister);
    mmuStatus = MaliRead(engine, MALI_MMU_IRQ_RAWSTAT);
    if (pending == MAXULONG)
        return FALSE;
    const BOOLEAN mmuFault = (mmuStatus != MAXULONG) && ((mmuStatus & GPU_AS0_MMU_FAULTS) != 0);
    if (!(pending & (done | error)) && !mmuFault)
        return FALSE;

    slotStatus = MaliRead(engine, MALI_JOB_SLOT_BASE +
                         engine->ActiveSlot * MALI_JOB_SLOT_STRIDE + MALI_JS_STATUS);
    MaliWrite(engine, MALI_JOB_IRQ_MASK, 0);
    MaliWrite(engine, MALI_MMU_IRQ_MASK, 0);
    if (pending & (done | error))
        MaliWrite(engine, MALI_JOB_IRQ_CLEAR, pending & (done | error));

    /* If AS0 hit an MMU fault, Mali stalls the job slot until reset/unlock;
     * report the exact fault VA and fault status immediately instead of
     * hanging 2s for a TDR preemption timeout. */
    if (mmuFault) {
        const ULONG mmuFaultStatus = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTSTATUS));
        const ULONG low = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTADDRESS_LO));
        const ULONG high = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTADDRESS_HI));
        const UINT64 address = ((UINT64)high << 32) | low;
        const UINT64 virtualAddress = (address < GPU_VA_LIMIT) ? address : 0ull;
        const ULONG jsHeadLo = MaliRead(engine, MALI_JOB_SLOT_BASE +
                                        engine->ActiveSlot * MALI_JOB_SLOT_STRIDE + MALI_JS_HEAD_LO);
        const ULONG jsHeadHi = MaliRead(engine, MALI_JOB_SLOT_BASE +
                                        engine->ActiveSlot * MALI_JOB_SLOT_STRIDE + MALI_JS_HEAD_HI);
        const UINT64 jsHead = ((UINT64)jsHeadHi << 32) | jsHeadLo;
        const ULONG jsStateNow = MaliRead(engine, MALI_JOB_IRQ_JS_STATE);
        const ULONG gpuStatusNow = MaliRead(engine, MALI_GPU_IRQ_RAWSTAT);
        MaliWrite(engine, MALI_MMU_IRQ_CLEAR, mmuStatus & GPU_AS0_MMU_FAULTS);
        InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsFaulted);
        MaliRecordJobFault(engine, 9u, engine->ActiveNode, engine->ActiveSlot,
                           engine->ActiveFence, jsHead ? jsHead : engine->ActiveJobAddr,
                           engine->ActiveRoot, slotStatus,
                           (pending & 0xFFFFu) | ((jsStateNow & 0xFFFFu) << 16),
                           mmuStatus, mmuFaultStatus, gpuStatusNow,
                           (gpuStatusNow != MAXULONG && (gpuStatusNow & GPU_CONTROL_FAULTS))
                               ? MaliRead(engine, MALI_GPU_FAULTSTATUS) : 0u,
                           address);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        const BOOLEAN wasInternalScale = engine->ActiveInternalScale;
        const BOOLEAN wasInternalCapture = engine->ActiveInternalCapture;
        const UINT32 capSlot = engine->ActiveCaptureSlot;
        engine->ActiveInternalScale = FALSE;
        engine->ActiveInternalCapture = FALSE;
        engine->ActivePresentCount = 0u;
        if (wasInternalScale || wasInternalCapture) {
            if (wasInternalCapture) {
                engine->PendingCaptureSlot = capSlot;
                engine->PendingCaptureOk = FALSE;
                InterlockedExchange(&engine->PendingCaptureComplete, 1);
            }
            engine->PendingFragmentAddr = 0ull;
            engine->ActiveBatchCount = 0u;
            engine->ActiveBatchIndex = 0u;
            InterlockedExchange(&engine->State, MaliEngineResetRequired);
            dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
            return TRUE;
        }
#endif
        const UINT code = slotStatus && slotStatus <= 0xff ? slotStatus : MALI_WDDM_JOB_IRQ_ERROR;
        engine->PendingFragmentAddr = 0ull;
        engine->ActiveBatchCount = 0u;
        engine->ActiveBatchIndex = 0u;
        MaliSetJobFault(&notify, engine->ActiveNode, engine->ActiveFence, virtualAddress, code);
        engine->CompletedFence[engine->ActiveNode] = engine->ActiveFence;
        InterlockedExchange(&engine->State, MaliEngineResetRequired);
        dxgk->DxgkCbNotifyInterrupt(dxgk->DeviceHandle, &notify);
        dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
        return TRUE;
    }

    /* An IRQ alone is insufficient. A job still running or queued can
     * still access VidMm memory, so leave its fence pending for recovery. */
    const ULONG jsState = MaliRead(engine, MALI_JOB_IRQ_JS_STATE);
    if (jsState & (done | error)) {
        engine->PendingFragmentAddr = 0ull;
        engine->ActiveBatchCount = 0u;
        engine->ActiveBatchIndex = 0u;
        InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsFaulted);
        MaliRecordJobFault(engine, 3u, engine->ActiveNode, engine->ActiveSlot,
                           engine->ActiveFence, engine->ActiveJobAddr, engine->ActiveRoot,
                           slotStatus, jsState, MaliRead(engine, MALI_MMU_IRQ_RAWSTAT), 0u,
                           MaliRead(engine, MALI_GPU_IRQ_RAWSTAT), 0u, 0ull);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (engine->ActiveInternalCapture) {
            engine->PendingCaptureSlot = engine->ActiveCaptureSlot;
            engine->PendingCaptureOk = FALSE;
            InterlockedExchange(&engine->PendingCaptureComplete, 1);
            engine->ActiveInternalCapture = FALSE;
        }
        engine->ActiveInternalScale = FALSE;
        engine->ActivePresentCount = 0u;
#endif
        InterlockedExchange(&engine->State, MaliEngineResetRequired);
        return TRUE;
    }
    const ULONG gpuStatus = MaliRead(engine, MALI_GPU_IRQ_RAWSTAT);
    BOOLEAN descriptorOk = TRUE;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    const BOOLEAN internalScale = engine->ActiveInternalScale;
    const BOOLEAN internalCapture = engine->ActiveInternalCapture;
    const UINT32 captureSlot = engine->ActiveCaptureSlot;
    const UINT32 presentCount = engine->ActivePresentCount;
    engine->ActiveInternalScale = FALSE;
    engine->ActiveInternalCapture = FALSE;
    engine->ActivePresentCount = 0u;
    if (!(pending & error) && !(MaliRead(engine, MALI_JOB_IRQ_RAWSTAT) & error) &&
        slotStatus == MALI_JS_STATUS_NO_EXCEPTION && !(mmuStatus & GPU_AS0_MMU_FAULTS) &&
        !(gpuStatus & GPU_CONTROL_FAULTS)) {
        if (internalScale)
            descriptorOk = MaliWddmVerifyScanoutScaleDone(adapter);
        else if (presentCount)
            descriptorOk = MaliWddmVerifyPresentCopyDone(adapter, presentCount);
    }
#endif
    if ((pending & error) || (MaliRead(engine, MALI_JOB_IRQ_RAWSTAT) & error) ||
        slotStatus != MALI_JS_STATUS_NO_EXCEPTION || (mmuStatus & GPU_AS0_MMU_FAULTS) ||
        (gpuStatus & GPU_CONTROL_FAULTS) || !descriptorOk) {
        UINT64 virtualAddress = 0;
        UINT64 rawFaultAddress = 0;
        ULONG mmuFaultStatus = 0;
        ULONG gpuFaultStatus = 0;
        if (mmuStatus != MAXULONG && (mmuStatus & GPU_AS0_MMU_FAULTS)) {
            mmuFaultStatus = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTSTATUS));
            const ULONG low = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTADDRESS_LO));
            const ULONG high = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTADDRESS_HI));
            rawFaultAddress = ((UINT64)high << 32) | low;
            if (rawFaultAddress < GPU_VA_LIMIT)
                virtualAddress = rawFaultAddress;
        }
        if (gpuStatus != MAXULONG && (gpuStatus & GPU_CONTROL_FAULTS))
            gpuFaultStatus = MaliRead(engine, MALI_GPU_FAULTSTATUS);
        InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsFaulted);
        MaliRecordJobFault(engine, descriptorOk ? 4u : 6u, engine->ActiveNode, engine->ActiveSlot,
                           engine->ActiveFence, engine->ActiveJobAddr, engine->ActiveRoot,
                           slotStatus, pending, mmuStatus, mmuFaultStatus,
                           gpuStatus, gpuFaultStatus, rawFaultAddress);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (internalScale || internalCapture) {
            if (internalCapture) {
                engine->PendingCaptureSlot = captureSlot;
                engine->PendingCaptureOk = FALSE;
                InterlockedExchange(&engine->PendingCaptureComplete, 1);
            }
            InterlockedExchange(&engine->State, MaliEngineResetRequired);
            dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
            return TRUE;
        }
#endif
        const UINT code = slotStatus && slotStatus <= 0xff ? slotStatus : MALI_WDDM_JOB_IRQ_ERROR;
        engine->PendingFragmentAddr = 0ull;
        engine->ActiveBatchCount = 0u;
        engine->ActiveBatchIndex = 0u;
        MaliSetJobFault(&notify, engine->ActiveNode, engine->ActiveFence, virtualAddress, code);
        engine->CompletedFence[engine->ActiveNode] = engine->ActiveFence;
        InterlockedExchange(&engine->State, MaliEngineResetRequired);
    } else {
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (internalCapture) {
            engine->PendingCaptureSlot = captureSlot;
            engine->PendingCaptureOk = TRUE;
            InterlockedExchange(&engine->PendingCaptureComplete, 1);
            InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsCompleted);
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
            MaliLoadComplete(&engine->Load, KeQueryPerformanceCounter(NULL).QuadPart);
#endif
            InterlockedExchange(&engine->State, MaliEngineIdle);
            dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
            return TRUE;
        }
        if (internalScale) {
            if (adapter->Scanout && adapter->Scanout->Scale.Ready && engine->ActiveScaleShadowIdx < 2u) {
                MALI_WDDM_SCANOUT_SCALE_STATE *scale = &adapter->Scanout->Scale;
                const UINT32 idx = engine->ActiveScaleShadowIdx;
                scale->ShadowLogicalAddress[idx] = engine->ActiveScaleSourcePa;
                scale->ReadyShadowIdx = idx;
                scale->ReadyShadowSeq = engine->ActiveScaleSeq;
                scale->ReadyFlipOnNextVSync = engine->ActiveScaleFlipOnNextVSync;
                InterlockedExchange(&scale->PendingOvlFlip, 1);
            }
            InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsCompleted);
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
            MaliLoadComplete(&engine->Load, KeQueryPerformanceCounter(NULL).QuadPart);
#endif
            InterlockedExchange(&engine->State, MaliEngineIdle);
            dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
            return TRUE;
        }
#endif
        /* Atomic tiler->fragment ISR chaining (< 2 us): launch the paired
         * fragment job directly on JS0 with warm L2 tiler output, eliminating
         * DPC + dxgkrnl cross-node sync + worker thread wakeup + AS0 flush. */
        if (engine->PendingFragmentAddr != 0ull) {
            const UINT64 fragAddr = engine->PendingFragmentAddr;
            const UINT fragSlot = engine->PendingFragmentSlot;
            const ULONG fragBase = MALI_JOB_SLOT_BASE + fragSlot * MALI_JOB_SLOT_STRIDE;
            const ULONG fragMask = MALI_JOB_IRQ_SLOT_DONE(fragSlot) | MALI_JOB_IRQ_SLOT_ERROR(fragSlot);
            engine->PendingFragmentAddr = 0ull;
            MaliWrite(engine, MALI_JOB_IRQ_CLEAR, fragMask);
            if (!((MaliRead(engine, MALI_JOB_IRQ_JS_STATE) | MaliRead(engine, MALI_JOB_IRQ_RAWSTAT)) & fragMask)) {
                InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsCompleted);
                InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsQueued);
                MaliProgramJob(engine, fragSlot, fragBase, fragAddr, engine->ActiveShaderMask);
                engine->ActiveSlot = fragSlot;
                engine->ActiveJobAddr = fragAddr;
                MaliWrite(engine, MALI_MMU_IRQ_CLEAR, GPU_AS0_MMU_FAULTS);
                MaliWrite(engine, MALI_MMU_IRQ_MASK, GPU_AS0_MMU_FAULTS);
                MaliWrite(engine, MALI_JOB_IRQ_MASK, fragMask);
                MaliWrite(engine, fragBase + MALI_JS_COMMAND_NEXT, MALI_JS_COMMAND_START);
                return TRUE;
            }
            InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsFaulted);
            MaliRecordJobFault(engine, 7u, engine->ActiveNode, fragSlot, engine->ActiveFence,
                               fragAddr, engine->ActiveRoot, 0u,
                               MaliRead(engine, MALI_JOB_IRQ_JS_STATE),
                               MaliRead(engine, MALI_MMU_IRQ_RAWSTAT), 0u,
                               MaliRead(engine, MALI_GPU_IRQ_RAWSTAT), 0u, 0ull);
            MaliSetJobFault(&notify, engine->ActiveNode, engine->ActiveFence, 0, MALI_WDDM_JOB_NOT_STARTED);
            engine->ActiveBatchCount = 0u;
            engine->ActiveBatchIndex = 0u;
            engine->CompletedFence[engine->ActiveNode] = engine->ActiveFence;
            InterlockedExchange(&engine->State, MaliEngineResetRequired);
            dxgk->DxgkCbNotifyInterrupt(dxgk->DeviceHandle, &notify);
            dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
            return TRUE;
        }
        /* Multi-pair ISR batch chaining (< 2 us): step directly to the next
         * {tiler, fragment} pair in ActiveBatchPairs[] without VidSch/DPC.
         * All pairs in the active batch were mapped and resident before pair 0
         * started, so never drop remaining pairs on a concurrent PageTableDirty
         * from another process; PageTableDirty still gates NextJob below so
         * the worker flushes AS0 TLB before starting the next submission. */
        if (engine->ActiveBatchIndex < engine->ActiveBatchCount) {
            if (!engine->StopWorker && !MaliHasFault(engine)) {
                const MALI_WDDM_RENDER_PAIR_ENTRY pair = engine->ActiveBatchPairs[engine->ActiveBatchIndex++];
                const UINT nextSlot = pair.TilerAddress ? engine->ActiveTilerSlot : engine->PendingFragmentSlot;
                const UINT64 nextAddr = pair.TilerAddress ? pair.TilerAddress : pair.FragmentAddress;
                const UINT64 nextFrag = pair.TilerAddress ? pair.FragmentAddress : 0ull;
                const ULONG nextBase = MALI_JOB_SLOT_BASE + nextSlot * MALI_JOB_SLOT_STRIDE;
                const ULONG nextMask = MALI_JOB_IRQ_SLOT_DONE(nextSlot) | MALI_JOB_IRQ_SLOT_ERROR(nextSlot);
                MaliWrite(engine, MALI_JOB_IRQ_CLEAR, nextMask);
                if (!((MaliRead(engine, MALI_JOB_IRQ_JS_STATE) | MaliRead(engine, MALI_JOB_IRQ_RAWSTAT)) & nextMask)) {
                    InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsCompleted);
                    InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsQueued);
                    MaliProgramJob(engine, nextSlot, nextBase, nextAddr, engine->ActiveShaderMask);
                    engine->ActiveSlot = nextSlot;
                    engine->ActiveJobAddr = nextAddr;
                    engine->PendingFragmentAddr = nextFrag;
                    MaliWrite(engine, MALI_MMU_IRQ_CLEAR, GPU_AS0_MMU_FAULTS);
                    MaliWrite(engine, MALI_MMU_IRQ_MASK, GPU_AS0_MMU_FAULTS);
                    MaliWrite(engine, MALI_JOB_IRQ_MASK, nextMask);
                    MaliWrite(engine, nextBase + MALI_JS_COMMAND_NEXT, MALI_JS_COMMAND_START);
                    return TRUE;
                }
            }
            InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsFaulted);
            MaliRecordJobFault(engine, 7u, engine->ActiveNode, engine->ActiveSlot, engine->ActiveFence,
                               engine->ActiveJobAddr, engine->ActiveRoot, 0u,
                               MaliRead(engine, MALI_JOB_IRQ_JS_STATE),
                               MaliRead(engine, MALI_MMU_IRQ_RAWSTAT), 0u,
                               MaliRead(engine, MALI_GPU_IRQ_RAWSTAT), 0u, 0ull);
            MaliSetJobFault(&notify, engine->ActiveNode, engine->ActiveFence, 0, MALI_WDDM_JOB_NOT_STARTED);
            engine->ActiveBatchCount = 0u;
            engine->ActiveBatchIndex = 0u;
            engine->CompletedFence[engine->ActiveNode] = engine->ActiveFence;
            InterlockedExchange(&engine->State, MaliEngineResetRequired);
            dxgk->DxgkCbNotifyInterrupt(dxgk->DeviceHandle, &notify);
            dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
            return TRUE;
        }
        engine->ActiveBatchCount = 0u;
        engine->ActiveBatchIndex = 0u;
        notify.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
        notify.DmaCompleted.NodeOrdinal = engine->ActiveNode;
        notify.DmaCompleted.SubmissionFenceId = engine->ActiveFence;
        engine->CompletedFence[engine->ActiveNode] = engine->ActiveFence;
        InterlockedIncrement((volatile LONG *)&engine->JobDiag.JobsCompleted);
        if (engine->ActiveDesktopCompositor)
            InterlockedIncrement64(&engine->CompositorGraphicsCompleted);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (presentCount && adapter->Scanout &&
            InterlockedCompareExchange(&adapter->Capture.Active, 0, 0) != 0 &&
            adapter->Scanout->Present.Current.DisplayAddress != 0) {
            const MTK_DISP_PRIMARY cur = adapter->Scanout->Present.Current;
            const UCHAR capRot =
                adapter->CommittedDisplay.Rotation == D3DKMDT_VPPR_ROTATE90  ? 1u :
                adapter->CommittedDisplay.Rotation == D3DKMDT_VPPR_ROTATE180 ? 2u :
                adapter->CommittedDisplay.Rotation == D3DKMDT_VPPR_ROTATE270 ? 3u : 0u;
            (VOID)MaliCaptureNotifyFrameEx(&adapter->Capture,
                cur.DisplayAddress, cur.Width, cur.Height, cur.Pitch, cur.MappedBytes,
                adapter->CommittedDisplay.Rendering.PixelFormat == D3DDDIFMT_A8B8G8R8,
                capRot);
        }
#endif

        /* < 3 us ISR-to-ISR back-to-back chaining for pre-staged same-root
         * hardware jobs (e.g. DWM multi-window & Acrylic bursts): kicks the
         * next job immediately while notifying the completed fence and waking
         * the A76 worker to pre-stage the job after next. */
        if (InterlockedCompareExchange(&engine->NextReady, 1, 1) == 1 &&
            !InterlockedCompareExchange(&engine->PageTableDirty, 0, 0) &&
            !InterlockedCompareExchange(&engine->PagingWaitActive, 0, 0) &&
            !InterlockedCompareExchange64(&engine->Preempt[0], 0, 0) &&
            !InterlockedCompareExchange64(&engine->Preempt[1], 0, 0) &&
#ifdef MALI_WDDM_MT6789_DVFS
            !adapter->Dvfs.Prepared.ToRate &&
#endif
            !engine->StopWorker &&
            !MaliHasFault(engine)) {
            const UINT nextSlot = engine->NextSlot;
            const ULONG nextBase = MALI_JOB_SLOT_BASE + nextSlot * MALI_JOB_SLOT_STRIDE;
            const ULONG nextMask = MALI_JOB_IRQ_SLOT_DONE(nextSlot) | MALI_JOB_IRQ_SLOT_ERROR(nextSlot);
            MaliWrite(engine, MALI_JOB_IRQ_CLEAR, nextMask);
            if (!((MaliRead(engine, MALI_JOB_IRQ_JS_STATE) | MaliRead(engine, MALI_JOB_IRQ_RAWSTAT)) & nextMask)) {
                const MALI_WDDM_JOB *next = &engine->NextJob;
                const UINT nextFragSlot = engine->NextFragmentSlot;
                const UINT nextTilerSlot = engine->NextTilerSlot;
                const UINT64 nextShaderMask = engine->NextShaderMask;
                MaliProgramJob(engine, nextSlot, nextBase, next->Address, nextShaderMask);
                engine->ActiveNode = next->Node;
                engine->ActiveSlot = nextSlot;
                engine->ActiveFence = next->Fence;
                engine->ActiveJobAddr = next->Address;
                engine->ActiveDesktopCompositor = next->DesktopCompositor;
                engine->PendingFragmentAddr = next->FragmentAddress;
                engine->PendingFragmentSlot = nextFragSlot;
                engine->ActiveTilerSlot = nextTilerSlot;
                if (next->BatchCount > 1u && next->BatchCount <= MALI_WDDM_RENDER_PAIR_BATCH_MAX) {
                    engine->ActiveBatchCount = next->BatchCount;
                    engine->ActiveBatchIndex = 1u;
                    RtlCopyMemory(engine->ActiveBatchPairs, next->BatchPairs,
                                  next->BatchCount * sizeof(engine->ActiveBatchPairs[0]));
                } else {
                    engine->ActiveBatchCount = 0u;
                    engine->ActiveBatchIndex = 0u;
                }
                engine->ActiveShaderMask = nextShaderMask;
                InterlockedExchange(&engine->NextReady, 0);
                MaliWrite(engine, MALI_MMU_IRQ_CLEAR, GPU_AS0_MMU_FAULTS);
                MaliWrite(engine, MALI_MMU_IRQ_MASK, GPU_AS0_MMU_FAULTS);
                MaliWrite(engine, MALI_JOB_IRQ_MASK, nextMask);
                MaliWrite(engine, nextBase + MALI_JS_COMMAND_NEXT, MALI_JS_COMMAND_START);
                dxgk->DxgkCbNotifyInterrupt(dxgk->DeviceHandle, &notify);
                dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
                return TRUE;
            }
        }
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
        MaliLoadComplete(&engine->Load, KeQueryPerformanceCounter(NULL).QuadPart);
#endif
        InterlockedExchange(&engine->State, MaliEngineIdle);
    }
    dxgk->DxgkCbNotifyInterrupt(dxgk->DeviceHandle, &notify);
    dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
    return TRUE;
}

#if defined(MALI_WDDM_DISPLAY_CONTROL) && defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL)
static BOOLEAN MaliWddmServiceDirectFrames(MALI_WDDM_SCANOUT *scanout, BOOLEAN ownsBusy, UINT64 *address)
{
    const BOOLEAN usable = !InterlockedCompareExchange(&scanout->DsiFrameFaulted, 0, 0);
    const MTK_DISP_DSI_FRAME_RESULT result = MtkDispServiceDirectDsiFrameInterrupt(
        &scanout->Registers, ownsBusy && usable ? &scanout->Present : NULL, usable ? address : NULL);
    if (result == MtkDispDsiFrameMasked || result == MtkDispDsiFrameUncontrolled) {
        InterlockedExchange(&scanout->DsiFrameFaulted, 1);
        InterlockedExchange(&scanout->VsyncRequested, 0);
        if (result == MtkDispDsiFrameMasked)
            scanout->DsiInterruptOwned = FALSE;
    }
    return result == MtkDispDsiFrameAcknowledged || result == MtkDispDsiFrameMasked;
}
#endif

BOOLEAN APIENTRY
MaliWddmInterruptRoutine(IN_CONST_PVOID deviceContext, IN_ULONG messageNumber)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = (MTK_WDDM_DEVICE_EXTENSION *)deviceContext;

    if (!adapter || messageNumber != 0)
        return FALSE;
#ifdef MALI_WDDM_DISPLAY_IRQ_PROBE
    return MaliWddmSampleDsiInterrupt(adapter);
#endif
#ifdef MALI_WDDM_DISPLAY_CONTROL
    const BOOLEAN jobInterrupt = adapter->Engine.Registers && MaliServiceJobInterrupt(adapter, MALI_JOB_IRQ_STATUS);
    MALI_WDDM_SCANOUT *scanout = adapter->Scanout;
    if (adapter->DsiInterruptAssigned && scanout && scanout->DsiInterruptOwned && scanout->Io.Dsi) {
        /* Dismiss an owned interrupt even when a submitter is updating the
         * flip state. The next frame can advance the outstanding flip. */
        if (InterlockedCompareExchange(&scanout->Busy, 1, 0) != 0) {
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
            return MaliWddmServiceDirectFrames(scanout, FALSE, NULL) || jobInterrupt;
#else
            return MtkDispAcknowledgeDsiFrameInterrupt(scanout->Io.Dsi) || jobInterrupt;
#endif
        }
        UINT64 address = 0;
        BOOLEAN verifiedFrame = FALSE;
        const BOOLEAN report = adapter->DisplayMode && adapter->CommittedDisplay.HasPath &&
                               !adapter->CommittedDisplay.Flags.PathPoweredOff &&
                               !InterlockedCompareExchange(&scanout->Stopping, 0, 0) &&
                               InterlockedCompareExchange(&scanout->VsyncRequested, 0, 0) != 0;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        UINT64 rawAddress = 0;
        const BOOLEAN displayInterrupt = MaliWddmServiceDirectFrames(scanout, TRUE, report ? &rawAddress : NULL);
        verifiedFrame = rawAddress != 0;
        address = rawAddress;
        if (address && scanout->Scale.Ready) {
            if (address == scanout->Scale.ShadowPrimary[0].DisplayAddress)
                address = scanout->Scale.ShadowLogicalAddress[0];
            else if (address == scanout->Scale.ShadowPrimary[1].DisplayAddress)
                address = scanout->Scale.ShadowLogicalAddress[1];
        }
        /* POST can remain displayed during initial mode negotiation. It is not
         * a VidMm primary in the local segment, so report PhysicalAddress=0
         * while still delivering the verified CRTC VSync interrupt. */
        if (address < (UINT64)adapter->DirectSegmentAddress.QuadPart ||
            address - (UINT64)adapter->DirectSegmentAddress.QuadPart >= MALI_WDDM_DIRECT_SEGMENT_BYTES)
            address = 0;
        const BOOLEAN wakeScale = displayInterrupt && scanout->Scale.Ready &&
            (InterlockedCompareExchange(&scanout->Scale.RequestSeq, 0, 0) !=
             InterlockedCompareExchange(&scanout->Scale.DispatchedSeq, 0, 0));
#else
        const BOOLEAN displayInterrupt = MtkDispServiceMappedDsiFrameInterrupt(
            &scanout->Io, scanout->Larb0, scanout->M4u, &scanout->Arena,
            &scanout->Present, &scanout->Buffer, report ? &address : NULL);
        verifiedFrame = address != 0;
        const BOOLEAN wakeScale = FALSE;
#endif
        /* Publish the verified frame before queuing its DPC. A single
         * deferred address would lose frame reports when DPCs coalesce. */
        if (displayInterrupt)
            InterlockedIncrement((volatile LONG *)&adapter->DispDiag.DsiIrqCount);
        const BOOLEAN notify = displayInterrupt && verifiedFrame &&
                               !InterlockedCompareExchange(&scanout->Stopping, 0, 0);
        if (notify) {
            DXGKARGCB_NOTIFY_INTERRUPT_DATA notification = {0};
            notification.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
            notification.CrtcVsync.VidPnTargetId = adapter->DisplayMode->TargetId;
            notification.CrtcVsync.PhysicalAddress.QuadPart = address;
            adapter->DxgkInterface.DxgkCbNotifyInterrupt(adapter->DxgkInterface.DeviceHandle, &notification);
            InterlockedIncrement((volatile LONG *)&adapter->DispDiag.VsyncNotifiedCount);
        }
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        const UCHAR capRot =
            adapter->CommittedDisplay.Rotation == D3DKMDT_VPPR_ROTATE90  ? 1u :
            adapter->CommittedDisplay.Rotation == D3DKMDT_VPPR_ROTATE180 ? 2u :
            adapter->CommittedDisplay.Rotation == D3DKMDT_VPPR_ROTATE270 ? 3u : 0u;
        const BOOLEAN wakeCapture = displayInterrupt &&
            InterlockedCompareExchange(&adapter->Capture.Active, 0, 0) != 0 &&
            scanout->Present.Current.DisplayAddress != 0 &&
            MaliCaptureNotifyFrameEx(&adapter->Capture,
                scanout->Present.Current.DisplayAddress,
                scanout->Present.Current.Width,
                scanout->Present.Current.Height,
                scanout->Present.Current.Pitch,
                scanout->Present.Current.MappedBytes,
                adapter->CommittedDisplay.Rendering.PixelFormat == D3DDDIFMT_A8B8G8R8,
                capRot);
#else
        const BOOLEAN wakeCapture = FALSE;
#endif
        InterlockedExchange(&scanout->Busy, 0);
        if (notify || wakeScale || wakeCapture) {
            adapter->DxgkInterface.DxgkCbQueueDpc(adapter->DxgkInterface.DeviceHandle);
        }
        return displayInterrupt || jobInterrupt;
    }
    return jobInterrupt;
#else
    return adapter->Engine.Registers && MaliServiceJobInterrupt(adapter, MALI_JOB_IRQ_STATUS);
#endif
}

VOID APIENTRY
MaliWddmDpcRoutine(IN_CONST_PVOID deviceContext)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = (MTK_WDDM_DEVICE_EXTENSION *)deviceContext;

    if (adapter && adapter->DxgkInterface.DxgkCbNotifyDpc) {
        MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
        if (InterlockedCompareExchange(&engine->PendingCaptureComplete, 0, 1) == 1) {
            MaliCaptureCompleteJob(&adapter->Capture,
                                   engine->PendingCaptureSlot,
                                   engine->PendingCaptureOk);
        }
#endif
        if (engine->PagingWaitActive &&
            InterlockedCompareExchange(&engine->State, MaliEngineRunning, MaliEngineRunning) != MaliEngineRunning)
            KeSetEvent(&engine->PagingJobRetired, IO_NO_INCREMENT, FALSE);
        if (engine->Worker && !engine->StopWorker)
            KeSetEvent(&engine->WakeWorker, IO_VIDEO_INCREMENT, FALSE);
        adapter->DxgkInterface.DxgkCbNotifyDpc(adapter->DxgkInterface.DeviceHandle);
    }
}

typedef struct _MALI_FENCE_QUERY {
    MTK_WDDM_DEVICE_EXTENSION *Adapter;
    DXGKARG_QUERYCURRENTFENCE *Args;
} MALI_FENCE_QUERY;

static BOOLEAN
MaliReadFence(PVOID context)
{
    const MALI_FENCE_QUERY *query = context;

    if (query->Adapter->Engine.Registers)
        MaliServiceJobInterrupt(query->Adapter, MALI_JOB_IRQ_RAWSTAT);
    query->Args->CurrentFence = query->Adapter->Engine.CompletedFence[query->Args->NodeOrdinal];
    return TRUE;
}

NTSTATUS
MaliWddmQueryHardwareFence(MTK_WDDM_DEVICE_EXTENSION *adapter,
                          DXGKARG_QUERYCURRENTFENCE *args)
{
    MALI_FENCE_QUERY query = {adapter, args};
    BOOLEAN queried;

    if (!adapter || !args || args->EngineOrdinal != 0 || args->NodeOrdinal >= adapter->EngineCount)
        return STATUS_INVALID_PARAMETER;
    if (!adapter->Engine.Registers) {
        args->CurrentFence = adapter->Engine.CompletedFence[args->NodeOrdinal];
        return STATUS_SUCCESS;
    }

    return adapter->DxgkInterface.DxgkCbSynchronizeExecution(
        adapter->DxgkInterface.DeviceHandle, MaliReadFence, &query, 0, &queried);
}

static BOOLEAN
MaliWaitRegister(const MALI_WDDM_ENGINE_STATE *engine, ULONG offset,
                 ULONG mask, ULONG expected)
{
    for (ULONG attempt = 0; attempt < 1000; ++attempt) {
        ULONG value = MaliRead(engine, offset);
        if (value == MAXULONG)
            return FALSE;
        if ((value & mask) == expected)
            return TRUE;
        KeStallExecutionProcessor(10);
    }
    return FALSE;
}

typedef struct _MALI_RESET_REQUEST {
    MALI_WDDM_ENGINE_STATE *Engine;
    ULONG Command;
} MALI_RESET_REQUEST;

static BOOLEAN
MaliBeginReset(PVOID context)
{
    const MALI_RESET_REQUEST *request = context;
    MALI_WDDM_ENGINE_STATE *engine = request->Engine;
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
    MaliLoadInvalidate(&engine->Load);
#endif

    /* Snapshot live GPU/MMU/JS state BEFORE SOFT_RESET clears the registers! */
    if (request->Command == MALI_GPU_COMMAND_SOFT_RESET && engine->Registers) {
        const ULONG slot = (engine->ActiveSlot < MALI_JOB_SLOT_MAX) ? engine->ActiveSlot : 0u;
        const ULONG base = MALI_JOB_SLOT_BASE + slot * MALI_JOB_SLOT_STRIDE;
        const ULONG jsStatus = MaliRead(engine, base + MALI_JS_STATUS);
        const ULONG jsHeadLo = MaliRead(engine, base + MALI_JS_HEAD_LO);
        const ULONG jsHeadHi = MaliRead(engine, base + MALI_JS_HEAD_HI);
        const UINT64 jsHead = ((UINT64)jsHeadHi << 32) | jsHeadLo;
        const ULONG jobRaw = MaliRead(engine, MALI_JOB_IRQ_RAWSTAT);
        const ULONG jsState = MaliRead(engine, MALI_JOB_IRQ_JS_STATE);
        const ULONG mmuRaw = MaliRead(engine, MALI_MMU_IRQ_RAWSTAT);
        const ULONG mmuFltSt = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTSTATUS));
        const ULONG mmuVaLo = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTADDRESS_LO));
        const ULONG mmuVaHi = MaliRead(engine, MALI_MMU_AS_REG(0, MALI_AS_FAULTADDRESS_HI));
        const UINT64 mmuVa = ((UINT64)mmuVaHi << 32) | mmuVaLo;
        const ULONG gpuRaw = MaliRead(engine, MALI_GPU_IRQ_RAWSTAT);
        const ULONG gpuFltSt = MaliRead(engine, MALI_GPU_FAULTSTATUS);
        const UINT32 prevState = (UINT32)engine->State;
        /* Only overwrite if ISR didn't already capture an MMU/job fault, and never
         * overwrite an active-hang snapshot with a follow-up idle reset. */
        if (engine->JobDiag.LastFaultWhere == 0u ||
            (engine->JobDiag.LastFaultWhere == 8u &&
             (prevState == MaliEngineRunning || jsStatus != 0u))) {
            MaliRecordJobFault(engine, 8u, engine->ActiveNode, slot, engine->ActiveFence,
                               jsHead ? jsHead : engine->ActiveJobAddr, engine->ActiveRoot,
                               jsStatus, (jobRaw & 0xFFFFu) | ((jsState & 0xFFFFu) << 16),
                               mmuRaw, mmuFltSt, gpuRaw, gpuFltSt, mmuVa);
            engine->JobDiag.LastFaultFenceAndState =
                ((UINT64)engine->ActiveFence << 32) | ((UINT64)(engine->PendingCount & 0xFFFFu) << 16) | prevState;
        }
    }

    engine->PendingFragmentAddr = 0ull;
    engine->ActiveBatchCount = 0u;
    engine->ActiveBatchIndex = 0u;
    InterlockedExchange(&engine->State, MaliEngineResetRequired);
    MaliWrite(engine, MALI_JOB_IRQ_MASK, 0);
    MaliWrite(engine, MALI_GPU_IRQ_MASK, 0);
    MaliWrite(engine, MALI_MMU_IRQ_MASK, 0);
    MaliWrite(engine, MALI_GPU_IRQ_CLEAR, MALI_RESET_COMPLETED);
    MaliWrite(engine, MALI_GPU_COMMAND, request->Command);
    return TRUE;
}

static NTSTATUS
MaliIssueReset(MALI_WDDM_ENGINE_STATE *engine, const DXGKRNL_INTERFACE *dxgk,
               ULONG command)
{
    MALI_RESET_REQUEST request = {engine, command};
    BOOLEAN issued = FALSE;
    NTSTATUS status = dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, MaliBeginReset,
                                                      &request, 0, &issued);
    if (!NT_SUCCESS(status))
        return status;
    if (!issued || MaliRead(engine, MALI_GPU_IRQ_RAWSTAT) == MAXULONG)
        return STATUS_DEVICE_NOT_READY;
    if (MaliWaitRegister(engine, MALI_GPU_IRQ_RAWSTAT, MALI_RESET_COMPLETED, MALI_RESET_COMPLETED))
        return STATUS_SUCCESS;
    return MaliRead(engine, MALI_GPU_IRQ_RAWSTAT) == MAXULONG ? STATUS_DEVICE_NOT_READY
                                                            : STATUS_IO_TIMEOUT;
}

NTSTATUS APIENTRY
MaliWddmResetFromTimeout(IN_CONST_HANDLE hAdapter)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = hAdapter;
    MALI_WDDM_ENGINE_STATE *engine;
    DXGKRNL_INTERFACE *dxgk;
    NTSTATUS status;
    ULONG slots, mask;

    if (!adapter)
        return STATUS_DEVICE_NOT_READY;
    engine = &adapter->Engine;
    InterlockedIncrement((volatile LONG *)&engine->JobDiag.Resets);
    dxgk = &adapter->DxgkInterface;
    ExAcquireFastMutex(&engine->SubmitMutex);
    if (!engine->Registers || !dxgk->DxgkCbSynchronizeExecution) {
        status = STATUS_DEVICE_NOT_READY;
        goto Done;
    }
#ifdef MALI_WDDM_MT6789_DVFS
    if (!MaliMt6789DvfsClockKnown(adapter)) {
        status = STATUS_DEVICE_NOT_READY;
        goto Done;
    }
#endif
    status = MaliIssueReset(engine, dxgk, MALI_GPU_COMMAND_SOFT_RESET);
    if (status == STATUS_IO_TIMEOUT)
        status = MaliIssueReset(engine, dxgk, MALI_GPU_COMMAND_HARD_RESET);
    if (NT_SUCCESS(status)) {
        status = STATUS_IO_DEVICE_ERROR;
        MaliWrite(engine, MALI_GPU_IRQ_CLEAR, MALI_RESET_COMPLETED | GPU_CONTROL_FAULTS);
        MaliWrite(engine, MALI_MMU_IRQ_CLEAR, GPU_AS0_MMU_FAULTS);
        slots = MaliRead(engine, MALI_JS_PRESENT);
        if (slots && !(slots & ~0xffffu)) {
            mask = slots | (slots << 16);
            MaliWrite(engine, MALI_JOB_IRQ_CLEAR, mask);
            if (!(MaliRead(engine, MALI_JOB_IRQ_JS_STATE) & mask) && !MaliHasFault(engine)) {
                engine->LoadedRoot = 0;
                RtlZeroMemory(engine->JobChainFlag, sizeof(engine->JobChainFlag));
#ifdef MALI_WDDM_PAGING_COPY
                engine->PagingSourceRoot = 0;
#endif
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
                engine->ActivePresentCount = 0u;
                engine->ActiveInternalScale = FALSE;
                if (engine->ActiveInternalCapture) {
                    engine->ActiveInternalCapture = FALSE;
                    MaliCaptureCompleteJob(&adapter->Capture, engine->ActiveCaptureSlot, FALSE);
                }
#endif
                MaliClearQueue(engine);
                RtlZeroMemory((PVOID)engine->Preempt, sizeof(engine->Preempt));
                InterlockedExchange(&engine->State, MaliEngineResetComplete);
                status = STATUS_SUCCESS;
            }
        }
    }
Done:
    ExReleaseFastMutex(&engine->SubmitMutex);
    return status;
}

NTSTATUS APIENTRY
MaliWddmRestartFromTimeout(IN_CONST_HANDLE hAdapter)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = hAdapter;
    MALI_WDDM_ENGINE_STATE *engine;
    NTSTATUS status = STATUS_INVALID_DEVICE_STATE;
    LONG state;

    if (!adapter)
        return STATUS_DEVICE_NOT_READY;
    engine = &adapter->Engine;
    InterlockedIncrement((volatile LONG *)&engine->JobDiag.Restarts);
    ExAcquireFastMutex(&engine->SubmitMutex);
    if (!engine->Registers) {
        status = STATUS_DEVICE_NOT_READY;
        goto Done;
    }
    state = InterlockedCompareExchange(&engine->State, MaliEngineResetComplete, MaliEngineResetComplete);
    if (state != MaliEngineResetComplete)
        goto Done;

    /* Reset clears the core power registers. Dxgkrnl has now
     * released the previous job's mappings, so execution can resume. */
    status = STATUS_IO_DEVICE_ERROR;
    for (UINT i = 0; i < RTL_NUMBER_OF(MaliCorePower); ++i) {
        ULONG present = MaliRead(engine, MaliCorePower[i].Present);
        if (!present || present == MAXULONG || MaliRead(engine, MaliCorePower[i].Present + 4))
            goto Done;
        MaliWrite(engine, MaliCorePower[i].PowerOn, present);
        if (!MaliWaitRegister(engine, MaliCorePower[i].Ready, present, present))
            goto Done;
    }
    status = MaliWddmApplyPostResetConfig(adapter);
    if (!NT_SUCCESS(status))
        goto Done;
    InterlockedExchange(&engine->State, MaliEngineIdle);
    KeSetEvent(&engine->WakeWorker, IO_VIDEO_INCREMENT, FALSE);

Done:
    ExReleaseFastMutex(&engine->SubmitMutex);
    return status;
}
