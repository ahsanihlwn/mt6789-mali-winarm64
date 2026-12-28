/*
 * Experimental Direct Native Panfrost Valhall v9 libpoly Geometry &
 * Tessellation Shader Support (ZERO Zink, ZERO Vulkan).
 *
 * Brand-new file — keeps production Gallium Panfrost untouched when
 * PANFROST_EXP_GL46 is not defined.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef PAN_EXP_POLY_H
#define PAN_EXP_POLY_H

#include <stdbool.h>
#include <stdint.h>
#include "compiler/nir/nir.h"
#include "poly/geometry.h"
#include "poly/tessellator.h"
#include "poly/nir/poly_nir.h"
#include "util/u_dynarray.h"
#include "pan_compiler.h"
#include "pan_screen.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Dedicated UBO slot carrying 64-bit GPU pointers to libpoly param buffers
 * (vertex_param_va, tess_param_va, geom_param_va, stat_sink_va, vbo_table_va).
 * Uses slot 14 so after PAN_UBO_SYSVALS (+1 shift) it stays at HW UBO 15 (< 16). */
#define PAN_EXP_POLY_PARAM_UBO 14u
#define PAN_EXP_POLY_MAX_VBOS  16u

struct pan_exp_poly_vbo_desc {
   uint64_t base_va;       /* offset 0  */
   uint32_t stride;        /* offset 8  */
   uint32_t divisor;       /* offset 12 */
   uint32_t num_comps;     /* offset 16 (1..4) */
   uint32_t elem_bytes;    /* offset 20 (bytes per component) */
   uint32_t pad[2];        /* offset 24..31 */
};

struct pan_exp_poly_param_ubo {
   uint64_t vertex_param_va;   /* offset 0  */
   uint64_t tess_param_va;     /* offset 8  */
   uint64_t geom_param_va;     /* offset 16 */
   uint64_t stat_sink_va;      /* offset 24 */
   uint64_t ro_sink_va;        /* offset 32 */
   uint64_t vbo_table_va;      /* offset 40 */
   uint32_t provoking_last;    /* offset 48 */
   uint32_t input_topology;    /* offset 52 */
   uint32_t first_vertex;      /* offset 56 */
   uint32_t base_instance;     /* offset 60 */
   uint32_t draw_id;           /* offset 64 */
   uint32_t pad;               /* offset 68 */
};

struct pan_exp_poly_compiled_stage {
   struct util_dynarray binary;
   struct pan_shader_info info;
   bool valid;
};

struct pan_exp_poly_gs_bundle {
   struct poly_gs_info gs_info;
   struct pan_exp_poly_compiled_stage gs_main;   /* Compute shader */
   struct pan_exp_poly_compiled_stage gs_count;  /* Compute shader */
   struct pan_exp_poly_compiled_stage pre_gs;    /* Compute shader (optional) */
   struct pan_exp_poly_compiled_stage gs_copy;   /* Hardware VS */
   bool valid;
};

struct pan_exp_poly_shader_cso {
   mesa_shader_stage stage;
   nir_shader *nir;
   struct pipe_stream_output_info stream_output;
   /* Compiled Valhall v9 ISA products (for offline validation & metadata) */
   struct pan_exp_poly_gs_bundle gs;
   struct pan_exp_poly_compiled_stage tcs_cs;
   struct pan_exp_poly_compiled_stage tes_hw_vs;
   struct pan_exp_poly_compiled_stage tes_sw_cs;
   /* Live Gallium CSOs on pipe_context for draw-time multi-pass dispatch */
   void *gs_main_cs_cso;
   void *gs_count_cs_cso;
   void *pre_gs_cs_cso;
   void *gs_copy_vs_cso;
   void *tcs_cs_cso;
   void *tes_hw_vs_cso;
   void *tes_sw_cs_cso;
   /* Tessellation metadata */
   uint64_t tcs_per_vertex_outputs;
   uint32_t tcs_output_stride;
   uint32_t tcs_patch_constants;
   uint32_t tcs_vertices_out;
   uint64_t tes_outputs_written;
};

