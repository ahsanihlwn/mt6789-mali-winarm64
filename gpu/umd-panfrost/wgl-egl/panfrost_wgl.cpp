/*
 * Direct Native Panfrost WGL Winsys for ARM Mali WDDM (Zero Zink / Zero Vulkan)
 *
 * Architecture:
 *   OpenGL App -> opengl32.dll -> Mesa st/mesa (GLSL -> NIR once)
 *              -> Gallium Panfrost (NIR -> Valhall v9 ISA directly)
 *              -> mali_drm_open_wddm() -> RennsProject_arm_mali.sys (WDDM 2.9 KMD)
 *              -> ARM Mali-G57 MC2 silicon
 *
 * Presentation:
 *   - Primary: Zero-CPU-copy DXGI Flip-Model (IDXGISwapChain3 + DComp/HWND)
 *     sharing linear BGRA8/RGBA8 WDDM allocations directly between Panfrost
 *     (`mali_drm_import_shared_bgra` + `panfrost_resource_from_runtime`) and
 *     System32 D3D11 on the exact same Mali adapter LUID.
 *   - Fallback: Clean GDI `StretchDIBits` path for offscreen/memory HDCs,
 *     `PFD_SUPPORT_GDI`, or explicit `PANFROST_WGL_GDI=1`.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <dxgi1_4.h>
#include <dxgi1_5.h>
#include <d3d11.h>
#include <dcomp.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Clear Winsock ioctl macros before DRM/kbase headers. */
#ifdef _IO
#undef _IO
#endif
#ifdef _IOR
#undef _IOR
#endif
#ifdef _IOW
#undef _IOW
#endif
#ifdef _IOWR
#undef _IOWR
#endif

#include "panfrost_wgl.h"

#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/driconf.h"
#include "util/format/u_format.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/u_inlines.h"
#include "util/u_memory.h"

#include "stw_device.h"
#include "stw_pixelformat.h"
#include "stw_winsys.h"

#include "panfrost/pan_public.h"
#include "drm-uapi/mali_kbase_ioctl.h"

struct renderonly_scanout;
struct renderonly;

extern "C" void
renderonly_scanout_destroy(struct renderonly_scanout *scanout,
                           struct renderonly *ro)
{
   /* Windows WDDM never attaches a Linux KMS renderonly scanout (dev->ro == NULL). */
   (void)scanout;
   (void)ro;
}

extern "C" {
int __cdecl mali_drm_open_wddm(void);
int __cdecl mali_drm_get_adapter_luid(int fd, uint8_t luid_bytes[8]);
int __cdecl mali_drm_import_shared_bgra(int fd, uintptr_t handle,
                                        uint32_t width, uint32_t height,
                                        uint64_t pitch,
                                        uint64_t *gpu_va, uint64_t *bytes);
void __cdecl mali_drm_drain_wddm(void);
int __cdecl drmIoctl(int fd, unsigned long request, void *arg);
}

static const driOptionDescription panfrost_wgl_options[] = {
#include "panfrost/driinfo_panfrost.h"
};

#define PANFROST_WGL_NUM_BUFFERS 2u
#define PANFROST_WGL_BGRA_PITCH_ALIGN 64u

static inline uint32_t
panfrost_wgl_bgra_row_pitch(uint32_t width)
{
   return (width * 4u + PANFROST_WGL_BGRA_PITCH_ALIGN - 1u) &
          ~(PANFROST_WGL_BGRA_PITCH_ALIGN - 1u);
}

static bool
panfrost_wgl_debug_enabled(void)
{
   static int cached = -1;
   if (cached < 0) {
      const char *env = getenv("PANFROST_WGL_DEBUG");
      cached = (env && strcmp(env, "1") == 0) ? 1 : 0;
   }
   return cached != 0;
}

static bool
panfrost_wgl_gdi_forced(void)
{
   static int cached = -1;
   if (cached < 0) {
      const char *env = getenv("PANFROST_WGL_GDI");
      cached = (env && strcmp(env, "1") == 0) ? 1 : 0;
   }
   return cached != 0;
}

