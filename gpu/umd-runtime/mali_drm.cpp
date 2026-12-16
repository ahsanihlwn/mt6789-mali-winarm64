/*
 * mali_drm.cpp  -  libdrm-compatible shim over the Mali KMD (Windows ARM64).
 *
 * WHY THIS EXISTS
 * ---------------
 * Mesa's PanVK panfrost (Job Manager) backend is written against Linux DRM:
 * it opens /dev/dri/renderD128, enumerates devices with drmGetDevices2(),
 * creates/maps buffer objects with the DRM_IOCTL_PANFROST_* ioctls, and
 * synchronises with DRM sync objects. None of that exists on Windows.
 *
 * This file supplies exactly that surface and translates it onto our own
 * kernel driver through windrv/umd's MaliUmd* API (mali_kmd_ioctl.h, ABI v2).
 * Mesa itself is not modified: it keeps calling libdrm and gets a working
 * render node. See windrv/PANVK-SHIM.md for the design discussion.
 *
 * What is emulated
 *   - one synthetic DRM device, /dev/dri/renderD128, backed by the Mali KMD
 *   - drmVersion -> "panfrost" (so Mesa picks the panfrost KMOD backend)
 *   - DRM_IOCTL_PANFROST_{CREATE_BO,GET_BO_OFFSET,MMAP_BO,GET_PARAM,WAIT_BO,
 *     MADVISE,SUBMIT}
 *   - DRM sync objects (binary + timeline), entirely in user mode
 *   - mmap/munmap of buffer objects: returns the KMD's existing CPU mapping
 *
 * Why sync objects can live in user mode
 *   Our KMD submits jobs synchronously (MALI_KMD_JOB_SUBMIT with TimeoutMs
 *   polls until completion). Therefore an out_sync is already satisfied by the
 *   time the submit ioctl returns, and waiting on an in_sync reduces to a
 *   user-mode flag check. No kernel fence object is needed.
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * Do not let the UCRT declare the POSIX spellings (open/close/read/...) as
 * __declspec(dllimport): we define those here, and defining a dllimport
 * function is an error. The underscored _open/_close stay declared.
 */
#define _CRT_DECLARE_NONSTDC_NAMES 0
#define _CRT_SECURE_NO_WARNINGS 1

#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <time.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <dlfcn.h>

#include "mali_umd.h"

/* <windows.h> pulls in winsock.h, which defines its own _IO/_IOR/_IOW. Our
 * cross/compat/sys/ioccom.h (included by drm.h) owns those names for the DRM
 * request encoding; clear the Winsock ones first so the definitions do not
 * conflict. */
#ifdef _IO
#  undef _IO
#endif
#ifdef _IOR
#  undef _IOR
#endif
#ifdef _IOW
#  undef _IOW
#endif
#ifdef _IOWR
#  undef _IOWR
#endif

#include "xf86drm.h"
#include "drm-uapi/drm.h"
#include "drm-uapi/panfrost_drm.h"
#include "drm-uapi/mali_kbase_ioctl.h"
#include "mali_wddm_kmt.h"
#include "mali_wddm_allocation.h"

#ifndef ENODEV
#  define ENODEV 19
#endif
#ifndef ENOTTY
#  define ENOTTY 25
#endif
#ifndef ETIME
#  define ETIME 132
#endif
#ifndef EBADF
#  define EBADF 9
#endif
#ifndef EBUSY
#  define EBUSY 16
#endif
#ifndef ETIMEDOUT
#  define ETIMEDOUT 138
#endif

/* ------------------------------------------------------------------ */
/* Tunables                                                            */
/* ------------------------------------------------------------------ */

#define MALI_MAX_FDS          64
#define MALI_MAX_SYNCOBJS     4096
#define MALI_BO_HASH_BITS     8u
#define MALI_BO_HASH_SIZE     (1u << MALI_BO_HASH_BITS)
#define MALI_MAX_DRM_HANDLES  32768u
#define MALI_DRM_HANDLE_WORDS (MALI_MAX_DRM_HANDLES / 64u)
#define MALI_FD_BASE          0x40000000   /* never collides with CRT fds   */
#define MALI_MMAP_BASE        0x10000000u  /* fake DRM mmap offsets         */

/* GPU register offsets (see the Linux panfrost_regs.h). We read these through
 * MALI_REG_BLOCK_GPU to answer DRM_PANFROST_PARAM_*, exactly like the kernel's
 * panfrost_gpu_init_features() does. */
#define GPU_REG_ID                  0x000
#define GPU_REG_L2_FEATURES         0x004
#define GPU_REG_CORE_FEATURES       0x008
#define GPU_REG_TILER_FEATURES      0x00C
#define GPU_REG_MEM_FEATURES        0x010
#define GPU_REG_MMU_FEATURES        0x014
#define GPU_REG_AS_PRESENT          0x018
#define GPU_REG_JS_PRESENT          0x01C
#define GPU_REG_AFBC_FEATURES       0x04C
#define GPU_REG_TIMESTAMP_LO        0x098
#define GPU_REG_TIMESTAMP_HI        0x09C
#define GPU_REG_MAX_THREADS         0x0A0
#define GPU_REG_MAX_WORKGROUP_SIZE  0x0A4
#define GPU_REG_MAX_BARRIER_SIZE    0x0A8
#define GPU_REG_THREAD_FEATURES     0x0AC
#define GPU_REG_TEXTURE_FEATURES(n) (0x0B0 + (n) * 4)
#define GPU_REG_JS_FEATURES(n)      (0x0C0 + (n) * 4)
#define GPU_REG_SHADER_PRESENT_LO   0x100
#define GPU_REG_SHADER_PRESENT_HI   0x104
#define GPU_REG_TILER_PRESENT_LO    0x110
#define GPU_REG_TILER_PRESENT_HI    0x114
#define GPU_REG_L2_PRESENT_LO       0x120
#define GPU_REG_L2_PRESENT_HI       0x124
#define GPU_REG_COHERENCY_FEATURES  0x300
#define GPU_REG_THREAD_TLS_ALLOC    0x310
#define GPU_REG_STACK_PRESENT_LO    0xE00
#define GPU_REG_STACK_PRESENT_HI    0xE04

/* ------------------------------------------------------------------ */
/* kbase uAPI constants (see V9-PANVK-PLAN.md 3.5)                     */
/* ------------------------------------------------------------------ */
/* The v9 PanVK stack speaks the Arm kbase ioctl ABI instead of DRM, so the
 * shim implements the JM subset of it on top of our own KMD. */
#define MALI_KBASE_PAGE_SIZE        4096ull

/* kbase maps its tracking page at a fixed "gpu address" of 3 << 12. */
#define MALI_KBASE_TRACKING_HANDLE  (3ull << 12)

/* Completion records: base_jd_event_v2, and the cap the stack passes to read()
 * (PANVK_KBASE_MAX_EVENTS in panvk_vX_gpu_queue.c). */
#define MALI_KBASE_MAX_EVENTS       512

/* base_jd_atom_v2 offsets inside one 64-byte submit stride (the stack's
 * PANVK_KBASE_ATOM_STRIDE).  pre_dep lives at 36..39, atom_number at 40 and
 * core_req at 44; only the latter two matter to the kernel side. */
#define MALI_KBASE_ATOM_JC          0
#define MALI_KBASE_ATOM_CORE_REQ    44
#define MALI_KBASE_ATOM_NUMBER      40
#define MALI_KBASE_ATOM_STRIDE      64

/* core_req bits (mali_base_jm_kernel.h, r54p1, matching panvk_vX_gpu_queue.c). */
#define MALI_BASE_JD_REQ_DEP                   0u
#define MALI_BASE_JD_REQ_FS                    (1u << 0)
#define MALI_BASE_JD_REQ_SOFT_JOB              (1u << 9)
#define MALI_BASE_JD_REQ_EVENT_ONLY_ON_FAILURE (1u << 12)
#define MALI_BASE_JD_SOFT_FENCE_TRIGGER        (MALI_BASE_JD_REQ_SOFT_JOB | 0x2u)
#define MALI_BASE_JD_SOFT_FENCE_WAIT           (MALI_BASE_JD_REQ_SOFT_JOB | 0x3u)

/* base_jd_event_code values we emit. */
#define MALI_BASE_JD_EVENT_DONE     0x01u
#define MALI_BASE_JD_EVENT_FAILED   0x40u

/* What a BASE_JD_REQ_SOFT_FENCE_TRIGGER atom points at: kbase writes the
 * sync-file fd it created into this struct (jm/mali_base_jm_kernel.h). */
struct KbaseBaseFence {
    int32_t fd;
    int32_t stream_fd;
};

/* ------------------------------------------------------------------ */
/* Small logging helper (debugger only, no CRT stdio dependency)       */
/* ------------------------------------------------------------------ */
static void
mali_log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    OutputDebugStringA("[mali-drm] ");
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
    fprintf(stderr, "[mali-drm] %s\n", buf);
    fflush(stderr);
}

/* ------------------------------------------------------------------ */
/* Objects                                                             */
/* ------------------------------------------------------------------ */

struct MaliBo {
    struct MaliBo *next;
    struct MaliBo *prev;
    struct MaliBo *hash_next;
    struct MaliBo *mmap_hash_next;
    uint32_t handle;
    uint32_t drm_handle;
    uint32_t mmap_off;
    uint64_t size;
    uint64_t gpu_va;
    void    *cpu_va;
    volatile LONG64 pending_fence[2];
};

/* A reference-counted synchronisation state. Both syncobj handles and exported
 * sync-file descriptors point at one of these; a syncobj destroy only drops a
 * reference. */
struct MaliSync {
    LONG     refs;
    bool     timeline;
    bool     has_fence;
    volatile LONG signaled;
    uint64_t point;
    uint64_t wddm_fence[2];
};

static void
atomic_max_u64(volatile LONG64 *dst, uint64_t val)
{
    if (!val)
        return;
    for (;;) {
        LONG64 cur = InterlockedCompareExchange64(dst, 0, 0);
        if ((uint64_t)cur >= val)
            return;
        if (InterlockedCompareExchange64(dst, (LONG64)val, cur) == cur)
            return;
    }
}

/* Completion record delivered by read() on a kbase device fd.  This mirrors the
 * Arm uAPI's base_jd_event_v2 (mali_base_jm_kernel.h) and the copy the v9 stack
 * unpacks in panvk_vX_gpu_queue.c (struct panvk_kbase_event_v2):
 *
 *     __u32 event_code;  __u8 atom_number;  __u8 padding[3];
 *     struct base_jd_udata udata;        (a pair of __u64 values)
 *
 * The stack reads at most 32 of these per read() (PANVK_KBASE_MAX_EVENTS). */
struct MaliKbaseEvent {
    uint32_t event_code;
    uint8_t  atom_number;
    uint8_t  pad[3];
    uint64_t udata[2];
};
static_assert(sizeof(struct MaliKbaseEvent) == 24, "kbase event record size");

struct MaliDevice {
    LONG             refs;
    PMALI_UMD_DEVICE umd;
    MALI_WDDM_KMT_DEVICE *wddm;
    struct MaliBo   *bos;
    struct MaliBo   *bo_buckets[MALI_BO_HASH_SIZE];
    struct MaliBo   *mmap_buckets[MALI_BO_HASH_SIZE];
    uint64_t         handle_bitmap[MALI_DRM_HANDLE_WORDS];
    uint32_t         handle_hint;
    SRWLOCK          drm_bo_lock;
    uint32_t         next_mmap_off;
    bool             mmap_wrapped;
    struct MaliSync *syncs[MALI_MAX_SYNCOBJS];

    /* kbase uAPI emulation (see V9-PANVK-PLAN.md 3.5).  The v9 stack talks the
     * Arm kbase ioctl ABI rather than DRM, and completion is asynchronous: it
     * polls this fd and then read()s base_jd_event_v2 records.  The queue below
     * is that delivery path, so it must exist per device. */
    SRWLOCK  kbase_lock;
    HANDLE   kbase_evt;            /* auto-reset, signalled when events queue */
    bool     kbase_handshake;      /* VERSION_CHECK passed */
    uint32_t kbase_ev_head;
    uint32_t kbase_ev_count;
    struct MaliKbaseEvent kbase_ev[MALI_KBASE_MAX_EVENTS];
    uint64_t kbase_ev_fence[MALI_KBASE_MAX_EVENTS][2];
    uint64_t kbase_last_fence[2];

    /* Which face of the KMD this fd represents: /dev/dri/renderD128 (DRM,
     * Gallium panfrost) or /dev/mali0 (kbase, PanVK v9).  drmGetVersion()
     * reports it, and PanVK uses that name to decide whether a node is one it
     * can drive. */
    bool     kbase_node;
};

enum MaliFdKind {
    MALI_FD_NONE = 0,
    MALI_FD_DEVICE,
    MALI_FD_SYNCFILE,
};

struct MaliFd {
    enum MaliFdKind kind;
    struct MaliDevice *dev;      /* MALI_FD_DEVICE  */
    struct MaliSync   *sync;     /* MALI_FD_SYNCFILE */
    bool fence_snapshot;
};

static SRWLOCK         g_lock = SRWLOCK_INIT;
static struct MaliFd   g_fds[MALI_MAX_FDS];
static SRWLOCK         g_dev_lock = SRWLOCK_INIT;
static struct MaliDevice *g_shared_dev;
static volatile LONG   g_need_cpu_dirty = 0;

static bool
use_wddm_transport(void)
{
    char value[2];
    /* Default to WDDM KMT transport on Windows so Vulkan ICD / OpenGL / D3D
     * clients work out-of-the-box without requiring MALI_PANVK_WDDM=1.
     * Set MALI_PANVK_WDDM=0 to explicitly force the legacy standalone KMDF path. */
    if (GetEnvironmentVariableA("MALI_PANVK_WDDM", value, sizeof(value)) == 1 && value[0] == '0')
        return false;
    return true;
}

static BOOL
mali_bo_free(struct MaliDevice *dev, uint32_t handle)
{
    return dev->wddm ? MaliWddmKmtFree(dev->wddm, handle) : MaliUmdBoFree(dev->umd, handle);
}

/* ------------------------------------------------------------------ */
/* fd table                                                            */
/* ------------------------------------------------------------------ */

static void
fd_lock(void)   { AcquireSRWLockExclusive(&g_lock); }
static void
fd_unlock(void) { ReleaseSRWLockExclusive(&g_lock); }

/* Caller must NOT hold the lock. */
static struct MaliFd *
fd_lookup(int fd)
{
    struct MaliFd *out = NULL;
    int idx;

    if (fd < MALI_FD_BASE)
        return NULL;
    idx = fd - MALI_FD_BASE;
    if (idx < 0 || idx >= MALI_MAX_FDS)
        return NULL;

    AcquireSRWLockShared(&g_lock);
    if (g_fds[idx].kind != MALI_FD_NONE)
        out = &g_fds[idx];
    ReleaseSRWLockShared(&g_lock);
    return out;
}

extern "C" int
mali_drm_get_adapter_luid(int fd, uint8_t luid_bytes[8])
{
    if (!luid_bytes || fd < MALI_FD_BASE || fd - MALI_FD_BASE >= MALI_MAX_FDS)
        return 0;

    LUID luid;
    static_assert(sizeof(luid) == 8, "Vulkan LUID size");
    AcquireSRWLockShared(&g_lock);
    const MaliFd &entry = g_fds[fd - MALI_FD_BASE];
    const bool valid = entry.kind == MALI_FD_DEVICE && entry.dev &&
                       MaliWddmKmtGetAdapterLuid(entry.dev->wddm, &luid);
    ReleaseSRWLockShared(&g_lock);
    if (valid)
        memcpy(luid_bytes, &luid, sizeof(luid));
    return valid;
}

/* The caller keeps the kbase fd live for the duration of the import. */
extern "C" int
mali_drm_import_shared_bgra(int fd, uintptr_t handle, uint32_t width, uint32_t height,
                            uint64_t pitch, uint64_t *gpu_va, uint64_t *bytes)
{
    MaliFd *entry = fd_lookup(fd);
    if (!entry || entry->kind != MALI_FD_DEVICE || !entry->dev || !entry->dev->wddm ||
        !handle || !gpu_va || !bytes || width > MALI_WDDM_BGRA_MAX_DIMENSION ||
        pitch != MaliWddmBgraRowPitch(width)) {
        errno = EINVAL;
        return -1;
    }

    MaliDevice *dev = entry->dev;
    MaliBo *record = (MaliBo *)calloc(1, sizeof(*record));
    if (!record) {
        errno = ENOMEM;
        return -1;
    }
    MALI_UMD_BO bo = {};
    if (!MaliWddmKmtOpenSharedBgra(dev->wddm, (HANDLE)handle, width, height, &bo)) {
        free(record);
        errno = EINVAL;
        return -1;
    }
    record->handle = bo.Handle;
    record->size = bo.Size;
    record->gpu_va = bo.GpuVa;
    record->cpu_va = bo.CpuVa;
    AcquireSRWLockExclusive(&dev->drm_bo_lock);
    record->prev = NULL;
    record->next = dev->bos;
    if (dev->bos)
        dev->bos->prev = record;
    dev->bos = record;
    ReleaseSRWLockExclusive(&dev->drm_bo_lock);
    *gpu_va = record->gpu_va;
    *bytes = record->size;
    return 0;
}

