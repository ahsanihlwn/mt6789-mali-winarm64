/* SPDX-License-Identifier: MIT */
/*
 * clvk_arm64_cxxrt.cpp - Minimal native ARM64 C++17 runtime supplement for clvk
 * (OpenCL 3.0 ICD) linking against UCRT + mali_cxxrt.lib + Win32 KERNEL32.dll
 * with ZERO VCRUNTIME140.dll and ZERO MSVCP140.dll dependencies.
 *
 * Implements the 22 Win32-backed MSVC 14.50 STL ABI functions (filesystem,
 * system_error, call_once, thread sleep, locale facet registration, nothrow,
 * native type_info destructor vftable, and POSIX fileno import thunk).
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <typeinfo>
#include <xfilesystem_abi.h>
#include <__msvc_system_error_abi.hpp>
#include <xthreads.h>
#include <xcall_once.h>
#include <xlocale>

static_assert(sizeof(__std_fs_find_data) == sizeof(WIN32_FIND_DATAW),
              "__std_fs_find_data must match WIN32_FIND_DATAW layout");

extern "C" {

__std_code_page __stdcall __std_fs_code_page() noexcept
{
    return AreFileApisANSI() ? __std_code_page::_Acp
                             : static_cast<__std_code_page>(CP_OEMCP);
}

__std_fs_convert_result __stdcall __std_fs_convert_narrow_to_wide(
    __std_code_page cp, const char *in_str, int in_len,
    wchar_t *out_str, int out_len) noexcept
{
    if (in_len == 0) {
        return { 0, __std_win_error::_Success };
    }
    const DWORD flags = (cp == __std_code_page::_Utf8) ? MB_ERR_INVALID_CHARS : 0u;
    const int n = MultiByteToWideChar(static_cast<UINT>(cp), flags,
                                      in_str, in_len, out_str, out_len);
    if (n == 0) {
        return { 0, static_cast<__std_win_error>(GetLastError()) };
    }
    return { n, __std_win_error::_Success };
}

__std_fs_convert_result __stdcall __std_fs_convert_wide_to_narrow(
    __std_code_page cp, const wchar_t *in_str, int in_len,
    char *out_str, int out_len) noexcept
{
    if (in_len == 0) {
        return { 0, __std_win_error::_Success };
    }
    const DWORD flags = (cp == __std_code_page::_Utf8) ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS;
    BOOL used_default = FALSE;
    const int n = WideCharToMultiByte(static_cast<UINT>(cp), flags,
                                      in_str, in_len, out_str, out_len,
                                      nullptr,
                                      (cp == __std_code_page::_Utf8) ? nullptr : &used_default);
    if (n == 0) {
        return { 0, static_cast<__std_win_error>(GetLastError()) };
    }
    if (used_default) {
        return { 0, static_cast<__std_win_error>(ERROR_NO_UNICODE_TRANSLATION) };
    }
    return { n, __std_win_error::_Success };
}

__std_fs_convert_result __stdcall __std_fs_convert_wide_to_narrow_replace_chars(
    __std_code_page cp, const wchar_t *in_str, int in_len,
    char *out_str, int out_len) noexcept
{
    if (in_len == 0) {
        return { 0, __std_win_error::_Success };
    }
    const int n = WideCharToMultiByte(static_cast<UINT>(cp), 0u,
                                      in_str, in_len, out_str, out_len,
                                      nullptr, nullptr);
    if (n == 0) {
        return { 0, static_cast<__std_win_error>(GetLastError()) };
    }
    return { n, __std_win_error::_Success };
}

__std_ulong_and_error __stdcall __std_fs_get_temp_path(wchar_t *target) noexcept
{
    const DWORD n = GetTempPathW(static_cast<DWORD>(__std_fs_temp_path_max), target);
    if (n == 0u) {
        return { 0ul, static_cast<__std_win_error>(GetLastError()) };
    }
    return { n, __std_win_error::_Success };
}

__std_ulong_and_error __stdcall __std_fs_get_current_path(
    unsigned long target_size, wchar_t *target) noexcept
{
    const DWORD n = GetCurrentDirectoryW(target_size, target);
    if (n == 0u) {
        return { 0ul, static_cast<__std_win_error>(GetLastError()) };
    }
    return { n, __std_win_error::_Success };
}

__std_win_error __stdcall __std_fs_get_stats(
    const wchar_t *path, __std_fs_stats *stats,
    __std_fs_stats_flags flags, __std_fs_file_attr) noexcept
{
    (void)flags;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) {
        return static_cast<__std_win_error>(GetLastError());
    }
    stats->_Attributes = static_cast<__std_fs_file_attr>(fad.dwFileAttributes);
    stats->_File_size = (static_cast<unsigned long long>(fad.nFileSizeHigh) << 32) |
                        static_cast<unsigned long long>(fad.nFileSizeLow);
    stats->_Last_write_time =
        static_cast<long long>((static_cast<unsigned long long>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                               static_cast<unsigned long long>(fad.ftLastWriteTime.dwLowDateTime));
    stats->_Reparse_point_tag = __std_fs_reparse_tag::_None;
    stats->_Link_count = 1ul;
    stats->_Available = __std_fs_stats_flags::_Attributes |
                        __std_fs_stats_flags::_File_size |
                        __std_fs_stats_flags::_Last_write_time |
                        __std_fs_stats_flags::_Link_count |
                        __std_fs_stats_flags::_Reparse_tag;
    return __std_win_error::_Success;
}

__std_fs_create_directory_result __stdcall __std_fs_create_directory(
    const wchar_t *new_directory) noexcept
{
    if (CreateDirectoryW(new_directory, nullptr)) {
        return { true, __std_win_error::_Success };
    }
    const DWORD err = GetLastError();
    if (err == ERROR_ALREADY_EXISTS) {
        const DWORD attr = GetFileAttributesW(new_directory);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
            return { false, __std_win_error::_Success };
        }
    }
    return { false, static_cast<__std_win_error>(err) };
}

__std_fs_remove_result __stdcall __std_fs_remove(const wchar_t *target) noexcept
{
    const DWORD attr = GetFileAttributesW(target);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return { false, __std_win_error::_Success };
        }
        return { false, static_cast<__std_win_error>(err) };
    }
    BOOL ok = ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0u)
                  ? RemoveDirectoryW(target)
                  : DeleteFileW(target);
    if (ok) {
        return { true, __std_win_error::_Success };
    }
    return { false, static_cast<__std_win_error>(GetLastError()) };
}

__std_win_error __stdcall __std_fs_directory_iterator_open(
    const wchar_t *path_spec, __std_fs_dir_handle *handle,
    __std_fs_find_data *results) noexcept
{
    HANDLE h = FindFirstFileExW(path_spec, FindExInfoBasic,
                                reinterpret_cast<WIN32_FIND_DATAW *>(results),
                                FindExSearchNameMatch, nullptr, 0u);
    if (h == INVALID_HANDLE_VALUE) {
        *handle = __std_fs_dir_handle::_Invalid;
        return static_cast<__std_win_error>(GetLastError());
    }
    *handle = static_cast<__std_fs_dir_handle>(reinterpret_cast<intptr_t>(h));
    return __std_win_error::_Success;
}

__std_win_error __stdcall __std_fs_directory_iterator_advance(
    __std_fs_dir_handle handle, __std_fs_find_data *results) noexcept
{
    if (FindNextFileW(reinterpret_cast<HANDLE>(static_cast<intptr_t>(handle)),
                      reinterpret_cast<WIN32_FIND_DATAW *>(results))) {
        return __std_win_error::_Success;
    }
    return static_cast<__std_win_error>(GetLastError());
}

void __stdcall __std_fs_directory_iterator_close(__std_fs_dir_handle handle) noexcept
{
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<intptr_t>(handle));
    if (h != INVALID_HANDLE_VALUE && h != nullptr) {
        FindClose(h);
    }
}

size_t __stdcall __std_system_error_allocate_message(
    unsigned long message_id, char **ptr_str) noexcept
{
    LPSTR msg = nullptr;
    const DWORD n = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, message_id, 0u, reinterpret_cast<LPSTR>(&msg), 0u, nullptr);
    *ptr_str = msg;
    return static_cast<size_t>(n);
}

void __stdcall __std_system_error_deallocate_message(char *str) noexcept
{
    if (str) {
        LocalFree(str);
    }
}

void __stdcall _Thrd_sleep_for(unsigned long ms) noexcept
{
    Sleep(ms);
}

int __stdcall __std_init_once_begin_initialize_clr(
    void **lpInitOnce, unsigned long dwFlags, int *fPending, void **lpContext) noexcept
{
    return InitOnceBeginInitialize(reinterpret_cast<PINIT_ONCE>(lpInitOnce),
                                   dwFlags, fPending, lpContext) ? 1 : 0;
}

int __stdcall __std_init_once_complete_clr(
    void **lpInitOnce, unsigned long dwFlags, void *lpContext) noexcept
{
    return InitOnceComplete(reinterpret_cast<PINIT_ONCE>(lpInitOnce),
                            dwFlags, lpContext) ? 1 : 0;
}

[[noreturn]] void __stdcall __std_init_once_link_alternate_names_and_abort() noexcept
{
    std::abort();
}

/* Forward POSIX fileno dllimport thunk to UCRT _fileno (extern linkage!) */
extern int (__cdecl * const __imp_fileno)(FILE *);
int (__cdecl * const __imp_fileno)(FILE *) = &_fileno;

/* Native ARM64 vftable for type_info (slot 0 = scalar deleting destructor)
 * to avoid linking the managed MSIL msvcurt.lib(ti_inst.obj). */
static void *__cdecl mali_type_info_scalar_dtor(void *self, unsigned int flags) noexcept
{
    if (flags & 1u) {
        std::free(self);
    }
    return self;
}

extern void *const mali_type_info_vftable[2];
void *const mali_type_info_vftable[2] = {
    reinterpret_cast<void *>(&mali_type_info_scalar_dtor),
    nullptr
};

} /* extern "C" */

#pragma comment(linker, "/ALTERNATENAME:??_7type_info@@6B@=mali_type_info_vftable")

namespace std {
const nothrow_t nothrow{};

void __cdecl _Facet_Register(_Facet_base *facet)
{
    /* Process-lifetime locale facets are immortal in CRT-free ICD mode. */
    (void)facet;
}
} /* namespace std */