static HMODULE
panfrost_wgl_load_system32_dll(const char *name)
{
   char sysdir[MAX_PATH];
   char full[MAX_PATH + 64];
   UINT n = GetSystemDirectoryA(sysdir, (UINT)sizeof(sysdir));
   if (n > 0 && n < sizeof(sysdir)) {
      snprintf(full, sizeof(full), "%s\\%s", sysdir, name);
      HMODULE mod = LoadLibraryExA(full, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
      if (mod)
         return mod;
   }
   return LoadLibraryExA(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

/* Process-wide System32 DXGI/D3D11 presenter pinned to our exact Mali LUID. */
struct panfrost_wgl_dxgi_ctx {
   CRITICAL_SECTION lock;
   bool lock_init;
   bool attempted;
   bool ready;
   bool allow_tearing;
   IDXGIFactory4 *factory;
   ID3D11Device *d3d11_dev;
   ID3D11DeviceContext *d3d11_ctx;
   IDCompositionDevice *dcomp;
};

static struct panfrost_wgl_dxgi_ctx g_dxgi = {};
static INIT_ONCE g_dxgi_lock_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK
panfrost_wgl_init_dxgi_lock_cb(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
   (void)once;
   (void)param;
   (void)ctx;
   InitializeCriticalSection(&g_dxgi.lock);
   g_dxgi.lock_init = true;
   return TRUE;
}

static bool
panfrost_wgl_ensure_dxgi(struct pipe_screen *screen)
{
   if (!screen || !screen->get_screen_fd)
      return false;

   InitOnceExecuteOnce(&g_dxgi_lock_once, panfrost_wgl_init_dxgi_lock_cb, NULL, NULL);
   EnterCriticalSection(&g_dxgi.lock);

   if (g_dxgi.attempted) {
      const bool ok = g_dxgi.ready;
      LeaveCriticalSection(&g_dxgi.lock);
      return ok;
   }
   g_dxgi.attempted = true;

   const int fd = screen->get_screen_fd(screen);
   LUID luid = {};
   if (fd < 0 || !mali_drm_get_adapter_luid(fd, (uint8_t *)&luid)) {
      if (panfrost_wgl_debug_enabled())
         fprintf(stderr, "PANFROST_WGL: get_adapter_luid failed (fd=%d)\n", fd);
      LeaveCriticalSection(&g_dxgi.lock);
      return false;
   }

   HMODULE dxgi_mod = panfrost_wgl_load_system32_dll("dxgi.dll");
   HMODULE d3d11_mod = panfrost_wgl_load_system32_dll("d3d11.dll");
   if (!dxgi_mod || !d3d11_mod) {
      if (panfrost_wgl_debug_enabled())
         fprintf(stderr, "PANFROST_WGL: System32 dxgi/d3d11 unavailable\n");
      LeaveCriticalSection(&g_dxgi.lock);
      return false;
   }

   typedef HRESULT (WINAPI *PFN_CREATE_DXGI_FACTORY2)(UINT, REFIID, void **);
   typedef HRESULT (WINAPI *PFN_CREATE_DXGI_FACTORY1)(REFIID, void **);
   PFN_CREATE_DXGI_FACTORY2 pCreateFactory2 =
      (PFN_CREATE_DXGI_FACTORY2)GetProcAddress(dxgi_mod, "CreateDXGIFactory2");
   PFN_CREATE_DXGI_FACTORY1 pCreateFactory1 =
      (PFN_CREATE_DXGI_FACTORY1)GetProcAddress(dxgi_mod, "CreateDXGIFactory1");
   PFN_D3D11_CREATE_DEVICE pD3D11CreateDevice =
      (PFN_D3D11_CREATE_DEVICE)GetProcAddress(d3d11_mod, "D3D11CreateDevice");

   if ((!pCreateFactory2 && !pCreateFactory1) || !pD3D11CreateDevice) {
      LeaveCriticalSection(&g_dxgi.lock);
      return false;
   }

   IDXGIFactory4 *factory = NULL;
   HRESULT hr = pCreateFactory2
                   ? pCreateFactory2(0, IID_PPV_ARGS(&factory))
                   : pCreateFactory1(IID_PPV_ARGS(&factory));
   if (FAILED(hr) || !factory) {
      if (panfrost_wgl_debug_enabled())
         fprintf(stderr, "PANFROST_WGL: CreateDXGIFactory failed hr=0x%08lx\n",
                 (unsigned long)hr);
      LeaveCriticalSection(&g_dxgi.lock);
      return false;
   }

   IDXGIFactory5 *factory5 = NULL;
   if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&factory5))) && factory5) {
      BOOL tearing = FALSE;
      if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                                  &tearing, sizeof(tearing)))) {
         g_dxgi.allow_tearing = tearing != FALSE;
      }
      factory5->Release();
   }

   IDXGIAdapter1 *adapter = NULL;
   hr = factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter));
   if (FAILED(hr) || !adapter) {
      if (panfrost_wgl_debug_enabled())
         fprintf(stderr, "PANFROST_WGL: EnumAdapterByLuid failed hr=0x%08lx\n",
                 (unsigned long)hr);
      factory->Release();
      LeaveCriticalSection(&g_dxgi.lock);
      return false;
   }

   static const D3D_FEATURE_LEVEL levels[] = {
      D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
   };
   D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_10_0;
   ID3D11Device *dev = NULL;
   ID3D11DeviceContext *ctx = NULL;
   hr = pD3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                           D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                           levels, ARRAY_SIZE(levels), D3D11_SDK_VERSION,
                           &dev, &fl, &ctx);
   adapter->Release();
   if (FAILED(hr) || !dev || !ctx) {
      if (ctx)
         ctx->Release();
      if (dev)
         dev->Release();
      factory->Release();
      if (panfrost_wgl_debug_enabled())
         fprintf(stderr, "PANFROST_WGL: D3D11CreateDevice failed hr=0x%08lx\n",
                 (unsigned long)hr);
      LeaveCriticalSection(&g_dxgi.lock);
      return false;
   }

   /* Optional DirectComposition device for alpha-enabled/layered windows. */
   HMODULE dcomp_mod = panfrost_wgl_load_system32_dll("dcomp.dll");
   if (dcomp_mod) {
      typedef HRESULT (STDAPICALLTYPE *PFN_DCOMP_CREATE_DEVICE)(IDXGIDevice *, REFIID, void **);
      PFN_DCOMP_CREATE_DEVICE pDCompCreate =
         (PFN_DCOMP_CREATE_DEVICE)GetProcAddress(dcomp_mod, "DCompositionCreateDevice");
      if (pDCompCreate) {
         IDCompositionDevice *dcomp = NULL;
         if (SUCCEEDED(pDCompCreate(NULL, IID_PPV_ARGS(&dcomp))) && dcomp)
            g_dxgi.dcomp = dcomp;
      }
   }

   g_dxgi.factory = factory;
   g_dxgi.d3d11_dev = dev;
   g_dxgi.d3d11_ctx = ctx;
   g_dxgi.ready = true;

   if (panfrost_wgl_debug_enabled())
      fprintf(stderr, "PANFROST_WGL: DXGI zero-copy presenter ready (fl=0x%x tearing=%d dcomp=%d)\n",
              (unsigned)fl, g_dxgi.allow_tearing ? 1 : 0, g_dxgi.dcomp ? 1 : 0);

   LeaveCriticalSection(&g_dxgi.lock);
   return true;
}