/* Returns a synthetic fd, or -1. Caller must not hold the lock. */
static int
fd_alloc(enum MaliFdKind kind)
{
    int i, fd = -1;

    fd_lock();
    for (i = 0; i < MALI_MAX_FDS; i++) {
        if (g_fds[i].kind == MALI_FD_NONE) {
            g_fds[i].kind = kind;
            g_fds[i].dev  = NULL;
            g_fds[i].sync = NULL;
            g_fds[i].fence_snapshot = false;
            fd = MALI_FD_BASE + i;
            break;
        }
    }
    fd_unlock();
    return fd;
}

/* Drops whatever the slot holds and frees it. Caller must not hold the lock. */
static void
fd_free(int fd)
{
    struct MaliFd entry;
    int idx = fd - MALI_FD_BASE;
    struct MaliBo *bo, *next;

    if (idx < 0 || idx >= MALI_MAX_FDS)
        return;

    fd_lock();
    entry = g_fds[idx];
    g_fds[idx].kind = MALI_FD_NONE;
    g_fds[idx].dev  = NULL;
    g_fds[idx].sync = NULL;
    g_fds[idx].fence_snapshot = false;
    fd_unlock();

    if (entry.kind == MALI_FD_SYNCFILE && entry.sync) {
        if (InterlockedDecrement(&entry.sync->refs) == 0)
            free(entry.sync);
    } else if (entry.kind == MALI_FD_DEVICE && entry.dev) {
        struct MaliDevice *dev = entry.dev;
        bool destroy = false;

        AcquireSRWLockExclusive(&g_dev_lock);
        if (InterlockedDecrement(&dev->refs) == 0) {
            if (g_shared_dev == dev)
                g_shared_dev = NULL;
            destroy = true;
        }
        ReleaseSRWLockExclusive(&g_dev_lock);

        if (destroy) {
            for (bo = dev->bos; bo; bo = next) {
                next = bo->next;
                if (bo->handle)
                    mali_bo_free(dev, bo->handle);
                free(bo);
            }
            if (dev->kbase_evt)
                CloseHandle(dev->kbase_evt);
            if (dev->umd)
                MaliUmdClose(dev->umd);
            MaliWddmKmtClose(dev->wddm);
            free(dev);
        }
    }
}

/* Duplicate a synthetic descriptor onto the lowest free slot.  Only sync files
 * can be duplicated: a device fd names one device instance (and its event
 * queue), so a copy would be ambiguous.  Reached only through
 * fcntl(F_DUPFD_CLOEXEC) on the dma-buf export path, which is disabled here. */
static int
fd_dup_mali(int fd)
{
    struct MaliFd *fe = fd_lookup(fd);
    int nfd;

    if (!fe) {
        errno = EBADF;
        return -1;
    }
    if (fe->kind != MALI_FD_SYNCFILE || !fe->sync) {
        errno = EINVAL;
        return -1;
    }

    nfd = fd_alloc(MALI_FD_SYNCFILE);
    if (nfd < 0)
        return -1;

    fd_lock();
    InterlockedIncrement(&fe->sync->refs);
    g_fds[nfd - MALI_FD_BASE].sync = fe->sync;
    g_fds[nfd - MALI_FD_BASE].fence_snapshot = fe->fence_snapshot;
    fd_unlock();
    return nfd;
}

/* ------------------------------------------------------------------ */
/* Sync object helpers                                                 */
/* ------------------------------------------------------------------ */

static struct MaliSync *
sync_new(bool timeline, bool signaled)
{
    struct MaliSync *s = (struct MaliSync *)calloc(1, sizeof(*s));

    if (!s)
        return NULL;
    s->refs = 1;
    s->timeline = timeline;
    s->has_fence = signaled;
    s->signaled = signaled;
    s->point = signaled ? 1 : 0;
    return s;
}

static struct MaliSync *
sync_ref(struct MaliSync *s)
{
    if (s)
        InterlockedIncrement(&s->refs);
    return s;
}

static void
sync_unref(struct MaliSync *s)
{
    if (s && InterlockedDecrement(&s->refs) == 0)
        free(s);
}

/* Allocate a syncobj handle (must be nonzero: out_sync==0 means "none"). */
static uint32_t
sync_handle_alloc(struct MaliDevice *dev, struct MaliSync *s)
{
    uint32_t h;

    for (h = 1; h < MALI_MAX_SYNCOBJS; h++) {
        if (!dev->syncs[h]) {
            dev->syncs[h] = s;
            return h;
        }
    }
    return 0;
}

static struct MaliSync *
sync_handle_get(struct MaliDevice *dev, uint32_t handle)
{
    if (handle == 0 || handle >= MALI_MAX_SYNCOBJS)
        return NULL;
    return dev->syncs[handle];
}

static bool
sync_is_signaled(struct MaliDevice *dev, struct MaliSync *s, uint64_t point)
{
    if (!s)
        return false;
    if (s->timeline)
        return s->point >= point;
    if (InterlockedCompareExchange(&s->signaled, 0, 0) != 0)
        return true;
    if (s->has_fence && dev && dev->wddm &&
        MaliWddmKmtIsFenceSignaled(dev->wddm, s->wddm_fence)) {
        s->point = 1;
        InterlockedExchange(&s->signaled, 1);
        return true;
    }
    return false;
}

static void
sync_signal(struct MaliSync *s, uint64_t point)
{
    if (!s)
        return;
    if (s->timeline) {
        if (point > s->point)
            s->point = point;
        s->has_fence = true;
    } else {
        s->wddm_fence[0] = 0;
        s->wddm_fence[1] = 0;
        s->has_fence = true;
        s->point = 1;
        InterlockedExchange(&s->signaled, 1);
    }
}

static void
sync_set_wddm_fence(struct MaliSync *s, const uint64_t fence[2])
{
    if (!s)
        return;
    if (s->timeline) {
        sync_signal(s, s->point + 1);
        return;
    }
    if (!fence || (!fence[0] && !fence[1])) {
        sync_signal(s, 1);
        return;
    }
    s->wddm_fence[0] = fence[0];
    s->wddm_fence[1] = fence[1];
    s->has_fence = true;
    s->point = 0;
    InterlockedExchange(&s->signaled, 0);
}

static uint64_t
now_ns(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;

    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    if (!freq.QuadPart)
        return 0;
    return (uint64_t)((c.QuadPart / freq.QuadPart) * 1000000000ull) +
           (uint64_t)(((c.QuadPart % freq.QuadPart) * 1000000000ull) / freq.QuadPart);
}

static DWORD
abs_timeout_ns_to_ms(int64_t timeout_ns)
{
    if (timeout_ns < 0 || timeout_ns == INT64_MAX)
        return 5000u;
    if (timeout_ns == 0)
        return 0u;
    const uint64_t now = now_ns();
    if ((uint64_t)timeout_ns <= now)
        return 0u;
    const uint64_t rem = (uint64_t)timeout_ns - now;
    if (rem >= 5000000000ull)
        return 5000u;
    return (DWORD)((rem + 999999ull) / 1000000ull);
}

/* Wait until one or all of the given syncobjs satisfy their point.
 * timeout_ns is an absolute monotonic timestamp (or <= 0 / INT64_MAX).
 * Returns 0 on success, -1/ETIME on timeout. */
static int
sync_wait_many(struct MaliDevice *dev, const uint32_t *handles,
               const uint64_t *points, unsigned count, int64_t timeout_ns,
               unsigned flags, uint32_t *first_signaled)
{
    if (count == 0)
        return 0;

    /* Fast path for WDDM monitored-fence waits (avoids 1-15 ms Sleep(1) ticks). */
    if (dev && dev->wddm &&
        (count == 1 || (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL))) {
        uint64_t wait_fence[2] = {0, 0};
        bool all_binary_fenced = true;
        bool need_wait = false;

        for (unsigned i = 0; i < count; i++) {
            struct MaliSync *s = sync_handle_get(dev, handles[i]);
            uint64_t pt = points ? points[i] : 0;
            if (!s) {
                all_binary_fenced = false;
                break;
            }
            if (sync_is_signaled(dev, s, pt))
                continue;
            if (s->timeline || !s->has_fence) {
                all_binary_fenced = false;
                break;
            }
            if (s->wddm_fence[0] > wait_fence[0])
                wait_fence[0] = s->wddm_fence[0];
            if (s->wddm_fence[1] > wait_fence[1])
                wait_fence[1] = s->wddm_fence[1];
            need_wait = true;
        }
        if (all_binary_fenced) {
            if (!need_wait) {
                if (first_signaled && *first_signaled == UINT32_MAX)
                    *first_signaled = 0;
                return 0;
            }
            const DWORD timeoutMs = abs_timeout_ns_to_ms(timeout_ns);
            const MALI_WDDM_WAIT_RESULT wr =
                MaliWddmKmtWaitFences(dev->wddm, wait_fence, timeoutMs);
            if (wr == MALI_WDDM_WAIT_OK) {
                for (unsigned i = 0; i < count; i++) {
                    struct MaliSync *s = sync_handle_get(dev, handles[i]);
                    if (s && !s->timeline && s->has_fence) {
                        s->point = 1;
                        InterlockedExchange(&s->signaled, 1);
                    }
                }
                if (first_signaled && *first_signaled == UINT32_MAX)
                    *first_signaled = 0;
                return 0;
            }
            errno = (wr == MALI_WDDM_WAIT_BUSY) ? ETIME : EIO;
            return -1;
        }
    }

    uint64_t deadline = 0;
    bool infinite;

    infinite = (timeout_ns < 0) || (timeout_ns == INT64_MAX);
    if (!infinite && timeout_ns > 0)
        deadline = (uint64_t)timeout_ns;

    for (;;) {
        unsigned i;
        unsigned ok_count = 0;
        bool all_ok = true;

        for (i = 0; i < count; i++) {
            struct MaliSync *s = sync_handle_get(dev, handles[i]);
            uint64_t pt = points ? points[i] : 0;
            bool ok = s ? sync_is_signaled(dev, s, pt) : false;

            if (ok) {
                ok_count++;
                if (first_signaled && *first_signaled == UINT32_MAX)
                    *first_signaled = i;
            } else {
                all_ok = false;
                if (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL)
                    break;
            }
        }

        if (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) {
            if (all_ok)
                return 0;
        } else if (ok_count > 0) {
            return 0;
        }

        if (!infinite) {
            if (timeout_ns <= 0 || now_ns() >= deadline) {
                errno = ETIME;
                return -1;
            }
        }
        Sleep(1);
    }
}

/* ------------------------------------------------------------------ */
/* Buffer object helpers                                               */
/* ------------------------------------------------------------------ */

static inline struct MaliBo **
bo_hash_slot(struct MaliDevice *dev, uint32_t handle)
{
    const uint32_t h = handle * 0x9e3779b1u;
    return &dev->bo_buckets[h >> (32u - MALI_BO_HASH_BITS)];
}

static inline struct MaliBo **
bo_mmap_slot(struct MaliDevice *dev, uint32_t mmap_off)
{
    const uint32_t h = (mmap_off >> 16) * 0x9e3779b1u;
    return &dev->mmap_buckets[h >> (32u - MALI_BO_HASH_BITS)];
}

/* Compact reusable DRM handle allocator (1..MALI_MAX_DRM_HANDLES).
 * Panfrost indexes batch->bos and bo_table densely by drm_handle, so keeping
 * live handles tightly packed near 1 avoids 28,000-element batch scans. */
static uint32_t
bo_alloc_drm_handle_locked(struct MaliDevice *dev)
{
    for (uint32_t pass = 0; pass < 2u; ++pass) {
        const uint32_t start = (pass == 0) ? dev->handle_hint : 0u;
        const uint32_t end = (pass == 0) ? MALI_DRM_HANDLE_WORDS : dev->handle_hint;
        for (uint32_t w = start; w < end; ++w) {
            const uint64_t free_bits = ~dev->handle_bitmap[w];
            if (free_bits) {
                unsigned bit = (unsigned)__builtin_ctzll(free_bits);
                dev->handle_bitmap[w] |= (1ull << bit);
                dev->handle_hint = w;
                return (w << 6) + bit + 1u;
            }
        }
    }
    return 0;
}

static void
bo_free_drm_handle_locked(struct MaliDevice *dev, uint32_t handle)
{
    if (!handle || handle > MALI_MAX_DRM_HANDLES)
        return;
    const uint32_t idx = handle - 1u;
    const uint32_t w = idx >> 6;
    const unsigned bit = idx & 63u;
    dev->handle_bitmap[w] &= ~(1ull << bit);
    if (w < dev->handle_hint)
        dev->handle_hint = w;
}

static inline void
bo_list_insert_locked(struct MaliDevice *dev, struct MaliBo *bo)
{
    bo->prev = NULL;
    bo->next = dev->bos;
    if (dev->bos)
        dev->bos->prev = bo;
    dev->bos = bo;
    if (bo->drm_handle) {
        struct MaliBo **slot = bo_hash_slot(dev, bo->drm_handle);
        bo->hash_next = *slot;
        *slot = bo;
    }
    if (bo->mmap_off) {
        struct MaliBo **mslot = bo_mmap_slot(dev, bo->mmap_off);
        bo->mmap_hash_next = *mslot;
        *mslot = bo;
    }
}

static inline void
bo_list_remove_locked(struct MaliDevice *dev, struct MaliBo *bo)
{
    if (bo->prev)
        bo->prev->next = bo->next;
    else if (dev->bos == bo)
        dev->bos = bo->next;
    if (bo->next)
        bo->next->prev = bo->prev;
    bo->prev = NULL;
    bo->next = NULL;

    if (bo->drm_handle) {
        struct MaliBo **slot = bo_hash_slot(dev, bo->drm_handle);
        while (*slot && *slot != bo)
            slot = &(*slot)->hash_next;
        if (*slot)
            *slot = bo->hash_next;
        bo->hash_next = NULL;
        if (dev->wddm)
            bo_free_drm_handle_locked(dev, bo->drm_handle);
    }
    if (bo->mmap_off) {
        struct MaliBo **mslot = bo_mmap_slot(dev, bo->mmap_off);
        while (*mslot && *mslot != bo)
            mslot = &(*mslot)->mmap_hash_next;
        if (*mslot)
            *mslot = bo->mmap_hash_next;
        bo->mmap_hash_next = NULL;
    }
}

static struct MaliBo *
bo_find(struct MaliDevice *dev, uint32_t handle)
{
    if (!handle)
        return NULL;
    for (struct MaliBo *bo = *bo_hash_slot(dev, handle); bo; bo = bo->hash_next) {
        if (bo->drm_handle == handle)
            return bo;
    }
    return NULL;
}

static struct MaliBo *
bo_find_mmap(struct MaliDevice *dev, uint64_t off, uint64_t *delta)
{
    struct MaliBo *bo;

    /* Fast O(1) lookup by synthetic mmap_off bucket. */
    if (off >= MALI_MMAP_BASE && off < 0x80000000ull && (off & 0xFFFFull) == 0) {
        for (bo = *bo_mmap_slot(dev, (uint32_t)off); bo; bo = bo->mmap_hash_next) {
            if (bo->mmap_off == (uint32_t)off) {
                *delta = 0;
                return bo;
            }
        }
    }

    /* Synthetic DRM offsets from DRM_IOCTL_PANFROST_MMAP_BO (never zero). */
    for (bo = dev->bos; bo; bo = bo->next) {
        if (bo->mmap_off && off >= bo->mmap_off &&
            off - bo->mmap_off < bo->size) {
            *delta = off - bo->mmap_off;
            return bo;
        }
    }

    /* kbase convention: the mmap() offset is the region's GPU VA.  We hand
     * back a real GPU VA instead of a SAME_VA cookie, so the CPU address is
     * unrelated to it and this lookup is the only way back to the mapping. */
    for (bo = dev->bos; bo; bo = bo->next) {
        if (bo->gpu_va && off >= bo->gpu_va && off - bo->gpu_va < bo->size) {
            *delta = off - bo->gpu_va;
            return bo;
        }
    }

    return NULL;
}

/* Offsets stay below 2^31 because Mesa stores them in a 32-bit off_t.
 * Before the first wrap, bump allocation is O(1) and collision-free.
 * After wrap, reuse gaps without aliasing a live mapping or DRM handle. */
