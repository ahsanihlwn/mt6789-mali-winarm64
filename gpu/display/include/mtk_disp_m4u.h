/* SPDX-License-Identifier: MIT */
#ifndef MTK_DISP_M4U_H
#define MTK_DISP_M4U_H

#include "mtk_disp_soc.h"

#define MTK_DISP_M4U_ROOT_ENTRIES 16384u
#define MTK_DISP_M4U_LEAF_ENTRIES 256u

/* MT6789 M4U_PORT_L0_OVL_RDMA0 is LARB0 port 2. */
#define MTK_DISP_OVL0_NONSEC_CON 0x388u
#define MTK_DISP_OVL0_MMU_ENABLE 0x0001u
#define MTK_DISP_OVL0_BANK_MASK  0xff00u

typedef struct _MTK_DISP_M4U_STORAGE {
    UINT32 *Root;
    UINT32 *Leaves;
    UINT64 RootAddress;
    UINT64 LeafAddress;
    UINT32 LeafTables;
} MTK_DISP_M4U_STORAGE;

typedef struct _MTK_DISP_M4U_MAPPING {
    UINT32 Iova;
    const UINT64 *PageFrames;
    SIZE_T PageCount;
} MTK_DISP_M4U_MAPPING;

typedef struct _MTK_DISP_M4U_APERTURE {
    UINT32 Base;
    UINT32 Bytes;
    UINT32 FirstLeaf;
    UINT32 RootAddress;
    UINT8 *ResidentPages;
    SIZE_T ResidentPageCount;
} MTK_DISP_M4U_APERTURE;

/* The caller has proved that the exact POST span is contiguous physical
 * memory which the OS keeps pinned. The current direct scanout address
 * becomes the IOVA when switching OVL0 to bank 0. */
BOOLEAN MtkDispM4uDescribeIdentityPrimary(
    const MTK_DISP_PRIMARY *Primary, UINT64 *Frames, SIZE_T FrameCapacity,
    MTK_DISP_M4U_MAPPING *Mapping);

/* Build an inactive MT6789 display table. Root points to 64 KiB of
 * writable table memory. Leaves points to LeafTables consecutive 1 KiB
 * tables. The supplied table addresses are in the M4U walker's address
 * space. Mappings are ordered, owned and page-aligned in disjoint 1 MiB
 * table slots below 4 GiB. The source pages are pinned
 * RAM accessible to the display port and disjoint from table memory.
 * The caller handles cache publication, TLB and scanout lifetime. */
BOOLEAN MtkDispM4uBuildInactiveTable(
    const MTK_DISP_M4U_STORAGE *Storage,
    const MTK_DISP_M4U_MAPPING *Mappings,
    SIZE_T MappingCount);

/* The owner supplies a disjoint 1 MiB-aligned Base and Bytes and nonpaged
 * ResidentPages storage with one byte per aperture page. Reserve the empty
 * leaves before publication and bind the aperture to this root. */
BOOLEAN MtkDispM4uBuildInactiveWithAperture(
    const MTK_DISP_M4U_STORAGE *Storage,
    const MTK_DISP_M4U_MAPPING *Mappings, SIZE_T MappingCount,
    MTK_DISP_M4U_APERTURE *Aperture);

/* Size or build the disjoint POST identity map and empty VidMm aperture.
 * The caller owns and pins the physical POST span. The optional Storage
 * must be inactive. Its lifetime covers the aperture's residency array. */
UINT32 MtkDispM4uPostArenaLeafCount(const MTK_DISP_PRIMARY *Post, UINT32 Base, UINT32 Bytes);
BOOLEAN MtkDispM4uBuildPostArena(
    const MTK_DISP_M4U_STORAGE *Storage, const MTK_DISP_PRIMARY *Post, MTK_DISP_M4U_APERTURE *Aperture);

typedef struct _MTK_DISP_M4U_ROOT_LEASE {
    UINT32 OriginalRoot;
    UINT32 CandidateRoot;
    BOOLEAN CandidateMayBeReferenced;
    BOOLEAN CandidateConfirmed;
} MTK_DISP_M4U_ROOT_LEASE;

typedef enum _MTK_DISP_M4U_RESULT {
    MtkDispM4uRejected,
    MtkDispM4uPublished,
    MtkDispM4uRestored,
    MtkDispM4uUncertain,
    MtkDispM4uBusy,
} MTK_DISP_M4U_RESULT;

/* Io covers the exclusively owned, powered nonsecure MT6789 display
 * M4U bank. The caller quiesces every requester using that bank before
 * either operation, serializes TLB access, and preserves all mappings
 * needed when the requesters restart. The inactive table must be
 * published to DMA before use. Keep both tables and their pages pinned
 * while CandidateMayBeReferenced is set, including after a timeout. */
MTK_DISP_M4U_RESULT MtkDispM4uPublishRoot(
    const MTK_DISP_MMIO *Io,
    MTK_DISP_M4U_ROOT_LEASE *Lease,
    UINT32 ExpectedRoot,
    const MTK_DISP_M4U_STORAGE *Candidate);
