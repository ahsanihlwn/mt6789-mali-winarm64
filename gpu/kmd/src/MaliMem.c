/*
 * MaliMem.c  -  GPU buffer object allocator for the Windows KMD.
 *
 * BOs are physically-contiguous, non-cached allocations. Their GPU address is
 * their physical address (identity MMU), and they are mapped to the calling
 * process on demand through an MDL.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ntddk.h>
#include <wdf.h>
#include "MaliKmd.h"

#define MALI_BO_TAG          'loMB'
#define MALI_BO_MAX_SIZE     (256ull * 1024ull * 1024ull)

/*
 * A failed job can still be in flight when the UMD process tears down and
 * frees its BOs. With the identity MMU a late GPU write would then land in
 * recycled non-paged pool and can take down a critical process. Keep the
 * backing store (and its MMU mapping) alive for longer than the longest job
 * timeout after the UMD-visible free. This is the kernel-side equivalent of
 * the PANVK_DBG_FREE_DELAY_MS diagnostic used on the Linux reference stack.
 */
#define MALI_BO_RETIRE_TICKS  (80000000ull)   /* 100ns units: 8 seconds */

static VOID MaliFreeBoMemory(PMALI_KMD_DEVICE Ctx, PMALI_BO Bo)
{
    MaliMmuUnmap(Ctx, Bo->PhysBase, Bo->Size);

    if (Bo->Mdl != NULL) {
        IoFreeMdl(Bo->Mdl);
        Bo->Mdl = NULL;
    }
    if (Bo->SystemVa != NULL) {
        MmFreeContiguousMemory(Bo->SystemVa);
        Bo->SystemVa = NULL;
    }
    ExFreePoolWithTag(Bo, MALI_BO_TAG);
}

/* Full free, used by device cleanup where no GPU work can be outstanding. */
static VOID MaliFreeBo(PMALI_KMD_DEVICE Ctx, PMALI_BO Bo)
{
    MaliMemUnmapUser(Ctx, Bo);
    MaliFreeBoMemory(Ctx, Bo);
}

/* Free retired BOs whose grace period has elapsed. */
static VOID MaliMemReapRetired(PMALI_KMD_DEVICE Ctx)
{
    LIST_ENTRY Temp;
    PLIST_ENTRY Entry;
    ULONG64 Now = KeQueryInterruptTime();

    InitializeListHead(&Temp);
    KeAcquireGuardedMutex(&Ctx->BoLock);
    Entry = Ctx->RetiredBoList.Flink;
    while (Entry != &Ctx->RetiredBoList) {
        PLIST_ENTRY Next = Entry->Flink;
        PMALI_BO Bo = CONTAINING_RECORD(Entry, MALI_BO, Link);
        if (Now - Bo->RetireTick >= MALI_BO_RETIRE_TICKS) {
            RemoveEntryList(Entry);
            InsertTailList(&Temp, Entry);
        }
        Entry = Next;
    }
    KeReleaseGuardedMutex(&Ctx->BoLock);

    while (!IsListEmpty(&Temp)) {
        Entry = RemoveHeadList(&Temp);
        MaliFreeBoMemory(Ctx, CONTAINING_RECORD(Entry, MALI_BO, Link));
    }
}

NTSTATUS MaliMemInitialize(PMALI_KMD_DEVICE Ctx)
{
    InitializeListHead(&Ctx->BoList);
    InitializeListHead(&Ctx->RetiredBoList);
    KeInitializeGuardedMutex(&Ctx->BoLock);
    Ctx->NextBoHandle = 1;
    return STATUS_SUCCESS;
}

NTSTATUS MaliMemAlloc(PMALI_KMD_DEVICE Ctx, ULONG Size, ULONG Flags, PMALI_BO *Out)
{
    PHYSICAL_ADDRESS Low, High, Boundary;
    PMALI_BO Bo;
    UINT64 Rounded;
    NTSTATUS Status;

    if (Size == 0 || (UINT64)Size > MALI_BO_MAX_SIZE) {
        return STATUS_INVALID_PARAMETER;
    }

    MaliMemReapRetired(Ctx);

    Rounded = ((UINT64)Size + MALI_PAGE_SIZE - 1) & ~(MALI_PAGE_SIZE - 1);

    Bo = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*Bo), MALI_BO_TAG);
    if (Bo == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Bo->Flags = Flags;
    Bo->Size  = Rounded;

    Low.QuadPart      = 0;
    High.QuadPart     = MALI_VA_LIMIT - 1;
    Boundary.QuadPart = 0;

    Bo->SystemVa = MmAllocateContiguousMemorySpecifyCache(
        (SIZE_T)Rounded, Low, High, Boundary, MmNonCached);
    if (Bo->SystemVa == NULL) {
        ExFreePoolWithTag(Bo, MALI_BO_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Bo->SystemVa, (SIZE_T)Rounded);
    Bo->PhysBase = MmGetPhysicalAddress(Bo->SystemVa).QuadPart;

    /* Identity-map into the GPU page tables immediately. */
    Status = MaliMmuMap(Ctx, Bo->PhysBase, Rounded);
    if (!NT_SUCCESS(Status)) {
        MmFreeContiguousMemory(Bo->SystemVa);
        ExFreePoolWithTag(Bo, MALI_BO_TAG);
        return Status;
    }

    Bo->Mdl = IoAllocateMdl(Bo->SystemVa, (ULONG)Rounded, FALSE, FALSE, NULL);
    if (Bo->Mdl != NULL) {
        MmBuildMdlForNonPagedPool(Bo->Mdl);
    }

    KeAcquireGuardedMutex(&Ctx->BoLock);
    Bo->Handle = Ctx->NextBoHandle++;
    if (Ctx->NextBoHandle == 0) {
        Ctx->NextBoHandle = 1;
    }
    InsertTailList(&Ctx->BoList, &Bo->Link);
    KeReleaseGuardedMutex(&Ctx->BoLock);

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
               "MaliKmd: BO #%u size 0x%llx PA 0x%llx\n",
               Bo->Handle, (unsigned long long)Bo->Size,
               (unsigned long long)Bo->PhysBase);

    *Out = Bo;
    return STATUS_SUCCESS;
}

