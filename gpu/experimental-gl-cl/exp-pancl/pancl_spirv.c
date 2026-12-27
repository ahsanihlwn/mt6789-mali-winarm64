/*
 * Direct Native Panfrost OpenCL 3.0 SPIR-V -> NIR -> Valhall v9 Compiler
 * ZERO Vulkan / ZERO PanVK / ZERO clvk
 *
 * SPDX-License-Identifier: MIT
 */

#include "pancl_spirv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/spirv/nir_spirv.h"
#include "compiler/spirv/spirv.h"
#include "compiler/spirv/spirv_info.h"
#include "compiler/shader_info.h"
#include "util/macros.h"
#include "util/u_dynarray.h"

#include "gallium/drivers/panfrost/pan_context.h"
#include "panfrost/compiler/bifrost/bifrost_compile.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/model/pan_model.h"

#ifdef _WIN32
extern unsigned long __stdcall GetEnvironmentVariableA(const char *, char *, unsigned long);
#endif

static void
pancl_set_err(char *buf, size_t cap, const char *msg)
{
   if (buf && cap > 0) {
      snprintf(buf, cap, "%s", msg ? msg : "unknown error");
   }
}

/* --- Lightweight SPIR-V 1.x OpenCL Kernel Inspector --- */

typedef struct spv_type_info {
   uint32_t op;
   uint32_t width;        /* bits for int/float, count for vector/array */
   uint32_t elem_type_id; /* pointed-to or element type */
   uint32_t storage_class;
   uint32_t param_count;
   uint32_t param_types[PANCL_MAX_KERNEL_ARGS];
} spv_type_info;

static uint32_t
spv_type_byte_size(const spv_type_info *types, uint32_t bound, uint32_t tid,
                   uint32_t addr_bytes, uint32_t *out_align)
{
   if (tid == 0 || tid >= bound) {
      if (out_align) *out_align = 4;
      return 4;
   }
   const spv_type_info *t = &types[tid];
   switch (t->op) {
   case SpvOpTypeInt:
   case SpvOpTypeFloat: {
      uint32_t bytes = t->width >= 8 ? (t->width / 8u) : 1u;
      if (out_align) *out_align = bytes;
      return bytes;
   }
   case SpvOpTypeVector: {
      uint32_t ea = 4;
      uint32_t es = spv_type_byte_size(types, bound, t->elem_type_id, addr_bytes, &ea);
      uint32_t cnt = t->width == 3 ? 4u : t->width; /* OpenCL vec3 aligns like vec4 */
      uint32_t bytes = es * cnt;
      if (out_align) *out_align = bytes;
      return bytes;
   }
   case SpvOpTypePointer:
      if (out_align) *out_align = addr_bytes;
      return addr_bytes;
   case SpvOpTypeSampler:
   case SpvOpTypeImage:
      if (out_align) *out_align = 4;
      return 4;
   default:
      if (out_align) *out_align = 4;
      return 4;
   }
}

