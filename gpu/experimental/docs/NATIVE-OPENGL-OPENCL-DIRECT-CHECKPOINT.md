# Native Direct OpenGL & OpenCL on ARM Mali-G57 MC2 (Valhall v9) — Master Strategy & Agent Handoff Checkpoint

**Target Hardware:** ARM Mali-G57 MC2 (Valhall v9, Job Manager, `GPU_ID 0x90930010`, 2× Shader Cores, 48-bit GPU VA, UMA LPDDR4X, MT6789 / 2× Cortex-A76 + 6× Cortex-A55)  
**Target OS:** Windows 11 ARM64 (`ARM64` native + `x64` Prism + `x86` WoW64)  
**Mandate:** **"Zero Runtime Translator"** — eliminate `Mesa Zink`, `clvk`, `vulkan-1.dll`, `PanVK`, and `Gallium` from the OpenGL and OpenCL runtime paths. Route OpenGL and OpenCL **directly onto `experimental/gpu-bridge/` → Valhall v9 ISA & descriptors → WDDM 2.9 KMD (`RennsProject_arm_mali.sys`)**, matching our native direct `d3d9/`–`d3d12/` stack.

---

## 0. Current Verified Baseline (Checkpoint 0 — Ready for Next Agent)

Everything below is **already built and verified offline** (zero warnings/errors at `/W4 /WX`, `JUNK_COUNT=0`, `MODEL_NAME_LEAKS=0`, zero edits to production driver files):

| Asset | Current State | Location |
|---|---|---|
| Shared Direct Transport (`gpu-bridge/`) | **DONE (v1):** WDDM 2.9 KMT (`'MSWF'`/`'MLPR'`/`'MLPB'`/`'MLPC'` + non-`'MLPC'` 2-submit JS1→JS0 fallback) + Mock backend, 16 `v9.xml` descriptors, **2304 B IDVS Draw Bundle**, **256 B Compute Bundle**, **22 Valhall v9 64-bit ISA emitters**, **5 GPU Compute Blitter kernels** (`FILL32`/`COPY32`/`FILL2D`/`COPY2D`/`NV12_TO_BGRA`), Two-Tier L1 RAM + L2 Disk Shader Cache, SM 2/3 & SM 4/5 compiler + optional `mali_mesa_dxil_bridge.c`, ARM64 CRT-free shim. | `experimental/gpu-bridge/` |
| Native Direct D3D9Ex / 10 / 11 / 12 | **DONE (12 DLLs: ARM64/x64/x86):** 0 `vulkan-1.dll`, ARM64 0 `VCRUNTIME140.dll`, D3D12 DDI `0050`/`0022`/`0003` (DirectML Native FP16/WaveOps), 6/6 host unit tests PASS (0 BO leaks). | `experimental/d3d{9,10,11,12}/` → `Build/ExperimentalD3D/{arm64,x64,x86}/` |
| Translator-Backed ARM64 Baselines (Keep for A/B Benchmarking!) | **DONE:** `mali_gl_arm64_exp.dll` (16.81 MB, Zink WGL, static zlib, CRT-free), `mali_cl_arm64_exp.dll` (3.02 MB, `clvk` + `opencl-arm64/clvk_arm64_cxxrt.cpp`, needs VC++ ARM64 redist), `mali_vk_arm64_vk14_exp.dll` (17.46 MB, PanVK opt-in VK 1.4 + FP16). | `Build/ExperimentalD3D/arm64/` |
| 7-API Smoke Harness & Reference INF | **DONE:** 3-arch `mali_7api_smoke.exe` (live host GPU `7/7 PASS` on x64 & x86 `--json`, ARM64 0 CRT) + `RennsProject_arm_mali_experimental.inf`. | `experimental/smoke-7api/`, `experimental/inf/` |
| **Native Direct OpenGL (`experimental/opengl/`)** | **NOT STARTED (Checkpoint 0 — ready for Phase GL-1)** | Target: `experimental/opengl/` → `mali_gl_direct_exp.dll` |
| **Native Direct OpenCL (`experimental/opencl/`)** | **NOT STARTED (Checkpoint 0 — ready for Phase CL-1)** | Target: `experimental/opencl/` → `mali_cl_direct_exp.dll` |

> **CRITICAL PRESERVATION RULE FOR NEXT AGENT:** Do **NOT** delete `mali_gl_arm64_exp.dll` (Zink) or `mali_cl_arm64_exp.dll` (`clvk`). Keep them as A/B reference baselines so physical tablet testing can directly measure FPS, CPU%, RAM, and render accuracy of **Direct Native vs Translator** side by side. Name the new zero-translator DLLs **`mali_gl_direct_exp.dll`** and **`mali_cl_direct_exp.dll`**.

