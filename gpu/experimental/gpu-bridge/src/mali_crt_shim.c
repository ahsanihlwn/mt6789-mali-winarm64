/* SPDX-License-Identifier: MIT */
/*
 * mali_crt_shim.c - Minimal freestanding memory/string helpers for OS-inbox
 * ARM64 /NODEFAULTLIB UMD DLL builds (zero VCRUNTIME140 dependency; heap
 * allocation comes directly from Windows inbox ucrtbase.dll via ucrt.lib).
 */
#include <stddef.h>
#include <stdint.h>

#ifdef MALI_EXP_FREESTANDING_CRT

int _fltused = 0;

void *memset(void *dst, int val, size_t n)
{
    volatile unsigned char *p = (volatile unsigned char *)dst;
    unsigned char v = (unsigned char)val;
    for (size_t i = 0; i < n; ++i)
        p[i] = v;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    volatile unsigned char *d = (volatile unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0; i < n; ++i)
        d[i] = s[i];
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    volatile unsigned char *d = (volatile unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d == s || n == 0u)
        return dst;
    if (d < s) {
        for (size_t i = 0; i < n; ++i)
            d[i] = s[i];
    } else {
        for (size_t i = n; i > 0u; --i)
            d[i - 1u] = s[i - 1u];
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    for (size_t i = 0; i < n; ++i) {
        if (pa[i] != pb[i])
            return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

char *strstr(const char *haystack, const char *needle)
{
    if (!haystack || !needle)
        return NULL;
    if (*needle == '\0')
        return (char *)haystack;
    for (const char *h = haystack; *h != '\0'; ++h) {
        const char *a = h;
        const char *b = needle;
        while (*a != '\0' && *b != '\0' && *a == *b) {
            ++a;
            ++b;
        }
        if (*b == '\0')
            return (char *)h;
    }
    return NULL;
}

wchar_t *wcsstr(const wchar_t *haystack, const wchar_t *needle)
{
    if (!haystack || !needle)
        return NULL;
    if (*needle == L'\0')
        return (wchar_t *)haystack;
    for (const wchar_t *h = haystack; *h != L'\0'; ++h) {
        const wchar_t *a = h;
        const wchar_t *b = needle;
        while (*a != L'\0' && *b != L'\0' && *a == *b) {
            ++a;
            ++b;
        }
        if (*b == L'\0')
            return (wchar_t *)h;
    }
    return NULL;
}

#else

/* Keep translation unit non-empty on hosted CRT builds (C99 compliance). */
typedef int mali_crt_shim_unused_t;

#endif /* MALI_EXP_FREESTANDING_CRT */
