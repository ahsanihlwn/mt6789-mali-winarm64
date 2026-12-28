/* SPDX-License-Identifier: MIT */
/*
 * mali_valhall_jm.h - ARM Mali-G57 MC2 (Valhall v9, JM) job descriptor encoder.
 *
 * Hardware rules verified on physical MT6789 Mali-G57 MC2 r0p0 (gpu_id 0x90930010):
 *   - Every job descriptor in a chain MUST be 128-byte aligned (MALI_VALHALL_JC_STRIDE).
 *     64/96/192-byte strides trigger JS_STATUS 0x58 (DATA_INVALID_FAULT).
 *   - 32-byte common job header:
 *       word 0     : exception_status (0 before submit; GPU writes 1 = DONE)
 *       word 1     : first_incomplete_task
 *       word 2..3  : fault_pointer
 *       word 4     : [0]=descriptor_size_64b | [7:1]=job_type | [8]=barrier | [31:16]=job_index
 *       word 5     : [15:0]=dependency_1 | [31:16]=dependency_2
 *       word 6..7  : next_job GPU VA (0 terminates the chain)
 *   - Compute job payload matches wddm/src/PresentCopyJob.c (Valhall v9 word layout):
 *       word 8     : workgroup size packed (x-1, y-1, z-1)
 *       word 9     : workgroup split / thread group config
 *       word 10..12: num_workgroups (x, y, z)
 *       word 17    : job task split / flags
 *       word 26..27: shader program descriptor GPU VA
 *       word 28..29: thread storage / workgroup descriptor GPU VA
 *       word 30..31: FAU / uniform buffer GPU VA
 */
#ifndef MALI_EXP_VALHALL_JM_H
#define MALI_EXP_VALHALL_JM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MALI_VALHALL_JC_STRIDE           128u
#define MALI_VALHALL_JC_HEADER_BYTES     32u
#define MALI_VALHALL_TILER_JOB_BYTES     256u
#define MALI_VALHALL_MALLOC_VERTEX_BYTES 384u
#define MALI_VALHALL_JOB_STATUS_DONE     1u

/* Exact Job Type enum from Mesa panfrost/genxml/v9.xml:37 */
typedef enum MaliValhallJobType {
    MALI_VALHALL_JOB_NULL           = 1u,
    MALI_VALHALL_JOB_WRITE_VALUE    = 2u,
    MALI_VALHALL_JOB_CACHE_FLUSH    = 3u,
    MALI_VALHALL_JOB_COMPUTE        = 4u,
    MALI_VALHALL_JOB_TILER          = 7u,
    MALI_VALHALL_JOB_FRAGMENT       = 9u,
    MALI_VALHALL_JOB_INDEXED_VERTEX = 10u,
    MALI_VALHALL_JOB_MALLOC_VERTEX  = 11u, /* Mandatory Valhall v9 IDVS draw job */
    MALI_VALHALL_JOB_FULLSCREEN     = 12u
} MaliValhallJobType;

#define MALI_VALHALL_WV_ZERO          3u

typedef struct MaliValhallComputeDesc {
    uint32_t wg_size_x;
    uint32_t wg_size_y;
    uint32_t wg_size_z;
    uint32_t num_groups_x;
    uint32_t num_groups_y;
    uint32_t num_groups_z;
    uint64_t shader_desc_va;
    uint64_t thread_storage_va;
    uint64_t fau_va;
    uint8_t  fau_count; /* 0 -> auto (7 if fau_va != 0, else 0) */
    uint16_t dep1;
    uint16_t dep2;
    bool     barrier;
} MaliValhallComputeDesc;

typedef struct MaliValhallFragmentDesc {
    uint16_t min_tile_x;
    uint16_t min_tile_y;
    uint16_t max_tile_x;
    uint16_t max_tile_y;
    uint64_t framebuffer_desc_va;
    uint16_t dep1;
    uint16_t dep2;
    bool     barrier;
} MaliValhallFragmentDesc;

