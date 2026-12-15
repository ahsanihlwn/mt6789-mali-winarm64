/* SPDX-License-Identifier: MIT */
#ifndef MTK_DISP_GCE_H
#define MTK_DISP_GCE_H

#include "mtk_disp_soc.h"

typedef MTK_DISP_MMIO MTK_DISP_GCE_IO;

#define MTK_DISP_GCE_CFG0_PRIORITY 4u /* CLIENT_CFG0 mailbox priority from stock DTB */

/* Caller has established that both GCE clocks are active. This is a read
 * of the thread state. Return FALSE for a live thread or inaccessible MMIO. */
BOOLEAN MtkDispGceThreadIsIdle(const MTK_DISP_GCE_IO *Io);

typedef struct _MTK_DISP_GCE_FLIP {
    UINT32 EndPc;
    BOOLEAN InFlight;
} MTK_DISP_GCE_FLIP;

typedef enum _MTK_DISP_GCE_RESULT {
    MtkDispGceInvalid,
    MtkDispGceBusy,
    MtkDispGceSubmitted,
    MtkDispGcePending,
    MtkDispGceExecuted,
    MtkDispGceAborted,
    MtkDispGceFault,
    MtkDispGceUnsafe,
} MTK_DISP_GCE_RESULT;

#ifdef _KERNEL_MODE
/* Region is an existing noncached mapping of one assigned thread window. */
BOOLEAN MtkDispGceBindMmio(
    _Out_ MTK_DISP_GCE_IO *Io,
    _In_ void *Region,
    SIZE_T RegionBytes);

/* VideoRegisters must come from the display PDO's validated PnP resources.
 * Only CFG0's nonsecure window is bound. The caller owns the power state. */
BOOLEAN MtkDispGceBindDisplayThread(
    const MTK_DISP_VIDEO_REGISTERS *VideoRegisters,
    MTK_DISP_GCE_IO *Thread);

typedef struct _MTK_DISP_GCE_BUFFER {
    PDMA_ADAPTER DmaAdapter;
    MTK_DISP_DSI0_FLIP_PACKET *Packet;
    PHYSICAL_ADDRESS LogicalAddress;
    MTK_DISP_GCE_FLIP Flip;
} MTK_DISP_GCE_BUFFER;

/* Buffer is zero-initialized. DmaAdapter must belong to the GCE requester and
 * remain referenced until release. The display owner serializes all calls
 * using the same Buffer, including the IRQ and timeout paths. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispGceAllocateBuffer(MTK_DISP_GCE_BUFFER *Buffer, PDMA_ADAPTER DmaAdapter);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispGceReleaseBuffer(MTK_DISP_GCE_BUFFER *Buffer);
MTK_DISP_GCE_RESULT MtkDispGceQueueVideoFlip(
    const MTK_DISP_GCE_IO *Io,
    MTK_DISP_GCE_BUFFER *Buffer,
    const MTK_DISP_PRIMARY *Current,
    const MTK_DISP_PRIMARY *Next,
    UINT32 DsiModeControl,
    MTK_DISP_READ_OVL0 ReadOvl,
    void *OvlContext,
    UINT32 Priority);
#endif

/* IO accesses one exclusively owned, powered MT6789 GCE thread window.
 * The caller serializes submit, IRQ and timeout paths and initializes Flip
 * to zero. PacketAddress is a synchronized GCE DMA mapping of exactly one
 * MTK_DISP_DSI0_FLIP_PACKET. Keep it mapped until InFlight is cleared.
 * Neither packet execution nor abort establishes the current scanout address. */
MTK_DISP_GCE_RESULT MtkDispGceSubmitFlip(
    const MTK_DISP_GCE_IO *Io,
    MTK_DISP_GCE_FLIP *Flip,
    UINT64 PacketAddress,
    UINT32 Priority);
MTK_DISP_GCE_RESULT MtkDispGceCompleteFlip(
    const MTK_DISP_GCE_IO *Io,
    MTK_DISP_GCE_FLIP *Flip);
/* The IRQ path never waits for a faulted thread to suspend. On a fault
 * the owner retains the DMA buffer until recovery drains the thread. */
MTK_DISP_GCE_RESULT MtkDispGceCompleteFlipAtInterrupt(
    const MTK_DISP_GCE_IO *Io,
    MTK_DISP_GCE_FLIP *Flip);
MTK_DISP_GCE_RESULT MtkDispGceAbortFlip(
    const MTK_DISP_GCE_IO *Io,
    MTK_DISP_GCE_FLIP *Flip);

#endif /* MTK_DISP_GCE_H */