---

## 1. Core Architectural Strategy: "Zero Runtime Translator, Two-Stage Compiler"

The #1 trap in writing direct OpenGL & OpenCL from scratch is attempting to hand-write a full optimizing GLSL 4.60 + C99/OpenCL-C compiler before drawing a single frame or running a single kernel. Instead, strictly separate **Runtime Execution** from **Shader/Kernel Compilation**:

```text
╔══════════════════════════════════════════════════════════════════════════════╗
║                     RUNTIME HOT PATH (ZERO TRANSLATORS)                      ║
║                                                                              ║
║  OpenGL App ──► opengl32.dll ──► mali_gl_direct_exp.dll (WGL ICD, C99)       ║
║                                          │                                   ║
║  OpenCL App ──► OpenCL.dll   ──► mali_cl_direct_exp.dll (Khronos ICD, C99)   ║
║                                          │                                   ║
║                                          ▼                                   ║
║                       experimental/gpu-bridge/ (Shared Core)                 ║
║            • MaliV9BuildDrawBundle (2304 B IDVS) / ComputeBundle (256 B JS1) ║
║            • MaliV9Blit* GPU Compute Blitter (Fill/Copy/Y-Flip on JS1)       ║
║            • MaliShaderCache (L1 RAM + L2 Disk → 0 compile on warm runs!)    ║
║            • MaliGpuBridge (Direct WDDM 2.9 KMT: D3DKMTCreateAllocation2 +   ║
║              'MSWF'/'MLPR'/'MLPB' atomic pairs & batching, 0 vulkan-1.dll!)  ║
║                                          │                                   ║
║                                          ▼                                   ║
║                   WDDM 2.9 KMD (RennsProject_arm_mali.sys)                   ║
║                                          │                                   ║
║                                          ▼                                   ║
║                   ARM Mali-G57 MC2 Silicon (Valhall v9 JM)                   ║
╠══════════════════════════════════════════════════════════════════════════════╣
║          COLD-COMPILE PATH ONLY (CACHED TO DISK, ZERO RUNTIME LAYER)         ║
║                                                                              ║
║  Stage A (Immediate Bring-Up, Pure Freestanding C99, 0 External Deps):       ║
║    • OpenCL: Direct SPIR-V IL binary (cl_khr_il_program) + Mini OpenCL-C     ║
║              subset ──► Valhall v9 ISA (mali_valhall_isa.c)                  ║
║    • OpenGL: Direct FFP (GL 1.x/2.x) + Mini GLSL 3.30 Core subset            ║
║              ──► Valhall v9 ISA (mali_valhall_isa.c)                         ║
║                                                                              ║
║  Stage B (Full Spec Parity, Compile-Time Static Libs ONLY — NO Zink/PanVK):  ║
║    • OpenGL 4.6: Mesa libglsl (glsl_to_nir) + libnir + libpanfrost_compiler  ║
║                  (bi_compile_variant) ──► raw Valhall v9 binary + L2 cache   ║
║    • OpenCL 3.0: SPIR-V → Mesa spirv_to_nir + libnir + bi_compile_variant    ║
║                  (+ optional offline/helper clspv/libclc for .cl source)     ║
╚══════════════════════════════════════════════════════════════════════════════╝
```

### Why This Beats Both "Translator" and "Naive Scratch Compiler" on MT6789
1. **Zero runtime translation layers:** No Zink command translation, no Vulkan validation/dispatch/descriptor-set indirection, no `clvk` C++17 overhead, no Gallium CSO state-tracker churn, no `mali_drm` Linux shim.
2. **Zero `VCRUNTIME140.dll` / `MSVCP140.dll` on ARM64:** Both `mali_gl_direct_exp.dll` and `mali_cl_direct_exp.dll` compile in pure C99 with `mali_crt_shim.c` (immediately fixing the `MSVCP140.dll` redistributable dependency of `clvk`).
3. **Full spec reachability:** Stage A proves real hardware execution quickly and cleanly; Stage B unlocks complex real-world GLSL 4.60 (Minecraft Java, shaders, VLC) and OpenCL 3.0 kernels without hand-writing a 200K-LOC register allocator/optimizer, while keeping runtime execution **100% direct to Valhall v9**.

---

## 2. Recommended Execution Order

Execute strictly in this order to maximize shared reuse and de-risk hardware bring-up:

