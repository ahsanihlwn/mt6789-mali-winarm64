/*
 * Offline Valhall v9 OpenCL SPIR-V -> NIR -> Mali-G57 MC2 ISA Self-Test
 *
 * Proves end-to-end (ZERO Vulkan, ZERO PanVK, ZERO clvk, ZERO tablet needed):
 *   1. OpenCL SPIR-V binary parsing (`OpEntryPoint Kernel`, 64-bit CrossWorkgroup ptrs)
 *   2. Mesa `spirv_to_nir(NIR_SPIRV_OPENCL)` + Rusticl-equivalent Panfrost NIR lowering
 *   3. Direct compilation to real ARM Mali-G57 MC2 (Valhall v9, GPU_ID 0x90930010)
 *      machine code via `pan_shader_compile()` + real `disassemble_valhall()` dump!
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pancl_spirv.h"

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/spirv/spirv.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/bifrost/valhall/disassemble.h"

/* ARM Mali-G57 MC2 r0p0 (MediaTek MT6789): Arch 9, Prod 0x9093, Rev 0x0010 */
#define MALI_G57_MC2_GPU_ID 0x90930010ull

typedef struct spv_builder {
   uint32_t words[2048];
   size_t count;
} spv_builder;

static void
spv_emit(spv_builder *b, uint32_t w)
{
   b->words[b->count++] = w;
}

static void
spv_op(spv_builder *b, uint16_t op, uint16_t wc)
{
   spv_emit(b, ((uint32_t)wc << 16) | op);
}

static uint16_t
spv_str_words(const char *s)
{
   return (uint16_t)((strlen(s) + 4) / 4);
}

static void
spv_emit_str(spv_builder *b, const char *s)
{
   size_t len = strlen(s) + 1;
   uint16_t nw = (uint16_t)((len + 3) / 4);
   for (uint16_t i = 0; i < nw; ++i) {
      uint32_t w = 0;
      for (uint32_t k = 0; k < 4; ++k) {
         size_t idx = (size_t)i * 4 + k;
         if (idx < len)
            w |= ((uint32_t)(uint8_t)s[idx]) << (8 * k);
      }
      spv_emit(b, w);
   }
}

/*
 * Builds a valid OpenCL SPIR-V 1.2 Physical64 module for:
 *   __kernel void saxpy(__global const float *x,
 *                       __global float *y,
 *                       float alpha) {
 *       ulong gid = get_global_id(0);
 *       y[gid] = alpha * x[gid] + y[gid];
 *   }
 */