/* Runtime draw-time dispatch counters (used for diagnostics & offline unit tests) */
struct pan_exp_poly_dispatch_stats {
   uint32_t draws_intercepted;
   uint32_t sw_vs_dispatches;
   uint32_t tcs_dispatches;
   uint32_t tessellator_patches;
   uint32_t tessellator_indices;
   uint32_t tes_sw_dispatches;
   uint32_t gs_count_dispatches;
   uint32_t pre_gs_dispatches;
   uint32_t gs_main_dispatches;
   uint32_t hw_rast_draws;
};

/* Lower all libpoly param-buffer & query intrinsics into PAN_EXP_POLY_PARAM_UBO */
bool pan_exp_poly_lower_param_buffers(nir_shader *nir, unsigned ubo_slot);

/* Lower vertex shader load_input intrinsics to 64-bit global VBO table fetches
 * so SW VS executes cleanly as a Valhall v9 compute shader. */
bool pan_exp_poly_lower_sw_vs_inputs(nir_shader *nir, unsigned ubo_slot);

/* CPU-exact OpenGL 4.6 patch tessellator matching poly_tess_params / poly_tess_point */
uint32_t pan_exp_poly_tessellate_patches(
   enum tess_primitive_mode prim_mode,
   enum poly_tess_partitioning partitioning,
   bool point_mode,
   bool ccw,
   uint32_t nr_patches,
   const float *tcs_buf_floats,
   uint32_t tcs_stride_el,
   const float default_outer[4],
   const float default_inner[2],
   struct poly_tess_point *out_coords,
   uint32_t max_coords,
   uint32_t *out_coord_allocs,
   uint32_t *out_indices,
   uint32_t max_indices);

/* Query draw-time dispatch stats for a pipe_context (useful in selftests) */
bool pan_exp_poly_get_dispatch_stats(struct pipe_context *pipe,
                                     struct pan_exp_poly_dispatch_stats *out);

/* Execute draw-time libpoly pipeline directly (also installed on pipe->draw_vbo) */
void pan_exp_poly_draw_vbo(struct pipe_context *pipe,
                           const struct pipe_draw_info *info,
                           unsigned drawid_offset,
                           const struct pipe_draw_indirect_info *indirect,
                           const struct pipe_draw_start_count_bias *draws,
                           unsigned num_draws);

/* Compile a NIR shader stage directly to ARM Mali-G57 MC2 Valhall v9 ISA
 * via libpoly + pan_preprocess_nir + pan_postprocess_nir + bifrost_compile_shader_nir.
 * Works both inside a live Gallium context and in offline Valhall v9 selftests. */
bool pan_exp_poly_compile_gs_to_valhall(uint64_t gpu_id, uint32_t gpu_variant,
                                        const nir_shader *gs_in,
                                        struct pan_exp_poly_gs_bundle *out);

bool pan_exp_poly_compile_tcs_to_valhall(uint64_t gpu_id, uint32_t gpu_variant,
                                         const nir_shader *tcs_in,
                                         struct pan_exp_poly_compiled_stage *out);

bool pan_exp_poly_compile_tes_to_valhall(uint64_t gpu_id, uint32_t gpu_variant,
                                         const nir_shader *tes_in,
                                         bool to_hw_vs,
                                         struct pan_exp_poly_compiled_stage *out);

bool pan_exp_poly_compile_sw_vs_to_valhall(uint64_t gpu_id, uint32_t gpu_variant,
                                           const nir_shader *vs_in,
                                           struct pan_exp_poly_compiled_stage *out);

void pan_exp_poly_stage_fini(struct pan_exp_poly_compiled_stage *s);
void pan_exp_poly_gs_bundle_fini(struct pan_exp_poly_gs_bundle *b);

/* Screen & Context integration */
struct pan_exp_gl46_ctx;
void pan_exp_poly_init_screen_caps(struct panfrost_screen *screen);
void pan_exp_poly_init_context(struct pipe_context *pipe);
void pan_exp_poly_destroy_context(struct pipe_context *pipe,
                                  struct pan_exp_gl46_ctx *ext);

#ifdef __cplusplus
}
#endif

#endif /* PAN_EXP_POLY_H */