bool
pancl_spirv_inspect(const uint32_t *words, size_t word_count,
                    pancl_spirv_module_info *out_info,
                    char *err_log, size_t err_log_cap)
{
   if (!words || word_count < 5 || !out_info) {
      pancl_set_err(err_log, err_log_cap, "invalid SPIR-V buffer");
      return false;
   }
   if (words[0] != SpvMagicNumber) {
      pancl_set_err(err_log, err_log_cap, "bad SPIR-V magic number");
      return false;
   }

   memset(out_info, 0, sizeof(*out_info));
   const uint32_t bound = words[3];
   if (bound == 0 || bound > 1u << 20) {
      pancl_set_err(err_log, err_log_cap, "invalid SPIR-V ID bound");
      return false;
   }

   spv_type_info *types = (spv_type_info *)calloc(bound, sizeof(spv_type_info));
   char (*names)[PANCL_MAX_NAME_LEN] = (char (*)[PANCL_MAX_NAME_LEN])calloc(bound, PANCL_MAX_NAME_LEN);
   uint32_t *func_type_id = (uint32_t *)calloc(bound, sizeof(uint32_t));
   uint32_t *func_param_ids = (uint32_t *)calloc((size_t)bound * PANCL_MAX_KERNEL_ARGS, sizeof(uint32_t));
   uint32_t *func_param_cnt = (uint32_t *)calloc(bound, sizeof(uint32_t));
   uint32_t (*exec_local_size)[3] = (uint32_t (*)[3])calloc(bound, sizeof(uint32_t) * 3);

   if (!types || !names || !func_type_id || !func_param_ids || !func_param_cnt || !exec_local_size) {
      free(types); free(names); free(func_type_id);
      free(func_param_ids); free(func_param_cnt); free(exec_local_size);
      pancl_set_err(err_log, err_log_cap, "out of memory inspecting SPIR-V");
      return false;
   }

   uint32_t addr_bytes = 8;
   uint32_t ep_func_ids[PANCL_MAX_KERNELS] = {0};
   uint32_t cur_func = 0;

   size_t pos = 5;
   while (pos < word_count) {
      uint32_t wc = words[pos] >> 16;
      uint32_t op = words[pos] & 0xFFFFu;
      if (wc == 0 || pos + wc > word_count) {
         free(types); free(names); free(func_type_id);
         free(func_param_ids); free(func_param_cnt); free(exec_local_size);
         pancl_set_err(err_log, err_log_cap, "truncated SPIR-V instruction");
         return false;
      }

      switch (op) {
      case SpvOpMemoryModel:
         if (wc >= 3) {
            if (words[pos + 1] == SpvAddressingModelPhysical32)
               addr_bytes = 4;
            else if (words[pos + 1] == SpvAddressingModelPhysical64)
               addr_bytes = 8;
         }
         break;

      case SpvOpEntryPoint:
         if (wc >= 4 && words[pos + 1] == SpvExecutionModelKernel &&
             out_info->num_kernels < PANCL_MAX_KERNELS) {
            uint32_t fid = words[pos + 2];
            uint32_t kidx = out_info->num_kernels++;
            ep_func_ids[kidx] = fid;
            pancl_kernel_meta *km = &out_info->kernels[kidx];
            const char *sname = (const char *)&words[pos + 3];
            size_t max_chars = (wc - 3) * 4;
            size_t len = strnlen(sname, max_chars);
            if (len >= PANCL_MAX_NAME_LEN)
               len = PANCL_MAX_NAME_LEN - 1;
            memcpy(km->name, sname, len);
            km->name[len] = '\0';
            km->off_base_global_id = UINT32_MAX;
            km->off_global_size = UINT32_MAX;
            km->off_base_wg_id = UINT32_MAX;
            km->off_num_wgs = UINT32_MAX;
            km->off_work_dim = UINT32_MAX;
         }
         break;

      case SpvOpExecutionMode:
         if (wc >= 6 && words[pos + 2] == SpvExecutionModeLocalSize) {
            uint32_t fid = words[pos + 1];
            if (fid < bound) {
               exec_local_size[fid][0] = words[pos + 3];
               exec_local_size[fid][1] = words[pos + 4];
               exec_local_size[fid][2] = words[pos + 5];
            }
         }
         break;

      case SpvOpName:
         if (wc >= 3 && words[pos + 1] < bound) {
            uint32_t id = words[pos + 1];
            const char *sname = (const char *)&words[pos + 2];
            size_t max_chars = (wc - 2) * 4;
            size_t len = strnlen(sname, max_chars);
            if (len >= PANCL_MAX_NAME_LEN)
               len = PANCL_MAX_NAME_LEN - 1;
            memcpy(names[id], sname, len);
            names[id][len] = '\0';
         }
         break;

      case SpvOpTypeInt:
         if (wc >= 3 && words[pos + 1] < bound) {
            types[words[pos + 1]].op = op;
            types[words[pos + 1]].width = words[pos + 2];
         }
         break;

      case SpvOpTypeFloat:
         if (wc >= 3 && words[pos + 1] < bound) {
            types[words[pos + 1]].op = op;
            types[words[pos + 1]].width = words[pos + 2];
         }
         break;

      case SpvOpTypeVector:
         if (wc >= 4 && words[pos + 1] < bound) {
            types[words[pos + 1]].op = op;
            types[words[pos + 1]].elem_type_id = words[pos + 2];
            types[words[pos + 1]].width = words[pos + 3];
         }
         break;

      case SpvOpTypePointer:
         if (wc >= 4 && words[pos + 1] < bound) {
            types[words[pos + 1]].op = op;
            types[words[pos + 1]].storage_class = words[pos + 2];
            types[words[pos + 1]].elem_type_id = words[pos + 3];
         }
         break;

      case SpvOpTypeImage:
         if (wc >= 2 && words[pos + 1] < bound) {
            types[words[pos + 1]].op = op;
            /* SpvOpTypeImage: [1]=result, [2]=sampled_type, [3]=dim, ..., [8]=optional access qual */
            types[words[pos + 1]].storage_class = (wc >= 9) ? words[pos + 8] : SpvAccessQualifierReadOnly;
         }
         break;

      case SpvOpTypeSampler:
         if (wc >= 2 && words[pos + 1] < bound)
            types[words[pos + 1]].op = op;
         break;

      case SpvOpTypeFunction:
         if (wc >= 3 && words[pos + 1] < bound) {
            uint32_t tid = words[pos + 1];
            types[tid].op = op;
            uint32_t pcnt = wc - 3;
            if (pcnt > PANCL_MAX_KERNEL_ARGS)
               pcnt = PANCL_MAX_KERNEL_ARGS;
            types[tid].param_count = pcnt;
            for (uint32_t i = 0; i < pcnt; ++i)
               types[tid].param_types[i] = words[pos + 3 + i];
         }
         break;

      case SpvOpFunction:
         if (wc >= 5 && words[pos + 2] < bound) {
            cur_func = words[pos + 2];
            func_type_id[cur_func] = words[pos + 4];
         }
         break;

      case SpvOpFunctionParameter:
         if (wc >= 3 && cur_func > 0 && cur_func < bound &&
             func_param_cnt[cur_func] < PANCL_MAX_KERNEL_ARGS) {
            uint32_t pidx = func_param_cnt[cur_func]++;
            func_param_ids[(size_t)cur_func * PANCL_MAX_KERNEL_ARGS + pidx] = words[pos + 2];
         }
         break;

      case SpvOpFunctionEnd:
         cur_func = 0;
         break;

      default:
         break;
      }

      pos += wc;
   }

   for (uint32_t k = 0; k < out_info->num_kernels; ++k) {
      uint32_t fid = ep_func_ids[k];
      pancl_kernel_meta *km = &out_info->kernels[k];
      if (fid >= bound)
         continue;
      km->local_size[0] = exec_local_size[fid][0];
      km->local_size[1] = exec_local_size[fid][1];
      km->local_size[2] = exec_local_size[fid][2];

      uint32_t ftid = func_type_id[fid];
      if (ftid >= bound || types[ftid].op != SpvOpTypeFunction)
         continue;

      km->num_args = types[ftid].param_count;
      for (uint32_t a = 0; a < km->num_args; ++a) {
         uint32_t ptid = types[ftid].param_types[a];
         pancl_arg_desc *ad = &km->args[a];
         uint32_t pid = (a < func_param_cnt[fid])
                           ? func_param_ids[(size_t)fid * PANCL_MAX_KERNEL_ARGS + a]
                           : 0;
         if (pid < bound && names[pid][0] != '\0')
            snprintf(ad->name, sizeof(ad->name), "%s", names[pid]);
         else
            snprintf(ad->name, sizeof(ad->name), "arg%u", a);

         ad->ubo_offset = UINT32_MAX;
         ad->binding = UINT32_MAX;
         ad->image_is_read_only = false;
         ad->off_image_format = UINT32_MAX;
         ad->off_image_order = UINT32_MAX;
         ad->dead = false;
         ad->align = 4;
         ad->size = spv_type_byte_size(types, bound, ptid, addr_bytes, &ad->align);

         if (ptid < bound) {
            if (types[ptid].op == SpvOpTypePointer) {
               if (types[ptid].storage_class == SpvStorageClassCrossWorkgroup)
                  ad->kind = PANCL_ARG_GLOBAL_PTR;
               else if (types[ptid].storage_class == SpvStorageClassUniformConstant)
                  ad->kind = PANCL_ARG_CONSTANT_PTR;
               else if (types[ptid].storage_class == SpvStorageClassWorkgroup)
                  ad->kind = PANCL_ARG_LOCAL_PTR;
               else
                  ad->kind = PANCL_ARG_GLOBAL_PTR;
            } else if (types[ptid].op == SpvOpTypeImage) {
               ad->kind = PANCL_ARG_IMAGE;
               ad->image_is_read_only = (types[ptid].storage_class == SpvAccessQualifierReadOnly);
            } else if (types[ptid].op == SpvOpTypeSampler) {
               ad->kind = PANCL_ARG_SAMPLER;
            } else {
               ad->kind = PANCL_ARG_VALUE;
            }
         }
      }
   }

   free(types);
   free(names);
   free(func_type_id);
   free(func_param_ids);
   free(func_param_cnt);
   free(exec_local_size);

   if (out_info->num_kernels == 0) {
      pancl_set_err(err_log, err_log_cap, "no OpEntryPoint Kernel found in SPIR-V");
      return false;
   }
   return true;
}

