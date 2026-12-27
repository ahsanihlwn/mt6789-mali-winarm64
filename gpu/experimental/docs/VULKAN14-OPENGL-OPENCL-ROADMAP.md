# Vulkan 1.4 (`PAN_ARCH == 9`), ARM64 OpenGL 4.6, and OpenCL 3.0 Engineering Audit & Roadmap

**Target GPU:** ARM Mali-G57 MC2 (Valhall v9, Job Manager / JM, `GPU_ID 0x9093`)  
**Target OS:** Windows 11 ARM64 (ARM64 native + x64 Prism + x86 WoW64)  
**Mesa Baseline:** `external/mesa-v9` (`feeadb5f`, Mesa 26.3.0-devel + FourFectVK Valhall v9 stack)

---

## 1. Vulkan 1.4 Enablement Audit on Valhall v9 (`PAN_ARCH == 9`)

Inspected directly against `umd-panvk/panvk_vX_physical_device.c`:

### A. Vulkan 1.4 Core Features & Limits ALREADY Implemented on `PAN_ARCH == 9`
- `panvk_instance.c:101` already exposes instance API version `VK_API_VERSION_1_4`.
- `panvk_vX_physical_device.c:925`: `.maxPushConstantsSize = 256` (meets Vulkan 1.4 minimum).
- `panvk_vX_physical_device.c:496-518` & `:1269-1296` ALREADY enable or populate on `PAN_ARCH == 9`:
  - `KHR_push_descriptor` (`maxPushDescriptors`)
  - `KHR_dynamic_rendering_local_read` (`dynamicRenderingLocalReadDepthStencilAttachments = true`, `dynamicRenderingLocalReadMultisampledAttachments = true`)
  - `EXT_host_image_copy` (all 18 layouts advertised at `:1462-1496`)
  - `KHR_maintenance5` & `KHR_maintenance6`
  - `KHR_global_priority` (`globalPriorityQuery`)
  - `KHR_index_type_uint8`
  - `KHR_line_rasterization` (`lineSubPixelPrecisionBits = 8`, `strictLines = true`)
  - `KHR_vertex_attribute_divisor` (`maxVertexAttribDivisor = UINT32_MAX`, `supportsNonZeroFirstInstance = true`)
  - `KHR_shader_subgroup_rotate`, `KHR_shader_expect_assume`, `KHR_shader_float_controls2`
  - `KHR_map_memory2`, `KHR_pipeline_protected_access` (false/optional)
  - `EXT_pipeline_robustness` (`defaultRobustness*`)

### B. Single Hard Gate & Over-Conservative Feature Gate
1. **Hard API Version Gate (`panvk_vX_physical_device.c:845`):**
   ```c
   if (PAN_ARCH >= 10) return VK_MAKE_VERSION(1, 4, VK_HEADER_VERSION);
   else                return VK_MAKE_VERSION(1, 3, VK_HEADER_VERSION);
   ```
2. **FP16 Over-Conservative Gate (`panvk_vX_physical_device.c:427`):**
   - `.shaderFloat16 = PAN_ARCH >= 10` is gated even though Mali-G57 (Valhall v9) natively executes `FADD.v2f16`, `FMA.v2f16`, and `FMIN/FMAX.v2f16` in hardware, and lines `:1144`, `:1148`, `:1150`, `:1153`, `:1156` ALREADY report `shaderSignedZeroInfNanPreserveFloat16 = true`, `shaderDenormPreserveFloat16 = true`, `shaderRoundingModeRTEFloat16 = true`!

### C. Genuinely CSF-Only Features (MUST Remain `PAN_ARCH >= 10` on Mali-G57 JM)
Do NOT spoof these on Valhall v9 Job Manager:
- `EXT_nested_command_buffer` (requires CSF command stream ring nesting)
- `EXT_conditional_rendering` (requires CSF conditional skip packet)
- `KHR_copy_memory_indirect` (requires CSF indirect copy)
- `ARM_rasterization_order_attachment_access` (requires v10+ hardware barrier)
- `timestampComputeAndGraphics` (`:1074`, JM lacks reliable GPU system timestamp ring)
- `sparseBinding` (`:314`, kbase JM backend lacks async sparse bind queue)
- `bufferDeviceAddressCaptureReplay` (`:466`, CSF/panthor only)

### D. Isolated Experimental Patch Draft
See `experimental/vulkan-1.4/panvk_v9_vk14_audit.patch` (never applied to production `umd-panvk/`):
- Adds opt-in environment variable `PANVK_V9_EXPERIMENTAL_VK14=1` to report `VK_MAKE_VERSION(1, 4, VK_HEADER_VERSION)` on `PAN_ARCH == 9`.
- Adds opt-in `PANVK_V9_FP16=1` to test `.shaderFloat16 = true` on Mali-G57 MC2.
- Keeps production behavior 100% unchanged when environment variables are unset, allowing controlled Vulkan 1.4 CTS / `vkcube` / `mali_7api_smoke` testing.

---

## 2. ARM64 Native OpenGL 4.6 (`Mesa Zink` WGL) Enablement

