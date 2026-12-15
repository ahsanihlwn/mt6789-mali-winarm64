/* SPDX-License-Identifier: MIT */
#ifndef MTK_DISP_PRESENT_H
#define MTK_DISP_PRESENT_H

#include "mtk_disp_gce.h"
#include "mtk_disp_m4u.h"
#include "mtk_disp_panel.h"

typedef struct _MTK_DISP_VIDEO_IO {
    const MTK_DISP_MMIO *Gce;
    const MTK_DISP_MMIO *Ovl;
    const MTK_DISP_MMIO *Dsi;
} MTK_DISP_VIDEO_IO;

typedef enum _MTK_DISP_VIDEO_PHASE {
    MtkDispVideoIdle,
    MtkDispVideoWaitGce,
    MtkDispVideoWaitWorkingAddress,
    MtkDispVideoWaitFrame,
    MtkDispVideoUncertain,
    MtkDispVideoWaitDsiWrite,
} MTK_DISP_VIDEO_PHASE;

typedef enum _MTK_DISP_VISIBILITY_PHASE {
    MtkDispVisibilityIdle,
    MtkDispVisibilityHide,
    MtkDispVisibilityShow,
    MtkDispVisibilityConfirm,
} MTK_DISP_VISIBILITY_PHASE;

typedef struct _MTK_DISP_VIDEO_PRESENT {
    MTK_DISP_OVL_FLIP Address;
    MTK_DISP_PRIMARY Current;
    MTK_DISP_PRIMARY Pending;
    MTK_DISP_VIDEO_PHASE Phase;
    UINT32 DsiMode;
    MTK_DISP_PRIMARY RestoreAlternate;
    UINT32 HiddenLayerMask;
    MTK_DISP_VISIBILITY_PHASE VisibilityPhase;
    MTK_DISP_PRIMARY Queued;
    BOOLEAN ReportFlipAtVblank;
} MTK_DISP_VIDEO_PRESENT;

typedef enum _MTK_DISP_VIDEO_RESULT {
    MtkDispVideoRejected,
    MtkDispVideoPending,
    MtkDispVideoScanoutObserved,
    MtkDispVideoNeedsRecovery,
    MtkDispVideoAlreadyCurrent,
} MTK_DISP_VIDEO_RESULT;

typedef enum _MTK_DISP_OVL_ROUTE {
    MtkDispOvlRouteUnknown,
    MtkDispOvlRouteDirect,
    MtkDispOvlRouteBank0,
} MTK_DISP_OVL_ROUTE;

typedef struct _MTK_DISP_INHERITED_VIDEO {
    UINT32 ClockGates;
    MTK_DISP_OVL_ROUTE Route;
    UINT32 RawM4uRoot;
    UINT32 DsiMode;
    UINT32 VSyncLines;
    UINT32 VBackPorch;
    UINT32 VFrontPorch;
    UINT32 VActive;
    UINT32 HSyncBytes;
    UINT32 HBackPorchBytes;
    UINT32 HFrontPorchBytes;
    MTK_DISP_PRIMARY Primary;
} MTK_DISP_INHERITED_VIDEO;

typedef struct _MTK_DISP_OVL_PAUSE {
    UINT32 SavedEnable;
    BOOLEAN MayBePaused;
    BOOLEAN Drained;
} MTK_DISP_OVL_PAUSE;

typedef struct _MTK_DISP_OVL_ROUTE_LEASE {
    UINT32 DirectControl;
    BOOLEAN MayBeTranslated;
} MTK_DISP_OVL_ROUTE_LEASE;

/* The owner has exclusive OVL0 and LARB0 access, keeps their clocks on, and
 * prevents GCE/other display clients from rearming OVL. Start with a zeroed
 * lease. A failed drain can leave it stopped. On any error, keep the lease
 * until resume is confirmed. This only proves the OVL0/LARB0 data path
 * drained. The owner must independently account for other bank clients. */
BOOLEAN MtkDispPauseOvlFetch(const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_OVL_PAUSE *Pause);

/* Resume only after the original or a fully validated replacement route
 * and table are in service. A failed resume leaves the lease retryable. */
BOOLEAN MtkDispResumeOvlFetch(const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_OVL_PAUSE *Pause);

/* Switch the drained OVL0 to the owner's already-published bank 0 root.
 * Validate and pin the live direct POST primary before pausing OVL. Keep
 * that address and layout programmed while switching. The owner serializes
 * the registers and the root and starts with a zeroed Route lease. */
BOOLEAN MtkDispEnableOvlM4uRoute(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_OVL_PAUSE *Pause,
    const MTK_DISP_PRIMARY *BootPrimary, const MTK_DISP_M4U_STORAGE *Storage,
    const MTK_DISP_M4U_ROOT_LEASE *Root, MTK_DISP_OVL_ROUTE_LEASE *Route);

