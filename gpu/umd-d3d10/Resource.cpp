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
 * Resource.cpp --
 *    Functions that manipulate GPU resources.
 */


#include "Resource.h"
#include "../../drivers/panfrost/pan_public.h"
#include "mali_wddm_allocation.h"
#include "Format.h"
#include "State.h"
#include "Query.h"

#include "Debug.h"

#include "util/u_math.h"
#include "util/u_rect.h"
#include "util/u_surface.h"
#include <stdio.h>


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateResourceSize --
 *
 *    The CalcPrivateResourceSize function determines the size of
 *    the user-mode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the
 *    size of the resource video memory).
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateResourceSize(D3D10DDI_HDEVICE hDevice,                                // IN
                        __in const D3D10DDIARG_CREATERESOURCE *pCreateResource)  // IN
{
   LOG_ENTRYPOINT();
   return sizeof(Resource);
}


SIZE_T APIENTRY
CalcPrivateResourceSize11(D3D10DDI_HDEVICE hDevice,                                // IN
                          __in const D3D11DDIARG_CREATERESOURCE *pCreateResource)  // IN
{
   LOG_ENTRYPOINT();
   return sizeof(Resource);
}


static pipe_resource_usage
translate_resource_usage(UINT usage)
{
   pipe_resource_usage resource_usage = PIPE_USAGE_DEFAULT;

   switch (usage) {
   case D3D10_DDI_USAGE_DEFAULT:
      resource_usage = PIPE_USAGE_DEFAULT;
      break;
   case D3D10_DDI_USAGE_IMMUTABLE:
      resource_usage = PIPE_USAGE_IMMUTABLE;
      break;
   case D3D10_DDI_USAGE_DYNAMIC:
      resource_usage = PIPE_USAGE_DYNAMIC;
      break;
   case D3D10_DDI_USAGE_STAGING:
      resource_usage = PIPE_USAGE_STAGING;
      break;
   default:
      assert(0);
      break;
   }

   return resource_usage;
}


static unsigned
translate_resource_flags(UINT flags)
{
   unsigned bind = 0;

   if (flags & D3D10_DDI_BIND_VERTEX_BUFFER)
      bind |= PIPE_BIND_VERTEX_BUFFER;

   if (flags & D3D10_DDI_BIND_INDEX_BUFFER)
      bind |= PIPE_BIND_INDEX_BUFFER;

   if (flags & D3D10_DDI_BIND_CONSTANT_BUFFER)
      bind |= PIPE_BIND_CONSTANT_BUFFER;

   if (flags & D3D10_DDI_BIND_SHADER_RESOURCE)
      bind |= PIPE_BIND_SAMPLER_VIEW;

   if (flags & D3D10_DDI_BIND_RENDER_TARGET)
      bind |= PIPE_BIND_RENDER_TARGET;

   if (flags & D3D10_DDI_BIND_DEPTH_STENCIL)
      bind |= PIPE_BIND_DEPTH_STENCIL;

   if (flags & D3D10_DDI_BIND_STREAM_OUTPUT)
      bind |= PIPE_BIND_STREAM_OUTPUT;

   if (flags & D3D10_DDI_BIND_PRESENT)
      bind |= PIPE_BIND_DISPLAY_TARGET;

   if (flags & D3D11_DDI_BIND_UNORDERED_ACCESS)
      bind |= PIPE_BIND_SHADER_BUFFER;

   return bind;
}


static enum pipe_texture_target
translate_texture_target( D3D10DDIRESOURCE_TYPE ResourceDimension,
                             UINT ArraySize)
{
   assert(ArraySize >= 1);
   switch(ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER:
      assert(ArraySize == 1);
      return PIPE_BUFFER;
   case D3D10DDIRESOURCE_TEXTURE1D:
      return ArraySize > 1 ? PIPE_TEXTURE_1D_ARRAY : PIPE_TEXTURE_1D;
   case D3D10DDIRESOURCE_TEXTURE2D:
      return ArraySize > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
   case D3D10DDIRESOURCE_TEXTURE3D:
      assert(ArraySize == 1);
      return PIPE_TEXTURE_3D;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      assert(ArraySize % 6 == 0);
      return ArraySize > 6 ? PIPE_TEXTURE_CUBE_ARRAY : PIPE_TEXTURE_CUBE;
   default:
      assert(0);
      return PIPE_TEXTURE_1D;
   }
}


static void
subResourceBox(struct pipe_resource *resource, // IN
                 UINT SubResource,  // IN
                 unsigned *pLevel, // OUT
                 struct pipe_box *pBox)   // OUT
{
   UINT MipLevels = resource->last_level + 1;
   unsigned layer;
   unsigned width;
   unsigned height;
   unsigned depth;

   *pLevel = SubResource % MipLevels;
   layer = SubResource / MipLevels;

   width  = u_minify(resource->width0,  *pLevel);
   height = u_minify(resource->height0, *pLevel);
   depth  = u_minify(resource->depth0,  *pLevel);

