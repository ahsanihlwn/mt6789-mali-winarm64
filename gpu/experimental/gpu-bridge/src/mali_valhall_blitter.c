/* SPDX-License-Identifier: MIT */
/*
 * mali_valhall_blitter.c - Native 64-bit Valhall v9 GPU Compute Blitter.
 *
 * Kernels uploaded once per device into MALI_BO_FLAG_EXECUTABLE (4 KiB):
 *   +0x000: SPD_FILL32 (32B) | +0x020: SPD_COPY32 (32B) | +0x040: SPD_FILL2D (32B) | +0x060: SPD_COPY2D (32B)
 *   +0x100: CODE_FILL32 (10 insns = 80B)
 *   +0x200: CODE_COPY32 (14 insns = 112B)
 *   +0x300: CODE_FILL2D (12 insns = 96B)
 *   +0x400: CODE_COPY2D (19 insns = 152B)
 *   +0x800: Thread local scratch (2 KiB)
 *
 * Every instruction encoding, reconvergence target, and FAU slot (u3=DstVa,
 * u4=SrcVa, u5..u6=params, job[17]=7, WG_X=32) matches silicon-tested
 * wddm/src/PresentCopyJob.c, present-copy.vasm & capture-scale.inc.
 */
#include "mali_valhall_blitter.h"
#include "mali_valhall_jm.h"
#include <string.h>

#define BLT_OFF_SPD_FILL32   0x000u
#define BLT_OFF_SPD_COPY32   0x020u
#define BLT_OFF_SPD_FILL2D   0x040u
#define BLT_OFF_SPD_COPY2D   0x060u
#define BLT_OFF_SPD_NV12     0x080u
#define BLT_OFF_CODE_FILL32  0x100u
#define BLT_OFF_CODE_COPY32  0x200u
#define BLT_OFF_CODE_FILL2D  0x300u
#define BLT_OFF_CODE_COPY2D  0x400u
#define BLT_OFF_CODE_NV12    0x580u
#define BLT_OFF_TLS_SCRATCH  0x800u
#define BLT_KERNEL_BO_BYTES  4096ull
#define BLT_RING_BO_BYTES    (64ull * 1024ull)
#define BLT_TILER_HEAP_BYTES (256u * 1024u)
#define BLT_POLY_LIST_BYTES  (64u * 1024u)
#define BLT_TILER_BO_BYTES   ((uint64_t)BLT_TILER_HEAP_BYTES + (uint64_t)BLT_POLY_LIST_BYTES)

static void WrU32(uint8_t *p, uint32_t word_idx, uint32_t v)
{
    memcpy(p + (size_t)word_idx * 4u, &v, sizeof(v));
}

static void WrU64(uint8_t *p, uint32_t word_idx, uint64_t v)
{
    WrU32(p, word_idx, (uint32_t)(v & 0xFFFFFFFFull));
    WrU32(p, word_idx + 1u, (uint32_t)(v >> 32));
}

/* Kernel 1: FILL32_1D — u3=DstVa, u5.w0=DwordCount, u5.w1=FillVal32
 * Matches wddm/src/present-copy.vasm: BRANCHZ.reconverge offset:7 jumps directly to idx 9 (NOP.end). */
