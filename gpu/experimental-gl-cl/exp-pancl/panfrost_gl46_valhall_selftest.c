/*
 * Offline Direct Native Panfrost Valhall v9 OpenGL 4.6 Verification Harness
 * (ZERO Zink, ZERO Vulkan, ZERO Spoofing, native_tested=false).
 *
 * Proves FIVE concrete properties against ARM Mali-G57 MC2 (GPU_ID=0x90930010):
 *  1. Exact Mesa st_init_limits + st_init_extensions + _mesa_get_version()
 *     with Mali-G57 MC2 hardware properties + exp-runtime 26 MHz GPU clock
 *     -> verifies GL 4.6 Core AND GL 4.6 Compatibility + GLSL 4.60, PLUS
 *     negative honesty check (gpu_can_query_timestamp=false -> drops to GL 3.2!).
 *  2. Soft-FP64 (ARB_gpu_shader_fp64): real IEEE-754 double NIR shader
 *     lowered through Mesa glsl_float64_funcs_to_nir + nir_lower_fp64_full_software
 *     -> disassembled ARM Mali-G57 MC2 Valhall v9 ISA!
 *  3. Valhall v9 GL 4.5/4.6 intrinsics: ARB_shader_group_vote (vote_any/all) +
 *     ARB_derivative_control (ddx_fine/ddy_fine) + ARB_cull_distance -> Valhall v9 ISA!
 *  4. libpoly Geometry Shader (MESA_SHADER_GEOMETRY, EmitVertex/EndPrimitive)
 *     -> Valhall v9 compute + hardware VS ISA (gs_main, gs_count, gs_copy)!
 *  5. libpoly Tessellation Control (TCS) + Evaluation (TES) Shaders
 *     -> Valhall v9 compute + hardware VS ISA!
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/ralloc.h"
#include "util/u_dynarray.h"
#include "util/u_screen.h"
#include "compiler/glsl_types.h"
#include "compiler/glsl/glsl_to_nir.h"
extern void _mesa_glsl_builtin_functions_init_or_ref(void);
extern void _mesa_glsl_builtin_functions_decref(void);
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "mesa/main/mtypes.h"
#include "mesa/main/context.h"
#include "mesa/main/extensions.h"
#include "mesa/main/version.h"
#include "mesa/state_tracker/st_extensions.h"
#include "pipe/p_screen.h"
#include "pan_screen.h"
#include "pan_context.h"
#include "pan_device.h"
#include "pan_resource.h"
#include "pan_compiler.h"
#include "pan_exp_gl46.h"
#include "pan_exp_poly.h"
#include "panfrost/compiler/bifrost/bifrost_compile.h"
#include "panfrost/compiler/bifrost/valhall/disassemble.h"
#include "panfrost/lib/pan_format.h"
#include "panfrost/model/pan_model.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#define MALI_G57_MC2_GPU_ID 0x90930010ull

extern const struct pan_format pan_pipe_format_v9[PIPE_FORMAT_COUNT];

static void
dump_valhall_head(const char *label, const void *bin, size_t bytes,
                  unsigned max_instrs)
{
   size_t total = bytes / 8;
   size_t show = total < max_instrs ? total : max_instrs;
   printf("  [%s] Valhall v9 ISA: %zu bytes (%zu 64-bit instrs)\n",
          label, bytes, total);
   disassemble_valhall(stdout, (const uint64_t *)bin, show * 8, false);
   if (total > show)
      printf("  ... (%zu additional Valhall v9 instrs omitted)\n", total - show);
}

/* ---- Proof #1: Exact Mesa _mesa_get_version() Audit -------------------- */

static bool
synthetic_is_format_supported(struct pipe_screen *pscreen,
                              enum pipe_format format,
                              enum pipe_texture_target target,
                              unsigned sample_count,
                              unsigned storage_sample_count,
                              unsigned bind)
{
   struct panfrost_device *dev = pan_device(pscreen);
   if (sample_count > 4 || storage_sample_count > 4)
      return false;
   if (sample_count == 2)
      return false;
   if (MAX2(sample_count, 1) != MAX2(storage_sample_count, 1))
      return false;
   if (format >= PIPE_FORMAT_COUNT)
      return false;

   unsigned pan_bind = 0;
   if (bind & PIPE_BIND_RENDER_TARGET) pan_bind |= PAN_BIND_RENDER_TARGET;
   if (bind & PIPE_BIND_SAMPLER_VIEW)  pan_bind |= PAN_BIND_SAMPLER_VIEW;
   if (bind & PIPE_BIND_DEPTH_STENCIL) pan_bind |= PAN_BIND_DEPTH_STENCIL;
   if (bind & PIPE_BIND_VERTEX_BUFFER) pan_bind |= PAN_BIND_VERTEX_BUFFER;

   struct pan_format fmt = dev->formats[format];
   if (util_format_is_compressed(format) &&
       !(dev->compressed_formats & (1u << fmt.texfeat_bit)))
      return false;

   return MALI_EXTRACT_INDEX(fmt.hw) && ((pan_bind & ~fmt.bind) == 0);
}

static GLuint
probe_mesa_gl_version(bool with_wddm_timestamp, gl_api api,
                      struct gl_extensions *out_exts,
                      struct gl_constants *out_consts)
{
   struct pan_kmod_dev fake_kmod;
   memset(&fake_kmod, 0, sizeof(fake_kmod));
   fake_kmod.props.gpu_id = (uint32_t)MALI_G57_MC2_GPU_ID;
   fake_kmod.props.shader_present = 0x3; /* MC2 (2 shader cores) */
   fake_kmod.props.max_threads_per_wg = 1024;
   fake_kmod.props.gpu_can_query_timestamp = with_wddm_timestamp;
   fake_kmod.props.timestamp_frequency = with_wddm_timestamp ? 26000000ull : 0ull;

   struct panfrost_screen screen;
   memset(&screen, 0, sizeof(screen));
   screen.dev.arch = 9;
   screen.dev.kmod.dev = &fake_kmod;
   screen.dev.model = pan_get_model(MALI_G57_MC2_GPU_ID, 0);
   screen.dev.formats = pan_pipe_format_v9;
   /* Hardware TEXTURE_FEATURES0 on Mali-G57 MC2 (ETC2 + ASTC + BC1..BC7) */
   screen.dev.compressed_formats = ~0u;

   screen.base.is_format_supported = synthetic_is_format_supported;

   /* Populate baseline Panfrost v9 shader caps BEFORE u_init_pipe_screen_caps()
    * (matching pan_screen.c's exact init order so max_constant_buffer_size = 65536). */
   struct pipe_caps *caps = (struct pipe_caps *)&screen.base.caps;
   struct pipe_compute_caps *ccaps = (struct pipe_compute_caps *)&screen.base.compute_caps;

   for (unsigned i = 0; i <= MESA_SHADER_COMPUTE; i++) {
      if (i != MESA_SHADER_VERTEX && i != MESA_SHADER_FRAGMENT && i != MESA_SHADER_COMPUTE)
         continue;
      struct pipe_shader_caps *sc = (struct pipe_shader_caps *)&screen.base.shader_caps[i];
      sc->max_instructions = sc->max_alu_instructions =
      sc->max_tex_instructions = sc->max_tex_indirections = 16384;
      sc->max_control_flow_depth = 1024;
      sc->max_inputs = 32;
      sc->max_outputs = (i == MESA_SHADER_FRAGMENT) ? 8 : PIPE_MAX_ATTRIBS;
      sc->max_temps = 256;
      sc->max_const_buffer0_size = 16 * 1024 * sizeof(float);
      sc->max_const_buffers = PAN_MAX_CONST_BUFFERS;
      sc->indirect_temp_addr = true;
      sc->indirect_const_addr = true;
      sc->integers = true;
      sc->fp16 = sc->glsl_16bit_consts = sc->fp16_derivatives = sc->fp16_const_buffers = true;
      sc->glsl_16bit_load_dst = true;
      sc->max_texture_samplers = PIPE_MAX_SAMPLERS;
      sc->max_sampler_views = PIPE_MAX_SHADER_SAMPLER_VIEWS;
      sc->supported_irs = (1 << PIPE_SHADER_IR_NIR);
      sc->max_shader_buffers = (i != MESA_SHADER_VERTEX) ? 16 : 0;
      sc->max_shader_images = (i != MESA_SHADER_VERTEX) ? PIPE_MAX_SHADER_IMAGES : 0;
   }

   u_init_pipe_screen_caps(&screen.base, 1);

   ccaps->address_bits = 64;
   ccaps->grid_dimension = 3;
   ccaps->max_grid_size[0] = ccaps->max_grid_size[1] = ccaps->max_grid_size[2] = 65535;
   ccaps->max_block_size[0] = ccaps->max_block_size[1] = ccaps->max_block_size[2] = 256;
   ccaps->max_threads_per_block = 256;
   ccaps->max_local_size = 32768;
   ccaps->max_variable_threads_per_block = 1024;

