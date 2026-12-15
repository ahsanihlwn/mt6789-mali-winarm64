/* SPDX-License-Identifier: MIT */
#include "mtk_disp_copy.h"

static BOOLEAN MtkDispCopyRectFits(UINT32 Width, UINT32 Height, const MTK_DISP_COPY_REGION *Region)
{
    return Region && Region->Width && Region->Height &&
           Region->X < Width && Region->Width <= Width - Region->X &&
           Region->Y < Height && Region->Height <= Height - Region->Y;
}

static BOOLEAN MtkDispCopyRegionFits(const MTK_DISP_COPY_SURFACE *Surface,
                                    const MTK_DISP_COPY_REGION *Region)
{
    return Surface && Surface->Pitch <= 0x7fffffffu &&
           !(Surface->Pitch & 3u) && (UINT64)Surface->Width * 4u <= Surface->Pitch &&
           (UINT64)Surface->Height * Surface->Pitch <= Surface->Bytes &&
           MtkDispCopyRectFits(Surface->Width, Surface->Height, Region);
}

BOOLEAN MtkDispPlanCopy(
    const MTK_DISP_COPY_SURFACE *Source, const MTK_DISP_COPY_REGION *SourceRegion,
    const MTK_DISP_COPY_SURFACE *Destination, const MTK_DISP_COPY_REGION *DestinationRegion,
    MTK_DISP_COPY_ROTATION Rotation, MTK_DISP_COPY_PLAN *Plan)
{
    if (!Plan || Rotation < MtkDispCopyIdentity || Rotation > MtkDispCopyRotate270 ||
        !MtkDispCopyRegionFits(Source, SourceRegion) ||
        !MtkDispCopyRegionFits(Destination, DestinationRegion))
        return FALSE;

    const BOOLEAN quarterTurn = Rotation == MtkDispCopyRotate90 || Rotation == MtkDispCopyRotate270;
    const UINT32 width = quarterTurn ? SourceRegion->Height : SourceRegion->Width;
    const UINT32 height = quarterTurn ? SourceRegion->Width : SourceRegion->Height;
    if (DestinationRegion->Width != width || DestinationRegion->Height != height)
        return FALSE;

    const INT32 pitch = (INT32)Source->Pitch;
    UINT32 x = SourceRegion->X;
    UINT32 y = SourceRegion->Y;
    INT32 xStep = 4;
    INT32 yStep = pitch;
    switch (Rotation) {
    case MtkDispCopyIdentity:
        break;
    case MtkDispCopyRotate90:
        x += SourceRegion->Width - 1u;
        xStep = pitch;
        yStep = -4;
        break;
    case MtkDispCopyRotate180:
        x += SourceRegion->Width - 1u;
        y += SourceRegion->Height - 1u;
        xStep = -4;
        yStep = -pitch;
        break;
    case MtkDispCopyRotate270:
        y += SourceRegion->Height - 1u;
        xStep = -pitch;
        yStep = 4;
        break;
    }

    *Plan = (MTK_DISP_COPY_PLAN) {
        (UINT64)y * Source->Pitch + (UINT64)x * 4u,
        (UINT64)DestinationRegion->Y * Destination->Pitch + (UINT64)DestinationRegion->X * 4u,
        xStep, yStep, Destination->Pitch, width, height,
    };
    return TRUE;
}

BOOLEAN MtkDispPlanPresentCopy(
    const MTK_DISP_COPY_SURFACE *Source, const MTK_DISP_COPY_REGION *SourceRegion,
    const MTK_DISP_COPY_SURFACE *Destination, const MTK_DISP_COPY_REGION *LogicalDestination,
    const MTK_DISP_COPY_REGION *Dirty, MTK_DISP_COPY_ROTATION Rotation,
    MTK_DISP_COPY_PLAN *Plan)
{
    if (!Plan || !Destination || Rotation < MtkDispCopyIdentity || Rotation > MtkDispCopyRotate270 ||
        !MtkDispCopyRegionFits(Source, SourceRegion))
        return FALSE;

    const BOOLEAN quarterTurn = Rotation == MtkDispCopyRotate90 || Rotation == MtkDispCopyRotate270;
    const UINT32 width = quarterTurn ? Destination->Height : Destination->Width;
    const UINT32 height = quarterTurn ? Destination->Width : Destination->Height;
    if (!MtkDispCopyRectFits(width, height, LogicalDestination) ||
        SourceRegion->Width != LogicalDestination->Width || SourceRegion->Height != LogicalDestination->Height)
        return FALSE;

    const MTK_DISP_COPY_REGION *dirty = Dirty ? Dirty : LogicalDestination;
    if (dirty->X < LogicalDestination->X || dirty->Y < LogicalDestination->Y)
        return FALSE;
    const MTK_DISP_COPY_REGION relative = {
        dirty->X - LogicalDestination->X, dirty->Y - LogicalDestination->Y,
        dirty->Width, dirty->Height
    };
    if (!MtkDispCopyRectFits(LogicalDestination->Width, LogicalDestination->Height, &relative))
        return FALSE;

    const MTK_DISP_COPY_REGION source = {
        SourceRegion->X + relative.X, SourceRegion->Y + relative.Y, relative.Width, relative.Height
    };
    MTK_DISP_COPY_REGION target = *dirty;
    switch (Rotation) {
    case MtkDispCopyIdentity:
        break;
    case MtkDispCopyRotate90:
        target = (MTK_DISP_COPY_REGION){dirty->Y, width - (dirty->X + dirty->Width),
                                       dirty->Height, dirty->Width};
        break;
    case MtkDispCopyRotate180:
        target.X = width - (dirty->X + dirty->Width);
        target.Y = height - (dirty->Y + dirty->Height);
        break;
    case MtkDispCopyRotate270:
        target = (MTK_DISP_COPY_REGION){height - (dirty->Y + dirty->Height), dirty->X,
                                       dirty->Height, dirty->Width};
        break;
    }
    return MtkDispPlanCopy(Source, &source, Destination, &target, Rotation, Plan);
}