/* --- OpenCL NIR -> Panfrost Lowering (matching Mesa rusticl_nir.c) --- */

typedef struct pancl_lower_state {
   int base_global_id_loc;
   int global_size_loc;
   int base_wg_id_loc;
   int num_wgs_loc;
   int work_dim_loc;
} pancl_lower_state;

static bool
pancl_is_intrinsic_filter(const nir_instr *instr, const void *state)
{
   (void)state;
   return instr->type == nir_instr_type_intrinsic;
}

static nir_def *
pancl_lower_intrinsics_cb(nir_builder *b, nir_instr *instr, void *data)
{
   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   const pancl_lower_state *st = (const pancl_lower_state *)data;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_global_invocation_id:
      if (intr->def.bit_size == 64)
         return nir_u2u64(b, nir_load_global_invocation_id(b, 32));
      return NULL;
   case nir_intrinsic_load_base_global_invocation_id:
      if (st->base_global_id_loc >= 0) {
         nir_variable *v = nir_find_variable_with_location(
            b->shader, nir_var_uniform, st->base_global_id_loc);
         if (v)
            return nir_load_var(b, v);
      }
      return NULL;
   case nir_intrinsic_load_global_size:
      if (st->global_size_loc >= 0) {
         nir_variable *v = nir_find_variable_with_location(
            b->shader, nir_var_uniform, st->global_size_loc);
         if (v)
            return nir_load_var(b, v);
      }
      return NULL;
   case nir_intrinsic_load_base_workgroup_id:
      if (st->base_wg_id_loc >= 0) {
         nir_variable *v = nir_find_variable_with_location(
            b->shader, nir_var_uniform, st->base_wg_id_loc);
         if (v)
            return nir_load_var(b, v);
      }
      return NULL;
   case nir_intrinsic_load_num_workgroups:
      if (st->num_wgs_loc >= 0) {
         nir_variable *v = nir_find_variable_with_location(
            b->shader, nir_var_uniform, st->num_wgs_loc);
         if (v)
            return nir_load_var(b, v);
      }
      return NULL;
   case nir_intrinsic_load_work_dim:
      if (st->work_dim_loc >= 0) {
         nir_variable *v = nir_find_variable_with_location(
            b->shader, nir_var_uniform, st->work_dim_loc);
         if (v)
            return nir_u2uN(b, nir_load_var(b, v), intr->def.bit_size);
      }
      return NULL;
   default:
      return NULL;
   }
}

static nir_def *
pancl_lower_input_cb(nir_builder *b, nir_instr *instr, void *data)
{
   (void)data;
   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   if (intr->intrinsic != nir_intrinsic_load_kernel_input)
      return NULL;

   nir_def *ubo_idx = nir_imm_int(b, 0);
   nir_def *off = nir_iadd_imm(b, intr->src[0].ssa, nir_intrinsic_base(intr));
   nir_def *res = nir_load_ubo(b, intr->num_components, intr->def.bit_size,
                               ubo_idx, off);
   nir_intrinsic_instr *load = nir_def_as_intrinsic(res);
   nir_intrinsic_set_align_mul(load, nir_intrinsic_align_mul(intr));
   nir_intrinsic_set_align_offset(load, nir_intrinsic_align_offset(intr));
   nir_intrinsic_set_range_base(load, nir_intrinsic_base(intr));
   nir_intrinsic_set_range(load, nir_intrinsic_range(intr));
   return res;
}

static bool
pancl_lower_inputs_to_ubo0(nir_shader *shader)
{
   bool progress = nir_shader_lower_instructions(
      shader, pancl_is_intrinsic_filter, pancl_lower_input_cb, NULL);

   nir_foreach_variable_with_modes(var, shader, nir_var_mem_ubo) {
      var->data.binding++;
      var->data.driver_location++;
   }
   shader->info.num_ubos++;

   if (shader->num_uniforms > 0) {
      const struct glsl_type *type =
         glsl_array_type(glsl_uint8_t_type(), shader->num_uniforms, 1);
      nir_variable *ubo =
         nir_variable_create(shader, nir_var_mem_ubo, type, "kernel_input");
      ubo->data.binding = 0;
      ubo->data.explicit_binding = 1;
   }
   shader->info.first_ubo_is_default_ubo = true;
   return progress;
}

