/* Experimental WDDM KMT wrapper adding real hardware GPU clock calibration
 * (D3DKMTQueryClockCalibration) without modifying production
 * windrv/mesa/runtime/mali_wddm_kmt.c.
 *
 * SPDX-License-Identifier: MIT */

#include "../runtime/mali_wddm_kmt.c"
#include "mali_wddm_clock_exp.h"

BOOL MaliWddmKmtQueryGpuClockExp(const MALI_WDDM_KMT_DEVICE *device,
                                 UINT64 *gpuTicks, UINT64 *gpuFreqHz)
{
    D3DKMT_QUERYCLOCKCALIBRATION cal;
    NTSTATUS st;
    int attempt;

    if (!device || !device->Adapter || device->Lost)
        return FALSE;

    /* Bounded retry handles transient MFG power-up / clock transition states in
     * KMD MaliSampleGpuClock() without ever fabricating timestamps. */
    for (attempt = 0; attempt < 4; ++attempt) {
        ZeroMemory(&cal, sizeof(cal));
        cal.hAdapter = device->Adapter;
        cal.NodeOrdinal = 0;
        cal.PhysicalAdapterIndex = 0;
        st = D3DKMTQueryClockCalibration(&cal);
        if (st >= 0 && cal.ClockData.GpuFrequency != 0) {
            if (gpuTicks)
                *gpuTicks = cal.ClockData.GpuClockCounter;
            if (gpuFreqHz)
                *gpuFreqHz = cal.ClockData.GpuFrequency;
            return TRUE;
        }
        if (attempt + 1 < 4)
            SwitchToThread();
    }

    return FALSE;
}