MTK_DISP_M4U_RESULT MtkDispM4uRestoreRoot(
    const MTK_DISP_MMIO *Io,
    MTK_DISP_M4U_ROOT_LEASE *Lease);

/* Check each page of a possibly sparse range. Call under the table owner's
 * synchronization with aperture updates and root switches. */
BOOLEAN MtkDispM4uCoversRange(
    const MTK_DISP_M4U_STORAGE *Storage,
    UINT64 Iova,
    UINT64 Bytes);
BOOLEAN MtkDispM4uIsIdentityRange(
    const MTK_DISP_M4U_STORAGE *Storage,
    UINT64 Iova,
    UINT64 Bytes);
BOOLEAN MtkDispM4uRootIsActive(
    const MTK_DISP_MMIO *Io,
    const MTK_DISP_M4U_ROOT_LEASE *Lease,
    const MTK_DISP_M4U_STORAGE *Storage);

/* Map a previously empty range or retire it to UnmappedFrame if PageFrames
 * is NULL. A zero UnmappedFrame leaves those entries invalid. The owner
 * serializes table updates, TLB access and scanout, keeps the source pages
 * pinned and proves scanout cannot access the range during an update.
 * An uncertain result disables presentation on this lease. Keep all backing
 * pages pinned until quiescence and recovery invalidate the stale mappings. */
MTK_DISP_M4U_RESULT MtkDispM4uUpdateAperture(
    const MTK_DISP_MMIO *Io, MTK_DISP_M4U_ROOT_LEASE *Lease,
    const MTK_DISP_M4U_STORAGE *Storage, const MTK_DISP_M4U_APERTURE *Aperture,
    UINT32 Iova, const UINT64 *PageFrames, SIZE_T PageCount, UINT64 UnmappedFrame);

/* Placeholder-backed pages must not become sources of a present. */
BOOLEAN MtkDispM4uApertureAllowsScanout(
    const MTK_DISP_M4U_APERTURE *Aperture, UINT64 Iova, UINT64 Bytes);

/* Read the bank selection and MMU enable from the powered LARB0 block. */
BOOLEAN MtkDispOvl0RoutesToM4uBank0(const MTK_DISP_MMIO *Larb0);
BOOLEAN MtkDispOvl0BypassesM4u(const MTK_DISP_MMIO *Larb0);

#ifdef _KERNEL_MODE
BOOLEAN MtkDispM4uBindMmio(MTK_DISP_MMIO *Io, void *Region, SIZE_T RegionBytes);

typedef struct _MTK_DISP_M4U_ARENA {
    PDMA_ADAPTER DmaAdapter;
    void *Buffer;
    PHYSICAL_ADDRESS BufferAddress;
    ULONG BufferBytes;
    MTK_DISP_M4U_STORAGE Tables;
    MTK_DISP_M4U_ROOT_LEASE Lease;
    MTK_DISP_M4U_APERTURE Aperture;
    UINT8 *OwnedResidentPages;
} MTK_DISP_M4U_ARENA;

/* Allocate once with the page-table walker's own DMA adapter. Retain the
 * adapter while the arena exists. Arena is zero-initialized by the owner. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispM4uAllocateArena(MTK_DISP_M4U_ARENA *Arena, PDMA_ADAPTER DmaAdapter, UINT32 LeafTables);
/* Allocate and populate from an inactive root. Caller supplies the actual
 * walker DMA adapter, a pinned direct POST allocation and the chosen IOVA. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispM4uPreparePostArena(
    MTK_DISP_M4U_ARENA *Arena, PDMA_ADAPTER DmaAdapter,
    const MTK_DISP_PRIMARY *Post, UINT32 Base, UINT32 Bytes);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispM4uReleaseArena(MTK_DISP_M4U_ARENA *Arena);
MTK_DISP_M4U_RESULT MtkDispM4uPublishArena(
    const MTK_DISP_MMIO *Io,
    MTK_DISP_M4U_ARENA *Arena,
    UINT32 ExpectedRoot,
    const MTK_DISP_M4U_MAPPING *Mappings,
    SIZE_T MappingCount,
    MTK_DISP_M4U_APERTURE *Aperture);

/* Describe a slice of the 4 KiB-page MDL supplied by VidMm. The result
 * borrows the PFNs and is used only while the caller owns those pages. */
BOOLEAN MtkDispM4uDescribeMdl(
    PMDL Mdl,
    SIZE_T FirstPage,
    SIZE_T PageCount,
    UINT32 Iova,
    MTK_DISP_M4U_MAPPING *Mapping);

struct _DXGKARG_BUILDPAGINGBUFFER;
struct _MTK_DISP_VIDEO_PRESENT;
/* Synchronous paging on the owned non-coherent display aperture. The
 * caller verifies the allocation and serializes retirement with scanout. */
MTK_DISP_M4U_RESULT MtkDispM4uApplyVidMmAperture(
    const MTK_DISP_MMIO *Io, MTK_DISP_M4U_ARENA *Arena, UINT32 SegmentId,
    const struct _DXGKARG_BUILDPAGINGBUFFER *Args,
    const struct _MTK_DISP_VIDEO_PRESENT *Present);
#endif

#endif /* MTK_DISP_M4U_H */
