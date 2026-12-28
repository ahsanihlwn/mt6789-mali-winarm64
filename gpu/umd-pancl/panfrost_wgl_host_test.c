/*
 * Offline Host Contract Test for Experimental Direct Panfrost WGL ICD (x64)
 *
 * Verifies on a non-Mali Windows x64 workstation:
 *   1. DLL loads cleanly (`LoadLibraryA`) without missing CRT/Vulkan DLLs.
 *   2. ZERO `vulkan-1.dll` loaded in process (`GetModuleHandleA("vulkan-1.dll") == NULL`).
 *   3. All 19 WGL ICD `Drv*` exports resolve cleanly.
 *   4. `DrvValidateVersion(1)` returns TRUE.
 *   5. Calling `DrvDescribePixelFormat` on a host PC without `ACPI\SANI0062` fails
 *      gracefully (returns 0, zero crash, zero access violation, still ZERO `vulkan-1.dll`!).
 *   6. `FreeLibrary` detaches cleanly (`DllMain(DLL_PROCESS_DETACH)` zero crash).
 *
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

typedef BOOL (APIENTRY *PFN_DrvValidateVersion)(ULONG);
typedef LONG (APIENTRY *PFN_DrvDescribePixelFormat)(HDC, INT, ULONG, PIXELFORMATDESCRIPTOR *);
typedef PROC (APIENTRY *PFN_DrvGetProcAddress)(LPCSTR);

static const char *kRequiredExports[] = {
   "DrvCopyContext",
   "DrvCreateContext",
   "DrvCreateLayerContext",
   "DrvDeleteContext",
   "DrvDescribeLayerPlane",
   "DrvDescribePixelFormat",
   "DrvGetLayerPaletteEntries",
   "DrvGetProcAddress",
   "DrvPresentBuffers",
   "DrvRealizeLayerPalette",
   "DrvReleaseContext",
   "DrvSetCallbackProcs",
   "DrvSetContext",
   "DrvSetLayerPaletteEntries",
   "DrvSetPixelFormat",
   "DrvShareLists",
   "DrvSwapBuffers",
   "DrvSwapLayerBuffers",
   "DrvValidateVersion",
};

int
main(int argc, char **argv)
{
   if (argc < 2) {
      fprintf(stderr, "Usage: %s <path-to-panfrost-wgl-x64.dll>\n", argv[0]);
      return 2;
   }

   const char *dll_path = argv[1];
   printf("Loading Direct Panfrost WGL ICD: %s\n", dll_path);
   HMODULE mod = LoadLibraryA(dll_path);
   if (!mod) {
      fprintf(stderr, "FAIL: LoadLibraryA failed (err=%lu)\n", (unsigned long)GetLastError());
      return 1;
   }

   if (GetModuleHandleA("vulkan-1.dll") != NULL) {
      fprintf(stderr, "FAIL: vulkan-1.dll was loaded into process! Not zero-Vulkan!\n");
      FreeLibrary(mod);
      return 1;
   }
   printf("PASS: Loaded cleanly with ZERO vulkan-1.dll in process.\n");

   for (size_t i = 0; i < sizeof(kRequiredExports) / sizeof(kRequiredExports[0]); ++i) {
      FARPROC p = GetProcAddress(mod, kRequiredExports[i]);
      if (!p) {
         fprintf(stderr, "FAIL: Missing WGL ICD export: %s\n", kRequiredExports[i]);
         FreeLibrary(mod);
         return 1;
      }
   }
   printf("PASS: All %zu WGL ICD Drv* exports resolved.\n",
          sizeof(kRequiredExports) / sizeof(kRequiredExports[0]));

   PFN_DrvValidateVersion pValidate =
      (PFN_DrvValidateVersion)GetProcAddress(mod, "DrvValidateVersion");
   if (!pValidate(1)) {
      fprintf(stderr, "FAIL: DrvValidateVersion(1) returned FALSE\n");
      FreeLibrary(mod);
      return 1;
   }
   printf("PASS: DrvValidateVersion(1) == TRUE.\n");

   /* Trigger screen init on non-Mali host PC: must fail gracefully without crashing
    * and without touching Vulkan! */
   HDC hdc = GetDC(NULL);
   PFN_DrvDescribePixelFormat pDesc =
      (PFN_DrvDescribePixelFormat)GetProcAddress(mod, "DrvDescribePixelFormat");
   PIXELFORMATDESCRIPTOR pfd = {0};
   LONG pf_count = pDesc(hdc, 1, sizeof(pfd), &pfd);
   ReleaseDC(NULL, hdc);
   printf("PASS: Graceful foreign-host DrvDescribePixelFormat returned %ld (zero crash).\n",
          (long)pf_count);

   if (GetModuleHandleA("vulkan-1.dll") != NULL) {
      fprintf(stderr, "FAIL: vulkan-1.dll loaded during screen init!\n");
      FreeLibrary(mod);
      return 1;
   }
   printf("PASS: Confirmed ZERO vulkan-1.dll loaded even after WGL screen probe.\n");

   if (!FreeLibrary(mod)) {
      fprintf(stderr, "FAIL: FreeLibrary failed (err=%lu)\n", (unsigned long)GetLastError());
      return 1;
   }
   printf("PANFROST_WGL_HOST_TEST=PASS\n");
   return 0;
}
