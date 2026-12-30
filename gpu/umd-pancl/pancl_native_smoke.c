/*
 * Stage B Native Tablet Smoke Test for Direct PanCL OpenCL 3.0 ICD
 * (ZERO registry edits, ZERO vulkan-1.dll, ZERO clspv.exe)
 *
 * Usage on physical MT6789 ARM64 device:
 *   pancl_native_smoke.exe RennsProject_pancl_exp_arm64.dll
 *   pancl_native_smoke.exe RennsProject_pancl_exp_x64.dll
 *
 * Executes two real OpenCL SPIR-V 1.2 Physical64 kernels on ARM Mali-G57 MC2:
 *   1. saxpy (65,536 float elements, 64-bit global pointers + scalar alpha)
 *   2. local_swap (4,096 uint32 elements, 64-lane __local shared memory + barrier)
 * Verifies exact GPU readback and confirms vulkan-1.dll is NEVER loaded.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CL_TARGET_OPENCL_VERSION 300
#include <CL/cl.h>
#include <CL/cl_icd.h>

typedef cl_int (CL_API_CALL *PFN_clIcdGetPlatformIDsKHR)(cl_uint, cl_platform_id *, cl_uint *);

/* Minimal self-contained SPIR-V 1.2 constants (zero Mesa header dependency) */
enum {
   SPV_MAGIC = 0x07230203u,
   OP_NAME = 5,
   OP_EXECUTION_MODE = 16,
   OP_CAPABILITY = 17,
   OP_MEMORY_MODEL = 14,
   OP_ENTRY_POINT = 15,
   OP_TYPE_VOID = 19,
   OP_TYPE_INT = 21,
   OP_TYPE_FLOAT = 22,
   OP_TYPE_VECTOR = 23,
   OP_TYPE_ARRAY = 28,
   OP_TYPE_POINTER = 32,
   OP_TYPE_FUNCTION = 33,
   OP_CONSTANT = 43,
   OP_FUNCTION = 54,
   OP_FUNCTION_PARAMETER = 55,
   OP_FUNCTION_END = 56,
   OP_VARIABLE = 59,
   OP_LOAD = 61,
   OP_STORE = 62,
   OP_INBOUNDS_ACCESS_CHAIN = 66,
   OP_INBOUNDS_PTR_ACCESS_CHAIN = 70,
   OP_DECORATE = 71,
   OP_COMPOSITE_EXTRACT = 81,
   OP_ISUB = 130,
   OP_FADD = 129,
   OP_FMUL = 133,
   OP_CONTROL_BARRIER = 224,
   OP_LABEL = 248,
   OP_RETURN = 253,

   CAP_ADDRESSES = 4,
   CAP_KERNEL = 6,
   CAP_INT64 = 11,
   ADDR_PHYSICAL64 = 2,
   MEM_OPENCL = 2,
   EXEC_KERNEL = 6,
   MODE_LOCAL_SIZE = 17,
   SC_INPUT = 1,
   SC_WORKGROUP = 4,
   SC_CROSS_WORKGROUP = 5,
   DEC_BUILTIN = 11,
   BI_LOCAL_INV_ID = 27,
   BI_GLOBAL_INV_ID = 28,
   SCOPE_WORKGROUP = 2,
   SEM_ACQ_REL_WG = 0x108u,
   MEM_ALIGNED = 2,
};

typedef struct spv_buf {
   uint32_t w[1024];
   size_t n;
} spv_buf;

static void emit(spv_buf *b, uint32_t v) { b->w[b->n++] = v; }
static void op(spv_buf *b, uint16_t code, uint16_t wc) { emit(b, ((uint32_t)wc << 16) | code); }
static uint16_t str_words(const char *s) { return (uint16_t)((strlen(s) + 4) / 4); }
static void emit_str(spv_buf *b, const char *s)
{
   size_t len = strlen(s) + 1;
   uint16_t nw = (uint16_t)((len + 3) / 4);
   for (uint16_t i = 0; i < nw; ++i) {
      uint32_t v = 0;
      for (uint32_t k = 0; k < 4; ++k) {
         size_t idx = (size_t)i * 4 + k;
         if (idx < len) v |= ((uint32_t)(uint8_t)s[idx]) << (8 * k);
      }
      emit(b, v);
   }
}

