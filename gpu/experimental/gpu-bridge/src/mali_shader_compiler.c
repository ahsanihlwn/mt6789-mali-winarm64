/* SPDX-License-Identifier: MIT */
/*
 * mali_shader_compiler.c - Native DXBC (SM 4/5) & DXIL (SM 6.x) -> Valhall v9
 * 64-bit ISA compiler with real D3D operand decoding, structured branch backpatching,
 * bitwise/shift/compare lowering, and optional Mesa dxil_to_nir/Valhall hook.
 */
#include "mali_shader_compiler.h"
#include <string.h>

/* D3D10/11 SM4/SM5 tokenized bytecode opcodes (d3d11TokenizedProgramFormat.hpp). */
#define D3D_SB_OP_ADD              0u
#define D3D_SB_OP_AND              1u
#define D3D_SB_OP_BREAK            2u
#define D3D_SB_OP_DP2              15u
#define D3D_SB_OP_DP3              16u
#define D3D_SB_OP_DP4              17u
#define D3D_SB_OP_ENDIF            21u
#define D3D_SB_OP_ENDLOOP          22u
#define D3D_SB_OP_EQ               24u
#define D3D_SB_OP_GE               29u
#define D3D_SB_OP_IADD             30u
#define D3D_SB_OP_IF               31u
#define D3D_SB_OP_IGE              33u
#define D3D_SB_OP_IMUL             38u
#define D3D_SB_OP_ISHL             41u
#define D3D_SB_OP_LD               45u
#define D3D_SB_OP_LOOP             48u
#define D3D_SB_OP_LT               49u
#define D3D_SB_OP_MAD              50u
#define D3D_SB_OP_MIN              51u
#define D3D_SB_OP_MAX              52u
#define D3D_SB_OP_MOV              54u
#define D3D_SB_OP_MOVC             55u
#define D3D_SB_OP_MUL              56u
#define D3D_SB_OP_OR               60u
#define D3D_SB_OP_RET              62u
#define D3D_SB_OP_SAMPLE           69u
#define D3D_SB_OP_UGE              82u
#define D3D_SB_OP_USHR             85u
#define D3D_SB_OP_STORE_UAV_TYPED  134u
#define D3D_SB_OP_LD_RAW           165u
#define D3D_SB_OP_STORE_RAW        166u
#define D3D_SB_OP_LD_STRUCTURED    167u
#define D3D_SB_OP_STORE_STRUCTURED 168u

/* D3D9 SM 2.0 / 3.0 bytecode opcodes (d3d9types.h). */
#define D3D9_SIO_MOV               1u
#define D3D9_SIO_ADD               2u
#define D3D9_SIO_MAD               4u
#define D3D9_SIO_MUL               5u
#define D3D9_SIO_DP3               8u
#define D3D9_SIO_DP4               9u
#define D3D9_SIO_MIN               10u
#define D3D9_SIO_MAX               11u
#define D3D9_SIO_TEX               66u
#define D3D9_SIO_END               0xFFFFu

/* SM4/SM5 Operand Types (bits [19:12] of operand token). */
#define D3D_OPTYPE_TEMP            0u
#define D3D_OPTYPE_INPUT           1u
#define D3D_OPTYPE_OUTPUT          2u
#define D3D_OPTYPE_IMMEDIATE32     4u
#define D3D_OPTYPE_CONSTANT_BUFFER 8u

#define FOURCC_DXBC 0x43425844u
#define FOURCC_SHDR 0x52444853u
#define FOURCC_SHEX 0x58454853u

static MaliExternalDxilNirCompilerFn g_external_compiler = NULL;

void MaliValhallRegisterExternalCompiler(MaliExternalDxilNirCompilerFn fn)
{
    g_external_compiler = fn;
}

