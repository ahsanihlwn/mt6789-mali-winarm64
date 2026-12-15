/* SPDX-License-Identifier: MIT */
#ifndef MALI_JOB_ROOT_H
#define MALI_JOB_ROOT_H

#include "mali_aarch64_pte.h"

#define MALI_JOB_ROOT_ENTRIES 512u
#define MALI_JOB_ROOT_SHIFT   39u
#define MALI_JOB_GPU_VA_LIMIT (UINT64_C(1) << 48)

/* Structural check only. The caller keeps the corresponding allocations
 * resident and checks exact leaf mappings before submitting to hardware. */
static inline int
MaliJobRootCoversRange(const uint64_t *root, uint64_t va, uint64_t bytes)
{
    if (!root || !va || !bytes || bytes >= MALI_JOB_GPU_VA_LIMIT || va > MALI_JOB_GPU_VA_LIMIT - bytes)
        return 0;

    const unsigned first = (unsigned)(va >> MALI_JOB_ROOT_SHIFT);
    const unsigned last = (unsigned)((va + bytes - 1u) >> MALI_JOB_ROOT_SHIFT);
    for (unsigned i = first; i <= last; ++i) {
        if ((root[i] & MALI_PTE_TYPE_MASK) != MALI_PTE_TABLE || !(root[i] & MALI_PTE_ADDRESS_MASK))
            return 0;
    }
    return 1;
}

/* Clone the VidMm root into a different 4 KiB page and map a driver-owned
 * branch in its highest unused slot. The caller serializes page table updates
 * and GPU access to these pages until the job's fence retires. A zero return
 * leaves both tables untouched. */
static inline uint64_t
MaliBuildJobRoot(uint64_t *privateRoot, const uint64_t *mirror, uint64_t privateBranch)
{
    if (!privateRoot || !mirror || privateRoot == mirror ||
        !privateBranch || !MaliPteAddressValid(privateBranch))
        return 0;

    unsigned slot = MALI_JOB_ROOT_ENTRIES - 1u;
    while (slot && (mirror[slot] & 1u))
        --slot;
    if (!slot)
        return 0;

    for (unsigned i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i)
        privateRoot[i] = mirror[i];
    privateRoot[slot] = MaliPteEncodeTable(privateBranch);
    return (uint64_t)slot << MALI_JOB_ROOT_SHIFT;
}

#endif