static DXGI_FORMAT
panfrost_wgl_dxgi_format(enum pipe_format format)
{
   switch (format) {
   case PIPE_FORMAT_B8G8R8A8_UNORM:
   case PIPE_FORMAT_B8G8R8A8_SRGB:
   case PIPE_FORMAT_B8G8R8X8_UNORM:
   case PIPE_FORMAT_B8G8R8X8_SRGB:
      return DXGI_FORMAT_B8G8R8A8_UNORM;
   case PIPE_FORMAT_R8G8B8A8_UNORM:
   case PIPE_FORMAT_R8G8B8A8_SRGB:
   case PIPE_FORMAT_R8G8B8X8_UNORM:
   case PIPE_FORMAT_R8G8B8X8_SRGB:
      return DXGI_FORMAT_R8G8B8A8_UNORM;
   default:
      return DXGI_FORMAT_UNKNOWN;
   }
}

static enum pipe_format
panfrost_wgl_runtime_pipe_format(enum pipe_format format)
{
   switch (format) {
   case PIPE_FORMAT_B8G8R8A8_UNORM:
   case PIPE_FORMAT_B8G8R8A8_SRGB:
      return PIPE_FORMAT_B8G8R8A8_UNORM;
   case PIPE_FORMAT_B8G8R8X8_UNORM:
   case PIPE_FORMAT_B8G8R8X8_SRGB:
      return PIPE_FORMAT_B8G8R8X8_UNORM;
   case PIPE_FORMAT_R8G8B8A8_UNORM:
   case PIPE_FORMAT_R8G8B8A8_SRGB:
   case PIPE_FORMAT_R8G8B8X8_UNORM:
   case PIPE_FORMAT_R8G8B8X8_SRGB:
      return PIPE_FORMAT_R8G8B8A8_UNORM;
   default:
      return PIPE_FORMAT_NONE;
   }
}

struct panfrost_wgl_slot {
   ID3D11Texture2D *shared_tex;
   struct pipe_resource *res;
   uint64_t gpu_va;
};

struct panfrost_wgl_framebuffer {
   struct stw_winsys_framebuffer base;
   struct pipe_screen *screen;
   HWND window;
   enum pipe_format pformat;
   DXGI_FORMAT dxgi_format;
   uint32_t width;
   uint32_t height;
   bool single_buffered;
   bool use_dcomp;
   bool need_fillrect;
   uint32_t cur_slot;
   int latency;

   IDXGISwapChain3 *swapchain;
   IDCompositionTarget *dcomp_target;
   IDCompositionVisual *dcomp_visual;
   HANDLE waitable_object;

   struct panfrost_wgl_slot slots[PANFROST_WGL_NUM_BUFFERS];
   struct pipe_resource *offscreen_buffer;
};

static inline struct panfrost_wgl_framebuffer *
panfrost_wgl_fb(struct stw_winsys_framebuffer *fb)
{
   return (struct panfrost_wgl_framebuffer *)fb;
}