/* With the POST primary programmed and OVL drained, restore the saved
 * route before releasing the root or resuming direct fetch. On failure
 * retain the lease, pause and backing memory for recovery. */
BOOLEAN MtkDispRestoreOvlDirectRoute(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_OVL_PAUSE *Pause,
    MTK_DISP_OVL_ROUTE_LEASE *Route);

/* Inspect the inherited mode before claiming it. Only the configuration
 * gate status is touched when the remaining blocks are not clocked. */
BOOLEAN MtkDispInspectInheritedVideo(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_PANEL_DESC *Panel,
    MTK_DISP_INHERITED_VIDEO *Inherited);

/* Sibling multimedia domains must already be off, and the display domain
 * must be powered. The owner prevents their state changing while sampling.
 * Validates a clear bank root, direct ports and idle LARB1/LARB2. */
BOOLEAN MtkDispCheckDirectDisplayRequesters(const MTK_DISP_VIDEO_REGISTERS *Registers);

/* Validate the OS-owned POST framebuffer against a powered, stable display
 * path. BootPrimary describes the physical framebuffer in the POST mode. */
BOOLEAN MtkDispValidateDirectPostPrimary(
    const MTK_DISP_MMIO *Larb0,
    const MTK_DISP_MMIO *Ovl,
    const MTK_DISP_PRIMARY *BootPrimary);

/* Establish the initial read-only scanout geometry in a fresh state.
 * The caller owns the route, translations and backing pages. */
BOOLEAN MtkDispTrackInitialPrimary(
    const MTK_DISP_MMIO *Ovl, const MTK_DISP_PRIMARY *Primary, MTK_DISP_VIDEO_PRESENT *Present);

typedef struct _MTK_DISP_POST_TAKEOVER {
    MTK_DISP_PRIMARY Primary;
    MTK_DISP_OVL_PAUSE Pause;
    MTK_DISP_OVL_ROUTE_LEASE Route;
} MTK_DISP_POST_TAKEOVER;

typedef enum _MTK_DISP_POST_RESULT {
    MtkDispPostRejected,
    MtkDispPostActive,
    MtkDispPostRestored,
    MtkDispPostNeedsRecovery,
} MTK_DISP_POST_RESULT;

/* The exclusive display owner has validated inherited video mode, pinned
 * the POST primary and published the inactive table to DMA. All bank 0
 * clients except the direct OVL port are already quiesced. These operations
 * run under the owner's mode/flip serialization with display clocks held.
 * Root, Takeover and Present start zeroed. A failed takeover either restores
 * the original state or keeps the resources owned for retry of the restore. */
MTK_DISP_POST_RESULT MtkDispTakeOverPostScanout(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_PRIMARY *Post,
    UINT32 ExpectedRoot, const MTK_DISP_M4U_STORAGE *Storage, MTK_DISP_M4U_ROOT_LEASE *Root,
    MTK_DISP_POST_TAKEOVER *Takeover, MTK_DISP_VIDEO_PRESENT *Present);

/* Before release, stop new flips and return scanout to the retained POST
 * primary. Keep both mappings and the clock/ownership leases until this
 * operation confirms the original LARB route, root and enabled OVL. */
MTK_DISP_POST_RESULT MtkDispRestorePostScanout(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_M4U_ROOT_LEASE *Root,
    MTK_DISP_POST_TAKEOVER *Takeover, MTK_DISP_VIDEO_PRESENT *Present);

/* Paging and flips share one owner lock. Current and Pending are kept
 * resident through all uncertain states until device recovery proves idle. */
BOOLEAN MtkDispCanPageVideoRange(
    const MTK_DISP_VIDEO_PRESENT *Present, UINT64 Iova, UINT64 Bytes);

/* These functions are serialized by the owner of the display path, the
 * powered GCE thread, and the frame-done status bits. Present and GceFlip
 * start zeroed. Current and Next and the command packet stay pinned until
 * scanout is observed or recovery has proven the affected DMA users idle.
 * Packet is a synchronized common buffer belonging to the GCE adapter. */
MTK_DISP_VIDEO_RESULT MtkDispQueueVideoPresent(
    const MTK_DISP_VIDEO_IO *Io,
    MTK_DISP_VIDEO_PRESENT *Present,
    MTK_DISP_GCE_FLIP *GceFlip,
    MTK_DISP_DSI0_FLIP_PACKET *Packet,
    UINT64 PacketAddress,
    const MTK_DISP_PRIMARY *Current,
    const MTK_DISP_PRIMARY *Next,
    UINT32 Priority);

/* On ScanoutObserved, Current becomes the new visible primary and the
 * previous allocation no longer blocks paging through this tracker.
 * A rejected or uncertain result never authorizes a release by itself.
 * The interrupt owner handles faults and any unrelated IRQ status bits. */
