/* SPDX-License-Identifier: MIT */
/*
 * mali_dxbc_valhall_compiler.c - Modular, stateless ARM Mali-G57 MC2 (Valhall v9)
 * Direct3D SM4/SM5 DXBC -> TGSI -> NIR -> 64-bit Valhall v9 ISA compiler plugin.
 *
 * ZERO Vulkan / SPIR-V / vulkan-1.dll / Gallium pipe_context / libdrm runtime
 * dependency. Dynamically loaded by experimental/gpu-bridge/mali_mesa_dxil_bridge.c
 * for direct-native D3D10/11/12 shader compilation on ARM64 Mali-G57 silicon.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdarg.h>

#include "ShaderParse.h"
#include "nir/tgsi_to_nir.h"
#include "compiler/nir/nir.h"
#include "compiler/glsl_types.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/bifrost/bifrost_compile.h"
#include "panfrost/model/pan_model.h"
#include "gallium/drivers/panfrost/pan_context.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"
#include "util/u_memory.h"

/* Satisfy ShaderParse.c / ShaderTGSI.c debug symbols without pulling d3d10umd Debug.cpp. */
#ifndef st_debug
unsigned long st_debug = 0;
#endif

void DebugPrintf(const char *format, ...)
{
    (void)format;
}

void AssertFail(const char *expr, const char *file, unsigned line, const char *function)
{
    (void)expr; (void)file; (void)line; (void)function;
}

void dx10_shader_dump_tokens(const unsigned *code)
{
    (void)code;
}

/* Versioned C ABI shared with experimental/gpu-bridge/include/mali_mesa_dxil_bridge.h */
#define MALI_DXBC_COMPILER_ABI_VERSION 1u

/* MT6789 Mali-G57 MC2 exact hardware GPU_ID (Valhall v9, r0p0) */
#define MALI_G57_MC2_GPU_ID 0x90930000ull

#define FOURCC_DXBC 0x43425844u
#define FOURCC_SHDR 0x52444853u
#define FOURCC_SHEX 0x58454853u

typedef struct MaliDxbcValhallResult {
    uint32_t  struct_size;
    uint32_t  stage;            /* MaliShaderStage: 1=VS,2=PS,3=GS,4=HS,5=DS,6=CS */
    uint32_t  v9_stage;         /* 1=COMPUTE, 2=FRAGMENT, 3=VERTEX */
    uint32_t  work_reg_count;
    uint32_t  tls_size;
    uint32_t  wls_size;
    uint32_t  fau_count;
    uint32_t  ubo_count;
    uint32_t  texture_count;
    uint32_t  sampler_count;
    uint16_t  preload_mask;
    uint16_t  reserved;
    uint32_t  code_bytes;
    uint32_t  out_insns_cap;
    uint64_t *out_insns;
} MaliDxbcValhallResult;

static uint32_t RdU32(const uint8_t *p)
{
    uint32_t v = 0u;
    memcpy(&v, p, sizeof(v));
    return v;
}

static const uint32_t *ExtractTokenStream(const void *bytecode, size_t byte_len, uint32_t *out_dwords)
{
    *out_dwords = 0u;
    if (!bytecode || byte_len < 16u)
        return NULL;

    const uint8_t *b = (const uint8_t *)bytecode;
    const uint32_t magic = RdU32(b);
    if (magic == FOURCC_DXBC && byte_len >= 32u) {
        const uint32_t chunks = RdU32(b + 28u);
        if (chunks == 0u || chunks > 64u || 32u + (size_t)chunks * 4u > byte_len)
            return NULL;
        for (uint32_t i = 0u; i < chunks; ++i) {
            const uint32_t off = RdU32(b + 32u + (size_t)i * 4u);
            if ((size_t)off + 8u > byte_len)
                continue;
            const uint32_t fcc = RdU32(b + off);
            const uint32_t sz  = RdU32(b + off + 4u);
            if ((fcc == FOURCC_SHDR || fcc == FOURCC_SHEX) &&
                sz >= 16u && (size_t)off + 8u + (size_t)sz <= byte_len) {
                *out_dwords = sz / 4u;
                return (const uint32_t *)(b + off + 8u);
            }
        }
        return NULL;
    }

    const uint32_t dwords = RdU32(b + 4u);
    if (dwords >= 4u && (size_t)dwords * 4u <= byte_len) {
        *out_dwords = dwords;
        return (const uint32_t *)b;
    }
    return NULL;
}

