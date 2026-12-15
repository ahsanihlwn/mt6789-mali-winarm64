/* MT6789 M4U short descriptors for the display IOVA domain.
 * Descriptor sizes and the PA extension are from the stock MediaTek
 * ARMv7s IOMMU implementation, with 34-bit input and 35-bit output.
 * SPDX-License-Identifier: MIT
 */
#include "mtk_disp_m4u.h"
#ifdef _KERNEL_MODE
#include <windef.h>
#include <d3dkmddi.h>
#include "mtk_disp_present.h"
#endif

#define M4U_PAGE_SHIFT       12u
#define M4U_LEAF_COVER       (1u << 20)
#define M4U_DISPLAY_END      (1ull << 32)
#define M4U_OUTPUT_END       (1ull << 35)
#define M4U_ROOT_BYTES       (MTK_DISP_M4U_ROOT_ENTRIES * sizeof(UINT32))
#define M4U_LEAF_BYTES       (MTK_DISP_M4U_LEAF_ENTRIES * sizeof(UINT32))
#define M4U_NS_TABLE         0x009u
#define M4U_NORMAL_NC_PAGE   0xc42u /* small page, TEX=1, shareable, not global */
#define M4U_PA32_PTE_BIT     (1u << 9)
#define M4U_PA33_PTE_BIT     (1u << 4)
#define M4U_PA34_PTE_BIT     (1u << 5)
#define M4U_RESIDENCY_TAG    'u4MP'

/* Nonsecure MT6789 display bank, using the vendor GEN2 invalidate registers. */
#define M4U_PT_BASE         0x000u
#define M4U_PT_ADDRESS_MASK 0xffffff80u /* vendor MMU_PT_ADDR_MASK */
#define M4U_INVALIDATE      0x020u
#define M4U_INV_START       0x024u
#define M4U_INV_END         0x028u
#define M4U_INV_SELECT      0x02cu
#define M4U_INV_DONE        0x12cu
#define M4U_INV_RANGE       1u
#define M4U_INV_BUSY_MASK   3u
#define M4U_INV_BOTH_LEVELS 3u

static UINT32 MtkDispM4uEncodePage(UINT64 frame)
{
    const UINT64 address = frame << M4U_PAGE_SHIFT;
    UINT32 entry = (UINT32)address | M4U_NORMAL_NC_PAGE;
    if (address & (1ull << 32))
        entry |= M4U_PA32_PTE_BIT;
    if (address & (1ull << 33))
        entry |= M4U_PA33_PTE_BIT;
    if (address & (1ull << 34))
        entry |= M4U_PA34_PTE_BIT;
    return entry;
}

static BOOLEAN MtkDispM4uStorageValid(const MTK_DISP_M4U_STORAGE *s)
{
    if (!s || !s->Root || !s->Leaves || !s->LeafTables ||
        s->LeafTables > M4U_DISPLAY_END / M4U_LEAF_COVER ||
        ((ULONG_PTR)s->Root & 3u) || ((ULONG_PTR)s->Leaves & 3u) ||
        !s->RootAddress || (s->RootAddress & (M4U_ROOT_BYTES - 1u)) ||
        !s->LeafAddress || (s->LeafAddress & (M4U_LEAF_BYTES - 1u)))
        return FALSE;

    const UINT64 leavesBytes = (UINT64)s->LeafTables * M4U_LEAF_BYTES;
    if (s->RootAddress > M4U_DISPLAY_END - M4U_ROOT_BYTES ||
        s->LeafAddress > M4U_DISPLAY_END - leavesBytes)
        return FALSE;
    const ULONG_PTR rootVa = (ULONG_PTR)s->Root;
    const ULONG_PTR leafVa = (ULONG_PTR)s->Leaves;
    if (rootVa > (ULONG_PTR)-1 - M4U_ROOT_BYTES ||
        leafVa > (ULONG_PTR)-1 - leavesBytes)
        return FALSE;
    return (s->RootAddress + M4U_ROOT_BYTES <= s->LeafAddress ||
            s->LeafAddress + leavesBytes <= s->RootAddress) &&
           (rootVa + M4U_ROOT_BYTES <= leafVa || leafVa + leavesBytes <= rootVa);
}

static BOOLEAN MtkDispM4uFrameValid(const MTK_DISP_M4U_STORAGE *Storage, UINT64 Frame)
{
    if (!Frame || Frame >= (M4U_OUTPUT_END >> M4U_PAGE_SHIFT))
        return FALSE;

    const UINT64 address = Frame << M4U_PAGE_SHIFT;
    const UINT64 end = address + (1u << M4U_PAGE_SHIFT);
    return (address >= Storage->RootAddress + M4U_ROOT_BYTES || end <= Storage->RootAddress) &&
           (address >= Storage->LeafAddress + (UINT64)Storage->LeafTables * M4U_LEAF_BYTES ||
            end <= Storage->LeafAddress);
}

