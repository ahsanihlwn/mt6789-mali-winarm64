/*
 * PresentCopy.c - Driver-owned executable pages for Valhall rotation blit
 *                 (Stage 7A: zero stack arrays, zero __chkstk import).
 *
 * SPDX-License-Identifier: MIT
 */
#include <ntifs.h>
#define MALI_CONTROL_IMPLEMENTATION
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
#define MALI_CAPTURE_IMPLEMENTATION
#endif
#include "mtk_wddm.h"
#include "mali_job_root.h"

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL

C_ASSERT(PAGE_SIZE == MALI_JOB_ROOT_ENTRIES * sizeof(UINT64));
C_ASSERT(MALI_JOB_GPU_VA_LIMIT == (1ull << MTK_WDDM_GPU_VA_BITS));

/* 10 pages = 40 KiB:
 *   0: PrivateRoot (L0)
 *   1: Level1 (L1)
 *   2: Level2 (L2)
 *   3: Level3Control (L3 mapping Control at offset 0, RWX)
 *   4..8: Level3Dest[0..4] (5x L3 = 2560 pages = 10 MiB at offset 2 MiB, RW NX)
 *   9: Control (4 KiB executable shader + up to 8 chained compute descriptors)
 */
enum {
    PresentPrivateRoot = 0,
    PresentLevel1,
    PresentLevel2,
    PresentLevel3Control,
    PresentLevel3Dest0,
    PresentLevel3Dest1,
    PresentLevel3Dest2,
    PresentLevel3Dest3,
    PresentLevel3Dest4,
    PresentControl,
    PresentPageCount
};

#define PRESENT_DEST_L3_TABLES   5u
#define PRESENT_DEST_MAX_PAGES   (PRESENT_DEST_L3_TABLES * MALI_JOB_ROOT_ENTRIES)
#define PRESENT_DEST_VA_OFFSET   (2ull * 1024ull * 1024ull)

/* 14+1 pages = 60 KiB self-contained 4-level PT for direct-physical scaling:
 *   0: ScaleRoot (L0)
 *   1: ScaleLevel1 (L1)
 *   2: ScaleLevel2 (L2)
 *   3: ScaleLevel3Control (L3 @ VA 0x0000_0000, RWX)
 *   4..8: ScaleLevel3Src[0..4] (5x L3 = 10 MiB @ VA 0x0020_0000, RO NX)
 *   9..13: ScaleLevel3Dst[0..4] (5x L3 = 10 MiB @ VA 0x00C0_0000, RW NX)
 *   14: ScaleControl (4 KiB executable scale shader + compute descriptor)
 */
enum {
    ScaleRoot = 0,
    ScaleLevel1,
    ScaleLevel2,
    ScaleLevel3Control,
    ScaleLevel3Src0,
    ScaleLevel3Src1,
    ScaleLevel3Src2,
    ScaleLevel3Src3,
    ScaleLevel3Src4,
    ScaleLevel3Dst0,
    ScaleLevel3Dst1,
    ScaleLevel3Dst2,
    ScaleLevel3Dst3,
    ScaleLevel3Dst4,
    ScaleControl,
    ScalePageCount
};

#define SCALE_L3_TABLES       5u
#define SCALE_MAX_PAGES       (SCALE_L3_TABLES * MALI_JOB_ROOT_ENTRIES)
#define SCALE_CONTROL_VA      0x00001000ull /* L3Control[1], leaves page 0 unmapped as guard */
#define SCALE_SRC_VA          0x00200000ull /* L2[1..5] */
#define SCALE_DST_VA          0x00C00000ull /* L2[6..10] */

static UINT64 *PresentPage(const MALI_WDDM_PRESENT_COPY_STATE *state, UINT page)
{
    return (UINT64 *)(state->Cpu + (SIZE_T)page * PAGE_SIZE);
}

static UINT64 PresentPageAddress(const MALI_WDDM_PRESENT_COPY_STATE *state, UINT page)
{
    return (UINT64)state->Address.QuadPart + (UINT64)page * PAGE_SIZE;
}