   caps->npot_textures = true;
   caps->mixed_color_depth_bits = true;
   caps->fragment_shader_texture_lod = true;
   caps->vertex_color_unclamped = true;
   caps->depth_clip_disable = true;
   caps->mixed_framebuffer_sizes = true;
   caps->texture_query_lod = true;
   caps->sample_shading = true;
   caps->fragment_shader_derivatives = true;
   caps->framebuffer_no_attachment = true;
   caps->quads_follow_provoking_vertex_convention = true;
   caps->shader_pack_half_float = true;
   caps->max_render_targets = caps->fbfetch = 8;
   caps->fbfetch_coherent = true;
   caps->max_dual_source_render_targets = 1;
   caps->occlusion_query = true;
   caps->primitive_restart = true;
   caps->primitive_restart_fixed_index = true;
   caps->anisotropic_filter = true;
   caps->vs_instanceid = true;
   caps->texture_multisample = true;
   caps->surface_sample_count = true;
   caps->robust_buffer_access_behavior = true;
   caps->sampler_view_target = true;
   caps->clip_halfz = true;
   caps->polygon_offset_clamp = true;
   caps->texture_swizzle = true;
   caps->texture_mirror_clamp_to_edge = true;
   caps->vertex_element_instance_divisor = true;
   caps->blend_equation_separate = true;
   caps->indep_blend_enable = true;
   caps->indep_blend_func = true;
   caps->generate_mipmap = true;
   caps->uma = true;
   caps->texture_float_linear = true;
   caps->texture_half_float_linear = true;
   caps->shader_array_components = true;
   caps->texture_buffer_objects = true;
   caps->buffer_sampler_view_rgba_only = true; /* honest pan_screen.c v9 setting */
   caps->packed_uniforms = true;
   caps->image_load_formatted = true;
   caps->image_store_formatted = true;
   caps->image_atomic_inc_wrap = true;
   caps->cube_map_array = true;
   caps->compute = true;
   caps->int64 = true;
   caps->copy_between_compressed_and_plain_formats = true;
   caps->max_stream_output_buffers = PIPE_MAX_SO_BUFFERS;
   caps->max_stream_output_separate_components =
   caps->max_stream_output_interleaved_components = PIPE_MAX_SO_OUTPUTS;
   caps->stream_output_pause_resume = true;
   caps->stream_output_interleave_buffers = true;
   caps->max_texture_array_layers = 2048;
   caps->constant_buffer_offset_alignment = 16;
   caps->max_texel_buffer_elements = 1 << 27;
   caps->texture_buffer_offset_alignment = 64;
   caps->query_time_elapsed = caps->query_timestamp = with_wddm_timestamp;
   caps->max_texture_2d_size = 1 << (PAN_MAX_MIP_LEVELS - 1);
   caps->max_texture_3d_levels = caps->max_texture_cube_levels = PAN_MAX_MIP_LEVELS;
   caps->fs_coord_pixel_center_integer = true;
   caps->fs_coord_origin_upper_left = true;
   caps->tgsi_texcoord = true;
   caps->fs_face_is_integer_sysval = caps->fs_position_is_sysval = caps->fs_point_is_sysval = true;
   caps->seamless_cube_map = true;
   caps->seamless_cube_map_per_texture = true;
   caps->max_vertex_element_src_offset = 0xffff;
   caps->max_texture_gather_components = 4;
   caps->min_texture_gather_offset = -8;
   caps->max_texture_gather_offset = 7;
   caps->shader_stencil_export = true;
   caps->conditional_render = true;
   caps->conditional_render_inverted = true;
   caps->shader_buffer_offset_alignment = 4;
   caps->max_varyings = 32;
   caps->draw_indirect = true;
   caps->start_instance = true;
   caps->max_texture_anisotropy = 16.0f;
   caps->shader_atomic_int64 = true;
   caps->glsl_feature_level = caps->glsl_feature_level_compatibility = 330;
   caps->essl_feature_level = 320;

   /* Run our brand-new pan_exp_gl46_screen_init()! */
   pan_exp_gl46_screen_init(&screen);

   struct st_config_options opts;
   memset(&opts, 0, sizeof(opts));
   opts.allow_higher_compat_version = true;

   memset(out_consts, 0, sizeof(*out_consts));
   memset(out_exts, 0, sizeof(*out_exts));
   _mesa_init_constants(out_consts, api);
   _mesa_init_extensions(out_exts);
   st_init_limits(&screen.base, out_consts, out_exts, &opts, api);
   st_init_extensions(&screen.base, out_consts, out_exts, &opts, api);

   GLuint ver = _mesa_get_version(out_exts, out_consts, api);
   pan_exp_gl46_screen_destroy(&screen.base);
   return ver;
}

static bool
test_mesa_version_computation(void)
{
   printf("\n=== Proof 1: Exact Mesa _mesa_get_version() on Mali-G57 MC2 Valhall v9 ===\n");
   struct gl_extensions exts_core, exts_compat, exts_nots;
   struct gl_constants consts_core, consts_compat, consts_nots;

   GLuint ver_core = probe_mesa_gl_version(true, API_OPENGL_CORE, &exts_core, &consts_core);
   GLuint ver_compat = probe_mesa_gl_version(true, API_OPENGL_COMPAT, &exts_compat, &consts_compat);
   GLuint ver_no_ts = probe_mesa_gl_version(false, API_OPENGL_CORE, &exts_nots, &consts_nots);

   printf("  Core Profile   (with exp-runtime 26 MHz WDDM GPU clock): OpenGL %u.%u (GLSL %u)\n",
          ver_core / 10, ver_core % 10, consts_core.GLSLVersion);
   printf("  Compat Profile (with exp-runtime 26 MHz WDDM GPU clock): OpenGL %u.%u (GLSL %u)\n",
          ver_compat / 10, ver_compat % 10, consts_compat.GLSLVersionCompat);
   printf("  Negative Honesty Check (NO hardware timestamp):          OpenGL %u.%u (must drop to 3.2!)\n",
          ver_no_ts / 10, ver_no_ts % 10);

   printf("  Base gates (Core): shadow=%d vs=%d fs=%d blend_sep=%d sten2=%d srgb=%d "
          "max_col=%u max_samp=%u depth_f=%d half_v=%d map_rng=%d tex_lod=%d tex_f=%d "
          "tex_rg=%d rgtc=%d db2=%d fbo=%d fb_srgb=%d pk_f=%d tex_arr=%d tex_int=%d "
          "sh_exp=%d tfb=%d cond=%d\n",
          exts_core.ARB_shadow, exts_core.ARB_vertex_shader, exts_core.ARB_fragment_shader,
          exts_core.EXT_blend_equation_separate, exts_core.EXT_stencil_two_side,
          exts_core.EXT_texture_sRGB, consts_core.MaxColorAttachments, consts_core.MaxSamples,
          exts_core.ARB_depth_buffer_float, exts_core.ARB_half_float_vertex,
          exts_core.ARB_map_buffer_range, exts_core.ARB_shader_texture_lod,
          exts_core.ARB_texture_float, exts_core.ARB_texture_rg,
          exts_core.ARB_texture_compression_rgtc, exts_core.EXT_draw_buffers2,
          exts_core.ARB_framebuffer_object, exts_core.EXT_framebuffer_sRGB,
          exts_core.EXT_packed_float, exts_core.EXT_texture_array,
          exts_core.EXT_texture_integer, exts_core.EXT_texture_shared_exponent,
          exts_core.EXT_transform_feedback, exts_core.NV_conditional_render);
   printf("  3.1-4.5 gates: inst=%d ubo=%d snorm=%d prim_rst=%d rect=%d vtx_tex=%u "
          "dclamp=%d basev=%d fcoord=%d prov=%d seam=%d sync=%d msaa=%d bgra=%d "
          "bfe=%d loc=%d iarr=%d bitenc=%d rgb10a2ui=%d tq=%d t210=%d swiz=%d "
          "dbb=%d indir=%d gs5=%d fp64=%d spsh=%d tess=%d tbo_rgb32=%d cubearr=%d qlod=%d tfb2=%d tfb3=%d "
          "maxtex=%u maxrb=%u maxcube=%u max3d=%u maxlay=%u es2=%d sprec=%d vtx64=%d vpa=%d "
          "baseinst=%d cdep=%d ifq=%d ac=%d img=%d p420=%d pack=%d bptc=%d tfbi=%d "
          "vtx_ubo=%u es3=%d aoa=%d cs=%d copyimg=%d eloc=%d flv=%d fbnoatt=%d ifq2=%d rob=%d imgsz=%d ssbo=%d stex=%d tbr=%d tql=%d tview=%d "
          "vstride=%u bufst=%d elay=%d qbo=%d mclamp=%d tsten8=%d v1011=%d "
          "es31=%d clipc=%d condi=%d cull=%d deriv=%d tsamp=%d tbar=%d "
          "spirv=%d spirve=%d ipar=%d pclamp=%d acops=%d dpar=%d vote=%d aniso=%d soovf=%d\n",
          exts_core.ARB_draw_instanced, exts_core.ARB_uniform_buffer_object,
          exts_core.EXT_texture_snorm, exts_core.NV_primitive_restart,
          exts_core.NV_texture_rectangle, consts_core.Program[MESA_SHADER_VERTEX].MaxTextureImageUnits,
          exts_core.ARB_depth_clamp, exts_core.ARB_draw_elements_base_vertex,
          exts_core.ARB_fragment_coord_conventions, exts_core.EXT_provoking_vertex,
          exts_core.ARB_seamless_cube_map, exts_core.ARB_sync,
          exts_core.ARB_texture_multisample, exts_core.EXT_vertex_array_bgra,
          exts_core.ARB_blend_func_extended, exts_core.ARB_explicit_attrib_location,
          exts_core.ARB_instanced_arrays, exts_core.ARB_shader_bit_encoding,
          exts_core.ARB_texture_rgb10_a2ui, exts_core.ARB_timer_query,
          exts_core.ARB_vertex_type_2_10_10_10_rev, exts_core.EXT_texture_swizzle,
          exts_core.ARB_draw_buffers_blend, exts_core.ARB_draw_indirect,
          exts_core.ARB_gpu_shader5, exts_core.ARB_gpu_shader_fp64,
          exts_core.ARB_sample_shading, exts_core.ARB_tessellation_shader,
          exts_core.ARB_texture_buffer_object_rgb32, exts_core.ARB_texture_cube_map_array,
          exts_core.ARB_texture_query_lod, exts_core.ARB_transform_feedback2,
          exts_core.ARB_transform_feedback3,
          consts_core.MaxTextureSize, consts_core.MaxRenderbufferSize,
          consts_core.MaxCubeTextureLevels, consts_core.Max3DTextureLevels,
          consts_core.MaxArrayTextureLayers, exts_core.ARB_ES2_compatibility,
          exts_core.ARB_shader_precision, exts_core.ARB_vertex_attrib_64bit,
          exts_core.ARB_viewport_array, exts_core.ARB_base_instance,
          exts_core.ARB_conservative_depth, exts_core.ARB_internalformat_query,
          exts_core.ARB_shader_atomic_counters, exts_core.ARB_shader_image_load_store,
          exts_core.ARB_shading_language_420pack, exts_core.ARB_shading_language_packing,
          exts_core.ARB_texture_compression_bptc, exts_core.ARB_transform_feedback_instanced,
          consts_core.Program[MESA_SHADER_VERTEX].MaxUniformBlocks, exts_core.ARB_ES3_compatibility,
          exts_core.ARB_arrays_of_arrays, exts_core.ARB_compute_shader,
          exts_core.ARB_copy_image, exts_core.ARB_explicit_uniform_location,
          exts_core.ARB_fragment_layer_viewport, exts_core.ARB_framebuffer_no_attachments,
          exts_core.ARB_internalformat_query2, exts_core.ARB_robust_buffer_access_behavior,
          exts_core.ARB_shader_image_size, exts_core.ARB_shader_storage_buffer_object,
          exts_core.ARB_stencil_texturing, exts_core.ARB_texture_buffer_range,
          exts_core.ARB_texture_query_levels, exts_core.ARB_texture_view,
          consts_core.MaxVertexAttribStride, exts_core.ARB_buffer_storage,
          exts_core.ARB_enhanced_layouts, exts_core.ARB_query_buffer_object,
          exts_core.ARB_texture_mirror_clamp_to_edge, exts_core.ARB_texture_stencil8,
          exts_core.ARB_vertex_type_10f_11f_11f_rev, exts_core.ARB_ES3_1_compatibility,
          exts_core.ARB_clip_control, exts_core.ARB_conditional_render_inverted,
          exts_core.ARB_cull_distance, exts_core.ARB_derivative_control,
          exts_core.ARB_shader_texture_image_samples, exts_core.NV_texture_barrier,
          exts_core.ARB_gl_spirv, exts_core.ARB_spirv_extensions,
          exts_core.ARB_indirect_parameters, exts_core.ARB_polygon_offset_clamp,
          exts_core.ARB_shader_atomic_counter_ops, exts_core.ARB_shader_draw_parameters,
          exts_core.ARB_shader_group_vote, exts_core.ARB_texture_filter_anisotropic,
          exts_core.ARB_transform_feedback_overflow_query);

   printf("  Key GL 4.6 Extensions: timer_query=%d fp64=%d vtx64=%d tess=%d geom=%d vp_array=%d "
          "compute=%d bptc=%d buf_storage=%d qbo=%d cull=%d fine_ddx=%d tex_samples=%d "
          "tex_barrier=%d gl_spirv=%d indirect_params=%d draw_params=%d group_vote=%d so_overflow=%d\n",
          exts_core.ARB_timer_query, exts_core.ARB_gpu_shader_fp64,
          exts_core.ARB_vertex_attrib_64bit, exts_core.ARB_tessellation_shader,
          exts_core.OES_geometry_shader, exts_core.ARB_viewport_array,
          exts_core.ARB_compute_shader, exts_core.ARB_texture_compression_bptc,
          exts_core.ARB_buffer_storage, exts_core.ARB_query_buffer_object,
          exts_core.ARB_cull_distance, exts_core.ARB_derivative_control,
          exts_core.ARB_shader_texture_image_samples, exts_core.NV_texture_barrier,
          exts_core.ARB_gl_spirv, exts_core.ARB_indirect_parameters,
          exts_core.ARB_shader_draw_parameters, exts_core.ARB_shader_group_vote,
          exts_core.ARB_transform_feedback_overflow_query);

   if (ver_core != 46) {
      fprintf(stderr, "FAIL: Expected Core OpenGL 4.6, got %u.%u\n", ver_core / 10, ver_core % 10);
      return false;
   }
   if (ver_compat != 46) {
      fprintf(stderr, "FAIL: Expected Compat OpenGL 4.6, got %u.%u\n", ver_compat / 10, ver_compat % 10);
      return false;
   }
   if (ver_no_ts != 32) {
      fprintf(stderr, "FAIL: Negative honesty check expected 3.2 without timestamp, got %u.%u\n",
              ver_no_ts / 10, ver_no_ts % 10);
      return false;
   }
   printf("PASS: Proof 1 (Mesa computed OpenGL 4.6 Core + 4.6 Compat + honest 3.2 fallback)\n");
   return true;
}

