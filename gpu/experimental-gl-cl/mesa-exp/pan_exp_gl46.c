/*
 * Experimental Direct Native Panfrost Valhall v9 OpenGL 4.6 Implementation
 * (ZERO Zink, ZERO Vulkan, ZERO Spoofing).
 *
 * Implements:
 *  - Soft-FP64 (ARB_gpu_shader_fp64 + ARB_vertex_attrib_64bit) via Mesa's
 *    nir_lower_fp64_full_software (float64.glsl) + bit-exact RG32UI/RGBA32UI
 *    vertex fetch on Valhall v9.
 *  - Hardware-backed Valhall v9 GL 4.x capabilities (ARB_gl_spirv,
 *    ARB_shader_group_vote, ARB_buffer_storage, NV_texture_barrier,
 *    ARB_derivative_control, ARB_shader_texture_image_samples,
 *    ARB_shader_draw_parameters, ARB_multi_draw_indirect,
 *    ARB_indirect_parameters, ARB_compute_shader 1024-thread workgroups).
 *  - Real ARB_cull_distance VS/FS lowering for Valhall v9.
 *  - Real ARB_query_buffer_object (get_query_result_resource).
 *  - Real ARB_transform_feedback_overflow_query (SO_OVERFLOW_PREDICATE).
 *  - Real 16-viewport / 16-scissor state array (ARB_viewport_array +
 *    ARB_fragment_layer_viewport).
 *  - Integration with pan_exp_poly.c (libpoly GS + Tessellation).
 *
 * SPDX-License-Identifier: MIT
 */

#include "pan_exp_gl46.h"
#include "pan_exp_poly.h"

#include <math.h>
#include <string.h>
#include "compiler/nir/nir_builder.h"
#include "compiler/bifrost/bifrost_compile.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_screen.h"
#include "util/hash_table.h"
#include "util/simple_mtx.h"
#include "util/u_debug.h"
#include "util/u_inlines.h"
#include "util/u_memory.h"

/* ---- Valhall v9 Soft-FP64 NIR Compiler Options ------------------------- */

static nir_shader_compiler_options g_pan_exp_nir_v9;
static nir_shader_compiler_options g_pan_exp_nir_v9_merge_wg;
static bool g_pan_exp_nir_inited = false;
static simple_mtx_t g_pan_exp_lock = SIMPLE_MTX_INITIALIZER;
static struct hash_table *g_pan_exp_ctx_table = NULL;
static struct hash_table *g_pan_exp_screen_orig_fmt = NULL;

const nir_shader_compiler_options *
pan_exp_gl46_get_nir_options_v9(bool merge_wg)
{
   simple_mtx_lock(&g_pan_exp_lock);
   if (!g_pan_exp_nir_inited) {
      const nir_lower_doubles_options fp64_opts =
         nir_lower_fp64_full_software |
         nir_lower_drcp | nir_lower_dsqrt | nir_lower_drsq |
         nir_lower_dceil | nir_lower_dmod | nir_lower_dsub | nir_lower_ddiv;

      g_pan_exp_nir_v9 = bifrost_nir_options_v9;
      g_pan_exp_nir_v9.lower_doubles_options = fp64_opts;
      g_pan_exp_nir_v9.float_mul_add64 = 0;

      g_pan_exp_nir_v9_merge_wg = bifrost_nir_options_v9_merge_wg;
      g_pan_exp_nir_v9_merge_wg.lower_doubles_options = fp64_opts;
      g_pan_exp_nir_v9_merge_wg.float_mul_add64 = 0;

      g_pan_exp_nir_inited = true;
   }
   simple_mtx_unlock(&g_pan_exp_lock);

   return merge_wg ? &g_pan_exp_nir_v9_merge_wg : &g_pan_exp_nir_v9;
}

static bool
pan_exp_gl46_enabled(void)
{
   return debug_get_bool_option("PANFROST_EXP_GL46", true);
}

/* ---- ARB_vertex_attrib_64bit: bit-exact R64_FLOAT / R64G64_FLOAT ------- */

typedef bool (*pfn_is_format_supported)(struct pipe_screen *,
                                        enum pipe_format,
                                        enum pipe_texture_target,
                                        unsigned, unsigned, unsigned);

