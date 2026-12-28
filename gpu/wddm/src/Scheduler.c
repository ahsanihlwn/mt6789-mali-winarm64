/*
 * Scheduler.c  -  WDDM Scheduler (Context, SubmitCommand, Sync, Paging Queue)
 *
 * Context and DMA packet dispatch for the Valhall job manager.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ntddk.h>
#include <wdf.h>
#include "mtk_wddm.h"
#include "mtk_wddm_soc.h"
#include "mali_aarch64_pte.h"

#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
#include <TraceLoggingProvider.h>
TRACELOGGING_DECLARE_PROVIDER(MaliWddmProvider);
#endif

/* ------------------------------------------------------------------ */
/* Context                                                            */
/* ------------------------------------------------------------------ */
typedef struct _MTK_WDDM_CONTEXT {
    UINT32 Magic;
    const MTK_WDDM_DEVICE_EXTENSION *Adapter;
    UINT32 NodeOrdinal;
    volatile LONG64 RootPageTable;
    BOOLEAN DesktopCompositor;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    const MTK_WDDM_LOGICAL_DEVICE *Device;
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
    UINT CreateFlags;
#endif
#endif
#ifdef MALI_WDDM_PAGING_COPY
    BOOLEAN System;
#endif
} MTK_WDDM_CONTEXT;

NTSTATUS APIENTRY MtkWddmDxgkCreateContext(
    IN_CONST_HANDLE hDevice,
    _Inout_ INOUT_PDXGKARG_CREATECONTEXT pCreateContext
)
{
    const MTK_WDDM_LOGICAL_DEVICE *device = hDevice;
    MTK_WDDM_CONTEXT *context;

    if (!device)
        return STATUS_INVALID_HANDLE;
    const MTK_WDDM_DEVICE_EXTENSION *adapter = device->Adapter;
    if (!adapter || !pCreateContext || pCreateContext->NodeOrdinal >= adapter->EngineCount)
        return STATUS_INVALID_PARAMETER;

    context = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*context), 'MtkC');
    if (!context)
        return STATUS_INSUFFICIENT_RESOURCES;

    context->Magic = MALI_WDDM_CONTEXT_MAGIC;
    context->Adapter = adapter;
    context->NodeOrdinal = pCreateContext->NodeOrdinal;
    context->RootPageTable = -1;
    context->DesktopCompositor = device->DesktopCompositor;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    context->Device = device;
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
    context->CreateFlags = pCreateContext->Flags.Value;
#endif
#endif
#ifdef MALI_WDDM_PAGING_COPY
    context->System = pCreateContext->Flags.SystemContext != 0;
#endif
    RtlZeroMemory(&pCreateContext->ContextInfo, sizeof(pCreateContext->ContextInfo));
    pCreateContext->ContextInfo.DmaBufferSize = PAGE_SIZE;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (!pCreateContext->Flags.SystemContext) {
        pCreateContext->ContextInfo.DmaBufferPrivateDataSize = sizeof(MALI_WDDM_PRESENT_PACKET);
    }
