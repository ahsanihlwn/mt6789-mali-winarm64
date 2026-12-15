/* SPDX-License-Identifier: MIT */
#ifndef MALI_MT6789_CLOCK_H
#define MALI_MT6789_CLOCK_H

#include <stdint.h>

#define MALI_MT6789_PLL_REF_HZ UINT64_C(26000000)
#define MALI_MT6789_MFG_PLL_SELECT (1u << 18)
#define MALI_MT6789_MFG_REF_SHIFT 16u
#define MALI_MT6789_MFG_REF_GATE (1u << 23)

static inline uint32_t MaliMt6789PllHz(uint32_t control, uint32_t divider)
{
    if (!(control & 1u) || control == UINT32_MAX || divider == UINT32_MAX ||
        (control >> 16) == 0xdeadu || (divider >> 16) == 0xdeadu)
        return 0;
    const uint32_t pcw = divider & 0x3fffffu;
    const uint32_t postdiv = (divider >> 24) & 7u;
    const uint64_t hz = (MALI_MT6789_PLL_REF_HZ * pcw) >> (14u + postdiv);
    return hz <= UINT32_MAX ? (uint32_t)hz : 0;
}

/* MT6789 clk-mt6789.c: direct MFGPLL or reference mux with 26M,
 * MAINPLL / 12, MAINPLL / 6, MAINPLL / 10 as its four parents. */
static inline uint32_t MaliMt6789GpuClockHz(uint32_t cfg4, uint32_t mainPllHz, uint32_t mfgPllHz)
{
    if (cfg4 == UINT32_MAX || (cfg4 >> 16) == 0xdeadu)
        return 0;
    if (cfg4 & MALI_MT6789_MFG_PLL_SELECT)
        return mfgPllHz;
    if (cfg4 & MALI_MT6789_MFG_REF_GATE)
        return 0;

    static const uint8_t dividers[] = {0, 12, 6, 10};
    const uint32_t select = (cfg4 >> MALI_MT6789_MFG_REF_SHIFT) & 3u;
    return select ? mainPllHz / dividers[select] : (uint32_t)MALI_MT6789_PLL_REF_HZ;
}

#endif