static BOOLEAN MtkDispM4uApertureValid(const MTK_DISP_M4U_APERTURE *Aperture)
{
    return Aperture && Aperture->Base && Aperture->Bytes &&
           !((Aperture->Base | Aperture->Bytes) & (M4U_LEAF_COVER - 1u)) &&
           Aperture->ResidentPages && Aperture->ResidentPageCount == (Aperture->Bytes >> M4U_PAGE_SHIFT) &&
           (UINT64)Aperture->Base + Aperture->Bytes <= M4U_DISPLAY_END;
}

static BOOLEAN MtkDispM4uDescribeIdentityRange(const MTK_DISP_PRIMARY *Primary, MTK_DISP_M4U_MAPPING *Mapping)
{
    const UINT32 pageMask = (1u << M4U_PAGE_SHIFT) - 1u;
    if (!Primary || !Primary->Width || !Primary->Height ||
        Primary->Pitch < (UINT64)Primary->Width * 4u || !Primary->DisplayAddress ||
        (Primary->DisplayAddress & pageMask) || Primary->DisplayAddress >= M4U_DISPLAY_END ||
        (Primary->MappedBytes & pageMask) ||
        Primary->MappedBytes != (UINT64)Primary->Pitch * Primary->Height ||
        Primary->MappedBytes > M4U_DISPLAY_END - Primary->DisplayAddress)
        return FALSE;

    *Mapping = (MTK_DISP_M4U_MAPPING){(UINT32)Primary->DisplayAddress, NULL,
                                    (SIZE_T)(Primary->MappedBytes >> M4U_PAGE_SHIFT)};
    return TRUE;
}

BOOLEAN MtkDispM4uDescribeIdentityPrimary(
    const MTK_DISP_PRIMARY *Primary, UINT64 *Frames, SIZE_T FrameCapacity,
    MTK_DISP_M4U_MAPPING *Mapping)
{
    MTK_DISP_M4U_MAPPING identity;
    if (!Frames || !Mapping || !MtkDispM4uDescribeIdentityRange(Primary, &identity) || identity.PageCount > FrameCapacity)
        return FALSE;
    const UINT64 first = identity.Iova >> M4U_PAGE_SHIFT;
    for (SIZE_T i = 0; i < identity.PageCount; ++i)
        Frames[i] = first + i;
    identity.PageFrames = Frames;
    *Mapping = identity;
    return TRUE;
}

static SIZE_T MtkDispM4uFirstPage(const MTK_DISP_M4U_MAPPING *Mapping)
{
    return (Mapping->Iova & (M4U_LEAF_COVER - 1u)) >> M4U_PAGE_SHIFT;
}

static SIZE_T MtkDispM4uMappingLeafCount(const MTK_DISP_M4U_MAPPING *Mapping)
{
    return (MtkDispM4uFirstPage(Mapping) + Mapping->PageCount + MTK_DISP_M4U_LEAF_ENTRIES - 1u) /
           MTK_DISP_M4U_LEAF_ENTRIES;
}

UINT32 MtkDispM4uPostArenaLeafCount(const MTK_DISP_PRIMARY *Post, UINT32 Base, UINT32 Bytes)
{
    MTK_DISP_M4U_MAPPING post;
    const UINT64 apertureEnd = (UINT64)Base + Bytes;
    if (!Base || !Bytes || ((Base | Bytes) & (M4U_LEAF_COVER - 1u)) ||
        apertureEnd > M4U_DISPLAY_END || !MtkDispM4uDescribeIdentityRange(Post, &post))
        return 0;

    const SIZE_T postLeaves = MtkDispM4uMappingLeafCount(&post);
    const UINT64 postBase = post.Iova & ~(UINT64)(M4U_LEAF_COVER - 1u);
    if (postBase < apertureEnd && postBase + postLeaves * M4U_LEAF_COVER > Base)
        return 0;
    return (UINT32)postLeaves + Bytes / M4U_LEAF_COVER;
}

static UINT64 MtkDispM4uMappingFrame(const MTK_DISP_M4U_MAPPING *Map, SIZE_T Page)
{
    return Map->PageFrames ? Map->PageFrames[Page] : (Map->Iova >> M4U_PAGE_SHIFT) + Page;
}