static void
build_saxpy_spirv(spv_builder *b)
{
   b->count = 0;
   /* Header */
   spv_emit(b, SpvMagicNumber);
   spv_emit(b, 0x00010200u); /* SPIR-V 1.2 */
   spv_emit(b, 0);           /* generator */
   spv_emit(b, 40);          /* bound */
   spv_emit(b, 0);           /* schema */

   /* Capabilities: Addresses, Linkage, Kernel, Int64 */
   spv_op(b, SpvOpCapability, 2); spv_emit(b, SpvCapabilityAddresses);
   spv_op(b, SpvOpCapability, 2); spv_emit(b, SpvCapabilityKernel);
   spv_op(b, SpvOpCapability, 2); spv_emit(b, SpvCapabilityInt64);

   /* MemoryModel Physical64 OpenCL */
   spv_op(b, SpvOpMemoryModel, 3);
   spv_emit(b, SpvAddressingModelPhysical64);
   spv_emit(b, SpvMemoryModelOpenCL);

   /* OpEntryPoint Kernel %10 "saxpy" %4 (GlobalInvocationId) */
   const char *ep_name = "saxpy";
   spv_op(b, SpvOpEntryPoint, (uint16_t)(4 + spv_str_words(ep_name)));
   spv_emit(b, SpvExecutionModelKernel);
   spv_emit(b, 10);
   spv_emit_str(b, ep_name);
   spv_emit(b, 4);

   /* Debug names */
   spv_op(b, SpvOpName, (uint16_t)(2 + spv_str_words("x"))); spv_emit(b, 11); spv_emit_str(b, "x");
   spv_op(b, SpvOpName, (uint16_t)(2 + spv_str_words("y"))); spv_emit(b, 12); spv_emit_str(b, "y");
   spv_op(b, SpvOpName, (uint16_t)(2 + spv_str_words("alpha"))); spv_emit(b, 13); spv_emit_str(b, "alpha");

   /* Decorate %4 BuiltIn GlobalInvocationId */
   spv_op(b, SpvOpDecorate, 4);
   spv_emit(b, 4);
   spv_emit(b, SpvDecorationBuiltIn);
   spv_emit(b, SpvBuiltInGlobalInvocationId);

   /* Types */
   /* %1 = void */
   spv_op(b, SpvOpTypeVoid, 2); spv_emit(b, 1);
   /* %2 = uint64 */
   spv_op(b, SpvOpTypeInt, 4); spv_emit(b, 2); spv_emit(b, 64); spv_emit(b, 0);
   /* %3 = v3uint64 */
   spv_op(b, SpvOpTypeVector, 4); spv_emit(b, 3); spv_emit(b, 2); spv_emit(b, 3);
   /* %5 = ptr Input v3uint64 */
   spv_op(b, SpvOpTypePointer, 4); spv_emit(b, 5); spv_emit(b, SpvStorageClassInput); spv_emit(b, 3);
   /* %6 = float32 */
   spv_op(b, SpvOpTypeFloat, 3); spv_emit(b, 6); spv_emit(b, 32);
   /* %7 = ptr CrossWorkgroup float32 */
   spv_op(b, SpvOpTypePointer, 4); spv_emit(b, 7); spv_emit(b, SpvStorageClassCrossWorkgroup); spv_emit(b, 6);
   /* %8 = func void (%7, %7, %6) */
   spv_op(b, SpvOpTypeFunction, 6);
   spv_emit(b, 8); spv_emit(b, 1); spv_emit(b, 7); spv_emit(b, 7); spv_emit(b, 6);

   /* %4 = Variable Input %5 */
   spv_op(b, SpvOpVariable, 4); spv_emit(b, 5); spv_emit(b, 4); spv_emit(b, SpvStorageClassInput);

   /* Function %10 (saxpy) */
   spv_op(b, SpvOpFunction, 5);
   spv_emit(b, 1); spv_emit(b, 10); spv_emit(b, SpvFunctionControlMaskNone); spv_emit(b, 8);
   spv_op(b, SpvOpFunctionParameter, 3); spv_emit(b, 7); spv_emit(b, 11); /* x */
   spv_op(b, SpvOpFunctionParameter, 3); spv_emit(b, 7); spv_emit(b, 12); /* y */
   spv_op(b, SpvOpFunctionParameter, 3); spv_emit(b, 6); spv_emit(b, 13); /* alpha */

   /* %14 = Label */
   spv_op(b, SpvOpLabel, 2); spv_emit(b, 14);
   /* %15 = Load %3 %4 */
   spv_op(b, SpvOpLoad, 4); spv_emit(b, 3); spv_emit(b, 15); spv_emit(b, 4);
   /* %16 = CompositeExtract %2 %15 0 (gid.x) */
   spv_op(b, SpvOpCompositeExtract, 5); spv_emit(b, 2); spv_emit(b, 16); spv_emit(b, 15); spv_emit(b, 0);
   /* %17 = InBoundsPtrAccessChain %7 %11 %16 (&x[gid]) */
   spv_op(b, SpvOpInBoundsPtrAccessChain, 5); spv_emit(b, 7); spv_emit(b, 17); spv_emit(b, 11); spv_emit(b, 16);
   /* %18 = InBoundsPtrAccessChain %7 %12 %16 (&y[gid]) */
   spv_op(b, SpvOpInBoundsPtrAccessChain, 5); spv_emit(b, 7); spv_emit(b, 18); spv_emit(b, 12); spv_emit(b, 16);
   /* %19 = Load %6 %17 (x[gid]) Aligned 4 */
   spv_op(b, SpvOpLoad, 6); spv_emit(b, 6); spv_emit(b, 19); spv_emit(b, 17); spv_emit(b, SpvMemoryAccessAlignedMask); spv_emit(b, 4);
   /* %20 = Load %6 %18 (y[gid]) Aligned 4 */
   spv_op(b, SpvOpLoad, 6); spv_emit(b, 6); spv_emit(b, 20); spv_emit(b, 18); spv_emit(b, SpvMemoryAccessAlignedMask); spv_emit(b, 4);
   /* %21 = FMul %6 %13 %19 (alpha * x[gid]) */
   spv_op(b, SpvOpFMul, 5); spv_emit(b, 6); spv_emit(b, 21); spv_emit(b, 13); spv_emit(b, 19);
   /* %22 = FAdd %6 %21 %20 */
   spv_op(b, SpvOpFAdd, 5); spv_emit(b, 6); spv_emit(b, 22); spv_emit(b, 21); spv_emit(b, 20);
   /* Store %18 %22 Aligned 4 */
   spv_op(b, SpvOpStore, 5); spv_emit(b, 18); spv_emit(b, 22); spv_emit(b, SpvMemoryAccessAlignedMask); spv_emit(b, 4);
   spv_op(b, SpvOpReturn, 1);
   spv_op(b, SpvOpFunctionEnd, 1);
}

