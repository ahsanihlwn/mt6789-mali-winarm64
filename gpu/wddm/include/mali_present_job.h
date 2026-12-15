/* SPDX-License-Identifier: MIT */
#ifndef MALI_PRESENT_JOB_H
#define MALI_PRESENT_JOB_H

#include "mtk_disp_copy.h"
#ifdef _KERNEL_MODE
#include <windef.h>
#endif

#define MALI_PRESENT_JOB_SHARED_BYTES   0x600u
#define MALI_PRESENT_JOB_RECT_BYTES     0x100u
#define MALI_PRESENT_JOB_OFFSET         0x080u
#define MALI_PRESENT_JOB_HEADER_BYTES   0x080u
#define MALI_PRESENT_MAX_RECTS          8u
#define MALI_PRESENT_CHAIN_BYTES(Count) \
    (MALI_PRESENT_JOB_SHARED_BYTES + ((Count) - 1u) * MALI_PRESENT_JOB_RECT_BYTES)

typedef enum _MALI_PRESENT_PASS_RESULT {
    MaliPresentPassInvalid,
    MaliPresentPassNoSpace,
    MaliPresentPassComplete,
    MaliPresentPassMore,
} MALI_PRESENT_PASS_RESULT;

typedef struct _MALI_PRESENT_COPY_PASS {
    UINT32 Count;
    UINT32 NextRect;
    MTK_DISP_COPY_PLAN Plans[MALI_PRESENT_MAX_RECTS];
} MALI_PRESENT_COPY_PASS;

/* Plan one batch from WDDM's preclipped destination rectangles. The next
 * index becomes MultipassOffset only after the driver commits this batch.
 * Invalid geometry and insufficient space leave Pass untouched. */
MALI_PRESENT_PASS_RESULT MaliPlanPresentCopyPass(
    const MTK_DISP_COPY_SURFACE *Source, const RECT *SourceRect,
    const MTK_DISP_COPY_SURFACE *Destination, const RECT *LogicalDestination,
    const RECT *DirtyRects, UINT32 DirtyRectCount, UINT32 FirstRect,
    MTK_DISP_COPY_ROTATION Rotation, UINT32 ControlBytes, MALI_PRESENT_COPY_PASS *Pass);

/* Prepare a chain of linear BGRA8 rectangles on Valhall v9. The caller holds
 * both allocation references and residency, maps the control buffer as
 * executable, and orders the scheduler fence before scanout. Failure leaves
 * the entire control buffer untouched. */
BOOLEAN MaliPreparePresentCopyChain(
    VOID *Control, UINT32 ControlBytes, UINT64 ControlVa,
    UINT64 SourceVa, UINT64 SourceBytes, UINT64 DestinationVa, UINT64 DestinationBytes,
    const MTK_DISP_COPY_PLAN *Plans, UINT32 PlanCount);

/* Prepare private worker storage after both operands have been validated at
 * leaf level under the same VidMm root. Branch is the physical address of
 * the private L1 table. Its VA offset zero must map Control as a writable,
 * executable page. Zero means this batch must not be submitted. */
UINT64 MaliPreparePresentJobRoot(
    UINT64 *PrivateRoot, const UINT64 *VidMmRoot, UINT64 Branch,
    VOID *Control, UINT32 ControlBytes, UINT64 SourceVa, UINT64 SourceBytes,
    UINT64 DestinationVa, UINT64 DestinationBytes, const MALI_PRESENT_COPY_PASS *Pass);

/* Verify every job's descriptor writeback after a terminal, idle-slot IRQ
 * and the caller's DMA read barrier. Slot status alone does not inspect
 * individual descriptors. */
BOOLEAN MaliPresentCopyCompleted(const volatile VOID *Control, UINT32 ControlBytes, UINT32 PlanCount);

typedef enum _MALI_SCALE_MODE {
    MaliScaleStretched = 0,
    MaliScaleAspectCentered = 1,
    MaliScaleCentered = 2,
} MALI_SCALE_MODE;

typedef struct _MALI_SCALE_PLAN {
    UINT32 SrcWidth;
    UINT32 SrcHeight;
    UINT32 SrcPitch;
    UINT32 DstWidth;
    UINT32 DstHeight;
    UINT32 DstPitch;
    UINT32 VpX;
    UINT32 VpY;
    UINT32 VpW;
    UINT32 VpH;
    UINT32 StepX;
    UINT32 StepY;
} MALI_SCALE_PLAN;

/* Compute overflow-safe integer viewport and 16.16 fixed-point scale steps
 * for scaling a linear SrcWidth x SrcHeight primary into a DstWidth x DstHeight
 * physical scanout shadow buffer (with black letterbox/pillarbox outside Vp). */
BOOLEAN MaliPlanScaleViewport(
    UINT32 SrcWidth, UINT32 SrcHeight, UINT32 SrcPitch,
    UINT32 DstWidth, UINT32 DstHeight, UINT32 DstPitch,
    MALI_SCALE_MODE Mode, MALI_SCALE_PLAN *Plan);

/* Pack a single-job Valhall v9 compute shader that scales SourceVa into
 * DestinationVa using Plan. Status writeback is at MALI_PRESENT_JOB_OFFSET,
 * verified via MaliPresentCopyCompleted(Control, ControlBytes, 1u). */
BOOLEAN MaliPrepareScaleChain(
    VOID *Control, UINT32 ControlBytes, UINT64 ControlVa,
    UINT64 SourceVa, UINT64 SourceBytes,
    UINT64 DestinationVa, UINT64 DestinationBytes,
    const MALI_SCALE_PLAN *Plan);

#endif
