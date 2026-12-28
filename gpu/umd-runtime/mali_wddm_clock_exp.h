/* SPDX-License-Identifier: MIT */
#ifndef MALI_WDDM_CLOCK_EXP_H
#define MALI_WDDM_CLOCK_EXP_H

#include "mali_wddm_kmt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Queries real Mali-G57 MC2 hardware GPU_TIMESTAMP_HI/LO (0x09C/0x098) and
 * 26 MHz frequency via WDDM D3DKMTQueryClockCalibration -> installed KMD
 * MaliWddmCalibrateGpuClock (windrv/wddm/src/Engine.c). Zero KMD edits. */
BOOL MaliWddmKmtQueryGpuClockExp(const MALI_WDDM_KMT_DEVICE *device,
                                 UINT64 *gpuTicks, UINT64 *gpuFreqHz);

#ifdef __cplusplus
}
#endif

#endif