/*
 * Builds a valid OpenCL SPIR-V 1.2 Physical64 module using __local shared memory
 * and a workgroup barrier:
 *   __kernel void local_swap(__global const uint *in,
 *                            __global uint *out) {
 *       __local uint scratch[64];
 *       ulong lid = get_local_id(0);
 *       ulong gid = get_global_id(0);
 *       scratch[lid] = in[gid];
 *       barrier(CLK_LOCAL_MEM_FENCE);
 *       out[gid] = scratch[63 - lid];
 *   }
 */
static void
build_local_barrier_spirv(spv_builder *b)
{
   b->count = 0;
   spv_emit(b, SpvMagicNumber);
   spv_emit(b, 0x00010200u);
   spv_emit(b, 0);
   spv_emit(b, 64);
   spv_emit(b, 0);

   spv_op(b, SpvOpCapability, 2); spv_emit(b, SpvCapabilityAddresses);
   spv_op(b, SpvOpCapability, 2); spv_emit(b, SpvCapabilityKernel);
   spv_op(b, SpvOpCapability, 2); spv_emit(b, SpvCapabilityInt64);

   spv_op(b, SpvOpMemoryModel, 3);
   spv_emit(b, SpvAddressingModelPhysical64);
   spv_emit(b, SpvMemoryModelOpenCL);

   const char *ep_name = "local_swap";
   spv_op(b, SpvOpEntryPoint, (uint16_t)(5 + spv_str_words(ep_name)));
   spv_emit(b, SpvExecutionModelKernel);
   spv_emit(b, 20);
   spv_emit_str(b, ep_name);
   spv_emit(b, 4);
   spv_emit(b, 5);

   spv_op(b, SpvOpExecutionMode, 6);
   spv_emit(b, 20); spv_emit(b, SpvExecutionModeLocalSize);
   spv_emit(b, 64); spv_emit(b, 1); spv_emit(b, 1);

   spv_op(b, SpvOpDecorate, 4); spv_emit(b, 4); spv_emit(b, SpvDecorationBuiltIn); spv_emit(b, SpvBuiltInGlobalInvocationId);
   spv_op(b, SpvOpDecorate, 4); spv_emit(b, 5); spv_emit(b, SpvDecorationBuiltIn); spv_emit(b, SpvBuiltInLocalInvocationId);

   /* Types */
   spv_op(b, SpvOpTypeVoid, 2); spv_emit(b, 1);
   spv_op(b, SpvOpTypeInt, 4); spv_emit(b, 2); spv_emit(b, 64); spv_emit(b, 0); /* u64 */
   spv_op(b, SpvOpTypeVector, 4); spv_emit(b, 3); spv_emit(b, 2); spv_emit(b, 3); /* v3u64 */
   spv_op(b, SpvOpTypePointer, 4); spv_emit(b, 6); spv_emit(b, SpvStorageClassInput); spv_emit(b, 3);
   spv_op(b, SpvOpTypeInt, 4); spv_emit(b, 7); spv_emit(b, 32); spv_emit(b, 0); /* u32 */
   spv_op(b, SpvOpTypePointer, 4); spv_emit(b, 8); spv_emit(b, SpvStorageClassCrossWorkgroup); spv_emit(b, 7);
   spv_op(b, SpvOpConstant, 4); spv_emit(b, 7); spv_emit(b, 9); spv_emit(b, 64); /* u32(64) */
   spv_op(b, SpvOpTypeArray, 4); spv_emit(b, 10); spv_emit(b, 7); spv_emit(b, 9); /* u32[64] */
   spv_op(b, SpvOpTypePointer, 4); spv_emit(b, 11); spv_emit(b, SpvStorageClassWorkgroup); spv_emit(b, 10);
   spv_op(b, SpvOpTypePointer, 4); spv_emit(b, 12); spv_emit(b, SpvStorageClassWorkgroup); spv_emit(b, 7);
   spv_op(b, SpvOpTypeFunction, 5); spv_emit(b, 13); spv_emit(b, 1); spv_emit(b, 8); spv_emit(b, 8);

   /* Constants for barrier & index */
   spv_op(b, SpvOpConstant, 4); spv_emit(b, 7); spv_emit(b, 14); spv_emit(b, SpvScopeWorkgroup); /* scope=2 */
   spv_op(b, SpvOpConstant, 4); spv_emit(b, 7); spv_emit(b, 15); spv_emit(b, SpvMemorySemanticsAcquireReleaseMask | SpvMemorySemanticsWorkgroupMemoryMask);
   spv_op(b, SpvOpConstant, 5); spv_emit(b, 2); spv_emit(b, 16); spv_emit(b, 63); spv_emit(b, 0); /* u64(63) */

   /* Variables */
   spv_op(b, SpvOpVariable, 4); spv_emit(b, 6); spv_emit(b, 4); spv_emit(b, SpvStorageClassInput);
   spv_op(b, SpvOpVariable, 4); spv_emit(b, 6); spv_emit(b, 5); spv_emit(b, SpvStorageClassInput);
   spv_op(b, SpvOpVariable, 4); spv_emit(b, 11); spv_emit(b, 17); spv_emit(b, SpvStorageClassWorkgroup);

   /* Function %20 */
   spv_op(b, SpvOpFunction, 5); spv_emit(b, 1); spv_emit(b, 20); spv_emit(b, 0); spv_emit(b, 13);
   spv_op(b, SpvOpFunctionParameter, 3); spv_emit(b, 8); spv_emit(b, 21); /* in */
   spv_op(b, SpvOpFunctionParameter, 3); spv_emit(b, 8); spv_emit(b, 22); /* out */

   spv_op(b, SpvOpLabel, 2); spv_emit(b, 23);
   spv_op(b, SpvOpLoad, 4); spv_emit(b, 3); spv_emit(b, 24); spv_emit(b, 4);
   spv_op(b, SpvOpCompositeExtract, 5); spv_emit(b, 2); spv_emit(b, 25); spv_emit(b, 24); spv_emit(b, 0); /* gid */
   spv_op(b, SpvOpLoad, 4); spv_emit(b, 3); spv_emit(b, 26); spv_emit(b, 5);
   spv_op(b, SpvOpCompositeExtract, 5); spv_emit(b, 2); spv_emit(b, 27); spv_emit(b, 26); spv_emit(b, 0); /* lid */

   spv_op(b, SpvOpInBoundsPtrAccessChain, 5); spv_emit(b, 8); spv_emit(b, 28); spv_emit(b, 21); spv_emit(b, 25);
   spv_op(b, SpvOpLoad, 6); spv_emit(b, 7); spv_emit(b, 29); spv_emit(b, 28); spv_emit(b, SpvMemoryAccessAlignedMask); spv_emit(b, 4);
   spv_op(b, SpvOpInBoundsAccessChain, 5); spv_emit(b, 12); spv_emit(b, 30); spv_emit(b, 17); spv_emit(b, 27);
   spv_op(b, SpvOpStore, 5); spv_emit(b, 30); spv_emit(b, 29); spv_emit(b, SpvMemoryAccessAlignedMask); spv_emit(b, 4);

   spv_op(b, SpvOpControlBarrier, 4); spv_emit(b, 14); spv_emit(b, 14); spv_emit(b, 15);

   spv_op(b, SpvOpISub, 5); spv_emit(b, 2); spv_emit(b, 31); spv_emit(b, 16); spv_emit(b, 27);
   spv_op(b, SpvOpInBoundsAccessChain, 5); spv_emit(b, 12); spv_emit(b, 32); spv_emit(b, 17); spv_emit(b, 31);
   spv_op(b, SpvOpLoad, 6); spv_emit(b, 7); spv_emit(b, 33); spv_emit(b, 32); spv_emit(b, SpvMemoryAccessAlignedMask); spv_emit(b, 4);
   spv_op(b, SpvOpInBoundsPtrAccessChain, 5); spv_emit(b, 8); spv_emit(b, 34); spv_emit(b, 22); spv_emit(b, 25);
   spv_op(b, SpvOpStore, 5); spv_emit(b, 34); spv_emit(b, 33); spv_emit(b, SpvMemoryAccessAlignedMask); spv_emit(b, 4);
   spv_op(b, SpvOpReturn, 1);
   spv_op(b, SpvOpFunctionEnd, 1);
}

