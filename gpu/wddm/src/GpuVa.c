/*
 * GpuVa.c  -  GPU Virtual Address Management
 *
 * Encodes VidMm page tables for Valhall.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ntifs.h>
#include <wdf.h>
#include "mtk_wddm.h"
#include "mtk_wddm_soc.h"
#include "mali_aarch64_pte.h"

#define MALI_WDDM_ROOT_LEVEL 3u

/* External reference to global device context from Driver.c */
extern MTK_WDDM_DEVICE_EXTENSION *g_pDeviceContext;

/* ------------------------------------------------------------------ */
/* GPU VA Space Manager (simple bitmap allocator)                      */
/* ------------------------------------------------------------------ */
typedef struct _MTK_WDDM_VA_SPACE {
    UINT64 Base;
    UINT64 Limit;
    UINT64 Current;   /* Next-fit pointer */
    /* TODO: Bitmap or interval tree for free ranges */
} MTK_WDDM_VA_SPACE;

/* Per-adapter VA space */
static MTK_WDDM_VA_SPACE g_VaSpace = {0};

/* ------------------------------------------------------------------ */
/* Initialize VA Space from SoC Descriptor                             */
/* ------------------------------------------------------------------ */
VOID MtkWddmVaSpaceInitialize(_In_ const MTK_WDDM_SOC_DESC *pSoc)
{
    g_VaSpace.Base = pSoc->VaSpace.UserVaStart;
    g_VaSpace.Limit = pSoc->VaSpace.UserVaEnd;
    g_VaSpace.Current = g_VaSpace.Base;
}

