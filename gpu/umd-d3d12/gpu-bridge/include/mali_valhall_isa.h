/* SPDX-License-Identifier: MIT */
/*
 * mali_valhall_isa.h - Native 64-bit ARM Mali-G57 MC2 (Valhall v9) ISA encoder,
 * 32-register bank validator, and freestanding disassembler.
 *
 * Every opcode, operand encoding, and flow-control bit is derived directly from
 * Mesa panfrost/compiler/bifrost/valhall/ISA.xml + va_pack.c and bit-verified
 * against wddm/src/capture-scale.inc (silicon-tested on Mali-G57 MC2).
 */
#ifndef MALI_EXP_VALHALL_ISA_H
#define MALI_EXP_VALHALL_ISA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Valhall v9 Flow Control field (bits [62:59], ISA.xml:50) */
typedef enum MaliVaFlow {
    MALI_VA_FLOW_NONE          = 0u,
    MALI_VA_FLOW_WAIT0         = 1u,
    MALI_VA_FLOW_WAIT1         = 2u,
    MALI_VA_FLOW_WAIT01        = 3u,
    MALI_VA_FLOW_WAIT2         = 4u,
    MALI_VA_FLOW_WAIT02        = 5u,
    MALI_VA_FLOW_WAIT12        = 6u,
    MALI_VA_FLOW_WAIT012       = 7u,
    MALI_VA_FLOW_WAIT0126      = 8u,
    MALI_VA_FLOW_WAIT_ALL      = 9u,
    MALI_VA_FLOW_RECONVERGE    = 10u,
    MALI_VA_FLOW_WAIT_RESOURCE = 12u,
    MALI_VA_FLOW_DISCARD       = 13u,
    MALI_VA_FLOW_END           = 15u
} MaliVaFlow;

/* Valhall v9 8-bit source operand encoding (va_pack.c:113-143):
 *   0x00..0x3F : GPR r0..r63
 *   0x40..0x7F : GPR with discard (^r0..^r63)
 *   0x80..0xBF : Uniform FAU (uN.w0 = 0x80 + 2*N, uN.w1 = 0x81 + 2*N)
 *   0xC0..0xDF : Hardware immediate LUT (0xC0 = 0x00000000, 0xC1 = 0xFFFFFFFF, 0xD0 = 1.0f)
 *   0xE0..0xFF : FAU Special page 0/1/3 (0xF0 = blend_descriptor_0, 0xEA = atest_datum) */
#define MALI_VA_SRC_REG(r)             ((uint8_t)((r) & 0x3Fu))
#define MALI_VA_SRC_REG_DISCARD(r)     ((uint8_t)(0x40u | ((r) & 0x3Fu)))
#define MALI_VA_SRC_UNIFORM(u, w)      ((uint8_t)(0x80u | ((((u) & 0x1Fu) << 1) | ((w) & 1u))))
#define MALI_VA_SRC_IMM_ZERO           ((uint8_t)0xC0u) /* 0x00000000 */
#define MALI_VA_SRC_IMM_ONES           ((uint8_t)0xC1u) /* 0xFFFFFFFF */
#define MALI_VA_SRC_IMM_03020100       ((uint8_t)0xC8u) /* (0, 1, 2, 3) for shifts */
#define MALI_VA_SRC_IMM_0B0A0908       ((uint8_t)0xCAu) /* (8, 9, 10, 11) for shifts */
#define MALI_VA_SRC_IMM_F32_ONE        ((uint8_t)0xD0u) /* 1.0f (0x3F800000) */
#define MALI_VA_SRC_SPECIAL_ATEST      ((uint8_t)0xEAu) /* FAU page 0: atest_datum (5) */
#define MALI_VA_SRC_SPECIAL_BLEND0     ((uint8_t)0xF0u) /* FAU page 0: blend_descriptor_0 (8) */

/* Pre-verified 64-bit Valhall v9 constants matching wddm/src/capture-scale.inc */
#define MALI_VA_INSN_NOP_WAIT0         0x0800C00000000000ull
#define MALI_VA_INSN_NOP_RECONVERGE    0x5000C00000000000ull
#define MALI_VA_INSN_NOP_END           0x7800C00000000000ull

/* 32-per-thread register file validation (Shader Register Allocation = 2):
 * ONLY r0..r15 and r48..r63 exist; r16..r47 fault on Valhall v9! */
static inline bool MaliVaIsValidReg32(uint8_t r)
{
    return (r <= 15u) || (r >= 48u && r <= 63u);
}