static BOOLEAN MtkDispM4uBuildInactive(
    const MTK_DISP_M4U_STORAGE *Storage, const MTK_DISP_M4U_MAPPING *Mappings,
    SIZE_T MappingCount, MTK_DISP_M4U_APERTURE *Aperture, BOOLEAN IdentityPost)
{
    if (!MtkDispM4uStorageValid(Storage) || !Mappings || !MappingCount ||
        MappingCount > Storage->LeafTables || (Aperture && !MtkDispM4uApertureValid(Aperture)))
        return FALSE;

    UINT64 previousLeafEnd = 0;
    SIZE_T leafTables = 0;
    for (SIZE_T index = 0; index < MappingCount; ++index) {
        const MTK_DISP_M4U_MAPPING *map = &Mappings[index];
        const UINT64 start = map->Iova & ~(UINT64)(M4U_LEAF_COVER - 1u);
        if (!map->Iova || (map->Iova & ((1u << M4U_PAGE_SHIFT) - 1u)) ||
            start < previousLeafEnd || (!map->PageFrames && !IdentityPost) || !map->PageCount ||
            map->PageCount > ((M4U_DISPLAY_END - map->Iova) >> M4U_PAGE_SHIFT))
            return FALSE;

        const SIZE_T required = MtkDispM4uMappingLeafCount(map);
        if (required > Storage->LeafTables - leafTables)
            return FALSE;
        const UINT64 leafEnd = start + (UINT64)required * M4U_LEAF_COVER;
        if (Aperture && start < (UINT64)Aperture->Base + Aperture->Bytes && leafEnd > Aperture->Base)
            return FALSE;
        leafTables += required;
        previousLeafEnd = leafEnd;

        for (SIZE_T page = 0; page < map->PageCount; ++page)
            if (!MtkDispM4uFrameValid(Storage, MtkDispM4uMappingFrame(map, page)))
                return FALSE;
    }

    const SIZE_T apertureLeaves = Aperture ? Aperture->Bytes / M4U_LEAF_COVER : 0;
    if (apertureLeaves > Storage->LeafTables - leafTables)
        return FALSE;

    for (SIZE_T entry = 0; entry < MTK_DISP_M4U_ROOT_ENTRIES; ++entry)
        Storage->Root[entry] = 0;
    for (SIZE_T entry = 0; entry < (leafTables + apertureLeaves) * MTK_DISP_M4U_LEAF_ENTRIES; ++entry)
        Storage->Leaves[entry] = 0;

    SIZE_T leaf = 0;
    for (SIZE_T index = 0; index < MappingCount; ++index) {
        const MTK_DISP_M4U_MAPPING *map = &Mappings[index];
        const SIZE_T required = MtkDispM4uMappingLeafCount(map);
        UINT32 *ptes = Storage->Leaves + leaf * MTK_DISP_M4U_LEAF_ENTRIES + MtkDispM4uFirstPage(map);
        for (SIZE_T page = 0; page < map->PageCount; ++page)
            ptes[page] = MtkDispM4uEncodePage(MtkDispM4uMappingFrame(map, page));
        for (SIZE_T slot = 0; slot < required; ++slot) {
            const UINT32 address = (UINT32)(Storage->LeafAddress + (leaf + slot) * M4U_LEAF_BYTES);
            Storage->Root[(map->Iova >> 20) + slot] = address | M4U_NS_TABLE;
        }
        leaf += required;
    }

    if (Aperture) {
        for (SIZE_T page = 0; page < Aperture->ResidentPageCount; ++page)
            Aperture->ResidentPages[page] = 0;
        for (SIZE_T slot = 0; slot < apertureLeaves; ++slot) {
            const UINT32 address = (UINT32)(Storage->LeafAddress + (leaf + slot) * M4U_LEAF_BYTES);
            Storage->Root[(Aperture->Base >> 20) + slot] = address | M4U_NS_TABLE;
        }
        Aperture->FirstLeaf = (UINT32)leaf;
        Aperture->RootAddress = (UINT32)Storage->RootAddress;
    }
    return TRUE;
}

BOOLEAN MtkDispM4uBuildInactiveTable(
    const MTK_DISP_M4U_STORAGE *Storage, const MTK_DISP_M4U_MAPPING *Mappings, SIZE_T MappingCount)
{
    return MtkDispM4uBuildInactive(Storage, Mappings, MappingCount, NULL, FALSE);
}

BOOLEAN MtkDispM4uBuildInactiveWithAperture(
    const MTK_DISP_M4U_STORAGE *Storage, const MTK_DISP_M4U_MAPPING *Mappings,
    SIZE_T MappingCount, MTK_DISP_M4U_APERTURE *Aperture)
{
    return Aperture && MtkDispM4uBuildInactive(Storage, Mappings, MappingCount, Aperture, FALSE);
}

BOOLEAN MtkDispM4uBuildPostArena(
    const MTK_DISP_M4U_STORAGE *Storage, const MTK_DISP_PRIMARY *Post, MTK_DISP_M4U_APERTURE *Aperture)
{
    MTK_DISP_M4U_MAPPING identity;
    return Aperture && MtkDispM4uDescribeIdentityRange(Post, &identity) &&
           MtkDispM4uBuildInactive(Storage, &identity, 1, Aperture, TRUE);
}

