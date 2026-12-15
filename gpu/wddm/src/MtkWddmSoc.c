/*
 * MtkWddmSoc.c  -  Per-SoC WDDM configuration table for MT6789.
 *
 * Values from:
 *   - GPU_ID 0x90930010 (Mali-G57 MC2, Valhall v9, tNAx r0p1)
 *   - Vendor kernel: gpufreq/v2/gpufreq_mt6789.c
 *   - KMD: MaliSoc.c (MMIO regions, IRQs)
 *   - DTS: arch/arm64/boot/dts/mediatek/mt6789.dts
 *
 * SPDX-License-Identifier: MIT
 */
#include <ntddk.h>
#include "mtk_wddm.h"
#include "mtk_wddm_soc.h"

#ifndef BIT
#define BIT(n) (1u << (n))
#endif

/* ------------------------------------------------------------------ */
/* MT6789 (Helio G99) — Mali-G57 MC2 (Valhall v9)                      */
/* ------------------------------------------------------------------ */
static const MTK_WDDM_SOC_DESC g_Mt6789 = {
    .Name   = "MT6789",
    /* Native MT6789 ACPI resource inventory against the stock GPU node. */
    .GpuRegisterBase   = 0x13000000ull,
    .GpuRegisterLength = 0x4000,
    .GpuInterruptCount = 5,
    .SocId  = 0x6789,  /* MALI_SOC_MT6789 */

    /* Native JS_FEATURES: slot 0 handles fragments. Slot 1 handles the
     * vertex, tiler and compute jobs used by the v9 implementation. */
    .Engines = {
        [MTK_WDDM_ENGINE_3D] = {
            .EngineId = MTK_WDDM_ENGINE_3D,
            .NodeOrdinal = MTK_WDDM_NODE_3D,
            .JobSlot = 0,
            .Capabilities = DXGK_ENGINE_CAPS_RENDER,
            .MaxQueues = 1,
            .Name = "Fragment",
        },
        [MTK_WDDM_ENGINE_COMPUTE] = {
            .EngineId = MTK_WDDM_ENGINE_COMPUTE,
            .NodeOrdinal = MTK_WDDM_NODE_COMPUTE,
            .JobSlot = 1,
            .Capabilities = DXGK_ENGINE_CAPS_RENDER | DXGK_ENGINE_CAPS_COMPUTE,
            .MaxQueues = 1,
            .Name = "Vertex and compute",
        },
    },
    .EngineCount = MTK_WDDM_NODE_COUNT,

    /* ================================================================
     * Memory Segments
     * ================================================================ */
    .Segments = {
        [MTK_WDDM_SEGMENT_VRAM] = {
            .SegmentId   = MTK_WDDM_SEGMENT_VRAM,
            .BaseAddress = 0,                    /* Filled at runtime from KMD */
            .Size        = 0,                    /* Filled at runtime from KMD */
            .Properties  = DXGK_SEGMENTFLAGS_APERTURE |
                           DXGK_SEGMENTFLAGS_VISIBLE_TO_DRIVER_ONLY,
            .BankCount   = 1,
            .BankAffinity = 1,
            .Name        = "VRAM",
        },
        [MTK_WDDM_SEGMENT_SYSMEM] = {
            .SegmentId   = MTK_WDDM_SEGMENT_SYSMEM,
            .BaseAddress = 0,
            .Size        = 0,                    /* Unlimited */
            .Properties  = DXGK_SEGMENTFLAGS_SYSTEM_MEMORY |
                           DXGK_SEGMENTFLAGS_APERTURE,
            .BankCount   = 0,
            .BankAffinity = 0,
            .Name        = "SYSTEM_MEMORY",
        },
    },
    .SegmentCount = 2,

    /* ================================================================
     * AArch64 4 KiB mode: L0 through L3, 48-bit input, 40-bit output.
     * ================================================================ */
    .PageTable = {
        .Levels                 = 4,
        .EntrySize              = 8,
        .PageSize               = 0x1000,
        .VaBits                 = 48,
        .PaBits                 = 40,
        .Flags                  = MTK_WDDM_PT_FLAG_NONE,
        .PtsPerProcess          = 1,   /* One page table hierarchy per process (ASID) */
        .MaxPageTableLevels     = 4,
    },

    /* ================================================================
     * GPU VA Space Layout
     * ================================================================ */
    .VaSpace = {
        .UserVaStart   = 0x0000000100000000ULL,   /* 4 GB */
        .UserVaEnd     = 0x0000FFFFFFFFFFFFULL,   /* 48-bit */
        .KernelVaStart = 0xFFFF000000000000ULL,
        .KernelVaEnd   = 0xFFFFFFFFFFFFFFFFULL,
        .SharedVaStart = 0x0000000080000000ULL,   /* 2 GB */
        .SharedVaEnd   = 0x00000000FFFFFFFFULL,
    },

    /* ================================================================
     * Capabilities (Mali-G57 MC2)
     * ================================================================ */
    .Caps = {
        .GpuModel                  = 0x90930010,  /* GPU_ID */
        .CoreCount                 = 2,
        .ThreadCountPerCore        = 8,
        .MaxFrequencyMHz           = 1000,
        .L2CacheSizeKb             = 256,
        .L2SliceCount              = 2,
        .MemoryBusWidthBits        = 64,
        .SupportsAfbc              = 1,
        .SupportsAstc              = 1,
        .SupportsTimelineSemaphores = 1,
        .SupportsSparseResources   = 1,
        .SupportsProtectedMemory   = 0,
        .SupportsMultiAs           = 1,
        .MaxContexts               = 256,
        .MaxAllocationsPerSubmit   = 64,
    },

    /* ================================================================
     * KMD Integration (filled at runtime from KMD IOCTL)
     * ================================================================ */
    .KmdAsidCount       = 256,
    .KmdMaxJobSlots     = 3,
    .KmdVramBase        = 0,  /* Filled by KMD query */
    .KmdVramSize        = 0,  /* Filled by KMD query */
};

/* ------------------------------------------------------------------ */
/* Lookup table                                                         */
/* ------------------------------------------------------------------ */
static const MTK_WDDM_SOC_DESC *const g_Socs[] = {
    &g_Mt6789,
};

const MTK_WDDM_SOC_DESC *MtkWddmGetSocDescByName(_In_ PCSTR Name)
{
    if (!Name) {
        return NULL;
    }
    for (UINT32 i = 0; i < (UINT32)(sizeof(g_Socs) / sizeof(g_Socs[0])); ++i) {
        const MTK_WDDM_SOC_DESC *d = g_Socs[i];
        PCSTR a = d->Name;
        PCSTR b = Name;
        while (*a && *a == *b) { ++a; ++b; }
        if (*a == 0 && *b == 0) {
            return d;
        }
    }
    return NULL;
}