/* 64-bit Valhall v9 instruction emitters (little-endian uint64_t words). */
uint64_t MaliVaEmitNop(MaliVaFlow flow);
uint64_t MaliVaEmitMovI32(uint8_t dst_reg, uint8_t src, MaliVaFlow flow);
uint64_t MaliVaEmitIAddU32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow);
uint64_t MaliVaEmitISubU32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow);
uint64_t MaliVaEmitIMulI32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow);
uint64_t MaliVaEmitFAddF32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow);
uint64_t MaliVaEmitFMinF32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow);
uint64_t MaliVaEmitFMaxF32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow);
uint64_t MaliVaEmitFmaF32(uint8_t dst_reg, uint8_t src0, uint8_t src1, uint8_t src2, MaliVaFlow flow);
uint64_t MaliVaEmitICmpOrU32GeM1(uint8_t dst_reg, uint8_t src0, uint8_t src1, uint8_t acc_src, MaliVaFlow flow);
uint64_t MaliVaEmitFCmpOrF32(uint8_t dst_reg, uint8_t cond, uint8_t src0, uint8_t src1, uint8_t acc_src, MaliVaFlow flow);
uint64_t MaliVaEmitCSelU32(uint8_t dst_reg, uint8_t cond, uint8_t a_src, uint8_t b_src, uint8_t true_src, uint8_t false_src, MaliVaFlow flow);
uint64_t MaliVaEmitTexSingle2D(uint8_t dst_rgba_sr, uint8_t coord_uv_sr, uint8_t image_src, uint8_t slot, bool zero_lod, MaliVaFlow flow);
uint64_t MaliVaEmitShAddXS64(uint8_t dst_lo, uint8_t src0_lo, uint8_t src1_lo, MaliVaFlow flow);
uint64_t MaliVaEmitLShiftOrI32(uint8_t dst_reg, uint8_t src0, uint8_t shift_src, uint8_t shift_byte_lane, uint8_t or_src, MaliVaFlow flow);
uint64_t MaliVaEmitLShiftAndI32(uint8_t dst_reg, uint8_t src0, uint8_t shift_src, uint8_t shift_byte_lane, uint8_t and_src, MaliVaFlow flow);
uint64_t MaliVaEmitRShiftAndI32(uint8_t dst_reg, uint8_t src0, uint8_t shift_src, uint8_t shift_byte_lane, uint8_t and_src, MaliVaFlow flow);
uint64_t MaliVaEmitLoadU8(uint8_t dst_sr, uint8_t addr_lo_src, int16_t byte_offset, uint8_t slot, MaliVaFlow flow);
uint64_t MaliVaEmitLoadI32(uint8_t dst_sr, uint8_t addr_lo_src, int16_t byte_offset, uint8_t slot, MaliVaFlow flow);
uint64_t MaliVaEmitStoreI32(uint8_t val_sr, uint8_t addr_lo_src, int16_t byte_offset, uint8_t slot, MaliVaFlow flow);
uint64_t MaliVaEmitStoreI128(uint8_t val_quad_sr, uint8_t addr_lo_src, int16_t byte_offset, uint8_t mem_access, uint8_t slot, MaliVaFlow flow);
uint64_t MaliVaEmitLeaBufImm(uint8_t dst_pair_sr, uint8_t linear_id_src, uint8_t table_idx, uint8_t buf_index, uint8_t slot, MaliVaFlow flow);
uint64_t MaliVaEmitLdAttrImmV4F32(uint8_t dst_quad_sr, uint8_t vid_src, uint8_t iid_src, uint8_t table_idx, uint8_t attr_index, uint8_t slot, MaliVaFlow flow);
uint64_t MaliVaEmitBranchZ(uint8_t cond_src, int32_t rel_insn_offset, bool eq_zero, MaliVaFlow flow);
uint64_t MaliVaEmitATest(uint8_t dst_cov_sr, uint8_t in_cov_src, uint8_t alpha_src, MaliVaFlow flow);
uint64_t MaliVaEmitBlend(uint8_t rgba_sr, uint8_t rt_index, uint8_t cov_src, uint8_t target, uint8_t slot, MaliVaFlow flow);

/* Validate an instruction stream for 32-reg bank safety and clean termination. */
bool     MaliVaValidateProgram(const uint64_t *insns, size_t count, bool mode_32_regs);

/* Freestanding disassembler (zero stdio dependency) for diagnostics and tests. */
size_t   MaliVaDisassemble(uint64_t insn, char *out_buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_VALHALL_ISA_H */
