/* SPDX-License-Identifier: MIT */
#ifndef MALI_WDDM_FEATURES_H
#define MALI_WDDM_FEATURES_H

#include <stdint.h>

#define MALI_WDDM_FEATURES_MAGIC 0x4657534du
#define MALI_WDDM_FEATURES_VERSION 1u

/* Immutable GPU_CONTROL feature registers used by PanVK's JM backend.
 * Do not include live fault, IRQ, command or timestamp registers here. */
static const uint32_t MaliWddmFeatureOffsets[] = {
    0x000, 0x004, 0x008, 0x00c, 0x010, 0x014,
    0x0a0, 0x0a4, 0x0a8, 0x0ac, 0x0b0, 0x0b4, 0x0b8, 0x0bc,
    0x100, 0x104, 0x120, 0x124, 0x300, 0x310
};

#define MALI_WDDM_FEATURE_COUNT (sizeof(MaliWddmFeatureOffsets) / sizeof(MaliWddmFeatureOffsets[0]))

typedef struct _MALI_WDDM_GPU_FEATURES {
    uint32_t Magic;
    uint32_t Version;
    uint32_t Values[MALI_WDDM_FEATURE_COUNT];
} MALI_WDDM_GPU_FEATURES;

/* Atomic tiler+fragment single-submit render pair contract (KMD <-> UMD). */
#define MALI_WDDM_RENDER_PAIR_CAP_MAGIC 0x43504c4du /* 'MLPC' */
#define MALI_WDDM_RENDER_PAIR_CAP_VERSION 1u
#define MALI_WDDM_RENDER_PAIR_CAP_ISR_CHAIN 0x00000001u
#define MALI_WDDM_RENDER_PAIR_CAP_BATCH     0x00000002u

typedef struct _MALI_WDDM_RENDER_PAIR_CAP {
    uint32_t Magic;
    uint32_t Version;
    uint32_t Flags;
    uint32_t Reserved;
} MALI_WDDM_RENDER_PAIR_CAP;

#define MALI_WDDM_RENDER_PAIR_CMD_MAGIC 0x52504c4du /* 'MLPR' */
#define MALI_WDDM_RENDER_PAIR_CMD_VERSION 1u

typedef struct _MALI_WDDM_RENDER_PAIR_CMD {
    uint32_t Magic;
    uint32_t Version;
    uint64_t FragmentAddress;
} MALI_WDDM_RENDER_PAIR_CMD;

/* Multi-pair ISR-chained command batch (up to 16 render passes per WDDM submit). */
#define MALI_WDDM_RENDER_PAIR_BATCH_MAGIC   0x42504c4du /* 'MLPB' */
#define MALI_WDDM_RENDER_PAIR_BATCH_VERSION 1u
#define MALI_WDDM_RENDER_PAIR_BATCH_MAX     16u

typedef struct _MALI_WDDM_RENDER_PAIR_ENTRY {
    uint64_t TilerAddress;    /* 0 = fragment-only pass on JS0 */
    uint64_t FragmentAddress; /* 0 = vertex/tiler-only pass on JS1 */
} MALI_WDDM_RENDER_PAIR_ENTRY;

typedef struct _MALI_WDDM_RENDER_PAIR_BATCH_CMD {
    uint32_t Magic;
    uint32_t Version;
    uint32_t Count;
    uint32_t Reserved;
    MALI_WDDM_RENDER_PAIR_ENTRY Pairs[MALI_WDDM_RENDER_PAIR_BATCH_MAX];
} MALI_WDDM_RENDER_PAIR_BATCH_CMD;

#endif
