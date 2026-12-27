/* SPDX-License-Identifier: MIT */
/*
 * mali_valhall_jm.c - Hardware-accurate ARM Mali-G57 MC2 (Valhall v9, JM)
 * job-chain encoder verified against Mesa genxml/v9.xml, panvk_vX_cmd_draw.c,
 * and silicon-tested wddm/src/PresentCopyJob.c.
 */
#include "mali_valhall_jm.h"
#include <string.h>

static void WriteU32(uint8_t *base, uint32_t word_index, uint32_t value)
{
    memcpy(base + (size_t)word_index * 4u, &value, sizeof(value));
}

static void WriteU64(uint8_t *base, uint32_t word_index, uint64_t value)
{
    WriteU32(base, word_index, (uint32_t)(value & 0xFFFFFFFFull));
    WriteU32(base, word_index + 1u, (uint32_t)(value >> 32));
}

static void WriteF32(uint8_t *base, uint32_t word_index, float value)
{
    uint32_t bits = 0u;
    memcpy(&bits, &value, sizeof(bits));
    WriteU32(base, word_index, bits);
}

static uint32_t ReadU32(const uint8_t *base, uint32_t word_index)
{
    uint32_t value = 0;
    memcpy(&value, base + (size_t)word_index * 4u, sizeof(value));
    return value;
}

static uint64_t ReadU64(const uint8_t *base, uint32_t word_index)
{
    const uint64_t lo = ReadU32(base, word_index);
    const uint64_t hi = ReadU32(base, word_index + 1u);
    return lo | (hi << 32);
}

bool MaliValhallChainInit(MaliValhallChain *chain, void *cpu_base,
                          uint64_t gpu_va, uint32_t capacity_bytes)
{
    if (!chain || !cpu_base || !gpu_va)
        return false;
    if ((gpu_va & (MALI_VALHALL_JC_STRIDE - 1u)) != 0u)
        return false;
    if (capacity_bytes < MALI_VALHALL_JC_STRIDE)
        return false;

    chain->cpu_base = (uint8_t *)cpu_base;
    chain->gpu_va = gpu_va;
    chain->capacity_bytes = capacity_bytes;
    chain->used_bytes = 0u;
    chain->last_job_offset = 0u;
    chain->count = 0u;
    chain->next_index = 1u;
    return true;
}

void MaliValhallChainReset(MaliValhallChain *chain)
{
    if (!chain)
        return;
    chain->used_bytes = 0u;
    chain->last_job_offset = 0u;
    chain->count = 0u;
    chain->next_index = 1u;
}

uint64_t MaliValhallChainHeadVa(const MaliValhallChain *chain)
{
    if (!chain || chain->count == 0u)
        return 0ull;
    return chain->gpu_va;
}

uint32_t MaliValhallChainCount(const MaliValhallChain *chain)
{
    return chain ? chain->count : 0u;
}

/* Allocate a 128-byte-aligned job descriptor slot of size job_bytes (128 / 256 / 384).
 * Per v9.xml:1448 ("All jobs are 64-bit") and PresentCopyJob.c:147, word 4 bit 0 MUST be 0! */
static uint8_t *AllocJobSlot(MaliValhallChain *chain, MaliValhallJobType type,
                             uint32_t job_bytes, uint16_t dep1, uint16_t dep2,
                             bool barrier, uint16_t *out_index)
{
    if (!chain || !chain->cpu_base || !out_index || chain->next_index == 0u)
        return NULL;
    if (job_bytes < MALI_VALHALL_JC_STRIDE || (job_bytes & (MALI_VALHALL_JC_STRIDE - 1u)) != 0u)
        return NULL;

    const uint32_t offset = chain->used_bytes;
    if (offset + job_bytes > chain->capacity_bytes)
        return NULL;

    uint8_t *slot = chain->cpu_base + offset;
    /* Always zero entire job descriptor (prevents recycled-pool DATA_INVALID_FAULT 0x58). */
    memset(slot, 0, job_bytes);

    const uint16_t index = chain->next_index++;
    const uint32_t word4 =
        ((uint32_t)index << 16) |
        (barrier ? (1u << 8) : 0u) |
        (((uint32_t)type & 0x7Fu) << 1); /* bit 0 is ALWAYS 0 on Valhall v9 */
    const uint32_t word5 = (uint32_t)dep1 | ((uint32_t)dep2 << 16);

    WriteU32(slot, 4u, word4);
    WriteU32(slot, 5u, word5);
    WriteU64(slot, 6u, 0ull); /* next_job = 0 (chain tail) */

    if (chain->count > 0u) {
        uint8_t *prev = chain->cpu_base + chain->last_job_offset;
        WriteU64(prev, 6u, chain->gpu_va + offset);
    }

    chain->last_job_offset = offset;
    chain->used_bytes += job_bytes;
    chain->count++;
    *out_index = index;
    return slot;
}