static mesa_shader_stage MapD3dProgramTypeToMesa(uint32_t prog_type)
{
    switch (prog_type) {
    case 0u: return MESA_SHADER_FRAGMENT; /* D3D10_SB_PIXEL_SHADER */
    case 1u: return MESA_SHADER_VERTEX;   /* D3D10_SB_VERTEX_SHADER */
    case 2u: return MESA_SHADER_GEOMETRY; /* D3D10_SB_GEOMETRY_SHADER */
    case 3u: return MESA_SHADER_TESS_CTRL;/* D3D11_SB_HULL_SHADER */
    case 4u: return MESA_SHADER_TESS_EVAL;/* D3D11_SB_DOMAIN_SHADER */
    case 5u: return MESA_SHADER_COMPUTE;  /* D3D11_SB_COMPUTE_SHADER */
    default: return MESA_SHADER_NONE;
    }
}

static uint32_t MapMesaStageToMali(mesa_shader_stage st)
{
    switch (st) {
    case MESA_SHADER_VERTEX:   return 1u; /* MALI_SHADER_STAGE_VERTEX */
    case MESA_SHADER_FRAGMENT: return 2u; /* MALI_SHADER_STAGE_PIXEL */
    case MESA_SHADER_GEOMETRY: return 3u; /* MALI_SHADER_STAGE_GEOMETRY */
    case MESA_SHADER_TESS_CTRL:return 4u; /* MALI_SHADER_STAGE_HULL */
    case MESA_SHADER_TESS_EVAL:return 5u; /* MALI_SHADER_STAGE_DOMAIN */
    case MESA_SHADER_COMPUTE:  return 6u; /* MALI_SHADER_STAGE_COMPUTE */
    default:                   return 0u;
    }
}

static uint32_t MapMesaStageToV9(mesa_shader_stage st)
{
    switch (st) {
    case MESA_SHADER_FRAGMENT: return 2u; /* MALI_V9_STAGE_FRAGMENT */
    case MESA_SHADER_VERTEX:   return 3u; /* MALI_V9_STAGE_VERTEX */
    default:                   return 1u; /* MALI_V9_STAGE_COMPUTE */
    }
}

__declspec(dllexport) uint32_t __cdecl MaliDxbcCompilerGetAbiVersion(void)
{
    return MALI_DXBC_COMPILER_ABI_VERSION;
}

static unsigned
dxbc_glsl_type_size(const struct glsl_type *type, bool bindless)
{
    (void)bindless;
    return (unsigned)glsl_count_attribute_slots(type, false);
}

