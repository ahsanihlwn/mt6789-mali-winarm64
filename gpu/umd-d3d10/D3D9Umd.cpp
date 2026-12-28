/* SPDX-License-Identifier: MIT */
/*
 * D3D9Umd.cpp --
 *    Global WDDM D3D9 / D3D9Ex User-Mode Display Driver (OpenAdapter)
 *    backed by Panfrost Gallium + Mali WDDM shared allocations.
 */

#include "DriverIncludes.h"
#include "D3D9Shader.h"
#include "State.h"
#include "Debug.h"

#include "../../drivers/panfrost/pan_public.h"
#include "mali_wddm_allocation.h"

#include <d3d9types.h>
#include <d3d9caps.h>

#include "cso_cache/cso_context.h"
#include "tgsi/tgsi_ureg.h"
#include "util/box.h"
#include "util/format/u_format.h"
#include "util/u_draw.h"
#include "util/u_framebuffer.h"
#include "util/u_inlines.h"
#include "util/u_math.h"
#include "util/u_memory.h"
#include "util/u_sampler.h"
#include "util/u_surface.h"
#include "compiler/glsl_types.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

EXTERN_C struct pipe_screen *d3d10_create_screen(void);
extern "C" void __cdecl mali_drm_drain_wddm(void);
extern "C" void __cdecl mali_drm_flush_wddm_batch(void);
extern "C" void MaliPaceBackgroundPresent(void);
extern "C" uint32_t __cdecl mali_drm_bridge_wddm_sync(uint32_t external_sync_handle);
extern "C" void __cdecl mali_drm_close_wddm_sync(uint32_t sync_handle);
extern "C" int __cdecl mali_drm_signal_wddm_sync_node0(uint32_t sync_handle, uint64_t value);

/* ---- Debug helper (opt-in via MALI_D3D9_DEBUG=1) ---- */

static bool
D3D9DebugEnabled(void)
{
   static int cached = -1;
   if (cached < 0) {
      char buf[8] = {};
      DWORD n = GetEnvironmentVariableA("MALI_D3D9_DEBUG", buf, sizeof(buf));
      cached = (n == 1 && buf[0] == '1') ? 1 : 0;
   }
   return cached != 0;
}

#define D3D9_LOG(...) do { if (D3D9DebugEnabled()) fprintf(stderr, "[MALI_D3D9] " __VA_ARGS__); } while (0)

/* ---- FourCC helper ---- */
#ifndef MAKEFOURCC
#define MAKEFOURCC(ch0, ch1, ch2, ch3) \
   ((UINT)(BYTE)(ch0) | ((UINT)(BYTE)(ch1) << 8) | ((UINT)(BYTE)(ch2) << 16) | ((UINT)(BYTE)(ch3) << 24))
#endif