NTSTATUS MaliMemGetInfo(PMALI_KMD_DEVICE Ctx, ULONG Handle, MALI_KMD_BO_INFO *Out)
{
    PLIST_ENTRY Entry;

    if (Out == NULL) return STATUS_INVALID_PARAMETER;
    KeAcquireGuardedMutex(&Ctx->BoLock);
    for (Entry = Ctx->BoList.Flink; Entry != &Ctx->BoList; Entry = Entry->Flink) {
        PMALI_BO Bo = CONTAINING_RECORD(Entry, MALI_BO, Link);
        if (Bo->Handle == Handle) {
            /* Copy while the list lock prevents removal and free. */
            Out->Flags = Bo->Flags;
            Out->Size = Bo->Size;
            Out->GpuVa = Bo->PhysBase;
            Out->PhysBase = Bo->PhysBase;
            Out->UserVa = (UINT64)(ULONG_PTR)Bo->UserVa;
            KeReleaseGuardedMutex(&Ctx->BoLock);
            return STATUS_SUCCESS;
        }
    }
    KeReleaseGuardedMutex(&Ctx->BoLock);
    return STATUS_NOT_FOUND;
}

NTSTATUS MaliMemFree(PMALI_KMD_DEVICE Ctx, ULONG Handle)
{
    PLIST_ENTRY Entry;
    PMALI_BO Bo = NULL;

    KeAcquireGuardedMutex(&Ctx->BoLock);
    for (Entry = Ctx->BoList.Flink; Entry != &Ctx->BoList; Entry = Entry->Flink) {
        PMALI_BO Candidate = CONTAINING_RECORD(Entry, MALI_BO, Link);
        if (Candidate->Handle == Handle) {
            RemoveEntryList(&Candidate->Link);
            Bo = Candidate;
            break;
        }
    }
    KeReleaseGuardedMutex(&Ctx->BoLock);

    if (Bo == NULL) {
        return STATUS_NOT_FOUND;
    }

    /*
     * Drop the user mapping in the caller's process now, but keep the pages
     * and the GPU mapping out of the recycling pool until the grace period
     * expires. A still-running job then faults into a valid BO instead of
     * scribbling over kernel memory.
     */
    MaliMemUnmapUser(Ctx, Bo);
    Bo->RetireTick = KeQueryInterruptTime();

    KeAcquireGuardedMutex(&Ctx->BoLock);
    InsertTailList(&Ctx->RetiredBoList, &Bo->Link);
    KeReleaseGuardedMutex(&Ctx->BoLock);

    MaliMemReapRetired(Ctx);
    return STATUS_SUCCESS;
}

NTSTATUS MaliMemMapUser(PMALI_KMD_DEVICE Ctx, PMALI_BO Bo, PVOID *UserVa)
{
    UNREFERENCED_PARAMETER(Ctx);

    if (Bo->UserMapped && Bo->UserVa != NULL) {
        *UserVa = Bo->UserVa;
        return STATUS_SUCCESS;
    }
    if (Bo->Mdl == NULL) {
        return STATUS_UNSUCCESSFUL;
    }

    /* UserMode mapping failures raise an exception rather than reliably
     * returning NULL. Keep the failure inside the IOCTL path. */
    __try {
        Bo->UserVa = MmMapLockedPagesSpecifyCache(
            Bo->Mdl, UserMode, MmNonCached, NULL, FALSE,
            NormalPagePriority | MdlMappingNoExecute);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
    if (Bo->UserVa == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Bo->UserMapped = TRUE;
    Bo->OwnerPid   = PsGetCurrentProcessId();
    *UserVa = Bo->UserVa;
    return STATUS_SUCCESS;
}

VOID MaliMemUnmapUser(PMALI_KMD_DEVICE Ctx, PMALI_BO Bo)
{
    UNREFERENCED_PARAMETER(Ctx);

    if (Bo->UserMapped && Bo->UserVa != NULL && Bo->Mdl != NULL) {
        /*
         * The mapping lives in the owning process. If the process is already
         * gone the mapping was torn down with it, so only unmap from the owner.
         */
        if (Bo->OwnerPid == NULL || Bo->OwnerPid == PsGetCurrentProcessId()) {
            MmUnmapLockedPages(Bo->UserVa, Bo->Mdl);
        }
        Bo->UserVa = NULL;
        Bo->UserMapped = FALSE;
        Bo->OwnerPid = NULL;
    }
}

VOID MaliMemCleanup(PMALI_KMD_DEVICE Ctx)
{
    PLIST_ENTRY List[2] = { &Ctx->BoList, &Ctx->RetiredBoList };
    ULONG i;

    for (i = 0; i < 2; i++) {
        for (;;) {
            PLIST_ENTRY Entry;
            PMALI_BO Bo;

            KeAcquireGuardedMutex(&Ctx->BoLock);
            if (IsListEmpty(List[i])) {
                KeReleaseGuardedMutex(&Ctx->BoLock);
                break;
            }
            Entry = RemoveHeadList(List[i]);
            KeReleaseGuardedMutex(&Ctx->BoLock);

            Bo = CONTAINING_RECORD(Entry, MALI_BO, Link);
            MaliFreeBo(Ctx, Bo);
        }
    }
}
