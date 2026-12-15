/* One in-flight MT6789 GCE display packet on an exclusively assigned thread.
 * Register protocol follows the MT6789 vendor CMDQ mailbox driver.
 * SPDX-License-Identifier: MIT
 */
#include "mtk_disp_gce.h"

#define GCE_THREAD_RESET         0x00u
#define GCE_THREAD_ENABLE        0x04u
#define GCE_THREAD_SUSPEND       0x08u
#define GCE_THREAD_STATE         0x0cu
#define GCE_THREAD_IRQ_STATUS    0x10u
#define GCE_THREAD_IRQ_ENABLE    0x14u
#define GCE_THREAD_PC            0x20u
#define GCE_THREAD_END           0x24u
#define GCE_THREAD_PRIORITY      0x40u
#define GCE_THREAD_CYCLE_LIMIT   0x50u

/* CLIENT_CFG0 in the stock MT6789 DTB selects nonsecure thread zero. */
#define GCE_DISPLAY_CFG0_OFFSET  0x100u
#define GCE_THREAD_BYTES         0x80u

#define GCE_SHIFT                3u
#define GCE_MAX_PC               0xfffffffeu /* all-ones is unresponsive MMIO */
#define GCE_IRQ_DONE             0x01u
#define GCE_IRQ_ERROR            0x12u
#define GCE_IRQ_MASK             (GCE_IRQ_DONE | GCE_IRQ_ERROR)
#define GCE_STATE_SUSPENDED      0x02u

BOOLEAN MtkDispGceThreadIsIdle(const MTK_DISP_GCE_IO *Io)
{
    if (!Io || !Io->Read)
        return FALSE;

    const UINT32 pending = Io->Read(Io->Context, GCE_THREAD_IRQ_STATUS);
    return pending != 0xffffffffu && !(pending & GCE_IRQ_MASK) &&
           Io->Read(Io->Context, GCE_THREAD_RESET) == 0 &&
           Io->Read(Io->Context, GCE_THREAD_SUSPEND) == 0 &&
           Io->Read(Io->Context, GCE_THREAD_IRQ_ENABLE) == 0 &&
           Io->Read(Io->Context, GCE_THREAD_ENABLE) == 0;
}

#ifdef _KERNEL_MODE
BOOLEAN MtkDispGceBindMmio(MTK_DISP_GCE_IO *Io, void *Region, SIZE_T RegionBytes)
{
    return RegionBytes == GCE_THREAD_BYTES && MtkDispBindMmio(Io, Region);
}

BOOLEAN MtkDispGceBindDisplayThread(const MTK_DISP_VIDEO_REGISTERS *VideoRegisters, MTK_DISP_GCE_IO *Thread)
{
    if (!VideoRegisters || !Thread)
        return FALSE;
    const MTK_DISP_MMIO *gce = &VideoRegisters->Region[MTK_DISP_REGION_GCE];
    return gce->Context && gce->Read && gce->Write && gce->StallOneMicrosecond &&
           MtkDispGceBindMmio(Thread, (PUCHAR)gce->Context + GCE_DISPLAY_CFG0_OFFSET, GCE_THREAD_BYTES);
}

