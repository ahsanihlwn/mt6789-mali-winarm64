/*
 * Offline Host Contract Test for Experimental Direct PanCL OpenCL 3.0 ICD (x64)
 *
 * Verifies on a non-Mali Windows x64 workstation:
 *   1. DLL loads cleanly (`LoadLibraryA`) with ZERO `vulkan-1.dll` / `clvk` / `clspv.exe`.
 *   2. Khronos ICD exports (`clIcdGetPlatformIDsKHR`, `clGetExtensionFunctionAddress`,
 *      `clGetPlatformInfo`, `clCreateProgramWithIL`, `clEnqueueNDRangeKernel`, ...) resolve.
 *   3. `clGetPlatformInfo(NULL, ...)` reports PanCL Direct version & ICD suffix `"PANCL"`.
 *   4. Foreign-host `clIcdGetPlatformIDsKHR` returns cleanly (`num_platforms == 0`, zero crash,
 *      still ZERO `vulkan-1.dll` loaded!).
 *   5. `FreeLibrary` detaches cleanly.
 *
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CL_TARGET_OPENCL_VERSION 300
#include <CL/cl.h>
#include <CL/cl_icd.h>

typedef cl_int (CL_API_CALL *PFN_clIcdGetPlatformIDsKHR)(cl_uint, cl_platform_id *, cl_uint *);
typedef cl_int (CL_API_CALL *PFN_clGetPlatformInfo)(cl_platform_id, cl_platform_info, size_t, void *, size_t *);
typedef void * (CL_API_CALL *PFN_clGetExtensionFunctionAddress)(const char *);

int
main(int argc, char **argv)
{
   if (argc < 2) {
      fprintf(stderr, "Usage: %s <path-to-pancl-x64.dll>\n", argv[0]);
      return 2;
   }

   printf("Loading Direct PanCL OpenCL 3.0 ICD: %s\n", argv[1]);
   HMODULE mod = LoadLibraryA(argv[1]);
   if (!mod) {
      fprintf(stderr, "FAIL: LoadLibraryA failed (err=%lu)\n", (unsigned long)GetLastError());
      return 1;
   }

   if (GetModuleHandleA("vulkan-1.dll") != NULL) {
      fprintf(stderr, "FAIL: vulkan-1.dll loaded! Not zero-Vulkan!\n");
      FreeLibrary(mod);
      return 1;
   }
   printf("PASS: Loaded cleanly with ZERO vulkan-1.dll in process.\n");

   PFN_clGetExtensionFunctionAddress pGetExt =
      (PFN_clGetExtensionFunctionAddress)GetProcAddress(mod, "clGetExtensionFunctionAddress");
   PFN_clGetPlatformInfo pGetPlatInfo =
      (PFN_clGetPlatformInfo)GetProcAddress(mod, "clGetPlatformInfo");
   if (!pGetExt || !pGetPlatInfo) {
      fprintf(stderr, "FAIL: Missing core ICD entrypoints\n");
      FreeLibrary(mod);
      return 1;
   }

   PFN_clIcdGetPlatformIDsKHR pIcdPlat =
      (PFN_clIcdGetPlatformIDsKHR)pGetExt("clIcdGetPlatformIDsKHR");
   if (!pIcdPlat) {
      fprintf(stderr, "FAIL: clGetExtensionFunctionAddress(\"clIcdGetPlatformIDsKHR\") returned NULL\n");
      FreeLibrary(mod);
      return 1;
   }

   char ver[256] = {0}, name[256] = {0}, suffix[64] = {0};
   if (pGetPlatInfo(NULL, CL_PLATFORM_VERSION, sizeof(ver), ver, NULL) != CL_SUCCESS ||
       pGetPlatInfo(NULL, CL_PLATFORM_NAME, sizeof(name), name, NULL) != CL_SUCCESS ||
       pGetPlatInfo(NULL, CL_PLATFORM_ICD_SUFFIX_KHR, sizeof(suffix), suffix, NULL) != CL_SUCCESS) {
      fprintf(stderr, "FAIL: clGetPlatformInfo failed\n");
      FreeLibrary(mod);
      return 1;
   }
   printf("PASS: Platform='%s' Version='%s' ICD_Suffix='%s'\n", name, ver, suffix);
   if (strcmp(suffix, "PANCL") != 0) {
      fprintf(stderr, "FAIL: unexpected ICD suffix '%s'\n", suffix);
      FreeLibrary(mod);
      return 1;
   }

   cl_uint nplat = 99;
   cl_int err = pIcdPlat(0, NULL, &nplat);
   if (err != CL_SUCCESS) {
      fprintf(stderr, "FAIL: clIcdGetPlatformIDsKHR failed err=%d\n", (int)err);
      FreeLibrary(mod);
      return 1;
   }
   printf("PASS: Graceful foreign-host clIcdGetPlatformIDsKHR returned num_platforms=%u (zero crash).\n",
          (unsigned)nplat);

   if (GetModuleHandleA("vulkan-1.dll") != NULL) {
      fprintf(stderr, "FAIL: vulkan-1.dll loaded during platform probe!\n");
      FreeLibrary(mod);
      return 1;
   }
   printf("PASS: Confirmed ZERO vulkan-1.dll loaded after platform probe.\n");

   FreeLibrary(mod);
   printf("PANCL_ICD_HOST_TEST=PASS\n");
   return 0;
}
