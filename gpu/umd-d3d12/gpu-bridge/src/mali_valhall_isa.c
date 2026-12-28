/* SPDX-License-Identifier: MIT */
/*
 * mali_valhall_isa.c - Native 64-bit ARM Mali-G57 MC2 (Valhall v9) ISA encoder,
 * register-bank validator, and freestanding disassembler.
 */
#include "mali_valhall_isa.h"
#include <string.h>

static uint64_t FlowBits(MaliVaFlow flow)
{
    return ((uint64_t)flow & 0xFull) << 59;
}

static uint64_t DestBits(uint8_t dst_reg)
{
    /* Write mask = 0x3 (full 32-bit H01) in bits [47:46], reg in [45:40]. */
    return (0xC0ull | ((uint64_t)dst_reg & 0x3Full)) << 40;
}

uint64_t MaliVaEmitNop(MaliVaFlow flow)
{
    /* Opcode 0x00, placeholder dest 0xC0 at bits [47:40], flow at [62:59]. */
    return FlowBits(flow) | (0xC0ull << 40);
}

uint64_t MaliVaEmitMovI32(uint8_t dst_reg, uint8_t src, MaliVaFlow flow)
{
    /* ISA.xml MOV.i32: op=0x91 at [56:48], dest at [47:40], src0 at [7:0]. */
    return FlowBits(flow) | (0x91ull << 48) | DestBits(dst_reg) | (uint64_t)src;
}