1. **Track 0 (`gpu-bridge` v2 Upgrades):** Shared Valhall v9 ISA + descriptor upgrades needed by BOTH OpenCL and OpenGL.
2. **Track 1 (Native Direct OpenCL — `experimental/opencl/`):** Build **first**! OpenCL has ~100 clean C APIs and uses **only JS1 Compute** (no rasterizer, no WGL swapchain, no Y-flip). It validates `WLS`, FAU kernel arguments, multi-buffer resource tables, and freestanding ARM64 compute end-to-end quickly.
3. **Track 2 (Native Direct OpenGL — `experimental/opengl/`):** Build **second**! Reuses `gpu-bridge` v2 multi-attribute VAO, full blend equations, multi-SRV/UBO/SSBO tables, GPU Y-flip present blitter, and Stage A/B GLSL compilers.

---

## 3. Track 0 — Shared `gpu-bridge/` v2 Hardware Prerequisites

Before creating `experimental/opencl/` or `experimental/opengl/`, extend `experimental/gpu-bridge/` (verified strictly against `external/mesa-v9/src/panfrost/genxml/v9.xml` and `src/panfrost/compiler/bifrost/valhall/ISA.xml` + `va_pack.c` — **never invent bits!**):

### 3.1 Valhall v9 ISA Additions (`mali_valhall_isa.h` / `mali_valhall_isa.c`)
Expand from 22 to ~38 verified 64-bit Valhall v9 emitters:
- [ ] **Memory (64-bit / 128-bit / Shared WLS / Atomics):**
  - `MaliVaEmitLoadI64`, `MaliVaEmitStoreI64` (2-reg vector / 64-bit pointers)
  - `MaliVaEmitLoadI128`, `MaliVaEmitStoreI128` (`float4` / `uint4` burst bandwidth — critical for Mali-G57 MC2!)
  - `MaliVaEmitLoadWls32`, `MaliVaEmitStoreWls32` (OpenCL `__local` / GLSL `shared` workgroup local storage)
  - `MaliVaEmitBarrier` (workgroup barrier `BARRIER` + `MALI_VA_FLOW_WAIT_ALL`)
  - `MaliVaEmitAtomicI32` (`ATOM1.i32` / `ATOM.i32` for `atomic_add`/`atomic_min`/`atomic_max`/`atomic_cmpxchg`)
- [ ] **ALU / Conversions / Native FP16 (Valhall v9):**
  - `MaliVaEmitFMulF32`, `MaliVaEmitFSubF32` (or `FAdd` neg modifier)
  - `MaliVaEmitFRcpF32`, `MaliVaEmitFRsqF32` (division, `normalize()`, `sqrt()`)
  - `MaliVaEmitI32ToF32`, `MaliVaEmitU32ToF32`, `MaliVaEmitF32ToI32`, `MaliVaEmitF32ToU32`
  - `MaliVaEmitBitwiseI32` (`AND` / `OR` / `XOR` / `NOT`)
  - `MaliVaEmitFAddV2F16`, `MaliVaEmitFmaV2F16` (native Valhall v9 2×FP16 packed ALU — 2× throughput for `cl_khr_fp16` & GLSL `mediump`!)
- [ ] **Validation:** Add unit tests for every new opcode in `tests/test_valhall_desc_isa.c`, cross-checked against `ISA.xml` & `va_pack.c` encodings + 32-reg bank safety (`r0..r15`, `r48..r63`).

### 3.2 Valhall v9 Descriptor & Bundle Upgrades (`mali_valhall_desc.h` / `mali_valhall_desc.c`)
- [ ] **Workgroup Local Storage (`WLS`) in `MaliV9PackLocalStorage`:** Add `wls_size_log2`, `wls_instances_log2`, `wls_base_va` (verified against `v9.xml` `Local Storage`) for OpenCL `__local` and GLSL compute `shared` arrays.
- [ ] **Extended `MaliV9ComputeBundleArgs` (expand 256 B → 512 B or 1024 B slice):**
  - Support `fau_count` (up to 64 × 64-bit uniform/argument slots for OpenCL kernel params & global/local offsets + GLSL compute uniforms).
  - Support `resources_va` (descriptor table binding up to 16 storage buffers / SSBOs + images/samplers).
  - Support `wls_base_va` / `wls_bytes_per_wg` + 3D `wg_x/y/z` & `groups_x/y/z` (verified `v9.xml` `Compute Payload` `Compute Size X/Y/Z` + `Workgroup Size`).