static BOOLEAN MtkDispM4uIoReady(const MTK_DISP_MMIO *Io)
{
    return Io && Io->Read && Io->Write && Io->StallOneMicrosecond &&
           !(Io->Read(Io->Context, M4U_INVALIDATE) & M4U_INV_BUSY_MASK) &&
           Io->Read(Io->Context, M4U_INV_DONE) != 0xffffffffu;
}

static UINT32 MtkDispM4uReadRoot(const MTK_DISP_MMIO *Io)
{
    /* SAN I read back bit 2 even though the root address field was clear. */
    return Io->Read(Io->Context, M4U_PT_BASE) & M4U_PT_ADDRESS_MASK;
}

static BOOLEAN MtkDispM4uClearDone(const MTK_DISP_MMIO *Io)
{
    Io->Write(Io->Context, M4U_INV_DONE, 0);
    return Io->Read(Io->Context, M4U_INV_DONE) == 0;
}

static BOOLEAN MtkDispM4uInvalidate(const MTK_DISP_MMIO *Io, UINT32 Start, UINT32 End, UINT32 Root)
{
    Io->Write(Io->Context, M4U_INV_SELECT, M4U_INV_BOTH_LEVELS);
    Io->Write(Io->Context, M4U_INV_START, Start);
    Io->Write(Io->Context, M4U_INV_END, End);
    Io->Write(Io->Context, M4U_INVALIDATE, M4U_INV_RANGE);
    for (UINT32 elapsed = 0; elapsed <= 1000; ++elapsed) {
        const UINT32 done = Io->Read(Io->Context, M4U_INV_DONE);
        if (done == 0xffffffffu)
            return FALSE;
        if (done && !(Io->Read(Io->Context, M4U_INVALIDATE) & M4U_INV_BUSY_MASK))
            return MtkDispM4uClearDone(Io) && MtkDispM4uReadRoot(Io) == Root;
        if (elapsed != 1000)
            Io->StallOneMicrosecond(Io->Context);
    }
    return FALSE;
}

static BOOLEAN MtkDispM4uWriteRoot(const MTK_DISP_MMIO *Io, UINT32 Address)
{
    if (!MtkDispM4uClearDone(Io))
        return FALSE;
    Io->Write(Io->Context, M4U_PT_BASE, Address);
    /* Upper IOVA bits [33:32] occupy the low bits in the range registers. */
    return MtkDispM4uReadRoot(Io) == Address && MtkDispM4uInvalidate(Io, 0, 0xfffff003u, Address);
}

MTK_DISP_M4U_RESULT MtkDispM4uPublishRoot(
    const MTK_DISP_MMIO *Io, MTK_DISP_M4U_ROOT_LEASE *Lease, UINT32 ExpectedRoot,
    const MTK_DISP_M4U_STORAGE *Candidate)
{
    if (!Lease || Lease->CandidateMayBeReferenced || (ExpectedRoot & (M4U_ROOT_BYTES - 1u)) ||
        !MtkDispM4uStorageValid(Candidate) || Candidate->RootAddress == ExpectedRoot ||
        !MtkDispM4uIoReady(Io) || MtkDispM4uReadRoot(Io) != ExpectedRoot)
        return MtkDispM4uRejected;

    Lease->OriginalRoot = ExpectedRoot;
    Lease->CandidateRoot = (UINT32)Candidate->RootAddress;
    Lease->CandidateMayBeReferenced = TRUE;
    Lease->CandidateConfirmed = FALSE;
    if (MtkDispM4uWriteRoot(Io, Lease->CandidateRoot)) {
        Lease->CandidateConfirmed = TRUE;
        return MtkDispM4uPublished;
    }
    return MtkDispM4uRestoreRoot(Io, Lease);
}

MTK_DISP_M4U_RESULT MtkDispM4uRestoreRoot(
    const MTK_DISP_MMIO *Io, MTK_DISP_M4U_ROOT_LEASE *Lease)
{
    if (!Lease || !Lease->CandidateMayBeReferenced)
        return MtkDispM4uRejected;
    Lease->CandidateConfirmed = FALSE;
    if (!MtkDispM4uIoReady(Io))
        return MtkDispM4uUncertain;

    const UINT32 selected = MtkDispM4uReadRoot(Io);
    if ((selected != Lease->OriginalRoot && selected != Lease->CandidateRoot) ||
        !MtkDispM4uWriteRoot(Io, Lease->OriginalRoot))
        return MtkDispM4uUncertain;

    Lease->CandidateMayBeReferenced = FALSE;
    Lease->CandidateRoot = 0;
    Lease->OriginalRoot = 0;
    return MtkDispM4uRestored;
}