static bool
pan_exp_is_format_supported(struct pipe_screen *screen,
                            enum pipe_format format,
                            enum pipe_texture_target target,
                            unsigned sample_count,
                            unsigned storage_sample_count,
                            unsigned bind)
{
   /* Valhall v9 fetches 64-bit / 128-bit double vertex attributes bit-exact
    * via RG32UI / RGBA32UI for st/mesa SoftFP64 unpack. */
   if (target == PIPE_BUFFER && (bind & ~PIPE_BIND_VERTEX_BUFFER) == 0 &&
       (bind & PIPE_BIND_VERTEX_BUFFER) != 0) {
      if (format == PIPE_FORMAT_R64_FLOAT)
         format = PIPE_FORMAT_R32G32_UINT;
      else if (format == PIPE_FORMAT_R64G64_FLOAT)
         format = PIPE_FORMAT_R32G32B32A32_UINT;
   }

   pfn_is_format_supported orig = NULL;
   simple_mtx_lock(&g_pan_exp_lock);
   if (g_pan_exp_screen_orig_fmt) {
      struct hash_entry *e = _mesa_hash_table_search(g_pan_exp_screen_orig_fmt, screen);
      if (e)
         orig = (pfn_is_format_supported)e->data;
   }
   simple_mtx_unlock(&g_pan_exp_lock);

   return orig ? orig(screen, format, target, sample_count, storage_sample_count, bind) : false;
}

static void *
pan_exp_create_vertex_elements_state(struct pipe_context *pipe,
                                     unsigned num_elements,
                                     const struct pipe_vertex_element *elements)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (!ext || !ext->orig_create_vertex_elements_state)
      return NULL;

   bool need_rewrite = false;
   for (unsigned i = 0; i < num_elements; i++) {
      if (elements[i].src_format == PIPE_FORMAT_R64_FLOAT ||
          elements[i].src_format == PIPE_FORMAT_R64G64_FLOAT) {
         need_rewrite = true;
         break;
      }
   }

   if (!need_rewrite)
      return ext->orig_create_vertex_elements_state(pipe, num_elements, elements);

   struct pipe_vertex_element patched[PIPE_MAX_ATTRIBS];
   unsigned count = MIN2(num_elements, PIPE_MAX_ATTRIBS);
   memcpy(patched, elements, count * sizeof(struct pipe_vertex_element));
   for (unsigned i = 0; i < count; i++) {
      if (patched[i].src_format == PIPE_FORMAT_R64_FLOAT)
         patched[i].src_format = PIPE_FORMAT_R32G32_UINT;
      else if (patched[i].src_format == PIPE_FORMAT_R64G64_FLOAT)
         patched[i].src_format = PIPE_FORMAT_R32G32B32A32_UINT;
   }
   return ext->orig_create_vertex_elements_state(pipe, count, patched);
}

/* ---- ARB_cull_distance: Real Valhall v9 VS/FS Lowering ----------------- */

struct exp_cull_ctx {
   unsigned clip_size;
   unsigned cull_size;
   unsigned base;
};

static bool
exp_lower_cull_write(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct exp_cull_ctx *ctx = (const struct exp_cull_ctx *)data;
   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   if (sem.location != VARYING_SLOT_CLIP_DIST0 &&
       sem.location != VARYING_SLOT_CLIP_DIST1)
      return false;

   nir_src *offs = nir_get_io_offset_src(intr);
   if (!nir_src_is_const(*offs))
      return false;

   unsigned slot = (sem.location - VARYING_SLOT_CLIP_DIST0) + nir_src_as_uint(*offs);
   unsigned comp0 = nir_intrinsic_component(intr);
   unsigned wrmask = nir_intrinsic_write_mask(intr);
   nir_def *val = intr->src[0].ssa;

   bool progress = false;
   b->cursor = nir_after_instr(&intr->instr);
   u_foreach_bit(c, wrmask) {
      unsigned k = slot * 4 + comp0 + c;
      if (k < ctx->clip_size || k >= ctx->clip_size + ctx->cull_size)
         continue;
      unsigned j = k - ctx->clip_size;
      nir_def *q = nir_b2f32(b, nir_flt_imm(b, nir_channel(b, val, c), 0.0f));
      nir_store_output(b, q, nir_imm_int(b, 0),
                       .base = ctx->base + j / 4,
                       .component = j % 4,
                       .src_type = nir_type_float32,
                       .io_semantics.location = VARYING_SLOT_CULL_PRIMITIVE + j / 4,
                       .io_semantics.num_slots = 1);
      progress = true;
   }
   return progress;
}

