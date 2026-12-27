/*
 * Direct Native Panfrost OpenCL 3.0 SPIR-V -> NIR -> Valhall v9 Compiler
 * ZERO Vulkan / ZERO PanVK / ZERO clvk
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PANCL_SPIRV_H
#define PANCL_SPIRV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nir_shader;
struct nir_shader_compiler_options;

#define PANCL_MAX_KERNEL_ARGS     64
#define PANCL_MAX_KERNELS         64
#define PANCL_MAX_NAME_LEN        128
#define PANCL_MAX_INLINE_SAMPLERS 16

typedef enum pancl_arg_kind {
   PANCL_ARG_VALUE = 0,
   PANCL_ARG_GLOBAL_PTR,
   PANCL_ARG_CONSTANT_PTR,
   PANCL_ARG_LOCAL_PTR,
   PANCL_ARG_SAMPLER,
   PANCL_ARG_IMAGE,
} pancl_arg_kind;

typedef struct pancl_arg_desc {
   char name[PANCL_MAX_NAME_LEN];
   pancl_arg_kind kind;
   uint32_t size;           /* byte size in kernel input buffer (8 for 64-bit ptr) */
   uint32_t align;
   uint32_t ubo_offset;     /* byte offset in UBO 0 assigned by NIR lowering */
   uint32_t binding;        /* texture / shader_image / sampler slot (UINT32_MAX if unused) */
   bool image_is_read_only; /* true => PAN_TABLE_TEXTURE (sampler_view), false => PAN_TABLE_IMAGE */
   uint32_t off_image_format; /* UBO 0 offset for get_image_channel_data_type() or UINT32_MAX */
   uint32_t off_image_order;  /* UBO 0 offset for get_image_channel_order() or UINT32_MAX */
   bool dead;
} pancl_arg_desc;

typedef struct pancl_inline_sampler_desc {
   uint32_t binding;
   uint32_t addressing_mode;        /* SPIR-V SpvSamplerAddressingMode */
   uint32_t normalized_coordinates; /* 0 = unnormalized, 1 = normalized */
   uint32_t filter_mode;            /* SPIR-V SpvSamplerFilterMode (0=Nearest, 1=Linear) */
} pancl_inline_sampler_desc;

typedef struct pancl_kernel_meta {
   char name[PANCL_MAX_NAME_LEN];
   uint32_t num_args;
   pancl_arg_desc args[PANCL_MAX_KERNEL_ARGS];

   /* Internal OpenCL sysval offsets inside UBO 0 (UINT32_MAX if unused). */
   uint32_t off_base_global_id;
   uint32_t off_global_size;
   uint32_t off_base_wg_id;
   uint32_t off_num_wgs;
   uint32_t off_work_dim;

   uint32_t input_ubo_size;
   uint32_t static_shared_size;
   uint32_t local_size[3]; /* compile-time reqd_work_group_size or 0 */

   /* Image & sampler descriptor table counts (Valhall v9 compute) */
   uint32_t num_rd_images;
   uint32_t num_wr_images;
   uint32_t num_samplers;
   uint32_t num_inline_samplers;
   pancl_inline_sampler_desc inline_samplers[PANCL_MAX_INLINE_SAMPLERS];
} pancl_kernel_meta;

typedef struct pancl_spirv_module_info {
   uint32_t num_kernels;
   pancl_kernel_meta kernels[PANCL_MAX_KERNELS];
} pancl_spirv_module_info;

/* Parse OpenCL SPIR-V binary and extract kernel entry points & argument metadata. */
bool
pancl_spirv_inspect(const uint32_t *words, size_t word_count,
                    pancl_spirv_module_info *out_info,
                    char *err_log, size_t err_log_cap);

/* Convert a named OpenCL SPIR-V kernel directly into Panfrost-ready NIR.
 * Populates meta->args[i].ubo_offset, sysval offsets, input_ubo_size, and
 * static_shared_size. Returns owned nir_shader* or NULL on failure. */
struct nir_shader *
pancl_spirv_compile_to_nir(const uint32_t *words, size_t word_count,
                           pancl_kernel_meta *meta,
                           const struct nir_shader_compiler_options *nir_options,
                           unsigned address_bits,
                           char *err_log, size_t err_log_cap);

typedef struct pancl_valhall_compile_stats {
   uint32_t code_bytes;
   uint32_t work_reg_count;
   uint32_t tls_size;
   uint32_t wls_size;
   uint32_t ubo_count;
   uint32_t fau_count;
   uint32_t texture_count;
   uint32_t image_count;
   uint32_t sampler_count;
   bool allow_merging_workgroups;
} pancl_valhall_compile_stats;

/* Offline/direct Valhall v9 ISA compilation helper (default gpu_id = 0x90930010, Mali-G57 MC2).
 * Consumes `nir` (clones internally or compiles in place; caller frees `nir`).
 * Writes compiled machine code into `out_code` (up to `out_code_cap` bytes). */
bool
pancl_compile_nir_to_valhall(struct nir_shader *nir,
                             uint64_t gpu_id,
                             uint8_t *out_code, size_t out_code_cap,
                             pancl_valhall_compile_stats *out_stats,
                             char *err_log, size_t err_log_cap);

#ifdef __cplusplus
}
#endif

#endif /* PANCL_SPIRV_H */
