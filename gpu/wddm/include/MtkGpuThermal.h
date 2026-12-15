/* SPDX-License-Identifier: MIT */
#ifndef MTK_GPU_THERMAL_H
#define MTK_GPU_THERMAL_H

#include <stdint.h>

#define MTK_GPU_LVTS_BASE      0x1100B200U
#define MTK_GPU_LVTS_LENGTH    0x100U
#define MTK_GPU_LVTS_MONITOR   0x000U
#define MTK_GPU_LVTS_EDATA2    0x054U
#define MTK_GPU_LVTS_EDATA1    0x058U
#define MTK_GPU_LVTS_SAMPLE2   0x090U
#define MTK_GPU_LVTS_SAMPLE1   0x094U
#define MTK_GPU_LVTS_CLOCK     0x0E4U
#define MTK_GPU_LVTS_GATE      0x400U
#define MTK_GPU_LVTS_VALID     0x10000U
#define MTK_GPU_PASSIVE_MC     85000
#define MTK_GPU_RESUME_MC      83000

static inline int32_t
MtkGpuThermalMilliC (uint32_t Golden, uint32_t Sample)
{
  uint32_t Raw = Sample & 0xFFFFU;
  if (Golden == 0 || Golden >= 0xFF || Sample == UINT32_MAX ||
      (Sample & MTK_GPU_LVTS_VALID) == 0 || Raw == 0) {
    return INT32_MIN;
  }
  uint64_t Delta = (250460ULL * Raw + 16383U) >> 14;
  return (int32_t)(Golden * 500U + 250460U) - (int32_t)Delta;
}

static inline uint64_t
MtkGpuBoostDeadline (uint64_t Previous, uint64_t Now, uint64_t SampleQpc,
                     uint64_t MaxAge, int32_t FirstMc, int32_t SecondMc)
{
  if (SampleQpc == 0 || SampleQpc > Now || Now - SampleQpc >= MaxAge ||
      MaxAge > UINT64_MAX - SampleQpc || FirstMc == INT32_MIN || SecondMc == INT32_MIN) {
    return 0;
  }
  const int32_t Ceiling = Previous > Now ? MTK_GPU_PASSIVE_MC : MTK_GPU_RESUME_MC;
  return FirstMc < Ceiling && SecondMc < Ceiling ? SampleQpc + MaxAge : 0;
}

#endif