   pBox->x = 0;
   pBox->y = 0;
   pBox->z = 0 + layer;
   pBox->width  = width;
   pBox->height = height;
   pBox->depth  = depth;
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateResource --
 *
 *    The CreateResource function creates a resource.
 *
 * ----------------------------------------------------------------------
 */

static bool
MaliSharedDebugEnabled(void)
{
   static int cached = -1;
   if (cached < 0) {
      char buf[8] = {};
      DWORD n = GetEnvironmentVariableA("MALI_WDDM_DEBUG_SHARED", buf, sizeof(buf));
      cached = (n == 1 && buf[0] == '1') ? 1 : 0;
   }
   return cached != 0;
}

static void
ReleaseSharedAllocation(Device *device, HANDLE resource)
{
   D3DDDICB_DEALLOCATE args = {};
   args.hResource = resource;
   const HRESULT hr = device->KTCallbacks.pfnDeallocateCb(device->hDevice, &args);
   if (FAILED(hr) && MaliSharedDebugEnabled())
      fprintf(stderr, "MALI_SHARED_BGRA deallocate=%08lx\n", (unsigned long)hr);
}

struct SharedResourceRelease {
   HANDLE runtime;
   struct pipe_resource *resource;
   SharedResourceRelease *next;
};

static void
QueueSharedRelease(Device *device, Resource *resource)
{
   SharedResourceRelease *entry = resource->shared_release;
   entry->runtime = resource->shared_runtime_resource;
   entry->resource = resource->resource;
   resource->shared_runtime_resource = NULL;
   resource->shared_release = NULL;
   resource->resource = NULL;
   AcquireSRWLockExclusive(&device->shared_paging_lock);
   entry->next = device->pending_shared_releases;
   device->pending_shared_releases = entry;
   ReleaseSRWLockExclusive(&device->shared_paging_lock);
}

extern "C" void __cdecl mali_drm_drain_wddm(void);
extern "C" void __cdecl mali_drm_flush_wddm_batch(void);

void
FlushSharedResources(Device *device)
{
   /* DestroyResource can race the immediate context. This flush owns the
    * resources queued before it starts and submits their last use first. */
   AcquireSRWLockExclusive(&device->shared_paging_lock);
   SharedResourceRelease *release = device->pending_shared_releases;
   device->pending_shared_releases = NULL;
   ReleaseSRWLockExclusive(&device->shared_paging_lock);

   struct pipe_context *pipe = device->pipe;
   if (release) {
      struct pipe_fence_handle *fence = NULL;
      pipe->flush(pipe, &fence, 0);
      if (fence) {
         struct pipe_screen *screen = pipe->screen;
         screen->fence_finish(screen, pipe, fence, 5000000000ull);
         screen->fence_reference(screen, &fence, NULL);
      }
      /* Ensure all in-flight async GPU work across contexts finishes before
       * ReleaseSharedAllocation (pfnDeallocateCb) unmaps the runtime GPU VA. */
      mali_drm_drain_wddm();
   } else {
      pipe->flush(pipe, NULL, 0);
      mali_drm_flush_wddm_batch();
   }
   for (SharedResourceRelease *cur = release; cur; cur = cur->next)
      pipe_resource_reference(&cur->resource, NULL);
   while (release) {
      SharedResourceRelease *next = release->next;
      ReleaseSharedAllocation(device, release->runtime);
      free(release);
      release = next;
   }
}

static bool
EnsureSharedPaging(Device *device)
{
   auto &callbacks = device->KTCallbacks;
   if (!callbacks.pfnCreatePagingQueueCb || !callbacks.pfnDestroyPagingQueueCb ||
       !callbacks.pfnMapGpuVirtualAddressCb || !callbacks.pfnFreeGpuVirtualAddressCb ||
       !callbacks.pfnMakeResidentCb) {
      fputs("MALI_SHARED_BGRA missing WDDM paging callbacks\n", stderr);
      return false;
   }

   AcquireSRWLockExclusive(&device->shared_paging_lock);
   auto &paging = device->shared_paging;
   if (!paging.hPagingQueue) {
      D3DDDICB_CREATEPAGINGQUEUE create = {};
      create.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
      const HRESULT hr = callbacks.pfnCreatePagingQueueCb(device->hDevice, &create);
      if (FAILED(hr) || MaliSharedDebugEnabled())
         fprintf(stderr, "MALI_SHARED_BGRA paging=%08lx queue=%08x\n",
                 (unsigned long)hr, create.hPagingQueue);
      if (SUCCEEDED(hr) && create.hPagingQueue && create.FenceValueCPUVirtualAddress)
         paging = create;
      else if (SUCCEEDED(hr) && create.hPagingQueue) {
         D3DDDI_DESTROYPAGINGQUEUE destroy = {};
         destroy.hPagingQueue = create.hPagingQueue;
         const HRESULT cleanup = callbacks.pfnDestroyPagingQueueCb(device->hDevice, &destroy);
         if (FAILED(cleanup))
            fprintf(stderr, "MALI_SHARED_BGRA partial paging cleanup=%08lx\n", (unsigned long)cleanup);
      }
   }
   const bool ready = paging.hPagingQueue != 0;
   ReleaseSRWLockExclusive(&device->shared_paging_lock);
   return ready;
}

static bool
WaitForSharedPaging(Device *device, UINT64 ticket)
{
   const auto &paging = device->shared_paging;
   const volatile UINT64 *completed = static_cast<const volatile UINT64 *>(paging.FenceValueCPUVirtualAddress);
   if (!ticket || (completed && *completed >= ticket))
      return true;
   if (!completed)
      return false;
   for (UINT spin = 0; spin < 4000u; ++spin) {
      if (*completed >= ticket)
         return true;
      YieldProcessor();
   }

   const auto wait_callback = device->KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb;
   if (wait_callback && paging.hSyncObject) {
      HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
      if (!event)
         return false;

      D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {};
      wait.ObjectCount = 1;
      wait.ObjectHandleArray = &paging.hSyncObject;
      wait.FenceValueArray = &ticket;
      wait.hAsyncEvent = event;
      const HRESULT hr = wait_callback(device->hDevice, &wait);
      const bool signaled = SUCCEEDED(hr) && WaitForSingleObject(event, 5000) == WAIT_OBJECT_0;
      CloseHandle(event);
      return signaled && *completed >= ticket;
   }

   // Older runtimes may omit the monitored-fence callback.
   const ULONGLONG until = GetTickCount64() + 5000;
   while (*completed < ticket && GetTickCount64() < until)
      Sleep(1);
   return *completed >= ticket;
}

static struct pipe_resource *
ImportSharedBgra(Device *device, D3DKMT_HANDLE allocation,
                 const struct pipe_resource *templat, const MALI_WDDM_BGRA_ALLOCATION &desc)
{
   if (!allocation || !EnsureSharedPaging(device))
      return NULL;

   auto &callbacks = device->KTCallbacks;
   auto &paging = device->shared_paging;
   D3DDDI_MAPGPUVIRTUALADDRESS map = {};
   map.hPagingQueue = paging.hPagingQueue;
   map.hAllocation = allocation;
   map.SizeInPages = desc.Base.AllocationSize / desc.Base.Alignment;
   map.Protection.Write = TRUE;
   const HRESULT mapped = callbacks.pfnMapGpuVirtualAddressCb(device->hDevice, &map);
   if ((FAILED(mapped) && mapped != E_PENDING) || !map.VirtualAddress) {
      fprintf(stderr, "MALI_SHARED_BGRA map=%08lx va=%llx\n", (unsigned long)mapped,
              (unsigned long long)map.VirtualAddress);
      return NULL;
   }

   D3DDDI_MAKERESIDENT resident = {};
   resident.hPagingQueue = paging.hPagingQueue;
   resident.NumAllocations = 1;
   resident.AllocationList = &allocation;
   const HRESULT made = callbacks.pfnMakeResidentCb(device->hDevice, &resident);
   struct pipe_resource *surface = NULL;
   if (SUCCEEDED(made) || made == E_PENDING) {
      const UINT64 ticket = MAX2(map.PagingFenceValue, resident.PagingFenceValue);
      if (WaitForSharedPaging(device, ticket))
         surface = panfrost_resource_from_runtime(device->pipe->screen, templat,
                                                  map.VirtualAddress, desc.Base.AllocationSize,
                                                  desc.RowPitch);
   } else {
      fprintf(stderr, "MALI_SHARED_BGRA resident=%08lx\n", (unsigned long)made);
   }
   if (!surface) {
      D3DDDICB_FREEGPUVIRTUALADDRESS unmap = {};
      unmap.BaseAddress = map.VirtualAddress;
      unmap.Size = desc.Base.AllocationSize;
      const HRESULT hr = callbacks.pfnFreeGpuVirtualAddressCb(device->hDevice, &unmap);
      if (FAILED(hr))
         fprintf(stderr, "MALI_SHARED_BGRA unmap=%08lx\n", (unsigned long)hr);
   }
   return surface;
}

static HRESULT
CreateRuntimeSurface(Device *device, struct pipe_resource *templat, Resource *resource,
                     HANDLE rtResource, D3DDDI_ALLOCATIONINFO2 &info,
                     const MALI_WDDM_BGRA_ALLOCATION &layout)
{
   if (!rtResource || !device->KTCallbacks.pfnAllocateCb || !device->KTCallbacks.pfnDeallocateCb)
      return DXGI_ERROR_UNSUPPORTED;

   auto *release = (SharedResourceRelease *)malloc(sizeof(SharedResourceRelease));
   if (!release)
      return E_OUTOFMEMORY;
   D3DDDICB_ALLOCATE allocate = {};
   allocate.hResource = rtResource;
   allocate.NumAllocations = 1;
   allocate.pAllocationInfo2 = &info;
   const HRESULT hr = device->KTCallbacks.pfnAllocateCb(device->hDevice, &allocate);
   if (FAILED(hr) || MaliSharedDebugEnabled())
      fprintf(stderr, "MALI_SHARED_BGRA allocate=%08lx km=%08x allocation=%08x\n",
              (unsigned long)hr, allocate.hKMResource, info.hAllocation);
   if (FAILED(hr)) {
      free(release);
      return hr;
   }

   templat->bind |= PIPE_BIND_SHARED;
   resource->resource = ImportSharedBgra(device, info.hAllocation, templat, layout);
   if (!resource->resource) {
      ReleaseSharedAllocation(device, rtResource);
      free(release);
      return DXGI_ERROR_UNSUPPORTED;
   }
   resource->shared_runtime_resource = rtResource;
   resource->runtime_allocation = info.hAllocation;
   resource->scanout_primary = info.Flags.Primary != 0;
   resource->shared_release = release;
   return S_OK;
}

static HRESULT
CreateSharedBgra(Device *device, const D3D10DDIARG_CREATERESOURCE *create,
                 struct pipe_resource *templat, Resource *resource, HANDLE rtResource)
{
   MALI_WDDM_BGRA_ALLOCATION desc = {};
   if (MaliSharedDebugEnabled())
      fprintf(stderr, "MALI_SHARED_BGRA create misc=%x bind=%x usage=%u map=%x format=%u target=%u "
              "samples=%u quality=%u width=%u height=%u depth=%u mips=%u array=%u "
              "primary=%u initial=%u callback=%u\n",
              create->MiscFlags, create->BindFlags, create->Usage, create->MapFlags, create->Format,
              templat->target, templat->nr_samples, create->SampleDesc.Quality, templat->width0,
              templat->height0, templat->depth0, templat->last_level + 1, templat->array_size,
              create->pPrimaryDesc != NULL, create->pInitialDataUP != NULL,
              !!(device->KTCallbacks.pfnAllocateCb && device->KTCallbacks.pfnDeallocateCb));
   const UINT allowedMisc = D3D10_DDI_RESOURCE_MISC_SHARED |
                            D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT |
                            0x00000100u | /* SHARED_KEYEDMUTEX */
                            0x00000200u | /* GDI_COMPATIBLE */
                            0x00000400u | /* RESTRICT_SHARED_RESOURCE */
                            0x00000800u | /* SHARED_NTHANDLE */
                            0x00001000u | /* RESTRICT_SHARED_RESOURCE_DRIVER */
                            0x00020000u | /* DISPLAYABLE_SURFACE */
                            0x00040000u;  /* SHARED_EXCLUSIVE_WRITER */
   const bool isShared = (create->MiscFlags & (D3D10_DDI_RESOURCE_MISC_SHARED | 0x00000800u)) != 0;
   const bool isPresent = (create->BindFlags & D3D10_DDI_BIND_PRESENT) != 0;
   const bool disallowedPrimary = create->pPrimaryDesc &&
                                  !(create->pPrimaryDesc->Flags & DXGI_DDI_PRIMARY_OPTIONAL);
   if (disallowedPrimary ||
       create->Usage != D3D10_DDI_USAGE_DEFAULT || create->MapFlags ||
       (!isShared && !isPresent) ||
       (create->MiscFlags & ~allowedMisc) ||
       (create->Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
        create->Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
        create->Format != DXGI_FORMAT_B8G8R8X8_UNORM &&
        create->Format != DXGI_FORMAT_B8G8R8X8_UNORM_SRGB &&
        create->Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
        create->Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ||
       templat->target != PIPE_TEXTURE_2D ||
       templat->nr_samples != 1 || create->SampleDesc.Quality || templat->depth0 != 1 ||
       templat->last_level || templat->array_size != 1 ||
       !MaliWddmDescribeBgra(templat->width0, templat->height0, &desc))
      return DXGI_ERROR_UNSUPPORTED;

   if (create->Format != DXGI_FORMAT_B8G8R8A8_UNORM)
      desc.Reserved = (uint32_t)create->Format;

   D3DDDI_ALLOCATIONINFO2 info = {};
   info.pPrivateDriverData = &desc;
   info.PrivateDriverDataSize = sizeof(desc);
   const HRESULT hr = CreateRuntimeSurface(device, templat, resource, rtResource, info, desc);
   if (SUCCEEDED(hr))
      resource->gdi_compatible = (create->MiscFlags & 0x00000200u) != 0;
   return hr;
}

static bool
IsSupportedScaledScanout(UINT panelW, UINT panelH, UINT w, UINT h)
{
   if (!panelW || !panelH || !w || !h || w > panelW || h > panelH)
      return false;
   if (w == panelW && h == panelH)
      return true;
   static const UINT kModes[][2] = {
      { 1080u, 1728u },
      { 1050u, 1680u },
      {  900u, 1440u },
      {  800u, 1280u },
      {  720u, 1280u },
      {  768u, 1024u },
      {  600u,  960u },
      {  600u,  800u },
   };
   for (size_t i = 0; i < sizeof(kModes) / sizeof(kModes[0]); ++i) {
      if (kModes[i][0] == w && kModes[i][1] == h)
         return true;
   }
   return false;
}

static bool
DescribeScanoutPrimary(const MALI_WDDM_UMD_PRIVATE_INFO &mode, DXGI_FORMAT format,
                       UINT width, UINT height, MALI_WDDM_PRIMARY_ALLOCATION *desc)
{
   if (mode.ScanoutMagic != MALI_WDDM_SCANOUT_INFO_MAGIC || !width || !height ||
       !IsSupportedScaledScanout(mode.Width, mode.Height, width, height) ||
       !mode.RefreshNumerator || !mode.RefreshDenominator ||
       (format != DXGI_FORMAT_B8G8R8A8_UNORM && format != DXGI_FORMAT_B8G8R8X8_UNORM))
      return false;

   const UINT pitch = (width == mode.Width && height == mode.Height)
                      ? mode.Pitch : MaliWddmBgraRowPitch(width);
   if (pitch != MaliWddmBgraRowPitch(width))
      return false;

   const UINT64 size = ((UINT64)pitch * height + 4095u) & ~4095ull;
   const uint32_t legacyFormat = format == DXGI_FORMAT_B8G8R8A8_UNORM ? D3DDDIFMT_A8R8G8B8 : D3DDDIFMT_X8R8G8B8;
   *desc = {{sizeof(*desc), MALI_WDDM_SCANOUT_SEGMENT, MTK_ALLOC_FLAG_CPU_VISIBLE, 4096, size},
            width, height, pitch, legacyFormat, mode.RefreshNumerator, mode.RefreshDenominator};
   return true;
}

static HRESULT
CreateScanoutPrimary(Device *device, struct pipe_resource *templat, Resource *resource,
                     HANDLE rtResource, MALI_WDDM_PRIMARY_ALLOCATION &desc)
{
   D3DDDI_ALLOCATIONINFO2 info = {};
   info.Flags.Primary = 1;
   info.pPrivateDriverData = &desc;
   info.PrivateDriverDataSize = sizeof(desc);
   const MALI_WDDM_BGRA_ALLOCATION layout = {desc.Base, desc.Width, desc.Height, desc.Pitch, 0};
   return CreateRuntimeSurface(device, templat, resource, rtResource, info, layout);
}

static bool
UploadTextureViaStaging(struct pipe_context *pipe,
                        struct pipe_resource *dst_resource,
                        unsigned level,
                        const struct pipe_box *box,
                        const void *pSysMemUP,
                        UINT RowPitch,
                        UINT DepthPitch)
{
   if (!pipe || !dst_resource || !box || !pSysMemUP ||
       box->width <= 0 || box->height <= 0 || box->depth <= 0 ||
       dst_resource->target == PIPE_BUFFER)
      return false;

   struct pipe_screen *screen = pipe->screen;
   struct pipe_resource tmpl = {};
   tmpl.target = dst_resource->target;
   tmpl.format = dst_resource->format;
   tmpl.width0 = (unsigned)box->width;
   tmpl.height0 = (unsigned)box->height;
   tmpl.depth0 = (dst_resource->target == PIPE_TEXTURE_3D) ? (unsigned)box->depth : 1u;
   tmpl.array_size = (dst_resource->target == PIPE_TEXTURE_3D) ? 1u : (unsigned)box->depth;
   tmpl.last_level = 0;
   tmpl.nr_samples = 1;
   tmpl.nr_storage_samples = 1;
   tmpl.usage = PIPE_USAGE_STAGING;
   tmpl.bind = PIPE_BIND_LINEAR | PIPE_BIND_SAMPLER_VIEW;

   struct pipe_resource *staging = screen->resource_create(screen, &tmpl);
   if (!staging)
      return false;

   struct pipe_box src_box = {};
   src_box.x = 0;
   src_box.y = 0;
   src_box.z = 0;
   src_box.width = box->width;
   src_box.height = box->height;
   src_box.depth = box->depth;

   struct pipe_transfer *transfer = NULL;
   void *map = pipe->texture_map(pipe, staging, 0,
                                 PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                 &src_box, &transfer);
   if (!map) {
      pipe_resource_reference(&staging, NULL);
      return false;
   }

   for (int z = 0; z < box->depth; ++z) {
      uint8_t *dst = (uint8_t *)map + z * transfer->layer_stride;
      const uint8_t *src = (const uint8_t *)pSysMemUP + z * DepthPitch;
      util_copy_rect(dst,
                     dst_resource->format,
                     transfer->stride,
                     0, 0, box->width, box->height,
                     src,
                     RowPitch,
                     0, 0);
   }
   pipe_texture_unmap(pipe, transfer);

   pipe->resource_copy_region(pipe,
                              dst_resource, level,
                              (unsigned)box->x, (unsigned)box->y, (unsigned)box->z,
                              staging, 0,
                              &src_box);
   pipe_resource_reference(&staging, NULL);
   return true;
}

void APIENTRY
CreateResource(D3D10DDI_HDEVICE hDevice,                                // IN
               __in const D3D10DDIARG_CREATERESOURCE *pCreateResource,  // IN
               D3D10DDI_HRESOURCE hResource,                            // IN
               D3D10DDI_HRTRESOURCE hRTResource)                        // IN
{
   LOG_ENTRYPOINT();

   if ((pCreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) ||
       (pCreateResource->pPrimaryDesc &&
        pCreateResource->pPrimaryDesc->Flags & DXGI_DDI_PRIMARY_OPTIONAL)) {

      DebugPrintf("%s(%dx%dx%d hResource=%p)\n",
	       __func__,
	       pCreateResource->pMipInfoList[0].TexelWidth,
	       pCreateResource->pMipInfoList[0].TexelHeight,
	       pCreateResource->pMipInfoList[0].TexelDepth,
	       hResource.pDrvPrivate);
      DebugPrintf("  ResourceDimension = %u\n",
	       pCreateResource->ResourceDimension);
      DebugPrintf("  Usage = %u\n",
	       pCreateResource->Usage);
      DebugPrintf("  BindFlags = 0x%x\n",
	       pCreateResource->BindFlags);
      DebugPrintf("  MapFlags = 0x%x\n",
	       pCreateResource->MapFlags);
      DebugPrintf("  MiscFlags = 0x%x\n",
	       pCreateResource->MiscFlags);
      DebugPrintf("  Format = %s\n",
	       FormatToName(pCreateResource->Format));
      DebugPrintf("  SampleDesc.Count = %u\n", pCreateResource->SampleDesc.Count);
      DebugPrintf("  SampleDesc.Quality = %u\n", pCreateResource->SampleDesc.Quality);
      DebugPrintf("  MipLevels = %u\n", pCreateResource->MipLevels);
      DebugPrintf("  ArraySize = %u\n", pCreateResource->ArraySize);
      DebugPrintf("  pPrimaryDesc = %p\n", pCreateResource->pPrimaryDesc);
      if (pCreateResource->pPrimaryDesc) {
	 DebugPrintf("    Flags = 0x%x\n",
		  pCreateResource->pPrimaryDesc->Flags);
	 DebugPrintf("    VidPnSourceId = %u\n", pCreateResource->pPrimaryDesc->VidPnSourceId);
	 DebugPrintf("    ModeDesc.Width = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.Width);
	 DebugPrintf("    ModeDesc.Height = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.Height);
	 DebugPrintf("    ModeDesc.Format = %u)\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.Format);
	 DebugPrintf("    ModeDesc.RefreshRate.Numerator = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.RefreshRate.Numerator);
	 DebugPrintf("    ModeDesc.RefreshRate.Denominator = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.RefreshRate.Denominator);
	 DebugPrintf("    ModeDesc.ScanlineOrdering = %u\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.ScanlineOrdering);
	 DebugPrintf("    ModeDesc.Rotation = %u\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.Rotation);
	 DebugPrintf("    ModeDesc.Scaling = %u\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.Scaling);
	 DebugPrintf("    DriverFlags = 0x%x\n",
		  pCreateResource->pPrimaryDesc->DriverFlags);
      }

   }

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_screen *screen = pipe->screen;

   Resource *pResource = CastResource(hResource);

   memset(pResource, 0, sizeof *pResource);
   list_inithead(&pResource->rtv_list);
   list_inithead(&pResource->dsv_list);
   list_inithead(&pResource->srv_list);

   MALI_WDDM_PRIMARY_ALLOCATION primaryAllocation = {};
   bool scanout = false;
   if (auto *primary = pCreateResource->pPrimaryDesc) {
      const bool optional = (primary->Flags & DXGI_DDI_PRIMARY_OPTIONAL) != 0;
      const auto &mode = CastDevice(hDevice)->scanout;
      const auto *mip = pCreateResource->pMipInfoList;
      const auto &display = primary->ModeDesc;
      const bool quarterTurn = display.Rotation == DXGI_DDI_MODE_ROTATION_ROTATE90 ||
                               display.Rotation == DXGI_DDI_MODE_ROTATION_ROTATE270;
      const bool sameExtent = mip && display.Width == mip->TexelWidth &&
                              display.Height == mip->TexelHeight;
      const bool rotatedExtent = mip && quarterTurn && display.Width == mip->TexelHeight &&
                                 display.Height == mip->TexelWidth;
      scanout = !primary->VidPnSourceId && (sameExtent || rotatedExtent) &&
                pCreateResource->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
                pCreateResource->Usage == D3D10_DDI_USAGE_DEFAULT && !pCreateResource->MapFlags &&
                pCreateResource->MipLevels == 1 && pCreateResource->ArraySize == 1 &&
                pCreateResource->SampleDesc.Count == 1 && !pCreateResource->SampleDesc.Quality &&
                !pCreateResource->pInitialDataUP &&
                display.Format == pCreateResource->Format &&
                DescribeScanoutPrimary(mode, pCreateResource->Format, mip->TexelWidth,
                                       mip->TexelHeight, &primaryAllocation);
      primary->DriverFlags = scanout ? 0 : DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT;
      if (!scanout && !optional) {
         SetError(hDevice, DXGI_DDI_ERR_UNSUPPORTED);
         return;
      }
   }

   pResource->Format = pCreateResource->Format;
   pResource->MipLevels = pCreateResource->MipLevels;

   struct pipe_resource templat;

   memset(&templat, 0, sizeof templat);

   templat.target     = translate_texture_target( pCreateResource->ResourceDimension,
                                                  pCreateResource->ArraySize );
   pResource->buffer = templat.target == PIPE_BUFFER;

   if (pCreateResource->Format == DXGI_FORMAT_UNKNOWN) {
      assert(pCreateResource->ResourceDimension == D3D10DDIRESOURCE_BUFFER);
      templat.format = PIPE_FORMAT_R8_UINT;
   } else {
      BOOL bindDepthStencil = !!(pCreateResource->BindFlags & D3D10_DDI_BIND_DEPTH_STENCIL);
      templat.format = FormatTranslate(pCreateResource->Format, bindDepthStencil);
   }

   templat.width0     = pCreateResource->pMipInfoList[0].TexelWidth;
   templat.height0    = pCreateResource->pMipInfoList[0].TexelHeight;
   templat.depth0     = pCreateResource->pMipInfoList[0].TexelDepth;
   templat.array_size = pCreateResource->ArraySize;
   templat.last_level = pCreateResource->MipLevels - 1;
   templat.nr_samples = pCreateResource->SampleDesc.Count;
   templat.nr_storage_samples = pCreateResource->SampleDesc.Count;
   templat.bind       = translate_resource_flags(pCreateResource->BindFlags);
   templat.usage      = translate_resource_usage(pCreateResource->Usage);

   if (templat.usage == PIPE_USAGE_STAGING && templat.target == PIPE_TEXTURE_2D &&
       (templat.format == PIPE_FORMAT_B8G8R8A8_UNORM ||
        templat.format == PIPE_FORMAT_B8G8R8X8_UNORM) && templat.nr_samples == 1)
      templat.bind |= PIPE_BIND_LINEAR;

   if (templat.target != PIPE_BUFFER) {
      if (!screen->is_format_supported(screen,
                                       templat.format,
                                       templat.target,
                                       templat.nr_samples,
                                       templat.nr_storage_samples,
                                       templat.bind)) {
         debug_printf("%s: unsupported format %s\n",
                     __func__, util_format_name(templat.format));
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   if (scanout) {
      const HRESULT hr = CreateScanoutPrimary(CastDevice(hDevice), &templat, pResource,
                                              hRTResource.handle, primaryAllocation);
      if (FAILED(hr)) {
         SetError(hDevice, hr);
         return;
      }
   } else if (pCreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) {
      const HRESULT hr = CreateSharedBgra(CastDevice(hDevice), pCreateResource, &templat,
                                          pResource, hRTResource.handle);
      if (FAILED(hr)) {
         SetError(hDevice, hr);
         return;
      }
   } else if (pCreateResource->MiscFlags & 0x00000800u /* SHARED_NTHANDLE */) {
      const HRESULT hr = CreateSharedBgra(CastDevice(hDevice), pCreateResource, &templat,
                                          pResource, hRTResource.handle);
      if (FAILED(hr)) {
         pResource->resource = screen->resource_create(screen, &templat);
      }
   } else if (pCreateResource->BindFlags & D3D10_DDI_BIND_PRESENT) {
      const HRESULT hr = CreateSharedBgra(CastDevice(hDevice), pCreateResource, &templat,
                                          pResource, hRTResource.handle);
      if (FAILED(hr)) {
         pResource->resource = screen->resource_create(screen, &templat);
      }
   } else {
      pResource->resource = screen->resource_create(screen, &templat);
   }
   if (!pResource->resource) {
      DebugPrintf("%s: failed to create resource\n", __func__);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   const UINT numSubResources = pCreateResource->MipLevels * pCreateResource->ArraySize;
   pResource->transfers = (struct pipe_transfer **)calloc(numSubResources, sizeof *pResource->transfers);
   if (!pResource->transfers) {
      pipe_resource_reference(&pResource->resource, NULL);
      if (pResource->shared_runtime_resource) {
         ReleaseSharedAllocation(CastDevice(hDevice), pResource->shared_runtime_resource);
         pResource->shared_runtime_resource = NULL;
         free(pResource->shared_release);
         pResource->shared_release = NULL;
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   pResource->NumSubResources = numSubResources;

   if (pCreateResource->pInitialDataUP) {
      if (pResource->buffer) {
         assert(pResource->NumSubResources == 1);
         const D3D10_DDIARG_SUBRESOURCE_UP* pInitialDataUP =
               &pCreateResource->pInitialDataUP[0];

         unsigned level;
         struct pipe_box box;
         subResourceBox(pResource->resource, 0, &level, &box);

         struct pipe_transfer *transfer;
         void *map;
         map = pipe->buffer_map(pipe,
                                pResource->resource,
                                level,
                                PIPE_MAP_WRITE |
                                PIPE_MAP_UNSYNCHRONIZED,
                                &box,
                                &transfer);
         assert(map);
         if (map) {
            memcpy(map, pInitialDataUP->pSysMem, box.width);
            pipe_buffer_unmap(pipe, transfer);
         }
      } else {
         for (UINT SubResource = 0; SubResource < pResource->NumSubResources; ++SubResource) {
            const D3D10_DDIARG_SUBRESOURCE_UP* pInitialDataUP =
                  &pCreateResource->pInitialDataUP[SubResource];

            unsigned level;
            struct pipe_box box;
            subResourceBox(pResource->resource, SubResource, &level, &box);

            struct pipe_transfer *transfer = NULL;
            void *map = NULL;
            if (!pResource->shared_runtime_resource) {
               map = pipe->texture_map(pipe,
                                       pResource->resource,
                                       level,
                                       PIPE_MAP_WRITE |
                                       PIPE_MAP_UNSYNCHRONIZED,
                                       &box,
                                       &transfer);
            }
            if (map) {
               for (int z = 0; z < box.depth; ++z) {
                  uint8_t *dst = (uint8_t*)map + z*transfer->layer_stride;
                  const uint8_t *src = (const uint8_t*)pInitialDataUP->pSysMem + z*pInitialDataUP->SysMemSlicePitch;
                  util_copy_rect(dst,
                                 templat.format,
                                 transfer->stride,
                                 0, 0, box.width, box.height,
                                 src,
                                 pInitialDataUP->SysMemPitch,
                                 0, 0);
               }
               pipe_texture_unmap(pipe, transfer);
            } else {
               UploadTextureViaStaging(pipe, pResource->resource, level, &box,
                                       pInitialDataUP->pSysMem,
                                       pInitialDataUP->SysMemPitch,
                                       pInitialDataUP->SysMemSlicePitch);
            }
         }
      }
   }
}


void APIENTRY
CreateResource11(D3D10DDI_HDEVICE hDevice,                                // IN
                 __in const D3D11DDIARG_CREATERESOURCE *pCreateResource,  // IN
                 D3D10DDI_HRESOURCE hResource,                            // IN
                 D3D10DDI_HRTRESOURCE hRTResource)                        // IN
{
   D3D10DDIARG_CREATERESOURCE desc10 = {};
   desc10.pMipInfoList = pCreateResource->pMipInfoList;
   desc10.pInitialDataUP = pCreateResource->pInitialDataUP;
   desc10.ResourceDimension = pCreateResource->ResourceDimension;
   desc10.Usage = pCreateResource->Usage;
   desc10.BindFlags = pCreateResource->BindFlags;
   desc10.MapFlags = pCreateResource->MapFlags;
   desc10.MiscFlags = pCreateResource->MiscFlags;
   desc10.Format = pCreateResource->Format;
   desc10.SampleDesc = pCreateResource->SampleDesc;
   desc10.MipLevels = pCreateResource->MipLevels;
   desc10.ArraySize = pCreateResource->ArraySize;
   desc10.pPrimaryDesc = pCreateResource->pPrimaryDesc;
   CreateResource(hDevice, &desc10, hResource, hRTResource);
   Resource *pResource = CastResource(hResource);
   if (pResource) {
      pResource->structure_byte_stride = pCreateResource->ByteStride;
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateOpenedResourceSize --
 *
 *    The CalcPrivateOpenedResourceSize function determines the size
 *    of the user-mode display driver's private shared region of memory
 *    (that is, the size of internal driver structures, not the size
 *    of the resource video memory) for an opened resource.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE hDevice,                             // IN
                              __in const D3D10DDIARG_OPENRESOURCE *pOpenResource)   // IN
{
   return sizeof(Resource);
}


/*
 * ----------------------------------------------------------------------
 *
 * OpenResource --
 *
 *    The OpenResource function opens a shared resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
OpenResource(D3D10DDI_HDEVICE hDevice,                            // IN
             __in const D3D10DDIARG_OPENRESOURCE *pOpenResource,  // IN
             D3D10DDI_HRESOURCE hResource,                        // IN
             D3D10DDI_HRTRESOURCE hRTResource)                    // IN
{
   LOG_ENTRYPOINT();
   Device *device = CastDevice(hDevice);
   Resource *resource = CastResource(hResource);
   memset(resource, 0, sizeof(*resource));
   list_inithead(&resource->rtv_list);
   list_inithead(&resource->dsv_list);
   list_inithead(&resource->srv_list);
   if (!device->KTCallbacks.pfnDeallocateCb || !hRTResource.handle ||
       pOpenResource->NumAllocations != 1 || !pOpenResource->pOpenAllocationInfo2 ||
       pOpenResource->PrivateDriverDataSize) {
      SetError(hDevice, DXGI_ERROR_UNSUPPORTED);
      return;
   }
   const D3DDDI_OPENALLOCATIONINFO2 *allocation = pOpenResource->pOpenAllocationInfo2;
   if (!allocation->hAllocation || !allocation->pPrivateDriverData) {
      SetError(hDevice, DXGI_ERROR_UNSUPPORTED);
      return;
   }
   MALI_WDDM_BGRA_ALLOCATION desc = {};
   DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
   const bool scanout = allocation->PrivateDriverDataSize == sizeof(MALI_WDDM_PRIMARY_ALLOCATION);
   bool valid = false;
   if (scanout) {
      MALI_WDDM_PRIMARY_ALLOCATION primary, expected;
      memcpy(&primary, allocation->pPrivateDriverData, sizeof(primary));
      if (primary.Format == D3DDDIFMT_X8R8G8B8)
         format = DXGI_FORMAT_B8G8R8X8_UNORM;
      valid = DescribeScanoutPrimary(device->scanout, format, primary.Width, primary.Height, &expected) &&
              memcmp(&primary, &expected, sizeof(primary)) == 0;
      desc = {primary.Base, primary.Width, primary.Height, primary.Pitch, 0};
   } else if (allocation->PrivateDriverDataSize == sizeof(desc)) {
      MALI_WDDM_BGRA_ALLOCATION expected;
      MALI_WDDM_BGRA_ALLOCATION check;
      memcpy(&desc, allocation->pPrivateDriverData, sizeof(desc));
      if (desc.Reserved == 0u ||
          desc.Reserved == (uint32_t)DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
          desc.Reserved == (uint32_t)DXGI_FORMAT_B8G8R8X8_UNORM ||
          desc.Reserved == (uint32_t)DXGI_FORMAT_B8G8R8X8_UNORM_SRGB ||
          desc.Reserved == (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM ||
          desc.Reserved == (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
         check = desc;
         check.Reserved = 0u;
         valid = MaliWddmDescribeBgra(desc.Width, desc.Height, &expected) &&
                 memcmp(&check, &expected, sizeof(check)) == 0;
         if (valid && desc.Reserved != 0u)
            format = (DXGI_FORMAT)desc.Reserved;
      }
   }
   if (!valid) {
      SetError(hDevice, DXGI_ERROR_UNSUPPORTED);
      return;
   }

   struct pipe_resource templat = {};
   templat.target = PIPE_TEXTURE_2D;
   templat.format = FormatTranslate(format, false);
   if (templat.format == PIPE_FORMAT_NONE)
      templat.format = PIPE_FORMAT_B8G8R8A8_UNORM;
   templat.width0 = desc.Width;
   templat.height0 = desc.Height;
   templat.depth0 = 1;
   templat.array_size = 1;
   templat.nr_samples = 1;
   templat.nr_storage_samples = 1;
   templat.usage = PIPE_USAGE_DEFAULT;
   templat.bind = PIPE_BIND_SHARED | PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
   resource->transfers = (struct pipe_transfer **)calloc(1, sizeof(*resource->transfers));
   if (!resource->transfers) {
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   resource->shared_release = (SharedResourceRelease *)malloc(sizeof(SharedResourceRelease));
   if (!resource->shared_release) {
      free(resource->transfers);
      resource->transfers = NULL;
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   resource->resource = ImportSharedBgra(device, allocation->hAllocation, &templat, desc);
   if (!resource->resource) {
      free(resource->shared_release);
      resource->shared_release = NULL;
      free(resource->transfers);
      resource->transfers = NULL;
      SetError(hDevice, DXGI_ERROR_UNSUPPORTED);
      return;
   }
   resource->Format = format;
   resource->MipLevels = 1;
   resource->NumSubResources = 1;
   resource->shared_runtime_resource = hRTResource.handle;
   resource->runtime_allocation = allocation->hAllocation;
   resource->scanout_primary = scanout;
   if (MaliSharedDebugEnabled())
      fprintf(stderr, "MALI_SHARED_BGRA opened runtime allocation=%08x\n", allocation->hAllocation);
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyResource --
 *
 *    The DestroyResource function destroys the specified resource
 *    object. The resource object can be destoyed only if it is not
 *    currently bound to a display device, and if all views that
 *    refer to the resource are also destroyed.
 *
 * ----------------------------------------------------------------------
 */


void APIENTRY
DestroyResource(D3D10DDI_HDEVICE hDevice,       // IN
                D3D10DDI_HRESOURCE hResource)   // IN
{
   LOG_ENTRYPOINT();

   Resource *pResource = CastResource(hResource);
   if (pResource->rtv_list.next) {
      list_for_each_entry_safe(RenderTargetView, rtv, &pResource->rtv_list, link) {
         list_delinit(&rtv->link);
         rtv->owner = NULL;
      }
   }
   if (pResource->dsv_list.next) {
      list_for_each_entry_safe(DepthStencilView, dsv, &pResource->dsv_list, link) {
         list_delinit(&dsv->link);
         dsv->owner = NULL;
      }
   }
   if (pResource->srv_list.next) {
      list_for_each_entry_safe(ShaderResourceView, srv, &pResource->srv_list, link) {
         list_delinit(&srv->link);
         srv->owner = NULL;
      }
   }
   if (pResource->shared_release) {
      /* Shared BGRA resources have no CPU map or stream-output binding.
       * When no unflushed batch references this resource (refcount <= 1),
       * pipe_resource_reference() -> drmCloseBufferHandle() waits ONLY for
       * this specific BO's pending fence (O(1), zero global pipeline stall)
       * before ReleaseSharedAllocation unmaps the GPU VA. If an unflushed
       * batch still references it (e.g. flip_discard resize mid-frame),
       * flush & drain before returning to DXGI to prevent MMU faults. */
      assert(!pResource->so_target && !pResource->transfers[0]);
      free(pResource->transfers);
      pResource->transfers = NULL;
      if (!pResource->rotated &&
          (!pResource->resource || p_atomic_read(&pResource->resource->reference.count) <= 1)) {
         pipe_resource_reference(&pResource->resource, NULL);
         if (pResource->shared_runtime_resource) {
            ReleaseSharedAllocation(CastDevice(hDevice), pResource->shared_runtime_resource);
            pResource->shared_runtime_resource = NULL;
         }
         free(pResource->shared_release);
         pResource->shared_release = NULL;
      } else {
         QueueSharedRelease(CastDevice(hDevice), pResource);
         FlushSharedResources(CastDevice(hDevice));
      }
      return;
   }
   struct pipe_context *pipe = CastPipeContext(hDevice);

   if (pResource->so_target) {
      pipe_so_target_reference(&pResource->so_target, NULL);
   }

   for (UINT SubResource = 0; SubResource < pResource->NumSubResources; ++SubResource) {
      if (pResource->transfers[SubResource]) {
         if (pResource->buffer) {
            pipe_buffer_unmap(pipe, pResource->transfers[SubResource]);
         } else {
            pipe_texture_unmap(pipe, pResource->transfers[SubResource]);
         }
         pResource->transfers[SubResource] = NULL;
      }
   }
   free(pResource->transfers);

   pipe_resource_reference(&pResource->resource, NULL);
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceMap --
 *
 *    The ResourceMap function maps a subresource of a resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceMap(D3D10DDI_HDEVICE hDevice,                                // IN
            D3D10DDI_HRESOURCE hResource,                            // IN
            UINT SubResource,                                        // IN
            D3D10_DDI_MAP DDIMap,                                    // IN
            UINT Flags,                                              // IN
            __out D3D10DDI_MAPPED_SUBRESOURCE *pMappedSubResource)   // OUT
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Resource *pResource = CastResource(hResource);
   struct pipe_resource *resource = pResource->resource;

   unsigned usage;
   switch (DDIMap) {
   case D3D10_DDI_MAP_READ:
      usage = PIPE_MAP_READ;
      break;
   case D3D10_DDI_MAP_READWRITE:
      usage = PIPE_MAP_READ | PIPE_MAP_WRITE;
      break;
   case D3D10_DDI_MAP_WRITE:
      usage = PIPE_MAP_WRITE;
      break;
   case D3D10_DDI_MAP_WRITE_DISCARD:
      usage = PIPE_MAP_WRITE;
      if (resource->last_level == 0 && resource->array_size == 1) {
         usage |= PIPE_MAP_DISCARD_WHOLE_RESOURCE;
      } else {
         usage |= PIPE_MAP_DISCARD_RANGE;
      }
      break;
   case D3D10_DDI_MAP_WRITE_NOOVERWRITE:
      usage = PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED;
      break;
   default:
      assert(0);
      return;
   }

   assert(SubResource < pResource->NumSubResources);

   unsigned level;
   struct pipe_box box;
   subResourceBox(resource, SubResource, &level, &box);

   assert(!pResource->transfers[SubResource]);

   void *map;
   if (pResource->buffer) {
      map = pipe->buffer_map(pipe,
                             resource,
                             level,
                             usage,
                             &box,
                             &pResource->transfers[SubResource]);
   } else {
      map = pipe->texture_map(pipe,
                              resource,
                              level,
                              usage,
                              &box,
                              &pResource->transfers[SubResource]);
   }
   if (!map) {
      DebugPrintf("%s: failed to map resource\n", __func__);
      SetError(hDevice, E_FAIL);
      return;
   }

   pMappedSubResource->pData = map;
   pMappedSubResource->RowPitch = pResource->transfers[SubResource]->stride;
   pMappedSubResource->DepthPitch = pResource->transfers[SubResource]->layer_stride;
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceUnmap --
 *
 *    The ResourceUnmap function unmaps a subresource of a resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceUnmap(D3D10DDI_HDEVICE hDevice,      // IN
              D3D10DDI_HRESOURCE hResource,  // IN
              UINT SubResource)              // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Resource *pResource = CastResource(hResource);

   assert(SubResource < pResource->NumSubResources);

   if (pResource->transfers[SubResource]) {
      if (pResource->buffer) {
         pipe_buffer_unmap(pipe, pResource->transfers[SubResource]);
      } else {
         pipe_texture_unmap(pipe, pResource->transfers[SubResource]);
      }
      pResource->transfers[SubResource] = NULL;
   }
}


/*
 *----------------------------------------------------------------------
 *
 * areResourcesCompatible --
 *
 *      Check whether two resources can be safely passed to
 *      pipe_context::resource_copy_region method.
 *
 * Results:
 *      As above.
 *
 * Side effects:
 *      None.
 *
 *----------------------------------------------------------------------
 */

static bool
areResourcesCompatible(const struct pipe_resource *src_resource, // IN
                       const struct pipe_resource *dst_resource) // IN
{
   if (src_resource->format == dst_resource->format) {
      /*
       * Trivial.
       */

      return true;
   } else if (src_resource->target == PIPE_BUFFER &&
              dst_resource->target == PIPE_BUFFER) {
      /*
       * Buffer resources are merely a collection of bytes.
       */

      return true;
   } else {
      /*
       * Check whether the formats are supported by
       * the resource_copy_region method.
       */

      const struct util_format_description *src_format_desc;
      const struct util_format_description *dst_format_desc;

      src_format_desc = util_format_description(src_resource->format);
      dst_format_desc = util_format_description(dst_resource->format);

      assert(src_format_desc->block.width  == dst_format_desc->block.width);
      assert(src_format_desc->block.height == dst_format_desc->block.height);
      assert(src_format_desc->block.bits   == dst_format_desc->block.bits);

      return util_is_format_compatible(src_format_desc, dst_format_desc);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceCopy --
 *
 *    The ResourceCopy function copies an entire source
 *    resource to a destination resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceCopy(D3D10DDI_HDEVICE hDevice,          // IN
             D3D10DDI_HRESOURCE hDstResource,   // IN
             D3D10DDI_HRESOURCE hSrcResource)   // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   Resource *pDstResource = CastResource(hDstResource);
   Resource *pSrcResource = CastResource(hSrcResource);
   struct pipe_resource *dst_resource = pDstResource->resource;
   struct pipe_resource *src_resource = pSrcResource->resource;
   bool compatible;

   assert(dst_resource->target == src_resource->target);
   assert(dst_resource->width0 == src_resource->width0);
   assert(dst_resource->height0 == src_resource->height0);
   assert(dst_resource->depth0 == src_resource->depth0);
   assert(dst_resource->last_level == src_resource->last_level);
   assert(dst_resource->array_size == src_resource->array_size);

   compatible = areResourcesCompatible(src_resource, dst_resource);

   /* could also use one 3d copy for arrays */
   for (unsigned layer = 0; layer < dst_resource->array_size; ++layer) {
      for (unsigned level = 0; level <= dst_resource->last_level; ++level) {
         struct pipe_box box;
         box.x = 0;
         box.y = 0;
         box.z = 0 + layer;
         box.width  = u_minify(dst_resource->width0,  level);
         box.height = u_minify(dst_resource->height0, level);
         box.depth  = u_minify(dst_resource->depth0,  level);

	 if (compatible) {
            pipe->resource_copy_region(pipe,
                                       dst_resource, level,
                                       0, 0, layer,
                                       src_resource, level,
                                       &box);
         } else {
            util_resource_copy_region(pipe,
                                      dst_resource, level,
                                      0, 0, layer,
                                      src_resource, level,
                                      &box);
         }
      }
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceCopyRegion --
 *
 *    The ResourceCopyRegion function copies a source subresource
 *    region to a location on a destination subresource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceCopyRegion(D3D10DDI_HDEVICE hDevice,                // IN
                   D3D10DDI_HRESOURCE hDstResource,         // IN
                   UINT DstSubResource,                     // IN
                   UINT DstX,                               // IN
                   UINT DstY,                               // IN
                   UINT DstZ,                               // IN
                   D3D10DDI_HRESOURCE hSrcResource,         // IN
                   UINT SrcSubResource,                     // IN
                   __in_opt const D3D10_DDI_BOX *pSrcBox)   // IN (optional)
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   Resource *pDstResource = CastResource(hDstResource);
   Resource *pSrcResource = CastResource(hSrcResource);
   struct pipe_resource *dst_resource = pDstResource->resource;
   struct pipe_resource *src_resource = pSrcResource->resource;

   unsigned dst_level = DstSubResource % (dst_resource->last_level + 1);
   unsigned dst_layer = DstSubResource / (dst_resource->last_level + 1);
   unsigned src_level = SrcSubResource % (src_resource->last_level + 1);
   unsigned src_layer = SrcSubResource / (src_resource->last_level + 1);

   struct pipe_box src_box;
   if (pSrcBox) {
      src_box.x = pSrcBox->left;
      src_box.y = pSrcBox->top;
      src_box.z = pSrcBox->front + src_layer;
      src_box.width  = pSrcBox->right  - pSrcBox->left;
      src_box.height = pSrcBox->bottom - pSrcBox->top;
      src_box.depth  = pSrcBox->back   - pSrcBox->front;
   } else {
      src_box.x = 0;
      src_box.y = 0;
      src_box.z = 0 + src_layer;
      src_box.width  = u_minify(src_resource->width0,  src_level);
      src_box.height = u_minify(src_resource->height0, src_level);
      src_box.depth  = u_minify(src_resource->depth0,  src_level);
   }

   if (areResourcesCompatible(src_resource, dst_resource)) {
      pipe->resource_copy_region(pipe,
                                 dst_resource, dst_level,
                                 DstX, DstY, DstZ + dst_layer,
                                 src_resource, src_level,
                                 &src_box);
   } else {
      util_resource_copy_region(pipe,
                                dst_resource, dst_level,
                                DstX, DstY, DstZ + dst_layer,
                                src_resource, src_level,
                                &src_box);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceResolveSubResource --
 *
 *    The ResourceResolveSubResource function resolves
 *    multiple samples to one pixel.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceResolveSubResource(D3D10DDI_HDEVICE hDevice,        // IN
                           D3D10DDI_HRESOURCE hDstResource, // IN
                           UINT DstSubResource,             // IN
                           D3D10DDI_HRESOURCE hSrcResource, // IN
                           UINT SrcSubResource,             // IN
                           DXGI_FORMAT ResolveFormat)       // IN
{
   LOG_ENTRYPOINT();

   Resource *source = CastResource(hSrcResource);
   Resource *destination = CastResource(hDstResource);
   if (!source || !destination || SrcSubResource >= source->NumSubResources ||
       DstSubResource >= destination->NumSubResources ||
       !FormatMatchesColorResolve(source->Format, ResolveFormat) ||
       !FormatMatchesColorResolve(destination->Format, ResolveFormat)) {
      SetError(hDevice, E_INVALIDARG);
      return;
   }

   struct pipe_resource *src = source->resource;
   struct pipe_resource *dst = destination->resource;
   if (!src || !dst || src->nr_samples != 4 || src->nr_storage_samples != 4 ||
       dst->nr_samples > 1 ||
       dst->usage != PIPE_USAGE_DEFAULT ||
       (src->target != PIPE_TEXTURE_2D && src->target != PIPE_TEXTURE_2D_ARRAY) ||
       (dst->target != PIPE_TEXTURE_2D && dst->target != PIPE_TEXTURE_2D_ARRAY)) {
      SetError(hDevice, E_INVALIDARG);
      return;
   }

   struct pipe_blit_info info = {};
   info.src.resource = src;
   info.dst.resource = dst;
   subResourceBox(src, SrcSubResource, &info.src.level, &info.src.box);
   subResourceBox(dst, DstSubResource, &info.dst.level, &info.dst.box);
   if (info.src.box.width != info.dst.box.width || info.src.box.height != info.dst.box.height) {
      SetError(hDevice, E_INVALIDARG);
      return;
   }

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_screen *screen = pipe->screen;
   const enum pipe_format format = FormatTranslate(ResolveFormat, false);
   if (!FormatSupportsMsaaColor(screen, format, src->target) ||
       !screen->is_format_supported(screen, format, dst->target, dst->nr_samples,
                                    dst->nr_storage_samples, PIPE_BIND_RENDER_TARGET)) {
      SetError(hDevice, DXGI_ERROR_UNSUPPORTED);
      return;
   }
   info.src.format = info.dst.format = format;
   info.mask = PIPE_MASK_RGBA;
   info.filter = PIPE_TEX_FILTER_NEAREST;
   pipe->blit(pipe, &info);
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceIsStagingBusy --
 *
 *    The ResourceIsStagingBusy function determines whether a
 *    resource is currently being used by the graphics pipeline.
 *
 * ----------------------------------------------------------------------
 */

BOOL APIENTRY
ResourceIsStagingBusy(D3D10DDI_HDEVICE hDevice,       // IN
                      D3D10DDI_HRESOURCE hResource)   // IN
{
   LOG_ENTRYPOINT();

   /* ignore */

   return false;
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceReadAfterWriteHazard --
 *
 *    The ResourceReadAfterWriteHazard function informs the user-mode
 *    display driver that the specified resource was used as an output
 *    from the graphics processing unit (GPU) and that the resource
 *    will be used as an input to the GPU.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceReadAfterWriteHazard(D3D10DDI_HDEVICE hDevice,      // IN
                             D3D10DDI_HRESOURCE hResource)  // IN
{
   LOG_ENTRYPOINT();

   /* Not actually necessary */
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceUpdateSubResourceUP --
 *
 *    The ResourceUpdateSubresourceUP function updates a
 *    destination subresource region from a source
 *    system memory region.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceUpdateSubResourceUP(D3D10DDI_HDEVICE hDevice,                // IN
                            D3D10DDI_HRESOURCE hDstResource,         // IN
                            UINT DstSubResource,                     // IN
                            __in_opt const D3D10_DDI_BOX *pDstBox,   // IN
                            __in const void *pSysMemUP,              // IN
                            UINT RowPitch,                           // IN
                            UINT DepthPitch)                         // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   Resource *pDstResource = CastResource(hDstResource);
   struct pipe_resource *dst_resource = pDstResource->resource;

   unsigned level;
   struct pipe_box box;

   if (pDstBox) {
      UINT DstMipLevels = dst_resource->last_level + 1;
      level = DstSubResource % DstMipLevels;
      unsigned dst_layer = DstSubResource / DstMipLevels;
      box.x = pDstBox->left;
      box.y = pDstBox->top;
      box.z = pDstBox->front + dst_layer;
      box.width  = pDstBox->right  - pDstBox->left;
      box.height = pDstBox->bottom - pDstBox->top;
      box.depth  = pDstBox->back   - pDstBox->front;
   } else {
      subResourceBox(dst_resource, DstSubResource, &level, &box);
   }

   struct pipe_transfer *transfer = NULL;
   void *map = NULL;
   if (pDstResource->buffer) {
      map = pipe->buffer_map(pipe,
                              dst_resource,
                              level,
                              PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                              &box,
                              &transfer);
   } else if (!pDstResource->shared_runtime_resource) {
      map = pipe->texture_map(pipe,
                              dst_resource,
                              level,
                              PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                              &box,
                              &transfer);
   }
   if (map) {
      for (int z = 0; z < box.depth; ++z) {
         uint8_t *dst = (uint8_t*)map + z*transfer->layer_stride;
         const uint8_t *src = (const uint8_t*)pSysMemUP + z*DepthPitch;
         util_copy_rect(dst,
                        dst_resource->format,
                        transfer->stride,
                        0, 0, box.width, box.height,
                        src,
                        RowPitch,
                        0, 0);
      }
      if (pDstResource->buffer) {
         pipe_buffer_unmap(pipe, transfer);
      } else {
         pipe_texture_unmap(pipe, transfer);
      }
   } else if (!pDstResource->buffer) {
      /* Adopted DXGI shared BGRA textures have no KMT CPU VA; upload via a
       * linear staging texture and GPU copy so wallpaper/Mica/UI updates apply. */
      UploadTextureViaStaging(pipe, dst_resource, level, &box,
                              pSysMemUP, RowPitch, DepthPitch);
   }
}


