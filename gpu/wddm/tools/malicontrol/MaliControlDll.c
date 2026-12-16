/*
 * MaliControlDll.c - Exported User-Mode SDK DLL for Adrenalin-style GPU Control
 *                    & Native GPU Framebuffer Capture (C / C++ / C# P/Invoke).
 * SPDX-License-Identifier: MIT
 */
#define MALI_CTRL_API __declspec(dllexport)
#define MALI_CONTROL_CLIENT_IMPLEMENTATION
#include "MaliCapture.h"
#include "MaliControl.h"

#ifdef MALI_MINIMAL_CRT
#pragma function(memset, memcpy)
void *memset(void *dst, int val, size_t n) {
    volatile unsigned char *p = (volatile unsigned char *)dst;
    while (n--) *p++ = (unsigned char)val;
    return dst;
}
void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}
BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved)
{
    (void)hInst; (void)reason; (void)reserved;
    return TRUE;
}
#endif
