/* SPDX-License-Identifier: MIT */
#include "mali_present_job.h"
#include "mali_job_root.h"

#define MALI_PRESENT_VA_LIMIT     (1ull << 48)
#define MALI_PRESENT_WORKGROUP_X  32u
#define MALI_PRESENT_PROGRAM      0x200u
#define MALI_PRESENT_SHADER       0x300u
#define MALI_PRESENT_WORKGROUP    0x040u
#define MALI_PRESENT_THREAD_DATA  0x500u

static BOOLEAN PresentPlanValid(const MTK_DISP_COPY_PLAN *Plan, UINT64 SourceBytes,
                                UINT64 DestinationBytes);

static BOOLEAN PresentRegion(const RECT *Rect, MTK_DISP_COPY_REGION *Region)
{
    if (!Rect || Rect->left < 0 || Rect->top < 0 ||
        Rect->right <= Rect->left || Rect->bottom <= Rect->top)
        return FALSE;

    *Region = (MTK_DISP_COPY_REGION){
        (UINT32)Rect->left, (UINT32)Rect->top,
        (UINT32)(Rect->right - Rect->left), (UINT32)(Rect->bottom - Rect->top)
    };
    return TRUE;
}

MALI_PRESENT_PASS_RESULT MaliPlanPresentCopyPass(
    const MTK_DISP_COPY_SURFACE *Source, const RECT *SourceRect,
    const MTK_DISP_COPY_SURFACE *Destination, const RECT *LogicalDestination,
    const RECT *DirtyRects, UINT32 DirtyRectCount, UINT32 FirstRect,
    MTK_DISP_COPY_ROTATION Rotation, UINT32 ControlBytes, MALI_PRESENT_COPY_PASS *Pass)
{
    MTK_DISP_COPY_REGION source, destination;
    const UINT32 total = DirtyRectCount ? DirtyRectCount : 1u;
    if (!Pass || !Source || !Destination || (DirtyRectCount && !DirtyRects) || FirstRect >= total ||
        !PresentRegion(SourceRect, &source) || !PresentRegion(LogicalDestination, &destination))
        return MaliPresentPassInvalid;
    if (ControlBytes < MALI_PRESENT_JOB_SHARED_BYTES)
        return MaliPresentPassNoSpace;

    const UINT32 available = 1u + (ControlBytes - MALI_PRESENT_JOB_SHARED_BYTES) / MALI_PRESENT_JOB_RECT_BYTES;
    MALI_PRESENT_COPY_PASS planned;
    planned.Count = total - FirstRect;
    if (planned.Count > available)
        planned.Count = available;
    if (planned.Count > MALI_PRESENT_MAX_RECTS)
        planned.Count = MALI_PRESENT_MAX_RECTS;
    planned.NextRect = FirstRect + planned.Count;

    for (UINT32 i = 0; i < planned.Count; ++i) {
        MTK_DISP_COPY_REGION dirty = destination;
        if ((DirtyRectCount && !PresentRegion(&DirtyRects[FirstRect + i], &dirty)) ||
            !MtkDispPlanPresentCopy(Source, &source, Destination, &destination, &dirty, Rotation,
                                    &planned.Plans[i]) ||
            !PresentPlanValid(&planned.Plans[i], Source->Bytes, Destination->Bytes))
            return MaliPresentPassInvalid;
    }

    for (UINT32 i = 0; i < planned.Count; ++i)
        Pass->Plans[i] = planned.Plans[i];
    Pass->Count = planned.Count;
    Pass->NextRect = planned.NextRect;
    return planned.NextRect == total ? MaliPresentPassComplete : MaliPresentPassMore;
}

static BOOLEAN RangeValid(UINT64 Address, UINT64 Bytes)
{
    return Address && !(Address & 3u) && Bytes && Bytes <= MALI_PRESENT_VA_LIMIT &&
           Address <= MALI_PRESENT_VA_LIMIT - Bytes;
}

static BOOLEAN RangesOverlap(UINT64 First, UINT64 FirstBytes, UINT64 Second, UINT64 SecondBytes)
{
    return First < Second + SecondBytes && Second < First + FirstBytes;
}