static UINT64 *ScalePage(const MALI_WDDM_SCANOUT_SCALE_STATE *scale, UINT page)
{
    return (UINT64 *)(scale->PagesCpu + (SIZE_T)page * PAGE_SIZE);
}

static UINT64 ScalePageAddress(const MALI_WDDM_SCANOUT_SCALE_STATE *scale, UINT page)
{
    return (UINT64)scale->PagesAddress.QuadPart + (UINT64)page * PAGE_SIZE;
}

static PUCHAR AllocateIdentityCommonBuffer(PDMA_ADAPTER dma, ULONG bytes, PHYSICAL_ADDRESS *addressOut)
{
    if (!dma || !bytes || (bytes & (PAGE_SIZE - 1u)) || !addressOut)
        return NULL;
    PHYSICAL_ADDRESS limit = {.QuadPart = MAXULONG};
    PHYSICAL_ADDRESS address = {0};
    PUCHAR cpu = dma->DmaOperations->AllocateCommonBufferEx(dma, &limit, bytes, &address, FALSE, 0);
    if (!cpu)
        return NULL;

    BOOLEAN valid = address.QuadPart > 0 && (UINT64)address.QuadPart <= (1ull << 32) - bytes &&
        !(((UINT64)address.QuadPart | (UINT_PTR)cpu) & (PAGE_SIZE - 1u));
    for (ULONG offset = 0; valid && offset < bytes; offset += PAGE_SIZE)
        valid = MmGetPhysicalAddress(cpu + offset).QuadPart == address.QuadPart + offset;

    if (!valid) {
        dma->DmaOperations->FreeCommonBuffer(dma, bytes, address, cpu, FALSE);
        return NULL;
    }
    RtlZeroMemory(cpu, bytes);
    *addressOut = address;
    return cpu;
}

NTSTATUS MaliWddmAllocatePresentCopy(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter || !adapter->DirectSegmentDma)
        return STATUS_INVALID_PARAMETER;
    MALI_WDDM_PRESENT_COPY_STATE *state = &adapter->PresentCopy;
    if (state->Cpu)
        return STATUS_SUCCESS;

    const ULONG bytes = PresentPageCount * PAGE_SIZE;
    PHYSICAL_ADDRESS address = {0};
    PUCHAR cpu = AllocateIdentityCommonBuffer(adapter->DirectSegmentDma, bytes, &address);
    if (!cpu)
        return STATUS_INSUFFICIENT_RESOURCES;

    state->Cpu = cpu;
    state->Address = address;

    UINT64 *l1 = PresentPage(state, PresentLevel1);
    UINT64 *l2 = PresentPage(state, PresentLevel2);
    UINT64 *l3Ctrl = PresentPage(state, PresentLevel3Control);
    for (UINT i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i) {
        l1[i] = MALI_PTE_INVALID;
        l2[i] = MALI_PTE_INVALID;
        l3Ctrl[i] = MALI_PTE_INVALID;
    }
    l1[0] = MaliPteEncodeTable(PresentPageAddress(state, PresentLevel2));
    l2[0] = MaliPteEncodeTable(PresentPageAddress(state, PresentLevel3Control));
    l3Ctrl[0] = MaliPteEncodePage(PresentPageAddress(state, PresentControl), FALSE, FALSE);
    for (UINT t = 0; t < PRESENT_DEST_L3_TABLES; ++t) {
        UINT64 *l3Dst = PresentPage(state, PresentLevel3Dest0 + t);
        for (UINT i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i)
            l3Dst[i] = MALI_PTE_INVALID;
        l2[1u + t] = MaliPteEncodeTable(PresentPageAddress(state, PresentLevel3Dest0 + t));
    }
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

VOID MaliWddmReleasePresentCopy(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter)
        return;
    MALI_WDDM_PRESENT_COPY_STATE *state = &adapter->PresentCopy;
    if (state->Cpu && adapter->DirectSegmentDma) {
        adapter->DirectSegmentDma->DmaOperations->FreeCommonBuffer(
            adapter->DirectSegmentDma, PresentPageCount * PAGE_SIZE,
            state->Address, state->Cpu, FALSE);
    }
    RtlZeroMemory(state, sizeof(*state));
}

