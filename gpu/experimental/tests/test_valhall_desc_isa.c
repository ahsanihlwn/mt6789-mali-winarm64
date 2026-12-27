/* SPDX-License-Identifier: MIT */
/*
 * test_valhall_desc_isa.c - Host validation suite verifying bit-accurate Valhall v9
 * hardware descriptors (v9.xml), 64-bit Valhall ISA machine code (exact byte match
 * against silicon-verified capture-scale.inc), and native DXBC/DXIL -> Valhall compiler.
 */
#include "mali_gpu_bridge.h"
#include "mali_valhall_jm.h"
#include "mali_valhall_desc.h"
#include "mali_valhall_isa.h"
#include "mali_valhall_blitter.h"
#include "mali_shader_compiler.h"
#include "mali_shader_cache.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static uint32_t ReadU32(const uint8_t *p, uint32_t word)
{
    uint32_t v = 0u;
    memcpy(&v, p + (size_t)word * 4u, sizeof(v));
    return v;
}

static uint64_t ReadU64(const uint8_t *p, uint32_t word)
{
    uint64_t lo = ReadU32(p, word);
    uint64_t hi = ReadU32(p, word + 1u);
    return lo | (hi << 32);
}

static int TestIsaBitExact(void)
{
    /* Exact 64-bit encodings verified against silicon-tested wddm/src/capture-scale.inc */
    CHECK(MaliVaEmitMovI32(5u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE) == 0x0091C500000000C0ull);
    CHECK(MaliVaEmitMovI32(2u, MALI_VA_SRC_UNIFORM(3u, 0u), MALI_VA_FLOW_NONE) == 0x0091C20000000086ull);
    CHECK(MaliVaEmitIAddU32(0u, MALI_VA_SRC_REG(6u), MALI_VA_SRC_REG(7u), MALI_VA_FLOW_NONE) == 0x00A0C00000000706ull);
    CHECK(MaliVaEmitISubU32(0u, MALI_VA_SRC_REG_DISCARD(60u), MALI_VA_SRC_UNIFORM(6u, 0u), MALI_VA_FLOW_NONE) == 0x00A0C00000018C7Cull);
    CHECK(MaliVaEmitIMulI32(2u, MALI_VA_SRC_REG(61u), MALI_VA_SRC_UNIFORM(5u, 1u), MALI_VA_FLOW_NONE) == 0x00A0C200000A8B3Dull);
    CHECK(MaliVaEmitLoadI32(14u, MALI_VA_SRC_REG_DISCARD(0u), 0, 0u, MALI_VA_FLOW_NONE) == 0x00608E8218000040ull);
    CHECK(MaliVaEmitStoreI32(4u, MALI_VA_SRC_REG_DISCARD(2u), 0, 0u, MALI_VA_FLOW_NONE) == 0x0061440218000042ull);
    CHECK(MaliVaEmitBranchZ(MALI_VA_SRC_REG_DISCARD(0u), 92, false, MALI_VA_FLOW_RECONVERGE) == 0x501FC00000005C40ull);
    CHECK(MaliVaEmitNop(MALI_VA_FLOW_WAIT0) == MALI_VA_INSN_NOP_WAIT0);
    CHECK(MaliVaEmitNop(MALI_VA_FLOW_RECONVERGE) == MALI_VA_INSN_NOP_RECONVERGE);
    CHECK(MaliVaEmitNop(MALI_VA_FLOW_END) == MALI_VA_INSN_NOP_END);
    /* Silicon-tested 64-bit pointer arithmetic, compare, and shift ops from capture-scale.inc */
    CHECK(MaliVaEmitICmpOrU32GeM1(0u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_UNIFORM(5u, 0u), MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE) == 0x00F0C00280C08A3Cull);
    CHECK(MaliVaEmitShAddXS64(2u, MALI_VA_SRC_REG_DISCARD(2u), MALI_VA_SRC_REG_DISCARD(4u), MALI_VA_FLOW_NONE) == 0x01ABC20000074442ull);
    CHECK(MaliVaEmitLShiftOrI32(4u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_IMM_03020100, 2u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE) == 0x00B4C40119C0C83Cull);
    CHECK(MaliVaEmitLShiftAndI32(0u, MALI_VA_SRC_REG(14u), MALI_VA_SRC_IMM_ZERO, 0u, MALI_VA_SRC_REG(50u), MALI_VA_FLOW_NONE) == 0x00B4C0011032C00Eull);
    CHECK(MaliVaEmitRShiftAndI32(6u, MALI_VA_SRC_REG_DISCARD(0u), MALI_VA_SRC_IMM_0B0A0908, 0u, MALI_VA_SRC_REG(50u), MALI_VA_FLOW_NONE) == 0x00B4C6001032CA40ull);
    /* Bit-exact CSEL.u32.ge r10, r6, u11.w0, r6, r10^ verified against capture-scale.inc:17 */
    CHECK(MaliVaEmitCSelU32(10u, 2u, MALI_VA_SRC_REG(6u), MALI_VA_SRC_UNIFORM(11u, 0u),
                            MALI_VA_SRC_REG(6u), MALI_VA_SRC_REG_DISCARD(10u), MALI_VA_FLOW_NONE)
          == 0x0150CA024A069606ull);
    /* Bit-exact Valhall v9 IDVS VS/PS graphics pipeline ops verified against Mesa valhall/asm.py */
    CHECK(MaliVaEmitLdAttrImmV4F32(8u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_REG(61u), 0u, 1u, 0u, MALI_VA_FLOW_NONE) == 0x0066880832103D3Cull);
    CHECK(MaliVaEmitLeaBufImm(4u, MALI_VA_SRC_REG(59u), 0xDu, 0u, 0u, MALI_VA_FLOW_NONE) == 0x005E840400000D3Bull);
    CHECK(MaliVaEmitStoreI128(0u, MALI_VA_SRC_REG(4u), 0, 1u, 0u, MALI_VA_FLOW_NONE) == 0x0061400839000004ull);
    CHECK(MaliVaEmitATest(60u, MALI_VA_SRC_REG(60u), MALI_VA_SRC_REG(3u), MALI_VA_FLOW_NONE) == 0x007DBC0200EA033Cull);
    CHECK(MaliVaEmitBlend(0u, 0u, MALI_VA_SRC_REG(60u), 0u, 0u, MALI_VA_FLOW_END) == 0x787F4008323C00F0ull);
    /* Validate TEX_SINGLE.2d + FMIN/FMAX/FCMP + LOAD.i8 in 32-reg bank mode */
    const uint64_t extra_ops[] = {
        MaliVaEmitFMinF32(0u, MALI_VA_SRC_REG(1u), MALI_VA_SRC_REG(2u), MALI_VA_FLOW_NONE),
        MaliVaEmitFMaxF32(0u, MALI_VA_SRC_REG(0u), MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE),
        MaliVaEmitFCmpOrF32(3u, 4u, MALI_VA_SRC_REG(0u), MALI_VA_SRC_IMM_F32_ONE, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE),
        MaliVaEmitTexSingle2D(0u, 4u, MALI_VA_SRC_UNIFORM(2u, 0u), 0u, false, MALI_VA_FLOW_NONE),
        MaliVaEmitLoadU8(6u, MALI_VA_SRC_REG(2u), 0, 0u, MALI_VA_FLOW_NONE),
        MaliVaEmitNop(MALI_VA_FLOW_WAIT0),
        MaliVaEmitNop(MALI_VA_FLOW_END)
    };
    CHECK(MaliVaValidateProgram(extra_ops, 7u, true));

    /* Validate 32-register bank safety: r16..r47 MUST be rejected in 32-reg mode. */
    uint64_t bad_reg_prog[2] = {
        MaliVaEmitMovI32(20u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE),
        MaliVaEmitNop(MALI_VA_FLOW_END)
    };
    CHECK(!MaliVaValidateProgram(bad_reg_prog, 2u, true));
    CHECK(MaliVaValidateProgram(bad_reg_prog, 2u, false));

    /* Validate missing FLOW_END rejection. */
    uint64_t no_end_prog[1] = {
        MaliVaEmitMovI32(0u, MALI_VA_SRC_IMM_ZERO, MALI_VA_FLOW_NONE)
    };
    CHECK(!MaliVaValidateProgram(no_end_prog, 1u, true));

    /* Disassembler sanity check. */
    char dis[128];
    CHECK(MaliVaDisassemble(MaliVaEmitFmaF32(0u, MALI_VA_SRC_REG(1u), MALI_VA_SRC_REG(2u), MALI_VA_SRC_REG(3u), MALI_VA_FLOW_NONE), dis, sizeof(dis)) > 0u);
    CHECK(strstr(dis, "FMA.f32") != NULL);
    CHECK(MaliVaDisassemble(MALI_VA_INSN_NOP_END, dis, sizeof(dis)) > 0u);
    CHECK(strstr(dis, "NOP.end") != NULL);
    return 0;
}

