/* Minimal x86 Win32 OS helpers for static /MT WoW64 UMD build (no duplicate _tls_used). */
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
    info->totalram = (unsigned long)(ms.ullTotalPhys > 0xFFFFFFFFULL ? 0xFFFFFFFFUL : ms.ullTotalPhys);
    info->freeram  = (unsigned long)(ms.ullAvailPhys > 0xFFFFFFFFULL ? 0xFFFFFFFFUL : ms.ullAvailPhys);
    info->mem_unit = 1;
    info->procs    = 1;
    return 0;
}

extern "C" int sched_yield(void)
{
    if (!SwitchToThread())
        Sleep(0);
    return 0;
}
