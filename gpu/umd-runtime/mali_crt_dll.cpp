/*
 * mali_crt_dll.cpp  -  the minimal DLL entry point for the CRT-free ARM64 link
 *                      recipe (Jalur B).
 *
 * WHY THIS EXISTS
 * ---------------
 * lld-link's default entry for /dll is DllMainCRTStartup. Normally that lives
 * in libcmt/vcruntime, which are not installed here. Without it a shared
 * library fails to link ("entry point must be defined" / "undefined symbol:
 * DllMainCRTStartup"). This provides it and forwards to the library's own
 * DllMain if it has one.
 *
 * `DllMain` is optional, so it is resolved through /alternatename to a
 * default that reports success. Like mali_crt_exe.cpp this is its own archive
 * member so only DLLs pull it in.
 *
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>
#include <corecrt_startup.h>

extern "C" void mali_crt_use_onexit_table(_onexit_table_t *table);
extern "C" int __stdcall DllMain(HINSTANCE, unsigned long, void *);
extern "C" int __stdcall mali_crt_default_dllmain(HINSTANCE, unsigned long, void *)
{
    return TRUE;
}
#pragma comment(linker, "/alternatename:DllMain=mali_crt_default_dllmain")

static _onexit_table_t mali_exit_table;
static bool mali_exit_table_ready;

/* lld-link's default entry for /dll is _DllMainCRTStartup (the CRT's name). */
extern "C" int __stdcall _DllMainCRTStartup(HINSTANCE inst, unsigned long reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        if (_initialize_onexit_table(&mali_exit_table) != 0)
            return FALSE;
        mali_exit_table_ready = true;
        mali_crt_use_onexit_table(&mali_exit_table);
    }

    int ok = DllMain(inst, reason, reserved);
    if (reason == DLL_PROCESS_DETACH && mali_exit_table_ready) {
        // A dynamic unload runs the callbacks while this DLL is still loaded.
        // At process termination Windows reclaims the process resources.
        if (reserved == nullptr)
            _execute_onexit_table(&mali_exit_table);
        mali_exit_table_ready = false;
    }
    return ok;
}