static const D3DDDIFORMAT kFmtNV12 = (D3DDDIFORMAT)MAKEFOURCC('N', 'V', '1', '2');
static const D3DDDIFORMAT kFmtNULL = (D3DDDIFORMAT)MAKEFOURCC('N', 'U', 'L', 'L');
static const D3DDDIFORMAT kFmtINTZ = (D3DDDIFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z');
static const D3DDDIFORMAT kFmtDF24 = (D3DDDIFORMAT)MAKEFOURCC('D', 'F', '2', '4');
static const D3DDDIFORMAT kFmtDF16 = (D3DDDIFORMAT)MAKEFOURCC('D', 'F', '1', '6');
static const D3DDDIFORMAT kFmtATI1 = (D3DDDIFORMAT)MAKEFOURCC('A', 'T', 'I', '1');
static const D3DDDIFORMAT kFmtATI2 = (D3DDDIFORMAT)MAKEFOURCC('A', 'T', 'I', '2');

#define D3D9_MAX_VS_SAMPLERS 4
#define D3D9_STATESET_BEGIN   0u
#define D3D9_STATESET_END     1u
#define D3D9_STATESET_DELETE  2u
#define D3D9_STATESET_EXECUTE 3u
#define D3D9_STATESET_CAPTURE 4u
#define D3D9_STATESET_CREATE  5u

/* ---- Internal structs ---- */

struct D3D9Device;
struct D3D9StateBlock;

struct D3D9DevLock {
   CRITICAL_SECTION *cs;
   explicit D3D9DevLock(CRITICAL_SECTION *c) : cs(c) { if (cs) EnterCriticalSection(cs); }
   ~D3D9DevLock() { if (cs) LeaveCriticalSection(cs); }
};

struct D3D9Adapter {
   HANDLE hRTAdapter;
   D3DDDI_ADAPTERCALLBACKS callbacks;
   struct pipe_screen *screen;
   MALI_WDDM_UMD_PRIVATE_INFO scanout;
};

struct D3D9SharedRelease {
   HANDLE rtResource;
   struct pipe_resource *resource;
   D3D9SharedRelease *next;
};

struct D3D9RenameCookie {
   D3D9RenameCookie *prev;
   D3D9RenameCookie *next;
   struct pipe_resource *new_resource;
   UINT sub;
};

struct D3D9Resource {
   D3D9Device *owner_dev;
   D3D9Resource *dev_prev;
   D3D9Resource *dev_next;

   HANDLE hRTResource;
   D3DDDIFORMAT format;
   enum pipe_format pipe_fmt;
   D3DDDI_POOL pool;
   D3DDDI_RESOURCEFLAGS flags;
   UINT width;
   UINT height;
   UINT depth;
   UINT mip_levels;
   UINT surf_count;
   bool is_buffer;
   bool is_cube;
   bool is_volume;
   bool is_runtime_bgra;
   bool is_primary;
   bool is_yuv_sysmem;
   bool is_null_rt;

   struct pipe_resource *resource;
   D3DKMT_HANDLE runtime_allocation;
   D3D9SharedRelease *shared_release;

   /* Active CPU lock state (one per subresource, dynamically sized) */
   struct pipe_transfer **transfers;
   struct pipe_transfer **async_transfers;
   struct pipe_resource **staging;
   struct pipe_box *staging_box;
   bool *staging_dirty;

   /* Pending WDDM LockAsync(Discard) renamed generations awaiting pfnRename */
   D3D9RenameCookie *rename_cookies;
   struct pipe_resource *latest_async_res;

   /* Optional CPU backing for YUV offscreenplain surfaces (NV12/YUY2) */
   uint8_t *yuv_mem;
   UINT yuv_pitch;
   UINT yuv_size;

   /* Runtime-owned CPU backing for D3DPOOL_SYSTEMMEM resources (pSurfList[i].pSysMem) */
   bool has_sysmem;
   void **sys_mem;
   UINT *sys_pitch;
   UINT *sys_slice_pitch;

   /* Cached sampler view (owned by owner_dev->pipe's ralloc context) */
   struct pipe_sampler_view *sv;
   bool sv_srgb;
};

struct D3D9VertexDecl {
   UINT count;
   D3DDDIVERTEXELEMENT elems[32];
};

struct D3D9ShaderObj {
   bool is_ps;
   void *pipe_handle;
   struct d3d9_shader_info info;
};

struct D3D9FfpVsEntry {
   struct d3d9_ffp_vs_key key;
   D3D9ShaderObj *shader;
   D3D9FfpVsEntry *next;
};

struct D3D9FfpPsEntry {
   struct d3d9_ffp_ps_key key;
   D3D9ShaderObj *shader;
   D3D9FfpPsEntry *next;
};

struct D3D9Query {
   D3DDDIQUERYTYPE type;
   struct pipe_query *pq;
   struct pipe_fence_handle *fence;
   bool issued;
};

struct D3D9Device;

struct D3D9SamplerState {
   UINT addr_u;
   UINT addr_v;
   UINT addr_w;
   UINT border_color;
   UINT mag_filter;
   UINT min_filter;
   UINT mip_filter;
   float mip_lod_bias;
   UINT max_mip_level;
   UINT max_aniso;
   UINT srgb_tex;
};

struct D3D9StreamBinding {
   D3D9Resource *vb;
   const void *um_ptr;
   UINT offset;
   UINT stride;
   UINT freq;
};

#define D3D9_MAX_RS 256
#define D3D9_MAX_STREAMS 16
#define D3D9_MAX_RTS 4

struct D3D9StateBlock {
   D3D9StateBlock *prev;
   D3D9StateBlock *next;
   D3DSTATEBLOCKTYPE type;

   bool has_rs[D3D9_MAX_RS];
   UINT rs[D3D9_MAX_RS];

   bool has_samp[D3D9_MAX_SAMPLERS];
   D3D9SamplerState samp[D3D9_MAX_SAMPLERS];
   bool has_vs_samp[D3D9_MAX_VS_SAMPLERS];
   D3D9SamplerState vs_samp[D3D9_MAX_VS_SAMPLERS];

   bool has_tex[D3D9_MAX_SAMPLERS];
   D3D9Resource *tex[D3D9_MAX_SAMPLERS];
   bool has_vs_tex[D3D9_MAX_VS_SAMPLERS];
   D3D9Resource *vs_tex[D3D9_MAX_VS_SAMPLERS];

   bool has_tss[8][36];
   UINT tss[8][36];

   bool has_vs;
   D3D9ShaderObj *vs;
   bool has_ps;
   D3D9ShaderObj *ps;
   bool has_vdecl;
   D3D9VertexDecl *vdecl;

   bool has_stream[D3D9_MAX_STREAMS];
   D3D9StreamBinding streams[D3D9_MAX_STREAMS];
   bool has_ib;
   D3D9Resource *ib;
   UINT ib_stride;

   bool has_vp;
   D3DDDIARG_VIEWPORTINFO vp;
   bool has_zrange;
   D3DDDIARG_ZRANGE zrange;
   bool has_scissor;
   RECT scissor;

   bool has_vs_cb;
   bool has_vs_cb_reg[D3D9_CB_TOTAL_VEC4];
   float vs_cb[D3D9_CB_TOTAL_VEC4][4];
   bool has_ps_cb;
   bool has_ps_cb_reg[D3D9_CB_TOTAL_VEC4];
   float ps_cb[D3D9_CB_TOTAL_VEC4][4];
   bool has_mat;
   float mat_world[16];
   float mat_view[16];
   float mat_proj[16];
};

struct D3D9Device {
   D3D9Adapter *adapter;
   HANDLE hRTDevice;
   D3DDDI_DEVICECALLBACKS cb;

   CRITICAL_SECTION dev_lock;
   struct pipe_context *pipe;
   struct cso_context *cso;

   /* Live resources & stateblocks owned by this device (for safe teardown) */
   D3D9Resource *res_list;
   D3D9StateBlock *sb_list;
   D3D9StateBlock *recording_sb;
   UINT bound_fs_views;
   UINT bound_vs_views;

   /* WDDM paging & present */
   SRWLOCK paging_lock;
   D3DDDICB_CREATEPAGINGQUEUE paging;
   D3D9SharedRelease *pending_releases;
   HANDLE hContext;
   D3DKMT_HANDLE hPresentSync;
   uint32_t hKmtPresentSync;
   const volatile UINT64 *present_sync_cpu;
   UINT64 present_sync_value;
   bool present_sync_failed;
   D3DKMT_HANDLE hPresentDoneSync;
   const volatile UINT64 *present_done_cpu;
   HANDLE hPresentDoneEvent;
   UINT64 present_done_value;
   bool present_done_failed;

   /* Lazy present staging allocation if a non-runtime RT is presented directly */
   HANDLE hFallbackRtRes;
   D3DKMT_HANDLE hFallbackAlloc;
   struct pipe_resource *fallback_present_tex;
   UINT fallback_w;
   UINT fallback_h;

   /* Null VB for unused slots */
   struct pipe_resource *null_vb;

   /* Render targets & depth stencil */
   D3D9Resource *rt[D3D9_MAX_RTS];
   UINT rt_subres[D3D9_MAX_RTS];
   D3D9Resource *ds;
   bool fb_dirty;
   struct pipe_framebuffer_state fb;

   /* Viewport & scissor */
   D3DDDIARG_VIEWPORTINFO vp;
   D3DDDIARG_ZRANGE zrange;
   RECT scissor;
   bool vp_dirty;
   bool scissor_dirty;

   /* Render states, samplers, textures, TSS */
   UINT rs[D3D9_MAX_RS];
   bool blend_dirty;
   bool dsa_dirty;
   bool rast_dirty;

   D3D9SamplerState samp[D3D9_MAX_SAMPLERS];
   D3D9Resource *tex[D3D9_MAX_SAMPLERS];
   D3D9SamplerState vs_samp[D3D9_MAX_VS_SAMPLERS];
   D3D9Resource *vs_tex[D3D9_MAX_VS_SAMPLERS];
   bool samp_dirty;
   bool tex_dirty;
   bool vs_samp_dirty;
   bool vs_tex_dirty;

   UINT tss[8][36];

   /* Vertex / Index streams & shaders */
   D3D9StreamBinding streams[D3D9_MAX_STREAMS];
   D3D9Resource *ib;
   const void *ib_um_ptr;
   UINT ib_stride;

   D3D9VertexDecl *vdecl;
   D3D9ShaderObj *vs;
   D3D9ShaderObj *ps;
   bool velems_dirty;

   /* Cached FFP fallback shaders */
   D3D9FfpVsEntry *ffp_vs_list;
   D3D9FfpPsEntry *ffp_ps_list;

   /* Constant buffers (host shadows -> uploaded to Gallium cb0) */
   float vs_cb[D3D9_CB_TOTAL_VEC4][4];
   float ps_cb[D3D9_CB_TOTAL_VEC4][4];
   bool vs_cb_dirty;
   bool ps_cb_dirty;
   struct pipe_resource *vs_cb_buf;
   struct pipe_resource *ps_cb_buf;

   /* FFP matrices (World=256, View=2, Proj=3) */
   float mat_world[16];
   float mat_view[16];
   float mat_proj[16];
   bool mat_dirty;
};

/* ---- Format translation ---- */

static enum pipe_format
D3D9FormatToPipe(D3DDDIFORMAT fmt, bool srgb, bool *out_swiz_a8, bool *out_swiz_l8, bool *out_swiz_a8l8)
{
   if (out_swiz_a8) *out_swiz_a8 = false;
   if (out_swiz_l8) *out_swiz_l8 = false;
   if (out_swiz_a8l8) *out_swiz_a8l8 = false;

   switch ((UINT)fmt) {
   case D3DDDIFMT_A8R8G8B8:      return srgb ? PIPE_FORMAT_B8G8R8A8_SRGB : PIPE_FORMAT_B8G8R8A8_UNORM;
   case D3DDDIFMT_X8R8G8B8:      return srgb ? PIPE_FORMAT_B8G8R8X8_SRGB : PIPE_FORMAT_B8G8R8X8_UNORM;
   case D3DDDIFMT_A8B8G8R8:      return srgb ? PIPE_FORMAT_R8G8B8A8_SRGB : PIPE_FORMAT_R8G8B8A8_UNORM;
   case D3DDDIFMT_X8B8G8R8:      return srgb ? PIPE_FORMAT_R8G8B8X8_SRGB : PIPE_FORMAT_R8G8B8X8_UNORM;
   case D3DDDIFMT_R5G6B5:        return PIPE_FORMAT_B5G6R5_UNORM;
   case D3DDDIFMT_A1R5G5B5:      return PIPE_FORMAT_B5G5R5A1_UNORM;
   case D3DDDIFMT_X1R5G5B5:      return PIPE_FORMAT_B5G5R5X1_UNORM;
   case D3DDDIFMT_A4R4G4B4:      return PIPE_FORMAT_B4G4R4A4_UNORM;
   case D3DDDIFMT_A2B10G10R10:   return PIPE_FORMAT_R10G10B10A2_UNORM;
   case D3DDDIFMT_A2R10G10B10:   return PIPE_FORMAT_B10G10R10A2_UNORM;
   case D3DDDIFMT_G16R16:        return PIPE_FORMAT_R16G16_UNORM;
   case D3DDDIFMT_A16B16G16R16:  return PIPE_FORMAT_R16G16B16A16_UNORM;
   case D3DDDIFMT_R16F:          return PIPE_FORMAT_R16_FLOAT;
   case D3DDDIFMT_G16R16F:       return PIPE_FORMAT_R16G16_FLOAT;
   case D3DDDIFMT_A16B16G16R16F: return PIPE_FORMAT_R16G16B16A16_FLOAT;
   case D3DDDIFMT_R32F:          return PIPE_FORMAT_R32_FLOAT;
   case D3DDDIFMT_G32R32F:       return PIPE_FORMAT_R32G32_FLOAT;
   case D3DDDIFMT_A32B32G32R32F: return PIPE_FORMAT_R32G32B32A32_FLOAT;
   case D3DDDIFMT_A8:
      if (out_swiz_a8) *out_swiz_a8 = true;
      return PIPE_FORMAT_R8_UNORM;
   case D3DDDIFMT_L8:
      if (out_swiz_l8) *out_swiz_l8 = true;
      return PIPE_FORMAT_R8_UNORM;
   case D3DDDIFMT_A8L8:
      if (out_swiz_a8l8) *out_swiz_a8l8 = true;
      return PIPE_FORMAT_R8G8_UNORM;
   case D3DDDIFMT_DXT1:          return srgb ? PIPE_FORMAT_DXT1_SRGBA : PIPE_FORMAT_DXT1_RGBA;
   case D3DDDIFMT_DXT2:
   case D3DDDIFMT_DXT3:          return srgb ? PIPE_FORMAT_DXT3_SRGBA : PIPE_FORMAT_DXT3_RGBA;
   case D3DDDIFMT_DXT4:
   case D3DDDIFMT_DXT5:          return srgb ? PIPE_FORMAT_DXT5_SRGBA : PIPE_FORMAT_DXT5_RGBA;
   case D3DDDIFMT_V8U8:          return PIPE_FORMAT_R8G8_SNORM;
   case D3DDDIFMT_Q8W8V8U8:      return PIPE_FORMAT_R8G8B8A8_SNORM;
   case D3DDDIFMT_V16U16:        return PIPE_FORMAT_R16G16_SNORM;
   case D3DDDIFMT_D16:
   case D3DDDIFMT_D16_LOCKABLE:  return PIPE_FORMAT_Z16_UNORM;
   case D3DDDIFMT_D24X8:         return PIPE_FORMAT_Z24X8_UNORM;
   case D3DDDIFMT_D24S8:         return PIPE_FORMAT_Z24_UNORM_S8_UINT;
   case D3DDDIFMT_D32:
   case D3DDDIFMT_D32F_LOCKABLE: return PIPE_FORMAT_Z32_FLOAT;
   case D3DDDIFMT_INDEX16:       return PIPE_FORMAT_R16_UINT;
   case D3DDDIFMT_INDEX32:       return PIPE_FORMAT_R32_UINT;
   case D3DDDIFMT_VERTEXDATA:    return PIPE_FORMAT_R8_UINT;
   default:
      if (fmt == kFmtINTZ) return PIPE_FORMAT_Z24_UNORM_S8_UINT;
      if (fmt == kFmtDF24) return PIPE_FORMAT_Z24X8_UNORM;
      if (fmt == kFmtDF16) return PIPE_FORMAT_Z16_UNORM;
      if (fmt == kFmtATI1) return PIPE_FORMAT_RGTC1_UNORM;
      if (fmt == kFmtATI2) return PIPE_FORMAT_RGTC2_UNORM;
      if (fmt == kFmtNULL) return PIPE_FORMAT_B8G8R8A8_UNORM;
      return PIPE_FORMAT_NONE;
   }
}

static bool
IsBgraRuntimeCompatible(D3DDDIFORMAT fmt, uint32_t *out_reserved)
{
   switch (fmt) {
   case D3DDDIFMT_A8R8G8B8: *out_reserved = 0u; return true;
   case D3DDDIFMT_X8R8G8B8: *out_reserved = (uint32_t)DXGI_FORMAT_B8G8R8X8_UNORM; return true;
   case D3DDDIFMT_A8B8G8R8: *out_reserved = (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM; return true;
   case D3DDDIFMT_X8B8G8R8: *out_reserved = (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM; return true;
   default: return false;
   }
}

/* ---- WDDM Paging / Shared BGRA Allocation helpers ---- */

static bool
D3D9EnsurePaging(D3D9Device *dev)
{
   if (!dev->cb.pfnCreatePagingQueueCb || !dev->cb.pfnDestroyPagingQueueCb ||
       !dev->cb.pfnMapGpuVirtualAddressCb || !dev->cb.pfnFreeGpuVirtualAddressCb ||
       !dev->cb.pfnMakeResidentCb)
      return false;

   AcquireSRWLockExclusive(&dev->paging_lock);
   if (!dev->paging.hPagingQueue) {
      D3DDDICB_CREATEPAGINGQUEUE create = {};
      create.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
      HRESULT hr = dev->cb.pfnCreatePagingQueueCb(dev->hRTDevice, &create);
      if (SUCCEEDED(hr) && create.hPagingQueue && create.FenceValueCPUVirtualAddress) {
         dev->paging = create;
      } else if (SUCCEEDED(hr) && create.hPagingQueue) {
         D3DDDI_DESTROYPAGINGQUEUE destroy = {};
         destroy.hPagingQueue = create.hPagingQueue;
         dev->cb.pfnDestroyPagingQueueCb(dev->hRTDevice, &destroy);
      }
   }
   bool ok = dev->paging.hPagingQueue != 0;
   ReleaseSRWLockExclusive(&dev->paging_lock);
   return ok;
}

static bool
D3D9WaitPaging(D3D9Device *dev, UINT64 ticket)
{
   const volatile UINT64 *done =
      static_cast<const volatile UINT64 *>(dev->paging.FenceValueCPUVirtualAddress);
   if (!ticket || (done && *done >= ticket))
      return true;
   if (!done)
      return false;
   for (UINT i = 0; i < 4000u; ++i) {
      if (*done >= ticket)
         return true;
      YieldProcessor();
   }
   if (dev->cb.pfnWaitForSynchronizationObjectFromCpuCb && dev->paging.hSyncObject) {
      HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
      if (ev) {
         D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
         w.ObjectCount = 1;
         w.ObjectHandleArray = &dev->paging.hSyncObject;
         w.FenceValueArray = &ticket;
         w.hAsyncEvent = ev;
         if (SUCCEEDED(dev->cb.pfnWaitForSynchronizationObjectFromCpuCb(dev->hRTDevice, &w)))
            WaitForSingleObject(ev, 3000);
         CloseHandle(ev);
         return *done >= ticket;
      }
   }
   const ULONGLONG until = GetTickCount64() + 3000;
   while (*done < ticket && GetTickCount64() < until)
      Sleep(1);
   return *done >= ticket;
}

static struct pipe_resource *
D3D9ImportRuntimeBgra(D3D9Device *dev, D3DKMT_HANDLE alloc,
                      const struct pipe_resource *tmpl, const MALI_WDDM_BGRA_ALLOCATION &desc)
{
   if (!alloc || !D3D9EnsurePaging(dev))
      return NULL;

   D3DDDI_MAPGPUVIRTUALADDRESS map = {};
   map.hPagingQueue = dev->paging.hPagingQueue;
   map.hAllocation = alloc;
   map.SizeInPages = desc.Base.AllocationSize / desc.Base.Alignment;
   map.Protection.Write = TRUE;
   HRESULT hr = dev->cb.pfnMapGpuVirtualAddressCb(dev->hRTDevice, &map);
   if ((FAILED(hr) && hr != E_PENDING) || !map.VirtualAddress)
      return NULL;

   D3DDDI_MAKERESIDENT res = {};
   res.hPagingQueue = dev->paging.hPagingQueue;
   res.NumAllocations = 1;
   res.AllocationList = &alloc;
   HRESULT made = dev->cb.pfnMakeResidentCb(dev->hRTDevice, &res);

   struct pipe_resource *surf = NULL;
   if (SUCCEEDED(made) || made == E_PENDING) {
      UINT64 ticket = MAX2(map.PagingFenceValue, res.PagingFenceValue);
      if (D3D9WaitPaging(dev, ticket)) {
         surf = panfrost_resource_from_runtime(dev->pipe->screen, tmpl,
                                               map.VirtualAddress,
                                               desc.Base.AllocationSize,
                                               desc.RowPitch);
      }
   }
   if (!surf) {
      D3DDDICB_FREEGPUVIRTUALADDRESS unmap = {};
      unmap.BaseAddress = map.VirtualAddress;
      unmap.Size = desc.Base.AllocationSize;
      dev->cb.pfnFreeGpuVirtualAddressCb(dev->hRTDevice, &unmap);
   }
   return surf;
}

static void
D3D9FlushPendingReleases(D3D9Device *dev, bool drain)
{
   AcquireSRWLockExclusive(&dev->paging_lock);
   D3D9SharedRelease *rel = dev->pending_releases;
   dev->pending_releases = NULL;
   ReleaseSRWLockExclusive(&dev->paging_lock);

   if (rel || drain) {
      if (dev->pipe) {
         struct pipe_fence_handle *fence = NULL;
         dev->pipe->flush(dev->pipe, &fence, 0);
         if (fence) {
            dev->pipe->screen->fence_finish(dev->pipe->screen, dev->pipe, fence, 5000000000ull);
            dev->pipe->screen->fence_reference(dev->pipe->screen, &fence, NULL);
         }
      }
      mali_drm_drain_wddm();
   } else {
      if (dev->pipe)
         dev->pipe->flush(dev->pipe, NULL, 0);
      mali_drm_flush_wddm_batch();
   }

   while (rel) {
      D3D9SharedRelease *next = rel->next;
      pipe_resource_reference(&rel->resource, NULL);
      if (rel->rtResource && dev->cb.pfnDeallocateCb) {
         D3DDDICB_DEALLOCATE dealloc = {};
         dealloc.hResource = rel->rtResource;
         dev->cb.pfnDeallocateCb(dev->hRTDevice, &dealloc);
      }
      free(rel);
      rel = next;
   }
}

static bool
D3D9EnsureContext(D3D9Device *dev)
{
   if (dev->hContext)
      return true;
   if (!dev->cb.pfnCreateContextVirtualCb)
      return false;
   D3DDDICB_CREATECONTEXTVIRTUAL ctx = {};
   ctx.EngineAffinity = 1;
   HRESULT hr = dev->cb.pfnCreateContextVirtualCb(dev->hRTDevice, &ctx);
   if (FAILED(hr) || !ctx.hContext)
      return false;
   dev->hContext = ctx.hContext;
   return true;
}

static bool
D3D9EnsureAsyncPresentSync(D3D9Device *dev)
{
   if (dev->hPresentSync && dev->hKmtPresentSync)
      return true;
   if (dev->present_sync_failed)
      return false;
   if (!dev->cb.pfnCreateSynchronizationObject2Cb ||
       !dev->cb.pfnWaitForSynchronizationObjectFromGpuCb ||
       !dev->cb.pfnDestroySynchronizationObjectCb) {
      dev->present_sync_failed = true;
      return false;
   }
   D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 c = {};
   c.Info.Type = D3DDDI_MONITORED_FENCE;
   c.Info.Flags.Shared = 1;
   c.Info.Flags.NtSecuritySharing = 1;
   c.Info.MonitoredFence.InitialFenceValue = 0;
   if (FAILED(dev->cb.pfnCreateSynchronizationObject2Cb(dev->hRTDevice, &c)) || !c.hSyncObject) {
      dev->present_sync_failed = true;
      return false;
   }
   uint32_t kmt = mali_drm_bridge_wddm_sync(c.hSyncObject);
   if (!kmt) {
      D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT d = { c.hSyncObject };
      dev->cb.pfnDestroySynchronizationObjectCb(dev->hRTDevice, &d);
      dev->present_sync_failed = true;
      return false;
   }
   dev->hPresentSync = c.hSyncObject;
   dev->hKmtPresentSync = kmt;
   dev->present_sync_cpu =
      static_cast<const volatile UINT64 *>(c.Info.MonitoredFence.FenceValueCPUVirtualAddress);
   dev->present_sync_value = 0;
   return true;
}

static void
D3D9FlushAndOrderPresent(D3D9Device *dev)
{
   if (dev->hContext && D3D9EnsureAsyncPresentSync(dev)) {
      if (dev->present_sync_cpu && dev->present_sync_value >= 2u &&
          dev->cb.pfnWaitForSynchronizationObjectFromCpuCb) {
         UINT64 target = dev->present_sync_value - 2u;
         if (*dev->present_sync_cpu < target) {
            HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
            if (ev) {
               D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
               w.ObjectCount = 1;
               w.ObjectHandleArray = &dev->hPresentSync;
               w.FenceValueArray = &target;
               w.hAsyncEvent = ev;
               if (SUCCEEDED(dev->cb.pfnWaitForSynchronizationObjectFromCpuCb(dev->hRTDevice, &w)))
                  WaitForSingleObject(ev, 500);
               CloseHandle(ev);
            }
         }
      }
      dev->pipe->flush(dev->pipe, NULL, 0);
      UINT64 val = ++dev->present_sync_value;
      if (mali_drm_signal_wddm_sync_node0(dev->hKmtPresentSync, val)) {
         D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU gw = {};
         gw.hContext = dev->hContext;
         gw.ObjectCount = 1;
         gw.ObjectHandleArray = &dev->hPresentSync;
         gw.MonitoredFenceValueArray = &val;
         if (SUCCEEDED(dev->cb.pfnWaitForSynchronizationObjectFromGpuCb(dev->hRTDevice, &gw)))
            return;
      }
   }
   struct pipe_fence_handle *fence = NULL;
   dev->pipe->flush(dev->pipe, &fence, 0);
   mali_drm_flush_wddm_batch();
   if (fence) {
      dev->pipe->screen->fence_finish(dev->pipe->screen, dev->pipe, fence, 3000000000ull);
      dev->pipe->screen->fence_reference(dev->pipe->screen, &fence, NULL);
   } else {
      mali_drm_drain_wddm();
   }
}

static bool
D3D9EnsurePresentDoneSync(D3D9Device *dev)
{
   if (dev->hPresentDoneSync && dev->present_done_cpu)
      return true;
   if (dev->present_done_failed)
      return false;
   if (!dev->cb.pfnCreateSynchronizationObject2Cb ||
       !dev->cb.pfnSignalSynchronizationObjectFromGpuCb ||
       !dev->cb.pfnWaitForSynchronizationObjectFromCpuCb ||
       !dev->cb.pfnDestroySynchronizationObjectCb) {
      dev->present_done_failed = true;
      return false;
   }
   D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 c = {};
   c.Info.Type = D3DDDI_MONITORED_FENCE;
   c.Info.MonitoredFence.InitialFenceValue = 0;
   if (FAILED(dev->cb.pfnCreateSynchronizationObject2Cb(dev->hRTDevice, &c)) ||
       !c.hSyncObject || !c.Info.MonitoredFence.FenceValueCPUVirtualAddress) {
      if (c.hSyncObject) {
         D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT d = { c.hSyncObject };
         dev->cb.pfnDestroySynchronizationObjectCb(dev->hRTDevice, &d);
      }
      dev->present_done_failed = true;
      return false;
   }
   dev->hPresentDoneSync = c.hSyncObject;
   dev->present_done_cpu =
      static_cast<const volatile UINT64 *>(c.Info.MonitoredFence.FenceValueCPUVirtualAddress);
   dev->present_done_value = 0;
   if (!dev->hPresentDoneEvent)
      dev->hPresentDoneEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
   return true;
}

/* Wait for the PresentCopy job submitted to dev->hContext to finish reading
 * the swapchain backbuffer before returning. Without this, Panfrost's separate
 * Node-0 context can immediately clear/overwrite a single-buffered COPY
 * backbuffer (e.g. Java2D/Swing) before KMD PresentCopy finishes reading it! */
static void
D3D9WaitPresentComplete(D3D9Device *dev)
{
   if (!dev->hContext || !D3D9EnsurePresentDoneSync(dev))
      return;
   UINT64 doneVal = ++dev->present_done_value;
   D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU sig = {};
   sig.hContext = dev->hContext;
   sig.ObjectCount = 1;
   sig.ObjectHandleArray = &dev->hPresentDoneSync;
   sig.MonitoredFenceValueArray = &doneVal;
   if (FAILED(dev->cb.pfnSignalSynchronizationObjectFromGpuCb(dev->hRTDevice, &sig)))
      return;
   if (*dev->present_done_cpu >= doneVal)
      return;
   if (dev->hPresentDoneEvent) {
      ResetEvent(dev->hPresentDoneEvent);
      D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
      w.ObjectCount = 1;
      w.ObjectHandleArray = &dev->hPresentDoneSync;
      w.FenceValueArray = &doneVal;
      w.hAsyncEvent = dev->hPresentDoneEvent;
      if (SUCCEEDED(dev->cb.pfnWaitForSynchronizationObjectFromCpuCb(dev->hRTDevice, &w)))
         WaitForSingleObject(dev->hPresentDoneEvent, 500);
   }
}

/* ---- State conversion helpers ---- */

static unsigned
D3D9BlendToPipe(UINT b)
{
   switch (b) {
   case D3DBLEND_ZERO:            return PIPE_BLENDFACTOR_ZERO;
   case D3DBLEND_ONE:             return PIPE_BLENDFACTOR_ONE;
   case D3DBLEND_SRCCOLOR:        return PIPE_BLENDFACTOR_SRC_COLOR;
   case D3DBLEND_INVSRCCOLOR:     return PIPE_BLENDFACTOR_INV_SRC_COLOR;
   case D3DBLEND_SRCALPHA:        return PIPE_BLENDFACTOR_SRC_ALPHA;
   case D3DBLEND_INVSRCALPHA:     return PIPE_BLENDFACTOR_INV_SRC_ALPHA;
   case D3DBLEND_DESTALPHA:       return PIPE_BLENDFACTOR_DST_ALPHA;
   case D3DBLEND_INVDESTALPHA:    return PIPE_BLENDFACTOR_INV_DST_ALPHA;
   case D3DBLEND_DESTCOLOR:       return PIPE_BLENDFACTOR_DST_COLOR;
   case D3DBLEND_INVDESTCOLOR:    return PIPE_BLENDFACTOR_INV_DST_COLOR;
   case D3DBLEND_SRCALPHASAT:     return PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE;
   case D3DBLEND_BLENDFACTOR:     return PIPE_BLENDFACTOR_CONST_COLOR;
   case D3DBLEND_INVBLENDFACTOR:  return PIPE_BLENDFACTOR_INV_CONST_COLOR;
   default:                       return PIPE_BLENDFACTOR_ONE;
   }
}

static unsigned
D3D9BlendOpToPipe(UINT op)
{
   switch (op) {
   case D3DBLENDOP_ADD:         return PIPE_BLEND_ADD;
   case D3DBLENDOP_SUBTRACT:    return PIPE_BLEND_SUBTRACT;
   case D3DBLENDOP_REVSUBTRACT: return PIPE_BLEND_REVERSE_SUBTRACT;
   case D3DBLENDOP_MIN:         return PIPE_BLEND_MIN;
   case D3DBLENDOP_MAX:         return PIPE_BLEND_MAX;
   default:                     return PIPE_BLEND_ADD;
   }
}

static unsigned
D3D9CmpToPipe(UINT cmp)
{
   switch (cmp) {
   case D3DCMP_NEVER:        return PIPE_FUNC_NEVER;
   case D3DCMP_LESS:         return PIPE_FUNC_LESS;
   case D3DCMP_EQUAL:        return PIPE_FUNC_EQUAL;
   case D3DCMP_LESSEQUAL:    return PIPE_FUNC_LEQUAL;
   case D3DCMP_GREATER:      return PIPE_FUNC_GREATER;
   case D3DCMP_NOTEQUAL:     return PIPE_FUNC_NOTEQUAL;
   case D3DCMP_GREATEREQUAL: return PIPE_FUNC_GEQUAL;
   case D3DCMP_ALWAYS:       return PIPE_FUNC_ALWAYS;
   default:                  return PIPE_FUNC_ALWAYS;
   }
}

static unsigned
D3D9StencilOpToPipe(UINT op)
{
   switch (op) {
   case D3DSTENCILOP_KEEP:    return PIPE_STENCIL_OP_KEEP;
   case D3DSTENCILOP_ZERO:    return PIPE_STENCIL_OP_ZERO;
   case D3DSTENCILOP_REPLACE: return PIPE_STENCIL_OP_REPLACE;
   case D3DSTENCILOP_INCRSAT: return PIPE_STENCIL_OP_INCR;
   case D3DSTENCILOP_DECRSAT: return PIPE_STENCIL_OP_DECR;
   case D3DSTENCILOP_INVERT:  return PIPE_STENCIL_OP_INVERT;
   case D3DSTENCILOP_INCR:    return PIPE_STENCIL_OP_INCR_WRAP;
   case D3DSTENCILOP_DECR:    return PIPE_STENCIL_OP_DECR_WRAP;
   default:                   return PIPE_STENCIL_OP_KEEP;
   }
}

static unsigned
D3D9WrapToPipe(UINT a)
{
   switch (a) {
   case D3DTADDRESS_WRAP:       return PIPE_TEX_WRAP_REPEAT;
   case D3DTADDRESS_MIRROR:     return PIPE_TEX_WRAP_MIRROR_REPEAT;
   case D3DTADDRESS_CLAMP:      return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
   case D3DTADDRESS_BORDER:     return PIPE_TEX_WRAP_CLAMP_TO_BORDER;
   case D3DTADDRESS_MIRRORONCE: return PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE;
   default:                     return PIPE_TEX_WRAP_REPEAT;
   }
}

static enum pipe_format
D3D9DeclTypeToPipe(UCHAR t)
{
   switch (t) {
   case D3DDECLTYPE_FLOAT1:    return PIPE_FORMAT_R32_FLOAT;
   case D3DDECLTYPE_FLOAT2:    return PIPE_FORMAT_R32G32_FLOAT;
   case D3DDECLTYPE_FLOAT3:    return PIPE_FORMAT_R32G32B32_FLOAT;
   case D3DDECLTYPE_FLOAT4:    return PIPE_FORMAT_R32G32B32A32_FLOAT;
   case D3DDECLTYPE_D3DCOLOR:  return PIPE_FORMAT_B8G8R8A8_UNORM;
   case D3DDECLTYPE_UBYTE4:    return PIPE_FORMAT_R8G8B8A8_USCALED;
   case D3DDECLTYPE_SHORT2:    return PIPE_FORMAT_R16G16_SSCALED;
   case D3DDECLTYPE_SHORT4:    return PIPE_FORMAT_R16G16B16A16_SSCALED;
   case D3DDECLTYPE_UBYTE4N:   return PIPE_FORMAT_R8G8B8A8_UNORM;
   case D3DDECLTYPE_SHORT2N:   return PIPE_FORMAT_R16G16_SNORM;
   case D3DDECLTYPE_SHORT4N:   return PIPE_FORMAT_R16G16B16A16_SNORM;
   case D3DDECLTYPE_USHORT2N:  return PIPE_FORMAT_R16G16_UNORM;
   case D3DDECLTYPE_USHORT4N:  return PIPE_FORMAT_R16G16B16A16_UNORM;
   case D3DDECLTYPE_UDEC3:     return PIPE_FORMAT_R10G10B10X2_USCALED;
   case D3DDECLTYPE_DEC3N:     return PIPE_FORMAT_R10G10B10X2_SNORM;
   case D3DDECLTYPE_FLOAT16_2: return PIPE_FORMAT_R16G16_FLOAT;
   case D3DDECLTYPE_FLOAT16_4: return PIPE_FORMAT_R16G16B16A16_FLOAT;
   default:                    return PIPE_FORMAT_R32G32B32A32_FLOAT;
   }
}

static enum mesa_prim
D3D9PrimToPipe(D3DPRIMITIVETYPE pt, UINT prim_count, UINT *out_verts)
{
   switch (pt) {
   case D3DPT_POINTLIST:     *out_verts = prim_count;       return MESA_PRIM_POINTS;
   case D3DPT_LINELIST:      *out_verts = prim_count * 2u;  return MESA_PRIM_LINES;
   case D3DPT_LINESTRIP:     *out_verts = prim_count + 1u;  return MESA_PRIM_LINE_STRIP;
   case D3DPT_TRIANGLELIST:  *out_verts = prim_count * 3u;  return MESA_PRIM_TRIANGLES;
   case D3DPT_TRIANGLESTRIP: *out_verts = prim_count + 2u;  return MESA_PRIM_TRIANGLE_STRIP;
   case D3DPT_TRIANGLEFAN:   *out_verts = prim_count + 2u;  return MESA_PRIM_TRIANGLE_FAN;
   default:                  *out_verts = 0u;               return MESA_PRIM_TRIANGLES;
   }
}

static void
Mat4Identity(float m[16])
{
   memset(m, 0, 16 * sizeof(float));
   m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void
Mat4Mul(float out[16], const float a[16], const float b[16])
{
   float r[16];
   for (int row = 0; row < 4; ++row) {
      for (int col = 0; col < 4; ++col) {
         float s = 0.0f;
         for (int k = 0; k < 4; ++k)
            s += a[row * 4 + k] * b[k * 4 + col];
         r[row * 4 + col] = s;
      }
   }
   memcpy(out, r, sizeof(r));
}

/* ---- FFP shader cache & helpers ---- */

static inline void
D3D9UnpackColor(UINT argb, float out[4])
{
   out[0] = ((argb >> 16) & 0xFFu) / 255.0f;
   out[1] = ((argb >> 8) & 0xFFu) / 255.0f;
   out[2] = ((argb) & 0xFFu) / 255.0f;
   out[3] = ((argb >> 24) & 0xFFu) / 255.0f;
}

static D3D9ShaderObj *
D3D9GetFfpVs(D3D9Device *dev, const struct d3d9_ffp_vs_key &key)
{
   for (D3D9FfpVsEntry *e = dev->ffp_vs_list; e; e = e->next) {
      if (memcmp(&e->key, &key, sizeof(key)) == 0)
         return e->shader;
   }
   D3D9ShaderObj *sh = (D3D9ShaderObj *)calloc(1, sizeof(*sh));
   if (!sh)
      return NULL;
   const struct tgsi_token *toks = d3d9_create_ffp_vs(&key, &sh->info);
   if (!toks) {
      free(sh);
      return NULL;
   }
   struct pipe_shader_state st = {};
   st.tokens = toks;
   sh->pipe_handle = dev->pipe->create_vs_state(dev->pipe, &st);
   ureg_free_tokens(toks);
   sh->info.tokens = NULL;
   if (!sh->pipe_handle) {
      free(sh);
      return NULL;
   }
   D3D9FfpVsEntry *e = (D3D9FfpVsEntry *)calloc(1, sizeof(*e));
   if (!e) {
      dev->pipe->delete_vs_state(dev->pipe, sh->pipe_handle);
      free(sh);
      return NULL;
   }
   e->key = key;
   e->shader = sh;
   e->next = dev->ffp_vs_list;
   dev->ffp_vs_list = e;
   return sh;
}

static D3D9ShaderObj *
D3D9GetFfpPs(D3D9Device *dev, const struct d3d9_ffp_ps_key &key)
{
   for (D3D9FfpPsEntry *e = dev->ffp_ps_list; e; e = e->next) {
      if (memcmp(&e->key, &key, sizeof(key)) == 0)
         return e->shader;
   }
   D3D9ShaderObj *sh = (D3D9ShaderObj *)calloc(1, sizeof(*sh));
   if (!sh)
      return NULL;
   sh->is_ps = true;
   const struct tgsi_token *toks = d3d9_create_ffp_ps(&key, &sh->info);
   if (!toks) {
      free(sh);
      return NULL;
   }
   struct pipe_shader_state st = {};
   st.tokens = toks;
   sh->pipe_handle = dev->pipe->create_fs_state(dev->pipe, &st);
   ureg_free_tokens(toks);
   sh->info.tokens = NULL;
   if (!sh->pipe_handle) {
      free(sh);
      return NULL;
   }
   D3D9FfpPsEntry *e = (D3D9FfpPsEntry *)calloc(1, sizeof(*e));
   if (!e) {
      dev->pipe->delete_fs_state(dev->pipe, sh->pipe_handle);
      free(sh);
      return NULL;
   }
   e->key = key;
   e->shader = sh;
   e->next = dev->ffp_ps_list;
   dev->ffp_ps_list = e;
   return sh;
}

/* ---- Flush Gallium state before Draw / Clear ---- */

static void
D3D9LinkResource(D3D9Device *dev, D3D9Resource *res)
{
   res->owner_dev = dev;
   res->dev_prev = NULL;
   res->dev_next = dev->res_list;
   if (dev->res_list)
      dev->res_list->dev_prev = res;
   dev->res_list = res;
}

static void
D3D9UnlinkResource(D3D9Device *dev, D3D9Resource *res)
{
   if (res->owner_dev != dev)
      return;
   if (res->dev_prev)
      res->dev_prev->dev_next = res->dev_next;
   else if (dev->res_list == res)
      dev->res_list = res->dev_next;
   if (res->dev_next)
      res->dev_next->dev_prev = res->dev_prev;
   res->dev_prev = NULL;
   res->dev_next = NULL;
   res->owner_dev = NULL;
}

static void
D3D9SyncFramebuffer(D3D9Device *dev)
{
   if (!dev->fb_dirty)
      return;

   struct pipe_framebuffer_state fb = {};
   UINT w = 0, h = 0;
   UINT max_cb = 0;
   bool srgb_write = dev->rs[D3DDDIRS_SRGBWRITEENABLE] != 0;

   for (UINT i = 0; i < D3D9_MAX_RTS; ++i) {
      D3D9Resource *r = dev->rt[i];
      if (!r || !r->resource || r->is_null_rt)
         continue;
      UINT sub = dev->rt_subres[i];
      UINT level = sub % r->mip_levels;
      UINT layer = sub / r->mip_levels;
      struct pipe_surface *s = &fb.cbufs[i];
      s->texture = r->resource;
      s->format = D3D9FormatToPipe(r->format, srgb_write, NULL, NULL, NULL);
      if (s->format == PIPE_FORMAT_NONE)
         s->format = r->resource->format;
      s->level = level;
      s->first_layer = layer;
      s->last_layer = layer;
      if (w == 0) {
         w = u_minify(r->resource->width0, level);
         h = u_minify(r->resource->height0, level);
      }
      max_cb = i + 1;
   }
   fb.nr_cbufs = max_cb;

   if (dev->ds && dev->ds->resource) {
      fb.zsbuf.texture = dev->ds->resource;
      fb.zsbuf.format = dev->ds->resource->format;
      fb.zsbuf.level = 0;
      fb.zsbuf.first_layer = 0;
      fb.zsbuf.last_layer = 0;
      if (w == 0) {
         w = dev->ds->resource->width0;
         h = dev->ds->resource->height0;
      }
   }
   fb.width = w;
   fb.height = h;
   fb.layers = 1;

   cso_set_framebuffer(dev->cso, &fb);
   dev->fb = fb;
   dev->fb_dirty = false;
}

static void
D3D9SyncPipelineState(D3D9Device *dev, D3D9ShaderObj *active_vs, D3D9ShaderObj *active_ps)
{
   D3D9SyncFramebuffer(dev);

   if (dev->vp_dirty) {
      float w = (float)(dev->vp.Width ? dev->vp.Width : dev->fb.width);
      float h = (float)(dev->vp.Height ? dev->vp.Height : dev->fb.height);
      float x = (float)dev->vp.X;
      float y = (float)dev->vp.Y;
      float minz = dev->zrange.MinZ;
      float maxz = dev->zrange.MaxZ;
      struct pipe_viewport_state vps = {};
      vps.scale[0] = w * 0.5f;
      vps.scale[1] = -h * 0.5f;
      vps.scale[2] = maxz - minz;
      vps.translate[0] = x + w * 0.5f;
      vps.translate[1] = y + h * 0.5f;
      vps.translate[2] = minz;
      dev->pipe->set_viewport_states(dev->pipe, 0, 1, &vps);

      /* Also update FFP RHW screen->NDC constants in vs_cb[D3D9_CB_AUX_BASE + 4] */
      float invW = (w > 0.0f) ? (2.0f / w) : 0.0f;
      float invH = (h > 0.0f) ? (-2.0f / h) : 0.0f;
      dev->vs_cb[D3D9_CB_AUX_BASE + 4][0] = invW;
      dev->vs_cb[D3D9_CB_AUX_BASE + 4][1] = invH;
      dev->vs_cb[D3D9_CB_AUX_BASE + 4][2] = -1.0f - x * invW;
      dev->vs_cb[D3D9_CB_AUX_BASE + 4][3] = 1.0f - y * invH;
      dev->vs_cb_dirty = true;
      dev->vp_dirty = false;
   }

   if (dev->scissor_dirty) {
      struct pipe_scissor_state sc = {};
      sc.minx = dev->scissor.left < 0 ? 0u : (unsigned)dev->scissor.left;
      sc.miny = dev->scissor.top < 0 ? 0u : (unsigned)dev->scissor.top;
      sc.maxx = dev->scissor.right < 0 ? 0u : (unsigned)dev->scissor.right;
      sc.maxy = dev->scissor.bottom < 0 ? 0u : (unsigned)dev->scissor.bottom;
      dev->pipe->set_scissor_states(dev->pipe, 0, 1, &sc);
      dev->scissor_dirty = false;
   }

   if (dev->rast_dirty) {
      struct pipe_rasterizer_state r = {};
      r.half_pixel_center = 0;
      r.bottom_edge_rule = 0;
      r.clip_halfz = 1;
      r.front_ccw = 0;
      r.depth_clip_near = 1;
      r.depth_clip_far = 1;
      r.point_quad_rasterization = 1;
      r.point_size = 1.0f;
      r.line_width = 1.0f;
      r.scissor = dev->rs[D3DDDIRS_SCISSORTESTENABLE] ? 1 : 0;

      UINT cull = dev->rs[D3DDDIRS_CULLMODE];
      if (cull == D3DCULL_CW)
         r.cull_face = PIPE_FACE_FRONT;
      else if (cull == D3DCULL_CCW)
         r.cull_face = PIPE_FACE_BACK;
      else
         r.cull_face = PIPE_FACE_NONE;

      UINT fill = dev->rs[D3DDDIRS_FILLMODE];
      unsigned pfill = PIPE_POLYGON_MODE_FILL;
      if (fill == D3DFILL_WIREFRAME) pfill = PIPE_POLYGON_MODE_LINE;
      else if (fill == D3DFILL_POINT) pfill = PIPE_POLYGON_MODE_POINT;
      r.fill_front = pfill;
      r.fill_back = pfill;

      cso_set_rasterizer(dev->cso, &r);
      dev->rast_dirty = false;
   }

   if (dev->blend_dirty) {
      struct pipe_blend_state b = {};
      bool en = dev->rs[D3DDDIRS_ALPHABLENDENABLE] != 0;
      bool sep = dev->rs[D3DDDIRS_SEPARATEALPHABLENDENABLE] != 0;
      UINT src_rgb = D3D9BlendToPipe(dev->rs[D3DDDIRS_SRCBLEND]);
      UINT dst_rgb = D3D9BlendToPipe(dev->rs[D3DDDIRS_DESTBLEND]);
      UINT op_rgb  = D3D9BlendOpToPipe(dev->rs[D3DDDIRS_BLENDOP]);
      UINT src_a   = sep ? D3D9BlendToPipe(dev->rs[D3DDDIRS_SRCBLENDALPHA]) : src_rgb;
      UINT dst_a   = sep ? D3D9BlendToPipe(dev->rs[D3DDDIRS_DESTBLENDALPHA]) : dst_rgb;
      UINT op_a    = sep ? D3D9BlendOpToPipe(dev->rs[D3DDDIRS_BLENDOPALPHA]) : op_rgb;

      static const UINT kMaskRs[D3D9_MAX_RTS] = {
         D3DDDIRS_COLORWRITEENABLE,
         D3DDDIRS_COLORWRITEENABLE1,
         D3DDDIRS_COLORWRITEENABLE2,
         D3DDDIRS_COLORWRITEENABLE3
      };
      b.independent_blend_enable = 1;
      for (UINT i = 0; i < D3D9_MAX_RTS; ++i) {
         b.rt[i].blend_enable = en ? 1 : 0;
         b.rt[i].rgb_func = op_rgb;
         b.rt[i].rgb_src_factor = src_rgb;
         b.rt[i].rgb_dst_factor = dst_rgb;
         b.rt[i].alpha_func = op_a;
         b.rt[i].alpha_src_factor = src_a;
         b.rt[i].alpha_dst_factor = dst_a;
         b.rt[i].colormask = dev->rs[kMaskRs[i]] & 0xFu;
      }
      cso_set_blend(dev->cso, &b);

      UINT bf = dev->rs[D3DDDIRS_BLENDFACTOR];
      struct pipe_blend_color bc;
      bc.color[0] = ((bf >> 16) & 0xFFu) / 255.0f;
      bc.color[1] = ((bf >> 8) & 0xFFu) / 255.0f;
      bc.color[2] = ((bf) & 0xFFu) / 255.0f;
      bc.color[3] = ((bf >> 24) & 0xFFu) / 255.0f;
      dev->pipe->set_blend_color(dev->pipe, &bc);

      dev->blend_dirty = false;
   }

   if (dev->dsa_dirty) {
      struct pipe_depth_stencil_alpha_state dsa = {};
      bool has_ds = (dev->ds && dev->ds->resource != NULL);
      if (has_ds && dev->rs[D3DDDIRS_ZENABLE] != D3DZB_FALSE) {
         dsa.depth_enabled = 1;
         dsa.depth_writemask = dev->rs[D3DDDIRS_ZWRITEENABLE] ? 1 : 0;
         dsa.depth_func = D3D9CmpToPipe(dev->rs[D3DDDIRS_ZFUNC]);
      }
      if (has_ds && dev->rs[D3DDDIRS_STENCILENABLE]) {
         dsa.stencil[0].enabled = 1;
         dsa.stencil[0].func = D3D9CmpToPipe(dev->rs[D3DDDIRS_STENCILFUNC]);
         dsa.stencil[0].fail_op = D3D9StencilOpToPipe(dev->rs[D3DDDIRS_STENCILFAIL]);
         dsa.stencil[0].zfail_op = D3D9StencilOpToPipe(dev->rs[D3DDDIRS_STENCILZFAIL]);
         dsa.stencil[0].zpass_op = D3D9StencilOpToPipe(dev->rs[D3DDDIRS_STENCILPASS]);
         dsa.stencil[0].valuemask = dev->rs[D3DDDIRS_STENCILMASK] & 0xFFu;
         dsa.stencil[0].writemask = dev->rs[D3DDDIRS_STENCILWRITEMASK] & 0xFFu;
         if (dev->rs[D3DDDIRS_TWOSIDEDSTENCILMODE]) {
            dsa.stencil[1].enabled = 1;
            dsa.stencil[1].func = D3D9CmpToPipe(dev->rs[D3DDDIRS_CCW_STENCILFUNC]);
            dsa.stencil[1].fail_op = D3D9StencilOpToPipe(dev->rs[D3DDDIRS_CCW_STENCILFAIL]);
            dsa.stencil[1].zfail_op = D3D9StencilOpToPipe(dev->rs[D3DDDIRS_CCW_STENCILZFAIL]);
            dsa.stencil[1].zpass_op = D3D9StencilOpToPipe(dev->rs[D3DDDIRS_CCW_STENCILPASS]);
            dsa.stencil[1].valuemask = dsa.stencil[0].valuemask;
            dsa.stencil[1].writemask = dsa.stencil[0].writemask;
         }
      }
      cso_set_depth_stencil_alpha(dev->cso, &dsa);

      struct pipe_stencil_ref sr = {};
      sr.ref_value[0] = (uint8_t)(dev->rs[D3DDDIRS_STENCILREF] & 0xFFu);
      sr.ref_value[1] = sr.ref_value[0];
      dev->pipe->set_stencil_ref(dev->pipe, sr);

      /* Sync PS alpha-test constants in ps_cb[D3D9_CB_AUX_BASE] */
      dev->ps_cb[D3D9_CB_AUX_BASE][0] = (dev->rs[D3DDDIRS_ALPHAREF] & 0xFFu) / 255.0f;
      dev->ps_cb[D3D9_CB_AUX_BASE][1] = (float)dev->rs[D3DDDIRS_ALPHAFUNC];
      dev->ps_cb[D3D9_CB_AUX_BASE][2] = dev->rs[D3DDDIRS_ALPHATESTENABLE] ? 1.0f : 0.0f;
      dev->ps_cb[D3D9_CB_AUX_BASE][3] = 0.0f;
      dev->ps_cb_dirty = true;
      dev->dsa_dirty = false;
   }

   if (dev->mat_dirty) {
      float wv[16], wvp[16];
      Mat4Mul(wv, dev->mat_world, dev->mat_view);
      Mat4Mul(wvp, wv, dev->mat_proj);
      /* Transpose into 4 column vec4s for DP4 in FFP VS */
      for (int c = 0; c < 4; ++c) {
         dev->vs_cb[D3D9_CB_AUX_BASE + c][0] = wvp[0 * 4 + c];
         dev->vs_cb[D3D9_CB_AUX_BASE + c][1] = wvp[1 * 4 + c];
         dev->vs_cb[D3D9_CB_AUX_BASE + c][2] = wvp[2 * 4 + c];
         dev->vs_cb[D3D9_CB_AUX_BASE + c][3] = wvp[3 * 4 + c];
      }
      dev->vs_cb_dirty = true;
      dev->mat_dirty = false;
   }

   /* Upload constant buffers if dirty */
   if (dev->vs_cb_dirty) {
      if (!dev->vs_cb_buf) {
         dev->vs_cb_buf = pipe_buffer_create(dev->pipe->screen, PIPE_BIND_CONSTANT_BUFFER,
                                             PIPE_USAGE_STREAM, sizeof(dev->vs_cb));
      }
      if (dev->vs_cb_buf) {
         struct pipe_box box = { 0, 0, 0, (int)sizeof(dev->vs_cb), 1, 1 };
         dev->pipe->buffer_subdata(dev->pipe, dev->vs_cb_buf, PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                                   0, sizeof(dev->vs_cb), dev->vs_cb);
         (void)box;
         struct pipe_constant_buffer cb = {};
         cb.buffer = dev->vs_cb_buf;
         cb.buffer_offset = 0;
         cb.buffer_size = sizeof(dev->vs_cb);
         dev->pipe->set_constant_buffer(dev->pipe, MESA_SHADER_VERTEX, 0, &cb);
      }
      dev->vs_cb_dirty = false;
   }

   if (dev->ps_cb_dirty) {
      if (!dev->ps_cb_buf) {
         dev->ps_cb_buf = pipe_buffer_create(dev->pipe->screen, PIPE_BIND_CONSTANT_BUFFER,
                                             PIPE_USAGE_STREAM, sizeof(dev->ps_cb));
      }
      if (dev->ps_cb_buf) {
         dev->pipe->buffer_subdata(dev->pipe, dev->ps_cb_buf, PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                                   0, sizeof(dev->ps_cb), dev->ps_cb);
         struct pipe_constant_buffer cb = {};
         cb.buffer = dev->ps_cb_buf;
         cb.buffer_offset = 0;
         cb.buffer_size = sizeof(dev->ps_cb);
         dev->pipe->set_constant_buffer(dev->pipe, MESA_SHADER_FRAGMENT, 0, &cb);
      }
      dev->ps_cb_dirty = false;
   }

   /* Samplers & textures for PS */
   bool need_more_fs = (active_ps && active_ps->info.sampler_mask &&
                        util_last_bit(active_ps->info.sampler_mask) > dev->bound_fs_views);
   if (dev->samp_dirty || dev->tex_dirty || need_more_fs) {
      struct pipe_sampler_state sstates[D3D9_MAX_SAMPLERS];
      const struct pipe_sampler_state *sstate_ptrs[D3D9_MAX_SAMPLERS];
      struct pipe_sampler_view *views[D3D9_MAX_SAMPLERS] = {};
      unsigned max_samp = 0;

      for (unsigned i = 0; i < D3D9_MAX_SAMPLERS; ++i) {
         const D3D9SamplerState &ss = dev->samp[i];
         memset(&sstates[i], 0, sizeof(sstates[i]));
         sstates[i].wrap_s = D3D9WrapToPipe(ss.addr_u);
         sstates[i].wrap_t = D3D9WrapToPipe(ss.addr_v);
         sstates[i].wrap_r = D3D9WrapToPipe(ss.addr_w);
         sstates[i].mag_img_filter = (ss.mag_filter >= D3DTEXF_LINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
         sstates[i].min_img_filter = (ss.min_filter >= D3DTEXF_LINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
         if (ss.mip_filter == D3DTEXF_NONE)
            sstates[i].min_mip_filter = PIPE_TEX_MIPFILTER_NONE;
         else if (ss.mip_filter >= D3DTEXF_LINEAR)
            sstates[i].min_mip_filter = PIPE_TEX_MIPFILTER_LINEAR;
         else
            sstates[i].min_mip_filter = PIPE_TEX_MIPFILTER_NEAREST;
         sstates[i].lod_bias = ss.mip_lod_bias;
         sstates[i].min_lod = (float)ss.max_mip_level;
         sstates[i].max_lod = (ss.mip_filter == D3DTEXF_NONE) ? (float)ss.max_mip_level : 1000.0f;
         sstates[i].max_anisotropy = (ss.min_filter == D3DTEXF_ANISOTROPIC || ss.mag_filter == D3DTEXF_ANISOTROPIC)
                                     ? MIN2(ss.max_aniso, 16u) : 0u;
         sstates[i].border_color.f[0] = ((ss.border_color >> 16) & 0xFFu) / 255.0f;
         sstates[i].border_color.f[1] = ((ss.border_color >> 8) & 0xFFu) / 255.0f;
         sstates[i].border_color.f[2] = ((ss.border_color) & 0xFFu) / 255.0f;
         sstates[i].border_color.f[3] = ((ss.border_color >> 24) & 0xFFu) / 255.0f;
         sstate_ptrs[i] = &sstates[i];

         D3D9Resource *tr = dev->tex[i];
         if (tr && tr->resource) {
            bool want_srgb = ss.srgb_tex != 0;
            if (!tr->sv || tr->sv_srgb != want_srgb) {
               if (tr->sv)
                  pipe_sampler_view_reference(&tr->sv, NULL);
               struct pipe_sampler_view tmpl = {};
               u_sampler_view_default_template(&tmpl, tr->resource, tr->resource->format);
               bool sw_a8 = false, sw_l8 = false, sw_a8l8 = false;
               enum pipe_format pf = D3D9FormatToPipe(tr->format, want_srgb, &sw_a8, &sw_l8, &sw_a8l8);
               if (pf != PIPE_FORMAT_NONE)
                  tmpl.format = pf;
               if (sw_a8) {
                  tmpl.swizzle_r = PIPE_SWIZZLE_0;
                  tmpl.swizzle_g = PIPE_SWIZZLE_0;
                  tmpl.swizzle_b = PIPE_SWIZZLE_0;
                  tmpl.swizzle_a = PIPE_SWIZZLE_X;
               } else if (sw_l8) {
                  tmpl.swizzle_r = PIPE_SWIZZLE_X;
                  tmpl.swizzle_g = PIPE_SWIZZLE_X;
                  tmpl.swizzle_b = PIPE_SWIZZLE_X;
                  tmpl.swizzle_a = PIPE_SWIZZLE_1;
               } else if (sw_a8l8) {
                  tmpl.swizzle_r = PIPE_SWIZZLE_X;
                  tmpl.swizzle_g = PIPE_SWIZZLE_X;
                  tmpl.swizzle_b = PIPE_SWIZZLE_X;
                  tmpl.swizzle_a = PIPE_SWIZZLE_Y;
               }
               tr->sv = dev->pipe->create_sampler_view(dev->pipe, tr->resource, &tmpl);
               tr->sv_srgb = want_srgb;
            }
            views[i] = tr->sv;
            max_samp = i + 1;
         }
      }
      if (active_ps && active_ps->info.sampler_mask) {
         unsigned needed = util_last_bit(active_ps->info.sampler_mask);
         if (needed > max_samp)
            max_samp = needed;
      }
      unsigned unbind_fs = (dev->bound_fs_views > max_samp) ? (dev->bound_fs_views - max_samp) : 0u;
      if (max_samp > 0)
         cso_set_samplers(dev->cso, MESA_SHADER_FRAGMENT, max_samp, sstate_ptrs);
      if (max_samp > 0 || unbind_fs > 0)
         dev->pipe->set_sampler_views(dev->pipe, MESA_SHADER_FRAGMENT, 0, max_samp, unbind_fs, views);
      dev->bound_fs_views = max_samp;
      dev->samp_dirty = false;
      dev->tex_dirty = false;
   }

   /* Vertex texture fetch samplers & views (D3DVERTEXTEXTURESAMPLER0..3) */
   if (dev->vs_samp_dirty || dev->vs_tex_dirty) {
      struct pipe_sampler_state vs_sstates[D3D9_MAX_VS_SAMPLERS];
      const struct pipe_sampler_state *vs_sstate_ptrs[D3D9_MAX_VS_SAMPLERS];
      struct pipe_sampler_view *vs_views[D3D9_MAX_VS_SAMPLERS] = {};
      unsigned max_vs_samp = 0;

      for (unsigned i = 0; i < D3D9_MAX_VS_SAMPLERS; ++i) {
         const D3D9SamplerState &ss = dev->vs_samp[i];
         memset(&vs_sstates[i], 0, sizeof(vs_sstates[i]));
         vs_sstates[i].wrap_s = D3D9WrapToPipe(ss.addr_u);
         vs_sstates[i].wrap_t = D3D9WrapToPipe(ss.addr_v);
         vs_sstates[i].wrap_r = D3D9WrapToPipe(ss.addr_w);
         vs_sstates[i].mag_img_filter = (ss.mag_filter >= D3DTEXF_LINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
         vs_sstates[i].min_img_filter = (ss.min_filter >= D3DTEXF_LINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
         vs_sstates[i].min_mip_filter = (ss.mip_filter == D3DTEXF_NONE) ? PIPE_TEX_MIPFILTER_NONE :
                                        ((ss.mip_filter >= D3DTEXF_LINEAR) ? PIPE_TEX_MIPFILTER_LINEAR : PIPE_TEX_MIPFILTER_NEAREST);
         vs_sstates[i].lod_bias = ss.mip_lod_bias;
         vs_sstates[i].min_lod = (float)ss.max_mip_level;
         vs_sstates[i].max_lod = (ss.mip_filter == D3DTEXF_NONE) ? (float)ss.max_mip_level : 1000.0f;
         vs_sstate_ptrs[i] = &vs_sstates[i];

         D3D9Resource *tr = dev->vs_tex[i];
         if (tr && tr->resource) {
            bool want_srgb = ss.srgb_tex != 0;
            if (!tr->sv || tr->sv_srgb != want_srgb) {
               if (tr->sv)
                  pipe_sampler_view_reference(&tr->sv, NULL);
               struct pipe_sampler_view tmpl = {};
               u_sampler_view_default_template(&tmpl, tr->resource, tr->resource->format);
               enum pipe_format pf = D3D9FormatToPipe(tr->format, want_srgb, NULL, NULL, NULL);
               if (pf != PIPE_FORMAT_NONE)
                  tmpl.format = pf;
               tr->sv = dev->pipe->create_sampler_view(dev->pipe, tr->resource, &tmpl);
               tr->sv_srgb = want_srgb;
            }
            vs_views[i] = tr->sv;
            max_vs_samp = i + 1;
         }
      }
      unsigned unbind_vs = (dev->bound_vs_views > max_vs_samp) ? (dev->bound_vs_views - max_vs_samp) : 0u;
      if (max_vs_samp > 0)
         cso_set_samplers(dev->cso, MESA_SHADER_VERTEX, max_vs_samp, vs_sstate_ptrs);
      if (max_vs_samp > 0 || unbind_vs > 0)
         dev->pipe->set_sampler_views(dev->pipe, MESA_SHADER_VERTEX, 0, max_vs_samp, unbind_vs, vs_views);
      dev->bound_vs_views = max_vs_samp;
      dev->vs_samp_dirty = false;
      dev->vs_tex_dirty = false;
   }

   /* Bind shaders */
   if (active_vs && active_vs->pipe_handle)
      dev->pipe->bind_vs_state(dev->pipe, active_vs->pipe_handle);
   if (active_ps && active_ps->pipe_handle)
      dev->pipe->bind_fs_state(dev->pipe, active_ps->pipe_handle);
}

static void
D3D9PrepareVertexState(D3D9Device *dev, D3D9ShaderObj *active_vs,
                       UINT min_vert_bytes,
                       struct pipe_resource **out_temp_vbs, UINT *out_num_temp_vbs)
{
   *out_num_temp_vbs = 0;

   struct cso_velems_state velems = {};
   unsigned max_stream = 0;

   if (active_vs && active_vs->info.num_inputs > 0 && dev->vdecl && dev->vdecl->count > 0) {
      velems.count = active_vs->info.num_inputs;
      for (unsigned i = 0; i < active_vs->info.num_inputs; ++i) {
         const struct d3d9_vs_input_map &in = active_vs->info.vs_inputs[i];
         const D3DDDIVERTEXELEMENT *matched = NULL;
         for (unsigned e = 0; e < dev->vdecl->count; ++e) {
            const D3DDDIVERTEXELEMENT &el = dev->vdecl->elems[e];
            if (el.Usage == in.usage && el.UsageIndex == in.usage_index) {
               matched = &el;
               break;
            }
         }
         /* Fallback: match POSITIONT <-> POSITION */
         if (!matched && (in.usage == 0 || in.usage == 9)) {
            for (unsigned e = 0; e < dev->vdecl->count; ++e) {
               const D3DDDIVERTEXELEMENT &el = dev->vdecl->elems[e];
               if ((el.Usage == 0 || el.Usage == 9) && el.UsageIndex == in.usage_index) {
                  matched = &el;
                  break;
               }
            }
         }
         if (matched && matched->Stream < D3D9_MAX_STREAMS) {
            velems.velems[i].src_offset = matched->Offset;
            velems.velems[i].vertex_buffer_index = matched->Stream;
            velems.velems[i].src_format = D3D9DeclTypeToPipe(matched->Type);
            velems.velems[i].src_stride = dev->streams[matched->Stream].stride;
            UINT freq = dev->streams[matched->Stream].freq;
            if (freq & 0x80000000u /* D3DSTREAMSOURCE_INSTANCEDATA */) {
               UINT div = freq & 0x3FFFFFFFu;
               velems.velems[i].instance_divisor = div ? div : 1u;
            } else {
               velems.velems[i].instance_divisor = 0u;
            }
            if (matched->Stream + 1u > max_stream)
               max_stream = matched->Stream + 1u;
         } else {
            velems.velems[i].src_offset = 0;
            velems.velems[i].vertex_buffer_index = 0;
            velems.velems[i].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
            velems.velems[i].src_stride = 0;
            if (max_stream == 0) max_stream = 1;
         }
      }
   }
   cso_set_vertex_elements(dev->cso, &velems);

   if (!dev->null_vb && max_stream > 0) {
      static const uint8_t zeros[4096] = {};
      dev->null_vb = pipe_buffer_create_with_data(dev->pipe, PIPE_BIND_VERTEX_BUFFER,
                                                  PIPE_USAGE_IMMUTABLE, sizeof(zeros), zeros);
   }

   struct pipe_vertex_buffer vbs[D3D9_MAX_STREAMS] = {};
   for (unsigned s = 0; s < max_stream; ++s) {
      const D3D9StreamBinding &sb = dev->streams[s];
      const void *cpu_ptr = sb.um_ptr;
      UINT cpu_avail = min_vert_bytes;
      if (!cpu_ptr && sb.vb && sb.vb->has_sysmem && sb.vb->sys_mem && sb.vb->sys_mem[0]) {
         UINT off = MIN2(sb.offset, sb.vb->width);
         cpu_ptr = (const uint8_t *)sb.vb->sys_mem[0] + off;
         cpu_avail = sb.vb->width > off ? (sb.vb->width - off) : 0u;
      }
      if (cpu_ptr && cpu_avail > 0) {
         UINT bytes = min_vert_bytes;
         if (bytes < sb.stride * 4u)
            bytes = sb.stride * 4u;
         if (bytes < 64u)
            bytes = 64u;
         if (!sb.um_ptr && bytes > cpu_avail)
            bytes = cpu_avail;
         struct pipe_resource *tmp =
            pipe_buffer_create_with_data(dev->pipe, PIPE_BIND_VERTEX_BUFFER,
                                         PIPE_USAGE_STREAM, bytes, cpu_ptr);
         if (tmp) {
            vbs[s].buffer.resource = tmp;
            vbs[s].buffer_offset = 0;
            out_temp_vbs[(*out_num_temp_vbs)++] = tmp;
         } else {
            vbs[s].buffer.resource = dev->null_vb;
         }
      } else if (sb.vb && sb.vb->resource) {
         vbs[s].buffer.resource = sb.vb->resource;
         vbs[s].buffer_offset = sb.offset;
      } else {
         vbs[s].buffer.resource = dev->null_vb;
         vbs[s].buffer_offset = 0;
      }
   }
   if (max_stream > 0)
      cso_set_vertex_buffers(dev->cso, max_stream, vbs);
}

static void
D3D9ResolveActiveShaders(D3D9Device *dev, D3D9ShaderObj **out_vs, D3D9ShaderObj **out_ps)
{
   D3D9ShaderObj *vs = dev->vs;
   D3D9ShaderObj *ps = dev->ps;

   bool rhw = false, has_col0 = false, has_col1 = false;
   uint8_t tex_mask = 0;
   if (dev->vdecl) {
      for (UINT i = 0; i < dev->vdecl->count; ++i) {
         UCHAR u = dev->vdecl->elems[i].Usage;
         UCHAR ui = dev->vdecl->elems[i].UsageIndex;
         if (u == D3DDECLUSAGE_POSITIONT) rhw = true;
         else if (u == D3DDECLUSAGE_COLOR) {
            if (ui == 0) has_col0 = true;
            else if (ui == 1) has_col1 = true;
         } else if (u == D3DDECLUSAGE_TEXCOORD && ui < 8u) {
            tex_mask |= (uint8_t)(1u << ui);
         }
      }
   }
   if (!vs) {
      struct d3d9_ffp_vs_key vkey = {};
      vkey.rhw = rhw ? 1u : 0u;
      vkey.has_col0 = has_col0 ? 1u : 0u;
      vkey.has_col1 = has_col1 ? 1u : 0u;
      vkey.tex_mask = tex_mask;
      vs = D3D9GetFfpVs(dev, vkey);
   }
   if (!ps) {
      struct d3d9_ffp_ps_key pkey = {};
      pkey.has_col0 = has_col0 ? 1u : 0u;
      pkey.has_col1 = has_col1 ? 1u : 0u;
      for (UINT s = 0; s < D3D9_FFP_PS_MAX_STAGES; ++s) {
         UINT cop = dev->tss[s][D3DDDITSS_COLOROP];
         if (cop == D3DTOP_DISABLE || cop == 0u) {
            pkey.st[s].color_op = (uint8_t)D3DTOP_DISABLE;
            break;
         }
         bool has_t = (dev->tex[s] && dev->tex[s]->resource != NULL);
         pkey.st[s].has_tex = has_t ? 1u : 0u;
         pkey.st[s].color_op = (uint8_t)(cop & 0xFFu);
         pkey.st[s].color_arg1 = (uint8_t)(dev->tss[s][D3DDDITSS_COLORARG1] & 0x3Fu);
         pkey.st[s].color_arg2 = (uint8_t)(dev->tss[s][D3DDDITSS_COLORARG2] & 0x3Fu);
         pkey.st[s].color_arg0 = (uint8_t)(dev->tss[s][D3DDDITSS_COLORARG0] & 0x3Fu);
         UINT aop = dev->tss[s][D3DDDITSS_ALPHAOP];
         pkey.st[s].alpha_op = (uint8_t)((aop ? aop : D3DTOP_DISABLE) & 0xFFu);
         pkey.st[s].alpha_arg1 = (uint8_t)(dev->tss[s][D3DDDITSS_ALPHAARG1] & 0x3Fu);
         pkey.st[s].alpha_arg2 = (uint8_t)(dev->tss[s][D3DDDITSS_ALPHAARG2] & 0x3Fu);
         pkey.st[s].alpha_arg0 = (uint8_t)(dev->tss[s][D3DDDITSS_ALPHAARG0] & 0x3Fu);
         pkey.st[s].texcoord_idx = (uint8_t)(dev->tss[s][D3DDDITSS_TEXCOORDINDEX] & 7u);
         pkey.st[s].result_arg = (dev->tss[s][D3DDDITSS_RESULTARG] == D3DTA_TEMP) ? 1u : 0u;
      }
      ps = D3D9GetFfpPs(dev, pkey);
   }
   *out_vs = vs;
   *out_ps = ps;
}

/* ---- D3D9 Device Functions ---- */

static HRESULT APIENTRY
D3D9SetRenderState(HANDLE hDevice, const D3DDDIARG_RENDERSTATE *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   UINT st = (UINT)pData->State;
   if (st < D3D9_MAX_RS) {
      if (dev->recording_sb) {
         dev->recording_sb->has_rs[st] = true;
         dev->recording_sb->rs[st] = pData->Value;
         return S_OK;
      }
      if (dev->rs[st] != pData->Value) {
         dev->rs[st] = pData->Value;
         switch (st) {
         case D3DDDIRS_ALPHABLENDENABLE:
         case D3DDDIRS_SRCBLEND:
         case D3DDDIRS_DESTBLEND:
         case D3DDDIRS_BLENDOP:
         case D3DDDIRS_SEPARATEALPHABLENDENABLE:
         case D3DDDIRS_SRCBLENDALPHA:
         case D3DDDIRS_DESTBLENDALPHA:
         case D3DDDIRS_BLENDOPALPHA:
         case D3DDDIRS_BLENDFACTOR:
         case D3DDDIRS_COLORWRITEENABLE:
         case D3DDDIRS_COLORWRITEENABLE1:
         case D3DDDIRS_COLORWRITEENABLE2:
         case D3DDDIRS_COLORWRITEENABLE3:
            dev->blend_dirty = true;
            break;
         case D3DDDIRS_ZENABLE:
         case D3DDDIRS_ZWRITEENABLE:
         case D3DDDIRS_ZFUNC:
         case D3DDDIRS_STENCILENABLE:
         case D3DDDIRS_STENCILFAIL:
         case D3DDDIRS_STENCILZFAIL:
         case D3DDDIRS_STENCILPASS:
         case D3DDDIRS_STENCILFUNC:
         case D3DDDIRS_STENCILREF:
         case D3DDDIRS_STENCILMASK:
         case D3DDDIRS_STENCILWRITEMASK:
         case D3DDDIRS_TWOSIDEDSTENCILMODE:
         case D3DDDIRS_CCW_STENCILFAIL:
         case D3DDDIRS_CCW_STENCILZFAIL:
         case D3DDDIRS_CCW_STENCILPASS:
         case D3DDDIRS_CCW_STENCILFUNC:
         case D3DDDIRS_ALPHATESTENABLE:
         case D3DDDIRS_ALPHAREF:
         case D3DDDIRS_ALPHAFUNC:
            dev->dsa_dirty = true;
            break;
         case D3DDDIRS_CULLMODE:
         case D3DDDIRS_FILLMODE:
         case D3DDDIRS_SCISSORTESTENABLE:
            dev->rast_dirty = true;
            break;
         case D3DDDIRS_SRGBWRITEENABLE:
            dev->fb_dirty = true;
            break;
         case D3DDDIRS_TEXTUREFACTOR:
            D3D9UnpackColor(pData->Value, dev->ps_cb[D3D9_CB_AUX_BASE + 1]);
            dev->ps_cb_dirty = true;
            break;
         default:
            break;
         }
      }
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetTextureStageState(HANDLE hDevice, const D3DDDIARG_TEXTURESTAGESTATE *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);

   UINT stage = pData->Stage;
   UINT st = (UINT)pData->State;

   auto apply_samp = [&](D3D9SamplerState &ss, bool *dirty_tex) -> bool {
      switch (st) {
      case D3DDDITSS_ADDRESSU:      ss.addr_u = pData->Value; return true;
      case D3DDDITSS_ADDRESSV:      ss.addr_v = pData->Value; return true;
      case D3DDDITSS_ADDRESSW:      ss.addr_w = pData->Value; return true;
      case D3DDDITSS_BORDERCOLOR:   ss.border_color = pData->Value; return true;
      case D3DDDITSS_MAGFILTER:     ss.mag_filter = pData->Value; return true;
      case D3DDDITSS_MINFILTER:     ss.min_filter = pData->Value; return true;
      case D3DDDITSS_MIPFILTER:     ss.mip_filter = pData->Value; return true;
      case D3DDDITSS_MIPMAPLODBIAS: memcpy(&ss.mip_lod_bias, &pData->Value, 4); return true;
      case D3DDDITSS_MAXMIPLEVEL:   ss.max_mip_level = pData->Value; return true;
      case D3DDDITSS_MAXANISOTROPY: ss.max_aniso = pData->Value; return true;
      case D3DDDITSS_SRGBTEXTURE:   ss.srgb_tex = pData->Value; if (dirty_tex) *dirty_tex = true; return true;
      default: return false;
      }
   };

   if (dev->recording_sb) {
      if (stage < D3D9_MAX_SAMPLERS) {
         if (!dev->recording_sb->has_samp[stage])
            dev->recording_sb->samp[stage] = dev->samp[stage];
         if (apply_samp(dev->recording_sb->samp[stage], NULL))
            dev->recording_sb->has_samp[stage] = true;
      } else if (stage >= 257u && stage < 257u + D3D9_MAX_VS_SAMPLERS) {
         UINT vs = stage - 257u;
         if (!dev->recording_sb->has_vs_samp[vs])
            dev->recording_sb->vs_samp[vs] = dev->vs_samp[vs];
         if (apply_samp(dev->recording_sb->vs_samp[vs], NULL))
            dev->recording_sb->has_vs_samp[vs] = true;
      }
      if (stage < 8 && st < 36) {
         dev->recording_sb->has_tss[stage][st] = true;
         dev->recording_sb->tss[stage][st] = pData->Value;
      }
      return S_OK;
   }

   /* In WDDM D3D9 DDI, sampler states arrive via SetTextureStageState! */
   if (stage < D3D9_MAX_SAMPLERS) {
      if (apply_samp(dev->samp[stage], &dev->tex_dirty))
         dev->samp_dirty = true;
   } else if (stage >= 257u && stage < 257u + D3D9_MAX_VS_SAMPLERS) {
      if (apply_samp(dev->vs_samp[stage - 257u], &dev->vs_tex_dirty))
         dev->vs_samp_dirty = true;
   }
   if (stage < 8 && st < 36) {
      dev->tss[stage][st] = pData->Value;
      if (stage < D3D9_FFP_PS_MAX_STAGES && st == D3DDDITSS_CONSTANT) {
         D3D9UnpackColor(pData->Value, dev->ps_cb[D3D9_CB_AUX_BASE + 2 + stage]);
         dev->ps_cb_dirty = true;
      }
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetTexture(HANDLE hDevice, UINT Stage, HANDLE hTexture)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      if (Stage < D3D9_MAX_SAMPLERS) {
         dev->recording_sb->has_tex[Stage] = true;
         dev->recording_sb->tex[Stage] = (D3D9Resource *)hTexture;
      } else if (Stage >= 257u && Stage < 257u + D3D9_MAX_VS_SAMPLERS) {
         dev->recording_sb->has_vs_tex[Stage - 257u] = true;
         dev->recording_sb->vs_tex[Stage - 257u] = (D3D9Resource *)hTexture;
      }
      return S_OK;
   }
   if (Stage < D3D9_MAX_SAMPLERS) {
      dev->tex[Stage] = (D3D9Resource *)hTexture;
      dev->tex_dirty = true;
   } else if (Stage >= 257u && Stage < 257u + D3D9_MAX_VS_SAMPLERS) {
      dev->vs_tex[Stage - 257u] = (D3D9Resource *)hTexture;
      dev->vs_tex_dirty = true;
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetRenderTarget(HANDLE hDevice, const D3DDDIARG_SETRENDERTARGET *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (pData->RenderTargetIndex < D3D9_MAX_RTS) {
      dev->rt[pData->RenderTargetIndex] = (D3D9Resource *)pData->hRenderTarget;
      dev->rt_subres[pData->RenderTargetIndex] = pData->SubResourceIndex;
      dev->fb_dirty = true;
      /* D3D9 resets viewport to RT0 size when RT0 changes; only initialize
       * scissor rect if it has never been set yet (do not clobber app scissor). */
      if (pData->RenderTargetIndex == 0 && dev->rt[0]) {
         UINT lvl = pData->SubResourceIndex % (dev->rt[0]->mip_levels ? dev->rt[0]->mip_levels : 1u);
         UINT w0 = dev->rt[0]->resource ? dev->rt[0]->resource->width0 : dev->rt[0]->width;
         UINT h0 = dev->rt[0]->resource ? dev->rt[0]->resource->height0 : dev->rt[0]->height;
         UINT vpW = u_minify(w0, lvl);
         UINT vpH = u_minify(h0, lvl);
         dev->vp.X = 0;
         dev->vp.Y = 0;
         dev->vp.Width = vpW;
         dev->vp.Height = vpH;
         dev->vp_dirty = true;
         if (dev->scissor.right == 0 && dev->scissor.bottom == 0) {
            dev->scissor.left = 0;
            dev->scissor.top = 0;
            dev->scissor.right = (LONG)vpW;
            dev->scissor.bottom = (LONG)vpH;
            dev->scissor_dirty = true;
         }
      }
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetDepthStencil(HANDLE hDevice, const D3DDDIARG_SETDEPTHSTENCIL *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   dev->ds = (D3D9Resource *)pData->hZBuffer;
   dev->fb_dirty = true;
   dev->dsa_dirty = true;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetViewport(HANDLE hDevice, const D3DDDIARG_VIEWPORTINFO *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      dev->recording_sb->has_vp = true;
      dev->recording_sb->vp = *pData;
      return S_OK;
   }
   dev->vp = *pData;
   dev->vp_dirty = true;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetZRange(HANDLE hDevice, const D3DDDIARG_ZRANGE *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      dev->recording_sb->has_zrange = true;
      dev->recording_sb->zrange = *pData;
      return S_OK;
   }
   dev->zrange = *pData;
   dev->vp_dirty = true;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetScissorRect(HANDLE hDevice, const RECT *pRect)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pRect) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      dev->recording_sb->has_scissor = true;
      dev->recording_sb->scissor = *pRect;
      return S_OK;
   }
   dev->scissor = *pRect;
   dev->scissor_dirty = true;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetTransform(HANDLE hDevice, const D3DDDIARG_SETTRANSFORM *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      if (!dev->recording_sb->has_mat) {
         memcpy(dev->recording_sb->mat_world, dev->mat_world, 64);
         memcpy(dev->recording_sb->mat_view, dev->mat_view, 64);
         memcpy(dev->recording_sb->mat_proj, dev->mat_proj, 64);
         dev->recording_sb->has_mat = true;
      }
      if (pData->TransformType == D3DTS_VIEW)
         memcpy(dev->recording_sb->mat_view, &pData->Matrix, 64);
      else if (pData->TransformType == D3DTS_PROJECTION)
         memcpy(dev->recording_sb->mat_proj, &pData->Matrix, 64);
      else if (pData->TransformType == D3DTS_WORLD)
         memcpy(dev->recording_sb->mat_world, &pData->Matrix, 64);
      return S_OK;
   }
   if (pData->TransformType == D3DTS_VIEW) {
      memcpy(dev->mat_view, &pData->Matrix, 64);
      dev->mat_dirty = true;
   } else if (pData->TransformType == D3DTS_PROJECTION) {
      memcpy(dev->mat_proj, &pData->Matrix, 64);
      dev->mat_dirty = true;
   } else if (pData->TransformType == D3DTS_WORLD) {
      memcpy(dev->mat_world, &pData->Matrix, 64);
      dev->mat_dirty = true;
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9MultiplyTransform(HANDLE hDevice, const D3DDDIARG_MULTIPLYTRANSFORM *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   float m[16];
   memcpy(m, &pData->Matrix, 64);
   if (pData->TransformType == D3DTS_VIEW) {
      Mat4Mul(dev->mat_view, m, dev->mat_view);
      dev->mat_dirty = true;
   } else if (pData->TransformType == D3DTS_PROJECTION) {
      Mat4Mul(dev->mat_proj, m, dev->mat_proj);
      dev->mat_dirty = true;
   } else if (pData->TransformType == D3DTS_WORLD) {
      Mat4Mul(dev->mat_world, m, dev->mat_world);
      dev->mat_dirty = true;
   }
   return S_OK;
}

/* ---- Resources ---- */

static HRESULT
D3D9CreateResourceCommon(D3D9Device *dev,
                         D3DDDIFORMAT Format,
                         D3DDDI_POOL Pool,
                         const D3DDDI_SURFACEINFO *pSurfList,
                         UINT SurfCount,
                         UINT MipLevels,
                         D3DDDI_RESOURCEFLAGS Flags,
                         bool isDisplayable,
                         HANDLE *pInOutResource)
{
   if (!dev || !pSurfList || SurfCount == 0 || !pInOutResource)
      return E_INVALIDARG;

   D3D9DevLock guard(&dev->dev_lock);

   HANDLE rtRes = *pInOutResource;
   D3D9Resource *res = (D3D9Resource *)calloc(1, sizeof(*res));
   if (!res)
      return E_OUTOFMEMORY;

   res->hRTResource = rtRes;
   res->format = Format;
   res->pool = Pool;
   res->flags = Flags;
   res->width = pSurfList[0].Width ? pSurfList[0].Width : 1u;
   res->height = pSurfList[0].Height ? pSurfList[0].Height : 1u;
   res->depth = pSurfList[0].Depth ? pSurfList[0].Depth : 1u;
   res->surf_count = SurfCount;
   res->is_cube = Flags.CubeMap != 0;
   res->is_volume = Flags.Volume != 0;
   res->is_buffer = (Flags.VertexBuffer || Flags.IndexBuffer ||
                     Format == D3DDDIFMT_VERTEXDATA ||
                     Format == D3DDDIFMT_INDEX16 ||
                     Format == D3DDDIFMT_INDEX32);

   if (res->is_buffer) {
      res->mip_levels = 1;
   } else if (MipLevels > 0) {
      res->mip_levels = MipLevels;
   } else if (res->is_cube && SurfCount >= 6) {
      res->mip_levels = SurfCount / 6u;
   } else {
      res->mip_levels = SurfCount;
   }
   if (res->mip_levels == 0)
      res->mip_levels = 1;

   res->transfers = (struct pipe_transfer **)calloc(SurfCount, sizeof(struct pipe_transfer *));
   res->async_transfers = (struct pipe_transfer **)calloc(SurfCount, sizeof(struct pipe_transfer *));
   res->staging = (struct pipe_resource **)calloc(SurfCount, sizeof(struct pipe_resource *));
   res->staging_box = (struct pipe_box *)calloc(SurfCount, sizeof(struct pipe_box));
   res->staging_dirty = (bool *)calloc(SurfCount, sizeof(bool));
   if (!res->transfers || !res->async_transfers || !res->staging || !res->staging_box || !res->staging_dirty) {
      free(res->transfers);
      free(res->async_transfers);
      free(res->staging);
      free(res->staging_box);
      free(res->staging_dirty);
      free(res);
      return E_OUTOFMEMORY;
   }

   /* Handle runtime-owned D3DPOOL_SYSTEMMEM resources (pSurfList[i].pSysMem != NULL) */
   if (pSurfList[0].pSysMem != NULL) {
      res->has_sysmem = true;
      res->pipe_fmt = D3D9FormatToPipe(Format, false, NULL, NULL, NULL);
      res->sys_mem = (void **)calloc(SurfCount, sizeof(void *));
      res->sys_pitch = (UINT *)calloc(SurfCount, sizeof(UINT));
      res->sys_slice_pitch = (UINT *)calloc(SurfCount, sizeof(UINT));
      if (!res->sys_mem || !res->sys_pitch || !res->sys_slice_pitch) {
         free(res->sys_mem); free(res->sys_pitch); free(res->sys_slice_pitch);
         free(res->transfers); free(res->async_transfers); free(res->staging); free(res->staging_box); free(res->staging_dirty); free(res);
         return E_OUTOFMEMORY;
      }
      for (UINT i = 0; i < SurfCount; ++i) {
         res->sys_mem[i] = (void *)pSurfList[i].pSysMem;
         res->sys_pitch[i] = pSurfList[i].SysMemPitch;
         res->sys_slice_pitch[i] = pSurfList[i].SysMemSlicePitch;
      }
      D3D9LinkResource(dev, res);
      *pInOutResource = (HANDLE)res;
      D3D9_LOG("CreateSysMem %ux%u fmt=%u surfs=%u p0=%p pitch=%u\n",
               res->width, res->height, (UINT)Format, SurfCount, res->sys_mem[0], res->sys_pitch[0]);
      return S_OK;
   }

   /* Handle FOURCC 'NULL' dummy render target (depth-only shadow map passes) */
   if (Format == kFmtNULL) {
      res->is_null_rt = true;
      res->pipe_fmt = PIPE_FORMAT_B8G8R8A8_UNORM;
      D3D9LinkResource(dev, res);
      *pInOutResource = (HANDLE)res;
      return S_OK;
   }

   /* Handle YUV offscreenplain surfaces (NV12 / YUY2 / UYVY) via CPU memory */
   if (Format == kFmtNV12 || Format == D3DDDIFMT_YUY2 || Format == D3DDDIFMT_UYVY) {
      res->is_yuv_sysmem = true;
      res->yuv_pitch = (Format == kFmtNV12) ? ((res->width + 15u) & ~15u) : (res->width * 2u);
      res->yuv_size = (Format == kFmtNV12) ? (res->yuv_pitch * res->height * 3u / 2u) : (res->yuv_pitch * res->height);
      res->yuv_mem = (uint8_t *)calloc(1, res->yuv_size ? res->yuv_size : 64u);
      if (!res->yuv_mem) {
         free(res->transfers); free(res->async_transfers); free(res->staging); free(res->staging_box); free(res->staging_dirty); free(res);
         return E_OUTOFMEMORY;
      }
      D3D9LinkResource(dev, res);
      *pInOutResource = (HANDLE)res;
      return S_OK;
   }

   enum pipe_format pf = D3D9FormatToPipe(Format, false, NULL, NULL, NULL);
   if (pf == PIPE_FORMAT_NONE) {
      D3D9_LOG("Unsupported CreateResource format=%u flags=0x%x\n", (UINT)Format, Flags.Value);
      free(res->transfers); free(res->async_transfers); free(res->staging); free(res->staging_box); free(res->staging_dirty); free(res);
      return E_INVALIDARG;
   }
   res->pipe_fmt = pf;

   struct pipe_resource tmpl = {};
   tmpl.format = pf;
   tmpl.nr_samples = 1;
   tmpl.nr_storage_samples = 1;

   if (res->is_buffer) {
      tmpl.target = PIPE_BUFFER;
      tmpl.width0 = res->width;
      tmpl.height0 = 1;
      tmpl.depth0 = 1;
      tmpl.array_size = 1;
      tmpl.last_level = 0;
      tmpl.usage = Flags.Dynamic ? PIPE_USAGE_DYNAMIC : PIPE_USAGE_DEFAULT;
      tmpl.bind = Flags.IndexBuffer ? PIPE_BIND_INDEX_BUFFER : PIPE_BIND_VERTEX_BUFFER;
      res->resource = dev->pipe->screen->resource_create(dev->pipe->screen, &tmpl);
   } else {
      tmpl.target = res->is_cube ? PIPE_TEXTURE_CUBE :
                    (res->is_volume ? PIPE_TEXTURE_3D : PIPE_TEXTURE_2D);
      tmpl.width0 = res->width;
      tmpl.height0 = res->height;
      tmpl.depth0 = res->is_volume ? res->depth : 1u;
      tmpl.array_size = res->is_cube ? 6u : 1u;
      tmpl.last_level = res->mip_levels - 1u;
      tmpl.usage = (Pool == D3DDDIPOOL_SYSTEMMEM || Pool == D3DDDIPOOL_STAGINGMEM) ? PIPE_USAGE_STAGING :
                   (Flags.Dynamic ? PIPE_USAGE_STREAM : PIPE_USAGE_DEFAULT);
      if (Flags.ZBuffer || util_format_is_depth_or_stencil(pf)) {
         tmpl.bind |= PIPE_BIND_DEPTH_STENCIL;
         if (Flags.Texture)
            tmpl.bind |= PIPE_BIND_SAMPLER_VIEW;
      } else {
         if (Flags.RenderTarget || Flags.Primary || Flags.SharedResource)
            tmpl.bind |= PIPE_BIND_RENDER_TARGET;
         if (Flags.Texture || !Flags.ZBuffer)
            tmpl.bind |= PIPE_BIND_SAMPLER_VIEW;
         if (Flags.Dynamic)
            tmpl.bind |= PIPE_BIND_LINEAR;
      }

      uint32_t bgra_resv = 0;
      bool want_runtime = rtRes && dev->cb.pfnAllocateCb && dev->cb.pfnDeallocateCb &&
                          tmpl.target == PIPE_TEXTURE_2D && res->mip_levels == 1 &&
                          IsBgraRuntimeCompatible(Format, &bgra_resv) &&
                          (Flags.Primary || Flags.SharedResource || Flags.MatchGdiPrimary ||
                           isDisplayable || (Flags.RenderTarget && !Flags.Texture && !Flags.ZBuffer));

      if (want_runtime) {
         MALI_WDDM_BGRA_ALLOCATION bgra = {};
         if (MaliWddmDescribeBgra(res->width, res->height, &bgra)) {
            bgra.Reserved = bgra_resv;
            D3DDDI_ALLOCATIONINFO2 info = {};
            MALI_WDDM_PRIMARY_ALLOCATION prim = {};
            MALI_WDDM_BGRA_ALLOCATION layout = bgra;

            if (Flags.Primary &&
                dev->adapter->scanout.ScanoutMagic == MALI_WDDM_SCANOUT_INFO_MAGIC &&
                res->width == dev->adapter->scanout.Width &&
                res->height == dev->adapter->scanout.Height) {
               UINT pitch = dev->adapter->scanout.Pitch;
               UINT64 sz = ((UINT64)pitch * res->height + 4095u) & ~4095ull;
               prim = {
                  { sizeof(prim), MALI_WDDM_SCANOUT_SEGMENT, MTK_ALLOC_FLAG_CPU_VISIBLE, 4096u, sz },
                  res->width, res->height, pitch, (uint32_t)Format,
                  dev->adapter->scanout.RefreshNumerator, dev->adapter->scanout.RefreshDenominator
               };
               info.Flags.Primary = 1;
               info.pPrivateDriverData = &prim;
               info.PrivateDriverDataSize = sizeof(prim);
               layout = { prim.Base, prim.Width, prim.Height, prim.Pitch, 0 };
            } else {
               info.pPrivateDriverData = &bgra;
               info.PrivateDriverDataSize = sizeof(bgra);
            }

            D3D9SharedRelease *rel = (D3D9SharedRelease *)malloc(sizeof(*rel));
            if (rel) {
               D3DDDICB_ALLOCATE alloc = {};
               alloc.hResource = rtRes;
               alloc.NumAllocations = 1;
               alloc.pAllocationInfo2 = &info;
               HRESULT hr = dev->cb.pfnAllocateCb(dev->hRTDevice, &alloc);
               if (SUCCEEDED(hr) && info.hAllocation) {
                  tmpl.bind |= PIPE_BIND_SHARED;
                  res->resource = D3D9ImportRuntimeBgra(dev, info.hAllocation, &tmpl, layout);
                  if (res->resource) {
                     res->is_runtime_bgra = true;
                     res->is_primary = info.Flags.Primary != 0;
                     res->runtime_allocation = info.hAllocation;
                     res->shared_release = rel;
                     D3D9_LOG("CreateRuntimeBGRA %ux%u fmt=%u primary=%u alloc=0x%x\n",
                              res->width, res->height, (UINT)Format, res->is_primary, info.hAllocation);
                  } else {
                     D3DDDICB_DEALLOCATE dealloc = {};
                     dealloc.hResource = rtRes;
                     dev->cb.pfnDeallocateCb(dev->hRTDevice, &dealloc);
                     free(rel);
                  }
               } else {
                  free(rel);
               }
            }
         }
      }

      if (!res->resource) {
         tmpl.bind &= ~PIPE_BIND_SHARED;
         res->resource = dev->pipe->screen->resource_create(dev->pipe->screen, &tmpl);
      }
   }

   if (!res->resource) {
      free(res->transfers); free(res->async_transfers); free(res->staging); free(res->staging_box); free(res->staging_dirty); free(res);
      return E_OUTOFMEMORY;
   }

   /* Upload any initial pSysMem provided in pSurfList */
   for (UINT i = 0; i < SurfCount; ++i) {
      if (!pSurfList[i].pSysMem)
         continue;
      if (res->is_buffer) {
         dev->pipe->buffer_subdata(dev->pipe, res->resource, PIPE_MAP_WRITE, 0,
                                   res->width, pSurfList[i].pSysMem);
      } else {
         UINT level = i % res->mip_levels;
         UINT layer = i / res->mip_levels;
         struct pipe_box box;
         u_box_3d(0, 0, (int)layer,
                  (int)u_minify(res->width, level),
                  (int)u_minify(res->height, level),
                  res->is_volume ? (int)u_minify(res->depth, level) : 1,
                  &box);
         UINT pitch = pSurfList[i].SysMemPitch ? pSurfList[i].SysMemPitch
                                               : util_format_get_stride(pf, box.width);
         UINT spitch = pSurfList[i].SysMemSlicePitch ? pSurfList[i].SysMemSlicePitch
                                                     : util_format_get_2d_size(pf, pitch, box.height);
         dev->pipe->texture_subdata(dev->pipe, res->resource, level, PIPE_MAP_WRITE,
                                    &box, pSurfList[i].pSysMem, pitch, spitch);
      }
   }

   D3D9LinkResource(dev, res);
   *pInOutResource = (HANDLE)res;
   return S_OK;
}

static HRESULT APIENTRY
D3D9CreateResource(HANDLE hDevice, D3DDDIARG_CREATERESOURCE *pRes)
{
   if (!pRes) return E_INVALIDARG;
   return D3D9CreateResourceCommon((D3D9Device *)hDevice, pRes->Format, pRes->Pool,
                                   pRes->pSurfList, pRes->SurfCount, pRes->MipLevels,
                                   pRes->Flags, false, &pRes->hResource);
}

static HRESULT APIENTRY
D3D9CreateResource2(HANDLE hDevice, D3DDDIARG_CREATERESOURCE2 *pRes)
{
   if (!pRes) return E_INVALIDARG;
   bool disp = false;
#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0)
   disp = pRes->Flags2.IsDisplayable != 0;
#endif
   return D3D9CreateResourceCommon((D3D9Device *)hDevice, pRes->Format, pRes->Pool,
                                   pRes->pSurfList, pRes->SurfCount, pRes->MipLevels,
                                   pRes->Flags, disp, &pRes->hResource);
}

static HRESULT APIENTRY
D3D9OpenResource(HANDLE hDevice, D3DDDIARG_OPENRESOURCE *pOpen)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pOpen || pOpen->NumAllocations != 1 || !pOpen->pOpenAllocationInfo2)
      return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);

   const D3DDDI_OPENALLOCATIONINFO2 *a = pOpen->pOpenAllocationInfo2;
   if (!a->hAllocation || !a->pPrivateDriverData)
      return E_INVALIDARG;

   MALI_WDDM_BGRA_ALLOCATION desc = {};
   D3DDDIFORMAT d3dfmt = D3DDDIFMT_A8R8G8B8;
   bool is_primary = false;

   if (a->PrivateDriverDataSize == sizeof(MALI_WDDM_PRIMARY_ALLOCATION)) {
      MALI_WDDM_PRIMARY_ALLOCATION prim = {};
      memcpy(&prim, a->pPrivateDriverData, sizeof(prim));
      desc = { prim.Base, prim.Width, prim.Height, prim.Pitch, 0 };
      d3dfmt = (prim.Format == D3DDDIFMT_X8R8G8B8) ? D3DDDIFMT_X8R8G8B8 : D3DDDIFMT_A8R8G8B8;
      is_primary = true;
   } else if (a->PrivateDriverDataSize == sizeof(MALI_WDDM_BGRA_ALLOCATION)) {
      memcpy(&desc, a->pPrivateDriverData, sizeof(desc));
      if (desc.Reserved == (uint32_t)DXGI_FORMAT_B8G8R8X8_UNORM) d3dfmt = D3DDDIFMT_X8R8G8B8;
      else if (desc.Reserved == (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM) d3dfmt = D3DDDIFMT_A8B8G8R8;
   } else {
      return E_INVALIDARG;
   }

   D3D9Resource *res = (D3D9Resource *)calloc(1, sizeof(*res));
   if (!res) return E_OUTOFMEMORY;
   res->transfers = (struct pipe_transfer **)calloc(1, sizeof(struct pipe_transfer *));
   res->async_transfers = (struct pipe_transfer **)calloc(1, sizeof(struct pipe_transfer *));
   res->staging = (struct pipe_resource **)calloc(1, sizeof(struct pipe_resource *));
   res->staging_box = (struct pipe_box *)calloc(1, sizeof(struct pipe_box));
   res->staging_dirty = (bool *)calloc(1, sizeof(bool));
   res->shared_release = (D3D9SharedRelease *)malloc(sizeof(D3D9SharedRelease));
   if (!res->transfers || !res->async_transfers || !res->staging || !res->staging_box || !res->staging_dirty || !res->shared_release) {
      free(res->transfers); free(res->async_transfers); free(res->staging); free(res->staging_box); free(res->staging_dirty);
      free(res->shared_release); free(res);
      return E_OUTOFMEMORY;
   }

   struct pipe_resource tmpl = {};
   tmpl.target = PIPE_TEXTURE_2D;
   tmpl.format = D3D9FormatToPipe(d3dfmt, false, NULL, NULL, NULL);
   tmpl.width0 = desc.Width;
   tmpl.height0 = desc.Height;
   tmpl.depth0 = 1;
   tmpl.array_size = 1;
   tmpl.nr_samples = 1;
   tmpl.nr_storage_samples = 1;
   tmpl.usage = PIPE_USAGE_DEFAULT;
   tmpl.bind = PIPE_BIND_SHARED | PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;

   res->resource = D3D9ImportRuntimeBgra(dev, a->hAllocation, &tmpl, desc);
   if (!res->resource) {
      free(res->transfers); free(res->async_transfers); free(res->staging); free(res->staging_box); free(res->staging_dirty);
      free(res->shared_release); free(res);
      return E_OUTOFMEMORY;
   }

   res->hRTResource = pOpen->hResource;
   res->format = d3dfmt;
   res->pipe_fmt = tmpl.format;
   res->width = desc.Width;
   res->height = desc.Height;
   res->depth = 1;
   res->mip_levels = 1;
   res->surf_count = 1;
   res->is_runtime_bgra = true;
   res->is_primary = is_primary;
   res->runtime_allocation = a->hAllocation;

   D3D9LinkResource(dev, res);
   pOpen->hResource = (HANDLE)res;
   return S_OK;
}

static HRESULT APIENTRY
D3D9DestroyResource(HANDLE hDevice, HANDLE hResource)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   D3D9Resource *res = (D3D9Resource *)hResource;
   if (!dev || !res) return S_OK;
   D3D9DevLock guard(&dev->dev_lock);

   /* Unbind if currently bound */
   for (UINT i = 0; i < D3D9_MAX_RTS; ++i) {
      if (dev->rt[i] == res) { dev->rt[i] = NULL; dev->fb_dirty = true; }
   }
   if (dev->ds == res) { dev->ds = NULL; dev->fb_dirty = true; }
   for (UINT i = 0; i < D3D9_MAX_SAMPLERS; ++i) {
      if (dev->tex[i] == res) { dev->tex[i] = NULL; dev->tex_dirty = true; }
   }
   for (UINT i = 0; i < D3D9_MAX_VS_SAMPLERS; ++i) {
      if (dev->vs_tex[i] == res) { dev->vs_tex[i] = NULL; dev->vs_tex_dirty = true; }
   }
   for (UINT i = 0; i < D3D9_MAX_STREAMS; ++i) {
      if (dev->streams[i].vb == res) dev->streams[i].vb = NULL;
   }
   if (dev->ib == res) dev->ib = NULL;

   /* Scrub references inside recorded stateblocks to prevent dangling pointers */
   for (D3D9StateBlock *sb = dev->sb_list; sb; sb = sb->next) {
      for (UINT i = 0; i < D3D9_MAX_SAMPLERS; ++i)
         if (sb->tex[i] == res) sb->tex[i] = NULL;
      for (UINT i = 0; i < D3D9_MAX_VS_SAMPLERS; ++i)
         if (sb->vs_tex[i] == res) sb->vs_tex[i] = NULL;
      for (UINT i = 0; i < D3D9_MAX_STREAMS; ++i)
         if (sb->streams[i].vb == res) sb->streams[i].vb = NULL;
      if (sb->ib == res) sb->ib = NULL;
   }

   /* If sampler view was bound in Gallium, unbind before releasing sv */
   if (res->owner_dev == dev && dev->pipe) {
      if (res->sv) {
         if (dev->bound_fs_views > 0) {
            dev->pipe->set_sampler_views(dev->pipe, MESA_SHADER_FRAGMENT, 0, 0, dev->bound_fs_views, NULL);
            dev->bound_fs_views = 0;
            dev->tex_dirty = true;
         }
         if (dev->bound_vs_views > 0) {
            dev->pipe->set_sampler_views(dev->pipe, MESA_SHADER_VERTEX, 0, 0, dev->bound_vs_views, NULL);
            dev->bound_vs_views = 0;
            dev->vs_tex_dirty = true;
         }
         pipe_sampler_view_reference(&res->sv, NULL);
      }

      for (UINT i = 0; i < res->surf_count; ++i) {
         if (res->transfers && res->transfers[i]) {
            if (res->is_buffer) pipe_buffer_unmap(dev->pipe, res->transfers[i]);
            else pipe_texture_unmap(dev->pipe, res->transfers[i]);
            res->transfers[i] = NULL;
         }
         if (res->async_transfers && res->async_transfers[i]) {
            if (res->is_buffer) pipe_buffer_unmap(dev->pipe, res->async_transfers[i]);
            else pipe_texture_unmap(dev->pipe, res->async_transfers[i]);
            res->async_transfers[i] = NULL;
         }
         if (res->staging && res->staging[i])
            pipe_resource_reference(&res->staging[i], NULL);
      }
      D3D9UnlinkResource(dev, res);
   }

   while (res->rename_cookies) {
      D3D9RenameCookie *ck = res->rename_cookies;
      res->rename_cookies = ck->next;
      pipe_resource_reference(&ck->new_resource, NULL);
      free(ck);
   }
   res->latest_async_res = NULL;

   if (res->is_runtime_bgra && res->shared_release) {
      D3D9SharedRelease *entry = res->shared_release;
      entry->rtResource = res->hRTResource;
      entry->resource = res->resource;
      res->resource = NULL;
      res->shared_release = NULL;
      AcquireSRWLockExclusive(&dev->paging_lock);
      entry->next = dev->pending_releases;
      dev->pending_releases = entry;
      ReleaseSRWLockExclusive(&dev->paging_lock);
   } else {
      pipe_resource_reference(&res->resource, NULL);
      free(res->shared_release);
   }

   free(res->yuv_mem);
   free(res->sys_mem);
   free(res->sys_pitch);
   free(res->sys_slice_pitch);
   free(res->transfers);
   free(res->async_transfers);
   free(res->staging);
   free(res->staging_box);
   free(res->staging_dirty);
   free(res);
   return S_OK;
}

/* ---- Lock / Unlock (with seamless staging fallback & WDDM LockAsync/Rename) ---- */

static struct pipe_resource *
D3D9CreateMatchingPipeResource(D3D9Device *dev, const struct pipe_resource *src)
{
   if (!dev || !dev->pipe || !src)
      return NULL;
   struct pipe_resource tmpl = {};
   tmpl.target = src->target;
   tmpl.format = src->format;
   tmpl.width0 = src->width0;
   tmpl.height0 = src->height0;
   tmpl.depth0 = src->depth0;
   tmpl.array_size = src->array_size;
   tmpl.last_level = src->last_level;
   tmpl.nr_samples = src->nr_samples;
   tmpl.nr_storage_samples = src->nr_storage_samples;
   tmpl.usage = src->usage;
   tmpl.bind = src->bind & ~PIPE_BIND_SHARED;
   tmpl.flags = src->flags;
   return dev->pipe->screen->resource_create(dev->pipe->screen, &tmpl);
}

static HRESULT
D3D9LockSysMem(D3D9Resource *res, UINT sub,
               bool range_valid, D3DDDIRANGE range,
               bool area_valid, RECT area,
               bool box_valid, D3DDDIBOX dbox,
               bool notify_only,
               VOID **out_ptr, UINT *out_pitch, UINT *out_slice)
{
   if (notify_only)
      return S_OK;
   uint8_t *base = (uint8_t *)res->sys_mem[sub];
   UINT pitch = res->sys_pitch[sub];
   UINT slice = res->sys_slice_pitch[sub];
   if (res->is_buffer) {
      if (range_valid && range.Offset < res->width)
         base += range.Offset;
   } else {
      enum pipe_format pf = res->pipe_fmt;
      UINT bw = (pf != PIPE_FORMAT_NONE) ? util_format_get_blockwidth(pf) : 1u;
      UINT bh = (pf != PIPE_FORMAT_NONE) ? util_format_get_blockheight(pf) : 1u;
      UINT bs = (pf != PIPE_FORMAT_NONE) ? util_format_get_blocksize(pf) : 4u;
      UINT lvl = sub % (res->mip_levels ? res->mip_levels : 1u);
      if (!pitch && pf != PIPE_FORMAT_NONE)
         pitch = util_format_get_stride(pf, u_minify(res->width, lvl));
      if (!slice && pf != PIPE_FORMAT_NONE)
         slice = util_format_get_2d_size(pf, pitch, u_minify(res->height, lvl));
      if (area_valid && area.right > area.left && area.bottom > area.top) {
         base += ((size_t)(UINT)area.top / bh) * pitch + ((size_t)(UINT)area.left / bw) * bs;
      } else if (box_valid && dbox.Right > dbox.Left && dbox.Bottom > dbox.Top && dbox.Back > dbox.Front) {
         base += (size_t)dbox.Front * slice +
                 ((size_t)dbox.Top / bh) * pitch + ((size_t)dbox.Left / bw) * bs;
      }
   }
   *out_ptr = base;
   if (out_pitch) *out_pitch = pitch;
   if (out_slice) *out_slice = slice;
   return S_OK;
}

static HRESULT
D3D9LockCommon(D3D9Device *dev, HANDLE hResource, UINT sub,
               bool range_valid, D3DDDIRANGE range,
               bool area_valid, RECT area,
               bool box_valid, D3DDDIBOX dbox,
               bool read_only, bool discard, bool no_overwrite, bool notify_only,
               VOID **out_ptr, UINT *out_pitch, UINT *out_slice)
{
   D3D9Resource *res = (D3D9Resource *)hResource;
   if (!dev || !res || sub >= res->surf_count || !out_ptr)
      return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);

   if (res->is_yuv_sysmem) {
      if (!notify_only) {
         *out_ptr = res->yuv_mem;
         if (out_pitch) *out_pitch = res->yuv_pitch;
         if (out_slice) *out_slice = res->yuv_size;
      }
      return S_OK;
   }

   if (res->has_sysmem && res->sys_mem && res->sys_mem[sub]) {
      return D3D9LockSysMem(res, sub, range_valid, range, area_valid, area,
                            box_valid, dbox, notify_only, out_ptr, out_pitch, out_slice);
   }

   if (notify_only)
      return S_OK;

   if (!res->resource)
      return E_INVALIDARG;

   /* Clean up any leaked prior transfer on this subresource before re-mapping */
   if (res->transfers[sub]) {
      if (res->is_buffer) pipe_buffer_unmap(dev->pipe, res->transfers[sub]);
      else pipe_texture_unmap(dev->pipe, res->transfers[sub]);
      res->transfers[sub] = NULL;
   }
   if (res->staging[sub]) {
      pipe_resource_reference(&res->staging[sub], NULL);
      res->staging_dirty[sub] = false;
   }

   unsigned usage = read_only ? PIPE_MAP_READ : (PIPE_MAP_READ | PIPE_MAP_WRITE);
   if (discard && !read_only)
      usage = PIPE_MAP_WRITE | ((res->is_buffer || res->surf_count == 1u) ? PIPE_MAP_DISCARD_WHOLE_RESOURCE : PIPE_MAP_DISCARD_RANGE);
   else if (no_overwrite && !read_only)
      usage = PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED;

   if (res->is_buffer) {
      struct pipe_box box = { 0, 0, 0, (int)res->resource->width0, 1, 1 };
      if (range_valid && range.Size > 0) {
         box.x = (int)range.Offset;
         box.width = (int)range.Size;
      }
      void *p = dev->pipe->buffer_map(dev->pipe, res->resource, 0, usage, &box, &res->transfers[sub]);
      if (!p) return E_FAIL;
      *out_ptr = p;
      if (out_pitch) *out_pitch = (UINT)box.width;
      if (out_slice) *out_slice = (UINT)box.width;
      return S_OK;
   }

   UINT level = sub % res->mip_levels;
   UINT layer = sub / res->mip_levels;
   UINT mw = u_minify(res->width, level);
   UINT mh = u_minify(res->height, level);
   UINT md = res->is_volume ? u_minify(res->depth, level) : 1u;

   struct pipe_box box;
   u_box_3d(0, 0, (int)layer, (int)mw, (int)mh, (int)md, &box);
   if (area_valid && area.right > area.left && area.bottom > area.top) {
      box.x = area.left;
      box.y = area.top;
      box.width = area.right - area.left;
      box.height = area.bottom - area.top;
   } else if (box_valid && dbox.Right > dbox.Left && dbox.Bottom > dbox.Top && dbox.Back > dbox.Front) {
      box.x = (int)dbox.Left;
      box.y = (int)dbox.Top;
      box.z = (int)dbox.Front;
      box.width = (int)(dbox.Right - dbox.Left);
      box.height = (int)(dbox.Bottom - dbox.Top);
      box.depth = (int)(dbox.Back - dbox.Front);
   }

   void *p = NULL;
   if (!res->is_runtime_bgra) {
      p = dev->pipe->texture_map(dev->pipe, res->resource, level, usage, &box, &res->transfers[sub]);
   }
   if (p) {
      *out_ptr = p;
      if (out_pitch) *out_pitch = res->transfers[sub]->stride;
      if (out_slice) *out_slice = res->transfers[sub]->layer_stride;
      return S_OK;
   }

   /* Staging texture fallback (e.g. runtime-adopted BGRA surface) */
   struct pipe_resource stmpl = {};
   stmpl.target = PIPE_TEXTURE_2D;
   stmpl.format = res->resource->format;
   stmpl.width0 = (unsigned)box.width;
   stmpl.height0 = (unsigned)box.height;
   stmpl.depth0 = 1;
   stmpl.array_size = 1;
   stmpl.usage = PIPE_USAGE_STAGING;
   stmpl.bind = PIPE_BIND_LINEAR | PIPE_BIND_SAMPLER_VIEW;

   struct pipe_resource *stg = dev->pipe->screen->resource_create(dev->pipe->screen, &stmpl);
   if (!stg) return E_OUTOFMEMORY;

   if (!discard) {
      dev->pipe->resource_copy_region(dev->pipe, stg, 0, 0, 0, 0, res->resource, level, &box);
      struct pipe_fence_handle *f = NULL;
      dev->pipe->flush(dev->pipe, &f, 0);
      if (f) {
         dev->pipe->screen->fence_finish(dev->pipe->screen, dev->pipe, f, 3000000000ull);
         dev->pipe->screen->fence_reference(dev->pipe->screen, &f, NULL);
      }
   }

   struct pipe_box sbox;
   u_box_3d(0, 0, 0, box.width, box.height, 1, &sbox);
   p = dev->pipe->texture_map(dev->pipe, stg, 0, usage, &sbox, &res->transfers[sub]);
   if (!p) {
      pipe_resource_reference(&stg, NULL);
      return E_FAIL;
   }
   res->staging[sub] = stg;
   res->staging_box[sub] = box;
   res->staging_dirty[sub] = !read_only;
   *out_ptr = p;
   if (out_pitch) *out_pitch = res->transfers[sub]->stride;
   if (out_slice) *out_slice = res->transfers[sub]->layer_stride;
   return S_OK;
}

static HRESULT
D3D9UnlockCommon(D3D9Device *dev, HANDLE hResource, UINT sub)
{
   D3D9Resource *res = (D3D9Resource *)hResource;
   if (!dev || !res || sub >= res->surf_count)
      return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (res->is_yuv_sysmem || res->has_sysmem)
      return S_OK;

   if (res->transfers[sub]) {
      if (res->is_buffer)
         pipe_buffer_unmap(dev->pipe, res->transfers[sub]);
      else
         pipe_texture_unmap(dev->pipe, res->transfers[sub]);
      res->transfers[sub] = NULL;
   }
   if (res->staging[sub]) {
      if (res->staging_dirty[sub] && res->resource) {
         UINT level = sub % res->mip_levels;
         const struct pipe_box &db = res->staging_box[sub];
         struct pipe_box sb;
         u_box_3d(0, 0, 0, db.width, db.height, 1, &sb);
         dev->pipe->resource_copy_region(dev->pipe, res->resource, level,
                                         (unsigned)db.x, (unsigned)db.y, (unsigned)db.z,
                                         res->staging[sub], 0, &sb);
      }
      pipe_resource_reference(&res->staging[sub], NULL);
      res->staging_dirty[sub] = false;
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9Lock(HANDLE hDevice, D3DDDIARG_LOCK *pData)
{
   if (!pData) return E_INVALIDARG;
   return D3D9LockCommon((D3D9Device *)hDevice, pData->hResource, pData->SubResourceIndex,
                         pData->Flags.RangeValid != 0, pData->Range,
                         pData->Flags.AreaValid != 0, pData->Area,
                         pData->Flags.BoxValid != 0, pData->Box,
                         pData->Flags.ReadOnly != 0, pData->Flags.Discard != 0,
                         pData->Flags.NoOverwrite != 0, pData->Flags.NotifyOnly != 0,
                         &pData->pSurfData, &pData->Pitch, &pData->SlicePitch);
}

static HRESULT APIENTRY
D3D9Unlock(HANDLE hDevice, const D3DDDIARG_UNLOCK *pData)
{
   if (!pData) return E_INVALIDARG;
   if (pData->Flags.NotifyOnly) return S_OK;
   return D3D9UnlockCommon((D3D9Device *)hDevice, pData->hResource, pData->SubResourceIndex);
}

static HRESULT APIENTRY
D3D9LockAsync(HANDLE hDevice, D3DDDIARG_LOCKASYNC *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9Resource *res = (D3D9Resource *)pData->hResource;
   UINT sub = pData->SubResourceIndex;
   if (!res || sub >= res->surf_count) return E_INVALIDARG;

   pData->hCookie = NULL;
   if (pData->Flags.NotifyOnly)
      return S_OK;

   D3D9DevLock guard(&dev->dev_lock);

   if (res->is_yuv_sysmem) {
      pData->pSurfData = res->yuv_mem;
      pData->Pitch = res->yuv_pitch;
      pData->SlicePitch = res->yuv_size;
      return S_OK;
   }
   if (res->has_sysmem && res->sys_mem && res->sys_mem[sub]) {
      return D3D9LockSysMem(res, sub,
                            pData->Flags.RangeValid != 0, pData->Range,
                            pData->Flags.AreaValid != 0, pData->Area,
                            pData->Flags.BoxValid != 0, pData->Box,
                            false, &pData->pSurfData, &pData->Pitch, &pData->SlicePitch);
   }
   if (!res->resource || res->is_runtime_bgra)
      return D3DDDIERR_WASSTILLDRAWING;

   /* If the runtime proved zero queued command-buffer references exist AND no
    * pending renamed generation is in flight, map res->resource directly with
    * hCookie = NULL (runtime will not invoke pfnRename). */
   if (pData->Flags.Discard && pData->Flags.NoExistingReferences && !res->latest_async_res) {
      return D3D9LockCommon(dev, pData->hResource, sub,
                            pData->Flags.RangeValid != 0, pData->Range,
                            pData->Flags.AreaValid != 0, pData->Area,
                            pData->Flags.BoxValid != 0, pData->Box,
                            false, true, false, false,
                            &pData->pSurfData, &pData->Pitch, &pData->SlicePitch);
   }

   /* Clean up any leaked prior async transfer on this subresource */
   if (res->async_transfers[sub]) {
      if (res->is_buffer) pipe_buffer_unmap(dev->pipe, res->async_transfers[sub]);
      else pipe_texture_unmap(dev->pipe, res->async_transfers[sub]);
      res->async_transfers[sub] = NULL;
   }

   /* Case 1: Discard -> allocate a fresh renamed pipe_resource & return hCookie.
    * Earlier queued draws inside d3d9.dll's command buffer still reference the
    * previous res->resource until d3d9.dll replays pfnRename(hCookie)! */
   if (pData->Flags.Discard && res->surf_count == 1u) {
      struct pipe_resource *new_res = D3D9CreateMatchingPipeResource(dev, res->resource);
      if (!new_res)
         return D3DDDIERR_WASSTILLDRAWING;

      void *p = NULL;
      UINT pitch = 0, slice = 0;
      if (res->is_buffer) {
         struct pipe_box box = { 0, 0, 0, (int)new_res->width0, 1, 1 };
         if (pData->Flags.RangeValid && pData->Range.Size > 0) {
            box.x = (int)pData->Range.Offset;
            box.width = (int)pData->Range.Size;
         }
         p = dev->pipe->buffer_map(dev->pipe, new_res, 0,
                                   PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                   &box, &res->async_transfers[sub]);
         pitch = (UINT)box.width;
         slice = (UINT)box.width;
      } else {
         struct pipe_box box;
         u_box_3d(0, 0, 0, (int)res->width, (int)res->height,
                  res->is_volume ? (int)res->depth : 1, &box);
         if (pData->Flags.AreaValid && pData->Area.right > pData->Area.left && pData->Area.bottom > pData->Area.top) {
            box.x = pData->Area.left;
            box.y = pData->Area.top;
            box.width = pData->Area.right - pData->Area.left;
            box.height = pData->Area.bottom - pData->Area.top;
         } else if (pData->Flags.BoxValid && pData->Box.Right > pData->Box.Left &&
                    pData->Box.Bottom > pData->Box.Top && pData->Box.Back > pData->Box.Front) {
            box.x = (int)pData->Box.Left;
            box.y = (int)pData->Box.Top;
            box.z = (int)pData->Box.Front;
            box.width = (int)(pData->Box.Right - pData->Box.Left);
            box.height = (int)(pData->Box.Bottom - pData->Box.Top);
            box.depth = (int)(pData->Box.Back - pData->Box.Front);
         }
         p = dev->pipe->texture_map(dev->pipe, new_res, 0,
                                    PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                    &box, &res->async_transfers[sub]);
         if (p && res->async_transfers[sub]) {
            pitch = res->async_transfers[sub]->stride;
            slice = res->async_transfers[sub]->layer_stride;
         }
      }
      if (!p) {
         pipe_resource_reference(&new_res, NULL);
         return D3DDDIERR_WASSTILLDRAWING;
      }

      D3D9RenameCookie *ck = (D3D9RenameCookie *)calloc(1, sizeof(*ck));
      if (!ck) {
         if (res->async_transfers[sub]) {
            if (res->is_buffer) pipe_buffer_unmap(dev->pipe, res->async_transfers[sub]);
            else pipe_texture_unmap(dev->pipe, res->async_transfers[sub]);
            res->async_transfers[sub] = NULL;
         }
         pipe_resource_reference(&new_res, NULL);
         return D3DDDIERR_WASSTILLDRAWING;
      }
      ck->new_resource = new_res;
      ck->sub = sub;
      ck->next = res->rename_cookies;
      if (res->rename_cookies) res->rename_cookies->prev = ck;
      res->rename_cookies = ck;
      res->latest_async_res = new_res;

      pData->hCookie = (HANDLE)ck;
      pData->pSurfData = p;
      pData->Pitch = pitch;
      pData->SlicePitch = slice;
      return S_OK;
   }

   /* Case 2: NoOverwrite -> map the newest pending async generation (or current
    * resource if none pending) unsynchronized so Discard + NoOverwrite chains
    * always append into the same renamed buffer! */
   if (pData->Flags.NoOverwrite) {
      struct pipe_resource *tgt = res->latest_async_res ? res->latest_async_res : res->resource;
      void *p = NULL;
      UINT pitch = 0, slice = 0;
      if (res->is_buffer) {
         struct pipe_box box = { 0, 0, 0, (int)tgt->width0, 1, 1 };
         if (pData->Flags.RangeValid && pData->Range.Size > 0) {
            box.x = (int)pData->Range.Offset;
            box.width = (int)pData->Range.Size;
         }
         p = dev->pipe->buffer_map(dev->pipe, tgt, 0,
                                   PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                   &box, &res->async_transfers[sub]);
         pitch = (UINT)box.width;
         slice = (UINT)box.width;
      } else {
         UINT level = sub % res->mip_levels;
         UINT layer = sub / res->mip_levels;
         struct pipe_box box;
         u_box_3d(0, 0, (int)layer,
                  (int)u_minify(res->width, level),
                  (int)u_minify(res->height, level),
                  res->is_volume ? (int)u_minify(res->depth, level) : 1, &box);
         if (pData->Flags.AreaValid && pData->Area.right > pData->Area.left && pData->Area.bottom > pData->Area.top) {
            box.x = pData->Area.left;
            box.y = pData->Area.top;
            box.width = pData->Area.right - pData->Area.left;
            box.height = pData->Area.bottom - pData->Area.top;
         } else if (pData->Flags.BoxValid && pData->Box.Right > pData->Box.Left &&
                    pData->Box.Bottom > pData->Box.Top && pData->Box.Back > pData->Box.Front) {
            box.x = (int)pData->Box.Left;
            box.y = (int)pData->Box.Top;
            box.z = (int)pData->Box.Front;
            box.width = (int)(pData->Box.Right - pData->Box.Left);
            box.height = (int)(pData->Box.Bottom - pData->Box.Top);
            box.depth = (int)(pData->Box.Back - pData->Box.Front);
         }
         p = dev->pipe->texture_map(dev->pipe, tgt, level,
                                    PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                    &box, &res->async_transfers[sub]);
         if (p && res->async_transfers[sub]) {
            pitch = res->async_transfers[sub]->stride;
            slice = res->async_transfers[sub]->layer_stride;
         }
      }
      if (!p)
         return D3DDDIERR_WASSTILLDRAWING;
      pData->pSurfData = p;
      pData->Pitch = pitch;
      pData->SlicePitch = slice;
      return S_OK;
   }

   /* Unsupported async lock mode: instruct d3d9.dll to flush and call synchronous Lock */
   return D3DDDIERR_WASSTILLDRAWING;
}

static HRESULT APIENTRY
D3D9UnlockAsync(HANDLE hDevice, const D3DDDIARG_UNLOCKASYNC *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   if (pData->Flags.NotifyOnly) return S_OK;
   D3D9Resource *res = (D3D9Resource *)pData->hResource;
   UINT sub = pData->SubResourceIndex;
   if (!res || sub >= res->surf_count) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (res->is_yuv_sysmem || res->has_sysmem)
      return S_OK;

   if (res->async_transfers && res->async_transfers[sub]) {
      if (res->is_buffer)
         pipe_buffer_unmap(dev->pipe, res->async_transfers[sub]);
      else
         pipe_texture_unmap(dev->pipe, res->async_transfers[sub]);
      res->async_transfers[sub] = NULL;
      return S_OK;
   }
   return D3D9UnlockCommon(dev, pData->hResource, sub);
}

static HRESULT APIENTRY
D3D9Rename(HANDLE hDevice, const D3DDDIARG_RENAME *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pData->hResource || !pData->hCookie)
      return S_OK;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Resource *res = (D3D9Resource *)pData->hResource;
   D3D9RenameCookie *target = (D3D9RenameCookie *)pData->hCookie;

   /* Verify target cookie belongs to this resource */
   bool found = false;
   for (D3D9RenameCookie *ck = res->rename_cookies; ck; ck = ck->next) {
      if (ck == target) {
         found = true;
         break;
      }
   }
   if (!found)
      return S_OK;

   if (target->prev) target->prev->next = target->next;
   else res->rename_cookies = target->next;
   if (target->next) target->next->prev = target->prev;

   /* Drop cached sampler view so the next draw re-creates it for the renamed BO */
   if (res->sv)
      pipe_sampler_view_reference(&res->sv, NULL);

   /* Swap in the renamed pipe_resource (old BO stays alive via batch->bos refs) */
   pipe_resource_reference(&res->resource, NULL);
   res->resource = target->new_resource;
   target->new_resource = NULL;

   if (res->latest_async_res == res->resource)
      res->latest_async_res = NULL;

   /* Mark pipeline state dirty if this resource is currently bound */
   for (UINT i = 0; i < D3D9_MAX_SAMPLERS; ++i)
      if (dev->tex[i] == res) dev->tex_dirty = true;
   for (UINT i = 0; i < D3D9_MAX_VS_SAMPLERS; ++i)
      if (dev->vs_tex[i] == res) dev->vs_tex_dirty = true;
   for (UINT i = 0; i < D3D9_MAX_RTS; ++i)
      if (dev->rt[i] == res) dev->fb_dirty = true;
   if (dev->ds == res)
      dev->fb_dirty = true;

   free(target);
   return S_OK;
}

/* ---- Clear / ColorFill / Blt / TexBlt / BufBlt / Present ---- */

static HRESULT APIENTRY
D3D9Clear(HANDLE hDevice, const D3DDDIARG_CLEAR *pData, UINT NumRect, const RECT *pRect)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);

   D3D9SyncFramebuffer(dev);

   unsigned buffers = 0;
   if ((pData->Flags & D3DCLEAR_TARGET) && dev->fb.nr_cbufs > 0) {
      for (unsigned i = 0; i < dev->fb.nr_cbufs && i < D3D9_MAX_RTS; ++i) {
         if (dev->fb.cbufs[i].texture)
            buffers |= (PIPE_CLEAR_COLOR0 << i);
      }
   }
   if ((pData->Flags & D3DCLEAR_ZBUFFER) && dev->fb.zsbuf.texture)
      buffers |= PIPE_CLEAR_DEPTH;
   if ((pData->Flags & D3DCLEAR_STENCIL) && dev->fb.zsbuf.texture)
      buffers |= PIPE_CLEAR_STENCIL;
   if (!buffers)
      return S_OK;

   union pipe_color_union col = {};
   col.f[0] = ((pData->FillColor >> 16) & 0xFFu) / 255.0f;
   col.f[1] = ((pData->FillColor >> 8) & 0xFFu) / 255.0f;
   col.f[2] = ((pData->FillColor) & 0xFFu) / 255.0f;
   col.f[3] = ((pData->FillColor >> 24) & 0xFFu) / 255.0f;

   /* Per D3D9 spec, Clear is clipped by the framebuffer, active viewport, and
    * active scissor rect (when D3DRS_SCISSORTESTENABLE is TRUE). */
   LONG clipL = 0, clipT = 0;
   LONG clipR = (LONG)dev->fb.width;
   LONG clipB = (LONG)dev->fb.height;
   if (dev->vp.Width > 0 && dev->vp.Height > 0) {
      if ((LONG)dev->vp.X > clipL) clipL = (LONG)dev->vp.X;
      if ((LONG)dev->vp.Y > clipT) clipT = (LONG)dev->vp.Y;
      LONG vpR = (LONG)(dev->vp.X + dev->vp.Width);
      LONG vpB = (LONG)(dev->vp.Y + dev->vp.Height);
      if (vpR < clipR) clipR = vpR;
      if (vpB < clipB) clipB = vpB;
   }
   if (dev->rs[D3DDDIRS_SCISSORTESTENABLE]) {
      if (dev->scissor.left > clipL) clipL = dev->scissor.left;
      if (dev->scissor.top > clipT) clipT = dev->scissor.top;
      if (dev->scissor.right < clipR) clipR = dev->scissor.right;
      if (dev->scissor.bottom < clipB) clipB = dev->scissor.bottom;
   }
   if (clipR <= clipL || clipB <= clipT)
      return S_OK;

   auto emit_clear_rect = [&](LONG rL, LONG rT, LONG rR, LONG rB) {
      if (rL < clipL) rL = clipL;
      if (rT < clipT) rT = clipT;
      if (rR > clipR) rR = clipR;
      if (rB > clipB) rB = clipB;
      if (rR <= rL || rB <= rT)
         return;
      if (rL == 0 && rT == 0 && rR == (LONG)dev->fb.width && rB == (LONG)dev->fb.height) {
         dev->pipe->clear(dev->pipe, buffers, 0xFu, 0xFFu, NULL, &col,
                          (double)pData->FillDepth, pData->FillStencil & 0xFFu);
      } else {
         struct pipe_scissor_state sc = {};
         sc.minx = (unsigned)rL;
         sc.miny = (unsigned)rT;
         sc.maxx = (unsigned)rR;
         sc.maxy = (unsigned)rB;
         dev->pipe->clear(dev->pipe, buffers, 0xFu, 0xFFu, &sc, &col,
                          (double)pData->FillDepth, pData->FillStencil & 0xFFu);
      }
   };

   if (NumRect > 0 && pRect) {
      for (UINT i = 0; i < NumRect; ++i)
         emit_clear_rect(pRect[i].left, pRect[i].top, pRect[i].right, pRect[i].bottom);
   } else {
      emit_clear_rect(clipL, clipT, clipR, clipB);
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9ColorFill(HANDLE hDevice, const D3DDDIARG_COLORFILL *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Resource *dst = (D3D9Resource *)pData->hResource;
   if (!dst || !dst->resource) return S_OK;

   UINT level = pData->SubResourceIndex % dst->mip_levels;
   UINT layer = pData->SubResourceIndex / dst->mip_levels;
   struct pipe_surface surf = {};
   surf.texture = dst->resource;
   surf.format = dst->resource->format;
   surf.level = level;
   surf.first_layer = layer;
   surf.last_layer = layer;

   union pipe_color_union col = {};
   col.f[0] = ((pData->Color >> 16) & 0xFFu) / 255.0f;
   col.f[1] = ((pData->Color >> 8) & 0xFFu) / 255.0f;
   col.f[2] = ((pData->Color) & 0xFFu) / 255.0f;
   col.f[3] = ((pData->Color >> 24) & 0xFFu) / 255.0f;

   LONG mw = (LONG)u_minify(dst->resource->width0, level);
   LONG mh = (LONG)u_minify(dst->resource->height0, level);
   LONG x0 = pData->DstRect.left < 0 ? 0 : pData->DstRect.left;
   LONG y0 = pData->DstRect.top < 0 ? 0 : pData->DstRect.top;
   LONG x1 = pData->DstRect.right > mw ? mw : pData->DstRect.right;
   LONG y1 = pData->DstRect.bottom > mh ? mh : pData->DstRect.bottom;
   if (x1 > x0 && y1 > y0) {
      dev->pipe->clear_render_target(dev->pipe, &surf, &col,
                                     (unsigned)x0, (unsigned)y0,
                                     (unsigned)(x1 - x0), (unsigned)(y1 - y0), false);
   }
   return S_OK;
}

static void
ConvertYuvToBgraAndUpload(D3D9Device *dev, D3D9Resource *src, D3D9Resource *dst,
                          UINT dstSub, const RECT &dstRect)
{
   if (!src->yuv_mem || !dst->resource) return;
   UINT w = src->width, h = src->height;
   uint8_t *bgra = (uint8_t *)malloc((size_t)w * h * 4u);
   if (!bgra) return;

   auto clamp8 = [](int v) -> uint8_t { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)); };

   if (src->format == kFmtNV12) {
      const uint8_t *yPlane = src->yuv_mem;
      const uint8_t *uvPlane = src->yuv_mem + (size_t)src->yuv_pitch * h;
      for (UINT y = 0; y < h; ++y) {
         const uint8_t *yRow = yPlane + (size_t)y * src->yuv_pitch;
         const uint8_t *uvRow = uvPlane + (size_t)(y >> 1) * src->yuv_pitch;
         uint8_t *out = bgra + (size_t)y * w * 4u;
         for (UINT x = 0; x < w; ++x) {
            int Y = (int)yRow[x] - 16;
            int U = (int)uvRow[(x & ~1u)] - 128;
            int V = (int)uvRow[(x & ~1u) + 1u] - 128;
            int C = 298 * Y + 128;
            out[x * 4 + 0] = clamp8((C + 516 * U) >> 8);
            out[x * 4 + 1] = clamp8((C - 100 * U - 208 * V) >> 8);
            out[x * 4 + 2] = clamp8((C + 409 * V) >> 8);
            out[x * 4 + 3] = 255;
         }
      }
   } else {
      bool is_uyvy = (src->format == D3DDDIFMT_UYVY);
      for (UINT y = 0; y < h; ++y) {
         const uint8_t *row = src->yuv_mem + (size_t)y * src->yuv_pitch;
         uint8_t *out = bgra + (size_t)y * w * 4u;
         for (UINT x = 0; x + 1 < w; x += 2) {
            const uint8_t *p = row + x * 2;
            int y0 = (is_uyvy ? p[1] : p[0]) - 16;
            int u  = (is_uyvy ? p[0] : p[1]) - 128;
            int y1 = (is_uyvy ? p[3] : p[2]) - 16;
            int v  = (is_uyvy ? p[2] : p[3]) - 128;
            int c0 = 298 * y0 + 128, c1 = 298 * y1 + 128;
            out[x * 4 + 0] = clamp8((c0 + 516 * u) >> 8);
            out[x * 4 + 1] = clamp8((c0 - 100 * u - 208 * v) >> 8);
            out[x * 4 + 2] = clamp8((c0 + 409 * v) >> 8);
            out[x * 4 + 3] = 255;
            out[(x + 1) * 4 + 0] = clamp8((c1 + 516 * u) >> 8);
            out[(x + 1) * 4 + 1] = clamp8((c1 - 100 * u - 208 * v) >> 8);
            out[(x + 1) * 4 + 2] = clamp8((c1 + 409 * v) >> 8);
            out[(x + 1) * 4 + 3] = 255;
         }
      }
   }

   /* Upload via staging texture + GPU blit */
   struct pipe_resource stmpl = {};
   stmpl.target = PIPE_TEXTURE_2D;
   stmpl.format = PIPE_FORMAT_B8G8R8A8_UNORM;
   stmpl.width0 = w;
   stmpl.height0 = h;
   stmpl.depth0 = 1;
   stmpl.array_size = 1;
   stmpl.usage = PIPE_USAGE_STAGING;
   stmpl.bind = PIPE_BIND_LINEAR | PIPE_BIND_SAMPLER_VIEW;
   struct pipe_resource *stg = dev->pipe->screen->resource_create(dev->pipe->screen, &stmpl);
   if (stg) {
      struct pipe_box sb;
      u_box_3d(0, 0, 0, (int)w, (int)h, 1, &sb);
      dev->pipe->texture_subdata(dev->pipe, stg, 0, PIPE_MAP_WRITE, &sb, bgra, w * 4u, w * h * 4u);
      struct pipe_blit_info bi = {};
      bi.src.resource = stg;
      bi.src.format = PIPE_FORMAT_B8G8R8A8_UNORM;
      bi.src.box = sb;
      bi.dst.resource = dst->resource;
      bi.dst.level = dstSub % dst->mip_levels;
      bi.dst.format = dst->resource->format;
      bi.dst.box.x = dstRect.left;
      bi.dst.box.y = dstRect.top;
      bi.dst.box.z = (int)(dstSub / dst->mip_levels);
      bi.dst.box.width = dstRect.right - dstRect.left;
      bi.dst.box.height = dstRect.bottom - dstRect.top;
      bi.dst.box.depth = 1;
      bi.mask = PIPE_MASK_RGBA;
      bi.filter = PIPE_TEX_FILTER_LINEAR;
      dev->pipe->blit(dev->pipe, &bi);
      pipe_resource_reference(&stg, NULL);
   }
   free(bgra);
}

static HRESULT APIENTRY
D3D9Blt(HANDLE hDevice, const D3DDDIARG_BLT *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Resource *src = (D3D9Resource *)pData->hSrcResource;
   D3D9Resource *dst = (D3D9Resource *)pData->hDstResource;
   if (!src || !dst) return S_OK;

   if (src->is_yuv_sysmem) {
      ConvertYuvToBgraAndUpload(dev, src, dst, pData->DstSubResourceIndex, pData->DstRect);
      return S_OK;
   }

   /* Case A: CPU SYSTEMMEM -> GPU upload (UpdateSurface / StretchRect from sysmem) */
   if (src->has_sysmem && dst->resource) {
      UINT srcSub = pData->SrcSubResourceIndex < src->surf_count ? pData->SrcSubResourceIndex : 0u;
      UINT dstLvl = pData->DstSubResourceIndex % dst->mip_levels;
      UINT dstLayer = pData->DstSubResourceIndex / dst->mip_levels;
      const uint8_t *sp = (src->sys_mem) ? (const uint8_t *)src->sys_mem[srcSub] : NULL;
      if (!sp) return S_OK;
      int sw = pData->SrcRect.right - pData->SrcRect.left;
      int sh = pData->SrcRect.bottom - pData->SrcRect.top;
      int dw = pData->DstRect.right - pData->DstRect.left;
      int dh = pData->DstRect.bottom - pData->DstRect.top;
      if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return S_OK;
      enum pipe_format spf = (src->pipe_fmt != PIPE_FORMAT_NONE) ? src->pipe_fmt : dst->resource->format;
      UINT spitch = src->sys_pitch[srcSub] ? src->sys_pitch[srcSub] : util_format_get_stride(spf, src->width);
      UINT bw = util_format_get_blockwidth(spf);
      UINT bh = util_format_get_blockheight(spf);
      UINT bs = util_format_get_blocksize(spf);
      const uint8_t *srcPtr = sp + ((UINT)pData->SrcRect.top / bh) * spitch + ((UINT)pData->SrcRect.left / bw) * bs;
      if (sw == dw && sh == dh && spf == dst->resource->format) {
         struct pipe_box dbox;
         u_box_3d(pData->DstRect.left, pData->DstRect.top, (int)dstLayer, dw, dh, 1, &dbox);
         UINT sslice = spitch * (((UINT)sh + bh - 1u) / bh);
         dev->pipe->texture_subdata(dev->pipe, dst->resource, dstLvl, PIPE_MAP_WRITE, &dbox, srcPtr, spitch, sslice);
      } else {
         struct pipe_resource stmpl = {};
         stmpl.target = PIPE_TEXTURE_2D; stmpl.format = spf;
         stmpl.width0 = (UINT)sw; stmpl.height0 = (UINT)sh; stmpl.depth0 = 1; stmpl.array_size = 1;
         stmpl.usage = PIPE_USAGE_STAGING; stmpl.bind = PIPE_BIND_LINEAR | PIPE_BIND_SAMPLER_VIEW;
         struct pipe_resource *stg = dev->pipe->screen->resource_create(dev->pipe->screen, &stmpl);
         if (stg) {
            struct pipe_box sb; u_box_3d(0, 0, 0, sw, sh, 1, &sb);
            dev->pipe->texture_subdata(dev->pipe, stg, 0, PIPE_MAP_WRITE, &sb, srcPtr, spitch, spitch * (UINT)sh);
            struct pipe_blit_info bi = {};
            bi.src.resource = stg; bi.src.format = spf; bi.src.box = sb;
            bi.dst.resource = dst->resource; bi.dst.level = dstLvl; bi.dst.format = dst->resource->format;
            u_box_3d(pData->DstRect.left, pData->DstRect.top, (int)dstLayer, dw, dh, 1, &bi.dst.box);
            bi.mask = PIPE_MASK_RGBA;
            bi.filter = pData->Flags.Linear ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
            dev->pipe->blit(dev->pipe, &bi);
            pipe_resource_reference(&stg, NULL);
         }
      }
      return S_OK;
   }

   /* Case B: GPU -> CPU SYSTEMMEM readback (GetRenderTargetData!) */
   if (src->resource && dst->has_sysmem) {
      UINT dstSub = pData->DstSubResourceIndex < dst->surf_count ? pData->DstSubResourceIndex : 0u;
      UINT srcLvl = pData->SrcSubResourceIndex % src->mip_levels;
      UINT srcLayer = pData->SrcSubResourceIndex / src->mip_levels;
      uint8_t *dp = (dst->sys_mem) ? (uint8_t *)dst->sys_mem[dstSub] : NULL;
      if (!dp) return S_OK;
      int sw = pData->SrcRect.right - pData->SrcRect.left;
      int sh = pData->SrcRect.bottom - pData->SrcRect.top;
      int dw = pData->DstRect.right - pData->DstRect.left;
      int dh = pData->DstRect.bottom - pData->DstRect.top;
      if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return S_OK;
      enum pipe_format dpf = (dst->pipe_fmt != PIPE_FORMAT_NONE) ? dst->pipe_fmt : src->resource->format;
      UINT dpitch = dst->sys_pitch[dstSub] ? dst->sys_pitch[dstSub] : util_format_get_stride(dpf, dst->width);
      UINT bpp = util_format_get_blocksize(dpf);

      struct pipe_resource stmpl = {};
      stmpl.target = PIPE_TEXTURE_2D; stmpl.format = dpf;
      stmpl.width0 = (UINT)dw; stmpl.height0 = (UINT)dh; stmpl.depth0 = 1; stmpl.array_size = 1;
      stmpl.usage = PIPE_USAGE_STAGING; stmpl.bind = PIPE_BIND_LINEAR | PIPE_BIND_RENDER_TARGET;
      struct pipe_resource *stg = dev->pipe->screen->resource_create(dev->pipe->screen, &stmpl);
      if (stg) {
         if (sw == dw && sh == dh && src->resource->format == dpf) {
            struct pipe_box sb;
            u_box_3d(pData->SrcRect.left, pData->SrcRect.top, (int)srcLayer, sw, sh, 1, &sb);
            dev->pipe->resource_copy_region(dev->pipe, stg, 0, 0, 0, 0, src->resource, srcLvl, &sb);
         } else {
            struct pipe_blit_info bi = {};
            bi.src.resource = src->resource; bi.src.level = srcLvl; bi.src.format = src->resource->format;
            u_box_3d(pData->SrcRect.left, pData->SrcRect.top, (int)srcLayer, sw, sh, 1, &bi.src.box);
            bi.dst.resource = stg; bi.dst.level = 0; bi.dst.format = dpf;
            u_box_3d(0, 0, 0, dw, dh, 1, &bi.dst.box);
            bi.mask = PIPE_MASK_RGBA;
            bi.filter = pData->Flags.Linear ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
            dev->pipe->blit(dev->pipe, &bi);
         }
         struct pipe_fence_handle *f = NULL;
         dev->pipe->flush(dev->pipe, &f, 0);
         mali_drm_flush_wddm_batch();
         if (f) {
            dev->pipe->screen->fence_finish(dev->pipe->screen, dev->pipe, f, 3000000000ull);
            dev->pipe->screen->fence_reference(dev->pipe->screen, &f, NULL);
         }
         struct pipe_box rbox; u_box_3d(0, 0, 0, dw, dh, 1, &rbox);
         struct pipe_transfer *tr = NULL;
         const uint8_t *mapped = (const uint8_t *)dev->pipe->texture_map(dev->pipe, stg, 0, PIPE_MAP_READ, &rbox, &tr);
         if (mapped && tr) {
            UINT rowBytes = (UINT)dw * bpp;
            for (int y = 0; y < dh; ++y) {
               memcpy(dp + (size_t)(pData->DstRect.top + y) * dpitch + (size_t)pData->DstRect.left * bpp,
                      mapped + (size_t)y * tr->stride, rowBytes);
            }
            pipe_texture_unmap(dev->pipe, tr);
         }
         pipe_resource_reference(&stg, NULL);
      }
      return S_OK;
   }

   if (!src->resource || !dst->resource)
      return S_OK;

   struct pipe_blit_info bi = {};
   bi.src.resource = src->resource;
   bi.src.level = pData->SrcSubResourceIndex % src->mip_levels;
   bi.src.format = src->resource->format;
   bi.src.box.x = pData->SrcRect.left;
   bi.src.box.y = pData->SrcRect.top;
   bi.src.box.z = (int)(pData->SrcSubResourceIndex / src->mip_levels);
   bi.src.box.width = pData->SrcRect.right - pData->SrcRect.left;
   bi.src.box.height = pData->SrcRect.bottom - pData->SrcRect.top;
   bi.src.box.depth = 1;

   bi.dst.resource = dst->resource;
   bi.dst.level = pData->DstSubResourceIndex % dst->mip_levels;
   bi.dst.format = dst->resource->format;
   bi.dst.box.x = pData->DstRect.left;
   bi.dst.box.y = pData->DstRect.top;
   bi.dst.box.z = (int)(pData->DstSubResourceIndex / dst->mip_levels);
   bi.dst.box.width = pData->DstRect.right - pData->DstRect.left;
   bi.dst.box.height = pData->DstRect.bottom - pData->DstRect.top;
   bi.dst.box.depth = 1;

   bi.mask = util_format_is_depth_or_stencil(dst->resource->format) ? PIPE_MASK_ZS : PIPE_MASK_RGBA;
   bi.filter = pData->Flags.Linear ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;

   if (bi.src.box.width > 0 && bi.src.box.height > 0 &&
       bi.dst.box.width > 0 && bi.dst.box.height > 0) {
      dev->pipe->blit(dev->pipe, &bi);
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9TexBlt(HANDLE hDevice, const D3DDDIARG_TEXBLT *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Resource *src = (D3D9Resource *)pData->hSrcResource;
   D3D9Resource *dst = (D3D9Resource *)pData->hDstResource;
   if (!src || !dst || !dst->resource) return S_OK;

   UINT levels = MIN2(src->mip_levels, dst->mip_levels);
   if (src->has_sysmem && src->sys_mem) {
      enum pipe_format spf = (src->pipe_fmt != PIPE_FORMAT_NONE) ? src->pipe_fmt : dst->resource->format;
      UINT bw = util_format_get_blockwidth(spf);
      UINT bh = util_format_get_blockheight(spf);
      UINT bs = util_format_get_blocksize(spf);
      for (UINT lvl = 0; lvl < levels; ++lvl) {
         UINT sub = (src->is_cube ? (UINT)pData->CubeMapFace * src->mip_levels : 0u) + lvl;
         if (sub >= src->surf_count || !src->sys_mem[sub]) continue;
         UINT mw = u_minify(src->width, lvl);
         UINT mh = u_minify(src->height, lvl);
         int sx = 0, sy = 0, sw = (int)mw, sh = (int)mh;
         if (lvl == 0 && pData->SrcRect.right > pData->SrcRect.left && pData->SrcRect.bottom > pData->SrcRect.top) {
            sx = pData->SrcRect.left; sy = pData->SrcRect.top;
            sw = pData->SrcRect.right - pData->SrcRect.left;
            sh = pData->SrcRect.bottom - pData->SrcRect.top;
         }
         UINT spitch = src->sys_pitch[sub] ? src->sys_pitch[sub] : util_format_get_stride(spf, mw);
         UINT sslice = src->sys_slice_pitch[sub] ? src->sys_slice_pitch[sub] : spitch * ((mh + bh - 1u) / bh);
         const uint8_t *sp = (const uint8_t *)src->sys_mem[sub] + ((UINT)sy / bh) * spitch + ((UINT)sx / bw) * bs;
         UINT dx = (lvl == 0) ? (UINT)pData->DstPoint.x : 0u;
         UINT dy = (lvl == 0) ? (UINT)pData->DstPoint.y : 0u;
         struct pipe_box dbox;
         u_box_3d((int)dx, (int)dy, (int)pData->CubeMapFace, sw, sh, 1, &dbox);
         dev->pipe->texture_subdata(dev->pipe, dst->resource, lvl, PIPE_MAP_WRITE, &dbox, sp, spitch, sslice);
      }
      return S_OK;
   }
   if (!src->resource) return S_OK;

   for (UINT lvl = 0; lvl < levels; ++lvl) {
      struct pipe_box sb = {};
      if (lvl == 0 && pData->SrcRect.right > pData->SrcRect.left && pData->SrcRect.bottom > pData->SrcRect.top) {
         sb.x = pData->SrcRect.left;
         sb.y = pData->SrcRect.top;
         sb.z = (int)pData->CubeMapFace;
         sb.width = pData->SrcRect.right - pData->SrcRect.left;
         sb.height = pData->SrcRect.bottom - pData->SrcRect.top;
         sb.depth = 1;
      } else {
         sb.x = 0; sb.y = 0; sb.z = (int)pData->CubeMapFace;
         sb.width = (int)u_minify(src->width, lvl);
         sb.height = (int)u_minify(src->height, lvl);
         sb.depth = 1;
      }
      UINT dx = (lvl == 0) ? (UINT)pData->DstPoint.x : 0u;
      UINT dy = (lvl == 0) ? (UINT)pData->DstPoint.y : 0u;
      dev->pipe->resource_copy_region(dev->pipe, dst->resource, lvl, dx, dy, pData->CubeMapFace,
                                      src->resource, lvl, &sb);
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9TexBlt1(HANDLE hDevice, const D3DDDIARG_TEXBLT1 *pData)
{
   if (!pData) return E_INVALIDARG;
   D3DDDIARG_TEXBLT b = {};
   b.hDstResource = pData->hDstResource;
   b.hSrcResource = pData->hSrcResource;
   b.CubeMapFace = pData->CubeMapFace;
   b.DstPoint = pData->DstPoint;
   b.SrcRect = pData->SrcRect;
   return D3D9TexBlt(hDevice, &b);
}

static HRESULT APIENTRY
D3D9BufBlt(HANDLE hDevice, const D3DDDIARG_BUFFERBLT *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Resource *src = (D3D9Resource *)pData->hSrcResource;
   D3D9Resource *dst = (D3D9Resource *)pData->hDstResource;
   if (!src || !dst || pData->SrcRange.Size == 0) return S_OK;
   if (src->has_sysmem && src->sys_mem && src->sys_mem[0] && dst->resource) {
      const uint8_t *sp = (const uint8_t *)src->sys_mem[0] + pData->SrcRange.Offset;
      dev->pipe->buffer_subdata(dev->pipe, dst->resource, PIPE_MAP_WRITE, pData->Offset, pData->SrcRange.Size, sp);
      return S_OK;
   }
   if (src->resource && dst->has_sysmem && dst->sys_mem && dst->sys_mem[0]) {
      struct pipe_box sb = { (int)pData->SrcRange.Offset, 0, 0, (int)pData->SrcRange.Size, 1, 1 };
      struct pipe_transfer *tr = NULL;
      void *mp = dev->pipe->buffer_map(dev->pipe, src->resource, 0, PIPE_MAP_READ, &sb, &tr);
      if (mp && tr) {
         memcpy((uint8_t *)dst->sys_mem[0] + pData->Offset, mp, pData->SrcRange.Size);
         pipe_buffer_unmap(dev->pipe, tr);
      }
      return S_OK;
   }
   if (!src->resource || !dst->resource) return S_OK;
   struct pipe_box sb = { (int)pData->SrcRange.Offset, 0, 0, (int)pData->SrcRange.Size, 1, 1 };
   if (sb.width > 0)
      dev->pipe->resource_copy_region(dev->pipe, dst->resource, 0, pData->Offset, 0, 0, src->resource, 0, &sb);
   return S_OK;
}

static HRESULT APIENTRY
D3D9BufBlt1(HANDLE hDevice, const D3DDDIARG_BUFFERBLT1 *pData)
{
   if (!pData) return E_INVALIDARG;
   D3DDDIARG_BUFFERBLT b = { pData->hDstResource, pData->hSrcResource, pData->Offset, pData->SrcRange };
   return D3D9BufBlt(hDevice, &b);
}

static HRESULT APIENTRY
D3D9VolBlt(HANDLE hDevice, const D3DDDIARG_VOLUMEBLT *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Resource *src = (D3D9Resource *)pData->hSrcResource;
   D3D9Resource *dst = (D3D9Resource *)pData->hDstResource;
   if (!src || !dst || !src->resource || !dst->resource) return S_OK;
   struct pipe_box sb;
   u_box_3d((int)pData->SrcBox.Left, (int)pData->SrcBox.Top, (int)pData->SrcBox.Front,
            (int)(pData->SrcBox.Right - pData->SrcBox.Left),
            (int)(pData->SrcBox.Bottom - pData->SrcBox.Top),
            (int)(pData->SrcBox.Back - pData->SrcBox.Front), &sb);
   if (sb.width > 0 && sb.height > 0 && sb.depth > 0)
      dev->pipe->resource_copy_region(dev->pipe, dst->resource, 0, pData->DstX, pData->DstY, pData->DstZ,
                                      src->resource, 0, &sb);
   return S_OK;
}

static HRESULT APIENTRY
D3D9VolBlt1(HANDLE hDevice, const D3DDDIARG_VOLUMEBLT1 *pData)
{
   if (!pData) return E_INVALIDARG;
   D3DDDIARG_VOLUMEBLT b = { pData->hDstResource, pData->hSrcResource, pData->DstX, pData->DstY, pData->DstZ, pData->SrcBox };
   return D3D9VolBlt(hDevice, &b);
}

static HRESULT APIENTRY
D3D9Present(HANDLE hDevice, const D3DDDIARG_PRESENT *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   HRESULT result = S_OK;
   bool presented = false;
   {
      D3D9DevLock guard(&dev->dev_lock);

      D3D9Resource *src = (D3D9Resource *)pData->hSrcResource;
      D3D9Resource *dst = (D3D9Resource *)pData->hDstResource;
      if (!src || !src->resource)
         return S_OK;

      /* Case 1: WDDM runtime Present (windowed DWM redirection Blt or Flip).
       * Do NOT run an unclipped full-surface pipe->blit(src -> dst) first!
       * For windowed D3D9 Presents (Java2D/Swing/DWM), dst is the framed window
       * redirection surface and dxgkrnl passes exact SrcRect/DstRect/pDstSubRects
       * to KMD DxgkDdiPresent via pfnPresentCb. Also wait for pfnPresentCb on
       * dev->hContext to finish before returning so Panfrost's separate Node-0
       * context cannot overwrite a single-buffered COPY backbuffer mid-copy. */
      if (src->runtime_allocation && dev->cb.pfnPresentCb && D3D9EnsureContext(dev) &&
          (!dst || (dst->runtime_allocation && src->runtime_allocation != dst->runtime_allocation))) {
         D3D9FlushAndOrderPresent(dev);
         D3DDDICB_PRESENT cb = {};
         cb.hSrcAllocation = src->runtime_allocation;
         cb.hDstAllocation = dst ? dst->runtime_allocation : 0;
         cb.hContext = dev->hContext;
         result = dev->cb.pfnPresentCb(dev->hRTDevice, &cb);
         if (SUCCEEDED(result)) {
            D3D9WaitPresentComplete(dev);
            presented = true;
         }
      } else if (dst && dst->resource) {
         /* Case 2: Fallback when src has no WDDM runtime allocation (or src == dst) */
         if (src->resource != dst->resource) {
            struct pipe_blit_info bi = {};
            bi.src.resource = src->resource;
            bi.src.level = pData->SrcSubResourceIndex % src->mip_levels;
            bi.src.format = util_format_is_srgb(dst->resource->format)
                            ? src->resource->format : util_format_linear(src->resource->format);
            u_box_origin_2d(src->resource->width0, src->resource->height0, &bi.src.box);
            bi.dst.resource = dst->resource;
            bi.dst.level = pData->DstSubResourceIndex % dst->mip_levels;
            bi.dst.format = dst->resource->format;
            u_box_origin_2d(dst->resource->width0, dst->resource->height0, &bi.dst.box);
            bi.mask = PIPE_MASK_RGBA;
            bi.filter = (src->resource->width0 == dst->resource->width0 &&
                         src->resource->height0 == dst->resource->height0)
                        ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
            dev->pipe->blit(dev->pipe, &bi);
         }
         struct pipe_fence_handle *fence = NULL;
         dev->pipe->flush(dev->pipe, &fence, 0);
         mali_drm_flush_wddm_batch();
         if (fence) {
            dev->pipe->screen->fence_finish(dev->pipe->screen, dev->pipe, fence, 3000000000ull);
            dev->pipe->screen->fence_reference(dev->pipe->screen, &fence, NULL);
         }
         presented = true;
      } else {
         dev->pipe->flush(dev->pipe, NULL, 0);
         mali_drm_flush_wddm_batch();
         presented = true;
      }
   }
   if (presented)
      MaliPaceBackgroundPresent();
   return result;
}

static HRESULT APIENTRY
D3D9Present1(HANDLE hDevice, D3DDDIARG_PRESENT1 *pData)
{
   if (!pData || !pData->phSrcResources || pData->SrcResources == 0)
      return S_OK;
   D3DDDIARG_PRESENT p = {};
   p.hSrcResource = pData->phSrcResources[0].hResource;
   p.SrcSubResourceIndex = pData->phSrcResources[0].SubResourceIndex;
   p.hDstResource = pData->hDstResource;
   p.DstSubResourceIndex = pData->DstSubResourceIndex;
   p.Flags = pData->Flags;
   p.FlipInterval = pData->FlipInterval;
   return D3D9Present(hDevice, &p);
}

/* ---- Shaders & Vertex Declarations ---- */

static HRESULT APIENTRY
D3D9CreateVertexShaderDecl(HANDLE hDevice, D3DDDIARG_CREATEVERTEXSHADERDECL *pData,
                           const D3DDDIVERTEXELEMENT *pElems)
{
   (void)hDevice;
   if (!pData || !pElems) return E_INVALIDARG;
   D3D9VertexDecl *decl = (D3D9VertexDecl *)calloc(1, sizeof(*decl));
   if (!decl) return E_OUTOFMEMORY;
   decl->count = MIN2(pData->NumVertexElements, 32u);
   memcpy(decl->elems, pElems, decl->count * sizeof(D3DDDIVERTEXELEMENT));
   pData->ShaderHandle = (HANDLE)decl;
   return S_OK;
}

static HRESULT APIENTRY
D3D9DeleteVertexShaderDecl(HANDLE hDevice, HANDLE hShader)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   D3D9VertexDecl *decl = (D3D9VertexDecl *)hShader;
   if (dev) {
      D3D9DevLock guard(&dev->dev_lock);
      if (dev->vdecl == decl) dev->vdecl = NULL;
      for (D3D9StateBlock *sb = dev->sb_list; sb; sb = sb->next)
         if (sb->vdecl == decl) sb->vdecl = NULL;
   }
   free(decl);
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetVertexShaderDecl(HANDLE hDevice, HANDLE hShader)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      dev->recording_sb->has_vdecl = true;
      dev->recording_sb->vdecl = (D3D9VertexDecl *)hShader;
      return S_OK;
   }
   dev->vdecl = (D3D9VertexDecl *)hShader;
   dev->velems_dirty = true;
   return S_OK;
}

static HRESULT APIENTRY
D3D9CreateVertexShaderFunc(HANDLE hDevice, D3DDDIARG_CREATEVERTEXSHADERFUNC *pData, const UINT *pCode)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pCode) return E_INVALIDARG;

   D3D9ShaderObj *sh = (D3D9ShaderObj *)calloc(1, sizeof(*sh));
   if (!sh) return E_OUTOFMEMORY;

   if (!d3d9_translate_shader(pCode, pData->Size, &sh->info) || !sh->info.tokens) {
      free(sh);
      return E_FAIL;
   }
   struct pipe_shader_state st = {};
   st.tokens = sh->info.tokens;
   {
      D3D9DevLock guard(&dev->dev_lock);
      sh->pipe_handle = dev->pipe->create_vs_state(dev->pipe, &st);
   }
   ureg_free_tokens(sh->info.tokens);
   sh->info.tokens = NULL;
   if (!sh->pipe_handle) {
      free(sh);
      return E_FAIL;
   }
   pData->ShaderHandle = (HANDLE)sh;
   return S_OK;
}

static HRESULT APIENTRY
D3D9DeleteVertexShaderFunc(HANDLE hDevice, HANDLE hShader)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   D3D9ShaderObj *sh = (D3D9ShaderObj *)hShader;
   if (!dev || !sh) return S_OK;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->vs == sh) {
      dev->pipe->bind_vs_state(dev->pipe, NULL);
      dev->vs = NULL;
   }
   for (D3D9StateBlock *sb = dev->sb_list; sb; sb = sb->next)
      if (sb->vs == sh) sb->vs = NULL;
   if (sh->pipe_handle)
      dev->pipe->delete_vs_state(dev->pipe, sh->pipe_handle);
   free(sh);
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetVertexShaderFunc(HANDLE hDevice, HANDLE hShader)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      dev->recording_sb->has_vs = true;
      dev->recording_sb->vs = (D3D9ShaderObj *)hShader;
      return S_OK;
   }
   dev->vs = (D3D9ShaderObj *)hShader;
   dev->velems_dirty = true;
   return S_OK;
}

static HRESULT APIENTRY
D3D9CreatePixelShader(HANDLE hDevice, D3DDDIARG_CREATEPIXELSHADER *pData, const UINT *pCode)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pCode) return E_INVALIDARG;

   D3D9ShaderObj *sh = (D3D9ShaderObj *)calloc(1, sizeof(*sh));
   if (!sh) return E_OUTOFMEMORY;
   sh->is_ps = true;

   if (!d3d9_translate_shader(pCode, pData->CodeSize, &sh->info) || !sh->info.tokens) {
      free(sh);
      return E_FAIL;
   }
   struct pipe_shader_state st = {};
   st.tokens = sh->info.tokens;
   {
      D3D9DevLock guard(&dev->dev_lock);
      sh->pipe_handle = dev->pipe->create_fs_state(dev->pipe, &st);
   }
   ureg_free_tokens(sh->info.tokens);
   sh->info.tokens = NULL;
   if (!sh->pipe_handle) {
      free(sh);
      return E_FAIL;
   }
   pData->ShaderHandle = (HANDLE)sh;
   return S_OK;
}

static HRESULT APIENTRY
D3D9DeletePixelShader(HANDLE hDevice, HANDLE hShader)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   D3D9ShaderObj *sh = (D3D9ShaderObj *)hShader;
   if (!dev || !sh) return S_OK;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->ps == sh) {
      dev->pipe->bind_fs_state(dev->pipe, NULL);
      dev->ps = NULL;
   }
   for (D3D9StateBlock *sb = dev->sb_list; sb; sb = sb->next)
      if (sb->ps == sh) sb->ps = NULL;
   if (sh->pipe_handle)
      dev->pipe->delete_fs_state(dev->pipe, sh->pipe_handle);
   free(sh);
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetPixelShader(HANDLE hDevice, HANDLE hShader)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      dev->recording_sb->has_ps = true;
      dev->recording_sb->ps = (D3D9ShaderObj *)hShader;
      return S_OK;
   }
   dev->ps = (D3D9ShaderObj *)hShader;
   return S_OK;
}