static BOOLEAN PresentPlanValid(const MTK_DISP_COPY_PLAN *Plan, UINT64 SourceBytes,
                                UINT64 DestinationBytes)
{
    if (!Plan || !Plan->Width || !Plan->Height ||
        Plan->Width > 0xffffu || Plan->Height > 0xffffu ||
        !Plan->SourceXStep || !Plan->SourceYStep ||
        (((UINT64)Plan->SourceXStep | (UINT64)Plan->SourceYStep | Plan->SourceOffset |
          Plan->DestinationOffset | Plan->DestinationPitch) & 3u) ||
        (UINT64)Plan->Width * 4u > Plan->DestinationPitch)
        return FALSE;

    /* The shader uses a signed 32-bit source delta and an unsigned 32-bit
     * destination delta. The extrema for an affine rectangle are corners. */
    const INT64 x = (INT64)Plan->SourceXStep * (Plan->Width - 1u);
    const INT64 y = (INT64)Plan->SourceYStep * (Plan->Height - 1u);
    const INT64 first = (x < 0 ? x : 0) + (y < 0 ? y : 0);
    const INT64 last = (x > 0 ? x : 0) + (y > 0 ? y : 0);
    const UINT64 row = (UINT64)Plan->DestinationPitch * (Plan->Height - 1u);
    const UINT64 destinationEnd = row + (UINT64)Plan->Width * 4u;
    return first >= (-0x7fffffffLL - 1) && last <= 0x7fffffffLL &&
           Plan->SourceOffset >= (UINT64)-first && Plan->SourceOffset < SourceBytes &&
           (UINT64)last + 4u <= SourceBytes - Plan->SourceOffset &&
           destinationEnd <= (1ull << 32) && Plan->DestinationOffset < DestinationBytes &&
           destinationEnd <= DestinationBytes - Plan->DestinationOffset;
}

static VOID PutAddress(UINT32 *Words, UINT64 Address)
{
    Words[0] = (UINT32)Address;
    Words[1] = (UINT32)(Address >> 32);
}

static VOID PackPresentProgram(UINT32 *Words, UINT64 ControlVa)
{
    static const UINT8 shader[] = {
#include "present-copy.inc"
    };
    _Static_assert(MALI_PRESENT_SHADER + sizeof(shader) <= MALI_PRESENT_THREAD_DATA,
                   "Valhall program overlaps thread data");

    UINT32 *program = Words + MALI_PRESENT_PROGRAM / sizeof(*program);
    UINT8 *code = (UINT8 *)Words + MALI_PRESENT_SHADER;
    for (UINT32 i = 0; i < sizeof(shader); ++i)
        code[i] = shader[i];
    program[0] = 0x80000018u;
    program[1] = (1u << 12) | (1u << 13);
    PutAddress(program + 2, ControlVa + MALI_PRESENT_SHADER);
}

static VOID PackPresentRect(
    UINT32 *Words, UINT64 RectVa, UINT64 ControlVa, UINT64 SourceVa, UINT64 DestinationVa,
    const MTK_DISP_COPY_PLAN *Plan, UINT32 Index, UINT64 NextJob)
{
    UINT32 *job = Words + MALI_PRESENT_JOB_OFFSET / sizeof(*job);
    const UINT32 groups = (Plan->Width + MALI_PRESENT_WORKGROUP_X - 1u) / MALI_PRESENT_WORKGROUP_X;
    Words[0] = groups;
    Words[1] = Plan->Height;
    Words[2] = 1;
    PutAddress(Words + 4, ControlVa + MALI_PRESENT_THREAD_DATA);
    PutAddress(Words + 6, DestinationVa + Plan->DestinationOffset);
    PutAddress(Words + 8, SourceVa + Plan->SourceOffset);
    Words[10] = (UINT32)Plan->SourceXStep;
    Words[11] = (UINT32)Plan->SourceYStep;
    Words[12] = Plan->DestinationPitch;
    Words[13] = Plan->Width;
    Words[0x11] = MALI_PRESENT_WORKGROUP_X - 1u;

    /* Valhall v9 Job Header: type is Compute (4), index is one-based,
     * and dependency 1 names the preceding job. */
    job[4] = ((Index + 1u) << 16) | (4u << 1);
    job[5] = Index;
    PutAddress(job + 6, NextJob);
    job[8] = MALI_PRESENT_WORKGROUP_X - 1u;
    job[9] = 1;
    job[10] = groups;
    job[11] = Plan->Height;
    job[12] = 1;
    job[17] = 7;
    PutAddress(job + 26, ControlVa + MALI_PRESENT_PROGRAM);
    PutAddress(job + 28, RectVa + MALI_PRESENT_WORKGROUP);
    PutAddress(job + 30, RectVa);
}