static BOOLEAN MtkDispM4uCheckRange(
    const MTK_DISP_M4U_STORAGE *Storage, UINT64 Iova, UINT64 Bytes, BOOLEAN Identity)
{
    if (!MtkDispM4uStorageValid(Storage) || !Iova || !Bytes ||
        Iova >= M4U_DISPLAY_END || Bytes > M4U_DISPLAY_END - Iova)
        return FALSE;

    const UINT64 last = Iova + Bytes - 1u;
    const UINT64 leafBytes = (UINT64)Storage->LeafTables * M4U_LEAF_BYTES;
    for (UINT64 offset = Iova; offset <= last; ) {
        const UINT32 descriptor = Storage->Root[offset >> 20];
        if ((descriptor & (M4U_LEAF_BYTES - 1u)) != M4U_NS_TABLE)
            return FALSE;
        const UINT64 table = descriptor & ~(UINT32)(M4U_LEAF_BYTES - 1u);
        if (table < Storage->LeafAddress || table - Storage->LeafAddress >= leafBytes)
            return FALSE;
        const UINT32 *ptes = Storage->Leaves + (table - Storage->LeafAddress) / sizeof(UINT32);
        const UINT64 nextTable = ((offset >> 20) + 1u) << 20;
        const UINT64 end = last < nextTable ? last : nextTable - 1u;
        const UINT32 firstPage = (UINT32)(offset >> M4U_PAGE_SHIFT) & (MTK_DISP_M4U_LEAF_ENTRIES - 1u);
        const UINT32 lastPage = (UINT32)(end >> M4U_PAGE_SHIFT) & (MTK_DISP_M4U_LEAF_ENTRIES - 1u);
        const UINT64 tableFrame = (offset >> 20) * MTK_DISP_M4U_LEAF_ENTRIES;
        for (UINT32 page = firstPage; page <= lastPage; ++page)
            if (Identity ? ptes[page] != MtkDispM4uEncodePage(tableFrame + page) : (ptes[page] & 3u) != 2)
                return FALSE;
        offset = nextTable;
    }
    return TRUE;
}

BOOLEAN MtkDispM4uCoversRange(const MTK_DISP_M4U_STORAGE *Storage, UINT64 Iova, UINT64 Bytes)
{
    return MtkDispM4uCheckRange(Storage, Iova, Bytes, FALSE);
}

BOOLEAN MtkDispM4uIsIdentityRange(const MTK_DISP_M4U_STORAGE *Storage, UINT64 Iova, UINT64 Bytes)
{
    return MtkDispM4uCheckRange(Storage, Iova, Bytes, TRUE);
}

BOOLEAN MtkDispM4uRootIsActive(
    const MTK_DISP_MMIO *Io, const MTK_DISP_M4U_ROOT_LEASE *Lease,
    const MTK_DISP_M4U_STORAGE *Storage)
{
    return Lease && Lease->CandidateMayBeReferenced && Lease->CandidateConfirmed &&
           Storage && Storage->RootAddress == Lease->CandidateRoot &&
           MtkDispM4uIoReady(Io) && MtkDispM4uReadRoot(Io) == Lease->CandidateRoot;
}

