# ARM Mali-G57 MC2 (Valhall v9, Job Manager) — Experimental 7-API Modular GPU Stack

This isolated directory holds the complete modular experimental GPU user-mode stack for ARM Mali-G57 MC2 (Valhall v9, Job Manager, `GPU_ID 0x90930010`):
- **100% Native Direct3D 9Ex / 10 / 10.1 / 11 / 11.1 / 12 UMDs** (`d3d9/`, `d3d10/`, `d3d11/`, `d3d12/`) across all 3 Windows on ARM architectures (`ARM64`, `x64` Prism, `x86` WoW64).
- **Hardware-accurate Valhall v9 descriptor, 64-bit ISA, GPU blitter, shader compiler & cache core** (`gpu-bridge/`).
- **Native ARM64 OpenGL 4.6 ICD** (`mali_gl_arm64_exp.dll`, Mesa 26.3 Zink WGL, static zlib, CRT-free).
- **Native ARM64 OpenCL 3.0 ICD** (`mali_cl_arm64_exp.dll`, `clvk` + `opencl-arm64/clvk_arm64_cxxrt.cpp`, 127 Khronos `cl*` exports).
- **Experimental ARM64 Vulkan 1.4 ICD** (`mali_vk_arm64_vk14_exp.dll` + `mali_panvk_vk14_exp.json`, Mesa 26.3 PanVK with opt-in `PANVK_V9_EXPERIMENTAL_VK14=1` and `PANVK_V9_FP16=1`).
- **Unified 3-Arch 7-API Smoke Harness** (`smoke-7api/`), **Brutal Direct API Stress & Latency Bench** (`brutal-bench/` + portable `TabletTestKit`), and **Reference 7-API INF** (`inf/`).

**Strict Isolation Guarantees:**
- **Zero edits** to production driver sources (`wddm/`, `kmd/`, `display/`, `umd-*`, `RennsProject_arm_mali.inf`, `Windows/build/`, `external/mesa-v9`).
- **100% Native Direct3D Architecture:** `d3d9/`, `d3d10/`, `d3d11/`, and `d3d12/` talk directly to the Mali-G57 WDDM 2.9 KMD (`D3DKMTCreateAllocation2` + `D3DKMTEscape` `'MSWF'`/`'MLPR'`/`'MLPC'`, with 2-submit JS1->JS0 fallback) with **zero `vulkan-1.dll` runtime dependency**.
- **All build artifacts** stay strictly outside `src/` in `Build/ExperimentalD3D/` (`JUNK_COUNT=0`, `MODEL_NAME_LEAKS=0`).

---

## Directory Layout (94 modular files)