NTSTATUS MaliWddmAllocateScanoutScale(MTK_WDDM_DEVICE_EXTENSION *adapter,
                                     const MTK_DISP_PRIMARY *panelPrimary)
{
    if (!adapter || !adapter->DirectSegmentDma || !adapter->Scanout || !panelPrimary)
        return STATUS_INVALID_PARAMETER;

    MALI_WDDM_SCANOUT_SCALE_STATE *scale = &adapter->Scanout->Scale;
    RtlZeroMemory(scale, sizeof(*scale));
    KeInitializeEvent(&scale->ModeChangeDone, NotificationEvent, FALSE);

    const UINT64 frameBytes = (UINT64)panelPrimary->Pitch * panelPrimary->Height;
    if (!panelPrimary->Width || !panelPrimary->Height || !frameBytes ||
        (frameBytes & (PAGE_SIZE - 1u)) || frameBytes > (UINT64)SCALE_MAX_PAGES * PAGE_SIZE)
        return STATUS_INVALID_PARAMETER;

    PHYSICAL_ADDRESS ptAddr = {0};
    PUCHAR ptCpu = AllocateIdentityCommonBuffer(adapter->DirectSegmentDma, ScalePageCount * PAGE_SIZE, &ptAddr);
    if (!ptCpu)
        return STATUS_INSUFFICIENT_RESOURCES;

    scale->PagesCpu = ptCpu;
    scale->PagesAddress = ptAddr;

    for (UINT i = 0; i < 2u; ++i) {
        PHYSICAL_ADDRESS shAddr = {0};
        PUCHAR shCpu = AllocateIdentityCommonBuffer(adapter->DirectSegmentDma, (ULONG)frameBytes, &shAddr);
        if (!shCpu) {
            MaliWddmReleaseScanoutScale(adapter);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        scale->ShadowCpu[i] = shCpu;
        scale->ShadowPrimary[i] = (MTK_DISP_PRIMARY){
            (UINT64)shAddr.QuadPart, frameBytes,
            panelPrimary->Width, panelPrimary->Height, panelPrimary->Pitch
        };
    }

    UINT64 *root = ScalePage(scale, ScaleRoot);
    UINT64 *l1 = ScalePage(scale, ScaleLevel1);
    UINT64 *l2 = ScalePage(scale, ScaleLevel2);
    UINT64 *l3Ctrl = ScalePage(scale, ScaleLevel3Control);
    for (UINT i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i) {
        root[i] = MALI_PTE_INVALID;
        l1[i] = MALI_PTE_INVALID;
        l2[i] = MALI_PTE_INVALID;
        l3Ctrl[i] = MALI_PTE_INVALID;
    }
    root[0] = MaliPteEncodeTable(ScalePageAddress(scale, ScaleLevel1));
    l1[0] = MaliPteEncodeTable(ScalePageAddress(scale, ScaleLevel2));
    l2[0] = MaliPteEncodeTable(ScalePageAddress(scale, ScaleLevel3Control));
    l3Ctrl[1] = MaliPteEncodePage(ScalePageAddress(scale, ScaleControl), FALSE, FALSE);

    for (UINT t = 0; t < SCALE_L3_TABLES; ++t) {
        UINT64 *l3Src = ScalePage(scale, ScaleLevel3Src0 + t);
        UINT64 *l3Dst = ScalePage(scale, ScaleLevel3Dst0 + t);
        for (UINT i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i) {
            l3Src[i] = MALI_PTE_INVALID;
            l3Dst[i] = MALI_PTE_INVALID;
        }
        l2[1u + t] = MaliPteEncodeTable(ScalePageAddress(scale, ScaleLevel3Src0 + t));
        l2[6u + t] = MaliPteEncodeTable(ScalePageAddress(scale, ScaleLevel3Dst0 + t));
    }

    KeMemoryBarrier();
    scale->Ready = TRUE;
    return STATUS_SUCCESS;
}

VOID MaliWddmReleaseScanoutScale(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter || !adapter->Scanout)
        return;
    MALI_WDDM_SCANOUT_SCALE_STATE *scale = &adapter->Scanout->Scale;
    PDMA_ADAPTER dma = adapter->DirectSegmentDma;
    scale->Ready = FALSE;
    if (dma) {
        for (UINT i = 0; i < 2u; ++i) {
            if (scale->ShadowCpu[i]) {
                PHYSICAL_ADDRESS addr = {.QuadPart = (LONGLONG)scale->ShadowPrimary[i].DisplayAddress};
                dma->DmaOperations->FreeCommonBuffer(
                    dma, (ULONG)scale->ShadowPrimary[i].MappedBytes, addr, scale->ShadowCpu[i], FALSE);
            }
        }
        if (scale->PagesCpu) {
            dma->DmaOperations->FreeCommonBuffer(
                dma, ScalePageCount * PAGE_SIZE, scale->PagesAddress, scale->PagesCpu, FALSE);
        }
    }
    RtlZeroMemory(scale, sizeof(*scale));
}

