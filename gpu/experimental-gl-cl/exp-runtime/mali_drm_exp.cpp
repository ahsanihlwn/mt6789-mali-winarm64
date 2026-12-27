/* Experimental libdrm shim wrapper exposing real hardware WDDM GPU timestamps
 * (DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP / SYSTEM_TIMESTAMP_FREQUENCY +
 * Panfrost DRM v1.3) without modifying production
 * windrv/mesa/runtime/mali_drm.cpp.
 *
 * SPDX-License-Identifier: MIT */

#define drmIoctl      mali_drm_orig_drmIoctl
#define drmGetVersion mali_drm_orig_drmGetVersion
#include "../runtime/mali_drm.cpp"
#undef drmIoctl
#undef drmGetVersion

#include "mali_wddm_clock_exp.h"

static BOOL
exp_wddm_timestamp_enabled(void)
{
    char buf[16] = {0};
    DWORD n = GetEnvironmentVariableA("MALI_WDDM_EXP_TIMESTAMP", buf, sizeof(buf));
    if (n == 1 && buf[0] == '0')
        return FALSE;
    return TRUE;
}

extern "C" int __cdecl
drmIoctl(int fd, unsigned long request, void *arg)
{
    if (request == DRM_IOCTL_PANFROST_GET_PARAM && arg && exp_wddm_timestamp_enabled()) {
        struct MaliFd *fe = fd_lookup(fd);
        if (fe && fe->kind == MALI_FD_DEVICE && fe->dev && fe->dev->wddm) {
            struct drm_panfrost_get_param *p = (struct drm_panfrost_get_param *)arg;
            if (p->param == DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP ||
                p->param == DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP_FREQUENCY) {
                UINT64 ticks = 0, freq = 0;
                if (MaliWddmKmtQueryGpuClockExp(fe->dev->wddm, &ticks, &freq)) {
                    p->value = (p->param == DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP) ? ticks : freq;
                    return 0;
                }
                errno = ENOTTY;
                return -1;
            }
        }
    }
    return mali_drm_orig_drmIoctl(fd, request, arg);
}

extern "C" drmVersionPtr __cdecl
drmGetVersion(int fd)
{
    drmVersionPtr v = mali_drm_orig_drmGetVersion(fd);
    if (!v)
        return NULL;

    if (exp_wddm_timestamp_enabled()) {
        struct MaliFd *f = fd_lookup(fd);
        if (f && f->kind == MALI_FD_DEVICE && f->dev && f->dev->wddm && !f->dev->kbase_node) {
            UINT64 ticks = 0, freq = 0;
            /* Honest runtime probe: only upgrade DRM minor to 3 if the KMD
             * actually responds with a valid hardware GPU clock calibration. */
            if (MaliWddmKmtQueryGpuClockExp(f->dev->wddm, &ticks, &freq))
                v->version_minor = 3;
        }
    }
    return v;
}
