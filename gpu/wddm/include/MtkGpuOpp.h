/* SPDX-License-Identifier: MIT */
#ifndef MTK_GPU_OPP_H
#define MTK_GPU_OPP_H

#include <stdint.h>
#include "MtkClockData.h"

#define MTK_MFG_PCW_MASK      0x003FFFFFU
#define MTK_MFG_POSTDIV_SHIFT 24U
#define MTK_MFG_POSTDIV_MASK  0x07000000U

typedef struct {
  uint32_t Hz;
  uint32_t VgpuUv;
  uint32_t VsramUv;
  uint32_t PostdivShift;
} MTK_GPU_OPP;

#define GPU_OPP(Hz, Vgpu, Vsram, Divide) { Hz, Vgpu, Vsram, Divide },
static const MTK_GPU_OPP MtkNominalGpuOpps[] = { MTK_MT6789_GPU_NOMINAL_OPPS (GPU_OPP) };
#undef GPU_OPP

static inline const MTK_GPU_OPP *
MtkFindNominalGpuOpp (uint32_t FrequencyHz)
{
  for (uint32_t Index = 0; Index < sizeof (MtkNominalGpuOpps) / sizeof (MtkNominalGpuOpps[0]); ++Index) {
    if (MtkNominalGpuOpps[Index].Hz == FrequencyHz) {
      return &MtkNominalGpuOpps[Index];
    }
  }
  return 0;
}

static inline uint32_t
MtkMfgRateForOpp (const MTK_GPU_OPP *Opp, uint32_t VgpuUv, uint32_t VsramUv)
{
  if (Opp == 0 || Opp->VgpuUv > VgpuUv || Opp->VsramUv > VsramUv || Opp->PostdivShift > 7) {
    return 0;
  }
  const uint32_t Divide = Opp->PostdivShift;
  const uint64_t Pcw = (((uint64_t)Opp->Hz << (14U + Divide)) + 13000000U) / 26000000U;
  return Pcw != 0 && Pcw <= MTK_MFG_PCW_MASK ?
         (Divide << MTK_MFG_POSTDIV_SHIFT) | (uint32_t)Pcw : 0;
}

static inline uint32_t
MtkNominalMfgRate (uint32_t FrequencyHz, uint32_t VgpuUv, uint32_t VsramUv)
{
  return MtkMfgRateForOpp (MtkFindNominalGpuOpp (FrequencyHz), VgpuUv, VsramUv);
}

#endif