/* ---- Shader Constants ---- */

static HRESULT APIENTRY
D3D9SetVertexShaderConst(HANDLE hDevice, const D3DDDIARG_SETVERTEXSHADERCONST *pData, const VOID *pRegs)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pRegs) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (pData->Register < D3D9_MAX_CONST_F) {
      UINT cnt = MIN2(pData->Count, D3D9_MAX_CONST_F - pData->Register);
      if (dev->recording_sb) {
         dev->recording_sb->has_vs_cb = true;
         memcpy(dev->recording_sb->vs_cb[pData->Register], pRegs, cnt * 16u);
         for (UINT i = 0; i < cnt; ++i)
            dev->recording_sb->has_vs_cb_reg[pData->Register + i] = true;
         return S_OK;
      }
      memcpy(dev->vs_cb[pData->Register], pRegs, cnt * 16u);
      dev->vs_cb_dirty = true;
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetVertexShaderConstI(HANDLE hDevice, const D3DDDIARG_SETVERTEXSHADERCONSTI *pData, const INT *pRegs)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pRegs) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   for (UINT i = 0; i < pData->Count && (pData->Register + i) < D3D9_MAX_CONST_I; ++i) {
      UINT dst = D3D9_CB_INT_BASE + pData->Register + i;
      if (dev->recording_sb) {
         dev->recording_sb->has_vs_cb = true;
         dev->recording_sb->has_vs_cb_reg[dst] = true;
         for (int c = 0; c < 4; ++c)
            dev->recording_sb->vs_cb[dst][c] = (float)pRegs[i * 4 + c];
      } else {
         for (int c = 0; c < 4; ++c)
            dev->vs_cb[dst][c] = (float)pRegs[i * 4 + c];
         dev->vs_cb_dirty = true;
      }
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetVertexShaderConstB(HANDLE hDevice, const D3DDDIARG_SETVERTEXSHADERCONSTB *pData, const BOOL *pRegs)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pRegs) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   for (UINT i = 0; i < pData->Count && (pData->Register + i) < D3D9_MAX_CONST_B; ++i) {
      UINT dst = D3D9_CB_BOOL_BASE + pData->Register + i;
      float v = pRegs[i] ? 1.0f : 0.0f;
      if (dev->recording_sb) {
         dev->recording_sb->has_vs_cb = true;
         dev->recording_sb->has_vs_cb_reg[dst] = true;
         dev->recording_sb->vs_cb[dst][0] = dev->recording_sb->vs_cb[dst][1] =
            dev->recording_sb->vs_cb[dst][2] = dev->recording_sb->vs_cb[dst][3] = v;
      } else {
         dev->vs_cb[dst][0] = dev->vs_cb[dst][1] = dev->vs_cb[dst][2] = dev->vs_cb[dst][3] = v;
         dev->vs_cb_dirty = true;
      }
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetPixelShaderConst(HANDLE hDevice, const D3DDDIARG_SETPIXELSHADERCONST *pData, const FLOAT *pRegs)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pRegs) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (pData->Register < D3D9_MAX_CONST_F) {
      UINT cnt = MIN2(pData->Count, D3D9_MAX_CONST_F - pData->Register);
      if (dev->recording_sb) {
         dev->recording_sb->has_ps_cb = true;
         memcpy(dev->recording_sb->ps_cb[pData->Register], pRegs, cnt * 16u);
         for (UINT i = 0; i < cnt; ++i)
            dev->recording_sb->has_ps_cb_reg[pData->Register + i] = true;
         return S_OK;
      }
      memcpy(dev->ps_cb[pData->Register], pRegs, cnt * 16u);
      dev->ps_cb_dirty = true;
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetPixelShaderConstI(HANDLE hDevice, const D3DDDIARG_SETPIXELSHADERCONSTI *pData, const INT *pRegs)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pRegs) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   for (UINT i = 0; i < pData->Count && (pData->Register + i) < D3D9_MAX_CONST_I; ++i) {
      UINT dst = D3D9_CB_INT_BASE + pData->Register + i;
      if (dev->recording_sb) {
         dev->recording_sb->has_ps_cb = true;
         dev->recording_sb->has_ps_cb_reg[dst] = true;
         for (int c = 0; c < 4; ++c)
            dev->recording_sb->ps_cb[dst][c] = (float)pRegs[i * 4 + c];
      } else {
         for (int c = 0; c < 4; ++c)
            dev->ps_cb[dst][c] = (float)pRegs[i * 4 + c];
         dev->ps_cb_dirty = true;
      }
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetPixelShaderConstB(HANDLE hDevice, const D3DDDIARG_SETPIXELSHADERCONSTB *pData, const BOOL *pRegs)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pRegs) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   for (UINT i = 0; i < pData->Count && (pData->Register + i) < D3D9_MAX_CONST_B; ++i) {
      UINT dst = D3D9_CB_BOOL_BASE + pData->Register + i;
      float v = pRegs[i] ? 1.0f : 0.0f;
      if (dev->recording_sb) {
         dev->recording_sb->has_ps_cb = true;
         dev->recording_sb->has_ps_cb_reg[dst] = true;
         dev->recording_sb->ps_cb[dst][0] = dev->recording_sb->ps_cb[dst][1] =
            dev->recording_sb->ps_cb[dst][2] = dev->recording_sb->ps_cb[dst][3] = v;
      } else {
         dev->ps_cb[dst][0] = dev->ps_cb[dst][1] = dev->ps_cb[dst][2] = dev->ps_cb[dst][3] = v;
         dev->ps_cb_dirty = true;
      }
   }
   return S_OK;
}

