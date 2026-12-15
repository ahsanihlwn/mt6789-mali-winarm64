/* SPDX-License-Identifier: MIT */
#ifndef MALI_WDDM_KMT_H
#define MALI_WDDM_KMT_H

#include "mali_umd.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _MALI_WDDM_KMT_DEVICE MALI_WDDM_KMT_DEVICE;

MALI_WDDM_KMT_DEVICE *MaliWddmKmtOpen(void);
void MaliWddmKmtClose(MALI_WDDM_KMT_DEVICE *device);
BOOL MaliWddmKmtGetAdapterLuid(const MALI_WDDM_KMT_DEVICE *device, LUID *luid);
UINT32 MaliWddmKmtFeature(const MALI_WDDM_KMT_DEVICE *device, UINT32 offset);
BOOL MaliWddmKmtAlloc(MALI_WDDM_KMT_DEVICE *device, UINT64 bytes, BOOL executable, MALI_UMD_BO *output);
/* Sharing uses one linear BGRA8 surface on the same Mali adapter.
 * The caller owns the NT handle and synchronizes access across devices. */
BOOL MaliWddmKmtCreateSharedBgra(MALI_WDDM_KMT_DEVICE *device, UINT width, UINT height,
                                MALI_UMD_BO *output, HANDLE *shared);
BOOL MaliWddmKmtOpenSharedBgra(MALI_WDDM_KMT_DEVICE *device, HANDLE shared, UINT width, UINT height,
                              MALI_UMD_BO *output);
BOOL MaliWddmKmtMarkCpuMapped(MALI_WDDM_KMT_DEVICE *device, UINT32 handle);
BOOL MaliWddmKmtMarkCpuDirty(MALI_WDDM_KMT_DEVICE *device, UINT32 handle,
                             UINT64 offset, UINT64 bytes);
BOOL MaliWddmKmtNeedsCpuDirtyTracking(const MALI_WDDM_KMT_DEVICE *device);
BOOL MaliWddmKmtSetCoherentSync(MALI_WDDM_KMT_DEVICE *device, UINT32 handle, BOOL coherent);
void MaliWddmKmtMarkCoherentDirty(MALI_WDDM_KMT_DEVICE *device);
BOOL MaliWddmKmtSyncCpuRead(MALI_WDDM_KMT_DEVICE *device, UINT32 handle);
BOOL MaliWddmKmtSyncCpuReadRange(MALI_WDDM_KMT_DEVICE *device, UINT32 handle,
                                 UINT64 offset, UINT64 bytes);
BOOL MaliWddmKmtFree(MALI_WDDM_KMT_DEVICE *device, UINT32 handle);
BOOL MaliWddmKmtSubmit(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 job);
/* Gallium supplies the local WDDM allocations referenced by its job.
 * The descriptor allocation is always included in the cache operation.
 * A non-NULL allocation list may contain only live handles from this device. */
typedef enum _MALI_WDDM_WAIT_RESULT {
    MALI_WDDM_WAIT_OK = 0,
    MALI_WDDM_WAIT_BUSY = 1,
    MALI_WDDM_WAIT_ERROR = 2
} MALI_WDDM_WAIT_RESULT;

BOOL MaliWddmKmtSubmitForAllocations(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 job,
                                    const UINT32 *allocations, UINT count);
BOOL MaliWddmKmtSubmitForAllocationsEx(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 job,
                                       const UINT32 *allocations, UINT count, UINT64 outFence[2]);
BOOL MaliWddmKmtSupportsRenderPair(const MALI_WDDM_KMT_DEVICE *device);
BOOL MaliWddmKmtSubmitRenderPair(MALI_WDDM_KMT_DEVICE *device, UINT64 tiler, UINT64 fragment,
                                const UINT32 *allocations, UINT count);
BOOL MaliWddmKmtSubmitRenderPairEx(MALI_WDDM_KMT_DEVICE *device, UINT64 tiler, UINT64 fragment,
                                   const UINT32 *allocations, UINT count, UINT64 outFence[2]);
BOOL MaliWddmKmtIsFenceSignaled(const MALI_WDDM_KMT_DEVICE *device, const UINT64 fence[2]);
MALI_WDDM_WAIT_RESULT MaliWddmKmtWaitFences(MALI_WDDM_KMT_DEVICE *device,
                                            const UINT64 fence[2], DWORD timeoutMs);
MALI_WDDM_WAIT_RESULT MaliWddmKmtWaitBo(MALI_WDDM_KMT_DEVICE *device, UINT32 handle,
                                        DWORD timeoutMs);
MALI_WDDM_WAIT_RESULT MaliWddmKmtDrain(MALI_WDDM_KMT_DEVICE *device, DWORD timeoutMs);
/* Open a shared monitored fence (created on another D3D11/DXGI device on the
 * same adapter) so Node 0 Gallium work can signal it asynchronously on GPU. */
UINT32 MaliWddmKmtOpenSyncFromNtHandle(MALI_WDDM_KMT_DEVICE *device, HANDLE ntHandle);
UINT32 MaliWddmKmtBridgeExternalSync(MALI_WDDM_KMT_DEVICE *device, UINT32 externalSyncHandle);
void MaliWddmKmtDestroySync(MALI_WDDM_KMT_DEVICE *device, UINT32 syncHandle);
BOOL MaliWddmKmtSignalExternalSyncNode0(MALI_WDDM_KMT_DEVICE *device, UINT32 syncHandle, UINT64 value);
BOOL MaliWddmKmtFlushBatchNode0(MALI_WDDM_KMT_DEVICE *device);

#ifdef __cplusplus
}
#endif

#endif
