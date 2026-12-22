/* SPDX-License-Identifier: MIT */
/*
 * D3D9Shader.h --
 *    D3D9 Shader Model 1.x / 2.0 / 3.0 bytecode to Gallium TGSI translator
 *    and Fixed-Function Pipeline (FFP) fallback shader builders.
 */

#ifndef D3D9_SHADER_H
#define D3D9_SHADER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct tgsi_token;

#define D3D9_MAX_VS_INPUTS     32
#define D3D9_MAX_SAMPLERS      16
#define D3D9_MAX_CONST_F       256
#define D3D9_MAX_CONST_I       16
#define D3D9_MAX_CONST_B       16
/* Constant buffer 0 layout (in vec4 units):
 *   [0 .. 255]   float4 constants c0..c255
 *   [256 .. 271] int4 constants   i0..i15 (stored as float4)
 *   [272 .. 287] bool constants   b0..b15 (stored as float4: 0.0f or 1.0f)
 *   [288]        PS alpha-test params: (ref, func, enable, 0.0f)
 *   [289]        PS FFP D3DRS_TEXTUREFACTOR (r, g, b, a)
 *   [290 .. 291] PS FFP stage 0..1 D3DTSS_CONSTANT (r, g, b, a)
 *                VS FFP: [288..291] WVP matrix, [292] viewport (2/w, -2/h, -1, 1)
 */
#define D3D9_CB_INT_BASE       256
#define D3D9_CB_BOOL_BASE      272
#define D3D9_CB_AUX_BASE       288
#define D3D9_CB_TOTAL_VEC4     296
#define D3D9_FFP_PS_MAX_STAGES 2

struct d3d9_ffp_vs_key {
   uint8_t rhw;       /* 0 or 1 */
   uint8_t has_col0;  /* 0 or 1 */
   uint8_t has_col1;  /* 0 or 1 */
   uint8_t tex_mask;  /* bit i = TEXCOORDi present (0..7) */
};

struct d3d9_ffp_stage_key {
   uint8_t has_tex;
   uint8_t color_op;
   uint8_t color_arg1;
   uint8_t color_arg2;
   uint8_t color_arg0;
   uint8_t alpha_op;
   uint8_t alpha_arg1;
   uint8_t alpha_arg2;
   uint8_t alpha_arg0;
   uint8_t texcoord_idx; /* 0..7 */
   uint8_t result_arg;   /* 0=CURRENT, 1=TEMP */
};

struct d3d9_ffp_ps_key {
   uint8_t has_col0;
   uint8_t has_col1;
   struct d3d9_ffp_stage_key st[D3D9_FFP_PS_MAX_STAGES];
};

struct d3d9_vs_input_map {
   uint8_t usage;       /* D3DDECLUSAGE_* */
   uint8_t usage_index; /* 0..15 */
   uint8_t reg_index;   /* vN */
   uint8_t tgsi_slot;   /* TGSI VS input index */
};

struct d3d9_shader_info {
   const struct tgsi_token *tokens;
   unsigned num_tokens;
   bool is_ps;
   uint8_t major_ver;
   uint8_t minor_ver;
   unsigned num_inputs;
   struct d3d9_vs_input_map vs_inputs[D3D9_MAX_VS_INPUTS];
   uint32_t sampler_mask;
   uint8_t sampler_target[D3D9_MAX_SAMPLERS]; /* TGSI_TEXTURE_* */
   unsigned max_const_f;
   bool uses_rel_addr;
   bool has_depth_out;
};

/* Translate D3D9 SM 1.x / 2.0 / 3.0 bytecode to TGSI tokens.
 * Caller frees out->tokens via ureg_free_tokens(). */
bool d3d9_translate_shader(const uint32_t *bytecode,
                           uint32_t byte_size,
                           struct d3d9_shader_info *out);

/* Built-in Fixed-Function Pipeline fallback shaders. */
const struct tgsi_token *d3d9_create_ffp_vs(const struct d3d9_ffp_vs_key *key,
                                            struct d3d9_shader_info *out);

const struct tgsi_token *d3d9_create_ffp_ps(const struct d3d9_ffp_ps_key *key,
                                            struct d3d9_shader_info *out);

/* Deterministic VS output <-> PS input TGSI_SEMANTIC_GENERIC slot mapping. */
unsigned d3d9_semantic_to_generic(unsigned usage, unsigned index);

#ifdef __cplusplus
}
#endif

#endif /* D3D9_SHADER_H */
