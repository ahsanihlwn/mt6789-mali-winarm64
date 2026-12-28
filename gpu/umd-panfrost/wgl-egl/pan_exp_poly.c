/*
 * Experimental Direct Native Panfrost Valhall v9 libpoly Geometry &
 * Tessellation Shader Implementation (ZERO Zink, ZERO Vulkan).
 *
 * Lowers GLSL/SPIR-V Geometry Shaders (MESA_SHADER_GEOMETRY) and
 * Tessellation Control/Evaluation Shaders (MESA_SHADER_TESS_CTRL /
 * MESA_SHADER_TESS_EVAL) using Mesa's first-party src/poly (libpoly)
 * directly into ARM Mali-G57 MC2 Valhall v9 compute + hardware vertex ISA,
 * and executes full draw-time multi-pass compute + rasterization dispatch
 * through Gallium pipe_context hooks (zero edits to pan_cmdstream.c).
 *
 * SPDX-License-Identifier: MIT
 */

#include "pan_exp_poly.h"
#include "pan_exp_gl46.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "compiler/nir/nir_builder.h"
#include "compiler/glsl_types.h"
#include "nir/tgsi_to_nir.h"
#include "pan_bo.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_nir.h"
#include "pan_resource.h"
#include "pan_shader.h"
#include "compiler/bifrost/bifrost_compile.h"
#include "util/format/u_format.h"
#include "util/hash_table.h"
#include "util/ralloc.h"
#include "util/u_inlines.h"
#include "util/u_math.h"
#include "util/u_memory.h"
#include "util/u_prim.h"

/* Scratch GPU heap size (4 MiB) for VS outputs, TCS outputs, tess coords,
 * GS count/index buffers, and libpoly parameter structs. */
#define PAN_EXP_POLY_HEAP_BYTES (4u * 1024u * 1024u)
#define PAN_EXP_POLY_SINK_BYTES 4096u

struct pan_exp_poly_velem_record {
   unsigned num_elements;
   struct pipe_vertex_element elements[PIPE_MAX_ATTRIBS];
};

struct pan_exp_poly_sw_vs_entry {
   void *cs_cso;
   uint64_t outputs_written;
};

struct pan_exp_poly_ctx {
   /* Saved original Gallium pipe_context hooks */
   void (*orig_draw_vbo)(struct pipe_context *,
                         const struct pipe_draw_info *,
                         unsigned,
                         const struct pipe_draw_indirect_info *,
                         const struct pipe_draw_start_count_bias *,
                         unsigned);
   void (*orig_bind_vs_state)(struct pipe_context *, void *);
   void (*orig_delete_vs_state)(struct pipe_context *, void *);
   void (*orig_bind_fs_state)(struct pipe_context *, void *);
   void (*orig_bind_compute_state)(struct pipe_context *, void *);
   void *(*orig_create_velems)(struct pipe_context *, unsigned,
                               const struct pipe_vertex_element *);
   void (*orig_bind_velems)(struct pipe_context *, void *);
   void (*orig_delete_velems)(struct pipe_context *, void *);
   void (*orig_set_vertex_buffers)(struct pipe_context *, unsigned,
                                   const struct pipe_vertex_buffer *);

   /* Tracked bound Gallium state for save/restore around multi-pass dispatch */
   void *bound_vs;
   void *bound_fs;
   void *bound_cs;
   void *bound_velems;
   struct pipe_vertex_buffer vbos[PIPE_MAX_ATTRIBS];
   unsigned num_vbos;

   /* Side tables: VS CSO -> SW VS compute CSO; velems CSO -> element metadata */
   struct hash_table *sw_vs_cache;
   struct hash_table *velems_cache;

   /* Lazy persistent GPU scratch resources */
   struct pipe_resource *heap_buf;
   struct pipe_resource *sink_buf;
   struct pipe_resource *static_idx_buf;

   /* Re-entrancy guard & diagnostic counters */
   bool in_poly_draw;
   struct pan_exp_poly_dispatch_stats stats;
};

/* ---- libpoly Param-Buffer & SW VS Attribute Lowering ------------------- */

struct poly_lower_ctx {
   unsigned ubo_slot;
};

static nir_def *
load_poly_ubo(nir_builder *b, unsigned ubo_slot, unsigned byte_offset,
              unsigned num_components, unsigned bit_size)
{
   return nir_load_ubo(b, num_components, bit_size,
                       nir_imm_int(b, ubo_slot),
                       nir_imm_int(b, byte_offset),
                       .align_mul = bit_size / 8,
                       .align_offset = 0,
                       .range_base = byte_offset,
                       .range = (num_components * bit_size) / 8);
}

static bool
lower_poly_param_intr(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct poly_lower_ctx *ctx = (const struct poly_lower_ctx *)data;
   nir_def *val = NULL;
   unsigned bit_size = intr->def.bit_size;

   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_vertex_param_buffer_poly:
      val = load_poly_ubo(b, ctx->ubo_slot,
                          offsetof(struct pan_exp_poly_param_ubo, vertex_param_va),
                          1, 64);
      break;

   case nir_intrinsic_load_tess_param_buffer_poly:
      val = load_poly_ubo(b, ctx->ubo_slot,
                          offsetof(struct pan_exp_poly_param_ubo, tess_param_va),
                          1, 64);
      break;

   case nir_intrinsic_load_geometry_param_buffer_poly:
      val = load_poly_ubo(b, ctx->ubo_slot,
                          offsetof(struct pan_exp_poly_param_ubo, geom_param_va),
                          1, 64);
      break;

   case nir_intrinsic_load_stat_query_address_poly: {
      nir_def *base = load_poly_ubo(b, ctx->ubo_slot,
                                    offsetof(struct pan_exp_poly_param_ubo, stat_sink_va),
                                    1, 64);
      val = nir_iadd_imm(b, base, 8ull * nir_intrinsic_base(intr));
      break;
   }

   case nir_intrinsic_load_ro_sink_address_poly:
      val = load_poly_ubo(b, ctx->ubo_slot,
                          offsetof(struct pan_exp_poly_param_ubo, ro_sink_va),
                          1, 64);
      break;

   case nir_intrinsic_ro_to_rw_poly:
      /* Mali Valhall v9 uses a unified 48-bit GPU VA space; RO and RW pointers
       * share the same virtual address. */
      val = intr->src[0].ssa;
      break;

   case nir_intrinsic_load_provoking_last: {
      nir_def *raw = load_poly_ubo(b, ctx->ubo_slot,
                                   offsetof(struct pan_exp_poly_param_ubo, provoking_last),
                                   1, 32);
      nir_def *flag = nir_ine_imm(b, raw, 0);
      val = (bit_size == 1) ? flag : nir_b2bN(b, flag, bit_size);
      break;
   }

   case nir_intrinsic_load_input_topology_poly:
      val = load_poly_ubo(b, ctx->ubo_slot,
                          offsetof(struct pan_exp_poly_param_ubo, input_topology),
                          1, 32);
      break;

   case nir_intrinsic_load_first_vertex:
      val = load_poly_ubo(b, ctx->ubo_slot,
                          offsetof(struct pan_exp_poly_param_ubo, first_vertex),
                          1, 32);
      break;

   case nir_intrinsic_load_base_instance:
      val = load_poly_ubo(b, ctx->ubo_slot,
                          offsetof(struct pan_exp_poly_param_ubo, base_instance),
                          1, 32);
      break;

   case nir_intrinsic_load_draw_id:
      val = load_poly_ubo(b, ctx->ubo_slot,
                          offsetof(struct pan_exp_poly_param_ubo, draw_id),
                          1, 32);
      break;

   case nir_intrinsic_load_base_workgroup_id:
      val = nir_imm_zero(b, intr->def.num_components, bit_size);
      break;

   case nir_intrinsic_load_vertex_id_zero_base:
      if (b->shader->info.stage != MESA_SHADER_COMPUTE)
         return false;
      val = nir_channel(b, nir_load_global_invocation_id(b, 32), 0);
      break;

   case nir_intrinsic_load_instance_id:
      if (b->shader->info.stage != MESA_SHADER_COMPUTE)
         return false;
      val = nir_channel(b, nir_load_global_invocation_id(b, 32), 1);
      break;

   default:
      return false;
   }

   nir_def_replace(&intr->def, val);
   return true;
}

bool
pan_exp_poly_lower_param_buffers(nir_shader *nir, unsigned ubo_slot)
{
   struct poly_lower_ctx ctx = { .ubo_slot = ubo_slot };
   bool progress = nir_shader_intrinsics_pass(nir, lower_poly_param_intr,
                                              nir_metadata_control_flow, &ctx);
   if (progress && nir->info.num_ubos <= ubo_slot)
      nir->info.num_ubos = ubo_slot + 1;
   return progress;
}

/* Lower VS nir_intrinsic_load_input into 64-bit global VBO fetches via
 * pan_exp_poly_param_ubo.vbo_table_va so SW VS runs cleanly as Valhall v9 CS. */