#endif
    if (pCreateContext->Flags.VirtualAddressing) {
        pCreateContext->ContextInfo.DmaBufferSegmentSet = MALI_WDDM_APERTURE_SET;
    }
    if (pCreateContext->Flags.GdiContext) {
        pCreateContext->ContextInfo.AllocationListSize = DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
    } else if (!pCreateContext->Flags.SystemContext) {
        pCreateContext->ContextInfo.AllocationListSize = 64u;
    }
    pCreateContext->ContextInfo.Caps.NoPatchingRequired = TRUE;
    pCreateContext->hContext = context;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MtkWddmDxgkDestroyContext(IN_CONST_HANDLE hContext)
{
    MTK_WDDM_CONTEXT *pContext = (MTK_WDDM_CONTEXT*)hContext;
    if (!pContext) return STATUS_INVALID_HANDLE;

    pContext->Magic = 0;
    ExFreePoolWithTag(pContext, 'MtkC');
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MaliWddmPresent(IN_CONST_HANDLE hContext, INOUT_PDXGKARG_PRESENT args)
{
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if (!hContext)
        return STATUS_INVALID_HANDLE;
    /* WDDM 2.4+ SupportContextlessPresent: Dxgkrnl may pass either an
     * MTK_WDDM_CONTEXT (contextful) or MTK_WDDM_LOGICAL_DEVICE (contextless). */
    const UINT32 magic = *(const UINT32 *)hContext;
    const MTK_WDDM_LOGICAL_DEVICE *device = NULL;
    if (magic == MALI_WDDM_CONTEXT_MAGIC) {
        const MTK_WDDM_CONTEXT *context = (const MTK_WDDM_CONTEXT *)hContext;
        device = context->Device;
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
        if (args && args->Flags.Blt && args->Flags.Rotate && KeGetCurrentIrql() == PASSIVE_LEVEL &&
            TraceLoggingProviderEnabled(MaliWddmProvider, 4, 0)) {
            TraceLoggingWrite(MaliWddmProvider, "PresentRotateContext",
                TraceLoggingLevel(4),
                TraceLoggingUInt64(MaliWddmPresentTraceProcessId(context->Device->Process), "ProcessId"),
                TraceLoggingUInt32(context->CreateFlags, "CreateFlags"),
                TraceLoggingUInt32(context->NodeOrdinal, "Node"),
                TraceLoggingBoolean(context->DesktopCompositor, "DesktopCompositor"),
                TraceLoggingBoolean(InterlockedCompareExchange64(
                    (volatile LONG64 *)&context->RootPageTable, -1, -1) != -1, "HasGpuRoot"));
        }
#endif
    } else if (magic == MALI_WDDM_DEVICE_MAGIC) {
        device = (const MTK_WDDM_LOGICAL_DEVICE *)hContext;
    } else {
        return STATUS_INVALID_HANDLE;
    }
    return MaliWddmValidateDirectPresent(device, args);
#else
    UNREFERENCED_PARAMETER(hContext);
    UNREFERENCED_PARAMETER(args);
    return STATUS_NOT_SUPPORTED;
#endif
}

SIZE_T APIENTRY
MaliWddmGetRootPageTableSize(IN_CONST_HANDLE hAdapter,
                            INOUT_PDXGKARG_GETROOTPAGETABLESIZE args)
{
    const UINT entries = PAGE_SIZE / sizeof(UINT64);

    if (!hAdapter || !args || args->PhysicalAdapterIndex || args->NumberOfPte > entries)
        return 0;
    args->NumberOfPte = entries;
    return PAGE_SIZE;
}

VOID APIENTRY
MaliWddmSetRootPageTable(IN_CONST_HANDLE hAdapter,
                        IN_CONST_PDXGKARG_SETROOTPAGETABLE args)
{
    MTK_WDDM_CONTEXT *context;
    LONG64 root = -1;

    if (!hAdapter || !args || !args->hContext)
        return;
    context = args->hContext;
    if (context->Adapter != hAdapter)
        return;
    if (args->Address.SegmentId == 0 &&
        args->NumEntries > 0 && args->NumEntries <= PAGE_SIZE / sizeof(UINT64) &&
        args->Address.SegmentOffset &&
        MaliPteAddressValid(args->Address.SegmentOffset)) {
        root = args->Address.SegmentOffset;
    }
    InterlockedExchange64(&context->RootPageTable, root);
}

NTSTATUS APIENTRY
MaliWddmSubmitCommandVirtual(IN_CONST_HANDLE hAdapter,
                             IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL args)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = hAdapter;
    MTK_WDDM_CONTEXT *context;
    LONG64 root;

    if (!adapter || !args || args->EngineOrdinal != 0 || args->NodeOrdinal >= adapter->EngineCount)
        return STATUS_INVALID_PARAMETER;
    context = args->hContext;
    if (args->Flags.Paging) {
        DXGK_SUBMITCOMMANDFLAGS flags = args->Flags;

        flags.Paging = flags.ContextSwitch = flags.Resubmission = 0;
        if (flags.Value || args->DmaBufferUmdPrivateDataSize ||
            (context && (context->Adapter != adapter || context->NodeOrdinal != args->NodeOrdinal)))
            return STATUS_INVALID_PARAMETER;
        if (!args->DmaBufferSize && !args->DmaBufferPrivateDataSize)
            return MaliWddmSubmitFence(adapter, args->NodeOrdinal, args->SubmissionFenceId);
#ifdef MALI_WDDM_PAGING_COPY
        MALI_WDDM_COPY_PACKET copy;
        if (args->Flags.ContextSwitch || args->NodeOrdinal || !context || !context->System)
            return STATUS_INVALID_PARAMETER;
        const NTSTATUS status = MaliWddmReadPagingCopyVirtual(args, &copy);
        if (!NT_SUCCESS(status))
            return status;
        return MaliWddmSubmitPagingCopy(adapter, args->NodeOrdinal, args->SubmissionFenceId, &copy);
#else
        return STATUS_INVALID_PARAMETER;
#endif
    }
    if (args->Flags.NullRendering || args->Flags.ContextSwitch)
        return MaliWddmSubmitHardwareJob(adapter, args, 0, FALSE);
    if (!context || context->Adapter != adapter || args->NodeOrdinal != context->NodeOrdinal)
        return STATUS_INVALID_PARAMETER;

    root = InterlockedCompareExchange64(&context->RootPageTable, -1, -1);
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    if ((args->Flags.Present || args->Flags.RedirectedPresent) &&
        MaliWddmIsPresentPacket(args->pDmaBufferPrivateData, args->DmaBufferPrivateDataSize)) {
        DXGK_SUBMITCOMMANDFLAGS check = args->Flags;
        check.Present = check.RedirectedPresent = check.Flip = check.FlipWithNoWait = check.Resubmission = 0;
        if (check.Value || !context->Device || !context->Device->Process)
            return STATUS_INVALID_PARAMETER;
        UINT64 presentRoot = (root != -1) ? (UINT64)root : 0ull;
        UINT32 rootSrc = presentRoot ? 1u : 0u;
        if (!presentRoot) {
            presentRoot = MaliWddmGetProcessRootAddress(adapter, context->Device->Process);
            if (presentRoot)
                rootSrc = 2u;
        }
        MALI_WDDM_PRESENT_PACKET packet;
        const NTSTATUS pktStatus = presentRoot
            ? MaliWddmReadPresentPacketVirtual(args, &packet)
            : STATUS_INVALID_PARAMETER;
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
        if (TraceLoggingProviderEnabled(MaliWddmProvider, 4, 0)) {
            TraceLoggingWrite(MaliWddmProvider, "PresentRotateSubmit",
                TraceLoggingLevel(4),
                TraceLoggingBoolean(TRUE, "Virtual"),
                TraceLoggingUInt32(rootSrc, "RootSource"),
                TraceLoggingUInt64(presentRoot, "Root"),
                TraceLoggingUInt32(args->Flags.Value, "Flags"),
                TraceLoggingNTStatus(pktStatus, "PacketStatus"));
        }
#endif
        if (!NT_SUCCESS(pktStatus))
            return pktStatus;
        return MaliWddmSubmitPresentCopy(adapter, args->NodeOrdinal, args->SubmissionFenceId,
                                         presentRoot, context->Device->Process,
                                         context->DesktopCompositor, &packet);
    }
#endif
    if (root == -1)
        return STATUS_INVALID_PARAMETER;
    return MaliWddmSubmitHardwareJob(adapter, args, (UINT64)root, context->DesktopCompositor);
}

