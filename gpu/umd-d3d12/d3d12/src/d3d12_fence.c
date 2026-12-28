/* SPDX-License-Identifier: MIT */
/*
 * d3d12_fence.c - D3D12 GPU Fence lifecycle backed by monitored fence values.
 */
#include "d3d12_modules.h"
#include <string.h>

SIZE_T APIENTRY MaliD3D12CalcPrivateFenceSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_FENCE *pDesc)
{
    (void)hDevice; (void)pDesc;
    return sizeof(MaliD3D12Fence);
}

HRESULT APIENTRY MaliD3D12CreateFence(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HFENCE hFence, CONST D3D12DDIARG_CREATE_FENCE *pDesc)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12Fence *f = (MaliD3D12Fence *)hFence.pDrvPrivate;
    if (!dev || !f)
        return E_INVALIDARG;

    memset(f, 0, sizeof(*f));
    f->dev = dev;
    if (pDesc) {
        f->fence_count = pDesc->FenceCount;
        if (pDesc->FenceCount > 0u && pDesc->Fences) {
            f->value_va     = pDesc->Fences[0].FenceValue.BaseAddress;
            f->monitored_va = pDesc->Fences[0].FenceMonitoredValue.BaseAddress;
            f->flags        = pDesc->Fences[0].Flags;
        }
    }
    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyFence(D3D12DDI_HDEVICE hDevice, D3D12DDI_HFENCE hFence)
{
    MaliD3D12Fence *f = (MaliD3D12Fence *)hFence.pDrvPrivate;
    (void)hDevice;
    if (f) memset(f, 0, sizeof(*f));
}