- [ ] **Multi-Attribute VAO & Multi-Resource Graphics Bundle (`MaliV9DrawBundleArgs`):**
  - Upgrade VB0-only input to **up to 16 `Attribute` descriptors + 16 `Buffer` descriptors** (with per-attribute `format`, `offset`, `stride`, `buffer_index`, and `frequency`/`divisor` for OpenGL `glVertexAttribPointer` + `glVertexAttribDivisor`).
  - Upgrade single SRV0/Sampler0 to **multi-texture (`SRV[0..7]` / `Sampler[0..7]`) + UBO (`UBO[0..7]`)** in VS/PS `Resource` tables.
- [ ] **Full Fixed-Function Blend Equations (`MaliV9PackBlend`):**
  - Wire `v9.xml` `Blend.Fixed Function` RGB & Alpha `Function` (`Add`/`Subtract`/`ReverseSubtract`/`Min`/`Max`) and `Src`/`Dst` factors (`Zero`/`One`/`SrcColor`/`InvSrcColor`/`SrcAlpha`/`InvSrcAlpha`/`DstAlpha`/`InvDstAlpha`/`DstColor`/`InvDstColor`/`ConstColor`/`ConstAlpha`) for `glBlendFuncSeparate` + `glBlendEquationSeparate`.
- [ ] **GPU Y-Flip Blit Kernel (`MaliV9BlitCopy2DFlipY` in `mali_valhall_blitter.c`):**
  - OpenGL default framebuffer has bottom-left `(0,0)` origin while Windows WGL/WDDM scanout is top-left `(0,0)`. Add a 1-instruction Y-flip variant (`src_y = (height - 1) - dst_y`) on JS1 so `DrvSwapBuffers` presents upright at full GPU speed with zero CPU copy.

---

## 4. Track 1 — Native Direct OpenCL (`experimental/opencl/`)

### Target Output Binaries
- `Build/ExperimentalD3D/arm64/mali_cl_direct_exp.dll` (`AA64`, **0 `vulkan-1.dll`, 0 `VCRUNTIME140.dll`, 0 `MSVCP140.dll`**)
- `Build/ExperimentalD3D/x64/mali_cl_direct_exp.dll` (`x64`, **0 `vulkan-1.dll`**)
- `Build/ExperimentalD3D/x86/mali_cl_direct_exp.dll` (`x86`, **0 `vulkan-1.dll`**, clean undecorated WoW64 ICD exports)
- Host test suite: `Build/ExperimentalD3D/tests/test_opencl_direct.exe`

### Target Modular File Layout (`experimental/opencl/`)
```text
experimental/opencl/
├── def/
│   └── mali_cl_direct_exp.def    # clIcdGetPlatformIDsKHR, clGetPlatformInfo, clGetExtensionFunctionAddress + core cl* exports
├── include/
│   ├── cl_mali.h                 # Core structs: MaliClPlatform, MaliClDevice, MaliClContext, MaliClQueue, MaliClMem, MaliClProgram, MaliClKernel, MaliClEvent
│   └── cl_modules.h              # Internal modular declarations + Khronos cl_icd_dispatch table definition
└── src/
    ├── cl_icd_platform.c         # DllMain, clIcdGetPlatformIDsKHR, clGetPlatformIDs/Info, clGetDeviceIDs/Info (honest Mali-G57 MC2 caps), full cl_icd_dispatch table
    ├── cl_context_queue.c        # clCreateContext*, clCreateCommandQueue(WithProperties), refcounting, MaliGpuBridge + MaliV9Blitter ownership
    ├── cl_mem_transfer.c         # clCreateBuffer/SubBuffer/Image, clEnqueueRead/Write/Copy/Fill/Map/Unmap via MaliGpuBo + JS1 blitter + dirty/sync
    ├── cl_event_sync.c           # cl_event backed by MaliGpuFence, clWaitForEvents, clFinish, clFlush, clCreateUserEvent, profiling timestamps (26 MHz QPC/GPU)
    ├── cl_program_compiler.c     # clCreateProgramWithIL (SPIR-V -> Valhall v9), clCreateProgramWithSource (mini OpenCL-C -> Valhall v9 + Stage B Mesa spirv_to_nir hook), clBuildProgram, L1/L2 cache
    └── cl_kernel_dispatch.c      # clCreateKernel, clSetKernelArg (buffers/scalars/local WLS), clEnqueueNDRangeKernel -> JS1 COMPUTE_JOB via MaliV9BuildComputeBundle
```

### Concrete OpenCL Milestones & Realization Targets