static size_t BuildKernelFill32(uint64_t *out)
{
    size_t n = 0u;
    out[n++] = MaliVaEmitICmpOrU32GeM1(0u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_UNIFORM(5u, 0u), MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitBranchZ(MALI_VA_SRC_REG_DISCARD(0u), 7, false, MALI_VA_FLOW_RECONVERGE);
    out[n++] = MaliVaEmitLShiftOrI32(4u, MALI_VA_SRC_REG_DISCARD(60u), MALI_VA_SRC_IMM_03020100, 2u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(5u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(2u, MALI_VA_SRC_UNIFORM(3u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(3u, MALI_VA_SRC_UNIFORM(3u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitShAddXS64(2u, MALI_VA_SRC_REG_DISCARD(2u), MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(4u, MALI_VA_SRC_UNIFORM(5u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitStoreI32(4u, MALI_VA_SRC_REG_DISCARD(2u), 0, 0u, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitNop(MALI_VA_FLOW_END);
    return n; /* 10 insns (1 + 1 + 7 = 9 = NOP.end) */
}

/* Kernel 2: COPY32_1D — u3=DstVa, u4=SrcVa, u5.w0=DwordCount (pipelined load latency hiding) */
static size_t BuildKernelCopy32(uint64_t *out)
{
    size_t n = 0u;
    out[n++] = MaliVaEmitICmpOrU32GeM1(0u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_UNIFORM(5u, 0u), MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitBranchZ(MALI_VA_SRC_REG_DISCARD(0u), 11, false, MALI_VA_FLOW_RECONVERGE);
    out[n++] = MaliVaEmitLShiftOrI32(4u, MALI_VA_SRC_REG_DISCARD(60u), MALI_VA_SRC_IMM_03020100, 2u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(5u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(0u, MALI_VA_SRC_UNIFORM(4u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(1u, MALI_VA_SRC_UNIFORM(4u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitShAddXS64(0u, MALI_VA_SRC_REG_DISCARD(0u), MALI_VA_SRC_REG(4u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitLoadI32(6u, MALI_VA_SRC_REG_DISCARD(0u), 0, 0u, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(2u, MALI_VA_SRC_UNIFORM(3u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(3u, MALI_VA_SRC_UNIFORM(3u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitShAddXS64(2u, MALI_VA_SRC_REG_DISCARD(2u), MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitNop(MALI_VA_FLOW_WAIT0);
    out[n++] = MaliVaEmitStoreI32(6u, MALI_VA_SRC_REG_DISCARD(2u), 0, 0u, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitNop(MALI_VA_FLOW_END);
    return n; /* 14 insns (1 + 1 + 11 = 13 = NOP.end) */
}

/* Kernel 3: FILL2D_32BPP — u3=DstVa, u5.w0=WidthPx, u5.w1=DstRowPitch, u6.w0=FillVal32 */
static size_t BuildKernelFill2D(uint64_t *out)
{
    size_t n = 0u;
    out[n++] = MaliVaEmitICmpOrU32GeM1(0u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_UNIFORM(5u, 0u), MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitBranchZ(MALI_VA_SRC_REG_DISCARD(0u), 9, false, MALI_VA_FLOW_RECONVERGE);
    out[n++] = MaliVaEmitIMulI32(2u, MALI_VA_SRC_REG_DISCARD(61u), MALI_VA_SRC_UNIFORM(5u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitLShiftOrI32(4u, MALI_VA_SRC_REG_DISCARD(60u), MALI_VA_SRC_IMM_03020100, 2u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitIAddU32(4u, MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_SRC_REG_DISCARD(2u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(5u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(2u, MALI_VA_SRC_UNIFORM(3u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(3u, MALI_VA_SRC_UNIFORM(3u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitShAddXS64(2u, MALI_VA_SRC_REG_DISCARD(2u), MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(4u, MALI_VA_SRC_UNIFORM(6u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitStoreI32(4u, MALI_VA_SRC_REG_DISCARD(2u), 0, 0u, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitNop(MALI_VA_FLOW_END);
    return n; /* 12 insns (1 + 1 + 9 = 11 = NOP.end) */
}

/* Kernel 4: COPY2D_32BPP — u3=DstVa, u4=SrcVa, u5.w0=WidthPx, u5.w1=DstPitch, u6.w0=SrcPitch */
static size_t BuildKernelCopy2D(uint64_t *out)
{
    size_t n = 0u;
    out[n++] = MaliVaEmitICmpOrU32GeM1(0u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_UNIFORM(5u, 0u), MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitBranchZ(MALI_VA_SRC_REG_DISCARD(0u), 16, false, MALI_VA_FLOW_RECONVERGE);
    out[n++] = MaliVaEmitLShiftOrI32(8u, MALI_VA_SRC_REG_DISCARD(60u), MALI_VA_SRC_IMM_03020100, 2u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitIMulI32(4u, MALI_VA_SRC_REG(61u), MALI_VA_SRC_UNIFORM(6u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitIAddU32(4u, MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_SRC_REG(8u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(5u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(0u, MALI_VA_SRC_UNIFORM(4u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(1u, MALI_VA_SRC_UNIFORM(4u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitShAddXS64(0u, MALI_VA_SRC_REG_DISCARD(0u), MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitLoadI32(6u, MALI_VA_SRC_REG_DISCARD(0u), 0, 0u, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitIMulI32(4u, MALI_VA_SRC_REG_DISCARD(61u), MALI_VA_SRC_UNIFORM(5u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitIAddU32(4u, MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_SRC_REG_DISCARD(8u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(5u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(2u, MALI_VA_SRC_UNIFORM(3u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(3u, MALI_VA_SRC_UNIFORM(3u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitShAddXS64(2u, MALI_VA_SRC_REG_DISCARD(2u), MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitNop(MALI_VA_FLOW_WAIT0);
    out[n++] = MaliVaEmitStoreI32(6u, MALI_VA_SRC_REG_DISCARD(2u), 0, 0u, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitNop(MALI_VA_FLOW_END);
    return n; /* 19 insns (1 + 1 + 16 = 18 = NOP.end) */
}

/* Kernel 5: NV12_TO_BGRA (byte-exact LOAD.i8 Y-plane luminance expand to BGRA8 on JS1)
 * u3=DstBgraVa, u4=SrcYVa, u5.w0=WidthPx, u5.w1=DstPitch, u6.w0=YPitch, u6.w1=0xFF000000 (alpha)
 * Uses Valhall v9 LOAD.i8.unsigned (va_pack.c:748) for arbitrary unaligned width/pitch. */
static size_t BuildKernelNv12ToBgra(uint64_t *out)
{
    size_t n = 0u;
    out[n++] = MaliVaEmitICmpOrU32GeM1(0u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_UNIFORM(5u, 0u), MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    const size_t br_idx = n++;
    /* Src Y byte address = u4 + y*YPitch + x */
    out[n++] = MaliVaEmitIMulI32(4u, MALI_VA_SRC_REG(61u), MALI_VA_SRC_UNIFORM(6u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitIAddU32(4u, MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_SRC_REG(60u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(5u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(0u, MALI_VA_SRC_UNIFORM(4u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(1u, MALI_VA_SRC_UNIFORM(4u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitShAddXS64(0u, MALI_VA_SRC_REG_DISCARD(0u), MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitLoadU8(6u, MALI_VA_SRC_REG_DISCARD(0u), 0, 0u, MALI_VA_FLOW_NONE);
    /* Compute Dst BGRA address while Y load is in flight! */
    out[n++] = MaliVaEmitIMulI32(4u, MALI_VA_SRC_REG_DISCARD(61u), MALI_VA_SRC_UNIFORM(5u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitLShiftOrI32(8u, MALI_VA_SRC_REG_DISCARD(60u), MALI_VA_SRC_IMM_03020100, 2u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitIAddU32(4u, MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_SRC_REG_DISCARD(8u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(5u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(2u, MALI_VA_SRC_UNIFORM(3u, 0u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitMovI32(3u, MALI_VA_SRC_UNIFORM(3u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitShAddXS64(2u, MALI_VA_SRC_REG_DISCARD(2u), MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_FLOW_NONE);
    /* Wait for Y load and pack BGRA = 0xFF000000 | (Y<<16) | (Y<<8) | Y */
    out[n++] = MaliVaEmitNop(MALI_VA_FLOW_WAIT0);
    out[n++] = MaliVaEmitLShiftOrI32(7u, MALI_VA_SRC_REG(6u), MALI_VA_SRC_IMM_0B0A0908, 0u, MALI_VA_SRC_REG(6u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitLShiftOrI32(6u, MALI_VA_SRC_REG_DISCARD(7u), MALI_VA_SRC_IMM_0B0A0908, 0u, MALI_VA_SRC_REG_DISCARD(6u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitLShiftOrI32(6u, MALI_VA_SRC_REG_DISCARD(6u), MALI_VA_SRC_IMM_ZERO, 0u, MALI_VA_SRC_UNIFORM(6u, 1u), MALI_VA_FLOW_NONE);
    out[n++] = MaliVaEmitStoreI32(6u, MALI_VA_SRC_REG_DISCARD(2u), 0, 0u, MALI_VA_FLOW_NONE);
    const size_t end_idx = n;
    out[n++] = MaliVaEmitNop(MALI_VA_FLOW_END);
    out[br_idx] = MaliVaEmitBranchZ(MALI_VA_SRC_REG_DISCARD(0u), (int32_t)(end_idx - br_idx - 1u), false, MALI_VA_FLOW_RECONVERGE);
    return n; /* 22 insns (1 + 1 + 19 = 21 = NOP.end) */
}

static bool UploadOneKernel(uint8_t *base, uint64_t base_va,
                            uint32_t spd_off, uint32_t code_off,
                            const uint64_t *insns, size_t count)
{
    if (!MaliVaValidateProgram(insns, count, true))
        return false;
    MaliV9ShaderProgramParams sp = {0};
    sp.stage = MALI_V9_STAGE_COMPUTE;
    sp.reg_alloc = MALI_V9_REG_ALLOC_32_PER_THREAD;
    sp.ftz_mode = MALI_V9_FTZ_PRESERVE;
    sp.preload_mask = (uint16_t)(MALI_V9_PRELOAD_R60 | MALI_V9_PRELOAD_R61);
    sp.binary_va = base_va + code_off;
    if (!MaliV9PackShaderProgram(base + spd_off, &sp))
        return false;
    memcpy(base + code_off, insns, count * sizeof(uint64_t));
    return true;
}

bool MaliV9BlitterInit(MaliV9Blitter *blt, MaliGpuBridge *bridge)
{
    if (!blt || !bridge)
        return false;
    memset(blt, 0, sizeof(*blt));
    blt->bridge = bridge;

    if (!MaliGpuBridgeAllocBo(bridge, BLT_KERNEL_BO_BYTES,
                              MALI_BO_FLAG_CPU_VISIBLE | MALI_BO_FLAG_EXECUTABLE,
                              &blt->kernel_bo)) {
        return false;
    }
    if (!MaliGpuBridgeAllocBo(bridge, BLT_RING_BO_BYTES,
                              MALI_BO_FLAG_CPU_VISIBLE,
                              &blt->ring_bo)) {
        MaliGpuBridgeFreeBo(bridge, &blt->kernel_bo);
        return false;
    }
    if (!MaliGpuBridgeAllocBo(bridge, BLT_TILER_BO_BYTES,
                              MALI_BO_FLAG_CPU_VISIBLE,
                              &blt->tiler_bo)) {
        MaliGpuBridgeFreeBo(bridge, &blt->ring_bo);
        MaliGpuBridgeFreeBo(bridge, &blt->kernel_bo);
        return false;
    }
    if (blt->tiler_bo.cpu_va) {
        uint8_t *tb = (uint8_t *)blt->tiler_bo.cpu_va;
        memset(tb, 0, (size_t)BLT_TILER_BO_BYTES);
        /* Populate exact 256-byte single-sampled mali_sample_positions LUT (pan_samples.c:47-71)
         * at offset BLT_TILER_HEAP_BYTES: positions[0] = (128,128), origin[32] = (128,128). */
        uint8_t *lut = tb + BLT_TILER_HEAP_BYTES;
        WrU32(lut, 0u,  0x00800080u);
        WrU32(lut, 32u, 0x00800080u);
        MaliGpuBridgeMarkDirty(bridge, blt->tiler_bo.handle, 0ull, BLT_TILER_BO_BYTES);
    }

    uint64_t k_fill32[16], k_copy32[20], k_fill2d[16], k_copy2d[24], k_nv12[32];
    const size_t n_f32  = BuildKernelFill32(k_fill32);
    const size_t n_c32  = BuildKernelCopy32(k_copy32);
    const size_t n_f2d  = BuildKernelFill2D(k_fill2d);
    const size_t n_c2d  = BuildKernelCopy2D(k_copy2d);
    const size_t n_nv12 = BuildKernelNv12ToBgra(k_nv12);

    uint8_t *kb = (uint8_t *)blt->kernel_bo.cpu_va;
    memset(kb, 0, (size_t)BLT_KERNEL_BO_BYTES);
    if (!UploadOneKernel(kb, blt->kernel_bo.gpu_va, BLT_OFF_SPD_FILL32, BLT_OFF_CODE_FILL32, k_fill32, n_f32) ||
        !UploadOneKernel(kb, blt->kernel_bo.gpu_va, BLT_OFF_SPD_COPY32, BLT_OFF_CODE_COPY32, k_copy32, n_c32) ||
        !UploadOneKernel(kb, blt->kernel_bo.gpu_va, BLT_OFF_SPD_FILL2D, BLT_OFF_CODE_FILL2D, k_fill2d, n_f2d) ||
        !UploadOneKernel(kb, blt->kernel_bo.gpu_va, BLT_OFF_SPD_COPY2D, BLT_OFF_CODE_COPY2D, k_copy2d, n_c2d) ||
        !UploadOneKernel(kb, blt->kernel_bo.gpu_va, BLT_OFF_SPD_NV12,   BLT_OFF_CODE_NV12,   k_nv12,   n_nv12)) {
        MaliV9BlitterDestroy(blt);
        return false;
    }
    MaliGpuBridgeMarkDirty(bridge, blt->kernel_bo.handle, 0ull, BLT_KERNEL_BO_BYTES);

    blt->spd_fill32_va  = blt->kernel_bo.gpu_va + BLT_OFF_SPD_FILL32;
    blt->spd_copy32_va  = blt->kernel_bo.gpu_va + BLT_OFF_SPD_COPY32;
    blt->spd_fill2d_va  = blt->kernel_bo.gpu_va + BLT_OFF_SPD_FILL2D;
    blt->spd_copy2d_va  = blt->kernel_bo.gpu_va + BLT_OFF_SPD_COPY2D;
    blt->spd_nv12_va    = blt->kernel_bo.gpu_va + BLT_OFF_SPD_NV12;
    blt->tls_scratch_va   = blt->kernel_bo.gpu_va + BLT_OFF_TLS_SCRATCH;
    blt->tiler_heap_va    = blt->tiler_bo.gpu_va;
    blt->tiler_heap_bytes = BLT_TILER_HEAP_BYTES;
    blt->polygon_list_va  = blt->tiler_bo.gpu_va + BLT_TILER_HEAP_BYTES;
    blt->initialized      = true;
    return true;
}

void MaliV9BlitterDestroy(MaliV9Blitter *blt)
{
    if (!blt)
        return;
    if (blt->bridge) {
        if (blt->tiler_bo.handle)
            MaliGpuBridgeFreeBo(blt->bridge, &blt->tiler_bo);
        if (blt->ring_bo.handle)
            MaliGpuBridgeFreeBo(blt->bridge, &blt->ring_bo);
        if (blt->kernel_bo.handle)
            MaliGpuBridgeFreeBo(blt->bridge, &blt->kernel_bo);
    }
    memset(blt, 0, sizeof(*blt));
}

/* Emit a silicon-verified 256-byte Compute Blit slice (matches PresentCopyJob.c:131-159)
 * and submit to Mali-G57 Node 1 (JS1) Compute Queue. */
static bool SubmitComputeBlit(MaliV9Blitter *blt, uint64_t spd_va,
                              uint32_t groups_x, uint32_t groups_y,
                              uint64_t u3_dst_va, uint64_t u4_src_va,
                              uint32_t u5_w0, uint32_t u5_w1,
                              uint32_t u6_w0, uint32_t u6_w1,
                              const uint32_t *handles, uint32_t handle_count,
                              MaliGpuFence *out_fence)
{
    if (!blt || !blt->initialized || !blt->ring_bo.cpu_va || !groups_x || !groups_y)
        return false;

    if (blt->ring_cursor + MALI_BLITTER_SLICE_BYTES > blt->ring_bo.size) {
        MaliGpuBridgeDrain(blt->bridge, 3000u);
        blt->ring_cursor = 0u;
    }

    uint8_t *slice = (uint8_t *)blt->ring_bo.cpu_va + blt->ring_cursor;
    const uint64_t slice_va = blt->ring_bo.gpu_va + blt->ring_cursor;
    blt->ring_cursor += MALI_BLITTER_SLICE_BYTES;
    memset(slice, 0, MALI_BLITTER_SLICE_BYTES);

    /* +0x00..+0x3F: 7 FAU uniform slots (u0..u6) matching PresentCopyJob.c */
    WrU32(slice, 0u, groups_x);
    WrU32(slice, 1u, groups_y);
    WrU32(slice, 2u, 1u);
    WrU64(slice, 4u, blt->tls_scratch_va);
    WrU64(slice, 6u, u3_dst_va);
    WrU64(slice, 8u, u4_src_va);
    WrU32(slice, 10u, u5_w0);
    WrU32(slice, 11u, u5_w1);
    WrU32(slice, 12u, u6_w0);
    WrU32(slice, 13u, u6_w1);

    /* +0x40..+0x5F: Local Storage descriptor (word 1 = 31 No Workgroup Mem, words 0,2..7 = 0) */
    MaliV9PackLocalStorage(slice + 0x40u, 0ull, 0u);

    /* +0x80..+0xFF: 128-byte aligned Valhall v9 Compute Job */
    MaliValhallChain ch;
    if (!MaliValhallChainInit(&ch, slice + 0x80u, slice_va + 0x80ull, MALI_VALHALL_JC_STRIDE))
        return false;

    MaliValhallComputeDesc cd = {0};
    cd.wg_size_x = MALI_BLITTER_WORKGROUP_X;
    cd.wg_size_y = 1u;
    cd.wg_size_z = 1u;
    cd.num_groups_x = groups_x;
    cd.num_groups_y = groups_y;
    cd.num_groups_z = 1u;
    cd.shader_desc_va = spd_va;
    cd.thread_storage_va = slice_va + 0x40ull;
    cd.fau_va = slice_va;
    cd.fau_count = 7u;
    cd.barrier = true;

    if (!MaliValhallEmitCompute(&ch, &cd))
        return false;

    MaliGpuBridgeMarkDirty(blt->bridge, blt->ring_bo.handle, slice_va - blt->ring_bo.gpu_va, MALI_BLITTER_SLICE_BYTES);

    MaliGpuFence local_fence = {0};
    bool ok = MaliGpuBridgeSubmitNode(blt->bridge, MALI_GPU_NODE_COMPUTE_TILER,
                                      MaliValhallChainHeadVa(&ch),
                                      handles, handle_count, &local_fence);
    if (ok) {
        blt->last_fence = local_fence;
        if (out_fence) *out_fence = local_fence;
    }
    return ok;
}

bool MaliV9BlitFill32(MaliV9Blitter *blt, const MaliGpuBo *dst_bo,
                      uint64_t dst_byte_offset, uint32_t dword_count,
                      uint32_t value32, MaliGpuFence *out_fence)
{
    if (!blt || !blt->initialized || !dst_bo || !dst_bo->gpu_va || !dword_count)
        return false;
    const uint64_t bytes = (uint64_t)dword_count * 4ull;
    if (dst_byte_offset + bytes > dst_bo->size)
        return false;

    const uint32_t groups_x = (dword_count + MALI_BLITTER_WORKGROUP_X - 1u) / MALI_BLITTER_WORKGROUP_X;
    const uint32_t handles[3] = { blt->ring_bo.handle, blt->kernel_bo.handle, dst_bo->handle };
    if (!SubmitComputeBlit(blt, blt->spd_fill32_va, groups_x, 1u,
                           dst_bo->gpu_va + dst_byte_offset, 0ull,
                           dword_count, value32, 0u, 0u,
                           handles, 3u, out_fence)) {
        return false;
    }

    /* On real WDDM hardware the Mali-G57 JS1 shader core writes VRAM directly with ZERO CPU loop.
     * On Mock backend (offline unit tests without physical GPU), mirror GPU execution into mock RAM. */
    if (blt->bridge->kind == MALI_BRIDGE_BACKEND_MOCK && dst_bo->cpu_va) {
        uint32_t *p = (uint32_t *)((uint8_t *)dst_bo->cpu_va + dst_byte_offset);
        for (uint32_t i = 0u; i < dword_count; ++i)
            p[i] = value32;
    }
    blt->gpu_clears++;
    return true;
}

bool MaliV9BlitFill2D(MaliV9Blitter *blt, const MaliGpuBo *dst_bo,
                      uint32_t width_px, uint32_t height_px,
                      uint32_t dst_row_pitch, uint32_t value32,
                      MaliGpuFence *out_fence)
{
    if (!blt || !blt->initialized || !dst_bo || !dst_bo->gpu_va || !width_px || !height_px)
        return false;
    const uint32_t pitch = dst_row_pitch ? dst_row_pitch : (width_px * 4u);
    if ((uint64_t)(height_px - 1u) * pitch + (uint64_t)width_px * 4ull > dst_bo->size)
        return false;

    const uint32_t groups_x = (width_px + MALI_BLITTER_WORKGROUP_X - 1u) / MALI_BLITTER_WORKGROUP_X;
    const uint32_t handles[3] = { blt->ring_bo.handle, blt->kernel_bo.handle, dst_bo->handle };
    if (!SubmitComputeBlit(blt, blt->spd_fill2d_va, groups_x, height_px,
                           dst_bo->gpu_va, 0ull,
                           width_px, pitch, value32, 0u,
                           handles, 3u, out_fence)) {
        return false;
    }

    if (blt->bridge->kind == MALI_BRIDGE_BACKEND_MOCK && dst_bo->cpu_va) {
        for (uint32_t y = 0u; y < height_px; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)dst_bo->cpu_va + (size_t)y * pitch);
            for (uint32_t x = 0u; x < width_px; ++x)
                row[x] = value32;
        }
    }
    blt->gpu_clears++;
    return true;
}

bool MaliV9BlitCopy32(MaliV9Blitter *blt, const MaliGpuBo *dst_bo, uint64_t dst_byte_offset,
                      const MaliGpuBo *src_bo, uint64_t src_byte_offset,
                      uint64_t byte_len, MaliGpuFence *out_fence)
{
    if (!blt || !blt->initialized || !dst_bo || !src_bo || !dst_bo->gpu_va || !src_bo->gpu_va || !byte_len)
        return false;
    if (dst_byte_offset + byte_len > dst_bo->size || src_byte_offset + byte_len > src_bo->size)
        return false;

    /* Fast 32-bit aligned GPU path (covers >99% of buffers & textures). */
    const uint32_t dwords = (uint32_t)(byte_len / 4ull);
    const uint64_t tail = byte_len & 3ull;
    if (dwords > 0u && ((dst_byte_offset | src_byte_offset) & 3ull) == 0ull) {
        const uint32_t groups_x = (dwords + MALI_BLITTER_WORKGROUP_X - 1u) / MALI_BLITTER_WORKGROUP_X;
        const uint32_t handles[4] = { blt->ring_bo.handle, blt->kernel_bo.handle, src_bo->handle, dst_bo->handle };
        if (!SubmitComputeBlit(blt, blt->spd_copy32_va, groups_x, 1u,
                               dst_bo->gpu_va + dst_byte_offset,
                               src_bo->gpu_va + src_byte_offset,
                               dwords, 0u, 0u, 0u,
                               handles, 4u, out_fence)) {
            return false;
        }
        if (blt->bridge->kind == MALI_BRIDGE_BACKEND_MOCK && dst_bo->cpu_va && src_bo->cpu_va) {
            memmove((uint8_t *)dst_bo->cpu_va + dst_byte_offset,
                    (const uint8_t *)src_bo->cpu_va + src_byte_offset,
                    (size_t)(byte_len - tail));
        }
        if (tail > 0u && dst_bo->cpu_va && src_bo->cpu_va) {
            const uint64_t off = byte_len - tail;
            memcpy((uint8_t *)dst_bo->cpu_va + dst_byte_offset + off,
                   (const uint8_t *)src_bo->cpu_va + src_byte_offset + off, (size_t)tail);
            MaliGpuBridgeMarkDirty(blt->bridge, dst_bo->handle, dst_byte_offset + off, tail);
        }
        blt->gpu_copies++;
        return true;
    }

    /* Unaligned byte-granularity fallback (<4 bytes or odd offsets). */
    if (dst_bo->cpu_va && src_bo->cpu_va) {
        MaliGpuBridgeSyncCpuRead(blt->bridge, src_bo->handle, src_byte_offset, byte_len);
        memmove((uint8_t *)dst_bo->cpu_va + dst_byte_offset,
                (const uint8_t *)src_bo->cpu_va + src_byte_offset, (size_t)byte_len);
        MaliGpuBridgeMarkDirty(blt->bridge, dst_bo->handle, dst_byte_offset, byte_len);
        return true;
    }
    return false;
}

bool MaliV9BlitCopy2D(MaliV9Blitter *blt,
                      const MaliGpuBo *dst_bo, uint32_t dst_x, uint32_t dst_y, uint32_t dst_pitch,
                      const MaliGpuBo *src_bo, uint32_t src_x, uint32_t src_y, uint32_t src_pitch,
                      uint32_t width_px, uint32_t height_px, uint32_t bpp,
                      MaliGpuFence *out_fence)
{
    if (!blt || !blt->initialized || !dst_bo || !src_bo || !width_px || !height_px || !bpp)
        return false;

    const uint32_t row_bytes = width_px * bpp;
    const uint64_t dst_origin = (uint64_t)dst_y * dst_pitch + (uint64_t)dst_x * bpp;
    const uint64_t src_origin = (uint64_t)src_y * src_pitch + (uint64_t)src_x * bpp;
    if (dst_origin + (uint64_t)(height_px - 1u) * dst_pitch + row_bytes > dst_bo->size ||
        src_origin + (uint64_t)(height_px - 1u) * src_pitch + row_bytes > src_bo->size) {
        return false;
    }

    /* Native 32-bit-word GPU 2D Copy (covers RGBA8, BGRA8, R32F, RGBA16F, RGBA32F, etc.). */
    if ((row_bytes & 3u) == 0u && ((dst_origin | src_origin | dst_pitch | src_pitch) & 3ull) == 0ull) {
        const uint32_t row_dwords = row_bytes / 4u;
        const uint32_t groups_x = (row_dwords + MALI_BLITTER_WORKGROUP_X - 1u) / MALI_BLITTER_WORKGROUP_X;
        const uint32_t handles[4] = { blt->ring_bo.handle, blt->kernel_bo.handle, src_bo->handle, dst_bo->handle };
        if (!SubmitComputeBlit(blt, blt->spd_copy2d_va, groups_x, height_px,
                               dst_bo->gpu_va + dst_origin,
                               src_bo->gpu_va + src_origin,
                               row_dwords, dst_pitch, src_pitch, 0u,
                               handles, 4u, out_fence)) {
            return false;
        }
        if (blt->bridge->kind == MALI_BRIDGE_BACKEND_MOCK && dst_bo->cpu_va && src_bo->cpu_va) {
            for (uint32_t y = 0u; y < height_px; ++y) {
                memmove((uint8_t *)dst_bo->cpu_va + dst_origin + (size_t)y * dst_pitch,
                        (const uint8_t *)src_bo->cpu_va + src_origin + (size_t)y * src_pitch,
                        row_bytes);
            }
        }
        blt->gpu_copies++;
        return true;
    }

    /* Non-4-byte-aligned row fallback. */
    if (dst_bo->cpu_va && src_bo->cpu_va) {
        MaliGpuBridgeSyncCpuRead(blt->bridge, src_bo->handle, 0ull, src_bo->size);
        for (uint32_t y = 0u; y < height_px; ++y) {
            memmove((uint8_t *)dst_bo->cpu_va + dst_origin + (size_t)y * dst_pitch,
                    (const uint8_t *)src_bo->cpu_va + src_origin + (size_t)y * src_pitch,
                    row_bytes);
        }
        MaliGpuBridgeMarkDirty(blt->bridge, dst_bo->handle, 0ull, dst_bo->size);
        return true;
    }
    return false;
}

static uint8_t ClampU8(int v) { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)); }

bool MaliV9BlitNv12ToBgra(MaliV9Blitter *blt,
                          const MaliGpuBo *dst_bgra_bo, uint32_t dst_pitch,
                          const MaliGpuBo *src_nv12_bo, uint32_t y_pitch, uint64_t uv_byte_offset,
                          uint32_t width_px, uint32_t height_px,
                          MaliGpuFence *out_fence)
{
    if (!blt || !blt->initialized || !dst_bgra_bo || !src_nv12_bo || !width_px || !height_px)
        return false;
    const uint32_t dp = dst_pitch ? dst_pitch : (width_px * 4u);
    const uint32_t yp = y_pitch ? y_pitch : width_px;
    if ((uint64_t)(height_px - 1u) * dp + (uint64_t)width_px * 4ull > dst_bgra_bo->size)
        return false;
    if ((uint64_t)height_px * yp > src_nv12_bo->size)
        return false;

    const uint32_t groups_x = (width_px + MALI_BLITTER_WORKGROUP_X - 1u) / MALI_BLITTER_WORKGROUP_X;
    const uint32_t handles[4] = { blt->ring_bo.handle, blt->kernel_bo.handle, src_nv12_bo->handle, dst_bgra_bo->handle };
    if (!SubmitComputeBlit(blt, blt->spd_nv12_va, groups_x, height_px,
                           dst_bgra_bo->gpu_va, src_nv12_bo->gpu_va,
                           width_px, dp, yp, 0xFF000000u,
                           handles, 4u, out_fence)) {
        return false;
    }

    /* Offline Mock mirror (BT.601 NV12 -> BGRA8) for unit tests. */
    if (blt->bridge->kind == MALI_BRIDGE_BACKEND_MOCK && dst_bgra_bo->cpu_va && src_nv12_bo->cpu_va) {
        const uint8_t *y_plane = (const uint8_t *)src_nv12_bo->cpu_va;
        const bool has_uv = (uv_byte_offset + (uint64_t)(height_px / 2u) * yp <= src_nv12_bo->size);
        const uint8_t *uv_plane = has_uv ? (y_plane + uv_byte_offset) : NULL;
        for (uint32_t y = 0u; y < height_px; ++y) {
            uint32_t *dst_row = (uint32_t *)((uint8_t *)dst_bgra_bo->cpu_va + (size_t)y * dp);
            for (uint32_t x = 0u; x < width_px; ++x) {
                int Y = (int)y_plane[(size_t)y * yp + x];
                int U = 0, V = 0;
                if (uv_plane) {
                    const size_t uvo = (size_t)(y >> 1) * yp + ((x & ~1u));
                    U = (int)uv_plane[uvo] - 128;
                    V = (int)uv_plane[uvo + 1u] - 128;
                }
                int C = Y - 16; if (C < 0) C = 0;
                uint8_t R = ClampU8((298 * C + 409 * V + 128) >> 8);
                uint8_t G = ClampU8((298 * C - 100 * U - 208 * V + 128) >> 8);
                uint8_t B = ClampU8((298 * C + 516 * U + 128) >> 8);
                dst_row[x] = 0xFF000000u | ((uint32_t)R << 16) | ((uint32_t)G << 8) | (uint32_t)B;
            }
        }
    }
    blt->gpu_copies++;
    return true;
}
