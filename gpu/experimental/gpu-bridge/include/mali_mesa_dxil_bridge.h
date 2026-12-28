/* SPDX-License-Identifier: MIT */
/*
 * mali_mesa_dxil_bridge.h - Dynamic plugin & compile-time bridge connecting
 * experimental direct-native D3D10/11/12 UMDs to Mali-G57 Valhall v9 full
 * DXBC/SM4/SM5 -> TGSI -> NIR -> 64-bit Valhall v9 ISA compiler plugin
 * (mali_dxbc_valhall_compiler.dll — ZERO Vulkan / ZERO libdrm).
 */
#ifndef MALI_EXP_MESA_DXIL_BRIDGE_H
#define MALI_EXP_MESA_DXIL_BRIDGE_H

#include "mali_shader_compiler.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MALI_DXBC_COMPILER_ABI_VERSION 1u

typedef struct MaliDxbcValhallResult {
    uint32_t  struct_size;
    uint32_t  stage;
    uint32_t  v9_stage;
    uint32_t  work_reg_count;
    uint32_t  tls_size;
    uint32_t  wls_size;
    uint32_t  fau_count;
    uint32_t  ubo_count;
    uint32_t  texture_count;
    uint32_t  sampler_count;
    uint16_t  preload_mask;
    uint16_t  reserved;
    uint32_t  code_bytes;
    uint32_t  out_insns_cap;
    uint64_t *out_insns;
} MaliDxbcValhallResult;

/* Probes for mali_dxbc_valhall_compiler.dll (first next to the calling UMD DLL,
 * then standard Win32 search path) and registers it via MaliValhallRegisterExternalCompiler().
 * Falls back cleanly to the built-in freestanding compiler if the plugin DLL is absent. */
bool MaliMesaDxilBridgeInit(void);

/* Returns true when the external full DXBC->NIR->Valhall v9 compiler plugin is active. */
bool MaliMesaDxilBridgeAvailable(void);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_MESA_DXIL_BRIDGE_H */