| Phase | Scope & Realization Target | Verification Gate (Mandatory) |
|---|---|---|
| **CL-1: Direct ICD Skeleton, Memory & GPU Transfers** | Khronos ICD dispatch table (`clIcdGetPlatformIDsKHR`), truthful Mali-G57 MC2 device info (`OpenCL 3.0`, `CU=2`, `MaxWG=512`, `UMA=true`, `AddressBits=64`), Context, CommandQueue, Buffer/SubBuffer/Image2D, `Read`/`Write`/`Map`/`Unmap`, GPU `CopyBuffer`/`FillBuffer` via JS1 blitter, `Event`/`Finish`/`Flush`. | `test_opencl_direct.exe` PASS (buffer write/copy/fill/readback + event wait + 0 BO leaks); 3-arch build `/W4 /WX`; `dumpbin`: **0 `vulkan-1.dll`, ARM64 0 `VCRUNTIME140.dll` & 0 `MSVCP140.dll`**. |
| **CL-2: Direct SPIR-V IL (`clCreateProgramWithIL`) + Mini OpenCL-C → Valhall v9 JS1 Execution** | (a) Direct SPIR-V binary decoder (`OpFunction`/`OpLoad`/`OpStore`/`OpFAdd`/`OpFMul`/`OpIAdd`/`OpAccessChain`/`OpBranchConditional`/`OpControlBarrier`) → Valhall v9 ISA; (b) Minimal freestanding OpenCL-C parser (`__kernel`, `__global`, `__local`, `get_global_id(0..2)`, `get_local_id(0..2)`, `get_group_id(0..2)`, `get_global_size(0..2)`, `float`/`int`/`uint`/`half`, `if`/`for`, `barrier`) → Valhall v9 ISA; (c) FAU arg packing (`arg0..argN` + `global_offset`/`global_size`/`local_size`) + `WLS` local memory + JS1 `COMPUTE_JOB` dispatch. | `test_opencl_direct.exe` compiles & dispatches real `vec_add`, `saxpy`, `local_mem_reduce` (both from `.cl` source AND prebuilt SPIR-V IL), verifies valid Valhall v9 SPD + 32-reg safety + `COMPUTE_JOB` Type=10 chain + 0 BO leaks. |
| **CL-3: Stage B Full OpenCL 3.0 Compiler Integration** | Compile-time opt-in (`-DMALI_ENABLE_MESA_SPIRV_COMPILER`) linking ONLY Mesa `libspirv` (`spirv_to_nir`) + `libnir` + `libpanfrost_compiler` (`bi_compile_variant`) for full OpenCL 3.0 SPIR-V IL + `cl_khr_fp16` + `cl_khr_int64_*` + `cl_khr_subgroups` (wave16). Optional out-of-process `clspv`/`clang` `.cl → SPIR-V` helper when source uses full C99/libclc math. **Still 0 `vulkan-1.dll` at runtime!** | Compiles real OpenCL 3.0 SPIR-V kernels (transcendentals, `float4`, `half2`, atomics, nested loops, 2D image sampling) to Valhall v9 binaries cleanly & caches in L2 disk cache. |
| **CL-4: Physical Tablet Qualification** | Register `mali_cl_direct_exp.dll` in `HKLM\SOFTWARE\Khronos\OpenCL\Vendors` (and `WOW6432Node` for x86), run `mali_7api_smoke.exe --api opencl` + `OPENCL_KERNEL_4096` compute verification + A/B latency benchmark vs `mali_cl_arm64_exp.dll` (`clvk`). | Live tablet `OPENCL_KERNEL_4096 bad=0`, `Faults=0, Resets=0`, measured dispatch latency & RAM comparison recorded. |

### Honest OpenCL Boundaries
- Full C99 OpenCL-C preprocessor + `libclc` (all ~1,000 math/geometric/async-copy builtins) is **not** feasible to hand-write from scratch in C99; Stage A targets clean compute kernels & `clCreateProgramWithIL` SPIR-V, while Stage B bridges `SPIR-V → Mesa nir → bi_compile_variant` (and optionally invokes a helper `.cl → SPIR-V` frontend on cache miss only).
- `cl_khr_fp64` MUST remain **disabled (`false`)** — Mali-G57 MC2 has no native FP64 hardware (do not spoof).

---

## 5. Track 2 — Native Direct OpenGL (`experimental/opengl/`)

