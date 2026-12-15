/* SPDX-License-Identifier: MIT */
#ifndef MALI_AARCH64_PTE_H
#define MALI_AARCH64_PTE_H

#include <stdint.h>

#define MALI_PTE_ADDRESS_MASK UINT64_C(0x000000FFFFFFF000)
#define MALI_PTE_INVALID UINT64_C(2)
#define MALI_PTE_TYPE_MASK UINT64_C(3)
#define MALI_PTE_TABLE UINT64_C(3)
#define MALI_PTE_SHARE_INNER (UINT64_C(3) << 8)
#define MALI_PTE_ACCESS_FLAG (UINT64_C(1) << 10)
#define MALI_PTE_NO_EXECUTE (UINT64_C(1) << 54)

static inline int
MaliPteAddressValid(uint64_t address)
{
    return (address & ~MALI_PTE_ADDRESS_MASK) == 0;
}

/* Both table links and 4 KiB leaves use type 3. The walker level selects
 * which interpretation applies. */
static inline uint64_t
MaliPteEncodeTable(uint64_t address)
{
    return address | MALI_PTE_TABLE | MALI_PTE_ACCESS_FLAG;
}

static inline uint64_t
MaliPteEncodePage(uint64_t address, int readOnly, int noExecute)
{
    uint64_t access = (readOnly ? UINT64_C(3) : UINT64_C(1)) << 6;
    uint64_t execute = noExecute ? MALI_PTE_NO_EXECUTE : 0;

    /* MEMATTR index 0 is the vendor's default policy. Stock MT6789 r32p1 kbase
     * sets SH[9:8] = INNER_SHAREABLE (3) on every AArch64 L3 page leaf so Mali's
     * internal shader cores, L2, and tiler share cached memory coherently. */
    return address | MALI_PTE_TABLE | MALI_PTE_SHARE_INNER | MALI_PTE_ACCESS_FLAG | access | execute;
}

#endif