typedef struct MaliValhallTilerDesc {
    uint32_t vertex_count;
    uint32_t instance_count;
    uint32_t primitive_mode;
    uint64_t shader_desc_va;
    uint64_t tiler_ctx_va;
    uint64_t position_va;
    uint64_t varying_va;
    uint64_t fau_va;
    uint16_t dep1;
    uint16_t dep2;
    bool     barrier;
} MaliValhallTilerDesc;

typedef struct MaliValhallMallocVertexDesc {
    uint8_t  draw_mode;             /* v9.xml Draw Mode (8=Triangles, etc.) */
    uint8_t  index_type;            /* 0=None, 1=U8, 2=U16, 3=U32 */
    int32_t  base_vertex_offset;
    uint32_t instance_offset;
    uint32_t index_count;
    uint32_t instance_count;
    uint16_t vertex_packet_stride;  /* Hardware minimum: 16 when no varyings */
    uint16_t vertex_attrib_stride;  /* 0 when no varyings */
    uint64_t tiler_ctx_va;
    uint16_t scissor_min_x;
    uint16_t scissor_min_y;
    uint16_t scissor_max_x;         /* inclusive */
    uint16_t scissor_max_y;         /* inclusive */
    float    primitive_size;        /* default 1.0f */
    uint64_t indices_va;
    bool     low_depth_cull;
    bool     high_depth_cull;
    bool     secondary_shader;
    const void *draw_dcd_128b;      /* 128B Draw descriptor copied to +0x80 */
    const void *position_env_64b;   /* 64B VS Position Shader Environment at +0x100 */
    const void *varying_env_64b;    /* Optional 64B VS Varying Shader Environment at +0x140 */
    uint16_t dep1;
    uint16_t dep2;
    bool     barrier;
} MaliValhallMallocVertexDesc;

typedef struct MaliValhallChain {
    uint8_t *cpu_base;
    uint64_t gpu_va;
    uint32_t capacity_bytes;
    uint32_t used_bytes;
    uint32_t last_job_offset;
    uint32_t count;
    uint16_t next_index;
} MaliValhallChain;

/* Initialize a 128-byte aligned Valhall JM chain builder. */
bool     MaliValhallChainInit(MaliValhallChain *chain, void *cpu_base,
                              uint64_t gpu_va, uint32_t capacity_bytes);
void     MaliValhallChainReset(MaliValhallChain *chain);
uint64_t MaliValhallChainHeadVa(const MaliValhallChain *chain);
uint32_t MaliValhallChainCount(const MaliValhallChain *chain);

/* Job emitters (return 1-based job_index, or 0 on overflow/invalid args). */
uint16_t MaliValhallEmitNull(MaliValhallChain *chain, uint16_t dep1, bool barrier);
uint16_t MaliValhallEmitCacheFlush(MaliValhallChain *chain, uint16_t dep1, bool barrier);
uint16_t MaliValhallEmitWriteValueZero(MaliValhallChain *chain, uint64_t dst_gpu_va,
                                       uint16_t dep1, bool barrier);
uint16_t MaliValhallEmitCompute(MaliValhallChain *chain, const MaliValhallComputeDesc *desc);
uint16_t MaliValhallEmitTiler(MaliValhallChain *chain, const MaliValhallTilerDesc *desc);
uint16_t MaliValhallEmitMallocVertex(MaliValhallChain *chain, const MaliValhallMallocVertexDesc *desc);
uint16_t MaliValhallEmitFragment(MaliValhallChain *chain, const MaliValhallFragmentDesc *desc);

/* Validation helper used by mock backend and host tests to audit hardware contracts. */
bool     MaliValhallValidateChain(const void *cpu_base, uint64_t gpu_va,
                                  uint32_t capacity_bytes, uint32_t *out_job_count);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_VALHALL_JM_H */