static void
pancl_opt_nir(nir_shader *nir, const nir_shader_compiler_options *opts)
{
   bool progress;
   unsigned iter = 0;
   do {
      progress = false;
      NIR_PASS(progress, nir, nir_opt_copy_prop);
      NIR_PASS(progress, nir, nir_opt_copy_prop_vars);
      NIR_PASS(progress, nir, nir_opt_dead_write_vars);
      if (opts && opts->lower_to_scalar) {
         NIR_PASS(_, nir, nir_lower_alu_to_scalar,
                  opts->lower_to_scalar_filter, NULL);
         NIR_PASS(_, nir, nir_lower_phis_to_scalar, NULL, NULL);
      }
      NIR_PASS(progress, nir, nir_opt_deref);
      NIR_PASS(progress, nir, nir_opt_dce);
      NIR_PASS(progress, nir, nir_opt_undef);
      NIR_PASS(progress, nir, nir_opt_constant_folding);
      NIR_PASS(progress, nir, nir_opt_cse);
      NIR_PASS(progress, nir, nir_lower_var_copies);
      NIR_PASS(progress, nir, nir_lower_vars_to_ssa);
      NIR_PASS(_, nir, nir_lower_alu);
      NIR_PASS(progress, nir, nir_opt_algebraic);
      NIR_PASS(progress, nir, nir_opt_dead_cf);
      NIR_PASS(progress, nir, nir_opt_remove_phis);
   } while (progress && ++iter < 16);
}

typedef struct pancl_img_query_lower_state {
   uint32_t num_args;
   int next_loc;
   int fmt_loc[PANCL_MAX_KERNEL_ARGS];
   int ord_loc[PANCL_MAX_KERNEL_ARGS];
} pancl_img_query_lower_state;

static bool
pancl_lower_img_format_order_instr(nir_builder *b, nir_instr *instr, void *data)
{
   pancl_img_query_lower_state *st = (pancl_img_query_lower_state *)data;

   /* Handle LLVM 24 SPIRV backend gap: get_image_channel_order() is emitted as an
    * external OpFunctionCall instead of OpImageQueryOrder. Lower it cleanly into
    * a per-argument UBO 0 uniform (pancl_img_ord_<arg>) before non-entrypoint cleanup. */
   if (instr->type == nir_instr_type_call) {
      nir_call_instr *call = nir_instr_as_call(instr);
      if (!call->callee || !call->callee->name ||
          strstr(call->callee->name, "get_image_channel_order") == NULL)
         return false;
      if (call->num_params < 2)
         return false;

      nir_deref_instr *ret_deref = nir_src_as_deref(call->params[0]);
      nir_deref_instr *img_deref = nir_src_as_deref(call->params[1]);
      if (!ret_deref || !img_deref || img_deref->deref_type != nir_deref_type_var || !img_deref->var)
         return false;

      int loc = img_deref->var->data.location;
      if (loc < 0 || (uint32_t)loc >= st->num_args || loc >= PANCL_MAX_KERNEL_ARGS)
         return false;

      int *slot = &st->ord_loc[loc];
      nir_variable *uvar = NULL;
      if (*slot < 0) {
         *slot = st->next_loc++;
         char vname[64];
         snprintf(vname, sizeof(vname), "pancl_img_ord_%d", loc);
         uvar = nir_variable_create(b->shader, nir_var_uniform, glsl_uint_type(), vname);
         uvar->data.location = *slot;
      } else {
         uvar = nir_find_variable_with_location(b->shader, nir_var_uniform, *slot);
      }
      if (!uvar)
         return false;

      b->cursor = nir_before_instr(&call->instr);
      nir_def *val = nir_load_var(b, uvar);
      nir_store_deref(b, ret_deref, val, 1);
      nir_instr_remove(&call->instr);
      return true;
   }

   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   if (intr->intrinsic != nir_intrinsic_image_deref_format &&
       intr->intrinsic != nir_intrinsic_image_deref_order)
      return false;

   nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
   if (!deref || deref->deref_type != nir_deref_type_var || !deref->var)
      return false;

   int loc = deref->var->data.location;
   if (loc < 0 || (uint32_t)loc >= st->num_args || loc >= PANCL_MAX_KERNEL_ARGS)
      return false;

   bool is_fmt = (intr->intrinsic == nir_intrinsic_image_deref_format);
   int *slot = is_fmt ? &st->fmt_loc[loc] : &st->ord_loc[loc];
   nir_variable *uvar = NULL;
   if (*slot < 0) {
      *slot = st->next_loc++;
      char vname[64];
      snprintf(vname, sizeof(vname), is_fmt ? "pancl_img_fmt_%d" : "pancl_img_ord_%d", loc);
      uvar = nir_variable_create(b->shader, nir_var_uniform, glsl_uint_type(), vname);
      uvar->data.location = *slot;
   } else {
      uvar = nir_find_variable_with_location(b->shader, nir_var_uniform, *slot);
   }
   if (!uvar)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *val = nir_load_var(b, uvar);
   nir_def_replace(&intr->def, val);
   return true;
}

static bool
pancl_lower_img_format_order(nir_shader *nir, pancl_img_query_lower_state *st)
{
   return nir_shader_instructions_pass(nir, pancl_lower_img_format_order_instr,
                                       nir_metadata_control_flow, st);
}

/* Convert image_deref_size and image_deref_load targeting read-only (ACCESS_NON_WRITEABLE)
 * OpenCL images into texture ops (txs / txf), because nir_lower_cl_images places read-only
 * images in PAN_TABLE_TEXTURE (sampler_views) whereas PAN_TABLE_IMAGE holds write/rw images. */