static uint32_t
bo_alloc_mmap_off(struct MaliDevice *dev, uint64_t size)
{
    const uint64_t limit = 0x80000000ull;
    if (!size || size > limit - MALI_MMAP_BASE)
        return 0;
    const uint64_t span = (size + 0xFFFFu) & ~0xFFFFull;
    const uint32_t start = dev->next_mmap_off;
    uint64_t off = start;

    if (!dev->mmap_wrapped && off + span <= limit) {
        dev->next_mmap_off = (uint32_t)(off + span);
        return (uint32_t)off;
    }

    bool wrapped = false;
    for (;;) {
        if (off + span > limit) {
            if (wrapped)
                return 0;
            off = MALI_MMAP_BASE;
            wrapped = true;
            dev->mmap_wrapped = true;
        }
        if (wrapped && off >= start)
            return 0;

        uint64_t next = off;
        for (const struct MaliBo *bo = dev->bos; bo; bo = bo->next) {
            if (!bo->mmap_off)
                continue;
            uint64_t end = (bo->mmap_off + bo->size + 0xFFFFu) & ~0xFFFFull;
            if (off + span > bo->mmap_off && off < end && next < end)
                next = end;
        }
        if (next == off) {
            dev->next_mmap_off = (uint32_t)(off + span);
            return (uint32_t)off;
        }
        off = next;
    }
}

/* ------------------------------------------------------------------ */
/* Register / parameter helpers                                        */
/* ------------------------------------------------------------------ */

static uint32_t
gpu_reg(struct MaliDevice *dev, uint32_t offset)
{
    UINT32 v = 0;

    if (!dev)
        return 0;
    if (dev->wddm)
        return MaliWddmKmtFeature(dev->wddm, offset);
    if (!dev->umd)
        return 0;
    if (!MaliUmdRegRead(dev->umd, MALI_REG_BLOCK_GPU, offset, &v))
        return 0;
    return v;
}

/* ------------------------------------------------------------------ */
/* ioctl translation                                                   */
/* ------------------------------------------------------------------ */

/* The DRM screen may serve several D3D devices in one process. Allocate its
 * synthetic handle and link the BO under the same lock. */
static bool
register_drm_bo(MaliDevice *dev, MaliBo *bo)
{
    AcquireSRWLockExclusive(&dev->drm_bo_lock);
    bo->mmap_off = bo_alloc_mmap_off(dev, bo->size);
    if (bo->mmap_off) {
        bo->drm_handle = dev->wddm ? bo_alloc_drm_handle_locked(dev) : bo->handle;
        if (bo->drm_handle)
            bo_list_insert_locked(dev, bo);
        else
            bo->mmap_off = 0;
    }
    ReleaseSRWLockExclusive(&dev->drm_bo_lock);
    return bo->mmap_off != 0 && bo->drm_handle != 0;
}

/* Borrow an address mapped through this process's D3D runtime. It stays
 * resident until the owning D3D resource is destroyed. */
extern "C" int
mali_drm_adopt_runtime_bo(int fd, uint64_t address, uint64_t bytes, uint32_t *gem)
{
    MaliFd *entry = fd_lookup(fd);
    if (!entry || entry->kind != MALI_FD_DEVICE || !entry->dev || !entry->dev->wddm ||
        entry->dev->kbase_node || !gem || !address || !bytes || address > UINT64_MAX - bytes ||
        ((address | bytes) & 4095u)) {
        errno = EINVAL;
        return -1;
    }

    MaliDevice *dev = entry->dev;
    auto *record = (MaliBo *)calloc(1, sizeof(MaliBo));
    if (!record) {
        errno = ENOMEM;
        return -1;
    }
    record->size = bytes;
    record->gpu_va = address;
    if (!register_drm_bo(dev, record)) {
        free(record);
        errno = ENOSPC;
        return -1;
    }
    *gem = record->drm_handle;
    return 0;
}

static int
mali_get_param(struct MaliDevice *dev, struct drm_panfrost_get_param *p)
{
    MALI_KMD_CAPS caps = {};
    uint64_t value = 0;
    uint32_t lo, hi;

    if (dev->wddm) {
        /* Gallium queries the same immutable registers as the kbase path.
         * Use the miniport's cached snapshot while VidMm owns the device. */
        caps.GpuIdRegister = gpu_reg(dev, GPU_REG_ID);
        caps.CoreFeatures = gpu_reg(dev, GPU_REG_CORE_FEATURES);
        caps.MmuFeatures = gpu_reg(dev, GPU_REG_MMU_FEATURES);
        if (p->param == DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP ||
            p->param == DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP_FREQUENCY) {
            errno = ENOTTY;
            return -1;
        }
    } else {
        MaliUmdGetCaps(dev->umd, &caps);
    }

    switch (p->param) {
    case DRM_PANFROST_PARAM_GPU_PROD_ID:
        value = (uint64_t)(caps.GpuIdRegister >> 16);
        break;
    case DRM_PANFROST_PARAM_GPU_REVISION:
        value = (uint64_t)(caps.GpuIdRegister & 0xFFFFu);
        break;
    case DRM_PANFROST_PARAM_CORE_FEATURES:
        value = caps.CoreFeatures;
        break;
    case DRM_PANFROST_PARAM_MMU_FEATURES:
        value = caps.MmuFeatures;
        break;

    case DRM_PANFROST_PARAM_SHADER_PRESENT:
        lo = gpu_reg(dev, GPU_REG_SHADER_PRESENT_LO);
        hi = gpu_reg(dev, GPU_REG_SHADER_PRESENT_HI);
        value = ((uint64_t)hi << 32) | lo;
        break;
    case DRM_PANFROST_PARAM_TILER_PRESENT:
        lo = gpu_reg(dev, GPU_REG_TILER_PRESENT_LO);
        hi = gpu_reg(dev, GPU_REG_TILER_PRESENT_HI);
        value = ((uint64_t)hi << 32) | lo;
        break;
    case DRM_PANFROST_PARAM_L2_PRESENT:
        lo = gpu_reg(dev, GPU_REG_L2_PRESENT_LO);
        hi = gpu_reg(dev, GPU_REG_L2_PRESENT_HI);
        value = ((uint64_t)hi << 32) | lo;
        break;
    case DRM_PANFROST_PARAM_STACK_PRESENT:
        lo = gpu_reg(dev, GPU_REG_STACK_PRESENT_LO);
        hi = gpu_reg(dev, GPU_REG_STACK_PRESENT_HI);
        value = ((uint64_t)hi << 32) | lo;
        break;

    case DRM_PANFROST_PARAM_AS_PRESENT:
        value = gpu_reg(dev, GPU_REG_AS_PRESENT);
        break;
    case DRM_PANFROST_PARAM_JS_PRESENT:
        value = gpu_reg(dev, GPU_REG_JS_PRESENT);
        break;
    case DRM_PANFROST_PARAM_L2_FEATURES:
        value = gpu_reg(dev, GPU_REG_L2_FEATURES);
        break;
    case DRM_PANFROST_PARAM_TILER_FEATURES:
        value = gpu_reg(dev, GPU_REG_TILER_FEATURES);
        break;
    case DRM_PANFROST_PARAM_MEM_FEATURES:
        value = gpu_reg(dev, GPU_REG_MEM_FEATURES);
        break;
    case DRM_PANFROST_PARAM_THREAD_FEATURES:
        value = gpu_reg(dev, GPU_REG_THREAD_FEATURES);
        break;
    case DRM_PANFROST_PARAM_MAX_THREADS:
        value = gpu_reg(dev, GPU_REG_MAX_THREADS);
        break;
    case DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ:
        value = gpu_reg(dev, GPU_REG_MAX_WORKGROUP_SIZE);
        break;
    case DRM_PANFROST_PARAM_THREAD_MAX_BARRIER_SZ:
        value = gpu_reg(dev, GPU_REG_MAX_BARRIER_SIZE);
        break;
    case DRM_PANFROST_PARAM_COHERENCY_FEATURES:
        value = gpu_reg(dev, GPU_REG_COHERENCY_FEATURES);
        if (!value)
            value = 1u << 0; /* COHERENCY_ACE_LITE */
        break;
    case DRM_PANFROST_PARAM_TEXTURE_FEATURES0:
    case DRM_PANFROST_PARAM_TEXTURE_FEATURES1:
    case DRM_PANFROST_PARAM_TEXTURE_FEATURES2:
    case DRM_PANFROST_PARAM_TEXTURE_FEATURES3:
        value = gpu_reg(dev, GPU_REG_TEXTURE_FEATURES(
            p->param - DRM_PANFROST_PARAM_TEXTURE_FEATURES0));
        break;
    case DRM_PANFROST_PARAM_JS_FEATURES0:
    case DRM_PANFROST_PARAM_JS_FEATURES1:
    case DRM_PANFROST_PARAM_JS_FEATURES2:
    case DRM_PANFROST_PARAM_JS_FEATURES3:
    case DRM_PANFROST_PARAM_JS_FEATURES4:
    case DRM_PANFROST_PARAM_JS_FEATURES5:
    case DRM_PANFROST_PARAM_JS_FEATURES6:
    case DRM_PANFROST_PARAM_JS_FEATURES7:
    case DRM_PANFROST_PARAM_JS_FEATURES8:
    case DRM_PANFROST_PARAM_JS_FEATURES9:
    case DRM_PANFROST_PARAM_JS_FEATURES10:
    case DRM_PANFROST_PARAM_JS_FEATURES11:
    case DRM_PANFROST_PARAM_JS_FEATURES12:
    case DRM_PANFROST_PARAM_JS_FEATURES13:
    case DRM_PANFROST_PARAM_JS_FEATURES14:
    case DRM_PANFROST_PARAM_JS_FEATURES15:
        value = gpu_reg(dev, GPU_REG_JS_FEATURES(
            p->param - DRM_PANFROST_PARAM_JS_FEATURES0));
        break;
    case DRM_PANFROST_PARAM_NR_CORE_GROUPS: {
        uint64_t l2 = ((uint64_t)gpu_reg(dev, GPU_REG_L2_PRESENT_HI) << 32) |
                      gpu_reg(dev, GPU_REG_L2_PRESENT_LO);
        unsigned n = 0;
        while (l2) { n += (unsigned)(l2 & 1); l2 >>= 1; }
        value = n ? n : 1;
        break;
    }
    case DRM_PANFROST_PARAM_THREAD_TLS_ALLOC:
        value = gpu_reg(dev, GPU_REG_THREAD_TLS_ALLOC);
        break;
    case DRM_PANFROST_PARAM_AFBC_FEATURES:
        /* This WDDM transport has no AFBC allocation or import ABI. */
        value = dev->wddm ? 0 : gpu_reg(dev, GPU_REG_AFBC_FEATURES);
        break;
    case DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP:
        value = ((uint64_t)gpu_reg(dev, GPU_REG_TIMESTAMP_HI) << 32) |
                gpu_reg(dev, GPU_REG_TIMESTAMP_LO);
        break;
    case DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP_FREQUENCY:
        value = (uint64_t)caps.MaxFreqKhz * 1000ull;
        break;
    default:
        errno = EINVAL;
        return -1;
    }

    p->value = value;
    return 0;
}

static BOOL
submit_wddm_gallium(struct MaliDevice *dev, const struct drm_panfrost_submit *submit, UINT node,
                    UINT64 fragment, UINT64 out_fence[2])
{
    out_fence[0] = 0;
    out_fence[1] = 0;
    if (!submit->bo_handle_count)
        return MaliWddmKmtSubmitForAllocationsEx(dev->wddm, node, submit->jc, NULL, 0, out_fence);
    const auto *handles = (const uint32_t *)(uintptr_t)submit->bo_handles;
    if (!handles)
        return FALSE;

    UINT32 stack[64];
    UINT32 *allocations = stack;
    if (submit->bo_handle_count > ARRAYSIZE(stack)) {
        allocations = (UINT32 *)calloc(submit->bo_handle_count, sizeof(*allocations));
        if (!allocations)
            return FALSE;
    }

    /* Keep the DRM records and their WDDM handles alive across submission so
     * Close cannot detach/destroy a BO until its PendingFence is recorded. */
    MaliBo *adopted_stack[32];
    UINT adopted_count = 0;
    BOOL adopted_overflow = FALSE;
    AcquireSRWLockShared(&dev->drm_bo_lock);
    UINT count = 0;
    BOOL valid = TRUE;
    for (UINT i = 0; i < submit->bo_handle_count; ++i) {
        MaliBo *bo = bo_find(dev, handles[i]);
        if (!bo) {
            valid = FALSE;
            break;
        }
        /* Adopted DXGI surfaces are managed by the runtime and have
         * no CPU mapping or allocation handle in this transport. */
        if (bo->handle) {
            allocations[count++] = bo->handle;
        } else if (adopted_count < ARRAYSIZE(adopted_stack)) {
            adopted_stack[adopted_count++] = bo;
        } else {
            adopted_overflow = TRUE;
        }
    }
    const BOOL complete = valid && (fragment ?
        MaliWddmKmtSubmitRenderPairEx(dev->wddm, submit->jc, fragment, allocations, count, out_fence) :
        MaliWddmKmtSubmitForAllocationsEx(dev->wddm, node, submit->jc, allocations, count, out_fence));
    if (complete && (adopted_count || adopted_overflow) && (out_fence[0] || out_fence[1])) {
        if (!adopted_overflow) {
            for (UINT i = 0; i < adopted_count; ++i) {
                atomic_max_u64(&adopted_stack[i]->pending_fence[0], out_fence[0]);
                atomic_max_u64(&adopted_stack[i]->pending_fence[1], out_fence[1]);
            }
        } else {
            for (UINT i = 0; i < submit->bo_handle_count; ++i) {
                MaliBo *bo = bo_find(dev, handles[i]);
                if (bo && !bo->handle) {
                    atomic_max_u64(&bo->pending_fence[0], out_fence[0]);
                    atomic_max_u64(&bo->pending_fence[1], out_fence[1]);
                }
            }
        }
    }
    ReleaseSRWLockShared(&dev->drm_bo_lock);
    if (allocations != stack)
        free(allocations);
    return complete;
}

static int
mali_submit(struct MaliDevice *dev, const struct drm_panfrost_submit *s, UINT64 fragment = 0)
{
    MALI_UMD_SUBMIT sub;
    UINT32 js_status = 0, irq_stat = 0;
    UINT64 out_fence[2] = {0, 0};

    /* Honour in-syncs before queuing work that depends on them. */
    if (s->in_sync_count && s->in_syncs) {
        const uint32_t *handles = (const uint32_t *)(uintptr_t)s->in_syncs;
        unsigned i;

        for (i = 0; i < s->in_sync_count; i++) {
            if (!sync_is_signaled(dev, sync_handle_get(dev, handles[i]), 0)) {
                uint32_t first = UINT32_MAX;
                if (sync_wait_many(dev, &handles[i], NULL, 1, -1,
                                   DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL,
                                   &first))
                    return -1;
            }
        }
    }

    /* Native G57 JS_FEATURES: slot 0 includes fragment, slot 1 compute /
     * vertex / tiler. The prior reversed mapping sent compute to slot 0. */
    ZeroMemory(&sub, sizeof(sub));
    sub.Slot = (s->requirements & PANFROST_JD_REQ_FS) ? 0u : 1u;
    sub.Flags = 0x4u; /* MALI_JOB_FLAG_JOB_CHAIN A/B */
    sub.Jc = s->jc;
    sub.Affinity = 0;
    sub.AsNumber = 0;
    sub.TimeoutMs = 5000;

    BOOL submitted = dev->wddm ? submit_wddm_gallium(dev, s, sub.Slot, fragment, out_fence) :
                                 MaliUmdJobSubmit(dev->umd, &sub, &js_status, &irq_stat);
    if (!submitted) {
        mali_log("submit failed (jc=0x%llx slot=%u)", (unsigned long long)s->jc,
                 sub.Slot);
        errno = EIO;
        return -1;
    }
    if (js_status != 0) {
        mali_log("job rejected (jc=0x%llx slot=%u js=0x%x irq=0x%x)",
                 (unsigned long long)s->jc, sub.Slot, js_status, irq_stat);
        errno = EIO;
        return -1;
    }

    if (s->out_sync) {
        if (out_fence[0] || out_fence[1])
            sync_set_wddm_fence(sync_handle_get(dev, s->out_sync), out_fence);
        else
            sync_signal(sync_handle_get(dev, s->out_sync), 1);
    }

    return 0;
}

extern "C" int
mali_drm_supports_render_pair(int fd)
{
    const MaliFd *entry = fd_lookup(fd);
    return entry && entry->kind == MALI_FD_DEVICE && entry->dev && !entry->dev->kbase_node &&
           MaliWddmKmtSupportsRenderPair(entry->dev->wddm);
}