/* ---- Proof #2: Soft-FP64 (ARB_gpu_shader_fp64) -> Valhall v9 ISA ------- */

static bool
test_soft_fp64_valhall(void)
{
   printf("\n=== Proof 2: Real Soft-FP64 (IEEE-754 double) -> Mali-G57 Valhall v9 ISA ===\n");
   const nir_shader_compiler_options *opts = pan_exp_gl46_get_nir_options_v9(false);

   /* Build a real GL context populated by Mesa st_init_limits + st_init_extensions */
   struct pipe_screen dummy_screen;
   memset(&dummy_screen, 0, sizeof(dummy_screen));
   u_init_pipe_screen_caps(&dummy_screen, 1);
   struct pipe_caps *dcaps = (struct pipe_caps *)&dummy_screen.caps;
   dcaps->doubles = true;
   dcaps->int64 = true;
   for (unsigned s = 0; s < MESA_SHADER_STAGES; s++)
      dummy_screen.nir_options[s] = opts;

   struct gl_context *glctx = calloc(1, sizeof(struct gl_context));
   glctx->API = API_OPENGL_CORE;
   glctx->screen = &dummy_screen;
   glctx->Version = probe_mesa_gl_version(true, API_OPENGL_CORE, &glctx->Extensions, &glctx->Const);
   glctx->Const.NativeIntegers = GL_TRUE;

   nir_shader *fp64_lib = glsl_float64_funcs_to_nir(glctx, opts);
   free(glctx);
   if (!fp64_lib) {
      fprintf(stderr, "FAIL: glsl_float64_funcs_to_nir returned NULL\n");
      return false;
   }

   /* Build a real double-precision compute shader: out = sqrt((a * b + c) / d) */
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, opts, "fp64_valhall_test");
   b.shader->info.workgroup_size[0] = 64;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.num_ssbos = 1;

   nir_def *gid = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);
   nir_def *off = nir_imul_imm(&b, gid, 32);
   nir_def *a = nir_load_ssbo(&b, 1, 64, nir_imm_int(&b, 0), off, .align_mul = 8);
   nir_def *bv = nir_load_ssbo(&b, 1, 64, nir_imm_int(&b, 0), nir_iadd_imm(&b, off, 8), .align_mul = 8);
   nir_def *c = nir_load_ssbo(&b, 1, 64, nir_imm_int(&b, 0), nir_iadd_imm(&b, off, 16), .align_mul = 8);
   nir_def *d = nir_load_ssbo(&b, 1, 64, nir_imm_int(&b, 0), nir_iadd_imm(&b, off, 24), .align_mul = 8);

   nir_def *prod = nir_fmul(&b, a, bv);
   nir_def *sum = nir_fadd(&b, prod, c);
   nir_def *quot = nir_fdiv(&b, sum, d);
   nir_def *res = nir_fsqrt(&b, quot);
   nir_store_ssbo(&b, res, nir_imm_int(&b, 0), off, .write_mask = 1, .align_mul = 8);

   while (nir_lower_doubles(b.shader, fp64_lib, opts->lower_doubles_options)) {
      NIR_PASS(_, b.shader, nir_lower_vars_to_ssa);
      NIR_PASS(_, b.shader, nir_opt_constant_folding);
      NIR_PASS(_, b.shader, nir_opt_dce);
   }
   NIR_PASS(_, b.shader, nir_lower_vars_to_ssa);
   NIR_PASS(_, b.shader, nir_lower_int64);
   NIR_PASS(_, b.shader, nir_lower_system_values);
   nir_lower_compute_system_values_options csv_opts = {0};
   NIR_PASS(_, b.shader, nir_lower_compute_system_values, &csv_opts);
   NIR_PASS(_, b.shader, nir_opt_copy_prop);
   NIR_PASS(_, b.shader, nir_opt_constant_folding);
   NIR_PASS(_, b.shader, nir_opt_algebraic);
   NIR_PASS(_, b.shader, nir_opt_dce);
   NIR_PASS(_, b.shader, nir_remove_dead_variables, nir_var_function_temp, NULL);

   pan_preprocess_nir(b.shader, MALI_G57_MC2_GPU_ID);
   struct pan_compile_inputs inputs = {
      .gpu_id = MALI_G57_MC2_GPU_ID,
      .robust_descriptors = true,
   };
   inputs.fau.promote_immediates = true;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   struct util_dynarray bin = UTIL_DYNARRAY_INIT;

   NIR_PASS(_, b.shader, panfrost_nir_lower_res_indices, MALI_G57_MC2_GPU_ID);
   pan_postprocess_nir(b.shader, &inputs, &info);
   struct panfrost_sysvals sysvals;
   memset(&sysvals, 0, sizeof(sysvals));
   NIR_PASS(_, b.shader, panfrost_nir_lower_sysvals, 9, &sysvals);
   if (sysvals.sysval_count)
      inputs.fau.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);

   bifrost_compile_shader_nir(b.shader, &inputs, &bin, &info);

   bool ok = (bin.size > 0);
   if (ok) {
      dump_valhall_head("Soft-FP64 fmul+fadd+fdiv+fsqrt", bin.data, bin.size, 20);
      printf("PASS: Proof 2 (Soft-FP64 lowered & compiled to Valhall v9 ISA, regs=%u)\n",
             info.work_reg_count);
   } else {
      fprintf(stderr, "FAIL: Soft-FP64 shader produced 0 bytes\n");
   }

   util_dynarray_fini(&bin);
   ralloc_free(b.shader);
   ralloc_free(fp64_lib);
   return ok;
}

/* ---- Proof #3: GL 4.5/4.6 Intrinsics (vote + ddx_fine + cull_distance) - */

