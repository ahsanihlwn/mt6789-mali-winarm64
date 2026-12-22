/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * DxgiFns.cpp --
 *    DXGI related functions.
 */

#include <stdio.h>

#include "DxgiFns.h"
#include "Format.h"
#include "State.h"

#include "Debug.h"
#include "../../drivers/panfrost/pan_public.h"

#include "util/box.h"
#include "util/format/u_format.h"
#include "util/u_framebuffer.h"

extern "C" uint32_t __cdecl mali_drm_bridge_wddm_sync(uint32_t external_sync_handle);
extern "C" void __cdecl mali_drm_close_wddm_sync(uint32_t sync_handle);
extern "C" int __cdecl mali_drm_signal_wddm_sync_node0(uint32_t sync_handle, uint64_t value);
extern "C" void __cdecl mali_drm_flush_wddm_batch(void);
extern "C" void __cdecl mali_drm_drain_wddm(void);

static HRESULT
FlushForDxgi(struct pipe_context *pipe)
{
   struct pipe_screen *screen = pipe->screen;
   struct pipe_fence_handle *fence = NULL;
   pipe->flush(pipe, &fence, 0);
   mali_drm_flush_wddm_batch();
   if (!fence) {
      /* An empty command stream (e.g. minimize/maximize/resize with no new
       * draws) produces a NULL fence. Never return DRIVER_INTERNAL_ERROR here
       * or DXGI/XAML permanently tears down the SwapChain. */
      mali_drm_drain_wddm();
      return S_OK;
   }

   const bool complete = screen->fence_finish(screen, pipe, fence, 3000000000ull);
   screen->fence_reference(screen, &fence, NULL);
   return complete ? S_OK : DXGI_ERROR_WAS_STILL_DRAWING;
}

static bool
EnsureAsyncPresentSync(Device *device)
{
   if (device->hPresentSync && device->hKmtPresentSync)
      return true;
   if (device->present_sync_failed)
      return false;

   static int env_disabled = -1;
   if (env_disabled < 0) {
      char buf[8] = {};
      DWORD n = GetEnvironmentVariableA("MALI_DXGI_SYNC_PRESENT", buf, sizeof(buf));
      env_disabled = (n == 1 && buf[0] == '1') ? 1 : 0;
   }
   if (env_disabled ||
       !device->KTCallbacks.pfnCreateSynchronizationObject2Cb ||
       !device->KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb ||
       !device->KTCallbacks.pfnDestroySynchronizationObjectCb) {
      device->present_sync_failed = true;
      return false;
   }

   D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 create = {};
   create.Info.Type = D3DDDI_MONITORED_FENCE;
   create.Info.Flags.Shared = 1;
   create.Info.Flags.NtSecuritySharing = 1;
   create.Info.MonitoredFence.InitialFenceValue = 0;
   const HRESULT hr = device->KTCallbacks.pfnCreateSynchronizationObject2Cb(device->hDevice, &create);
   if (FAILED(hr) || !create.hSyncObject) {
      device->present_sync_failed = true;
      return false;
   }

   const uint32_t kmtSync = mali_drm_bridge_wddm_sync(create.hSyncObject);
   if (!kmtSync) {
      D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT destroy = {create.hSyncObject};
      device->KTCallbacks.pfnDestroySynchronizationObjectCb(device->hDevice, &destroy);
      device->present_sync_failed = true;
      return false;
   }

   device->hPresentSync = create.hSyncObject;
   device->hKmtPresentSync = kmtSync;
   device->present_sync_cpu =
      static_cast<const volatile UINT64 *>(create.Info.MonitoredFence.FenceValueCPUVirtualAddress);
   device->present_sync_value = 0;
   return true;
}

/* Flush Gallium commands asynchronously and order the DXGI Present context
 * behind them on GPU via a shared WDDM2 monitored fence (zero CPU stall). */