extern "C" int
mali_drm_submit_render_pair(int fd, const struct drm_panfrost_submit *tiler, uint64_t fragment)
{
    const MaliFd *entry = fd_lookup(fd);
    if (!entry || entry->kind != MALI_FD_DEVICE || !entry->dev || entry->dev->kbase_node ||
        !MaliWddmKmtSupportsRenderPair(entry->dev->wddm) || !tiler || !tiler->bo_handle_count ||
        !fragment || (tiler->requirements & PANFROST_JD_REQ_FS)) {
        errno = EINVAL;
        return -1;
    }
    return mali_submit(entry->dev, tiler, fragment);
}

static int
sync_ioctl(struct MaliDevice *dev, unsigned long request, void *arg);

static int
drm_dispatch(struct MaliDevice *dev, unsigned long request, void *arg)
{
    switch (request) {
    case DRM_IOCTL_PANFROST_CREATE_BO: {
        struct drm_panfrost_create_bo *p =
            (struct drm_panfrost_create_bo *)arg;
        MALI_UMD_BO bo;
        struct MaliBo *nb;

        ZeroMemory(&bo, sizeof(bo));
        if (dev->wddm && (p->flags & ~(PANFROST_BO_HEAP | PANFROST_BO_NOEXEC))) {
            errno = EINVAL;
            return -1;
        }
        BOOL allocated = dev->wddm ?
            MaliWddmKmtAlloc(dev->wddm, p->size, !(p->flags & PANFROST_BO_NOEXEC), &bo) :
            MaliUmdBoAlloc(dev->umd, p->size, MALI_BO_CPU_RD | MALI_BO_CPU_WR |
                            MALI_BO_GPU_RD | MALI_BO_GPU_WR, &bo);
        if (!allocated) {
            errno = ENOMEM;
            return -1;
        }

        nb = (struct MaliBo *)calloc(1, sizeof(*nb));
        if (!nb) {
            mali_bo_free(dev, bo.Handle);
            errno = ENOMEM;
            return -1;
        }
        nb->handle   = bo.Handle;
        nb->size     = bo.Size;
        nb->gpu_va   = bo.GpuVa;
        nb->cpu_va   = bo.CpuVa;
        if (!register_drm_bo(dev, nb)) {
            mali_bo_free(dev, bo.Handle);
            free(nb);
            errno = ENOSPC;
            return -1;
        }
        p->handle = nb->drm_handle;
        p->offset = bo.GpuVa;
        return 0;
    }

    case DRM_IOCTL_PANFROST_GET_BO_OFFSET: {
        struct drm_panfrost_get_bo_offset *p =
            (struct drm_panfrost_get_bo_offset *)arg;
        AcquireSRWLockShared(&dev->drm_bo_lock);
        const MaliBo *bo = bo_find(dev, p->handle);
        const bool found = bo != NULL;
        if (found)
            p->offset = bo->gpu_va;
        ReleaseSRWLockShared(&dev->drm_bo_lock);
        if (!found) { errno = EINVAL; return -1; }
        return 0;
    }

    case DRM_IOCTL_PANFROST_MMAP_BO: {
        struct drm_panfrost_mmap_bo *p = (struct drm_panfrost_mmap_bo *)arg;
        AcquireSRWLockShared(&dev->drm_bo_lock);
        const MaliBo *bo = bo_find(dev, p->handle);
        const bool found = bo != NULL;
        if (found)
            p->offset = bo->mmap_off;
        ReleaseSRWLockShared(&dev->drm_bo_lock);
        if (!found) { errno = EINVAL; return -1; }
        return 0;
    }

    case DRM_IOCTL_PANFROST_GET_PARAM:
        return mali_get_param(dev, (struct drm_panfrost_get_param *)arg);

    case DRM_IOCTL_PANFROST_WAIT_BO: {
        const auto *p = (const struct drm_panfrost_wait_bo *)arg;
        if (dev->wddm && p && p->handle) {
            AcquireSRWLockShared(&dev->drm_bo_lock);
            MaliBo *bo = bo_find(dev, p->handle);
            const UINT32 h = bo ? bo->handle : 0;
            UINT64 adopted_fence[2] = {0, 0};
            if (bo && !h) {
                adopted_fence[0] = (UINT64)InterlockedCompareExchange64(&bo->pending_fence[0], 0, 0);
                adopted_fence[1] = (UINT64)InterlockedCompareExchange64(&bo->pending_fence[1], 0, 0);
            }
            ReleaseSRWLockShared(&dev->drm_bo_lock);

            DWORD timeoutMs = 5000u;
            if (p->timeout_ns == 0)
                timeoutMs = 0u;
            else if (p->timeout_ns > 0 && p->timeout_ns < 5000000000ll)
                timeoutMs = (DWORD)(((uint64_t)p->timeout_ns + 999999ull) / 1000000ull);

            MALI_WDDM_WAIT_RESULT wr = MALI_WDDM_WAIT_OK;
            if (h)
                wr = MaliWddmKmtWaitBo(dev->wddm, h, timeoutMs);
            else if (adopted_fence[0] || adopted_fence[1])
                wr = MaliWddmKmtWaitFences(dev->wddm, adopted_fence, timeoutMs);

            if (wr == MALI_WDDM_WAIT_BUSY) {
                errno = (p->timeout_ns == 0) ? EBUSY : ETIMEDOUT;
                return -1;
            }
            if (wr != MALI_WDDM_WAIT_OK) {
                errno = EIO;
                return -1;
            }
        }
        return 0;
    }

    case DRM_IOCTL_PANFROST_MADVISE: {
        struct drm_panfrost_madvise *p = (struct drm_panfrost_madvise *)arg;
        p->retained = 1; /* never purge: our BOs are pinned in the KMD */
        return 0;
    }

    case DRM_IOCTL_PANFROST_SUBMIT:
        return mali_submit(dev, (struct drm_panfrost_submit *)arg);

    case DRM_IOCTL_PANFROST_PERFCNT_ENABLE:
    case DRM_IOCTL_PANFROST_PERFCNT_DUMP:
        errno = ENOTTY; /* not needed by PanVK's normal path */
        return -1;

    default:
        return sync_ioctl(dev, request, arg);
    }
}

/* ------------------------------------------------------------------ */
/* Sync object ioctls (used directly by panvk_vX_event.c/queue.c)      */
/* ------------------------------------------------------------------ */

static int
sync_ioctl(struct MaliDevice *dev, unsigned long request, void *arg)
{
    switch (request) {
    case DRM_IOCTL_SYNCOBJ_CREATE: {
        struct drm_syncobj_create *p = (struct drm_syncobj_create *)arg;
        bool signaled = (p->flags & DRM_SYNCOBJ_CREATE_SIGNALED) != 0;
        struct MaliSync *s = sync_new(false, signaled);
        uint32_t h;

        if (!s) { errno = ENOMEM; return -1; }
        h = sync_handle_alloc(dev, s);
        if (!h) { sync_unref(s); errno = ENOMEM; return -1; }
        p->handle = h;
        return 0;
    }

    case DRM_IOCTL_SYNCOBJ_DESTROY: {
        struct drm_syncobj_destroy *p = (struct drm_syncobj_destroy *)arg;
        struct MaliSync *s = sync_handle_get(dev, p->handle);
        if (!s) { errno = EINVAL; return -1; }
        dev->syncs[p->handle] = NULL;
        sync_unref(s);
        return 0;
    }

    case DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD: {
        struct drm_syncobj_handle *p = (struct drm_syncobj_handle *)arg;
        struct MaliSync *s = sync_handle_get(dev, p->handle);
        const bool snapshot = p->flags == DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE;

        if (!s || (p->flags && !snapshot)) { errno = EINVAL; return -1; }
        /* Snapshot export requires a fence (either already signaled or in-flight). */
        if (snapshot && (s->timeline || !s->has_fence)) { errno = EINVAL; return -1; }
        struct MaliSync *exported = NULL;
        if (snapshot) {
            const bool done = sync_is_signaled(dev, s, 0);
            exported = sync_new(false, done);
            if (exported) {
                exported->has_fence = true;
                if (!done) {
                    exported->wddm_fence[0] = s->wddm_fence[0];
                    exported->wddm_fence[1] = s->wddm_fence[1];
                }
            }
        } else {
            exported = sync_ref(s);
        }
        if (!exported) { errno = ENOMEM; return -1; }
        const int fd = fd_alloc(MALI_FD_SYNCFILE);
        if (fd < 0) { sync_unref(exported); errno = EMFILE; return -1; }
        fd_lock();
        g_fds[fd - MALI_FD_BASE].sync = exported;
        g_fds[fd - MALI_FD_BASE].fence_snapshot = snapshot;
        fd_unlock();
        p->fd = fd;
        return 0;
    }

    case DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE: {
        struct drm_syncobj_handle *p = (struct drm_syncobj_handle *)arg;
        const bool import_fence = p->flags == DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE;
        if (p->flags && !import_fence) { errno = EINVAL; return -1; }
        struct MaliSync *dst = import_fence ? sync_handle_get(dev, p->handle) : NULL;
        if (import_fence && (!dst || dst->timeline)) { errno = EINVAL; return -1; }
        if (p->fd < MALI_FD_BASE || p->fd - MALI_FD_BASE >= MALI_MAX_FDS) {
            errno = EBADF;
            return -1;
        }
        fd_lock();
        const MaliFd &fe = g_fds[p->fd - MALI_FD_BASE];
        struct MaliSync *s = fe.sync;
        if (fe.kind != MALI_FD_SYNCFILE || !s || fe.fence_snapshot != import_fence) {
            fd_unlock();
            errno = EBADF;
            return -1;
        }
        const bool done = sync_is_signaled(dev, s, 0);
        const bool has_f = s->has_fence;
        const uint64_t f0 = s->wddm_fence[0];
        const uint64_t f1 = s->wddm_fence[1];
        const bool tl = s->timeline;
        const uint64_t pt = s->point;
        fd_unlock();
        if (import_fence) {
            if (done) {
                sync_signal(dst, 1);
            } else if (has_f) {
                uint64_t f[2] = {f0, f1};
                sync_set_wddm_fence(dst, f);
            } else {
                dst->has_fence = false;
                dst->wddm_fence[0] = 0;
                dst->wddm_fence[1] = 0;
                dst->point = 0;
                InterlockedExchange(&dst->signaled, 0);
            }
            return 0;
        }
        struct MaliSync *ns = sync_new(tl, done);
        if (!ns) { errno = ENOMEM; return -1; }
        ns->point = pt;
        ns->has_fence = has_f;
        if (!done && has_f) {
            ns->wddm_fence[0] = f0;
            ns->wddm_fence[1] = f1;
        }

        const uint32_t h = sync_handle_alloc(dev, ns);
        if (!h) { sync_unref(ns); errno = ENOMEM; return -1; }
        p->handle = h;
        return 0;
    }

    case DRM_IOCTL_SYNCOBJ_WAIT: {
        struct drm_syncobj_wait *p = (struct drm_syncobj_wait *)arg;
        uint32_t first = UINT32_MAX;
        const uint32_t *handles = (const uint32_t *)(uintptr_t)p->handles;
        int ret;

        ret = sync_wait_many(dev, handles, NULL, p->count_handles,
                             p->timeout_nsec, p->flags, &first);
        if (ret == 0 && p->first_signaled)
            p->first_signaled = first;
        return ret;
    }

    case DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT: {
        struct drm_syncobj_timeline_wait *p =
            (struct drm_syncobj_timeline_wait *)arg;
        uint32_t first = UINT32_MAX;
        const uint32_t *handles = (const uint32_t *)(uintptr_t)p->handles;
        const uint64_t *points  = (const uint64_t *)(uintptr_t)p->points;
        int ret;

        ret = sync_wait_many(dev, handles, points, p->count_handles,
                             p->timeout_nsec, p->flags, &first);
        if (ret == 0 && p->first_signaled)
            p->first_signaled = first;
        return ret;
    }

    case DRM_IOCTL_SYNCOBJ_RESET: {
        struct drm_syncobj_array *p = (struct drm_syncobj_array *)arg;
        const uint32_t *handles = (const uint32_t *)(uintptr_t)p->handles;
        unsigned i;

        for (i = 0; i < p->count_handles; i++) {
            struct MaliSync *s = sync_handle_get(dev, handles[i]);
            if (!s) { errno = EINVAL; return -1; }
            s->has_fence = false;
            s->wddm_fence[0] = 0;
            s->wddm_fence[1] = 0;
            s->point = 0;
            InterlockedExchange(&s->signaled, 0);
        }
        return 0;
    }

    case DRM_IOCTL_SYNCOBJ_SIGNAL: {
        struct drm_syncobj_array *p = (struct drm_syncobj_array *)arg;
        const uint32_t *handles = (const uint32_t *)(uintptr_t)p->handles;
        unsigned i;

        for (i = 0; i < p->count_handles; i++) {
            struct MaliSync *s = sync_handle_get(dev, handles[i]);
            if (!s) { errno = EINVAL; return -1; }
            sync_signal(s, 1);
        }
        return 0;
    }

    case DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL: {
        struct drm_syncobj_timeline_array *p =
            (struct drm_syncobj_timeline_array *)arg;
        const uint32_t *handles = (const uint32_t *)(uintptr_t)p->handles;
        const uint64_t *points  = (const uint64_t *)(uintptr_t)p->points;
        unsigned i;

        for (i = 0; i < p->count_handles; i++) {
            struct MaliSync *s = sync_handle_get(dev, handles[i]);
            if (!s) { errno = EINVAL; return -1; }
            sync_signal(s, points[i]);
        }
        return 0;
    }

    case DRM_IOCTL_SYNCOBJ_QUERY: {
        struct drm_syncobj_timeline_array *p =
            (struct drm_syncobj_timeline_array *)arg;
        const uint32_t *handles = (const uint32_t *)(uintptr_t)p->handles;
        uint64_t *points  = (uint64_t *)(uintptr_t)p->points;
        unsigned i;

        for (i = 0; i < p->count_handles; i++) {
            struct MaliSync *s = sync_handle_get(dev, handles[i]);
            if (!s) { errno = EINVAL; return -1; }
            points[i] = s->timeline ? s->point : (sync_is_signaled(dev, s, 0) ? 1 : 0);
        }
        return 0;
    }

    case DRM_IOCTL_SYNCOBJ_TRANSFER: {
        struct drm_syncobj_transfer *p = (struct drm_syncobj_transfer *)arg;
        struct MaliSync *src = sync_handle_get(dev, p->src_handle);
        struct MaliSync *dst = sync_handle_get(dev, p->dst_handle);

        if (!src || !dst) { errno = EINVAL; return -1; }
        if (sync_is_signaled(dev, src, p->src_point)) {
            sync_signal(dst, p->dst_point);
        } else if (!src->timeline && !dst->timeline && src->has_fence) {
            sync_set_wddm_fence(dst, src->wddm_fence);
        }
        return 0;
    }

    default:
        mali_log("unsupported DRM request 0x%lx", request);
        errno = ENOTTY;
        return -1;
    }
}

/* ------------------------------------------------------------------ */
/* libdrm entry points                                                 */
/* ------------------------------------------------------------------ */

static int kbase_ioctl(struct MaliDevice *dev, unsigned long request, void *arg);

extern "C" int __cdecl
drmIoctl(int fd, unsigned long request, void *arg)
{
    struct MaliFd *fe = fd_lookup(fd);

    if (!fe || fe->kind != MALI_FD_DEVICE || !fe->dev) {
        errno = ENODEV;
        return -1;
    }
    if (((request >> 8) & 0xffu) == KBASE_IOCTL_TYPE)
        return kbase_ioctl(fe->dev, request, arg);
    return drm_dispatch(fe->dev, request, arg);
}

/* The syncobj wrappers below are what libdrm normally implements. Mesa's
 * vk_drm_syncobj.c calls them; panvk_vX_event.c calls drmIoctl directly. */

extern "C" int __cdecl
drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
    struct drm_syncobj_create args;
    ZeroMemory(&args, sizeof(args));
    args.flags = flags;
    if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &args))
        return -1;
    *handle = args.handle;
    return 0;
}

extern "C" int __cdecl
drmSyncobjDestroy(int fd, uint32_t handle)
{
    struct drm_syncobj_destroy args;
    ZeroMemory(&args, sizeof(args));
    args.handle = handle;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &args);
}

extern "C" int __cdecl
drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd)
{
    struct drm_syncobj_handle args;
    ZeroMemory(&args, sizeof(args));
    args.handle = handle;
    args.fd = -1;
    if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &args))
        return -1;
    *obj_fd = args.fd;
    return 0;
}

extern "C" int __cdecl
drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{
    struct drm_syncobj_handle args;
    ZeroMemory(&args, sizeof(args));
    args.fd = obj_fd;
    if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &args))
        return -1;
    *handle = args.handle;
    return 0;
}