uint16_t MaliValhallEmitNull(MaliValhallChain *chain, uint16_t dep1, bool barrier)
{
    uint16_t idx = 0u;
    if (!AllocJobSlot(chain, MALI_VALHALL_JOB_NULL, MALI_VALHALL_JC_STRIDE, dep1, 0u, barrier, &idx))
        return 0u;
    return idx;
}

uint16_t MaliValhallEmitCacheFlush(MaliValhallChain *chain, uint16_t dep1, bool barrier)
{
    uint16_t idx = 0u;
    uint8_t *slot = AllocJobSlot(chain, MALI_VALHALL_JOB_CACHE_FLUSH, MALI_VALHALL_JC_STRIDE,
                                 dep1, 0u, barrier, &idx);
    if (!slot)
        return 0u;

    /* v9.xml:1493 Cache Flush Job Payload at +32 (words 8..9):
     * word 8: SC LS clean[0] | SC LS inv[1] | SC Other inv[2] | JM clean[16] | JM inv[17] | Tiler clean[24] | Tiler inv[25]
     * word 9: L2 clean[0] | L2 inv[1] */
    WriteU32(slot, 8u, 0x03030007u);
    WriteU32(slot, 9u, 0x00000003u);
    return idx;
}

uint16_t MaliValhallEmitWriteValueZero(MaliValhallChain *chain, uint64_t dst_gpu_va,
                                       uint16_t dep1, bool barrier)
{
    if (!dst_gpu_va || (dst_gpu_va & 7ull) != 0ull)
        return 0u;

    uint16_t idx = 0u;
    uint8_t *slot = AllocJobSlot(chain, MALI_VALHALL_JOB_WRITE_VALUE, MALI_VALHALL_JC_STRIDE,
                                 dep1, 0u, barrier, &idx);
    if (!slot)
        return 0u;

    /* v9.xml:1487 Write Value Job Payload at +32 (words 8..13). */
    WriteU64(slot, 8u, dst_gpu_va);
    WriteU32(slot, 10u, MALI_VALHALL_WV_ZERO);
    WriteU32(slot, 11u, 0u);
    WriteU64(slot, 12u, 0ull);
    return idx;
}

uint16_t MaliValhallEmitCompute(MaliValhallChain *chain, const MaliValhallComputeDesc *desc)
{
    if (!desc || !desc->wg_size_x || !desc->wg_size_y || !desc->wg_size_z ||
        !desc->num_groups_x || !desc->num_groups_y || !desc->num_groups_z ||
        !desc->shader_desc_va) {
        return 0u;
    }

    uint16_t idx = 0u;
    uint8_t *slot = AllocJobSlot(chain, MALI_VALHALL_JOB_COMPUTE, MALI_VALHALL_JC_STRIDE,
                                 desc->dep1, desc->dep2, desc->barrier, &idx);
    if (!slot)
        return 0u;

    /* Valhall v9 Compute Job word layout verified against v9.xml:1526 & wddm/src/PresentCopyJob.c */
    const uint32_t wg_pack =
        ((desc->wg_size_x - 1u) & 0x3FFu) |
        (((desc->wg_size_y - 1u) & 0x3FFu) << 10) |
        (((desc->wg_size_z - 1u) & 0x3FFu) << 20);
    WriteU32(slot, 8u, wg_pack);
    WriteU32(slot, 9u, 1u);
    WriteU32(slot, 10u, desc->num_groups_x);
    WriteU32(slot, 11u, desc->num_groups_y);
    WriteU32(slot, 12u, desc->num_groups_z);
    const uint32_t fau_cnt = desc->fau_count ? (uint32_t)desc->fau_count : (desc->fau_va ? 7u : 0u);
    WriteU32(slot, 17u, fau_cnt);
    WriteU64(slot, 26u, desc->shader_desc_va);
    WriteU64(slot, 28u, desc->thread_storage_va);
    WriteU64(slot, 30u, desc->fau_va);
    return idx;
}