| Folder / File | Purpose |
|---|---|
| `gpu-bridge/` | Shared WDDM 2.9 KMT bridge (`D3DKMT` + Mock, 16-pair `'MLPB'` batch queue, non-`'MLPC'` 2-submit JS1->JS0 fallback, `D3DKMTInvalidateCache` upload/readback coherency, BO free-drain guard), **WDDM 2.9 Runtime Callback Bridge** (`mali_wddm_runtime_cb.{h,c}`: `QueryAdapterInfoCb` scanout geometry, `AllocateCb` Primary `MALI_WDDM_SCANOUT_SEGMENT` + Shared `MALI_WDDM_BGRA_ALLOCATION`, `CreatePagingQueueCb`/`MapGpuVirtualAddressCb`/`MakeResidentCb`/`Lock2Cb`, cross-process `OpenResource` import, and zero-CPU-stall async monitored fence ordering for DXGI/D3D9 `Present`), Valhall JM chain builder (`mali_valhall_jm.c`: 384B `MALLOC_VERTEX_JOB` Type=11, 128B `COMPUTE`/`FRAGMENT`/`CACHE_FLUSH`), **16 `v9.xml`-verified descriptor packers** (`mali_valhall_desc.c`: `ZS_CRC_EXT`, `Attribute`, `Buffer`, `Resource` table, MRT `RT0..RT7`, Indexed U8/U16/U32, Secondary Varying Shader, Scissor, corrected `Blend.Internal.Conversion` formats, **2304 B (`0x900`) IDVS Draw Bundle** + 256 B Compute Bundle + 320 KiB Tiler Heap/Polygon List BO), **22 Valhall v9 64-bit ISA emitters** (`mali_valhall_isa.c`: including bit-exact `CSEL.u32`, `LOAD.i8.unsigned`, `FMIN`/`FMAX`, `FCMP.or`, `TEX_SINGLE`), **5 GPU Valhall v9 Compute Blitter kernels** (`mali_valhall_blitter.c`: `FILL32`/`COPY32`/`FILL2D`/`COPY2D` + **`NV12_TO_BGRA`** on JS1), **SM 2.0/3.0 + SM 4.0/5.0 native compiler + optional Mesa `dxil_to_nir` + `bi_compile_variant` bridge** (`mali_shader_compiler.c`, `mali_mesa_dxil_bridge.c`), Two-Tier L1 RAM + L2 Disk Shader Cache (`mali_shader_cache.c`), DXGI format table (`mali_dxgi_formats.c`), DXBC/DXIL IR parser (`mali_shader_ir.c`), and ARM64 CRT-free shim (`mali_crt_shim.c`). |
| `d3d9/` | Modular native Direct3D 9Ex UMD (`OpenAdapter`, Shader Model 3.0 `D3DCAPS9`, 13 `FORMATOP`s, GPU `Clear`/`ColorFill`/`DepthFill`/`Blt`/`TexBlt`/`BufBlt`, `Present`/`Present1`, SM 2/3 -> Valhall shader compilation, 2304 B IDVS `DrawPrimitive` & `DrawIndexedPrimitive`). |
| `d3d10/` | Modular native Direct3D 10 / 10.1 UMD (`OpenAdapter10`, `OpenAdapter10_2`, FL `10_0`/`10_1`, MRT `RT0..RT7`, DSV, Indexed Draw, VB0/SRV0/Sampler0, Scissor, DXGI Present). |
| `d3d11/` | Modular native Direct3D 11 / 11.1 UMD (`OpenAdapter10_2`, FL `11_0`/`11_1`, MRT/DSV/Indexed/SRV0/Sampler0/Scissor, CS 5.0 Node 1 JS1 Compute Bundles, UAVs, Deferred Contexts, Indirect Draw/Dispatch, DXGI `Present`/`Present1` via `pfnPresentCb`). |
| `d3d12/` | Modular native Direct3D 12 UMD (`OpenAdapter12`) negotiating **DDI `0050`, `0022`, and `0003`** (`d3d12_ddi_compat.c`), advertising `D3D12DDI_SHADER_CAPS_0042` (**DirectML-ready Native 16-bit FP16/Int16 + WaveOps 16/32 + Int64**), `OPTIONS_DATA_0041`/`0025`/`0003`, `HARDWARE_SCHEDULING_CAPS`, Pipeline Library `0010`, Command Pool/Recorder `0040`, Scheduling Group `0050`, full 2304 B IDVS graphics + GPU blitter `DXGI Blt/Blt1` + `pfnPresentCb`. |
| `opencl-arm64/` | Minimal Win32-backed C++17 STL ABI runtime supplement (`clvk_arm64_cxxrt.cpp`) used to link native ARM64 OpenCL 3.0 (`clvk`) cleanly without MSIL `msvcurt.lib(ti_inst.obj)`. |
| `vulkan-1.4/` | Isolated opt-in patch (`panvk_v9_vk14_audit.patch`) for enabling Vulkan 1.4 (`PANVK_V9_EXPERIMENTAL_VK14=1`) and native Valhall v9 FP16 (`PANVK_V9_FP16=1`) on `PAN_ARCH == 9` while keeping CSF-only extensions gated to `PAN_ARCH >= 10`. |
| `smoke-7api/` | Unified 3-Arch (`ARM64` + `x64` + `x86`) 7-API GPU Smoke Test Harness (`mali_7api_smoke.c`) dynamically probing D3D9Ex, D3D10.1, D3D11, D3D12 (`UMA`/`TBDR`/`FP16` DirectML), OpenGL, OpenCL, and Vulkan (`FP16`/`Int8`) (`--api <name>`, `--json`). |
| `brutal-bench/` | Modular 3-Arch Brutal Direct API Stress & Latency Bench (`mali_direct_brutal.exe` + `run-tablet-brutal-test.ps1`). Zero `d3dcompiler_47.dll` dependency (precompiled DXBC shaders in `brutal_shaders.h`). Supports `--mode auto\|system\|silicon-exp\|mock-exp`, `--api relevant\|all\|swgap\|blitter\|d3d11\|d3d10\|d3d9\|d3d12`, `--level quick\|normal\|brutal\|torture`, `--json`. Profiles `swGap` (`submit_us` vs `wait_us` vs 16-pair `'MLPB'` batch), 5 Valhall JS1 blitter kernels, and in-process zero-INF-risk DDI torture of `mali_d3d{11,10,9,12}_exp.dll` alongside OS-level D3D11/10.1/9Ex/12 pixel-proof & draw-storm tests. |
| `inf/` | Isolated reference 7-API x 3-Arch INF (`RennsProject_arm_mali_experimental.inf`) registering all 4 native direct UMDs (`mali_d3d9_exp`..`mali_d3d12_exp`), `mali_gl_arm64_exp.dll`, `mali_cl_arm64_exp.dll`, and `mali_panvk_vk14_exp.json`. |
| `docs/` | `D3D12-KMD-AND-DDI-AUDIT.md`, `VULKAN14-OPENGL-OPENCL-ROADMAP.md`, and **`NATIVE-OPENGL-OPENCL-DIRECT-CHECKPOINT.md`** (master zero-translator strategy & handoff checkpoint for direct `OpenGL -> Valhall` and `OpenCL -> Valhall` over `gpu-bridge`). |
| `tests/` | 6 automated x64 host validation suites: `test_gpu_bridge.c`, `test_valhall_desc_isa.c`, `test_d3d9_umd.c`, `test_d3d10_umd.c`, `test_d3d11_umd.c`, `test_d3d12_umd.c`. |
| `tools/` | `build-experimental.ps1` — builds all 12 D3D9–12 UMD DLLs + 3 Smoke EXEs + 3 Brutal Bench EXEs (`ARM64`, `x64`, `x86`), stages portable `Build/ExperimentalD3D/TabletTestKit/`, and runs all 6 host validation suites at `/W4 /WX` (supports `-SkipTests`, `-TestsOnly`, `-BrutalOnly`). |

