/* SPDX-License-Identifier: MIT */
#ifndef MTK_DISP_COPY_H
#define MTK_DISP_COPY_H

#include "mtk_disp_soc.h"

typedef enum _MTK_DISP_COPY_ROTATION {
    MtkDispCopyIdentity = 1,
    MtkDispCopyRotate90,
    MtkDispCopyRotate180,
    MtkDispCopyRotate270,
} MTK_DISP_COPY_ROTATION;

typedef struct _MTK_DISP_COPY_SURFACE {
    UINT32 Width;
    UINT32 Height;
    UINT32 Pitch;
    UINT64 Bytes;
} MTK_DISP_COPY_SURFACE;

typedef struct _MTK_DISP_COPY_REGION {
    UINT32 X;
    UINT32 Y;
    UINT32 Width;
    UINT32 Height;
} MTK_DISP_COPY_REGION;

typedef struct _MTK_DISP_COPY_PLAN {
    UINT64 SourceOffset;
    UINT64 DestinationOffset;
    INT32 SourceXStep;
    INT32 SourceYStep;
    UINT32 DestinationPitch;
    UINT32 Width;
    UINT32 Height;
} MTK_DISP_COPY_PLAN;

/* Convert a logical BGRA source box into raster-order reads for a physical
 * destination box. Rotation names follow WDDM's counter-clockwise convention.
 * A caller owns allocation residency and rejects overlapping storage. */
BOOLEAN MtkDispPlanCopy(
    const MTK_DISP_COPY_SURFACE *Source, const MTK_DISP_COPY_REGION *SourceRegion,
    const MTK_DISP_COPY_SURFACE *Destination, const MTK_DISP_COPY_REGION *DestinationRegion,
    MTK_DISP_COPY_ROTATION Rotation, MTK_DISP_COPY_PLAN *Plan);

/* Present rectangles are given in the desktop's logical coordinates.
 * With no scaling, map one dirty destination rectangle (or the entire
 * destination when Dirty is NULL) onto the fixed scanout raster. The
 * source rectangle stays in the source allocation's own coordinates. */
BOOLEAN MtkDispPlanPresentCopy(
    const MTK_DISP_COPY_SURFACE *Source, const MTK_DISP_COPY_REGION *SourceRegion,
    const MTK_DISP_COPY_SURFACE *Destination, const MTK_DISP_COPY_REGION *LogicalDestination,
    const MTK_DISP_COPY_REGION *Dirty, MTK_DISP_COPY_ROTATION Rotation,
    MTK_DISP_COPY_PLAN *Plan);

#endif