/* ---- Streams & Draws ---- */

static HRESULT APIENTRY
D3D9SetStreamSource(HANDLE hDevice, const D3DDDIARG_SETSTREAMSOURCE *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || pData->Stream >= D3D9_MAX_STREAMS) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      if (!dev->recording_sb->has_stream[pData->Stream])
         dev->recording_sb->streams[pData->Stream] = dev->streams[pData->Stream];
      dev->recording_sb->has_stream[pData->Stream] = true;
      dev->recording_sb->streams[pData->Stream].vb = (D3D9Resource *)pData->hVertexBuffer;
      dev->recording_sb->streams[pData->Stream].um_ptr = NULL;
      dev->recording_sb->streams[pData->Stream].offset = pData->Offset;
      dev->recording_sb->streams[pData->Stream].stride = pData->Stride;
      return S_OK;
   }
   dev->streams[pData->Stream].vb = (D3D9Resource *)pData->hVertexBuffer;
   dev->streams[pData->Stream].um_ptr = NULL;
   dev->streams[pData->Stream].offset = pData->Offset;
   dev->streams[pData->Stream].stride = pData->Stride;
   dev->velems_dirty = true;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetStreamSourceUm(HANDLE hDevice, const D3DDDIARG_SETSTREAMSOURCEUM *pData, const VOID *pUMBuffer)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || pData->Stream >= D3D9_MAX_STREAMS) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   dev->streams[pData->Stream].vb = NULL;
   dev->streams[pData->Stream].um_ptr = pUMBuffer;
   dev->streams[pData->Stream].offset = 0;
   dev->streams[pData->Stream].stride = pData->Stride;
   dev->velems_dirty = true;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetStreamSourceFreq(HANDLE hDevice, const D3DDDIARG_SETSTREAMSOURCEFREQ *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || pData->Stream >= D3D9_MAX_STREAMS) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      if (!dev->recording_sb->has_stream[pData->Stream])
         dev->recording_sb->streams[pData->Stream] = dev->streams[pData->Stream];
      dev->recording_sb->has_stream[pData->Stream] = true;
      dev->recording_sb->streams[pData->Stream].freq = pData->Divider;
      return S_OK;
   }
   dev->streams[pData->Stream].freq = pData->Divider;
   dev->velems_dirty = true;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetIndices(HANDLE hDevice, const D3DDDIARG_SETINDICES *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   if (dev->recording_sb) {
      dev->recording_sb->has_ib = true;
      dev->recording_sb->ib = (D3D9Resource *)pData->hIndexBuffer;
      dev->recording_sb->ib_stride = pData->Stride ? pData->Stride : 2u;
      return S_OK;
   }
   dev->ib = (D3D9Resource *)pData->hIndexBuffer;
   dev->ib_um_ptr = NULL;
   dev->ib_stride = pData->Stride ? pData->Stride : 2u;
   return S_OK;
}