static void build_saxpy(spv_buf *b)
{
   b->n = 0;
   emit(b, SPV_MAGIC); emit(b, 0x00010200u); emit(b, 0); emit(b, 40); emit(b, 0);
   op(b, OP_CAPABILITY, 2); emit(b, CAP_ADDRESSES);
   op(b, OP_CAPABILITY, 2); emit(b, CAP_KERNEL);
   op(b, OP_CAPABILITY, 2); emit(b, CAP_INT64);
   op(b, OP_MEMORY_MODEL, 3); emit(b, ADDR_PHYSICAL64); emit(b, MEM_OPENCL);
   op(b, OP_ENTRY_POINT, (uint16_t)(4 + str_words("saxpy")));
   emit(b, EXEC_KERNEL); emit(b, 10); emit_str(b, "saxpy"); emit(b, 4);
   op(b, OP_DECORATE, 4); emit(b, 4); emit(b, DEC_BUILTIN); emit(b, BI_GLOBAL_INV_ID);
   op(b, OP_TYPE_VOID, 2); emit(b, 1);
   op(b, OP_TYPE_INT, 4); emit(b, 2); emit(b, 64); emit(b, 0);
   op(b, OP_TYPE_VECTOR, 4); emit(b, 3); emit(b, 2); emit(b, 3);
   op(b, OP_TYPE_POINTER, 4); emit(b, 5); emit(b, SC_INPUT); emit(b, 3);
   op(b, OP_TYPE_FLOAT, 3); emit(b, 6); emit(b, 32);
   op(b, OP_TYPE_POINTER, 4); emit(b, 7); emit(b, SC_CROSS_WORKGROUP); emit(b, 6);
   op(b, OP_TYPE_FUNCTION, 6); emit(b, 8); emit(b, 1); emit(b, 7); emit(b, 7); emit(b, 6);
   op(b, OP_VARIABLE, 4); emit(b, 5); emit(b, 4); emit(b, SC_INPUT);
   op(b, OP_FUNCTION, 5); emit(b, 1); emit(b, 10); emit(b, 0); emit(b, 8);
   op(b, OP_FUNCTION_PARAMETER, 3); emit(b, 7); emit(b, 11);
   op(b, OP_FUNCTION_PARAMETER, 3); emit(b, 7); emit(b, 12);
   op(b, OP_FUNCTION_PARAMETER, 3); emit(b, 6); emit(b, 13);
   op(b, OP_LABEL, 2); emit(b, 14);
   op(b, OP_LOAD, 4); emit(b, 3); emit(b, 15); emit(b, 4);
   op(b, OP_COMPOSITE_EXTRACT, 5); emit(b, 2); emit(b, 16); emit(b, 15); emit(b, 0);
   op(b, OP_INBOUNDS_PTR_ACCESS_CHAIN, 5); emit(b, 7); emit(b, 17); emit(b, 11); emit(b, 16);
   op(b, OP_INBOUNDS_PTR_ACCESS_CHAIN, 5); emit(b, 7); emit(b, 18); emit(b, 12); emit(b, 16);
   op(b, OP_LOAD, 6); emit(b, 6); emit(b, 19); emit(b, 17); emit(b, MEM_ALIGNED); emit(b, 4);
   op(b, OP_LOAD, 6); emit(b, 6); emit(b, 20); emit(b, 18); emit(b, MEM_ALIGNED); emit(b, 4);
   op(b, OP_FMUL, 5); emit(b, 6); emit(b, 21); emit(b, 13); emit(b, 19);
   op(b, OP_FADD, 5); emit(b, 6); emit(b, 22); emit(b, 21); emit(b, 20);
   op(b, OP_STORE, 5); emit(b, 18); emit(b, 22); emit(b, MEM_ALIGNED); emit(b, 4);
   op(b, OP_RETURN, 1);
   op(b, OP_FUNCTION_END, 1);
}