static UINT32 PresentRectOffset(UINT32 Index)
{
    return Index ? MALI_PRESENT_CHAIN_BYTES(Index) : 0;
}

BOOLEAN MaliPreparePresentCopyChain(
    VOID *Control, UINT32 ControlBytes, UINT64 ControlVa,
    UINT64 SourceVa, UINT64 SourceBytes, UINT64 DestinationVa, UINT64 DestinationBytes,
    const MTK_DISP_COPY_PLAN *Plans, UINT32 PlanCount)
{
    _Static_assert((MALI_PRESENT_JOB_OFFSET & 127u) == 0, "Valhall job must be 128-byte aligned");
    _Static_assert((MALI_PRESENT_JOB_SHARED_BYTES & 127u) == 0 &&
                   (MALI_PRESENT_JOB_RECT_BYTES & 127u) == 0, "Valhall job stride must preserve alignment");
    _Static_assert(MALI_PRESENT_JOB_OFFSET + MALI_PRESENT_JOB_HEADER_BYTES <= MALI_PRESENT_JOB_RECT_BYTES,
                   "Valhall rectangle descriptor must fit its reserved space");

    if (!Control || ((UINT_PTR)Control & 3u) || !Plans ||
        !PlanCount || PlanCount > MALI_PRESENT_MAX_RECTS)
        return FALSE;
    const UINT32 bytes = MALI_PRESENT_CHAIN_BYTES(PlanCount);
    if (ControlBytes < bytes || (ControlVa & 127u) || !RangeValid(ControlVa, bytes) ||
        !RangeValid(SourceVa, SourceBytes) || !RangeValid(DestinationVa, DestinationBytes) ||
        RangesOverlap(SourceVa, SourceBytes, DestinationVa, DestinationBytes) ||
        RangesOverlap(ControlVa, bytes, SourceVa, SourceBytes) ||
        RangesOverlap(ControlVa, bytes, DestinationVa, DestinationBytes))
        return FALSE;

    MTK_DISP_COPY_PLAN validated[MALI_PRESENT_MAX_RECTS];
    for (UINT32 i = 0; i < PlanCount; ++i) {
        validated[i] = Plans[i];
        if (!PresentPlanValid(&validated[i], SourceBytes, DestinationBytes))
            return FALSE;
    }

    UINT32 *words = Control;
    for (UINT32 i = 0; i < bytes / sizeof(*words); ++i)
        words[i] = 0;
    /* All rectangles use the same immutable shader and program descriptor.
     * The shader uses no TLS and does not read the reserved uniform at u2. */
    PackPresentProgram(words, ControlVa);
    for (UINT32 i = 0; i < PlanCount; ++i) {
        const UINT32 offset = PresentRectOffset(i);
        const UINT64 va = ControlVa + offset;
        const UINT64 next = i + 1u < PlanCount ? ControlVa + PresentRectOffset(i + 1u) + MALI_PRESENT_JOB_OFFSET : 0;
        PackPresentRect(words + offset / sizeof(*words), va, ControlVa, SourceVa,
                        DestinationVa, &validated[i], i, next);
    }
    return TRUE;
}

UINT64 MaliPreparePresentJobRoot(
    UINT64 *PrivateRoot, const UINT64 *VidMmRoot, UINT64 Branch,
    VOID *Control, UINT32 ControlBytes, UINT64 SourceVa, UINT64 SourceBytes,
    UINT64 DestinationVa, UINT64 DestinationBytes, const MALI_PRESENT_COPY_PASS *Pass)
{
    if (!Pass || !MaliJobRootCoversRange(VidMmRoot, SourceVa, SourceBytes) ||
        !MaliJobRootCoversRange(VidMmRoot, DestinationVa, DestinationBytes))
        return 0;

    const UINT64 controlVa = MaliBuildJobRoot(PrivateRoot, VidMmRoot, Branch);
    if (!controlVa || !MaliPreparePresentCopyChain(Control, ControlBytes, controlVa, SourceVa,
                    SourceBytes, DestinationVa, DestinationBytes, Pass->Plans, Pass->Count))
        return 0;

    return controlVa + MALI_PRESENT_JOB_OFFSET;
}