static void
panfrost_wgl_release_slots(struct panfrost_wgl_framebuffer *fb,
                           struct pipe_context *ctx)
{
   if (ctx) {
      struct pipe_fence_handle *fence = NULL;
      ctx->flush(ctx, &fence, PIPE_FLUSH_HINT_FINISH);
      if (fence) {
         fb->screen->fence_finish(fb->screen, ctx, fence, OS_TIMEOUT_INFINITE);
         fb->screen->fence_reference(fb->screen, &fence, NULL);
      }
   }
   mali_drm_drain_wddm();

   const int fd = fb->screen && fb->screen->get_screen_fd
                     ? fb->screen->get_screen_fd(fb->screen)
                     : -1;

   for (uint32_t i = 0; i < PANFROST_WGL_NUM_BUFFERS; ++i) {
      if (fb->slots[i].res) {
         /* Releases adopted Panfrost BO wrapper & drains its pending fence. */
         pipe_resource_reference(&fb->slots[i].res, NULL);
      }
      if (fb->slots[i].gpu_va && fd >= 0) {
         /* Unlinks & frees the imported WDDM shared allocation (zero leak). */
         struct kbase_ioctl_mem_free free_req = {};
         free_req.gpu_addr = fb->slots[i].gpu_va;
         drmIoctl(fd, KBASE_IOCTL_MEM_FREE, &free_req);
         fb->slots[i].gpu_va = 0;
      }
      if (fb->slots[i].shared_tex) {
         fb->slots[i].shared_tex->Release();
         fb->slots[i].shared_tex = NULL;
      }
   }
}

static bool
panfrost_wgl_alloc_slots(struct panfrost_wgl_framebuffer *fb,
                         uint32_t width, uint32_t height,
                         enum pipe_format pformat)
{
   const enum pipe_format rt_fmt = panfrost_wgl_runtime_pipe_format(pformat);
   const DXGI_FORMAT dxgi_fmt = panfrost_wgl_dxgi_format(pformat);
   if (rt_fmt == PIPE_FORMAT_NONE || dxgi_fmt == DXGI_FORMAT_UNKNOWN)
      return false;

   const int fd = fb->screen->get_screen_fd(fb->screen);
   const uint32_t pitch = panfrost_wgl_bgra_row_pitch(width);

   D3D11_TEXTURE2D_DESC td = {};
   td.Width = width;
   td.Height = height;
   td.MipLevels = 1;
   td.ArraySize = 1;
   td.Format = dxgi_fmt;
   td.SampleDesc.Count = 1;
   td.Usage = D3D11_USAGE_DEFAULT;
   td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
   td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

   struct pipe_resource templ = {};
   templ.target = PIPE_TEXTURE_2D;
   templ.format = rt_fmt;
   templ.width0 = width;
   templ.height0 = height;
   templ.depth0 = 1;
   templ.array_size = 1;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;
   templ.last_level = 0;
   templ.usage = PIPE_USAGE_DEFAULT;
   templ.bind = PIPE_BIND_DISPLAY_TARGET | PIPE_BIND_RENDER_TARGET |
                PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_SHARED;

   for (uint32_t i = 0; i < PANFROST_WGL_NUM_BUFFERS; ++i) {
      ID3D11Texture2D *tex = NULL;
      HANDLE nt_handle = NULL;

      EnterCriticalSection(&g_dxgi.lock);
      HRESULT hr = g_dxgi.d3d11_dev->CreateTexture2D(&td, NULL, &tex);
      if (SUCCEEDED(hr) && tex) {
         IDXGIResource1 *res1 = NULL;
         hr = tex->QueryInterface(IID_PPV_ARGS(&res1));
         if (SUCCEEDED(hr) && res1) {
            hr = res1->CreateSharedHandle(
               NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
               NULL, &nt_handle);
            res1->Release();
         }
      }
      LeaveCriticalSection(&g_dxgi.lock);

      if (FAILED(hr) || !tex || !nt_handle) {
         if (nt_handle)
            CloseHandle(nt_handle);
         if (tex)
            tex->Release();
         if (panfrost_wgl_debug_enabled())
            fprintf(stderr, "PANFROST_WGL: CreateTexture2D/SharedHandle[%u] failed hr=0x%08lx\n",
                    i, (unsigned long)hr);
         panfrost_wgl_release_slots(fb, NULL);
         return false;
      }

      uint64_t gpu_va = 0;
      uint64_t bytes = 0;
      const int imp = mali_drm_import_shared_bgra(
         fd, (uintptr_t)nt_handle, width, height, pitch, &gpu_va, &bytes);
      CloseHandle(nt_handle);
      if (imp != 0 || !gpu_va || !bytes) {
         tex->Release();
         if (panfrost_wgl_debug_enabled())
            fprintf(stderr, "PANFROST_WGL: mali_drm_import_shared_bgra[%u] failed errno=%d\n",
                    i, errno);
         panfrost_wgl_release_slots(fb, NULL);
         return false;
      }

      struct pipe_resource *res =
         panfrost_resource_from_runtime(fb->screen, &templ, gpu_va, bytes, pitch);
      if (!res) {
         struct kbase_ioctl_mem_free free_req = {};
         free_req.gpu_addr = gpu_va;
         drmIoctl(fd, KBASE_IOCTL_MEM_FREE, &free_req);
         tex->Release();
         if (panfrost_wgl_debug_enabled())
            fprintf(stderr, "PANFROST_WGL: panfrost_resource_from_runtime[%u] failed\n", i);
         panfrost_wgl_release_slots(fb, NULL);
         return false;
      }

      fb->slots[i].shared_tex = tex;
      fb->slots[i].gpu_va = gpu_va;
      fb->slots[i].res = res;
   }

