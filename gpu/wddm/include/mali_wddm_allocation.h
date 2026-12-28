/* SPDX-License-Identifier: MIT */
#ifndef MALI_WDDM_ALLOCATION_H
#define MALI_WDDM_ALLOCATION_H

#include <stdbool.h>
#include <stdint.h>

#define MALI_WDDM_APERTURE_SEGMENT 1u
#define MALI_WDDM_SCANOUT_SEGMENT 2u
#define MTK_ALLOC_FLAG_CACHED      0x00000001u
#define MTK_ALLOC_FLAG_EXECUTABLE  0x00000008u
#define MTK_ALLOC_FLAG_CPU_VISIBLE 0x00000040u

typedef struct _MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA {
    uint32_t Size;
    uint32_t SegmentId;
    uint32_t Flags;
    uint32_t Alignment;
    uint64_t AllocationSize;
} MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA;

/* Returned through QueryAdapterInfo only while the KMD owns the panel. */
#define MALI_WDDM_SCANOUT_INFO_MAGIC 0x4e53334du
typedef struct _MALI_WDDM_UMD_PRIVATE_INFO {
    uint32_t Version;
    uint32_t Size;
    uint32_t ScanoutMagic;
    uint32_t Width;
    uint32_t Height;
    uint32_t Pitch;
    uint32_t RefreshNumerator;
    uint32_t RefreshDenominator;
} MALI_WDDM_UMD_PRIVATE_INFO;

typedef struct _MALI_WDDM_PRIMARY_ALLOCATION {
    MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA Base;
    uint32_t Width;
    uint32_t Height;
    uint32_t Pitch;
    uint32_t Format;
    uint32_t RefreshNumerator;
    uint32_t RefreshDenominator;
} MALI_WDDM_PRIMARY_ALLOCATION;

/* A single linear BGRA8 UNORM subresource in a VidMm resource. */
#define MALI_WDDM_BGRA_PITCH_ALIGNMENT 64u
#define MALI_WDDM_BGRA_MAX_DIMENSION 16384u

typedef struct _MALI_WDDM_BGRA_ALLOCATION {
    MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA Base;
    uint32_t Width;
    uint32_t Height;
    uint32_t RowPitch;
    uint32_t Reserved;
} MALI_WDDM_BGRA_ALLOCATION;

static inline uint32_t MaliWddmBgraRowPitch(uint32_t width)
{
    return (width * 4u + MALI_WDDM_BGRA_PITCH_ALIGNMENT - 1u) &
           ~(MALI_WDDM_BGRA_PITCH_ALIGNMENT - 1u);
}

static inline bool MaliWddmDescribeBgra(uint32_t width, uint32_t height,
                                      MALI_WDDM_BGRA_ALLOCATION *desc)
{
    if (!width || !height || width > MALI_WDDM_BGRA_MAX_DIMENSION ||
        height > MALI_WDDM_BGRA_MAX_DIMENSION)
        return false;

    const uint32_t pitch = MaliWddmBgraRowPitch(width);
    const uint32_t page = 4096u;
    const uint64_t size = ((uint64_t)pitch * height + page - 1u) & ~(uint64_t)(page - 1u);
    desc->Base.Size = sizeof(*desc);
    desc->Base.SegmentId = MALI_WDDM_APERTURE_SEGMENT;
    desc->Base.Flags = MTK_ALLOC_FLAG_CPU_VISIBLE;
    desc->Base.Alignment = page;
    desc->Base.AllocationSize = size;
    desc->Width = width;
    desc->Height = height;
    desc->RowPitch = pitch;
    desc->Reserved = 0;
    return true;
}

#endif