/* ------------------------------------------------------------------ */
/* Allocate GPU VA Range                                               */
/* ------------------------------------------------------------------ */
NTSTATUS MtkWddmVaAlloc(_In_ UINT64 Size, _In_ UINT32 Alignment, _Out_ PUINT64 pGpuVa)
{
    UINT64 aligned = MTK_WDDM_ALIGN_UP(g_VaSpace.Current, Alignment);

    if (aligned + Size > g_VaSpace.Limit) {
        /* Wrap around and try from base */
        aligned = MTK_WDDM_ALIGN_UP(g_VaSpace.Base, Alignment);
        if (aligned + Size > g_VaSpace.Limit) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    *pGpuVa = aligned;
    g_VaSpace.Current = aligned + Size;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* Free GPU VA Range                                                   */
/* ------------------------------------------------------------------ */
VOID MtkWddmVaFree(_In_ UINT64 GpuVa, _In_ UINT64 Size)
{
    UNREFERENCED_PARAMETER(GpuVa);
    UNREFERENCED_PARAMETER(Size);
    /* TODO: Add back to free list */
}

/* ------------------------------------------------------------------ */
/* CPU update for VidMm's 4 KiB system-memory page tables               */
/* ------------------------------------------------------------------ */
static NTSTATUS
MaliWddmEncodeVidMmPte(const MTK_WDDM_DEVICE_EXTENSION *adapter, const DXGK_PTE *pte,
                      UINT level, UINT64 *encoded)
{
    if (!pte->Valid && !pte->Zero) {
        *encoded = MALI_PTE_INVALID;
        return STATUS_SUCCESS;
    }
    if (pte->Zero || pte->PhysicalAdapterIndex || pte->LargePage || pte->CacheCoherent ||
        (level == 1 && pte->PageTablePageSize != DXGK_PTE_PAGE_TABLE_PAGE_4KB)) {
        return STATUS_NOT_SUPPORTED;
    }
    /* VidMm stores the frame number in both DXGK_PTE address fields.
     * Mali's hardware entry stores an aligned physical byte address. */
    const UINT64 frame = pte->PageAddress;
    if (frame > (MALI_WDDM_MAX_PA >> PAGE_SHIFT)) {
        return STATUS_INVALID_PARAMETER;
    }
    UINT64 address = frame << PAGE_SHIFT;
    if (pte->Segment) {
#ifdef MALI_WDDM_DIRECT_MEMORY
        if (pte->Segment != MALI_WDDM_SCANOUT_SEGMENT || level != 0 || !adapter->DirectSegmentCpu)
            return STATUS_NOT_SUPPORTED;
        if (address >= MALI_WDDM_DIRECT_SEGMENT_BYTES)
            return STATUS_INVALID_PARAMETER;
        address += (UINT64)adapter->DirectSegmentAddress.QuadPart;
#else
        return STATUS_NOT_SUPPORTED;
#endif
    }
#ifndef MALI_WDDM_DIRECT_MEMORY
    UNREFERENCED_PARAMETER(adapter);
#endif

    /* VidMm numbers the leaf as level 0. The GPU walker numbers it as 3. */
    *encoded = level == 0
        ? MaliPteEncodePage(address, pte->ReadOnly, pte->NoExecute)
        : MaliPteEncodeTable(address);
    return STATUS_SUCCESS;
}

#ifdef MALI_WDDM_DIRECT_MEMORY
#define MALI_WDDM_FILL_TAG 'fPtM'

static VOID MaliWddmDropDirectFill(MALI_WDDM_DIRECT_FILL **link)
{
    MALI_WDDM_DIRECT_FILL *fill = *link;
    *link = fill->Next;
    ExFreePoolWithTag(fill, MALI_WDDM_FILL_TAG);
}

static VOID MaliWddmResetDirectFills(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    while (adapter->DirectFills)
        MaliWddmDropDirectFill(&adapter->DirectFills);
    adapter->DirectFillProcess = NULL;
}

VOID MaliWddmClearDirectFills(MTK_WDDM_DEVICE_EXTENSION *adapter, HANDLE process)
{
    ExAcquireFastMutex(&adapter->Engine.SubmitMutex);
    if (!process || adapter->DirectFillProcess == process)
        MaliWddmResetDirectFills(adapter);
    ExReleaseFastMutex(&adapter->Engine.SubmitMutex);
}

static UINT64 MaliWddmFillEnd(const MALI_WDDM_DIRECT_FILL *fill)
{
    return fill->VirtualAddress + fill->Bytes;
}

static VOID MaliWddmTrimFillStart(MALI_WDDM_DIRECT_FILL *fill, UINT64 start)
{
    const UINT64 cut = start - fill->VirtualAddress;
    fill->VirtualAddress = start;
    fill->AllocationOffset += cut;
    fill->SegmentOffset += cut;
    fill->Bytes -= cut;
}

/* The list is ordered by VA. Allocate a split tail before changing any
 * records, so a failed page-table update leaves the previous mappings usable. */
static NTSTATUS MaliWddmReplaceFillRange(MTK_WDDM_DEVICE_EXTENSION *adapter,
                                         UINT64 start, UINT64 end, MALI_WDDM_DIRECT_FILL *replacement,
                                         MALI_WDDM_DIRECT_FILL *last)
{
    MALI_WDDM_DIRECT_FILL **link = &adapter->DirectFills;
    while (*link && MaliWddmFillEnd(*link) <= start)
        link = &(*link)->Next;

    MALI_WDDM_DIRECT_FILL *left = *link;
    if (left && left->VirtualAddress < start) {
        if (MaliWddmFillEnd(left) > end) {
            MALI_WDDM_DIRECT_FILL *tail = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*tail), MALI_WDDM_FILL_TAG);
            if (!tail)
                return STATUS_INSUFFICIENT_RESOURCES;
            *tail = *left;
            MaliWddmTrimFillStart(tail, end);
            left->Next = tail;
        }
        left->Bytes = start - left->VirtualAddress;
        link = &left->Next;
    }

    while (*link && (*link)->VirtualAddress < end) {
        if (MaliWddmFillEnd(*link) > end) {
            MaliWddmTrimFillStart(*link, end);
            break;
        }
        MaliWddmDropDirectFill(link);
    }
    if (replacement) {
        last->Next = *link;
        *link = replacement;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS MaliWddmReplaceLeafFillMappings(MTK_WDDM_DEVICE_EXTENSION *adapter,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update, UINT64 start, UINT64 bytes)
{
    const UINT64 allocationOffset = update->AllocationOffsetInBytes;
    MALI_WDDM_DIRECT_FILL *replacement = NULL, *last = NULL;
    NTSTATUS status = STATUS_SUCCESS;

    /* Allocation pages are consecutive in allocation/VA order, but their
     * local segment offsets can be scattered. Track each contiguous run,
     * including VidMm-internal scratch mappings where hAllocation is NULL. */
    for (UINT i = 0; i < update->NumPageTableEntries; ++i) {
        const DXGK_PTE *entry = update->pPageTableEntries + (update->Flags.Repeat ? 0 : i);
        if (!entry->Valid || entry->ReadOnly || entry->Segment != MALI_WDDM_SCANOUT_SEGMENT ||
            entry->PageAddress >= MALI_WDDM_DIRECT_SEGMENT_BYTES / PAGE_SIZE)
            continue;

        const UINT64 position = (UINT64)i * PAGE_SIZE;
        const UINT64 va = start + position;
        const UINT64 offset = entry->PageAddress << PAGE_SHIFT;
        if (last && MaliWddmFillEnd(last) == va && last->SegmentOffset + last->Bytes == offset) {
            last->Bytes += PAGE_SIZE;
            continue;
        }
        MALI_WDDM_DIRECT_FILL *fill = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*fill), MALI_WDDM_FILL_TAG);
        if (!fill) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        *fill = (MALI_WDDM_DIRECT_FILL){update->hAllocation, allocationOffset + position,
                                       va, offset, PAGE_SIZE, NULL};
        if (last)
            last->Next = fill;
        else
            replacement = fill;
        last = fill;
    }
    if (NT_SUCCESS(status))
        status = MaliWddmReplaceFillRange(adapter, start, start + bytes, replacement, last);
    if (!NT_SUCCESS(status))
        while (replacement)
            MaliWddmDropDirectFill(&replacement);
    return status;
}