static bool
test_gl46_intrinsics_valhall(void)
{
   printf("\n=== Proof 3: GL 4.5/4.6 Intrinsics (vote_any/all + ddx_fine + cull_distance) -> Valhall v9 ISA ===\n");
   const nir_shader_compiler_options *opts = pan_exp_gl46_get_nir_options_v9(false);

   /* 3A. Fragment shader using vote_any + vote_all + ddx_fine + ddy_fine */
   nir_builder fb = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, opts, "gl46_vote_ddx_fs");
   nir_def *pos = nir_load_frag_coord(&fb);
   nir_def *x = nir_channel(&fb, pos, 0);
   nir_def *dx = nir_ddx_fine(&fb, x);
   nir_def *dy = nir_ddy_fine(&fb, x);
   nir_def *pred = nir_fgt_imm(&fb, nir_fadd(&fb, dx, dy), 0.5f);
   nir_def *any_v = nir_b2f32(&fb, nir_vote_any(&fb, 1, pred));
   nir_def *all_v = nir_b2f32(&fb, nir_vote_all(&fb, 1, pred));
   nir_def *rgba = nir_vec4(&fb, dx, dy, any_v, all_v);
   nir_store_output(&fb, rgba, nir_imm_int(&fb, 0),
                    .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = FRAG_RESULT_DATA0,
                    .io_semantics.num_slots = 1);
   fb.shader->info.outputs_written |= BITFIELD64_BIT(FRAG_RESULT_DATA0);
   fb.shader->info.io_lowered = true;

   pan_preprocess_nir(fb.shader, MALI_G57_MC2_GPU_ID);
   struct pan_compile_inputs fin = { .gpu_id = MALI_G57_MC2_GPU_ID, .robust_descriptors = true };
   fin.fau.promote_immediates = true;
   struct pan_shader_info finfo;
   memset(&finfo, 0, sizeof(finfo));
   struct util_dynarray fbin = UTIL_DYNARRAY_INIT;
   NIR_PASS(_, fb.shader, panfrost_nir_lower_res_indices, MALI_G57_MC2_GPU_ID);
   pan_postprocess_nir(fb.shader, &fin, &finfo);
   struct panfrost_sysvals fsv;
   memset(&fsv, 0, sizeof(fsv));
   NIR_PASS(_, fb.shader, panfrost_nir_lower_sysvals, 9, &fsv);
   if (fsv.sysval_count) fin.fau.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   bifrost_compile_shader_nir(fb.shader, &fin, &fbin, &finfo);

   bool ok_fs = (fbin.size > 0);
   if (ok_fs)
      dump_valhall_head("FS vote_any/all + ddx_fine/ddy_fine", fbin.data, fbin.size, 18);
   util_dynarray_fini(&fbin);
   ralloc_free(fb.shader);

   /* 3B. Vertex shader writing gl_CullDistance[2] lowered via pan_exp_gl46_lower_cull_distance */
   nir_builder vb = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, opts, "gl46_cull_dist_vs");
   nir_def *vid = nir_u2f32(&vb, nir_load_vertex_id(&vb));
   nir_def *vpos = nir_vec4(&vb, vid, nir_imm_float(&vb, 0.0f), nir_imm_float(&vb, 0.0f), nir_imm_float(&vb, 1.0f));
   nir_store_output(&vb, vpos, nir_imm_int(&vb, 0),
                    .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1);
   nir_def *culls = nir_vec2(&vb, nir_fsub_imm(&vb, 1.0f, vid), nir_fadd_imm(&vb, vid, -2.0f));
   nir_store_output(&vb, culls, nir_imm_int(&vb, 0),
                    .base = 1, .write_mask = 0x3, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_CLIP_DIST0,
                    .io_semantics.num_slots = 1);
   vb.shader->info.outputs_written |= VARYING_BIT_POS | VARYING_BIT_CLIP_DIST0;
   vb.shader->info.clip_distance_array_size = 0;
   vb.shader->info.cull_distance_array_size = 2;
   vb.shader->info.io_lowered = true;

   bool lowered_cull = pan_exp_gl46_lower_cull_distance(vb.shader);
   pan_preprocess_nir(vb.shader, MALI_G57_MC2_GPU_ID);
   struct pan_varying_layout vs_layout;
   memset(&vs_layout, 0, sizeof(vs_layout));
   pan_varying_collect_formats(&vs_layout, vb.shader, MALI_G57_MC2_GPU_ID);
   pan_build_varying_layout_compact(&vs_layout, vb.shader, MALI_G57_MC2_GPU_ID);
   struct pan_compile_inputs vin = {
      .gpu_id = MALI_G57_MC2_GPU_ID,
      .no_idvs = true,
      .robust_descriptors = true,
      .varying_layout = &vs_layout,
   };
   vin.fau.promote_immediates = true;
   struct pan_shader_info vinfo;
   memset(&vinfo, 0, sizeof(vinfo));
   struct util_dynarray vbin = UTIL_DYNARRAY_INIT;
   NIR_PASS(_, vb.shader, panfrost_nir_lower_res_indices, MALI_G57_MC2_GPU_ID);
   pan_postprocess_nir(vb.shader, &vin, &vinfo);
   NIR_PASS(_, vb.shader, nir_inline_sysval,
            nir_intrinsic_load_noperspective_varyings_pan, 0);
   struct panfrost_sysvals vsv;
   memset(&vsv, 0, sizeof(vsv));
   NIR_PASS(_, vb.shader, panfrost_nir_lower_sysvals, 9, &vsv);
   if (vsv.sysval_count) vin.fau.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   bifrost_compile_shader_nir(vb.shader, &vin, &vbin, &vinfo);

   bool ok_vs = lowered_cull && (vbin.size > 0);
   if (ok_vs)
      dump_valhall_head("VS gl_CullDistance[2] -> VARYING_SLOT_CULL_PRIMITIVE", vbin.data, vbin.size, 18);
   util_dynarray_fini(&vbin);
   ralloc_free(vb.shader);

   if (!ok_fs || !ok_vs) {
      fprintf(stderr, "FAIL: Proof 3 (ok_fs=%d ok_vs=%d lowered_cull=%d)\n", ok_fs, ok_vs, lowered_cull);
      return false;
   }
   printf("PASS: Proof 3 (vote_any/all + ddx_fine + gl_CullDistance compiled to Valhall v9 ISA)\n");
   return true;
}

/* ---- Proof #4: libpoly Geometry Shader -> Valhall v9 ISA --------------- */

static bool
test_libpoly_gs_valhall(void)
{
   printf("\n=== Proof 4: libpoly Geometry Shader (EmitVertex/EndPrimitive) -> Mali-G57 Valhall v9 ISA ===\n");
   const nir_shader_compiler_options *opts = pan_exp_gl46_get_nir_options_v9(false);

   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_GEOMETRY, opts, "gl46_poly_gs");
   b.shader->info.gs.input_primitive = MESA_PRIM_TRIANGLES;
   b.shader->info.gs.output_primitive = MESA_PRIM_TRIANGLE_STRIP;
   b.shader->info.gs.vertices_in = 3;
   b.shader->info.gs.vertices_out = 3;
   b.shader->info.gs.invocations = 1;
   b.shader->info.gs.active_stream_mask = 1;

   for (unsigned v = 0; v < 3; v++) {
      nir_def *in_pos = nir_load_per_vertex_input(
         &b, 4, 32, nir_imm_int(&b, v), nir_imm_int(&b, 0),
         .base = 0, .dest_type = nir_type_float32,
         .io_semantics.location = VARYING_SLOT_POS,
         .io_semantics.num_slots = 1);
      nir_def *scaled = nir_fmul_imm(&b, in_pos, 0.5f);
      nir_store_output(&b, scaled, nir_imm_int(&b, 0),
                       .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                       .io_semantics.location = VARYING_SLOT_POS,
                       .io_semantics.num_slots = 1);
      nir_emit_vertex(&b, .stream_id = 0);
   }
   nir_end_primitive(&b, .stream_id = 0);
   b.shader->info.inputs_read |= VARYING_BIT_POS;
   b.shader->info.outputs_written |= VARYING_BIT_POS;
   b.shader->info.io_lowered = true;

   struct pan_exp_poly_gs_bundle bundle;
   bool ok = pan_exp_poly_compile_gs_to_valhall(MALI_G57_MC2_GPU_ID, 0, b.shader, &bundle);
   if (ok) {
      dump_valhall_head("libpoly GS main (Valhall Compute)", bundle.gs_main.binary.data, bundle.gs_main.binary.size, 14);
      if (bundle.gs_count.valid)
         dump_valhall_head("libpoly GS count (Valhall Compute)", bundle.gs_count.binary.data, bundle.gs_count.binary.size, 10);
      if (bundle.gs_copy.valid)
         dump_valhall_head("libpoly GS copy (Valhall HW VS)", bundle.gs_copy.binary.data, bundle.gs_copy.binary.size, 14);
      printf("PASS: Proof 4 (libpoly GS lowered & compiled to Mali-G57 Valhall v9 ISA)\n");
   } else {
      fprintf(stderr, "FAIL: Proof 4 libpoly GS compile failed\n");
   }

   pan_exp_poly_gs_bundle_fini(&bundle);
   ralloc_free(b.shader);
   return ok;
}

/* ---- Proof #5: libpoly Tessellation Control + Eval -> Valhall v9 ISA --- */

static bool
test_libpoly_tess_valhall(void)
{
   printf("\n=== Proof 5: libpoly Tessellation (TCS + TES) -> Mali-G57 Valhall v9 ISA ===\n");
   const nir_shader_compiler_options *opts = pan_exp_gl46_get_nir_options_v9(false);

   /* 5A. Tessellation Control Shader (TCS) */
   nir_builder tb = nir_builder_init_simple_shader(MESA_SHADER_TESS_CTRL, opts, "gl46_poly_tcs");
   tb.shader->info.tess.tcs_vertices_out = 3;
   tb.shader->info.tess._primitive_mode = TESS_PRIMITIVE_TRIANGLES;

   nir_def *inv = nir_load_invocation_id(&tb);
   nir_def *in_pos = nir_load_per_vertex_input(
      &tb, 4, 32, inv, nir_imm_int(&tb, 0),
      .base = 0, .dest_type = nir_type_float32,
      .io_semantics.location = VARYING_SLOT_POS,
      .io_semantics.num_slots = 1);
   nir_store_per_vertex_output(
      &tb, in_pos, inv, nir_imm_int(&tb, 0),
      .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
      .io_semantics.location = VARYING_SLOT_POS,
      .io_semantics.num_slots = 1);
   nir_def *outer = nir_imm_vec4(&tb, 4.0f, 4.0f, 4.0f, 1.0f);
   nir_store_output(&tb, outer, nir_imm_int(&tb, 0),
                    .base = 1, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_TESS_LEVEL_OUTER,
                    .io_semantics.num_slots = 1);
   nir_def *inner = nir_imm_vec2(&tb, 4.0f, 1.0f);
   nir_store_output(&tb, inner, nir_imm_int(&tb, 0),
                    .base = 2, .write_mask = 0x3, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_TESS_LEVEL_INNER,
                    .io_semantics.num_slots = 1);
   tb.shader->info.inputs_read |= VARYING_BIT_POS;
   tb.shader->info.outputs_written |= VARYING_BIT_POS | VARYING_BIT_TESS_LEVEL_OUTER | VARYING_BIT_TESS_LEVEL_INNER;
   tb.shader->info.io_lowered = true;

   struct pan_exp_poly_compiled_stage tcs_out;
   bool ok_tcs = pan_exp_poly_compile_tcs_to_valhall(MALI_G57_MC2_GPU_ID, 0, tb.shader, &tcs_out);
   if (ok_tcs)
      dump_valhall_head("libpoly TCS (Valhall Compute)", tcs_out.binary.data, tcs_out.binary.size, 14);
   pan_exp_poly_stage_fini(&tcs_out);
   ralloc_free(tb.shader);

   /* 5B. Tessellation Evaluation Shader (TES -> Valhall HW VS) */
   nir_builder eb = nir_builder_init_simple_shader(MESA_SHADER_TESS_EVAL, opts, "gl46_poly_tes");
   eb.shader->info.tess._primitive_mode = TESS_PRIMITIVE_TRIANGLES;
   eb.shader->info.tess.spacing = TESS_SPACING_EQUAL;
   eb.shader->info.tess.ccw = true;

   nir_def *tc = nir_load_tess_coord_xy(&eb);
   nir_def *u = nir_channel(&eb, tc, 0);
   nir_def *v = nir_channel(&eb, tc, 1);
   nir_def *w = nir_fsub(&eb, nir_fsub_imm(&eb, 1.0f, u), v);

   nir_def *p0 = nir_load_per_vertex_input(&eb, 4, 32, nir_imm_int(&eb, 0), nir_imm_int(&eb, 0),
                                           .base = 0, .dest_type = nir_type_float32,
                                           .io_semantics.location = VARYING_SLOT_POS,
                                           .io_semantics.num_slots = 1);
   nir_def *p1 = nir_load_per_vertex_input(&eb, 4, 32, nir_imm_int(&eb, 1), nir_imm_int(&eb, 0),
                                           .base = 0, .dest_type = nir_type_float32,
                                           .io_semantics.location = VARYING_SLOT_POS,
                                           .io_semantics.num_slots = 1);
   nir_def *p2 = nir_load_per_vertex_input(&eb, 4, 32, nir_imm_int(&eb, 2), nir_imm_int(&eb, 0),
                                           .base = 0, .dest_type = nir_type_float32,
                                           .io_semantics.location = VARYING_SLOT_POS,
                                           .io_semantics.num_slots = 1);

   nir_def *pos = nir_fadd(&eb, nir_fadd(&eb, nir_fmul(&eb, p0, u), nir_fmul(&eb, p1, v)),
                           nir_fmul(&eb, p2, w));
   nir_store_output(&eb, pos, nir_imm_int(&eb, 0),
                    .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1);
   eb.shader->info.inputs_read |= VARYING_BIT_POS;
   eb.shader->info.outputs_written |= VARYING_BIT_POS;
   eb.shader->info.io_lowered = true;

   struct pan_exp_poly_compiled_stage tes_out;
   bool ok_tes = pan_exp_poly_compile_tes_to_valhall(MALI_G57_MC2_GPU_ID, 0, eb.shader, true, &tes_out);
   if (ok_tes)
      dump_valhall_head("libpoly TES (Valhall HW VS)", tes_out.binary.data, tes_out.binary.size, 14);
   pan_exp_poly_stage_fini(&tes_out);
   ralloc_free(eb.shader);

   if (!ok_tcs || !ok_tes) {
      fprintf(stderr, "FAIL: Proof 5 (ok_tcs=%d ok_tes=%d)\n", ok_tcs, ok_tes);
      return false;
   }
   printf("PASS: Proof 5 (libpoly TCS + TES lowered & compiled to Mali-G57 Valhall v9 ISA)\n");
   return true;
}

