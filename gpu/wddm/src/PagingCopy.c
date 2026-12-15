/* SPDX-License-Identifier: MIT */
#include <ntifs.h>
#include "mtk_wddm.h"
#include "mali_job_root.h"

#define PAGING_JOB_OFFSET 0x80u
#define PAGING_COPY_GROUP_BYTES 512u
#define PAGING_COPY_SIGNATURE 'pCyM'

C_ASSERT(PAGE_SIZE == MALI_JOB_ROOT_ENTRIES * sizeof(UINT64));
C_ASSERT(MALI_JOB_GPU_VA_LIMIT == (1ull << MTK_WDDM_GPU_VA_BITS));

/* A read-only mirror, a private root, three private lower levels, and one
 * GPU job page. The private root borrows VidMm's lower tables for the data
 * mappings. Only the private job page is explicitly executable. */
enum {
    PagingMirror,
    PagingPrivateRoot,
    PagingLevel1,
    PagingLevel2,
    PagingLevel3,
    PagingJob,
    PagingPageCount
};

static UINT64 *PagingPage(const MALI_WDDM_PAGING_COPY_STATE *paging, UINT page)
{
    return (UINT64 *)(paging->Cpu + page * PAGE_SIZE);
}

static UINT64 PagingPageAddress(const MALI_WDDM_PAGING_COPY_STATE *paging, UINT page)
{
    return (UINT64)paging->Address.QuadPart + page * PAGE_SIZE;
}