static bool
lower_sw_vs_input_intr(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_input)
      return false;

   const struct poly_lower_ctx *ctx = (const struct poly_lower_ctx *)data;
   b->cursor = nir_before_instr(&intr->instr);

   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   unsigned attr_idx = (sem.location >= VERT_ATTRIB_GENERIC0)
                          ? (sem.location - VERT_ATTRIB_GENERIC0)
                          : nir_intrinsic_base(intr);
   if (attr_idx >= PAN_EXP_POLY_MAX_VBOS)
      attr_idx = nir_intrinsic_base(intr) % PAN_EXP_POLY_MAX_VBOS;

   nir_def *slot_off = intr->src[0].ssa;
   nir_def *attr_slot = nir_iadd_imm(b, slot_off, attr_idx);
   nir_def *vbo_table = load_poly_ubo(
      b, ctx->ubo_slot,
      offsetof(struct pan_exp_poly_param_ubo, vbo_table_va), 1, 64);

   /* Each struct pan_exp_poly_vbo_desc is 32 bytes */
   nir_def *desc_addr = nir_iadd(b, vbo_table,
                                 nir_u2u64(b, nir_ishl_imm(b, attr_slot, 5)));
   nir_def *base_va = nir_load_global_constant(b, 1, 64, desc_addr, .align_mul = 8);
   nir_def *meta = nir_load_global_constant(
      b, 4, 32, nir_iadd_imm(b, desc_addr, 8), .align_mul = 4);
   nir_def *stride = nir_channel(b, meta, 0);
   nir_def *divisor = nir_channel(b, meta, 1);
   nir_def *num_comps = nir_channel(b, meta, 2);

   nir_def *gid = nir_load_global_invocation_id(b, 32);
   nir_def *raw_vid = poly_nir_load_vertex_id(b, nir_channel(b, gid, 0));
   nir_def *inst_id = nir_channel(b, gid, 1);

   nir_def *safe_div = nir_umax(b, divisor, nir_imm_int(b, 1));
   nir_def *elem_idx = nir_bcsel(b, nir_ine_imm(b, divisor, 0),
                                 nir_udiv(b, inst_id, safe_div), raw_vid);

   nir_def *elem_off = nir_umul_2x32_64(b, elem_idx, stride);
   nir_def *vert_va = nir_iadd(b, base_va, elem_off);

   unsigned comp0 = nir_intrinsic_component(intr);
   unsigned ncomp = intr->def.num_components;
   unsigned bits = intr->def.bit_size;
   unsigned comp_bytes = bits / 8;
   nir_alu_type dest_type = nir_intrinsic_dest_type(intr);
   bool is_float = (nir_alu_type_get_base_type(dest_type) == nir_type_float);

   nir_def *valid_va = nir_ine_imm(b, base_va, 0);
   nir_def *ro_sink = load_poly_ubo(
      b, ctx->ubo_slot,
      offsetof(struct pan_exp_poly_param_ubo, ro_sink_va), 1, 64);

   nir_def *comps[4] = { NULL };
   for (unsigned c = 0; c < ncomp; c++) {
      unsigned abs_c = comp0 + c;
      nir_def *in_range = nir_iand(b, valid_va,
                                   nir_ult_imm(b, nir_imm_int(b, abs_c), 4));
      in_range = nir_iand(b, in_range,
                          nir_ult(b, nir_imm_int(b, abs_c), num_comps));
      nir_def *addr = nir_bcsel(b, in_range,
                                nir_iadd_imm(b, vert_va, (uint64_t)abs_c * comp_bytes),
                                ro_sink);
      nir_def *loaded = nir_load_global_constant(b, 1, bits, addr,
                                                 .align_mul = comp_bytes);
      nir_def *fallback = (abs_c == 3 && is_float && bits == 32)
                             ? nir_imm_float(b, 1.0f)
                             : nir_imm_intN_t(b, (abs_c == 3 && !is_float) ? 1 : 0, bits);
      comps[c] = nir_bcsel(b, in_range, loaded, fallback);
   }

   nir_def *res = (ncomp == 1) ? comps[0] : nir_vec(b, comps, ncomp);
   nir_def_replace(&intr->def, res);
   return true;
}

bool
pan_exp_poly_lower_sw_vs_inputs(nir_shader *nir, unsigned ubo_slot)
{
   struct poly_lower_ctx ctx = { .ubo_slot = ubo_slot };
   bool progress = nir_shader_intrinsics_pass(nir, lower_sw_vs_input_intr,
                                              nir_metadata_control_flow, &ctx);
   if (progress && nir->info.num_ubos <= ubo_slot)
      nir->info.num_ubos = ubo_slot + 1;
   return progress;
}

static unsigned
poly_type_size_vec4(const struct glsl_type *type, bool bindless)
{
   (void)bindless;
   return glsl_count_attribute_slots(type, false);
}

static void
ensure_io_lowered(nir_shader *nir)
{
   if (nir->info.io_lowered)
      return;

   nir_assign_io_var_locations(nir, nir_var_shader_in);
   nir_assign_io_var_locations(nir, nir_var_shader_out);
   NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
            poly_type_size_vec4, nir_lower_io_lower_64bit_to_32);
   nir->info.io_lowered = true;
}

/* Prepare a libpoly-lowered NIR shader for standard Gallium create_compute_state
 * or create_vs_state (strips every poly-specific intrinsic down to UBO 14). */
static void
prepare_poly_nir_for_gallium(nir_shader *s)
{
   NIR_PASS(_, s, poly_nir_lower_sysvals);
   NIR_PASS(_, s, pan_exp_poly_lower_param_buffers, PAN_EXP_POLY_PARAM_UBO);
   NIR_PASS(_, s, nir_lower_system_values);
   s->options = pan_exp_gl46_get_nir_options_v9(false);
}

static bool
compile_lowered_stage_to_valhall(uint64_t gpu_id, uint32_t gpu_variant,
                                 nir_shader *s,
                                 struct pan_exp_poly_compiled_stage *out)
{
   memset(out, 0, sizeof(*out));
   out->binary = UTIL_DYNARRAY_INIT;

   if (!s)
      return false;

   prepare_poly_nir_for_gallium(s);

   pan_preprocess_nir(s, gpu_id);

   /* Re-run param buffer lowering in case preprocess exposed any new sysvals */
   NIR_PASS(_, s, pan_exp_poly_lower_param_buffers, PAN_EXP_POLY_PARAM_UBO);

   if (s->info.stage == MESA_SHADER_VERTEX &&
       (s->info.outputs_written & VARYING_BIT_VIEWPORT)) {
      NIR_PASS(_, s, pan_exp_gl46_lower_viewport_array);
   }

   struct pan_compile_inputs inputs = {
      .gpu_id = gpu_id,
      .gpu_variant = gpu_variant,
      .no_idvs = (s->info.stage == MESA_SHADER_VERTEX),
      .robust_descriptors = true,
   };
   inputs.fau.promote_immediates = true;

   struct pan_varying_layout vs_layout = {0};
   if (s->info.stage == MESA_SHADER_VERTEX) {
      pan_varying_collect_formats(&vs_layout, s, gpu_id);
      pan_build_varying_layout_compact(&vs_layout, s, gpu_id);
      inputs.varying_layout = &vs_layout;
   }

   NIR_PASS(_, s, panfrost_nir_lower_res_indices, gpu_id);
   pan_postprocess_nir(s, &inputs, &out->info);

   if (s->info.stage == MESA_SHADER_VERTEX) {
      NIR_PASS(_, s, nir_inline_sysval,
               nir_intrinsic_load_noperspective_varyings_pan, 0);
   }

   /* Lower any remaining Gallium sysvals (viewport scale/offset, workgroup size) */
   struct panfrost_sysvals sysvals = {0};
   NIR_PASS(_, s, panfrost_nir_lower_sysvals, pan_arch(gpu_id), &sysvals);
   if (sysvals.sysval_count != 0)
      inputs.fau.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);

   bifrost_compile_shader_nir(s, &inputs, &out->binary, &out->info);
   out->valid = (out->binary.size > 0);
   return out->valid;
}

void
pan_exp_poly_stage_fini(struct pan_exp_poly_compiled_stage *s)
{
   if (!s)
      return;
   util_dynarray_fini(&s->binary);
   s->valid = false;
}

void
pan_exp_poly_gs_bundle_fini(struct pan_exp_poly_gs_bundle *b)
{
   if (!b)
      return;
   pan_exp_poly_stage_fini(&b->gs_main);
   pan_exp_poly_stage_fini(&b->gs_count);
   pan_exp_poly_stage_fini(&b->pre_gs);
   pan_exp_poly_stage_fini(&b->gs_copy);
   b->valid = false;
}

bool
pan_exp_poly_compile_gs_to_valhall(uint64_t gpu_id, uint32_t gpu_variant,
                                   const nir_shader *gs_in,
                                   struct pan_exp_poly_gs_bundle *out)
{
   memset(out, 0, sizeof(*out));
   if (!gs_in || gs_in->info.stage != MESA_SHADER_GEOMETRY)
      return false;

   nir_shader *gs = nir_shader_clone(NULL, gs_in);
   ensure_io_lowered(gs);

   nir_shader *gs_count = NULL;
   nir_shader *gs_copy = NULL;
   nir_shader *pre_gs = NULL;

   NIR_PASS(_, gs, poly_nir_lower_gs, &gs_count, &gs_copy, &pre_gs, &out->gs_info);

   bool ok = compile_lowered_stage_to_valhall(gpu_id, gpu_variant, gs, &out->gs_main);
   ralloc_free(gs);

   if (ok && gs_count) {
      ok = compile_lowered_stage_to_valhall(gpu_id, gpu_variant, gs_count, &out->gs_count);
   }
   if (gs_count)
      ralloc_free(gs_count);

   if (ok && pre_gs) {
      ok = compile_lowered_stage_to_valhall(gpu_id, gpu_variant, pre_gs, &out->pre_gs);
   }
   if (pre_gs)
      ralloc_free(pre_gs);

   if (ok && gs_copy) {
      ok = compile_lowered_stage_to_valhall(gpu_id, gpu_variant, gs_copy, &out->gs_copy);
   }
   if (gs_copy)
      ralloc_free(gs_copy);

   out->valid = ok;
   if (!ok)
      pan_exp_poly_gs_bundle_fini(out);
   return ok;
}

bool
pan_exp_poly_compile_tcs_to_valhall(uint64_t gpu_id, uint32_t gpu_variant,
                                    const nir_shader *tcs_in,
                                    struct pan_exp_poly_compiled_stage *out)
{
   memset(out, 0, sizeof(*out));
   if (!tcs_in || tcs_in->info.stage != MESA_SHADER_TESS_CTRL)
      return false;

   nir_shader *tcs = nir_shader_clone(NULL, tcs_in);
   ensure_io_lowered(tcs);
   NIR_PASS(_, tcs, poly_nir_lower_tcs, true);
   tcs->info.stage = MESA_SHADER_COMPUTE;
   memset(&tcs->info.cs, 0, sizeof(tcs->info.cs));

   bool ok = compile_lowered_stage_to_valhall(gpu_id, gpu_variant, tcs, out);
   ralloc_free(tcs);
   return ok;
}

bool
pan_exp_poly_compile_tes_to_valhall(uint64_t gpu_id, uint32_t gpu_variant,
                                    const nir_shader *tes_in,
                                    bool to_hw_vs,
                                    struct pan_exp_poly_compiled_stage *out)
{
   memset(out, 0, sizeof(*out));
   if (!tes_in || tes_in->info.stage != MESA_SHADER_TESS_EVAL)
      return false;

   nir_shader *tes = nir_shader_clone(NULL, tes_in);
   ensure_io_lowered(tes);
   NIR_PASS(_, tes, poly_nir_lower_tes, to_hw_vs);
   if (!to_hw_vs) {
      NIR_PASS(_, tes, poly_nir_lower_vs_before_gs);
      tes->info.stage = MESA_SHADER_COMPUTE;
      memset(&tes->info.cs, 0, sizeof(tes->info.cs));
      tes->xfb_info = NULL;
   }

   bool ok = compile_lowered_stage_to_valhall(gpu_id, gpu_variant, tes, out);
   ralloc_free(tes);
   return ok;
}