/* Called under SubmitMutex before publishing PTEs. A replaced parent also
 * invalidates mappings that still have a leaf record in its subtree. */
static NTSTATUS MaliWddmUpdateFillMappings(MTK_WDDM_DEVICE_EXTENSION *adapter,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update, const volatile UINT64 *prior,
    const UINT64 *encoded)
{
    if (!adapter->DirectSegmentCpu || !update->hProcess || update->hProcess !=
        InterlockedCompareExchangePointer(&adapter->DirectPagingProcess, NULL, NULL))
        return STATUS_SUCCESS;

    if (adapter->DirectFillProcess != update->hProcess) {
        MaliWddmResetDirectFills(adapter);
        adapter->DirectFillProcess = update->hProcess;
    }
    const UINT64 limit = 1ull << MTK_WDDM_GPU_VA_BITS;
    const UINT64 stride = 1ull << (PAGE_SHIFT + 9u * update->PageTableLevel);
    const UINT64 start = update->FirstPteVirtualAddress;
    const UINT64 bytes = update->NumPageTableEntries * stride;
    if ((start & (stride - 1u)) || start >= limit || bytes > limit - start)
        return STATUS_INVALID_PARAMETER;

    if (update->PageTableLevel) {
        for (UINT i = 0; i < update->NumPageTableEntries; ++i) {
            const UINT64 old = prior[i];
            if ((old & MALI_PTE_TYPE_MASK) != MALI_PTE_TABLE || old == encoded[i])
                continue;
            const UINT64 first = start + i * stride;
            const UINT64 end = first + stride;
            MALI_WDDM_DIRECT_FILL **link = &adapter->DirectFills;
            while (*link && (*link)->VirtualAddress < end) {
                if (MaliWddmFillEnd(*link) > first)
                    MaliWddmDropDirectFill(link);
                else
                    link = &(*link)->Next;
            }
        }
        return STATUS_SUCCESS;
    }

    return MaliWddmReplaceLeafFillMappings(adapter, update, start, bytes);
}

