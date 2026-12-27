/*
 * RennsProject Direct Native Panfrost OpenCL 3.0 ICD ("PanCL")
 *
 * ZERO Vulkan (`vulkan-1.dll` is NEVER loaded)
 * ZERO PanVK
 * ZERO clvk
 *
 * Execution chain:
 *   OpenCL App -> OpenCL.dll -> PanCL ICD
 *              -> OpenCL SPIR-V -> Mesa spirv_to_nir (NIR_SPIRV_OPENCL)
 *              -> Panfrost Gallium Compute (`bifrost_compile_shader_nir` -> Valhall v9 ISA)
 *              -> `panfrost_set_global_binding` (direct 64-bit Mali GPU VAs in UBO 0)
 *              -> `panfrost_launch_grid` (Valhall v9 JM COMPUTE_JOB)
 *              -> `mali_drm_open_wddm()` -> RennsProject_arm_mali.sys (WDDM 2.9 KMD)
 *              -> ARM Mali-G57 MC2 Silicon
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define CL_TARGET_OPENCL_VERSION 300
#define CL_USE_DEPRECATED_OPENCL_1_2_APIS
#include <CL/cl.h>
#include <CL/cl_icd.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pancl_spirv.h"
#include "pancl_disk_cache.h"
#ifdef PANCL_HAS_OPENCL_C_FRONTEND
#include "pancl_opencl_c.h"
#endif

#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/driconf.h"
#include "util/format/u_format.h"
#include "util/half_float.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/u_inlines.h"
#include "util/u_sampler.h"
#include "panfrost/pan_public.h"
#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/spirv/spirv.h"

struct renderonly_scanout;
struct renderonly;

void
renderonly_scanout_destroy(struct renderonly_scanout *scanout,
                           struct renderonly *ro)
{
   (void)scanout;
   (void)ro;
}

#ifdef __cplusplus
extern "C" {
#endif
int __cdecl mali_drm_open_wddm(void);
void __cdecl mali_drm_drain_wddm(void);
#ifdef __cplusplus
}
#endif

static const driOptionDescription pancl_panfrost_options[] = {
#include "panfrost/driinfo_panfrost.h"
};

/* --- ICD-Compliant Handle Definitions (offset 0 MUST be cl_icd_dispatch*) --- */

static cl_icd_dispatch g_dispatch;

struct _cl_platform_id {
   const cl_icd_dispatch *dispatch;
   bool initialized;
};

struct _cl_device_id {
   const cl_icd_dispatch *dispatch;
   struct pipe_screen *screen;
   char name[128];
   cl_uint max_compute_units;
   size_t max_work_group_size;
   size_t max_work_item_sizes[3];
   cl_ulong global_mem_size;
   cl_ulong max_mem_alloc_size;
   cl_ulong local_mem_size;
   cl_uint address_bits;
   cl_uint clock_mhz;
   cl_uint subgroup_size;
};

struct _cl_context {
   const cl_icd_dispatch *dispatch;
   LONG refcnt;
   struct _cl_device_id *dev;
};

struct _cl_command_queue {
   const cl_icd_dispatch *dispatch;
   LONG refcnt;
   struct _cl_context *ctx;
   struct _cl_device_id *dev;
   struct pipe_context *pipe;
   CRITICAL_SECTION lock;
   cl_command_queue_properties props;
};

typedef struct pancl_map_entry {
   void *mapped_ptr;
   struct pipe_transfer *xfer;
   struct _cl_command_queue *queue;
   bool is_texture;
} pancl_map_entry;

struct _cl_sampler {
   const cl_icd_dispatch *dispatch;
   LONG refcnt;
   struct _cl_context *ctx;
   cl_bool normalized_coords;
   cl_addressing_mode addressing_mode;
   cl_filter_mode filter_mode;
};

struct _cl_mem {
   const cl_icd_dispatch *dispatch;
   LONG refcnt;
   struct _cl_context *ctx;
   struct pipe_resource *res;
   cl_mem_object_type mem_type;
   size_t size;
   size_t offset;
   cl_mem_flags flags;
   void *host_ptr;
   struct _cl_mem *parent;
   cl_image_format image_format;
   cl_image_desc image_desc;
   enum pipe_format pipe_fmt;
   size_t element_size;
   size_t row_pitch;
   size_t slice_pitch;
   CRITICAL_SECTION map_lock;
   pancl_map_entry *maps;
   size_t num_maps;
   size_t cap_maps;
};

struct _cl_program {
   const cl_icd_dispatch *dispatch;
   LONG refcnt;
   struct _cl_context *ctx;
   uint32_t *spirv_words;
   size_t spirv_word_count;
   char *source_text;
   char *build_options;
   cl_build_status build_status;
   char build_log[2048];
   pancl_spirv_module_info mod_info;
   bool has_spirv;
   bool created_from_il;
};

typedef struct pancl_bound_arg {
   bool is_set;
   bool is_mem;
   bool is_image;
   bool is_sampler;
   bool is_local;
   struct _cl_mem *mem;
   struct _cl_sampler *sampler;
   size_t local_bytes;
   uint8_t value[64];
   size_t value_size;
} pancl_bound_arg;

typedef struct pancl_kernel_cso_entry {
   struct _cl_command_queue *queue;
   struct pipe_context *pipe;
   void *cso;
} pancl_kernel_cso_entry;

struct _cl_kernel {
   const cl_icd_dispatch *dispatch;
   LONG refcnt;
   struct _cl_program *prog;
   pancl_kernel_meta meta;
   struct nir_shader *nir;
   CRITICAL_SECTION cso_lock;
   pancl_kernel_cso_entry *csos;
   size_t num_csos;
   size_t cap_csos;
   pancl_bound_arg args[PANCL_MAX_KERNEL_ARGS];
};

struct _cl_event {
   const cl_icd_dispatch *dispatch;
   LONG refcnt;
   struct _cl_context *ctx;
   struct _cl_command_queue *queue;
   cl_command_type cmd_type;
   cl_int status;
   struct pipe_fence_handle *fence;
};

static struct _cl_platform_id g_platform = { &g_dispatch, false };
static struct _cl_device_id g_device = { &g_dispatch };
static INIT_ONCE g_init_once = INIT_ONCE_STATIC_INIT;
static bool g_device_ready = false;

static cl_int
pancl_copy_info(const void *src, size_t src_size,
                size_t dst_size, void *dst, size_t *ret_size)
{
   if (ret_size)
      *ret_size = src_size;
   if (dst) {
      if (dst_size < src_size)
         return CL_INVALID_VALUE;
      memcpy(dst, src, src_size);
   }
   return CL_SUCCESS;
}

static cl_int
pancl_copy_str(const char *str, size_t dst_size, void *dst, size_t *ret_size)
{
   return pancl_copy_info(str, strlen(str) + 1, dst_size, dst, ret_size);
}

static BOOL CALLBACK
pancl_init_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
   (void)once; (void)param; (void)ctx;
   glsl_type_singleton_init_or_ref();
   g_platform.dispatch = &g_dispatch;
   g_platform.initialized = true;
   g_device.dispatch = &g_dispatch;

   int fd = mali_drm_open_wddm();
   if (fd < 0)
      return TRUE;

   driOptionCache info = {0};
   driOptionCache values = {0};
   struct pipe_screen_config cfg = { .options = &values, .options_info = &info };
   driParseOptionInfo(&info, pancl_panfrost_options, ARRAY_SIZE(pancl_panfrost_options));
   struct pipe_screen *screen = panfrost_create_screen(fd, &cfg, NULL);
   driDestroyOptionCache(&values);
   driDestroyOptionInfo(&info);
   if (!screen)
      return TRUE;

   g_device.screen = screen;
   snprintf(g_device.name, sizeof(g_device.name), "%s (PanCL Direct)",
            screen->get_name ? screen->get_name(screen) : "ARM Mali-G57 MC2");
   g_device.max_compute_units = screen->compute_caps.max_compute_units ? screen->compute_caps.max_compute_units : 2;
   g_device.max_work_group_size = screen->compute_caps.max_threads_per_block ? screen->compute_caps.max_threads_per_block : 256;
   g_device.max_work_item_sizes[0] = screen->compute_caps.max_block_size[0] ? screen->compute_caps.max_block_size[0] : 256;
   g_device.max_work_item_sizes[1] = screen->compute_caps.max_block_size[1] ? screen->compute_caps.max_block_size[1] : 256;
   g_device.max_work_item_sizes[2] = screen->compute_caps.max_block_size[2] ? screen->compute_caps.max_block_size[2] : 256;
   g_device.global_mem_size = screen->compute_caps.max_global_size ? screen->compute_caps.max_global_size : (1024ull * 1024ull * 1024ull);
   g_device.max_mem_alloc_size = screen->compute_caps.max_mem_alloc_size ? screen->compute_caps.max_mem_alloc_size : (512ull * 1024ull * 1024ull);
   g_device.local_mem_size = screen->compute_caps.max_local_size ? screen->compute_caps.max_local_size : 32768;
   g_device.address_bits = screen->compute_caps.address_bits ? screen->compute_caps.address_bits : 64;
   g_device.clock_mhz = 990;
   g_device.subgroup_size = screen->compute_caps.subgroup_sizes ? screen->compute_caps.subgroup_sizes : 16;
   g_device_ready = true;
   return TRUE;
}

static void
pancl_ensure_init(void)
{
   InitOnceExecuteOnce(&g_init_once, pancl_init_once_cb, NULL, NULL);
}

/* --- Platform & Device APIs --- */