/* ------------------------------------------------------------------ */
/* Submit Command                                                      */
/* ------------------------------------------------------------------ */
NTSTATUS MtkWddmSchedulerSubmitCommand(
    _In_opt_ PVOID DeviceContext,
    _In_ IN_CONST_PDXGKARG_SUBMITCOMMAND pSubmitCommand
)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = DeviceContext;
    const MTK_WDDM_CONTEXT *context;
    DXGK_SUBMITCOMMANDFLAGS flags;
    UINT node;

    if (!adapter || !pSubmitCommand || pSubmitCommand->EngineOrdinal)
        return STATUS_INVALID_PARAMETER;
    context = pSubmitCommand->hContext;
    if (context && context->Adapter != adapter)
        return STATUS_INVALID_PARAMETER;
    node = context ? context->NodeOrdinal : pSubmitCommand->NodeOrdinal;
    if (node >= adapter->EngineCount)
        return STATUS_INVALID_PARAMETER;

    flags = pSubmitCommand->Flags;
    if (flags.Paging) {
#ifdef MALI_WDDM_PAGING_COPY
        if (pSubmitCommand->DmaBufferSubmissionStartOffset != pSubmitCommand->DmaBufferSubmissionEndOffset) {
            MALI_WDDM_COPY_PACKET copy;
            flags.Paging = flags.Resubmission = 0;
            if (flags.Value || node || (context && !context->System))
                return STATUS_INVALID_PARAMETER;
            const NTSTATUS status = MaliWddmReadPagingCopy(pSubmitCommand, &copy);
            if (!NT_SUCCESS(status))
                return status;
            return MaliWddmSubmitPagingCopy(adapter, node,
                                           pSubmitCommand->SubmissionFenceId, &copy);
        }
#endif
        /* CPU paging and the switch from a paging context to the null context
         * retire in queue order. Neither carries hardware or private data. */
        if (pSubmitCommand->DmaBufferSubmissionStartOffset != pSubmitCommand->DmaBufferSubmissionEndOffset ||
            pSubmitCommand->DmaBufferSubmissionEndOffset > pSubmitCommand->DmaBufferSize ||
            (pSubmitCommand->DmaBufferPrivateDataSize &&
             (pSubmitCommand->DmaBufferPrivateDataSubmissionStartOffset !=
              pSubmitCommand->DmaBufferPrivateDataSubmissionEndOffset ||
              pSubmitCommand->DmaBufferPrivateDataSubmissionEndOffset > pSubmitCommand->DmaBufferPrivateDataSize)))
            return STATUS_NOT_SUPPORTED;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    } else if ((flags.Present || flags.RedirectedPresent) && !flags.NullRendering && !flags.ContextSwitch) {
        MALI_WDDM_PRESENT_PACKET packet;
        flags.Present = flags.RedirectedPresent = flags.Flip = flags.FlipWithNoWait = flags.Resubmission = 0;
        if (flags.Value || !context || !context->Device || !context->Device->Process)
            return STATUS_INVALID_PARAMETER;
        const LONG64 ctxRoot = InterlockedCompareExchange64((volatile LONG64 *)&context->RootPageTable, -1, -1);
        UINT64 presentRoot = (ctxRoot != -1) ? (UINT64)ctxRoot : 0ull;
        UINT32 rootSrc = presentRoot ? 1u : 0u;
        if (!presentRoot) {
            presentRoot = MaliWddmGetProcessRootAddress(adapter, context->Device->Process);
            if (presentRoot)
                rootSrc = 2u;
        }
        const NTSTATUS pktStatus = presentRoot
            ? MaliWddmReadPresentPacket(pSubmitCommand, &packet)
            : STATUS_INVALID_PARAMETER;
#ifdef MALI_WDDM_STARTUP_TRACE_ETW_ONLY
        if (TraceLoggingProviderEnabled(MaliWddmProvider, 4, 0)) {
            TraceLoggingWrite(MaliWddmProvider, "PresentRotateSubmit",
                TraceLoggingLevel(4),
                TraceLoggingBoolean(FALSE, "Virtual"),
                TraceLoggingUInt32(rootSrc, "RootSource"),
                TraceLoggingUInt64(presentRoot, "Root"),
                TraceLoggingUInt32(pSubmitCommand->Flags.Value, "Flags"),
                TraceLoggingNTStatus(pktStatus, "PacketStatus"));
        }
#endif
        if (!NT_SUCCESS(pktStatus))
            return pktStatus;
        return MaliWddmSubmitPresentCopy(adapter, node, pSubmitCommand->SubmissionFenceId,
                                         presentRoot, context->Device->Process,
                                         context->DesktopCompositor, &packet);
#endif
    } else if (!flags.ContextSwitch && !flags.NullRendering) {
        return STATUS_NOT_SUPPORTED;
    }

    flags.Paging = flags.ContextSwitch = flags.NullRendering = flags.Resubmission = 0;
    if (flags.Value)
        return STATUS_NOT_SUPPORTED;
    return MaliWddmSubmitFence(adapter, node, pSubmitCommand->SubmissionFenceId);
}