MTK_DISP_VIDEO_RESULT MtkDispObserveVideoPresent(
    const MTK_DISP_VIDEO_IO *Io,
    MTK_DISP_VIDEO_PRESENT *Present,
    MTK_DISP_GCE_FLIP *GceFlip);

/* Advance up to one step toward the saved POST framebuffer. The owner
 * stops new presents, masks and drains the display ISR, and keeps the
 * translations and both framebuffers resident. Call again on Pending.
 * Only AlreadyCurrent or ScanoutObserved allows restoring direct routing. */
MTK_DISP_VIDEO_RESULT MtkDispReturnToPostPrimary(
    const MTK_DISP_VIDEO_IO *Io, MTK_DISP_VIDEO_PRESENT *Present,
    MTK_DISP_GCE_FLIP *GceFlip, MTK_DISP_DSI0_FLIP_PACKET *Packet, UINT64 PacketAddress,
    const MTK_DISP_PRIMARY *Post);

/* Consume only the enabled DSI video-frame interrupt on a clocked,
 * exclusively owned DSI block. Return TRUE when the interrupt was ours. */
BOOLEAN MtkDispAcknowledgeDsiFrameInterrupt(const MTK_DISP_MMIO *Dsi);

typedef enum _MTK_DISP_DSI_ARM_RESULT {
    MtkDispDsiArmRejected,
    MtkDispDsiArmActive,
    MtkDispDsiArmUnconfirmed
} MTK_DISP_DSI_ARM_RESULT;

/* The caller owns and synchronizes the assigned DSI IRQ. The panel clocks
 * and live mode must be held until mask/readback has completed. After an
 * unconfirmed enable, the caller still owns cleanup. */
MTK_DISP_DSI_ARM_RESULT MtkDispArmDsiFrameInterrupt(
    const MTK_DISP_VIDEO_REGISTERS *Registers,
    UINT32 VideoMode);

typedef enum _MTK_DISP_DIRECT_TRIAL_PHASE {
    MtkDispTrialIdle,
    MtkDispTrialReady,
    MtkDispTrialBufferPending,
    MtkDispTrialPostPending,
    MtkDispTrialRestored
} MTK_DISP_DIRECT_TRIAL_PHASE;

typedef struct _MTK_DISP_DIRECT_TRIAL {
    MTK_DISP_PRIMARY Post;
    MTK_DISP_PRIMARY Buffer;
    MTK_DISP_OVL_FLIP Address;
    UINT32 VideoMode;
    UINT32 ObservedAddress;
    MTK_DISP_DIRECT_TRIAL_PHASE Phase;
} MTK_DISP_DIRECT_TRIAL;

/* One live direct-addressed buffer round trip. The display owner holds the
 * mode, power and DMA surfaces. Only feed acknowledged DSI frame interrupts
 * to Advance. A pending trial may still be fetching the DMA allocation. */
BOOLEAN MtkDispPrepareDirectTrial(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_PRIMARY *Post,
    const MTK_DISP_PRIMARY *Buffer, UINT32 VideoMode, MTK_DISP_DIRECT_TRIAL *Trial);
void MtkDispAdvanceDirectTrial(const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_DIRECT_TRIAL *Trial);
BOOLEAN MtkDispDirectTrialReferencesBuffer(const MTK_DISP_DIRECT_TRIAL *Trial);

/* The display owner serializes these callbacks and holds both physical
 * ranges until the old address has retired on an observed panel frame. */
MTK_DISP_VIDEO_RESULT MtkDispQueueDirectVideoPresent(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present,
    const MTK_DISP_PRIMARY *Next, BOOLEAN ReportAtVblank);
/* Like MtkDispQueueDirectVideoPresent, plus accepts a 1-deep Queued next flip
 * while the current flip is in MtkDispVideoWaitFrame so the DSI EOF ISR can
 * retire the completed frame and latch the next surface on the same VBlank
 * (sustaining 60 Hz flips instead of capping at 30 Hz). */
MTK_DISP_VIDEO_RESULT MtkDispQueueDirectPipelinedPresent(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present,
    const MTK_DISP_PRIMARY *Next);
/* A visibility change is programmed on one DSI EOF and confirmed on
 * a later EOF. Hidden flips still latch and report their programmed address. */
MTK_DISP_VIDEO_RESULT MtkDispQueueDirectVisibility(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present, BOOLEAN Visible);
typedef enum _MTK_DISP_DSI_FRAME_RESULT {
    MtkDispDsiFrameUnhandled,
    MtkDispDsiFrameAcknowledged,
    MtkDispDsiFrameMasked,
    MtkDispDsiFrameUncontrolled
} MTK_DISP_DSI_FRAME_RESULT;

