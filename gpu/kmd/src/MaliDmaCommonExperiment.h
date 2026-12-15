/* SPDX-License-Identifier: MIT
 * Experimental building block. Not connected to the shipping KMD.
 * The caller must own a real PnP device and coordinate GPU/job lifetime.
 */
#pragma once
#include <ntddk.h>
#include <wdf.h>

typedef struct {
    WDFDMAENABLER Enabler;
    UINT64 AddressLimit;
    SIZE_T MaxLength;
    ULONG AlignmentMask;
} MALI_DMA_COMMON_EXPERIMENT;

typedef struct {
    WDFCOMMONBUFFER Object;
    PVOID CpuAddress;
    UINT64 DeviceAddress;
    SIZE_T Length;
} MALI_DMA_BUFFER_EXPERIMENT;

/* AlignmentMask is a per-buffer WDF alignment mask (e.g. 4095 for 4 KiB).
 * The target-specific DMA contract is not proven. */
NTSTATUS MaliDmaExperimentInit(WDFDEVICE Device, SIZE_T MaxLength,
    ULONG AlignmentMask, UINT64 AddressLimit, MALI_DMA_COMMON_EXPERIMENT *Dma);
NTSTATUS MaliDmaExperimentAlloc(MALI_DMA_COMMON_EXPERIMENT *Dma, SIZE_T Length,
    MALI_DMA_BUFFER_EXPERIMENT *Buffer);
/* Only call after GPU, MMU and clients can no longer access the buffer.
 * Framework parent teardown can also delete it, so the complete driver must
 * quiesce before device/enabler teardown; this helper does not enforce that. */
VOID MaliDmaExperimentFree(MALI_DMA_BUFFER_EXPERIMENT *Buffer);