bool
pan_exp_poly_compile_sw_vs_to_valhall(uint64_t gpu_id, uint32_t gpu_variant,
                                      const nir_shader *vs_in,
                                      struct pan_exp_poly_compiled_stage *out)
{
   memset(out, 0, sizeof(*out));
   if (!vs_in || vs_in->info.stage != MESA_SHADER_VERTEX)
      return false;

   nir_shader *vs = nir_shader_clone(NULL, vs_in);
   ensure_io_lowered(vs);
   NIR_PASS(_, vs, poly_nir_lower_vs_before_gs);
   NIR_PASS(_, vs, poly_nir_lower_sw_vs);
   NIR_PASS(_, vs, pan_exp_poly_lower_sw_vs_inputs, PAN_EXP_POLY_PARAM_UBO);
   vs->info.stage = MESA_SHADER_COMPUTE;
   memset(&vs->info.cs, 0, sizeof(vs->info.cs));
   vs->xfb_info = NULL;

   bool ok = compile_lowered_stage_to_valhall(gpu_id, gpu_variant, vs, out);
   ralloc_free(vs);
   return ok;
}

/* ---- OpenGL 4.6 Patch Domain Tessellator (matching libpoly ABI) -------- */

static uint32_t
clamp_tess_level(float lvl, enum poly_tess_partitioning part)
{
   if (!(lvl > 0.0f))
      return 0;
   if (lvl > 64.0f)
      lvl = 64.0f;
   if (lvl < 1.0f)
      lvl = 1.0f;

   uint32_t n = (uint32_t)ceilf(lvl);
   if (part == POLY_TESS_PARTITIONING_FRACTIONAL_EVEN) {
      if (n < 2u) n = 2u;
      if (n & 1u) n++;
      if (n > 64u) n = 64u;
   } else if (part == POLY_TESS_PARTITIONING_FRACTIONAL_ODD) {
      if ((n & 1u) == 0u) n++;
      if (n > 63u) n = 63u;
   }
   return n;
}

static inline struct poly_tess_point
make_tess_pt(float u, float v)
{
   if (u < 0.0f) u = 0.0f;
   if (u > 1.0f) u = 1.0f;
   if (v < 0.0f) v = 0.0f;
   if (v > 1.0f) v = 1.0f;
   struct poly_tess_point pt;
   pt.u = (uint32_t)(u * 65536.0f + 0.5f);
   pt.v = (uint32_t)(v * 65536.0f + 0.5f);
   return pt;
}

static inline void
emit_tri_indices(uint32_t *out_indices, uint32_t *idx_pos, uint32_t max_indices,
                 uint32_t patch_base, uint32_t a, uint32_t b, uint32_t c, bool ccw)
{
   if (*idx_pos + 3u > max_indices)
      return;
   out_indices[(*idx_pos)++] = patch_base + a;
   if (ccw) {
      out_indices[(*idx_pos)++] = patch_base + b;
      out_indices[(*idx_pos)++] = patch_base + c;
   } else {
      out_indices[(*idx_pos)++] = patch_base + c;
      out_indices[(*idx_pos)++] = patch_base + b;
   }
}

uint32_t
pan_exp_poly_tessellate_patches(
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
   uint32_t max_indices)
{
   uint32_t coord_pos = 0;
   uint32_t idx_pos = 0;

   for (uint32_t p = 0; p < nr_patches; p++) {
      const float *ol = default_outer;
      const float *il = default_inner;
      if (tcs_buf_floats && tcs_stride_el >= 6u) {
         ol = &tcs_buf_floats[(size_t)p * tcs_stride_el];
         il = &tcs_buf_floats[(size_t)p * tcs_stride_el + 4u];
      }

      out_coord_allocs[p] = coord_pos;
      const uint32_t patch_base = p * POLY_TES_PATCH_ID_STRIDE;

      if (prim_mode == TESS_PRIMITIVE_ISOLINES) {
         uint32_t n_lines = clamp_tess_level(ol[0], partitioning);
         uint32_t n_segs = clamp_tess_level(ol[1], partitioning);
         if (n_lines == 0u || n_segs == 0u)
            continue;
         uint32_t verts_needed = n_lines * (n_segs + 1u);
         if (verts_needed >= POLY_TES_PATCH_ID_STRIDE ||
             coord_pos + verts_needed > max_coords)
            continue;

         for (uint32_t li = 0; li < n_lines; li++) {
            float v = (float)li / (float)n_lines;
            uint32_t row_base = li * (n_segs + 1u);
            for (uint32_t s = 0; s <= n_segs; s++) {
               float u = (float)s / (float)n_segs;
               out_coords[coord_pos + row_base + s] = make_tess_pt(u, v);
               if (point_mode && idx_pos < max_indices)
                  out_indices[idx_pos++] = patch_base + row_base + s;
            }
            if (!point_mode) {
               for (uint32_t s = 0; s < n_segs; s++) {
                  if (idx_pos + 2u <= max_indices) {
                     out_indices[idx_pos++] = patch_base + row_base + s;
                     out_indices[idx_pos++] = patch_base + row_base + s + 1u;
                  }
               }
            }
         }
         coord_pos += verts_needed;
      } else if (prim_mode == TESS_PRIMITIVE_QUADS) {
         uint32_t o0 = clamp_tess_level(ol[0], partitioning);
         uint32_t o1 = clamp_tess_level(ol[1], partitioning);
         uint32_t o2 = clamp_tess_level(ol[2], partitioning);
         uint32_t o3 = clamp_tess_level(ol[3], partitioning);
         if (o0 == 0u || o1 == 0u || o2 == 0u || o3 == 0u)
            continue;
         uint32_t nu = MAX2(MAX2(o1, o3), clamp_tess_level(il[0], partitioning));
         uint32_t nv = MAX2(MAX2(o0, o2), clamp_tess_level(il[1], partitioning));
         if (nu < 1u) nu = 1u;
         if (nv < 1u) nv = 1u;
         uint32_t verts_needed = (nu + 1u) * (nv + 1u);
         if (verts_needed >= POLY_TES_PATCH_ID_STRIDE ||
             coord_pos + verts_needed > max_coords)
            continue;

         for (uint32_t j = 0; j <= nv; j++) {
            float v = (float)j / (float)nv;
            for (uint32_t i = 0; i <= nu; i++) {
               float u = (float)i / (float)nu;
               uint32_t local_v = j * (nu + 1u) + i;
               out_coords[coord_pos + local_v] = make_tess_pt(u, v);
               if (point_mode && idx_pos < max_indices)
                  out_indices[idx_pos++] = patch_base + local_v;
            }
         }
         if (!point_mode) {
            for (uint32_t j = 0; j < nv; j++) {
               for (uint32_t i = 0; i < nu; i++) {
                  uint32_t v00 = j * (nu + 1u) + i;
                  uint32_t v10 = v00 + 1u;
                  uint32_t v01 = v00 + (nu + 1u);
                  uint32_t v11 = v01 + 1u;
                  emit_tri_indices(out_indices, &idx_pos, max_indices,
                                   patch_base, v00, v10, v11, ccw);
                  emit_tri_indices(out_indices, &idx_pos, max_indices,
                                   patch_base, v00, v11, v01, ccw);
               }
            }
         }
         coord_pos += verts_needed;
      } else {
         /* TESS_PRIMITIVE_TRIANGLES (barycentric triangular subdivision grid) */
         uint32_t o0 = clamp_tess_level(ol[0], partitioning);
         uint32_t o1 = clamp_tess_level(ol[1], partitioning);
         uint32_t o2 = clamp_tess_level(ol[2], partitioning);
         if (o0 == 0u || o1 == 0u || o2 == 0u)
            continue;
         uint32_t n = MAX2(MAX2(o0, o1), MAX2(o2, clamp_tess_level(il[0], partitioning)));
         if (n < 1u) n = 1u;
         uint32_t verts_needed = ((n + 1u) * (n + 2u)) / 2u;
         if (verts_needed >= POLY_TES_PATCH_ID_STRIDE ||
             coord_pos + verts_needed > max_coords)
            continue;

         /* Row r has (n + 1 - r) vertices; row start offset = r*(2*n + 3 - r)/2 */
         uint32_t local_v = 0;
         for (uint32_t r = 0; r <= n; r++) {
            float v = (float)r / (float)n;
            for (uint32_t c = 0; c <= n - r; c++) {
               float u = (float)c / (float)n;
               out_coords[coord_pos + local_v] = make_tess_pt(u, v);
               if (point_mode && idx_pos < max_indices)
                  out_indices[idx_pos++] = patch_base + local_v;
               local_v++;
            }
         }
         if (!point_mode) {
            uint32_t row0 = 0;
            for (uint32_t r = 0; r < n; r++) {
               uint32_t row_len = n + 1u - r;
               uint32_t row1 = row0 + row_len;
               for (uint32_t c = 0; c < n - r; c++) {
                  uint32_t a = row0 + c;
                  uint32_t b = row0 + c + 1u;
                  uint32_t d = row1 + c;
                  emit_tri_indices(out_indices, &idx_pos, max_indices,
                                   patch_base, a, b, d, ccw);
                  if (c + 1u < n - r) {
                     uint32_t e = row1 + c + 1u;
                     emit_tri_indices(out_indices, &idx_pos, max_indices,
                                      patch_base, b, e, d, ccw);
                  }
               }
               row0 = row1;
            }
         }
         coord_pos += verts_needed;
      }
   }

   return idx_pos;
}

/* ---- Live Gallium CSO Helpers & Draw-Time Multi-Pass Dispatch ---------- */

static void *
create_live_compute_cso(struct pipe_context *pipe, nir_shader *nir)
{
   if (!pipe || !pipe->create_compute_state || !nir)
      return NULL;

   prepare_poly_nir_for_gallium(nir);
   struct pipe_compute_state cs = {0};
   cs.ir_type = PIPE_SHADER_IR_NIR;
   cs.prog = nir; /* ownership transferred to create_compute_state */
   cs.static_shared_mem = nir->info.shared_size;
   return pipe->create_compute_state(pipe, &cs);
}

static void *
create_live_hw_vs_cso(struct pipe_context *pipe, nir_shader *nir)
{
   if (!pipe || !pipe->create_vs_state || !nir)
      return NULL;

   prepare_poly_nir_for_gallium(nir);
   struct pipe_shader_state vs = {0};
   vs.type = PIPE_SHADER_IR_NIR;
   vs.ir.nir = nir; /* ownership transferred to create_vs_state */
   return pipe->create_vs_state(pipe, &vs);
}