### Target Output Binaries
- `Build/ExperimentalD3D/arm64/mali_gl_direct_exp.dll` (`AA64`, **0 `vulkan-1.dll`, 0 `z-1.dll`, 0 `VCRUNTIME140.dll`, 0 `MSVCP140.dll`**)
- `Build/ExperimentalD3D/x64/mali_gl_direct_exp.dll` (`x64`, **0 `vulkan-1.dll`**)
- `Build/ExperimentalD3D/x86/mali_gl_direct_exp.dll` (`x86`, **0 `vulkan-1.dll`**, clean WoW64 WGL ICD exports)
- Host test suite: `Build/ExperimentalD3D/tests/test_opengl_direct.exe`

### Target Modular File Layout (`experimental/opengl/`)
```text
experimental/opengl/
├── def/
│   └── mali_gl_direct_exp.def    # Standard Windows WGL ICD exports (DrvValidateVersion, DrvDescribePixelFormat, DrvSetPixelFormat, DrvCreateContext, DrvCreateLayerContext, DrvDeleteContext, DrvSetContext, DrvReleaseContext, DrvSwapBuffers, DrvGetProcAddress, DrvCopyContext, DrvShareLists, DrvDescribeLayerPlane, DrvSwapLayerBuffers, DrvPresentBuffers)
├── include/
│   ├── gl_mali.h                 # Core structs: MaliGlContext, MaliGlDrawable, MaliGlBuffer, MaliGlTexture, MaliGlSampler, MaliGlFbo, MaliGlVao, MaliGlShader, MaliGlProgram, GL state machine
│   ├── gl_modules.h              # Internal modular declarations
│   └── gl_icd_abi.h              # Exact Windows opengl32.dll GLCLTPROCTABLE / PGLCLTPROCTABLE & ICD callback structs
└── src/
    ├── wgl_icd.c                 # DllMain, Drv* WGL ICD entrypoints, pixel formats (RGBA8+D24S8 double-buffered), per-thread TLS current context, DrvGetProcAddress (WGL_ARB_create_context_profile, WGL_EXT_swap_control, core GL 1.2..4.6 proc table)
    ├── wgl_swapchain.c           # Drawable backbuffer/depth MaliGpuBo management, window resize tracking, DrvSwapBuffers (GPU Y-flip blit + WDDM present)
    ├── gl_state.c                # glGetString/glGetIntegerv/glGetError, Viewport/Scissor, Blend/Depth/Stencil/Cull/Rasterizer state tracking (dirty-bit driven — zero redundant descriptor repacks!)
    ├── gl_buffers_vao.c          # VBO/IBO/UBO/SSBO/PBO (glGen/Bind/BufferData/BufferSubData/MapBufferRange/CopyBufferSubData via GPU blitter), VAO (glVertexAttribPointer/Divisor/Enable)
    ├── gl_textures_fbo.c         # Texture 1D/2D/3D/Cube/2DArray (glTexImage2D/TexSubImage2D/TexStorage2D/GenerateMipmap), Samplers, Renderbuffers, FBOs (MRT Color0..7 + Depth/Stencil), glBlitFramebuffer via JS1 GPU blitter
    ├── gl_shader_program.c       # glCreateShader/ShaderSource/CompileShader/LinkProgram/UseProgram/Uniform*, L1/L2 MaliShaderCache, Stage A FFP+GLSL330 mini compiler + Stage B Mesa glsl_to_nir/bi_compile_variant bridge
    ├── gl_glsl_mini.c            # Freestanding C99 GLSL 1.10/3.30 core subset & FFP (glBegin/glEnd/glMatrixMode) -> Valhall v9 ISA lowering
    └── gl_draw_compute.c         # glClear/glClearBuffer* (GPU tile/blitter clear respecting scissor!), glDrawArrays/Elements/Instanced/BaseVertex -> 2304 B IDVS bundle, glDispatchCompute -> JS1 COMPUTE_JOB, glFlush/glFinish/glFenceSync
```

### Concrete OpenGL Milestones & Realization Targets