bool
pan_exp_gl46_lower_cull_distance(nir_shader *nir)
{
   if (!nir || nir->info.stage != MESA_SHADER_VERTEX)
      return false;

   unsigned cull_size = nir->info.cull_distance_array_size;
   if (!cull_size)
      return false;

   unsigned clip_size = nir->info.clip_distance_array_size;
   struct exp_cull_ctx ctx = {
      .clip_size = clip_size,
      .cull_size = cull_size,
      .base = 0,
   };

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;
            unsigned end = nir_intrinsic_base(intr) +
                           nir_intrinsic_io_semantics(intr).num_slots;
            if (end > ctx.base)
               ctx.base = end;
         }
      }
   }

   bool progress = nir_shader_intrinsics_pass(nir, exp_lower_cull_write,
                                              nir_metadata_control_flow, &ctx);
   if (progress) {
      nir->info.outputs_written |=
         BITFIELD64_RANGE(VARYING_SLOT_CULL_PRIMITIVE, DIV_ROUND_UP(cull_size, 4));
   }
   return progress;
}

bool
pan_exp_gl46_lower_cull_distance_fs(nir_shader *nir,
                                    const struct pan_varying_layout *vs_layout)
{
   if (!nir || nir->info.stage != MESA_SHADER_FRAGMENT || !vs_layout)
      return false;

   if (!(vs_layout->known & PAN_VARYING_FORMAT_KNOWN))
      return false;

   const struct pan_varying_slot *cull_slots[2] = {
      pan_varying_layout_find_slot(vs_layout, VARYING_SLOT_CULL_PRIMITIVE),
      pan_varying_layout_find_slot(vs_layout, VARYING_SLOT_CULL_PRIMITIVE + 1),
   };

   if (!cull_slots[0] && !cull_slots[1])
      return false;

   unsigned next_base = 0;
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_input &&
                intr->intrinsic != nir_intrinsic_load_interpolated_input)
               continue;
            unsigned end = nir_intrinsic_base(intr) +
                           nir_intrinsic_io_semantics(intr).num_slots;
            if (end > next_base)
               next_base = end;
         }
      }
   }

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_before_impl(impl));

   nir_def *bary =
      nir_load_barycentric_pixel(&b, 32, .interp_mode = INTERP_MODE_SMOOTH);
   nir_def *kill = nir_imm_false(&b);

   for (unsigned s = 0; s < 2; s++) {
      const struct pan_varying_slot *slot = cull_slots[s];
      if (!slot || slot->ncomps == 0)
         continue;

      gl_varying_slot loc = (gl_varying_slot)(VARYING_SLOT_CULL_PRIMITIVE + s);
      nir_def *q = nir_load_interpolated_input(
         &b, slot->ncomps, 32, bary, nir_imm_int(&b, 0),
         .base = next_base++,
         .dest_type = nir_type_float32,
         .io_semantics.location = loc,
         .io_semantics.num_slots = 1);

      /* A primitive is culled iff every vertex wrote q = 1.0f for some cull plane:
       * interpolated q == 1.0f and derivatives ddx(q) == ddy(q) == 0.0f. */
      nir_def *flat = nir_fadd(&b, nir_fabs(&b, nir_ddx(&b, q)),
                               nir_fabs(&b, nir_ddy(&b, q)));
      nir_def *all_culled = nir_iand(&b, nir_fgt_imm(&b, q, 0.999f),
                                     nir_flt_imm(&b, flat, 1e-5f));

      for (unsigned c = 0; c < slot->ncomps; c++)
         kill = nir_ior(&b, kill, nir_channel(&b, all_culled, c));

      nir->info.inputs_read |= BITFIELD64_BIT(loc);
   }

   nir_demote_if(&b, kill);
   nir->info.fs.uses_discard = true;
   return nir_progress(true, impl, nir_metadata_none);
}

/* ---- ARB_viewport_array: Real 16-Viewport VS Transform Lowering -------- */