MTK_DISP_M4U_RESULT MtkDispM4uUpdateAperture(
    const MTK_DISP_MMIO *Io, MTK_DISP_M4U_ROOT_LEASE *Lease,
    const MTK_DISP_M4U_STORAGE *Storage, const MTK_DISP_M4U_APERTURE *Aperture,
    UINT32 Iova, const UINT64 *PageFrames, SIZE_T PageCount, UINT64 UnmappedFrame)
{
    if (!MtkDispM4uStorageValid(Storage) || !MtkDispM4uApertureValid(Aperture) ||
        Aperture->RootAddress != Storage->RootAddress || Aperture->FirstLeaf >= Storage->LeafTables ||
        Aperture->Bytes / M4U_LEAF_COVER > Storage->LeafTables - Aperture->FirstLeaf ||
        (Iova & ((1u << M4U_PAGE_SHIFT) - 1u)) || Iova < Aperture->Base || !PageCount ||
        Iova - Aperture->Base >= Aperture->Bytes ||
        PageCount > ((Aperture->Bytes - (Iova - Aperture->Base)) >> M4U_PAGE_SHIFT) ||
        (UnmappedFrame && (PageFrames || !MtkDispM4uFrameValid(Storage, UnmappedFrame))) ||
        !MtkDispM4uRootIsActive(Io, Lease, Storage))
        return MtkDispM4uRejected;

    const SIZE_T first = (Iova - Aperture->Base) >> M4U_PAGE_SHIFT;
    const SIZE_T last = first + PageCount - 1u;
    for (SIZE_T slot = first / MTK_DISP_M4U_LEAF_ENTRIES; slot <= last / MTK_DISP_M4U_LEAF_ENTRIES; ++slot) {
        const UINT32 address = (UINT32)(Storage->LeafAddress + (Aperture->FirstLeaf + slot) * M4U_LEAF_BYTES);
        if (Storage->Root[(Aperture->Base >> 20) + slot] != (address | M4U_NS_TABLE))
            return MtkDispM4uRejected;
    }

    UINT32 *ptes = Storage->Leaves + Aperture->FirstLeaf * MTK_DISP_M4U_LEAF_ENTRIES + first;
    UINT8 *resident = Aperture->ResidentPages + first;
    for (SIZE_T page = 0; page < PageCount; ++page) {
        if (PageFrames) {
            if (resident[page] || !MtkDispM4uFrameValid(Storage, PageFrames[page]))
                return MtkDispM4uRejected;
        } else if (!resident[page] || (ptes[page] & 3u) != 2) {
            return MtkDispM4uRejected;
        }
    }

    if (!MtkDispM4uClearDone(Io))
        return MtkDispM4uRejected;
    const UINT32 placeholder = UnmappedFrame ? MtkDispM4uEncodePage(UnmappedFrame) : 0;
    for (SIZE_T page = 0; page < PageCount; ++page)
        ptes[page] = PageFrames ? MtkDispM4uEncodePage(PageFrames[page]) : placeholder;
#ifdef _KERNEL_MODE
    KeMemoryBarrier();
#endif
    const UINT32 end = Iova + ((UINT32)(PageCount - 1u) << M4U_PAGE_SHIFT);
    if (MtkDispM4uInvalidate(Io, Iova, end, Lease->CandidateRoot)) {
        for (SIZE_T page = 0; page < PageCount; ++page)
            resident[page] = PageFrames != NULL;
        return MtkDispM4uPublished;
    }

    Lease->CandidateConfirmed = FALSE;
    return MtkDispM4uUncertain;
}

BOOLEAN MtkDispM4uApertureAllowsScanout(const MTK_DISP_M4U_APERTURE *Aperture, UINT64 Iova, UINT64 Bytes)
{
    if (!Bytes || Iova >= M4U_DISPLAY_END || Bytes > M4U_DISPLAY_END - Iova)
        return FALSE;
    if (!Aperture || !Aperture->Bytes)
        return TRUE;
    if (!MtkDispM4uApertureValid(Aperture))
        return FALSE;

    const UINT64 end = Iova + Bytes;
    const UINT64 limit = (UINT64)Aperture->Base + Aperture->Bytes;
    if (end <= Aperture->Base || Iova >= limit)
        return TRUE;
    if (Iova < Aperture->Base || end > limit)
        return FALSE;

    const SIZE_T first = (SIZE_T)((Iova - Aperture->Base) >> M4U_PAGE_SHIFT);
    const SIZE_T last = (SIZE_T)((end - Aperture->Base - 1u) >> M4U_PAGE_SHIFT);
    for (SIZE_T page = first; page <= last; ++page)
        if (!Aperture->ResidentPages[page])
            return FALSE;
    return TRUE;
}

BOOLEAN MtkDispOvl0RoutesToM4uBank0(const MTK_DISP_MMIO *Larb0)
{
    return Larb0 && Larb0->Read &&
           (Larb0->Read(Larb0->Context, MTK_DISP_OVL0_NONSEC_CON) &
            (MTK_DISP_OVL0_MMU_ENABLE | MTK_DISP_OVL0_BANK_MASK)) == MTK_DISP_OVL0_MMU_ENABLE;
}

BOOLEAN MtkDispOvl0BypassesM4u(const MTK_DISP_MMIO *Larb0)
{
    return Larb0 && Larb0->Read &&
           !(Larb0->Read(Larb0->Context, MTK_DISP_OVL0_NONSEC_CON) & MTK_DISP_OVL0_MMU_ENABLE);
}

#ifdef _KERNEL_MODE
BOOLEAN MtkDispM4uBindMmio(MTK_DISP_MMIO *Io, void *Region, SIZE_T RegionBytes)
{
    return RegionBytes == 0x1000u && MtkDispBindMmio(Io, Region);
}

