/* SPDX-License-Identifier: MIT */
/*
 * mali_wddm_runtime_cb.h - Shared WDDM 2.9 runtime callback bridge for
 * modular experimental D3D9Ex / D3D10 / D3D11 / D3D12 UMDs.
 *
 * Bridges OS runtime callbacks (pKTCallbacks / pAdapterCallbacks) from
 * d3d9.dll, d3d10.dll, d3d11.dll, d3d12core.dll, and dxgi.dll directly to the
 * Mali-G57 MC2 GPU bridge:
 *   - Scanout panel geometry discovery via pfnQueryAdapterInfoCb
 *   - Shared / Primary / SwapChain linear BGRA/RGBA surface allocation via
 *     pfnAllocateCb + pfnCreatePagingQueueCb + pfnMapGpuVirtualAddressCb +
 *     pfnMakeResidentCb (and pfnLock2Cb for optional WC CPU access)
 *   - Cross-process OpenResource import via D3DDDI_OPENALLOCATIONINFO2
 *   - Zero-CPU-stall async DXGI Present ordering via shared D3DDDI_MONITORED_FENCE
 *     bridged into MaliGpuBridge Node 0 (bounded 2-frame in-flight latency)
 *   - Transparent fallback to standalone D3DKMT when runtime callbacks are NULL
 *     (e.g. in-process silicon brutal bench and x64 MOCK unit tests).
 */
#ifndef MALI_EXP_WDDM_RUNTIME_CB_H
#define MALI_EXP_WDDM_RUNTIME_CB_H

#ifndef _D3DUMDDI_H_
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef WIN32_NO_STATUS
#define WIN32_NO_STATUS
#endif
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <winternl.h>
#ifndef _PHYSICAL_ADDRESS_DEFINED
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
#define _PHYSICAL_ADDRESS_DEFINED
#endif
#include <d3d9types.h>
#include <d3d9caps.h>
#include <d3dumddi.h>
#endif

#include <stdbool.h>
#include <stdint.h>
#include "mali_gpu_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MaliWddmScanoutInfo {
    bool     valid;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t refresh_num;
    uint32_t refresh_den;
} MaliWddmScanoutInfo;

typedef struct MaliWddmRuntimeCtx {
    MaliGpuBridge            *bridge;
    HANDLE                    rt_device;
    D3DDDI_DEVICECALLBACKS    kt;
    MaliWddmScanoutInfo       scanout;
    bool                      has_alloc_cb;
    bool                      has_paging_cb;
    bool                      has_context_cb;
    bool                      present_sync_failed;
    D3DDDICB_CREATEPAGINGQUEUE paging;
    HANDLE                    present_context;
    D3DKMT_HANDLE             rt_present_sync;
    uint32_t                  kmt_present_sync;
    const volatile uint64_t  *present_sync_cpu;
    uint64_t                  present_sync_value;
    SRWLOCK                   lock;
} MaliWddmRuntimeCtx;

/* Query panel scanout dimensions from KMD via runtime QueryAdapterInfoCb. */
bool MaliWddmRuntimeQueryScanout(HANDLE hRTAdapter,
                                 const D3DDDI_ADAPTERCALLBACKS *pAdapterCallbacks,
                                 MaliWddmScanoutInfo *out_info);

/* Initialize / tear down per-device WDDM runtime callback state. */
void MaliWddmRuntimeInit(MaliWddmRuntimeCtx *ctx,
                         MaliGpuBridge *bridge,
                         HANDLE hRTDevice,
                         const D3DDDI_DEVICECALLBACKS *pKTCallbacks,
                         const MaliWddmScanoutInfo *scanout);
void MaliWddmRuntimeDestroy(MaliWddmRuntimeCtx *ctx);

/* Allocate a runtime-registered linear BGRA/RGBA shared or primary surface
 * backed by VidMm + mapped into 48-bit Mali GPU VA. Returns false if runtime
 * callbacks are absent or format/dimensions are unsupported (caller falls back). */
bool MaliWddmRuntimeAllocSurface(MaliWddmRuntimeCtx *ctx,
                                 HANDLE hRTResource,
                                 uint32_t width,
                                 uint32_t height,
                                 uint32_t dxgi_format,
                                 bool is_primary,
                                 bool map_cpu,
                                 MaliGpuBo *out_bo);

/* Import an existing cross-process shared WDDM allocation from OpenResource. */
bool MaliWddmRuntimeOpenSurface(MaliWddmRuntimeCtx *ctx,
                                D3DKMT_HANDLE hAllocation,
                                const void *pPrivateDriverData,
                                uint32_t private_size,
                                bool map_cpu,
                                MaliGpuBo *out_bo,
                                uint32_t *out_width,
                                uint32_t *out_height,
                                uint32_t *out_dxgi_format);

/* Unmap GPU VA, unlock CPU VA if locked, and deallocate runtime surface safely. */
void MaliWddmRuntimeFreeSurface(MaliWddmRuntimeCtx *ctx,
                                MaliGpuBo *bo,
                                HANDLE hRTResource);

/* Cache synchronization for runtime-owned allocations. */
void MaliWddmRuntimeSyncCpuRead(MaliWddmRuntimeCtx *ctx, const MaliGpuBo *bo);

/* Order DXGI/D3D9 runtime Present behind Mali Node 0 GPU work via async shared
 * monitored fence (fallback: synchronous drain). Writes valid hContext if created. */
HRESULT MaliWddmRuntimeOrderPresent(MaliWddmRuntimeCtx *ctx, HANDLE *out_hContext);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_WDDM_RUNTIME_CB_H */