static void build_local_swap(spv_buf *b)
{
   b->n = 0;
   emit(b, SPV_MAGIC); emit(b, 0x00010200u); emit(b, 0); emit(b, 64); emit(b, 0);
   op(b, OP_CAPABILITY, 2); emit(b, CAP_ADDRESSES);
   op(b, OP_CAPABILITY, 2); emit(b, CAP_KERNEL);
   op(b, OP_CAPABILITY, 2); emit(b, CAP_INT64);
   op(b, OP_MEMORY_MODEL, 3); emit(b, ADDR_PHYSICAL64); emit(b, MEM_OPENCL);
   op(b, OP_ENTRY_POINT, (uint16_t)(5 + str_words("local_swap")));
   emit(b, EXEC_KERNEL); emit(b, 20); emit_str(b, "local_swap"); emit(b, 4); emit(b, 5);
   op(b, OP_EXECUTION_MODE, 6); emit(b, 20); emit(b, MODE_LOCAL_SIZE); emit(b, 64); emit(b, 1); emit(b, 1);
   op(b, OP_DECORATE, 4); emit(b, 4); emit(b, DEC_BUILTIN); emit(b, BI_GLOBAL_INV_ID);
   op(b, OP_DECORATE, 4); emit(b, 5); emit(b, DEC_BUILTIN); emit(b, BI_LOCAL_INV_ID);
   op(b, OP_TYPE_VOID, 2); emit(b, 1);
   op(b, OP_TYPE_INT, 4); emit(b, 2); emit(b, 64); emit(b, 0);
   op(b, OP_TYPE_VECTOR, 4); emit(b, 3); emit(b, 2); emit(b, 3);
   op(b, OP_TYPE_POINTER, 4); emit(b, 6); emit(b, SC_INPUT); emit(b, 3);
   op(b, OP_TYPE_INT, 4); emit(b, 7); emit(b, 32); emit(b, 0);
   op(b, OP_TYPE_POINTER, 4); emit(b, 8); emit(b, SC_CROSS_WORKGROUP); emit(b, 7);
   op(b, OP_CONSTANT, 4); emit(b, 7); emit(b, 9); emit(b, 64);
   op(b, OP_TYPE_ARRAY, 4); emit(b, 10); emit(b, 7); emit(b, 9);
   op(b, OP_TYPE_POINTER, 4); emit(b, 11); emit(b, SC_WORKGROUP); emit(b, 10);
   op(b, OP_TYPE_POINTER, 4); emit(b, 12); emit(b, SC_WORKGROUP); emit(b, 7);
   op(b, OP_TYPE_FUNCTION, 5); emit(b, 13); emit(b, 1); emit(b, 8); emit(b, 8);
   op(b, OP_CONSTANT, 4); emit(b, 7); emit(b, 14); emit(b, SCOPE_WORKGROUP);
   op(b, OP_CONSTANT, 4); emit(b, 7); emit(b, 15); emit(b, SEM_ACQ_REL_WG);
   op(b, OP_CONSTANT, 5); emit(b, 2); emit(b, 16); emit(b, 63); emit(b, 0);
   op(b, OP_VARIABLE, 4); emit(b, 6); emit(b, 4); emit(b, SC_INPUT);
   op(b, OP_VARIABLE, 4); emit(b, 6); emit(b, 5); emit(b, SC_INPUT);
   op(b, OP_VARIABLE, 4); emit(b, 11); emit(b, 17); emit(b, SC_WORKGROUP);
   op(b, OP_FUNCTION, 5); emit(b, 1); emit(b, 20); emit(b, 0); emit(b, 13);
   op(b, OP_FUNCTION_PARAMETER, 3); emit(b, 8); emit(b, 21);
   op(b, OP_FUNCTION_PARAMETER, 3); emit(b, 8); emit(b, 22);
   op(b, OP_LABEL, 2); emit(b, 23);
   op(b, OP_LOAD, 4); emit(b, 3); emit(b, 24); emit(b, 4);
   op(b, OP_COMPOSITE_EXTRACT, 5); emit(b, 2); emit(b, 25); emit(b, 24); emit(b, 0);
   op(b, OP_LOAD, 4); emit(b, 3); emit(b, 26); emit(b, 5);
   op(b, OP_COMPOSITE_EXTRACT, 5); emit(b, 2); emit(b, 27); emit(b, 26); emit(b, 0);
   op(b, OP_INBOUNDS_PTR_ACCESS_CHAIN, 5); emit(b, 8); emit(b, 28); emit(b, 21); emit(b, 25);
   op(b, OP_LOAD, 6); emit(b, 7); emit(b, 29); emit(b, 28); emit(b, MEM_ALIGNED); emit(b, 4);
   op(b, OP_INBOUNDS_ACCESS_CHAIN, 5); emit(b, 12); emit(b, 30); emit(b, 17); emit(b, 27);
   op(b, OP_STORE, 5); emit(b, 30); emit(b, 29); emit(b, MEM_ALIGNED); emit(b, 4);
   op(b, OP_CONTROL_BARRIER, 4); emit(b, 14); emit(b, 14); emit(b, 15);
   op(b, OP_ISUB, 5); emit(b, 2); emit(b, 31); emit(b, 16); emit(b, 27);
   op(b, OP_INBOUNDS_ACCESS_CHAIN, 5); emit(b, 12); emit(b, 32); emit(b, 17); emit(b, 31);
   op(b, OP_LOAD, 6); emit(b, 7); emit(b, 33); emit(b, 32); emit(b, MEM_ALIGNED); emit(b, 4);
   op(b, OP_INBOUNDS_PTR_ACCESS_CHAIN, 5); emit(b, 8); emit(b, 34); emit(b, 22); emit(b, 25);
   op(b, OP_STORE, 5); emit(b, 34); emit(b, 33); emit(b, MEM_ALIGNED); emit(b, 4);
   op(b, OP_RETURN, 1);
   op(b, OP_FUNCTION_END, 1);
}