static HRESULT
FlushAndOrderDxgiPresent(Device *device)
{
   if (EnsureAsyncPresentSync(device)) {
      /* Keep latency bounded to at most 2 in-flight presented frames. */
      if (device->present_sync_cpu && device->present_sync_value >= 2u &&
          device->KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb) {
         const UINT64 target = device->present_sync_value - 2u;
         if (*device->present_sync_cpu < target) {
            HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
            if (ev) {
               D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU cpuWait = {};
               cpuWait.ObjectCount = 1;
               cpuWait.ObjectHandleArray = &device->hPresentSync;
               cpuWait.FenceValueArray = &target;
               cpuWait.hAsyncEvent = ev;
               if (SUCCEEDED(device->KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb(
                                device->hDevice, &cpuWait))) {
                  WaitForSingleObject(ev, 500);
               }
               CloseHandle(ev);
            }
         }
      }

      device->pipe->flush(device->pipe, NULL, 0);
      const UINT64 val = ++device->present_sync_value;
      if (mali_drm_signal_wddm_sync_node0(device->hKmtPresentSync, val)) {
         D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU gpuWait = {};
         gpuWait.hContext = device->hContext;
         gpuWait.ObjectCount = 1;
         gpuWait.ObjectHandleArray = &device->hPresentSync;
         gpuWait.MonitoredFenceValueArray = &val;
         if (SUCCEEDED(device->KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb(
                          device->hDevice, &gpuWait))) {
            return S_OK;
         }
      }
   }
   return FlushForDxgi(device->pipe);
}