static uint64_t
poly_resource_gpu_va(struct pipe_resource *res)
{
   if (!res)
      return 0;
   struct panfrost_resource *pr = pan_resource(res);
   if (pr->bo && pr->bo->ptr.gpu)
      return pr->bo->ptr.gpu;
   /* Fallback non-zero deterministic VA for mock unit-test pipe_resources */
   return (uint64_t)(uintptr_t)res;
}

static bool
ensure_poly_scratch_buffers(struct pipe_context *pipe,
                            struct pan_exp_poly_ctx *pctx)
{
   if (!pipe || !pipe->screen)
      return false;

   if (!pctx->heap_buf) {
      pctx->heap_buf = pipe_buffer_create(
         pipe->screen,
         PIPE_BIND_GLOBAL | PIPE_BIND_SHADER_BUFFER |
         PIPE_BIND_INDEX_BUFFER | PIPE_BIND_CONSTANT_BUFFER,
         PIPE_USAGE_STREAM, PAN_EXP_POLY_HEAP_BYTES);
      if (!pctx->heap_buf)
         return false;
   }

   if (!pctx->sink_buf) {
      pctx->sink_buf = pipe_buffer_create(
         pipe->screen,
         PIPE_BIND_GLOBAL | PIPE_BIND_SHADER_BUFFER,
         PIPE_USAGE_DEFAULT, PAN_EXP_POLY_SINK_BYTES);
      if (!pctx->sink_buf)
         return false;
      uint8_t zeros[256];
      memset(zeros, 0, sizeof(zeros));
      for (unsigned off = 0; off < PAN_EXP_POLY_SINK_BYTES; off += sizeof(zeros))
         pipe_buffer_write(pipe, pctx->sink_buf, off, sizeof(zeros), zeros);
   }

   return true;
}

static struct pan_exp_poly_sw_vs_entry *
get_or_compile_sw_vs(struct pipe_context *pipe, struct pan_exp_poly_ctx *pctx)
{
   if (!pctx->bound_vs)
      return NULL;

   if (!pctx->sw_vs_cache)
      pctx->sw_vs_cache = _mesa_pointer_hash_table_create(NULL);

   if (pctx->sw_vs_cache) {
      struct hash_entry *he = _mesa_hash_table_search(pctx->sw_vs_cache, pctx->bound_vs);
      if (he)
         return (struct pan_exp_poly_sw_vs_entry *)he->data;
   }

   struct panfrost_uncompiled_shader *vs_uncomp =
      (struct panfrost_uncompiled_shader *)pctx->bound_vs;
   if (!vs_uncomp || !vs_uncomp->nir)
      return NULL;

   nir_shader *sw_vs = nir_shader_clone(NULL, vs_uncomp->nir);
   ensure_io_lowered(sw_vs);
   uint64_t outputs_written = sw_vs->info.outputs_written;

   NIR_PASS(_, sw_vs, poly_nir_lower_vs_before_gs);
   NIR_PASS(_, sw_vs, poly_nir_lower_sw_vs);
   NIR_PASS(_, sw_vs, pan_exp_poly_lower_sw_vs_inputs, PAN_EXP_POLY_PARAM_UBO);
   sw_vs->info.stage = MESA_SHADER_COMPUTE;
   memset(&sw_vs->info.cs, 0, sizeof(sw_vs->info.cs));
   sw_vs->xfb_info = NULL;

   void *cs_cso = create_live_compute_cso(pipe, sw_vs);
   if (!cs_cso)
      return NULL;

   struct pan_exp_poly_sw_vs_entry *entry = CALLOC_STRUCT(pan_exp_poly_sw_vs_entry);
   if (!entry) {
      if (pipe->delete_compute_state)
         pipe->delete_compute_state(pipe, cs_cso);
      return NULL;
   }
   entry->cs_cso = cs_cso;
   entry->outputs_written = outputs_written;
   if (pctx->sw_vs_cache)
      _mesa_hash_table_insert(pctx->sw_vs_cache, pctx->bound_vs, entry);
   return entry;
}

static void
dispatch_exact_2d(struct pipe_context *pipe, void *cs_cso,
                  uint32_t total_x, uint32_t total_y)
{
   if (!pipe || !pipe->bind_compute_state || !pipe->launch_grid || !cs_cso ||
       total_x == 0u || total_y == 0u)
      return;

   /* Pick largest power-of-two workgroup divisor <= 64 so grid*block == total_x
    * with ZERO out-of-bounds threads on Valhall JM compute jobs! */
   uint32_t wg_x = 64u;
   while (wg_x > 1u && (total_x % wg_x) != 0u)
      wg_x >>= 1u;

   struct pipe_grid_info grid = {0};
   grid.work_dim = (total_y > 1u) ? 2u : 1u;
   grid.block[0] = wg_x;
   grid.block[1] = 1u;
   grid.block[2] = 1u;
   grid.grid[0] = total_x / wg_x;
   grid.grid[1] = total_y;
   grid.grid[2] = 1u;

   pipe->bind_compute_state(pipe, cs_cso);
   pipe->launch_grid(pipe, &grid);
   if (pipe->memory_barrier)
      pipe->memory_barrier(pipe, PIPE_BARRIER_ALL);
}

static void
dispatch_tcs_patches(struct pipe_context *pipe, void *tcs_cs_cso,
                     uint32_t tcs_verts_out, uint32_t patches_per_inst,
                     uint32_t instance_count)
{
   if (!pipe || !pipe->bind_compute_state || !pipe->launch_grid || !tcs_cs_cso ||
       tcs_verts_out == 0u || patches_per_inst == 0u || instance_count == 0u)
      return;

   struct pipe_grid_info grid = {0};
   grid.work_dim = 2u;
   grid.block[0] = tcs_verts_out;
   grid.block[1] = 1u;
   grid.block[2] = 1u;
   grid.grid[0] = patches_per_inst;
   grid.grid[1] = instance_count;
   grid.grid[2] = 1u;

   pipe->bind_compute_state(pipe, tcs_cs_cso);
   pipe->launch_grid(pipe, &grid);
   if (pipe->memory_barrier)
      pipe->memory_barrier(pipe, PIPE_BARRIER_ALL);
}

static void
fill_vbo_table(struct pan_exp_poly_ctx *pctx,
               struct pan_exp_poly_vbo_desc table[PAN_EXP_POLY_MAX_VBOS])
{
   memset(table, 0, sizeof(struct pan_exp_poly_vbo_desc) * PAN_EXP_POLY_MAX_VBOS);
   if (!pctx->bound_velems || !pctx->velems_cache)
      return;

   struct hash_entry *he = _mesa_hash_table_search(pctx->velems_cache, pctx->bound_velems);
   if (!he)
      return;
   const struct pan_exp_poly_velem_record *rec =
      (const struct pan_exp_poly_velem_record *)he->data;

   unsigned n = MIN2(rec->num_elements, PAN_EXP_POLY_MAX_VBOS);
   for (unsigned i = 0; i < n; i++) {
      const struct pipe_vertex_element *el = &rec->elements[i];
      unsigned vbi = el->vertex_buffer_index;
      if (vbi >= PIPE_MAX_ATTRIBS)
         continue;
      const struct pipe_vertex_buffer *vb = &pctx->vbos[vbi];
      if (!vb->buffer.resource)
         continue;
      const struct util_format_description *fdesc =
         util_format_description(el->src_format);
      table[i].base_va = poly_resource_gpu_va(vb->buffer.resource) +
                         vb->buffer_offset + el->src_offset;
      table[i].stride = el->src_stride;
      table[i].divisor = el->instance_divisor;
      table[i].num_comps = fdesc ? fdesc->nr_channels : 4u;
      table[i].elem_bytes = (fdesc && fdesc->nr_channels > 0)
                               ? (fdesc->block.bits / (8u * fdesc->nr_channels))
                               : 4u;
   }
}

static void
bind_poly_param_ubo(struct pipe_context *pipe,
                    const struct pan_exp_poly_param_ubo *ubo)
{
   if (!pipe || !pipe->set_constant_buffer)
      return;
   struct pipe_constant_buffer cb = {0};
   cb.buffer_size = sizeof(*ubo);
   cb.user_buffer = ubo;
   pipe->set_constant_buffer(pipe, MESA_SHADER_COMPUTE, PAN_EXP_POLY_PARAM_UBO, &cb);
   pipe->set_constant_buffer(pipe, MESA_SHADER_VERTEX, PAN_EXP_POLY_PARAM_UBO, &cb);
}

static void
unbind_poly_param_ubo(struct pipe_context *pipe)
{
   if (!pipe || !pipe->set_constant_buffer)
      return;
   pipe->set_constant_buffer(pipe, MESA_SHADER_COMPUTE, PAN_EXP_POLY_PARAM_UBO, NULL);
   pipe->set_constant_buffer(pipe, MESA_SHADER_VERTEX, PAN_EXP_POLY_PARAM_UBO, NULL);
}

static uint32_t
heap_alloc_align(uint32_t *cursor, uint32_t bytes, uint32_t alignment)
{
   uint32_t aligned = align(*cursor, alignment);
   if (aligned + bytes > PAN_EXP_POLY_HEAP_BYTES)
      return UINT32_MAX;
   *cursor = aligned + bytes;
   return aligned;
}

