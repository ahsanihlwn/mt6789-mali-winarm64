/* SPDX-License-Identifier: MIT */
/*
 * mali_mesa_dxil_bridge.c - Dynamic runtime bridge connecting experimental
 * direct-native D3D10/11/12 UMDs to mali_dxbc_valhall_compiler.dll (stateless
 * DXBC SM4/5 -> TGSI -> NIR -> ARM Mali-G57 Valhall v9 64-bit ISA plugin;
 * ZERO Vulkan / SPIR-V / libdrm / Gallium pipe_context dependency).
 *
 * When mali_dxbc_valhall_compiler.dll is absent (e.g., standalone host unit tests),
 * MaliMesaDxilBridgeInit() returns false cleanly in microseconds and leaves the
 * built-in freestanding Valhall v9 compiler active.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "mali_mesa_dxil_bridge.h"
#include <string.h>

typedef uint32_t (__cdecl *PfnMaliDxbcGetAbi)(void);
typedef int (__cdecl *PfnMaliDxbcCompile)(const void *bytecode, size_t byte_len,
                                          uint32_t hint_stage,
                                          MaliDxbcValhallResult *out_res);

static HMODULE            g_compiler_mod     = NULL;
static PfnMaliDxbcCompile g_pfn_compile      = NULL;
static bool               g_mesa_bridge_init = false;
static bool               g_mesa_bridge_active = false;

static HMODULE TryLoadSiblingCompilerDll(void)
{
    HMODULE self = NULL;
    char path[MAX_PATH];
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCSTR)(const void *)&TryLoadSiblingCompilerDll,
            &self) && self) {
        DWORD len = GetModuleFileNameA(self, path, (DWORD)sizeof(path));
        if (len > 0u && len < (DWORD)sizeof(path) - 40u) {
            DWORD slash = len;
            while (slash > 0u && path[slash - 1u] != '\\' && path[slash - 1u] != '/')
                slash--;
            if (slash > 0u && slash + 34u < (DWORD)sizeof(path)) {
                static const char kDllName[] = "mali_dxbc_valhall_compiler.dll";
                memcpy(path + slash, kDllName, sizeof(kDllName));
                HMODULE h = LoadLibraryA(path);
                if (h)
                    return h;
            }
        }
    }
    return LoadLibraryA("mali_dxbc_valhall_compiler.dll");
}

static bool PluginDxbcCompileToValhall(const void *bytecode, size_t byte_len,
                                       MaliShaderStage stage,
                                       MaliValhallCompiledShader *out_compiled)
{
    if (!g_pfn_compile || !bytecode || byte_len < 16u || !out_compiled)
        return false;

    MaliDxbcValhallResult res;
    memset(&res, 0, sizeof(res));
    res.struct_size   = (uint32_t)sizeof(res);
    res.out_insns_cap = MALI_VALHALL_MAX_COMPILED_INSNS;
    res.out_insns     = out_compiled->insns;

    if (!g_pfn_compile(bytecode, byte_len, (uint32_t)stage, &res))
        return false;

    if (res.code_bytes < 8u || (res.code_bytes & 7u) != 0u)
        return false;

    const uint32_t insn_count = res.code_bytes / 8u;
    if (insn_count == 0u || insn_count > MALI_VALHALL_MAX_COMPILED_INSNS)
        return false;

    if (res.stage != 0u)
        out_compiled->info.stage = (MaliShaderStage)res.stage;
    out_compiled->v9_stage             = (MaliV9ShaderStage)res.v9_stage;
    out_compiled->preload_mask         = res.preload_mask;
    out_compiled->insn_count           = insn_count;
    out_compiled->lowered_d3d_ops      = insn_count;
    out_compiled->use_64_regs          = (res.work_reg_count > 32u);
    out_compiled->compiled_by_external = true;
    out_compiled->used_fallback_stub   = false;
    out_compiled->validated = MaliVaValidateProgram(
        out_compiled->insns,
        out_compiled->insn_count,
        !out_compiled->use_64_regs);
    return out_compiled->validated;
}

bool MaliMesaDxilBridgeInit(void)
{
    if (g_mesa_bridge_init)
        return g_mesa_bridge_active;
    g_mesa_bridge_init = true;

    HMODULE h = TryLoadSiblingCompilerDll();
    if (!h) {
        g_mesa_bridge_active = false;
        return false;
    }

    PfnMaliDxbcGetAbi  pfn_abi  = (PfnMaliDxbcGetAbi)(void *)GetProcAddress(h, "MaliDxbcCompilerGetAbiVersion");
    PfnMaliDxbcCompile pfn_comp = (PfnMaliDxbcCompile)(void *)GetProcAddress(h, "MaliDxbcCompileToValhallV9");
    if (!pfn_abi || !pfn_comp || pfn_abi() != MALI_DXBC_COMPILER_ABI_VERSION) {
        FreeLibrary(h);
        g_mesa_bridge_active = false;
        return false;
    }

    g_compiler_mod       = h;
    g_pfn_compile        = pfn_comp;
    g_mesa_bridge_active = true;
    MaliValhallRegisterExternalCompiler(PluginDxbcCompileToValhall);
    return true;
}

bool MaliMesaDxilBridgeAvailable(void)
{
    return g_mesa_bridge_active;
}