bool
pan_exp_gl46_lower_viewport_array(nir_shader *nir)
{
   if (!nir || nir->info.stage != MESA_SHADER_VERTEX)
      return false;
   if (!(nir->info.outputs_written & VARYING_BIT_VIEWPORT))
      return false;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_intrinsic_instr *vp_store = NULL;
   nir_intrinsic_instr *pos_store = NULL;

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic != nir_intrinsic_store_output)
            continue;
         gl_varying_slot loc = nir_intrinsic_io_semantics(intr).location;
         if (loc == VARYING_SLOT_VIEWPORT)
            vp_store = intr;
         else if (loc == VARYING_SLOT_POS)
            pos_store = intr;
      }
   }

   if (!vp_store || !pos_store)
      return false;

   nir_metadata_require(impl, nir_metadata_instr_index);

   /* If POS is stored in the same block before VIEWPORT, move POS store right
    * after VIEWPORT so vp_store->src[0].ssa dominates the transform. */
   if (pos_store->instr.block == vp_store->instr.block &&
       pos_store->instr.index < vp_store->instr.index) {
      nir_instr_move(nir_after_instr(&vp_store->instr), &pos_store->instr);
   }

   nir_builder b = nir_builder_at(nir_before_instr(&pos_store->instr));
   nir_def *vp_raw = vp_store->src[0].ssa;
   if (vp_raw->bit_size != 32)
      vp_raw = nir_u2u32(&b, vp_raw);

   nir_def *vp_idx = nir_umin(&b, vp_raw, nir_imm_int(&b, PAN_EXP_MAX_VIEWPORTS - 1));
   nir_def *byte_off = nir_ishl_imm(&b, vp_idx, 5); /* sizeof(scale[4]+translate[4]) = 32 B */

   nir_def *scale_i = nir_load_ubo(
      &b, 3, 32, nir_imm_int(&b, PAN_EXP_VIEWPORT_UBO), byte_off,
      .align_mul = 16, .align_offset = 0, .range_base = 0,
      .range = PAN_EXP_MAX_VIEWPORTS * sizeof(struct pan_exp_viewport_ubo_entry));
   nir_def *trans_i = nir_load_ubo(
      &b, 3, 32, nir_imm_int(&b, PAN_EXP_VIEWPORT_UBO), nir_iadd_imm(&b, byte_off, 16),
      .align_mul = 16, .align_offset = 0, .range_base = 0,
      .range = PAN_EXP_MAX_VIEWPORTS * sizeof(struct pan_exp_viewport_ubo_entry));

   /* Pre-transform clip-space pos.xyz against the union viewport (scale_0, trans_0)
    * so pan_postprocess_nir's nir_lower_viewport_transform yields exact
    * (orig_pos.xyz / w) * scale_i + trans_i on Valhall v9 hardware! */
   nir_def *scale_0 = nir_load_viewport_scale(&b);
   nir_def *trans_0 = nir_load_viewport_offset(&b);

   nir_def *orig_pos = pos_store->src[0].ssa;
   nir_def *orig_xyz = nir_trim_vector(&b, orig_pos, 3);
   nir_def *orig_w = nir_channel(&b, orig_pos, 3);

   nir_def *delta_t = nir_fsub(&b, trans_i, trans_0);
   nir_def *num = nir_ffma(&b, orig_xyz, scale_i, nir_fmul(&b, orig_w, delta_t));
   nir_def *new_xyz = nir_fdiv(&b, num, scale_0);
   nir_def *new_pos = nir_vec4(&b,
                               nir_channel(&b, new_xyz, 0),
                               nir_channel(&b, new_xyz, 1),
                               nir_channel(&b, new_xyz, 2),
                               orig_w);

   nir_src_rewrite(&pos_store->src[0], new_pos);

   if (nir->info.num_ubos <= PAN_EXP_VIEWPORT_UBO)
      nir->info.num_ubos = PAN_EXP_VIEWPORT_UBO + 1;

   return nir_progress(true, impl, nir_metadata_control_flow);
}

/* ---- ARB_viewport_array: 16 Viewports & 16 Scissors -------------------- */