static void
execute_single_poly_draw(struct pipe_context *pipe,
                         struct pan_exp_gl46_ctx *ext,
                         struct pan_exp_poly_ctx *pctx,
                         const struct pipe_draw_info *info,
                         unsigned drawid_offset,
                         const struct pipe_draw_start_count_bias *draw)
{
   if (!draw || draw->count == 0u || info->instance_count == 0u)
      return;

   if (!ensure_poly_scratch_buffers(pipe, pctx))
      return;

   struct pan_exp_poly_shader_cso *gs = ext->bound_gs;
   struct pan_exp_poly_shader_cso *tcs = ext->bound_tcs;
   struct pan_exp_poly_shader_cso *tes = ext->bound_tes;
   const bool has_tess = (tes != NULL);
   const bool has_gs = (gs != NULL);

   struct pan_exp_poly_sw_vs_entry *sw_vs = get_or_compile_sw_vs(pipe, pctx);
   if (!sw_vs || !sw_vs->cs_cso)
      return;

   uint64_t heap_va = poly_resource_gpu_va(pctx->heap_buf);
   uint64_t sink_va = poly_resource_gpu_va(pctx->sink_buf);
   uint32_t cursor = 0;

   /* 1. Upload VBO descriptor table for SW VS attribute loads */
   struct pan_exp_poly_vbo_desc vbo_table[PAN_EXP_POLY_MAX_VBOS];
   fill_vbo_table(pctx, vbo_table);
   uint32_t vbo_off = heap_alloc_align(&cursor, sizeof(vbo_table), 16u);
   if (vbo_off == UINT32_MAX)
      return;
   pipe_buffer_write(pipe, pctx->heap_buf, vbo_off, sizeof(vbo_table), vbo_table);

   /* 2. Build poly_vertex_params and allocate SW VS output buffer */
   const uint32_t wg_size[3] = { 64u, 1u, 1u };
   struct poly_vertex_params vp;
   poly_vertex_params_init(&vp, sw_vs->outputs_written, wg_size);
   poly_vertex_params_set_draw(&vp, draw->count, info->instance_count);

   if (info->index_size && !info->has_user_indices && info->index.resource) {
      vp.index_size_B = info->index_size;
      vp.index_buffer = poly_resource_gpu_va(info->index.resource) +
                        (uint64_t)draw->start * info->index_size;
      vp.index_buffer_range_el =
         (info->index.resource->width0 > draw->start * info->index_size)
            ? (info->index.resource->width0 / info->index_size - draw->start)
            : 0u;
   }

   uint32_t vb_out_bytes = poly_tcs_in_size(draw->count * info->instance_count,
                                            vp.outputs);
   if (vb_out_bytes == 0u)
      vb_out_bytes = 64u;
   uint32_t vb_out_off = heap_alloc_align(&cursor, vb_out_bytes, 16u);
   uint32_t vp_off = heap_alloc_align(&cursor, sizeof(vp), 16u);
   if (vb_out_off == UINT32_MAX || vp_off == UINT32_MAX)
      return;

   vp.output_buffer = heap_va + vb_out_off;
   pipe_buffer_write(pipe, pctx->heap_buf, vp_off, sizeof(vp), &vp);

   struct pan_exp_poly_param_ubo ubo = {0};
   ubo.vertex_param_va = heap_va + vp_off;
   ubo.stat_sink_va = sink_va;
   ubo.ro_sink_va = sink_va;
   ubo.vbo_table_va = heap_va + vbo_off;
   ubo.input_topology = info->mode;
   ubo.first_vertex = info->index_size ? (uint32_t)draw->index_bias : draw->start;
   ubo.base_instance = info->start_instance;
   ubo.draw_id = drawid_offset;

   /* Pass 1: Software Vertex Shader (runs on Mali Valhall v9 Compute Engine) */
   bind_poly_param_ubo(pipe, &ubo);
   dispatch_exact_2d(pipe, sw_vs->cs_cso, draw->count, info->instance_count);
   pctx->stats.sw_vs_dispatches++;

   /* Current primitive stream entering either HW rast or GS */
   enum mesa_prim cur_prim = info->mode;
   uint32_t cur_vert_count = draw->count;
   uint32_t cur_inst_count = info->instance_count;
   uint64_t cur_outputs_mask = vp.outputs;

   /* Pass 2: Tessellation Pipeline (TCS -> Patch Tessellator -> TES) */
   if (has_tess) {
      uint32_t patch_verts = ext->patch_vertices ? ext->patch_vertices : 3u;
      uint32_t in_patches = draw->count / patch_verts;
      if (in_patches == 0u)
         goto cleanup;

      uint32_t unrolled_patches = in_patches * info->instance_count;
      uint32_t tcs_verts_out = (tcs && tcs->tcs_vertices_out)
                                  ? tcs->tcs_vertices_out
                                  : patch_verts;
      uint32_t tcs_stride = (tcs && tcs->tcs_output_stride)
                               ? tcs->tcs_output_stride
                               : poly_tcs_out_stride(0u, tcs_verts_out, vp.outputs);
      if (tcs_stride < 24u)
         tcs_stride = 24u;
      tcs_stride = align(tcs_stride, 4u);

      uint32_t tcs_buf_bytes = unrolled_patches * tcs_stride;
      uint32_t tcs_buf_off = heap_alloc_align(&cursor, tcs_buf_bytes, 16u);
      uint32_t allocs_off = heap_alloc_align(&cursor, unrolled_patches * 4u, 16u);
      /* Reserve space for tessellator coords & index buffer */
      uint32_t max_coords = 16384u;
      uint32_t max_indices = 32768u;
      uint32_t coords_off = heap_alloc_align(&cursor, max_coords * sizeof(struct poly_tess_point), 16u);
      uint32_t tidx_off = heap_alloc_align(&cursor, max_indices * sizeof(uint32_t), 16u);
      uint32_t tp_off = heap_alloc_align(&cursor, sizeof(struct poly_tess_params), 16u);
      if (tcs_buf_off == UINT32_MAX || allocs_off == UINT32_MAX ||
          coords_off == UINT32_MAX || tidx_off == UINT32_MAX ||
          tp_off == UINT32_MAX)
         goto cleanup;

      enum tess_primitive_mode tmode = tes->nir->info.tess._primitive_mode;
      enum poly_tess_partitioning tpart = POLY_TESS_PARTITIONING_INTEGER;
      if (tes->nir->info.tess.spacing == TESS_SPACING_FRACTIONAL_EVEN)
         tpart = POLY_TESS_PARTITIONING_FRACTIONAL_EVEN;
      else if (tes->nir->info.tess.spacing == TESS_SPACING_FRACTIONAL_ODD)
         tpart = POLY_TESS_PARTITIONING_FRACTIONAL_ODD;
      bool point_mode = tes->nir->info.tess.point_mode;
      bool ccw = tes->nir->info.tess.ccw;

      struct poly_tess_params tp = {0};
      tp.patch_coord_buffer = heap_va + coords_off;
      tp.coord_allocs = heap_va + allocs_off;
      tp.tcs_buffer = heap_va + tcs_buf_off;
      tp.index_buffer = heap_va + tidx_off;
      tp.statistic = sink_va;
      tp.tcs_per_vertex_outputs = tcs ? tcs->tcs_per_vertex_outputs : vp.outputs;
      memcpy(tp.tess_level_outer_default, ext->default_outer_level, sizeof(float) * 4);
      memcpy(tp.tess_level_inner_default, ext->default_inner_level, sizeof(float) * 2);
      tp.input_patch_size = patch_verts;
      tp.output_patch_size = tcs_verts_out;
      tp.tcs_patch_constants = tcs ? tcs->tcs_patch_constants : 0u;
      tp.patches_per_instance = in_patches;
      tp.tcs_stride_el = tcs_stride / 4u;
      tp.nr_patches = unrolled_patches;
      tp.partitioning = tpart;
      tp.points_mode = point_mode ? 1u : 0u;
      tp.isolines = (tmode == TESS_PRIMITIVE_ISOLINES) ? 1u : 0u;
      tp.ccw = (!point_mode && tmode != TESS_PRIMITIVE_ISOLINES && !ccw) ? 1u : 0u;

      pipe_buffer_write(pipe, pctx->heap_buf, tp_off, sizeof(tp), &tp);
      ubo.tess_param_va = heap_va + tp_off;
      bind_poly_param_ubo(pipe, &ubo);

      /* Dispatch TCS if bound */
      float *tcs_host_copy = NULL;
      if (tcs && tcs->tcs_cs_cso) {
         dispatch_tcs_patches(pipe, tcs->tcs_cs_cso, tcs_verts_out,
                              in_patches, info->instance_count);
         pctx->stats.tcs_dispatches++;
         if (pipe->flush)
            pipe->flush(pipe, NULL, PIPE_FLUSH_HINT_FINISH);

         struct pipe_transfer *tx = NULL;
         void *mapped = pipe_buffer_map_range(pipe, pctx->heap_buf, tcs_buf_off,
                                              tcs_buf_bytes, PIPE_MAP_READ, &tx);
         if (mapped) {
            tcs_host_copy = (float *)malloc(tcs_buf_bytes);
            if (tcs_host_copy)
               memcpy(tcs_host_copy, mapped, tcs_buf_bytes);
            pipe_buffer_unmap(pipe, tx);
         }
      }

      /* Subdivide domain patches into libpoly fixed-point coords + indices */
      struct poly_tess_point *coords_host =
         (struct poly_tess_point *)calloc(max_coords, sizeof(*coords_host));
      uint32_t *allocs_host = (uint32_t *)calloc(unrolled_patches, sizeof(uint32_t));
      uint32_t *indices_host = (uint32_t *)calloc(max_indices, sizeof(uint32_t));
      uint32_t total_tess_indices = 0;

      if (coords_host && allocs_host && indices_host) {
         total_tess_indices = pan_exp_poly_tessellate_patches(
            tmode, tpart, point_mode, ccw, unrolled_patches,
            tcs_host_copy, tp.tcs_stride_el,
            ext->default_outer_level, ext->default_inner_level,
            coords_host, max_coords, allocs_host, indices_host, max_indices);
         pctx->stats.tessellator_patches += unrolled_patches;
         pctx->stats.tessellator_indices += total_tess_indices;

         if (total_tess_indices > 0u) {
            pipe_buffer_write(pipe, pctx->heap_buf, allocs_off,
                              unrolled_patches * sizeof(uint32_t), allocs_host);
            pipe_buffer_write(pipe, pctx->heap_buf, coords_off,
                              max_coords * sizeof(struct poly_tess_point), coords_host);
            pipe_buffer_write(pipe, pctx->heap_buf, tidx_off,
                              total_tess_indices * sizeof(uint32_t), indices_host);
         }
      }
      free(tcs_host_copy);
      free(coords_host);
      free(allocs_host);
      free(indices_host);

      if (total_tess_indices == 0u)
         goto cleanup;

      enum mesa_prim tes_out_prim =
         point_mode ? MESA_PRIM_POINTS :
         (tmode == TESS_PRIMITIVE_ISOLINES) ? MESA_PRIM_LINES :
         MESA_PRIM_TRIANGLES;

      if (!has_gs) {
         /* Tessellation-only draw: run TES directly as Hardware VS! */
         if (tes->tes_hw_vs_cso && pctx->orig_bind_vs_state && pctx->orig_draw_vbo) {
            pctx->orig_bind_vs_state(pipe, tes->tes_hw_vs_cso);

            struct pipe_draw_info tes_info = *info;
            tes_info.mode = tes_out_prim;
            tes_info.index_size = 4u;
            tes_info.has_user_indices = false;
            tes_info.index.resource = pctx->heap_buf;
            tes_info.instance_count = 1u;
            tes_info.start_instance = 0u;
            tes_info.primitive_restart = false;

            struct pipe_draw_start_count_bias tes_draw = {0};
            tes_draw.start = tidx_off / 4u;
            tes_draw.count = total_tess_indices;

            pctx->orig_draw_vbo(pipe, &tes_info, drawid_offset, NULL, &tes_draw, 1u);
            pctx->stats.hw_rast_draws++;
         }
         goto cleanup;
      }

      /* Combined Tess + GS: run TES as Compute Shader feeding GS vertex_params */
      if (!tes->tes_sw_cs_cso)
         goto cleanup;

      struct poly_vertex_params vp_tes;
      poly_vertex_params_init(&vp_tes, tes->tes_outputs_written, wg_size);
      poly_vertex_params_set_draw(&vp_tes, total_tess_indices, 1u);
      uint32_t tes_vb_bytes = poly_tcs_in_size(total_tess_indices, vp_tes.outputs);
      if (tes_vb_bytes == 0u)
         tes_vb_bytes = 64u;
      uint32_t tes_vb_off = heap_alloc_align(&cursor, tes_vb_bytes, 16u);
      uint32_t vp_tes_off = heap_alloc_align(&cursor, sizeof(vp_tes), 16u);
      if (tes_vb_off == UINT32_MAX || vp_tes_off == UINT32_MAX)
         goto cleanup;
      vp_tes.output_buffer = heap_va + tes_vb_off;
      pipe_buffer_write(pipe, pctx->heap_buf, vp_tes_off, sizeof(vp_tes), &vp_tes);

      ubo.vertex_param_va = heap_va + vp_tes_off;
      bind_poly_param_ubo(pipe, &ubo);
      dispatch_exact_2d(pipe, tes->tes_sw_cs_cso, total_tess_indices, 1u);
      pctx->stats.tes_sw_dispatches++;

      cur_prim = tes_out_prim;
      cur_vert_count = total_tess_indices;
      cur_inst_count = 1u;
      cur_outputs_mask = vp_tes.outputs;
   }

   /* Pass 3: Geometry Shader Multi-Pass Compute Dispatch + gs_copy HW VS */
   if (has_gs) {
      const struct poly_gs_info *gsi = &gs->gs.gs_info;
      uint32_t prim_per_inst = u_decomposed_prims_for_vertices(cur_prim, cur_vert_count);
      if (prim_per_inst == 0u)
         goto cleanup;

      struct poly_geometry_params gp;
      poly_geometry_params_init(&gp, cur_prim, wg_size);
      poly_geometry_params_set_draw(&gp, cur_prim, gsi->shape, gsi->max_indices,
                                    cur_vert_count, cur_inst_count);

      gp.flat_outputs = 0;

      for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
         gp.xfb_offs_ptrs[i] = sink_va;
         gp.xfb_base_original[i] = sink_va;
         gp.xfb_base[i] = sink_va;
      }
      for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
         gp.prims_generated_counter[i] = sink_va;
         gp.xfb_prims_generated_counter[i] = sink_va;
         gp.xfb_overflow[i] = sink_va;
      }
      gp.xfb_any_overflow = sink_va;
      gp.count_buffer_stride = gsi->count_words * 4u;

      uint32_t count_off = UINT32_MAX;
      uint32_t count_bytes = 0;
      if (gp.count_buffer_stride > 0u) {
         count_bytes = gsi->prefix_sum
                          ? (gp.input_primitives * gp.count_buffer_stride)
                          : 16u;
         count_off = heap_alloc_align(&cursor, count_bytes, 16u);
         if (count_off == UINT32_MAX)
            goto cleanup;
         gp.count_buffer = heap_va + count_off;
      } else {
         gp.count_buffer = sink_va;
      }

      uint32_t gs_idx_off = UINT32_MAX;
      if (gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) {
         uint32_t idx_bytes = gp.draw.index_count * 4u;
         if (idx_bytes == 0u)
            idx_bytes = 16u;
         gs_idx_off = heap_alloc_align(&cursor, idx_bytes, 16u);
         if (gs_idx_off == UINT32_MAX)
            goto cleanup;
         gp.output_index_buffer = heap_va + gs_idx_off;
      }

      uint32_t gp_off = heap_alloc_align(&cursor, sizeof(gp), 16u);
      if (gp_off == UINT32_MAX)
         goto cleanup;
      pipe_buffer_write(pipe, pctx->heap_buf, gp_off, sizeof(gp), &gp);

      ubo.geom_param_va = heap_va + gp_off;
      ubo.input_topology = cur_prim;
      bind_poly_param_ubo(pipe, &ubo);

      /* Optional GS Count + Inclusive Prefix Sum + Pre-GS */
      if (gs->gs_count_cs_cso && (gsi->prefix_sum || gsi->xfb)) {
         dispatch_exact_2d(pipe, gs->gs_count_cs_cso, prim_per_inst, cur_inst_count);
         pctx->stats.gs_count_dispatches++;

         if (gsi->prefix_sum && count_off != UINT32_MAX && count_bytes >= 4u) {
            if (pipe->flush)
               pipe->flush(pipe, NULL, PIPE_FLUSH_HINT_FINISH);
            struct pipe_transfer *tx = NULL;
            uint32_t *counts = (uint32_t *)pipe_buffer_map_range(
               pipe, pctx->heap_buf, count_off, count_bytes,
               PIPE_MAP_READ | PIPE_MAP_WRITE, &tx);
            if (counts) {
               uint32_t words = gsi->count_words;
               for (uint32_t w = 0; w < words; w++) {
                  uint32_t acc = 0;
                  for (uint32_t i = 0; i < gp.input_primitives; i++) {
                     acc += counts[i * words + w];
                     counts[i * words + w] = acc;
                  }
               }
               pipe_buffer_unmap(pipe, tx);
            }
         }
      }

      if (gs->pre_gs_cs_cso && (gsi->prefix_sum || gsi->xfb)) {
         dispatch_exact_2d(pipe, gs->pre_gs_cs_cso, 1u, 1u);
         pctx->stats.pre_gs_dispatches++;
      }

      /* Main GS compute pass */
      if (!gs->gs_main_cs_cso)
         goto cleanup;
      dispatch_exact_2d(pipe, gs->gs_main_cs_cso, prim_per_inst, cur_inst_count);
      pctx->stats.gs_main_dispatches++;

      /* Hardware Rasterization Draw via gs_copy Vertex Shader */
      if (gs->gs_copy_vs_cso && pctx->orig_bind_vs_state && pctx->orig_draw_vbo &&
          gp.draw.index_count > 0u && gp.draw.instance_count > 0u) {
         pctx->orig_bind_vs_state(pipe, gs->gs_copy_vs_cso);

         struct pipe_draw_info rast_info = *info;
         rast_info.mode = gsi->mode;
         rast_info.index_size = poly_gs_index_size(gsi->shape);
         rast_info.has_user_indices = false;
         rast_info.instance_count = gp.draw.instance_count;
         rast_info.start_instance = 0u;
         rast_info.primitive_restart =
            (gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED &&
             gsi->mode != MESA_PRIM_POINTS);
         rast_info.restart_index = 0xFFFFFFFFu;

         struct pipe_draw_start_count_bias rast_draw = {0};
         rast_draw.count = gp.draw.index_count;

         if (gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) {
            rast_info.index.resource = pctx->heap_buf;
            rast_draw.start = gs_idx_off / 4u;
         } else if (gsi->shape == POLY_GS_SHAPE_STATIC_INDEXED) {
            if (!pctx->static_idx_buf) {
               pctx->static_idx_buf = pipe_buffer_create(
                  pipe->screen, PIPE_BIND_INDEX_BUFFER, PIPE_USAGE_IMMUTABLE,
                  sizeof(gsi->topology));
            }
            if (pctx->static_idx_buf) {
               pipe_buffer_write(pipe, pctx->static_idx_buf, 0,
                                 sizeof(gsi->topology), gsi->topology);
               rast_info.index.resource = pctx->static_idx_buf;
               rast_draw.start = 0u;
            }
         } else {
            rast_info.index.resource = NULL;
            rast_draw.start = 0u;
         }

         pctx->orig_draw_vbo(pipe, &rast_info, drawid_offset, NULL, &rast_draw, 1u);
         pctx->stats.hw_rast_draws++;
      }
   }

   (void)cur_outputs_mask;