static BOOLEAN PresentPacketValid(const MALI_WDDM_PRESENT_PACKET *packet)
{
    if (!packet || packet->Signature != MALI_PRESENT_PACKET_SIGNATURE ||
        !packet->SourceVa || !packet->SourceBytes || !packet->DestBytes ||
        !packet->Pass.Count || packet->Pass.Count > MALI_PRESENT_MAX_RECTS)
        return FALSE;
    if (packet->Flags & MALI_PRESENT_PACKET_FLAG_DEST_PA) {
        if (!packet->DestPa || (packet->DestPa & (PAGE_SIZE - 1u)) ||
            (packet->DestBytes & (PAGE_SIZE - 1u)) ||
            packet->DestBytes > (UINT64)PRESENT_DEST_MAX_PAGES * PAGE_SIZE)
            return FALSE;
    } else if (!packet->DestVa) {
        return FALSE;
    }
    return TRUE;
}

BOOLEAN MaliWddmIsPresentPacket(const VOID *privateData, UINT size)
{
    if (!privateData || size < sizeof(MALI_WDDM_PRESENT_PACKET))
        return FALSE;
    UINT32 sig = 0;
    RtlCopyMemory(&sig, privateData, sizeof(sig));
    return sig == MALI_PRESENT_PACKET_SIGNATURE;
}