NTSTATUS MaliWddmAllocatePagingCopy(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_WDDM_PAGING_COPY_STATE *paging = &adapter->PagingCopy;
    PDMA_ADAPTER dma = adapter->DirectSegmentDma;
    PHYSICAL_ADDRESS limit = {.QuadPart = MAXULONG};
    const ULONG bytes = PagingPageCount * PAGE_SIZE;
    PHYSICAL_ADDRESS address = {0};
    PUCHAR cpu = dma->DmaOperations->AllocateCommonBufferEx(dma, &limit, bytes, &address, FALSE, 0);
    if (!cpu)
        return STATUS_INSUFFICIENT_RESOURCES;

    BOOLEAN valid = address.QuadPart > 0 && (UINT64)address.QuadPart <= (1ull << 32) - bytes &&
        !(((UINT64)address.QuadPart | (UINT_PTR)cpu) & (PAGE_SIZE - 1u));
    for (ULONG offset = 0; valid && offset < bytes; offset += PAGE_SIZE)
        valid = MmGetPhysicalAddress(cpu + offset).QuadPart == address.QuadPart + offset;

    if (!valid) {
        dma->DmaOperations->FreeCommonBuffer(dma, bytes, address, cpu, FALSE);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    RtlZeroMemory(cpu, bytes);
    paging->Cpu = cpu;
    paging->Address = address;
    PagingPage(paging, PagingLevel1)[0] = MaliPteEncodeTable(PagingPageAddress(paging, PagingLevel2));
    PagingPage(paging, PagingLevel2)[0] = MaliPteEncodeTable(PagingPageAddress(paging, PagingLevel3));
    PagingPage(paging, PagingLevel3)[0] = MaliPteEncodePage(PagingPageAddress(paging, PagingJob), FALSE, FALSE);
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

VOID MaliWddmReleasePagingCopy(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_WDDM_PAGING_COPY_STATE *paging = &adapter->PagingCopy;
    PDMA_ADAPTER dma = adapter->DirectSegmentDma;
    if (paging->Cpu)
        dma->DmaOperations->FreeCommonBuffer(dma, PagingPageCount * PAGE_SIZE, paging->Address, paging->Cpu, FALSE);
    *paging = (MALI_WDDM_PAGING_COPY_STATE){0};
}

VOID MaliWddmRecordPagingRoot(MTK_WDDM_DEVICE_EXTENSION *adapter, HANDLE process,
                            UINT64 address, const volatile UINT64 *table)
{
    MALI_WDDM_PAGING_COPY_STATE *paging = &adapter->PagingCopy;

    if (!paging->Cpu || !process ||
        process != InterlockedCompareExchangePointer(&adapter->DirectPagingProcess, NULL, NULL) ||
        !address || !MaliPteAddressValid(address))
        return;

    if (paging->Process != process || paging->RootAddress != address) {
        paging->RootAddress = address;
        paging->Process = process;
        paging->RootFlushed = FALSE;
        ++paging->Generation;
    }

    UINT64 *mirror = PagingPage(paging, PagingMirror);
    for (UINT i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i)
        mirror[i] = table[i];
}

VOID MaliWddmRecordPagingFlush(MTK_WDDM_DEVICE_EXTENSION *adapter,
                             const DXGK_BUILDPAGINGBUFFER_FLUSHTLB *flush)
{
    MALI_WDDM_PAGING_COPY_STATE *paging = &adapter->PagingCopy;
    if (paging->Process == flush->hProcess && paging->Process)
        paging->RootFlushed = paging->RootAddress == flush->RootPageTableAddress.SegmentOffset;
}

VOID MaliWddmForgetPagingRoot(MTK_WDDM_DEVICE_EXTENSION *adapter, HANDLE process)
{
    MALI_WDDM_PAGING_COPY_STATE *paging = &adapter->PagingCopy;

    ExAcquireFastMutex(&adapter->Engine.SubmitMutex);
    if (paging->Process == process) {
        paging->Process = NULL;
        paging->RootFlushed = FALSE;
        paging->RootAddress = 0;
        ++paging->Generation;
    }
    ExReleaseFastMutex(&adapter->Engine.SubmitMutex);
}

static BOOLEAN PagingRangesValid(const MALI_WDDM_COPY_PACKET *copy)
{
    const UINT64 src = copy->Source;
    const UINT64 dst = copy->Destination;
    const UINT64 bytes = copy->Bytes;
    if (copy->Signature != PAGING_COPY_SIGNATURE || copy->Reserved || !bytes || bytes > MALI_WDDM_DIRECT_SEGMENT_BYTES ||
        !src || !dst || ((src | dst | bytes) & (PAGING_COPY_GROUP_BYTES - 1u)) ||
        src > MALI_JOB_GPU_VA_LIMIT - bytes || dst > MALI_JOB_GPU_VA_LIMIT - bytes)
        return FALSE;
    return src + bytes <= dst || dst + bytes <= src;
}

static BOOLEAN PagingPacketMatchesRoot(const MTK_WDDM_DEVICE_EXTENSION *adapter,
                                       const MALI_WDDM_COPY_PACKET *copy)
{
    const MALI_WDDM_PAGING_COPY_STATE *paging = &adapter->PagingCopy;
    if (!paging->Cpu || !paging->RootFlushed || copy->Generation != paging->Generation ||
        copy->Root != paging->RootAddress ||
        paging->Process != InterlockedCompareExchangePointer(
            (PVOID volatile *)&adapter->DirectPagingProcess, NULL, NULL))
        return FALSE;

    const UINT64 *root = PagingPage(paging, PagingMirror);
    return MaliJobRootCoversRange(root, copy->Source, copy->Bytes) &&
           MaliJobRootCoversRange(root, copy->Destination, copy->Bytes);
}

NTSTATUS MaliWddmBuildPagingCopy(MTK_WDDM_DEVICE_EXTENSION *adapter, DXGKARG_BUILDPAGINGBUFFER *args)
{
    const DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL *transfer = &args->TransferVirtual;
    const MALI_WDDM_PAGING_COPY_STATE *paging = &adapter->PagingCopy;

    if (!transfer->TransferSizeInBytes ||
        transfer->TransferSizeInBytes > MALI_WDDM_DIRECT_SEGMENT_BYTES ||
        transfer->Flags.Flags || transfer->TransferDirection > DXGK_MEMORY_TRANSFER_LOCAL_TO_LOCAL)
        return STATUS_INVALID_PARAMETER;

    const MALI_WDDM_COPY_PACKET copy = {
        paging->RootAddress, transfer->SourceVirtualAddress, transfer->DestinationVirtualAddress,
        (UINT)transfer->TransferSizeInBytes, paging->Generation, PAGING_COPY_SIGNATURE, 0
    };
    if (!PagingRangesValid(&copy) || !PagingPacketMatchesRoot(adapter, &copy))
        return STATUS_INVALID_DEVICE_STATE;

    /* One transfer per DMA buffer. A second transfer asks VidMm to submit
     * the current buffer and retry with fresh space. No bytes are consumed
     * on the retry path. The GPU never fetches the Windows DMA payload. */
    if (args->DmaBufferWriteOffset || args->DmaSize < sizeof(copy) ||
        args->DmaBufferPrivateDataSize < sizeof(copy))
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    if (!args->pDmaBuffer || !args->pDmaBufferPrivateData || args->MultipassOffset)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(args->pDmaBuffer, sizeof(copy));
    RtlCopyMemory(args->pDmaBufferPrivateData, &copy, sizeof(copy));
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + sizeof(copy);
    args->DmaSize -= sizeof(copy);
    args->pDmaBufferPrivateData = (PUCHAR)args->pDmaBufferPrivateData + sizeof(copy);
    args->DmaBufferPrivateDataSize -= sizeof(copy);
    return STATUS_SUCCESS;
}

static NTSTATUS PagingReadPacket(const VOID *privateData, MALI_WDDM_COPY_PACKET *copy)
{
    if (!privateData)
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(copy, privateData, sizeof(*copy));
    return PagingRangesValid(copy) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS MaliWddmReadPagingCopy(const DXGKARG_SUBMITCOMMAND *args, MALI_WDDM_COPY_PACKET *copy)
{
    const UINT start = args->DmaBufferSubmissionStartOffset;
    const UINT end = args->DmaBufferSubmissionEndOffset;
    const UINT privateStart = args->DmaBufferPrivateDataSubmissionStartOffset;
    const UINT privateEnd = args->DmaBufferPrivateDataSubmissionEndOffset;

    if (start || end != sizeof(*copy) || end > args->DmaBufferSize ||
        privateStart || privateEnd != sizeof(*copy) || privateEnd > args->DmaBufferPrivateDataSize ||
        args->DmaBufferSegmentId)
        return STATUS_INVALID_PARAMETER;

    return PagingReadPacket(args->pDmaBufferPrivateData, copy);
}

NTSTATUS MaliWddmReadPagingCopyVirtual(const DXGKARG_SUBMITCOMMANDVIRTUAL *args, MALI_WDDM_COPY_PACKET *copy)
{
    if (args->DmaBufferSize != sizeof(*copy) || args->DmaBufferPrivateDataSize != sizeof(*copy) ||
        args->DmaBufferUmdPrivateDataSize)
        return STATUS_INVALID_PARAMETER;
    return PagingReadPacket(args->pDmaBufferPrivateData, copy);
}

static VOID PagingPutAddress(ULONG *words, UINT64 address)
{
    words[0] = (ULONG)address;
    words[1] = (ULONG)(address >> 32);
}

static VOID PagingPrepareJob(ULONG *page, UINT64 va, const MALI_WDDM_COPY_PACKET *copy)
{
    /* Valhall v9 source-address/load/wait/store sequence verified by 038. */
    static const UINT64 shader[] = {
        0x00b4c00111c0c93cull, 0x00b4c10011c0cf7cull, 0x0091c20000000086ull,
        0x0091c30000000087ull, 0x01abc20000070042ull, 0x0091c40000000088ull,
        0x0091c50000000089ull, 0x01abc00000074044ull, 0x006084f838000040ull,
        0x0800c00000000000ull, 0x7861440838000042ull
    };
    ULONG *job = page + PAGING_JOB_OFFSET / sizeof(*page);
    ULONG *program = page + 0x80;
    const ULONG groups = copy->Bytes / PAGING_COPY_GROUP_BYTES;

    RtlZeroMemory(page, PAGE_SIZE);
    RtlCopyMemory((PUCHAR)page + 0x300, shader, sizeof(shader));
    page[0] = groups;
    page[1] = page[2] = 1;
    PagingPutAddress(page + 4, va + 0x500);
    PagingPutAddress(page + 6, copy->Destination);
    PagingPutAddress(page + 8, copy->Source);
    page[0x11] = 0x1f;
    program[0] = 0x80000018u;
    program[1] = 0x1000;
    PagingPutAddress(program + 2, va + 0x300);
    job[4] = 0x00010008;
    job[8] = 0x1f;
    job[9] = 1;
    job[10] = groups;
    job[11] = job[12] = 1;
    job[17] = 6;
    PagingPutAddress(job + 26, va + 0x200);
    PagingPutAddress(job + 28, va + 0x40);
    PagingPutAddress(job + 30, va);
}

BOOLEAN MaliWddmPreparePagingCopy(const MTK_WDDM_DEVICE_EXTENSION *adapter,
                                 const MALI_WDDM_COPY_PACKET *copy, UINT64 *address, UINT64 *rootAddress)
{
    const MALI_WDDM_PAGING_COPY_STATE *paging = &adapter->PagingCopy;
    if (!PagingPacketMatchesRoot(adapter, copy))
        return FALSE;

    const UINT64 va = MaliBuildJobRoot(PagingPage(paging, PagingPrivateRoot), PagingPage(paging, PagingMirror),
                                       PagingPageAddress(paging, PagingLevel1));
    if (!va)
        return FALSE;
    PagingPrepareJob((ULONG *)PagingPage(paging, PagingJob), va, copy);
    KeMemoryBarrier();
    *address = va + PAGING_JOB_OFFSET;
    *rootAddress = PagingPageAddress(paging, PagingPrivateRoot);
    return TRUE;
}
