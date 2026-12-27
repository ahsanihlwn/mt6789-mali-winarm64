/*
 * Experimental Direct Native Panfrost Valhall v9 OpenGL 4.6 Support
 * (ZERO Zink, ZERO Vulkan, ZERO Spoofing).
 *
 * Brand-new file — keeps production Gallium Panfrost untouched unless
 * compiled with -DPANFROST_EXP_GL46=1.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef PAN_EXP_GL46_H
#define PAN_EXP_GL46_H

#include <stdbool.h>
#include <stdint.h>
#include "compiler/nir/nir.h"
#include "pipe/p_context.h"
#include "pipe/p_state.h"
#include "pan_screen.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PAN_EXP_MAX_VIEWPORTS 16
#define PAN_EXP_VIEWPORT_UBO  13u

struct pan_exp_viewport_ubo_entry {
   float scale[4];
   float translate[4];
};

struct pan_exp_poly_shader_cso;
struct pan_exp_poly_ctx;
struct pan_varying_layout;

/* Side-table state per pipe_context (avoids modifying struct panfrost_context). */
struct pan_exp_gl46_ctx {
   struct pipe_context *pipe;

   /* Saved original vtable entries */
   void (*orig_set_viewport_states)(struct pipe_context *, unsigned, unsigned,
                                    const struct pipe_viewport_state *);
   void (*orig_set_scissor_states)(struct pipe_context *, unsigned, unsigned,
                                   const struct pipe_scissor_state *);
   void *(*orig_create_vertex_elements_state)(struct pipe_context *, unsigned,
                                              const struct pipe_vertex_element *);
   struct pipe_query *(*orig_create_query)(struct pipe_context *, unsigned,
                                           unsigned);
   bool (*orig_begin_query)(struct pipe_context *, struct pipe_query *);
   bool (*orig_end_query)(struct pipe_context *, struct pipe_query *);
   bool (*orig_get_query_result)(struct pipe_context *, struct pipe_query *,
                                 bool, union pipe_query_result *);

   void (*orig_draw_vbo)(struct pipe_context *,
                         const struct pipe_draw_info *,
                         unsigned,
                         const struct pipe_draw_indirect_info *,
                         const struct pipe_draw_start_count_bias *,
                         unsigned);

   /* ARB_viewport_array: 16 viewports + 16 scissors */
   struct pipe_viewport_state viewports[PAN_EXP_MAX_VIEWPORTS];
   struct pipe_scissor_state scissors[PAN_EXP_MAX_VIEWPORTS];
   uint32_t viewport_valid_mask;
   uint32_t scissor_valid_mask;

   /* libpoly GS / Tessellation bound states & draw-time runtime state */
   struct pan_exp_poly_shader_cso *bound_gs;
   struct pan_exp_poly_shader_cso *bound_tcs;
   struct pan_exp_poly_shader_cso *bound_tes;
   struct pan_exp_poly_ctx *poly_ctx;
   float default_outer_level[4];
   float default_inner_level[2];
   uint8_t patch_vertices;
};

/* Valhall v9 NIR compiler options with full Soft-FP64 enabled */
const nir_shader_compiler_options *pan_exp_gl46_get_nir_options_v9(bool merge_wg);

/* Retrieve per-context GL 4.6 side-table state */
struct pan_exp_gl46_ctx *pan_exp_gl46_get_ctx(struct pipe_context *pipe);

/* Screen / Context lifecycle hooks (gated behind #ifdef PANFROST_EXP_GL46) */
void pan_exp_gl46_screen_init(struct panfrost_screen *screen);
void pan_exp_gl46_screen_destroy(struct pipe_screen *pscreen);
void pan_exp_gl46_context_init(struct pipe_context *pipe);
void pan_exp_gl46_context_destroy(struct pipe_context *pipe);

/* Real ARB_cull_distance lowering passes for Valhall v9 VS and FS shaders */
bool pan_exp_gl46_lower_cull_distance(nir_shader *nir);
bool pan_exp_gl46_lower_cull_distance_fs(nir_shader *nir,
                                         const struct pan_varying_layout *vs_layout);

/* Real ARB_viewport_array 16-viewport transform lowering for Valhall v9 VS */
bool pan_exp_gl46_lower_viewport_array(nir_shader *nir);

/* Experimental Win32 two-tier shader cache telemetry / verification helpers */
struct pan_exp_cache_stats {
   uint32_t ram_hits;
   uint32_t disk_hits;
   uint32_t misses;
   uint32_t stores;
   uint32_t disk_writes;
   uint32_t corrupt_evictions;
   bool disk_enabled;
};

struct disk_cache;
struct panfrost_uncompiled_shader;
struct panfrost_shader_key;

void pan_exp_disk_cache_get_stats(struct disk_cache *cache,
                                  struct pan_exp_cache_stats *out);
bool pan_exp_disk_cache_get_entry_path(
   struct disk_cache *cache,
   const struct panfrost_uncompiled_shader *uncompiled,
   const struct panfrost_shader_key *key,
   wchar_t *out_path, size_t out_path_cap);

#ifdef __cplusplus
}
#endif

#endif /* PAN_EXP_GL46_H */
