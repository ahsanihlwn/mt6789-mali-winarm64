/* SPDX-License-Identifier: MIT */
/*
 * mali_shader_ir.c - DXBC & DXIL container parser + reflection metadata builder.
 *
 * Parses:
 *   1. Standard 'DXBC' containers (header + 16-byte hash + chunk table):
 *      - 'SHDR' / 'SHEX': SM 4.0 / 4.1 / 5.0 / 5.1 token stream header
 *      - 'DXIL' / 'ILDB': SM 6.x DXIL program header
 *      - 'ISGN' / 'ISG1': input signature element count
 *      - 'OSGN' / 'OSG1': output signature element count
 *      - 'RDEF': resource definition presence
 *   2. Raw tokenized DDI shader streams (passed directly as const UINT *pCode
 *      in D3D10/D3D11 UMD CreateVertexShader/CreatePixelShader/CreateComputeShader).
 */
#include "mali_shader_ir.h"
#include <string.h>

#define FOURCC_TAG(a, b, c, d) \
    ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) | \
     ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))

static uint32_t LoadU32Le(const uint8_t *p)
{
    uint32_t v = 0u;
    memcpy(&v, p, sizeof(v));
    return v;
}

static MaliShaderStage ProgramTypeToStage(uint32_t prog_type)
{
    switch (prog_type) {
    case 0u: return MALI_SHADER_STAGE_PIXEL;
    case 1u: return MALI_SHADER_STAGE_VERTEX;
    case 2u: return MALI_SHADER_STAGE_GEOMETRY;
    case 3u: return MALI_SHADER_STAGE_HULL;
    case 4u: return MALI_SHADER_STAGE_DOMAIN;
    case 5u: return MALI_SHADER_STAGE_COMPUTE;
    default: return MALI_SHADER_STAGE_UNKNOWN;
    }
}