static HRESULT APIENTRY
D3D9SetIndicesUm(HANDLE hDevice, UINT IndexSize, const VOID *pUMBuffer)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   dev->ib = NULL;
   dev->ib_um_ptr = pUMBuffer;
   dev->ib_stride = IndexSize ? IndexSize : 2u;
   return S_OK;
}

static HRESULT APIENTRY
D3D9DrawPrimitive(HANDLE hDevice, const D3DDDIARG_DRAWPRIMITIVE *pData, const UINT *pFlagBuffer)
{
   (void)pFlagBuffer;
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || pData->PrimitiveCount == 0) return S_OK;
   D3D9DevLock guard(&dev->dev_lock);

   UINT vcount = 0;
   enum mesa_prim prim = D3D9PrimToPipe(pData->PrimitiveType, pData->PrimitiveCount, &vcount);
   if (vcount == 0) return S_OK;

   D3D9ShaderObj *vs = NULL, *ps = NULL;
   D3D9ResolveActiveShaders(dev, &vs, &ps);
   D3D9SyncPipelineState(dev, vs, ps);

   struct pipe_resource *tmp_vbs[D3D9_MAX_STREAMS] = {};
   UINT n_tmp = 0;
   UINT min_bytes = (pData->VStart + vcount) * (dev->streams[0].stride ? dev->streams[0].stride : 32u);
   D3D9PrepareVertexState(dev, vs, min_bytes, tmp_vbs, &n_tmp);

   util_draw_arrays(dev->pipe, prim, pData->VStart, vcount);

   for (UINT i = 0; i < n_tmp; ++i)
      pipe_resource_reference(&tmp_vbs[i], NULL);
   return S_OK;
}