uint64_t MaliVaEmitIAddU32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow)
{
    /* ISA.xml IADD.u32: op=0xA0 at [56:48], op2=0x00 at [23:16], dest, src1[15:8], src0[7:0]. */
    return FlowBits(flow) | (0xA0ull << 48) | DestBits(dst_reg) |
           ((uint64_t)src1 << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitISubU32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow)
{
    /* ISA.xml ISUB.u32: op=0xA0 at [56:48], op2=0x01 at [23:16]. */
    return FlowBits(flow) | (0xA0ull << 48) | DestBits(dst_reg) |
           (0x01ull << 16) | ((uint64_t)src1 << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitIMulI32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow)
{
    /* ISA.xml IMUL.i32: op=0xA0 at [56:48], op2=0x0A at [23:16]. */
    return FlowBits(flow) | (0xA0ull << 48) | DestBits(dst_reg) |
           (0x0Aull << 16) | ((uint64_t)src1 << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitFAddF32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow)
{
    /* ISA.xml:2361 FADD.f32: op=0xA4 at [56:48], op2=0x0 at [19:16]. */
    return FlowBits(flow) | (0xA4ull << 48) | DestBits(dst_reg) |
           ((uint64_t)src1 << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitFMinF32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow)
{
    /* ISA.xml:2382 FMIN.f32: op=0xA4 at [56:48], op2=0x2 at [19:16]. */
    return FlowBits(flow) | (0xA4ull << 48) | DestBits(dst_reg) |
           (0x2ull << 16) | ((uint64_t)src1 << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitFMaxF32(uint8_t dst_reg, uint8_t src0, uint8_t src1, MaliVaFlow flow)
{
    /* ISA.xml:2401 FMAX.f32: op=0xA4 at [56:48], op2=0x3 at [19:16]. */
    return FlowBits(flow) | (0xA4ull << 48) | DestBits(dst_reg) |
           (0x3ull << 16) | ((uint64_t)src1 << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitFmaF32(uint8_t dst_reg, uint8_t src0, uint8_t src1, uint8_t src2, MaliVaFlow flow)
{
    /* ISA.xml:2830 FMA.f32: op=0xB2 at [56:48], src2[23:16], src1[15:8], src0[7:0]. */
    return FlowBits(flow) | (0xB2ull << 48) | DestBits(dst_reg) |
           ((uint64_t)src2 << 16) | ((uint64_t)src1 << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitICmpOrU32GeM1(uint8_t dst_reg, uint8_t src0, uint8_t src1, uint8_t acc_src, MaliVaFlow flow)
{
    /* Bit-exact verified against capture-scale.inc:1 (`0x00F0C00280C08A3CULL`):
     * op=0xF0[56:48], dest[47:40], cond=GE(2)[34:32], result=m1(2)[31:30],
     * src2(acc)[23:16], src1[15:8], src0[7:0]. */
    return FlowBits(flow) | (0xF0ull << 48) | DestBits(dst_reg) |
           (2ull << 32) | (2ull << 30) |
           ((uint64_t)acc_src << 16) | ((uint64_t)src1 << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitFCmpOrF32(uint8_t dst_reg, uint8_t cond, uint8_t src0, uint8_t src1, uint8_t acc_src, MaliVaFlow flow)
{
    /* ISA.xml:3355 FCMP_OR.f32: op=0xF4[56:48], dest[47:40], cond[34:32], result=m1(2)[31:30],
     * op2=0[25:24], src2(acc)[23:16], src1[15:8], src0[7:0]. */
    return FlowBits(flow) | (0xF4ull << 48) | DestBits(dst_reg) |
           (((uint64_t)cond & 7ull) << 32) | (2ull << 30) |
           ((uint64_t)acc_src << 16) | ((uint64_t)src1 << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitCSelU32(uint8_t dst_reg, uint8_t cond, uint8_t a_src, uint8_t b_src, uint8_t true_src, uint8_t false_src, MaliVaFlow flow)
{
    /* Bit-exact verified against capture-scale.inc:17 (`0x0150CA024A069606ULL`):
     * op=0x150[56:48], dest[47:40], cond[34:32], false_src[31:24], true_src[23:16], b[15:8], a[7:0]. */
    return FlowBits(flow) | (0x150ull << 48) | DestBits(dst_reg) |
           (((uint64_t)cond & 7ull) << 32) |
           ((uint64_t)false_src << 24) | ((uint64_t)true_src << 16) |
           ((uint64_t)b_src << 8) | (uint64_t)a_src;
}

uint64_t MaliVaEmitTexSingle2D(uint8_t dst_rgba_sr, uint8_t coord_uv_sr, uint8_t image_src, uint8_t slot, bool zero_lod, MaliVaFlow flow)
{
    /* Verified against ISA.xml:3700 & va_pack.c:860-875,1028-1075 (BI_OPCODE_TEX_SINGLE):
     * op=0x128[56:48], reg_width_32=1[46], sr_read(uv)[45:40], sr_write_count=3(4 regs)[38:36],
     * sr_read_count=2(u,v)[35:33], slot[32:30], dim=2(2D)[29:28], write_mask=0xF(RGBA)[25:22],
     * sr_write(rgba)[21:16], lod_mode(1=zero,0=computed)[15:13], image_handle_src[7:0]. */
    return FlowBits(flow) | (0x128ull << 48) |
           (1ull << 46) |
           (((uint64_t)coord_uv_sr & 0x3Full) << 40) |
           (3ull << 36) |
           (2ull << 33) |
           (((uint64_t)slot & 7ull) << 30) |
           (2ull << 28) |
           (0xFull << 22) |
           (((uint64_t)dst_rgba_sr & 0x3Full) << 16) |
           ((zero_lod ? 1ull : 0ull) << 13) |
           (uint64_t)image_src;
}

uint64_t MaliVaEmitShAddXS64(uint8_t dst_lo, uint8_t src0_lo, uint8_t src1_lo, MaliVaFlow flow)
{
    /* Bit-exact verified against capture-scale.inc:6 (`0x01ABC20000074442ULL`):
     * op=0x1AB[56:48], dest_lo[47:40], op2/shift0=0x07[23:16], src1_lo[15:8], src0_lo[7:0]. */
    return FlowBits(flow) | (0x1ABull << 48) | DestBits(dst_lo) |
           (0x07ull << 16) | ((uint64_t)src1_lo << 8) | (uint64_t)src0_lo;
}

uint64_t MaliVaEmitLShiftOrI32(uint8_t dst_reg, uint8_t src0, uint8_t shift_src, uint8_t shift_byte_lane, uint8_t or_src, MaliVaFlow flow)
{
    /* Bit-exact verified against capture-scale.inc:3 (`0x00B4C40119C0C83CULL` for b22,
     * and `0x00B4C4011147C046ULL` for b00):
     * op=0xB4[56:48], op2=0x111 at bit 24 (bit32=1, bit28=1, bit24=1), lane[27:26]=(lane&3)*4?
     * Check: b00 -> byte3=0x11, b22 -> byte3=0x19 (0x11 | (2 << 2) -> bit27..26 = lane!). */
    return FlowBits(flow) | (0xB4ull << 48) | DestBits(dst_reg) |
           (0x01ull << 32) | (0x11ull << 24) |
           (((uint64_t)(shift_byte_lane & 3u)) << 26) |
           ((uint64_t)or_src << 16) | ((uint64_t)shift_src << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitLShiftAndI32(uint8_t dst_reg, uint8_t src0, uint8_t shift_src, uint8_t shift_byte_lane, uint8_t and_src, MaliVaFlow flow)
{
    /* Bit-exact verified against capture-scale.inc:40 (`0x00B4C0011032C00EULL`):
     * op=0xB4[56:48], op2=0x110 at bit 24 (byte4=0x01, byte3=0x10), lane[27:26]. */
    return FlowBits(flow) | (0xB4ull << 48) | DestBits(dst_reg) |
           (0x01ull << 32) | (0x10ull << 24) |
           (((uint64_t)(shift_byte_lane & 3u)) << 26) |
           ((uint64_t)and_src << 16) | ((uint64_t)shift_src << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitRShiftAndI32(uint8_t dst_reg, uint8_t src0, uint8_t shift_src, uint8_t shift_byte_lane, uint8_t and_src, MaliVaFlow flow)
{
    /* Bit-exact verified against capture-scale.inc:43 (`0x00B4C6001032CA40ULL`):
     * op=0xB4[56:48], op2=0x010 at bit 24 (byte4=0x00, byte3=0x10), lane[27:26]. */
    return FlowBits(flow) | (0xB4ull << 48) | DestBits(dst_reg) |
           (0x10ull << 24) |
           (((uint64_t)(shift_byte_lane & 3u)) << 26) |
           ((uint64_t)and_src << 16) | ((uint64_t)shift_src << 8) | (uint64_t)src0;
}

uint64_t MaliVaEmitLoadU8(uint8_t dst_sr, uint8_t addr_lo_src, int16_t byte_offset, uint8_t slot, MaliVaFlow flow)
{
    /* Verified against va_pack.c:748-765 (BI_OPCODE_LOAD_I8):
     * op=0x60[56:48], sr_control=2[47:46], sr=dst_sr[45:40], unsigned=1[39],
     * load_lane_8_bit=0(B0)[38:36], sr_count=1[35:33], slot[32:30], mem_size=0(8b)[29:27]. */
    uint16_t off_u16 = (uint16_t)byte_offset;
    return FlowBits(flow) |
           (0x60ull << 48) |
           (2ull << 46) |
           (((uint64_t)dst_sr & 0x3Full) << 40) |
           (1ull << 39) |
           (1ull << 33) |
           (((uint64_t)slot & 7ull) << 30) |
           ((uint64_t)off_u16 << 8) |
           (uint64_t)addr_lo_src;
}

uint64_t MaliVaEmitLoadI32(uint8_t dst_sr, uint8_t addr_lo_src, int16_t byte_offset, uint8_t slot, MaliVaFlow flow)
{
    /* Verified bit-for-bit against capture-scale.inc:25 (`0x00608E8218000040ULL`):
     * op=0x60[56:48], sr_control=2[47:46], sr=dst_sr[45:40], unsigned=1[39],
     * sr_count=1[35:33], slot[32:30], mem_size=3(32b)[29:27], offset[23:8], addr[7:0]. */
    uint16_t off_u16 = (uint16_t)byte_offset;
    return FlowBits(flow) |
           (0x60ull << 48) |
           (2ull << 46) |
           (((uint64_t)dst_sr & 0x3Full) << 40) |
           (1ull << 39) |
           (1ull << 33) |
           (((uint64_t)slot & 7ull) << 30) |
           (3ull << 27) |
           ((uint64_t)off_u16 << 8) |
           (uint64_t)addr_lo_src;
}

uint64_t MaliVaEmitStoreI32(uint8_t val_sr, uint8_t addr_lo_src, int16_t byte_offset, uint8_t slot, MaliVaFlow flow)
{
    /* Verified bit-for-bit against capture-scale.inc:63 (`0x0061440218000042ULL`):
     * op=0x61[56:48], sr_control=1[47:46], sr=val_sr[45:40], sr_count=1[35:33],
     * slot[32:30], mem_size=3(32b)[29:27], offset[23:8], addr[7:0]. */
    uint16_t off_u16 = (uint16_t)byte_offset;
    return FlowBits(flow) |
           (0x61ull << 48) |
           (1ull << 46) |
           (((uint64_t)val_sr & 0x3Full) << 40) |
           (1ull << 33) |
           (((uint64_t)slot & 7ull) << 30) |
           (3ull << 27) |
           ((uint64_t)off_u16 << 8) |
           (uint64_t)addr_lo_src;
}

uint64_t MaliVaEmitStoreI128(uint8_t val_quad_sr, uint8_t addr_lo_src, int16_t byte_offset, uint8_t mem_access, uint8_t slot, MaliVaFlow flow)
{
    /* Verified bit-exact via Mesa valhall/asm.py:
     * STORE.i128.slot0.istream @r0:r1:r2:r3, r4, offset:0 -> 0x0061400839000004ULL.
     * op=0x61[56:48], sr_control=1(read)[47:46], sr[45:40], sr_count=4[35:33],
     * slot[32:30], mem_size=7(128b)[29:27], mem_access(0=none,1=istream,2=estream)[25:24],
     * offset[23:8], addr_lo_src[7:0]. */
    uint16_t off_u16 = (uint16_t)byte_offset;
    return FlowBits(flow) |
           (0x61ull << 48) |
           (1ull << 46) |
           (((uint64_t)val_quad_sr & 0x3Full) << 40) |
           (4ull << 33) |
           (((uint64_t)slot & 7ull) << 30) |
           (7ull << 27) |
           (((uint64_t)mem_access & 3ull) << 24) |
           ((uint64_t)off_u16 << 8) |
           (uint64_t)addr_lo_src;
}

uint64_t MaliVaEmitLeaBufImm(uint8_t dst_pair_sr, uint8_t linear_id_src, uint8_t table_idx, uint8_t buf_index, uint8_t slot, MaliVaFlow flow)
{
    /* Verified bit-exact via Mesa valhall/asm.py:
     * LEA_BUF_IMM.slot0 @r4:r5, r59, table:0xD, index:0x0 -> 0x005E840400000D3BULL.
     * op=0x5E[56:48], sr_control=2(write)[47:46], sr[45:40], sr_count=2[35:33],
     * slot[32:30], index[19:12], table[11:8], src0(linear_id)[7:0]. */
    return FlowBits(flow) |
           (0x5Eull << 48) |
           (2ull << 46) |
           (((uint64_t)dst_pair_sr & 0x3Full) << 40) |
           (2ull << 33) |
           (((uint64_t)slot & 7ull) << 30) |
           (((uint64_t)buf_index & 0xFFull) << 12) |
           (((uint64_t)table_idx & 0xFull) << 8) |
           (uint64_t)linear_id_src;
}

uint64_t MaliVaEmitLdAttrImmV4F32(uint8_t dst_quad_sr, uint8_t vid_src, uint8_t iid_src, uint8_t table_idx, uint8_t attr_index, uint8_t slot, MaliVaFlow flow)
{
    /* Verified bit-exact via Mesa valhall/asm.py:
     * LD_ATTR_IMM.slot0.v4.f32 @r8:r9:r10:r11, r60, r61, index:0x1, table:0x0 -> 0x0066880832103D3CULL.
     * op=0x66[56:48], sr_control=2(write)[47:46], sr[45:40], sr_count=4[35:33],
     * slot[32:30], vecsize=3(v4)[29:28], regfmt=2(f32)[27:24],
     * attr_index[23:20], table[19:16], src1(instance_id)[15:8], src0(vertex_id)[7:0]. */
    return FlowBits(flow) |
           (0x66ull << 48) |
           (2ull << 46) |
           (((uint64_t)dst_quad_sr & 0x3Full) << 40) |
           (4ull << 33) |
           (((uint64_t)slot & 7ull) << 30) |
           (3ull << 28) |
           (2ull << 24) |
           (((uint64_t)attr_index & 0xFull) << 20) |
           (((uint64_t)table_idx & 0xFull) << 16) |
           ((uint64_t)iid_src << 8) |
           (uint64_t)vid_src;
}

uint64_t MaliVaEmitBranchZ(uint8_t cond_src, int32_t rel_insn_offset, bool eq_zero, MaliVaFlow flow)
{
    /* Verified bit-for-bit against capture-scale.inc:1-2 (`0x501FC00000005C40ULL`):
     * op=0x1F[56:48], placeholder dest=0xC0[47:40], eq[36], offset[34:8], src0[7:0]. */
    uint64_t off27 = ((uint64_t)(int64_t)rel_insn_offset) & 0x07FFFFFFull;
    return FlowBits(flow) |
           (0x1Full << 48) |
           (0xC0ull << 40) |
           (eq_zero ? (1ull << 36) : 0ull) |
           (off27 << 8) |
           (uint64_t)cond_src;
}

uint64_t MaliVaEmitATest(uint8_t dst_cov_sr, uint8_t in_cov_src, uint8_t alpha_src, MaliVaFlow flow)
{
    /* ISA.xml:1774 ATEST: op=0x7D[56:48], sr_control=2(write)[47:46], sr[45:40],
     * sr_count=1[35:33], src2=atest_datum(0xEA)[23:16], src1=alpha[15:8], src0=cov[7:0]. */
    return FlowBits(flow) |
           (0x7Dull << 48) |
           (2ull << 46) |
           (((uint64_t)dst_cov_sr & 0x3Full) << 40) |
           (1ull << 33) |
           ((uint64_t)MALI_VA_SRC_SPECIAL_ATEST << 16) |
           ((uint64_t)alpha_src << 8) |
           (uint64_t)in_cov_src;
}

uint64_t MaliVaEmitBlend(uint8_t rgba_sr, uint8_t rt_index, uint8_t cov_src, uint8_t target, uint8_t slot, MaliVaFlow flow)
{
    /* ISA.xml:1735 BLEND: op=0x7F[56:48], sr_control=1(read)[47:46], sr=rgba_sr[45:40],
     * sr_count=4[35:33], slot[32:30], vecsize=3(v4)[29:28], regfmt=2(F32)[27:24],
     * src1=cov_src[23:16], target[15:8], src0=blend_descriptor_rt[7:0]. */
    uint8_t blend_fau = (uint8_t)(MALI_VA_SRC_SPECIAL_BLEND0 + ((rt_index & 7u) << 1));
    return FlowBits(flow) |
           (0x7Full << 48) |
           (1ull << 46) |
           (((uint64_t)rgba_sr & 0x3Full) << 40) |
           (4ull << 33) |
           (((uint64_t)slot & 7ull) << 30) |
           (3ull << 28) |
           (2ull << 24) |
           ((uint64_t)cov_src << 16) |
           ((uint64_t)target << 8) |
           (uint64_t)blend_fau;
}

static bool CheckSrc32(uint8_t src)
{
    if ((src & 0x80u) != 0u)
        return true; /* Uniform / immediate / special FAU */
    return MaliVaIsValidReg32((uint8_t)(src & 0x3Fu));
}

bool MaliVaValidateProgram(const uint64_t *insns, size_t count, bool mode_32_regs)
{
    if (!insns || count == 0u)
        return false;

    bool has_end = false;
    for (size_t i = 0u; i < count; ++i) {
        const uint64_t w = insns[i];
        const uint32_t op = (uint32_t)((w >> 48) & 0x1FFu);
        const uint32_t flow = (uint32_t)((w >> 59) & 0xFu);
        if (flow == (uint32_t)MALI_VA_FLOW_END)
            has_end = true;

        if (!mode_32_regs)
            continue;

        if (op == 0x91u || op == 0xA0u || op == 0xA4u || op == 0xB2u || op == 0xB4u || op == 0xF0u || op == 0xF4u || op == 0x150u) {
            uint8_t dst = (uint8_t)((w >> 40) & 0x3Fu);
            if (!MaliVaIsValidReg32(dst))
                return false;
            if (!CheckSrc32((uint8_t)(w & 0xFFu)))
                return false;
            if (op != 0x91u && !CheckSrc32((uint8_t)((w >> 8) & 0xFFu)))
                return false;
            if ((op == 0xB2u || op == 0xB4u || op == 0xF0u || op == 0xF4u || op == 0x150u) && !CheckSrc32((uint8_t)((w >> 16) & 0xFFu)))
                return false;
            if (op == 0x150u && !CheckSrc32((uint8_t)((w >> 24) & 0xFFu)))
                return false;
        } else if (op == 0x128u) {
            uint8_t sr_r = (uint8_t)((w >> 40) & 0x3Fu);
            uint8_t sr_w = (uint8_t)((w >> 16) & 0x3Fu);
            if (!MaliVaIsValidReg32(sr_r) || !MaliVaIsValidReg32((uint8_t)(sr_r + 1u)) ||
                !MaliVaIsValidReg32(sr_w) || !MaliVaIsValidReg32((uint8_t)(sr_w + 3u)))
                return false;
        } else if (op == 0x1ABu) {
            uint8_t dst = (uint8_t)((w >> 40) & 0x3Fu);
            uint8_t s0  = (uint8_t)(w & 0x3Fu);
            uint8_t s1  = (uint8_t)((w >> 8) & 0x3Fu);
            if (!MaliVaIsValidReg32(dst) || !MaliVaIsValidReg32((uint8_t)(dst + 1u)) ||
                !MaliVaIsValidReg32(s0)  || !MaliVaIsValidReg32((uint8_t)(s0 + 1u)) ||
                !MaliVaIsValidReg32(s1)  || !MaliVaIsValidReg32((uint8_t)(s1 + 1u)))
                return false;
        } else if (op == 0x5Eu) {
            uint8_t sr = (uint8_t)((w >> 40) & 0x3Fu);
            if (!MaliVaIsValidReg32(sr) || !MaliVaIsValidReg32((uint8_t)(sr + 1u)) ||
                !CheckSrc32((uint8_t)(w & 0xFFu)))
                return false;
        } else if (op == 0x66u) {
            uint8_t sr = (uint8_t)((w >> 40) & 0x3Fu);
            if (!MaliVaIsValidReg32(sr) || !MaliVaIsValidReg32((uint8_t)(sr + 3u)) ||
                !CheckSrc32((uint8_t)(w & 0xFFu)) || !CheckSrc32((uint8_t)((w >> 8) & 0xFFu)))
                return false;
        } else if (op == 0x60u || op == 0x61u) {
            uint8_t sr = (uint8_t)((w >> 40) & 0x3Fu);
            uint8_t sr_cnt = (uint8_t)((w >> 33) & 7u);
            uint8_t addr = (uint8_t)(w & 0x3Fu);
            if (!MaliVaIsValidReg32(sr) || !MaliVaIsValidReg32(addr) || !MaliVaIsValidReg32((uint8_t)(addr + 1u)))
                return false;
            if (sr_cnt > 1u && !MaliVaIsValidReg32((uint8_t)(sr + sr_cnt - 1u)))
                return false;
        } else if (op == 0x7Fu) {
            uint8_t sr = (uint8_t)((w >> 40) & 0x3Fu);
            if (!MaliVaIsValidReg32(sr) || !MaliVaIsValidReg32((uint8_t)(sr + 3u)))
                return false;
        }
    }
    return has_end;
}

/* --- Freestanding string helpers (zero stdio import on ARM64) --- */

static size_t AppendStr(char *buf, size_t cap, size_t pos, const char *s)
{
    while (s && *s && pos + 1u < cap)
        buf[pos++] = *s++;
    if (cap > 0u)
        buf[pos] = '\0';
    return pos;
}

static size_t AppendU32(char *buf, size_t cap, size_t pos, uint32_t v)
{
    char tmp[16];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v > 0u && n < sizeof(tmp));
    while (n > 0u && pos + 1u < cap)
        buf[pos++] = tmp[--n];
    if (cap > 0u)
        buf[pos] = '\0';
    return pos;
}

static size_t AppendSrc(char *buf, size_t cap, size_t pos, uint8_t src)
{
    if (src < 0x40u) {
        pos = AppendStr(buf, cap, pos, "r");
        return AppendU32(buf, cap, pos, src);
    }
    if (src < 0x80u) {
        pos = AppendStr(buf, cap, pos, "^r");
        return AppendU32(buf, cap, pos, (uint32_t)(src & 0x3Fu));
    }
    if (src < 0xC0u) {
        uint32_t idx = (uint32_t)(src & 0x3Fu);
        pos = AppendStr(buf, cap, pos, "u");
        pos = AppendU32(buf, cap, pos, idx >> 1);
        pos = AppendStr(buf, cap, pos, (idx & 1u) ? ".w1" : ".w0");
        return pos;
    }
    if (src == MALI_VA_SRC_IMM_ZERO)    return AppendStr(buf, cap, pos, "0x0");
    if (src == MALI_VA_SRC_IMM_F32_ONE) return AppendStr(buf, cap, pos, "1.0f");
    if (src == MALI_VA_SRC_SPECIAL_ATEST)  return AppendStr(buf, cap, pos, "atest_datum");
    if (src >= MALI_VA_SRC_SPECIAL_BLEND0) {
        pos = AppendStr(buf, cap, pos, "blend_desc_");
        return AppendU32(buf, cap, pos, (uint32_t)((src - MALI_VA_SRC_SPECIAL_BLEND0) >> 1));
    }
    pos = AppendStr(buf, cap, pos, "imm");
    return AppendU32(buf, cap, pos, (uint32_t)(src & 0x3Fu));
}

size_t MaliVaDisassemble(uint64_t insn, char *out_buf, size_t cap)
{
    if (!out_buf || cap == 0u)
        return 0u;
    out_buf[0] = '\0';
    size_t p = 0u;

    const uint32_t op = (uint32_t)((insn >> 48) & 0x1FFu);
    const uint32_t op2 = (uint32_t)((insn >> 16) & 0xFFu);
    const uint32_t flow = (uint32_t)((insn >> 59) & 0xFu);
    const uint8_t dst = (uint8_t)((insn >> 40) & 0x3Fu);
    const uint8_t s0 = (uint8_t)(insn & 0xFFu);
    const uint8_t s1 = (uint8_t)((insn >> 8) & 0xFFu);
    const uint8_t s2 = (uint8_t)((insn >> 16) & 0xFFu);

    switch (op) {
    case 0x00u: p = AppendStr(out_buf, cap, p, "NOP"); break;
    case 0x1Fu: p = AppendStr(out_buf, cap, p, "BRANCHZ"); break;
    case 0x5Eu: p = AppendStr(out_buf, cap, p, "LEA_BUF_IMM"); break;
    case 0x60u: p = AppendStr(out_buf, cap, p, "LOAD"); break;
    case 0x61u: p = AppendStr(out_buf, cap, p, (((insn >> 27) & 7ull) == 7ull) ? "STORE.i128" : "STORE.i32"); break;
    case 0x66u: p = AppendStr(out_buf, cap, p, "LD_ATTR_IMM"); break;
    case 0x7Du: p = AppendStr(out_buf, cap, p, "ATEST"); break;
    case 0x7Fu: p = AppendStr(out_buf, cap, p, "BLEND"); break;
    case 0x91u: p = AppendStr(out_buf, cap, p, "MOV.i32"); break;
    case 0xA0u:
        if (op2 == 0x00u)      p = AppendStr(out_buf, cap, p, "IADD.u32");
        else if (op2 == 0x01u) p = AppendStr(out_buf, cap, p, "ISUB.u32");
        else if (op2 == 0x0Au) p = AppendStr(out_buf, cap, p, "IMUL.i32");
        else                   p = AppendStr(out_buf, cap, p, "IALU.u32");
        break;
    case 0xA4u:
        if ((op2 & 0xFu) == 0x2u)      p = AppendStr(out_buf, cap, p, "FMIN.f32");
        else if ((op2 & 0xFu) == 0x3u) p = AppendStr(out_buf, cap, p, "FMAX.f32");
        else                           p = AppendStr(out_buf, cap, p, "FADD.f32");
        break;
    case 0xB2u:  p = AppendStr(out_buf, cap, p, "FMA.f32"); break;
    case 0xB4u:  p = AppendStr(out_buf, cap, p, "SHIFT_BIT.i32"); break;
    case 0xF0u:  p = AppendStr(out_buf, cap, p, "ICMP_OR.u32"); break;
    case 0xF4u:  p = AppendStr(out_buf, cap, p, "FCMP_OR.f32"); break;
    case 0x128u: p = AppendStr(out_buf, cap, p, "TEX_SINGLE.2d"); break;
    case 0x150u: p = AppendStr(out_buf, cap, p, "CSEL.u32"); break;
    case 0x1ABu: p = AppendStr(out_buf, cap, p, "SHADDX.s64"); break;
    default:    p = AppendStr(out_buf, cap, p, "OP"); break;
    }

    if (flow == MALI_VA_FLOW_END)             p = AppendStr(out_buf, cap, p, ".end");
    else if (flow == MALI_VA_FLOW_RECONVERGE) p = AppendStr(out_buf, cap, p, ".reconverge");
    else if (flow == MALI_VA_FLOW_WAIT0)      p = AppendStr(out_buf, cap, p, ".wait0");
    else if (flow == MALI_VA_FLOW_WAIT0126)   p = AppendStr(out_buf, cap, p, ".wait0126");

    if (op == 0x91u) {
        p = AppendStr(out_buf, cap, p, " r");
        p = AppendU32(out_buf, cap, p, dst);
        p = AppendStr(out_buf, cap, p, ", ");
        p = AppendSrc(out_buf, cap, p, s0);
    } else if (op == 0xA0u || op == 0xA4u) {
        p = AppendStr(out_buf, cap, p, " r");
        p = AppendU32(out_buf, cap, p, dst);
        p = AppendStr(out_buf, cap, p, ", ");
        p = AppendSrc(out_buf, cap, p, s0);
        p = AppendStr(out_buf, cap, p, ", ");
        p = AppendSrc(out_buf, cap, p, s1);
    } else if (op == 0xB2u) {
        p = AppendStr(out_buf, cap, p, " r");
        p = AppendU32(out_buf, cap, p, dst);
        p = AppendStr(out_buf, cap, p, ", ");
        p = AppendSrc(out_buf, cap, p, s0);
        p = AppendStr(out_buf, cap, p, ", ");
        p = AppendSrc(out_buf, cap, p, s1);
        p = AppendStr(out_buf, cap, p, ", ");
        p = AppendSrc(out_buf, cap, p, s2);
    } else if (op == 0x60u || op == 0x61u) {
        p = AppendStr(out_buf, cap, p, " @r");
        p = AppendU32(out_buf, cap, p, dst);
        p = AppendStr(out_buf, cap, p, ", [");
        p = AppendSrc(out_buf, cap, p, s0);
        p = AppendStr(out_buf, cap, p, "]");
    } else if (op == 0x7Fu) {
        p = AppendStr(out_buf, cap, p, " @r");
        p = AppendU32(out_buf, cap, p, dst);
        p = AppendStr(out_buf, cap, p, "..r");
        p = AppendU32(out_buf, cap, p, (uint32_t)(dst + 3u));
        p = AppendStr(out_buf, cap, p, ", ");
        p = AppendSrc(out_buf, cap, p, s0);
    }
    return p;
}