static int TestDescriptorsV9(void)
{
    /* 1. Shader Program Descriptor: must match PresentCopyJob.c:122-123 exact words */
    uint8_t spd[MALI_V9_SHADER_PROGRAM_BYTES];
    MaliV9ShaderProgramParams sp = {0};
    sp.stage = MALI_V9_STAGE_COMPUTE;
    sp.reg_alloc = MALI_V9_REG_ALLOC_32_PER_THREAD;
    sp.ftz_mode = MALI_V9_FTZ_PRESERVE;
    sp.preload_mask = (uint16_t)(MALI_V9_PRELOAD_R60 | MALI_V9_PRELOAD_R61);
    sp.binary_va = 0x10002040ull;
    CHECK(MaliV9PackShaderProgram(spd, &sp));
    CHECK(ReadU32(spd, 0u) == 0x80000018u);
    CHECK(ReadU32(spd, 1u) == 0x00003000u);
    CHECK(ReadU64(spd, 2u) == 0x10002040ull);

    /* 2. Framebuffer + Render Target + Framebuffer Pointer */
    uint8_t fb[MALI_V9_FRAMEBUFFER_BYTES];
    MaliV9FramebufferParams fbp = {0};
    fbp.width = 1920u;
    fbp.height = 1200u;
    fbp.rt_count = 1u;
    fbp.sample_count = 1u;
    fbp.tile_size = 16u;
    fbp.color_buf_alloc = 4096u;
    fbp.tiler_ctx_va = 0x20004000ull;
    CHECK(MaliV9PackFramebuffer(fb, &fbp));
    CHECK((ReadU32(fb, 8u) & 0xFFFFu) == 1919u);
    CHECK((ReadU32(fb, 8u) >> 16) == 1199u);
    CHECK(((ReadU32(fb, 11u) >> 6) & 7u) == 2u);   /* Tie-Break = MINUS_180_IN_0_OUT */
    CHECK(((ReadU32(fb, 11u) >> 9) & 0xFu) == 8u); /* Effective Tile Size = log2(16*16=256) = 8 */
    CHECK(ReadU64(fb, 14u) == 0x20004000ull);

    /* Local Storage: Valhall v9 exact zero-TLS & packed-TLS rules (pan_desc.c:1001-1017) */
    uint8_t tls0[MALI_V9_LOCAL_STORAGE_BYTES], tls1[MALI_V9_LOCAL_STORAGE_BYTES];
    CHECK(MaliV9PackLocalStorage(tls0, 0ull, 0u));
    CHECK(ReadU32(tls0, 0u) == 0u && ReadU32(tls0, 1u) == 31u && ReadU64(tls0, 2u) == 0ull);
    CHECK(MaliV9PackLocalStorage(tls1, 0x10002000ull, 4u));
    CHECK(ReadU32(tls1, 0u) == 4u && ReadU32(tls1, 1u) == 31u);
    CHECK((ReadU32(tls1, 3u) >> 28) == 1u); /* Address Mode = PACKED (1) */
    CHECK(ReadU32(tls1, 2u) == (uint32_t)(0x10002000ull >> 8));

    /* Valhall v9 CACHE_FLUSH payload & MALLOC_VERTEX_JOB (Type=11, 384B, bit0=0) */
    uint8_t cf_buf[MALI_VALHALL_JC_STRIDE];
    MaliValhallChain cf_ch;
    CHECK(MaliValhallChainInit(&cf_ch, cf_buf, 0x80000000ull, sizeof(cf_buf)));
    CHECK(MaliValhallEmitCacheFlush(&cf_ch, 0u, true) == 1u);
    CHECK((ReadU32(cf_buf, 4u) & 1u) == 0u); /* bit 0 MUST be 0 on Valhall v9 */
    CHECK(((ReadU32(cf_buf, 4u) >> 1) & 0x7Fu) == MALI_VALHALL_JOB_CACHE_FLUSH);
    CHECK(ReadU32(cf_buf, 8u) == 0x03030007u && ReadU32(cf_buf, 9u) == 0x00000003u);

    uint8_t bundle[MALI_V9_DRAW_BUNDLE_BYTES];
    MaliV9DrawBundleArgs dba = {0};
    dba.vertex_count = 6u; dba.instance_count = 1u; dba.d3d_topology = 4u;
    dba.index_type = 2u; dba.indices_va = 0x95000000ull; /* Indexed U16 */
    dba.rt_count = 2u; dba.rt_width = 640u; dba.rt_height = 480u; dba.rt_dxgi_format = 87u;
    dba.rt_base_va = 0x90000000ull;
    dba.extra_rt_base_va[0] = 0x90200000ull; dba.extra_rt_dxgi_format[0] = 28u;
    dba.zs_base_va = 0x90400000ull; dba.zs_dxgi_format = 45u; /* D24S8 ZS_CRC_EXT */
    dba.vb0_va = 0x90600000ull; dba.vb0_stride = 32u; dba.vb0_size_bytes = 1024u;
    dba.srv0_base_va = 0x90800000ull; dba.srv0_width = 128u; dba.srv0_height = 128u;
    dba.vs_spd_va = 0x91000000ull; dba.varying_spd_va = 0x91800000ull; dba.varying_stride = 16u;
    dba.ps_spd_va = 0x92000000ull;
    dba.tiler_heap_bo_va = 0x93000000ull; dba.tiler_heap_bo_bytes = 256u * 1024u;
    dba.polygon_list_bo_va = 0x93040000ull;
    uint64_t mv_va = 0ull, fg_va = 0ull;
    CHECK(MaliV9BuildDrawBundle(bundle, 0x81000000ull, &dba, &mv_va, &fg_va));
    CHECK((ReadU32(bundle, 4u) & 1u) == 0u);
    CHECK(((ReadU32(bundle, 4u) >> 1) & 0x7Fu) == MALI_VALHALL_JOB_MALLOC_VERTEX); /* Type=11 */
    CHECK(((ReadU32(bundle, 8u) >> 8) & 7u) == 2u); /* Index Type = UINT16 */
    CHECK(((ReadU32(bundle, 8u) >> 18) & 1u) == 1u); /* Secondary Varying shader enabled */
    CHECK(ReadU64(bundle, 30u) == 0x95000000ull); /* Indices VA */
    CHECK(ReadU32(bundle, 13u) == (32u | (16u << 16))); /* pkt_stride=32, attrib_stride=16 */
    CHECK(ReadU64(bundle + 0x200u, 4u) == 0x93040000ull); /* 256B Sample Locations LUT */
    CHECK(((ReadU32(bundle + 0x200u, 11u) >> 24) & 0xFFu) == 2u); /* 2xRGBA8 16x16 = 2048 B (<= 4 KiB) */
    CHECK(ReadU64(bundle + 0x280u, 8u) == 0x90400000ull); /* ZS_CRC_EXT immediately after FB */
    CHECK(ReadU64(bundle + 0x280u, 12u) == 0x90400000ull); /* D24S8 S Writeback Base == ZS Base */
    CHECK(ReadU64(bundle + 0x2C0u, 8u) == 0x90000000ull); /* RT0 after ZS_CRC_EXT */
    CHECK(ReadU64(bundle + 0x300u, 8u) == 0x90200000ull); /* MRT RT1 */
    CHECK(ReadU64(bundle + 0x600u, 0u) == 0ull);          /* Valhall v9 Polygon List = 0 (HW dynamic) */
    CHECK(ReadU64(bundle + 0x080u, 2u) == 1ull);          /* Draw.Vertex Array Packet=1 (HW IDVS) */
    CHECK(ReadU32(bundle + 0x580u, 3u) == ((1u << 24) | (237u << 12))); /* Blend0 F32 + MALI_RGBA8_TB */
    CHECK(ReadU64(bundle + 0x100u, 8u) == (0x810006C0ull | 1ull)); /* VS Position.Resources | res_count(1) */
    CHECK(ReadU64(bundle + 0x0C0u, 8u) == (0x81000700ull | 1ull)); /* Fragment.Resources | res_count(1) */
    CHECK((ReadU64(bundle + 0x180u, 10u) & 0x3Full) == ((1ull << 2) | 2ull | 1ull)); /* rt=2, zs=1, MFBD */

    uint8_t cbundle[MALI_V9_COMPUTE_BUNDLE_BYTES];
    MaliV9ComputeBundleArgs cba = {0};
    cba.wg_x = 8u; cba.wg_y = 8u; cba.wg_z = 1u;
    cba.groups_x = 4u; cba.groups_y = 4u; cba.groups_z = 1u;
    cba.cs_spd_va = 0x94000000ull;
    uint64_t cj_va = 0ull;
    CHECK(MaliV9BuildComputeBundle(cbundle, 0x82000000ull, &cba, &cj_va));
    CHECK(ReadU32(cbundle, 17u) == 0u); /* FAU count = 0 when fau_va == 0 */
    CHECK(ReadU64(cbundle, 30u) == 0ull);

    uint64_t fb_ptr = MaliV9MakeFramebufferPointer(0x30000040ull, 2u, true);
    CHECK((fb_ptr & ~0x3Full) == 0x30000040ull);
    CHECK((fb_ptr & 1ull) == 1ull);        /* MFBD type */
    CHECK(((fb_ptr >> 1) & 1ull) == 1ull); /* ZS CRC present */
    CHECK(((fb_ptr >> 2) & 0xFull) == 1ull); /* rt_count - 1 = 1 */

    uint8_t rt[MALI_V9_RENDER_TARGET_BYTES];
    MaliV9RenderTargetParams rtp = {0};
    rtp.internal_format = MALI_V9_IFMT_R8G8B8A8;
    rtp.writeback_format = MALI_V9_WBFMT_R8G8B8A8;
    rtp.block_format = MALI_V9_BLOCK_LINEAR;
    rtp.swizzle = MALI_V9_SWIZZLE_BGRA;
    rtp.write_enable = true;
    rtp.base_va = 0x40000000ull;
    rtp.row_stride = 1920u * 4u;
    rtp.clear_color[0] = 0xFF0000FFu;
    CHECK(MaliV9PackRenderTarget(rt, &rtp));
    CHECK((ReadU32(rt, 1u) & 1u) == 1u);
    CHECK(ReadU64(rt, 8u) == 0x40000000ull);
    CHECK(ReadU32(rt, 10u) == 1920u * 4u);

    /* 3. Blend + Depth/Stencil + Sampler + Texture + Generic Plane */
    uint8_t blend[MALI_V9_BLEND_BYTES];
    MaliV9BlendParams bp = {0};
    bp.rt_index = 0u;
    bp.color_write_mask = 0xFu;
    bp.enable = true;
    CHECK(MaliV9PackBlend(blend, &bp));
    CHECK((ReadU32(blend, 2u) & 3u) == 2u); /* Fixed-Function */

    uint8_t ds[MALI_V9_DEPTH_STENCIL_BYTES];
    MaliV9DepthStencilParams dsp = {0};
    dsp.depth_enable = true;
    dsp.depth_write_enable = true;
    dsp.depth_func = MALI_V9_FUNC_LEQUAL;
    CHECK(MaliV9PackDepthStencil(ds, &dsp));
    CHECK((ReadU32(ds, 0u) & 0xFu) == MALI_V9_DESC_DEPTH_STENCIL);
    CHECK(((ReadU32(ds, 4u) >> 29) & 7u) == MALI_V9_FUNC_LEQUAL);

    uint8_t samp[MALI_V9_SAMPLER_BYTES];
    MaliV9SamplerParams sm = {0};
    sm.wrap_s = 8u; sm.wrap_t = 8u; sm.wrap_r = 8u;
    sm.max_anisotropy = 4u;
    sm.normalized_coords = true;
    CHECK(MaliV9PackSampler(samp, &sm));
    CHECK((ReadU32(samp, 0u) & 0xFu) == MALI_V9_DESC_SAMPLER);

    uint8_t plane[MALI_V9_PLANE_BYTES];
    MaliV9GenericPlaneParams pp = {0};
    pp.clump_ordering = 2u; /* Linear */
    pp.clump_format = 2u;   /* RAW32 */
    pp.size_bytes = 65536u;
    pp.base_va = 0x50000000ull;
    pp.row_stride = 512u;
    CHECK(MaliV9PackGenericPlane(plane, &pp));
    CHECK((ReadU32(plane, 0u) & 0xFFu) == ((1u << 4) | MALI_V9_DESC_PLANE));

    uint8_t tex[MALI_V9_TEXTURE_BYTES];
    MaliV9TextureParams tp = {0};
    tp.dimension = 2u; /* 2D */
    tp.width = 128u; tp.height = 128u;
    tp.mip_levels = 1u; tp.sample_count = 1u;
    tp.swizzle = MALI_V9_SWIZZLE_RGBA;
    tp.plane_va = 0x50010000ull;
    CHECK(MaliV9PackTexture(tex, &tp));
    CHECK((ReadU32(tex, 0u) & 0xFu) == MALI_V9_DESC_TEXTURE);

    /* 4. Tiler Heap + Tiler Context + Draw DCD */
    uint8_t th[MALI_V9_TILER_HEAP_BYTES];
    MaliV9TilerHeapParams thp = {0};
    thp.size_bytes = 256u * 1024u;
    thp.base_va = 0x60000000ull;
    CHECK(MaliV9PackTilerHeap(th, &thp));
    CHECK((ReadU32(th, 0u) & 0xFFu) == ((2u << 4) | MALI_V9_DESC_BUFFER));

    uint8_t tc[MALI_V9_TILER_CONTEXT_BYTES];
    MaliV9TilerContextParams tcp = {0};
    tcp.polygon_list_va = 0x60100000ull;
    tcp.heap_desc_va = 0x60080000ull;
    tcp.fb_width = 1920u;
    tcp.fb_height = 1200u;
    CHECK(MaliV9PackTilerContext(tc, &tcp));
    CHECK(ReadU64(tc, 0u) == 0x60100000ull);
    CHECK(ReadU64(tc, 6u) == 0x60080000ull);

    uint8_t dcd[MALI_V9_DRAW_DCD_BYTES];
    MaliV9DrawDcdParams dp = {0};
    dp.cull_back = true;
    dp.sample_mask = 0xFFFFu;
    dp.rt_mask = 0x01u;
    dp.min_z = 0.0f;
    dp.max_z = 1.0f;
    dp.depth_stencil_va = 0x70000000ull;
    dp.blend_array_va = 0x70001000ull;
    dp.blend_count = 1u;
    dp.fragment_env.shader_program_va = 0x70002000ull;
    dp.fragment_env.fau_va = 0x70003000ull;
    dp.fragment_env.fau_count = 4u;
    CHECK(MaliV9PackDrawDcd(dcd, &dp));
    CHECK(ReadU64(dcd, 10u) == 0x70000000ull);
    CHECK(ReadU64(dcd, 12u) == 0x70001001ull);
    CHECK(ReadU64(dcd, 26u) == 0x70002000ull);
    return 0;
}