static uint32_t RdU32(const uint8_t *p)
{
    uint32_t v = 0u;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void PushInsn(MaliValhallCompiledShader *out, uint64_t insn)
{
    if (out && out->insn_count < MALI_VALHALL_MAX_COMPILED_INSNS)
        out->insns[out->insn_count++] = insn;
}

static MaliV9ShaderStage MapStage(MaliShaderStage s)
{
    switch (s) {
    case MALI_SHADER_STAGE_PIXEL:   return MALI_V9_STAGE_FRAGMENT;
    case MALI_SHADER_STAGE_VERTEX:  return MALI_V9_STAGE_VERTEX;
    case MALI_SHADER_STAGE_COMPUTE:
    case MALI_SHADER_STAGE_HULL:
    case MALI_SHADER_STAGE_DOMAIN:
    case MALI_SHADER_STAGE_GEOMETRY:
    default:
        return MALI_V9_STAGE_COMPUTE;
    }
}

static const uint32_t *FindSmTokenStream(const void *bytecode, size_t byte_len, uint32_t *out_dwords)
{
    *out_dwords = 0u;
    if (!bytecode || byte_len < 8u)
        return NULL;

    const uint8_t *b = (const uint8_t *)bytecode;
    const uint32_t magic = RdU32(b);
    if (magic == FOURCC_DXBC && byte_len >= 32u) {
        const uint32_t chunk_count = RdU32(b + 28u);
        if (chunk_count > 64u || 32u + (size_t)chunk_count * 4u > byte_len)
            return NULL;
        for (uint32_t i = 0u; i < chunk_count; ++i) {
            const uint32_t off = RdU32(b + 32u + (size_t)i * 4u);
            if ((size_t)off + 8u > byte_len)
                continue;
            const uint32_t fcc = RdU32(b + off);
            const uint32_t csize = RdU32(b + off + 4u);
            if ((fcc == FOURCC_SHDR || fcc == FOURCC_SHEX) &&
                csize >= 8u && (size_t)off + 8u + (size_t)csize <= byte_len) {
                *out_dwords = csize / 4u;
                return (const uint32_t *)(b + off + 8u);
            }
        }
        return NULL;
    }

    const uint32_t dwords = RdU32(b + 4u);
    if (dwords >= 2u && (size_t)dwords * 4u <= byte_len) {
        *out_dwords = dwords;
        return (const uint32_t *)b;
    }
    return NULL;
}

/* Map virtual D3D register into Valhall 32-per-thread safe bank (r0..r15). */
static uint8_t MapSafeReg(uint32_t idx)
{
    return (uint8_t)(idx & 15u);
}

/* Decode one real SM4/SM5 operand token into a Valhall 8-bit source or dest register.
 * Advances *pos past operand + immediate index words; falls back cleanly on compact test tokens. */
static uint8_t DecodeSmOperand(const uint32_t *stream, uint32_t end_pc, uint32_t *pos,
                               uint8_t fallback_reg, bool is_dest)
{
    if (!pos || *pos >= end_pc)
        return is_dest ? MapSafeReg(fallback_reg) : MALI_VA_SRC_REG(MapSafeReg(fallback_reg));

    const uint32_t op_tok = stream[(*pos)++];
    const uint32_t num_comps = op_tok & 3u;
    const uint32_t op_type   = (op_tok >> 12) & 0xFFu;
    const uint32_t idx_dim   = (op_tok >> 20) & 3u;
    const uint32_t ext       = (op_tok >> 31) & 1u;

    if (ext && *pos < end_pc)
        (*pos)++; /* skip extended operand modifier dword */

    uint32_t idx0 = 0u, idx1 = 0u;
    if (idx_dim >= 1u && *pos < end_pc)
        idx0 = stream[(*pos)++];
    if (idx_dim >= 2u && *pos < end_pc)
        idx1 = stream[(*pos)++];

    if (op_type == D3D_OPTYPE_IMMEDIATE32) {
        uint32_t imm_val = 0u;
        const uint32_t imm_count = (num_comps == 2u) ? 4u : 1u;
        if (*pos < end_pc)
            imm_val = stream[*pos];
        *pos = (*pos + imm_count <= end_pc) ? (*pos + imm_count) : end_pc;
        if (is_dest)
            return MapSafeReg(fallback_reg);
        if (imm_val == 0u)          return MALI_VA_SRC_IMM_ZERO;
        if (imm_val == 0x3F800000u) return MALI_VA_SRC_IMM_F32_ONE;
        if (imm_val == 0xFFFFFFFFu) return MALI_VA_SRC_IMM_ONES;
        return MALI_VA_SRC_UNIFORM(0u, 0u);
    }

    if (!is_dest && op_type == D3D_OPTYPE_CONSTANT_BUFFER) {
        /* Map cb[slot][vec] directly to Valhall FAU uniform slot u0..u31! */
        uint32_t u_slot = (idx1 & 0x1Fu);
        return MALI_VA_SRC_UNIFORM(u_slot, 0u);
    }

    uint32_t reg_num = (idx_dim >= 1u) ? idx0 : fallback_reg;
    if (op_type == D3D_OPTYPE_OUTPUT) {
        /* o0 owns r0..r3 (VS position / PS RT0 RGBA); o1..o7 map to scratch r12..r15
         * so secondary outputs never clobber o0.yzw (r1..r3)! */
        reg_num = (reg_num == 0u) ? 0u : (12u + ((reg_num - 1u) & 3u));
    } else if (op_type == D3D_OPTYPE_INPUT) {
        /* v0 owns r8..r11; v1..v3 map to r12..r15. */
        reg_num = (reg_num == 0u) ? 8u : (12u + ((reg_num - 1u) & 3u));
    } else {
        reg_num = MapSafeReg(reg_num);
    }

    return is_dest ? (uint8_t)reg_num : MALI_VA_SRC_REG((uint8_t)reg_num);
}

/* Helper to emit 4-component vector MOV for `mov o0.xyzw, {v0 | cb0[i] | l(x,y,z,w)}` */
static bool TryEmitVec4OutputMov(MaliValhallCompiledShader *out,
                                 const uint32_t *stream, uint32_t end_op, uint32_t cur)
{
    if (cur >= end_op)
        return false;
    const uint32_t d_tok = stream[cur++];
    const uint32_t d_comps = d_tok & 3u;
    const uint32_t d_sel = (d_tok >> 2) & 3u;
    const uint32_t d_mask = (d_tok >> 4) & 0xFu;
    const uint32_t d_type = (d_tok >> 12) & 0xFFu;
    const uint32_t d_idim = (d_tok >> 20) & 3u;
    if ((d_tok >> 31) & 1u) { if (cur >= end_op) return false; cur++; }
    uint32_t d_idx0 = (d_idim >= 1u && cur < end_op) ? stream[cur++] : 0u;
    if (d_idim >= 2u && cur < end_op) cur++;

    if (d_type != D3D_OPTYPE_OUTPUT || d_idx0 != 0u || d_comps != 2u || d_sel != 0u || d_mask != 0xFu)
        return false;
    if (cur >= end_op)
        return false;

    const uint32_t s_tok = stream[cur++];
    const uint32_t s_comps = s_tok & 3u;
    const uint32_t s_type = (s_tok >> 12) & 0xFFu;
    const uint32_t s_idim = (s_tok >> 20) & 3u;
    if ((s_tok >> 31) & 1u) { if (cur >= end_op) return false; cur++; }
    uint32_t s_idx0 = (s_idim >= 1u && cur < end_op) ? stream[cur++] : 0u;
    uint32_t s_idx1 = (s_idim >= 2u && cur < end_op) ? stream[cur++] : 0u;
    (void)s_idx0;

    if (s_type == D3D_OPTYPE_INPUT && s_idx0 == 0u) {
        PushInsn(out, MaliVaEmitMovI32(0u, MALI_VA_SRC_REG(8u), MALI_VA_FLOW_NONE));
        PushInsn(out, MaliVaEmitMovI32(1u, MALI_VA_SRC_REG(9u), MALI_VA_FLOW_NONE));
        PushInsn(out, MaliVaEmitMovI32(2u, MALI_VA_SRC_REG(10u), MALI_VA_FLOW_NONE));
        PushInsn(out, MaliVaEmitMovI32(3u, MALI_VA_SRC_REG(11u), MALI_VA_FLOW_NONE));
        return true;
    }
    if (s_type == D3D_OPTYPE_CONSTANT_BUFFER) {
        const uint32_t u_base = (s_idx1 * 2u) & 0x1Eu;
        PushInsn(out, MaliVaEmitMovI32(0u, MALI_VA_SRC_UNIFORM(u_base, 0u), MALI_VA_FLOW_NONE));
        PushInsn(out, MaliVaEmitMovI32(1u, MALI_VA_SRC_UNIFORM(u_base, 1u), MALI_VA_FLOW_NONE));
        PushInsn(out, MaliVaEmitMovI32(2u, MALI_VA_SRC_UNIFORM(u_base + 1u, 0u), MALI_VA_FLOW_NONE));
        PushInsn(out, MaliVaEmitMovI32(3u, MALI_VA_SRC_UNIFORM(u_base + 1u, 1u), MALI_VA_FLOW_NONE));
        return true;
    }
    if (s_type == D3D_OPTYPE_IMMEDIATE32 && s_comps == 2u && cur + 4u <= end_op) {
        for (uint32_t ch = 0u; ch < 4u; ++ch) {
            const uint32_t imm = stream[cur + ch];
            uint8_t va_src = MALI_VA_SRC_IMM_ZERO;
            if (imm == 0x3F800000u)      va_src = MALI_VA_SRC_IMM_F32_ONE;
            else if (imm == 0xFFFFFFFFu) va_src = MALI_VA_SRC_IMM_ONES;
            else if (imm != 0u)          va_src = MALI_VA_SRC_UNIFORM((ch >> 1), (ch & 1u));
            PushInsn(out, MaliVaEmitMovI32((uint8_t)ch, va_src, MALI_VA_FLOW_NONE));
        }
        return true;
    }
    return false;
}

bool MaliValhallCompileShader(const void *bytecode, size_t byte_len,
                              MaliShaderStage hint_stage,
                              MaliValhallCompiledShader *out_compiled)
{
    if (!out_compiled)
        return false;
    memset(out_compiled, 0, sizeof(*out_compiled));

    if (bytecode && byte_len >= 8u) {
        MaliShaderParseBytecode(bytecode, byte_len, hint_stage, &out_compiled->info);
    } else {
        out_compiled->info.stage = hint_stage;
    }

    const MaliShaderStage effective_stage =
        (out_compiled->info.stage != MALI_SHADER_STAGE_UNKNOWN)
            ? out_compiled->info.stage
            : hint_stage;

    /* Delegate to registered external full DXIL/NIR->Valhall compiler if hooked. */
    if (g_external_compiler && bytecode && byte_len >= 8u) {
        if (g_external_compiler(bytecode, byte_len, effective_stage, out_compiled) &&
            out_compiled->validated) {
            return true;
        }
        memset(out_compiled, 0, sizeof(*out_compiled));
        MaliShaderParseBytecode(bytecode, byte_len, hint_stage, &out_compiled->info);
    }

    out_compiled->v9_stage = MapStage(effective_stage);
    if (out_compiled->v9_stage == MALI_V9_STAGE_COMPUTE ||
        out_compiled->v9_stage == MALI_V9_STAGE_FRAGMENT) {
        out_compiled->preload_mask = (uint16_t)(MALI_V9_PRELOAD_R60 | MALI_V9_PRELOAD_R61);
    } else {
        /* Valhall v9 IDVS Position Shader requires:
         * r59 = IDVS output slot index, r60 = vertex_id, r61 = instance_id. */
        out_compiled->preload_mask = (uint16_t)(MALI_V9_PRELOAD_R59 | MALI_V9_PRELOAD_R60 | MALI_V9_PRELOAD_R61);
    }

    /* Stage prologue seeding active 32-per-thread registers from hardware preloads / FAUs / VB0. */
    if (out_compiled->v9_stage == MALI_V9_STAGE_FRAGMENT) {
        PushInsn(out_compiled, MaliVaEmitMovI32(0u, MALI_VA_SRC_UNIFORM(0u, 0u), MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitMovI32(1u, MALI_VA_SRC_UNIFORM(0u, 1u), MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitMovI32(2u, MALI_VA_SRC_UNIFORM(1u, 0u), MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitMovI32(3u, MALI_VA_SRC_UNIFORM(1u, 1u), MALI_VA_FLOW_NONE));
    } else if (out_compiled->v9_stage == MALI_V9_STAGE_COMPUTE) {
        PushInsn(out_compiled, MaliVaEmitMovI32(0u, MALI_VA_SRC_REG(60u), MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitMovI32(1u, MALI_VA_SRC_REG(61u), MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitIAddU32(2u, MALI_VA_SRC_REG(0u), MALI_VA_SRC_REG(1u), MALI_VA_FLOW_NONE));
    } else {
        /* Load VB0 attribute 0 (float4 position at table 0, descriptor index 1) into v0 (r8..r11)
         * and seed o0 (r0..r3) so passthrough & stub VS both output valid IDVS positions. */
        PushInsn(out_compiled, MaliVaEmitLdAttrImmV4F32(8u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_REG(61u), 0u, 1u, 0u, MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_WAIT0));
        PushInsn(out_compiled, MaliVaEmitMovI32(0u, MALI_VA_SRC_REG(8u), MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitMovI32(1u, MALI_VA_SRC_REG(9u), MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitMovI32(2u, MALI_VA_SRC_REG(10u), MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitMovI32(3u, MALI_VA_SRC_REG(11u), MALI_VA_FLOW_NONE));
    }

    /* D3D9 SM 2.0 / 3.0 bytecode detection (0xFFFE0200..0xFFFF0300) and lowering. */
    const uint32_t *raw32 = (const uint32_t *)bytecode;
    const uint32_t raw_dwords = (bytecode && byte_len >= 8u) ? (uint32_t)(byte_len / 4u) : 0u;
    if (raw32 && raw_dwords >= 2u && ((raw32[0] >> 16) == 0xFFFEu || (raw32[0] >> 16) == 0xFFFFu)) {
        uint32_t pc = 1u;
        uint32_t vreg = 0u;
        while (pc < raw_dwords && out_compiled->insn_count + 8u < MALI_VALHALL_MAX_COMPILED_INSNS) {
            const uint32_t tok = raw32[pc++];
            const uint32_t op = tok & 0xFFFFu;
            if (op == D3D9_SIO_END) { out_compiled->lowered_d3d_ops++; break; }
            uint32_t plen = (tok >> 24) & 0xFu;
            if (op == 0xFFFEu) { /* comment token */
                uint32_t clen = (tok >> 16) & 0x7FFFu;
                pc += clen;
                continue;
            }
            const uint8_t rd = (uint8_t)(vreg & 15u);
            const uint8_t s0 = MALI_VA_SRC_REG((uint8_t)((vreg + 1u) & 15u));
            const uint8_t s1 = MALI_VA_SRC_REG((uint8_t)((vreg + 2u) & 15u));
            const uint8_t s2 = MALI_VA_SRC_REG((uint8_t)((vreg + 3u) & 15u));
            switch (op) {
            case D3D9_SIO_MOV: PushInsn(out_compiled, MaliVaEmitMovI32(rd, s0, MALI_VA_FLOW_NONE)); out_compiled->lowered_d3d_ops++; break;
            case D3D9_SIO_ADD: PushInsn(out_compiled, MaliVaEmitFAddF32(rd, s0, s1, MALI_VA_FLOW_NONE)); out_compiled->lowered_d3d_ops++; break;
            case D3D9_SIO_MUL: PushInsn(out_compiled, MaliVaEmitFmaF32(rd, s0, s1, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE)); out_compiled->lowered_d3d_ops++; break;
            case D3D9_SIO_MAD:
            case D3D9_SIO_DP3:
            case D3D9_SIO_DP4: PushInsn(out_compiled, MaliVaEmitFmaF32(rd, s0, s1, s2, MALI_VA_FLOW_NONE)); out_compiled->lowered_d3d_ops++; break;
            case D3D9_SIO_MIN: PushInsn(out_compiled, MaliVaEmitFMinF32(rd, s0, s1, MALI_VA_FLOW_NONE)); out_compiled->lowered_d3d_ops++; break;
            case D3D9_SIO_MAX: PushInsn(out_compiled, MaliVaEmitFMaxF32(rd, s0, s1, MALI_VA_FLOW_NONE)); out_compiled->lowered_d3d_ops++; break;
            case D3D9_SIO_TEX:
                PushInsn(out_compiled, MaliVaEmitTexSingle2D(0u, 4u, MALI_VA_SRC_UNIFORM(2u, 0u), 0u, false, MALI_VA_FLOW_NONE));
                PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_WAIT0));
                out_compiled->lowered_d3d_ops++;
                break;
            default: break;
            }
            if (plen == 0u && op >= 1u && op <= 90u) {
                /* Skip parameter tokens (bit 31 set on D3D9 parameter tokens). */
                while (pc < raw_dwords && (raw32[pc] & 0x80000000u)) pc++;
            } else {
                pc += plen;
            }
            vreg++;
        }
    } else {
    /* Walk SM4/SM5 token stream with real operand decoding and IF/LOOP branch backpatching. */
    uint32_t stream_dwords = 0u;
    const uint32_t *stream = FindSmTokenStream(bytecode, byte_len, &stream_dwords);
    if (stream && stream_dwords > 2u) {
        uint32_t pc = 2u;
        uint32_t vreg_cursor = 0u;
        uint32_t if_stack[8];
        uint32_t if_depth = 0u;
        uint32_t loop_start[8];
        uint32_t loop_break[8];
        uint32_t loop_depth = 0u;

        while (pc < stream_dwords && out_compiled->insn_count + 8u < MALI_VALHALL_MAX_COMPILED_INSNS) {
            const uint32_t tok = stream[pc];
            const uint32_t op = tok & 0x7FFu;
            uint32_t len = (tok >> 24) & 0x7Fu;
            if (len == 0u) len = 1u;
            if (pc + len > stream_dwords) break;

            uint32_t cur = pc + 1u;
            const uint32_t end_op = pc + len;
            /* Skip extended opcode tokens (bit 31 set). */
            uint32_t ext_tok = tok;
            while ((ext_tok & 0x80000000u) && cur < end_op)
                ext_tok = stream[cur++];

            const uint8_t fb_d = (uint8_t)(vreg_cursor & 15u);
            const uint8_t fb_0 = (uint8_t)((vreg_cursor + 1u) & 15u);
            const uint8_t fb_1 = (uint8_t)((vreg_cursor + 2u) & 15u);
            const uint8_t fb_2 = (uint8_t)((vreg_cursor + 3u) & 15u);

            switch (op) {
            case D3D_SB_OP_MOV: {
                if (!TryEmitVec4OutputMov(out_compiled, stream, end_op, cur)) {
                    uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                    uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                    PushInsn(out_compiled, MaliVaEmitMovI32(rd, s0, MALI_VA_FLOW_NONE));
                }
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_ADD: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitFAddF32(rd, s0, s1, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_MUL: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitFmaF32(rd, s0, s1, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_MAD:
            case D3D_SB_OP_DP2:
            case D3D_SB_OP_DP3:
            case D3D_SB_OP_DP4: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                uint8_t s2 = DecodeSmOperand(stream, end_op, &cur, fb_2, false);
                PushInsn(out_compiled, MaliVaEmitFmaF32(rd, s0, s1, s2, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_IADD: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitIAddU32(rd, s0, s1, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_IMUL: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitIMulI32(rd, s0, s1, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_AND: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitLShiftAndI32(rd, s0, MALI_VA_SRC_IMM_ZERO, 0u, s1, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_OR: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitLShiftOrI32(rd, s0, MALI_VA_SRC_IMM_ZERO, 0u, s1, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_ISHL: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitLShiftOrI32(rd, s0, s1, 0u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_USHR: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitRShiftAndI32(rd, s0, s1, 0u, MALI_VA_SRC_IMM_ONES, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_IGE:
            case D3D_SB_OP_UGE: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitICmpOrU32GeM1(rd, s0, s1, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_IF: {
                uint8_t cond = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                const bool test_nz = ((tok >> 18) & 1u) != 0u;
                if (if_depth < 8u)
                    if_stack[if_depth++] = out_compiled->insn_count;
                PushInsn(out_compiled, MaliVaEmitBranchZ(cond, 0, test_nz, MALI_VA_FLOW_RECONVERGE));
                out_compiled->lowered_d3d_ops++;
                break;
            }
            case D3D_SB_OP_ENDIF: {
                if (if_depth > 0u) {
                    const uint32_t br_idx = if_stack[--if_depth];
                    /* Per ISA.xml:50 & capture-scale.vasm:36,136-137, BRANCHZ target is
                     * (br_idx + 1 + rel). The NOP.reconverge sits at insn_count (end of
                     * fallthrough block), so taken branch must land at insn_count + 1! */
                    const int32_t rel = (int32_t)(out_compiled->insn_count - br_idx);
                    const uint64_t old = out_compiled->insns[br_idx];
                    const uint8_t cond = (uint8_t)(old & 0xFFu);
                    const bool eq_zero = ((old >> 36) & 1ull) != 0ull;
                    out_compiled->insns[br_idx] = MaliVaEmitBranchZ(cond, rel, eq_zero, MALI_VA_FLOW_RECONVERGE);
                }
                PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_RECONVERGE));
                out_compiled->lowered_d3d_ops++;
                break;
            }
            case D3D_SB_OP_MIN: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitFMinF32(rd, s0, s1, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_MAX: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                PushInsn(out_compiled, MaliVaEmitFMaxF32(rd, s0, s1, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_MOVC: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t c  = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t t  = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                uint8_t f  = DecodeSmOperand(stream, end_op, &cur, fb_2, false);
                PushInsn(out_compiled, MaliVaEmitCSelU32(rd, 3u /* NE */, c, MALI_VA_SRC_IMM_ZERO, t, f, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_EQ:
            case D3D_SB_OP_GE:
            case D3D_SB_OP_LT: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                uint8_t s0 = DecodeSmOperand(stream, end_op, &cur, fb_0, false);
                uint8_t s1 = DecodeSmOperand(stream, end_op, &cur, fb_1, false);
                uint8_t cond = (op == D3D_SB_OP_EQ) ? 0u : ((op == D3D_SB_OP_GE) ? 2u : 4u);
                PushInsn(out_compiled, MaliVaEmitFCmpOrF32(rd, cond, s0, s1, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                vreg_cursor++;
                break;
            }
            case D3D_SB_OP_LOOP: {
                if (loop_depth < 8u) {
                    loop_start[loop_depth] = out_compiled->insn_count;
                    loop_break[loop_depth] = 0xFFFFFFFFu;
                    loop_depth++;
                }
                out_compiled->lowered_d3d_ops++;
                break;
            }
            case D3D_SB_OP_BREAK: {
                if (loop_depth > 0u)
                    loop_break[loop_depth - 1u] = out_compiled->insn_count;
                PushInsn(out_compiled, MaliVaEmitBranchZ(MALI_VA_SRC_IMM_ONES, 0, false, MALI_VA_FLOW_RECONVERGE));
                out_compiled->lowered_d3d_ops++;
                break;
            }
            case D3D_SB_OP_ENDLOOP: {
                if (loop_depth > 0u) {
                    loop_depth--;
                    const int32_t back_rel = (int32_t)loop_start[loop_depth] - (int32_t)out_compiled->insn_count - 1;
                    PushInsn(out_compiled, MaliVaEmitBranchZ(MALI_VA_SRC_IMM_ONES, back_rel, false, MALI_VA_FLOW_RECONVERGE));
                    if (loop_break[loop_depth] != 0xFFFFFFFFu) {
                        const uint32_t bi = loop_break[loop_depth];
                        const int32_t rel = (int32_t)(out_compiled->insn_count - bi);
                        out_compiled->insns[bi] = MaliVaEmitBranchZ(MALI_VA_SRC_IMM_ONES, rel, false, MALI_VA_FLOW_RECONVERGE);
                    }
                    PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_RECONVERGE));
                }
                out_compiled->lowered_d3d_ops++;
                break;
            }
            case D3D_SB_OP_SAMPLE: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, 0u, true);
                if (rd > 12u) rd = 0u; /* 4-reg RGBA staging must fit in r0..r15 */
                PushInsn(out_compiled, MaliVaEmitTexSingle2D(rd, 4u, MALI_VA_SRC_UNIFORM(2u, 0u), 0u, false, MALI_VA_FLOW_NONE));
                PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_WAIT0));
                out_compiled->lowered_d3d_ops++;
                break;
            }
            case D3D_SB_OP_LD:
            case D3D_SB_OP_LD_RAW:
            case D3D_SB_OP_LD_STRUCTURED: {
                uint8_t rd = DecodeSmOperand(stream, end_op, &cur, fb_d, true);
                PushInsn(out_compiled, MaliVaEmitMovI32(4u, MALI_VA_SRC_UNIFORM(4u, 0u), MALI_VA_FLOW_NONE));
                PushInsn(out_compiled, MaliVaEmitMovI32(5u, MALI_VA_SRC_UNIFORM(4u, 1u), MALI_VA_FLOW_NONE));
                PushInsn(out_compiled, MaliVaEmitLoadI32(rd, MALI_VA_SRC_REG_DISCARD(4u), 0, 0u, MALI_VA_FLOW_NONE));
                PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_WAIT0));
                out_compiled->lowered_d3d_ops++;
                break;
            }
            case D3D_SB_OP_STORE_UAV_TYPED:
            case D3D_SB_OP_STORE_RAW:
            case D3D_SB_OP_STORE_STRUCTURED: {
                uint8_t sr = DecodeSmOperand(stream, end_op, &cur, fb_0, true);
                PushInsn(out_compiled, MaliVaEmitMovI32(6u, MALI_VA_SRC_UNIFORM(3u, 0u), MALI_VA_FLOW_NONE));
                PushInsn(out_compiled, MaliVaEmitMovI32(7u, MALI_VA_SRC_UNIFORM(3u, 1u), MALI_VA_FLOW_NONE));
                PushInsn(out_compiled, MaliVaEmitStoreI32(sr, MALI_VA_SRC_REG_DISCARD(6u), 0, 0u, MALI_VA_FLOW_NONE));
                out_compiled->lowered_d3d_ops++;
                break;
            }
            case D3D_SB_OP_RET:
                out_compiled->lowered_d3d_ops++;
                pc = stream_dwords;
                continue;
            default:
                break;
            }
            pc += len;
        }
    } else {
        out_compiled->used_fallback_stub = true;
    }
    }

    if (out_compiled->v9_stage == MALI_V9_STAGE_FRAGMENT) {
        /* Per Mesa va_insert_flow.c:443-452: WAIT0126 before ATEST, WAIT before BLEND! */
        PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_WAIT0126));
        PushInsn(out_compiled, MaliVaEmitATest(60u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_REG(3u), MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_WAIT_ALL));
        PushInsn(out_compiled, MaliVaEmitBlend(0u, 0u, MALI_VA_SRC_REG(60u), 0u, 0u, MALI_VA_FLOW_END));
    } else if (out_compiled->v9_stage == MALI_V9_STAGE_VERTEX) {
        /* Valhall v9 IDVS Position Shader epilogue (bifrost_compile.c:1196-1206):
         * LEA_BUF_IMM.slot0 @r4:r5, r59, table:0xD(61), index:0 -> NOP.wait0 ->
         * STORE.i128.slot0.istream @r0:r1:r2:r3, r4, offset:0 -> NOP.end. */
        PushInsn(out_compiled, MaliVaEmitLeaBufImm(4u, MALI_VA_SRC_REG(59u), 0xDu, 0u, 0u, MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_WAIT0));
        PushInsn(out_compiled, MaliVaEmitStoreI128(0u, MALI_VA_SRC_REG(4u), 0, 1u /* istream */, 0u, MALI_VA_FLOW_NONE));
        PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_END));
    } else {
        PushInsn(out_compiled, MaliVaEmitNop(MALI_VA_FLOW_END));
    }

    out_compiled->validated = MaliVaValidateProgram(out_compiled->insns, out_compiled->insn_count, true);
    return out_compiled->validated;
}

bool MaliValhallUploadCompiledShader(MaliGpuBridge *bridge,
                                     const MaliValhallCompiledShader *compiled,
                                     MaliGpuBo *out_bo,
                                     uint64_t *out_spd_va,
                                     uint64_t *out_code_va)
{
    if (!bridge || !compiled || !compiled->validated || !compiled->insn_count || !out_bo)
        return false;

    const size_t code_bytes = (size_t)compiled->insn_count * sizeof(uint64_t);
    uint64_t alloc_bytes = (uint64_t)MALI_VALHALL_SHADER_BO_CODE_OFFSET + (uint64_t)code_bytes + 128ull;
    alloc_bytes = (alloc_bytes + 4095ull) & ~4095ull;
    if (alloc_bytes < 4096ull)
        alloc_bytes = 4096ull;

    memset(out_bo, 0, sizeof(*out_bo));
    if (!MaliGpuBridgeAllocBo(bridge, alloc_bytes,
                              MALI_BO_FLAG_CPU_VISIBLE | MALI_BO_FLAG_EXECUTABLE,
                              out_bo)) {
        return false;
    }

    const uint64_t spd_va  = out_bo->gpu_va + MALI_VALHALL_SHADER_BO_SPD_OFFSET;
    const uint64_t code_va = out_bo->gpu_va + MALI_VALHALL_SHADER_BO_CODE_OFFSET;

    if (out_bo->cpu_va) {
        uint8_t *base = (uint8_t *)out_bo->cpu_va;
        memset(base, 0, (size_t)alloc_bytes);

        MaliV9ShaderProgramParams sp = {0};
        sp.stage = compiled->v9_stage;
        sp.reg_alloc = compiled->use_64_regs ? MALI_V9_REG_ALLOC_64_PER_THREAD : MALI_V9_REG_ALLOC_32_PER_THREAD;
        sp.ftz_mode = MALI_V9_FTZ_DX11;
        sp.preload_mask = compiled->preload_mask;
        sp.binary_va = code_va;
        sp.requires_helper_threads = (compiled->v9_stage == MALI_V9_STAGE_FRAGMENT);

        if (!MaliV9PackShaderProgram(base + MALI_VALHALL_SHADER_BO_SPD_OFFSET, &sp)) {
            MaliGpuBridgeFreeBo(bridge, out_bo);
            return false;
        }
        memcpy(base + MALI_VALHALL_SHADER_BO_CODE_OFFSET, compiled->insns, code_bytes);
        MaliGpuBridgeMarkDirty(bridge, out_bo->handle, 0ull, alloc_bytes);
    }

    if (out_spd_va)  *out_spd_va  = spd_va;
    if (out_code_va) *out_code_va = code_va;
    return true;
}