static HRESULT APIENTRY
D3D9DrawPrimitive2(HANDLE hDevice, const D3DDDIARG_DRAWPRIMITIVE2 *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || pData->PrimitiveCount == 0) return S_OK;
   D3D9DevLock guard(&dev->dev_lock);
   UINT stride = dev->streams[0].stride ? dev->streams[0].stride : 1u;
   D3DDDIARG_DRAWPRIMITIVE dp = { pData->PrimitiveType, pData->FirstVertexOffset / stride, pData->PrimitiveCount };
   return D3D9DrawPrimitive(hDevice, &dp, NULL);
}

static HRESULT APIENTRY
D3D9DrawIndexedPrimitive(HANDLE hDevice, const D3DDDIARG_DRAWINDEXEDPRIMITIVE *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || pData->PrimitiveCount == 0) return S_OK;
   D3D9DevLock guard(&dev->dev_lock);

   UINT icount = 0;
   enum mesa_prim prim = D3D9PrimToPipe(pData->PrimitiveType, pData->PrimitiveCount, &icount);
   if (icount == 0) return S_OK;

   D3D9ShaderObj *vs = NULL, *ps = NULL;
   D3D9ResolveActiveShaders(dev, &vs, &ps);
   D3D9SyncPipelineState(dev, vs, ps);

   struct pipe_resource *tmp_vbs[D3D9_MAX_STREAMS] = {};
   UINT n_tmp = 0;
   UINT max_v = pData->MinIndex + pData->NumVertices + (pData->BaseVertexIndex > 0 ? (UINT)pData->BaseVertexIndex : 0u);
   UINT min_bytes = max_v * (dev->streams[0].stride ? dev->streams[0].stride : 32u);
   D3D9PrepareVertexState(dev, vs, min_bytes, tmp_vbs, &n_tmp);

   struct pipe_resource *tmp_ib = NULL;
   struct pipe_resource *ib_res = NULL;
   UINT isize = (dev->ib_stride == 4u) ? 4u : 2u;

   const void *ib_cpu = dev->ib_um_ptr;
   UINT ib_avail = (pData->StartIndex + icount) * isize;
   if (!ib_cpu && dev->ib && dev->ib->has_sysmem && dev->ib->sys_mem && dev->ib->sys_mem[0]) {
      ib_cpu = dev->ib->sys_mem[0];
      if (dev->ib->width < ib_avail) ib_avail = dev->ib->width;
   }

   if (ib_cpu && ib_avail > 0) {
      tmp_ib = pipe_buffer_create_with_data(dev->pipe, PIPE_BIND_INDEX_BUFFER,
                                            PIPE_USAGE_STREAM, ib_avail, ib_cpu);
      ib_res = tmp_ib;
   } else if (dev->ib && dev->ib->resource) {
      ib_res = dev->ib->resource;
   }

   if (ib_res) {
      struct pipe_draw_info info;
      struct pipe_draw_start_count_bias draw;
      util_draw_init_info(&info);
      info.index_size = isize;
      info.mode = prim;
      info.index.resource = ib_res;
      UINT freq0 = dev->streams[0].freq;
      if (freq0 & 0x40000000u /* D3DSTREAMSOURCE_INDEXEDDATA */) {
         UINT ic = freq0 & 0x3FFFFFFFu;
         info.instance_count = ic ? ic : 1u;
      }
      draw.start = pData->StartIndex;
      draw.count = icount;
      draw.index_bias = pData->BaseVertexIndex;
      dev->pipe->draw_vbo(dev->pipe, &info, 0, NULL, &draw, 1);
   }

   if (tmp_ib) pipe_resource_reference(&tmp_ib, NULL);
   for (UINT i = 0; i < n_tmp; ++i)
      pipe_resource_reference(&tmp_vbs[i], NULL);
   return S_OK;
}

static HRESULT APIENTRY
D3D9DrawIndexedPrimitive2(HANDLE hDevice, const D3DDDIARG_DRAWINDEXEDPRIMITIVE2 *pData,
                          UINT dwIndicesSize, const VOID *pIndexBuffer, const UINT *pFlagBuffer)
{
   (void)pFlagBuffer;
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || pData->PrimitiveCount == 0) return S_OK;
   D3D9DevLock guard(&dev->dev_lock);
   UINT vstride = dev->streams[0].stride ? dev->streams[0].stride : 1u;
   UINT isize = (dwIndicesSize == 4u) ? 4u : (dev->ib_stride == 4u ? 4u : 2u);
   const void *saved_um = dev->ib_um_ptr;
   UINT saved_stride = dev->ib_stride;
   if (pIndexBuffer) {
      dev->ib_um_ptr = pIndexBuffer;
      dev->ib_stride = isize;
   }
   D3DDDIARG_DRAWINDEXEDPRIMITIVE dip = {};
   dip.PrimitiveType = pData->PrimitiveType;
   dip.BaseVertexIndex = pData->BaseVertexOffset / (INT)vstride;
   dip.MinIndex = pData->MinIndex;
   dip.NumVertices = pData->NumVertices;
   dip.StartIndex = pData->StartIndexOffset / isize;
   dip.PrimitiveCount = pData->PrimitiveCount;
   HRESULT hr = D3D9DrawIndexedPrimitive(hDevice, &dip);
   if (pIndexBuffer) {
      dev->ib_um_ptr = saved_um;
      dev->ib_stride = saved_stride;
   }
   return hr;
}

/* ---- Queries ---- */

static HRESULT APIENTRY
D3D9CreateQuery(HANDLE hDevice, D3DDDIARG_CREATEQUERY *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Query *q = (D3D9Query *)calloc(1, sizeof(*q));
   if (!q) return E_OUTOFMEMORY;
   q->type = pData->QueryType;
   if (q->type == D3DDDIQUERYTYPE_OCCLUSION)
      q->pq = dev->pipe->create_query(dev->pipe, PIPE_QUERY_OCCLUSION_COUNTER, 0);
   pData->hQuery = (HANDLE)q;
   return S_OK;
}

static HRESULT APIENTRY
D3D9DestroyQuery(HANDLE hDevice, HANDLE hQuery)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   D3D9Query *q = (D3D9Query *)hQuery;
   if (!dev || !q) return S_OK;
   D3D9DevLock guard(&dev->dev_lock);
   if (q->pq) dev->pipe->destroy_query(dev->pipe, q->pq);
   if (q->fence) dev->pipe->screen->fence_reference(dev->pipe->screen, &q->fence, NULL);
   free(q);
   return S_OK;
}

static HRESULT APIENTRY
D3D9IssueQuery(HANDLE hDevice, const D3DDDIARG_ISSUEQUERY *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pData->hQuery) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Query *q = (D3D9Query *)pData->hQuery;
   if (q->type == D3DDDIQUERYTYPE_EVENT && pData->Flags.End) {
      if (q->fence) dev->pipe->screen->fence_reference(dev->pipe->screen, &q->fence, NULL);
      dev->pipe->flush(dev->pipe, &q->fence, 0);
      mali_drm_flush_wddm_batch();
      q->issued = true;
   } else if (q->pq) {
      if (pData->Flags.Begin) dev->pipe->begin_query(dev->pipe, q->pq);
      if (pData->Flags.End) { dev->pipe->end_query(dev->pipe, q->pq); q->issued = true; }
   } else {
      q->issued = true;
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9GetQueryData(HANDLE hDevice, const D3DDDIARG_GETQUERYDATA *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pData->hQuery || !pData->pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Query *q = (D3D9Query *)pData->hQuery;
   switch (q->type) {
   case D3DDDIQUERYTYPE_EVENT:
      if (q->fence) {
         bool done = dev->pipe->screen->fence_finish(dev->pipe->screen, dev->pipe, q->fence, 0);
         if (!done) return S_FALSE;
         dev->pipe->screen->fence_reference(dev->pipe->screen, &q->fence, NULL);
      }
      *(BOOL *)pData->pData = TRUE;
      return S_OK;
   case D3DDDIQUERYTYPE_OCCLUSION:
      if (q->pq) {
         union pipe_query_result r = {};
         if (!dev->pipe->get_query_result(dev->pipe, q->pq, false, &r))
            return S_FALSE;
         *(DWORD *)pData->pData = (DWORD)r.u64;
      } else {
         *(DWORD *)pData->pData = 0;
      }
      return S_OK;
   case D3DDDIQUERYTYPE_TIMESTAMP: {
      LARGE_INTEGER pc = {};
      QueryPerformanceCounter(&pc);
      *(UINT64 *)pData->pData = (UINT64)pc.QuadPart;
      return S_OK;
   }
   case D3DDDIQUERYTYPE_TIMESTAMPFREQ: {
      LARGE_INTEGER pf = {};
      QueryPerformanceFrequency(&pf);
      *(UINT64 *)pData->pData = (UINT64)pf.QuadPart;
      return S_OK;
   }
   case D3DDDIQUERYTYPE_TIMESTAMPDISJOINT:
      *(BOOL *)pData->pData = FALSE;
      return S_OK;
   default:
      return S_OK;
   }
}

/* ---- Misc required D3D9 device functions ---- */

static HRESULT APIENTRY D3D9Flush(HANDLE hDevice)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (dev) {
      D3D9DevLock guard(&dev->dev_lock);
      D3D9FlushPendingReleases(dev, false);
   }
   return S_OK;
}

static HRESULT APIENTRY D3D9Flush1(HANDLE hDevice, UINT FlushFlags)
{
   (void)FlushFlags;
   return D3D9Flush(hDevice);
}

static HRESULT APIENTRY D3D9ResolveSharedResource(HANDLE hDevice, const D3DDDIARG_RESOLVESHAREDRESOURCE *pData)
{
   (void)pData;
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (dev && dev->pipe) {
      D3D9DevLock guard(&dev->dev_lock);
      dev->pipe->flush(dev->pipe, NULL, 0);
      mali_drm_flush_wddm_batch();
   }
   return S_OK;
}

static HRESULT APIENTRY D3D9ValidateDevice(HANDLE hDevice, D3DDDIARG_VALIDATETEXTURESTAGESTATE *pData)
{
   (void)hDevice;
   if (pData) pData->NumPasses = 1;
   return S_OK;
}

static HRESULT APIENTRY D3D9UpdateWInfo(HANDLE hDevice, const D3DDDIARG_WINFO *pData) { (void)hDevice; (void)pData; return S_OK; }

/* ---- Real D3D9 StateBlocks (BEGIN / END / CREATE / CAPTURE / EXECUTE / DELETE) ---- */

static bool
D3D9StateBlockOwned(D3D9Device *dev, D3D9StateBlock *target)
{
   if (!target) return false;
   for (D3D9StateBlock *sb = dev->sb_list; sb; sb = sb->next)
      if (sb == target) return true;
   return false;
}

static void
D3D9StateBlockCaptureType(D3D9Device *dev, D3D9StateBlock *sb, D3DSTATEBLOCKTYPE type)
{
   bool all = (type == D3DSBT_ALL);
   bool pix = (type == D3DSBT_ALL || type == D3DSBT_PIXELSTATE);
   bool vtx = (type == D3DSBT_ALL || type == D3DSBT_VERTEXSTATE);

   if (all || pix || vtx) {
      for (UINT i = 0; i < D3D9_MAX_RS; ++i) {
         sb->has_rs[i] = true;
         sb->rs[i] = dev->rs[i];
      }
   }
   if (pix) {
      for (UINT i = 0; i < D3D9_MAX_SAMPLERS; ++i) {
         sb->has_samp[i] = true;
         sb->samp[i] = dev->samp[i];
      }
      for (UINT s = 0; s < 8; ++s) {
         for (UINT t = 0; t < 36; ++t) {
            sb->has_tss[s][t] = true;
            sb->tss[s][t] = dev->tss[s][t];
         }
      }
      sb->has_ps = true;
      sb->ps = dev->ps;
      sb->has_ps_cb = true;
      for (UINT i = 0; i < D3D9_CB_TOTAL_VEC4; ++i)
         sb->has_ps_cb_reg[i] = true;
      memcpy(sb->ps_cb, dev->ps_cb, sizeof(dev->ps_cb));
   }
   if (vtx) {
      for (UINT i = 0; i < D3D9_MAX_VS_SAMPLERS; ++i) {
         sb->has_vs_samp[i] = true;
         sb->vs_samp[i] = dev->vs_samp[i];
      }
      sb->has_vs = true;
      sb->vs = dev->vs;
      sb->has_vdecl = true;
      sb->vdecl = dev->vdecl;
      sb->has_vs_cb = true;
      for (UINT i = 0; i < D3D9_CB_TOTAL_VEC4; ++i)
         sb->has_vs_cb_reg[i] = true;
      memcpy(sb->vs_cb, dev->vs_cb, sizeof(dev->vs_cb));
   }
   if (all) {
      for (UINT i = 0; i < D3D9_MAX_SAMPLERS; ++i) {
         sb->has_tex[i] = true;
         sb->tex[i] = dev->tex[i];
      }
      for (UINT i = 0; i < D3D9_MAX_VS_SAMPLERS; ++i) {
         sb->has_vs_tex[i] = true;
         sb->vs_tex[i] = dev->vs_tex[i];
      }
      for (UINT i = 0; i < D3D9_MAX_STREAMS; ++i) {
         sb->has_stream[i] = true;
         sb->streams[i] = dev->streams[i];
         sb->streams[i].um_ptr = NULL;
      }
      sb->has_ib = true;
      sb->ib = dev->ib;
      sb->ib_stride = dev->ib_stride;
      sb->has_vp = true;
      sb->vp = dev->vp;
      sb->has_zrange = true;
      sb->zrange = dev->zrange;
      sb->has_scissor = true;
      sb->scissor = dev->scissor;
      sb->has_mat = true;
      memcpy(sb->mat_world, dev->mat_world, 64);
      memcpy(sb->mat_view, dev->mat_view, 64);
      memcpy(sb->mat_proj, dev->mat_proj, 64);
   }
}

static void
D3D9StateBlockRecapture(D3D9Device *dev, D3D9StateBlock *sb)
{
   for (UINT i = 0; i < D3D9_MAX_RS; ++i)
      if (sb->has_rs[i]) sb->rs[i] = dev->rs[i];
   for (UINT i = 0; i < D3D9_MAX_SAMPLERS; ++i) {
      if (sb->has_samp[i]) sb->samp[i] = dev->samp[i];
      if (sb->has_tex[i]) sb->tex[i] = dev->tex[i];
   }
   for (UINT i = 0; i < D3D9_MAX_VS_SAMPLERS; ++i) {
      if (sb->has_vs_samp[i]) sb->vs_samp[i] = dev->vs_samp[i];
      if (sb->has_vs_tex[i]) sb->vs_tex[i] = dev->vs_tex[i];
   }
   for (UINT s = 0; s < 8; ++s)
      for (UINT t = 0; t < 36; ++t)
         if (sb->has_tss[s][t]) sb->tss[s][t] = dev->tss[s][t];
   if (sb->has_vs) sb->vs = dev->vs;
   if (sb->has_ps) sb->ps = dev->ps;
   if (sb->has_vdecl) sb->vdecl = dev->vdecl;
   for (UINT i = 0; i < D3D9_MAX_STREAMS; ++i) {
      if (sb->has_stream[i]) {
         sb->streams[i] = dev->streams[i];
         sb->streams[i].um_ptr = NULL;
      }
   }
   if (sb->has_ib) { sb->ib = dev->ib; sb->ib_stride = dev->ib_stride; }
   if (sb->has_vp) sb->vp = dev->vp;
   if (sb->has_zrange) sb->zrange = dev->zrange;
   if (sb->has_scissor) sb->scissor = dev->scissor;
   if (sb->has_vs_cb) {
      for (UINT i = 0; i < D3D9_CB_TOTAL_VEC4; ++i)
         if (sb->has_vs_cb_reg[i]) memcpy(sb->vs_cb[i], dev->vs_cb[i], 16);
   }
   if (sb->has_ps_cb) {
      for (UINT i = 0; i < D3D9_CB_TOTAL_VEC4; ++i)
         if (sb->has_ps_cb_reg[i]) memcpy(sb->ps_cb[i], dev->ps_cb[i], 16);
   }
   if (sb->has_mat) {
      memcpy(sb->mat_world, dev->mat_world, 64);
      memcpy(sb->mat_view, dev->mat_view, 64);
      memcpy(sb->mat_proj, dev->mat_proj, 64);
   }
}

static void
D3D9StateBlockApply(D3D9Device *dev, const D3D9StateBlock *sb)
{
   bool any_rs = false;
   for (UINT i = 0; i < D3D9_MAX_RS; ++i) {
      if (sb->has_rs[i]) {
         dev->rs[i] = sb->rs[i];
         any_rs = true;
      }
   }
   if (any_rs) {
      dev->blend_dirty = true;
      dev->dsa_dirty = true;
      dev->rast_dirty = true;
      dev->fb_dirty = true;
      if (sb->has_rs[D3DDDIRS_TEXTUREFACTOR]) {
         D3D9UnpackColor(dev->rs[D3DDDIRS_TEXTUREFACTOR], dev->ps_cb[D3D9_CB_AUX_BASE + 1]);
         dev->ps_cb_dirty = true;
      }
   }
   for (UINT i = 0; i < D3D9_MAX_SAMPLERS; ++i) {
      if (sb->has_samp[i]) { dev->samp[i] = sb->samp[i]; dev->samp_dirty = true; dev->tex_dirty = true; }
      if (sb->has_tex[i]) { dev->tex[i] = sb->tex[i]; dev->tex_dirty = true; }
   }
   for (UINT i = 0; i < D3D9_MAX_VS_SAMPLERS; ++i) {
      if (sb->has_vs_samp[i]) { dev->vs_samp[i] = sb->vs_samp[i]; dev->vs_samp_dirty = true; dev->vs_tex_dirty = true; }
      if (sb->has_vs_tex[i]) { dev->vs_tex[i] = sb->vs_tex[i]; dev->vs_tex_dirty = true; }
   }
   for (UINT s = 0; s < 8; ++s) {
      for (UINT t = 0; t < 36; ++t) {
         if (sb->has_tss[s][t]) {
            dev->tss[s][t] = sb->tss[s][t];
            if (s < D3D9_FFP_PS_MAX_STAGES && t == D3DDDITSS_CONSTANT) {
               D3D9UnpackColor(dev->tss[s][t], dev->ps_cb[D3D9_CB_AUX_BASE + 2 + s]);
               dev->ps_cb_dirty = true;
            }
         }
      }
   }
   if (sb->has_vs) { dev->vs = sb->vs; dev->velems_dirty = true; }
   if (sb->has_ps) { dev->ps = sb->ps; }
   if (sb->has_vdecl) { dev->vdecl = sb->vdecl; dev->velems_dirty = true; }
   for (UINT i = 0; i < D3D9_MAX_STREAMS; ++i) {
      if (sb->has_stream[i]) {
         dev->streams[i] = sb->streams[i];
         dev->velems_dirty = true;
      }
   }
   if (sb->has_ib) { dev->ib = sb->ib; dev->ib_um_ptr = NULL; dev->ib_stride = sb->ib_stride; }
   if (sb->has_vp) { dev->vp = sb->vp; dev->vp_dirty = true; }
   if (sb->has_zrange) { dev->zrange = sb->zrange; dev->vp_dirty = true; }
   if (sb->has_scissor) { dev->scissor = sb->scissor; dev->scissor_dirty = true; }
   if (sb->has_vs_cb) {
      for (UINT i = 0; i < D3D9_CB_TOTAL_VEC4; ++i)
         if (sb->has_vs_cb_reg[i]) memcpy(dev->vs_cb[i], sb->vs_cb[i], 16);
      dev->vs_cb_dirty = true;
   }
   if (sb->has_ps_cb) {
      for (UINT i = 0; i < D3D9_CB_TOTAL_VEC4; ++i)
         if (sb->has_ps_cb_reg[i]) memcpy(dev->ps_cb[i], sb->ps_cb[i], 16);
      dev->ps_cb_dirty = true;
   }
   if (sb->has_mat) {
      memcpy(dev->mat_world, sb->mat_world, 64);
      memcpy(dev->mat_view, sb->mat_view, 64);
      memcpy(dev->mat_proj, sb->mat_proj, 64);
      dev->mat_dirty = true;
   }
}

static HRESULT APIENTRY
D3D9StateSet(HANDLE hDevice, D3DDDIARG_STATESET *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);

   switch (pData->Operation) {
   case D3D9_STATESET_BEGIN: {
      D3D9StateBlock *sb = (D3D9StateBlock *)calloc(1, sizeof(*sb));
      if (!sb) return E_OUTOFMEMORY;
      sb->type = pData->StateBlockType;
      sb->next = dev->sb_list;
      if (dev->sb_list) dev->sb_list->prev = sb;
      dev->sb_list = sb;
      dev->recording_sb = sb;
      pData->hStateSet = (HANDLE)sb;
      return S_OK;
   }
   case D3D9_STATESET_END: {
      if (dev->recording_sb) {
         pData->hStateSet = (HANDLE)dev->recording_sb;
         dev->recording_sb = NULL;
      }
      return S_OK;
   }
   case D3D9_STATESET_CREATE: {
      D3D9StateBlock *sb = (D3D9StateBlock *)calloc(1, sizeof(*sb));
      if (!sb) return E_OUTOFMEMORY;
      sb->type = pData->StateBlockType;
      sb->next = dev->sb_list;
      if (dev->sb_list) dev->sb_list->prev = sb;
      dev->sb_list = sb;
      D3D9StateBlockCaptureType(dev, sb, pData->StateBlockType);
      pData->hStateSet = (HANDLE)sb;
      return S_OK;
   }
   case D3D9_STATESET_CAPTURE: {
      D3D9StateBlock *sb = (D3D9StateBlock *)pData->hStateSet;
      if (D3D9StateBlockOwned(dev, sb))
         D3D9StateBlockRecapture(dev, sb);
      return S_OK;
   }
   case D3D9_STATESET_EXECUTE: {
      D3D9StateBlock *sb = (D3D9StateBlock *)pData->hStateSet;
      if (D3D9StateBlockOwned(dev, sb))
         D3D9StateBlockApply(dev, sb);
      return S_OK;
   }
   case D3D9_STATESET_DELETE: {
      D3D9StateBlock *sb = (D3D9StateBlock *)pData->hStateSet;
      if (D3D9StateBlockOwned(dev, sb)) {
         if (dev->recording_sb == sb) dev->recording_sb = NULL;
         if (sb->prev) sb->prev->next = sb->next;
         else dev->sb_list = sb->next;
         if (sb->next) sb->next->prev = sb->prev;
         free(sb);
      }
      return S_OK;
   }
   default:
      return S_OK;
   }
}

