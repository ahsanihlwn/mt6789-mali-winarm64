/* SPDX-License-Identifier: MIT */
/*
 * mali_shader_ir.h - Modular DXBC (SM 4.0/4.1/5.0/5.1) & DXIL (SM 6.x)
 * container parser and shader reflection IR.
 *
 * Used by experimental d3d10, d3d11, and d3d12 UMDs to inspect bytecode blobs,
 * extract stage/version/hash/signatures/resource bindings, and prepare shader
 * metadata for Valhall v9 / PanVK SPIR-V translation.
 */
#ifndef MALI_EXP_SHADER_IR_H
#define MALI_EXP_SHADER_IR_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum MaliShaderStage {
    MALI_SHADER_STAGE_UNKNOWN = 0,
    MALI_SHADER_STAGE_VERTEX  = 1,
    MALI_SHADER_STAGE_HULL    = 2,
    MALI_SHADER_STAGE_DOMAIN  = 3,
    MALI_SHADER_STAGE_GEOMETRY= 4,
    MALI_SHADER_STAGE_PIXEL   = 5,
    MALI_SHADER_STAGE_COMPUTE = 6
} MaliShaderStage;

typedef enum MaliShaderFormat {
    MALI_SHADER_FMT_UNKNOWN = 0,
    MALI_SHADER_FMT_DXBC    = 1, /* SM 4.0 .. 5.1 (SHDR / SHEX token stream) */
    MALI_SHADER_FMT_DXIL    = 2, /* SM 6.0+ LLVM bitcode (DXIL / ILDB chunk) */
    MALI_SHADER_FMT_RAW_SM  = 3  /* Raw tokenized DDI bytecode (pCode from D3D10/11 DDI) */
} MaliShaderFormat;

typedef struct MaliShaderProgramInfo {
    MaliShaderFormat format;
    MaliShaderStage  stage;
    uint8_t          major_version;
    uint8_t          minor_version;
    uint32_t         code_bytes;
    uint32_t         instruction_dwords;
    uint32_t         input_count;
    uint32_t         output_count;
    uint32_t         cbv_mask;
    uint32_t         srv_mask;
    uint32_t         uav_mask;
    uint32_t         sampler_mask;
    uint32_t         threadgroup_x;
    uint32_t         threadgroup_y;
    uint32_t         threadgroup_z;
    uint64_t         bytecode_hash; /* FNV-1a 64-bit cache key */
    bool             has_rdef;
    bool             has_shex;
    bool             has_dxil;
} MaliShaderProgramInfo;

/* Parse either a full 'DXBC' container OR a raw tokenized DDI shader stream. */
bool     MaliShaderParseBytecode(const void *bytecode, size_t byte_len,
                                 MaliShaderStage hint_stage,
                                 MaliShaderProgramInfo *out_info);

/* Compute deterministic 64-bit FNV-1a hash for shader pipeline caching. */
uint64_t MaliShaderHashBytes(const void *data, size_t byte_len);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_SHADER_IR_H */