| Phase | Scope & Realization Target | Verification Gate (Mandatory) |
|---|---|---|
| **GL-1: WGL ICD Handshake, Context, `glClear` & GPU SwapBuffers** | Full Windows `opengl32.dll` ICD ABI (`DrvValidateVersion` = `0x20000` / `1`, `DrvSetContext` returning valid `GLCLTPROCTABLE`, pixel format `RGBA8 + D24S8` double-buffered, `DrvGetProcAddress`, `WGL_ARB_create_context_profile`, `WGL_EXT_swap_control`), `glGetString(GL_VENDOR/RENDERER/VERSION/EXTENSIONS)`, `glViewport`, `glScissor`, `glClearColor`/`glClearDepth`/`glClear`, `glFinish`/`glFlush`, `DrvSwapBuffers` with GPU Y-flip blit. | `test_opengl_direct.exe` PASS (WGL lifecycle, `DrvSetContext` proc table validation, scissored `glClear`, `DrvSwapBuffers`, 0 BO leaks); 3-arch build `/W4 /WX`; `dumpbin`: **0 `vulkan-1.dll`, 0 `z-1.dll`, ARM64 0 `VCRUNTIME140.dll`**. |
| **GL-2: OpenGL 3.3 Core (+ Minimal FFP) Direct to Valhall v9** | VAO + up to 16 vertex attributes across multiple VBOs + instancing (`glVertexAttribDivisor`), IBO (`U8`/`U16`/`U32`), UBOs (`glBindBufferBase`), 2D/Cube Textures + Samplers, FBO (MRT `RT0..RT7` + `ZS_CRC_EXT` depth/stencil), full hardware Blend/Depth/Stencil/Cull/Scissor state, `glDrawArrays*` / `glDrawElements*` → **2304 B IDVS Draw Bundle** (with GL `[-1,+1]` → Valhall `[0,+1]` Z-remapping & FBO vs default-FB Y-orientation handling!), plus `gl_glsl_mini.c` (GLSL 3.30 core subset + minimal GL 1.x FFP). | `test_opengl_direct.exe` runs textured 3D indexed draw, MRT FBO + `glBlitFramebuffer`, depth test, alpha blend, instanced draw, and verifies exact `v9.xml` descriptors + Valhall ISA + 0 BO leaks. Ready for live `mali_7api_smoke.exe --api opengl`! |
| **GL-3: Stage B Full GLSL 4.60 Compiler + Compute Shaders (OpenGL 4.3–4.6 Core)** | Compile-time opt-in (`-DMALI_ENABLE_MESA_GLSL_COMPILER`) linking ONLY Mesa `libglsl` (`glsl_to_nir`) + `libnir` + `libpanfrost_compiler` (`bi_compile_variant`) — **NO Zink, NO PanVK, NO Gallium!** Add `glDispatchCompute` / `glDispatchComputeIndirect` (JS1 `COMPUTE_JOB`), SSBO (`GL_SHADER_STORAGE_BUFFER`), `glMemoryBarrier`, `glBindImageTexture`, `ARB_direct_state_access` (DSA), `ARB_texture_storage`, `ARB_buffer_storage`, `ARB_multi_draw_indirect`. | Full GLSL 4.60 graphics + compute shaders (including `COMPUTE_SSBO_256` equivalent from `gl46_verify`) compile directly to Valhall v9 ISA, cache in L2 disk cache, and execute with **0 `vulkan-1.dll`**. |
| **GL-4: Compatibility Profile Polish & Real-App Physical Tablet Validation** | Compatibility profile hooks (`WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB`, FFP vertex/pixel state needed by legacy GL apps & VLC `--vout=glwin32`), Minecraft Java LWJGL3 GL 3.2/4.6 probe, and live A/B benchmark on physical tablet vs `mali_gl_arm64_exp.dll` (Zink): FPS, frame-time p99, Cortex-A76 CPU%, RAM footprint, shader compile time, `Faults=0`. | Live tablet: `mali_7api_smoke --api opengl` PASS, `gl46_verify` (`COMPAT` + `CORE46` + `COMPUTE_SSBO_256` + `WGL_STRESS_10X`) PASS, VLC `--vout=glwin32` clean color playback, Minecraft Java world load & A/B FPS log vs Zink. |

### Critical OpenGL-on-Valhall Gotchas (Must Handle Correctly!)
1. **Window vs FBO Y-Orientation:** Default WGL framebuffer (window) must flip Y either in viewport/front-face winding or in `DrvSwapBuffers` GPU blit (`MaliV9BlitCopy2DFlipY`). Never flip FBO-to-FBO rendering; flip ONLY at presentation or adjust `front_face_ccw` + viewport scale consistently!
2. **Clip-Space Z Range (`[-1, +1]` vs `[0, +1]`):** Valhall v9 hardware clips Z to `[0, w]` (unless configured via viewport Z transform). Map OpenGL NDC `[-1, +1]` cleanly via viewport `z_scale = (f - n) * 0.5`, `z_bias = (f + n) * 0.5` (and honor `glClipControl(GL_ZERO_TO_ONE)` when used in GL 4.5!).
3. **Scissored `glClear`:** Remember the production driver lesson (`0.2.146.55`) — `glClear` MUST respect `GL_SCISSOR_TEST`! Never wipe the entire framebuffer when scissor is enabled and smaller than FB dimensions; route scissored clears through bounded GPU rect clear (`MaliV9BlitFill2D`).
4. **Windows `opengl32.dll` `GLCLTPROCTABLE` Ordering:** The 336-entry GL 1.1 dispatch table returned by `DrvSetContext` has a **fixed Microsoft ABI slot order** (`glNewList` at slot 0, etc.). Verify every slot offset against WDK/Mesa `src/gallium/frontends/wgl/stw_context.c` (`glapi` table order) — one shifted slot crashes every OpenGL app immediately!
5. **Single-Context Multi-Thread Safety & Deferred Destroy:** Guard shared object namespaces (`DrvShareLists`) with a lightweight `SRWLOCK`, and drain in-flight `MaliGpuFence` before freeing any BO in `glDeleteBuffers`/`glDeleteTextures` (prevents `0xC01E0200` MMU translation faults!).