   fb->width = width;
   fb->height = height;
   fb->pformat = pformat;
   fb->dxgi_format = dxgi_fmt;
   fb->cur_slot = 0;
   return true;
}

static void
panfrost_wgl_framebuffer_destroy(struct stw_winsys_framebuffer *pfb,
                                 struct pipe_context *ctx)
{
   struct panfrost_wgl_framebuffer *fb = panfrost_wgl_fb(pfb);

   panfrost_wgl_release_slots(fb, ctx);

   if (fb->offscreen_buffer)
      pipe_resource_reference(&fb->offscreen_buffer, NULL);

   if (fb->dcomp_visual) {
      fb->dcomp_visual->SetContent(NULL);
      fb->dcomp_visual->Release();
      fb->dcomp_visual = NULL;
   }
   if (fb->dcomp_target) {
      fb->dcomp_target->Release();
      fb->dcomp_target = NULL;
   }
   if (g_dxgi.dcomp && fb->use_dcomp) {
      EnterCriticalSection(&g_dxgi.lock);
      g_dxgi.dcomp->Commit();
      LeaveCriticalSection(&g_dxgi.lock);
   }
   if (fb->swapchain) {
      fb->swapchain->Release();
      fb->swapchain = NULL;
   }
   if (fb->waitable_object) {
      CloseHandle(fb->waitable_object);
      fb->waitable_object = NULL;
   }

   free(fb);
}

static void
panfrost_wgl_framebuffer_resize(struct stw_winsys_framebuffer *pfb,
                                struct pipe_context *ctx,
                                struct pipe_resource *templ)
{
   struct panfrost_wgl_framebuffer *fb = panfrost_wgl_fb(pfb);
   if (!templ || !templ->width0 || !templ->height0)
      return;
   if (!panfrost_wgl_ensure_dxgi(fb->screen))
      return;

   const DXGI_FORMAT dxgi_fmt = panfrost_wgl_dxgi_format(templ->format);
   if (dxgi_fmt == DXGI_FORMAT_UNKNOWN)
      return;

   const uint32_t w = templ->width0;
   const uint32_t h = templ->height0;
   const LONG ex_style = GetWindowLongA(fb->window, GWL_EXSTYLE);
   const bool want_dcomp = ((ex_style & WS_EX_NOREDIRECTIONBITMAP) != 0) &&
                           g_dxgi.dcomp != NULL;

   UINT hwnd_flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
   if (g_dxgi.allow_tearing)
      hwnd_flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
   /* CreateSwapChainForComposition rejects ALLOW_TEARING with DXGI_ERROR_INVALID_CALL. */
   const UINT dcomp_flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

   panfrost_wgl_release_slots(fb, ctx);

