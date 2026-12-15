/*
 * mtk_wddm_soc.h  -  Per-SoC WDDM configuration for MediaTek Mali GPUs.
 *
 * Same pattern as mtk_gpu_soc.h: driver logic is identical, only this table changes.
 * Values derived from MT6789 Mali-G57 MC2 (Valhall v9, GPU_ID 0x90930010, tNAx r0p1).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MTK_WDDM_SOC_H
#define MTK_WDDM_SOC_H

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#endif

#pragma pack(push, 8)

/* ========================================================================
 * Engine Definitions (matches Mali-G57 MC2 job slots)
 * ======================================================================== */
typedef struct _MTK_WDDM_ENGINE_DESC {
    UINT32 EngineId;              /* MTK_WDDM_ENGINE_* */
    UINT32 NodeOrdinal;           /* MTK_WDDM_NODE_* */
    UINT32 JobSlot;               /* Hardware job slot (0, 1, 2) */
    UINT32 Capabilities;          /* DXGK_ENGINE_CAPS_* */
    UINT32 MaxQueues;             /* Max queues per engine */
    PCSTR  Name;                  /* "3D_0", "3D_1", "Compute" */
} MTK_WDDM_ENGINE_DESC;

/* ========================================================================
 * Memory Segment Definitions
 * ======================================================================== */
typedef struct _MTK_WDDM_SEGMENT_DESC {
    UINT32 SegmentId;             /* MTK_WDDM_SEGMENT_* */
    UINT64 BaseAddress;           /* Physical base (0 for sysmem) */
    UINT64 Size;                  /* 0 = unlimited (sysmem) */
    UINT32 Properties;            /* DXGK_SEGMENTFLAGS_* */
    UINT32 BankCount;             /* Number of banks (for VRAM) */
    UINT32 BankAffinity;          /* Affinity mask */
    PCSTR  Name;                  /* "VRAM", "SYSTEM_MEMORY" */
} MTK_WDDM_SEGMENT_DESC;

/* ========================================================================
 * Page Table Configuration
 * ======================================================================== */
typedef struct _MTK_WDDM_PAGE_TABLE_DESC {
    UINT32 Levels;                /* Four levels for the MT6789 AArch64 4 KiB mode */
    UINT32 EntrySize;             /* 8 bytes (64-bit PTE) */
    UINT32 PageSize;              /* 4KB */
    UINT32 VaBits;                /* 48 */
    UINT32 PaBits;                /* 40 (MT6789) */
    UINT32 Flags;                 /* MTK_WDDM_PT_FLAG_* */
    UINT32 PtsPerProcess;         /* Page tables per process (ASID) */
    UINT32 MaxPageTableLevels;
} MTK_WDDM_PAGE_TABLE_DESC;

#define MTK_WDDM_PT_FLAG_NONE           0x00000000
#define MTK_WDDM_PT_FLAG_COHERENT_WALK  0x00000001  /* Hardware page table walk is coherent */
#define MTK_WDDM_PT_FLAG_HUGE_PAGES     0x00000002  /* 2MB/1GB huge pages supported */

/* ========================================================================
 * GPU Virtual Address Space Layout
 * ======================================================================== */
typedef struct _MTK_WDDM_VA_SPACE_DESC {
    UINT64 UserVaStart;           /* 0x0000000100000000 (4 GB) */
    UINT64 UserVaEnd;             /* 0x0000FFFFFFFFFFFF (48-bit) */
    UINT64 KernelVaStart;         /* 0xFFFF000000000000 */
    UINT64 KernelVaEnd;           /* 0xFFFFFFFFFFFFFFFF */
    UINT64 SharedVaStart;         /* 0x0000000080000000 (2 GB) */
    UINT64 SharedVaEnd;           /* 0x00000000FFFFFFFF */
} MTK_WDDM_VA_SPACE_DESC;

/* ========================================================================
 * SoC Capabilities
 * ======================================================================== */
typedef struct _MTK_WDDM_SOC_CAPS {
    UINT32 GpuModel;              /* MALI_MODEL_* */
    UINT32 CoreCount;             /* 2 (MC2) */
    UINT32 ThreadCountPerCore;    /* 8 */
    UINT32 MaxFrequencyMHz;       /* 1000 (from gpufreq) */
    UINT32 L2CacheSizeKb;         /* 256 KB */
    UINT32 L2SliceCount;          /* 2 */
    UINT32 MemoryBusWidthBits;    /* 64 */
    UINT32 SupportsAfbc;          /* 1 */
    UINT32 SupportsAstc;          /* 1 */
    UINT32 SupportsTimelineSemaphores; /* 1 */
    UINT32 SupportsSparseResources;    /* 1 */
    UINT32 SupportsProtectedMemory;    /* 0 (TODO) */
    UINT32 SupportsMultiAs;           /* 1 */
    UINT32 MaxContexts;               /* 256 */
    UINT32 MaxAllocationsPerSubmit;   /* 64 */
} MTK_WDDM_SOC_CAPS;

/* ========================================================================
 * Complete SoC Descriptor
 * ======================================================================== */
typedef struct _MTK_WDDM_SOC_DESC {
    PCSTR  Name;                  /* "MT6789" */
    UINT32 SocId;                 /* MALI_SOC_MT6789 */
    UINT64 GpuRegisterBase;
    UINT32 GpuRegisterLength;
    UINT32 GpuInterruptCount;

    /* Engines */
    MTK_WDDM_ENGINE_DESC Engines[MTK_WDDM_MAX_ENGINES];
    UINT32 EngineCount;

    /* Memory Segments */
    MTK_WDDM_SEGMENT_DESC Segments[MTK_WDDM_SEGMENT_COUNT];
    UINT32 SegmentCount;

    /* Page Table */
    MTK_WDDM_PAGE_TABLE_DESC PageTable;

    /* VA Space */
    MTK_WDDM_VA_SPACE_DESC VaSpace;

    /* Capabilities */
    MTK_WDDM_SOC_CAPS Caps;

    /* KMD Integration */
    UINT32 KmdAsidCount;          /* Number of ASIDs KMD supports */
    UINT32 KmdMaxJobSlots;        /* 3 (matches engines) */
    UINT32 KmdVramBase;           /* Physical VRAM base (from KMD) */
    UINT32 KmdVramSize;           /* VRAM size (from KMD) */
} MTK_WDDM_SOC_DESC;

/* Lookup by name (returns NULL if unknown) */
const MTK_WDDM_SOC_DESC *MtkWddmGetSocDescByName(_In_ PCSTR Name);

#pragma pack(pop)

#endif /* MTK_WDDM_SOC_H */