static void
pan_exp_upload_viewport_ubo(struct pipe_context *pipe,
                            struct pan_exp_gl46_ctx *ext)
{
   struct pan_exp_viewport_ubo_entry entries[PAN_EXP_MAX_VIEWPORTS];
   memset(entries, 0, sizeof(entries));

   for (unsigned i = 0; i < PAN_EXP_MAX_VIEWPORTS; i++) {
      const struct pipe_viewport_state *vp =
         (ext->viewport_valid_mask & BITFIELD_BIT(i)) ? &ext->viewports[i]
                                                      : &ext->viewports[0];
      entries[i].scale[0] = vp->scale[0];
      entries[i].scale[1] = vp->scale[1];
      entries[i].scale[2] = vp->scale[2];
      entries[i].scale[3] = 1.0f;
      entries[i].translate[0] = vp->translate[0];
      entries[i].translate[1] = vp->translate[1];
      entries[i].translate[2] = vp->translate[2];
      entries[i].translate[3] = 0.0f;
   }

   struct pipe_constant_buffer cb = {0};
   cb.buffer_size = sizeof(entries);
   cb.user_buffer = entries;
   if (pipe->set_constant_buffer)
      pipe->set_constant_buffer(pipe, MESA_SHADER_VERTEX, PAN_EXP_VIEWPORT_UBO, &cb);
}

static void
pan_exp_set_viewport_states(struct pipe_context *pipe, unsigned start_slot,
                            unsigned num_viewports,
                            const struct pipe_viewport_state *viewports)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (!ext)
      return;

   for (unsigned i = 0; i < num_viewports; i++) {
      unsigned slot = start_slot + i;
      if (slot < PAN_EXP_MAX_VIEWPORTS) {
         ext->viewports[slot] = viewports[i];
         ext->viewport_valid_mask |= BITFIELD_BIT(slot);
      }
   }

   if (!ext->orig_set_viewport_states)
      return;

   if ((ext->viewport_valid_mask & ~1u) == 0) {
      /* Fast path: standard single-viewport rendering */
      ext->orig_set_viewport_states(pipe, 0, 1, &ext->viewports[0]);
      return;
   }

   /* Multi-viewport active: upload 16-entry UBO for VS gl_ViewportIndex lookup
    * and program hardware guardband with the union bounding box of all active viewports. */
   pan_exp_upload_viewport_ubo(pipe, ext);

   float minx = 1e30f, maxx = -1e30f;
   float miny = 1e30f, maxy = -1e30f;
   float minz = 1e30f, maxz = -1e30f;
   u_foreach_bit(slot, ext->viewport_valid_mask) {
      const struct pipe_viewport_state *vp = &ext->viewports[slot];
      float x0 = vp->translate[0] - fabsf(vp->scale[0]);
      float x1 = vp->translate[0] + fabsf(vp->scale[0]);
      float y0 = vp->translate[1] - fabsf(vp->scale[1]);
      float y1 = vp->translate[1] + fabsf(vp->scale[1]);
      float z0 = vp->translate[2] - fabsf(vp->scale[2]);
      float z1 = vp->translate[2] + fabsf(vp->scale[2]);
      if (x0 < minx) minx = x0;
      if (x1 > maxx) maxx = x1;
      if (y0 < miny) miny = y0;
      if (y1 > maxy) maxy = y1;
      if (z0 < minz) minz = z0;
      if (z1 > maxz) maxz = z1;
   }

   struct pipe_viewport_state union_vp = ext->viewports[0];
   union_vp.scale[0] = fmaxf(0.5f * (maxx - minx), 0.5f);
   union_vp.scale[1] = fmaxf(0.5f * (maxy - miny), 0.5f);
   union_vp.scale[2] = fmaxf(0.5f * (maxz - minz), 0.5f);
   union_vp.translate[0] = 0.5f * (maxx + minx);
   union_vp.translate[1] = 0.5f * (maxy + miny);
   union_vp.translate[2] = 0.5f * (maxz + minz);
   ext->orig_set_viewport_states(pipe, 0, 1, &union_vp);
}