extern "C" int __cdecl
drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{
    struct drm_syncobj_handle args = {};
    args.handle = handle;
    args.flags = DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE;
    args.fd = -1;
    if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &args))
        return -1;
    *sync_file_fd = args.fd;
    return 0;
}

extern "C" int __cdecl
drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{
    struct drm_syncobj_handle args = {};
    args.handle = handle;
    args.flags = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE;
    args.fd = sync_file_fd;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &args);
}

extern "C" int __cdecl
drmSyncobjWait(int fd, const uint32_t *handles, unsigned num_handles,
               int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
    struct drm_syncobj_wait args;
    ZeroMemory(&args, sizeof(args));
    args.handles = (uint64_t)(uintptr_t)handles;
    args.count_handles = num_handles;
    args.timeout_nsec = timeout_nsec;
    args.flags = flags;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &args);
}

extern "C" int __cdecl
drmSyncobjTimelineWait(int fd, const uint32_t *handles, const uint64_t *points,
                       unsigned num_handles, int64_t timeout_nsec,
                       unsigned flags, uint32_t *first_signaled)
{
    struct drm_syncobj_timeline_wait args;
    ZeroMemory(&args, sizeof(args));
    args.handles = (uint64_t)(uintptr_t)handles;
    args.points = (uint64_t)(uintptr_t)points;
    args.count_handles = num_handles;
    args.timeout_nsec = timeout_nsec;
    args.flags = flags;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &args);
}

extern "C" int __cdecl
drmSyncobjReset(int fd, const uint32_t *handles, uint32_t handle_count)
{
    struct drm_syncobj_array args;
    ZeroMemory(&args, sizeof(args));
    args.handles = (uint64_t)(uintptr_t)handles;
    args.count_handles = handle_count;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_RESET, &args);
}

extern "C" int __cdecl
drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t handle_count)
{
    struct drm_syncobj_array args;
    ZeroMemory(&args, sizeof(args));
    args.handles = (uint64_t)(uintptr_t)handles;
    args.count_handles = handle_count;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_SIGNAL, &args);
}

extern "C" int __cdecl
drmSyncobjTimelineSignal(int fd, const uint32_t *handles,
                         const uint64_t *points, uint32_t handle_count)
{
    struct drm_syncobj_timeline_array args;
    ZeroMemory(&args, sizeof(args));
    args.handles = (uint64_t)(uintptr_t)handles;
    args.points = (uint64_t)(uintptr_t)points;
    args.count_handles = handle_count;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &args);
}

extern "C" int __cdecl
drmSyncobjQuery(int fd, const uint32_t *handles, uint64_t *points,
                uint32_t handle_count)
{
    struct drm_syncobj_timeline_array args;
    ZeroMemory(&args, sizeof(args));
    args.handles = (uint64_t)(uintptr_t)handles;
    args.points = (uint64_t)(uintptr_t)points;
    args.count_handles = handle_count;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_QUERY, &args);
}

extern "C" int __cdecl
drmSyncobjTimelineQuery(int fd, const uint32_t *handles, uint64_t *points,
                        uint32_t handle_count)
{
    return drmSyncobjQuery(fd, handles, points, handle_count);
}

extern "C" int __cdecl
drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point,
                   uint32_t src_handle, uint64_t src_point, uint32_t flags)
{
    struct drm_syncobj_transfer args;
    ZeroMemory(&args, sizeof(args));
    args.dst_handle = dst_handle;
    args.dst_point = dst_point;
    args.src_handle = src_handle;
    args.src_point = src_point;
    args.flags = flags;
    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TRANSFER, &args);
}

/* ---- version ----------------------------------------------------- */

extern "C" drmVersionPtr __cdecl
drmGetVersion(int fd)
{
    drmVersionPtr v;
    struct MaliFd *f = fd_lookup(fd);

    if (!f) {
        errno = ENODEV;
        return NULL;
    }

    v = (drmVersionPtr)calloc(1, sizeof(*v));
    if (!v) {
        errno = ENOMEM;
        return NULL;
    }

    /* The node decides the name.  /dev/dri/renderD128 is the DRM face of the
     * KMD (Gallium panfrost, panfrost_kmod_ops); /dev/mali0 is the kbase face
     * (PanVK v9, kbase_kmod_ops).  PanVK's DRM probe accepts only "panfrost"
     * or "panthor" (panvk_physical_device.c:113), so "kbase" makes it skip
     * that node instead of aborting enumeration - which is what the Vulkan
     * build needs, since -Dpanfrost-kmds=kbase,panthor cannot create a
     * "panfrost" device at all. */
    v->name = _strdup(f->dev && f->dev->kbase_node ? "kbase" : "panfrost");
    v->date = _strdup("20260101");
    v->desc = _strdup("Mali KMD libdrm shim");
    if (!v->name || !v->date || !v->desc) {
        free(v->name); free(v->date); free(v->desc); free(v);
        errno = ENOMEM;
        return NULL;
    }
    v->name_len = (int)strlen(v->name);
    v->date_len = (int)strlen(v->date);
    v->desc_len = (int)strlen(v->desc);
    v->version_major = 1;
    /* WDDM exposes static feature values, not a live register timer. */
    v->version_minor = f->dev && f->dev->wddm && !f->dev->kbase_node ? 1 : 3;
    v->version_patchlevel = 0;
    return v;
}

extern "C" void __cdecl
drmFreeVersion(drmVersionPtr v)
{
    if (!v)
        return;
    free(v->name);
    free(v->date);
    free(v->desc);
    free(v);
}

/* ---- device enumeration ------------------------------------------ */

static drmDevicePtr
drm_device_new(void)
{
    drmDevicePtr d = (drmDevicePtr)calloc(1, sizeof(*d));

    if (!d)
        return NULL;
    d->nodes = (char **)calloc(DRM_NODE_MAX, sizeof(char *));
    if (!d->nodes) {
        free(d);
        return NULL;
    }
    d->nodes[DRM_NODE_RENDER] = _strdup("/dev/dri/renderD128");
    d->available_nodes = 1 << DRM_NODE_RENDER;
    d->bustype = DRM_BUS_PLATFORM;
    strcpy(d->businfo.platform.fullname, "mali");
    return d;
}

extern "C" int __cdecl
drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max_devices)
{
    PMALI_UMD_DEVICE probe;
    drmDevicePtr d;

    (void)flags;
    if (max_devices < 1 || !devices)
        return 0;

    /* Only advertise a node when the KMD is actually present, so Vulkan
     * enumerates zero physical devices instead of a dead one. */
    if (use_wddm_transport()) {
        MALI_WDDM_KMT_DEVICE *wddm = MaliWddmKmtOpen();
        if (!wddm)
            return 0;
        MaliWddmKmtClose(wddm);
    } else {
        probe = MaliUmdOpen();
        if (!probe)
            return 0;
        MaliUmdClose(probe);
    }

    d = drm_device_new();
    if (!d)
        return -ENOMEM;

    devices[0] = d;
    return 1;
}

extern "C" void __cdecl
drmFreeDevices(drmDevicePtr devices[], int count)
{
    int i;

    if (!devices)
        return;
    for (i = 0; i < count; i++) {
        drmDevicePtr d = devices[i];
        if (!d)
            continue;
        if (d->nodes) {
            int n;
            for (n = 0; n < DRM_NODE_MAX; n++)
                free(d->nodes[n]);
            free(d->nodes);
        }
        free(d);
        devices[i] = NULL;
    }
}

extern "C" int __cdecl
drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{
    (void)flags;
    if (!fd_lookup(fd) || !device) {
        errno = ENODEV;
        return -1;
    }
    *device = drm_device_new();
    if (!*device) {
        errno = ENOMEM;
        return -1;
    }
    return 0;
}

extern "C" void __cdecl
drmFreeDevice(drmDevicePtr *device)
{
    if (!device || !*device)
        return;
    drmFreeDevices(device, 1);
    *device = NULL;
}

extern "C" int __cdecl
drmDevicesEqual(drmDevicePtr a, drmDevicePtr b)
{
    if (!a || !b)
        return 0;
    if (a == b)
        return 1;
    if (a->bustype != b->bustype)
        return 0;
    if (a->available_nodes != b->available_nodes)
        return 0;
    return 1;
}

extern "C" int __cdecl
drmGetNodeTypeFromFd(int fd)
{
    return fd_lookup(fd) ? DRM_NODE_RENDER : -1;
}

extern "C" int __cdecl
drmGetCap(int fd, uint64_t capability, uint64_t *value)
{
    (void)fd;
    if (!value) {
        errno = EINVAL;
        return -1;
    }
    switch (capability) {
    case DRM_CAP_PRIME:
        *value = 0;             /* no dma-buf import/export */
        return 0;
    case DRM_CAP_TIMESTAMP_MONOTONIC:
        *value = 1;
        return 0;
    case DRM_CAP_SYNCOBJ:
        *value = 1;
        return 0;
    case DRM_CAP_SYNCOBJ_TIMELINE:
        *value = 1;
        return 0;
    default:
        errno = EINVAL;
        return -1;
    }
}

extern "C" int __cdecl
drmGetMagic(int fd, drm_magic_t *magic)
{
    if (!fd_lookup(fd) || !magic) {
        errno = ENODEV;
        return -1;
    }
    *magic = 0;
    return 0;
}

extern "C" int __cdecl
drmAuthMagic(int fd, drm_magic_t magic)
{
    (void)magic;
    return fd_lookup(fd) ? 0 : -1;
}

/* ---- PRIME ------------------------------------------------------- */

extern "C" int __cdecl
drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
    (void)fd; (void)handle; (void)flags; (void)prime_fd;
    errno = ENOTTY;
    return -1;
}

extern "C" int __cdecl
drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
    (void)fd; (void)prime_fd; (void)handle;
    errno = ENOTTY;
    return -1;
}

extern "C" int __cdecl
drmCloseBufferHandle(int fd, uint32_t handle)
{
    struct MaliFd *fe = fd_lookup(fd);
    struct MaliBo *bo;

    if (!fe || fe->kind != MALI_FD_DEVICE || !fe->dev) {
        errno = ENODEV;
        return -1;
    }

    AcquireSRWLockExclusive(&fe->dev->drm_bo_lock);
    bo = bo_find(fe->dev, handle);
    if (bo)
        bo_list_remove_locked(fe->dev, bo);
    ReleaseSRWLockExclusive(&fe->dev->drm_bo_lock);
    if (!bo) {
        errno = EINVAL;
        return -1;
    }

    if (bo->handle) {
        mali_bo_free(fe->dev, bo->handle);
    } else if (fe->dev->wddm) {
        /* Adopted DXGI runtime surface: wait only for the exact fence that
         * last referenced this BO (already unlinked above so no newer submit
         * can add a reference) before pfnDeallocateCb unmaps its GPU VA. */
        const UINT64 wait_fence[2] = {
            (UINT64)InterlockedCompareExchange64(&bo->pending_fence[0], 0, 0),
            (UINT64)InterlockedCompareExchange64(&bo->pending_fence[1], 0, 0)
        };
        if (wait_fence[0] || wait_fence[1])
            MaliWddmKmtWaitFences(fe->dev->wddm, wait_fence, 5000);
    }
    free(bo);
    return 0;
}

/* ------------------------------------------------------------------ */
/* mmap / munmap                                                       */
/* ------------------------------------------------------------------ */

extern "C" void *__cdecl
mmap(void *addr, size_t length, int prot, int flags, int fd, int64_t offset)
{
    struct MaliFd *fe = fd_lookup(fd);
    struct MaliBo *bo;
    uint64_t delta = 0;

    (void)addr; (void)prot; (void)flags;

    if (fe && fe->kind == MALI_FD_DEVICE && fe->dev) {
        /* kbase reads/writes a tracking page for outstanding atoms.  It is not
         * backed by anything we must keep in sync (our submits complete
         * synchronously), so a permanently zero page is enough. */
        if ((uint64_t)offset == MALI_KBASE_TRACKING_HANDLE) {
            static uint8_t tracking[MALI_KBASE_PAGE_SIZE];
            if (length > sizeof(tracking))
                return MAP_FAILED;
            return tracking;
        }

        MaliDevice *dev = fe->dev;
        AcquireSRWLockShared(&dev->drm_bo_lock);
        bo = bo_find_mmap(dev, (uint64_t)offset, &delta);
        uint32_t handle = 0;
        void *cpu_va = NULL;
        uint64_t bo_size = 0;
        if (bo) {
            handle = bo->handle;
            cpu_va = bo->cpu_va;
            bo_size = bo->size;
        }
        ReleaseSRWLockShared(&dev->drm_bo_lock);

        void *mapping = MAP_FAILED;
        if (!bo)
            errno = ENODEV;
        else if (!cpu_va || length > bo_size - delta)
            errno = EINVAL;
        else if (dev->wddm && !MaliWddmKmtMarkCpuMapped(dev->wddm, handle))
            errno = EIO;
        else
            mapping = (uint8_t *)cpu_va + delta;
        return mapping;
    }

    errno = ENODEV;
    return MAP_FAILED;
}

extern "C" int __cdecl
munmap(void *addr, size_t length)
{
    /* Buffer objects are owned by the KMD and stay mapped for the life of the
     * process; Mesa only ever unmaps BO ranges through pan_kmod_bo_munmap(). */
    (void)addr; (void)length;
    return 0;
}

extern "C" int __cdecl
mprotect(void *addr, size_t length, int prot)
{
    /* Only the Panfrost debug decoder calls mprotect(), to relax a read-only
     * mapping before patching it (src/panfrost/lib/genxml/decode_common.c).
     * BO mappings already come back read/write from the KMD, so there is
     * nothing to change; report success. */
    (void)addr; (void)length; (void)prot;
    return 0;
}

extern "C" int __cdecl
mincore(void *addr, size_t length, unsigned char *vec)
{
    /* <sys/mman.h> declares this for panvk_vX_gpu_queue.c's Linux-only debug
     * heap dump, which uses it as a hint to decide whether the tiler heap was
     * ever written. There is no Windows equivalent worth faking: our BO
     * mappings come from the KMD, and "resident" describes a lazily populated
     * Linux page, not a file/working-set page. The caller treats failure as
     * "residency unknown", so ENOSYS is the honest answer. */
    (void)addr; (void)length; (void)vec;
    errno = ENOSYS;
    return -1;
}

extern "C" int64_t __cdecl
pread(int fd, void *buf, size_t count, int64_t offset)
{
    /* <unistd.h> declares this.  Like read() above, a synthetic descriptor has
     * no file position to preserve, so reject it rather than seek on a slot
     * index the CRT would not understand. */
    __int64 saved;
    int n, err;

    if (fd >= MALI_FD_BASE) {
        errno = ENOSYS;
        return -1;
    }

    if (count > 0x7fffffffu)
        count = 0x7fffffffu;   /* _read() takes an unsigned int */

    saved = _lseeki64(fd, 0, SEEK_CUR);
    if (saved < 0)
        return -1;

    if (_lseeki64(fd, offset, SEEK_SET) < 0)
        return -1;

    n = _read(fd, buf, (unsigned int)count);
    err = errno;

    /* Restore the position even on failure, and report the read's errno, not
     * the seek's. */
    _lseeki64(fd, saved, SEEK_SET);
    errno = err;

    return n;
}

extern "C" int __cdecl
dladdr(const void *addr, Dl_info *info)
{
    /* <dlfcn.h> declares this for panvk_physical_device.c, which asks for the
     * path of the module containing a function so it can look for a "meta.json"
     * next to the DLL (FourFectVK's device-name string). glibc semantics:
     * 1 on success, 0 on failure, all fields zeroed otherwise.
     *
     * dli_fname must outlive the call, hence the static buffer; the only caller
     * runs once at physical-device creation, so the lack of thread safety is
     * not a concern (and a per-call allocation would have to be freed by
     * dlclose() semantics we do not have).
     *
     * The path is normalised to '/' because the caller takes the directory with
     * strrchr(dir, '/') and would otherwise get nothing back. */
    static char stored[1024];
    char buf[1024];
    HMODULE mod = NULL;
    DWORD n, i;

    if (!info)
        return 0;

    memset(info, 0, sizeof(*info));

    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)addr, &mod))
        return 0;

    n = GetModuleFileNameA(mod, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf))
        return 0;

    for (i = 0; i < n; i++) {
        if (buf[i] == '\\')
            buf[i] = '/';
    }

    memcpy(stored, buf, n + 1);
    info->dli_fname = stored;
    info->dli_fbase = (void *)mod;
    return 1;
}

/* ------------------------------------------------------------------ */
/* open / close interception                                           */
/* ------------------------------------------------------------------ */

static bool
is_drm_node(const char *path)
{
    return path && _strnicmp(path, "/dev/dri/", 9) == 0;
}