cleanup:
   /* Restore original Gallium VS, CS, and UBO 14 state cleanly */
   if (pctx->orig_bind_vs_state)
      pctx->orig_bind_vs_state(pipe, pctx->bound_vs);
   if (pctx->orig_bind_compute_state)
      pctx->orig_bind_compute_state(pipe, pctx->bound_cs);
   unbind_poly_param_ubo(pipe);
}

void
pan_exp_poly_draw_vbo(struct pipe_context *pipe,
                      const struct pipe_draw_info *info,
                      unsigned drawid_offset,
                      const struct pipe_draw_indirect_info *indirect,
                      const struct pipe_draw_start_count_bias *draws,
                      unsigned num_draws)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (!ext || !ext->poly_ctx)
      return;

   struct pan_exp_poly_ctx *pctx = ext->poly_ctx;

   /* Ultra-fast path: no GS/Tessellation bound -> direct pass-through! */
   if (pctx->in_poly_draw ||
       (!ext->bound_gs && !ext->bound_tcs && !ext->bound_tes)) {
      if (pctx->orig_draw_vbo)
         pctx->orig_draw_vbo(pipe, info, drawid_offset, indirect, draws, num_draws);
      return;
   }

   pctx->in_poly_draw = true;
   pctx->stats.draws_intercepted++;

   if (indirect && indirect->buffer) {
      /* Read indirect draw descriptor(s) into direct draw structs */
      unsigned dc = indirect->draw_count ? indirect->draw_count : 1u;
      unsigned stride = indirect->stride ? indirect->stride : (info->index_size ? 20u : 16u);
      struct pipe_transfer *tx = NULL;
      const uint8_t *raw = (const uint8_t *)pipe_buffer_map_range(
         pipe, indirect->buffer, indirect->offset, dc * stride,
         PIPE_MAP_READ, &tx);
      if (raw) {
         for (unsigned d = 0; d < dc; d++) {
            const uint32_t *w = (const uint32_t *)(raw + d * stride);
            struct pipe_draw_info di = *info;
            struct pipe_draw_start_count_bias sc = {0};
            sc.count = w[0];
            di.instance_count = w[1];
            sc.start = w[2];
            if (info->index_size) {
               sc.index_bias = (int)w[3];
               di.start_instance = w[4];
            } else {
               di.start_instance = w[3];
            }
            execute_single_poly_draw(pipe, ext, pctx, &di, drawid_offset + d, &sc);
         }
         pipe_buffer_unmap(pipe, tx);
      }
   } else {
      for (unsigned d = 0; d < num_draws; d++)
         execute_single_poly_draw(pipe, ext, pctx, info, drawid_offset + d, &draws[d]);
   }

   pctx->in_poly_draw = false;
}

