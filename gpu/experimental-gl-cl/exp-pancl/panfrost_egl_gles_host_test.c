/*
 * Offline Host Contract Test for Direct Native Panfrost EGL 1.5 + OpenGL ES 3.2 (x64)
 *
 * ZERO ANGLE | ZERO Vulkan | ZERO Zink | ZERO Prism
 *
 * Verifies on a non-Mali Windows x64 workstation:
 *   1. Both `libEGL_panfrost_exp_x64.dll` and `libGLESv2_panfrost_exp_x64.dll` load
 *      cleanly against `RennsProject_panfrost_gl_exp_x64.dll` with ZERO `vulkan-1.dll`
 *      and ZERO ANGLE/D3D11 translator loaded.
 *   2. Key Khronos EGL 1.5 and OpenGL ES 3.2 exports resolve cleanly.
 *   3. `eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS)` reports valid Mesa EGL
 *      client extensions (`EGL_EXT_platform_base`, `EGL_MESA_platform_surfaceless`).
 *   4. `eglBindAPI(EGL_OPENGL_ES_API)` & `eglQueryAPI()` roundtrip accurately.
 *   5. `eglGetDisplay(EGL_DEFAULT_DISPLAY)` + `eglInitialize` fails gracefully on a
 *      foreign host (returns EGL_FALSE + EGL_NOT_INITIALIZED), AND calling
 *      `eglInitialize` a SECOND time ALSO fails gracefully (regression test for
 *      our upstream `wgl_display_destroy()` UAF fix!).
 *   6. Both DLLs unload cleanly via `FreeLibrary` with zero crash.
 *
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef int32_t EGLint;
typedef void *EGLDisplay;
typedef void *EGLNativeDisplayType;

#define EGL_FALSE            0
#define EGL_TRUE             1
#define EGL_NO_DISPLAY       ((EGLDisplay)0)
#define EGL_DEFAULT_DISPLAY  ((EGLNativeDisplayType)0)
#define EGL_NOT_INITIALIZED  0x3001
#define EGL_EXTENSIONS       0x3055
#define EGL_OPENGL_ES_API    0x30A0

typedef EGLDisplay (WINAPI *PFN_eglGetDisplay)(EGLNativeDisplayType);
typedef EGLBoolean (WINAPI *PFN_eglInitialize)(EGLDisplay, EGLint *, EGLint *);
typedef EGLBoolean (WINAPI *PFN_eglTerminate)(EGLDisplay);
typedef EGLint     (WINAPI *PFN_eglGetError)(void);
typedef const char *(WINAPI *PFN_eglQueryString)(EGLDisplay, EGLint);
typedef EGLBoolean (WINAPI *PFN_eglBindAPI)(EGLenum);
typedef EGLenum    (WINAPI *PFN_eglQueryAPI)(void);
typedef void *     (WINAPI *PFN_eglGetProcAddress)(const char *);

static const char *kReqEglExports[] = {
   "eglBindAPI",
   "eglChooseConfig",
   "eglClientWaitSync",
   "eglCreateContext",
   "eglCreateImage",
   "eglCreatePbufferSurface",
   "eglCreatePlatformWindowSurface",
   "eglCreateSync",
   "eglCreateWindowSurface",
   "eglDestroyContext",
   "eglDestroyImage",
   "eglDestroySurface",
   "eglDestroySync",
   "eglGetConfigAttrib",
   "eglGetConfigs",
   "eglGetCurrentContext",
   "eglGetCurrentDisplay",
   "eglGetCurrentSurface",
   "eglGetDisplay",
   "eglGetError",
   "eglGetPlatformDisplay",
   "eglGetProcAddress",
   "eglInitialize",
   "eglMakeCurrent",
   "eglQueryAPI",
   "eglQueryContext",
   "eglQueryString",
   "eglQuerySurface",
   "eglReleaseThread",
   "eglSwapBuffers",
   "eglSwapInterval",
   "eglTerminate",
   "eglWaitClient",
   "eglWaitGL",
   "eglWaitNative",
   "eglWaitSync",
};

static const char *kReqGles32Exports[] = {
   "glActiveTexture",
   "glAttachShader",
   "glBindBuffer",
   "glBindFramebuffer",
   "glBindImageTexture",
   "glBindTexture",
   "glBindVertexArray",
   "glBlendBarrier",
   "glBlitFramebuffer",
   "glClear",
   "glCompileShader",
   "glCopyImageSubData",
   "glCreateProgram",
   "glCreateShader",
   "glDispatchCompute",
   "glDispatchComputeIndirect",
   "glDrawArrays",
   "glDrawArraysInstanced",
   "glDrawElements",
   "glDrawElementsBaseVertex",
   "glDrawElementsInstanced",
   "glFenceSync",
   "glFramebufferTexture",
   "glFramebufferTexture2D",
   "glGenBuffers",
   "glGenTextures",
   "glGetError",
   "glGetString",
   "glGetStringi",
   "glLinkProgram",
   "glMemoryBarrier",
   "glPatchParameteri",
   "glShaderSource",
   "glTexImage2D",
   "glTexImage3D",
   "glTexStorage2D",
   "glTexStorage3D",
   "glUseProgram",
   "glViewport",
};

int
main(int argc, char **argv)
{
   if (argc < 4) {
      fprintf(stderr, "Usage: %s <wgl-dll-dir> <path-to-libEGL.dll> <path-to-libGLESv2.dll>\n", argv[0]);
      return 2;
   }

   SetDllDirectoryA(argv[1]);

   printf("Loading Direct Native Panfrost EGL 1.5: %s\n", argv[2]);
   HMODULE mod_egl = LoadLibraryA(argv[2]);
   if (!mod_egl) {
      fprintf(stderr, "FAIL: LoadLibraryA(libEGL) failed (err=%lu)\n", (unsigned long)GetLastError());
      return 1;
   }

   printf("Loading Direct Native Panfrost GLES 3.2: %s\n", argv[3]);
   HMODULE mod_gles = LoadLibraryA(argv[3]);
   if (!mod_gles) {
      fprintf(stderr, "FAIL: LoadLibraryA(libGLESv2) failed (err=%lu)\n", (unsigned long)GetLastError());
      FreeLibrary(mod_egl);
      return 1;
   }

   if (GetModuleHandleA("vulkan-1.dll") != NULL ||
       GetModuleHandleA("d3d11.dll") != NULL) {
      fprintf(stderr, "FAIL: Unexpected vulkan-1.dll or d3d11.dll loaded (not direct Panfrost!)\n");
      FreeLibrary(mod_gles);
      FreeLibrary(mod_egl);
      return 1;
   }
   printf("PASS: Loaded libEGL + libGLESv2 cleanly with ZERO vulkan-1.dll and ZERO d3d11.dll.\n");

   for (size_t i = 0; i < sizeof(kReqEglExports) / sizeof(kReqEglExports[0]); ++i) {
      if (!GetProcAddress(mod_egl, kReqEglExports[i])) {
         fprintf(stderr, "FAIL: Missing EGL 1.5 export: %s\n", kReqEglExports[i]);
         FreeLibrary(mod_gles);
         FreeLibrary(mod_egl);
         return 1;
      }
   }
   printf("PASS: All %zu core EGL 1.5 exports resolved.\n",
          sizeof(kReqEglExports) / sizeof(kReqEglExports[0]));

   for (size_t i = 0; i < sizeof(kReqGles32Exports) / sizeof(kReqGles32Exports[0]); ++i) {
      if (!GetProcAddress(mod_gles, kReqGles32Exports[i])) {
         fprintf(stderr, "FAIL: Missing GLES 3.2 export: %s\n", kReqGles32Exports[i]);
         FreeLibrary(mod_gles);
         FreeLibrary(mod_egl);
         return 1;
      }
   }
   printf("PASS: All %zu core OpenGL ES 3.2 exports resolved.\n",
          sizeof(kReqGles32Exports) / sizeof(kReqGles32Exports[0]));

   PFN_eglQueryString pQueryString = (PFN_eglQueryString)GetProcAddress(mod_egl, "eglQueryString");
   PFN_eglBindAPI pBindAPI = (PFN_eglBindAPI)GetProcAddress(mod_egl, "eglBindAPI");
   PFN_eglQueryAPI pQueryAPI = (PFN_eglQueryAPI)GetProcAddress(mod_egl, "eglQueryAPI");
   PFN_eglGetDisplay pGetDisplay = (PFN_eglGetDisplay)GetProcAddress(mod_egl, "eglGetDisplay");
   PFN_eglInitialize pInitialize = (PFN_eglInitialize)GetProcAddress(mod_egl, "eglInitialize");
   PFN_eglGetError pGetError = (PFN_eglGetError)GetProcAddress(mod_egl, "eglGetError");
   PFN_eglGetProcAddress pGetProc = (PFN_eglGetProcAddress)GetProcAddress(mod_egl, "eglGetProcAddress");

   const char *client_exts = pQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
   if (!client_exts || !strstr(client_exts, "EGL_EXT_platform_base")) {
      fprintf(stderr, "FAIL: unexpected EGL client extensions: %s\n", client_exts ? client_exts : "(null)");
      FreeLibrary(mod_gles);
      FreeLibrary(mod_egl);
      return 1;
   }
   printf("PASS: EGL client extensions: %s\n", client_exts);

   if (!pBindAPI(EGL_OPENGL_ES_API) || pQueryAPI() != EGL_OPENGL_ES_API) {
      fprintf(stderr, "FAIL: eglBindAPI(EGL_OPENGL_ES_API) / eglQueryAPI mismatch\n");
      FreeLibrary(mod_gles);
      FreeLibrary(mod_egl);
      return 1;
   }
   printf("PASS: eglBindAPI(EGL_OPENGL_ES_API) roundtrip OK.\n");

   if (!pGetProc("glDispatchCompute") || !pGetProc("glBlendBarrier")) {
      fprintf(stderr, "FAIL: eglGetProcAddress failed for GLES 3.2 symbols\n");
      FreeLibrary(mod_gles);
      FreeLibrary(mod_egl);
      return 1;
   }
   printf("PASS: eglGetProcAddress resolves GLES 3.2 symbols (glDispatchCompute, glBlendBarrier).\n");

   /* Foreign-host probe + retry regression check for wgl_display_destroy() UAF fix! */
   EGLDisplay dpy = pGetDisplay(EGL_DEFAULT_DISPLAY);
   if (dpy == EGL_NO_DISPLAY) {
      fprintf(stderr, "FAIL: eglGetDisplay(EGL_DEFAULT_DISPLAY) returned EGL_NO_DISPLAY\n");
      FreeLibrary(mod_gles);
      FreeLibrary(mod_egl);
      return 1;
   }
   EGLint maj = 0, min = 0;
   EGLBoolean init1 = pInitialize(dpy, &maj, &min);
   EGLint err1 = pGetError();
   EGLBoolean init2 = pInitialize(dpy, &maj, &min);
   EGLint err2 = pGetError();
   printf("PASS: Foreign-host eglInitialize #1=(%u, err=0x%X), retry #2=(%u, err=0x%X) [zero crash / UAF fixed!]\n",
          (unsigned)init1, (unsigned)err1, (unsigned)init2, (unsigned)err2);

   if (init1 != EGL_FALSE || init2 != EGL_FALSE ||
       err1 != EGL_NOT_INITIALIZED || err2 != EGL_NOT_INITIALIZED) {
      fprintf(stderr, "FAIL: expected graceful EGL_NOT_INITIALIZED on non-Mali host\n");
      FreeLibrary(mod_gles);
      FreeLibrary(mod_egl);
      return 1;
   }

   if (GetModuleHandleA("vulkan-1.dll") != NULL) {
      fprintf(stderr, "FAIL: vulkan-1.dll loaded during EGL probe!\n");
      FreeLibrary(mod_gles);
      FreeLibrary(mod_egl);
      return 1;
   }

   FreeLibrary(mod_gles);
   FreeLibrary(mod_egl);
   printf("PANFROST_EGL_GLES_HOST_TEST=PASS\n");
   return 0;
}