/* The v9 PanVK stack drives the GPU through kbase, and kbase's node is
 * /dev/mali0 (panvk_instance.c probes /dev/mali0..PAN_KBASE_MAX_NODES-1).  It
 * is the same KMD handle behind a different name: everything below open()
 * dispatches on the fd, and ioctl() picks the kbase or DRM decoder from there.
 */
static bool
is_kbase_node(const char *path)
{
    return path && _strnicmp(path, "/dev/mali0", 11) == 0;
}

static int
mali_open_device(bool useWddm, bool kbaseNode)
{
    struct MaliDevice *dev;
    int fd;

    AcquireSRWLockExclusive(&g_dev_lock);
    if (g_shared_dev) {
        dev = g_shared_dev;
        if (useWddm != (dev->wddm != NULL) || kbaseNode != dev->kbase_node) {
            ReleaseSRWLockExclusive(&g_dev_lock);
            errno = EBUSY;
            return -1;
        }
        InterlockedIncrement(&dev->refs);
        ReleaseSRWLockExclusive(&g_dev_lock);
    } else {
        PMALI_UMD_DEVICE umd = useWddm ? NULL : MaliUmdOpen();
        MALI_WDDM_KMT_DEVICE *wddm = useWddm ? MaliWddmKmtOpen() : NULL;
        if (wddm && MaliWddmKmtNeedsCpuDirtyTracking(wddm))
            InterlockedExchange(&g_need_cpu_dirty, 1);

        if (!umd && !wddm) {
            ReleaseSRWLockExclusive(&g_dev_lock);
            errno = ENODEV;
            return -1;
        }

        dev = (struct MaliDevice *)calloc(1, sizeof(*dev));
        if (!dev) {
            if (umd)
                MaliUmdClose(umd);
            MaliWddmKmtClose(wddm);
            ReleaseSRWLockExclusive(&g_dev_lock);
            errno = ENOMEM;
            return -1;
        }
        dev->umd = umd;
        dev->wddm = wddm;
        dev->refs = 1;
        InitializeSRWLock(&dev->drm_bo_lock);
        dev->next_mmap_off = MALI_MMAP_BASE;
        dev->kbase_node = kbaseNode;

        /* Manual-reset event guarded strictly inside kbase_lock: SetEvent on
         * non-empty queue, ResetEvent only when queue becomes empty (no lost wakeups). */
        dev->kbase_evt = CreateEventA(NULL, TRUE, FALSE, NULL);
        if (!dev->kbase_evt) {
            if (umd)
                MaliUmdClose(umd);
            MaliWddmKmtClose(wddm);
            free(dev);
            ReleaseSRWLockExclusive(&g_dev_lock);
            errno = ENOMEM;
            return -1;
        }

        /* Ensure the GPU block is readable for DRM_PANFROST_PARAM_*; the
         * KMD keeps it powered, this is harmless if it already is. */
        if (umd)
            MaliUmdPowerOn(umd);

        g_shared_dev = dev;
        ReleaseSRWLockExclusive(&g_dev_lock);
    }

    fd = fd_alloc(MALI_FD_DEVICE);
    if (fd < 0) {
        AcquireSRWLockExclusive(&g_dev_lock);
        if (InterlockedDecrement(&dev->refs) == 0) {
            if (g_shared_dev == dev)
                g_shared_dev = NULL;
            if (dev->kbase_evt)
                CloseHandle(dev->kbase_evt);
            if (dev->umd)
                MaliUmdClose(dev->umd);
            MaliWddmKmtClose(dev->wddm);
            free(dev);
        }
        ReleaseSRWLockExclusive(&g_dev_lock);
        errno = EMFILE;
        return -1;
    }
    fd_lock();
    g_fds[fd - MALI_FD_BASE].dev = dev;
    fd_unlock();
    return fd;
}

extern "C" int
mali_drm_open_wddm(void)
{
    return mali_open_device(true, false);
}

extern "C" int __cdecl
open(const char *path, int flags, int mode)
{
    const bool kbaseNode = is_kbase_node(path);
    if (!is_drm_node(path) && !kbaseNode)
        return _open(path, flags, mode);
    return mali_open_device(use_wddm_transport(), kbaseNode);
}

extern "C" int (__cdecl *__imp_open)(const char *, int, int) = open;

extern "C" int __cdecl
close(int fd)
{
    if (fd >= MALI_FD_BASE) {
        if (!fd_lookup(fd)) {
            errno = EBADF;
            return -1;
        }
        fd_free(fd);
        return 0;
    }
    return _close(fd);
}

extern "C" int (__cdecl *__imp_close)(int) = close;

/* ------------------------------------------------------------------ */
/* POSIX clock / poll / ioctl used by util/libsync.h                   */
/* ------------------------------------------------------------------ */

extern "C" int __cdecl
clock_gettime(int clk_id, struct timespec *tp)
{
    uint64_t ns;

    (void)clk_id;
    if (!tp) {
        errno = EINVAL;
        return -1;
    }
    ns = now_ns();
    tp->tv_sec = (time_t)(ns / 1000000000ull);
    tp->tv_nsec = (long)(ns % 1000000000ull);
    return 0;
}

/* ------------------------------------------------------------------ */
/* kbase uAPI (Arm Job Manager) on top of the Mali KMD                 */
/* ------------------------------------------------------------------ */
/* FourFectVK's Valhall v9 stack drives the GPU through Arm's kbase ioctl
 * ABI rather than DRM_PANFROST_*, so this runtime has to answer the JM subset
 * on the same fd the DRM shim uses.  The KMD stays an accelerator (see
 * V9-PANVK-PLAN.md 3.5, route A1): every ioctl here is a thin translation onto
 * the MaliUmd* helpers and the IOCTL_MALI_* ABI.
 *
 * Two translation points are worth calling out:
 *
 *  - SAME_VA.  On Linux kbase forces SAME_VA on 64-bit allocations, and the
 *    stack then treats the mmap()ed CPU address *as* the GPU VA
 *    (kbase_kmod.c: gpu_va = same_va ? (uintptr_t)cpu_ptr : alloc_gpu_va).
 *    That identity cannot hold inside a Windows process, so we clear the flag
 *    in out.flags and return the KMD's real GPU VA instead: the stack then
 *    uses out.gpu_va, and mmap() resolves the region by that VA.
 *
 *  - Completion.  The stack's default model is asynchronous: it polls the fd
 *    and read()s base_jd_event_v2 records.  Our KMD submits synchronously, so
 *    each accepted atom is completed immediately and one event is queued per
 *    atom (in submit order), which is exactly the ordering the stack's
 *    progress loop expects.
 */

#define MALI_KBASE_EVENT_SIZE 24

/* Queue one completion record paired with an optional WDDM completion fence.
 * Caller must not hold kbase_lock. */
static void
kbase_event_push(struct MaliDevice *dev, uint32_t code, uint8_t atom_number,
                 const uint64_t fence[2])
{
    AcquireSRWLockExclusive(&dev->kbase_lock);
    if (dev->kbase_ev_count >= MALI_KBASE_MAX_EVENTS) {
        ReleaseSRWLockExclusive(&dev->kbase_lock);
        mali_log("kbase: event queue full, dropping atom %u (code 0x%x)",
                 atom_number, code);
        return;
    }

    const uint32_t slot =
        (dev->kbase_ev_head + dev->kbase_ev_count) % MALI_KBASE_MAX_EVENTS;
    struct MaliKbaseEvent *e = &dev->kbase_ev[slot];

    e->event_code  = code;
    e->atom_number = atom_number;
    e->pad[0] = e->pad[1] = e->pad[2] = 0;
    e->udata[0] = e->udata[1] = 0;
    dev->kbase_ev_fence[slot][0] = fence ? fence[0] : 0;
    dev->kbase_ev_fence[slot][1] = fence ? fence[1] : 0;
    dev->kbase_ev_count++;
    SetEvent(dev->kbase_evt);
    ReleaseSRWLockExclusive(&dev->kbase_lock);
}

/* Drain up to count bytes of completed records whose WDDM fences are signaled.
 * Caller must not hold kbase_lock. Returns bytes copied, or -1/EAGAIN. */
static int
kbase_event_drain(struct MaliDevice *dev, void *buf, unsigned int count)
{
    uint8_t *out = (uint8_t *)buf;
    unsigned int n = 0;

    AcquireSRWLockExclusive(&dev->kbase_lock);
    while (dev->kbase_ev_count > 0 &&
           n + MALI_KBASE_EVENT_SIZE <= count) {
        const uint32_t head = dev->kbase_ev_head;
        const uint64_t *hf = dev->kbase_ev_fence[head];
        if (dev->wddm && (hf[0] || hf[1]) &&
            !MaliWddmKmtIsFenceSignaled(dev->wddm, hf))
            break;
        memcpy(out + n, &dev->kbase_ev[head], MALI_KBASE_EVENT_SIZE);
        n += MALI_KBASE_EVENT_SIZE;
        dev->kbase_ev_head = (head + 1) % MALI_KBASE_MAX_EVENTS;
        dev->kbase_ev_count--;
    }
    if (dev->kbase_ev_count == 0)
        ResetEvent(dev->kbase_evt);
    ReleaseSRWLockExclusive(&dev->kbase_lock);

    if (n == 0) {
        errno = EAGAIN;
        return -1;
    }
    return (int)n;
}

/* Create a sync-file fd backed by the latest kbase WDDM fence (or already
 * signaled when fence is zero/NULL). Used to answer FENCE_TRIGGER atoms. */
static int
kbase_sync_fd_create(struct MaliDevice *dev, const uint64_t fence[2])
{
    const bool has_pending = dev && dev->wddm && fence && (fence[0] || fence[1]) &&
                             !MaliWddmKmtIsFenceSignaled(dev->wddm, fence);
    struct MaliSync *s = sync_new(false, !has_pending);
    int fd;

    if (!s)
        return -1;
    if (has_pending)
        sync_set_wddm_fence(s, fence);

    fd = fd_alloc(MALI_FD_SYNCFILE);
    if (fd < 0) {
        sync_unref(s);
        return -1;
    }

    fd_lock();
    g_fds[fd - MALI_FD_BASE].sync = s;   /* transfers the initial reference */
    g_fds[fd - MALI_FD_BASE].fence_snapshot = true;
    fd_unlock();
    return fd;
}

static struct MaliBo *
kbase_bo_by_va(struct MaliDevice *dev, uint64_t va, uint64_t *delta)
{
    struct MaliBo *bo;

    for (bo = dev->bos; bo; bo = bo->next) {
        if (va >= bo->gpu_va && va - bo->gpu_va < bo->size) {
            if (delta)
                *delta = va - bo->gpu_va;
            return bo;
        }
    }
    return NULL;
}

extern "C" int
mali_drm_sync_kbase_cpu_read(int fd, uint64_t gpu_va)
{
    MaliFd *entry = fd_lookup(fd);
    if (!entry || entry->kind != MALI_FD_DEVICE || !entry->dev || !entry->dev->kbase_node)
        return 0;
    MaliDevice *dev = entry->dev;
    if (!dev->wddm)
        return 1; /* Legacy broker allocations are mapped uncached. */

    AcquireSRWLockShared(&dev->drm_bo_lock);
    const MaliBo *bo = kbase_bo_by_va(dev, gpu_va, NULL);
    const UINT32 handle = (bo && bo->gpu_va == gpu_va) ? bo->handle : 0;
    ReleaseSRWLockShared(&dev->drm_bo_lock);
    return handle ? MaliWddmKmtSyncCpuRead(dev->wddm, handle) : 0;
}

static void
mali_dump_va(struct MaliDevice *dev, const char *tag, uint64_t va, unsigned nwords)
{
    uint64_t off = 0;
    struct MaliBo *bo = kbase_bo_by_va(dev, va, &off);
    const uint32_t *w;
    unsigned i;

    if (!bo) {
        mali_log("%s 0x%llx: no live BO", tag, (unsigned long long)va);
        return;
    }
    if (off + nwords * 4u > bo->size) {
        mali_log("%s 0x%llx: short BO (off=0x%llx size=0x%llx)",
                 tag, (unsigned long long)va, (unsigned long long)off,
                 (unsigned long long)bo->size);
        return;
    }

    w = (const uint32_t *)(void *)((uint8_t *)(uintptr_t)bo->cpu_va + off);
    for (i = 0; i < nwords; i += 8) {
        mali_log("%s 0x%llx +%03x words %08x %08x %08x %08x %08x %08x %08x %08x",
                 tag, (unsigned long long)va, i * 4u,
                 w[i], w[i + 1], w[i + 2], w[i + 3],
                 w[i + 4], w[i + 5], w[i + 6], w[i + 7]);
    }
}

static void
kbase_bo_unlink(struct MaliDevice *dev, struct MaliBo *bo)
{
    bo_list_remove_locked(dev, bo);
}

/* --- KBASE_IOCTL_GET_GPUPROPS blob ---------------------------------- */

struct KbasePropOut {
    uint8_t *p;     /* NULL while probing the size */
    size_t   n;
};

static void
kprop_u32(struct KbasePropOut *w, uint32_t key, uint32_t v)
{
    if (w->p) {
        uint32_t hdr = (key << 2) | 2u;
        memcpy(w->p + w->n, &hdr, 4);
        memcpy(w->p + w->n + 4, &v, 4);
    }
    w->n += 8;
}

static void
kprop_u64(struct KbasePropOut *w, uint32_t key, uint64_t v)
{
    if (w->p) {
        uint32_t hdr = (key << 2) | 3u;
        memcpy(w->p + w->n, &hdr, 4);
        memcpy(w->p + w->n + 4, &v, 8);
    }
    w->n += 12;
}

/* Serialise exactly the properties kbase_kmod.c's kbase_dev_query_props()
 * reads, sourced from the same GPU registers the DRM_PANFROST_PARAM_* path
 * already uses (see mali_get_param above). */
static void
kbase_gpuprops_fill(struct MaliDevice *dev, struct KbasePropOut *w)
{
    uint32_t gpu_id = gpu_reg(dev, GPU_REG_ID);
    uint64_t shader =
        ((uint64_t)gpu_reg(dev, GPU_REG_SHADER_PRESENT_HI) << 32) |
        gpu_reg(dev, GPU_REG_SHADER_PRESENT_LO);
    uint64_t l2 =
        ((uint64_t)gpu_reg(dev, GPU_REG_L2_PRESENT_HI) << 32) |
        gpu_reg(dev, GPU_REG_L2_PRESENT_LO);

    kprop_u32(w, KBASE_GPUPROP_RAW_GPU_ID, gpu_id);
    kprop_u32(w, KBASE_GPUPROP_PRODUCT_ID, gpu_id >> 16);
    kprop_u32(w, KBASE_GPUPROP_MAJOR_REVISION, (gpu_id >> 12) & 0xfu);
    kprop_u32(w, KBASE_GPUPROP_MINOR_REVISION, (gpu_id >> 4) & 0xffu);
    kprop_u32(w, KBASE_GPUPROP_VERSION_STATUS, gpu_id & 0xfu);

    kprop_u32(w, KBASE_GPUPROP_RAW_CORE_FEATURES,
              gpu_reg(dev, GPU_REG_CORE_FEATURES));
    kprop_u32(w, KBASE_GPUPROP_RAW_TILER_FEATURES,
              gpu_reg(dev, GPU_REG_TILER_FEATURES));
    kprop_u32(w, KBASE_GPUPROP_RAW_MEM_FEATURES,
              gpu_reg(dev, GPU_REG_MEM_FEATURES));
    kprop_u32(w, KBASE_GPUPROP_RAW_MMU_FEATURES,
              gpu_reg(dev, GPU_REG_MMU_FEATURES));
    kprop_u32(w, KBASE_GPUPROP_RAW_L2_FEATURES,
              gpu_reg(dev, GPU_REG_L2_FEATURES));
    kprop_u64(w, KBASE_GPUPROP_RAW_SHADER_PRESENT, shader);
    kprop_u64(w, KBASE_GPUPROP_RAW_L2_PRESENT, l2);

    kprop_u32(w, KBASE_GPUPROP_RAW_TEXTURE_FEATURES_0,
              gpu_reg(dev, GPU_REG_TEXTURE_FEATURES(0)));
    kprop_u32(w, KBASE_GPUPROP_RAW_TEXTURE_FEATURES_1,
              gpu_reg(dev, GPU_REG_TEXTURE_FEATURES(1)));
    kprop_u32(w, KBASE_GPUPROP_RAW_TEXTURE_FEATURES_2,
              gpu_reg(dev, GPU_REG_TEXTURE_FEATURES(2)));
    kprop_u32(w, KBASE_GPUPROP_RAW_TEXTURE_FEATURES_3,
              gpu_reg(dev, GPU_REG_TEXTURE_FEATURES(3)));

    kprop_u32(w, KBASE_GPUPROP_RAW_THREAD_MAX_THREADS,
              gpu_reg(dev, GPU_REG_MAX_THREADS));
    kprop_u32(w, KBASE_GPUPROP_RAW_THREAD_MAX_WORKGROUP_SIZE,
              gpu_reg(dev, GPU_REG_MAX_WORKGROUP_SIZE));
    kprop_u32(w, KBASE_GPUPROP_RAW_THREAD_MAX_BARRIER_SIZE,
              gpu_reg(dev, GPU_REG_MAX_BARRIER_SIZE));
    kprop_u32(w, KBASE_GPUPROP_RAW_THREAD_FEATURES,
              gpu_reg(dev, GPU_REG_THREAD_FEATURES));
    kprop_u32(w, KBASE_GPUPROP_TLS_ALLOC,
              gpu_reg(dev, GPU_REG_THREAD_TLS_ALLOC));
    kprop_u32(w, KBASE_GPUPROP_RAW_COHERENCY_MODE,
              gpu_reg(dev, GPU_REG_COHERENCY_FEATURES));
}

