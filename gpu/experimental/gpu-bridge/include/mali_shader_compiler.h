/* SPDX-License-Identifier: MIT */
/*
 * mali_shader_compiler.h - Native DXBC (SM 4/5) & DXIL (SM 6.x) -> ARM Mali-G57
 * MC2 (Valhall v9) 64-bit ISA shader compiler & executable BO uploader.
 *
 * Zero Vulkan / SPIR-V / vulkan-1.dll dependency: parses Direct3D shader tokens
 * directly, lowers arithmetic/memory operations to validated 64-bit Valhall v9
 * machine code (32-per-thread register file), and emits a v9.xml Shader Program
 * Descriptor (SPD) into a MALI_BO_FLAG_EXECUTABLE GPU BO.
 *
 * Future full-HLSL integration hook: external/mesa-v9/src/microsoft/compiler
 * (dxil_to_nir) + src/panfrost/compiler/bifrost/valhall (bi_compile_variant).
 */
#ifndef MALI_EXP_SHADER_COMPILER_H
#define MALI_EXP_SHADER_COMPILER_H

#include "mali_gpu_bridge.h"
#include "mali_shader_ir.h"
#include "mali_valhall_desc.h"
#include "mali_valhall_isa.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MALI_VALHALL_MAX_COMPILED_INSNS 256u

/* Executable BO layout matching wddm/src/PresentCopyJob.c:
 *   +0x00 .. +0x1F : 32-byte Valhall v9 Shader Program Descriptor (SPD)
 *   +0x40 ..       : 64-byte aligned 64-bit Valhall v9 instruction stream */
#define MALI_VALHALL_SHADER_BO_SPD_OFFSET  0u
#define MALI_VALHALL_SHADER_BO_CODE_OFFSET 64u

typedef struct MaliValhallCompiledShader {
    MaliShaderProgramInfo info;
    MaliV9ShaderStage     v9_stage;
    uint16_t              preload_mask;
    uint32_t              insn_count;
    uint32_t              lowered_d3d_ops;
    uint64_t              insns[MALI_VALHALL_MAX_COMPILED_INSNS];
    bool                  use_64_regs;
    bool                  compiled_by_external;
    bool                  used_fallback_stub;
    bool                  validated;
} MaliValhallCompiledShader;

/* Optional external full-HLSL compiler hook (e.g. Mesa external/mesa-v9
 * microsoft/compiler dxil_to_nir + panfrost/compiler/bifrost/valhall bi_compile_variant).
 * When registered, MaliValhallCompileShader delegates complex DXBC/DXIL shaders to it
 * while staying 100% Native Direct (zero Vulkan / SPIR-V dependency). */
typedef bool (*MaliExternalDxilNirCompilerFn)(const void *bytecode, size_t byte_len,
                                              MaliShaderStage stage,
                                              MaliValhallCompiledShader *out_compiled);

void MaliValhallRegisterExternalCompiler(MaliExternalDxilNirCompilerFn fn);

/* Compile DXBC container, DXIL container, or raw tokenized D3D10/11 bytecode
 * directly into 64-bit Valhall v9 ISA instructions. */
bool MaliValhallCompileShader(const void *bytecode, size_t byte_len,
                              MaliShaderStage hint_stage,
                              MaliValhallCompiledShader *out_compiled);

/* Allocate an executable GPU BO (MALI_BO_FLAG_CPU_VISIBLE | MALI_BO_FLAG_EXECUTABLE),
 * upload the compiled 64-bit Valhall v9 machine code at +0x40, and pack the matching
 * 32-byte v9.xml Shader Program Descriptor at +0x00 pointing to the code GPU VA. */
bool MaliValhallUploadCompiledShader(MaliGpuBridge *bridge,
                                     const MaliValhallCompiledShader *compiled,
                                     MaliGpuBo *out_bo,
                                     uint64_t *out_spd_va,
                                     uint64_t *out_code_va);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_SHADER_COMPILER_H */