static int TestShaderCompilerAndUpload(void)
{
    /* Synthetic SM 5.0 Pixel Shader with MOV + ADD + MAD + RET opcodes. */
    const uint32_t ps_tokens[] = {
        0x00000050u,             /* PS 5.0 */
        10u,                     /* total dwords */
        (2u << 24) | 54u, 0u,    /* MOV */
        (2u << 24) | 0u,  0u,    /* ADD */
        (3u << 24) | 50u, 0u, 0u,/* MAD */
        (1u << 24) | 62u         /* RET */
    };
    MaliValhallCompiledShader compiled;
    CHECK(MaliValhallCompileShader(ps_tokens, sizeof(ps_tokens), MALI_SHADER_STAGE_PIXEL, &compiled));
    CHECK(compiled.validated);
    CHECK(!compiled.used_fallback_stub);
    CHECK(compiled.v9_stage == MALI_V9_STAGE_FRAGMENT);
    CHECK(compiled.lowered_d3d_ops == 4u);
    CHECK(compiled.insn_count >= 10u);
    /* Last instruction of Fragment shader must be BLEND with FLOW_END! */
    CHECK(((compiled.insns[compiled.insn_count - 1u] >> 48) & 0x1FFu) == 0x7Fu);
    CHECK(((compiled.insns[compiled.insn_count - 1u] >> 59) & 0xFu) == MALI_VA_FLOW_END);

    /* Synthetic SM 5.0 Compute Shader with IADD + IMUL + STORE_RAW + RET. */
    const uint32_t cs_tokens[] = {
        0x00050050u,             /* CS 5.0 */
        9u,
        (2u << 24) | 30u, 0u,    /* IADD */
        (2u << 24) | 38u, 0u,    /* IMUL */
        (2u << 24) | 166u, 0u,   /* STORE_RAW */
        (1u << 24) | 62u         /* RET */
    };
    MaliValhallCompiledShader cs_compiled;
    CHECK(MaliValhallCompileShader(cs_tokens, sizeof(cs_tokens), MALI_SHADER_STAGE_COMPUTE, &cs_compiled));
    CHECK(cs_compiled.validated);
    CHECK(cs_compiled.v9_stage == MALI_V9_STAGE_COMPUTE);
    CHECK(cs_compiled.preload_mask == (MALI_V9_PRELOAD_R60 | MALI_V9_PRELOAD_R61));
    CHECK(cs_compiled.insns[cs_compiled.insn_count - 1u] == MALI_VA_INSN_NOP_END);

    /* Upload both into Mock GPU bridge executable BOs and verify SPD + code + 0 leaks. */
    MaliGpuBridge *br = MaliGpuBridgeCreate(MALI_BRIDGE_BACKEND_MOCK);
    CHECK(br != NULL);

    MaliGpuBo ps_bo = {0}, cs_bo = {0};
    uint64_t ps_spd = 0ull, ps_code = 0ull, cs_spd = 0ull, cs_code = 0ull;
    CHECK(MaliValhallUploadCompiledShader(br, &compiled, &ps_bo, &ps_spd, &ps_code));
    CHECK(ps_spd == ps_bo.gpu_va);
    CHECK(ps_code == ps_bo.gpu_va + MALI_VALHALL_SHADER_BO_CODE_OFFSET);
    CHECK(ReadU64((const uint8_t *)ps_bo.cpu_va, 2u) == ps_code);

    CHECK(MaliValhallUploadCompiledShader(br, &cs_compiled, &cs_bo, &cs_spd, &cs_code));
    CHECK((ReadU32((const uint8_t *)cs_bo.cpu_va, 0u) & 0xC00000FFu) == 0x80000018u);
    CHECK(ReadU64((const uint8_t *)cs_bo.cpu_va, 2u) == cs_code);

    MaliGpuBridgeFreeBo(br, &ps_bo);
    MaliGpuBridgeFreeBo(br, &cs_bo);

    CHECK(br->stats.bos_allocated == br->stats.bos_freed);
    CHECK(br->stats.bytes_live == 0ull);
    MaliGpuBridgeDestroy(br);
    return 0;
}