BOOLEAN MaliPresentCopyCompleted(const volatile VOID *Control, UINT32 ControlBytes, UINT32 PlanCount)
{
    if (!Control || ((UINT_PTR)Control & 3u) || !PlanCount || PlanCount > MALI_PRESENT_MAX_RECTS ||
        ControlBytes < MALI_PRESENT_CHAIN_BYTES(PlanCount))
        return FALSE;

    const volatile UINT8 *bytes = Control;
    for (UINT32 i = 0; i < PlanCount; ++i) {
        const volatile UINT32 *status = (const volatile UINT32 *)(bytes + PresentRectOffset(i) + MALI_PRESENT_JOB_OFFSET);
        /* Valhall descriptor writeback is DONE (1); idle JS_STATUS is 0. */
        if (*status != 1u)
            return FALSE;
    }
    return TRUE;
}

#define MALI_SCALE_WORKGROUP 0x100u

BOOLEAN MaliPlanScaleViewport(
    UINT32 SrcWidth, UINT32 SrcHeight, UINT32 SrcPitch,
    UINT32 DstWidth, UINT32 DstHeight, UINT32 DstPitch,
    MALI_SCALE_MODE Mode, MALI_SCALE_PLAN *Plan)
{
    if (!Plan || !SrcWidth || !SrcHeight || !DstWidth || !DstHeight ||
        SrcWidth > DstWidth || SrcHeight > DstHeight ||
        DstWidth > 0xffffu || DstHeight > 0xffffu ||
        SrcPitch < SrcWidth * 4u || (SrcPitch & 3u) || SrcPitch > 0x7fffffffu ||
        DstPitch < DstWidth * 4u || (DstPitch & 3u) || DstPitch > 0x7fffffffu)
        return FALSE;

    UINT32 vpW = DstWidth;
    UINT32 vpH = DstHeight;
    UINT32 vpX = 0u;
    UINT32 vpY = 0u;
    if (Mode == MaliScaleCentered) {
        vpW = SrcWidth;
        vpH = SrcHeight;
        vpX = (DstWidth - vpW) / 2u;
        vpY = (DstHeight - vpH) / 2u;
    } else if (Mode == MaliScaleAspectCentered) {
        const UINT64 lhs = (UINT64)SrcWidth * DstHeight;
        const UINT64 rhs = (UINT64)SrcHeight * DstWidth;
        if (lhs < rhs) {
            vpH = DstHeight;
            vpW = (UINT32)(lhs / SrcHeight);
            if (!vpW)
                vpW = 1u;
            if (vpW > DstWidth)
                vpW = DstWidth;
            vpX = (DstWidth - vpW) / 2u;
            vpY = 0u;
        } else if (lhs > rhs) {
            vpW = DstWidth;
            vpH = (UINT32)(rhs / SrcWidth);
            if (!vpH)
                vpH = 1u;
            if (vpH > DstHeight)
                vpH = DstHeight;
            vpX = 0u;
            vpY = (DstHeight - vpH) / 2u;
        }
    } else if (Mode != MaliScaleStretched) {
        return FALSE;
    }

    const UINT64 stepX64 = ((UINT64)SrcWidth << 16) / vpW;
    const UINT64 stepY64 = ((UINT64)SrcHeight << 16) / vpH;
    if (!stepX64 || !stepY64 || stepX64 > 0x10000ull || stepY64 > 0x10000ull)
        return FALSE;

    *Plan = (MALI_SCALE_PLAN){
        SrcWidth, SrcHeight, SrcPitch,
        DstWidth, DstHeight, DstPitch,
        vpX, vpY, vpW, vpH,
        (UINT32)stepX64, (UINT32)stepY64
    };
    return TRUE;
}