int main(int argc, char **argv)
{
   if (argc < 2) {
      fprintf(stderr, "Usage: %s <path-to-RennsProject_pancl_exp_*.dll>\n", argv[0]);
      return 2;
   }

   HMODULE mod = LoadLibraryA(argv[1]);
   if (!mod) {
      fprintf(stderr, "FAIL: LoadLibraryA('%s') err=%lu\n", argv[1], GetLastError());
      return 1;
   }
   if (GetModuleHandleA("vulkan-1.dll") != NULL) {
      fprintf(stderr, "FAIL: vulkan-1.dll loaded unexpectedly!\n");
      return 1;
   }

   PFN_clIcdGetPlatformIDsKHR pGetPlat =
      (PFN_clIcdGetPlatformIDsKHR)GetProcAddress(mod, "clIcdGetPlatformIDsKHR");
   if (!pGetPlat) {
      fprintf(stderr, "FAIL: clIcdGetPlatformIDsKHR missing\n");
      return 1;
   }

   cl_platform_id plat = NULL;
   cl_uint nplat = 0;
   cl_int err = pGetPlat(1, &plat, &nplat);
   if (err != CL_SUCCESS || nplat == 0 || !plat) {
      printf("NO_MALI_DEVICE: clIcdGetPlatformIDsKHR returned err=%d nplat=%u (run on physical MT6789 ARM64 device)\n",
             err, nplat);
      FreeLibrary(mod);
      return 3;
   }

   const cl_icd_dispatch *d = *(const cl_icd_dispatch * const *)plat;
   cl_device_id dev = NULL;
   cl_uint ndev = 0;
   err = d->clGetDeviceIDs(plat, CL_DEVICE_TYPE_GPU, 1, &dev, &ndev);
   if (err != CL_SUCCESS || !dev) {
      fprintf(stderr, "FAIL: clGetDeviceIDs err=%d\n", err);
      return 1;
   }

   char dev_name[128] = {0};
   d->clGetDeviceInfo(dev, CL_DEVICE_NAME, sizeof(dev_name), dev_name, NULL);
   printf("Device: %s\n", dev_name);

   cl_context ctx = d->clCreateContext(NULL, 1, &dev, NULL, NULL, &err);
   cl_command_queue q = d->clCreateCommandQueueWithProperties(ctx, dev, NULL, &err);
   if (!ctx || !q) {
      fprintf(stderr, "FAIL: create context/queue err=%d\n", err);
      return 1;
   }

   /* Test 1: SAXPY (65,536 floats) */
   const size_t N = 65536;
   float *hx = (float *)malloc(N * sizeof(float));
   float *hy = (float *)malloc(N * sizeof(float));
   float *hout = (float *)malloc(N * sizeof(float));
   const float alpha = 2.5f;
   for (size_t i = 0; i < N; ++i) {
      hx[i] = (float)(i % 97) * 0.25f;
      hy[i] = (float)(i % 53) * 0.5f;
   }

   cl_mem bx = d->clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, N * sizeof(float), hx, &err);
   cl_mem by = d->clCreateBuffer(ctx, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR, N * sizeof(float), hy, &err);

   spv_buf spv1;
   build_saxpy(&spv1);
   cl_program p1 = d->clCreateProgramWithIL(ctx, spv1.w, spv1.n * 4, &err);
   err = d->clBuildProgram(p1, 1, &dev, NULL, NULL, NULL);
   if (err != CL_SUCCESS) {
      char log[1024] = {0};
      d->clGetProgramBuildInfo(p1, dev, CL_PROGRAM_BUILD_LOG, sizeof(log), log, NULL);
      fprintf(stderr, "FAIL saxpy build err=%d: %s\n", err, log);
      return 1;
   }
   cl_kernel k1 = d->clCreateKernel(p1, "saxpy", &err);
   d->clSetKernelArg(k1, 0, sizeof(cl_mem), &bx);
   d->clSetKernelArg(k1, 1, sizeof(cl_mem), &by);
   d->clSetKernelArg(k1, 2, sizeof(float), &alpha);

   size_t g1 = N, l1 = 64;
   err = d->clEnqueueNDRangeKernel(q, k1, 1, NULL, &g1, &l1, 0, NULL, NULL);
   err |= d->clEnqueueReadBuffer(q, by, CL_TRUE, 0, N * sizeof(float), hout, 0, NULL, NULL);
   d->clFinish(q);
   if (err != CL_SUCCESS) {
      fprintf(stderr, "FAIL saxpy dispatch/read err=%d\n", err);
      return 1;
   }
   size_t bad1 = 0;
   for (size_t i = 0; i < N; ++i) {
      float exp_v = alpha * hx[i] + hy[i];
      if (fabsf(hout[i] - exp_v) > 1e-5f) bad1++;
   }
   printf("SAXPY (%zu floats): mismatches=%zu -> %s\n", N, bad1, bad1 == 0 ? "PASS" : "FAIL");

   /* Test 2: __local shared memory + barrier (4,096 uint32 = 64 workgroups x 64 lanes) */
   const size_t M = 4096;
   uint32_t *hi = (uint32_t *)malloc(M * sizeof(uint32_t));
   uint32_t *ho = (uint32_t *)calloc(M, sizeof(uint32_t));
   for (size_t i = 0; i < M; ++i) hi[i] = (uint32_t)(0x10000000u + i);

   cl_mem bi = d->clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, M * sizeof(uint32_t), hi, &err);
   cl_mem bo = d->clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, M * sizeof(uint32_t), NULL, &err);

   spv_buf spv2;
   build_local_swap(&spv2);
   cl_program p2 = d->clCreateProgramWithIL(ctx, spv2.w, spv2.n * 4, &err);
   err = d->clBuildProgram(p2, 1, &dev, NULL, NULL, NULL);
   if (err != CL_SUCCESS) {
      fprintf(stderr, "FAIL local_swap build err=%d\n", err);
      return 1;
   }
   cl_kernel k2 = d->clCreateKernel(p2, "local_swap", &err);
   d->clSetKernelArg(k2, 0, sizeof(cl_mem), &bi);
   d->clSetKernelArg(k2, 1, sizeof(cl_mem), &bo);

   size_t g2 = M, l2 = 64;
   err = d->clEnqueueNDRangeKernel(q, k2, 1, NULL, &g2, &l2, 0, NULL, NULL);
   err |= d->clEnqueueReadBuffer(q, bo, CL_TRUE, 0, M * sizeof(uint32_t), ho, 0, NULL, NULL);
   d->clFinish(q);

   size_t bad2 = 0;
   for (size_t i = 0; i < M; ++i) {
      size_t wg_base = (i / 64) * 64;
      size_t rev = wg_base + (63 - (i % 64));
      if (ho[i] != hi[rev]) bad2++;
   }
   printf("LOCAL_SWAP (%zu uints, 64-lane WLS barrier): mismatches=%zu -> %s\n",
          M, bad2, bad2 == 0 ? "PASS" : "FAIL");

   if (GetModuleHandleA("vulkan-1.dll") != NULL) {
      fprintf(stderr, "FAIL: vulkan-1.dll loaded during compute execution!\n");
      return 1;
   }
   printf("PASS: ZERO vulkan-1.dll loaded across full OpenCL SPIR-V compute run!\n");

   d->clReleaseKernel(k2); d->clReleaseProgram(p2); d->clReleaseMemObject(bi); d->clReleaseMemObject(bo);
   d->clReleaseKernel(k1); d->clReleaseProgram(p1); d->clReleaseMemObject(bx); d->clReleaseMemObject(by);
   d->clReleaseCommandQueue(q); d->clReleaseContext(ctx);
   free(hx); free(hy); free(hout); free(hi); free(ho);
   FreeLibrary(mod);
   return (bad1 == 0 && bad2 == 0) ? 0 : 1;
}