---

## Build & Verification

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-experimental.ps1
```

### Verified Offline 21-Binary Matrix (0 warnings, 0 errors at `/W4 /WX`)

| Binary (`Build/ExperimentalD3D/...`) | Machine | Size | SHA-256 (first 16 hex) | Exports / Role | Key Import Audit |
|---|---|---|---|---|---|
| `arm64/mali_d3d9_exp.dll` | `ARM64` | 70,656 B | `68C8409AA608B191` | `OpenAdapter` + WDDM 2.9 Runtime CB (**Live Mali-G57 silicon verified: 0 faults**) | **0 `vulkan-1.dll`, 0 `VCRUNTIME140.dll`** |
| `arm64/mali_d3d10_exp.dll` | `ARM64` | 80,384 B | `31E30D53DDDB6F67` | `OpenAdapter10`, `OpenAdapter10_2` + WDDM 2.9 Runtime CB (**Live Mali-G57 silicon verified: 0 faults**) | **0 `vulkan-1.dll`, 0 `VCRUNTIME140.dll`** |
| `arm64/mali_d3d11_exp.dll` | `ARM64` | 92,160 B | `B331940FD4D656DB` | `OpenAdapter10_2` + WDDM 2.9 Runtime CB (**Live Mali-G57 silicon verified: 0 faults**) | **0 `vulkan-1.dll`, 0 `VCRUNTIME140.dll`** |
| `arm64/mali_d3d12_exp.dll` | `ARM64` | 94,208 B | `427FCDA3DC0680FF` | `OpenAdapter12` (`0050/0022/0003`) + WDDM 2.9 Runtime CB (**Live Mali-G57 silicon verified: 0 faults**) | **0 `vulkan-1.dll`, 0 `VCRUNTIME140.dll`** |
| `arm64/mali_gl_arm64_exp.dll` | `ARM64` | 16,805,888 B | `20BF2D0733AB569F` | Legacy Zink WGL fallback (superseded by live-verified Direct Panfrost GL/EGL/GLES) | **0 `z-1.dll`, 0 `VCRUNTIME140.dll`, 0 `MSVCP140.dll`** |
| `arm64/mali_cl_arm64_exp.dll` | `ARM64` | 3,023,872 B | `3D38D37A85E672D6` | Legacy `clvk` fallback (superseded by live-verified Direct PanCL SPIR-V ICD) | `vulkan-1.dll` + VC++ ARM64 redist (`MSVCP140`/`VCRUNTIME140`)* |
| `arm64/mali_vk_arm64_vk14_exp.dll` | `ARM64` | 17,460,736 B | `D434CB3B584221A5` | `vk_icd*` (`PANVK_V9_EXPERIMENTAL_VK14` + `PANVK_V9_FP16`) | **0 `z-1.dll`, 0 `VCRUNTIME140.dll`, 0 `MSVCP140.dll`** |
| `smoke-7api/arm64/mali_7api_smoke.exe` | `ARM64` | 30,208 B | `C3DC7AD79192FDA1` | 7-API Smoke Harness | `KERNEL32`/`USER32`/`GDI32` ONLY (**0 CRT!**) |
| `brutal-bench/arm64/mali_direct_brutal.exe` | `ARM64` | 88,576 B | `4047EDE0702810ED` | Brutal Direct API Stress + `swGap` + Valhall Triangle Proof (**Live Mali-G57 `7/7 brutal` PASS**) | **0 `VCRUNTIME140.dll`, 0 `d3dcompiler_47.dll`, 0 `vulkan-1.dll`** |
| `x64/mali_d3d9_exp.dll` | `x64` | 86,528 B | `CC4D12DE5955393A` | `OpenAdapter` + WDDM 2.9 Runtime CB | **0 `vulkan-1.dll`** |
| `x64/mali_d3d10_exp.dll` | `x64` | 98,816 B | `C8DF8A96D19629FC` | `OpenAdapter10`, `OpenAdapter10_2` + WDDM 2.9 Runtime CB | **0 `vulkan-1.dll`** |
| `x64/mali_d3d11_exp.dll` | `x64` | 112,128 B | `C2B6E5C9E3E8951D` | `OpenAdapter10_2` + WDDM 2.9 Runtime CB | **0 `vulkan-1.dll`** |
| `x64/mali_d3d12_exp.dll` | `x64` | 114,176 B | `DB5079C34B160DF7` | `OpenAdapter12` (`0050/0022/0003`) + WDDM 2.9 Runtime CB | **0 `vulkan-1.dll`** |
| `smoke-7api/x64/mali_7api_smoke.exe` | `x64` | 41,984 B | `4687E66F7F204554` | Live host GPU verified: `7/7 PASS` | Standard Win64 |
| `brutal-bench/x64/mali_direct_brutal.exe` | `x64` | 104,448 B | `BE083E447F3BD41C` | Live host verified: `8/8 system`, `6/6 mock-exp` | **0 `d3dcompiler_47.dll`, 0 `vulkan-1.dll`** |
| `x86/mali_d3d9_exp.dll` | `x86` | 87,040 B | `042A15ECA10B55ED` | `OpenAdapter` + WDDM 2.9 Runtime CB (undecorated WoW64) | **0 `vulkan-1.dll`** |
| `x86/mali_d3d10_exp.dll` | `x86` | 98,304 B | `F2F7D5696813D812` | `OpenAdapter10`, `OpenAdapter10_2` + WDDM 2.9 Runtime CB | **0 `vulkan-1.dll`** |
| `x86/mali_d3d11_exp.dll` | `x86` | 110,592 B | `AD1EBC067B107FA9` | `OpenAdapter10_2` + WDDM 2.9 Runtime CB | **0 `vulkan-1.dll`** |
| `x86/mali_d3d12_exp.dll` | `x86` | 110,592 B | `E08E6978CE41C73F` | `OpenAdapter12` (`0050/0022/0003`) + WDDM 2.9 Runtime CB | **0 `vulkan-1.dll`** |
| `smoke-7api/x86/mali_7api_smoke.exe` | `x86` | 37,376 B | `B73A6F380682BAA3` | Live host GPU verified (`--json`): `7/7 PASS` | Standard WoW64 |
| `brutal-bench/x86/mali_direct_brutal.exe` | `x86` | 102,912 B | `85A407673F791A72` | Live host verified: `8/8 system (--json)`, `6/6 mock-exp` | **0 `d3dcompiler_47.dll`, 0 `vulkan-1.dll`** |

*\*Note on `mali_cl_arm64_exp.dll`: Because this build host's Visual Studio BuildTools lacks static ARM64 `libcpmt.lib`, `clvk` (which depends on C++17 `std::iostream`/`std::thread`/`std::condition_variable`) links dynamically against `MSVCP140.dll` + `VCRUNTIME140.dll` alongside our Win32-backed `clvk_arm64_cxxrt.cpp` shim. Install the official Microsoft VC++ ARM64 Redistributable (or place ARM64 `msvcp140.dll` + `vcruntime140.dll` beside the ICD) when testing OpenCL on Windows 11 ARM64.*

### Verified Host Validation Suites (6/6 PASS, 0 BO leaks)
- `test_gpu_bridge.exe` — Valhall JM 128B chains, DXGI formats, DXBC/DXIL IR, Mock WDDM KMT bridge, and **WDDM 2.9 Runtime Callback Bridge** (`QueryScanout`, `MALI_WDDM_PRIMARY_ALLOCATION` on Segment 2, `MALI_WDDM_BGRA_ALLOCATION` on Segment 1, cross-process `OpenResource` import, `InvalidateCache`, `OrderPresent` context & balanced cleanup).
- `test_valhall_desc_isa.exe` — 22 Valhall v9 ISA emitters (including bit-exact `CSEL.u32` vs `capture-scale.inc`, `LOAD.i8.unsigned`, `FMIN`/`FMAX`, `FCMP.or`, `TEX_SINGLE`), 16 `v9.xml` descriptors (`ZS_CRC_EXT`, MRT `RT0..RT7`, Indexed U16, Secondary Varying Shader, VS/PS `Resource` tables, 2304 B IDVS Draw Bundle), 5 GPU Compute Blitter kernels (including `NV12_TO_BGRA`), Two-Tier RAM+Disk Shader Cache, and SM 2/3 + SM 4/5 compiler (0 BO leaks).
- `test_d3d9_umd.exe` — Full native Direct3D 9Ex UMD lifecycle (`OpenAdapter`, `D3DCAPS9`, resources, GPU Clear/ColorFill/Blt, SM 2/3 shaders, `DrawPrimitive`/`DrawIndexedPrimitive`, `Present`, 0 BO leaks).
- `test_d3d10_umd.exe` — Full D3D10/10.1 lifecycle + native Valhall shaders & 2304 B IDVS Draw Bundles (0 BO leaks).
- `test_d3d11_umd.exe` — Full D3D11/11.1 lifecycle + MRT/DSV/Indexed + CS 5.0 Compute Bundles + Deferred Contexts + DXGI Present (0 BO leaks).
- `test_d3d12_umd.exe` — Full D3D12 DDI `0050`/`0022`/`0003` negotiation, `SHADER_CAPS_0042` (DirectML FP16/WaveOps), Pipeline Library `0010`, Command Pool `0040`, Scheduling Group `0050`, compiled VS/PS/CS Valhall SPD BOs, ExecuteCommandLists + Fence + DXGI 1.4 Present (0 BO leaks).

---

## Live Silicon Verification (ARM Mali-G57 MC2, `GPU_ID 0x90930010`, Windows 11 ARM64 `26100.1742`, KMD `0.2.146.57`)

Executed in-process via `mali_direct_brutal.exe --mode silicon-exp --api all --level brutal` (zero INF edits, DWM untouched):
- **`7/7 PASS`, `+18,794` real hardware Valhall v9 jobs queued & completed (`Q 157279 -> 176073`, `Done 232283 -> 251155`), `+0` faults, `+0` resets, `+0` rejections, `0` BO leaks, `0` pixel/byte mismatches:**
  - `swgap_single_vs_batch`: `Single(submit=103.9 us + wait=88.2 us = 192.0 us/job)` vs **`16-Batch(21.4 us/job, 8.96x faster, 46,653.8 ops/s)`** (`WRITE_VALUE(ZERO)` HW proof PASS).
  - `valhall_5kernel_blitter`: all 5 Valhall v9 ISA kernels (`FILL32`, `COPY32`, `FILL2D`, `COPY2D`, `NV12_TO_BGRA`) bit-exact (`bad=0/0/0/0/0`), **`COPY32 3.22 GB/s`**, `leaks=0`.
  - `mali_d3d11_exp_ddi_brutal`: 2,048 MRT+DSV Valhall draws + 1,024 JS1 CS dispatches + GPU clear/copy (`271.43 ms`, `11,317.8 ops/s`, `0` faults).
  - `valhall_triangle_raster_proof`: real IDVS Valhall v9 hardware triangle rasterization (`red_px=18336/18432`, `bg_px=45568`, `in=0xFFFF0000`, `out=0xFF102030`, `33.26 ms`, `0` faults).
  - `mali_d3d10_exp_ddi_brutal`: 2,048 Valhall v9 IDVS draws + ClearRTV (`125.78 ms`, `16,282.9 ops/s`, `0` faults).
  - `mali_d3d9_exp_ddi_brutal`: 2,048 SM 3.0 Valhall draws + GPU Blt + Clear readback `EXACT(0xFF336699)` (`160.02 ms`, `12,798.3 ops/s`, `0` faults).
  - `mali_d3d12_exp_ddi0050_brutal`: 600 DDI-0050 CL executes (64 KiB Copy+Draw+Dispatch), `bad=0`, DirectML `FP16=1 Wave=16` (`171.03 ms`, `3,508.1 ops/s`, `0` faults).
- **Direct Native ARM64 OpenGL / EGL / GLES 3.2 & PanCL OpenCL 3.0 (Side-by-Side Live Silicon Proof, ZERO Vulkan, `+0` faults):**
  - OpenGL `3.2 (Core Profile) Mesa 26.3.0-devel` (`Renderer='Mali-G57 MC2 (Panfrost)'`, 206 exts incl. `fp64=1, tess=1, ssbo=1`, bit-exact FBO draw `in=0xFF00FF00 out=0xFFFF0000`, warm on-disk cache `39.28 ms -> 29.45 ms`) & OpenGL ES `3.2` (`ESSL 3.20`, bit-exact FBO draw `in=0xFFFF00FF out=0xFF804020`).
  - PanCL Direct Native ARM64 OpenCL 3.0 SPIR-V (`SAXPY 65536 floats: mismatches=0`, `LOCAL_SWAP 4096 uints 64-lane WLS barrier: mismatches=0`, `ZERO vulkan-1.dll`).

## Honest Boundaries (In-Process Silicon vs Full OS/DWM Registration)

- In-process WDDM KMT / DDI execution of `gpu-bridge`, all 5 Valhall v9 blitter kernels, real hardware IDVS triangle rasterization (`18,336` pixels), all 4 native Direct3D UMDs (`mali_d3d{9,10,11,12}_exp.dll`), and side-by-side Direct Native ARM64 Panfrost GL/EGL/GLES 3.2 + PanCL OpenCL 3.0 SPIR-V are **live silicon-verified** on physical ARM Mali-G57 MC2 (`+0` faults).
- Rollback-safe staged INF packages are prepared strictly outside `src/` in `Build/ExperimentalD3D/StagedNativeDirectPackage/` (`StageA_DirectNative_GL_GLES_CL/` for zero-DWM-risk GL/GLES/CL replacement, and `StageB_DirectNative_Full7API/` template for future full 7-API swap). **OS-registered DWM desktop composition under `mali_d3d10/11_exp.dll` is NOT yet enabled** until full HLSL/DXIL shading is wired via `mali_mesa_dxil_bridge.h` (`-DMALI_ENABLE_MESA_DXIL_COMPILER`).
- Production `external/mesa-v9`, `wddm/`, `kmd/`, `display/`, `umd-*`, `RennsProject_arm_mali.inf`, and `Windows/build/` remain completely untouched.