static int CompileInner(const uint32_t *stream, uint32_t stream_dwords,
                        MaliDxbcValhallResult *out_res)
{
    const uint32_t ver_tok   = stream[0];
    const uint32_t prog_type = (ver_tok >> 16) & 0xFFFFu;
    const uint32_t major     = (ver_tok >> 4) & 0xFu;

    /* Only handle real SM4/SM5 VS/PS/CS streams; reject synthetic/unsupported stages cleanly. */
    if (major < 4u || major > 5u)
        return 0;

    mesa_shader_stage mesa_stage = MapD3dProgramTypeToMesa(prog_type);
    /* ShaderTGSI.c translates SM4/SM5 VS and PS cleanly (CS hits UNREACHABLE in ShaderTGSI). */
    if (mesa_stage != MESA_SHADER_VERTEX &&
        mesa_stage != MESA_SHADER_FRAGMENT) {
        return 0;
    }

    if (stream[1] < 4u || stream[1] > stream_dwords)
        return 0;

    /* Mesa NIR requires the glsl_type singleton table to be initialized once. */
    glsl_type_singleton_init_or_ref();

    /* Stage 1: Direct3D SM4/SM5 bytecode -> TGSI (zero Vulkan, zero pipe_context) */
    unsigned output_mapping[64];
    memset(output_mapping, 0, sizeof(output_mapping));
    const struct tgsi_token *tokens = Shader_tgsi_translate(stream, output_mapping);
    if (!tokens)
        return 0;

    /* Stage 2: TGSI -> NIR using exact Mali-G57 Valhall v9 compiler options */
    const nir_shader_compiler_options *nir_opts =
        pan_get_nir_shader_compiler_options(9, mesa_stage, false);
    if (!nir_opts) {
        FREE((void *)tokens);
        return 0;
    }

    nir_shader *s = tgsi_to_nir_noscreen(tokens, nir_opts);
    FREE((void *)tokens);
    if (!s)
        return 0;

    /* Stage 3: Exact ttn_finalize_nir() + panfrost_create_shader_state() lowering
     * (without needing a pipe_screen or pipe_context) -> full Valhall v9 ISA! */
    const uint64_t gpu_id = MALI_G57_MC2_GPU_ID;
    NIR_PASS(_, s, nir_lower_continue_constructs);
    NIR_PASS(_, s, nir_lower_returns);
    NIR_PASS(_, s, nir_lower_vars_to_ssa);
    NIR_PASS(_, s, nir_lower_reg_intrinsics_to_ssa);
    NIR_PASS(_, s, nir_lower_global_vars_to_local);
    NIR_PASS(_, s, nir_split_var_copies);
    NIR_PASS(_, s, nir_lower_var_copies);
    NIR_PASS(_, s, nir_lower_system_values);

    const struct nir_lower_tex_options tex_opts = { .lower_rect = true };
    NIR_PASS(_, s, nir_lower_tex, &tex_opts);
    NIR_PASS(_, s, nir_lower_uniforms_to_ubo, false, false);
    if (s->options->lower_int64_options)
        NIR_PASS(_, s, nir_lower_int64);
    NIR_PASS(_, s, nir_lower_samplers);
    nir_shader_gather_info(s, nir_shader_get_entrypoint(s));

    if (mesa_stage == MESA_SHADER_FRAGMENT &&
        s->info.fs.origin_upper_left && !s->info.fs.pixel_center_integer) {
        NIR_PASS(_, s, nir_lower_wpos_center);
        s->info.fs.pixel_center_integer = true;
    }

    pan_preprocess_nir(s, gpu_id);

    if (!s->info.io_lowered) {
        NIR_PASS(_, s, nir_lower_indirect_derefs_to_if_else_trees,
                 nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
        NIR_PASS(_, s, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
                 dxbc_glsl_type_size, nir_lower_io_use_interpolated_input_intrinsics);
        NIR_PASS(_, s, nir_opt_constant_folding);
    }

    struct pan_compile_inputs inputs;
    memset(&inputs, 0, sizeof(inputs));
    inputs.gpu_id = gpu_id;
    inputs.gpu_variant = 0;
    inputs.no_idvs = (mesa_stage == MESA_SHADER_VERTEX);
    inputs.robust_descriptors = true;
    inputs.fau.promote_immediates = true;
    if (mesa_stage == MESA_SHADER_FRAGMENT &&
        (s->info.outputs_written & BITFIELD_BIT(FRAG_RESULT_COLOR))) {
        inputs.fragcolor_nr_cbufs = 1;
    }

    struct pan_varying_layout vs_layout;
    memset(&vs_layout, 0, sizeof(vs_layout));
    if (mesa_stage == MESA_SHADER_VERTEX) {
        pan_varying_collect_formats(&vs_layout, s, gpu_id);
        pan_build_varying_layout_compact(&vs_layout, s, gpu_id);
        inputs.varying_layout = &vs_layout;
    }

    struct pan_shader_info info;
    memset(&info, 0, sizeof(info));

    NIR_PASS(_, s, panfrost_nir_lower_res_indices, gpu_id);
    pan_postprocess_nir(s, &inputs, &info);

    if (mesa_stage == MESA_SHADER_VERTEX) {
        NIR_PASS(_, s, nir_inline_sysval,
                 nir_intrinsic_load_noperspective_varyings_pan, 0);
    }

    struct panfrost_sysvals sysvals;
    memset(&sysvals, 0, sizeof(sysvals));
    NIR_PASS(_, s, panfrost_nir_lower_sysvals, pan_arch(gpu_id), &sysvals);
    if (sysvals.sysval_count != 0)
        inputs.fau.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);

    struct util_dynarray binary = UTIL_DYNARRAY_INIT;
    bifrost_compile_shader_nir(s, &inputs, &binary, &info);
    ralloc_free(s);

    if (binary.size == 0 || (binary.size & 7u) != 0) {
        util_dynarray_fini(&binary);
        return 0;
    }

    const uint32_t insn_count = (uint32_t)(binary.size / sizeof(uint64_t));
    out_res->stage          = MapMesaStageToMali(mesa_stage);
    out_res->v9_stage       = MapMesaStageToV9(mesa_stage);
    out_res->work_reg_count = info.work_reg_count;
    out_res->tls_size       = info.tls_size;
    out_res->wls_size       = info.wls_size;
    out_res->fau_count      = info.fau.count;
    out_res->ubo_count      = info.ubo_count;
    out_res->texture_count  = info.texture_count;
    out_res->sampler_count  = info.sampler_count;
    out_res->preload_mask   = (uint16_t)(info.preload >> 48);
    out_res->code_bytes     = (uint32_t)binary.size;

    int ok = 0;
    if (out_res->out_insns && insn_count <= out_res->out_insns_cap) {
        memcpy(out_res->out_insns, binary.data, binary.size);
        ok = 1;
    }

    util_dynarray_fini(&binary);
    return ok;
}