uint64_t MaliShaderHashBytes(const void *data, size_t byte_len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 14695981039346656037ull;
    if (!p || byte_len == 0u)
        return h;
    for (size_t i = 0; i < byte_len; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static void ParseTokenStreamHeader(const uint8_t *tokens, size_t bytes,
                                   MaliShaderProgramInfo *info)
{
    if (bytes < 8u)
        return;

    const uint32_t version_token = LoadU32Le(tokens);
    const uint32_t length_dwords = LoadU32Le(tokens + 4u);
    const uint32_t prog_type = (version_token >> 16) & 0xFFFFu;
    const uint8_t major = (uint8_t)((version_token >> 4) & 0x0Fu);
    const uint8_t minor = (uint8_t)(version_token & 0x0Fu);

    MaliShaderStage st = ProgramTypeToStage(prog_type);
    if (st != MALI_SHADER_STAGE_UNKNOWN)
        info->stage = st;
    info->major_version = major;
    info->minor_version = minor;
    info->instruction_dwords = length_dwords;

    /* Walk top-level SM4/5 declaration tokens to collect binding masks & threadgroup size. */
    const size_t max_dwords = bytes / 4u;
    const size_t total_dwords = (length_dwords > 2u && length_dwords <= max_dwords)
                                    ? (size_t)length_dwords
                                    : max_dwords;
    size_t idx = 2u;
    while (idx < total_dwords) {
        const uint32_t op_token = LoadU32Le(tokens + idx * 4u);
        const uint32_t opcode = op_token & 0x7FFu;
        uint32_t op_len = (op_token >> 24) & 0x7Fu;
        if (op_len == 0u)
            op_len = 1u;
        if (idx + op_len > total_dwords)
            break;

        /* D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER = 0x59 */
        if (opcode == 0x59u && op_len >= 3u) {
            const uint32_t slot = LoadU32Le(tokens + (idx + 2u) * 4u);
            if (slot < 32u)
                info->cbv_mask |= (1u << slot);
        }
        /* D3D10_SB_OPCODE_DCL_RESOURCE = 0x58, D3D11_SB_OPCODE_DCL_RESOURCE_RAW/STRUCTURED */
        else if ((opcode == 0x58u || opcode == 0xA1u || opcode == 0xA2u) && op_len >= 3u) {
            const uint32_t slot = LoadU32Le(tokens + (idx + 2u) * 4u);
            if (slot < 32u)
                info->srv_mask |= (1u << slot);
        }
        /* D3D10_SB_OPCODE_DCL_SAMPLER = 0x5A */
        else if (opcode == 0x5Au && op_len >= 3u) {
            const uint32_t slot = LoadU32Le(tokens + (idx + 2u) * 4u);
            if (slot < 32u)
                info->sampler_mask |= (1u << slot);
        }
        /* D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_* = 0x9C..0x9E */
        else if ((opcode == 0x9Cu || opcode == 0x9Du || opcode == 0x9Eu) && op_len >= 3u) {
            const uint32_t slot = LoadU32Le(tokens + (idx + 2u) * 4u);
            if (slot < 32u)
                info->uav_mask |= (1u << slot);
        }
        /* D3D11_SB_OPCODE_DCL_THREAD_GROUP = 0x9B */
        else if (opcode == 0x9Bu && op_len >= 4u) {
            info->threadgroup_x = LoadU32Le(tokens + (idx + 1u) * 4u);
            info->threadgroup_y = LoadU32Le(tokens + (idx + 2u) * 4u);
            info->threadgroup_z = LoadU32Le(tokens + (idx + 3u) * 4u);
        }
        idx += op_len;
    }
}

bool MaliShaderParseBytecode(const void *bytecode, size_t byte_len,
                             MaliShaderStage hint_stage,
                             MaliShaderProgramInfo *out_info)
{
    if (!out_info)
        return false;

    memset(out_info, 0, sizeof(*out_info));
    out_info->stage = hint_stage;
    if (!bytecode || byte_len < 8u)
        return false;

    const uint8_t *bytes = (const uint8_t *)bytecode;
    out_info->code_bytes = (uint32_t)(byte_len > 0xFFFFFFFFu ? 0xFFFFFFFFu : byte_len);
    out_info->bytecode_hash = MaliShaderHashBytes(bytecode, byte_len);

    const uint32_t magic = LoadU32Le(bytes);
    if (magic == FOURCC_TAG('D', 'X', 'B', 'C')) {
        if (byte_len < 32u)
            return false;

        const uint32_t total_size = LoadU32Le(bytes + 24u);
        const uint32_t chunk_count = LoadU32Le(bytes + 28u);
        if (total_size > byte_len || chunk_count > 64u ||
            32u + (size_t)chunk_count * 4u > byte_len) {
            return false;
        }

        out_info->format = MALI_SHADER_FMT_DXBC;
        for (uint32_t i = 0u; i < chunk_count; ++i) {
            const uint32_t chunk_off = LoadU32Le(bytes + 32u + (size_t)i * 4u);
            if ((size_t)chunk_off + 8u > byte_len)
                continue;
            const uint32_t tag = LoadU32Le(bytes + chunk_off);
            const uint32_t chunk_len = LoadU32Le(bytes + chunk_off + 4u);
            if ((size_t)chunk_off + 8u + (size_t)chunk_len > byte_len)
                continue;

            const uint8_t *payload = bytes + chunk_off + 8u;
            if (tag == FOURCC_TAG('S', 'H', 'D', 'R') || tag == FOURCC_TAG('S', 'H', 'E', 'X')) {
                if (tag == FOURCC_TAG('S', 'H', 'E', 'X'))
                    out_info->has_shex = true;
                ParseTokenStreamHeader(payload, chunk_len, out_info);
            } else if (tag == FOURCC_TAG('D', 'X', 'I', 'L') || tag == FOURCC_TAG('I', 'L', 'D', 'B')) {
                out_info->format = MALI_SHADER_FMT_DXIL;
                out_info->has_dxil = true;
                if (chunk_len >= 8u) {
                    const uint32_t ver = LoadU32Le(payload);
                    const MaliShaderStage st = ProgramTypeToStage((ver >> 16) & 0xFFFFu);
                    if (st != MALI_SHADER_STAGE_UNKNOWN)
                        out_info->stage = st;
                    out_info->major_version = (uint8_t)((ver >> 4) & 0x0Fu);
                    out_info->minor_version = (uint8_t)(ver & 0x0Fu);
                    out_info->instruction_dwords = LoadU32Le(payload + 4u);
                }
            } else if (tag == FOURCC_TAG('I', 'S', 'G', 'N') || tag == FOURCC_TAG('I', 'S', 'G', '1')) {
                if (chunk_len >= 4u)
                    out_info->input_count = LoadU32Le(payload);
            } else if (tag == FOURCC_TAG('O', 'S', 'G', 'N') || tag == FOURCC_TAG('O', 'S', 'G', '1')) {
                if (chunk_len >= 4u)
                    out_info->output_count = LoadU32Le(payload);
            } else if (tag == FOURCC_TAG('R', 'D', 'E', 'F')) {
                out_info->has_rdef = true;
            }
        }
        return true;
    }

    /* Raw DDI tokenized shader stream (D3D10 / D3D11 UMD pCode). */
    const uint32_t prog_type = (magic >> 16) & 0xFFFFu;
    if (prog_type <= 5u) {
        out_info->format = MALI_SHADER_FMT_RAW_SM;
        ParseTokenStreamHeader(bytes, byte_len, out_info);
        return true;
    }

    return false;
}