bool
pan_exp_poly_get_dispatch_stats(struct pipe_context *pipe,
                                struct pan_exp_poly_dispatch_stats *out)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (!ext || !ext->poly_ctx || !out)
      return false;
   *out = ext->poly_ctx->stats;
   return true;
}

/* ---- Gallium Screen Caps & Context CSO Hooks --------------------------- */

void
pan_exp_poly_init_screen_caps(struct panfrost_screen *screen)
{
   struct panfrost_device *dev = &screen->dev;
   if (dev->arch < 9)
      return;

   bool is_nofp16 = (dev->debug & PAN_DBG_NOFP16) != 0;
   const mesa_shader_stage poly_stages[3] = {
      MESA_SHADER_GEOMETRY,
      MESA_SHADER_TESS_CTRL,
      MESA_SHADER_TESS_EVAL,
   };

   for (unsigned k = 0; k < ARRAY_SIZE(poly_stages); k++) {
      mesa_shader_stage st = poly_stages[k];
      struct pipe_shader_caps *sc =
         (struct pipe_shader_caps *)&screen->base.shader_caps[st];

      sc->max_instructions = 16384;
      sc->max_alu_instructions = 16384;
      sc->max_tex_instructions = 16384;
      sc->max_tex_indirections = 16384;
      sc->max_control_flow_depth = 1024;
      sc->max_inputs = 32;
      sc->max_outputs = 32;
      sc->max_temps = 256;
      sc->max_const_buffer0_size = 16 * 1024 * sizeof(float);
      sc->max_const_buffers = PAN_MAX_CONST_BUFFERS;
      sc->indirect_temp_addr = true;
      sc->indirect_const_addr = true;
      sc->integers = true;
      sc->fp16 = !is_nofp16;
      sc->glsl_16bit_consts = !is_nofp16;
      sc->fp16_const_buffers = !is_nofp16;
      sc->glsl_16bit_load_dst = true;
      sc->max_texture_samplers = PIPE_MAX_SAMPLERS;
      sc->max_sampler_views = PIPE_MAX_SHADER_SAMPLER_VIEWS;
      sc->supported_irs = (1 << PIPE_SHADER_IR_NIR);
      sc->max_shader_buffers = 16;
      sc->max_shader_images = PIPE_MAX_SHADER_IMAGES;
   }

   /* Geometry & Tessellation limits matching PanVK Valhall v9 libpoly */
   struct pipe_caps *caps = (struct pipe_caps *)&screen->base.caps;
   caps->max_geometry_output_vertices = 1024;
   caps->max_geometry_total_output_components = 1024;
   caps->max_gs_invocations = 32;
   caps->max_shader_patch_varyings = 30;
   caps->max_vertex_streams = POLY_MAX_VERTEX_STREAMS;
   caps->glsl_tess_levels_as_inputs = true;
   caps->tes_layer_viewport = true;

   /* Attach Valhall v9 Soft-FP64 NIR options to the new poly stages */
   for (unsigned k = 0; k < ARRAY_SIZE(poly_stages); k++) {
      screen->base.nir_options[poly_stages[k]] =
         pan_exp_gl46_get_nir_options_v9(false);
   }
}

static void *
pan_exp_poly_create_stage_state(struct pipe_context *pipe,
                                const struct pipe_shader_state *cso,
                                mesa_shader_stage expected_stage)
{
   nir_shader *nir = (cso->type == PIPE_SHADER_IR_TGSI)
                        ? tgsi_to_nir(cso->tokens, pipe->screen, false)
                        : cso->ir.nir;
   if (!nir)
      return NULL;

   struct pan_exp_poly_shader_cso *so =
      rzalloc(NULL, struct pan_exp_poly_shader_cso);
   if (!so) {
      ralloc_free(nir);
      return NULL;
   }

   so->stage = expected_stage;
   so->nir = nir;
   ralloc_steal(so, nir);
   so->stream_output = cso->stream_output;

   struct panfrost_device *dev = pipe->screen ? pan_device(pipe->screen) : NULL;
   uint64_t gpu_id = (dev && dev->kmod.dev) ? panfrost_device_gpu_id(dev) : 0x90930010ull;
   uint32_t gpu_variant = (dev && dev->kmod.dev) ? dev->kmod.dev->props.gpu_variant : 0u;

   if (expected_stage == MESA_SHADER_GEOMETRY) {
      /* Compile Valhall ISA bundle AND live Gallium CSOs for draw-time dispatch */
      pan_exp_poly_compile_gs_to_valhall(gpu_id, gpu_variant, nir, &so->gs);

      nir_shader *gs_live = nir_shader_clone(NULL, nir);
      ensure_io_lowered(gs_live);
      nir_shader *gs_count = NULL;
      nir_shader *gs_copy = NULL;
      nir_shader *pre_gs = NULL;
      struct poly_gs_info live_info = {0};
      NIR_PASS(_, gs_live, poly_nir_lower_gs, &gs_count, &gs_copy, &pre_gs, &live_info);
      so->gs.gs_info = live_info;

      so->gs_main_cs_cso = create_live_compute_cso(pipe, gs_live);
      if (gs_count)
         so->gs_count_cs_cso = create_live_compute_cso(pipe, gs_count);
      if (pre_gs)
         so->pre_gs_cs_cso = create_live_compute_cso(pipe, pre_gs);
      if (gs_copy)
         so->gs_copy_vs_cso = create_live_hw_vs_cso(pipe, gs_copy);
   } else if (expected_stage == MESA_SHADER_TESS_CTRL) {
      pan_exp_poly_compile_tcs_to_valhall(gpu_id, gpu_variant, nir, &so->tcs_cs);

      nir_shader *tcs_live = nir_shader_clone(NULL, nir);
      ensure_io_lowered(tcs_live);
      so->tcs_per_vertex_outputs = poly_tcs_per_vertex_outputs(tcs_live);
      so->tcs_output_stride = poly_tcs_output_stride(tcs_live);
      so->tcs_patch_constants = util_last_bit(tcs_live->info.patch_outputs_written);
      so->tcs_vertices_out = tcs_live->info.tess.tcs_vertices_out;

      NIR_PASS(_, tcs_live, poly_nir_lower_tcs, true);
      tcs_live->info.stage = MESA_SHADER_COMPUTE;
      memset(&tcs_live->info.cs, 0, sizeof(tcs_live->info.cs));
      so->tcs_cs_cso = create_live_compute_cso(pipe, tcs_live);
   } else if (expected_stage == MESA_SHADER_TESS_EVAL) {
      pan_exp_poly_compile_tes_to_valhall(gpu_id, gpu_variant, nir, true,
                                          &so->tes_hw_vs);
      pan_exp_poly_compile_tes_to_valhall(gpu_id, gpu_variant, nir, false,
                                          &so->tes_sw_cs);

      nir_shader *tes_hw = nir_shader_clone(NULL, nir);
      ensure_io_lowered(tes_hw);
      so->tes_outputs_written = tes_hw->info.outputs_written;
      NIR_PASS(_, tes_hw, poly_nir_lower_tes, true);
      so->tes_hw_vs_cso = create_live_hw_vs_cso(pipe, tes_hw);

      nir_shader *tes_sw = nir_shader_clone(NULL, nir);
      ensure_io_lowered(tes_sw);
      NIR_PASS(_, tes_sw, poly_nir_lower_tes, false);
      NIR_PASS(_, tes_sw, poly_nir_lower_vs_before_gs);
      tes_sw->info.stage = MESA_SHADER_COMPUTE;
      memset(&tes_sw->info.cs, 0, sizeof(tes_sw->info.cs));
      tes_sw->xfb_info = NULL;
      so->tes_sw_cs_cso = create_live_compute_cso(pipe, tes_sw);
   }

   return so;
}

static void *
pan_exp_create_gs_state(struct pipe_context *pipe,
                        const struct pipe_shader_state *cso)
{
   return pan_exp_poly_create_stage_state(pipe, cso, MESA_SHADER_GEOMETRY);
}

static void *
pan_exp_create_tcs_state(struct pipe_context *pipe,
                         const struct pipe_shader_state *cso)
{
   return pan_exp_poly_create_stage_state(pipe, cso, MESA_SHADER_TESS_CTRL);
}

static void *
pan_exp_create_tes_state(struct pipe_context *pipe,
                         const struct pipe_shader_state *cso)
{
   return pan_exp_poly_create_stage_state(pipe, cso, MESA_SHADER_TESS_EVAL);
}

static void
pan_exp_bind_gs_state(struct pipe_context *pipe, void *hwcso)
{
   /* Defensive guard: util_blitter uses INVALID_PTR ((void *)(intptr_t)-1) if
    * a caller forgets util_blitter_save_geometry_shader(). Never store it. */
   if (hwcso == (void *)(intptr_t)-1)
      hwcso = NULL;
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext)
      ext->bound_gs = (struct pan_exp_poly_shader_cso *)hwcso;
}

static void
pan_exp_bind_tcs_state(struct pipe_context *pipe, void *hwcso)
{
   if (hwcso == (void *)(intptr_t)-1)
      hwcso = NULL;
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext)
      ext->bound_tcs = (struct pan_exp_poly_shader_cso *)hwcso;
}

static void
pan_exp_bind_tes_state(struct pipe_context *pipe, void *hwcso)
{
   if (hwcso == (void *)(intptr_t)-1)
      hwcso = NULL;
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext)
      ext->bound_tes = (struct pan_exp_poly_shader_cso *)hwcso;
}

static void
pan_exp_delete_poly_state(struct pipe_context *pipe, void *hwcso)
{
   struct pan_exp_poly_shader_cso *so = (struct pan_exp_poly_shader_cso *)hwcso;
   if (!so)
      return;

   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext) {
      if (ext->bound_gs == so) ext->bound_gs = NULL;
      if (ext->bound_tcs == so) ext->bound_tcs = NULL;
      if (ext->bound_tes == so) ext->bound_tes = NULL;
   }

   if (pipe) {
      if (pipe->delete_compute_state) {
         if (so->gs_main_cs_cso) pipe->delete_compute_state(pipe, so->gs_main_cs_cso);
         if (so->gs_count_cs_cso) pipe->delete_compute_state(pipe, so->gs_count_cs_cso);
         if (so->pre_gs_cs_cso) pipe->delete_compute_state(pipe, so->pre_gs_cs_cso);
         if (so->tcs_cs_cso) pipe->delete_compute_state(pipe, so->tcs_cs_cso);
         if (so->tes_sw_cs_cso) pipe->delete_compute_state(pipe, so->tes_sw_cs_cso);
      }
      if (pipe->delete_vs_state) {
         if (so->gs_copy_vs_cso) pipe->delete_vs_state(pipe, so->gs_copy_vs_cso);
         if (so->tes_hw_vs_cso) pipe->delete_vs_state(pipe, so->tes_hw_vs_cso);
      }
   }

   pan_exp_poly_gs_bundle_fini(&so->gs);
   pan_exp_poly_stage_fini(&so->tcs_cs);
   pan_exp_poly_stage_fini(&so->tes_hw_vs);
   pan_exp_poly_stage_fini(&so->tes_sw_cs);
   ralloc_free(so);
}