/* --- memory ioctls --------------------------------------------------- */

static int
kbase_mem_alloc(struct MaliDevice *dev, uint64_t va_pages, uint64_t commit_pages,
                uint64_t flags, uint64_t *out_flags, uint64_t *out_va)
{
    MALI_UMD_BO bo;
    struct MaliBo *b;
    uint64_t size;
    BOOL allocated;

    (void)commit_pages;     /* our KMD backs the whole region up front */

    if (!va_pages || va_pages > UINT64_MAX / MALI_KBASE_PAGE_SIZE) {
        errno = EINVAL;
        return -1;
    }
    size = va_pages * MALI_KBASE_PAGE_SIZE;

    ZeroMemory(&bo, sizeof(bo));
    if (dev->wddm)
        allocated = MaliWddmKmtAlloc(dev->wddm, size, (flags & BASE_MEM_PROT_GPU_EX) != 0, &bo);
    else
        allocated = MaliUmdBoAlloc(dev->umd, size, MALI_BO_CPU_RD | MALI_BO_CPU_WR |
                                   MALI_BO_GPU_RD | MALI_BO_GPU_WR, &bo);
    if (!allocated) {
        mali_log("kbase: MEM_ALLOC of %llu bytes failed",
                 (unsigned long long)size);
        errno = ENOMEM;
        return -1;
    }

    b = (struct MaliBo *)calloc(1, sizeof(*b));
    if (!b) {
        mali_bo_free(dev, bo.Handle);
        errno = ENOMEM;
        return -1;
    }

    if (dev->wddm) {
        /* BOs with BASE_MEM_CACHED_CPU (WB_MMAP) receive explicit KBASE_IOCTL_MEM_SYNC
         * range flushes; executable/growable BOs are GPU-only or static. Non-WB host-
         * coherent BOs (e.g. DXVK staging/dynamic chunks) are flushed once per submit. */
        const BOOL coherent =
            (flags & (BASE_MEM_CACHED_CPU | BASE_MEM_PROT_GPU_EX | BASE_MEM_GROW_ON_GPF)) == 0;
        MaliWddmKmtSetCoherentSync(dev->wddm, bo.Handle, coherent);
    }

    b->handle   = bo.Handle;
    b->size     = bo.Size;
    b->gpu_va   = bo.GpuVa;
    b->cpu_va   = bo.CpuVa;
    b->mmap_off = 0;        /* kbase maps by GPU VA, not a synthetic offset */
    AcquireSRWLockExclusive(&dev->drm_bo_lock);
    bo_list_insert_locked(dev, b);
    ReleaseSRWLockExclusive(&dev->drm_bo_lock);

    /* Base contra SAME_VA: keep the caller's kbase flags (protection, EX, ...)
     * but drop the identity-mapping request and the "needs mmap" hint.  Never
     * mix our KMD's MALI_BO_* bits in here - this word goes straight back to
     * the stack as a BASE_MEM_* set. */
    *out_flags = flags & ~(uint64_t)(BASE_MEM_SAME_VA | BASE_MEM_NEED_MMAP);
    *out_va = b->gpu_va;
    return 0;
}

/* --- KBASE_IOCTL_JOB_SUBMIT ------------------------------------------ */

/* A successful IOCTL only means the request was handled; GPU status must
 * also indicate success before PanVK receives a completion event. */
static uint32_t
kbase_job_event(int ioctl_ok, uint32_t job_status)
{
    return ioctl_ok && job_status == 0 ? MALI_BASE_JD_EVENT_DONE
                                       : MALI_BASE_JD_EVENT_FAILED;
}

static bool
kbase_trace_async(void)
{
    static int mode = -1;
    if (mode < 0) {
        char cs[8] = {0};
        mode = (GetEnvironmentVariableA("MALI_KBASE_TRACE", cs, sizeof(cs)) == 1 && cs[0] == '1') ? 1 : 0;
    }
    return mode != 0;
}

static bool
kbase_async_submit_enabled(void)
{
    static int mode = -1;
    if (mode < 0) {
        char cs[8] = {0};
        /* Async WDDM fence retirement + 16-pair ISR batching enabled by default
         * (C11 mutex ABI fixed in libmesa_util_c11.a). Opt-out via MALI_KBASE_ASYNC=0. */
        mode = (GetEnvironmentVariableA("MALI_KBASE_ASYNC", cs, sizeof(cs)) == 1 && cs[0] == '0') ? 0 : 1;
    }
    return mode != 0;
}

static bool
kbase_render_pair_enabled(void)
{
    static int mode = -1;
    if (mode < 0) {
        char cs[8] = {0};
        mode = (GetEnvironmentVariableA("MALI_KBASE_NO_PAIR", cs, sizeof(cs)) == 1 && cs[0] == '1') ? 0 : 1;
    }
    return mode != 0;
}

static int
kbase_job_submit(struct MaliDevice *dev, const struct kbase_ioctl_job_submit *req)
{
    const uint8_t *base = (const uint8_t *)(uintptr_t)req->addr;
    uint32_t stride = req->stride ? req->stride : MALI_KBASE_ATOM_STRIDE;
    uint32_t i;
    const bool traceJobs = GetEnvironmentVariableA("PANVK_V9_TRACE", NULL, 0) != 0;
    const bool asyncMode = dev->wddm && !traceJobs && kbase_async_submit_enabled();
    const bool pairMode = dev->wddm && !traceJobs && kbase_render_pair_enabled() &&
                          MaliWddmKmtSupportsRenderPair(dev->wddm);
    bool coherentMarked = false;

    if ((!base && req->nr_atoms) || stride < 48) {
        errno = EINVAL;
        return -1;
    }

    for (i = 0; i < req->nr_atoms; i++) {
        const uint8_t *a = base + (size_t)i * stride;
        uint64_t jc = 0;
        uint32_t core_req;
        uint8_t atom_number;

        memcpy(&jc, a + MALI_KBASE_ATOM_JC, 8);
        memcpy(&core_req, a + MALI_KBASE_ATOM_CORE_REQ, 4);
        atom_number = a[MALI_KBASE_ATOM_NUMBER];

        const uint32_t base_req = core_req & ~MALI_BASE_JD_REQ_EVENT_ONLY_ON_FAILURE;
        const bool suppressDone = (core_req & MALI_BASE_JD_REQ_EVENT_ONLY_ON_FAILURE) != 0;

        if ((core_req & MALI_BASE_JD_REQ_SOFT_JOB) ||
            (base_req == MALI_BASE_JD_REQ_DEP && jc == 0)) {
            if (asyncMode && dev->wddm)
                MaliWddmKmtFlushBatchNode0(dev->wddm);
            if (base_req == MALI_BASE_JD_SOFT_FENCE_TRIGGER && jc) {
                struct KbaseBaseFence *f =
                    (struct KbaseBaseFence *)(uintptr_t)jc;
                int sfd = kbase_sync_fd_create(dev, dev->kbase_last_fence);

                if (sfd < 0) {
                    kbase_event_push(dev, MALI_BASE_JD_EVENT_FAILED,
                                     atom_number, NULL);
                    continue;
                }
                f->fd = sfd;
                f->stream_fd = -1;
            } else if (base_req == MALI_BASE_JD_SOFT_FENCE_WAIT && jc) {
                const struct KbaseBaseFence *f =
                    (const struct KbaseBaseFence *)(uintptr_t)jc;
                if (f->fd >= MALI_FD_BASE) {
                    struct MaliFd *sfe = fd_lookup(f->fd);
                    if (sfe && sfe->kind == MALI_FD_SYNCFILE && sfe->sync &&
                        dev->wddm && sfe->sync->has_fence &&
                        InterlockedCompareExchange(&sfe->sync->signaled, 0, 0) == 0) {
                        uint64_t wf[2] = { sfe->sync->wddm_fence[0], sfe->sync->wddm_fence[1] };
                        if (MaliWddmKmtWaitFences(dev->wddm, wf, 5000) == MALI_WDDM_WAIT_OK) {
                            sfe->sync->point = 1;
                            InterlockedExchange(&sfe->sync->signaled, 1);
                        }
                    }
                }
            }
            if (!suppressDone)
                kbase_event_push(dev, MALI_BASE_JD_EVENT_DONE, atom_number,
                                 dev->kbase_last_fence);
            continue;
        }

        if (dev->wddm && !coherentMarked) {
            MaliWddmKmtMarkCoherentDirty(dev->wddm);
            coherentMarked = true;
        }

        const UINT slot = (core_req & MALI_BASE_JD_REQ_FS) ? 0u : 1u;

        /* Fuse consecutive (Slot 1 Vertex/Tiler + Slot 0 Fragment) atoms into
         * a single hardware ISR-chained Atomic Render Pair. */
        if (pairMode && slot == 1u && (i + 1u) < req->nr_atoms) {
            const uint8_t *a1 = base + (size_t)(i + 1u) * stride;
            uint64_t jc1 = 0;
            uint32_t core_req1 = 0;
            uint8_t atom_number1 = a1[MALI_KBASE_ATOM_NUMBER];
            memcpy(&jc1, a1 + MALI_KBASE_ATOM_JC, 8);
            memcpy(&core_req1, a1 + MALI_KBASE_ATOM_CORE_REQ, 4);
            if (!(core_req1 & MALI_BASE_JD_REQ_SOFT_JOB) &&
                (core_req1 & MALI_BASE_JD_REQ_FS) && jc1 != 0) {
                UINT64 fence[2] = {0, 0};
                BOOL ok = asyncMode
                    ? MaliWddmKmtSubmitRenderPairEx(dev->wddm, jc, jc1, NULL, 0, fence)
                    : MaliWddmKmtSubmitRenderPair(dev->wddm, jc, jc1, NULL, 0);
                const bool suppress1 =
                    (core_req1 & MALI_BASE_JD_REQ_EVENT_ONLY_ON_FAILURE) != 0;
                if (kbase_trace_async())
                    mali_log("kbase: pair %u+%u fence=%llu,%llu sup=%d,%d",
                             atom_number, atom_number1,
                             (unsigned long long)fence[0], (unsigned long long)fence[1],
                             (int)suppressDone, (int)suppress1);
                if (!ok) {
                    mali_log("kbase: render pair atoms %u+%u (0x%llx, 0x%llx) failed",
                             atom_number, atom_number1,
                             (unsigned long long)jc, (unsigned long long)jc1);
                    kbase_event_push(dev, MALI_BASE_JD_EVENT_FAILED, atom_number, NULL);
                    kbase_event_push(dev, MALI_BASE_JD_EVENT_FAILED, atom_number1, NULL);
                } else {
                    if (fence[0] > dev->kbase_last_fence[0])
                        dev->kbase_last_fence[0] = fence[0];
                    if (fence[1] > dev->kbase_last_fence[1])
                        dev->kbase_last_fence[1] = fence[1];
                    if (!suppressDone)
                        kbase_event_push(dev, MALI_BASE_JD_EVENT_DONE, atom_number, fence);
                    if (!suppress1)
                        kbase_event_push(dev, MALI_BASE_JD_EVENT_DONE, atom_number1, fence);
                }
                i++;
                continue;
            }
        }

        {
            MALI_UMD_SUBMIT sub;
            UINT32 js_status = 0, irq_stat = 0;
            UINT64 fence[2] = {0, 0};
            BOOL ok;
            struct MaliBo *jcbo = traceJobs ? kbase_bo_by_va(dev, jc, NULL) : NULL;

            if (jcbo && jc - jcbo->gpu_va <= jcbo->size &&
                32u * sizeof(uint32_t) <= jcbo->size - (jc - jcbo->gpu_va)) {
                const uint32_t *w = (const uint32_t *)(uintptr_t)
                    ((uint8_t *)(uintptr_t)jcbo->cpu_va + (jc - jcbo->gpu_va));
                for (unsigned wi = 0; wi < 32; wi += 8) {
                    mali_log("kbase: atom %u jc 0x%llx +%03x words %08x %08x %08x %08x "
                             "%08x %08x %08x %08x", atom_number,
                             (unsigned long long)jc, wi, w[wi], w[wi + 1], w[wi + 2], w[wi + 3],
                             w[wi + 4], w[wi + 5], w[wi + 6], w[wi + 7]);
                }

                uint64_t shader = (uint64_t)w[26] | ((uint64_t)w[27] << 32);
                uint64_t tsd    = (uint64_t)w[28] | ((uint64_t)w[29] << 32);
                uint64_t fau    = (uint64_t)w[30] | ((uint64_t)w[31] << 32);
                mali_dump_va(dev, "shader", shader, 32);
                mali_dump_va(dev, "tsd", tsd, 16);
                mali_dump_va(dev, "fau", fau, 16);
            }

            ZeroMemory(&sub, sizeof(sub));
            sub.Slot      = slot;
            sub.Jc        = jc;
            sub.AsNumber  = 0;
            sub.TimeoutMs = 5000;

            if (dev->wddm) {
                ok = asyncMode
                    ? MaliWddmKmtSubmitForAllocationsEx(dev->wddm, sub.Slot, sub.Jc, NULL, 0, fence)
                    : MaliWddmKmtSubmit(dev->wddm, sub.Slot, sub.Jc);
            } else {
                ok = MaliUmdJobSubmit(dev->umd, &sub, &js_status, &irq_stat);
            }
            if (kbase_trace_async())
                mali_log("kbase: single %u slot=%u fence=%llu,%llu sup=%d",
                         atom_number, sub.Slot,
                         (unsigned long long)fence[0], (unsigned long long)fence[1],
                         (int)suppressDone);
            if (!ok || js_status != 0) {
                mali_log("kbase: atom %u (slot %u, core_req 0x%x) failed "
                         "(ioctl=%d, js=0x%x, irq=0x%x)",
                         atom_number, sub.Slot, core_req, ok, js_status, irq_stat);
                kbase_event_push(dev, MALI_BASE_JD_EVENT_FAILED, atom_number, NULL);
            } else {
                if (fence[0] > dev->kbase_last_fence[0])
                    dev->kbase_last_fence[0] = fence[0];
                if (fence[1] > dev->kbase_last_fence[1])
                    dev->kbase_last_fence[1] = fence[1];
                if (!suppressDone)
                    kbase_event_push(dev, MALI_BASE_JD_EVENT_DONE, atom_number, fence);
            }
        }
    }

    if (asyncMode && dev->wddm)
        MaliWddmKmtFlushBatchNode0(dev->wddm);

    return 0;
}

/* --- ioctl router ----------------------------------------------------- */