   if (!fb->swapchain) {
      DXGI_SWAP_CHAIN_DESC1 desc = {};
      desc.Width = w;
      desc.Height = h;
      desc.Format = dxgi_fmt;
      desc.SampleDesc.Count = 1;
      desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      desc.BufferCount = PANFROST_WGL_NUM_BUFFERS;
      desc.Scaling = DXGI_SCALING_STRETCH;
      desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
      desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
      desc.Flags = hwnd_flags;

      IDXGISwapChain1 *sc1 = NULL;
      HRESULT hr = E_FAIL;

      EnterCriticalSection(&g_dxgi.lock);
      if (!want_dcomp) {
         hr = g_dxgi.factory->CreateSwapChainForHwnd(
            g_dxgi.d3d11_dev, fb->window, &desc, NULL, NULL, &sc1);
         if (FAILED(hr) && (hwnd_flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)) {
            desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
            hr = g_dxgi.factory->CreateSwapChainForHwnd(
               g_dxgi.d3d11_dev, fb->window, &desc, NULL, NULL, &sc1);
         }
         fb->use_dcomp = false;
      }

      if (!sc1 && g_dxgi.dcomp) {
         desc.Flags = dcomp_flags;
         desc.AlphaMode = util_format_has_alpha(templ->format) && want_dcomp
                             ? DXGI_ALPHA_MODE_PREMULTIPLIED
                             : DXGI_ALPHA_MODE_IGNORE;
         hr = g_dxgi.factory->CreateSwapChainForComposition(
            g_dxgi.d3d11_dev, &desc, NULL, &sc1);
         if (SUCCEEDED(hr) && sc1) {
            hr = g_dxgi.dcomp->CreateTargetForHwnd(fb->window, FALSE, &fb->dcomp_target);
            if (SUCCEEDED(hr))
               hr = g_dxgi.dcomp->CreateVisual(&fb->dcomp_visual);
            if (SUCCEEDED(hr))
               hr = fb->dcomp_target->SetRoot(fb->dcomp_visual);
            if (SUCCEEDED(hr))
               hr = fb->dcomp_visual->SetContent(sc1);
            if (SUCCEEDED(hr))
               hr = g_dxgi.dcomp->Commit();
            if (SUCCEEDED(hr)) {
               fb->use_dcomp = true;
               fb->need_fillrect = want_dcomp;
            } else {
               if (fb->dcomp_visual) { fb->dcomp_visual->Release(); fb->dcomp_visual = NULL; }
               if (fb->dcomp_target) { fb->dcomp_target->Release(); fb->dcomp_target = NULL; }
               sc1->Release();
               sc1 = NULL;
            }
         }
      }

      if (SUCCEEDED(hr) && sc1) {
         g_dxgi.factory->MakeWindowAssociation(fb->window, DXGI_MWA_NO_ALT_ENTER);
         hr = sc1->QueryInterface(IID_PPV_ARGS(&fb->swapchain));
         sc1->Release();
      }
      LeaveCriticalSection(&g_dxgi.lock);

      if (FAILED(hr) || !fb->swapchain) {
         if (panfrost_wgl_debug_enabled())
            fprintf(stderr, "PANFROST_WGL: CreateSwapChain failed hr=0x%08lx\n",
                    (unsigned long)hr);
         return;
      }

      fb->swapchain->SetMaximumFrameLatency((UINT)MAX2(fb->latency, 1));
      fb->waitable_object = fb->swapchain->GetFrameLatencyWaitableObject();
      if (fb->waitable_object)
         WaitForSingleObject(fb->waitable_object, 2000);
   } else {
      UINT rflags = fb->use_dcomp ? dcomp_flags : hwnd_flags;
      EnterCriticalSection(&g_dxgi.lock);
      HRESULT hr = fb->swapchain->ResizeBuffers(
         PANFROST_WGL_NUM_BUFFERS, w, h, dxgi_fmt, rflags);
      if (FAILED(hr) && (rflags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)) {
         rflags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
         hr = fb->swapchain->ResizeBuffers(
            PANFROST_WGL_NUM_BUFFERS, w, h, dxgi_fmt, rflags);
      }
      LeaveCriticalSection(&g_dxgi.lock);
      if (FAILED(hr) && panfrost_wgl_debug_enabled())
         fprintf(stderr, "PANFROST_WGL: ResizeBuffers(%ux%u) failed hr=0x%08lx\n",
                 w, h, (unsigned long)hr);
   }

   if (!panfrost_wgl_alloc_slots(fb, w, h, templ->format))
      return;

   if (fb->single_buffered) {
      if (fb->offscreen_buffer)
         pipe_resource_reference(&fb->offscreen_buffer, NULL);
      struct pipe_resource local = *templ;
      local.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
      fb->offscreen_buffer = fb->screen->resource_create(fb->screen, &local);
   }
}

static bool
panfrost_wgl_framebuffer_present(struct stw_winsys_framebuffer *pfb, int interval)
{
   struct panfrost_wgl_framebuffer *fb = panfrost_wgl_fb(pfb);
   if (!fb->swapchain || !fb->slots[fb->cur_slot].shared_tex)
      return false;

   if (fb->need_fillrect && IsWindowVisible(fb->window)) {
      HDC hdc = GetWindowDC(fb->window);
      if (hdc) {
         RECT rect;
         if (GetWindowRect(fb->window, &rect)) {
            rect.right -= rect.left;
            rect.bottom -= rect.top;
            rect.left = 0;
            rect.top = 0;
            FillRect(hdc, &rect, (HBRUSH)GetStockObject(BLACK_BRUSH));
         }
         ReleaseDC(fb->window, hdc);
      }
      fb->need_fillrect = false;
   }

   /* Ensure Mali Node-0 GPU work on Panfrost's WDDM context has completed before
    * D3D11 performs its GPU-to-GPU CopyResource into the DXGI swapchain buffer. */
   mali_drm_drain_wddm();

   HRESULT hr = E_FAIL;
   EnterCriticalSection(&g_dxgi.lock);
   ID3D11Texture2D *backbuf = NULL;
   hr = fb->swapchain->GetBuffer(0, IID_PPV_ARGS(&backbuf));
   if (SUCCEEDED(hr) && backbuf) {
      g_dxgi.d3d11_ctx->CopyResource(backbuf, fb->slots[fb->cur_slot].shared_tex);
      g_dxgi.d3d11_ctx->Flush();
      backbuf->Release();

      UINT sync_interval = interval > 0 ? (UINT)interval : 0u;
      UINT flags = 0u;
      if (sync_interval == 0u && g_dxgi.allow_tearing && !fb->use_dcomp)
         flags |= DXGI_PRESENT_ALLOW_TEARING;

      hr = fb->swapchain->Present(sync_interval, flags);
      if (FAILED(hr) && (flags & DXGI_PRESENT_ALLOW_TEARING))
         hr = fb->swapchain->Present(0, 0);
   }
   LeaveCriticalSection(&g_dxgi.lock);

   if (SUCCEEDED(hr)) {
      fb->cur_slot = (fb->cur_slot + 1u) % PANFROST_WGL_NUM_BUFFERS;
      if (fb->waitable_object)
         WaitForSingleObject(fb->waitable_object, 2000);
   } else if (panfrost_wgl_debug_enabled()) {
      fprintf(stderr, "PANFROST_WGL: Present failed hr=0x%08lx\n", (unsigned long)hr);
   }

   return SUCCEEDED(hr);
}