NTSTATUS MaliWddmReadPresentPacketVirtual(const DXGKARG_SUBMITCOMMANDVIRTUAL *args,
                                         MALI_WDDM_PRESENT_PACKET *packet)
{
    if (!args || !packet || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(*packet))
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(packet, args->pDmaBufferPrivateData, sizeof(*packet));
    return PresentPacketValid(packet) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS MaliWddmReadPresentPacket(const DXGKARG_SUBMITCOMMAND *args,
                                  MALI_WDDM_PRESENT_PACKET *packet)
{
    if (!args || !packet || !args->pDmaBufferPrivateData)
        return STATUS_INVALID_PARAMETER;
    const UINT start = args->DmaBufferPrivateDataSubmissionStartOffset;
    const UINT end = args->DmaBufferPrivateDataSubmissionEndOffset;
    if (end < start || end > args->DmaBufferPrivateDataSize ||
        end - start < sizeof(*packet))
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(packet, (const UCHAR *)args->pDmaBufferPrivateData + start, sizeof(*packet));
    return PresentPacketValid(packet) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static VOID MapContiguousL3Range(UINT64 *l3Base, UINT tables, UINT64 physAddr, UINT64 bytes, BOOLEAN readOnly)
{
    const UINT totalSlots = tables * MALI_JOB_ROOT_ENTRIES;
    const UINT mapPages = (UINT)((bytes + PAGE_SIZE - 1u) / PAGE_SIZE);
    for (UINT p = 0; p < totalSlots; ++p) {
        if (p < mapPages)
            l3Base[p] = MaliPteEncodePage(physAddr + (UINT64)p * PAGE_SIZE, readOnly, TRUE);
        else
            l3Base[p] = MALI_PTE_INVALID;
    }
}

/* Called under Engine.SubmitMutex; uses adapter->PresentCopy.RootMirrorScratch
 * instead of a 4 KiB kernel stack array (eliminates __chkstk import). */
BOOLEAN MaliWddmPreparePresentCopy(MTK_WDDM_DEVICE_EXTENSION *adapter,
                                  HANDLE processHandle, UINT64 expectedRoot,
                                  const MALI_WDDM_PRESENT_PACKET *packet,
                                  UINT64 *jobAddress, UINT64 *rootAddress)
{
    if (!adapter || !processHandle || !expectedRoot || !PresentPacketValid(packet) ||
        !jobAddress || !rootAddress || !adapter->PresentCopy.Cpu) {
        if (adapter)
            adapter->Engine.JobDiag.LastGpuFaultStatus = 0xE1000001u;
        return FALSE;
    }

    MALI_WDDM_PRESENT_COPY_STATE *state = &adapter->PresentCopy;
    UINT64 *mirror = state->RootMirrorScratch;
    if (!MaliWddmReadProcessRoot(adapter, processHandle, expectedRoot, mirror)) {
        adapter->Engine.JobDiag.LastGpuFaultStatus = 0xE1000002u;
        return FALSE;
    }

    if (!MaliJobRootCoversRange(mirror, packet->SourceVa, packet->SourceBytes)) {
        adapter->Engine.JobDiag.LastGpuFaultStatus = 0xE1000003u;
        return FALSE;
    }

    const BOOLEAN useDestPa = (packet->Flags & MALI_PRESENT_PACKET_FLAG_DEST_PA) != 0;
    if (!useDestPa && !MaliJobRootCoversRange(mirror, packet->DestVa, packet->DestBytes)) {
        adapter->Engine.JobDiag.LastGpuFaultStatus = 0xE1000004u;
        return FALSE;
    }

    if (useDestPa) {
        const UINT64 segBase = (UINT64)adapter->DirectSegmentAddress.QuadPart;
        if (!adapter->DirectSegmentCpu || packet->DestPa < segBase ||
            packet->DestPa - segBase > MALI_WDDM_DIRECT_SEGMENT_BYTES ||
            packet->DestBytes > MALI_WDDM_DIRECT_SEGMENT_BYTES - (packet->DestPa - segBase)) {
            adapter->Engine.JobDiag.LastGpuFaultStatus = 0xE1000005u;
            return FALSE;
        }
    }

    const UINT64 controlVa = MaliBuildJobRoot(
        PresentPage(state, PresentPrivateRoot), mirror, PresentPageAddress(state, PresentLevel1));
    if (!controlVa) {
        adapter->Engine.JobDiag.LastGpuFaultStatus = 0xE1000006u;
        return FALSE;
    }

    UINT64 destVa = packet->DestVa;
    if (useDestPa) {
        MapContiguousL3Range(PresentPage(state, PresentLevel3Dest0), PRESENT_DEST_L3_TABLES,
                             packet->DestPa, packet->DestBytes, FALSE);
        destVa = controlVa + PRESENT_DEST_VA_OFFSET;
    } else {
        MapContiguousL3Range(PresentPage(state, PresentLevel3Dest0), PRESENT_DEST_L3_TABLES,
                             0ull, 0ull, FALSE);
    }

    if (!MaliPreparePresentCopyChain(PresentPage(state, PresentControl), PAGE_SIZE, controlVa,
                                     packet->SourceVa, packet->SourceBytes,
                                     destVa, packet->DestBytes,
                                     packet->Pass.Plans, packet->Pass.Count)) {
        adapter->Engine.JobDiag.LastGpuFaultStatus = 0xE1000007u;
        return FALSE;
    }

    KeMemoryBarrier();
    *jobAddress = controlVa + MALI_PRESENT_JOB_OFFSET;
    *rootAddress = PresentPageAddress(state, PresentPrivateRoot);
    return TRUE;
}

BOOLEAN MaliWddmVerifyPresentCopyDone(const MTK_WDDM_DEVICE_EXTENSION *adapter, UINT32 planCount)
{
    if (!adapter || !adapter->PresentCopy.Cpu || !planCount)
        return FALSE;
    KeMemoryBarrier();
    return MaliPresentCopyCompleted(PresentPage(&adapter->PresentCopy, PresentControl), PAGE_SIZE, planCount);
}

BOOLEAN MaliWddmPrepareScanoutScaleJob(MTK_WDDM_DEVICE_EXTENSION *adapter,
                                      const MTK_DISP_PRIMARY *sourcePrimary,
                                      D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling,
                                      UINT32 shadowIndex,
                                      UINT64 *jobAddress, UINT64 *rootAddress)
{
    if (!adapter || !adapter->Scanout || !adapter->Scanout->Scale.Ready || !sourcePrimary ||
        shadowIndex >= 2u || !jobAddress || !rootAddress)
        return FALSE;

    MALI_WDDM_SCANOUT_SCALE_STATE *scale = &adapter->Scanout->Scale;
    const MTK_DISP_PRIMARY *dst = &scale->ShadowPrimary[shadowIndex];
    const UINT64 segBase = (UINT64)adapter->DirectSegmentAddress.QuadPart;
    if (!adapter->DirectSegmentCpu ||
        sourcePrimary->DisplayAddress < segBase ||
        sourcePrimary->DisplayAddress - segBase >= MALI_WDDM_DIRECT_SEGMENT_BYTES ||
        sourcePrimary->MappedBytes > MALI_WDDM_DIRECT_SEGMENT_BYTES - (sourcePrimary->DisplayAddress - segBase) ||
        sourcePrimary->MappedBytes > (UINT64)SCALE_MAX_PAGES * PAGE_SIZE ||
        dst->MappedBytes > (UINT64)SCALE_MAX_PAGES * PAGE_SIZE)
        return FALSE;

    MALI_SCALE_MODE mode = MaliScaleAspectCentered;
    if (scaling == D3DKMDT_VPPS_STRETCHED)
        mode = MaliScaleStretched;
    else if (scaling == D3DKMDT_VPPS_CENTERED)
        mode = MaliScaleCentered;

    MALI_SCALE_PLAN plan = {0};
    if (!MaliPlanScaleViewport(sourcePrimary->Width, sourcePrimary->Height, sourcePrimary->Pitch,
                               dst->Width, dst->Height, dst->Pitch, mode, &plan))
        return FALSE;

    MapContiguousL3Range(ScalePage(scale, ScaleLevel3Src0), SCALE_L3_TABLES,
                         sourcePrimary->DisplayAddress, sourcePrimary->MappedBytes, TRUE);
    MapContiguousL3Range(ScalePage(scale, ScaleLevel3Dst0), SCALE_L3_TABLES,
                         dst->DisplayAddress, dst->MappedBytes, FALSE);

    if (!MaliPrepareScaleChain(ScalePage(scale, ScaleControl), PAGE_SIZE, SCALE_CONTROL_VA,
                               SCALE_SRC_VA, sourcePrimary->MappedBytes,
                               SCALE_DST_VA, dst->MappedBytes, &plan))
        return FALSE;

    KeMemoryBarrier();
    *jobAddress = SCALE_CONTROL_VA + MALI_PRESENT_JOB_OFFSET;
    *rootAddress = ScalePageAddress(scale, ScaleRoot);
    return TRUE;
}

BOOLEAN MaliWddmVerifyScanoutScaleDone(const MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter || !adapter->Scanout || !adapter->Scanout->Scale.Ready)
        return FALSE;
    KeMemoryBarrier();
    return MaliPresentCopyCompleted(ScalePage(&adapter->Scanout->Scale, ScaleControl), PAGE_SIZE, 1u);
}

#endif