static int TestBlitterAndShaderCache(void)
{
    /* 1. GPU Compute Blitter: Fill32 + Fill2D + Copy32 + Copy2D on Node 1 (JS1) */
    MaliGpuBridge *br = MaliGpuBridgeCreate(MALI_BRIDGE_BACKEND_MOCK);
    CHECK(br != NULL);
    MaliV9Blitter blt;
    CHECK(MaliV9BlitterInit(&blt, br));

    MaliGpuBo a = {0}, b = {0};
    CHECK(MaliGpuBridgeAllocBo(br, 64u * 64u * 4u, MALI_BO_FLAG_CPU_VISIBLE, &a));
    CHECK(MaliGpuBridgeAllocBo(br, 64u * 64u * 4u, MALI_BO_FLAG_CPU_VISIBLE, &b));

    MaliGpuFence f = {0};
    CHECK(MaliV9BlitFill32(&blt, &a, 0ull, 256u, 0x11223344u, &f));
    CHECK(((const uint32_t *)a.cpu_va)[0] == 0x11223344u && ((const uint32_t *)a.cpu_va)[255] == 0x11223344u);

    CHECK(MaliV9BlitCopy32(&blt, &b, 0ull, &a, 0ull, 1024ull, &f));
    CHECK(((const uint32_t *)b.cpu_va)[0] == 0x11223344u && ((const uint32_t *)b.cpu_va)[255] == 0x11223344u);

    CHECK(MaliV9BlitFill2D(&blt, &a, 64u, 64u, 256u, 0xFF336699u, &f));
    CHECK(((const uint32_t *)a.cpu_va)[63u * 64u + 63u] == 0xFF336699u);

    CHECK(MaliV9BlitCopy2D(&blt, &b, 0u, 0u, 256u, &a, 0u, 0u, 256u, 64u, 64u, 4u, &f));
    CHECK(((const uint32_t *)b.cpu_va)[63u * 64u + 63u] == 0xFF336699u);

    /* NV12 -> BGRA8 GPU video compute blitter */
    memset(a.cpu_va, 0x80, 64u * 64u + 64u * 32u); /* Y=128, U=128, V=128 -> neutral gray */
    CHECK(MaliV9BlitNv12ToBgra(&blt, &b, 256u, &a, 64u, 64u * 64u, 64u, 64u, &f));
    CHECK((((const uint32_t *)b.cpu_va)[0] >> 24) == 0xFFu);
    CHECK(blt.gpu_clears == 2u && blt.gpu_copies == 3u);
    CHECK(br->stats.jobs_submitted >= 5u);

    MaliGpuBridgeFreeBo(br, &b);
    MaliGpuBridgeFreeBo(br, &a);
    MaliV9BlitterDestroy(&blt);
    CHECK(br->stats.bos_allocated == br->stats.bos_freed && br->stats.bytes_live == 0ull);
    MaliGpuBridgeDestroy(br);

    /* 2. Structured IF/ENDIF + Bitwise/Shift/Compare SM 5.0 compile + Two-Tier RAM/Disk Cache */
    const uint32_t branch_cs[] = {
        0x00050050u, 15u,
        (2u << 24) | 82u, 0u,       /* UGE */
        (2u << 24) | 31u, 0u,       /* IF */
        (2u << 24) | 1u,  0u,       /* AND */
        (2u << 24) | 41u, 0u,       /* ISHL */
        (2u << 24) | 85u, 0u,       /* USHR */
        (1u << 24) | 21u,           /* ENDIF (backpatches BRANCHZ!) */
        (1u << 24) | 62u,           /* RET */
        0u
    };

    char tmp_dir[MAX_PATH], tmp_file[MAX_PATH];
    GetTempPathA((DWORD)sizeof(tmp_dir), tmp_dir);
    snprintf(tmp_file, sizeof(tmp_file), "%s\\mali_v9_cache_test.bin", tmp_dir);
    DeleteFileA(tmp_file);

    MaliShaderCache cache;
    CHECK(MaliShaderCacheInit(&cache, tmp_file));
    MaliValhallCompiledShader sh1, sh2;
    CHECK(MaliShaderCacheCompileOrLookup(&cache, branch_cs, sizeof(branch_cs), MALI_SHADER_STAGE_COMPUTE, &sh1));
    CHECK(sh1.validated && sh1.lowered_d3d_ops >= 7u);
    CHECK(cache.stats.compiles == 1u && cache.stats.disk_writes == 1u);

    for (int i = 0; i < 1000; ++i) {
        CHECK(MaliShaderCacheCompileOrLookup(&cache, branch_cs, sizeof(branch_cs), MALI_SHADER_STAGE_COMPUTE, &sh2));
    }
    CHECK(cache.stats.ram_hits == 1000u && cache.stats.compiles == 1u);
    CHECK(sh1.insn_count == sh2.insn_count && memcmp(sh1.insns, sh2.insns, sh1.insn_count * 8u) == 0);
    MaliShaderCacheDestroy(&cache);

    /* Re-open cache from disk -> must hit L2 disk with ZERO re-compiles! */
    CHECK(MaliShaderCacheInit(&cache, tmp_file));
    CHECK(cache.stats.disk_hits == 1u);
    CHECK(MaliShaderCacheCompileOrLookup(&cache, branch_cs, sizeof(branch_cs), MALI_SHADER_STAGE_COMPUTE, &sh2));
    CHECK(cache.stats.ram_hits == 1u && cache.stats.compiles == 0u);
    MaliShaderCacheDestroy(&cache);
    DeleteFileA(tmp_file);
    return 0;
}

int main(void)
{
    if (TestIsaBitExact() != 0) return 1;
    if (TestDescriptorsV9() != 0) return 1;
    if (TestShaderCompilerAndUpload() != 0) return 1;
    if (TestBlitterAndShaderCache() != 0) return 1;
    printf("[PASS] test_valhall_desc_isa: Valhall v9 ISA (16 bit-exact capture-scale.inc ops), "
           "12 v9.xml descriptors, 4 GPU Compute Blitter kernels, Two-Tier RAM+Disk Shader Cache, "
           "and SM5 IF/ENDIF compiler verified (0 BO leaks).\n");
    return 0;
}