static struct pipe_resource *
panfrost_wgl_framebuffer_get_resource(struct stw_winsys_framebuffer *pfb,
                                      enum st_attachment_type statt)
{
   struct panfrost_wgl_framebuffer *fb = panfrost_wgl_fb(pfb);
   if (!fb->swapchain)
      return NULL;

   if (fb->single_buffered && statt == ST_ATTACHMENT_FRONT_LEFT) {
      if (!fb->offscreen_buffer)
         return NULL;
      pipe_reference(NULL, &fb->offscreen_buffer->reference);
      return fb->offscreen_buffer;
   }

   uint32_t idx = fb->cur_slot;
   if (statt == ST_ATTACHMENT_FRONT_LEFT)
      idx = (fb->cur_slot + 1u) % PANFROST_WGL_NUM_BUFFERS;

   struct pipe_resource *res = fb->slots[idx].res;
   if (!res)
      return NULL;

   pipe_reference(NULL, &res->reference);
   return res;
}

static void
panfrost_wgl_framebuffer_flush_frontbuffer(struct stw_winsys_framebuffer *pfb,
                                           struct pipe_context *pipe)
{
   struct panfrost_wgl_framebuffer *fb = panfrost_wgl_fb(pfb);
   if (!fb->offscreen_buffer || !fb->slots[fb->cur_slot].res || !pipe)
      return;

   struct pipe_blit_info blit = {};
   blit.dst.resource = fb->slots[fb->cur_slot].res;
   blit.dst.box.width = blit.dst.resource->width0;
   blit.dst.box.height = blit.dst.resource->height0;
   blit.dst.box.depth = 1;
   blit.dst.format = blit.dst.resource->format;
   blit.src.resource = fb->offscreen_buffer;
   blit.src.box.width = blit.src.resource->width0;
   blit.src.box.height = blit.src.resource->height0;
   blit.src.box.depth = 1;
   blit.src.format = blit.src.resource->format;
   blit.mask = PIPE_MASK_RGBA;
   blit.filter = PIPE_TEX_FILTER_NEAREST;

   pipe->blit(pipe, &blit);
   pipe->flush_resource(pipe, blit.dst.resource);
   pipe->flush(pipe, NULL, 0);

   /* Single-buffered glFlush() must present the blitted DXGI slot to screen. */
   panfrost_wgl_framebuffer_present(pfb, 0);
}

static void
panfrost_wgl_framebuffer_set_latency(struct stw_winsys_framebuffer *pfb,
                                     int latency)
{
   if (latency < 1)
      return;
   struct panfrost_wgl_framebuffer *fb = panfrost_wgl_fb(pfb);
   fb->latency = latency;
   if (fb->swapchain)
      fb->swapchain->SetMaximumFrameLatency((UINT)latency);
}

extern "C" struct pipe_screen *
panfrost_wgl_create_screen(HDC hDC)
{
   (void)hDC;
   int fd = mali_drm_open_wddm();
   if (fd < 0) {
      if (panfrost_wgl_debug_enabled())
         fprintf(stderr, "PANFROST_WGL: mali_drm_open_wddm failed (errno=%d)\n", errno);
      return NULL;
   }

   driOptionCache info = {};
   driOptionCache values = {};
   struct pipe_screen_config config = {
      .options = &values,
      .options_info = &info,
   };
   driParseOptionInfo(&info, panfrost_wgl_options, ARRAY_SIZE(panfrost_wgl_options));
   struct pipe_screen *screen = panfrost_create_screen(fd, &config, NULL);
   driDestroyOptionCache(&values);
   driDestroyOptionInfo(&info);

   if (panfrost_wgl_debug_enabled()) {
      if (screen)
         fprintf(stderr, "PANFROST_WGL: direct screen ready: %s (ZERO Zink/Vulkan)\n",
                 screen->get_name(screen));
      else
         fprintf(stderr, "PANFROST_WGL: panfrost_create_screen failed (errno=%d)\n", errno);
   }
   return screen;
}