static bool
pancl_lower_ro_image_to_tex_instr(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   (void)data;
   if (intr->intrinsic != nir_intrinsic_image_deref_size &&
       intr->intrinsic != nir_intrinsic_image_deref_load)
      return false;

   nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
   if (!deref || deref->deref_type != nir_deref_type_var || !deref->var)
      return false;
   if (!(deref->var->data.access & ACCESS_NON_WRITEABLE))
      return false;

   enum glsl_sampler_dim dim = nir_intrinsic_image_dim(intr);
   bool is_array = nir_intrinsic_image_array(intr);
   b->cursor = nir_before_instr(&intr->instr);

   if (intr->intrinsic == nir_intrinsic_image_deref_size) {
      unsigned nsrcs = (dim == GLSL_SAMPLER_DIM_BUF) ? 1u : 2u;
      nir_tex_instr *tex = nir_tex_instr_create(b->shader, nsrcs);
      tex->op = nir_texop_txs;
      tex->sampler_dim = dim;
      tex->is_array = is_array;
      tex->dest_type = nir_type_int32;
      tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_texture_deref, intr->src[0].ssa);
      if (nsrcs > 1)
         tex->src[1] = nir_tex_src_for_ssa(nir_tex_src_lod, intr->src[1].ssa);
      nir_def_init(&tex->instr, &tex->def, intr->def.num_components, intr->def.bit_size);
      nir_builder_instr_insert(b, &tex->instr);
      nir_def_replace(&intr->def, &tex->def);
      return true;
   }

   /* Samplerless read_image{f,i,ui} on a read_only image -> nir_texop_txf */
   unsigned coord_comps = glsl_get_sampler_dim_coordinate_components(dim) + (is_array ? 1u : 0u);
   nir_def *coord = nir_trim_vector(b, intr->src[1].ssa, coord_comps);
   unsigned nsrcs = (dim == GLSL_SAMPLER_DIM_BUF) ? 2u : 3u;
   nir_tex_instr *tex = nir_tex_instr_create(b->shader, nsrcs);
   tex->op = nir_texop_txf;
   tex->sampler_dim = dim;
   tex->is_array = is_array;
   tex->coord_components = coord_comps;
   nir_alu_type dt = nir_intrinsic_dest_type(intr);
   tex->dest_type = (dt != nir_type_invalid) ? dt : nir_type_float32;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_texture_deref, intr->src[0].ssa);
   tex->src[1] = nir_tex_src_for_ssa(nir_tex_src_coord, coord);
   if (nsrcs > 2)
      tex->src[2] = nir_tex_src_for_ssa(nir_tex_src_lod, intr->src[3].ssa);
   nir_def_init(&tex->instr, &tex->def, intr->def.num_components, intr->def.bit_size);
   nir_builder_instr_insert(b, &tex->instr);
   nir_def_replace(&intr->def, &tex->def);
   return true;
}

static bool
pancl_lower_ro_image_to_tex(nir_shader *nir)
{
   return nir_shader_intrinsics_pass(nir, pancl_lower_ro_image_to_tex_instr,
                                     nir_metadata_control_flow, NULL);
}

static const char *
pancl_find_unresolved_call(nir_shader *nir)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   if (!impl)
      return NULL;
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_call) {
            nir_call_instr *call = nir_instr_as_call(instr);
            return (call->callee && call->callee->name) ? call->callee->name : "<unnamed>";
         }
      }
   }
   return NULL;
}

static void
pancl_spirv_debug_cb(void *private_data, enum nir_spirv_debug_level level,
                     size_t spirv_offset, const char *message)
{
   (void)spirv_offset;
   char *err_log = (char *)private_data;
   if (level == NIR_SPIRV_DEBUG_LEVEL_ERROR && err_log && err_log[0] == '\0')
      snprintf(err_log, 256, "spirv_to_nir error: %s", message ? message : "");
}