MTK_DISP_DSI_FRAME_RESULT MtkDispServiceDirectDsiFrameInterrupt(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present,
    UINT64 *FrameAddress);
/* Stop accepting flips first and keep all previous scanout storage pinned
 * until the DSI ISR has confirmed a fresh frame from POST. */
BOOLEAN MtkDispQueueDirectPostRestore(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present,
    const MTK_DISP_PRIMARY *Post);
/* Serialize with the ISR. Leave pending frame status for polling. */
BOOLEAN MtkDispMaskDsiFrameInterrupt(const MTK_DISP_MMIO *Dsi);

BOOLEAN MtkDispServiceDsiFrameInterrupt(
    const MTK_DISP_VIDEO_IO *Io, MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_FLIP *GceFlip,
    MTK_DISP_VIDEO_RESULT *Result);

/* Call while servicing a captured frame under the display owner lock. */
UINT64 MtkDispConfirmedVideoAddress(const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_VIDEO_PRESENT *Present);

#ifdef _KERNEL_MODE
#include "mtk_disp_vidpn.h"

struct _DXGK_DISPLAY_INFORMATION;

/* Use the display information returned by DxgkCbAcquirePostDisplayOwnership.
 * The caller retains display ownership and the framebuffer lifetime. */
BOOLEAN MtkDispGetDirectPostPrimary(
    const MTK_DISP_MMIO *Larb0,
    const MTK_DISP_MMIO *Ovl,
    const struct _DXGK_DISPLAY_INFORMATION *Post,
    MTK_DISP_PRIMARY *BootPrimary);

/* From StartDevice, capture Windows' POST descriptor and verify it against
 * the current direct OVL scanout. A successful callback supplies Post even
 * if hardware validation fails. Only overall success supplies BootPrimary. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispAcquirePostPrimary(
    const struct _DXGKRNL_INTERFACE *Dxgk, const MTK_DISP_VIDEO_REGISTERS *Registers,
    struct _DXGK_DISPLAY_INFORMATION *Post, MTK_DISP_PRIMARY *BootPrimary);

typedef struct _MTK_DISP_DIRECT_SURFACES {
    PDMA_ADAPTER DmaAdapter;
    void *CpuAddress;
    MTK_DISP_PRIMARY Primary[2];
} MTK_DISP_DIRECT_SURFACES;

/* Validated POST layout and requester DMA adapter, plus a zeroed output.
 * The owner may release these surfaces only after proving neither can be
 * referenced by the scanout, GPU, or queued commands. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispAllocateDirectSurfaces(
    PDMA_ADAPTER Adapter, const MTK_DISP_PRIMARY *Post, MTK_DISP_DIRECT_SURFACES *Surfaces);
_IRQL_requires_(PASSIVE_LEVEL)
void MtkDispFreeDirectSurfaces(MTK_DISP_DIRECT_SURFACES *Surfaces);

BOOLEAN MtkDispTrackInitialMappedPrimary(
    const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena, const MTK_DISP_PRIMARY *Primary,
    MTK_DISP_VIDEO_PRESENT *Present);

/* Same stop path, with the owning arena and active mapping revalidated
 * before each step. It remains usable after the VidPN path is removed. */
MTK_DISP_VIDEO_RESULT MtkDispReturnToMappedPostPrimary(
    const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena, const MTK_DISP_POST_TAKEOVER *Takeover,
    MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_BUFFER *Buffer);

/* The display owner keeps LARB0 and the nonsecure bank powered and holds
 * their routing and translations stable for the lifetime of the flip.
 * Committed is read under the same synchronization as the present state. */
MTK_DISP_VIDEO_RESULT MtkDispQueueMappedVideoPresent(
    const MTK_DISP_VIDEO_IO *Io,
    const MTK_DISP_MMIO *Larb0,
    const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena,
    const MTK_DISP_VIDPN_COMMIT *Committed,
    MTK_DISP_VIDEO_PRESENT *Present,
    MTK_DISP_GCE_BUFFER *Buffer,
    const MTK_DISP_PRIMARY *Current,
    const MTK_DISP_PRIMARY *Next,
    UINT32 Priority);
MTK_DISP_VIDEO_RESULT MtkDispObserveMappedVideoPresent(
    const MTK_DISP_VIDEO_IO *Io,
    const MTK_DISP_MMIO *Larb0,
    const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena,
    MTK_DISP_VIDEO_PRESENT *Present,
    MTK_DISP_GCE_BUFFER *Buffer);
BOOLEAN MtkDispServiceMappedDsiFrameInterrupt(
    const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena, MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_BUFFER *Buffer,
    UINT64 *FrameAddress);
#endif

#endif /* MTK_DISP_PRESENT_H */