extern "C" bool
panfrost_wgl_get_adapter_luid(struct pipe_screen *screen,
                              HDC hDC,
                              LUID *adapter_luid)
{
   (void)hDC;
   if (!screen || !adapter_luid || !screen->get_screen_fd)
      return false;
   const int fd = screen->get_screen_fd(screen);
   if (fd < 0)
      return false;
   return mali_drm_get_adapter_luid(fd, (uint8_t *)adapter_luid) != 0;
}

extern "C" struct stw_winsys_framebuffer *
panfrost_wgl_create_framebuffer(struct pipe_screen *screen,
                                HWND hWnd,
                                int iPixelFormat)
{
   if (!screen || !hWnd || panfrost_wgl_gdi_forced())
      return NULL;

   const struct stw_pixelformat_info *pfi = stw_pixelformat_get_info(iPixelFormat);
   if (!pfi || (pfi->pfd.dwFlags & PFD_SUPPORT_GDI))
      return NULL;

   if (panfrost_wgl_dxgi_format(pfi->stvis.color_format) == DXGI_FORMAT_UNKNOWN)
      return NULL;

   if (!panfrost_wgl_ensure_dxgi(screen))
      return NULL;

   struct panfrost_wgl_framebuffer *fb =
      (struct panfrost_wgl_framebuffer *)calloc(1, sizeof(*fb));
   if (!fb)
      return NULL;

   fb->screen = screen;
   fb->window = hWnd;
   fb->pformat = pfi->stvis.color_format;
   fb->dxgi_format = panfrost_wgl_dxgi_format(fb->pformat);
   fb->single_buffered = (pfi->pfd.dwFlags & PFD_DOUBLEBUFFER) == 0;
   fb->latency = 2;

   fb->base.destroy = panfrost_wgl_framebuffer_destroy;
   fb->base.present = panfrost_wgl_framebuffer_present;
   fb->base.resize = panfrost_wgl_framebuffer_resize;
   fb->base.get_resource = panfrost_wgl_framebuffer_get_resource;
   fb->base.flush_frontbuffer = panfrost_wgl_framebuffer_flush_frontbuffer;
   fb->base.set_latency = panfrost_wgl_framebuffer_set_latency;

   return &fb->base;
}

/* Fallback presentation for memory/offscreen HDCs or PANFROST_WGL_GDI=1. */
extern "C" void
panfrost_wgl_present(struct pipe_screen *screen,
                     struct pipe_context *ctx,
                     struct pipe_resource *res,
                     HDC hDC)
{
   (void)screen;
   if (!ctx || !res || !hDC)
      return;

   struct pipe_transfer *xfer = NULL;
   struct pipe_box box = {};
   u_box_2d(0, 0, res->width0, res->height0, &box);
   void *map = ctx->texture_map(ctx, res, 0, PIPE_MAP_READ, &box, &xfer);
   if (!map || !xfer)
      return;

   const uint32_t w = res->width0;
   const uint32_t h = res->height0;
   const uint32_t row_bytes = w * 4u;
   const bool swap_rb = (res->format == PIPE_FORMAT_R8G8B8A8_UNORM ||
                         res->format == PIPE_FORMAT_R8G8B8A8_SRGB ||
                         res->format == PIPE_FORMAT_R8G8B8X8_UNORM ||
                         res->format == PIPE_FORMAT_R8G8B8X8_SRGB);

   uint8_t *packed = (uint8_t *)malloc((size_t)row_bytes * h);
   if (packed) {
      for (uint32_t y = 0; y < h; ++y) {
         const uint8_t *src = (const uint8_t *)map + (size_t)y * xfer->stride;
         uint8_t *dst = packed + (size_t)y * row_bytes;
         if (!swap_rb) {
            memcpy(dst, src, row_bytes);
         } else {
            for (uint32_t x = 0; x < w; ++x) {
               dst[x * 4u + 0u] = src[x * 4u + 2u];
               dst[x * 4u + 1u] = src[x * 4u + 1u];
               dst[x * 4u + 2u] = src[x * 4u + 0u];
               dst[x * 4u + 3u] = src[x * 4u + 3u];
            }
         }
      }

      BITMAPINFO bmi = {};
      bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      bmi.bmiHeader.biWidth = (LONG)w;
      bmi.bmiHeader.biHeight = -(LONG)h; /* top-down matching st/mesa */
      bmi.bmiHeader.biPlanes = 1;
      bmi.bmiHeader.biBitCount = 32;
      bmi.bmiHeader.biCompression = BI_RGB;

      StretchDIBits(hDC, 0, 0, (int)w, (int)h,
                    0, 0, (int)w, (int)h,
                    packed, &bmi, DIB_RGB_COLORS, SRCCOPY);
      free(packed);
   }

   ctx->texture_unmap(ctx, xfer);
}