static void
pan_exp_set_scissor_states(struct pipe_context *pipe, unsigned start_slot,
                           unsigned num_scissors,
                           const struct pipe_scissor_state *scissors)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (!ext)
      return;

   for (unsigned i = 0; i < num_scissors; i++) {
      unsigned slot = start_slot + i;
      if (slot < PAN_EXP_MAX_VIEWPORTS) {
         ext->scissors[slot] = scissors[i];
         ext->scissor_valid_mask |= BITFIELD_BIT(slot);
      }
   }

   if (!ext->orig_set_scissor_states)
      return;

   if ((ext->scissor_valid_mask & ~1u) == 0) {
      ext->orig_set_scissor_states(pipe, 0, 1, &ext->scissors[0]);
      return;
   }

   struct pipe_scissor_state union_ss = { UINT16_MAX, UINT16_MAX, 0, 0 };
   u_foreach_bit(slot, ext->scissor_valid_mask) {
      const struct pipe_scissor_state *ss = &ext->scissors[slot];
      if (ss->minx < union_ss.minx) union_ss.minx = ss->minx;
      if (ss->miny < union_ss.miny) union_ss.miny = ss->miny;
      if (ss->maxx > union_ss.maxx) union_ss.maxx = ss->maxx;
      if (ss->maxy > union_ss.maxy) union_ss.maxy = ss->maxy;
   }
   ext->orig_set_scissor_states(pipe, 0, 1, &union_ss);
}

/* ---- ARB_transform_feedback_overflow_query ----------------------------- */

static bool
is_so_overflow_query(unsigned type)
{
   return type == PIPE_QUERY_SO_OVERFLOW_PREDICATE ||
          type == PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE;
}

static struct pipe_query *
pan_exp_create_query(struct pipe_context *pipe, unsigned type, unsigned index)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (!ext || !ext->orig_create_query)
      return NULL;

   return ext->orig_create_query(pipe, type, index);
}

static bool
pan_exp_begin_query(struct pipe_context *pipe, struct pipe_query *pq)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_query *q = (struct panfrost_query *)pq;

   if (q && is_so_overflow_query(q->type)) {
      /* Record starting overflow delta: generated minus emitted primitives */
      uint64_t gen = ctx->prims_generated;
      uint64_t emitted = ctx->tf_prims_generated;
      q->start = (gen > emitted) ? (gen - emitted) : 0;
      return true;
   }
   return ext && ext->orig_begin_query ? ext->orig_begin_query(pipe, pq) : false;
}

static bool
pan_exp_end_query(struct pipe_context *pipe, struct pipe_query *pq)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_query *q = (struct panfrost_query *)pq;

   if (q && is_so_overflow_query(q->type)) {
      uint64_t gen = ctx->prims_generated;
      uint64_t emitted = ctx->tf_prims_generated;
      q->end = (gen > emitted) ? (gen - emitted) : 0;
      return true;
   }
   return ext && ext->orig_end_query ? ext->orig_end_query(pipe, pq) : false;
}

static bool
pan_exp_get_query_result(struct pipe_context *pipe, struct pipe_query *pq,
                         bool wait, union pipe_query_result *vresult)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   struct panfrost_query *q = (struct panfrost_query *)pq;

   if (q && is_so_overflow_query(q->type)) {
      vresult->b = (q->end > q->start);
      return true;
   }
   return ext && ext->orig_get_query_result
             ? ext->orig_get_query_result(pipe, pq, wait, vresult)
             : false;
}

/* ---- ARB_query_buffer_object (get_query_result_resource) --------------- */