BOOLEAN MaliPrepareScaleChain(
    VOID *Control, UINT32 ControlBytes, UINT64 ControlVa,
    UINT64 SourceVa, UINT64 SourceBytes,
    UINT64 DestinationVa, UINT64 DestinationBytes,
    const MALI_SCALE_PLAN *Plan)
{
    static const UINT8 shader[] = {
#include "present-scale.inc"
    };
    _Static_assert(MALI_PRESENT_SHADER + sizeof(shader) <= MALI_PRESENT_THREAD_DATA,
                   "Valhall scale program overlaps thread data");

    if (!Control || ((UINT_PTR)Control & 3u) || !Plan ||
        !Plan->SrcWidth || !Plan->SrcHeight || !Plan->DstWidth || !Plan->DstHeight ||
        !Plan->VpW || !Plan->VpH || !Plan->StepX || !Plan->StepY ||
        Plan->VpX > Plan->DstWidth || Plan->VpW > Plan->DstWidth - Plan->VpX ||
        Plan->VpY > Plan->DstHeight || Plan->VpH > Plan->DstHeight - Plan->VpY ||
        Plan->SrcPitch < Plan->SrcWidth * 4u || (Plan->SrcPitch & 3u) ||
        Plan->DstPitch < Plan->DstWidth * 4u || (Plan->DstPitch & 3u))
        return FALSE;

    const UINT64 minSrc = (UINT64)Plan->SrcPitch * Plan->SrcHeight;
    const UINT64 minDst = (UINT64)Plan->DstPitch * Plan->DstHeight;
    const UINT64 maxSx = ((UINT64)(Plan->VpW - 1u) * Plan->StepX) >> 16;
    const UINT64 maxSy = ((UINT64)(Plan->VpH - 1u) * Plan->StepY) >> 16;
    if (ControlBytes < MALI_PRESENT_JOB_SHARED_BYTES || (ControlVa & 127u) ||
        SourceBytes < minSrc || DestinationBytes < minDst ||
        maxSx >= Plan->SrcWidth || maxSy >= Plan->SrcHeight ||
        !RangeValid(ControlVa, MALI_PRESENT_JOB_SHARED_BYTES) ||
        !RangeValid(SourceVa, SourceBytes) || !RangeValid(DestinationVa, DestinationBytes) ||
        RangesOverlap(SourceVa, SourceBytes, DestinationVa, DestinationBytes) ||
        RangesOverlap(ControlVa, MALI_PRESENT_JOB_SHARED_BYTES, SourceVa, SourceBytes) ||
        RangesOverlap(ControlVa, MALI_PRESENT_JOB_SHARED_BYTES, DestinationVa, DestinationBytes))
        return FALSE;

    UINT32 *words = Control;
    for (UINT32 i = 0; i < MALI_PRESENT_JOB_SHARED_BYTES / sizeof(*words); ++i)
        words[i] = 0u;

    UINT32 *program = words + MALI_PRESENT_PROGRAM / sizeof(*program);
    UINT8 *code = (UINT8 *)words + MALI_PRESENT_SHADER;
    for (UINT32 i = 0; i < sizeof(shader); ++i)
        code[i] = shader[i];
    program[0] = 0x80000018u;
    program[1] = (1u << 12) | (1u << 13);
    PutAddress(program + 2, ControlVa + MALI_PRESENT_SHADER);

    const UINT32 groups = (Plan->DstWidth + MALI_PRESENT_WORKGROUP_X - 1u) / MALI_PRESENT_WORKGROUP_X;
    words[0] = groups;
    words[1] = Plan->DstHeight;
    words[2] = 1u;
    PutAddress(words + 4, ControlVa + MALI_PRESENT_THREAD_DATA);
    PutAddress(words + 6, DestinationVa);
    PutAddress(words + 8, SourceVa);
    words[10] = Plan->DstWidth;
    words[11] = Plan->DstPitch;
    words[12] = Plan->VpX;
    words[13] = Plan->VpW;
    words[14] = Plan->VpY;
    words[15] = Plan->VpH;
    words[16] = Plan->StepX;
    words[17] = Plan->StepY;
    words[18] = Plan->SrcPitch;
    words[19] = 0xFF000000u;

    UINT32 *workgroup = words + MALI_SCALE_WORKGROUP / sizeof(*workgroup);
    workgroup[1] = MALI_PRESENT_WORKGROUP_X - 1u;

    UINT32 *job = words + MALI_PRESENT_JOB_OFFSET / sizeof(*job);
    job[4] = (1u << 16) | (4u << 1);
    job[5] = 0u;
    PutAddress(job + 6, 0ull);
    job[8] = MALI_PRESENT_WORKGROUP_X - 1u;
    job[9] = 1u;
    job[10] = groups;
    job[11] = Plan->DstHeight;
    job[12] = 1u;
    job[17] = 10u;
    PutAddress(job + 26, ControlVa + MALI_PRESENT_PROGRAM);
    PutAddress(job + 28, ControlVa + MALI_SCALE_WORKGROUP);
    PutAddress(job + 30, ControlVa);
    return TRUE;
}
