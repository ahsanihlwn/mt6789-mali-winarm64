/*
 * mali_win32os.cpp  -  Win32-backed implementations of Linux-only OS helpers
 *                      that Mesa's Panfrost/PanVK sources call directly.
 *
 * Part of the Jalur B shim (see windrv\PANVK-SHIM.md): Mesa is written for
 * Linux and includes a handful of headers with no Windows equivalent. The
 * project-local compat include dir supplies the *declarations*
 * (cross\compat\sys\*), and this member supplies the *definitions* so the
 * declarations stay out of Mesa itself.
 *
 * Members:
 *   sysinfo()    <- <sys/sysinfo.h>; RAM sizing for PanVK's memory heap.
 *   sched_yield()<- <sched.h>; yield inside vk_drm_syncobj's wait retry loop.
 *   _tls_index   <- vcruntime.lib's TLS slot index for __declspec(thread).
 *
 * Linked into mali_cxxrt.lib, which every Mesa target already links (it is the
 * CRT-free link recipe in tools\setup.ps1), so a translation unit that calls
 * one of these drags in only this member.
 *
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>

#include <string.h>

#include "sched.h"
#include "sys/sysinfo.h"

extern "C" int sysinfo(struct sysinfo *info)
{
    if (info == nullptr)
        return -1;

    memset(info, 0, sizeof(*info));

    MEMORYSTATUSEX ms = {};
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms))
        return -1;

    info->totalram = ms.ullTotalPhys;
    info->freeram  = ms.ullAvailPhys;
    info->mem_unit = 1;
    info->procs    = 1;
    return 0;
}

/*
 * sched_yield()  -  <sched.h>, absent from MSVC.
 *
 * Windows' SwitchToThread() yields to another ready thread on the current
 * processor, which is what sched_yield() means for Mesa's vk_drm_syncobj wait
 * retry loops. Sleep(0) is the coarse fallback when no other thread is ready.
 */
extern "C" int sched_yield(void)
{
    if (!SwitchToThread())
        Sleep(0);
    return 0;
}

/*
 * _tls_index & _tls_used  -  MSVC per-module PE TLS directory for __declspec(thread).
 *
 * lld-link populates PE OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS]
 * ONLY when the symbol `_tls_used` is present (matching MSVC crt/src/vcruntime/tlssup.cpp).
 * Without `_tls_used`, Thread Storage Directory stays 0[0], Windows LdrLoadDll never
 * allocates a TLS slot/block for the DLL, `_tls_index` stays 0 forever, and every
 * thread_local variable (threads_win32.c, os_misc.c 32 KiB buffer, u_qsort.cpp)
 * either faults with 0xC0000005 or overwrites the host process's TLS slot 0!
 */
#pragma section(".tls", long, read, write)
#pragma section(".tls$ZZZ", long, read, write)
#pragma section(".CRT$XLA", long, read)
#pragma section(".CRT$XLZ", long, read)
#pragma section(".rdata$T", long, read)

extern "C" {
unsigned long _tls_index = 0;

__declspec(allocate(".tls")) char _tls_start = 0;
__declspec(allocate(".tls$ZZZ")) char _tls_end = 0;

__declspec(allocate(".CRT$XLA")) PIMAGE_TLS_CALLBACK __xl_a = nullptr;
__declspec(allocate(".CRT$XLZ")) PIMAGE_TLS_CALLBACK __xl_z = nullptr;

__declspec(allocate(".rdata$T"))
extern const IMAGE_TLS_DIRECTORY64 _tls_used = {
    (ULONGLONG)&_tls_start,
    (ULONGLONG)&_tls_end,
    (ULONGLONG)&_tls_index,
    (ULONGLONG)(&__xl_a + 1),
    (ULONG)0,
    (ULONG)0
};
}

#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:__xl_z")