/* ------------------------------------------------------------------ */
/* Synchronization Objects (Timeline Semaphores / Fences)              */
/* ------------------------------------------------------------------ */
typedef struct _MTK_WDDM_SYNC_OBJECT {
    UINT32 Type;              /* MTK_SYNC_OBJ_TYPE_* */
    UINT64 CurrentValue;
    KSPIN_LOCK Lock;
    /* TODO: Wait list for WaitSyncObject */
} MTK_WDDM_SYNC_OBJECT;

NTSTATUS MtkWddmSchedulerCreateSyncObject(
    _In_opt_ PVOID DeviceContext,
    _Inout_ DXGKARG_CREATESYNCHRONIZATIONOBJECT *pCreateSyncObject
)
{
    UNREFERENCED_PARAMETER(DeviceContext);

    MTK_WDDM_SYNC_OBJECT *pSync = (MTK_WDDM_SYNC_OBJECT*)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                                                sizeof(MTK_WDDM_SYNC_OBJECT),
                                                                                'MtkS');
    if (!pSync) return STATUS_INSUFFICIENT_RESOURCES;

    pSync->Type = (UINT32)pCreateSyncObject->Type;  /* DXGK_SYNCHRONIZATION_* */
    pSync->CurrentValue = pCreateSyncObject->InitialValue;
    KeInitializeSpinLock(&pSync->Lock);

    pCreateSyncObject->hSyncObject = (HANDLE)pSync;

    DbgPrint("MaliWddm: CreateSyncObject - Type %u, Initial %llu, Handle %p\n",
             pSync->Type, pSync->CurrentValue, pCreateSyncObject->hSyncObject);

    return STATUS_SUCCESS;
}