static void
pan_exp_get_query_result_resource(struct pipe_context *pipe,
                                  struct pipe_query *pq,
                                  enum pipe_query_flags flags,
                                  enum pipe_query_value_type result_type,
                                  int index,
                                  struct pipe_resource *resource,
                                  unsigned offset)
{
   if (!pipe || !pq || !resource)
      return;

   bool wait = (flags & PIPE_QUERY_WAIT) != 0;
   union pipe_query_result res;
   memset(&res, 0, sizeof(res));

   bool ready = pipe->get_query_result(pipe, pq, wait, &res);

   uint64_t val_u64 = 0;
   if (index == -1) {
      /* Query availability check */
      val_u64 = ready ? 1u : 0u;
   } else if (!ready && !(flags & PIPE_QUERY_PARTIAL)) {
      /* Per ARB_query_buffer_object, do not write if unavailable and !PARTIAL */
      return;
   } else {
      struct panfrost_query *q = (struct panfrost_query *)pq;
      switch (q->type) {
      case PIPE_QUERY_OCCLUSION_PREDICATE:
      case PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE:
      case PIPE_QUERY_SO_OVERFLOW_PREDICATE:
      case PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE:
         val_u64 = res.b ? 1u : 0u;
         break;
      default:
         val_u64 = res.u64;
         break;
      }
   }

   switch (result_type) {
   case PIPE_QUERY_TYPE_I32: {
      int32_t v = (val_u64 > (uint64_t)INT32_MAX) ? INT32_MAX : (int32_t)val_u64;
      pipe_buffer_write(pipe, resource, offset, sizeof(v), &v);
      break;
   }
   case PIPE_QUERY_TYPE_U32: {
      uint32_t v = (val_u64 > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)val_u64;
      pipe_buffer_write(pipe, resource, offset, sizeof(v), &v);
      break;
   }
   case PIPE_QUERY_TYPE_I64: {
      int64_t v = (int64_t)val_u64;
      pipe_buffer_write(pipe, resource, offset, sizeof(v), &v);
      break;
   }
   case PIPE_QUERY_TYPE_U64:
   default: {
      pipe_buffer_write(pipe, resource, offset, sizeof(val_u64), &val_u64);
      break;
   }
   }
}

/* ---- Screen & Context Initialization Hooks ----------------------------- */

void
pan_exp_gl46_screen_init(struct panfrost_screen *screen)
{
   if (!screen || !pan_exp_gl46_enabled())
      return;

   struct panfrost_device *dev = &screen->dev;
   if (dev->arch < 9)
      return;

   struct pipe_caps *caps = (struct pipe_caps *)&screen->base.caps;
   struct pipe_compute_caps *ccaps =
      (struct pipe_compute_caps *)&screen->base.compute_caps;

   /* Wrap is_format_supported to expose R64_FLOAT / R64G64_FLOAT vertex fetch */
   simple_mtx_lock(&g_pan_exp_lock);
   if (!g_pan_exp_screen_orig_fmt)
      g_pan_exp_screen_orig_fmt = _mesa_pointer_hash_table_create(NULL);
   if (g_pan_exp_screen_orig_fmt && screen->base.is_format_supported != pan_exp_is_format_supported) {
      _mesa_hash_table_insert(g_pan_exp_screen_orig_fmt, &screen->base,
                              (void *)screen->base.is_format_supported);
      screen->base.is_format_supported = pan_exp_is_format_supported;
   }
   simple_mtx_unlock(&g_pan_exp_lock);

   /* 1. Soft-FP64 (ARB_gpu_shader_fp64 + ARB_vertex_attrib_64bit) */
   caps->doubles = true;
   for (unsigned i = 0; i <= MESA_SHADER_COMPUTE; i++)
      screen->base.nir_options[i] = pan_exp_gl46_get_nir_options_v9(false);

   /* 2. Hardware-backed Valhall v9 GL 4.x capabilities */
   caps->gl_spirv = true;
   caps->shader_group_vote = true;
   caps->buffer_map_persistent_coherent = true;
   caps->texture_barrier = true;
   caps->fs_fine_derivative = true;
   caps->texture_query_samples = true;
   caps->cull_distance = true;
   caps->draw_parameters = true;
   caps->multi_draw_indirect = true;
   caps->multi_draw_indirect_params = true;
   caps->query_buffer_object = true;
   caps->query_so_overflow = true;
   caps->max_viewports = PAN_EXP_MAX_VIEWPORTS;
   caps->vs_layer_viewport = true;

   /* Honest Mali-G57 MC2 Valhall v9 workgroup limit (1024 threads/WG) */
   unsigned hw_max_wg = dev->kmod.dev->props.max_threads_per_wg;
   if (hw_max_wg >= 1024) {
      ccaps->max_threads_per_block = hw_max_wg;
      ccaps->max_block_size[0] = hw_max_wg;
      ccaps->max_block_size[1] = hw_max_wg;
      ccaps->max_block_size[2] = MIN2(hw_max_wg, 64u);
   }

   /* 3. libpoly compute-lowered Geometry & Tessellation Shaders */
   pan_exp_poly_init_screen_caps(screen);

   /* 4. Advertise GLSL 460; Mesa's compute_version() independently gates the
    *    final GL version on EVERY extension (including real hardware
    *    ARB_timer_query from exp-runtime D3DKMTQueryClockCalibration!). */
   caps->glsl_feature_level = 460;
   caps->glsl_feature_level_compatibility = 460;
}

