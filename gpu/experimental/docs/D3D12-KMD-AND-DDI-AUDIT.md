# Direct3D 12 KMD Readiness & Windows 11 Build 26100 DDI Audit

**Target GPU:** ARM Mali-G57 MC2 (Valhall v9, Job Manager / JM, `GPU_ID 0x9093`, 2 Shader Cores, 48-bit GPU VA)  
**Target OS:** Windows 11 ARM64 (Build 26100, WDDM 2.9, `d3d12core.dll`)  
**Scope:** Offline audit of existing production WDDM KMD (`wddm/src/{Adapter,Driver,Engine}.c`), production INF (`RennsProject_arm_mali.inf`), and experimental D3D12 UMD (`experimental/d3d12/`). Zero production files were modified.

---

## 1. Existing WDDM 2.9 KMD Readiness Checklist

Inspected directly against `wddm/src/Driver.c`, `wddm/src/Adapter.c`, and `wddm/src/Engine.c`:

| Requirement for D3D12 (`d3d12core.dll`) | Production KMD Status | Exact Code Reference | Notes / Risk |
|---|---|---|---|
| **WDDM Version >= 2.0** | **READY (`WDDM 2.9`)** | `Adapter.c:66` (`DXGKDDI_WDDMv2_9`) | Meets Windows 11 24H2 / Build 26100 floor |
| **GpuMmu + 48-bit Virtual Addressing** | **READY** | `Adapter.c:103-111` (`VirtualAddressingSupported=TRUE`, `GpuMmuSupported=TRUE`, `OutOfOrderLock=TRUE`) | 4-level 9-bit-index 4 KiB page tables (`Adapter.c:681-718`) |
| **NoDmaPatching & 64-bit Atomics** | **READY** | `Adapter.c:109-110` (`NoDmaPatching=TRUE`, `No64BitAtomics=FALSE`) | Matches D3D12 direct GPU VA submission model |
| **MultiEngineAware + PreemptionAware** | **READY** | `Adapter.c:93-98`, `NbAsymetricProcessingNodes=2`, `HwQueuePacketCap=8` | Node 0 = JS0 (Fragment/3D), Node 1 = JS1 (Vertex/Tiler/Compute) |
| **Paging & Virtual Submission DDIs** | **READY** | `Driver.c:2679-2735` (`DxgkDdiSubmitCommandVirtual`, `BuildPagingBuffer`, `CreateProcess`, `GetRootPageTableSize`, `SetRootPageTable`, `ValidateSubmitCommand`, `CalibrateGpuClock`, `GetNodeMetadata`, `ResetEngine`) | Standard WDDM 2.0–2.9 software-scheduled D3D12 path |
| **Aperture Segment (`QUERYSEGMENT4`)** | **READY** | `Adapter.c:455-510` (Segment 1 aperture, 64-bit GPU VA, `CpuVisible=TRUE`) | Non-cache-coherent WC UMA aperture (`IOCoherent=FALSE`, `CacheCoherent=FALSE`) |
| **Physical Adapter Caps** | **READY** | `Adapter.c:640-678` (`PagingNodeIndex=0`, `VirtualCopyNodeIndex=0`) | Single-adapter `NodeMask = 0x1` |
| **UMD Private Interface Query** | **READY** | `Adapter.c:605-635` (`DXGKQAITYPE_UMDRIVERPRIVATE`, `MTK_WDDM_UMD_KMD_INTERFACE_VERSION`) | Queryable by `OpenAdapter12` via `pfnQueryAdapterInfoCb` or `D3DKMTEscape('MSWF')` |
| **Node 1 Engine Metadata** | **WATCHPOINT (Minor)** | `Adapter.c:749` (`DXGK_ENGINE_TYPE_OTHER`, `"Mali-G57 Vertex and Compute"`) | Node 0 is `DXGK_ENGINE_TYPE_3D`. Some D3D12 runtime paths expect `DXGK_ENGINE_TYPE_COMPUTE` on dedicated compute nodes; verify whether `D3D12_COMMAND_LIST_TYPE_COMPUTE` falls back to Node 0 or requires changing Node 1 to `DXGK_ENGINE_TYPE_COMPUTE`. |
| **WDDM 2.4 HAGS (`CreateHwQueue` / `SubmitCommandToHwQueue`)** | **NOT IMPLEMENTED (OK for SW Scheduling)** | `Driver.c:2627-2750` (not registered) | Valid for WDDM 2.9 when `SchedulingCaps.HardwareScheduling` is `FALSE`; D3D12 uses `DxgkDdiSubmitCommandVirtual`. |
| **Per-Engine TDR / IoMmu / CrossAdapter / MapAperture2** | **FALSE** | `Adapter.c:94-114` (`SupportPerEngineTDR=FALSE`, `IoMmuSupported=FALSE`, `CrossAdapterResource=FALSE`, `MapAperture2Supported=FALSE`) | `DxgkDdiResetEngine` is registered (`Driver.c:2722`), so enabling `SupportPerEngineTDR` later is straightforward if needed. |
| **Production INF 4th UMD Slot (`OpenAdapter12`)** | **MISSING IN PROD INF** | `RennsProject_arm_mali.inf:26-28` | Only slots `[0..2]` are registered (`D3D9`, `D3D10`, `D3D11`). Slot `[3]` MUST be added for `d3d12.dll` / `d3d12core.dll` to load `OpenAdapter12`. See `experimental/inf/RennsProject_arm_mali_experimental.inf`. |