static cl_int CL_API_CALL
pancl_GetPlatformIDs(cl_uint num_entries, cl_platform_id *platforms, cl_uint *num_platforms)
{
   pancl_ensure_init();
   if ((platforms && num_entries == 0) || (!platforms && !num_platforms))
      return CL_INVALID_VALUE;
   const cl_uint count = g_device_ready ? 1u : 0u;
   if (num_platforms)
      *num_platforms = count;
   if (platforms && count > 0)
      platforms[0] = &g_platform;
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_GetPlatformInfo(cl_platform_id platform, cl_platform_info param_name,
                      size_t param_value_size, void *param_value, size_t *param_value_size_ret)
{
   pancl_ensure_init();
   if (platform && platform != &g_platform)
      return CL_INVALID_PLATFORM;
   switch (param_name) {
   case CL_PLATFORM_PROFILE:
      return pancl_copy_str("FULL_PROFILE", param_value_size, param_value, param_value_size_ret);
   case CL_PLATFORM_VERSION:
      return pancl_copy_str("OpenCL 3.0 RennsProject PanCL Direct (Zero-Vulkan)", param_value_size, param_value, param_value_size_ret);
   case CL_PLATFORM_NUMERIC_VERSION: {
      cl_version v = CL_MAKE_VERSION(3, 0, 0);
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_PLATFORM_NAME:
      return pancl_copy_str("RennsProject PanCL Direct (ARM Mali Valhall)", param_value_size, param_value, param_value_size_ret);
   case CL_PLATFORM_VENDOR:
      return pancl_copy_str("RennsProject", param_value_size, param_value, param_value_size_ret);
   case CL_PLATFORM_EXTENSIONS:
      return pancl_copy_str("cl_khr_icd cl_khr_il_program", param_value_size, param_value, param_value_size_ret);
   case CL_PLATFORM_ICD_SUFFIX_KHR:
      return pancl_copy_str("PANCL", param_value_size, param_value, param_value_size_ret);
   default:
      return CL_INVALID_VALUE;
   }
}

static cl_int CL_API_CALL
pancl_GetDeviceIDs(cl_platform_id platform, cl_device_type device_type,
                   cl_uint num_entries, cl_device_id *devices, cl_uint *num_devices)
{
   pancl_ensure_init();
   if (platform && platform != &g_platform)
      return CL_INVALID_PLATFORM;
   if ((devices && num_entries == 0) || (!devices && !num_devices))
      return CL_INVALID_VALUE;
   if (!g_device_ready || !(device_type & (CL_DEVICE_TYPE_GPU | CL_DEVICE_TYPE_DEFAULT | CL_DEVICE_TYPE_ALL))) {
      if (num_devices) *num_devices = 0;
      return CL_DEVICE_NOT_FOUND;
   }
   if (num_devices) *num_devices = 1;
   if (devices) devices[0] = &g_device;
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_GetDeviceInfo(cl_device_id device, cl_device_info param_name,
                    size_t param_value_size, void *param_value, size_t *param_value_size_ret)
{
   pancl_ensure_init();
   if (device != &g_device || !g_device_ready)
      return CL_INVALID_DEVICE;

   switch (param_name) {
   case CL_DEVICE_TYPE: {
      cl_device_type t = CL_DEVICE_TYPE_GPU;
      return pancl_copy_info(&t, sizeof(t), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_VENDOR_ID: {
      cl_uint v = 0x13B5; /* ARM */
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MAX_COMPUTE_UNITS:
      return pancl_copy_info(&g_device.max_compute_units, sizeof(cl_uint), param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_MAX_WORK_ITEM_DIMENSIONS: {
      cl_uint d = 3;
      return pancl_copy_info(&d, sizeof(d), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MAX_WORK_ITEM_SIZES:
      return pancl_copy_info(g_device.max_work_item_sizes, sizeof(g_device.max_work_item_sizes), param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_MAX_WORK_GROUP_SIZE:
      return pancl_copy_info(&g_device.max_work_group_size, sizeof(size_t), param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_MAX_CLOCK_FREQUENCY:
      return pancl_copy_info(&g_device.clock_mhz, sizeof(cl_uint), param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_ADDRESS_BITS:
      return pancl_copy_info(&g_device.address_bits, sizeof(cl_uint), param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_MAX_MEM_ALLOC_SIZE:
      return pancl_copy_info(&g_device.max_mem_alloc_size, sizeof(cl_ulong), param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_GLOBAL_MEM_SIZE:
      return pancl_copy_info(&g_device.global_mem_size, sizeof(cl_ulong), param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_LOCAL_MEM_SIZE:
      return pancl_copy_info(&g_device.local_mem_size, sizeof(cl_ulong), param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_LOCAL_MEM_TYPE: {
      cl_device_local_mem_type t = CL_LOCAL;
      return pancl_copy_info(&t, sizeof(t), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_HOST_UNIFIED_MEMORY: {
      cl_bool b = CL_TRUE;
      return pancl_copy_info(&b, sizeof(b), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_ENDIAN_LITTLE:
   case CL_DEVICE_AVAILABLE: {
      cl_bool b = CL_TRUE;
      return pancl_copy_info(&b, sizeof(b), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_COMPILER_AVAILABLE:
   case CL_DEVICE_LINKER_AVAILABLE: {
#ifdef PANCL_HAS_OPENCL_C_FRONTEND
      cl_bool b = CL_TRUE;
#else
      cl_bool b = CL_FALSE;
#endif
      return pancl_copy_info(&b, sizeof(b), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_IMAGE_SUPPORT: {
      cl_bool b = CL_TRUE;
      return pancl_copy_info(&b, sizeof(b), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MAX_READ_IMAGE_ARGS: {
      cl_uint v = 16;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MAX_WRITE_IMAGE_ARGS:
   case CL_DEVICE_MAX_READ_WRITE_IMAGE_ARGS: {
      cl_uint v = 8;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MAX_SAMPLERS: {
      cl_uint v = 16;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_IMAGE2D_MAX_WIDTH:
   case CL_DEVICE_IMAGE2D_MAX_HEIGHT: {
      size_t v = 16384;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_IMAGE3D_MAX_WIDTH:
   case CL_DEVICE_IMAGE3D_MAX_HEIGHT:
   case CL_DEVICE_IMAGE3D_MAX_DEPTH: {
      size_t v = 2048;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_IMAGE_MAX_BUFFER_SIZE: {
      size_t v = 65536;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_IMAGE_MAX_ARRAY_SIZE: {
      size_t v = 2048;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_IMAGE_PITCH_ALIGNMENT:
   case CL_DEVICE_IMAGE_BASE_ADDRESS_ALIGNMENT: {
      cl_uint v = 64;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MEM_BASE_ADDR_ALIGN: {
      cl_uint v = 1024;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MAX_PARAMETER_SIZE: {
      size_t v = 1024;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_NAME:
      return pancl_copy_str(g_device.name, param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_VENDOR:
      return pancl_copy_str("ARM / RennsProject", param_value_size, param_value, param_value_size_ret);
   case CL_DRIVER_VERSION:
      return pancl_copy_str("0.1.0-pancl-direct", param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_PROFILE:
      return pancl_copy_str("FULL_PROFILE", param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_VERSION:
      return pancl_copy_str("OpenCL 3.0 PanCL Direct (Valhall v9)", param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_OPENCL_C_VERSION:
      return pancl_copy_str("OpenCL C 1.2 ", param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_OPENCL_C_ALL_VERSIONS: {
      static const cl_name_version vers[] = {
         { CL_MAKE_VERSION(1, 0, 0), "OpenCL C" },
         { CL_MAKE_VERSION(1, 1, 0), "OpenCL C" },
         { CL_MAKE_VERSION(1, 2, 0), "OpenCL C" },
         { CL_MAKE_VERSION(3, 0, 0), "OpenCL C" },
      };
      return pancl_copy_info(vers, sizeof(vers), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_OPENCL_C_FEATURES: {
      static const cl_name_version feats[] = {
         { CL_MAKE_VERSION(3, 0, 0), "__opencl_c_int64" },
         { CL_MAKE_VERSION(3, 0, 0), "__opencl_c_images" },
         { CL_MAKE_VERSION(3, 0, 0), "__opencl_c_read_write_images" },
         { CL_MAKE_VERSION(3, 0, 0), "__opencl_c_3d_image_writes" },
         { CL_MAKE_VERSION(3, 0, 0), "__opencl_c_atomic_order_acq_rel" },
         { CL_MAKE_VERSION(3, 0, 0), "__opencl_c_atomic_scope_device" },
         { CL_MAKE_VERSION(3, 0, 0), "__opencl_c_subgroups" },
      };
      return pancl_copy_info(feats, sizeof(feats), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_IL_VERSION:
      return pancl_copy_str("SPIR-V_1.0 SPIR-V_1.2 SPIR-V_1.4 SPIR-V_1.5", param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_EXTENSIONS:
      return pancl_copy_str("cl_khr_il_program cl_khr_3d_image_writes cl_khr_global_int32_base_atomics cl_khr_global_int32_extended_atomics cl_khr_local_int32_base_atomics cl_khr_local_int32_extended_atomics cl_khr_byte_addressable_store",
                            param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_PLATFORM: {
      cl_platform_id p = &g_platform;
      return pancl_copy_info(&p, sizeof(p), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_NUMERIC_VERSION: {
      cl_version v = CL_MAKE_VERSION(3, 0, 0);
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MAX_CONSTANT_BUFFER_SIZE: {
      cl_ulong v = 65536;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MAX_CONSTANT_ARGS: {
      cl_uint v = 8;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_SINGLE_FP_CONFIG: {
      cl_device_fp_config v = CL_FP_DENORM | CL_FP_INF_NAN | CL_FP_ROUND_TO_NEAREST |
                              CL_FP_ROUND_TO_ZERO | CL_FP_ROUND_TO_INF | CL_FP_FMA;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_DOUBLE_FP_CONFIG: {
      cl_device_fp_config v = 0; /* Honest: no OpenCL FP64 on Mali-G57 Valhall */
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_GLOBAL_MEM_CACHE_TYPE: {
      cl_device_mem_cache_type v = CL_READ_WRITE_CACHE;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_GLOBAL_MEM_CACHELINE_SIZE: {
      cl_uint v = 64;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_GLOBAL_MEM_CACHE_SIZE: {
      cl_ulong v = 262144;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_PREFERRED_VECTOR_WIDTH_CHAR:
   case CL_DEVICE_NATIVE_VECTOR_WIDTH_CHAR: {
      cl_uint v = 16;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_PREFERRED_VECTOR_WIDTH_SHORT:
   case CL_DEVICE_NATIVE_VECTOR_WIDTH_SHORT:
   case CL_DEVICE_PREFERRED_VECTOR_WIDTH_HALF:
   case CL_DEVICE_NATIVE_VECTOR_WIDTH_HALF: {
      cl_uint v = 8;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_PREFERRED_VECTOR_WIDTH_INT:
   case CL_DEVICE_NATIVE_VECTOR_WIDTH_INT:
   case CL_DEVICE_PREFERRED_VECTOR_WIDTH_FLOAT:
   case CL_DEVICE_NATIVE_VECTOR_WIDTH_FLOAT: {
      cl_uint v = 4;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_PREFERRED_VECTOR_WIDTH_LONG:
   case CL_DEVICE_NATIVE_VECTOR_WIDTH_LONG: {
      cl_uint v = 2;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_PREFERRED_VECTOR_WIDTH_DOUBLE:
   case CL_DEVICE_NATIVE_VECTOR_WIDTH_DOUBLE: {
      cl_uint v = 0;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_EXECUTION_CAPABILITIES: {
      cl_device_exec_capabilities v = CL_EXEC_KERNEL;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_QUEUE_ON_HOST_PROPERTIES: {
      cl_command_queue_properties v = CL_QUEUE_PROFILING_ENABLE;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_QUEUE_ON_DEVICE_PROPERTIES: {
      cl_command_queue_properties v = 0;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_PROFILING_TIMER_RESOLUTION: {
      size_t v = 39; /* ~26 MHz ARM/Mali generic timer (~38.46 ns/tick) */
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MIN_DATA_TYPE_ALIGN_SIZE: {
      cl_uint v = 128;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_ERROR_CORRECTION_SUPPORT:
   case CL_DEVICE_PIPE_SUPPORT:
   case CL_DEVICE_NON_UNIFORM_WORK_GROUP_SUPPORT:
   case CL_DEVICE_WORK_GROUP_COLLECTIVE_FUNCTIONS_SUPPORT:
   case CL_DEVICE_SUB_GROUP_INDEPENDENT_FORWARD_PROGRESS:
   case CL_DEVICE_PREFERRED_INTEROP_USER_SYNC: {
      cl_bool b = CL_FALSE;
      return pancl_copy_info(&b, sizeof(b), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_GENERIC_ADDRESS_SPACE_SUPPORT: {
      cl_bool b = CL_TRUE;
      return pancl_copy_info(&b, sizeof(b), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_ATOMIC_MEMORY_CAPABILITIES: {
      cl_device_atomic_capabilities v = CL_DEVICE_ATOMIC_ORDER_RELAXED |
                                        CL_DEVICE_ATOMIC_ORDER_ACQ_REL |
                                        CL_DEVICE_ATOMIC_SCOPE_WORK_GROUP |
                                        CL_DEVICE_ATOMIC_SCOPE_DEVICE;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_ATOMIC_FENCE_CAPABILITIES: {
      cl_device_atomic_capabilities v = CL_DEVICE_ATOMIC_ORDER_RELAXED |
                                        CL_DEVICE_ATOMIC_ORDER_ACQ_REL |
                                        CL_DEVICE_ATOMIC_SCOPE_WORK_ITEM |
                                        CL_DEVICE_ATOMIC_SCOPE_WORK_GROUP |
                                        CL_DEVICE_ATOMIC_SCOPE_DEVICE;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_SVM_CAPABILITIES: {
      cl_device_svm_capabilities v = 0;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_MAX_NUM_SUB_GROUPS: {
      cl_uint v = (cl_uint)(g_device.max_work_group_size / (g_device.subgroup_size ? g_device.subgroup_size : 16));
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_BUILT_IN_KERNELS:
      return pancl_copy_str("", param_value_size, param_value, param_value_size_ret);
   case CL_DEVICE_REFERENCE_COUNT: {
      cl_uint v = 1;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   case CL_DEVICE_PARTITION_MAX_SUB_DEVICES:
   case CL_DEVICE_MAX_ON_DEVICE_QUEUES:
   case CL_DEVICE_MAX_ON_DEVICE_EVENTS:
   case CL_DEVICE_MAX_PIPE_ARGS:
   case CL_DEVICE_PRINTF_BUFFER_SIZE: {
      cl_uint v = 0;
      return pancl_copy_info(&v, sizeof(v), param_value_size, param_value, param_value_size_ret);
   }
   default:
      return CL_INVALID_VALUE;
   }
}

/* --- Context & Command Queue --- */

static cl_context CL_API_CALL
pancl_CreateContext(const cl_context_properties *props, cl_uint num_devices,
                    const cl_device_id *devices,
                    void (CL_CALLBACK *pfn_notify)(const char *, const void *, size_t, void *),
                    void *user_data, cl_int *errcode_ret)
{
   (void)props; (void)pfn_notify; (void)user_data;
   pancl_ensure_init();
   if (!g_device_ready || num_devices == 0 || !devices || devices[0] != &g_device) {
      if (errcode_ret) *errcode_ret = CL_INVALID_DEVICE;
      return NULL;
   }
   struct _cl_context *ctx = (struct _cl_context *)calloc(1, sizeof(*ctx));
   if (!ctx) {
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   ctx->dispatch = &g_dispatch;
   ctx->refcnt = 1;
   ctx->dev = &g_device;
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return ctx;
}

static cl_context CL_API_CALL
pancl_CreateContextFromType(const cl_context_properties *props, cl_device_type device_type,
                            void (CL_CALLBACK *pfn_notify)(const char *, const void *, size_t, void *),
                            void *user_data, cl_int *errcode_ret)
{
   cl_device_id dev = NULL;
   cl_int err = pancl_GetDeviceIDs(&g_platform, device_type, 1, &dev, NULL);
   if (err != CL_SUCCESS) {
      if (errcode_ret) *errcode_ret = err;
      return NULL;
   }
   return pancl_CreateContext(props, 1, &dev, pfn_notify, user_data, errcode_ret);
}

static cl_int CL_API_CALL pancl_RetainContext(cl_context c)
{
   if (!c) return CL_INVALID_CONTEXT;
   InterlockedIncrement(&c->refcnt);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL pancl_ReleaseContext(cl_context c)
{
   if (!c) return CL_INVALID_CONTEXT;
   if (InterlockedDecrement(&c->refcnt) == 0) free(c);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_GetContextInfo(cl_context c, cl_context_info p, size_t sz, void *val, size_t *ret)
{
   if (!c) return CL_INVALID_CONTEXT;
   switch (p) {
   case CL_CONTEXT_REFERENCE_COUNT: {
      cl_uint r = (cl_uint)c->refcnt;
      return pancl_copy_info(&r, sizeof(r), sz, val, ret);
   }
   case CL_CONTEXT_NUM_DEVICES: {
      cl_uint n = 1;
      return pancl_copy_info(&n, sizeof(n), sz, val, ret);
   }
   case CL_CONTEXT_DEVICES: {
      cl_device_id d = c->dev;
      return pancl_copy_info(&d, sizeof(d), sz, val, ret);
   }
   default: return CL_INVALID_VALUE;
   }
}

static cl_command_queue CL_API_CALL
pancl_CreateCommandQueue(cl_context context, cl_device_id device,
                         cl_command_queue_properties props, cl_int *errcode_ret)
{
   if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
   if (device != context->dev || !device->screen) {
      if (errcode_ret) *errcode_ret = CL_INVALID_DEVICE;
      return NULL;
   }
   struct pipe_context *pipe = device->screen->context_create(device->screen, NULL, 0);
   if (!pipe) {
      if (errcode_ret) *errcode_ret = CL_OUT_OF_RESOURCES;
      return NULL;
   }
   struct _cl_command_queue *q = (struct _cl_command_queue *)calloc(1, sizeof(*q));
   if (!q) {
      pipe->destroy(pipe);
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   q->dispatch = &g_dispatch;
   q->refcnt = 1;
   q->ctx = context;
   q->dev = device;
   q->pipe = pipe;
   q->props = props;
   InitializeCriticalSection(&q->lock);
   pancl_RetainContext(context);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return q;
}

static cl_command_queue CL_API_CALL
pancl_CreateCommandQueueWithProperties(cl_context context, cl_device_id device,
                                       const cl_queue_properties *properties, cl_int *errcode_ret)
{
   cl_command_queue_properties props = 0;
   if (properties) {
      for (size_t i = 0; properties[i] != 0; i += 2) {
         if (properties[i] == CL_QUEUE_PROPERTIES)
            props = (cl_command_queue_properties)properties[i + 1];
      }
   }
   return pancl_CreateCommandQueue(context, device, props, errcode_ret);
}

static cl_int CL_API_CALL pancl_RetainCommandQueue(cl_command_queue q)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   InterlockedIncrement(&q->refcnt);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL pancl_ReleaseCommandQueue(cl_command_queue q)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (InterlockedDecrement(&q->refcnt) == 0) {
      EnterCriticalSection(&q->lock);
      if (q->pipe) {
         q->pipe->flush(q->pipe, NULL, PIPE_FLUSH_HINT_FINISH);
         q->pipe->destroy(q->pipe);
      }
      LeaveCriticalSection(&q->lock);
      DeleteCriticalSection(&q->lock);
      pancl_ReleaseContext(q->ctx);
      free(q);
   }
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_GetCommandQueueInfo(cl_command_queue q, cl_command_queue_info p,
                          size_t sz, void *val, size_t *ret)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   switch (p) {
   case CL_QUEUE_CONTEXT: return pancl_copy_info(&q->ctx, sizeof(q->ctx), sz, val, ret);
   case CL_QUEUE_DEVICE:  return pancl_copy_info(&q->dev, sizeof(q->dev), sz, val, ret);
   case CL_QUEUE_PROPERTIES: return pancl_copy_info(&q->props, sizeof(q->props), sz, val, ret);
   case CL_QUEUE_REFERENCE_COUNT: {
      cl_uint r = (cl_uint)q->refcnt;
      return pancl_copy_info(&r, sizeof(r), sz, val, ret);
   }
   default: return CL_INVALID_VALUE;
   }
}

/* --- Events --- */

static cl_event
pancl_create_complete_event(cl_command_queue q, cl_command_type cmd_type,
                            struct pipe_fence_handle *fence)
{
   struct _cl_event *ev = (struct _cl_event *)calloc(1, sizeof(*ev));
   if (!ev)
      return NULL;
   ev->dispatch = &g_dispatch;
   ev->refcnt = 1;
   ev->ctx = q ? q->ctx : NULL;
   ev->queue = q;
   ev->cmd_type = cmd_type;
   ev->status = fence ? CL_SUBMITTED : CL_COMPLETE;
   ev->fence = fence;
   if (q) pancl_RetainCommandQueue(q);
   return ev;
}

static cl_int CL_API_CALL pancl_RetainEvent(cl_event ev)
{
   if (!ev) return CL_INVALID_EVENT;
   InterlockedIncrement(&ev->refcnt);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL pancl_ReleaseEvent(cl_event ev)
{
   if (!ev) return CL_INVALID_EVENT;
   if (InterlockedDecrement(&ev->refcnt) == 0) {
      if (ev->fence && ev->queue && ev->queue->dev && ev->queue->dev->screen)
         ev->queue->dev->screen->fence_reference(ev->queue->dev->screen, &ev->fence, NULL);
      if (ev->queue) pancl_ReleaseCommandQueue(ev->queue);
      free(ev);
   }
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_WaitForEvents(cl_uint num_events, const cl_event *event_list)
{
   if (num_events == 0 || !event_list)
      return CL_INVALID_VALUE;
   for (cl_uint i = 0; i < num_events; ++i) {
      cl_event ev = event_list[i];
      if (!ev) return CL_INVALID_EVENT;
      if (ev->queue && ev->queue->dev && ev->queue->dev->screen) {
         struct pipe_fence_handle *fence = (struct pipe_fence_handle *)
            InterlockedExchangePointer((PVOID volatile *)&ev->fence, NULL);
         if (fence) {
            struct pipe_screen *scr = ev->queue->dev->screen;
            scr->fence_finish(scr, NULL, fence, OS_TIMEOUT_INFINITE);
            scr->fence_reference(scr, &fence, NULL);
         }
         ev->status = CL_COMPLETE;
      }
   }
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_GetEventInfo(cl_event ev, cl_event_info p, size_t sz, void *val, size_t *ret)
{
   if (!ev) return CL_INVALID_EVENT;
   switch (p) {
   case CL_EVENT_COMMAND_QUEUE: return pancl_copy_info(&ev->queue, sizeof(ev->queue), sz, val, ret);
   case CL_EVENT_CONTEXT: return pancl_copy_info(&ev->ctx, sizeof(ev->ctx), sz, val, ret);
   case CL_EVENT_COMMAND_TYPE: return pancl_copy_info(&ev->cmd_type, sizeof(ev->cmd_type), sz, val, ret);
   case CL_EVENT_COMMAND_EXECUTION_STATUS: return pancl_copy_info(&ev->status, sizeof(ev->status), sz, val, ret);
   case CL_EVENT_REFERENCE_COUNT: {
      cl_uint r = (cl_uint)ev->refcnt;
      return pancl_copy_info(&r, sizeof(r), sz, val, ret);
   }
   default: return CL_INVALID_VALUE;
   }
}

/* --- Direct Panfrost Buffer Memory Objects (UMA Zero-Copy!) --- */

static cl_mem CL_API_CALL
pancl_CreateBuffer(cl_context context, cl_mem_flags flags, size_t size,
                   void *host_ptr, cl_int *errcode_ret)
{
   if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
   if (size == 0 || size > context->dev->max_mem_alloc_size) {
      if (errcode_ret) *errcode_ret = CL_INVALID_BUFFER_SIZE;
      return NULL;
   }

   struct pipe_screen *scr = context->dev->screen;
   struct pipe_resource templ = {0};
   templ.target = PIPE_BUFFER;
   templ.format = PIPE_FORMAT_R8_UNORM;
   templ.width0 = (unsigned)size;
   templ.height0 = 1;
   templ.depth0 = 1;
   templ.array_size = 1;
   templ.bind = PIPE_BIND_GLOBAL | PIPE_BIND_SHADER_BUFFER;
   templ.usage = PIPE_USAGE_DEFAULT;

   struct pipe_resource *res = scr->resource_create(scr, &templ);
   if (!res) {
      if (errcode_ret) *errcode_ret = CL_MEM_OBJECT_ALLOCATION_FAILURE;
      return NULL;
   }

   if ((flags & (CL_MEM_COPY_HOST_PTR | CL_MEM_USE_HOST_PTR)) && host_ptr) {
      struct pipe_context *tmp = scr->context_create(scr, NULL, 0);
      if (tmp) {
         struct pipe_transfer *xfer = NULL;
         void *dst = pipe_buffer_map_range(tmp, res, 0, (unsigned)size,
                                           PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE, &xfer);
         if (dst) {
            memcpy(dst, host_ptr, size);
            pipe_buffer_unmap(tmp, xfer);
         }
         tmp->flush(tmp, NULL, PIPE_FLUSH_HINT_FINISH);
         tmp->destroy(tmp);
      }
   }

   struct _cl_mem *m = (struct _cl_mem *)calloc(1, sizeof(*m));
   if (!m) {
      pipe_resource_reference(&res, NULL);
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   m->dispatch = &g_dispatch;
   m->refcnt = 1;
   m->ctx = context;
   m->res = res;
   m->mem_type = CL_MEM_OBJECT_BUFFER;
   m->size = size;
   m->flags = flags;
   m->host_ptr = host_ptr;
   InitializeCriticalSection(&m->map_lock);
   pancl_RetainContext(context);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return m;
}

static cl_mem CL_API_CALL
pancl_CreateSubBuffer(cl_mem buffer, cl_mem_flags flags, cl_buffer_create_type type,
                      const void *info, cl_int *errcode_ret)
{
   if (!buffer || type != CL_BUFFER_CREATE_TYPE_REGION || !info) {
      if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
      return NULL;
   }
   const cl_buffer_region *reg = (const cl_buffer_region *)info;
   if (reg->size == 0 || reg->origin + reg->size > buffer->size) {
      if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
      return NULL;
   }
   struct _cl_mem *sub = (struct _cl_mem *)calloc(1, sizeof(*sub));
   if (!sub) {
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   sub->dispatch = &g_dispatch;
   sub->refcnt = 1;
   sub->ctx = buffer->ctx;
   sub->parent = buffer;
   sub->mem_type = CL_MEM_OBJECT_BUFFER;
   sub->offset = buffer->offset + reg->origin;
   sub->size = reg->size;
   sub->flags = flags ? flags : buffer->flags;
   InitializeCriticalSection(&sub->map_lock);
   pipe_resource_reference(&sub->res, buffer->res);
   InterlockedIncrement(&buffer->refcnt);
   pancl_RetainContext(buffer->ctx);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return sub;
}

static cl_int CL_API_CALL pancl_RetainMemObject(cl_mem m)
{
   if (!m) return CL_INVALID_MEM_OBJECT;
   InterlockedIncrement(&m->refcnt);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL pancl_ReleaseMemObject(cl_mem m)
{
   if (!m) return CL_INVALID_MEM_OBJECT;
   if (InterlockedDecrement(&m->refcnt) == 0) {
      /* Release any leaked active buffer/image maps safely on their originating pipe_context. */
      for (size_t i = 0; i < m->num_maps; ++i) {
         pancl_map_entry *e = &m->maps[i];
         if (e->queue && e->xfer) {
            EnterCriticalSection(&e->queue->lock);
            if (e->queue->pipe) {
               if (e->is_texture)
                  pipe_texture_unmap(e->queue->pipe, e->xfer);
               else
                  pipe_buffer_unmap(e->queue->pipe, e->xfer);
            }
            LeaveCriticalSection(&e->queue->lock);
            pancl_ReleaseCommandQueue(e->queue);
         }
      }
      free(m->maps);
      DeleteCriticalSection(&m->map_lock);
      if (m->res) pipe_resource_reference(&m->res, NULL);
      if (m->parent) pancl_ReleaseMemObject(m->parent);
      pancl_ReleaseContext(m->ctx);
      free(m);
   }
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_GetMemObjectInfo(cl_mem m, cl_mem_info p, size_t sz, void *val, size_t *ret)
{
   if (!m) return CL_INVALID_MEM_OBJECT;
   switch (p) {
   case CL_MEM_TYPE: return pancl_copy_info(&m->mem_type, sizeof(m->mem_type), sz, val, ret);
   case CL_MEM_FLAGS: return pancl_copy_info(&m->flags, sizeof(m->flags), sz, val, ret);
   case CL_MEM_SIZE: return pancl_copy_info(&m->size, sizeof(m->size), sz, val, ret);
   case CL_MEM_OFFSET: return pancl_copy_info(&m->offset, sizeof(m->offset), sz, val, ret);
   case CL_MEM_HOST_PTR: return pancl_copy_info(&m->host_ptr, sizeof(m->host_ptr), sz, val, ret);
   case CL_MEM_CONTEXT: return pancl_copy_info(&m->ctx, sizeof(m->ctx), sz, val, ret);
   case CL_MEM_MAP_COUNT: { cl_uint c = (cl_uint)m->num_maps; return pancl_copy_info(&c, sizeof(c), sz, val, ret); }
   case CL_MEM_REFERENCE_COUNT: { cl_uint r = (cl_uint)m->refcnt; return pancl_copy_info(&r, sizeof(r), sz, val, ret); }
   default: return CL_INVALID_VALUE;
   }
}

/* --- Direct Panfrost OpenCL 3.0 Image & Sampler Support --- */

typedef struct pancl_img_fmt_map {
   cl_channel_order order;
   cl_channel_type type;
   enum pipe_format pipe_fmt;
} pancl_img_fmt_map;

static const pancl_img_fmt_map g_pancl_image_formats[] = {
   /* RGBA */
   { CL_RGBA, CL_UNORM_INT8,     PIPE_FORMAT_R8G8B8A8_UNORM },
   { CL_RGBA, CL_SNORM_INT8,     PIPE_FORMAT_R8G8B8A8_SNORM },
   { CL_RGBA, CL_UNSIGNED_INT8,  PIPE_FORMAT_R8G8B8A8_UINT },
   { CL_RGBA, CL_SIGNED_INT8,    PIPE_FORMAT_R8G8B8A8_SINT },
   { CL_RGBA, CL_UNORM_INT16,    PIPE_FORMAT_R16G16B16A16_UNORM },
   { CL_RGBA, CL_SNORM_INT16,    PIPE_FORMAT_R16G16B16A16_SNORM },
   { CL_RGBA, CL_UNSIGNED_INT16, PIPE_FORMAT_R16G16B16A16_UINT },
   { CL_RGBA, CL_SIGNED_INT16,   PIPE_FORMAT_R16G16B16A16_SINT },
   { CL_RGBA, CL_HALF_FLOAT,     PIPE_FORMAT_R16G16B16A16_FLOAT },
   { CL_RGBA, CL_UNSIGNED_INT32, PIPE_FORMAT_R32G32B32A32_UINT },
   { CL_RGBA, CL_SIGNED_INT32,   PIPE_FORMAT_R32G32B32A32_SINT },
   { CL_RGBA, CL_FLOAT,          PIPE_FORMAT_R32G32B32A32_FLOAT },
   /* BGRA */
   { CL_BGRA, CL_UNORM_INT8,     PIPE_FORMAT_B8G8R8A8_UNORM },
   /* RG */
   { CL_RG,   CL_UNORM_INT8,     PIPE_FORMAT_R8G8_UNORM },
   { CL_RG,   CL_SNORM_INT8,     PIPE_FORMAT_R8G8_SNORM },
   { CL_RG,   CL_UNSIGNED_INT8,  PIPE_FORMAT_R8G8_UINT },
   { CL_RG,   CL_SIGNED_INT8,    PIPE_FORMAT_R8G8_SINT },
   { CL_RG,   CL_UNORM_INT16,    PIPE_FORMAT_R16G16_UNORM },
   { CL_RG,   CL_SNORM_INT16,    PIPE_FORMAT_R16G16_SNORM },
   { CL_RG,   CL_UNSIGNED_INT16, PIPE_FORMAT_R16G16_UINT },
   { CL_RG,   CL_SIGNED_INT16,   PIPE_FORMAT_R16G16_SINT },
   { CL_RG,   CL_HALF_FLOAT,     PIPE_FORMAT_R16G16_FLOAT },
   { CL_RG,   CL_UNSIGNED_INT32, PIPE_FORMAT_R32G32_UINT },
   { CL_RG,   CL_SIGNED_INT32,   PIPE_FORMAT_R32G32_SINT },
   { CL_RG,   CL_FLOAT,          PIPE_FORMAT_R32G32_FLOAT },
   /* R */
   { CL_R,    CL_UNORM_INT8,     PIPE_FORMAT_R8_UNORM },
   { CL_R,    CL_SNORM_INT8,     PIPE_FORMAT_R8_SNORM },
   { CL_R,    CL_UNSIGNED_INT8,  PIPE_FORMAT_R8_UINT },
   { CL_R,    CL_SIGNED_INT8,    PIPE_FORMAT_R8_SINT },
   { CL_R,    CL_UNORM_INT16,    PIPE_FORMAT_R16_UNORM },
   { CL_R,    CL_SNORM_INT16,    PIPE_FORMAT_R16_SNORM },
   { CL_R,    CL_UNSIGNED_INT16, PIPE_FORMAT_R16_UINT },
   { CL_R,    CL_SIGNED_INT16,   PIPE_FORMAT_R16_SINT },
   { CL_R,    CL_HALF_FLOAT,     PIPE_FORMAT_R16_FLOAT },
   { CL_R,    CL_UNSIGNED_INT32, PIPE_FORMAT_R32_UINT },
   { CL_R,    CL_SIGNED_INT32,   PIPE_FORMAT_R32_SINT },
   { CL_R,    CL_FLOAT,          PIPE_FORMAT_R32_FLOAT },
   /* A / LUMINANCE / INTENSITY */
   { CL_A,         CL_UNORM_INT8,  PIPE_FORMAT_A8_UNORM },
   { CL_A,         CL_UNORM_INT16, PIPE_FORMAT_A16_UNORM },
   { CL_A,         CL_HALF_FLOAT,  PIPE_FORMAT_A16_FLOAT },
   { CL_A,         CL_FLOAT,       PIPE_FORMAT_A32_FLOAT },
   { CL_LUMINANCE, CL_UNORM_INT8,  PIPE_FORMAT_L8_UNORM },
   { CL_LUMINANCE, CL_UNORM_INT16, PIPE_FORMAT_L16_UNORM },
   { CL_LUMINANCE, CL_HALF_FLOAT,  PIPE_FORMAT_L16_FLOAT },
   { CL_LUMINANCE, CL_FLOAT,       PIPE_FORMAT_L32_FLOAT },
   { CL_INTENSITY, CL_UNORM_INT8,  PIPE_FORMAT_I8_UNORM },
   { CL_INTENSITY, CL_UNORM_INT16, PIPE_FORMAT_I16_UNORM },
   { CL_INTENSITY, CL_HALF_FLOAT,  PIPE_FORMAT_I16_FLOAT },
   { CL_INTENSITY, CL_FLOAT,       PIPE_FORMAT_I32_FLOAT },
};

static enum pipe_format
pancl_cl_image_format_to_pipe(const cl_image_format *fmt)
{
   if (!fmt) return PIPE_FORMAT_NONE;
   for (size_t i = 0; i < ARRAY_SIZE(g_pancl_image_formats); ++i) {
      if (g_pancl_image_formats[i].order == fmt->image_channel_order &&
          g_pancl_image_formats[i].type == fmt->image_channel_data_type)
         return g_pancl_image_formats[i].pipe_fmt;
   }
   return PIPE_FORMAT_NONE;
}

static enum pipe_texture_target
pancl_cl_image_type_to_target(cl_mem_object_type t)
{
   switch (t) {
   case CL_MEM_OBJECT_IMAGE1D:        return PIPE_TEXTURE_1D;
   case CL_MEM_OBJECT_IMAGE1D_BUFFER: return PIPE_BUFFER;
   case CL_MEM_OBJECT_IMAGE1D_ARRAY:  return PIPE_TEXTURE_1D_ARRAY;
   case CL_MEM_OBJECT_IMAGE2D:        return PIPE_TEXTURE_2D;
   case CL_MEM_OBJECT_IMAGE2D_ARRAY:  return PIPE_TEXTURE_2D_ARRAY;
   case CL_MEM_OBJECT_IMAGE3D:        return PIPE_TEXTURE_3D;
   default:                           return PIPE_MAX_TEXTURE_TYPES;
   }
}

static bool
pancl_is_image_mem(const struct _cl_mem *m)
{
   return m && m->mem_type != CL_MEM_OBJECT_BUFFER;
}

static cl_int CL_API_CALL
pancl_GetSupportedImageFormats(cl_context context, cl_mem_flags flags,
                               cl_mem_object_type image_type,
                               cl_uint num_entries,
                               cl_image_format *image_formats,
                               cl_uint *num_image_formats)
{
   if (!context) return CL_INVALID_CONTEXT;
   enum pipe_texture_target target = pancl_cl_image_type_to_target(image_type);
   if (target == PIPE_MAX_TEXTURE_TYPES) return CL_INVALID_VALUE;

   unsigned bind = 0;
   if (!(flags & CL_MEM_WRITE_ONLY)) bind |= PIPE_BIND_SAMPLER_VIEW;
   if (!(flags & CL_MEM_READ_ONLY))  bind |= PIPE_BIND_SHADER_IMAGE;
   if (!bind) bind = PIPE_BIND_SAMPLER_VIEW;

   struct pipe_screen *scr = context->dev->screen;
   cl_uint count = 0;
   for (size_t i = 0; i < ARRAY_SIZE(g_pancl_image_formats); ++i) {
      enum pipe_format pf = g_pancl_image_formats[i].pipe_fmt;
      if (scr && !scr->is_format_supported(scr, pf, target, 0, 0, bind))
         continue;
      if (image_formats && count < num_entries) {
         image_formats[count].image_channel_order = g_pancl_image_formats[i].order;
         image_formats[count].image_channel_data_type = g_pancl_image_formats[i].type;
      }
      count++;
   }
   if (num_image_formats)
      *num_image_formats = count;
   return CL_SUCCESS;
}

static cl_mem CL_API_CALL
pancl_CreateImage(cl_context context, cl_mem_flags flags,
                  const cl_image_format *image_format,
                  const cl_image_desc *image_desc,
                  void *host_ptr, cl_int *errcode_ret)
{
   if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
   if (!image_format || !image_desc) {
      if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR;
      return NULL;
   }

   enum pipe_format pf = pancl_cl_image_format_to_pipe(image_format);
   if (pf == PIPE_FORMAT_NONE) {
      if (errcode_ret) *errcode_ret = CL_IMAGE_FORMAT_NOT_SUPPORTED;
      return NULL;
   }

   enum pipe_texture_target target = pancl_cl_image_type_to_target(image_desc->image_type);
   if (target == PIPE_MAX_TEXTURE_TYPES || image_desc->image_width == 0) {
      if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR;
      return NULL;
   }

   size_t width = image_desc->image_width;
   size_t height = (image_desc->image_type == CL_MEM_OBJECT_IMAGE2D ||
                    image_desc->image_type == CL_MEM_OBJECT_IMAGE2D_ARRAY ||
                    image_desc->image_type == CL_MEM_OBJECT_IMAGE3D)
                      ? image_desc->image_height : 1;
   size_t depth = (image_desc->image_type == CL_MEM_OBJECT_IMAGE3D)
                     ? image_desc->image_depth : 1;
   size_t array_sz = (image_desc->image_type == CL_MEM_OBJECT_IMAGE1D_ARRAY ||
                      image_desc->image_type == CL_MEM_OBJECT_IMAGE2D_ARRAY)
                        ? image_desc->image_array_size : 1;
   if (height == 0 || depth == 0 || array_sz == 0) {
      if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_SIZE;
      return NULL;
   }

   size_t elem_sz = util_format_get_blocksize(pf);
   size_t row_pitch = image_desc->image_row_pitch ? image_desc->image_row_pitch : (width * elem_sz);
   size_t slice_pitch = image_desc->image_slice_pitch ? image_desc->image_slice_pitch : (row_pitch * height);
   size_t slices = (image_desc->image_type == CL_MEM_OBJECT_IMAGE3D) ? depth : array_sz;
   size_t total_bytes = slice_pitch * slices;

   struct pipe_screen *scr = context->dev->screen;
   unsigned bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_SHADER_IMAGE;
   if (!scr->is_format_supported(scr, pf, target, 0, 0, bind)) {
      if (flags & CL_MEM_READ_ONLY)
         bind = PIPE_BIND_SAMPLER_VIEW;
      else if (flags & CL_MEM_WRITE_ONLY)
         bind = PIPE_BIND_SHADER_IMAGE;
      if (!scr->is_format_supported(scr, pf, target, 0, 0, bind)) {
         if (errcode_ret) *errcode_ret = CL_IMAGE_FORMAT_NOT_SUPPORTED;
         return NULL;
      }
   }

   struct pipe_resource templ = {0};
   templ.target = target;
   templ.format = pf;
   templ.width0 = (unsigned)((target == PIPE_BUFFER) ? (width * elem_sz) : width);
   templ.height0 = (unsigned)height;
   templ.depth0 = (unsigned)depth;
   templ.array_size = (unsigned)array_sz;
   templ.last_level = 0;
   templ.nr_samples = 0;
   templ.bind = bind;
   templ.usage = PIPE_USAGE_DEFAULT;

   struct pipe_resource *res = NULL;
   struct _cl_mem *parent_buf = NULL;
   if (image_desc->image_type == CL_MEM_OBJECT_IMAGE1D_BUFFER && image_desc->buffer != NULL) {
      parent_buf = image_desc->buffer;
      if (pancl_is_image_mem(parent_buf) || !parent_buf->res ||
          width * elem_sz > parent_buf->size) {
         if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR;
         return NULL;
      }
      pipe_resource_reference(&res, parent_buf->res);
   } else {
      res = scr->resource_create(scr, &templ);
   }
   if (!res) {
      if (errcode_ret) *errcode_ret = CL_MEM_OBJECT_ALLOCATION_FAILURE;
      return NULL;
   }

   if (!parent_buf && (flags & (CL_MEM_COPY_HOST_PTR | CL_MEM_USE_HOST_PTR)) && host_ptr) {
      struct pipe_context *tmp = scr->context_create(scr, NULL, 0);
      if (tmp) {
         struct pipe_box box = { 0, 0, 0, (int)templ.width0, (int)height, (int)slices };
         struct pipe_transfer *xfer = NULL;
         uint8_t *dst = (uint8_t *)tmp->texture_map(
            tmp, res, 0, PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE, &box, &xfer);
         if (dst && xfer) {
            const uint8_t *src = (const uint8_t *)host_ptr;
            size_t copy_row = width * elem_sz;
            for (size_t z = 0; z < slices; ++z) {
               for (size_t y = 0; y < height; ++y) {
                  memcpy(dst + z * xfer->layer_stride + y * xfer->stride,
                         src + z * slice_pitch + y * row_pitch,
                         copy_row);
               }
            }
            pipe_texture_unmap(tmp, xfer);
         }
         tmp->flush(tmp, NULL, PIPE_FLUSH_HINT_FINISH);
         tmp->destroy(tmp);
      }
   }

   struct _cl_mem *m = (struct _cl_mem *)calloc(1, sizeof(*m));
   if (!m) {
      pipe_resource_reference(&res, NULL);
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   m->dispatch = &g_dispatch;
   m->refcnt = 1;
   m->ctx = context;
   m->res = res;
   m->mem_type = image_desc->image_type;
   m->parent = parent_buf;
   if (parent_buf) {
      m->offset = parent_buf->offset;
      InterlockedIncrement(&parent_buf->refcnt);
   }
   m->size = total_bytes;
   m->flags = flags;
   m->host_ptr = host_ptr;
   m->image_format = *image_format;
   m->image_desc = *image_desc;
   m->image_desc.image_width = width;
   m->image_desc.image_height = height;
   m->image_desc.image_depth = depth;
   m->image_desc.image_array_size = array_sz;
   m->image_desc.image_row_pitch = row_pitch;
   m->image_desc.image_slice_pitch = slice_pitch;
   m->pipe_fmt = pf;
   m->element_size = elem_sz;
   m->row_pitch = row_pitch;
   m->slice_pitch = slice_pitch;
   InitializeCriticalSection(&m->map_lock);
   pancl_RetainContext(context);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return m;
}

static cl_mem CL_API_CALL
pancl_CreateImage2D(cl_context context, cl_mem_flags flags,
                    const cl_image_format *image_format,
                    size_t image_width, size_t image_height,
                    size_t image_row_pitch, void *host_ptr,
                    cl_int *errcode_ret)
{
   cl_image_desc desc = {0};
   desc.image_type = CL_MEM_OBJECT_IMAGE2D;
   desc.image_width = image_width;
   desc.image_height = image_height;
   desc.image_depth = 1;
   desc.image_array_size = 1;
   desc.image_row_pitch = image_row_pitch;
   return pancl_CreateImage(context, flags, image_format, &desc, host_ptr, errcode_ret);
}

static cl_mem CL_API_CALL
pancl_CreateImage3D(cl_context context, cl_mem_flags flags,
                    const cl_image_format *image_format,
                    size_t image_width, size_t image_height, size_t image_depth,
                    size_t image_row_pitch, size_t image_slice_pitch,
                    void *host_ptr, cl_int *errcode_ret)
{
   cl_image_desc desc = {0};
   desc.image_type = CL_MEM_OBJECT_IMAGE3D;
   desc.image_width = image_width;
   desc.image_height = image_height;
   desc.image_depth = image_depth;
   desc.image_array_size = 1;
   desc.image_row_pitch = image_row_pitch;
   desc.image_slice_pitch = image_slice_pitch;
   return pancl_CreateImage(context, flags, image_format, &desc, host_ptr, errcode_ret);
}

static cl_int CL_API_CALL
pancl_GetImageInfo(cl_mem m, cl_image_info p, size_t sz, void *val, size_t *ret)
{
   if (!pancl_is_image_mem(m)) return CL_INVALID_MEM_OBJECT;
   switch (p) {
   case CL_IMAGE_FORMAT:       return pancl_copy_info(&m->image_format, sizeof(m->image_format), sz, val, ret);
   case CL_IMAGE_ELEMENT_SIZE: return pancl_copy_info(&m->element_size, sizeof(m->element_size), sz, val, ret);
   case CL_IMAGE_ROW_PITCH:    return pancl_copy_info(&m->row_pitch, sizeof(m->row_pitch), sz, val, ret);
   case CL_IMAGE_SLICE_PITCH:  return pancl_copy_info(&m->slice_pitch, sizeof(m->slice_pitch), sz, val, ret);
   case CL_IMAGE_WIDTH:        return pancl_copy_info(&m->image_desc.image_width, sizeof(size_t), sz, val, ret);
   case CL_IMAGE_HEIGHT:       return pancl_copy_info(&m->image_desc.image_height, sizeof(size_t), sz, val, ret);
   case CL_IMAGE_DEPTH:        return pancl_copy_info(&m->image_desc.image_depth, sizeof(size_t), sz, val, ret);
   case CL_IMAGE_ARRAY_SIZE:   return pancl_copy_info(&m->image_desc.image_array_size, sizeof(size_t), sz, val, ret);
   case CL_IMAGE_NUM_MIP_LEVELS:
   case CL_IMAGE_NUM_SAMPLES: {
      cl_uint z = 0;
      return pancl_copy_info(&z, sizeof(z), sz, val, ret);
   }
   default: return CL_INVALID_VALUE;
   }
}

static cl_sampler CL_API_CALL
pancl_CreateSampler(cl_context context, cl_bool normalized_coords,
                    cl_addressing_mode addressing_mode,
                    cl_filter_mode filter_mode, cl_int *errcode_ret)
{
   if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
   if (filter_mode != CL_FILTER_NEAREST && filter_mode != CL_FILTER_LINEAR) {
      if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
      return NULL;
   }
   struct _cl_sampler *s = (struct _cl_sampler *)calloc(1, sizeof(*s));
   if (!s) {
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   s->dispatch = &g_dispatch;
   s->refcnt = 1;
   s->ctx = context;
   s->normalized_coords = normalized_coords ? CL_TRUE : CL_FALSE;
   s->addressing_mode = addressing_mode;
   s->filter_mode = filter_mode;
   pancl_RetainContext(context);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return s;
}

static cl_sampler CL_API_CALL
pancl_CreateSamplerWithProperties(cl_context context,
                                  const cl_sampler_properties *properties,
                                  cl_int *errcode_ret)
{
   cl_bool norm = CL_TRUE;
   cl_addressing_mode addr = CL_ADDRESS_CLAMP;
   cl_filter_mode filt = CL_FILTER_NEAREST;
   if (properties) {
      for (size_t i = 0; properties[i] != 0; i += 2) {
         switch (properties[i]) {
         case CL_SAMPLER_NORMALIZED_COORDS: norm = (cl_bool)properties[i + 1]; break;
         case CL_SAMPLER_ADDRESSING_MODE:   addr = (cl_addressing_mode)properties[i + 1]; break;
         case CL_SAMPLER_FILTER_MODE:       filt = (cl_filter_mode)properties[i + 1]; break;
         default:
            if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
            return NULL;
         }
      }
   }
   return pancl_CreateSampler(context, norm, addr, filt, errcode_ret);
}

static cl_int CL_API_CALL pancl_RetainSampler(cl_sampler s)
{
   if (!s) return CL_INVALID_SAMPLER;
   InterlockedIncrement(&s->refcnt);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL pancl_ReleaseSampler(cl_sampler s)
{
   if (!s) return CL_INVALID_SAMPLER;
   if (InterlockedDecrement(&s->refcnt) == 0) {
      pancl_ReleaseContext(s->ctx);
      free(s);
   }
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_GetSamplerInfo(cl_sampler s, cl_sampler_info p, size_t sz, void *val, size_t *ret)
{
   if (!s) return CL_INVALID_SAMPLER;
   switch (p) {
   case CL_SAMPLER_REFERENCE_COUNT:   { cl_uint r = (cl_uint)s->refcnt; return pancl_copy_info(&r, sizeof(r), sz, val, ret); }
   case CL_SAMPLER_CONTEXT:           return pancl_copy_info(&s->ctx, sizeof(s->ctx), sz, val, ret);
   case CL_SAMPLER_NORMALIZED_COORDS: return pancl_copy_info(&s->normalized_coords, sizeof(s->normalized_coords), sz, val, ret);
   case CL_SAMPLER_ADDRESSING_MODE:   return pancl_copy_info(&s->addressing_mode, sizeof(s->addressing_mode), sz, val, ret);
   case CL_SAMPLER_FILTER_MODE:       return pancl_copy_info(&s->filter_mode, sizeof(s->filter_mode), sz, val, ret);
   default: return CL_INVALID_VALUE;
   }
}

static void
pancl_fill_pipe_sampler_state(struct pipe_sampler_state *ps,
                              bool normalized_coords,
                              uint32_t cl_addr_mode,
                              uint32_t cl_filter_mode)
{
   memset(ps, 0, sizeof(*ps));
   ps->unnormalized_coords = normalized_coords ? 0 : 1;

   unsigned wrap = PIPE_TEX_WRAP_CLAMP_TO_EDGE;
   switch (cl_addr_mode) {
   case CL_ADDRESS_REPEAT:          wrap = PIPE_TEX_WRAP_REPEAT; break;
   case CL_ADDRESS_MIRRORED_REPEAT: wrap = PIPE_TEX_WRAP_MIRROR_REPEAT; break;
   case CL_ADDRESS_CLAMP:           wrap = PIPE_TEX_WRAP_CLAMP_TO_BORDER; break;
   case CL_ADDRESS_CLAMP_TO_EDGE:
   case CL_ADDRESS_NONE:
   default:                         wrap = PIPE_TEX_WRAP_CLAMP_TO_EDGE; break;
   }
   ps->wrap_s = wrap;
   ps->wrap_t = wrap;
   ps->wrap_r = wrap;

   unsigned filt = (cl_filter_mode == CL_FILTER_LINEAR)
                      ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
   ps->min_img_filter = filt;
   ps->mag_img_filter = filt;
   ps->min_mip_filter = PIPE_TEX_MIPFILTER_NONE;
   ps->max_lod = 0.0f;
}

static uint32_t
pancl_spv_addr_to_cl(uint32_t spv_addr)
{
   switch (spv_addr) {
   case SpvSamplerAddressingModeNone:         return CL_ADDRESS_NONE;
   case SpvSamplerAddressingModeClampToEdge:  return CL_ADDRESS_CLAMP_TO_EDGE;
   case SpvSamplerAddressingModeClamp:        return CL_ADDRESS_CLAMP;
   case SpvSamplerAddressingModeRepeat:       return CL_ADDRESS_REPEAT;
   case SpvSamplerAddressingModeRepeatMirrored: return CL_ADDRESS_MIRRORED_REPEAT;
   default:                                   return CL_ADDRESS_CLAMP_TO_EDGE;
   }
}

static uint32_t
pancl_spv_filter_to_cl(uint32_t spv_filt)
{
   return (spv_filt == SpvSamplerFilterModeLinear) ? CL_FILTER_LINEAR : CL_FILTER_NEAREST;
}

/* --- Direct Panfrost Program & Kernel Management --- */

static cl_program CL_API_CALL
pancl_CreateProgramWithIL(cl_context context, const void *il, size_t length, cl_int *errcode_ret)
{
   if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
   if (!il || length < 20 || (length & 3u) != 0) {
      if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
      return NULL;
   }
   struct _cl_program *prog = (struct _cl_program *)calloc(1, sizeof(*prog));
   if (!prog) {
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   prog->dispatch = &g_dispatch;
   prog->refcnt = 1;
   prog->ctx = context;
   prog->build_status = CL_BUILD_NONE;
   prog->spirv_word_count = length / 4;
   prog->spirv_words = (uint32_t *)malloc(length);
   if (!prog->spirv_words) {
      free(prog);
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   memcpy(prog->spirv_words, il, length);
   prog->has_spirv = true;
   prog->created_from_il = true;
   pancl_RetainContext(context);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return prog;
}

static cl_program CL_API_CALL
pancl_CreateProgramWithSource(cl_context context, cl_uint count, const char **strings,
                              const size_t *lengths, cl_int *errcode_ret)
{
   if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
   if (count == 0 || !strings) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }

   size_t total = 0;
   for (cl_uint i = 0; i < count; ++i) {
      if (!strings[i]) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
      total += (lengths && lengths[i]) ? lengths[i] : strlen(strings[i]);
   }
   char *src = (char *)malloc(total + 1);
   if (!src) { if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY; return NULL; }
   size_t off = 0;
   for (cl_uint i = 0; i < count; ++i) {
      size_t n = (lengths && lengths[i]) ? lengths[i] : strlen(strings[i]);
      memcpy(src + off, strings[i], n);
      off += n;
   }
   src[off] = '\0';

   struct _cl_program *prog = (struct _cl_program *)calloc(1, sizeof(*prog));
   if (!prog) {
      free(src);
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   prog->dispatch = &g_dispatch;
   prog->refcnt = 1;
   prog->ctx = context;
   prog->source_text = src;
   prog->build_status = CL_BUILD_NONE;
   pancl_RetainContext(context);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return prog;
}

static cl_program CL_API_CALL
pancl_CreateProgramWithBinary(cl_context context, cl_uint num_devices,
                              const cl_device_id *device_list, const size_t *lengths,
                              const unsigned char **binaries, cl_int *binary_status,
                              cl_int *errcode_ret)
{
   (void)device_list;
   if (num_devices == 0 || !lengths || !binaries || !binaries[0]) {
      if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
      return NULL;
   }
   cl_program p = pancl_CreateProgramWithIL(context, binaries[0], lengths[0], errcode_ret);
   if (binary_status) binary_status[0] = p ? CL_SUCCESS : CL_INVALID_BINARY;
   return p;
}

static cl_int CL_API_CALL pancl_RetainProgram(cl_program p)
{
   if (!p) return CL_INVALID_PROGRAM;
   InterlockedIncrement(&p->refcnt);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL pancl_ReleaseProgram(cl_program p)
{
   if (!p) return CL_INVALID_PROGRAM;
   if (InterlockedDecrement(&p->refcnt) == 0) {
      free(p->spirv_words);
      free(p->source_text);
      free(p->build_options);
      pancl_ReleaseContext(p->ctx);
      free(p);
   }
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_BuildProgram(cl_program program, cl_uint num_devices, const cl_device_id *device_list,
                   const char *options,
                   void (CL_CALLBACK *pfn_notify)(cl_program, void *), void *user_data)
{
   (void)num_devices; (void)device_list;
   if (!program) return CL_INVALID_PROGRAM;

   free(program->build_options);
   program->build_options = NULL;
   if (options && options[0] != '\0') {
      size_t olen = strlen(options);
      program->build_options = (char *)malloc(olen + 1);
      if (program->build_options)
         memcpy(program->build_options, options, olen + 1);
   }

   if (program->source_text && !program->created_from_il) {
#ifdef PANCL_HAS_OPENCL_C_FRONTEND
      if (program->source_text[0] != '\0') {
         size_t src_len = strlen(program->source_text);
         uint32_t *words = NULL;
         size_t word_count = 0;

         /* Check L1 RAM + L2 Win32 Disk Cache before invoking Clang 24 + LLVM 24. */
         uint32_t addr_bits = (program->ctx && program->ctx->dev)
                                 ? program->ctx->dev->address_bits : 64u;
         pancl_disk_cache *cache = pancl_cache_get_default(0x90930010ull, addr_bits);
         bool cache_hit = cache && pancl_cache_lookup(
            cache, program->source_text, src_len, options, &words, &word_count);

         if (!cache_hit) {
            if (!pancl_compile_opencl_c_to_spirv(program->source_text,
                                                 src_len,
                                                 options,
                                                 &words, &word_count,
                                                 program->build_log, sizeof(program->build_log))) {
               program->build_status = CL_BUILD_ERROR;
               if (pfn_notify) pfn_notify(program, user_data);
               return CL_BUILD_PROGRAM_FAILURE;
            }
            if (cache) {
               pancl_cache_store(cache, program->source_text, src_len,
                                 options, words, word_count);
            }
         }
         free(program->spirv_words);
         program->spirv_words = words;
         program->spirv_word_count = word_count;
         program->has_spirv = true;
      } else {
         program->build_status = CL_BUILD_ERROR;
         snprintf(program->build_log, sizeof(program->build_log),
                  "PanCL: empty OpenCL C source program");
         if (pfn_notify) pfn_notify(program, user_data);
         return CL_BUILD_PROGRAM_FAILURE;
      }
#else
      program->build_status = CL_BUILD_ERROR;
      snprintf(program->build_log, sizeof(program->build_log),
               "PanCL Stage-1 SPIR-V build requires clCreateProgramWithIL; "
               "use RennsProject_pancl_full_exp for in-process OpenCL C compilation.");
      if (pfn_notify) pfn_notify(program, user_data);
      return CL_BUILD_PROGRAM_FAILURE;
#endif
   } else if (!program->has_spirv) {
      program->build_status = CL_BUILD_ERROR;
      snprintf(program->build_log, sizeof(program->build_log),
               "PanCL: program has neither OpenCL C source nor SPIR-V IL");
      if (pfn_notify) pfn_notify(program, user_data);
      return CL_BUILD_PROGRAM_FAILURE;
   }

   if (!pancl_spirv_inspect(program->spirv_words, program->spirv_word_count,
                            &program->mod_info, program->build_log, sizeof(program->build_log))) {
      program->build_status = CL_BUILD_ERROR;
      if (pfn_notify) pfn_notify(program, user_data);
      return CL_BUILD_PROGRAM_FAILURE;
   }

   program->build_status = CL_BUILD_SUCCESS;
   program->build_log[0] = '\0';
   if (pfn_notify) pfn_notify(program, user_data);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_GetProgramInfo(cl_program p, cl_program_info param, size_t sz, void *val, size_t *ret)
{
   if (!p) return CL_INVALID_PROGRAM;
   switch (param) {
   case CL_PROGRAM_REFERENCE_COUNT: { cl_uint r = (cl_uint)p->refcnt; return pancl_copy_info(&r, sizeof(r), sz, val, ret); }
   case CL_PROGRAM_CONTEXT: return pancl_copy_info(&p->ctx, sizeof(p->ctx), sz, val, ret);
   case CL_PROGRAM_NUM_DEVICES: { cl_uint n = 1; return pancl_copy_info(&n, sizeof(n), sz, val, ret); }
   case CL_PROGRAM_DEVICES: { cl_device_id d = p->ctx->dev; return pancl_copy_info(&d, sizeof(d), sz, val, ret); }
   case CL_PROGRAM_SOURCE:
      return pancl_copy_str(p->source_text ? p->source_text : "", sz, val, ret);
   case CL_PROGRAM_IL: {
      size_t il_bytes = p->has_spirv ? (p->spirv_word_count * sizeof(uint32_t)) : 0;
      if (ret) *ret = il_bytes;
      if (val) {
         if (sz < il_bytes) return CL_INVALID_VALUE;
         if (il_bytes > 0) memcpy(val, p->spirv_words, il_bytes);
      }
      return CL_SUCCESS;
   }
   case CL_PROGRAM_BINARY_SIZES: {
      size_t bsz = p->has_spirv ? (p->spirv_word_count * sizeof(uint32_t)) : 0;
      return pancl_copy_info(&bsz, sizeof(bsz), sz, val, ret);
   }
   case CL_PROGRAM_BINARIES: {
      size_t ptr_sz = sizeof(unsigned char *);
      if (ret) *ret = ptr_sz;
      if (val) {
         if (sz < ptr_sz) return CL_INVALID_VALUE;
         unsigned char **ptrs = (unsigned char **)val;
         if (ptrs[0] && p->has_spirv && p->spirv_words && p->spirv_word_count > 0) {
            memcpy(ptrs[0], p->spirv_words, p->spirv_word_count * sizeof(uint32_t));
         }
      }
      return CL_SUCCESS;
   }
   case CL_PROGRAM_NUM_KERNELS: { size_t n = p->mod_info.num_kernels; return pancl_copy_info(&n, sizeof(n), sz, val, ret); }
   case CL_PROGRAM_KERNEL_NAMES: {
      char names[4096];
      size_t pos = 0;
      names[0] = '\0';
      for (uint32_t i = 0; i < p->mod_info.num_kernels; ++i) {
         const char *kn = p->mod_info.kernels[i].name;
         size_t klen = strlen(kn);
         if (pos + klen + 2 >= sizeof(names)) break;
         if (i > 0) names[pos++] = ';';
         memcpy(names + pos, kn, klen);
         pos += klen;
         names[pos] = '\0';
      }
      return pancl_copy_str(names, sz, val, ret);
   }
   default: return CL_INVALID_VALUE;
   }
}

static cl_int CL_API_CALL
pancl_GetProgramBuildInfo(cl_program p, cl_device_id dev, cl_program_build_info param,
                          size_t sz, void *val, size_t *ret)
{
   (void)dev;
   if (!p) return CL_INVALID_PROGRAM;
   switch (param) {
   case CL_PROGRAM_BUILD_STATUS: return pancl_copy_info(&p->build_status, sizeof(p->build_status), sz, val, ret);
   case CL_PROGRAM_BUILD_LOG: return pancl_copy_str(p->build_log, sz, val, ret);
   case CL_PROGRAM_BUILD_OPTIONS: return pancl_copy_str(p->build_options ? p->build_options : "", sz, val, ret);
   case CL_PROGRAM_BINARY_TYPE: {
      cl_program_binary_type bt = (p->build_status == CL_BUILD_SUCCESS)
                                     ? CL_PROGRAM_BINARY_TYPE_EXECUTABLE
                                     : CL_PROGRAM_BINARY_TYPE_NONE;
      return pancl_copy_info(&bt, sizeof(bt), sz, val, ret);
   }
   default: return CL_INVALID_VALUE;
   }
}

static cl_kernel CL_API_CALL
pancl_CreateKernel(cl_program program, const char *kernel_name, cl_int *errcode_ret)
{
   if (!program || program->build_status != CL_BUILD_SUCCESS) {
      if (errcode_ret) *errcode_ret = CL_INVALID_PROGRAM_EXECUTABLE;
      return NULL;
   }
   if (!kernel_name) {
      if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
      return NULL;
   }

   int found = -1;
   for (uint32_t i = 0; i < program->mod_info.num_kernels; ++i) {
      if (strcmp(program->mod_info.kernels[i].name, kernel_name) == 0) {
         found = (int)i;
         break;
      }
   }
   if (found < 0) {
      if (errcode_ret) *errcode_ret = CL_INVALID_KERNEL_NAME;
      return NULL;
   }

   struct _cl_kernel *k = (struct _cl_kernel *)calloc(1, sizeof(*k));
   if (!k) {
      if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
      return NULL;
   }
   k->dispatch = &g_dispatch;
   k->refcnt = 1;
   k->prog = program;
   k->meta = program->mod_info.kernels[found];

   struct pipe_screen *scr = program->ctx->dev->screen;
   const nir_shader_compiler_options *nir_opts = scr->nir_options[MESA_SHADER_COMPUTE];
   char err_buf[256] = {0};
   k->nir = pancl_spirv_compile_to_nir(
      program->spirv_words, program->spirv_word_count,
      &k->meta, nir_opts, program->ctx->dev->address_bits,
      err_buf, sizeof(err_buf));
   if (!k->nir) {
      free(k);
      if (errcode_ret) *errcode_ret = CL_INVALID_KERNEL_DEFINITION;
      return NULL;
   }

   InitializeCriticalSection(&k->cso_lock);
   pancl_RetainProgram(program);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return k;
}

static cl_int CL_API_CALL
pancl_CreateKernelsInProgram(cl_program prog, cl_uint num_kernels,
                             cl_kernel *kernels, cl_uint *num_kernels_ret)
{
   if (!prog || prog->build_status != CL_BUILD_SUCCESS)
      return CL_INVALID_PROGRAM_EXECUTABLE;
   if (num_kernels_ret) *num_kernels_ret = prog->mod_info.num_kernels;
   if (kernels) {
      if (num_kernels < prog->mod_info.num_kernels) return CL_INVALID_VALUE;
      for (uint32_t i = 0; i < prog->mod_info.num_kernels; ++i) {
         cl_int err = CL_SUCCESS;
         kernels[i] = pancl_CreateKernel(prog, prog->mod_info.kernels[i].name, &err);
         if (!kernels[i]) return err;
      }
   }
   return CL_SUCCESS;
}

static cl_int CL_API_CALL pancl_RetainKernel(cl_kernel k)
{
   if (!k) return CL_INVALID_KERNEL;
   InterlockedIncrement(&k->refcnt);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL pancl_ReleaseKernel(cl_kernel k)
{
   if (!k) return CL_INVALID_KERNEL;
   if (InterlockedDecrement(&k->refcnt) == 0) {
      for (uint32_t i = 0; i < k->meta.num_args; ++i) {
         if (k->args[i].mem)
            pancl_ReleaseMemObject(k->args[i].mem);
         if (k->args[i].sampler)
            pancl_ReleaseSampler(k->args[i].sampler);
      }
      for (size_t i = 0; i < k->num_csos; ++i) {
         pancl_kernel_cso_entry *e = &k->csos[i];
         if (e->queue && e->cso) {
            EnterCriticalSection(&e->queue->lock);
            if (e->queue->pipe)
               e->queue->pipe->delete_compute_state(e->queue->pipe, e->cso);
            LeaveCriticalSection(&e->queue->lock);
            pancl_ReleaseCommandQueue(e->queue);
         }
      }
      free(k->csos);
      DeleteCriticalSection(&k->cso_lock);
      if (k->nir)
         ralloc_free(k->nir);
      pancl_ReleaseProgram(k->prog);
      free(k);
   }
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_SetKernelArg(cl_kernel kernel, cl_uint arg_index, size_t arg_size, const void *arg_value)
{
   if (!kernel) return CL_INVALID_KERNEL;
   if (arg_index >= kernel->meta.num_args) return CL_INVALID_ARG_INDEX;

   pancl_arg_desc *desc = &kernel->meta.args[arg_index];
   pancl_bound_arg *slot = &kernel->args[arg_index];
   if (slot->mem) {
      pancl_ReleaseMemObject(slot->mem);
      slot->mem = NULL;
   }
   if (slot->sampler) {
      pancl_ReleaseSampler(slot->sampler);
      slot->sampler = NULL;
   }
   memset(slot, 0, sizeof(*slot));

   if (desc->kind == PANCL_ARG_LOCAL_PTR) {
      if (arg_value != NULL || arg_size == 0) return CL_INVALID_ARG_VALUE;
      slot->is_local = true;
      slot->local_bytes = arg_size;
      slot->is_set = true;
      return CL_SUCCESS;
   }

   if (desc->kind == PANCL_ARG_IMAGE) {
      if (arg_size != sizeof(cl_mem) || !arg_value) return CL_INVALID_ARG_SIZE;
      cl_mem m = *(const cl_mem *)arg_value;
      if (!pancl_is_image_mem(m)) return CL_INVALID_MEM_OBJECT;
      slot->is_image = true;
      slot->mem = m;
      pancl_RetainMemObject(m);
      slot->is_set = true;
      return CL_SUCCESS;
   }

   if (desc->kind == PANCL_ARG_SAMPLER) {
      if (arg_size != sizeof(cl_sampler) || !arg_value) return CL_INVALID_ARG_SIZE;
      cl_sampler s = *(const cl_sampler *)arg_value;
      if (!s) return CL_INVALID_SAMPLER;
      slot->is_sampler = true;
      slot->sampler = s;
      pancl_RetainSampler(s);
      slot->is_set = true;
      return CL_SUCCESS;
   }

   if (desc->kind == PANCL_ARG_GLOBAL_PTR || desc->kind == PANCL_ARG_CONSTANT_PTR) {
      if (arg_size != sizeof(cl_mem)) return CL_INVALID_ARG_SIZE;
      cl_mem m = arg_value ? *(const cl_mem *)arg_value : NULL;
      slot->is_mem = true;
      slot->mem = m;
      if (m) pancl_RetainMemObject(m);
      slot->is_set = true;
      return CL_SUCCESS;
   }

   if (!arg_value || arg_size == 0 || arg_size > sizeof(slot->value))
      return CL_INVALID_ARG_SIZE;
   memcpy(slot->value, arg_value, arg_size);
   slot->value_size = arg_size;
   slot->is_set = true;
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_GetKernelInfo(cl_kernel k, cl_kernel_info p, size_t sz, void *val, size_t *ret)
{
   if (!k) return CL_INVALID_KERNEL;
   switch (p) {
   case CL_KERNEL_FUNCTION_NAME: return pancl_copy_str(k->meta.name, sz, val, ret);
   case CL_KERNEL_NUM_ARGS: return pancl_copy_info(&k->meta.num_args, sizeof(cl_uint), sz, val, ret);
   case CL_KERNEL_CONTEXT: return pancl_copy_info(&k->prog->ctx, sizeof(cl_context), sz, val, ret);
   case CL_KERNEL_PROGRAM: return pancl_copy_info(&k->prog, sizeof(cl_program), sz, val, ret);
   case CL_KERNEL_REFERENCE_COUNT: { cl_uint r = (cl_uint)k->refcnt; return pancl_copy_info(&r, sizeof(r), sz, val, ret); }
   default: return CL_INVALID_VALUE;
   }
}

static cl_int CL_API_CALL
pancl_GetKernelArgInfo(cl_kernel k, cl_uint idx, cl_kernel_arg_info p,
                       size_t sz, void *val, size_t *ret)
{
   if (!k) return CL_INVALID_KERNEL;
   if (idx >= k->meta.num_args) return CL_INVALID_ARG_INDEX;
   switch (p) {
   case CL_KERNEL_ARG_NAME: return pancl_copy_str(k->meta.args[idx].name, sz, val, ret);
   default: return CL_INVALID_VALUE;
   }
}

static cl_int CL_API_CALL
pancl_GetKernelWorkGroupInfo(cl_kernel k, cl_device_id dev, cl_kernel_work_group_info p,
                             size_t sz, void *val, size_t *ret)
{
   (void)dev;
   if (!k) return CL_INVALID_KERNEL;
   switch (p) {
   case CL_KERNEL_WORK_GROUP_SIZE: {
      size_t v = g_device.max_work_group_size;
      return pancl_copy_info(&v, sizeof(v), sz, val, ret);
   }
   case CL_KERNEL_COMPILE_WORK_GROUP_SIZE: {
      size_t v[3] = { k->meta.local_size[0], k->meta.local_size[1], k->meta.local_size[2] };
      return pancl_copy_info(v, sizeof(v), sz, val, ret);
   }
   case CL_KERNEL_LOCAL_MEM_SIZE: {
      cl_ulong v = k->meta.static_shared_size;
      return pancl_copy_info(&v, sizeof(v), sz, val, ret);
   }
   case CL_KERNEL_PREFERRED_WORK_GROUP_SIZE_MULTIPLE: {
      size_t v = g_device.subgroup_size;
      return pancl_copy_info(&v, sizeof(v), sz, val, ret);
   }
   default: return CL_INVALID_VALUE;
   }
}

/* --- Queue Operations & Direct Mali Valhall v9 Compute Dispatch --- */

static cl_int CL_API_CALL pancl_Flush(cl_command_queue q)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   EnterCriticalSection(&q->lock);
   q->pipe->flush(q->pipe, NULL, 0);
   LeaveCriticalSection(&q->lock);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL pancl_Finish(cl_command_queue q)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   EnterCriticalSection(&q->lock);
   struct pipe_fence_handle *fence = NULL;
   q->pipe->flush(q->pipe, &fence, PIPE_FLUSH_HINT_FINISH);
   if (fence) {
      q->dev->screen->fence_finish(q->dev->screen, q->pipe, fence, OS_TIMEOUT_INFINITE);
      q->dev->screen->fence_reference(q->dev->screen, &fence, NULL);
   }
   mali_drm_drain_wddm();
   LeaveCriticalSection(&q->lock);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueReadBuffer(cl_command_queue q, cl_mem buf, cl_bool blocking,
                        size_t offset, size_t size, void *ptr,
                        cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   (void)blocking;
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (!buf || !ptr || offset + size > buf->size) return CL_INVALID_VALUE;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *xfer = NULL;
   void *src = pipe_buffer_map_range(q->pipe, buf->res, (unsigned)(buf->offset + offset),
                                     (unsigned)size, PIPE_MAP_READ, &xfer);
   if (!src) {
      LeaveCriticalSection(&q->lock);
      return CL_OUT_OF_RESOURCES;
   }
   memcpy(ptr, src, size);
   pipe_buffer_unmap(q->pipe, xfer);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_READ_BUFFER, NULL);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueWriteBuffer(cl_command_queue q, cl_mem buf, cl_bool blocking,
                         size_t offset, size_t size, const void *ptr,
                         cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   (void)blocking;
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (!buf || !ptr || offset + size > buf->size) return CL_INVALID_VALUE;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *xfer = NULL;
   void *dst = pipe_buffer_map_range(q->pipe, buf->res, (unsigned)(buf->offset + offset),
                                     (unsigned)size, PIPE_MAP_WRITE, &xfer);
   if (!dst) {
      LeaveCriticalSection(&q->lock);
      return CL_OUT_OF_RESOURCES;
   }
   memcpy(dst, ptr, size);
   pipe_buffer_unmap(q->pipe, xfer);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_WRITE_BUFFER, NULL);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueCopyBuffer(cl_command_queue q, cl_mem src, cl_mem dst,
                        size_t src_off, size_t dst_off, size_t size,
                        cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (!src || !dst || src_off + size > src->size || dst_off + size > dst->size)
      return CL_INVALID_VALUE;
   if (num_wait && wait_list) pancl_WaitForEvents(num_wait, wait_list);

   EnterCriticalSection(&q->lock);
   struct pipe_box box = { (int)(src->offset + src_off), 0, 0, (int)size, 1, 1 };
   q->pipe->resource_copy_region(q->pipe, dst->res, 0, (unsigned)(dst->offset + dst_off),
                                 0, 0, src->res, 0, &box);
   struct pipe_fence_handle *fence = NULL;
   if (event) q->pipe->flush(q->pipe, &fence, 0);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_COPY_BUFFER, fence);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueFillBuffer(cl_command_queue q, cl_mem buf, const void *pattern,
                        size_t pattern_size, size_t offset, size_t size,
                        cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (!buf || !pattern || pattern_size == 0 || offset + size > buf->size)
      return CL_INVALID_VALUE;
   if (num_wait && wait_list) pancl_WaitForEvents(num_wait, wait_list);

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *xfer = NULL;
   uint8_t *dst = (uint8_t *)pipe_buffer_map_range(q->pipe, buf->res,
                                                   (unsigned)(buf->offset + offset),
                                                   (unsigned)size, PIPE_MAP_WRITE, &xfer);
   if (dst) {
      for (size_t i = 0; i < size; i += pattern_size) {
         size_t n = (i + pattern_size <= size) ? pattern_size : (size - i);
         memcpy(dst + i, pattern, n);
      }
      pipe_buffer_unmap(q->pipe, xfer);
   }
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_FILL_BUFFER, NULL);
   return CL_SUCCESS;
}

static void * CL_API_CALL
pancl_EnqueueMapBuffer(cl_command_queue q, cl_mem buf, cl_bool blocking,
                       cl_map_flags map_flags, size_t offset, size_t size,
                       cl_uint num_wait, const cl_event *wait_list,
                       cl_event *event, cl_int *errcode_ret)
{
   (void)blocking;
   if (!q || !buf || offset + size > buf->size) {
      if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
      return NULL;
   }
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) {
         if (errcode_ret) *errcode_ret = werr;
         return NULL;
      }
   }

   unsigned usage = 0;
   if (map_flags & CL_MAP_READ) usage |= PIPE_MAP_READ;
   if (map_flags & (CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)) usage |= PIPE_MAP_WRITE;
   if (!usage) usage = PIPE_MAP_READ | PIPE_MAP_WRITE;

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *xfer = NULL;
   void *ptr = pipe_buffer_map_range(q->pipe, buf->res, (unsigned)(buf->offset + offset),
                                     (unsigned)size, usage, &xfer);
   LeaveCriticalSection(&q->lock);

   if (!ptr) {
      if (errcode_ret) *errcode_ret = CL_MAP_FAILURE;
      return NULL;
   }

   /* Track every simultaneous buffer map entry independently (no single-slot overwrite/leak). */
   EnterCriticalSection(&buf->map_lock);
   if (buf->num_maps == buf->cap_maps) {
      size_t new_cap = buf->cap_maps ? (buf->cap_maps * 2u) : 4u;
      pancl_map_entry *grown = (pancl_map_entry *)realloc(buf->maps, new_cap * sizeof(*grown));
      if (!grown) {
         LeaveCriticalSection(&buf->map_lock);
         EnterCriticalSection(&q->lock);
         pipe_buffer_unmap(q->pipe, xfer);
         LeaveCriticalSection(&q->lock);
         if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
         return NULL;
      }
      buf->maps = grown;
      buf->cap_maps = new_cap;
   }
   pancl_RetainCommandQueue(q);
   buf->maps[buf->num_maps].mapped_ptr = ptr;
   buf->maps[buf->num_maps].xfer = xfer;
   buf->maps[buf->num_maps].queue = q;
   buf->maps[buf->num_maps].is_texture = false;
   buf->num_maps++;
   LeaveCriticalSection(&buf->map_lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_MAP_BUFFER, NULL);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return ptr;
}

static bool
pancl_image_to_pipe_box(const struct _cl_mem *img,
                        const size_t origin[3], const size_t region[3],
                        struct pipe_box *out_box,
                        size_t *out_rows, size_t *out_slices)
{
   if (!pancl_is_image_mem(img) || !origin || !region || !out_box)
      return false;
   if (region[0] == 0 || region[1] == 0 || region[2] == 0)
      return false;

   size_t elem = img->element_size;
   switch (img->mem_type) {
   case CL_MEM_OBJECT_IMAGE1D:
      if (origin[1] != 0 || origin[2] != 0 || region[1] != 1 || region[2] != 1 ||
          origin[0] + region[0] > img->image_desc.image_width)
         return false;
      out_box->x = (int)origin[0]; out_box->y = 0; out_box->z = 0;
      out_box->width = (int)region[0]; out_box->height = 1; out_box->depth = 1;
      if (out_rows) *out_rows = 1;
      if (out_slices) *out_slices = 1;
      return true;
   case CL_MEM_OBJECT_IMAGE1D_BUFFER:
      if (origin[1] != 0 || origin[2] != 0 || region[1] != 1 || region[2] != 1 ||
          origin[0] + region[0] > img->image_desc.image_width)
         return false;
      out_box->x = (int)(img->offset + origin[0] * elem); out_box->y = 0; out_box->z = 0;
      out_box->width = (int)(region[0] * elem); out_box->height = 1; out_box->depth = 1;
      if (out_rows) *out_rows = 1;
      if (out_slices) *out_slices = 1;
      return true;
   case CL_MEM_OBJECT_IMAGE1D_ARRAY:
      /* Per OpenCL spec, IMAGE1D_ARRAY puts array slice in origin[1]/region[1],
       * whereas Gallium PIPE_TEXTURE_1D_ARRAY puts array slice in box.z/box.depth! */
      if (origin[2] != 0 || region[2] != 1 ||
          origin[0] + region[0] > img->image_desc.image_width ||
          origin[1] + region[1] > img->image_desc.image_array_size)
         return false;
      out_box->x = (int)origin[0]; out_box->y = 0; out_box->z = (int)origin[1];
      out_box->width = (int)region[0]; out_box->height = 1; out_box->depth = (int)region[1];
      if (out_rows) *out_rows = 1;
      if (out_slices) *out_slices = region[1];
      return true;
   case CL_MEM_OBJECT_IMAGE2D:
      if (origin[2] != 0 || region[2] != 1 ||
          origin[0] + region[0] > img->image_desc.image_width ||
          origin[1] + region[1] > img->image_desc.image_height)
         return false;
      out_box->x = (int)origin[0]; out_box->y = (int)origin[1]; out_box->z = 0;
      out_box->width = (int)region[0]; out_box->height = (int)region[1]; out_box->depth = 1;
      if (out_rows) *out_rows = region[1];
      if (out_slices) *out_slices = 1;
      return true;
   case CL_MEM_OBJECT_IMAGE2D_ARRAY:
   case CL_MEM_OBJECT_IMAGE3D: {
      size_t max_z = (img->mem_type == CL_MEM_OBJECT_IMAGE3D)
                        ? img->image_desc.image_depth : img->image_desc.image_array_size;
      if (origin[0] + region[0] > img->image_desc.image_width ||
          origin[1] + region[1] > img->image_desc.image_height ||
          origin[2] + region[2] > max_z)
         return false;
      out_box->x = (int)origin[0]; out_box->y = (int)origin[1]; out_box->z = (int)origin[2];
      out_box->width = (int)region[0]; out_box->height = (int)region[1]; out_box->depth = (int)region[2];
      if (out_rows) *out_rows = region[1];
      if (out_slices) *out_slices = region[2];
      return true;
   }
   default:
      return false;
   }
}

static cl_int CL_API_CALL
pancl_EnqueueReadImage(cl_command_queue q, cl_mem img, cl_bool blocking,
                       const size_t origin[3], const size_t region[3],
                       size_t row_pitch, size_t slice_pitch, void *ptr,
                       cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   (void)blocking;
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   struct pipe_box box = {0};
   size_t rows = 1, slices = 1;
   if (!ptr || !pancl_image_to_pipe_box(img, origin, region, &box, &rows, &slices))
      return CL_INVALID_VALUE;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   size_t copy_row = region[0] * img->element_size;
   size_t rp = row_pitch ? row_pitch : copy_row;
   /* Per OpenCL spec, for IMAGE1D_ARRAY row_pitch is the slice stride if slice_pitch == 0. */
   size_t sp = slice_pitch ? slice_pitch : (rp * rows);

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *xfer = NULL;
   const uint8_t *src = (const uint8_t *)q->pipe->texture_map(
      q->pipe, img->res, 0, PIPE_MAP_READ, &box, &xfer);
   if (!src || !xfer) {
      LeaveCriticalSection(&q->lock);
      return CL_OUT_OF_RESOURCES;
   }
   uint8_t *dst = (uint8_t *)ptr;
   for (size_t z = 0; z < slices; ++z) {
      for (size_t y = 0; y < rows; ++y) {
         memcpy(dst + z * sp + y * rp,
                src + z * xfer->layer_stride + y * xfer->stride,
                copy_row);
      }
   }
   pipe_texture_unmap(q->pipe, xfer);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_READ_IMAGE, NULL);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueWriteImage(cl_command_queue q, cl_mem img, cl_bool blocking,
                        const size_t origin[3], const size_t region[3],
                        size_t row_pitch, size_t slice_pitch, const void *ptr,
                        cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   (void)blocking;
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   struct pipe_box box = {0};
   size_t rows = 1, slices = 1;
   if (!ptr || !pancl_image_to_pipe_box(img, origin, region, &box, &rows, &slices))
      return CL_INVALID_VALUE;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   size_t copy_row = region[0] * img->element_size;
   size_t rp = row_pitch ? row_pitch : copy_row;
   size_t sp = slice_pitch ? slice_pitch : (rp * rows);

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *xfer = NULL;
   uint8_t *dst = (uint8_t *)q->pipe->texture_map(
      q->pipe, img->res, 0, PIPE_MAP_WRITE, &box, &xfer);
   if (!dst || !xfer) {
      LeaveCriticalSection(&q->lock);
      return CL_OUT_OF_RESOURCES;
   }
   const uint8_t *src = (const uint8_t *)ptr;
   for (size_t z = 0; z < slices; ++z) {
      for (size_t y = 0; y < rows; ++y) {
         memcpy(dst + z * xfer->layer_stride + y * xfer->stride,
                src + z * sp + y * rp,
                copy_row);
      }
   }
   pipe_texture_unmap(q->pipe, xfer);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_WRITE_IMAGE, NULL);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueCopyImage(cl_command_queue q, cl_mem src_img, cl_mem dst_img,
                       const size_t src_origin[3], const size_t dst_origin[3],
                       const size_t region[3],
                       cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   struct pipe_box sbox = {0}, dbox = {0};
   size_t srows = 1, sslices = 1, drows = 1, dslices = 1;
   if (!pancl_image_to_pipe_box(src_img, src_origin, region, &sbox, &srows, &sslices) ||
       !pancl_image_to_pipe_box(dst_img, dst_origin, region, &dbox, &drows, &dslices))
      return CL_INVALID_VALUE;
   if (src_img->pipe_fmt != dst_img->pipe_fmt) return CL_IMAGE_FORMAT_MISMATCH;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   EnterCriticalSection(&q->lock);
   q->pipe->resource_copy_region(q->pipe, dst_img->res, 0,
                                 (unsigned)dbox.x, (unsigned)dbox.y, (unsigned)dbox.z,
                                 src_img->res, 0, &sbox);
   struct pipe_fence_handle *fence = NULL;
   if (event) q->pipe->flush(q->pipe, &fence, 0);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_COPY_IMAGE, fence);
   return CL_SUCCESS;
}

static void
pancl_pack_fill_pixel(const cl_image_format *fmt, const void *fill_color,
                      uint8_t out[16], size_t elem_size)
{
   memset(out, 0, 16);
   int map[4] = { 0, 1, 2, 3 };
   int nch = 4;
   switch (fmt->image_channel_order) {
   case CL_BGRA:      map[0] = 2; map[1] = 1; map[2] = 0; map[3] = 3; nch = 4; break;
   case CL_RG:        nch = 2; break;
   case CL_R:
   case CL_LUMINANCE:
   case CL_INTENSITY: nch = 1; break;
   case CL_A:         map[0] = 3; nch = 1; break;
   default:           nch = 4; break;
   }
   const float *fc = (const float *)fill_color;
   const int32_t *ic = (const int32_t *)fill_color;
   const uint32_t *uc = (const uint32_t *)fill_color;
   for (int c = 0; c < nch; ++c) {
      int idx = map[c];
      switch (fmt->image_channel_data_type) {
      case CL_UNORM_INT8: {
         float v = fc[idx]; if (v < 0.0f) v = 0.0f; if (v > 1.0f) v = 1.0f;
         out[c] = (uint8_t)(v * 255.0f + 0.5f);
         break;
      }
      case CL_SNORM_INT8: {
         float v = fc[idx]; if (v < -1.0f) v = -1.0f; if (v > 1.0f) v = 1.0f;
         ((int8_t *)out)[c] = (int8_t)(v * 127.0f);
         break;
      }
      case CL_UNSIGNED_INT8:  out[c] = (uint8_t)uc[idx]; break;
      case CL_SIGNED_INT8:    ((int8_t *)out)[c] = (int8_t)ic[idx]; break;
      case CL_UNORM_INT16: {
         float v = fc[idx]; if (v < 0.0f) v = 0.0f; if (v > 1.0f) v = 1.0f;
         ((uint16_t *)out)[c] = (uint16_t)(v * 65535.0f + 0.5f);
         break;
      }
      case CL_SNORM_INT16: {
         float v = fc[idx]; if (v < -1.0f) v = -1.0f; if (v > 1.0f) v = 1.0f;
         ((int16_t *)out)[c] = (int16_t)(v * 32767.0f);
         break;
      }
      case CL_UNSIGNED_INT16: ((uint16_t *)out)[c] = (uint16_t)uc[idx]; break;
      case CL_SIGNED_INT16:   ((int16_t *)out)[c] = (int16_t)ic[idx]; break;
      case CL_HALF_FLOAT:     ((uint16_t *)out)[c] = _mesa_float_to_half(fc[idx]); break;
      case CL_UNSIGNED_INT32: ((uint32_t *)out)[c] = uc[idx]; break;
      case CL_SIGNED_INT32:   ((int32_t *)out)[c] = ic[idx]; break;
      case CL_FLOAT:          ((float *)out)[c] = fc[idx]; break;
      default: break;
      }
   }
   (void)elem_size;
}

static cl_int CL_API_CALL
pancl_EnqueueFillImage(cl_command_queue q, cl_mem img, const void *fill_color,
                       const size_t origin[3], const size_t region[3],
                       cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   struct pipe_box box = {0};
   size_t rows = 1, slices = 1;
   if (!fill_color || !pancl_image_to_pipe_box(img, origin, region, &box, &rows, &slices))
      return CL_INVALID_VALUE;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   uint8_t pixel[16];
   pancl_pack_fill_pixel(&img->image_format, fill_color, pixel, img->element_size);
   size_t elem = img->element_size;

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *xfer = NULL;
   uint8_t *dst = (uint8_t *)q->pipe->texture_map(
      q->pipe, img->res, 0, PIPE_MAP_WRITE, &box, &xfer);
   if (!dst || !xfer) {
      LeaveCriticalSection(&q->lock);
      return CL_OUT_OF_RESOURCES;
   }
   for (size_t z = 0; z < slices; ++z) {
      for (size_t y = 0; y < rows; ++y) {
         uint8_t *row = dst + z * xfer->layer_stride + y * xfer->stride;
         for (size_t x = 0; x < region[0]; ++x)
            memcpy(row + x * elem, pixel, elem);
      }
   }
   pipe_texture_unmap(q->pipe, xfer);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_FILL_IMAGE, NULL);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueCopyImageToBuffer(cl_command_queue q, cl_mem src_img, cl_mem dst_buf,
                               const size_t src_origin[3], const size_t region[3],
                               size_t dst_offset,
                               cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   struct pipe_box box = {0};
   size_t rows = 1, slices = 1;
   if (!dst_buf || pancl_is_image_mem(dst_buf) ||
       !pancl_image_to_pipe_box(src_img, src_origin, region, &box, &rows, &slices))
      return CL_INVALID_VALUE;
   size_t total_bytes = region[0] * rows * slices * src_img->element_size;
   if (dst_offset + total_bytes > dst_buf->size) return CL_INVALID_VALUE;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *bxfer = NULL;
   void *dst_ptr = pipe_buffer_map_range(q->pipe, dst_buf->res,
                                         (unsigned)(dst_buf->offset + dst_offset),
                                         (unsigned)total_bytes, PIPE_MAP_WRITE, &bxfer);
   if (!dst_ptr) {
      LeaveCriticalSection(&q->lock);
      return CL_OUT_OF_RESOURCES;
   }
   struct pipe_transfer *txfer = NULL;
   const uint8_t *src_ptr = (const uint8_t *)q->pipe->texture_map(
      q->pipe, src_img->res, 0, PIPE_MAP_READ, &box, &txfer);
   if (!src_ptr || !txfer) {
      pipe_buffer_unmap(q->pipe, bxfer);
      LeaveCriticalSection(&q->lock);
      return CL_OUT_OF_RESOURCES;
   }
   size_t row_bytes = region[0] * src_img->element_size;
   size_t slice_bytes = row_bytes * rows;
   uint8_t *out = (uint8_t *)dst_ptr;
   for (size_t z = 0; z < slices; ++z) {
      for (size_t y = 0; y < rows; ++y) {
         memcpy(out + z * slice_bytes + y * row_bytes,
                src_ptr + z * txfer->layer_stride + y * txfer->stride,
                row_bytes);
      }
   }
   pipe_texture_unmap(q->pipe, txfer);
   pipe_buffer_unmap(q->pipe, bxfer);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_COPY_IMAGE_TO_BUFFER, NULL);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueCopyBufferToImage(cl_command_queue q, cl_mem src_buf, cl_mem dst_img,
                               size_t src_offset, const size_t dst_origin[3],
                               const size_t region[3],
                               cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   struct pipe_box box = {0};
   size_t rows = 1, slices = 1;
   if (!src_buf || pancl_is_image_mem(src_buf) ||
       !pancl_image_to_pipe_box(dst_img, dst_origin, region, &box, &rows, &slices))
      return CL_INVALID_VALUE;
   size_t total_bytes = region[0] * rows * slices * dst_img->element_size;
   if (src_offset + total_bytes > src_buf->size) return CL_INVALID_VALUE;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *bxfer = NULL;
   const uint8_t *src_ptr = (const uint8_t *)pipe_buffer_map_range(
      q->pipe, src_buf->res, (unsigned)(src_buf->offset + src_offset),
      (unsigned)total_bytes, PIPE_MAP_READ, &bxfer);
   if (!src_ptr) {
      LeaveCriticalSection(&q->lock);
      return CL_OUT_OF_RESOURCES;
   }
   struct pipe_transfer *txfer = NULL;
   uint8_t *dst_ptr = (uint8_t *)q->pipe->texture_map(
      q->pipe, dst_img->res, 0, PIPE_MAP_WRITE, &box, &txfer);
   if (!dst_ptr || !txfer) {
      pipe_buffer_unmap(q->pipe, bxfer);
      LeaveCriticalSection(&q->lock);
      return CL_OUT_OF_RESOURCES;
   }
   size_t row_bytes = region[0] * dst_img->element_size;
   size_t slice_bytes = row_bytes * rows;
   for (size_t z = 0; z < slices; ++z) {
      for (size_t y = 0; y < rows; ++y) {
         memcpy(dst_ptr + z * txfer->layer_stride + y * txfer->stride,
                src_ptr + z * slice_bytes + y * row_bytes,
                row_bytes);
      }
   }
   pipe_texture_unmap(q->pipe, txfer);
   pipe_buffer_unmap(q->pipe, bxfer);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_COPY_BUFFER_TO_IMAGE, NULL);
   return CL_SUCCESS;
}

static void * CL_API_CALL
pancl_EnqueueMapImage(cl_command_queue q, cl_mem img, cl_bool blocking,
                      cl_map_flags map_flags, const size_t origin[3],
                      const size_t region[3], size_t *image_row_pitch,
                      size_t *image_slice_pitch,
                      cl_uint num_wait, const cl_event *wait_list,
                      cl_event *event, cl_int *errcode_ret)
{
   (void)blocking;
   struct pipe_box box = {0};
   size_t rows = 1, slices = 1;
   if (!q || !image_row_pitch ||
       !pancl_image_to_pipe_box(img, origin, region, &box, &rows, &slices)) {
      if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
      return NULL;
   }
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) {
         if (errcode_ret) *errcode_ret = werr;
         return NULL;
      }
   }

   unsigned usage = 0;
   if (map_flags & CL_MAP_READ) usage |= PIPE_MAP_READ;
   if (map_flags & (CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)) usage |= PIPE_MAP_WRITE;
   if (!usage) usage = PIPE_MAP_READ | PIPE_MAP_WRITE;

   EnterCriticalSection(&q->lock);
   struct pipe_transfer *xfer = NULL;
   void *ptr = q->pipe->texture_map(q->pipe, img->res, 0, usage, &box, &xfer);
   LeaveCriticalSection(&q->lock);
   if (!ptr || !xfer) {
      if (errcode_ret) *errcode_ret = CL_MAP_FAILURE;
      return NULL;
   }

   *image_row_pitch = (img->mem_type == CL_MEM_OBJECT_IMAGE1D_ARRAY)
                         ? xfer->layer_stride : xfer->stride;
   if (image_slice_pitch) *image_slice_pitch = xfer->layer_stride;

   EnterCriticalSection(&img->map_lock);
   if (img->num_maps == img->cap_maps) {
      size_t new_cap = img->cap_maps ? (img->cap_maps * 2u) : 4u;
      pancl_map_entry *grown = (pancl_map_entry *)realloc(img->maps, new_cap * sizeof(*grown));
      if (!grown) {
         LeaveCriticalSection(&img->map_lock);
         EnterCriticalSection(&q->lock);
         pipe_texture_unmap(q->pipe, xfer);
         LeaveCriticalSection(&q->lock);
         if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY;
         return NULL;
      }
      img->maps = grown;
      img->cap_maps = new_cap;
   }
   pancl_RetainCommandQueue(q);
   img->maps[img->num_maps].mapped_ptr = ptr;
   img->maps[img->num_maps].xfer = xfer;
   img->maps[img->num_maps].queue = q;
   img->maps[img->num_maps].is_texture = true;
   img->num_maps++;
   LeaveCriticalSection(&img->map_lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_MAP_IMAGE, NULL);
   if (errcode_ret) *errcode_ret = CL_SUCCESS;
   return ptr;
}

static cl_int CL_API_CALL
pancl_EnqueueUnmapMemObject(cl_command_queue q, cl_mem buf, void *mapped_ptr,
                            cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   if (!q || !buf || !mapped_ptr) return CL_INVALID_VALUE;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   pancl_map_entry entry = {0};
   bool found = false;
   EnterCriticalSection(&buf->map_lock);
   for (size_t i = 0; i < buf->num_maps; ++i) {
      if (buf->maps[i].mapped_ptr == mapped_ptr) {
         entry = buf->maps[i];
         buf->maps[i] = buf->maps[buf->num_maps - 1];
         buf->num_maps--;
         found = true;
         break;
      }
   }
   LeaveCriticalSection(&buf->map_lock);

   if (!found)
      return CL_INVALID_VALUE;

   if (entry.queue && entry.xfer) {
      EnterCriticalSection(&entry.queue->lock);
      if (entry.queue->pipe) {
         if (entry.is_texture)
            pipe_texture_unmap(entry.queue->pipe, entry.xfer);
         else
            pipe_buffer_unmap(entry.queue->pipe, entry.xfer);
      }
      LeaveCriticalSection(&entry.queue->lock);
      pancl_ReleaseCommandQueue(entry.queue);
   }

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_UNMAP_MEM_OBJECT, NULL);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueNDRangeKernel(cl_command_queue q, cl_kernel kernel, cl_uint work_dim,
                           const size_t *global_work_offset,
                           const size_t *global_work_size,
                           const size_t *local_work_size,
                           cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   if (!q) return CL_INVALID_COMMAND_QUEUE;
   if (!kernel || !global_work_size || work_dim < 1 || work_dim > 3)
      return CL_INVALID_VALUE;
   if (num_wait && wait_list) {
      cl_int werr = pancl_WaitForEvents(num_wait, wait_list);
      if (werr != CL_SUCCESS) return werr;
   }

   size_t gsize[3] = { 1, 1, 1 };
   size_t goff[3] = { 0, 0, 0 };
   size_t lsize[3] = { 1, 1, 1 };
   for (cl_uint d = 0; d < work_dim; ++d) {
      gsize[d] = global_work_size[d];
      if (global_work_offset) goff[d] = global_work_offset[d];
      if (local_work_size) {
         lsize[d] = local_work_size[d];
      } else if (kernel->meta.local_size[d] > 0) {
         lsize[d] = kernel->meta.local_size[d];
      } else {
         /* Auto-pick a Valhall-friendly multiple of subgroup size 16 when possible. */
         size_t wg = (d == 0) ? 64 : 1;
         while (wg > 1 && (gsize[d] % wg) != 0) wg >>= 1;
         lsize[d] = wg;
      }
      if (gsize[d] == 0 || lsize[d] == 0 || (gsize[d] % lsize[d]) != 0)
         return CL_INVALID_WORK_GROUP_SIZE;
   }
   if (lsize[0] * lsize[1] * lsize[2] > q->dev->max_work_group_size)
      return CL_INVALID_WORK_GROUP_SIZE;

   /* Per-pipe_context CSO lookup so the same cl_kernel works cleanly across multiple queues. */
   EnterCriticalSection(&q->lock);

   void *pipe_cso = NULL;
   EnterCriticalSection(&kernel->cso_lock);
   for (size_t i = 0; i < kernel->num_csos; ++i) {
      if (kernel->csos[i].pipe == q->pipe) {
         pipe_cso = kernel->csos[i].cso;
         break;
      }
   }
   LeaveCriticalSection(&kernel->cso_lock);

   if (!pipe_cso) {
      struct pipe_compute_state cso = {0};
      cso.ir_type = PIPE_SHADER_IR_NIR;
      cso.prog = nir_shader_clone(NULL, kernel->nir);
      cso.static_shared_mem = kernel->meta.static_shared_size;
      pipe_cso = q->pipe->create_compute_state(q->pipe, &cso);
      if (!pipe_cso) {
         LeaveCriticalSection(&q->lock);
         return CL_OUT_OF_RESOURCES;
      }
      EnterCriticalSection(&kernel->cso_lock);
      if (kernel->num_csos == kernel->cap_csos) {
         size_t new_cap = kernel->cap_csos ? (kernel->cap_csos * 2u) : 4u;
         pancl_kernel_cso_entry *grown = (pancl_kernel_cso_entry *)realloc(
            kernel->csos, new_cap * sizeof(*grown));
         if (!grown) {
            LeaveCriticalSection(&kernel->cso_lock);
            q->pipe->delete_compute_state(q->pipe, pipe_cso);
            LeaveCriticalSection(&q->lock);
            return CL_OUT_OF_HOST_MEMORY;
         }
         kernel->csos = grown;
         kernel->cap_csos = new_cap;
      }
      pancl_RetainCommandQueue(q);
      kernel->csos[kernel->num_csos].queue = q;
      kernel->csos[kernel->num_csos].pipe = q->pipe;
      kernel->csos[kernel->num_csos].cso = pipe_cso;
      kernel->num_csos++;
      LeaveCriticalSection(&kernel->cso_lock);
   }

   /* Pack UBO 0 kernel input buffer (scalar values + 64-bit GPU VAs + dynamic local offsets + sysvals). */
   uint32_t ubo_sz = kernel->meta.input_ubo_size;
   if (ubo_sz < 16) ubo_sz = 16;
   uint8_t input_buf[4096];
   if (ubo_sz > sizeof(input_buf)) {
      LeaveCriticalSection(&q->lock);
      return CL_INVALID_ARG_SIZE;
   }
   memset(input_buf, 0, ubo_sz);

   struct pipe_resource *global_res[PANCL_MAX_KERNEL_ARGS];
   uint32_t *global_handles[PANCL_MAX_KERNEL_ARGS];
   unsigned num_globals = 0;
   uint32_t dyn_shared_off = kernel->meta.static_shared_size;

   struct pipe_sampler_view *rd_views[16];
   memset(rd_views, 0, sizeof(rd_views));
   struct pipe_image_view wr_iviews[16];
   memset(wr_iviews, 0, sizeof(wr_iviews));
   void *bound_samplers[16];
   memset(bound_samplers, 0, sizeof(bound_samplers));
   unsigned max_rd_slot = kernel->meta.num_rd_images;
   unsigned max_wr_slot = kernel->meta.num_wr_images;
   unsigned max_samp_slot = kernel->meta.num_samplers;
   if (max_rd_slot > 16) max_rd_slot = 16;
   if (max_wr_slot > 16) max_wr_slot = 16;
   if (max_samp_slot > 16) max_samp_slot = 16;
   /* Valhall v9 ABI requires a valid sampler at slot 0 for samplerless txf reads. */
   if (max_rd_slot > 0 && max_samp_slot == 0)
      max_samp_slot = 1;

   cl_int bind_err = CL_SUCCESS;
   for (uint32_t i = 0; i < kernel->meta.num_args; ++i) {
      const pancl_arg_desc *desc = &kernel->meta.args[i];
      const pancl_bound_arg *slot = &kernel->args[i];
      if (!slot->is_set) {
         bind_err = CL_INVALID_KERNEL_ARGS;
         break;
      }

      if (desc->kind == PANCL_ARG_IMAGE) {
         struct _cl_mem *im = slot->mem;
         if (!pancl_is_image_mem(im) || !im->res) {
            bind_err = CL_INVALID_MEM_OBJECT;
            break;
         }
         if (desc->off_image_format != UINT32_MAX && desc->off_image_format + 4 <= ubo_sz) {
            uint32_t dt = (uint32_t)im->image_format.image_channel_data_type;
            memcpy(input_buf + desc->off_image_format, &dt, sizeof(dt));
         }
         if (desc->off_image_order != UINT32_MAX && desc->off_image_order + 4 <= ubo_sz) {
            uint32_t ord = (uint32_t)im->image_format.image_channel_order;
            memcpy(input_buf + desc->off_image_order, &ord, sizeof(ord));
         }
         if (!desc->dead && desc->binding != UINT32_MAX) {
            if (desc->image_is_read_only) {
               if (desc->binding < 16) {
                  struct pipe_sampler_view tmpl;
                  u_sampler_view_default_template(&tmpl, im->res, im->pipe_fmt);
                  tmpl.target = im->res->target;
                  if (im->mem_type == CL_MEM_OBJECT_IMAGE1D_BUFFER) {
                     tmpl.u.buf.offset = (unsigned)im->offset;
                     tmpl.u.buf.size = (unsigned)(im->image_desc.image_width * im->element_size);
                  }
                  rd_views[desc->binding] = q->pipe->create_sampler_view(q->pipe, im->res, &tmpl);
                  if (desc->binding + 1 > max_rd_slot) max_rd_slot = desc->binding + 1;
               }
            } else {
               if (desc->binding < 16) {
                  struct pipe_image_view *iv = &wr_iviews[desc->binding];
                  memset(iv, 0, sizeof(*iv));
                  iv->resource = im->res;
                  iv->format = im->pipe_fmt;
                  iv->access = PIPE_IMAGE_ACCESS_READ | PIPE_IMAGE_ACCESS_WRITE;
                  iv->shader_access = PIPE_IMAGE_ACCESS_READ | PIPE_IMAGE_ACCESS_WRITE;
                  if (im->mem_type == CL_MEM_OBJECT_IMAGE1D_BUFFER) {
                     iv->u.buf.offset = (unsigned)im->offset;
                     iv->u.buf.size = (unsigned)(im->image_desc.image_width * im->element_size);
                  } else {
                     iv->u.tex.level = 0;
                     iv->u.tex.first_layer = 0;
                     unsigned layers = (im->mem_type == CL_MEM_OBJECT_IMAGE3D)
                                          ? (unsigned)im->image_desc.image_depth
                                          : (unsigned)im->image_desc.image_array_size;
                     iv->u.tex.last_layer = layers > 0 ? (layers - 1) : 0;
                  }
                  if (desc->binding + 1 > max_wr_slot) max_wr_slot = desc->binding + 1;
               }
            }
         }
         continue;
      }

      if (desc->kind == PANCL_ARG_SAMPLER) {
         if (!slot->sampler) {
            bind_err = CL_INVALID_SAMPLER;
            break;
         }
         if (!desc->dead && desc->binding != UINT32_MAX && desc->binding < 16) {
            struct pipe_sampler_state ps;
            pancl_fill_pipe_sampler_state(&ps,
                                          slot->sampler->normalized_coords != CL_FALSE,
                                          slot->sampler->addressing_mode,
                                          slot->sampler->filter_mode);
            bound_samplers[desc->binding] = q->pipe->create_sampler_state(q->pipe, &ps);
            if (desc->binding + 1 > max_samp_slot) max_samp_slot = desc->binding + 1;
         }
         continue;
      }

      if (desc->dead || desc->ubo_offset == UINT32_MAX)
         continue;

      if (slot->is_local) {
         dyn_shared_off = (dyn_shared_off + 15u) & ~15u;
         uint64_t off64 = dyn_shared_off;
         memcpy(input_buf + desc->ubo_offset, &off64, MIN2(desc->size, sizeof(off64)));
         dyn_shared_off += (uint32_t)slot->local_bytes;
      } else if (slot->is_mem) {
         uint64_t sub_off = slot->mem ? (uint64_t)slot->mem->offset : 0ull;
         memcpy(input_buf + desc->ubo_offset, &sub_off, sizeof(uint64_t));
         if (slot->mem && slot->mem->res) {
            global_res[num_globals] = slot->mem->res;
            global_handles[num_globals] = (uint32_t *)(input_buf + desc->ubo_offset);
            num_globals++;
         }
      } else {
         memcpy(input_buf + desc->ubo_offset, slot->value,
                MIN2(slot->value_size, ubo_sz - desc->ubo_offset));
      }
   }

   if (bind_err != CL_SUCCESS) {
      for (unsigned s = 0; s < 16; ++s) {
         if (rd_views[s]) pipe_sampler_view_reference(&rd_views[s], NULL);
         if (bound_samplers[s]) q->pipe->delete_sampler_state(q->pipe, bound_samplers[s]);
      }
      LeaveCriticalSection(&q->lock);
      return bind_err;
   }

   /* Create inline literal samplers (const sampler_t inside OpenCL C kernels). */
   for (uint32_t i = 0; i < kernel->meta.num_inline_samplers; ++i) {
      const pancl_inline_sampler_desc *is = &kernel->meta.inline_samplers[i];
      if (is->binding < 16 && !bound_samplers[is->binding]) {
         struct pipe_sampler_state ps;
         pancl_fill_pipe_sampler_state(&ps,
                                       is->normalized_coordinates != 0,
                                       pancl_spv_addr_to_cl(is->addressing_mode),
                                       pancl_spv_filter_to_cl(is->filter_mode));
         bound_samplers[is->binding] = q->pipe->create_sampler_state(q->pipe, &ps);
         if (is->binding + 1 > max_samp_slot) max_samp_slot = is->binding + 1;
      }
   }
   if (max_rd_slot > 0 && !bound_samplers[0]) {
      struct pipe_sampler_state ps;
      pancl_fill_pipe_sampler_state(&ps, false, CL_ADDRESS_CLAMP_TO_EDGE, CL_FILTER_NEAREST);
      bound_samplers[0] = q->pipe->create_sampler_state(q->pipe, &ps);
   }

   /* Populate OpenCL internal sysvals if used by the kernel. */
   if (kernel->meta.off_base_global_id != UINT32_MAX) {
      uint64_t v[3] = { goff[0], goff[1], goff[2] };
      memcpy(input_buf + kernel->meta.off_base_global_id, v, sizeof(v));
   }
   if (kernel->meta.off_global_size != UINT32_MAX) {
      uint64_t v[3] = { gsize[0], gsize[1], gsize[2] };
      memcpy(input_buf + kernel->meta.off_global_size, v, sizeof(v));
   }
   if (kernel->meta.off_base_wg_id != UINT32_MAX) {
      uint64_t v[3] = { 0, 0, 0 };
      memcpy(input_buf + kernel->meta.off_base_wg_id, v, sizeof(v));
   }
   if (kernel->meta.off_num_wgs != UINT32_MAX) {
      uint32_t v[3] = {
         (uint32_t)(gsize[0] / lsize[0]),
         (uint32_t)(gsize[1] / lsize[1]),
         (uint32_t)(gsize[2] / lsize[2]),
      };
      memcpy(input_buf + kernel->meta.off_num_wgs, v, sizeof(v));
   }
   if (kernel->meta.off_work_dim != UINT32_MAX) {
      uint8_t wd = (uint8_t)work_dim;
      input_buf[kernel->meta.off_work_dim] = wd;
   }

   /* Patch exact 64-bit Mali GPU VAs directly into input_buf via Panfrost Gallium! */
   if (num_globals > 0)
      q->pipe->set_global_binding(q->pipe, 0, num_globals, global_res, global_handles);
   if (max_rd_slot > 0)
      q->pipe->set_sampler_views(q->pipe, MESA_SHADER_COMPUTE, 0, max_rd_slot, 0, rd_views);
   if (max_wr_slot > 0)
      q->pipe->set_shader_images(q->pipe, MESA_SHADER_COMPUTE, 0, max_wr_slot, 0, wr_iviews);
   if (max_samp_slot > 0)
      q->pipe->bind_sampler_states(q->pipe, MESA_SHADER_COMPUTE, 0, max_samp_slot, bound_samplers);

   struct pipe_constant_buffer cb = {0};
   cb.buffer_size = ubo_sz;
   cb.user_buffer = input_buf;
   q->pipe->set_constant_buffer(q->pipe, MESA_SHADER_COMPUTE, 0, &cb);
   q->pipe->bind_compute_state(q->pipe, pipe_cso);

   struct pipe_grid_info grid = {0};
   grid.work_dim = work_dim;
   grid.block[0] = (uint32_t)lsize[0];
   grid.block[1] = (uint32_t)lsize[1];
   grid.block[2] = (uint32_t)lsize[2];
   grid.grid[0] = (uint32_t)(gsize[0] / lsize[0]);
   grid.grid[1] = (uint32_t)(gsize[1] / lsize[1]);
   grid.grid[2] = (uint32_t)(gsize[2] / lsize[2]);
   grid.variable_shared_mem = dyn_shared_off > kernel->meta.static_shared_size
                                 ? (dyn_shared_off - kernel->meta.static_shared_size)
                                 : 0;

   /* Direct Valhall v9 JM COMPUTE_JOB dispatch (ZERO Vulkan / ZERO PanVK / ZERO clvk!) */
   q->pipe->launch_grid(q->pipe, &grid);

   q->pipe->set_constant_buffer(q->pipe, MESA_SHADER_COMPUTE, 0, NULL);
   if (max_samp_slot > 0)
      q->pipe->bind_sampler_states(q->pipe, MESA_SHADER_COMPUTE, 0, max_samp_slot, NULL);
   if (max_wr_slot > 0)
      q->pipe->set_shader_images(q->pipe, MESA_SHADER_COMPUTE, 0, 0, max_wr_slot, NULL);
   if (max_rd_slot > 0)
      q->pipe->set_sampler_views(q->pipe, MESA_SHADER_COMPUTE, 0, 0, max_rd_slot, NULL);
   for (unsigned s = 0; s < 16; ++s) {
      if (rd_views[s]) pipe_sampler_view_reference(&rd_views[s], NULL);
      if (bound_samplers[s]) q->pipe->delete_sampler_state(q->pipe, bound_samplers[s]);
   }
   if (num_globals > 0)
      q->pipe->set_global_binding(q->pipe, 0, num_globals, NULL, NULL);

   struct pipe_fence_handle *fence = NULL;
   q->pipe->flush(q->pipe, event ? &fence : NULL, 0);
   LeaveCriticalSection(&q->lock);

   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_NDRANGE_KERNEL, fence);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueTask(cl_command_queue q, cl_kernel k,
                  cl_uint num_wait, const cl_event *wait_list, cl_event *event)
{
   size_t one = 1;
   return pancl_EnqueueNDRangeKernel(q, k, 1, NULL, &one, &one, num_wait, wait_list, event);
}

static cl_int CL_API_CALL
pancl_EnqueueMarkerWithWaitList(cl_command_queue q, cl_uint num_wait,
                                const cl_event *wait_list, cl_event *event)
{
   if (num_wait && wait_list) pancl_WaitForEvents(num_wait, wait_list);
   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_MARKER, NULL);
   return CL_SUCCESS;
}

static cl_int CL_API_CALL
pancl_EnqueueBarrierWithWaitList(cl_command_queue q, cl_uint num_wait,
                                 const cl_event *wait_list, cl_event *event)
{
   if (num_wait && wait_list) pancl_WaitForEvents(num_wait, wait_list);
   pancl_Finish(q);
   if (event) *event = pancl_create_complete_event(q, CL_COMMAND_BARRIER, NULL);
   return CL_SUCCESS;
}

/* --- ICD Entrypoints & Dispatch Table --- */

static cl_int CL_API_CALL
pancl_IcdGetPlatformIDsKHR(cl_uint num_entries, cl_platform_id *platforms, cl_uint *num_platforms)
{
   return pancl_GetPlatformIDs(num_entries, platforms, num_platforms);
}

static void * CL_API_CALL
pancl_GetExtensionFunctionAddress(const char *func_name)
{
   if (!func_name) return NULL;
   if (strcmp(func_name, "clIcdGetPlatformIDsKHR") == 0)
      return (void *)pancl_IcdGetPlatformIDsKHR;
   if (strcmp(func_name, "clGetPlatformInfo") == 0)
      return (void *)pancl_GetPlatformInfo;
   return NULL;
}

static void * CL_API_CALL
pancl_GetExtensionFunctionAddressForPlatform(cl_platform_id platform, const char *func_name)
{
   (void)platform;
   return pancl_GetExtensionFunctionAddress(func_name);
}

static void
pancl_init_dispatch_table(void)
{
   memset(&g_dispatch, 0, sizeof(g_dispatch));
   g_dispatch.clGetPlatformIDs = pancl_GetPlatformIDs;
   g_dispatch.clGetPlatformInfo = pancl_GetPlatformInfo;
   g_dispatch.clGetDeviceIDs = pancl_GetDeviceIDs;
   g_dispatch.clGetDeviceInfo = pancl_GetDeviceInfo;
   g_dispatch.clCreateContext = pancl_CreateContext;
   g_dispatch.clCreateContextFromType = pancl_CreateContextFromType;
   g_dispatch.clRetainContext = pancl_RetainContext;
   g_dispatch.clReleaseContext = pancl_ReleaseContext;
   g_dispatch.clGetContextInfo = pancl_GetContextInfo;
   g_dispatch.clCreateCommandQueue = pancl_CreateCommandQueue;
   g_dispatch.clCreateCommandQueueWithProperties = pancl_CreateCommandQueueWithProperties;
   g_dispatch.clRetainCommandQueue = pancl_RetainCommandQueue;
   g_dispatch.clReleaseCommandQueue = pancl_ReleaseCommandQueue;
   g_dispatch.clGetCommandQueueInfo = pancl_GetCommandQueueInfo;
   g_dispatch.clCreateBuffer = pancl_CreateBuffer;
   g_dispatch.clCreateSubBuffer = pancl_CreateSubBuffer;
   g_dispatch.clCreateImage = pancl_CreateImage;
   g_dispatch.clCreateImage2D = pancl_CreateImage2D;
   g_dispatch.clCreateImage3D = pancl_CreateImage3D;
   g_dispatch.clGetSupportedImageFormats = pancl_GetSupportedImageFormats;
   g_dispatch.clGetImageInfo = pancl_GetImageInfo;
   g_dispatch.clRetainMemObject = pancl_RetainMemObject;
   g_dispatch.clReleaseMemObject = pancl_ReleaseMemObject;
   g_dispatch.clGetMemObjectInfo = pancl_GetMemObjectInfo;
   g_dispatch.clCreateSampler = pancl_CreateSampler;
   g_dispatch.clCreateSamplerWithProperties = pancl_CreateSamplerWithProperties;
   g_dispatch.clRetainSampler = pancl_RetainSampler;
   g_dispatch.clReleaseSampler = pancl_ReleaseSampler;
   g_dispatch.clGetSamplerInfo = pancl_GetSamplerInfo;
   g_dispatch.clCreateProgramWithSource = pancl_CreateProgramWithSource;
   g_dispatch.clCreateProgramWithIL = pancl_CreateProgramWithIL;
   g_dispatch.clCreateProgramWithBinary = pancl_CreateProgramWithBinary;
   g_dispatch.clRetainProgram = pancl_RetainProgram;
   g_dispatch.clReleaseProgram = pancl_ReleaseProgram;
   g_dispatch.clBuildProgram = pancl_BuildProgram;
   g_dispatch.clGetProgramInfo = pancl_GetProgramInfo;
   g_dispatch.clGetProgramBuildInfo = pancl_GetProgramBuildInfo;
   g_dispatch.clCreateKernel = pancl_CreateKernel;
   g_dispatch.clCreateKernelsInProgram = pancl_CreateKernelsInProgram;
   g_dispatch.clRetainKernel = pancl_RetainKernel;
   g_dispatch.clReleaseKernel = pancl_ReleaseKernel;
   g_dispatch.clSetKernelArg = pancl_SetKernelArg;
   g_dispatch.clGetKernelInfo = pancl_GetKernelInfo;
   g_dispatch.clGetKernelArgInfo = pancl_GetKernelArgInfo;
   g_dispatch.clGetKernelWorkGroupInfo = pancl_GetKernelWorkGroupInfo;
   g_dispatch.clWaitForEvents = pancl_WaitForEvents;
   g_dispatch.clGetEventInfo = pancl_GetEventInfo;
   g_dispatch.clRetainEvent = pancl_RetainEvent;
   g_dispatch.clReleaseEvent = pancl_ReleaseEvent;
   g_dispatch.clFlush = pancl_Flush;
   g_dispatch.clFinish = pancl_Finish;
   g_dispatch.clEnqueueReadBuffer = pancl_EnqueueReadBuffer;
   g_dispatch.clEnqueueWriteBuffer = pancl_EnqueueWriteBuffer;
   g_dispatch.clEnqueueCopyBuffer = pancl_EnqueueCopyBuffer;
   g_dispatch.clEnqueueFillBuffer = pancl_EnqueueFillBuffer;
   g_dispatch.clEnqueueMapBuffer = pancl_EnqueueMapBuffer;
   g_dispatch.clEnqueueReadImage = pancl_EnqueueReadImage;
   g_dispatch.clEnqueueWriteImage = pancl_EnqueueWriteImage;
   g_dispatch.clEnqueueCopyImage = pancl_EnqueueCopyImage;
   g_dispatch.clEnqueueFillImage = pancl_EnqueueFillImage;
   g_dispatch.clEnqueueCopyImageToBuffer = pancl_EnqueueCopyImageToBuffer;
   g_dispatch.clEnqueueCopyBufferToImage = pancl_EnqueueCopyBufferToImage;
   g_dispatch.clEnqueueMapImage = pancl_EnqueueMapImage;
   g_dispatch.clEnqueueUnmapMemObject = pancl_EnqueueUnmapMemObject;
   g_dispatch.clEnqueueNDRangeKernel = pancl_EnqueueNDRangeKernel;
   g_dispatch.clEnqueueTask = pancl_EnqueueTask;
   g_dispatch.clEnqueueMarkerWithWaitList = pancl_EnqueueMarkerWithWaitList;
   g_dispatch.clEnqueueBarrierWithWaitList = pancl_EnqueueBarrierWithWaitList;
   g_dispatch.clGetExtensionFunctionAddress = pancl_GetExtensionFunctionAddress;
   g_dispatch.clGetExtensionFunctionAddressForPlatform = pancl_GetExtensionFunctionAddressForPlatform;
}

/* Public exported symbols matching pancl.def */
CL_API_ENTRY cl_int CL_API_CALL clGetPlatformIDs(cl_uint n, cl_platform_id *p, cl_uint *r) { return pancl_GetPlatformIDs(n, p, r); }
CL_API_ENTRY cl_int CL_API_CALL clGetPlatformInfo(cl_platform_id p, cl_platform_info i, size_t s, void *v, size_t *r) { return pancl_GetPlatformInfo(p, i, s, v, r); }
CL_API_ENTRY cl_int CL_API_CALL clGetDeviceIDs(cl_platform_id p, cl_device_type t, cl_uint n, cl_device_id *d, cl_uint *r) { return pancl_GetDeviceIDs(p, t, n, d, r); }
CL_API_ENTRY cl_int CL_API_CALL clGetDeviceInfo(cl_device_id d, cl_device_info i, size_t s, void *v, size_t *r) { return pancl_GetDeviceInfo(d, i, s, v, r); }
CL_API_ENTRY cl_context CL_API_CALL clCreateContext(const cl_context_properties *p, cl_uint n, const cl_device_id *d, void (CL_CALLBACK *cb)(const char *, const void *, size_t, void *), void *u, cl_int *e) { return pancl_CreateContext(p, n, d, cb, u, e); }
CL_API_ENTRY cl_context CL_API_CALL clCreateContextFromType(const cl_context_properties *p, cl_device_type t, void (CL_CALLBACK *cb)(const char *, const void *, size_t, void *), void *u, cl_int *e) { return pancl_CreateContextFromType(p, t, cb, u, e); }
CL_API_ENTRY cl_int CL_API_CALL clRetainContext(cl_context c) { return pancl_RetainContext(c); }
CL_API_ENTRY cl_int CL_API_CALL clReleaseContext(cl_context c) { return pancl_ReleaseContext(c); }
CL_API_ENTRY cl_int CL_API_CALL clGetContextInfo(cl_context c, cl_context_info i, size_t s, void *v, size_t *r) { return pancl_GetContextInfo(c, i, s, v, r); }
CL_API_ENTRY cl_command_queue CL_API_CALL clCreateCommandQueue(cl_context c, cl_device_id d, cl_command_queue_properties p, cl_int *e) { return pancl_CreateCommandQueue(c, d, p, e); }
CL_API_ENTRY cl_command_queue CL_API_CALL clCreateCommandQueueWithProperties(cl_context c, cl_device_id d, const cl_queue_properties *p, cl_int *e) { return pancl_CreateCommandQueueWithProperties(c, d, p, e); }
CL_API_ENTRY cl_int CL_API_CALL clRetainCommandQueue(cl_command_queue q) { return pancl_RetainCommandQueue(q); }
CL_API_ENTRY cl_int CL_API_CALL clReleaseCommandQueue(cl_command_queue q) { return pancl_ReleaseCommandQueue(q); }
CL_API_ENTRY cl_int CL_API_CALL clGetCommandQueueInfo(cl_command_queue q, cl_command_queue_info i, size_t s, void *v, size_t *r) { return pancl_GetCommandQueueInfo(q, i, s, v, r); }
CL_API_ENTRY cl_mem CL_API_CALL clCreateBuffer(cl_context c, cl_mem_flags f, size_t s, void *h, cl_int *e) { return pancl_CreateBuffer(c, f, s, h, e); }
CL_API_ENTRY cl_mem CL_API_CALL clCreateSubBuffer(cl_mem b, cl_mem_flags f, cl_buffer_create_type t, const void *i, cl_int *e) { return pancl_CreateSubBuffer(b, f, t, i, e); }
CL_API_ENTRY cl_mem CL_API_CALL clCreateImage(cl_context c, cl_mem_flags f, const cl_image_format *fmt, const cl_image_desc *d, void *h, cl_int *e) { return pancl_CreateImage(c, f, fmt, d, h, e); }
CL_API_ENTRY cl_mem CL_API_CALL clCreateImage2D(cl_context c, cl_mem_flags f, const cl_image_format *fmt, size_t w, size_t ht, size_t rp, void *h, cl_int *e) { return pancl_CreateImage2D(c, f, fmt, w, ht, rp, h, e); }
CL_API_ENTRY cl_mem CL_API_CALL clCreateImage3D(cl_context c, cl_mem_flags f, const cl_image_format *fmt, size_t w, size_t ht, size_t dp, size_t rp, size_t sp, void *h, cl_int *e) { return pancl_CreateImage3D(c, f, fmt, w, ht, dp, rp, sp, h, e); }
CL_API_ENTRY cl_int CL_API_CALL clGetSupportedImageFormats(cl_context c, cl_mem_flags f, cl_mem_object_type t, cl_uint n, cl_image_format *fmts, cl_uint *r) { return pancl_GetSupportedImageFormats(c, f, t, n, fmts, r); }
CL_API_ENTRY cl_int CL_API_CALL clGetImageInfo(cl_mem m, cl_image_info i, size_t s, void *v, size_t *r) { return pancl_GetImageInfo(m, i, s, v, r); }
CL_API_ENTRY cl_int CL_API_CALL clRetainMemObject(cl_mem m) { return pancl_RetainMemObject(m); }
CL_API_ENTRY cl_int CL_API_CALL clReleaseMemObject(cl_mem m) { return pancl_ReleaseMemObject(m); }
CL_API_ENTRY cl_int CL_API_CALL clGetMemObjectInfo(cl_mem m, cl_mem_info i, size_t s, void *v, size_t *r) { return pancl_GetMemObjectInfo(m, i, s, v, r); }
CL_API_ENTRY cl_sampler CL_API_CALL clCreateSampler(cl_context c, cl_bool nc, cl_addressing_mode am, cl_filter_mode fm, cl_int *e) { return pancl_CreateSampler(c, nc, am, fm, e); }
CL_API_ENTRY cl_sampler CL_API_CALL clCreateSamplerWithProperties(cl_context c, const cl_sampler_properties *p, cl_int *e) { return pancl_CreateSamplerWithProperties(c, p, e); }
CL_API_ENTRY cl_int CL_API_CALL clRetainSampler(cl_sampler s) { return pancl_RetainSampler(s); }
CL_API_ENTRY cl_int CL_API_CALL clReleaseSampler(cl_sampler s) { return pancl_ReleaseSampler(s); }
CL_API_ENTRY cl_int CL_API_CALL clGetSamplerInfo(cl_sampler s, cl_sampler_info i, size_t sz, void *v, size_t *r) { return pancl_GetSamplerInfo(s, i, sz, v, r); }
CL_API_ENTRY cl_program CL_API_CALL clCreateProgramWithSource(cl_context c, cl_uint n, const char **s, const size_t *l, cl_int *e) { return pancl_CreateProgramWithSource(c, n, s, l, e); }
CL_API_ENTRY cl_program CL_API_CALL clCreateProgramWithIL(cl_context c, const void *il, size_t l, cl_int *e) { return pancl_CreateProgramWithIL(c, il, l, e); }
CL_API_ENTRY cl_program CL_API_CALL clCreateProgramWithBinary(cl_context c, cl_uint n, const cl_device_id *d, const size_t *l, const unsigned char **b, cl_int *bs, cl_int *e) { return pancl_CreateProgramWithBinary(c, n, d, l, b, bs, e); }
CL_API_ENTRY cl_int CL_API_CALL clRetainProgram(cl_program p) { return pancl_RetainProgram(p); }
CL_API_ENTRY cl_int CL_API_CALL clReleaseProgram(cl_program p) { return pancl_ReleaseProgram(p); }
CL_API_ENTRY cl_int CL_API_CALL clBuildProgram(cl_program p, cl_uint n, const cl_device_id *d, const char *o, void (CL_CALLBACK *cb)(cl_program, void *), void *u) { return pancl_BuildProgram(p, n, d, o, cb, u); }
CL_API_ENTRY cl_int CL_API_CALL clGetProgramInfo(cl_program p, cl_program_info i, size_t s, void *v, size_t *r) { return pancl_GetProgramInfo(p, i, s, v, r); }
CL_API_ENTRY cl_int CL_API_CALL clGetProgramBuildInfo(cl_program p, cl_device_id d, cl_program_build_info i, size_t s, void *v, size_t *r) { return pancl_GetProgramBuildInfo(p, d, i, s, v, r); }
CL_API_ENTRY cl_kernel CL_API_CALL clCreateKernel(cl_program p, const char *n, cl_int *e) { return pancl_CreateKernel(p, n, e); }
CL_API_ENTRY cl_int CL_API_CALL clCreateKernelsInProgram(cl_program p, cl_uint n, cl_kernel *k, cl_uint *r) { return pancl_CreateKernelsInProgram(p, n, k, r); }
CL_API_ENTRY cl_int CL_API_CALL clRetainKernel(cl_kernel k) { return pancl_RetainKernel(k); }
CL_API_ENTRY cl_int CL_API_CALL clReleaseKernel(cl_kernel k) { return pancl_ReleaseKernel(k); }
CL_API_ENTRY cl_int CL_API_CALL clSetKernelArg(cl_kernel k, cl_uint i, size_t s, const void *v) { return pancl_SetKernelArg(k, i, s, v); }
CL_API_ENTRY cl_int CL_API_CALL clGetKernelInfo(cl_kernel k, cl_kernel_info i, size_t s, void *v, size_t *r) { return pancl_GetKernelInfo(k, i, s, v, r); }
CL_API_ENTRY cl_int CL_API_CALL clGetKernelArgInfo(cl_kernel k, cl_uint a, cl_kernel_arg_info i, size_t s, void *v, size_t *r) { return pancl_GetKernelArgInfo(k, a, i, s, v, r); }
CL_API_ENTRY cl_int CL_API_CALL clGetKernelWorkGroupInfo(cl_kernel k, cl_device_id d, cl_kernel_work_group_info i, size_t s, void *v, size_t *r) { return pancl_GetKernelWorkGroupInfo(k, d, i, s, v, r); }
CL_API_ENTRY cl_int CL_API_CALL clWaitForEvents(cl_uint n, const cl_event *e) { return pancl_WaitForEvents(n, e); }
CL_API_ENTRY cl_int CL_API_CALL clGetEventInfo(cl_event ev, cl_event_info i, size_t s, void *v, size_t *r) { return pancl_GetEventInfo(ev, i, s, v, r); }
CL_API_ENTRY cl_int CL_API_CALL clRetainEvent(cl_event ev) { return pancl_RetainEvent(ev); }
CL_API_ENTRY cl_int CL_API_CALL clReleaseEvent(cl_event ev) { return pancl_ReleaseEvent(ev); }
CL_API_ENTRY cl_int CL_API_CALL clFlush(cl_command_queue q) { return pancl_Flush(q); }
CL_API_ENTRY cl_int CL_API_CALL clFinish(cl_command_queue q) { return pancl_Finish(q); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueReadBuffer(cl_command_queue q, cl_mem b, cl_bool bl, size_t o, size_t s, void *p, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueReadBuffer(q, b, bl, o, s, p, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueWriteBuffer(cl_command_queue q, cl_mem b, cl_bool bl, size_t o, size_t s, const void *p, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueWriteBuffer(q, b, bl, o, s, p, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueCopyBuffer(cl_command_queue q, cl_mem s, cl_mem d, size_t so, size_t doff, size_t sz, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueCopyBuffer(q, s, d, so, doff, sz, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueFillBuffer(cl_command_queue q, cl_mem b, const void *pat, size_t ps, size_t o, size_t s, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueFillBuffer(q, b, pat, ps, o, s, nw, wl, ev); }
CL_API_ENTRY void * CL_API_CALL clEnqueueMapBuffer(cl_command_queue q, cl_mem b, cl_bool bl, cl_map_flags mf, size_t o, size_t s, cl_uint nw, const cl_event *wl, cl_event *ev, cl_int *err) { return pancl_EnqueueMapBuffer(q, b, bl, mf, o, s, nw, wl, ev, err); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueReadImage(cl_command_queue q, cl_mem im, cl_bool bl, const size_t o[3], const size_t r[3], size_t rp, size_t sp, void *p, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueReadImage(q, im, bl, o, r, rp, sp, p, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueWriteImage(cl_command_queue q, cl_mem im, cl_bool bl, const size_t o[3], const size_t r[3], size_t rp, size_t sp, const void *p, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueWriteImage(q, im, bl, o, r, rp, sp, p, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueCopyImage(cl_command_queue q, cl_mem s, cl_mem d, const size_t so[3], const size_t doff[3], const size_t r[3], cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueCopyImage(q, s, d, so, doff, r, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueFillImage(cl_command_queue q, cl_mem im, const void *fc, const size_t o[3], const size_t r[3], cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueFillImage(q, im, fc, o, r, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueCopyImageToBuffer(cl_command_queue q, cl_mem s, cl_mem d, const size_t so[3], const size_t r[3], size_t doff, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueCopyImageToBuffer(q, s, d, so, r, doff, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueCopyBufferToImage(cl_command_queue q, cl_mem s, cl_mem d, size_t so, const size_t doff[3], const size_t r[3], cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueCopyBufferToImage(q, s, d, so, doff, r, nw, wl, ev); }
CL_API_ENTRY void * CL_API_CALL clEnqueueMapImage(cl_command_queue q, cl_mem im, cl_bool bl, cl_map_flags mf, const size_t o[3], const size_t r[3], size_t *rp, size_t *sp, cl_uint nw, const cl_event *wl, cl_event *ev, cl_int *err) { return pancl_EnqueueMapImage(q, im, bl, mf, o, r, rp, sp, nw, wl, ev, err); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueUnmapMemObject(cl_command_queue q, cl_mem b, void *p, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueUnmapMemObject(q, b, p, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueNDRangeKernel(cl_command_queue q, cl_kernel k, cl_uint d, const size_t *go, const size_t *gs, const size_t *ls, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueNDRangeKernel(q, k, d, go, gs, ls, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueTask(cl_command_queue q, cl_kernel k, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueTask(q, k, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueMarkerWithWaitList(cl_command_queue q, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueMarkerWithWaitList(q, nw, wl, ev); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueBarrierWithWaitList(cl_command_queue q, cl_uint nw, const cl_event *wl, cl_event *ev) { return pancl_EnqueueBarrierWithWaitList(q, nw, wl, ev); }
CL_API_ENTRY void * CL_API_CALL clGetExtensionFunctionAddress(const char *n) { return pancl_GetExtensionFunctionAddress(n); }
CL_API_ENTRY void * CL_API_CALL clGetExtensionFunctionAddressForPlatform(cl_platform_id p, const char *n) { return pancl_GetExtensionFunctionAddressForPlatform(p, n); }
CL_API_ENTRY cl_int CL_API_CALL clIcdGetPlatformIDsKHR(cl_uint n, cl_platform_id *p, cl_uint *r) { return pancl_IcdGetPlatformIDsKHR(n, p, r); }

BOOL WINAPI
DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
   (void)hinstDLL;
   (void)lpvReserved;
   if (fdwReason == DLL_PROCESS_ATTACH) {
      pancl_init_dispatch_table();
   }
   return TRUE;
}
