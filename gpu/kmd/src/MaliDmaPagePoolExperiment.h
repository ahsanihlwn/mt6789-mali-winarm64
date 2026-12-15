/* SPDX-License-Identifier: MIT
 * Experimental common-buffer-backed page table ownership. Unintegrated.
 * All calls run at PASSIVE_LEVEL. The owner must serialize teardown against
 * callers and must keep the DMA enabler alive until all pages are deleted.
 */
#pragma once
#include "MaliDmaCommonExperiment.h"
typedef struct {
    LIST_ENTRY Pages;
    KGUARDED_MUTEX Lock;
    MALI_DMA_COMMON_EXPERIMENT *Dma;
    ULONG Count, Limit;
    BOOLEAN Closing;
} MALI_DMA_PT_POOL_EXPERIMENT;
VOID MaliDmaPtPoolInit(MALI_DMA_PT_POOL_EXPERIMENT *Pool,
    MALI_DMA_COMMON_EXPERIMENT *Dma, ULONG Limit);
NTSTATUS MaliDmaPtPageAllocate(MALI_DMA_PT_POOL_EXPERIMENT *Pool,
    PVOID *Cpu, UINT64 *DeviceAddress);
/* The returned pointer is valid only while the owner excludes teardown. */
NTSTATUS MaliDmaPtPageLookup(MALI_DMA_PT_POOL_EXPERIMENT *Pool,
    UINT64 DeviceAddress, PVOID *Cpu);
/* Quiesced must follow actual GPU/MMU stop and exclusion of all CPU clients. */
NTSTATUS MaliDmaPtPoolDestroy(MALI_DMA_PT_POOL_EXPERIMENT *Pool, BOOLEAN Quiesced);