---

## 2. Windows 11 Build 26100 `d3d12core.dll` DDI Version Negotiation

The WDK 10.0.26100.0 `d3d12umddi.h` defines interface versions from `D3D12DDI_SUPPORTED_0003` (`0x000C000000000003ULL`) up to `D3D12DDI_SUPPORTED_0110`.

### Negotiation Sequence
1. `d3d12core.dll` loads the DLL from `UserModeDriverName[3]` (`ARM64`), `UserModeDriverNameX64[3]` (`x64`), or `UserModeDriverNameWow[3]` (`x86` WoW64) and resolves `OpenAdapter12`.
2. Runtime calls `pfnGetSupportedVersions(hAdapter, &count, pVersions)`.
3. Runtime chooses the highest mutually supported DDI version and calls `pfnFillDDITable` for:
   - `D3D12DDI_TABLE_TYPE_DEVICE_CORE`
   - `D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D`
   - `D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D`
   - `D3D12DDI_TABLE_TYPE_DXGI`
4. Runtime queries capabilities via `pfnGetCaps`:
   - `D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE` -> `UMA=TRUE, IOCoherent=FALSE, CacheCoherent=FALSE` (truthful for Mali-G57 WC aperture)
   - `D3D12DDICAPS_TYPE_ARCHITECTURE_INFO` -> `TileBasedDeferredRenderer=TRUE`
   - `D3D12DDICAPS_TYPE_GPUVA_CAPS` -> `MaxGPUVirtualAddressBitsPerResource = 48`
   - `D3D12DDICAPS_TYPE_3DPIPELINESUPPORT` -> `D3D12DDI_3DPIPELINELEVEL_12_0`
   - `D3D12DDICAPS_TYPE_D3D12_OPTIONS` -> `ResourceBindingTier=TIER_2`, `ResourceHeapTier=TIER_2`, `TiledResourcesTier=NOT_SUPPORTED` (honest: no sparse bind queue on JM KMD)
   - `D3D12DDICAPS_TYPE_SHADER` -> `MinPrecision=16_BIT`, `Doubles=FALSE` (honest: Valhall v9 has native FP16 ALU, no native FP64)
   - `D3D12DDICAPS_TYPE_TEXTURE_LAYOUT` / `TEXTURE_LAYOUT_SETS` -> `SupportsRowMajorTexture=TRUE`, 64-byte pitch/offset alignment

### DDI Version Compatibility Roadmap (`0003` -> `0022` -> `0050+`)
- **Current Experimental Baseline (`D3D12DDI_SUPPORTED_0003`):**
  - Clean, self-contained C99 implementation of `D3D12DDI_DEVICE_FUNCS_CORE_0003`, `D3D12DDI_COMMAND_LIST_FUNCS_3D_0003`, `D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001`, and `DXGI1_4_DDI_BASE_FUNCTIONS`.
  - Compiles cleanly under `ARM64`, `x64`, and `x86` WoW64 with zero warnings (`/W4 /WX`) and zero `VCRUNTIME140.dll` on ARM64.