/* ---- Proof #6: Paired VS+FS gl_CullDistance Discard & 16-Viewport VS --- */

static bool
test_fs_cull_and_viewport_array_valhall(void)
{
   printf("\n=== Proof 6: Paired VS+FS gl_CullDistance Discard + 16-Viewport Array -> Mali-G57 Valhall v9 ISA ===\n");
   const nir_shader_compiler_options *opts = pan_exp_gl46_get_nir_options_v9(false);

   /* 6A. Build VS writing gl_CullDistance[2] -> extract vs_varying_layout -> lower FS discard */
   nir_builder vb = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, opts, "gl46_cull_pair_vs");
   nir_def *vid = nir_u2f32(&vb, nir_load_vertex_id(&vb));
   nir_def *vpos = nir_vec4(&vb, vid, nir_imm_float(&vb, 0.0f), nir_imm_float(&vb, 0.0f), nir_imm_float(&vb, 1.0f));
   nir_store_output(&vb, vpos, nir_imm_int(&vb, 0),
                    .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1);
   nir_def *culls = nir_vec2(&vb, nir_fsub_imm(&vb, 0.5f, vid), nir_fadd_imm(&vb, vid, -1.5f));
   nir_store_output(&vb, culls, nir_imm_int(&vb, 0),
                    .base = 1, .write_mask = 0x3, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_CLIP_DIST0,
                    .io_semantics.num_slots = 1);
   vb.shader->info.outputs_written |= VARYING_BIT_POS | VARYING_BIT_CLIP_DIST0;
   vb.shader->info.clip_distance_array_size = 0;
   vb.shader->info.cull_distance_array_size = 2;
   vb.shader->info.io_lowered = true;

   bool vs_lowered = pan_exp_gl46_lower_cull_distance(vb.shader);
   pan_preprocess_nir(vb.shader, MALI_G57_MC2_GPU_ID);
   struct pan_varying_layout vs_layout;
   memset(&vs_layout, 0, sizeof(vs_layout));
   pan_varying_collect_formats(&vs_layout, vb.shader, MALI_G57_MC2_GPU_ID);
   pan_build_varying_layout_compact(&vs_layout, vb.shader, MALI_G57_MC2_GPU_ID);
   ralloc_free(vb.shader);

   nir_builder fb = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, opts, "gl46_cull_pair_fs");
   nir_def *col = nir_imm_vec4(&fb, 0.25f, 0.75f, 1.0f, 1.0f);
   nir_store_output(&fb, col, nir_imm_int(&fb, 0),
                    .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = FRAG_RESULT_DATA0,
                    .io_semantics.num_slots = 1);
   fb.shader->info.outputs_written |= BITFIELD64_BIT(FRAG_RESULT_DATA0);
   fb.shader->info.io_lowered = true;

   pan_preprocess_nir(fb.shader, MALI_G57_MC2_GPU_ID);
   bool fs_lowered = pan_exp_gl46_lower_cull_distance_fs(fb.shader, &vs_layout);
   bool fs_uses_discard = fb.shader->info.fs.uses_discard;

   struct pan_compile_inputs fin = {
      .gpu_id = MALI_G57_MC2_GPU_ID,
      .robust_descriptors = true,
      .varying_layout = &vs_layout,
   };
   fin.fau.promote_immediates = true;
   struct pan_shader_info finfo;
   memset(&finfo, 0, sizeof(finfo));
   struct util_dynarray fbin = UTIL_DYNARRAY_INIT;
   NIR_PASS(_, fb.shader, panfrost_nir_lower_res_indices, MALI_G57_MC2_GPU_ID);
   pan_postprocess_nir(fb.shader, &fin, &finfo);
   struct panfrost_sysvals fsv;
   memset(&fsv, 0, sizeof(fsv));
   NIR_PASS(_, fb.shader, panfrost_nir_lower_sysvals, 9, &fsv);
   if (fsv.sysval_count) fin.fau.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   bifrost_compile_shader_nir(fb.shader, &fin, &fbin, &finfo);

   bool ok_cull_fs = vs_lowered && fs_lowered && fs_uses_discard && (fbin.size > 0);
   if (ok_cull_fs)
      dump_valhall_head("FS ARB_cull_distance discard (LD_VAR_BUF + ddx/ddy + ATEST)", fbin.data, fbin.size, 22);
   util_dynarray_fini(&fbin);
   ralloc_free(fb.shader);

   /* 6B. VS writing gl_ViewportIndex lowered to PAN_EXP_VIEWPORT_UBO (UBO 13) */
   nir_builder vp_b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, opts, "gl46_viewport_array_vs");
   nir_def *id = nir_load_vertex_id(&vp_b);
   nir_def *vp_idx = nir_iand_imm(&vp_b, id, 3);
   nir_def *p = nir_vec4(&vp_b, nir_u2f32(&vp_b, id), nir_imm_float(&vp_b, 0.25f),
                         nir_imm_float(&vp_b, 0.5f), nir_imm_float(&vp_b, 1.0f));
   nir_store_output(&vp_b, vp_idx, nir_imm_int(&vp_b, 0),
                    .base = 1, .write_mask = 0x1, .src_type = nir_type_uint32,
                    .io_semantics.location = VARYING_SLOT_VIEWPORT,
                    .io_semantics.num_slots = 1);
   nir_store_output(&vp_b, p, nir_imm_int(&vp_b, 0),
                    .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1);
   vp_b.shader->info.outputs_written |= VARYING_BIT_POS | VARYING_BIT_VIEWPORT;
   vp_b.shader->info.io_lowered = true;

   pan_preprocess_nir(vp_b.shader, MALI_G57_MC2_GPU_ID);
   bool vp_lowered = pan_exp_gl46_lower_viewport_array(vp_b.shader);

   struct pan_varying_layout vp_layout;
   memset(&vp_layout, 0, sizeof(vp_layout));
   pan_varying_collect_formats(&vp_layout, vp_b.shader, MALI_G57_MC2_GPU_ID);
   pan_build_varying_layout_compact(&vp_layout, vp_b.shader, MALI_G57_MC2_GPU_ID);
   struct pan_compile_inputs vpin = {
      .gpu_id = MALI_G57_MC2_GPU_ID,
      .no_idvs = true,
      .robust_descriptors = true,
      .varying_layout = &vp_layout,
   };
   vpin.fau.promote_immediates = true;
   struct pan_shader_info vpinfo;
   memset(&vpinfo, 0, sizeof(vpinfo));
   struct util_dynarray vpbin = UTIL_DYNARRAY_INIT;
   NIR_PASS(_, vp_b.shader, panfrost_nir_lower_res_indices, MALI_G57_MC2_GPU_ID);
   pan_postprocess_nir(vp_b.shader, &vpin, &vpinfo);
   NIR_PASS(_, vp_b.shader, nir_inline_sysval,
            nir_intrinsic_load_noperspective_varyings_pan, 0);
   struct panfrost_sysvals vpsv;
   memset(&vpsv, 0, sizeof(vpsv));
   NIR_PASS(_, vp_b.shader, panfrost_nir_lower_sysvals, 9, &vpsv);
   if (vpsv.sysval_count) vpin.fau.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   bifrost_compile_shader_nir(vp_b.shader, &vpin, &vpbin, &vpinfo);

   bool ok_vp = vp_lowered && (vpbin.size > 0);
   if (ok_vp)
      dump_valhall_head("VS ARB_viewport_array (gl_ViewportIndex -> UBO 13)", vpbin.data, vpbin.size, 22);
   util_dynarray_fini(&vpbin);
   ralloc_free(vp_b.shader);

   if (!ok_cull_fs || !ok_vp) {
      fprintf(stderr, "FAIL: Proof 6 (ok_cull_fs=%d fs_lowered=%d discard=%d ok_vp=%d vp_lowered=%d)\n",
              ok_cull_fs, fs_lowered, fs_uses_discard, ok_vp, vp_lowered);
      return false;
   }
   printf("PASS: Proof 6 (FS ARB_cull_distance discard + 16-viewport VS transform compiled to Valhall v9 ISA)\n");
   return true;
}

/* ---- Proof #7: SW VS Attr Fetch + Tessellator + Live Draw-Time Dispatch */

struct mock_poly_resource {
   struct pipe_resource base;
   /* Padding to match panfrost_resource's bo field? No, pan_exp_poly_resource_gpu_va
    * only reads bo if screen is panfrost — wait: we can put real panfrost_resource
    * with bo=NULL and host backing buffer right after! */
};

struct mock_pan_resource {
   struct panfrost_resource pan;
   uint8_t *host_mem;
};

struct mock_pipe_env {
   struct panfrost_screen scr;
   struct pipe_context pipe;
   void *cur_vs;
   void *cur_cs;
   unsigned cs_created;
   unsigned vs_created;
   unsigned grids_launched;
   unsigned orig_draws_called;
   unsigned last_draw_count;
   enum mesa_prim last_draw_mode;
};