NTSTATUS MtkDispGceAllocateBuffer(MTK_DISP_GCE_BUFFER *Buffer, PDMA_ADAPTER DmaAdapter)
{
    if (!Buffer || !DmaAdapter || Buffer->Packet || Buffer->Flip.InFlight)
        return STATUS_INVALID_PARAMETER;

    PDMA_OPERATIONS dma = DmaAdapter->DmaOperations;
    if (!dma || dma->Size < FIELD_OFFSET(DMA_OPERATIONS, AllocateCommonBufferEx) +
                             sizeof(dma->AllocateCommonBufferEx) ||
        !dma->AllocateCommonBufferEx || !dma->FreeCommonBuffer)
        return STATUS_NOT_SUPPORTED;

    PHYSICAL_ADDRESS maxAddress;
    maxAddress.QuadPart = (UINT64)GCE_MAX_PC << GCE_SHIFT;
    PHYSICAL_ADDRESS logicalAddress;
    MTK_DISP_DSI0_FLIP_PACKET *packet = dma->AllocateCommonBufferEx(
        DmaAdapter, &maxAddress, sizeof(*packet), &logicalAddress, FALSE, 0);
    if (!packet)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (((ULONG_PTR)packet & 7u) || logicalAddress.QuadPart <= 0 ||
        (logicalAddress.QuadPart & 7) ||
        logicalAddress.QuadPart > maxAddress.QuadPart - (LONGLONG)sizeof(*packet)) {
        dma->FreeCommonBuffer(DmaAdapter, sizeof(*packet), logicalAddress, packet, FALSE);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Buffer->DmaAdapter = DmaAdapter;
    Buffer->Packet = packet;
    Buffer->LogicalAddress = logicalAddress;
    return STATUS_SUCCESS;
}

NTSTATUS MtkDispGceReleaseBuffer(MTK_DISP_GCE_BUFFER *Buffer)
{
    if (!Buffer)
        return STATUS_INVALID_PARAMETER;
    if (Buffer->Flip.InFlight)
        return STATUS_DEVICE_BUSY;
    if (Buffer->Packet) {
        PDMA_ADAPTER adapter = Buffer->DmaAdapter;
        adapter->DmaOperations->FreeCommonBuffer(adapter, sizeof(*Buffer->Packet),
                                                   Buffer->LogicalAddress, Buffer->Packet, FALSE);
        RtlZeroMemory(Buffer, sizeof(*Buffer));
    }
    return STATUS_SUCCESS;
}

MTK_DISP_GCE_RESULT MtkDispGceQueueVideoFlip(
    const MTK_DISP_GCE_IO *Io, MTK_DISP_GCE_BUFFER *Buffer,
    const MTK_DISP_PRIMARY *Current, const MTK_DISP_PRIMARY *Next,
    UINT32 DsiModeControl, MTK_DISP_READ_OVL0 ReadOvl, void *OvlContext, UINT32 Priority)
{
    if (!Buffer || !Buffer->Packet)
        return MtkDispGceInvalid;
    if (Buffer->Flip.InFlight)
        return MtkDispGceBusy;
    if (!MtkDispBuildDsi0VideoFlipPacket(Current, Next, DsiModeControl,
                                        ReadOvl, OvlContext, Buffer->Packet))
        return MtkDispGceInvalid;

    KeMemoryBarrier();
    return MtkDispGceSubmitFlip(Io, &Buffer->Flip, Buffer->LogicalAddress.QuadPart, Priority);
}
#endif

static BOOLEAN MtkDispGceIoValid(const MTK_DISP_GCE_IO *Io)
{
    return Io && Io->Read && Io->Write && Io->StallOneMicrosecond;
}

static BOOLEAN MtkDispGceWait(
    const MTK_DISP_GCE_IO *Io, UINT32 Offset, UINT32 Mask, UINT32 Expected, UINT32 TimeoutUs)
{
    for (UINT32 elapsed = 0; elapsed <= TimeoutUs; ++elapsed) {
        const UINT32 value = Io->Read(Io->Context, Offset);
        if (value == 0xffffffffu)
            return FALSE;
        if ((value & Mask) == Expected)
            return TRUE;
        if (elapsed != TimeoutUs)
            Io->StallOneMicrosecond(Io->Context);
    }
    return FALSE;
}

static BOOLEAN MtkDispGceReset(const MTK_DISP_GCE_IO *Io)
{
    Io->Write(Io->Context, GCE_THREAD_RESET, 1);
    return MtkDispGceWait(Io, GCE_THREAD_RESET, 1, 0, 10);
}

MTK_DISP_GCE_RESULT MtkDispGceSubmitFlip(
    const MTK_DISP_GCE_IO *Io, MTK_DISP_GCE_FLIP *Flip, UINT64 PacketAddress, UINT32 Priority)
{
    const UINT64 maxAddress = (UINT64)GCE_MAX_PC << GCE_SHIFT;
    if (!MtkDispGceIoValid(Io) || !Flip || Priority > 7 || !PacketAddress ||
        (PacketAddress & 7u) || PacketAddress > maxAddress - sizeof(MTK_DISP_DSI0_FLIP_PACKET))
        return MtkDispGceInvalid;
    if (Flip->InFlight || Io->Read(Io->Context, GCE_THREAD_ENABLE) != 0)
        return MtkDispGceBusy;
    if (Io->Read(Io->Context, GCE_THREAD_RESET) != 0 || !MtkDispGceReset(Io))
        return MtkDispGceUnsafe;

    const UINT32 pc = (UINT32)(PacketAddress >> GCE_SHIFT);
    const UINT32 end = pc + (UINT32)(sizeof(MTK_DISP_DSI0_FLIP_PACKET) >> GCE_SHIFT);
    Io->Write(Io->Context, GCE_THREAD_IRQ_STATUS, ~GCE_IRQ_MASK);
    Io->Write(Io->Context, GCE_THREAD_SUSPEND, 0);
    Io->Write(Io->Context, GCE_THREAD_CYCLE_LIMIT, 0);
    Io->Write(Io->Context, GCE_THREAD_PRIORITY, Priority);
    Io->Write(Io->Context, GCE_THREAD_END, end);
    Io->Write(Io->Context, GCE_THREAD_PC, pc);
    if (Io->Read(Io->Context, GCE_THREAD_END) != end ||
        Io->Read(Io->Context, GCE_THREAD_PC) != pc)
        return MtkDispGceUnsafe;

    Io->Write(Io->Context, GCE_THREAD_IRQ_ENABLE, GCE_IRQ_MASK);
    Flip->EndPc = end;
    Flip->InFlight = TRUE;
    Io->Write(Io->Context, GCE_THREAD_ENABLE, 1);
    /* An unconfirmed enable may still reach GCE. Leave the packet pinned
     * until a verified retire or abort, even when the readback failed. */
    return Io->Read(Io->Context, GCE_THREAD_ENABLE) == 1 ? MtkDispGceSubmitted : MtkDispGceUnsafe;
}

static BOOLEAN MtkDispGceRetire(const MTK_DISP_GCE_IO *Io, MTK_DISP_GCE_FLIP *Flip)
{
    Io->Write(Io->Context, GCE_THREAD_IRQ_ENABLE, 0);
    if (!MtkDispGceReset(Io))
        return FALSE;

    Io->Write(Io->Context, GCE_THREAD_ENABLE, 0);
    if (Io->Read(Io->Context, GCE_THREAD_ENABLE) != 0)
        return FALSE;

    Io->Write(Io->Context, GCE_THREAD_IRQ_STATUS, ~GCE_IRQ_MASK);
    Flip->InFlight = FALSE;
    Flip->EndPc = 0;
    return TRUE;
}

static MTK_DISP_GCE_RESULT MtkDispGceReadCompletion(
    const MTK_DISP_GCE_IO *Io, MTK_DISP_GCE_FLIP *Flip, BOOLEAN AllowAbort)
{
    if (!MtkDispGceIoValid(Io) || !Flip || !Flip->InFlight)
        return MtkDispGceInvalid;

    const UINT32 irq = Io->Read(Io->Context, GCE_THREAD_IRQ_STATUS);
    if (irq == 0xffffffffu || Io->Read(Io->Context, GCE_THREAD_END) != Flip->EndPc)
        return MtkDispGceUnsafe;
    if (!(irq & GCE_IRQ_MASK))
        return MtkDispGcePending;
    if (irq & GCE_IRQ_ERROR)
        return !AllowAbort || MtkDispGceAbortFlip(Io, Flip) == MtkDispGceAborted ?
               MtkDispGceFault : MtkDispGceUnsafe;

    const UINT32 pc = Io->Read(Io->Context, GCE_THREAD_PC);
    if (pc != Flip->EndPc - 1u && pc != Flip->EndPc)
        return MtkDispGceUnsafe;
    return MtkDispGceRetire(Io, Flip) ? MtkDispGceExecuted : MtkDispGceUnsafe;
}

MTK_DISP_GCE_RESULT MtkDispGceCompleteFlip(
    const MTK_DISP_GCE_IO *Io, MTK_DISP_GCE_FLIP *Flip)
{
    return MtkDispGceReadCompletion(Io, Flip, TRUE);
}

MTK_DISP_GCE_RESULT MtkDispGceCompleteFlipAtInterrupt(
    const MTK_DISP_GCE_IO *Io, MTK_DISP_GCE_FLIP *Flip)
{
    return MtkDispGceReadCompletion(Io, Flip, FALSE);
}

MTK_DISP_GCE_RESULT MtkDispGceAbortFlip(
    const MTK_DISP_GCE_IO *Io, MTK_DISP_GCE_FLIP *Flip)
{
    if (!MtkDispGceIoValid(Io) || !Flip || !Flip->InFlight)
        return MtkDispGceInvalid;

    const UINT32 enabled = Io->Read(Io->Context, GCE_THREAD_ENABLE);
    if (enabled > 1)
        return MtkDispGceUnsafe;
    if (enabled) {
        Io->Write(Io->Context, GCE_THREAD_SUSPEND, 1);
        if (!MtkDispGceWait(Io, GCE_THREAD_STATE, GCE_STATE_SUSPENDED, GCE_STATE_SUSPENDED, 100))
            return MtkDispGceUnsafe;
    }
    return MtkDispGceRetire(Io, Flip) ? MtkDispGceAborted : MtkDispGceUnsafe;
}