static NTSTATUS MaliWddmFillDirectSegment(MTK_WDDM_DEVICE_EXTENSION *adapter,
                                        const DXGK_BUILDPAGINGBUFFER_FILLVIRTUAL *args)
{
    const UINT64 start = args->DestinationVirtualAddress;
    const UINT64 bytes = args->FillSizeInBytes;
    const UINT64 limit = 1ull << MTK_WDDM_GPU_VA_BITS;
    if (!adapter->DirectSegmentCpu || !bytes ||
        ((start | bytes) & (sizeof(ULONG) - 1u)) ||
        start >= limit || bytes > limit - start || bytes > MALI_WDDM_DIRECT_SEGMENT_BYTES ||
        !adapter->DirectFillProcess || adapter->DirectFillProcess !=
        InterlockedCompareExchangePointer(&adapter->DirectPagingProcess, NULL, NULL))
        return STATUS_INVALID_PARAMETER;

    const MALI_WDDM_DIRECT_FILL *first = adapter->DirectFills;
    while (first && MaliWddmFillEnd(first) <= start)
        first = first->Next;
    const UINT64 end = start + bytes;
    const MALI_WDDM_DIRECT_FILL *fill = first;

    /* Validate every span before writing any memory. VidMm's FillAllocationUsingGpuVa
     * leaves AllocationOffsetInBytes == 0 across scratch chunks and may pass hAllocation == NULL
     * for internal allocations; DirectFills strictly bounds every VA page to DirectSegmentCpu. */
    for (UINT64 cursor = start; cursor < end; fill = fill->Next) {
        if (!fill || cursor < fill->VirtualAddress ||
            (args->hAllocation && fill->Allocation && fill->Allocation != args->hAllocation))
            return STATUS_INVALID_PARAMETER;
        const UINT64 relative = cursor - fill->VirtualAddress;
        const UINT64 offset = fill->SegmentOffset + relative;
        const UINT64 next = min(end, MaliWddmFillEnd(fill));
        if (next <= cursor ||
            offset >= MALI_WDDM_DIRECT_SEGMENT_BYTES || next - cursor > MALI_WDDM_DIRECT_SEGMENT_BYTES - offset)
            return STATUS_INVALID_PARAMETER;
        cursor = next;
    }
    fill = first;
    for (UINT64 cursor = start; cursor < end; fill = fill->Next) {
        const UINT64 offset = fill->SegmentOffset + cursor - fill->VirtualAddress;
        const UINT64 next = min(end, MaliWddmFillEnd(fill));
        RtlFillMemoryUlong((PUCHAR)adapter->DirectSegmentCpu + offset, (SIZE_T)(next - cursor), args->FillPattern);
        cursor = next;
    }
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

static NTSTATUS MaliWddmDiscardDirectSegment(MTK_WDDM_DEVICE_EXTENSION *adapter,
                                           const DXGKARG_BUILDPAGINGBUFFER *args)
{
    const UINT64 address = args->DiscardContent.SegmentAddress.QuadPart;
    const UINT64 base = adapter->DirectSegmentAddress.QuadPart;
    if (!adapter->DirectSegmentCpu ||
        args->DiscardContent.SegmentId != MALI_WDDM_SCANOUT_SEGMENT ||
        address < base || address - base >= MALI_WDDM_DIRECT_SEGMENT_BYTES ||
        (address & (PAGE_SIZE - 1u)))
        return STATUS_INVALID_PARAMETER;

    /* VidMm deallocates the range after its scheduler fence. */
    if (args->DiscardContent.hAllocation) {
        MALI_WDDM_DIRECT_FILL **link = &adapter->DirectFills;
        while (*link) {
            if ((*link)->Allocation == args->DiscardContent.hAllocation)
                MaliWddmDropDirectFill(link);
            else
                link = &(*link)->Next;
        }
    }
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS
MaliWddmUpdateCpuPageTable(MTK_WDDM_DEVICE_EXTENSION *adapter,
                          const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update)
{
    volatile UINT64 *table = update->PageTableAddress.CpuVirtual;
    UINT first = update->StartIndex;
    UINT count = update->NumPageTableEntries;
    UINT64 *encoded = adapter->EncodedPageTable;
    PMDL mdl = &adapter->PageTableMdl.Header;
    NTSTATUS status = STATUS_SUCCESS;

    if (update->UpdateMode != DXGK_PAGETABLEUPDATE_CPU_VIRTUAL ||
        update->Flags.Use64KBPages) {
        return STATUS_NOT_SUPPORTED;
    }
    /* VidMm supplies the invalid PTE and its range when evicting a table.
     * Apply that update before the explicit TLB invalidation. */
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !table ||
        (UINT_PTR)table < (UINT_PTR)MmSystemRangeStart ||
        ((UINT_PTR)table & (PAGE_SIZE - 1)) ||
        !update->pPageTableEntries || update->PageTableLevel > MALI_WDDM_ROOT_LEVEL ||
        first >= MALI_WDDM_PTES_PER_TABLE ||
        !count || count > MALI_WDDM_PTES_PER_TABLE - first) {
        return STATUS_INVALID_PARAMETER;
    }

    for (UINT i = 0; i < count; ++i) {
        const DXGK_PTE *entry = update->pPageTableEntries + (update->Flags.Repeat ? 0 : i);
        status = MaliWddmEncodeVidMmPte(adapter, entry, update->PageTableLevel, &encoded[i]);
        if (!NT_SUCCESS(status))
            return status;
    }

    /* The aligned table and validated index range require only one PFN. */
    MmInitializeMdl(mdl, (PVOID)(table + first), count * sizeof(*table));
    __try {
        MmProbeAndLockPages(mdl, KernelMode, IoWriteAccess);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = GetExceptionCode();
    }
    if (NT_SUCCESS(status)) {
#ifdef MALI_WDDM_DIRECT_MEMORY
        status = MaliWddmUpdateFillMappings(adapter, update, table + first, encoded);
#endif
        if (NT_SUCCESS(status)) {
            for (UINT i = 0; i < count; ++i)
                table[first + i] = encoded[i];
            KeMemoryBarrier();
            KeFlushIoBuffers(mdl, FALSE, TRUE);
#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
            MaliWddmTracePrimaryGpuMapping(update);
#endif
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
            if (update->PageTableLevel == MALI_WDDM_ROOT_LEVEL && update->hProcess)
                MaliWddmRecordProcessRoot(adapter, update->hProcess,
                    (UINT64)MmGetMdlPfnArray(mdl)[0] << PAGE_SHIFT, table);
#endif
#ifdef MALI_WDDM_PAGING_COPY
            if (update->PageTableLevel == MALI_WDDM_ROOT_LEVEL)
                MaliWddmRecordPagingRoot(adapter, update->hProcess,
                    (UINT64)MmGetMdlPfnArray(mdl)[0] << PAGE_SHIFT, table);
#endif
        }
        MmUnlockPages(mdl);
    }
    return status;
}


static BOOLEAN MaliPagingRootLoaded(const MALI_WDDM_ENGINE_STATE *engine, UINT64 root)
{
    if (!engine->Registers || !engine->LoadedRoot)
        return FALSE;
#ifdef MALI_WDDM_PAGING_COPY
    if (engine->PagingSourceRoot == root)
        return TRUE;
#endif
    return engine->LoadedRoot == root;
}

/* Called at PASSIVE_LEVEL with SubmitMutex held in a critical region. */
static NTSTATUS MaliWddmFlushPagingRoot(MALI_WDDM_ENGINE_STATE *engine, UINT64 root)
{
    LARGE_INTEGER delay = {.QuadPart = -20000}; /* 2 ms step; preserve reset opportunity on timeout. */
    LONG state = InterlockedCompareExchange(&engine->State, MaliEngineIdle, MaliEngineIdle);
    /* Hold PagingWaitActive across the entire drain so MaliDrainQueueLocked and
     * ISR chaining never launch new jobs while FLUSH_TLB waits for idle. */
    InterlockedExchange(&engine->PagingWaitActive, TRUE);
    for (UINT attempt = 0; state == MaliEngineRunning && attempt < 750u; ++attempt) {
        /* Clear before rechecking so retirement cannot be lost between the
         * state check and the wait. */
        KeClearEvent(&engine->PagingJobRetired);
        state = InterlockedCompareExchange(&engine->State, MaliEngineIdle, MaliEngineIdle);
        const NTSTATUS wait = state == MaliEngineRunning
            ? KeWaitForSingleObject(&engine->PagingJobRetired, Executive, KernelMode, FALSE, &delay)
            : STATUS_SUCCESS;
        if (wait != STATUS_SUCCESS) {
            ExReleaseFastMutexUnsafe(&engine->SubmitMutex);
            ExAcquireFastMutexUnsafe(&engine->SubmitMutex);
            if (!MaliPagingRootLoaded(engine, root)) {
                InterlockedExchange(&engine->PagingWaitActive, FALSE);
                KeSetEvent(&engine->WakeWorker, IO_VIDEO_INCREMENT, FALSE);
                return STATUS_SUCCESS;
            }
        }
        state = InterlockedCompareExchange(&engine->State, MaliEngineIdle, MaliEngineIdle);
    }

    if (state != MaliEngineIdle || !NT_SUCCESS(MaliWddmFlushIdleTlb(engine))) {
        /* A busy or failed AS0 forces a full reload before any subsequent
         * job. VidMm treats a failed FLUSH_TLB as fatal. */
        engine->LoadedRoot = 0;
    }
    InterlockedExchange(&engine->PagingWaitActive, FALSE);
    KeSetEvent(&engine->WakeWorker, IO_VIDEO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

NTSTATUS MtkWddmGpuVaBuildPagingBuffer(
    _In_opt_ PVOID DeviceContext,
    _In_ IN_PDXGKARG_BUILDPAGINGBUFFER pBuildPagingBuffer
)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = DeviceContext;
    MALI_WDDM_ENGINE_STATE *engine;
    NTSTATUS status;

    if (!adapter || !pBuildPagingBuffer || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    if (pBuildPagingBuffer->Operation != DXGK_OPERATION_UPDATE_PAGE_TABLE &&
#ifdef MALI_WDDM_PRESENT_RESIDENCY
        pBuildPagingBuffer->Operation != DXGK_OPERATION_NOTIFY_RESIDENCY &&
#endif
#ifdef MALI_WDDM_DIRECT_MEMORY
        pBuildPagingBuffer->Operation != DXGK_OPERATION_VIRTUAL_FILL &&
        pBuildPagingBuffer->Operation != DXGK_OPERATION_DISCARD_CONTENT &&
#endif
#ifdef MALI_WDDM_PAGING_COPY
        pBuildPagingBuffer->Operation != DXGK_OPERATION_VIRTUAL_TRANSFER &&
#endif
        pBuildPagingBuffer->Operation != DXGK_OPERATION_FLUSH_TLB)
        return STATUS_NOT_SUPPORTED;

    engine = &adapter->Engine;
    /* Serialize CPU paging with root switches and submissions without raising
     * IRQL, since VidMm can supply pageable CPU mappings here. */
    KeEnterCriticalRegion();
    ExAcquireFastMutexUnsafe(&engine->SubmitMutex);
    if (pBuildPagingBuffer->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE) {
        /* Mark PageTableDirty BEFORE writing PTEs (release-ordered atomic) so a
         * concurrent ISR on another ARM64 core cannot chain NextJob without
         * taking SubmitMutex and executing an AS0 TLB flush first. */
        InterlockedExchange(&engine->PageTableDirty, TRUE);
        status = MaliWddmUpdateCpuPageTable(adapter, &pBuildPagingBuffer->UpdatePageTable);
#ifdef MALI_WDDM_PRESENT_RESIDENCY
    } else if (pBuildPagingBuffer->Operation == DXGK_OPERATION_NOTIFY_RESIDENCY) {
        status = MaliWddmNotifyPrimaryResidency(adapter, &pBuildPagingBuffer->NotifyResidency);
#endif
#ifdef MALI_WDDM_DIRECT_MEMORY
    } else if (pBuildPagingBuffer->Operation == DXGK_OPERATION_VIRTUAL_FILL) {
        status = MaliWddmFillDirectSegment(adapter, &pBuildPagingBuffer->FillVirtual);
    } else if (pBuildPagingBuffer->Operation == DXGK_OPERATION_DISCARD_CONTENT) {
        status = MaliWddmDiscardDirectSegment(adapter, pBuildPagingBuffer);
#endif
#ifdef MALI_WDDM_PAGING_COPY
    } else if (pBuildPagingBuffer->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER) {
        status = MaliWddmBuildPagingCopy(adapter, pBuildPagingBuffer);
#endif
    } else if (pBuildPagingBuffer->FlushTlb.RootPageTableAddress.SegmentId != 0) {
        status = STATUS_INVALID_PARAMETER;
    } else if (!MaliPagingRootLoaded(engine, pBuildPagingBuffer->FlushTlb.RootPageTableAddress.SegmentOffset)) {
        /* Full AS0 invalidation on every root switch leaves no other roots cached. */
        status = STATUS_SUCCESS;
    } else {
        status = MaliWddmFlushPagingRoot(engine, pBuildPagingBuffer->FlushTlb.RootPageTableAddress.SegmentOffset);
    }
#ifdef MALI_WDDM_PAGING_COPY
    if (NT_SUCCESS(status) && pBuildPagingBuffer->Operation == DXGK_OPERATION_FLUSH_TLB)
        MaliWddmRecordPagingFlush(adapter, &pBuildPagingBuffer->FlushTlb);
#endif
    ExReleaseFastMutexUnsafe(&engine->SubmitMutex);
    KeLeaveCriticalRegion();
    return status;
}

/* ------------------------------------------------------------------ */
/* Paging Queue Management                                             */
/* ------------------------------------------------------------------ */
NTSTATUS MtkWddmGpuVaCreatePagingQueue(
    _In_opt_ PVOID DeviceContext,
    _Inout_ DXGKARG_CREATEPAGINGQUEUE *pCreatePagingQueue
)
{
    UNREFERENCED_PARAMETER(DeviceContext);
    UNREFERENCED_PARAMETER(pCreatePagingQueue);

    /* Create a paging queue for GPU VA management via DMA */
    /* This allows the GPU to update its own page tables */
    return STATUS_SUCCESS;
}

NTSTATUS MtkWddmGpuVaDestroyPagingQueue(
    _In_opt_ PVOID DeviceContext,
    _In_ const DXGKARG_DESTROYPAGINGQUEUE *pDestroyPagingQueue
)
{
    UNREFERENCED_PARAMETER(DeviceContext);
    UNREFERENCED_PARAMETER(pDestroyPagingQueue);

    return STATUS_SUCCESS;
}

NTSTATUS MtkWddmGpuVaUpdatePagingQueue(
    _In_opt_ PVOID DeviceContext,
    _In_ const DXGKARG_UPDATEPAGINGQUEUE *pUpdatePagingQueue
)
{
    UNREFERENCED_PARAMETER(DeviceContext);
    UNREFERENCED_PARAMETER(pUpdatePagingQueue);

    /* Submit pending paging buffers to the queue */
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* KMD Interface VTable (for UMD callbacks)                            */
/* ------------------------------------------------------------------ */
static NTSTATUS KmdAllocGpuVa(
    _In_ HANDLE KmdDeviceHandle,
    _In_ UINT64 Size,
    _In_ UINT32 Alignment,
    _In_ UINT32 Flags,
    _Out_ UINT64 *pGpuVa,
    _Out_ HANDLE *pAllocationHandle
)
{
    UNREFERENCED_PARAMETER(KmdDeviceHandle);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(pAllocationHandle);

    return MtkWddmVaAlloc(Size, Alignment, pGpuVa);
}

static NTSTATUS KmdFreeGpuVa(
    _In_ HANDLE KmdDeviceHandle,
    _In_ HANDLE AllocationHandle
)
{
    UNREFERENCED_PARAMETER(KmdDeviceHandle);
    UNREFERENCED_PARAMETER(AllocationHandle);
    return STATUS_SUCCESS;
}

static NTSTATUS KmdMapGpuVa(
    _In_ HANDLE KmdDeviceHandle,
    _In_ HANDLE AllocationHandle,
    _In_ UINT64 GpuVa,
    _In_ UINT32 PageTableFlags
)
{
    UNREFERENCED_PARAMETER(KmdDeviceHandle);
    UNREFERENCED_PARAMETER(AllocationHandle);
    UNREFERENCED_PARAMETER(GpuVa);
    UNREFERENCED_PARAMETER(PageTableFlags);
    return STATUS_SUCCESS;
}

static NTSTATUS KmdUnmapGpuVa(
    _In_ HANDLE KmdDeviceHandle,
    _In_ HANDLE AllocationHandle,
    _In_ UINT64 GpuVa
)
{
    UNREFERENCED_PARAMETER(KmdDeviceHandle);
    UNREFERENCED_PARAMETER(AllocationHandle);
    UNREFERENCED_PARAMETER(GpuVa);
    return STATUS_SUCCESS;
}

static NTSTATUS KmdCreateSyncObject(
    _In_ HANDLE KmdDeviceHandle,
    _In_ UINT32 Type,
    _Out_ HANDLE *pSyncObjectHandle
)
{
    UNREFERENCED_PARAMETER(KmdDeviceHandle);
    UNREFERENCED_PARAMETER(Type);
    UNREFERENCED_PARAMETER(pSyncObjectHandle);
    return STATUS_SUCCESS;
}

static NTSTATUS KmdDestroySyncObject(
    _In_ HANDLE KmdDeviceHandle,
    _In_ HANDLE SyncObjectHandle
)
{
    UNREFERENCED_PARAMETER(KmdDeviceHandle);
    UNREFERENCED_PARAMETER(SyncObjectHandle);
    return STATUS_SUCCESS;
}

static NTSTATUS KmdSignalSyncObject(
    _In_ HANDLE KmdDeviceHandle,
    _In_ HANDLE SyncObjectHandle,
    _In_ UINT64 FenceValue
)
{
    UNREFERENCED_PARAMETER(KmdDeviceHandle);
    UNREFERENCED_PARAMETER(SyncObjectHandle);
    UNREFERENCED_PARAMETER(FenceValue);
    return STATUS_SUCCESS;
}

static NTSTATUS KmdWaitSyncObject(
    _In_ HANDLE KmdDeviceHandle,
    _In_ HANDLE SyncObjectHandle,
    _In_ UINT64 FenceValue,
    _In_ UINT32 TimeoutMs
)
{
    UNREFERENCED_PARAMETER(KmdDeviceHandle);
    UNREFERENCED_PARAMETER(SyncObjectHandle);
    UNREFERENCED_PARAMETER(FenceValue);
    UNREFERENCED_PARAMETER(TimeoutMs);
    return STATUS_SUCCESS;
}

/* Global KMD interface vtable (returned to UMD) */
const MTK_WDDM_UMD_KMD_INTERFACE g_MtkWddmKmdInterface = {
    .Version = MTK_WDDM_UMD_KMD_INTERFACE_VERSION,
    .Size = sizeof(MTK_WDDM_UMD_KMD_INTERFACE),
    .KmdAllocGpuVa = KmdAllocGpuVa,
    .KmdFreeGpuVa = KmdFreeGpuVa,
    .KmdMapGpuVa = KmdMapGpuVa,
    .KmdUnmapGpuVa = KmdUnmapGpuVa,
    .KmdCreateSyncObject = KmdCreateSyncObject,
    .KmdDestroySyncObject = KmdDestroySyncObject,
    .KmdSignalSyncObject = KmdSignalSyncObject,
    .KmdWaitSyncObject = KmdWaitSyncObject,
    .Reserved = {0}
};