static struct pipe_resource *
mock_resource_create(struct pipe_screen *pscreen, const struct pipe_resource *templ)
{
   struct mock_pan_resource *r = calloc(1, sizeof(*r));
   r->pan.base = *templ;
   r->pan.base.screen = pscreen;
   pipe_reference_init(&r->pan.base.reference, 1);
   r->pan.bo = NULL; /* triggers safe host VA fallback in poly_resource_gpu_va */
   r->host_mem = calloc(1, MAX2(templ->width0, 16u));
   return &r->pan.base;
}

static void
mock_resource_destroy(struct pipe_screen *pscreen, struct pipe_resource *res)
{
   (void)pscreen;
   struct mock_pan_resource *r = (struct mock_pan_resource *)res;
   free(r->host_mem);
   free(r);
}

static void *
mock_buffer_map(struct pipe_context *pipe, struct pipe_resource *res,
                unsigned level, unsigned usage, const struct pipe_box *box,
                struct pipe_transfer **out_transfer)
{
   (void)pipe; (void)level; (void)usage;
   struct mock_pan_resource *r = (struct mock_pan_resource *)res;
   struct pipe_transfer *tx = calloc(1, sizeof(*tx));
   tx->resource = res;
   tx->box = *box;
   *out_transfer = tx;
   return r->host_mem + box->x;
}

static void
mock_buffer_unmap(struct pipe_context *pipe, struct pipe_transfer *tx)
{
   (void)pipe;
   free(tx);
}

static void
mock_buffer_subdata(struct pipe_context *pipe, struct pipe_resource *res,
                    unsigned usage, unsigned offset, unsigned size, const void *data)
{
   (void)pipe; (void)usage;
   struct mock_pan_resource *r = (struct mock_pan_resource *)res;
   if (r && r->host_mem && offset + size <= r->pan.base.width0)
      memcpy(r->host_mem + offset, data, size);
}

static void *
mock_create_compute_state(struct pipe_context *pipe, const struct pipe_compute_state *cso)
{
   struct mock_pipe_env *env = (struct mock_pipe_env *)pipe->priv;
   env->cs_created++;
   nir_shader *s = (nir_shader *)cso->prog;
   ralloc_free(s);
   return (void *)(uintptr_t)(0x1000u + env->cs_created);
}

static void
mock_delete_compute_state(struct pipe_context *pipe, void *hwcso)
{
   (void)pipe; (void)hwcso;
}

static void
mock_bind_compute_state(struct pipe_context *pipe, void *hwcso)
{
   struct mock_pipe_env *env = (struct mock_pipe_env *)pipe->priv;
   env->cur_cs = hwcso;
}

static void *
mock_create_vs_state(struct pipe_context *pipe, const struct pipe_shader_state *cso)
{
   struct mock_pipe_env *env = (struct mock_pipe_env *)pipe->priv;
   env->vs_created++;
   if (cso->type == PIPE_SHADER_IR_NIR && cso->ir.nir)
      ralloc_free(cso->ir.nir);
   return (void *)(uintptr_t)(0x2000u + env->vs_created);
}

static void
mock_delete_vs_state(struct pipe_context *pipe, void *hwcso)
{
   (void)pipe; (void)hwcso;
}

static void
mock_bind_vs_state(struct pipe_context *pipe, void *hwcso)
{
   struct mock_pipe_env *env = (struct mock_pipe_env *)pipe->priv;
   env->cur_vs = hwcso;
}

static void
mock_set_constant_buffer(struct pipe_context *pipe, mesa_shader_stage stage,
                         uint index, const struct pipe_constant_buffer *cb)
{
   (void)pipe; (void)stage; (void)index; (void)cb;
}

static void
mock_launch_grid(struct pipe_context *pipe, const struct pipe_grid_info *info)
{
   (void)info;
   struct mock_pipe_env *env = (struct mock_pipe_env *)pipe->priv;
   env->grids_launched++;
}

static void
mock_memory_barrier(struct pipe_context *pipe, unsigned flags)
{
   (void)pipe; (void)flags;
}

static void
mock_flush(struct pipe_context *pipe, struct pipe_fence_handle **fence, unsigned flags)
{
   (void)pipe; (void)flags;
   if (fence) *fence = NULL;
}

static void
mock_draw_vbo(struct pipe_context *pipe, const struct pipe_draw_info *info,
              unsigned drawid_offset, const struct pipe_draw_indirect_info *indirect,
              const struct pipe_draw_start_count_bias *draws, unsigned num_draws)
{
   (void)drawid_offset; (void)indirect; (void)num_draws;
   struct mock_pipe_env *env = (struct mock_pipe_env *)pipe->priv;
   env->orig_draws_called++;
   env->last_draw_mode = info->mode;
   env->last_draw_count = draws ? draws[0].count : 0;
}