NTSTATUS MtkWddmSchedulerDestroySyncObject(
    _In_opt_ PVOID DeviceContext,
    _In_ const DXGKARG_DESTROYSYNCHRONIZATIONOBJECT *pDestroySyncObject
)
{
    UNREFERENCED_PARAMETER(DeviceContext);

    MTK_WDDM_SYNC_OBJECT *pSync = (MTK_WDDM_SYNC_OBJECT*)pDestroySyncObject->hSyncObject;
    if (!pSync) return STATUS_INVALID_HANDLE;

    ExFreePoolWithTag(pSync, 'MtkS');
    return STATUS_SUCCESS;
}

NTSTATUS MtkWddmSchedulerSignalSyncObject(
    _In_opt_ PVOID DeviceContext,
    _In_ const DXGKARG_SIGNALSYNCHRONIZATIONOBJECT *pSignalSyncObject
)
{
    UNREFERENCED_PARAMETER(DeviceContext);

    MTK_WDDM_SYNC_OBJECT *pSync = (MTK_WDDM_SYNC_OBJECT*)pSignalSyncObject->hSyncObject;
    if (!pSync) return STATUS_INVALID_HANDLE;

    KIRQL oldIrql;
    KeAcquireSpinLock(&pSync->Lock, &oldIrql);
    pSync->CurrentValue = pSignalSyncObject->FenceValue;
    KeReleaseSpinLock(&pSync->Lock, oldIrql);

    /* TODO: Wake waiters */

    return STATUS_SUCCESS;
}

NTSTATUS MtkWddmSchedulerWaitSyncObject(
    _In_opt_ PVOID DeviceContext,
    _In_ const DXGKARG_WAITSYNCHRONIZATIONOBJECT *pWaitSyncObject
)
{
    UNREFERENCED_PARAMETER(DeviceContext);

    MTK_WDDM_SYNC_OBJECT *pSync = (MTK_WDDM_SYNC_OBJECT*)pWaitSyncObject->hSyncObject;
    if (!pSync) return STATUS_INVALID_HANDLE;

    /* Simple spin wait for now - TODO: proper wait with timeout */
    LARGE_INTEGER timeout;
    timeout.QuadPart = -10000LL * (LONG)pWaitSyncObject->Timeout;  /* 100ns units */

    while (TRUE) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&pSync->Lock, &oldIrql);
        BOOLEAN signaled = (pSync->CurrentValue >= pWaitSyncObject->FenceValue);
        KeReleaseSpinLock(&pSync->Lock, oldIrql);

        if (signaled) break;

        if (pWaitSyncObject->Timeout == 0) {
            return STATUS_TIMEOUT;
        }

        KeDelayExecutionThread(KernelMode, FALSE, &timeout);
    }

    return STATUS_SUCCESS;
}

NTSTATUS MtkWddmSchedulerQueryCurrentFence(
    _In_opt_ PVOID DeviceContext,
    _Inout_ INOUT_PDXGKARG_QUERYCURRENTFENCE pQueryCurrentFence
)
{
    return MaliWddmQueryHardwareFence(DeviceContext, pQueryCurrentFence);
}