static bool ValidateSmTokenStream(const uint32_t *stream, uint32_t stream_dwords)
{
    if (!stream || stream_dwords < 4u)
        return false;
    const uint32_t declared_dwords = stream[1];
    if (declared_dwords < 4u || declared_dwords > stream_dwords)
        return false;
    uint32_t pc = 2u;
    uint32_t op_count = 0u;
    while (pc < declared_dwords) {
        const uint32_t tok = stream[pc];
        const uint32_t op  = tok & 0x7FFu;
        uint32_t len = (tok >> 24) & 0x7Fu;
        /* CustomData (opcode 11) carries its length in stream[pc + 1]. */
        if (op == 11u) {
            if (pc + 1u >= declared_dwords)
                return false;
            len = stream[pc + 1u];
            if (len < 2u || pc + len > declared_dwords)
                return false;
        } else {
            if (len == 0u || pc + len > declared_dwords)
                return false;
        }
        pc += len;
        op_count++;
    }
    return (pc == declared_dwords) && (op_count >= 1u);
}

__declspec(dllexport) int __cdecl MaliDxbcCompileToValhallV9(
    const void *bytecode,
    size_t byte_len,
    uint32_t hint_stage,
    MaliDxbcValhallResult *out_res)
{
    (void)hint_stage;
    if (!bytecode || byte_len < 16u || !out_res ||
        out_res->struct_size < sizeof(MaliDxbcValhallResult)) {
        return 0;
    }

    uint32_t stream_dwords = 0u;
    const uint32_t *stream = ExtractTokenStream(bytecode, byte_len, &stream_dwords);
    if (!ValidateSmTokenStream(stream, stream_dwords))
        return 0;

    return CompileInner(stream, stream_dwords, out_res);
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    (void)hinst; (void)reason; (void)reserved;
    return TRUE;
}