### Root Cause Found in Production INF (`RennsProject_arm_mali.inf`)
In the current production INF:
- `OpenGLDriverNameX64` -> `gl_x64.dll` (works for x64 Prism apps)
- `OpenGLDriverNameWow` -> `gl_wow.dll` (works for 32-bit x86 WoW64 apps)
- `OpenGLDriverName` (native ARM64!) -> **erroneously points to `gl_x64.dll`**! Native ARM64 OpenGL applications attempting to load `opengl32.dll` -> ICD fail because an ARM64 process cannot load an `IMAGE_FILE_MACHINE_AMD64` DLL.

### Exact ARM64 Native OpenGL 4.6 Build Recipe
Using the existing zero-VCRUNTIME ARM64 Mesa cross toolchain in `windrv/mesa/cross/aarch64-windows-msvc.ini.in`:
1. Configure Mesa `external/mesa-v9` with Meson cross file `aarch64-windows-msvc.ini`:
   ```powershell
   meson setup build/mesa-gl-arm64 external/mesa-v9 `
     --cross-file windrv/mesa/cross/aarch64-windows-msvc.ini `
     --buildtype=release `
     -Dplatforms=windows `
     -Dgallium-drivers=zink `
     -Dvulkan-drivers= `
     -Dopengl=true -Dgles1=disabled -Dgles2=enabled `
     -Dshared-glapi=enabled -Dllvm=disabled `
     -Dzink-vulkan-library=vulkan-1.dll
   ninja -C build/mesa-gl-arm64 src/gallium/targets/wgl/libgallium_wgl.dll
   ```
2. Rename output `libgallium_wgl.dll` -> `gl_arm64.dll` and verify with `dumpbin /headers /exports /imports`:
   - Machine: `AA64 (ARM64)`
   - Exports: `DrvValidateVersion`, `DrvGetProcAddress`, `DrvCreateContext`, `DrvCreateLayerContext`, `DrvMakeCurrent`, `DrvSwapBuffers`, `DrvSetPixelFormat`
   - Imports: OS-inbox UCRT + `vulkan-1.dll` + `GDI32` + `KERNEL32` (zero `VCRUNTIME140.dll`).
3. Register `OpenGLDriverName = gl_arm64.dll` in the INF (see `experimental/inf/RennsProject_arm_mali_experimental.inf`).
4. Note: Because PanVK on Valhall v9 already exposes `geometryShader`, `tessellationShader`, `multiDrawIndirect`, `vertexPipelineStoresAndAtomics`, `shaderInt64`, `fillModeNonSolid`, `independentBlend`, and `dualSrcBlend`, Zink cleanly hits **OpenGL 4.6 Core / Compatibility** on top of native ARM64 `vk_arm64.dll`.

---

## 3. ARM64 Native OpenCL 3.0 Analysis (`Rusticl` vs `clvk`)

Current production INF only ships `cl_x64.dll` (x64) and `cl_wow.dll` (x86), leaving native ARM64 OpenCL apps without an ICD. Two viable paths exist:

| Dimension | Path 1: Mesa **Rusticl** (Native Direct) | Path 2: **clvk + clspv** (ARM64) |
|---|---|---|
| **Architecture** | OpenCL 3.0 -> NIR -> Bifrost/Valhall v9 compiler -> Gallium Panfrost -> WDDM KMT directly (zero Vulkan layer) | OpenCL 3.0 -> `clspv` (SPIR-V) -> native ARM64 `vk_arm64.dll` (PanVK) -> WDDM KMT |
| **Source Availability** | Already present locally in `external/mesa-v9/src/gallium/frontends/rusticl` | Same upstream stack already proven for `cl_x64.dll` & `cl_wow.dll` |
| **OpenCL Version** | OpenCL 3.0 (`cl_khr_il_program`, `cl_khr_fp16`, `cl_khr_int64_*`) | OpenCL 3.0 (`cl_khr_fp16` once FP16 gate enabled, `cl_khr_subgroup_*`) |
| **Build Dependencies** | Requires Rust `aarch64-pc-windows-msvc` toolchain + `bindgen` + LLVM/Clang libclang + Win32 kbase Gallium Panfrost winsys | Requires CMake + Clang ARM64 cross-compile of `clvk` + `clspv` + `SPIRV-Tools` (no Rust/Gallium winsys needed) |
| **Runtime Parity** | Pure native direct compute path, lowest dispatch overhead | Guaranteed parity with already-shipped x64/x86 `cl_x64.dll` & `cl_wow.dll` |
| **Recommended Order** | **Long-term native direct target** once Gallium Panfrost Win32 winsys is wired | **Immediate ARM64 bring-up target** to ship `cl_arm64.dll` quickly alongside `cl_x64.dll`/`cl_wow.dll` |

### Recommended Execution Order
1. Ship `cl_arm64.dll` via ARM64 `clvk` build first so native ARM64 OpenCL 3.0 apps work immediately across all 3 architectures (`ARM64`, `x64`, `x86`).
2. In parallel, bring up Mesa `Rusticl` over Gallium Panfrost Win32 kbase winsys for a 100% direct Valhall v9 compute path matching our native direct D3D10/11/12 architecture.