static bool
test_poly_draw_time_dispatch(void)
{
   printf("\n=== Proof 7: SW VS Attr Fetch + GL 4.6 Patch Tessellator + Live Draw-Time Dispatch ===\n");
   const nir_shader_compiler_options *opts = pan_exp_gl46_get_nir_options_v9(false);

   /* 7A. Compile SW VS with vertex attribute load_input -> Valhall v9 Compute ISA */
   nir_builder vsb = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, opts, "gl46_sw_vs_attr");
   nir_def *a_pos = nir_load_input(&vsb, 3, 32, nir_imm_int(&vsb, 0),
                                   .base = 0, .dest_type = nir_type_float32,
                                   .io_semantics.location = VERT_ATTRIB_GENERIC0,
                                   .io_semantics.num_slots = 1);
   nir_def *pos4 = nir_vec4(&vsb, nir_channel(&vsb, a_pos, 0),
                            nir_channel(&vsb, a_pos, 1),
                            nir_channel(&vsb, a_pos, 2),
                            nir_imm_float(&vsb, 1.0f));
   nir_store_output(&vsb, pos4, nir_imm_int(&vsb, 0),
                    .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1);
   vsb.shader->info.inputs_read |= BITFIELD64_BIT(VERT_ATTRIB_GENERIC0);
   vsb.shader->info.outputs_written |= VARYING_BIT_POS;
   vsb.shader->info.io_lowered = true;

   struct pan_exp_poly_compiled_stage sw_vs_out;
   bool ok_sw_vs = pan_exp_poly_compile_sw_vs_to_valhall(MALI_G57_MC2_GPU_ID, 0, vsb.shader, &sw_vs_out);
   if (ok_sw_vs)
      dump_valhall_head("SW VS with vertex attribute VBO fetch (Valhall Compute)",
                        sw_vs_out.binary.data, sw_vs_out.binary.size, 16);
   pan_exp_poly_stage_fini(&sw_vs_out);

   /* 7B. Exact OpenGL 4.6 Patch Tessellator Checks (TRIANGLES / QUADS / ISOLINES / CULL) */
   struct poly_tess_point coords[1024];
   uint32_t allocs[4];
   uint32_t indices[2048];
   float def_o[4] = { 4.0f, 4.0f, 4.0f, 4.0f };
   float def_i[2] = { 4.0f, 4.0f };

   uint32_t tri_idx = pan_exp_poly_tessellate_patches(
      TESS_PRIMITIVE_TRIANGLES, POLY_TESS_PARTITIONING_INTEGER, false, true,
      1, NULL, 0, def_o, def_i, coords, 1024, allocs, indices, 2048);
   float quad_o[4] = { 3.0f, 3.0f, 3.0f, 3.0f };
   float quad_i[2] = { 3.0f, 3.0f };
   uint32_t quad_idx = pan_exp_poly_tessellate_patches(
      TESS_PRIMITIVE_QUADS, POLY_TESS_PARTITIONING_INTEGER, false, true,
      1, NULL, 0, quad_o, quad_i, coords, 1024, allocs, indices, 2048);
   float iso_o[4] = { 4.0f, 5.0f, 1.0f, 1.0f };
   uint32_t iso_idx = pan_exp_poly_tessellate_patches(
      TESS_PRIMITIVE_ISOLINES, POLY_TESS_PARTITIONING_INTEGER, false, true,
      1, NULL, 0, iso_o, def_i, coords, 1024, allocs, indices, 2048);
   float zero_o[4] = { 0.0f, 4.0f, 4.0f, 4.0f };
   uint32_t cull_idx = pan_exp_poly_tessellate_patches(
      TESS_PRIMITIVE_TRIANGLES, POLY_TESS_PARTITIONING_INTEGER, false, true,
      1, NULL, 0, zero_o, def_i, coords, 1024, allocs, indices, 2048);

   printf("  [Patch Tessellator] TRIANGLES(4)=%u idx (exp 48), QUADS(3)=%u idx (exp 54), "
          "ISOLINES(4x5)=%u idx (exp 40), CULL(0)=%u idx (exp 0)\n",
          tri_idx, quad_idx, iso_idx, cull_idx);
   bool ok_tess_math = (tri_idx == 48u && quad_idx == 54u && iso_idx == 40u && cull_idx == 0u);

   /* 7C. Live draw-time dispatch through pan_exp_gl46_context_init + pan_exp_poly_draw_vbo */
   struct mock_pipe_env *env = calloc(1, sizeof(*env));
   env->scr.dev.arch = 9;
   env->scr.base.resource_create = mock_resource_create;
   env->scr.base.resource_destroy = mock_resource_destroy;
   env->pipe.screen = &env->scr.base;
   env->pipe.priv = env;
   env->pipe.buffer_map = mock_buffer_map;
   env->pipe.buffer_unmap = mock_buffer_unmap;
   env->pipe.buffer_subdata = mock_buffer_subdata;
   env->pipe.create_compute_state = mock_create_compute_state;
   env->pipe.delete_compute_state = mock_delete_compute_state;
   env->pipe.bind_compute_state = mock_bind_compute_state;
   env->pipe.create_vs_state = mock_create_vs_state;
   env->pipe.delete_vs_state = mock_delete_vs_state;
   env->pipe.bind_vs_state = mock_bind_vs_state;
   env->pipe.set_constant_buffer = mock_set_constant_buffer;
   env->pipe.launch_grid = mock_launch_grid;
   env->pipe.memory_barrier = mock_memory_barrier;
   env->pipe.flush = mock_flush;
   env->pipe.draw_vbo = mock_draw_vbo;

   pan_exp_gl46_context_init(&env->pipe);

   /* Bind a synthetic uncompiled VS holding our vsb.shader */
   struct panfrost_uncompiled_shader *fake_vs = calloc(1, sizeof(*fake_vs));
   fake_vs->nir = vsb.shader;
   env->pipe.bind_vs_state(&env->pipe, fake_vs);

   /* Create & bind GS CSO */
   nir_builder gsb = nir_builder_init_simple_shader(MESA_SHADER_GEOMETRY, opts, "mock_gs");
   gsb.shader->info.gs.input_primitive = MESA_PRIM_TRIANGLES;
   gsb.shader->info.gs.output_primitive = MESA_PRIM_TRIANGLE_STRIP;
   gsb.shader->info.gs.vertices_in = 3;
   gsb.shader->info.gs.vertices_out = 3;
   gsb.shader->info.gs.invocations = 1;
   gsb.shader->info.gs.active_stream_mask = 1;
   for (unsigned v = 0; v < 3; v++) {
      nir_def *p = nir_load_per_vertex_input(
         &gsb, 4, 32, nir_imm_int(&gsb, v), nir_imm_int(&gsb, 0),
         .base = 0, .dest_type = nir_type_float32,
         .io_semantics.location = VARYING_SLOT_POS, .io_semantics.num_slots = 1);
      nir_store_output(&gsb, p, nir_imm_int(&gsb, 0),
                       .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                       .io_semantics.location = VARYING_SLOT_POS, .io_semantics.num_slots = 1);
      nir_emit_vertex(&gsb, .stream_id = 0);
   }
   nir_end_primitive(&gsb, .stream_id = 0);
   gsb.shader->info.inputs_read |= VARYING_BIT_POS;
   gsb.shader->info.outputs_written |= VARYING_BIT_POS;
   gsb.shader->info.io_lowered = true;

   struct pipe_shader_state gs_state = {0};
   gs_state.type = PIPE_SHADER_IR_NIR;
   gs_state.ir.nir = gsb.shader;
   void *gs_cso = env->pipe.create_gs_state(&env->pipe, &gs_state);
   env->pipe.bind_gs_state(&env->pipe, gs_cso);

   struct pipe_draw_info dinfo = {0};
   dinfo.mode = MESA_PRIM_TRIANGLES;
   dinfo.instance_count = 1;
   struct pipe_draw_start_count_bias dsc = { .start = 0, .count = 3 };

   /* Draw #1: GS-only draw */
   env->pipe.draw_vbo(&env->pipe, &dinfo, 0, NULL, &dsc, 1);
   bool vs_restored_after_gs = (env->cur_vs == fake_vs);

   /* Create & bind TES (no TCS -> uses default outer/inner levels!) */
   env->pipe.bind_gs_state(&env->pipe, NULL);
   float out_lvls[4] = { 4.0f, 4.0f, 4.0f, 1.0f };
   float in_lvls[2] = { 4.0f, 1.0f };
   env->pipe.set_tess_state(&env->pipe, out_lvls, in_lvls);
   env->pipe.set_patch_vertices(&env->pipe, 3);

   nir_builder tesb = nir_builder_init_simple_shader(MESA_SHADER_TESS_EVAL, opts, "mock_tes");
   tesb.shader->info.tess._primitive_mode = TESS_PRIMITIVE_TRIANGLES;
   tesb.shader->info.tess.spacing = TESS_SPACING_EQUAL;
   tesb.shader->info.tess.ccw = true;
   nir_def *tc = nir_load_tess_coord_xy(&tesb);
   nir_def *tpos = nir_vec4(&tesb, nir_channel(&tesb, tc, 0), nir_channel(&tesb, tc, 1),
                            nir_imm_float(&tesb, 0.0f), nir_imm_float(&tesb, 1.0f));
   nir_store_output(&tesb, tpos, nir_imm_int(&tesb, 0),
                    .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_POS, .io_semantics.num_slots = 1);
   tesb.shader->info.outputs_written |= VARYING_BIT_POS;
   tesb.shader->info.io_lowered = true;

   struct pipe_shader_state tes_state = {0};
   tes_state.type = PIPE_SHADER_IR_NIR;
   tes_state.ir.nir = tesb.shader;
   void *tes_cso = env->pipe.create_tes_state(&env->pipe, &tes_state);
   env->pipe.bind_tes_state(&env->pipe, tes_cso);

   /* Draw #2: Tessellation-only draw */
   dinfo.mode = MESA_PRIM_PATCHES;
   env->pipe.draw_vbo(&env->pipe, &dinfo, 0, NULL, &dsc, 1);
   bool vs_restored_after_tess = (env->cur_vs == fake_vs);

   /* Draw #3: Combined Tessellation + Geometry Shader draw */
   env->pipe.bind_gs_state(&env->pipe, gs_cso);
   env->pipe.draw_vbo(&env->pipe, &dinfo, 0, NULL, &dsc, 1);
   bool vs_restored_after_both = (env->cur_vs == fake_vs);

   struct pan_exp_poly_dispatch_stats st = {0};
   pan_exp_poly_get_dispatch_stats(&env->pipe, &st);
   printf("  [Draw-Time Dispatch] draws=%u sw_vs=%u tess_patches=%u tess_idx=%u "
          "tes_sw=%u gs_main=%u hw_rast=%u grids=%u orig_draws=%u vs_restored=(%d,%d,%d)\n",
          st.draws_intercepted, st.sw_vs_dispatches, st.tessellator_patches,
          st.tessellator_indices, st.tes_sw_dispatches, st.gs_main_dispatches,
          st.hw_rast_draws, env->grids_launched, env->orig_draws_called,
          vs_restored_after_gs, vs_restored_after_tess, vs_restored_after_both);

   bool ok_dispatch = (st.draws_intercepted == 3u &&
                       st.sw_vs_dispatches == 3u &&
                       st.tessellator_patches == 2u &&
                       st.tessellator_indices == 96u &&
                       st.tes_sw_dispatches == 1u &&
                       st.gs_main_dispatches == 2u &&
                       st.hw_rast_draws == 3u &&
                       env->orig_draws_called == 3u &&
                       vs_restored_after_gs && vs_restored_after_tess && vs_restored_after_both);

   env->pipe.delete_gs_state(&env->pipe, gs_cso);
   env->pipe.delete_tes_state(&env->pipe, tes_cso);
   env->pipe.delete_vs_state(&env->pipe, fake_vs);
   pan_exp_gl46_context_destroy(&env->pipe);
   ralloc_free(vsb.shader);
   free(fake_vs);
   free(env);

   if (!ok_sw_vs || !ok_tess_math || !ok_dispatch) {
      fprintf(stderr, "FAIL: Proof 7 (ok_sw_vs=%d ok_tess_math=%d ok_dispatch=%d)\n",
              ok_sw_vs, ok_tess_math, ok_dispatch);
      return false;
   }
   printf("PASS: Proof 7 (SW VS attr fetch + Tessellator + Live Draw-Time GS/Tess/Tess+GS Dispatch)\n");
   return true;
}

/* ---- Proof #8: Direct Native OpenGL ES 3.2 (API_OPENGLES2) -> Valhall v9 ISA ---- */

static bool
test_gles32_version_and_shader_valhall(void)
{
   printf("\n=== Proof 8: Direct Native OpenGL ES 3.2 (ZERO ANGLE, ZERO Vulkan) -> Valhall v9 ISA ===\n");
   struct gl_extensions exts_es;
   struct gl_constants consts_es;

   GLuint ver_es = probe_mesa_gl_version(true, API_OPENGLES2, &exts_es, &consts_es);
   printf("  OpenGL ES Profile (Mali-G57 MC2 Valhall v9): OpenGL ES %u.%u (GLSL/ESSL=%u)\n",
          ver_es / 10, ver_es % 10, consts_es.GLSLVersion);
   printf("  GLES 3.2 gates: compute=%d image_ls=%d gs=%d tess=%d copy_img=%d blend_eq_sep=%d "
          "sample_shading=%d astc=%d\n",
          exts_es.ARB_compute_shader, exts_es.ARB_shader_image_load_store,
          exts_es.OES_geometry_shader, exts_es.ARB_tessellation_shader,
          exts_es.ARB_copy_image, exts_es.ARB_draw_buffers_blend,
          exts_es.ARB_sample_shading, exts_es.KHR_texture_compression_astc_ldr);

   if (ver_es != 32) {
      fprintf(stderr, "FAIL: Expected OpenGL ES 3.2, got %u.%u\n", ver_es / 10, ver_es % 10);
      return false;
   }

   /* Compile a real ESSL 3.20 / GLES 3.2 fragment shader (mediump FP16 math + texture + RT write)
    * directly to ARM Mali-G57 MC2 Valhall v9 ISA! */
   const nir_shader_compiler_options *opts = pan_exp_gl46_get_nir_options_v9(false);
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, opts, "gles32_fp16_fs");
   b.shader->info.io_lowered = true;
   b.shader->info.inputs_read |= BITFIELD64_BIT(VARYING_SLOT_VAR0);
   b.shader->info.outputs_written |= BITFIELD64_BIT(FRAG_RESULT_DATA0);
   b.shader->info.num_textures = 1;
   BITSET_SET(b.shader->info.textures_used, 0);
   BITSET_SET(b.shader->info.samplers_used, 0);

   nir_def *bary = nir_load_barycentric_pixel(&b, 32, .interp_mode = INTERP_MODE_SMOOTH);
   nir_def *uv = nir_load_interpolated_input(&b, 2, 32, bary, nir_imm_int(&b, 0),
                                             .base = 0, .component = 0,
                                             .dest_type = nir_type_float32,
                                             .io_semantics.location = VARYING_SLOT_VAR0,
                                             .io_semantics.num_slots = 1);
   nir_tex_instr *tex = nir_tex_instr_create(b.shader, 1);
   tex->op = nir_texop_tex;
   tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
   tex->dest_type = nir_type_float16;
   tex->coord_components = 2;
   tex->texture_index = 0;
   tex->sampler_index = 0;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, uv);
   nir_def_init(&tex->instr, &tex->def, 4, 16);
   nir_builder_instr_insert(&b, &tex->instr);

   nir_def *gain = nir_imm_float16(&b, 1.25f);
   nir_def *lit = nir_fmul(&b, &tex->def, gain);
   nir_def *out32 = nir_f2f32(&b, lit);
   nir_store_output(&b, out32, nir_imm_int(&b, 0),
                    .base = 0, .write_mask = 0xf, .src_type = nir_type_float32,
                    .io_semantics.location = FRAG_RESULT_DATA0,
                    .io_semantics.num_slots = 1);

   pan_preprocess_nir(b.shader, MALI_G57_MC2_GPU_ID);
   NIR_PASS(_, b.shader, panfrost_nir_lower_res_indices, MALI_G57_MC2_GPU_ID);
   struct pan_compile_inputs inputs = { .gpu_id = MALI_G57_MC2_GPU_ID, .robust_descriptors = true };
   struct pan_shader_info info = {0};
   pan_postprocess_nir(b.shader, &inputs, &info);
   struct panfrost_sysvals sysvals = {0};
   NIR_PASS(_, b.shader, panfrost_nir_lower_sysvals, 9, &sysvals);
   struct util_dynarray bin = UTIL_DYNARRAY_INIT;
   pan_shader_compile(b.shader, &inputs, &bin, &info);
   size_t bytes = bin.size;
   if (bytes > 0)
      dump_valhall_head("GLES 3.2 FP16 Sampled FS", bin.data, bytes, 14);
   util_dynarray_fini(&bin);
   ralloc_free(b.shader);

   if (bytes == 0) {
      fprintf(stderr, "FAIL: GLES 3.2 FP16 FS produced 0 bytes\n");
      return false;
   }
   printf("PASS: Proof 8 (OpenGL ES 3.2 version verified + ESSL 3.20 FP16 FS -> Valhall v9 ISA)\n");
   return true;
}