- **If Win11 Build 26100 `d3d12core.dll` rejects `0003` on first hardware test:**
  - The minimum modern floor for `d3d12core.dll` on WDDM 2.4+ is typically `D3D12DDI_SUPPORTED_0022` (RS3/WDDM 2.3) or `D3D12DDI_SUPPORTED_0050` (19H1/WDDM 2.6).
  - Structural delta from `0003` to `0022` (`d3d12umddi.h:4905-5095`):
    - `CreatePipelineState` upgrades to `D3D12DDI_DEVICE_FUNCS_CORE_0022` (`CreateGraphicsPipelineState_0010` / `CreateComputePipelineState_0010` + `CreatePipelineLibrary_0010` + `CreateResource_0022` / `CheckResourceAllocationInfo_0022`).
    - `D3D12DDI_COMMAND_LIST_FUNCS_3D_0022` adds `SetSamplePositions_0022`, `ResolveSubresourceRegion_0022`, `SetViewInstanceMask_0022`, `WriteBufferImmediate_0022`.
    - None of these require KMD changes beyond what `wddm/src/Adapter.c` already exposes; `experimental/d3d12/` is structured modularly so adding a `0022`/`0050` table filler in `d3d12_device.c` and `d3d12_cmd_list.c` does not disturb `gpu-bridge` or Valhall encoders.

---

## 3. Native Direct Hardware Transport (Zero Vulkan Backend Dependency)

The experimental D3D10, D3D11, and D3D12 UMDs communicate **directly** with the Mali-G57 WDDM KMD via `experimental/gpu-bridge/`:
- **BO Allocation / Mapping:** `D3DKMTCreateAllocation2` (Segment 1 aperture, 48-bit GPU VA, `MALI_BO_FLAG_EXECUTABLE` for shader code).
- **Direct Valhall v9 Job Submission:** `D3DKMTEscape` using KMD transport magic `'MSWF'` (`MTK_WDDM_ESCAPE_SUBMIT_JOB` on Node 0 / Node 1 and `'MLPR'` atomic Tiler JS1 + Fragment JS0 render pairs).
- **Hardware Descriptors & Native ISA:** `mali_valhall_desc.c` (`v9.xml` bit-accurate descriptors) + `mali_valhall_isa.c` (`ISA.xml` / `capture-scale.inc` 64-bit Valhall v9 machine code) + `mali_shader_compiler.c` (DXBC/DXIL -> Valhall v9 compiler).
- **Zero `vulkan-1.dll` runtime dependency:** `mali_d3d10_exp.dll`, `mali_d3d11_exp.dll`, and `mali_d3d12_exp.dll` link exclusively against `KERNEL32.dll`, `GDI32.dll`, `ADVAPI32.dll`, `ntdll.dll`, and OS-inbox UCRT (`api-ms-win-crt-*`).

---

## 4. Recommended On-Device Bring-Up Order (When Tablet Is Connected)

1. Run `mali_7api_smoke.exe --api all` on the untouched production driver first to capture the baseline (D3D9 / OpenGL / OpenCL / Vulkan + GPU fault count = `0`).
2. Test experimental D3D10/D3D11/D3D12 DLLs via isolated registry/INF staging (never overwriting the known-good production INF without rollback) and check `d3d12core.dll` DDI negotiation log (`GetSupportedVersions` + `GetCaps` + `FillDDITable`).
3. Verify whether `D3D12_COMMAND_LIST_TYPE_COMPUTE` accepts Node 1 as `DXGK_ENGINE_TYPE_OTHER` or benefits from a 1-line KMD tweak to `DXGK_ENGINE_TYPE_COMPUTE` in `wddm/src/Adapter.c:749`.
4. Validate `0` GPU MMU/DATA_INVALID_FAULT interrupts after offscreen clear, triangle draw, and compute dispatch.