NTSTATUS MtkDispM4uAllocateArena(MTK_DISP_M4U_ARENA *Arena, PDMA_ADAPTER DmaAdapter, UINT32 LeafTables)
{
    if (!Arena || Arena->Buffer || Arena->Lease.CandidateMayBeReferenced || !DmaAdapter ||
        !LeafTables || LeafTables > M4U_DISPLAY_END / M4U_LEAF_COVER)
        return STATUS_INVALID_PARAMETER;

    PDMA_OPERATIONS dma = DmaAdapter->DmaOperations;
    if (!dma || dma->Size < FIELD_OFFSET(DMA_OPERATIONS, AllocateCommonBufferEx) +
                             sizeof(dma->AllocateCommonBufferEx) ||
        !dma->AllocateCommonBufferEx || !dma->FreeCommonBuffer)
        return STATUS_NOT_SUPPORTED;

    const ULONG bytes = (ULONG)(2u * M4U_ROOT_BYTES - 1u + LeafTables * M4U_LEAF_BYTES);
    PHYSICAL_ADDRESS maxAddress;
    maxAddress.QuadPart = M4U_DISPLAY_END - 1u;
    PHYSICAL_ADDRESS logical;
    UCHAR *buffer = dma->AllocateCommonBufferEx(DmaAdapter, &maxAddress, bytes, &logical, FALSE, 0);
    if (!buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (logical.QuadPart <= 0 || (UINT64)logical.QuadPart > M4U_DISPLAY_END - bytes) {
        dma->FreeCommonBuffer(DmaAdapter, bytes, logical, buffer, FALSE);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    const UINT64 root = ((UINT64)logical.QuadPart + M4U_ROOT_BYTES - 1u) & ~(UINT64)(M4U_ROOT_BYTES - 1u);
    UCHAR *rootVa = buffer + (SIZE_T)(root - (UINT64)logical.QuadPart);
    const MTK_DISP_M4U_STORAGE tables = {
        (UINT32 *)rootVa, (UINT32 *)(rootVa + M4U_ROOT_BYTES),
        root, root + M4U_ROOT_BYTES, LeafTables
    };
    if (!MtkDispM4uStorageValid(&tables)) {
        dma->FreeCommonBuffer(DmaAdapter, bytes, logical, buffer, FALSE);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Arena->DmaAdapter = DmaAdapter;
    Arena->Buffer = buffer;
    Arena->BufferAddress = logical;
    Arena->BufferBytes = bytes;
    Arena->Tables = tables;
    return STATUS_SUCCESS;
}

NTSTATUS MtkDispM4uReleaseArena(MTK_DISP_M4U_ARENA *Arena)
{
    if (!Arena)
        return STATUS_INVALID_PARAMETER;
    if (Arena->Lease.CandidateMayBeReferenced)
        return STATUS_DEVICE_BUSY;
    if (Arena->Buffer) {
        PDMA_ADAPTER adapter = Arena->DmaAdapter;
        adapter->DmaOperations->FreeCommonBuffer(adapter, Arena->BufferBytes, Arena->BufferAddress,
                                                  Arena->Buffer, FALSE);
    }
    if (Arena->OwnedResidentPages)
        ExFreePoolWithTag(Arena->OwnedResidentPages, M4U_RESIDENCY_TAG);
    RtlZeroMemory(Arena, sizeof(*Arena));
    return STATUS_SUCCESS;
}

NTSTATUS MtkDispM4uPreparePostArena(
    MTK_DISP_M4U_ARENA *Arena, PDMA_ADAPTER DmaAdapter,
    const MTK_DISP_PRIMARY *Post, UINT32 Base, UINT32 Bytes)
{
    if (!Arena || Arena->OwnedResidentPages)
        return STATUS_INVALID_PARAMETER;
    const UINT32 leaves = MtkDispM4uPostArenaLeafCount(Post, Base, Bytes);
    if (!leaves)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    NTSTATUS status = MtkDispM4uAllocateArena(Arena, DmaAdapter, leaves);
    if (!NT_SUCCESS(status))
        return status;

    const SIZE_T pages = Bytes >> M4U_PAGE_SHIFT;
    Arena->OwnedResidentPages = ExAllocatePool2(POOL_FLAG_NON_PAGED, pages, M4U_RESIDENCY_TAG);
    if (!Arena->OwnedResidentPages) {
        MtkDispM4uReleaseArena(Arena);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    MTK_DISP_M4U_APERTURE aperture = {Base, Bytes, 0, 0, Arena->OwnedResidentPages, pages};
    if (!MtkDispM4uBuildPostArena(&Arena->Tables, Post, &aperture)) {
        MtkDispM4uReleaseArena(Arena);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    KeMemoryBarrier();
    Arena->Aperture = aperture;
    return STATUS_SUCCESS;
}

MTK_DISP_M4U_RESULT MtkDispM4uPublishArena(
    const MTK_DISP_MMIO *Io, MTK_DISP_M4U_ARENA *Arena, UINT32 ExpectedRoot,
    const MTK_DISP_M4U_MAPPING *Mappings, SIZE_T MappingCount, MTK_DISP_M4U_APERTURE *Aperture)
{
    if (!Arena || !Arena->Buffer || Arena->Lease.CandidateMayBeReferenced ||
        Arena->Tables.RootAddress == ExpectedRoot ||
        !MtkDispM4uIoReady(Io) || MtkDispM4uReadRoot(Io) != ExpectedRoot ||
        !MtkDispM4uBuildInactive(&Arena->Tables, Mappings, MappingCount, Aperture, FALSE))
        return MtkDispM4uRejected;

    KeMemoryBarrier();
    const MTK_DISP_M4U_RESULT result = MtkDispM4uPublishRoot(Io, &Arena->Lease, ExpectedRoot, &Arena->Tables);
    if (result == MtkDispM4uPublished) {
        if (Aperture)
            Arena->Aperture = *Aperture;
        else
            RtlZeroMemory(&Arena->Aperture, sizeof(Arena->Aperture));
    }
    return result;
}

_Static_assert(sizeof(PFN_NUMBER) == sizeof(UINT64), "M4U expects 64-bit Windows PFNs");
_Static_assert(PAGE_SIZE == (1u << M4U_PAGE_SHIFT), "M4U expects 4 KiB Windows pages");

BOOLEAN MtkDispM4uDescribeMdl(
    PMDL Mdl, SIZE_T FirstPage, SIZE_T PageCount, UINT32 Iova, MTK_DISP_M4U_MAPPING *Mapping)
{
    if (!Mdl || !Mapping || Mdl->Next || MmGetMdlByteOffset(Mdl) ||
        !(Mdl->MdlFlags & (MDL_PAGES_LOCKED | MDL_SOURCE_IS_NONPAGED_POOL)) || !PageCount)
        return FALSE;

    const SIZE_T pages = MmGetMdlByteCount(Mdl) >> M4U_PAGE_SHIFT;
    if (FirstPage >= pages || PageCount > pages - FirstPage)
        return FALSE;
    Mapping->Iova = Iova;
    Mapping->PageFrames = MmGetMdlPfnArray(Mdl) + FirstPage;
    Mapping->PageCount = PageCount;
    return TRUE;
}

MTK_DISP_M4U_RESULT MtkDispM4uApplyVidMmAperture(
    const MTK_DISP_MMIO *Io, MTK_DISP_M4U_ARENA *Arena, UINT32 SegmentId,
    const DXGKARG_BUILDPAGINGBUFFER *Args, const MTK_DISP_VIDEO_PRESENT *Present)
{
    if (!Arena || !Arena->Buffer || !SegmentId || !Args)
        return MtkDispM4uRejected;

    const BOOLEAN map = Args->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT;
    if (!map && Args->Operation != DXGK_OPERATION_UNMAP_APERTURE_SEGMENT)
        return MtkDispM4uRejected;

    const UINT segment = map ? Args->MapApertureSegment.SegmentId : Args->UnmapApertureSegment.SegmentId;
    const SIZE_T offset = map ? Args->MapApertureSegment.OffsetInPages : Args->UnmapApertureSegment.OffsetInPages;
    const SIZE_T pages = map ? Args->MapApertureSegment.NumberOfPages : Args->UnmapApertureSegment.NumberOfPages;
    const MTK_DISP_M4U_APERTURE *aperture = &Arena->Aperture;
    if (segment != SegmentId || !MtkDispM4uApertureValid(aperture) || offset >= aperture->ResidentPageCount ||
        !pages || pages > aperture->ResidentPageCount - offset)
        return MtkDispM4uRejected;

    const UINT32 iova = aperture->Base + ((UINT32)offset << M4U_PAGE_SHIFT);
    if (!MtkDispCanPageVideoRange(Present, iova, (UINT64)pages << M4U_PAGE_SHIFT))
        return MtkDispM4uBusy;
    const UINT64 *frames = NULL;
    UINT64 placeholder = 0;
    if (map) {
        MTK_DISP_M4U_MAPPING mapping;
        if (Args->MapApertureSegment.Flags.Value ||
            !MtkDispM4uDescribeMdl(Args->MapApertureSegment.pMdl, Args->MapApertureSegment.MdlOffset,
                                  pages, iova, &mapping))
            return MtkDispM4uRejected;
        frames = mapping.PageFrames;
    } else {
        const LONGLONG physical = Args->UnmapApertureSegment.DummyPage.QuadPart;
        if (physical <= 0 || (physical & ((1u << M4U_PAGE_SHIFT) - 1u)))
            return MtkDispM4uRejected;
        placeholder = (UINT64)physical >> M4U_PAGE_SHIFT;
    }

    return MtkDispM4uUpdateAperture(Io, &Arena->Lease, &Arena->Tables, aperture, iova, frames, pages, placeholder);
}
#endif