HRESULT APIENTRY
_ResolveSharedResource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *data)
{
   if (!data)
      return E_INVALIDARG;

   Device *device = CastDevice(data->hDevice);
   Resource *resource = CastResource(data->hResource);
   if (!device || !device->pipe || !resource || !resource->resource)
      return E_INVALIDARG;
   if (!resource->shared_runtime_resource || !resource->runtime_allocation)
      return DXGI_ERROR_UNSUPPORTED;

   /* GDI-compatible shared surfaces may be read directly on CPU right after
    * release, so drain GPU writes synchronously for those. Standard GPU-only
    * shared surfaces (DirectComposition/XAML/DWM) execute in strict FIFO order
    * on Mali Node 0 with per-job L2 clean+invalidate, so flushing submits all
    * writes before the consumer's GPU job without stalling the producer CPU. */
   if (resource->gdi_compatible)
      return FlushForDxgi(device->pipe);
   device->pipe->flush(device->pipe, NULL, 0);
   mali_drm_flush_wddm_batch();
   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _Present --
 *
 *    This is turned into kernel callbacks rather than directly emitted
 *    as fifo packets.
 *
 * ----------------------------------------------------------------------
 */

static bool
DxgiTraceEnabled(void)
{
   static int cached = -1;
   if (cached < 0) {
      char buf[8] = {};
      DWORD n = GetEnvironmentVariableA("MALI_D3D10_TRACE", buf, sizeof(buf));
      cached = (n == 1 && buf[0] == '1') ? 1 : 0;
   }
   return cached != 0;
}

HRESULT APIENTRY
_Present(DXGI_DDI_ARG_PRESENT *pPresentData)
{

   LOG_ENTRYPOINT();

   struct Device *device = CastDevice(pPresentData->hDevice);
   Resource *pSrcResource = CastResource(pPresentData->hSurfaceToPresent);
   Resource *pDstResource = pPresentData->hDstResource ? CastResource(pPresentData->hDstResource) : NULL;
   if (DxgiTraceEnabled()) {
      fprintf(stderr, "MALI_DXGI_TRACE Present flags=0x%x src=%p(alloc=0x%x prim=%u fmt=%u %ux%u) dst=%p(alloc=0x%x prim=%u)\n",
              pPresentData->Flags.Value, pSrcResource,
              pSrcResource ? pSrcResource->runtime_allocation : 0,
              pSrcResource ? (unsigned)pSrcResource->scanout_primary : 0,
              pSrcResource ? (unsigned)pSrcResource->Format : 0,
              (pSrcResource && pSrcResource->resource) ? pSrcResource->resource->width0 : 0,
              (pSrcResource && pSrcResource->resource) ? pSrcResource->resource->height0 : 0,
              pDstResource,
              pDstResource ? pDstResource->runtime_allocation : 0,
              pDstResource ? (unsigned)pDstResource->scanout_primary : 0);
   }
   if (pSrcResource && pSrcResource->scanout_primary && pPresentData->Flags.Flip) {
      auto *callbacks = device->pDXGIBaseCallbacks;
      if (!callbacks || !callbacks->pfnPresentCb || !pSrcResource->runtime_allocation ||
          pPresentData->Flags.Blt || pPresentData->Flags.AllowTearing ||
          pPresentData->Flags.TemporaryMono || pPresentData->Flags.PreferRight ||
          pPresentData->SrcSubResourceIndex || pPresentData->hDstResource ||
          !device->KTCallbacks.pfnCreateContextVirtualCb || !device->KTCallbacks.pfnDestroyContextCb)
         return DXGI_ERROR_UNSUPPORTED;

      if (!device->hContext) {
         D3DDDICB_CREATECONTEXTVIRTUAL context = {};
         context.EngineAffinity = 1;
         const HRESULT created = device->KTCallbacks.pfnCreateContextVirtualCb(device->hDevice, &context);
         if (FAILED(created) || !context.hContext)
            return FAILED(created) ? created : DXGI_ERROR_DRIVER_INTERNAL_ERROR;
         device->hContext = context.hContext;
      }

      /* Flush Gallium asynchronously and order the DXGI flip context behind
       * Node 0 via a shared monitored fence (falls back to FlushForDxgi). */
      const HRESULT ready = FlushAndOrderDxgiPresent(device);
      if (FAILED(ready))
         return ready;

      DXGIDDICB_PRESENT present = {};
      present.hSrcAllocation = pSrcResource->runtime_allocation;
      present.hContext = device->hContext;
      present.pDXGIContext = pPresentData->pDXGIContext;
      return callbacks->pfnPresentCb(device->hDevice, &present);
   }

   if (pSrcResource && pDstResource && pPresentData->Flags.Blt && !pPresentData->Flags.Flip &&
       pSrcResource->resource && pDstResource->resource && pDstResource->runtime_allocation &&
       !pPresentData->SrcSubResourceIndex && !pPresentData->DstSubResourceIndex) {
      struct pipe_resource *src = pSrcResource->resource;
      struct pipe_resource *dst = pDstResource->resource;
      if (src != dst && src->target == PIPE_TEXTURE_2D && dst->target == PIPE_TEXTURE_2D) {
         struct pipe_blit_info info = {};
         info.src.resource = src;
         info.src.format = util_format_is_srgb(dst->format) ? src->format : util_format_linear(src->format);
         u_box_origin_2d(src->width0, src->height0, &info.src.box);
         info.dst.resource = dst;
         info.dst.format = dst->format;
         u_box_origin_2d(dst->width0, dst->height0, &info.dst.box);
         info.mask = PIPE_MASK_RGBA;
         info.filter = (src->width0 == dst->width0 && src->height0 == dst->height0)
                           ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
         device->pipe->blit(device->pipe, &info);
         if (!pDstResource->gdi_compatible && !pDstResource->scanout_primary) {
            device->pipe->flush(device->pipe, NULL, 0);
            mali_drm_flush_wddm_batch();
            return S_OK;
         }
         return FlushForDxgi(device->pipe);
      }
   }

   if (pSrcResource && !pDstResource &&
       ((pPresentData->Flags.Blt && !pPresentData->Flags.Flip) ||
        (pPresentData->Flags.Flip && !pPresentData->Flags.Blt)) &&
       pSrcResource->runtime_allocation && !pSrcResource->scanout_primary &&
       pSrcResource->resource && !pPresentData->SrcSubResourceIndex) {
      auto *callbacks = device->pDXGIBaseCallbacks;
      if (callbacks && callbacks->pfnPresentCb &&
          device->KTCallbacks.pfnCreateContextVirtualCb && device->KTCallbacks.pfnDestroyContextCb) {
         if (!device->hContext) {
            D3DDDICB_CREATECONTEXTVIRTUAL context = {};
            context.EngineAffinity = 1;
            const HRESULT created = device->KTCallbacks.pfnCreateContextVirtualCb(device->hDevice, &context);
            if (FAILED(created) || !context.hContext)
               return FAILED(created) ? created : DXGI_ERROR_DRIVER_INTERNAL_ERROR;
            device->hContext = context.hContext;
         }
         const HRESULT ready = FlushAndOrderDxgiPresent(device);
         if (FAILED(ready))
            return ready;
         DXGIDDICB_PRESENT present = {};
         present.hSrcAllocation = pSrcResource->runtime_allocation;
         present.hContext = device->hContext;
         present.pDXGIContext = pPresentData->pDXGIContext;
         return callbacks->pfnPresentCb(device->hDevice, &present);
      }
   }

   if (pSrcResource && !pDstResource && pPresentData->Flags.Blt && !pPresentData->Flags.Flip &&
       pSrcResource->scanout_primary && pSrcResource->resource && !pPresentData->SrcSubResourceIndex)
      return FlushForDxgi(device->pipe);

   if (!device->pipe->screen->flush_frontbuffer) {
      static LONG reported;
      if (InterlockedExchange(&reported, 1) == 0)
         fprintf(stderr, "MALI_DXGI_PRESENT no_frontbuffer flags=%x\n",
                 pPresentData->Flags.Value);
      return DXGI_ERROR_UNSUPPORTED;
   }

   device->pipe->flush(device->pipe, NULL, 0);
   mali_drm_flush_wddm_batch();
   device->pipe->screen->flush_frontbuffer(device->pipe->screen, device->pipe, 
      pSrcResource->resource, 0, 0, pPresentData->pDXGIContext, 0, NULL);

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _GetGammaCaps --
 *
 *    Return gamma capabilities.
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_GetGammaCaps( DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *GetCaps )
{
   LOG_ENTRYPOINT();

   DXGI_GAMMA_CONTROL_CAPABILITIES *pCaps;

   pCaps = GetCaps->pGammaCapabilities;

   pCaps->ScaleAndOffsetSupported = false;
   pCaps->MinConvertedValue = 0.0;
   pCaps->MaxConvertedValue = 1.0;
   pCaps->NumGammaControlPoints = 17;

   for (UINT i = 0; i < pCaps->NumGammaControlPoints; i++) {
      pCaps->ControlPointPositions[i] = (float)i / (float)(pCaps->NumGammaControlPoints - 1);
   }

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _SetDisplayMode --
 *
 *    Set the resource that is used to scan out to the display.
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_SetDisplayMode( DXGI_DDI_ARG_SETDISPLAYMODE *SetDisplayMode )
{
   LOG_ENTRYPOINT();

   Device *device = CastDevice(SetDisplayMode->hDevice);
   Resource *primary = CastResource(SetDisplayMode->hResource);
   if (!device || !primary || !primary->scanout_primary ||
       !primary->runtime_allocation || SetDisplayMode->SubResourceIndex ||
       !device->KTCallbacks.pfnSetDisplayModeCb)
      return DXGI_ERROR_UNSUPPORTED;

   D3DDDICB_SETDISPLAYMODE mode = {};
   mode.hPrimaryAllocation = primary->runtime_allocation;
   return device->KTCallbacks.pfnSetDisplayModeCb(device->hDevice, &mode);
}


/*
 * ----------------------------------------------------------------------
 *
 * _SetResourcePriority --
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_SetResourcePriority( DXGI_DDI_ARG_SETRESOURCEPRIORITY *SetResourcePriority )
{
   LOG_ENTRYPOINT();

   Device *device = CastDevice(SetResourcePriority->hDevice);
   Resource *resource = CastResource(SetResourcePriority->hResource);
   if (!device || !resource)
      return E_INVALIDARG;
   if (!resource->runtime_allocation)
      return S_OK;
   if (!device->KTCallbacks.pfnSetPriorityCb)
      return DXGI_ERROR_UNSUPPORTED;

   D3DDDICB_SETPRIORITY priority = {};
   priority.NumAllocations = 1;
   priority.HandleList = &resource->runtime_allocation;
   priority.pPriorities = &SetResourcePriority->Priority;
   return device->KTCallbacks.pfnSetPriorityCb(device->hDevice, &priority);
}


/*
 * ----------------------------------------------------------------------
 *
 * _QueryResourceResidency --
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_QueryResourceResidency( DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *QueryResourceResidency )
{
   LOG_ENTRYPOINT();

   Device *device = CastDevice(QueryResourceResidency->hDevice);
   if (!device || (QueryResourceResidency->Resources &&
                   (!QueryResourceResidency->pResources || !QueryResourceResidency->pStatus)))
      return E_INVALIDARG;

   for (SIZE_T i = 0; i < QueryResourceResidency->Resources; ++i) {
      Resource *resource = CastResource(QueryResourceResidency->pResources[i]);
      if (!resource)
         return E_INVALIDARG;
      if (!resource->runtime_allocation) {
         QueryResourceResidency->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
         continue;
      }
      if (!device->KTCallbacks.pfnQueryResidencyCb)
         return DXGI_ERROR_UNSUPPORTED;

      D3DDDI_RESIDENCYSTATUS status = {};
      D3DDDICB_QUERYRESIDENCY query = {};
      query.NumAllocations = 1;
      query.HandleList = &resource->runtime_allocation;
      query.pResidencyStatus = &status;
      const HRESULT result = device->KTCallbacks.pfnQueryResidencyCb(device->hDevice, &query);
      if (FAILED(result))
         return result;

      switch (status) {
      case D3DDDI_RESIDENCYSTATUS_RESIDENTINGPUMEMORY:
         QueryResourceResidency->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
         break;
      case D3DDDI_RESIDENCYSTATUS_RESIDENTINSHAREDMEMORY:
         QueryResourceResidency->pStatus[i] = DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY;
         break;
      case D3DDDI_RESIDENCYSTATUS_NOTRESIDENT:
         QueryResourceResidency->pStatus[i] = DXGI_DDI_RESIDENCY_EVICTED_TO_DISK;
         break;
      default:
         return E_FAIL;
      }
   }
   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _RotateResourceIdentities --
 *
 *    Rotate a list of resources by recreating their views with
 *    the updated rotations.
 *
 * ----------------------------------------------------------------------
 */

static bool
ResourceInRotationSet(const Resource *target,
                      const DXGI_DDI_HRESOURCE *resources,
                      UINT count)
{
   if (!target)
      return false;
   for (UINT i = 0; i < count; ++i) {
      if (CastResource(resources[i]) == target)
         return true;
   }
   return false;
}

HRESULT APIENTRY
_RotateResourceIdentities( DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *RotateResourceIdentities )
{
   LOG_ENTRYPOINT();

   if (!RotateResourceIdentities)
      return E_INVALIDARG;
   const UINT count = RotateResourceIdentities->Resources;
   if (count <= 1)
      return S_OK;
   if (!RotateResourceIdentities->pResources)
      return E_INVALIDARG;

   Device *device = CastDevice(RotateResourceIdentities->hDevice);
   if (!device || !device->pipe)
      return E_INVALIDARG;
   struct pipe_context *pipe = device->pipe;

   for (UINT i = 0; i < count; ++i) {
      Resource *r = CastResource(RotateResourceIdentities->pResources[i]);
      if (!r || !r->resource)
         return E_INVALIDARG;
   }

   /* Submit any pending draws against the pre-rotation backing buffers
    * before exchanging underlying allocations and views. */
   pipe->flush(pipe, NULL, 0);
   mali_drm_flush_wddm_batch();

   /* Rotate underlying backing allocations and pipe_resources left by 1
    * ([0..N-1] <- [1..N-1, 0]). Per WDDM RotateResourceIdentitiesDXGI,
    * runtime resource handles (shared_runtime_resource) are NOT swapped. */
   Resource *first = CastResource(RotateResourceIdentities->pResources[0]);
   struct pipe_resource *first_res = first->resource;
   D3DKMT_HANDLE first_alloc = first->runtime_allocation;
   bool first_primary = first->scanout_primary;

   for (UINT i = 0; i + 1 < count; ++i) {
      Resource *dst = CastResource(RotateResourceIdentities->pResources[i]);
      Resource *src = CastResource(RotateResourceIdentities->pResources[i + 1]);
      dst->resource = src->resource;
      dst->runtime_allocation = src->runtime_allocation;
      dst->scanout_primary = src->scanout_primary;
   }

   Resource *last = CastResource(RotateResourceIdentities->pResources[count - 1]);
   last->resource = first_res;
   last->runtime_allocation = first_alloc;
   last->scanout_primary = first_primary;

   bool stage_dirty[MESA_SHADER_STAGES] = {};
   for (UINT i = 0; i < count; ++i) {
      Resource *r = CastResource(RotateResourceIdentities->pResources[i]);
      r->rotated = true;
      if (r->rtv_list.next) {
         list_for_each_entry(RenderTargetView, rtv, &r->rtv_list, link) {
            pipe_resource_reference(&rtv->surface.texture, r->resource);
         }
      }
      if (r->dsv_list.next) {
         list_for_each_entry(DepthStencilView, dsv, &r->dsv_list, link) {
            pipe_resource_reference(&dsv->surface.texture, r->resource);
         }
      }
      if (r->srv_list.next) {
         list_for_each_entry(ShaderResourceView, srv, &r->srv_list, link) {
            struct pipe_sampler_view *old_view = srv->handle;
            struct pipe_sampler_view *new_view =
               r->resource ? pipe->create_sampler_view(pipe, r->resource, &srv->tmpl) : NULL;
            srv->handle = new_view;
            for (unsigned s = 0; s < MESA_SHADER_STAGES; ++s) {
               for (unsigned slot = 0; slot < PIPE_MAX_SHADER_SAMPLER_VIEWS; ++slot) {
                  if (device->bound_srvs[s][slot] == srv) {
                     device->sampler_views[s][slot] = new_view;
                     stage_dirty[s] = true;
                  }
               }
            }
            if (old_view)
               pipe->sampler_view_release(pipe, old_view);
         }
      }
   }

   bool fb_dirty = false;
   for (unsigned i = 0; i < PIPE_MAX_COLOR_BUFS; ++i) {
      RenderTargetView *rtv = device->bound_rtvs[i];
      if (rtv && ResourceInRotationSet(rtv->owner, RotateResourceIdentities->pResources, count)) {
         pipe_resource_reference(&device->fb.cbufs[i].texture, rtv->surface.texture);
         if (rtv->surface.texture)
            device->fb.cbufs[i] = rtv->surface;
         fb_dirty = true;
      }
   }
   if (device->bound_dsv &&
       ResourceInRotationSet(device->bound_dsv->owner, RotateResourceIdentities->pResources, count)) {
      pipe_resource_reference(&device->fb.zsbuf.texture, device->bound_dsv->surface.texture);
      if (device->bound_dsv->surface.texture)
         device->fb.zsbuf = device->bound_dsv->surface;
      fb_dirty = true;
   }
   if (fb_dirty) {
      unsigned width, height;
      util_framebuffer_min_size(&device->fb, &width, &height);
      device->fb.width = width;
      device->fb.height = height;
      pipe->set_framebuffer_state(pipe, &device->fb);
   }

   for (unsigned s = 0; s < MESA_SHADER_STAGES; ++s) {
      if (stage_dirty[s]) {
         pipe->set_sampler_views(pipe, (enum mesa_shader_stage)s, 0,
                                 PIPE_MAX_SHADER_SAMPLER_VIEWS, 0,
                                 device->sampler_views[s]);
      }
   }

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _Blt --
 *
 *    Do a blt between two subresources. Apply MSAA resolve, format
 *    conversion and stretching.
 *
 * ----------------------------------------------------------------------
 */

static bool
DxgiBltColorFormat(enum pipe_format format)
{
   switch (util_format_linear(format)) {
   case PIPE_FORMAT_B8G8R8A8_UNORM:
   case PIPE_FORMAT_B8G8R8X8_UNORM:
   case PIPE_FORMAT_R8G8B8A8_UNORM:
      return true;
   default:
      return false;
   }
}

HRESULT APIENTRY
_Blt(DXGI_DDI_ARG_BLT *Blt)
{
   LOG_ENTRYPOINT();

   if (!Blt)
      return E_INVALIDARG;

   Device *device = CastDevice(Blt->hDevice);
   Resource *source = CastResource(Blt->hSrcResource);
   Resource *destination = CastResource(Blt->hDstResource);
   const auto flags = Blt->Flags;
   if (DxgiTraceEnabled()) {
      fprintf(stderr, "MALI_DXGI_TRACE Blt flags=0x%x rot=%u src=%p(alloc=0x%x) dst=%p(alloc=0x%x prim=%u) rect=[%d,%d,%d,%d]\n",
              flags.Value, (unsigned)Blt->Rotate, source,
              source ? source->runtime_allocation : 0,
              destination, destination ? destination->runtime_allocation : 0,
              destination ? (unsigned)destination->scanout_primary : 0,
              Blt->DstLeft, Blt->DstTop, Blt->DstRight, Blt->DstBottom);
   }
   if (!device || !device->pipe || !source || !destination || flags.Reserved ||
       Blt->Rotate < DXGI_DDI_MODE_ROTATION_IDENTITY ||
       Blt->Rotate > DXGI_DDI_MODE_ROTATION_ROTATE270 ||
       Blt->SrcSubresource || Blt->DstSubresource ||
       !destination->runtime_allocation ||
       (!flags.Present && !destination->scanout_primary)) {
      static LONG reported;
      if (InterlockedExchange(&reported, 1) == 0)
         fprintf(stderr, "MALI_DXGI_BLT unsupported flags=%x rotation=%u src_sub=%u dst_sub=%u src_shared=%u dst_shared=%u\n",
                 flags.Value, (unsigned)Blt->Rotate, Blt->SrcSubresource, Blt->DstSubresource,
                 (unsigned)(source && source->shared_runtime_resource),
                 (unsigned)(destination && destination->shared_runtime_resource));
      return DXGI_ERROR_UNSUPPORTED;
   }

   struct pipe_resource *src = source->resource;
   struct pipe_resource *dst = destination->resource;
   if (!src || !dst || src == dst || src->target != PIPE_TEXTURE_2D || dst->target != PIPE_TEXTURE_2D ||
       !DxgiBltColorFormat(src->format) || !DxgiBltColorFormat(dst->format) ||
       (!flags.Convert && util_format_linear(src->format) != util_format_linear(dst->format)) ||
       (src->nr_samples > 1) != bool(flags.Resolve) || dst->nr_samples > 1 ||
       src->last_level || dst->last_level ||
       Blt->DstRight <= Blt->DstLeft || Blt->DstBottom <= Blt->DstTop ||
       Blt->DstRight > dst->width0 || Blt->DstBottom > dst->height0) {
      static LONG reported;
      if (InterlockedExchange(&reported, 1) == 0)
         fprintf(stderr, "MALI_DXGI_BLT unsupported resources src_format=%u dst_format=%u\n",
                 src ? (unsigned)src->format : 0, dst ? (unsigned)dst->format : 0);
      return DXGI_ERROR_UNSUPPORTED;
   }

   const unsigned width = Blt->DstRight - Blt->DstLeft;
   const unsigned height = Blt->DstBottom - Blt->DstTop;
   const unsigned quarterTurns = Blt->Rotate - DXGI_DDI_MODE_ROTATION_IDENTITY;
   const unsigned rotatedWidth = quarterTurns & 1 ? src->height0 : src->width0;
   const unsigned rotatedHeight = quarterTurns & 1 ? src->width0 : src->height0;
   if (!flags.Stretch && (width != rotatedWidth || height != rotatedHeight)) {
      static LONG reported;
      if (InterlockedExchange(&reported, 1) == 0)
         fprintf(stderr, "MALI_DXGI_BLT unsupported size src=%ux%u dst=%ux%u\n",
                 src->width0, src->height0, width, height);
      return DXGI_ERROR_UNSUPPORTED;
   }

   struct pipe_context *pipe = device->pipe;
   struct pipe_screen *screen = pipe->screen;
   if (flags.Resolve && !screen->caps.texture_multisample)
      return DXGI_ERROR_UNSUPPORTED;

   /* DXGI preserves encoded sRGB values when the destination is linear UNORM. */
   const enum pipe_format srcFormat = util_format_is_srgb(dst->format) ? src->format :
                                                                        util_format_linear(src->format);
   if (!screen->is_format_supported(screen, srcFormat, src->target, src->nr_samples,
                                    src->nr_storage_samples, PIPE_BIND_SAMPLER_VIEW) ||
       !screen->is_format_supported(screen, dst->format, dst->target, dst->nr_samples,
                                    dst->nr_storage_samples, PIPE_BIND_RENDER_TARGET))
      return DXGI_ERROR_UNSUPPORTED;

   struct pipe_blit_info info = {};
   info.src.resource = src;
   info.src.format = srcFormat;
   u_box_origin_2d(src->width0, src->height0, &info.src.box);
   info.dst.resource = dst;
   info.dst.format = dst->format;
   u_box_2d(Blt->DstLeft, Blt->DstTop, width, height, &info.dst.box);
   info.mask = PIPE_MASK_RGBA;
   info.filter = flags.Stretch ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
   /* Gallium resolves the samples in the same draw that writes the
    * destination, including scaling or a format conversion if requested. */
   if (quarterTurns) {
      if (!panfrost_blitter_blit_rotated(pipe, &info, quarterTurns))
         return DXGI_ERROR_UNSUPPORTED;
   } else {
      pipe->blit(pipe, &info);
   }
   if (!destination->gdi_compatible && !destination->scanout_primary) {
      pipe->flush(pipe, NULL, 0);
      mali_drm_flush_wddm_batch();
   } else {
      const HRESULT flushed = FlushForDxgi(pipe);
      if (FAILED(flushed))
         return flushed;
   }
   static LONG reported;
   if (InterlockedExchange(&reported, 1) == 0)
      fprintf(stderr, "MALI_DXGI_REDIRECTION blit %ux%u to %ux%u\n",
              src->width0, src->height0, width, height);
   return S_OK;
}