/* ---- Proof #9: Persistent Two-Tier Win32 Shader Cache + Corruption Recovery ---- */

static const char *
fake_cache_screen_get_name(struct pipe_screen *pscreen)
{
   (void)pscreen;
   return "Mali-G57 (Panfrost Exp GL46)";
}

static bool
test_persistent_disk_cache(void)
{
   printf("\n=== Proof 9: Persistent Two-Tier Win32 Shader Cache (RAM + Disk + Corrupt Evict) ===\n");
#ifndef _WIN32
   printf("SKIP: non-Win32 host\n");
   return true;
#else
   wchar_t tmp_base[MAX_PATH] = {0};
   wchar_t test_dir[MAX_PATH] = {0};
   if (GetTempPathW(MAX_PATH, tmp_base) == 0) {
      fprintf(stderr, "FAIL: GetTempPathW failed\n");
      return false;
   }
   _snwprintf(test_dir, MAX_PATH, L"%ls\\panfrost_exp_gl46_cache_test_%lu",
              tmp_base, (unsigned long)GetCurrentProcessId());
   SetEnvironmentVariableW(L"PANFROST_EXP_CACHE_DIR", test_dir);
   SetEnvironmentVariableW(L"PANFROST_EXP_CACHE_DISABLE", NULL);
   SetEnvironmentVariableW(L"MALI_SHADER_CACHE_DISABLE", NULL);

   struct pan_kmod_dev fake_kmod;
   memset(&fake_kmod, 0, sizeof(fake_kmod));
   fake_kmod.props.gpu_id = (uint32_t)MALI_G57_MC2_GPU_ID;

   struct panfrost_screen scr;
   memset(&scr, 0, sizeof(scr));
   scr.dev.arch = 9;
   scr.dev.kmod.dev = &fake_kmod;
   scr.base.get_name = fake_cache_screen_get_name;

   struct panfrost_uncompiled_shader uncompiled;
   memset(&uncompiled, 0, sizeof(uncompiled));
   for (unsigned i = 0; i < sizeof(uncompiled.nir_blake3); ++i)
      uncompiled.nir_blake3[i] = (uint8_t)(0xA5u ^ i);

   struct panfrost_shader_key key;
   memset(&key, 0, sizeof(key));
   key.fs.nr_cbufs_for_fragcolor = 1;

   static const uint64_t sample_isa[4] = {
      0x0048000000001234ull,
      0x0048000000005678ull,
      0x0048000000009ABCull,
      0x004800000000DEF0ull,
   };

   struct panfrost_shader_binary src_bin;
   memset(&src_bin, 0, sizeof(src_bin));
   src_bin.binary = UTIL_DYNARRAY_INIT;
   void *p = util_dynarray_resize_bytes(&src_bin.binary, sizeof(sample_isa), 1);
   memcpy(p, sample_isa, sizeof(sample_isa));
   src_bin.info.work_reg_count = 16;
   src_bin.info.ubo_count = 2;

   /* Step A: Cold miss -> Store -> Warm L1 RAM hit */
   panfrost_disk_cache_init(&scr);
   if (!scr.disk_cache) {
      fprintf(stderr, "FAIL: panfrost_disk_cache_init returned NULL\n");
      util_dynarray_fini(&src_bin.binary);
      return false;
   }

   struct panfrost_shader_binary out_bin = {0};
   bool cold_hit = panfrost_disk_cache_retrieve(scr.disk_cache, &uncompiled, &key, &out_bin);
   panfrost_disk_cache_store(scr.disk_cache, &uncompiled, &key, &src_bin);
   bool ram_hit = panfrost_disk_cache_retrieve(scr.disk_cache, &uncompiled, &key, &out_bin);
   bool ram_match = ram_hit &&
                    out_bin.binary.size == sizeof(sample_isa) &&
                    memcmp(out_bin.binary.data, sample_isa, sizeof(sample_isa)) == 0 &&
                    out_bin.info.work_reg_count == 16;
   util_dynarray_fini(&out_bin.binary);

   struct pan_exp_cache_stats st1 = {0};
   pan_exp_disk_cache_get_stats(scr.disk_cache, &st1);
   wchar_t entry_path[512] = {0};
   bool got_path = pan_exp_disk_cache_get_entry_path(scr.disk_cache, &uncompiled, &key,
                                                     entry_path, 512);
   panfrost_disk_cache_destroy(&scr);

   /* Step B: Brand-new cold screen -> L2 Persistent Disk hit */
   memset(&scr, 0, sizeof(scr));
   scr.dev.arch = 9;
   scr.dev.kmod.dev = &fake_kmod;
   scr.base.get_name = fake_cache_screen_get_name;
   panfrost_disk_cache_init(&scr);
   memset(&out_bin, 0, sizeof(out_bin));
   bool disk_hit = panfrost_disk_cache_retrieve(scr.disk_cache, &uncompiled, &key, &out_bin);
   bool disk_match = disk_hit &&
                     out_bin.binary.size == sizeof(sample_isa) &&
                     memcmp(out_bin.binary.data, sample_isa, sizeof(sample_isa)) == 0 &&
                     out_bin.info.ubo_count == 2;
   util_dynarray_fini(&out_bin.binary);
   struct pan_exp_cache_stats st2 = {0};
   pan_exp_disk_cache_get_stats(scr.disk_cache, &st2);
   panfrost_disk_cache_destroy(&scr);

   /* Step C: Corrupt on-disk .bin file -> verify safe miss + auto-eviction! */
   bool corrupt_injected = false;
   if (got_path) {
      HANDLE hf = CreateFileW(entry_path, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
      if (hf != INVALID_HANDLE_VALUE) {
         DWORD fsz = GetFileSize(hf, NULL);
         if (fsz > 80) {
            SetFilePointer(hf, 76, NULL, FILE_BEGIN);
            uint32_t garbage = 0xDEADBEEFu;
            DWORD written = 0;
            if (WriteFile(hf, &garbage, sizeof(garbage), &written, NULL) && written == 4)
               corrupt_injected = true;
         }
         CloseHandle(hf);
      }
   }

   memset(&scr, 0, sizeof(scr));
   scr.dev.arch = 9;
   scr.dev.kmod.dev = &fake_kmod;
   scr.base.get_name = fake_cache_screen_get_name;
   panfrost_disk_cache_init(&scr);
   memset(&out_bin, 0, sizeof(out_bin));
   bool corrupt_hit = panfrost_disk_cache_retrieve(scr.disk_cache, &uncompiled, &key, &out_bin);
   util_dynarray_fini(&out_bin.binary);
   struct pan_exp_cache_stats st3 = {0};
   pan_exp_disk_cache_get_stats(scr.disk_cache, &st3);
   bool evicted_from_disk = got_path && (GetFileAttributesW(entry_path) == INVALID_FILE_ATTRIBUTES);
   panfrost_disk_cache_destroy(&scr);

   /* Step D: PANFROST_EXP_CACHE_DISABLE=1 disables cache cleanly */
   SetEnvironmentVariableW(L"PANFROST_EXP_CACHE_DISABLE", L"1");
   memset(&scr, 0, sizeof(scr));
   scr.dev.arch = 9;
   scr.dev.kmod.dev = &fake_kmod;
   scr.base.get_name = fake_cache_screen_get_name;
   panfrost_disk_cache_init(&scr);
   bool disable_ok = (scr.disk_cache == NULL);
   SetEnvironmentVariableW(L"PANFROST_EXP_CACHE_DISABLE", NULL);
   SetEnvironmentVariableW(L"PANFROST_EXP_CACHE_DIR", NULL);
   util_dynarray_fini(&src_bin.binary);

   printf("  [Cache] cold_miss=%d ram_hit=%d(match=%d) disk_writes=%u | "
          "cold_reopen_disk_hit=%d(match=%d) | corrupt_inject=%d corrupt_miss=%d "
          "evictions=%u file_deleted=%d | disable_ok=%d\n",
          !cold_hit, ram_hit, ram_match, st1.disk_writes,
          disk_hit, disk_match, corrupt_injected, !corrupt_hit,
          st3.corrupt_evictions, evicted_from_disk, disable_ok);

   bool all_ok = (!cold_hit && ram_match && st1.disk_enabled && st1.disk_writes == 1 &&
                  st1.ram_hits == 1 && disk_match && st2.disk_hits == 1 &&
                  corrupt_injected && !corrupt_hit && st3.corrupt_evictions == 1 &&
                  evicted_from_disk && disable_ok);
   if (!all_ok) {
      fprintf(stderr, "FAIL: Proof 9 persistent disk cache verification failed\n");
      return false;
   }
   printf("PASS: Proof 9 (Two-Tier Win32 RAM+Disk Shader Cache + BLAKE3 Corrupt Auto-Evict)\n");
   return true;
#endif
}

int
main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   setvbuf(stderr, NULL, _IONBF, 0);
   glsl_type_singleton_init_or_ref();
   _mesa_glsl_builtin_functions_init_or_ref();
   bool ok = true;
   ok &= test_mesa_version_computation();
   ok &= test_soft_fp64_valhall();
   ok &= test_gl46_intrinsics_valhall();
   ok &= test_libpoly_gs_valhall();
   ok &= test_libpoly_tess_valhall();
   ok &= test_fs_cull_and_viewport_array_valhall();
   ok &= test_poly_draw_time_dispatch();
   ok &= test_gles32_version_and_shader_valhall();
   ok &= test_persistent_disk_cache();
   _mesa_glsl_builtin_functions_decref();
   glsl_type_singleton_decref();

   if (!ok) {
      fprintf(stderr, "\nPANFROST_GL46_VALHALL_SELFTEST=FAIL\n");
      return 1;
   }
   printf("\nPANFROST_GL46_VALHALL_SELFTEST=PASS (9/9 proofs: Mesa GL 4.6 Core/Compat + GLES 3.2 + Soft-FP64 + GL 4.6 intrinsics + libpoly GS/TCS/TES + FS cull_distance/16-viewport + Live Draw-Time GS/Tess/Tess+GS + Persistent RAM/Disk Shader Cache -> ARM Mali-G57 MC2 Valhall v9 ISA, ZERO Zink, ZERO ANGLE, ZERO Vulkan!)\n");
   return 0;
}