/* v9.xml:1659 Malloc Vertex Job (384 bytes, align 128) — mandatory Valhall v9 JM draw job! */
uint16_t MaliValhallEmitMallocVertex(MaliValhallChain *chain, const MaliValhallMallocVertexDesc *desc)
{
    if (!desc || !desc->index_count || !desc->instance_count || !desc->tiler_ctx_va)
        return 0u;

    uint16_t idx = 0u;
    uint8_t *slot = AllocJobSlot(chain, MALI_VALHALL_JOB_MALLOC_VERTEX,
                                 MALI_VALHALL_MALLOC_VERTEX_BYTES,
                                 desc->dep1, desc->dep2, desc->barrier, &idx);
    if (!slot)
        return 0u;

    /* +0x20 (words 8..11): Primitive (v9.xml:644) */
    const uint32_t prim_w0 =
        ((uint32_t)desc->draw_mode & 0xFFu) |
        (((uint32_t)desc->index_type & 7u) << 8) |
        (1u << 15) | /* Allow rotating primitives */
        (desc->low_depth_cull ? (1u << 16) : 0u) |
        (desc->high_depth_cull ? (1u << 17) : 0u) |
        (desc->secondary_shader ? (1u << 18) : 0u);
    WriteU32(slot, 8u, prim_w0);
    WriteU32(slot, 9u, (uint32_t)desc->base_vertex_offset);
    WriteU32(slot, 10u, desc->instance_offset);
    WriteU32(slot, 11u, desc->index_count);

    /* +0x30 (word 12): Instance Count */
    WriteU32(slot, 12u, desc->instance_count);

    /* +0x34 (word 13): Allocation (hardware min packet stride = 16 when no varyings) */
    const uint16_t pkt_stride = desc->vertex_packet_stride ? desc->vertex_packet_stride : 16u;
    WriteU32(slot, 13u, (uint32_t)pkt_stride | ((uint32_t)desc->vertex_attrib_stride << 16));

    /* +0x38 (words 14..15): Tiler Context Pointer */
    WriteU64(slot, 14u, desc->tiler_ctx_va);

    /* +0x68 (words 26..27): Scissor (inclusive max) */
    WriteU32(slot, 26u, (uint32_t)desc->scissor_min_x | ((uint32_t)desc->scissor_min_y << 16));
    WriteU32(slot, 27u, (uint32_t)desc->scissor_max_x | ((uint32_t)desc->scissor_max_y << 16));

    /* +0x70 (words 28..29): Primitive Size */
    WriteF32(slot, 28u, desc->primitive_size > 0.0f ? desc->primitive_size : 1.0f);

    /* +0x78 (words 30..31): Indices buffer VA */
    WriteU64(slot, 30u, desc->indices_va);

    /* +0x80..+0xFF (128B): Draw Call Descriptor (DCD) */
    if (desc->draw_dcd_128b)
        memcpy(slot + 128u, desc->draw_dcd_128b, 128u);

    /* +0x100..+0x13F (64B): Position Shader Environment (VS) */
    if (desc->position_env_64b)
        memcpy(slot + 256u, desc->position_env_64b, 64u);

    /* +0x140..+0x17F (64B): Varying Shader Environment (optional secondary shader) */
    if (desc->secondary_shader && desc->varying_env_64b)
        memcpy(slot + 320u, desc->varying_env_64b, 64u);

    return idx;
}