static HRESULT APIENTRY D3D9SetPriority(HANDLE hDevice, const D3DDDIARG_SETPRIORITY *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9UpdatePalette(HANDLE hDevice, const D3DDDIARG_UPDATEPALETTE *pData, const PALETTEENTRY *pEntries) { (void)hDevice; (void)pData; (void)pEntries; return S_OK; }
static HRESULT APIENTRY D3D9SetPalette(HANDLE hDevice, const D3DDDIARG_SETPALETTE *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9SetMaterial(HANDLE hDevice, const D3DDDIARG_SETMATERIAL *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9SetLight(HANDLE hDevice, const D3DDDIARG_SETLIGHT *pData, const D3DDDI_LIGHT *pLight) { (void)hDevice; (void)pData; (void)pLight; return S_OK; }
static HRESULT APIENTRY D3D9CreateLight(HANDLE hDevice, const D3DDDIARG_CREATELIGHT *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9DestroyLight(HANDLE hDevice, const D3DDDIARG_DESTROYLIGHT *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9SetClipPlane(HANDLE hDevice, const D3DDDIARG_SETCLIPPLANE *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9GetInfo(HANDLE hDevice, UINT DevInfoID, VOID *pDevInfoStruct, UINT DevInfoSize) { (void)hDevice; (void)DevInfoID; if (pDevInfoStruct && DevInfoSize) memset(pDevInfoStruct, 0, DevInfoSize); return S_OK; }
static HRESULT APIENTRY D3D9SetDisplayMode(HANDLE hDevice, const D3DDDIARG_SETDISPLAYMODE *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9DrawRectPatch(HANDLE hDevice, const D3DDDIARG_DRAWRECTPATCH *pData, const D3DDDIRECTPATCH_INFO *pInfo, const FLOAT *pSegs) { (void)hDevice; (void)pData; (void)pInfo; (void)pSegs; return S_OK; }
static HRESULT APIENTRY D3D9DrawTriPatch(HANDLE hDevice, const D3DDDIARG_DRAWTRIPATCH *pData, const D3DDDITRIPATCH_INFO *pInfo, const FLOAT *pSegs) { (void)hDevice; (void)pData; (void)pInfo; (void)pSegs; return S_OK; }
static HRESULT APIENTRY D3D9SetConvolutionKernelMono(HANDLE hDevice, const D3DDDIARG_SETCONVOLUTIONKERNELMONO *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9ComposeRects(HANDLE hDevice, const D3DDDIARG_COMPOSERECTS *pData) { (void)hDevice; (void)pData; return S_OK; }

static HRESULT APIENTRY
D3D9DepthFill(HANDLE hDevice, const D3DDDIARG_DEPTHFILL *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Resource *dst = (D3D9Resource *)pData->hResource;
   if (!dst || !dst->resource) return S_OK;

   int w = pData->DstRect.right - pData->DstRect.left;
   int h = pData->DstRect.bottom - pData->DstRect.top;
   if (w <= 0 || h <= 0) return S_OK;

   UINT level = pData->SubResourceIndex % (dst->mip_levels ? dst->mip_levels : 1u);
   UINT layer = pData->SubResourceIndex / (dst->mip_levels ? dst->mip_levels : 1u);
   struct pipe_surface surf = {};
   surf.texture = dst->resource;
   surf.format = dst->resource->format;
   surf.level = level;
   surf.first_layer = layer;
   surf.last_layer = layer;

   double depth = 1.0;
   if (dst->format == D3DDDIFMT_D16 || dst->format == kFmtDF16) {
      depth = (double)(pData->Depth & 0xFFFFu) / 65535.0;
   } else if (dst->format == D3DDDIFMT_D32F_LOCKABLE) {
      float f = 1.0f;
      memcpy(&f, &pData->Depth, 4);
      depth = (double)f;
   } else {
      UINT d24 = (pData->Depth & 0xFF000000u) ? ((pData->Depth >> 8) & 0xFFFFFFu) : (pData->Depth & 0xFFFFFFu);
      depth = (double)d24 / 16777215.0;
   }
   if (depth < 0.0) depth = 0.0;
   if (depth > 1.0) depth = 1.0;

   dev->pipe->clear_depth_stencil(dev->pipe, &surf, PIPE_CLEAR_DEPTH, depth, 0,
                                  (unsigned)pData->DstRect.left, (unsigned)pData->DstRect.top,
                                  (unsigned)w, (unsigned)h, false);
   return S_OK;
}

static HRESULT APIENTRY
D3D9GenerateMipSubLevels(HANDLE hDevice, const D3DDDIARG_GENERATEMIPSUBLEVELS *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Resource *res = (D3D9Resource *)pData->hResource;
   if (!res || !res->resource || res->mip_levels <= 1u) return S_OK;

   UINT layers = res->is_cube ? 6u : 1u;
   unsigned filter = (pData->Filter == D3DDDITEXF_POINT) ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;

   for (UINT layer = 0; layer < layers; ++layer) {
      for (UINT lvl = 1; lvl < res->mip_levels; ++lvl) {
         struct pipe_blit_info bi = {};
         bi.src.resource = res->resource;
         bi.src.level = lvl - 1u;
         bi.src.format = res->resource->format;
         u_box_3d(0, 0, (int)layer,
                  (int)u_minify(res->resource->width0, lvl - 1u),
                  (int)u_minify(res->resource->height0, lvl - 1u),
                  1, &bi.src.box);
         bi.dst.resource = res->resource;
         bi.dst.level = lvl;
         bi.dst.format = res->resource->format;
         u_box_3d(0, 0, (int)layer,
                  (int)u_minify(res->resource->width0, lvl),
                  (int)u_minify(res->resource->height0, lvl),
                  1, &bi.dst.box);
         bi.mask = PIPE_MASK_RGBA;
         bi.filter = filter;
         dev->pipe->blit(dev->pipe, &bi);
      }
   }
   return S_OK;
}
static HRESULT APIENTRY D3D9QueryResourceResidency(HANDLE hDevice, const D3DDDIARG_QUERYRESOURCERESIDENCY *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9Discard(HANDLE hDevice, const D3DDDIARG_DISCARD *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9OfferResources(HANDLE hDevice, const D3DDDIARG_OFFERRESOURCES *pData) { (void)hDevice; (void)pData; return S_OK; }
static HRESULT APIENTRY D3D9ReclaimResources(HANDLE hDevice, const D3DDDIARG_RECLAIMRESOURCES *pData)
{
   (void)hDevice;
   if (pData && pData->pDiscarded) {
      for (UINT i = 0; i < pData->Resources; ++i)
         pData->pDiscarded[i] = FALSE;
   }
   return S_OK;
}
static HRESULT APIENTRY D3D9CheckDirectFlipSupport(HANDLE hDevice, D3DDDIARG_CHECKDIRECTFLIPSUPPORT *pData)
{
   (void)hDevice;
   if (pData) pData->Supported = FALSE;
   return S_OK;
}
#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM1_3)
static VOID APIENTRY D3D9CheckCounterInfo(HANDLE hDevice, D3DDDIARG_COUNTER_INFO *pCounterInfo)
{
   (void)hDevice;
   if (pCounterInfo) memset(pCounterInfo, 0, sizeof(*pCounterInfo));
}
static HRESULT APIENTRY D3D9CheckCounter(HANDLE hDevice, D3DDDIQUERYTYPE Query,
                                         D3DDDI_COUNTER_TYPE *pType, UINT *pActiveCounters,
                                         LPSTR pName, UINT *pNameLength,
                                         LPSTR pUnits, UINT *pUnitsLength,
                                         LPSTR pDesc, UINT *pDescLength)
{
   (void)hDevice; (void)Query; (void)pType; (void)pActiveCounters;
   (void)pName; (void)pNameLength; (void)pUnits; (void)pUnitsLength;
   (void)pDesc; (void)pDescLength;
   return E_NOTIMPL;
}
static HRESULT APIENTRY D3D9CheckPresentDurationSupport(HANDLE hDevice,
                                                        D3DDDIARG_CHECKPRESENTDURATIONSUPPORT *pData)
{
   (void)hDevice;
   if (pData) { pData->ClosestSmallerDuration = 0; pData->ClosestLargerDuration = 0; }
   return S_OK;
}
static HRESULT APIENTRY D3D9SetMarker(HANDLE hDevice) { (void)hDevice; return S_OK; }
static HRESULT APIENTRY D3D9SetMarkerMode(HANDLE hDevice, D3DDDI_MARKERTYPE Type, UINT Flags)
{
   (void)hDevice; (void)Type; (void)Flags;
   return S_OK;
}
#endif
static HRESULT APIENTRY D3D9TrimResidencySet(HANDLE hDevice, D3DDDIARG_TRIMRESIDENCYSET *pData) { (void)hDevice; (void)pData; return S_OK; }
#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_1_2)
static VOID APIENTRY D3D9AcquireResource(HANDLE hDevice, const D3DDDIARG_SYNCTOKEN *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return;
   if (dev->cb.pfnAcquireResourceCb && pData->hSyncToken) {
      D3DDDICB_SYNCTOKEN st = {};
      st.hSyncToken = pData->hSyncToken;
      dev->cb.pfnAcquireResourceCb(dev->hRTDevice, &st);
   }
}
static VOID APIENTRY D3D9ReleaseResource(HANDLE hDevice, const D3DDDIARG_SYNCTOKEN *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData) return;
   {
      D3D9DevLock guard(&dev->dev_lock);
      if (dev->pipe) {
         dev->pipe->flush(dev->pipe, NULL, 0);
         mali_drm_flush_wddm_batch();
      }
   }
#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_1_3)
   if (dev->cb.pfnReleaseResourceCb && pData->hSyncToken) {
      D3DDDICB_SYNCTOKEN st = {};
      st.hSyncToken = pData->hSyncToken;
      dev->cb.pfnReleaseResourceCb(dev->hRTDevice, &st);
   }
#endif
}
#endif
static HRESULT APIENTRY D3D9GetPitch(HANDLE hDevice, D3DDDIARG_GETPITCH *pData)
{
   (void)hDevice;
   if (!pData || !pData->hResource) return E_INVALIDARG;
   D3D9Resource *r = (D3D9Resource *)pData->hResource;
   UINT lvl = pData->SubResourceIndex % (r->mip_levels ? r->mip_levels : 1u);
   pData->Pitch = util_format_get_stride(r->pipe_fmt, u_minify(r->width, lvl));
   return S_OK;
}
static HRESULT APIENTRY D3D9UpdateSubresourceUP(HANDLE hDevice, const D3DDDIARG_UPDATESUBRESOURCEUP *pData)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev || !pData || !pData->hResource || !pData->pSysMemUP) return E_INVALIDARG;
   D3D9DevLock guard(&dev->dev_lock);
   D3D9Resource *r = (D3D9Resource *)pData->hResource;
   if (!r->resource) return S_OK;
   UINT level = pData->SubResourceIndex % r->mip_levels;
   UINT layer = pData->SubResourceIndex / r->mip_levels;
   struct pipe_box box;
   u_box_3d(0, 0, (int)layer,
            (int)u_minify(r->width, level), (int)u_minify(r->height, level), 1, &box);
   if (pData->DstBox.Right > pData->DstBox.Left &&
       pData->DstBox.Bottom > pData->DstBox.Top &&
       pData->DstBox.Back > pData->DstBox.Front) {
      box.x = (int)pData->DstBox.Left;
      box.y = (int)pData->DstBox.Top;
      box.z = (int)pData->DstBox.Front + (int)layer;
      box.width = (int)(pData->DstBox.Right - pData->DstBox.Left);
      box.height = (int)(pData->DstBox.Bottom - pData->DstBox.Top);
      box.depth = (int)(pData->DstBox.Back - pData->DstBox.Front);
   }
   if (r->is_buffer) {
      dev->pipe->buffer_subdata(dev->pipe, r->resource, PIPE_MAP_WRITE, (unsigned)box.x, (unsigned)box.width, pData->pSysMemUP);
   } else {
      dev->pipe->texture_subdata(dev->pipe, r->resource, level, PIPE_MAP_WRITE,
                                 &box, pData->pSysMemUP, pData->RowPitch, pData->DepthPitch);
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9DestroyDevice(HANDLE hDevice)
{
   D3D9Device *dev = (D3D9Device *)hDevice;
   if (!dev) return S_OK;

   EnterCriticalSection(&dev->dev_lock);

   D3D9FlushPendingReleases(dev, true);

   if (dev->pipe) {
      /* Unbind all active shaders, sampler views, CBs, VBs and framebuffer BEFORE
       * deleting shaders/sampler-views or destroying the Panfrost pipe context.
       * Panfrost allocates sampler_view & transfer objects under pipe's ralloc ctx,
       * so any leaked/bound object causes ralloc_free heap corruption (0xC0000374). */
      dev->pipe->bind_vs_state(dev->pipe, NULL);
      dev->pipe->bind_fs_state(dev->pipe, NULL);

      if (dev->bound_fs_views > 0) {
         dev->pipe->set_sampler_views(dev->pipe, MESA_SHADER_FRAGMENT, 0, 0, dev->bound_fs_views, NULL);
         dev->bound_fs_views = 0;
      }
      if (dev->bound_vs_views > 0) {
         dev->pipe->set_sampler_views(dev->pipe, MESA_SHADER_VERTEX, 0, 0, dev->bound_vs_views, NULL);
         dev->bound_vs_views = 0;
      }

      dev->pipe->set_constant_buffer(dev->pipe, MESA_SHADER_VERTEX, 0, NULL);
      dev->pipe->set_constant_buffer(dev->pipe, MESA_SHADER_FRAGMENT, 0, NULL);

      if (dev->cso) {
         struct pipe_framebuffer_state empty_fb = {};
         cso_set_framebuffer(dev->cso, &empty_fb);
         cso_set_vertex_buffers(dev->cso, 0, NULL);
      }

      /* Detach any resources still alive on this device and release all pipe-owned
       * transfers/staging/sampler_views cleanly before pipe->destroy(). */
      while (dev->res_list) {
         D3D9Resource *r = dev->res_list;
         dev->res_list = r->dev_next;
         r->owner_dev = NULL;
         r->dev_prev = NULL;
         r->dev_next = NULL;
         if (r->sv)
            pipe_sampler_view_reference(&r->sv, NULL);
         for (UINT i = 0; i < r->surf_count; ++i) {
            if (r->transfers && r->transfers[i]) {
               if (r->is_buffer) pipe_buffer_unmap(dev->pipe, r->transfers[i]);
               else pipe_texture_unmap(dev->pipe, r->transfers[i]);
               r->transfers[i] = NULL;
            }
            if (r->async_transfers && r->async_transfers[i]) {
               if (r->is_buffer) pipe_buffer_unmap(dev->pipe, r->async_transfers[i]);
               else pipe_texture_unmap(dev->pipe, r->async_transfers[i]);
               r->async_transfers[i] = NULL;
            }
            if (r->staging && r->staging[i])
               pipe_resource_reference(&r->staging[i], NULL);
         }
         while (r->rename_cookies) {
            D3D9RenameCookie *ck = r->rename_cookies;
            r->rename_cookies = ck->next;
            pipe_resource_reference(&ck->new_resource, NULL);
            free(ck);
         }
         r->latest_async_res = NULL;
      }

      while (dev->ffp_vs_list) {
         D3D9FfpVsEntry *e = dev->ffp_vs_list;
         dev->ffp_vs_list = e->next;
         if (e->shader) {
            if (e->shader->pipe_handle)
               dev->pipe->delete_vs_state(dev->pipe, e->shader->pipe_handle);
            free(e->shader);
         }
         free(e);
      }
      while (dev->ffp_ps_list) {
         D3D9FfpPsEntry *e = dev->ffp_ps_list;
         dev->ffp_ps_list = e->next;
         if (e->shader) {
            if (e->shader->pipe_handle)
               dev->pipe->delete_fs_state(dev->pipe, e->shader->pipe_handle);
            free(e->shader);
         }
         free(e);
      }

      dev->pipe->flush(dev->pipe, NULL, 0);
      mali_drm_flush_wddm_batch();
   }

   while (dev->sb_list) {
      D3D9StateBlock *sb = dev->sb_list;
      dev->sb_list = sb->next;
      free(sb);
   }
   dev->recording_sb = NULL;

   pipe_resource_reference(&dev->vs_cb_buf, NULL);
   pipe_resource_reference(&dev->ps_cb_buf, NULL);
   pipe_resource_reference(&dev->null_vb, NULL);
   pipe_resource_reference(&dev->fallback_present_tex, NULL);

   if (dev->hKmtPresentSync)
      mali_drm_close_wddm_sync(dev->hKmtPresentSync);
   if (dev->hPresentSync && dev->cb.pfnDestroySynchronizationObjectCb) {
      D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT d = { dev->hPresentSync };
      dev->cb.pfnDestroySynchronizationObjectCb(dev->hRTDevice, &d);
   }
   if (dev->hPresentDoneSync && dev->cb.pfnDestroySynchronizationObjectCb) {
      D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT d = { dev->hPresentDoneSync };
      dev->cb.pfnDestroySynchronizationObjectCb(dev->hRTDevice, &d);
   }
   if (dev->hPresentDoneEvent)
      CloseHandle(dev->hPresentDoneEvent);
   if (dev->hContext && dev->cb.pfnDestroyContextCb) {
      D3DDDICB_DESTROYCONTEXT d = { dev->hContext };
      dev->cb.pfnDestroyContextCb(dev->hRTDevice, &d);
   }
   if (dev->paging.hPagingQueue && dev->cb.pfnDestroyPagingQueueCb) {
      D3DDDI_DESTROYPAGINGQUEUE d = { dev->paging.hPagingQueue };
      dev->cb.pfnDestroyPagingQueueCb(dev->hRTDevice, &d);
   }

   if (dev->cso) cso_destroy_context(dev->cso);
   if (dev->pipe) dev->pipe->destroy(dev->pipe);

   LeaveCriticalSection(&dev->dev_lock);
   DeleteCriticalSection(&dev->dev_lock);
   free(dev);
   return S_OK;
}

/* ---- Adapter Caps ---- */

static const FORMATOP kD3D9FormatOps[] = {
   { D3DDDIFMT_X8R8G8B8,
     FORMATOP_DISPLAYMODE | FORMATOP_3DACCELERATION | FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE |
     FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET |
     FORMATOP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET | FORMATOP_OFFSCREENPLAIN | FORMATOP_CONVERT_TO_ARGB |
     FORMATOP_MEMBEROFGROUP_ARGB | FORMATOP_SRGBREAD | FORMATOP_SRGBWRITE | FORMATOP_AUTOGENMIPMAP |
     FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_A8R8G8B8,
     FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE |
     FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET |
     FORMATOP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET | FORMATOP_OFFSCREENPLAIN | FORMATOP_CONVERT_TO_ARGB |
     FORMATOP_MEMBEROFGROUP_ARGB | FORMATOP_SRGBREAD | FORMATOP_SRGBWRITE | FORMATOP_AUTOGENMIPMAP |
     FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_A8B8G8R8,
     FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET |
     FORMATOP_SAME_FORMAT_RENDERTARGET | FORMATOP_OFFSCREENPLAIN | FORMATOP_SRGBREAD | FORMATOP_SRGBWRITE, 0, 0, 0 },
   { D3DDDIFMT_X8B8G8R8,
     FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET |
     FORMATOP_OFFSCREENPLAIN | FORMATOP_SRGBREAD | FORMATOP_SRGBWRITE, 0, 0, 0 },
   { D3DDDIFMT_R5G6B5,
     FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET |
     FORMATOP_OFFSCREENPLAIN | FORMATOP_CONVERT_TO_ARGB, 0, 0, 0 },
   { D3DDDIFMT_A1R5G5B5,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_OFFSCREENPLAIN, 0, 0, 0 },
   { D3DDDIFMT_X1R5G5B5,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_OFFSCREENPLAIN, 0, 0, 0 },
   { D3DDDIFMT_A4R4G4B4,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_OFFSCREENPLAIN, 0, 0, 0 },
   { D3DDDIFMT_A2B10G10R10,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_OFFSCREENPLAIN, 0, 0, 0 },
   { D3DDDIFMT_A2R10G10B10,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_OFFSCREENPLAIN, 0, 0, 0 },
   { D3DDDIFMT_A8,
     FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREENPLAIN, 0, 0, 0 },
   { D3DDDIFMT_L8,
     FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREENPLAIN, 0, 0, 0 },
   { D3DDDIFMT_A8L8,
     FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREENPLAIN, 0, 0, 0 },
   { D3DDDIFMT_G16R16,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_A16B16G16R16,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_R16F,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_G16R16F,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_A16B16G16R16F,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_R32F,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_G32R32F,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_A32B32G32R32F,
     FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_VERTEXTEXTURE, 0, 0, 0 },
   { D3DDDIFMT_DXT1, FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_SRGBREAD, 0, 0, 0 },
   { D3DDDIFMT_DXT2, FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_SRGBREAD, 0, 0, 0 },
   { D3DDDIFMT_DXT3, FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_SRGBREAD, 0, 0, 0 },
   { D3DDDIFMT_DXT4, FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_SRGBREAD, 0, 0, 0 },
   { D3DDDIFMT_DXT5, FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_SRGBREAD, 0, 0, 0 },
   { D3DDDIFMT_D16,  FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH, 0, 0, 0 },
   { D3DDDIFMT_D24X8, FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH, 0, 0, 0 },
   { D3DDDIFMT_D24S8, FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH, 0, 0, 0 },
   { D3DDDIFMT_D32F_LOCKABLE, FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH, 0, 0, 0 },
   { D3DDDIFMT_V8U8, FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_BUMPMAP, 0, 0, 0 },
   { D3DDDIFMT_Q8W8V8U8, FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_BUMPMAP, 0, 0, 0 },
   { D3DDDIFMT_V16U16, FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_BUMPMAP, 0, 0, 0 },
   { (D3DDDIFORMAT)MAKEFOURCC('N','U','L','L'), FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET, 0, 0, 0 },
   { (D3DDDIFORMAT)MAKEFOURCC('I','N','T','Z'), FORMATOP_TEXTURE | FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH, 0, 0, 0 },
   { (D3DDDIFORMAT)MAKEFOURCC('D','F','2','4'), FORMATOP_TEXTURE | FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH, 0, 0, 0 },
   { (D3DDDIFORMAT)MAKEFOURCC('D','F','1','6'), FORMATOP_TEXTURE | FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH, 0, 0, 0 },
   { (D3DDDIFORMAT)MAKEFOURCC('A','T','I','1'), FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE, 0, 0, 0 },
   { (D3DDDIFORMAT)MAKEFOURCC('A','T','I','2'), FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE, 0, 0, 0 },
   { D3DDDIFMT_YUY2, FORMATOP_OFFSCREENPLAIN | FORMATOP_CONVERT_TO_ARGB, 0, 0, 0 },
   { D3DDDIFMT_UYVY, FORMATOP_OFFSCREENPLAIN | FORMATOP_CONVERT_TO_ARGB, 0, 0, 0 },
   { (D3DDDIFORMAT)MAKEFOURCC('N','V','1','2'), FORMATOP_OFFSCREENPLAIN | FORMATOP_CONVERT_TO_ARGB, 0, 0, 0 },
};

static const D3DDDIQUERYTYPE kD3D9Queries[] = {
   D3DDDIQUERYTYPE_EVENT,
   D3DDDIQUERYTYPE_OCCLUSION,
   D3DDDIQUERYTYPE_TIMESTAMP,
   D3DDDIQUERYTYPE_TIMESTAMPDISJOINT,
   D3DDDIQUERYTYPE_TIMESTAMPFREQ,
};

static void
FillD3DCaps9(D3DCAPS9 *c)
{
   memset(c, 0, sizeof(*c));
   c->DeviceType = D3DDEVTYPE_HAL;
   c->AdapterOrdinal = 0;
   c->MasterAdapterOrdinal = 0;
   c->AdapterOrdinalInGroup = 0;
   c->NumberOfAdaptersInGroup = 1;
   c->Caps = D3DCAPS_READ_SCANLINE;
   c->Caps2 = D3DCAPS2_CANSHARERESOURCE | D3DCAPS2_CANAUTOGENMIPMAP |
              D3DCAPS2_DYNAMICTEXTURES | D3DCAPS2_FULLSCREENGAMMA;
   c->Caps3 = D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD | D3DCAPS3_COPY_TO_VIDMEM |
              D3DCAPS3_COPY_TO_SYSTEMMEM | D3DCAPS3_LINEAR_TO_SRGB_PRESENTATION;
   c->PresentationIntervals = D3DPRESENT_INTERVAL_DEFAULT | D3DPRESENT_INTERVAL_ONE |
                              D3DPRESENT_INTERVAL_IMMEDIATE;
   c->CursorCaps = D3DCURSORCAPS_COLOR;
   c->DevCaps = D3DDEVCAPS_EXECUTESYSTEMMEMORY | D3DDEVCAPS_EXECUTEVIDEOMEMORY |
                D3DDEVCAPS_TLVERTEXSYSTEMMEMORY | D3DDEVCAPS_TLVERTEXVIDEOMEMORY |
                D3DDEVCAPS_TEXTUREVIDEOMEMORY | D3DDEVCAPS_DRAWPRIMTLVERTEX |
                D3DDEVCAPS_CANRENDERAFTERFLIP | D3DDEVCAPS_TEXTURENONLOCALVIDMEM |
                D3DDEVCAPS_DRAWPRIMITIVES2 | D3DDEVCAPS_DRAWPRIMITIVES2EX |
                D3DDEVCAPS_HWTRANSFORMANDLIGHT | D3DDEVCAPS_CANBLTSYSTONONLOCAL |
                D3DDEVCAPS_HWRASTERIZATION | D3DDEVCAPS_PUREDEVICE;
   c->PrimitiveMiscCaps = D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW |
                          D3DPMISCCAPS_CULLCCW | D3DPMISCCAPS_COLORWRITEENABLE |
                          D3DPMISCCAPS_CLIPTLVERTS | D3DPMISCCAPS_TSSARGTEMP |
                          D3DPMISCCAPS_BLENDOP | 0x00002000u /* D3DPMISCCAPS_FOGINFVF (required by d3d9.dll SM 2/3 validator) */ |
                          D3DPMISCCAPS_INDEPENDENTWRITEMASKS |
                          D3DPMISCCAPS_PERSTAGECONSTANT | D3DPMISCCAPS_SEPARATEALPHABLEND |
                          D3DPMISCCAPS_MRTINDEPENDENTBITDEPTHS | D3DPMISCCAPS_MRTPOSTPIXELSHADERBLENDING;
   c->RasterCaps = D3DPRASTERCAPS_DITHER | D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_FOGVERTEX |
                   D3DPRASTERCAPS_FOGTABLE | D3DPRASTERCAPS_MIPMAPLODBIAS | D3DPRASTERCAPS_ANISOTROPY |
                   D3DPRASTERCAPS_COLORPERSPECTIVE | D3DPRASTERCAPS_SCISSORTEST |
                   D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS | D3DPRASTERCAPS_DEPTHBIAS;
   c->ZCmpCaps = D3DPCMPCAPS_NEVER | D3DPCMPCAPS_LESS | D3DPCMPCAPS_EQUAL | D3DPCMPCAPS_LESSEQUAL |
                 D3DPCMPCAPS_GREATER | D3DPCMPCAPS_NOTEQUAL | D3DPCMPCAPS_GREATEREQUAL | D3DPCMPCAPS_ALWAYS;
   c->SrcBlendCaps = D3DPBLENDCAPS_ZERO | D3DPBLENDCAPS_ONE | D3DPBLENDCAPS_SRCCOLOR | D3DPBLENDCAPS_INVSRCCOLOR |
                     D3DPBLENDCAPS_SRCALPHA | D3DPBLENDCAPS_INVSRCALPHA | D3DPBLENDCAPS_DESTALPHA |
                     D3DPBLENDCAPS_INVDESTALPHA | D3DPBLENDCAPS_DESTCOLOR | D3DPBLENDCAPS_INVDESTCOLOR |
                     D3DPBLENDCAPS_SRCALPHASAT | D3DPBLENDCAPS_BOTHSRCALPHA | D3DPBLENDCAPS_BOTHINVSRCALPHA |
                     D3DPBLENDCAPS_BLENDFACTOR;
   c->DestBlendCaps = c->SrcBlendCaps;
   c->AlphaCmpCaps = c->ZCmpCaps;
   c->ShadeCaps = D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB |
                  D3DPSHADECAPS_ALPHAGOURAUDBLEND | D3DPSHADECAPS_FOGGOURAUD;
   /* Note: NO D3DPTEXTURECAPS_POW2 / SQUAREONLY -> full NPOT support! */
   c->TextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA | D3DPTEXTURECAPS_TEXREPEATNOTSCALEDBYSIZE |
                    D3DPTEXTURECAPS_ALPHAPALETTE | D3DPTEXTURECAPS_PROJECTED | D3DPTEXTURECAPS_CUBEMAP |
                    D3DPTEXTURECAPS_VOLUMEMAP | D3DPTEXTURECAPS_MIPMAP | D3DPTEXTURECAPS_MIPVOLUMEMAP |
                    D3DPTEXTURECAPS_MIPCUBEMAP;
   c->TextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MINFANISOTROPIC |
                          D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR |
                          D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR | D3DPTFILTERCAPS_MAGFANISOTROPIC;
   c->CubeTextureFilterCaps = c->TextureFilterCaps;
   c->VolumeTextureFilterCaps = c->TextureFilterCaps;
   c->TextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR | D3DPTADDRESSCAPS_CLAMP |
                           D3DPTADDRESSCAPS_BORDER | D3DPTADDRESSCAPS_INDEPENDENTUV | D3DPTADDRESSCAPS_MIRRORONCE;
   c->VolumeTextureAddressCaps = c->TextureAddressCaps;
   c->LineCaps = D3DLINECAPS_TEXTURE | D3DLINECAPS_ZTEST | D3DLINECAPS_BLEND | D3DLINECAPS_ALPHACMP | D3DLINECAPS_FOG;
   c->MaxTextureWidth = 8192;
   c->MaxTextureHeight = 8192;
   c->MaxVolumeExtent = 2048;
   c->MaxTextureRepeat = 8192;
   c->MaxTextureAspectRatio = 8192;
   c->MaxAnisotropy = 16;
   c->MaxVertexW = 1e10f;
   c->GuardBandLeft = -32768.0f;
   c->GuardBandTop = -32768.0f;
   c->GuardBandRight = 32768.0f;
   c->GuardBandBottom = 32768.0f;
   c->ExtentsAdjust = 0.0f;
   c->StencilCaps = D3DSTENCILCAPS_KEEP | D3DSTENCILCAPS_ZERO | D3DSTENCILCAPS_REPLACE |
                    D3DSTENCILCAPS_INCRSAT | D3DSTENCILCAPS_DECRSAT | D3DSTENCILCAPS_INVERT |
                    D3DSTENCILCAPS_INCR | D3DSTENCILCAPS_DECR | D3DSTENCILCAPS_TWOSIDED;
   c->FVFCaps = D3DFVFCAPS_PSIZE | (8u & D3DFVFCAPS_TEXCOORDCOUNTMASK);
   c->TextureOpCaps = D3DTEXOPCAPS_DISABLE | D3DTEXOPCAPS_SELECTARG1 | D3DTEXOPCAPS_SELECTARG2 |
                      D3DTEXOPCAPS_MODULATE | D3DTEXOPCAPS_MODULATE2X | D3DTEXOPCAPS_MODULATE4X |
                      D3DTEXOPCAPS_ADD | D3DTEXOPCAPS_ADDSIGNED | D3DTEXOPCAPS_ADDSIGNED2X |
                      D3DTEXOPCAPS_SUBTRACT | D3DTEXOPCAPS_ADDSMOOTH | D3DTEXOPCAPS_BLENDDIFFUSEALPHA |
                      D3DTEXOPCAPS_BLENDTEXTUREALPHA | D3DTEXOPCAPS_BLENDFACTORALPHA |
                      D3DTEXOPCAPS_BLENDTEXTUREALPHAPM | D3DTEXOPCAPS_BLENDCURRENTALPHA |
                      D3DTEXOPCAPS_MODULATEALPHA_ADDCOLOR | D3DTEXOPCAPS_MODULATECOLOR_ADDALPHA |
                      D3DTEXOPCAPS_DOTPRODUCT3 | D3DTEXOPCAPS_MULTIPLYADD | D3DTEXOPCAPS_LERP;
   c->MaxTextureBlendStages = 8;
   c->MaxSimultaneousTextures = 8;
   c->VertexProcessingCaps = D3DVTXPCAPS_TEXGEN | D3DVTXPCAPS_MATERIALSOURCE7 | D3DVTXPCAPS_DIRECTIONALLIGHTS |
                             D3DVTXPCAPS_POSITIONALLIGHTS | D3DVTXPCAPS_LOCALVIEWER | D3DVTXPCAPS_TWEENING;
   c->MaxActiveLights = 8;
   c->MaxUserClipPlanes = 6;
   c->MaxVertexBlendMatrices = 4;
   c->MaxVertexBlendMatrixIndex = 0;
   c->MaxPointSize = 64.0f;
   c->MaxPrimitiveCount = 0x00FFFFFF;
   c->MaxVertexIndex = 0x00FFFFFF;
   c->MaxStreams = D3D9_MAX_STREAMS;
   c->MaxStreamStride = 4096;
   c->VertexShaderVersion = D3DVS_VERSION(3, 0);
   c->MaxVertexShaderConst = D3D9_MAX_CONST_F;
   c->PixelShaderVersion = D3DPS_VERSION(3, 0);
   c->PixelShader1xMaxValue = 65504.0f;
   c->DevCaps2 = D3DDEVCAPS2_STREAMOFFSET | D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES |
                 D3DDEVCAPS2_VERTEXELEMENTSCANSHARESTREAMOFFSET;
   c->MaxNpatchTessellationLevel = 1.0f;
   c->NumSimultaneousRTs = D3D9_MAX_RTS;
   c->StretchRectFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                              D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR;
   c->VS20Caps.Caps = D3DVS20CAPS_PREDICATION;
   c->VS20Caps.DynamicFlowControlDepth = 24;
   c->VS20Caps.NumTemps = 32;
   c->VS20Caps.StaticFlowControlDepth = 4;
   c->PS20Caps.Caps = D3DPS20CAPS_ARBITRARYSWIZZLE | D3DPS20CAPS_GRADIENTINSTRUCTIONS |
                      D3DPS20CAPS_PREDICATION | D3DPS20CAPS_NODEPENDENTREADLIMIT |
                      D3DPS20CAPS_NOTEXINSTRUCTIONLIMIT;
   c->PS20Caps.DynamicFlowControlDepth = 24;
   c->PS20Caps.NumTemps = 32;
   c->PS20Caps.StaticFlowControlDepth = 4;
   c->PS20Caps.NumInstructionSlots = 512;
   c->VertexTextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                                D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR;
   c->MaxVShaderInstructionsExecuted = 65535;
   c->MaxPShaderInstructionsExecuted = 65535;
   c->MaxVertexShader30InstructionSlots = 4096;
   c->MaxPixelShader30InstructionSlots = 4096;
   c->DeclTypes = D3DDTCAPS_UBYTE4 | D3DDTCAPS_UBYTE4N | D3DDTCAPS_SHORT2N | D3DDTCAPS_SHORT4N |
                  D3DDTCAPS_USHORT2N | D3DDTCAPS_USHORT4N | D3DDTCAPS_UDEC3 | D3DDTCAPS_DEC3N |
                  D3DDTCAPS_FLOAT16_2 | D3DDTCAPS_FLOAT16_4;
}

/* ---- Legacy DirectDraw / D3D3-D3D7 HAL Caps ABI (matches d3dnthal.h / d3dcaps.h) ---- */

struct D3D9LegacyTransformCaps {
   DWORD dwSize;
   DWORD dwCaps;
};

struct D3D9LegacyLightingCaps {
   DWORD dwSize;
   DWORD dwCaps;
   DWORD dwLightingModel;
   DWORD dwNumLights;
};

struct D3D9LegacyPrimCaps {
   DWORD dwSize;
   DWORD dwMiscCaps;
   DWORD dwRasterCaps;
   DWORD dwZCmpCaps;
   DWORD dwSrcBlendCaps;
   DWORD dwDestBlendCaps;
   DWORD dwAlphaCmpCaps;
   DWORD dwShadeCaps;
   DWORD dwTextureCaps;
   DWORD dwTextureFilterCaps;
   DWORD dwTextureBlendCaps;
   DWORD dwTextureAddressCaps;
   DWORD dwStippleWidth;
   DWORD dwStippleHeight;
};

struct D3D9LegacyDeviceDescV1 {
   DWORD dwSize;
   DWORD dwFlags;
   DWORD dcmColorModel;
   DWORD dwDevCaps;
   D3D9LegacyTransformCaps dtcTransformCaps;
   BOOL bClipping;
   D3D9LegacyLightingCaps dlcLightingCaps;
   D3D9LegacyPrimCaps dpcLineCaps;
   D3D9LegacyPrimCaps dpcTriCaps;
   DWORD dwDeviceRenderBitDepth;
   DWORD dwDeviceZBufferBitDepth;
   DWORD dwMaxBufferSize;
   DWORD dwMaxVertexCount;
};

struct D3D9LegacyGlobalDriverData {
   DWORD dwSize;
   D3D9LegacyDeviceDescV1 hwCaps;
   DWORD dwNumVertices;
   DWORD dwNumClipVertices;
   DWORD dwNumTextureFormats;
   void *lpTextureFormats;
};

struct D3D9LegacyExtCaps {
   DWORD dwSize;
   DWORD dwMinTextureWidth, dwMaxTextureWidth;
   DWORD dwMinTextureHeight, dwMaxTextureHeight;
   DWORD dwMinStippleWidth, dwMaxStippleWidth;
   DWORD dwMinStippleHeight, dwMaxStippleHeight;
   /* DX6 */
   DWORD dwMaxTextureRepeat;
   DWORD dwMaxTextureAspectRatio;
   DWORD dwMaxAnisotropy;
   float dvGuardBandLeft;
   float dvGuardBandTop;
   float dvGuardBandRight;
   float dvGuardBandBottom;
   float dvExtentsAdjust;
   DWORD dwStencilCaps;
   DWORD dwFVFCaps;
   DWORD dwTextureOpCaps;
   WORD wMaxTextureBlendStages;
   WORD wMaxSimultaneousTextures;
   /* DX7 */
   DWORD dwMaxActiveLights;
   float dvMaxVertexW;
   WORD wMaxUserClipPlanes;
   WORD wMaxVertexBlendMatrices;
   DWORD dwVertexProcessingCaps;
   DWORD dwReserved1;
   DWORD dwReserved2;
   DWORD dwReserved3;
   DWORD dwReserved4;
};

static_assert(sizeof(D3D9LegacyDeviceDescV1) == 172, "D3DNTHALDEVICEDESC_V1 ABI size mismatch");

struct D3D9LegacyPixelFormat {
   DWORD dwSize;
   DWORD dwFlags;
   DWORD dwFourCC;
   DWORD dwRGBBitCount;
   DWORD dwRBitMask;
   DWORD dwGBitMask;
   DWORD dwBBitMask;
   DWORD dwRGBAlphaBitMask;
};

struct D3D9LegacySurfaceDesc {
   DWORD dwSize;
   DWORD dwFlags;
   DWORD dwHeight;
   DWORD dwWidth;
   DWORD lPitch;
   DWORD dwBackBufferCount;
   DWORD dwMipMapCount;
   DWORD dwAlphaBitDepth;
   DWORD dwReserved;
   void *lpSurface;
   DWORD ddckCKDestOverlay[2];
   DWORD ddckCKDestBlt[2];
   DWORD ddckCKSrcOverlay[2];
   DWORD ddckCKSrcBlt[2];
   D3D9LegacyPixelFormat ddpfPixelFormat;
   DWORD ddsCaps;
};

static D3D9LegacySurfaceDesc kLegacyTexFormats[6];
static bool kLegacyTexFormatsReady = false;

static void
InitLegacyTexFormats(void)
{
   if (kLegacyTexFormatsReady) return;
   memset(kLegacyTexFormats, 0, sizeof(kLegacyTexFormats));
   auto setRgb = [&](int idx, DWORD flags, DWORD bpp, DWORD rm, DWORD gm, DWORD bm, DWORD am) {
      kLegacyTexFormats[idx].dwSize = sizeof(D3D9LegacySurfaceDesc);
      kLegacyTexFormats[idx].dwFlags = 0x00001000u; /* DDSD_PIXELFORMAT */
      kLegacyTexFormats[idx].ddpfPixelFormat.dwSize = sizeof(D3D9LegacyPixelFormat);
      kLegacyTexFormats[idx].ddpfPixelFormat.dwFlags = flags;
      kLegacyTexFormats[idx].ddpfPixelFormat.dwRGBBitCount = bpp;
      kLegacyTexFormats[idx].ddpfPixelFormat.dwRBitMask = rm;
      kLegacyTexFormats[idx].ddpfPixelFormat.dwGBitMask = gm;
      kLegacyTexFormats[idx].ddpfPixelFormat.dwBBitMask = bm;
      kLegacyTexFormats[idx].ddpfPixelFormat.dwRGBAlphaBitMask = am;
   };
   auto setFourCC = [&](int idx, DWORD fourcc) {
      kLegacyTexFormats[idx].dwSize = sizeof(D3D9LegacySurfaceDesc);
      kLegacyTexFormats[idx].dwFlags = 0x00001000u; /* DDSD_PIXELFORMAT */
      kLegacyTexFormats[idx].ddpfPixelFormat.dwSize = sizeof(D3D9LegacyPixelFormat);
      kLegacyTexFormats[idx].ddpfPixelFormat.dwFlags = 0x00000004u; /* DDPF_FOURCC */
      kLegacyTexFormats[idx].ddpfPixelFormat.dwFourCC = fourcc;
   };
   setRgb(0, 0x00000041u /* RGB|ALPHAPIXELS */, 32, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0xFF000000u);
   setRgb(1, 0x00000040u /* RGB */,             32, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0x00000000u);
   setRgb(2, 0x00000040u /* RGB */,             16, 0x0000F800u, 0x000007E0u, 0x0000001Fu, 0x00000000u);
   setFourCC(3, MAKEFOURCC('D','X','T','1'));
   setFourCC(4, MAKEFOURCC('D','X','T','3'));
   setFourCC(5, MAKEFOURCC('D','X','T','5'));
   kLegacyTexFormatsReady = true;
}

static void
FillD3D3GlobalDriverData(D3D9LegacyGlobalDriverData *g, UINT outSize)
{
   InitLegacyTexFormats();
   D3DCAPS9 c9;
   FillD3DCaps9(&c9);
   memset(g, 0, sizeof(*g));
   g->dwSize = MIN2(outSize, (UINT)sizeof(*g));

   D3D9LegacyDeviceDescV1 &hw = g->hwCaps;
   hw.dwSize = sizeof(hw);
   hw.dwFlags = 0x000001FFu; /* D3DDD_COLORMODEL..MAXVERTEXCOUNT */
   hw.dcmColorModel = 2u;    /* D3DCOLOR_RGB */
   hw.dwDevCaps = c9.DevCaps;
   hw.dtcTransformCaps.dwSize = sizeof(hw.dtcTransformCaps);
   hw.dtcTransformCaps.dwCaps = 1u; /* D3DTRANSFORMCAPS_CLIP */
   hw.bClipping = TRUE;
   hw.dlcLightingCaps.dwSize = sizeof(hw.dlcLightingCaps);
   hw.dlcLightingCaps.dwCaps = 7u;  /* POINT | SPOT | DIRECTIONAL */
   hw.dlcLightingCaps.dwLightingModel = 1u; /* D3DLIGHTINGMODEL_RGB */
   hw.dlcLightingCaps.dwNumLights = 8u;

   auto fillPrim = [&](D3D9LegacyPrimCaps &pc) {
      pc.dwSize = sizeof(pc);
      pc.dwMiscCaps = c9.PrimitiveMiscCaps;
      pc.dwRasterCaps = c9.RasterCaps;
      pc.dwZCmpCaps = c9.ZCmpCaps;
      pc.dwSrcBlendCaps = c9.SrcBlendCaps;
      pc.dwDestBlendCaps = c9.DestBlendCaps;
      pc.dwAlphaCmpCaps = c9.AlphaCmpCaps;
      pc.dwShadeCaps = c9.ShadeCaps;
      pc.dwTextureCaps = c9.TextureCaps;
      pc.dwTextureFilterCaps = c9.TextureFilterCaps | 0x3Fu; /* legacy NEAREST..LINEARMIPLINEAR */
      pc.dwTextureBlendCaps = 0xFFu; /* DECAL..ADD */
      pc.dwTextureAddressCaps = c9.TextureAddressCaps;
      pc.dwStippleWidth = 0;
      pc.dwStippleHeight = 0;
   };
   fillPrim(hw.dpcLineCaps);
   fillPrim(hw.dpcTriCaps);

   hw.dwDeviceRenderBitDepth = 0x00000500u;  /* DDBD_16 | DDBD_32 */
   hw.dwDeviceZBufferBitDepth = 0x00000500u; /* DDBD_16 | DDBD_32 */
   hw.dwMaxBufferSize = 0;
   hw.dwMaxVertexCount = 65535;
   g->dwNumVertices = 0;
   g->dwNumClipVertices = 0;
   g->dwNumTextureFormats = (DWORD)ARRAYSIZE(kLegacyTexFormats);
   g->lpTextureFormats = (void *)kLegacyTexFormats;
}

static void
FillD3DLegacyExtCaps(D3D9LegacyExtCaps *e, UINT outSize)
{
   D3DCAPS9 c9;
   FillD3DCaps9(&c9);
   memset(e, 0, sizeof(*e));
   e->dwSize = MIN2(outSize, (UINT)sizeof(*e));
   e->dwMinTextureWidth = 1;
   e->dwMaxTextureWidth = c9.MaxTextureWidth;
   e->dwMinTextureHeight = 1;
   e->dwMaxTextureHeight = c9.MaxTextureHeight;
   e->dwMaxTextureRepeat = c9.MaxTextureRepeat;
   e->dwMaxTextureAspectRatio = c9.MaxTextureAspectRatio;
   e->dwMaxAnisotropy = c9.MaxAnisotropy;
   e->dvGuardBandLeft = c9.GuardBandLeft;
   e->dvGuardBandTop = c9.GuardBandTop;
   e->dvGuardBandRight = c9.GuardBandRight;
   e->dvGuardBandBottom = c9.GuardBandBottom;
   e->dvExtentsAdjust = c9.ExtentsAdjust;
   e->dwStencilCaps = c9.StencilCaps;
   e->dwFVFCaps = c9.FVFCaps;
   e->dwTextureOpCaps = c9.TextureOpCaps;
   e->wMaxTextureBlendStages = (WORD)c9.MaxTextureBlendStages;
   e->wMaxSimultaneousTextures = (WORD)c9.MaxSimultaneousTextures;
   e->dwMaxActiveLights = c9.MaxActiveLights;
   e->dvMaxVertexW = c9.MaxVertexW;
   e->wMaxUserClipPlanes = (WORD)c9.MaxUserClipPlanes;
   e->wMaxVertexBlendMatrices = (WORD)c9.MaxVertexBlendMatrices;
   e->dwVertexProcessingCaps = c9.VertexProcessingCaps;
}

static HRESULT APIENTRY
D3D9GetCaps(HANDLE hAdapter, const D3DDDIARG_GETCAPS *pData)
{
   (void)hAdapter;
   if (!pData) return E_INVALIDARG;

   HRESULT hr = E_NOTIMPL;

   switch (pData->Type) {
   case D3DDDICAPS_DDRAW:
      if (pData->pData && pData->DataSize >= sizeof(DDRAW_CAPS)) {
         DDRAW_CAPS *dc = (DDRAW_CAPS *)pData->pData;
         memset(dc, 0, sizeof(*dc));
         dc->Caps = DDRAW_CAPS_ZBLTS | DDRAW_CAPS_COLORKEY | DDRAW_CAPS_BLTDEPTHFILL;
         dc->Caps2 = DDRAW_CAPS2_CANDROPZ16BIT | DDRAW_CAPS2_FLIPINTERVAL |
                     DDRAW_CAPS2_FLIPNOVSYNC | DDRAW_CAPS2_DYNAMICTEXTURES;
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_DDRAW_MODE_SPECIFIC:
      if (pData->pData && pData->DataSize >= sizeof(DDRAW_MODE_SPECIFIC_CAPS)) {
         DDRAW_MODE_SPECIFIC_CAPS *mc = (DDRAW_MODE_SPECIFIC_CAPS *)pData->pData;
         UINT head = mc->Head;
         memset(mc, 0, sizeof(*mc));
         mc->Head = head;
         mc->Caps = MODE_CAPS_READSCANLINE;
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GETFORMATCOUNT:
      if (pData->pData && pData->DataSize >= sizeof(UINT)) {
         *(UINT *)pData->pData = (UINT)ARRAYSIZE(kD3D9FormatOps);
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GETFORMATDATA:
      if (pData->pData && pData->DataSize > 0) {
         UINT copyBytes = MIN2(pData->DataSize, (UINT)sizeof(kD3D9FormatOps));
         memcpy(pData->pData, kD3D9FormatOps, copyBytes);
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GETMULTISAMPLEQUALITYLEVELS:
      if (pData->pData && pData->DataSize >= sizeof(DDIMULTISAMPLEQUALITYLEVELSDATA)) {
         DDIMULTISAMPLEQUALITYLEVELSDATA *ms = (DDIMULTISAMPLEQUALITYLEVELSDATA *)pData->pData;
         ms->QualityLevels = (ms->MsType <= 1) ? 1u : 0u;
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GETD3DQUERYCOUNT:
      if (pData->pData && pData->DataSize >= sizeof(UINT)) {
         *(UINT *)pData->pData = (UINT)ARRAYSIZE(kD3D9Queries);
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GETD3DQUERYDATA:
      if (pData->pData && pData->DataSize > 0) {
         UINT copyBytes = MIN2(pData->DataSize, (UINT)sizeof(kD3D9Queries));
         memcpy(pData->pData, kD3D9Queries, copyBytes);
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GETD3D3CAPS:
      if (pData->pData && pData->DataSize >= sizeof(DWORD)) {
         D3D9LegacyGlobalDriverData gdd;
         FillD3D3GlobalDriverData(&gdd, pData->DataSize);
         memset(pData->pData, 0, pData->DataSize);
         memcpy(pData->pData, &gdd, MIN2(pData->DataSize, (UINT)sizeof(gdd)));
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GETD3D5CAPS:
   case D3DDDICAPS_GETD3D6CAPS:
   case D3DDDICAPS_GETD3D7CAPS:
      if (pData->pData && pData->DataSize >= sizeof(DWORD)) {
         D3D9LegacyExtCaps ext;
         FillD3DLegacyExtCaps(&ext, pData->DataSize);
         memset(pData->pData, 0, pData->DataSize);
         memcpy(pData->pData, &ext, MIN2(pData->DataSize, (UINT)sizeof(ext)));
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GETD3D8CAPS:
   case D3DDDICAPS_GETD3D9CAPS:
      if (pData->pData && pData->DataSize > 0) {
         D3DCAPS9 caps9;
         FillD3DCaps9(&caps9);
         memset(pData->pData, 0, pData->DataSize);
         memcpy(pData->pData, &caps9, MIN2(pData->DataSize, (UINT)sizeof(caps9)));
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GETGAMMARAMPCAPS:
      if (pData->pData && pData->DataSize)
         memset(pData->pData, 0, pData->DataSize);
      hr = S_OK;
      break;

   case D3DDDICAPS_GETDECODEGUIDCOUNT:
   case D3DDDICAPS_GETVIDEOPROCESSORDEVICEGUIDCOUNT:
   case D3DDDICAPS_GETEXTENSIONGUIDCOUNT:
      if (pData->pData && pData->DataSize >= sizeof(UINT)) {
         *(UINT *)pData->pData = 0u;
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8)
   case D3DDDICAPS_GET_ARCHITECTURE_INFO:
      if (pData->pData && pData->DataSize >= sizeof(D3DDDICAPS_ARCHITECTURE_INFO)) {
         memset(pData->pData, 0, pData->DataSize);
         ((D3DDDICAPS_ARCHITECTURE_INFO *)pData->pData)->TileBasedDeferredRenderer = TRUE;
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;

   case D3DDDICAPS_GET_SHADER_MIN_PRECISION_SUPPORT:
      if (pData->pData && pData->DataSize)
         memset(pData->pData, 0, pData->DataSize);
      hr = S_OK;
      break;
#endif

#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM1_3)
   case D3DDDICAPS_GET_SIMPLE_INSTANCING_SUPPORT:
      if (pData->pData && pData->DataSize >= sizeof(D3DDDICAPS_SIMPLE_INSTANCING_SUPPORT)) {
         memset(pData->pData, 0, pData->DataSize);
         ((D3DDDICAPS_SIMPLE_INSTANCING_SUPPORT *)pData->pData)->SimpleInstancingSupported = TRUE;
         hr = S_OK;
      } else {
         hr = E_INVALIDARG;
      }
      break;
#endif

   default:
      hr = E_NOTIMPL;
      break;
   }

   D3D9_LOG("GetCaps type=%u size=%u (sizeofD3DCAPS9=%u) -> hr=0x%08lx\n",
            (unsigned)pData->Type, (unsigned)pData->DataSize,
            (unsigned)sizeof(D3DCAPS9), (unsigned long)hr);
   return hr;
}

/* ---- CreateDevice & OpenAdapter / CloseAdapter ---- */

static HRESULT APIENTRY
D3D9CreateDevice(HANDLE hAdapter, D3DDDIARG_CREATEDEVICE *pCreate)
{
   D3D9Adapter *adapter = (D3D9Adapter *)hAdapter;
   if (!adapter || !adapter->screen || !pCreate || !pCreate->pCallbacks || !pCreate->pDeviceFuncs)
      return E_INVALIDARG;

   D3D9Device *dev = (D3D9Device *)calloc(1, sizeof(*dev));
   if (!dev) return E_OUTOFMEMORY;

   dev->adapter = adapter;
   dev->hRTDevice = pCreate->hDevice;
   dev->cb = *pCreate->pCallbacks;
   InitializeCriticalSection(&dev->dev_lock);
   InitializeSRWLock(&dev->paging_lock);

   dev->pipe = adapter->screen->context_create(adapter->screen, NULL, 0);
   if (!dev->pipe) {
      DeleteCriticalSection(&dev->dev_lock);
      free(dev);
      return E_OUTOFMEMORY;
   }
   dev->cso = cso_create_context(dev->pipe, CSO_NO_VBUF);
   if (!dev->cso) {
      dev->pipe->destroy(dev->pipe);
      DeleteCriticalSection(&dev->dev_lock);
      free(dev);
      return E_OUTOFMEMORY;
   }

   /* Initialize D3D9 default render states */
   dev->rs[D3DDDIRS_ZENABLE] = D3DZB_TRUE;
   dev->rs[D3DDDIRS_FILLMODE] = D3DFILL_SOLID;
   dev->rs[D3DDDIRS_SHADEMODE] = D3DSHADE_GOURAUD;
   dev->rs[D3DDDIRS_ZWRITEENABLE] = TRUE;
   dev->rs[D3DDDIRS_ALPHATESTENABLE] = FALSE;
   dev->rs[D3DDDIRS_SRCBLEND] = D3DBLEND_ONE;
   dev->rs[D3DDDIRS_DESTBLEND] = D3DBLEND_ZERO;
   dev->rs[D3DDDIRS_BLENDOP] = D3DBLENDOP_ADD;
   dev->rs[D3DDDIRS_SRCBLENDALPHA] = D3DBLEND_ONE;
   dev->rs[D3DDDIRS_DESTBLENDALPHA] = D3DBLEND_ZERO;
   dev->rs[D3DDDIRS_BLENDOPALPHA] = D3DBLENDOP_ADD;
   dev->rs[D3DDDIRS_CULLMODE] = D3DCULL_CCW;
   dev->rs[D3DDDIRS_ZFUNC] = D3DCMP_LESSEQUAL;
   dev->rs[D3DDDIRS_ALPHAFUNC] = D3DCMP_ALWAYS;
   dev->rs[D3DDDIRS_ALPHABLENDENABLE] = FALSE;
   dev->rs[D3DDDIRS_STENCILFUNC] = D3DCMP_ALWAYS;
   dev->rs[D3DDDIRS_STENCILFAIL] = D3DSTENCILOP_KEEP;
   dev->rs[D3DDDIRS_STENCILZFAIL] = D3DSTENCILOP_KEEP;
   dev->rs[D3DDDIRS_STENCILPASS] = D3DSTENCILOP_KEEP;
   dev->rs[D3DDDIRS_STENCILMASK] = 0xFFFFFFFFu;
   dev->rs[D3DDDIRS_STENCILWRITEMASK] = 0xFFFFFFFFu;
   dev->rs[D3DDDIRS_COLORWRITEENABLE] = 0xFu;
   dev->rs[D3DDDIRS_COLORWRITEENABLE1] = 0xFu;
   dev->rs[D3DDDIRS_COLORWRITEENABLE2] = 0xFu;
   dev->rs[D3DDDIRS_COLORWRITEENABLE3] = 0xFu;
   dev->rs[D3DDDIRS_TEXTUREFACTOR] = 0xFFFFFFFFu;
   D3D9UnpackColor(0xFFFFFFFFu, dev->ps_cb[D3D9_CB_AUX_BASE + 1]);
   dev->zrange.MinZ = 0.0f;
   dev->zrange.MaxZ = 1.0f;

   for (unsigned i = 0; i < D3D9_MAX_SAMPLERS; ++i) {
      dev->samp[i].addr_u = D3DTADDRESS_WRAP;
      dev->samp[i].addr_v = D3DTADDRESS_WRAP;
      dev->samp[i].addr_w = D3DTADDRESS_WRAP;
      dev->samp[i].mag_filter = D3DTEXF_POINT;
      dev->samp[i].min_filter = D3DTEXF_POINT;
      dev->samp[i].mip_filter = D3DTEXF_NONE;
      dev->samp[i].max_aniso = 1;
   }
   for (unsigned i = 0; i < D3D9_MAX_VS_SAMPLERS; ++i) {
      dev->vs_samp[i].addr_u = D3DTADDRESS_WRAP;
      dev->vs_samp[i].addr_v = D3DTADDRESS_WRAP;
      dev->vs_samp[i].addr_w = D3DTADDRESS_WRAP;
      dev->vs_samp[i].mag_filter = D3DTEXF_POINT;
      dev->vs_samp[i].min_filter = D3DTEXF_POINT;
      dev->vs_samp[i].mip_filter = D3DTEXF_NONE;
      dev->vs_samp[i].max_aniso = 1;
   }
   for (unsigned s = 0; s < 8; ++s) {
      dev->tss[s][D3DDDITSS_COLOROP] = (s == 0) ? D3DTOP_MODULATE : D3DTOP_DISABLE;
      dev->tss[s][D3DDDITSS_COLORARG1] = D3DTA_TEXTURE;
      dev->tss[s][D3DDDITSS_COLORARG2] = D3DTA_CURRENT;
      dev->tss[s][D3DDDITSS_COLORARG0] = D3DTA_CURRENT;
      dev->tss[s][D3DDDITSS_ALPHAOP] = (s == 0) ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
      dev->tss[s][D3DDDITSS_ALPHAARG1] = D3DTA_TEXTURE;
      dev->tss[s][D3DDDITSS_ALPHAARG2] = D3DTA_CURRENT;
      dev->tss[s][D3DDDITSS_ALPHAARG0] = D3DTA_CURRENT;
      dev->tss[s][D3DDDITSS_TEXCOORDINDEX] = s;
      dev->tss[s][D3DDDITSS_RESULTARG] = D3DTA_CURRENT;
      dev->tss[s][D3DDDITSS_CONSTANT] = 0xFFFFFFFFu;
      if (s < D3D9_FFP_PS_MAX_STAGES)
         D3D9UnpackColor(0xFFFFFFFFu, dev->ps_cb[D3D9_CB_AUX_BASE + 2 + s]);
   }

   Mat4Identity(dev->mat_world);
   Mat4Identity(dev->mat_view);
   Mat4Identity(dev->mat_proj);
   dev->mat_dirty = true;
   dev->fb_dirty = true;
   dev->vp_dirty = true;
   dev->scissor_dirty = true;
   dev->blend_dirty = true;
   dev->dsa_dirty = true;
   dev->rast_dirty = true;
   dev->samp_dirty = true;
   dev->tex_dirty = true;
   dev->vs_samp_dirty = true;
   dev->vs_tex_dirty = true;
   dev->vs_cb_dirty = true;
   dev->ps_cb_dirty = true;

   D3DDDI_DEVICEFUNCS *f = pCreate->pDeviceFuncs;
   memset(f, 0, sizeof(*f));
   f->pfnSetRenderState = D3D9SetRenderState;
   f->pfnUpdateWInfo = D3D9UpdateWInfo;
   f->pfnValidateDevice = D3D9ValidateDevice;
   f->pfnSetTextureStageState = D3D9SetTextureStageState;
   f->pfnSetTexture = D3D9SetTexture;
   f->pfnSetPixelShader = D3D9SetPixelShader;
   f->pfnSetPixelShaderConst = D3D9SetPixelShaderConst;
   f->pfnSetStreamSourceUm = D3D9SetStreamSourceUm;
   f->pfnSetIndices = D3D9SetIndices;
   f->pfnSetIndicesUm = D3D9SetIndicesUm;
   f->pfnDrawPrimitive = D3D9DrawPrimitive;
   f->pfnDrawIndexedPrimitive = D3D9DrawIndexedPrimitive;
   f->pfnDrawRectPatch = D3D9DrawRectPatch;
   f->pfnDrawTriPatch = D3D9DrawTriPatch;
   f->pfnDrawPrimitive2 = D3D9DrawPrimitive2;
   f->pfnDrawIndexedPrimitive2 = D3D9DrawIndexedPrimitive2;
   /* WDDM 1.2+/1.3+ strictly enforces mutual exclusion between legacy
    * (VolBlt/BufBlt/TexBlt/CreateResource/Present/Flush) and v1/v2 entry points. */
   const bool useLegacyWin7 = (pCreate->Version < D3D_UMD_INTERFACE_VERSION_WIN8);
   const bool useLegacyWddm12 = (pCreate->Version < D3D_UMD_INTERFACE_VERSION_WDDM1_3);
   if (useLegacyWin7) {
      f->pfnVolBlt = D3D9VolBlt;
      f->pfnBufBlt = D3D9BufBlt;
      f->pfnTexBlt = D3D9TexBlt;
   }
   f->pfnStateSet = D3D9StateSet;
   f->pfnSetPriority = D3D9SetPriority;
   f->pfnClear = D3D9Clear;
   f->pfnUpdatePalette = D3D9UpdatePalette;
   f->pfnSetPalette = D3D9SetPalette;
   f->pfnSetVertexShaderConst = D3D9SetVertexShaderConst;
   f->pfnMultiplyTransform = D3D9MultiplyTransform;
   f->pfnSetTransform = D3D9SetTransform;
   f->pfnSetViewport = D3D9SetViewport;
   f->pfnSetZRange = D3D9SetZRange;
   f->pfnSetMaterial = D3D9SetMaterial;
   f->pfnSetLight = D3D9SetLight;
   f->pfnCreateLight = D3D9CreateLight;
   f->pfnDestroyLight = D3D9DestroyLight;
   f->pfnSetClipPlane = D3D9SetClipPlane;
   f->pfnGetInfo = D3D9GetInfo;
   f->pfnLock = D3D9Lock;
   f->pfnUnlock = D3D9Unlock;
   if (useLegacyWin7) {
      f->pfnCreateResource = D3D9CreateResource;
   }
   f->pfnDestroyResource = D3D9DestroyResource;
   f->pfnSetDisplayMode = D3D9SetDisplayMode;
   if (useLegacyWddm12) {
      f->pfnPresent = D3D9Present;
      f->pfnFlush = D3D9Flush;
   }
   f->pfnCreateVertexShaderFunc = D3D9CreateVertexShaderFunc;
   f->pfnDeleteVertexShaderFunc = D3D9DeleteVertexShaderFunc;
   f->pfnSetVertexShaderFunc = D3D9SetVertexShaderFunc;
   f->pfnCreateVertexShaderDecl = D3D9CreateVertexShaderDecl;
   f->pfnDeleteVertexShaderDecl = D3D9DeleteVertexShaderDecl;
   f->pfnSetVertexShaderDecl = D3D9SetVertexShaderDecl;
   f->pfnSetVertexShaderConstI = D3D9SetVertexShaderConstI;
   f->pfnSetVertexShaderConstB = D3D9SetVertexShaderConstB;
   f->pfnSetScissorRect = D3D9SetScissorRect;
   f->pfnSetStreamSource = D3D9SetStreamSource;
   f->pfnSetStreamSourceFreq = D3D9SetStreamSourceFreq;
   f->pfnSetConvolutionKernelMono = D3D9SetConvolutionKernelMono;
   f->pfnComposeRects = D3D9ComposeRects;
   f->pfnBlt = D3D9Blt;
   f->pfnColorFill = D3D9ColorFill;
   f->pfnDepthFill = D3D9DepthFill;
   f->pfnCreateQuery = D3D9CreateQuery;
   f->pfnDestroyQuery = D3D9DestroyQuery;
   f->pfnIssueQuery = D3D9IssueQuery;
   f->pfnGetQueryData = D3D9GetQueryData;
   f->pfnSetRenderTarget = D3D9SetRenderTarget;
   f->pfnSetDepthStencil = D3D9SetDepthStencil;
   f->pfnGenerateMipSubLevels = D3D9GenerateMipSubLevels;
   f->pfnSetPixelShaderConstI = D3D9SetPixelShaderConstI;
   f->pfnSetPixelShaderConstB = D3D9SetPixelShaderConstB;
   f->pfnCreatePixelShader = D3D9CreatePixelShader;
   f->pfnDeletePixelShader = D3D9DeletePixelShader;
   f->pfnDestroyDevice = D3D9DestroyDevice;
   f->pfnQueryResourceResidency = D3D9QueryResourceResidency;
   f->pfnOpenResource = D3D9OpenResource;
   f->pfnLockAsync = D3D9LockAsync;
   f->pfnUnlockAsync = D3D9UnlockAsync;
   f->pfnRename = D3D9Rename;
#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN7)
   f->pfnGetPitch = D3D9GetPitch;
   f->pfnResolveSharedResource = D3D9ResolveSharedResource;
#endif
#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8)
   if (!useLegacyWin7) {
      f->pfnVolBlt1 = D3D9VolBlt1;
      f->pfnBufBlt1 = D3D9BufBlt1;
      f->pfnTexBlt1 = D3D9TexBlt1;
      f->pfnCreateResource2 = D3D9CreateResource2;
   }
   f->pfnDiscard = D3D9Discard;
   f->pfnOfferResources = D3D9OfferResources;
   f->pfnReclaimResources = D3D9ReclaimResources;
   f->pfnCheckDirectFlipSupport = D3D9CheckDirectFlipSupport;
#endif
#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM1_3)
   if (!useLegacyWddm12) {
      f->pfnFlush1 = D3D9Flush1;
      f->pfnPresent1 = D3D9Present1;
   }
   f->pfnCheckCounterInfo = D3D9CheckCounterInfo;
   f->pfnCheckCounter = D3D9CheckCounter;
   f->pfnUpdateSubresourceUP = D3D9UpdateSubresourceUP;
   f->pfnCheckPresentDurationSupport = D3D9CheckPresentDurationSupport;
   f->pfnSetMarker = D3D9SetMarker;
   f->pfnSetMarkerMode = D3D9SetMarkerMode;
#endif
#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0)
   f->pfnTrimResidencySet = D3D9TrimResidencySet;
#endif
#if (D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_1_2)
   f->pfnAcquireResource = D3D9AcquireResource;
   f->pfnReleaseResource = D3D9ReleaseResource;
#endif

   pCreate->hDevice = (HANDLE)dev;
   D3D9_LOG("CreateDevice OK iface=0x%x ver=0x%x\n", pCreate->Interface, pCreate->Version);
   return S_OK;
}

static HRESULT APIENTRY
D3D9CloseAdapter(HANDLE hAdapter)
{
   D3D9Adapter *adapter = (D3D9Adapter *)hAdapter;
   if (!adapter) return S_OK;
   if (adapter->screen) {
      adapter->screen->destroy(adapter->screen);
      glsl_type_singleton_decref();
   }
   free(adapter);
   return S_OK;
}

EXTERN_C HRESULT APIENTRY
OpenAdapter(D3DDDIARG_OPENADAPTER *pOpenData)
{
   if (!pOpenData || !pOpenData->pAdapterFuncs)
      return E_INVALIDARG;

   D3D9Adapter *adapter = (D3D9Adapter *)calloc(1, sizeof(*adapter));
   if (!adapter)
      return E_OUTOFMEMORY;

   adapter->hRTAdapter = pOpenData->hAdapter;
   if (pOpenData->pAdapterCallbacks)
      adapter->callbacks = *pOpenData->pAdapterCallbacks;

   glsl_type_singleton_init_or_ref();
   adapter->screen = d3d10_create_screen();
   if (!adapter->screen) {
      glsl_type_singleton_decref();
      free(adapter);
      return E_OUTOFMEMORY;
   }

   if (adapter->callbacks.pfnQueryAdapterInfoCb) {
      MALI_WDDM_UMD_PRIVATE_INFO info = {};
      D3DDDICB_QUERYADAPTERINFO q = { &info, sizeof(info) };
      if (SUCCEEDED(adapter->callbacks.pfnQueryAdapterInfoCb(adapter->hRTAdapter, &q)) &&
          info.Size == sizeof(info) && info.ScanoutMagic == MALI_WDDM_SCANOUT_INFO_MAGIC) {
         adapter->scanout = info;
      }
   }

   pOpenData->hAdapter = (HANDLE)adapter;
   pOpenData->pAdapterFuncs->pfnGetCaps = D3D9GetCaps;
   pOpenData->pAdapterFuncs->pfnCreateDevice = D3D9CreateDevice;
   pOpenData->pAdapterFuncs->pfnCloseAdapter = D3D9CloseAdapter;
   pOpenData->DriverVersion = D3D_UMD_INTERFACE_VERSION;

   D3D9_LOG("OpenAdapter OK iface=0x%x ver=0x%x drvVer=0x%x\n",
            pOpenData->Interface, pOpenData->Version, pOpenData->DriverVersion);
   return S_OK;
}