---

## 6. Integration Plan (After Offline Tests Pass)

1. **Build System (`experimental/tools/build-experimental.ps1`):**
   - Add `opencl` (`mali_cl_direct_exp.dll`, 3 archs) and `opengl` (`mali_gl_direct_exp.dll`, 3 archs) to `$Apis`.
   - Add `test_opencl_direct.exe` and `test_opengl_direct.exe` to `Build-And-Run-Tests` (bringing automated host suites from **6/6 → 8/8**).
   - Add optional `-WithMesaCompiler` switch for Stage B builds linking static `libglsl`/`libspirv`/`libnir`/`libpanfrost_compiler` built into `Build/ExperimentalD3D/obj-mesa-compiler/`.
2. **Reference INF (`experimental/inf/RennsProject_arm_mali_experimental.inf`):**
   - Keep an explicit A/B toggle comment or separate `RennsProject_arm_mali_direct_only.inf` so testers can switch between:
     - **Profile A (Translator GL/CL Baseline):** `mali_gl_arm64_exp.dll` (Zink) + `mali_cl_arm64_exp.dll` (`clvk`)
     - **Profile B (100% Zero-Translator Direct 6-API + Optional Vulkan 1.4):** `mali_d3d9..12_exp`, `mali_gl_direct_exp`, `mali_cl_direct_exp` (all 6 APIs **0 `vulkan-1.dll`**) + standalone `mali_vk_arm64_vk14_exp.dll` for native Vulkan apps.
3. **7-API Smoke Harness (`experimental/smoke-7api/mali_7api_smoke.c`):**
   - Already probes both OpenGL (`WGL + glClear + glFinish`) and OpenCL (`Context + Queue + 64B Buffer Write/Readback`) dynamically — add optional `--cl-kernel` and `--gl-tri` flags later in Phase CL-2/GL-2 for real GPU compute & triangle readback verification!

---

## 7. Non-Negotiable Rules & Handoff Checklist for Next Agent

1. **Scope Isolation:** NEVER modify production driver files (`wddm/`, `kmd/`, `display/`, `umd-*`, `RennsProject_arm_mali.inf`, `Windows/build/`, `external/mesa-v9`). All work lives strictly inside `experimental/` and all outputs go strictly into `Build/ExperimentalD3D/`.
2. **Zero Leaks & Cleanliness:** Keep `JUNK_COUNT=0` (no `.obj/.pdb/.lib/.dll/.exe` inside `src/`) and `MODEL_NAME_LEAKS=0` inside `experimental/`.
3. **Silicon Bit Accuracy:** Every new Valhall v9 ISA opcode and descriptor bit MUST cite and match `external/mesa-v9/src/panfrost/compiler/bifrost/valhall/{ISA.xml,va_pack.c}` and `src/panfrost/genxml/v9.xml` (and silicon-tested `wddm/src/{PresentCopyJob.c,present-copy.vasm,capture-scale.inc}`). Never guess hardware bits.
4. **Zero Fake Claims:** Host Mock tests validate ABI, Valhall bit-encoding, descriptor layout, and 0 BO leaks — NEVER claim physical tablet GPU execution until tested live on the tablet with verified rollback.
5. **No Subagents:** Follow repo policy (`AGENTS.md`): do not spawn subagents unless newly authorized by the owner.
6. **Progress Discipline:** Update the checkpoint status table in Section 0 of this file after completing each phase (`Track 0` → `CL-1..CL-4` → `GL-1..GL-4`), recording exact binary sizes, SHA-256 hashes, `dumpbin` import audits, and host/tablet test evidence.