static bool
run_kernel_test(const char *label, const spv_builder *spv,
                uint32_t expected_args, uint32_t min_shared_bytes)
{
   printf("\n=== PanCL Direct Valhall v9 Test: %s ===\n", label);
   pancl_spirv_module_info info;
   char err[512] = {0};

   if (!pancl_spirv_inspect(spv->words, spv->count, &info, err, sizeof(err))) {
      fprintf(stderr, "FAIL inspect: %s\n", err);
      return false;
   }
   printf("SPIR-V inspected: kernels=%u name='%s' args=%u local_size=(%u,%u,%u)\n",
          info.num_kernels, info.kernels[0].name, info.kernels[0].num_args,
          info.kernels[0].local_size[0], info.kernels[0].local_size[1], info.kernels[0].local_size[2]);

   if (info.num_kernels != 1 || info.kernels[0].num_args != expected_args) {
      fprintf(stderr, "FAIL unexpected kernel/arg count\n");
      return false;
   }

   const nir_shader_compiler_options *opts =
      pan_get_nir_shader_compiler_options(9, MESA_SHADER_COMPUTE, false);
   if (!opts) {
      fprintf(stderr, "FAIL pan_get_nir_shader_compiler_options returned NULL\n");
      return false;
   }

   pancl_kernel_meta meta = info.kernels[0];
   nir_shader *nir = pancl_spirv_compile_to_nir(
      spv->words, spv->count, &meta, opts, 64, err, sizeof(err));
   if (!nir) {
      fprintf(stderr, "FAIL spirv_to_nir: %s\n", err);
      return false;
   }

   printf("NIR lowered: input_ubo_size=%u B, static_shared_size=%u B\n",
          meta.input_ubo_size, meta.static_shared_size);
   for (uint32_t i = 0; i < meta.num_args; ++i) {
      printf("  arg[%u] '%s' kind=%d size=%u ubo_off=%u dead=%d\n",
             i, meta.args[i].name, (int)meta.args[i].kind,
             meta.args[i].size, meta.args[i].ubo_offset, meta.args[i].dead ? 1 : 0);
      if (meta.args[i].dead || meta.args[i].ubo_offset == UINT32_MAX) {
         fprintf(stderr, "FAIL live arg %u missing UBO offset\n", i);
         ralloc_free(nir);
         return false;
      }
   }

   if (meta.static_shared_size < min_shared_bytes) {
      fprintf(stderr, "FAIL static_shared_size=%u < expected %u\n",
              meta.static_shared_size, min_shared_bytes);
      ralloc_free(nir);
      return false;
   }

   uint8_t code[16384];
   pancl_valhall_compile_stats stats = {0};
   if (!pancl_compile_nir_to_valhall(nir, MALI_G57_MC2_GPU_ID,
                                     code, sizeof(code), &stats,
                                     err, sizeof(err))) {
      fprintf(stderr, "FAIL Valhall v9 compile: %s\n", err);
      ralloc_free(nir);
      return false;
   }
   ralloc_free(nir);

   printf("Valhall v9 ISA (GPU_ID=0x%08llX Mali-G57 MC2): %u bytes (%u 64-bit instructions), "
          "regs=%u, tls=%u B, wls=%u B, ubos=%u, fau=%u\n",
          (unsigned long long)MALI_G57_MC2_GPU_ID,
          stats.code_bytes, stats.code_bytes / 8u,
          stats.work_reg_count, stats.tls_size, stats.wls_size,
          stats.ubo_count, stats.fau_count);

   if (stats.code_bytes == 0 || (stats.code_bytes % 8u) != 0) {
      fprintf(stderr, "FAIL invalid Valhall instruction alignment (%u B)\n", stats.code_bytes);
      return false;
   }

   printf("--- Disassembled ARM Mali-G57 MC2 Valhall v9 Machine Code ---\n");
   disassemble_valhall(stdout, (const uint64_t *)code, stats.code_bytes, true);
   printf("PASS: %s\n", label);
   return true;
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   spv_builder spv_saxpy;
   build_saxpy_spirv(&spv_saxpy);

   spv_builder spv_local;
   build_local_barrier_spirv(&spv_local);

   bool ok1 = run_kernel_test("OpenCL 64-bit Global SAXPY", &spv_saxpy, 3, 0);
   bool ok2 = run_kernel_test("OpenCL __local Shared Memory + Barrier", &spv_local, 2, 256);

   glsl_type_singleton_decref();

   if (ok1 && ok2) {
      printf("\nPANCL_VALHALL_SELFTEST=PASS (2/2 kernels compiled directly to Mali-G57 Valhall v9 ISA, ZERO Vulkan/clvk)\n");
      return 0;
   }
   fprintf(stderr, "\nPANCL_VALHALL_SELFTEST=FAIL\n");
   return 1;
}