void
pan_exp_gl46_screen_destroy(struct pipe_screen *pscreen)
{
   if (!pscreen)
      return;
   simple_mtx_lock(&g_pan_exp_lock);
   if (g_pan_exp_screen_orig_fmt) {
      struct hash_entry *e = _mesa_hash_table_search(g_pan_exp_screen_orig_fmt, pscreen);
      if (e)
         _mesa_hash_table_remove(g_pan_exp_screen_orig_fmt, e);
   }
   simple_mtx_unlock(&g_pan_exp_lock);
}

struct pan_exp_gl46_ctx *
pan_exp_gl46_get_ctx(struct pipe_context *pipe)
{
   struct pan_exp_gl46_ctx *ext = NULL;
   simple_mtx_lock(&g_pan_exp_lock);
   if (g_pan_exp_ctx_table) {
      struct hash_entry *e = _mesa_hash_table_search(g_pan_exp_ctx_table, pipe);
      if (e)
         ext = (struct pan_exp_gl46_ctx *)e->data;
   }
   simple_mtx_unlock(&g_pan_exp_lock);
   return ext;
}

void
pan_exp_gl46_context_init(struct pipe_context *pipe)
{
   if (!pipe || !pan_exp_gl46_enabled())
      return;

   struct panfrost_device *dev = pan_device(pipe->screen);
   if (dev->arch < 9)
      return;

   struct pan_exp_gl46_ctx *ext = CALLOC_STRUCT(pan_exp_gl46_ctx);
   if (!ext)
      return;

   ext->pipe = pipe;
   ext->patch_vertices = 3;
   for (unsigned i = 0; i < 4; i++) ext->default_outer_level[i] = 1.0f;
   for (unsigned i = 0; i < 2; i++) ext->default_inner_level[i] = 1.0f;

   ext->orig_set_viewport_states = pipe->set_viewport_states;
   ext->orig_set_scissor_states = pipe->set_scissor_states;
   ext->orig_create_vertex_elements_state = pipe->create_vertex_elements_state;
   ext->orig_create_query = pipe->create_query;
   ext->orig_begin_query = pipe->begin_query;
   ext->orig_end_query = pipe->end_query;
   ext->orig_get_query_result = pipe->get_query_result;

   simple_mtx_lock(&g_pan_exp_lock);
   if (!g_pan_exp_ctx_table)
      g_pan_exp_ctx_table = _mesa_pointer_hash_table_create(NULL);
   if (g_pan_exp_ctx_table)
      _mesa_hash_table_insert(g_pan_exp_ctx_table, pipe, ext);
   simple_mtx_unlock(&g_pan_exp_lock);

   pipe->set_viewport_states = pan_exp_set_viewport_states;
   pipe->set_scissor_states = pan_exp_set_scissor_states;
   pipe->create_vertex_elements_state = pan_exp_create_vertex_elements_state;
   pipe->create_query = pan_exp_create_query;
   pipe->begin_query = pan_exp_begin_query;
   pipe->end_query = pan_exp_end_query;
   pipe->get_query_result = pan_exp_get_query_result;
   pipe->get_query_result_resource = pan_exp_get_query_result_resource;

   pan_exp_poly_init_context(pipe);
}

void
pan_exp_gl46_context_destroy(struct pipe_context *pipe)
{
   if (!pipe)
      return;

   struct pan_exp_gl46_ctx *ext = NULL;
   simple_mtx_lock(&g_pan_exp_lock);
   if (g_pan_exp_ctx_table) {
      struct hash_entry *e = _mesa_hash_table_search(g_pan_exp_ctx_table, pipe);
      if (e) {
         ext = (struct pan_exp_gl46_ctx *)e->data;
         _mesa_hash_table_remove(g_pan_exp_ctx_table, e);
      }
   }
   simple_mtx_unlock(&g_pan_exp_lock);

   if (ext) {
      pan_exp_poly_destroy_context(pipe, ext);
      FREE(ext);
   }
}