static void
pan_exp_set_tess_state(struct pipe_context *pipe,
                       const float default_outer_level[4],
                       const float default_inner_level[2])
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (!ext)
      return;
   memcpy(ext->default_outer_level, default_outer_level, sizeof(float) * 4);
   memcpy(ext->default_inner_level, default_inner_level, sizeof(float) * 2);
}

static void
pan_exp_set_patch_vertices(struct pipe_context *pipe, uint8_t patch_vertices)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext)
      ext->patch_vertices = patch_vertices;
}

/* ---- State-Tracking Wrappers (VS, FS, CS, VBOs, Vertex Elements) ------- */

static void
pan_exp_poly_bind_vs_state(struct pipe_context *pipe, void *hwcso)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext && ext->poly_ctx) {
      ext->poly_ctx->bound_vs = hwcso;
      if (ext->poly_ctx->orig_bind_vs_state)
         ext->poly_ctx->orig_bind_vs_state(pipe, hwcso);
   }
}

static void
pan_exp_poly_delete_vs_state(struct pipe_context *pipe, void *hwcso)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext && ext->poly_ctx) {
      struct pan_exp_poly_ctx *pctx = ext->poly_ctx;
      if (pctx->bound_vs == hwcso)
         pctx->bound_vs = NULL;
      if (pctx->sw_vs_cache) {
         struct hash_entry *he = _mesa_hash_table_search(pctx->sw_vs_cache, hwcso);
         if (he) {
            struct pan_exp_poly_sw_vs_entry *e =
               (struct pan_exp_poly_sw_vs_entry *)he->data;
            if (e) {
               if (e->cs_cso && pipe->delete_compute_state)
                  pipe->delete_compute_state(pipe, e->cs_cso);
               FREE(e);
            }
            _mesa_hash_table_remove(pctx->sw_vs_cache, he);
         }
      }
      if (pctx->orig_delete_vs_state)
         pctx->orig_delete_vs_state(pipe, hwcso);
   }
}

static void
pan_exp_poly_bind_fs_state(struct pipe_context *pipe, void *hwcso)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext && ext->poly_ctx) {
      ext->poly_ctx->bound_fs = hwcso;
      if (ext->poly_ctx->orig_bind_fs_state)
         ext->poly_ctx->orig_bind_fs_state(pipe, hwcso);
   }
}

static void
pan_exp_poly_bind_compute_state(struct pipe_context *pipe, void *hwcso)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext && ext->poly_ctx) {
      if (!ext->poly_ctx->in_poly_draw)
         ext->poly_ctx->bound_cs = hwcso;
      if (ext->poly_ctx->orig_bind_compute_state)
         ext->poly_ctx->orig_bind_compute_state(pipe, hwcso);
   }
}

static void *
pan_exp_poly_create_velems(struct pipe_context *pipe, unsigned num_elements,
                           const struct pipe_vertex_element *elements)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (!ext || !ext->poly_ctx || !ext->poly_ctx->orig_create_velems)
      return NULL;

   void *hwcso = ext->poly_ctx->orig_create_velems(pipe, num_elements, elements);
   if (hwcso) {
      struct pan_exp_poly_ctx *pctx = ext->poly_ctx;
      if (!pctx->velems_cache)
         pctx->velems_cache = _mesa_pointer_hash_table_create(NULL);
      if (pctx->velems_cache) {
         struct pan_exp_poly_velem_record *rec =
            CALLOC_STRUCT(pan_exp_poly_velem_record);
         if (rec) {
            rec->num_elements = MIN2(num_elements, PIPE_MAX_ATTRIBS);
            memcpy(rec->elements, elements,
                   rec->num_elements * sizeof(struct pipe_vertex_element));
            _mesa_hash_table_insert(pctx->velems_cache, hwcso, rec);
         }
      }
   }
   return hwcso;
}

static void
pan_exp_poly_bind_velems(struct pipe_context *pipe, void *hwcso)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext && ext->poly_ctx) {
      ext->poly_ctx->bound_velems = hwcso;
      if (ext->poly_ctx->orig_bind_velems)
         ext->poly_ctx->orig_bind_velems(pipe, hwcso);
   }
}

static void
pan_exp_poly_delete_velems(struct pipe_context *pipe, void *hwcso)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext && ext->poly_ctx) {
      struct pan_exp_poly_ctx *pctx = ext->poly_ctx;
      if (pctx->bound_velems == hwcso)
         pctx->bound_velems = NULL;
      if (pctx->velems_cache) {
         struct hash_entry *he = _mesa_hash_table_search(pctx->velems_cache, hwcso);
         if (he) {
            FREE(he->data);
            _mesa_hash_table_remove(pctx->velems_cache, he);
         }
      }
      if (pctx->orig_delete_velems)
         pctx->orig_delete_velems(pipe, hwcso);
   }
}

static void
pan_exp_poly_set_vertex_buffers(struct pipe_context *pipe,
                                unsigned num_buffers,
                                const struct pipe_vertex_buffer *buffers)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (ext && ext->poly_ctx) {
      struct pan_exp_poly_ctx *pctx = ext->poly_ctx;
      unsigned n = MIN2(num_buffers, PIPE_MAX_ATTRIBS);
      for (unsigned i = 0; i < n; i++) {
         if (buffers) {
            pctx->vbos[i] = buffers[i];
         } else {
            memset(&pctx->vbos[i], 0, sizeof(pctx->vbos[i]));
         }
      }
      for (unsigned i = n; i < pctx->num_vbos; i++)
         memset(&pctx->vbos[i], 0, sizeof(pctx->vbos[i]));
      pctx->num_vbos = n;

      if (pctx->orig_set_vertex_buffers)
         pctx->orig_set_vertex_buffers(pipe, num_buffers, buffers);
   }
}

void
pan_exp_poly_init_context(struct pipe_context *pipe)
{
   struct pan_exp_gl46_ctx *ext = pan_exp_gl46_get_ctx(pipe);
   if (!ext)
      return;

   struct pan_exp_poly_ctx *pctx = CALLOC_STRUCT(pan_exp_poly_ctx);
   if (!pctx)
      return;

   pctx->orig_draw_vbo = pipe->draw_vbo;
   pctx->orig_bind_vs_state = pipe->bind_vs_state;
   pctx->orig_delete_vs_state = pipe->delete_vs_state;
   pctx->orig_bind_fs_state = pipe->bind_fs_state;
   pctx->orig_bind_compute_state = pipe->bind_compute_state;
   pctx->orig_create_velems = pipe->create_vertex_elements_state;
   pctx->orig_bind_velems = pipe->bind_vertex_elements_state;
   pctx->orig_delete_velems = pipe->delete_vertex_elements_state;
   pctx->orig_set_vertex_buffers = pipe->set_vertex_buffers;

   ext->poly_ctx = pctx;
   ext->orig_draw_vbo = pipe->draw_vbo;

   pipe->draw_vbo = pan_exp_poly_draw_vbo;
   if (pipe->bind_vs_state)
      pipe->bind_vs_state = pan_exp_poly_bind_vs_state;
   if (pipe->delete_vs_state)
      pipe->delete_vs_state = pan_exp_poly_delete_vs_state;
   if (pipe->bind_fs_state)
      pipe->bind_fs_state = pan_exp_poly_bind_fs_state;
   if (pipe->bind_compute_state)
      pipe->bind_compute_state = pan_exp_poly_bind_compute_state;
   if (pipe->create_vertex_elements_state)
      pipe->create_vertex_elements_state = pan_exp_poly_create_velems;
   if (pipe->bind_vertex_elements_state)
      pipe->bind_vertex_elements_state = pan_exp_poly_bind_velems;
   if (pipe->delete_vertex_elements_state)
      pipe->delete_vertex_elements_state = pan_exp_poly_delete_velems;
   if (pipe->set_vertex_buffers)
      pipe->set_vertex_buffers = pan_exp_poly_set_vertex_buffers;

   pipe->create_gs_state = pan_exp_create_gs_state;
   pipe->bind_gs_state = pan_exp_bind_gs_state;
   pipe->delete_gs_state = pan_exp_delete_poly_state;

   pipe->create_tcs_state = pan_exp_create_tcs_state;
   pipe->bind_tcs_state = pan_exp_bind_tcs_state;
   pipe->delete_tcs_state = pan_exp_delete_poly_state;

   pipe->create_tes_state = pan_exp_create_tes_state;
   pipe->bind_tes_state = pan_exp_bind_tes_state;
   pipe->delete_tes_state = pan_exp_delete_poly_state;

   pipe->set_tess_state = pan_exp_set_tess_state;
   pipe->set_patch_vertices = pan_exp_set_patch_vertices;
}

void
pan_exp_poly_destroy_context(struct pipe_context *pipe,
                             struct pan_exp_gl46_ctx *ext)
{
   if (!ext || !ext->poly_ctx)
      return;

   struct pan_exp_poly_ctx *pctx = ext->poly_ctx;
   if (pctx->sw_vs_cache) {
      hash_table_foreach(pctx->sw_vs_cache, he) {
         struct pan_exp_poly_sw_vs_entry *e =
            (struct pan_exp_poly_sw_vs_entry *)he->data;
         if (e) {
            if (e->cs_cso && pipe && pipe->delete_compute_state)
               pipe->delete_compute_state(pipe, e->cs_cso);
            FREE(e);
         }
      }
      _mesa_hash_table_destroy(pctx->sw_vs_cache, NULL);
   }

   if (pctx->velems_cache) {
      hash_table_foreach(pctx->velems_cache, he) {
         FREE(he->data);
      }
      _mesa_hash_table_destroy(pctx->velems_cache, NULL);
   }

   pipe_resource_reference(&pctx->heap_buf, NULL);
   pipe_resource_reference(&pctx->sink_buf, NULL);
   pipe_resource_reference(&pctx->static_idx_buf, NULL);

   FREE(pctx);
   ext->poly_ctx = NULL;
}