struct nir_shader *
pancl_spirv_compile_to_nir(const uint32_t *words, size_t word_count,
                           pancl_kernel_meta *meta,
                           const struct nir_shader_compiler_options *nir_options,
                           unsigned address_bits,
                           char *err_log, size_t err_log_cap)
{
   if (!words || word_count < 5 || !meta || !nir_options) {
      pancl_set_err(err_log, err_log_cap, "invalid arguments to pancl_spirv_compile_to_nir");
      return NULL;
   }

   const bool is64 = (address_bits == 64);
   const nir_address_format spv_global_fmt =
      is64 ? nir_address_format_64bit_global : nir_address_format_32bit_global;
   const nir_address_format shared_fmt =
      is64 ? nir_address_format_32bit_offset_as_64bit : nir_address_format_32bit_offset;
   const nir_address_format final_global_fmt =
      (is64 && nir_options->has_global_offset)
         ? nir_address_format_64bit_global_32bit_offset
         : spv_global_fmt;

   struct spirv_capabilities caps = {0};
   spirv_capabilities_set(&caps, SpvCapabilityAddresses, true);
   spirv_capabilities_set(&caps, SpvCapabilityKernel, true);
   spirv_capabilities_set(&caps, SpvCapabilityInt8, true);
   spirv_capabilities_set(&caps, SpvCapabilityInt16, true);
   spirv_capabilities_set(&caps, SpvCapabilityInt64, true);
   spirv_capabilities_set(&caps, SpvCapabilityInt64Atomics, true);
   spirv_capabilities_set(&caps, SpvCapabilityFloat16, true);
   spirv_capabilities_set(&caps, SpvCapabilityGenericPointer, true);
   spirv_capabilities_set(&caps, SpvCapabilityGroupNonUniform, true);
   spirv_capabilities_set(&caps, SpvCapabilityGroupNonUniformBallot, true);
   spirv_capabilities_set(&caps, SpvCapabilityGroupNonUniformArithmetic, true);
   spirv_capabilities_set(&caps, SpvCapabilityGroupNonUniformShuffle, true);
   spirv_capabilities_set(&caps, SpvCapabilityGroupNonUniformVote, true);
   spirv_capabilities_set(&caps, SpvCapabilityVariablePointers, true);
   spirv_capabilities_set(&caps, SpvCapabilityImageBasic, true);
   spirv_capabilities_set(&caps, SpvCapabilityLiteralSampler, true);
   spirv_capabilities_set(&caps, SpvCapabilitySampled1D, true);
   spirv_capabilities_set(&caps, SpvCapabilityImage1D, true);
   spirv_capabilities_set(&caps, SpvCapabilitySampledBuffer, true);
   spirv_capabilities_set(&caps, SpvCapabilityImageBuffer, true);
   spirv_capabilities_set(&caps, SpvCapabilityImageQuery, true);
   spirv_capabilities_set(&caps, SpvCapabilityImageReadWrite, true);

   char spv_err[256] = {0};
   struct spirv_to_nir_options spv_opts = {0};
   spv_opts.environment = NIR_SPIRV_OPENCL;
   spv_opts.capabilities = &caps;
   spv_opts.global_addr_format = spv_global_fmt;
   spv_opts.constant_addr_format = spv_global_fmt;
   spv_opts.shared_addr_format = shared_fmt;
   spv_opts.temp_addr_format = shared_fmt;
   spv_opts.debug.func = pancl_spirv_debug_cb;
   spv_opts.debug.private_data = spv_err;

   nir_shader *nir = spirv_to_nir(
      words, word_count, NULL,
      MESA_SHADER_KERNEL, meta->name,
      &spv_opts, nir_options);
   if (!nir) {
      pancl_set_err(err_log, err_log_cap,
                    spv_err[0] ? spv_err : "spirv_to_nir returned NULL");
      return NULL;
   }

   /* Inline the SPIR-V kernel entrypoint wrapper (__wrapped_<name>) into
    * the sole entrypoint so all nir_intrinsic_load_param instructions become
    * direct loads from the kernel input nir_var_uniform variables. */
   NIR_PASS(_, nir, nir_lower_variable_initializers, nir_var_function_temp);
   NIR_PASS(_, nir, nir_lower_returns);
   NIR_PASS(_, nir, nir_inline_functions);

   /* Lower get_image_channel_data_type() & get_image_channel_order() (including
    * LLVM 24's external call form) BEFORE nir_remove_non_entrypoints deletes callees! */
   int next_loc = (int)meta->num_args;
   pancl_img_query_lower_state img_qst;
   img_qst.num_args = meta->num_args;
   img_qst.next_loc = next_loc;
   for (uint32_t i = 0; i < PANCL_MAX_KERNEL_ARGS; ++i) {
      img_qst.fmt_loc[i] = -1;
      img_qst.ord_loc[i] = -1;
   }
   NIR_PASS(_, nir, pancl_lower_img_format_order, &img_qst);
   next_loc = img_qst.next_loc;

   /* Reject any remaining unresolved external calls cleanly instead of letting
    * nir_remove_non_entrypoints leave a dangling callee pointer. */
   const char *bad_call = pancl_find_unresolved_call(nir);
   if (bad_call) {
      char msg[256];
      snprintf(msg, sizeof(msg), "unresolved OpenCL builtin call: %s", bad_call);
      pancl_set_err(err_log, err_log_cap, msg);
      ralloc_free(nir);
      return NULL;
   }

   nir_remove_non_entrypoints(nir);
   NIR_PASS(_, nir, nir_lower_variable_initializers, nir_var_all);
   pancl_opt_nir(nir, nir_options);

   /* Re-run after pancl_opt_nir (copy-prop / deref opt exposes direct deref_var
    * on image_deref_format / image_deref_order). */
   img_qst.next_loc = next_loc;
   NIR_PASS(_, nir, pancl_lower_img_format_order, &img_qst);
   next_loc = img_qst.next_loc;

   /* --- OpenCL 3.0 Image & Sampler Lowering (direct to Valhall v9 TEX / IMAGE tables) --- */
   NIR_PASS(_, nir, nir_dedup_inline_samplers);
   NIR_PASS(_, nir, pancl_lower_ro_image_to_tex);

   /* Give inline literal samplers strictly monotonic locations after kernel params
    * so nir_lower_cl_images assigns their sampler slots cleanly after API samplers. */
   int inline_loc = next_loc + 256;
   nir_foreach_uniform_variable(var, nir) {
      if (glsl_type_is_sampler(var->type) && var->data.sampler.is_inline_sampler)
         var->data.location = inline_loc++;
   }

   /* Lower both image derefs and sampler/texture derefs (Panfrost has nir_images_as_deref=false). */
   NIR_PASS(_, nir, nir_lower_cl_images, true, true);

   /* Capture assigned image/texture/sampler binding indices and inline literal samplers. */
   meta->num_rd_images = nir->info.num_textures;
   meta->num_wr_images = nir->info.num_images;
   meta->num_samplers = BITSET_LAST_BIT(nir->info.samplers_used);
   meta->num_inline_samplers = 0;
   for (uint32_t i = 0; i < meta->num_args; ++i) {
      meta->args[i].binding = UINT32_MAX;
      meta->args[i].off_image_format = UINT32_MAX;
      meta->args[i].off_image_order = UINT32_MAX;
   }

   nir_foreach_variable_with_modes_safe(var, nir, nir_var_image | nir_var_uniform) {
      if (glsl_type_is_image(var->type) || glsl_type_is_texture(var->type)) {
         int loc = var->data.location;
         if (loc >= 0 && (uint32_t)loc < meta->num_args) {
            meta->args[loc].binding = var->data.driver_location;
            meta->args[loc].image_is_read_only = (var->data.access & ACCESS_NON_WRITEABLE) != 0;
         }
         /* Derefs are already lowered to integer constants; remove before explicit UBO layout. */
         exec_node_remove(&var->node);
      } else if (var->type == glsl_bare_sampler_type()) {
         if (var->data.sampler.is_inline_sampler) {
            if (meta->num_inline_samplers < PANCL_MAX_INLINE_SAMPLERS) {
               pancl_inline_sampler_desc *is = &meta->inline_samplers[meta->num_inline_samplers++];
               is->binding = var->data.driver_location;
               is->addressing_mode = var->data.sampler.addressing_mode;
               is->normalized_coordinates = var->data.sampler.normalized_coordinates;
               is->filter_mode = var->data.sampler.filter_mode;
            }
         } else {
            int loc = var->data.location;
            if (loc >= 0 && (uint32_t)loc < meta->num_args)
               meta->args[loc].binding = var->data.driver_location;
         }
         exec_node_remove(&var->node);
      }
   }

   NIR_PASS(_, nir, nir_lower_system_values);

   nir_lower_compute_system_values_options cs_opts = {0};
   cs_opts.has_global_size = true;
   cs_opts.has_base_global_invocation_id = true;
   cs_opts.has_base_workgroup_id = true;
   NIR_PASS(_, nir, nir_lower_compute_system_values, &cs_opts);
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   pancl_lower_state st = {
      .base_global_id_loc = -1,
      .global_size_loc = -1,
      .base_wg_id_loc = -1,
      .num_wgs_loc = -1,
      .work_dim_loc = -1,
   };

   enum glsl_base_type ptr_base = is64 ? GLSL_TYPE_UINT64 : GLSL_TYPE_UINT;

   if (BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_BASE_GLOBAL_INVOCATION_ID)) {
      st.base_global_id_loc = next_loc++;
      nir_variable *v = nir_variable_create(
         nir, nir_var_uniform, glsl_vector_type(ptr_base, 3), "base_global_invocation_id");
      v->data.location = st.base_global_id_loc;
   }
   if (BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_GLOBAL_GROUP_SIZE)) {
      st.global_size_loc = next_loc++;
      nir_variable *v = nir_variable_create(
         nir, nir_var_uniform, glsl_vector_type(ptr_base, 3), "global_size");
      v->data.location = st.global_size_loc;
   }
   if (BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_BASE_WORKGROUP_ID)) {
      st.base_wg_id_loc = next_loc++;
      nir_variable *v = nir_variable_create(
         nir, nir_var_uniform, glsl_vector_type(ptr_base, 3), "base_workgroup_id");
      v->data.location = st.base_wg_id_loc;
   }
   if (BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_NUM_WORKGROUPS)) {
      st.num_wgs_loc = next_loc++;
      nir_variable *v = nir_variable_create(
         nir, nir_var_uniform, glsl_vector_type(GLSL_TYPE_UINT, 3), "num_workgroups");
      v->data.location = st.num_wgs_loc;
   }
   if (BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_WORK_DIM)) {
      st.work_dim_loc = next_loc++;
      nir_variable *v = nir_variable_create(
         nir, nir_var_uniform, glsl_uint8_t_type(), "work_dim");
      v->data.location = st.work_dim_loc;
   }

   NIR_PASS(_, nir, nir_lower_vars_to_explicit_types,
            nir_var_mem_shared | nir_var_function_temp | nir_var_shader_temp |
            nir_var_uniform | nir_var_mem_global | nir_var_mem_generic,
            glsl_get_cl_type_size_align);

   pancl_opt_nir(nir, nir_options);
   NIR_PASS(_, nir, nir_lower_memcpy);

   /* Capture assigned UBO 0 offsets for API kernel arguments and internal sysvals. */
   for (uint32_t i = 0; i < meta->num_args; ++i) {
      meta->args[i].ubo_offset = UINT32_MAX;
      if ((meta->args[i].kind == PANCL_ARG_IMAGE || meta->args[i].kind == PANCL_ARG_SAMPLER) &&
          meta->args[i].binding != UINT32_MAX) {
         meta->args[i].dead = false;
      } else {
         meta->args[i].dead = true;
      }
   }
   meta->off_base_global_id = UINT32_MAX;
   meta->off_global_size = UINT32_MAX;
   meta->off_base_wg_id = UINT32_MAX;
   meta->off_num_wgs = UINT32_MAX;
   meta->off_work_dim = UINT32_MAX;

   nir_foreach_variable_with_modes(var, nir, nir_var_uniform) {
      int loc = var->data.location;
      if (loc >= 0 && (uint32_t)loc < meta->num_args) {
         meta->args[loc].ubo_offset = var->data.driver_location;
         meta->args[loc].dead = false;
      } else if (loc == st.base_global_id_loc) {
         meta->off_base_global_id = var->data.driver_location;
      } else if (loc == st.global_size_loc) {
         meta->off_global_size = var->data.driver_location;
      } else if (loc == st.base_wg_id_loc) {
         meta->off_base_wg_id = var->data.driver_location;
      } else if (loc == st.num_wgs_loc) {
         meta->off_num_wgs = var->data.driver_location;
      } else if (loc == st.work_dim_loc) {
         meta->off_work_dim = var->data.driver_location;
      } else {
         for (uint32_t a = 0; a < meta->num_args; ++a) {
            if (img_qst.fmt_loc[a] == loc)
               meta->args[a].off_image_format = var->data.driver_location;
            else if (img_qst.ord_loc[a] == loc)
               meta->args[a].off_image_order = var->data.driver_location;
         }
      }
   }

   if (final_global_fmt != spv_global_fmt) {
      NIR_PASS(_, nir, nir_convert_address_format,
               nir_var_mem_global | nir_var_mem_constant,
               spv_global_fmt, final_global_fmt);
   }

   NIR_PASS(_, nir, nir_lower_explicit_io,
            nir_var_mem_global | nir_var_mem_constant, final_global_fmt);

   NIR_PASS(_, nir, nir_shader_lower_instructions,
            pancl_is_intrinsic_filter, pancl_lower_intrinsics_cb, &st);

   NIR_PASS(_, nir, nir_lower_explicit_io,
            nir_var_mem_shared | nir_var_function_temp | nir_var_uniform,
            shared_fmt);

   if (nir_options->lower_int64_options && !nir_options->late_lower_int64)
      NIR_PASS(_, nir, nir_lower_int64);

   meta->input_ubo_size = nir->num_uniforms;
   meta->static_shared_size = nir->info.shared_size;

   if (nir_options->lower_uniforms_to_ubo)
      pancl_lower_inputs_to_ubo0(nir);

   /* Always lower OpenCL convert_alu_types (sat/rte/rtz) into standard NIR ALU
    * ops for Panfrost Valhall v9 (nir_options->lower_convert_alu_types is NULL). */
   NIR_PASS(_, nir, nir_lower_convert_alu_types, nir_options->lower_convert_alu_types);

   NIR_PASS(_, nir, nir_opt_intrinsics);
   pancl_opt_nir(nir, nir_options);

   /* Preserve exact OpenCL resource counts & masks (nir_shader_gather_info after
    * deleting deref-lowered image/sampler variables zeroes num_images / num_textures). */
   nir->info.num_textures = meta->num_rd_images;
   nir->info.num_images = meta->num_wr_images;
   BITSET_ZERO(nir->info.textures_used);
   BITSET_SET_COUNT(nir->info.textures_used, 0, meta->num_rd_images);
   BITSET_ZERO(nir->info.images_used);
   BITSET_SET_COUNT(nir->info.images_used, 0, meta->num_wr_images);
   BITSET_ZERO(nir->info.samplers_used);
   BITSET_SET_COUNT(nir->info.samplers_used, 0, meta->num_samplers);

   nir_sweep(nir);

   return nir;
}