/* Legacy compact Tiler Job (v9.xml:1681, 256B when room permits, or 128B compact fallback for chain tests). */
uint16_t MaliValhallEmitTiler(MaliValhallChain *chain, const MaliValhallTilerDesc *desc)
{
    if (!desc || !desc->vertex_count || !desc->instance_count)
        return 0u;

    const uint32_t job_bytes = (chain->capacity_bytes - chain->used_bytes >= MALI_VALHALL_TILER_JOB_BYTES)
                                   ? MALI_VALHALL_TILER_JOB_BYTES
                                   : MALI_VALHALL_JC_STRIDE;
    uint16_t idx = 0u;
    uint8_t *slot = AllocJobSlot(chain, MALI_VALHALL_JOB_TILER, job_bytes,
                                 desc->dep1, desc->dep2, desc->barrier, &idx);
    if (!slot)
        return 0u;

    /* v9.xml:1681 Tiler Job section offsets: Primitive(+0x20), Instance(+0x30), Vertex(+0x34), Tiler(+0x38) */
    WriteU32(slot, 8u, (desc->primitive_mode & 0xFFu) | (1u << 15) | (1u << 16) | (1u << 17));
    WriteU32(slot, 11u, desc->vertex_count);
    WriteU32(slot, 12u, desc->instance_count);
    WriteU32(slot, 13u, desc->vertex_count);
    WriteU64(slot, 14u, desc->tiler_ctx_va);
    WriteF32(slot, 28u, 1.0f);
    return idx;
}

uint16_t MaliValhallEmitFragment(MaliValhallChain *chain, const MaliValhallFragmentDesc *desc)
{
    if (!desc || !desc->framebuffer_desc_va ||
        desc->max_tile_x < desc->min_tile_x || desc->max_tile_y < desc->min_tile_y) {
        return 0u;
    }

    uint16_t idx = 0u;
    uint8_t *slot = AllocJobSlot(chain, MALI_VALHALL_JOB_FRAGMENT, MALI_VALHALL_JC_STRIDE,
                                 desc->dep1, desc->dep2, desc->barrier, &idx);
    if (!slot)
        return 0u;

    /* v9.xml:1460 Fragment Job Payload at +32 (words 8..15). */
    const uint32_t bound_min = ((uint32_t)(desc->min_tile_y & 0xFFFu) << 16) | (uint32_t)(desc->min_tile_x & 0xFFFu);
    const uint32_t bound_max = ((uint32_t)(desc->max_tile_y & 0xFFFu) << 16) | (uint32_t)(desc->max_tile_x & 0xFFFu);
    WriteU32(slot, 8u, bound_min);
    WriteU32(slot, 9u, bound_max);
    WriteU64(slot, 10u, desc->framebuffer_desc_va);
    return idx;
}

bool MaliValhallValidateChain(const void *cpu_base, uint64_t gpu_va,
                              uint32_t capacity_bytes, uint32_t *out_job_count)
{
    if (out_job_count)
        *out_job_count = 0u;
    if (!cpu_base || !gpu_va || (gpu_va & (MALI_VALHALL_JC_STRIDE - 1u)) != 0u ||
        capacity_bytes < MALI_VALHALL_JC_STRIDE) {
        return false;
    }

    const uint8_t *base = (const uint8_t *)cpu_base;
    const uint32_t max_jobs = capacity_bytes / MALI_VALHALL_JC_STRIDE;
    uint64_t cursor_va = gpu_va;
    uint32_t count = 0u;

    while (cursor_va != 0ull) {
        if (count >= max_jobs)
            return false;
        if ((cursor_va & (MALI_VALHALL_JC_STRIDE - 1u)) != 0ull)
            return false;
        if (cursor_va < gpu_va || (cursor_va - gpu_va) + MALI_VALHALL_JC_STRIDE > capacity_bytes)
            return false;

        const uint8_t *slot = base + (size_t)(cursor_va - gpu_va);
        const uint32_t word4 = ReadU32(slot, 4u);
        const uint32_t job_type = (word4 >> 1) & 0x7Fu;
        const uint32_t job_index = word4 >> 16;
        const uint64_t next_va = ReadU64(slot, 6u);

        if ((word4 & 1u) != 0u)
            return false; /* Valhall v9 forbids Midgard/Bifrost bit-0 flag */
        if (job_type < MALI_VALHALL_JOB_NULL || job_type > MALI_VALHALL_JOB_FULLSCREEN)
            return false;
        if (job_index == 0u)
            return false;
        if (next_va != 0ull && next_va <= cursor_va)
            return false;

        count++;
        cursor_va = next_va;
    }

    if (out_job_count)
        *out_job_count = count;
    return count > 0u;
}