static int
kbase_ioctl(struct MaliDevice *dev, unsigned long request, void *arg)
{
    switch (request) {
    case KBASE_IOCTL_VERSION_CHECK_JM: {
        struct kbase_ioctl_version_check *v =
            (struct kbase_ioctl_version_check *)arg;
        if (v) {
            /* kbase_kmod.c only requires major >= 11 (JM flavour). */
            v->major = 11;
            v->minor = 25;
        }
        dev->kbase_handshake = true;
        return 0;
    }

    case KBASE_IOCTL_VERSION_CHECK_CSF:
        /* Must fail: this probe is how the stack decides JM vs CSF, and this
         * SoC (Valhall v9) has no CSF/Command Stream Frontend at all. */
        errno = EPERM;
        return -1;

    case KBASE_IOCTL_SET_FLAGS:
        return 0;

    case KBASE_IOCTL_GET_GPUPROPS: {
        struct kbase_ioctl_get_gpuprops *p =
            (struct kbase_ioctl_get_gpuprops *)arg;
        struct KbasePropOut w;

        w.p = NULL;
        w.n = 0;
        kbase_gpuprops_fill(dev, &w);

        if (p->size == 0)
            return (int)w.n;        /* probe: length is the return value */

        if (p->size < w.n) {
            errno = EINVAL;
            return -1;
        }

        w.p = (uint8_t *)(uintptr_t)p->buffer;
        w.n = 0;
        kbase_gpuprops_fill(dev, &w);
        return 0;
    }

    case KBASE_IOCTL_MEM_ALLOC: {
        union kbase_ioctl_mem_alloc *r =
            (union kbase_ioctl_mem_alloc *)arg;
        uint64_t flags, va;
        int ret = kbase_mem_alloc(dev, r->in.va_pages, r->in.commit_pages,
                                  r->in.flags, &flags, &va);
        if (ret)
            return ret;
        r->out.flags  = flags;
        r->out.gpu_va = va;
        return 0;
    }

    case KBASE_IOCTL_MEM_QUERY: {
        union kbase_ioctl_mem_query *q =
            (union kbase_ioctl_mem_query *)arg;
        struct MaliBo *bo = kbase_bo_by_va(dev, q->in.gpu_addr, NULL);

        if (!bo) {
            errno = EINVAL;
            return -1;
        }

        switch (q->in.query) {
        case KBASE_MEM_QUERY_COMMIT_SIZE:
        case KBASE_MEM_QUERY_VA_SIZE:
            q->out.value = bo->size;
            return 0;
        case KBASE_MEM_QUERY_FLAGS:
            q->out.value = 0;
            return 0;
        default:
            errno = EINVAL;
            return -1;
        }
    }

    case KBASE_IOCTL_MEM_FREE: {
        struct kbase_ioctl_mem_free *f = (struct kbase_ioctl_mem_free *)arg;
        AcquireSRWLockExclusive(&dev->drm_bo_lock);
        struct MaliBo *bo = kbase_bo_by_va(dev, f->gpu_addr, NULL);

        if (!bo) {
            ReleaseSRWLockExclusive(&dev->drm_bo_lock);
            errno = EINVAL;
            return -1;
        }
        kbase_bo_unlink(dev, bo);
        ReleaseSRWLockExclusive(&dev->drm_bo_lock);
        BOOL clean = mali_bo_free(dev, bo->handle);
        free(bo);
        if (!clean && dev->wddm) {
            errno = EIO;
            return -1;
        }
        return 0;
    }

    case KBASE_IOCTL_MEM_SYNC: {
        const struct kbase_ioctl_mem_sync *s =
            (const struct kbase_ioctl_mem_sync *)arg;
        if (!dev->wddm || !s || !s->size)
            return 0;
        AcquireSRWLockShared(&dev->drm_bo_lock);
        uint64_t delta = 0;
        const struct MaliBo *bo = kbase_bo_by_va(dev, s->handle, &delta);
        const UINT32 handle = bo ? bo->handle : 0;
        uint64_t off = delta;
        if (bo && bo->cpu_va && s->user_addr >= (uintptr_t)bo->cpu_va &&
            s->user_addr - (uintptr_t)bo->cpu_va < bo->size)
            off = s->user_addr - (uintptr_t)bo->cpu_va;
        uint64_t size = s->size;
        if (bo && off < bo->size && size > bo->size - off)
            size = bo->size - off;
        ReleaseSRWLockShared(&dev->drm_bo_lock);
        if (!handle)
            return 0;
        if (s->type == BASE_SYNCSET_OP_CSYNC)
            MaliWddmKmtSyncCpuReadRange(dev->wddm, handle, off, size);
        else
            MaliWddmKmtMarkCpuDirty(dev->wddm, handle, off, size);
        return 0;
    }

    case KBASE_IOCTL_MEM_COMMIT:
        /* Growable regions are backed in full by MEM_ALLOC here. */
        return 0;

    case KBASE_IOCTL_MEM_JIT_INIT:
    case KBASE_IOCTL_MEM_EXEC_INIT:
        /* Executable/JIT address ranges are ordinary memory on this KMD (the
         * Mali MMU has no XN bit), so the reservations are no-ops. */
        return 0;

    case KBASE_IOCTL_GET_CPU_GPU_TIMEINFO: {
        union kbase_ioctl_get_cpu_gpu_timeinfo *t =
            (union kbase_ioctl_get_cpu_gpu_timeinfo *)arg;
        uint64_t ns = now_ns();

        if (t->in.request_flags & BASE_TIMEINFO_MONOTONIC_FLAG)
            t->out.sec = ns / 1000000000ull;
        if (t->in.request_flags & BASE_TIMEINFO_CYCLE_COUNTER_FLAG)
            t->out.cycle_counter = ns;
        return 0;
    }

    case KBASE_IOCTL_JOB_SUBMIT:
        return kbase_job_submit(dev, (const struct kbase_ioctl_job_submit *)arg);

    case KBASE_IOCTL_KCPU_QUEUE_CREATE: {
        struct kbase_ioctl_kcpu_queue_new *k =
            (struct kbase_ioctl_kcpu_queue_new *)arg;
        if (k)
            k->id = 0;
        return 0;
    }

    case KBASE_IOCTL_KCPU_QUEUE_DELETE:
    case KBASE_IOCTL_KCPU_QUEUE_ENQUEUE:
        /* Only used behind PANVK_KBASE_KCPU_SYNC, which selects the kbase CPU
         * fence model; the default syncobj/sync-file path does not need it. */
        return 0;

    case KBASE_IOCTL_MEM_ALIAS:
    case KBASE_IOCTL_MEM_IMPORT:
        /* Aliasing is a CSF ring-buffer trick; dma-buf import needs a Linux
         * exporter.  Neither is reachable on the JM path we implement. */
        errno = ENOSYS;
        return -1;

    default:
        mali_log("kbase: unhandled ioctl nr %lu",
                 (unsigned long)((request >> 8) & 0xff));
        errno = ENOTTY;
        return -1;
    }
}

extern "C" int __cdecl
poll(struct pollfd *fds, unsigned long nfds, int timeout)
{
    uint64_t deadline = now_ns();
    unsigned long i;

    if (timeout > 0)
        deadline += (uint64_t)timeout * 1000000ull;

    for (;;) {
        int ready = 0;
        HANDLE wait_on = NULL;

        for (i = 0; i < nfds; i++) {
            struct MaliFd *fe;

            fds[i].revents = 0;
            fe = fd_lookup(fds[i].fd);
            if (!fe)
                continue;       /* foreign fd: never ready */

            if (fe->kind == MALI_FD_SYNCFILE) {
                bool done = true;
                if (fe->sync && fe->sync->has_fence &&
                    InterlockedCompareExchange(&fe->sync->signaled, 0, 0) == 0) {
                    AcquireSRWLockShared(&g_dev_lock);
                    MALI_WDDM_KMT_DEVICE *wddm = g_shared_dev ? g_shared_dev->wddm : NULL;
                    if (wddm) {
                        if (MaliWddmKmtIsFenceSignaled(wddm, fe->sync->wddm_fence)) {
                            fe->sync->point = 1;
                            InterlockedExchange(&fe->sync->signaled, 1);
                        } else if (timeout != 0 && nfds == 1) {
                            DWORD ms = 5000u;
                            if (timeout > 0) {
                                uint64_t now = now_ns();
                                ms = (now >= deadline) ? 0u :
                                     (DWORD)((deadline - now + 999999ull) / 1000000ull);
                            }
                            UINT64 f[2] = { fe->sync->wddm_fence[0], fe->sync->wddm_fence[1] };
                            ReleaseSRWLockShared(&g_dev_lock);
                            if (MaliWddmKmtWaitFences(wddm, f, ms) == MALI_WDDM_WAIT_OK) {
                                fe->sync->point = 1;
                                InterlockedExchange(&fe->sync->signaled, 1);
                            } else {
                                done = false;
                            }
                            AcquireSRWLockShared(&g_dev_lock);
                        } else {
                            done = false;
                        }
                    }
                    ReleaseSRWLockShared(&g_dev_lock);
                }
                if (done) {
                    fds[i].revents = POLLIN;
                    ready++;
                }
            } else if (fe->kind == MALI_FD_DEVICE && fe->dev) {
                bool pending;
                uint64_t hf[2] = {0, 0};

                AcquireSRWLockExclusive(&fe->dev->kbase_lock);
                pending = fe->dev->kbase_ev_count > 0;
                if (pending) {
                    hf[0] = fe->dev->kbase_ev_fence[fe->dev->kbase_ev_head][0];
                    hf[1] = fe->dev->kbase_ev_fence[fe->dev->kbase_ev_head][1];
                }
                ReleaseSRWLockExclusive(&fe->dev->kbase_lock);

                if (pending) {
                    bool signaled = !fe->dev->wddm || (!hf[0] && !hf[1]) ||
                                    MaliWddmKmtIsFenceSignaled(fe->dev->wddm, hf);
                    if (!signaled && timeout != 0 && nfds == 1) {
                        DWORD ms = 5000u;
                        if (timeout > 0) {
                            uint64_t now = now_ns();
                            ms = (now >= deadline) ? 0u :
                                 (DWORD)((deadline - now + 999999ull) / 1000000ull);
                        }
                        const MALI_WDDM_WAIT_RESULT wr =
                            MaliWddmKmtWaitFences(fe->dev->wddm, hf, ms);
                        if (wr == MALI_WDDM_WAIT_OK)
                            signaled = true;
                        else if (wr == MALI_WDDM_WAIT_ERROR) {
                            fds[i].revents = POLLERR;
                            ready++;
                            continue;
                        }
                    }
                    if (signaled) {
                        fds[i].revents = POLLIN;
                        ready++;
                    }
                } else if (!wait_on) {
                    wait_on = fe->dev->kbase_evt;
                }
            }
        }

        if (ready || timeout == 0)
            return ready;

        if (wait_on) {
            DWORD ms = INFINITE;
            if (timeout > 0) {
                uint64_t now = now_ns();
                if (now >= deadline)
                    return 0;
                ms = (DWORD)((deadline - now + 999999ull) / 1000000ull);
            }
            WaitForSingleObject(wait_on, ms);
        } else {
            if (timeout > 0) {
                uint64_t now = now_ns();
                if (now >= deadline)
                    return 0;
                Sleep(1);
                continue;
            }
            if (timeout < 0) {
                Sleep(1);
                continue;
            }
            return 0;
        }
    }
}

/* kbase_kmod.c's CSF/KCPU polls pass a timespec instead of milliseconds.  The
 * signal mask is always NULL at every call site and POSIX signals do not exist
 * here, so it is dropped. */
extern "C" int __cdecl
ppoll(struct pollfd *fds, unsigned long nfds, const struct timespec *timeout,
      const void *sigmask)
{
    int ms = -1;

    (void)sigmask;

    if (timeout) {
        int64_t t = (int64_t)timeout->tv_sec * 1000;
        t += (timeout->tv_nsec + 999999) / 1000000;
        if (t > 2147483647)
            t = 2147483647;
        ms = (int)t;
    }

    return poll(fds, nfds, ms);
}

/* The v9 stack reads base_jd_event_v2 completion records straight off the
 * device fd (panvk_kbase_progress_locked).  Non-synthetic fds keep the CRT
 * behaviour. */
extern "C" int __cdecl
read(int fd, void *buf, unsigned int count)
{
    if (fd >= MALI_FD_BASE) {
        struct MaliFd *fe = fd_lookup(fd);

        if (fe && fe->kind == MALI_FD_DEVICE && fe->dev)
            return kbase_event_drain(fe->dev, buf, count);

        errno = EBADF;
        return -1;
    }
    return _read(fd, buf, count);
}

extern "C" int (__cdecl *__imp_read)(int, void *, unsigned int) = read;

extern "C" int __cdecl
ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    void *arg;

    va_start(ap, request);
    arg = va_arg(ap, void *);
    va_end(ap);

    if (fd >= MALI_FD_BASE) {
        struct MaliFd *fe = fd_lookup(fd);

        if (!fe) {
            errno = EBADF;
            return -1;
        }
        if (fe->kind == MALI_FD_DEVICE && fe->dev) {
            if (((request >> 8) & 0xffu) == KBASE_IOCTL_TYPE)
                return kbase_ioctl(fe->dev, request, arg);
            errno = ENOTTY;
            return -1;
        }
        errno = ENOTTY;
        return -1;
    }

    errno = ENOTTY;
    return -1;
}

/* The UCRT has no fcntl(); the only caller is kbase_kmod.c duplicating a
 * dma-buf descriptor, a path that stays disabled here because there is no
 * dma-heap.  Real CRT descriptors go through _dup().  The minimum-descriptor
 * hint and F_DUPFD_CLOEXEC have no meaning on Windows, so they fold away.
 *
 * The runtime build does not force-include cross/msvc-compat.h, so repeat the
 * two constants here; they must stay identical to that header's. */
#ifndef F_DUPFD
#define F_DUPFD          0
#endif
#ifndef F_DUPFD_CLOEXEC
#define F_DUPFD_CLOEXEC  1030
#endif

extern "C" void __cdecl
mali_drm_drain_wddm(void)
{
    AcquireSRWLockShared(&g_dev_lock);
    MALI_WDDM_KMT_DEVICE *wddm = g_shared_dev ? g_shared_dev->wddm : NULL;
    ReleaseSRWLockShared(&g_dev_lock);
    if (wddm)
        MaliWddmKmtDrain(wddm, 5000);
}

extern "C" uint32_t __cdecl
mali_drm_bridge_wddm_sync(uint32_t external_sync_handle)
{
    AcquireSRWLockShared(&g_dev_lock);
    MALI_WDDM_KMT_DEVICE *wddm = g_shared_dev ? g_shared_dev->wddm : NULL;
    ReleaseSRWLockShared(&g_dev_lock);
    return (wddm && external_sync_handle) ? MaliWddmKmtBridgeExternalSync(wddm, external_sync_handle) : 0u;
}

extern "C" uint32_t __cdecl
mali_drm_open_wddm_sync_nt(HANDLE nt_handle)
{
    AcquireSRWLockShared(&g_dev_lock);
    MALI_WDDM_KMT_DEVICE *wddm = g_shared_dev ? g_shared_dev->wddm : NULL;
    ReleaseSRWLockShared(&g_dev_lock);
    return (wddm && nt_handle) ? MaliWddmKmtOpenSyncFromNtHandle(wddm, nt_handle) : 0u;
}

extern "C" void __cdecl
mali_drm_close_wddm_sync(uint32_t sync_handle)
{
    AcquireSRWLockShared(&g_dev_lock);
    MALI_WDDM_KMT_DEVICE *wddm = g_shared_dev ? g_shared_dev->wddm : NULL;
    ReleaseSRWLockShared(&g_dev_lock);
    if (wddm && sync_handle)
        MaliWddmKmtDestroySync(wddm, sync_handle);
}

extern "C" int __cdecl
mali_drm_signal_wddm_sync_node0(uint32_t sync_handle, uint64_t value)
{
    AcquireSRWLockShared(&g_dev_lock);
    MALI_WDDM_KMT_DEVICE *wddm = g_shared_dev ? g_shared_dev->wddm : NULL;
    ReleaseSRWLockShared(&g_dev_lock);
    return (wddm && sync_handle && MaliWddmKmtSignalExternalSyncNode0(wddm, sync_handle, value)) ? 1 : 0;
}

extern "C" void __cdecl
mali_drm_flush_wddm_batch(void)
{
    AcquireSRWLockShared(&g_dev_lock);
    MALI_WDDM_KMT_DEVICE *wddm = g_shared_dev ? g_shared_dev->wddm : NULL;
    ReleaseSRWLockShared(&g_dev_lock);
    if (wddm)
        MaliWddmKmtFlushBatchNode0(wddm);
}

extern "C" int __cdecl
mali_drm_needs_cpu_dirty(void)
{
    return g_need_cpu_dirty != 0;
}

extern "C" void __cdecl
mali_drm_mark_bo_cpu_dirty(int fd, uint32_t drm_handle, uint64_t offset, uint64_t bytes)
{
    if (!g_need_cpu_dirty)
        return;
    struct MaliFd *fe = fd_lookup(fd);
    if (!fe || fe->kind != MALI_FD_DEVICE || !fe->dev || !fe->dev->wddm || !drm_handle)
        return;
    MaliDevice *dev = fe->dev;
    AcquireSRWLockShared(&dev->drm_bo_lock);
    const MaliBo *bo = bo_find(dev, drm_handle);
    const UINT32 h = bo ? bo->handle : 0;
    ReleaseSRWLockShared(&dev->drm_bo_lock);
    if (h)
        MaliWddmKmtMarkCpuDirty(dev->wddm, h, offset, bytes);
}

extern "C" int __cdecl
fcntl(int fd, int cmd, ...)
{
    va_list ap;
    int arg;

    va_start(ap, cmd);
    arg = va_arg(ap, int);
    va_end(ap);
    (void)arg;

    if (cmd != F_DUPFD && cmd != F_DUPFD_CLOEXEC) {
        errno = EINVAL;
        return -1;
    }

    if (fd >= MALI_FD_BASE)
        return fd_dup_mali(fd);

    return _dup(fd);
}