bool
pancl_compile_nir_to_valhall(struct nir_shader *nir,
                             uint64_t gpu_id,
                             uint8_t *out_code, size_t out_code_cap,
                             pancl_valhall_compile_stats *out_stats,
                             char *err_log, size_t err_log_cap)
{
   if (!nir || !out_stats) {
      pancl_set_err(err_log, err_log_cap, "invalid arguments to pancl_compile_nir_to_valhall");
      return false;
   }

   nir_shader *s = nir_shader_clone(NULL, nir);
   if (!s) {
      pancl_set_err(err_log, err_log_cap, "nir_shader_clone failed");
      return false;
   }

   const uint32_t pre_num_images = s->info.num_images;
#ifdef _WIN32
   char dbg_buf[8];
   const bool dbg_nir = (GetEnvironmentVariableA("PANCL_DEBUG_NIR", dbg_buf, sizeof(dbg_buf)) > 0);
#else
   const bool dbg_nir = (getenv("PANCL_DEBUG_NIR") != NULL);
#endif
   if (dbg_nir) { fprintf(stderr, "=== PANCL_DEBUG_NIR: before pan_preprocess_nir ===\n"); nir_print_shader(s, stderr); }
   pan_preprocess_nir(s, gpu_id);
   if (dbg_nir) { fprintf(stderr, "=== PANCL_DEBUG_NIR: after pan_preprocess_nir ===\n"); nir_print_shader(s, stderr); }
   NIR_PASS(_, s, panfrost_nir_lower_res_indices, gpu_id);
   if (dbg_nir) { fprintf(stderr, "=== PANCL_DEBUG_NIR: after lower_res_indices ===\n"); nir_print_shader(s, stderr); }

   struct pan_compile_inputs inputs = {0};
   inputs.gpu_id = gpu_id;
   inputs.gpu_variant = 0;

   struct pan_shader_info info = {0};
   pan_postprocess_nir(s, &inputs, &info);
   if (dbg_nir) { fprintf(stderr, "=== PANCL_DEBUG_NIR: after pan_postprocess_nir ===\n"); nir_print_shader(s, stderr); }

   unsigned arch = pan_arch(gpu_id);
   if (arch >= 9 && mesa_shader_stage_is_compute(s->info.stage)) {
      info.cs.allow_merging_workgroups = valhall_can_merge_workgroups(s);
   }

   struct panfrost_sysvals sysvals = {0};
   NIR_PASS(_, s, panfrost_nir_lower_sysvals, arch, &sysvals);
   if (dbg_nir) { fprintf(stderr, "=== PANCL_DEBUG_NIR: after lower_sysvals ===\n"); nir_print_shader(s, stderr); }

   inputs.fau.pushable_ubos = 0;
   if (sysvals.sysval_count != 0)
      inputs.fau.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   inputs.fau.promote_immediates = true;
   if (arch >= 9)
      inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   pan_shader_compile(s, &inputs, &binary, &info);

   const bool ok = binary.size > 0;
   if (ok) {
      memset(out_stats, 0, sizeof(*out_stats));
      out_stats->code_bytes = (uint32_t)binary.size;
      out_stats->work_reg_count = info.work_reg_count;
      out_stats->tls_size = info.tls_size;
      out_stats->wls_size = info.wls_size;
      out_stats->ubo_count = info.ubo_count;
      out_stats->fau_count = info.fau.count;
      out_stats->texture_count = info.texture_count;
      out_stats->image_count = (uint32_t)util_bitcount64(info.images_used);
      out_stats->sampler_count = info.sampler_count;
      out_stats->allow_merging_workgroups = info.cs.allow_merging_workgroups;
      if (out_code && out_code_cap > 0) {
         size_t copy_n = binary.size < out_code_cap ? binary.size : out_code_cap;
         memcpy(out_code, binary.data, copy_n);
      }
   } else {
      pancl_set_err(err_log, err_log_cap, "pan_shader_compile produced 0 bytes");
   }

   util_dynarray_fini(&binary);
   ralloc_free(s);
   return ok;
}
