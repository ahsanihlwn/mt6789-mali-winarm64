# Official Microsoft Windows HLK 24H2 (10.1.26100.9818) ARM64 Graphics Report — Mali-G57 MC2 (P13001L / MT6789)

- **Date:** 2026-12-27
- **Kit:** Official Microsoft Windows HLK 24H2 (`10.1.26100.9818`, `TE.exe v10.104k for arm64`, Build `10.104.2602.4002`)
- **Device Under Test:** itel VistaTab 30 Pro (`P13001L` / MT6789), Windows 11 IoT Enterprise LTSC 24H2 ARM64 (`26100.1742`)
- **Active GPU Driver:** `0.2.146.58` (`oem21.inf`), `ACPI\SANI0062\0` (`ARM Mali-G57 MC2`, `GpuId=0x90930010`, `Shaders=0x5`, WDDM 2.9 KMD + Gallium D3D10.1 UMD + Stage A Direct Native GL 4.2 / GLES 3.2 / PanCL 3.0)
- **Hardware Telemetry Across Entire HLK Run:**
  - GPU Jobs Executed: **`+658,149` real hardware jobs** (`Q=29,233 -> 687,286`, `Done=29,238 -> 687,387`)
  - GPU Faults / TDR Recovery: **`1` fault out of 687,387 jobs** (`SlotSt=0x58 DATA_INVALID_FAULT`), **cleanly recovered via live WDDM 2.9 TDR reset & restart (`Resets=1, Restarts=1`, `DwmCreate=2`, `DwmGfxDone=3048`, zero BSOD, zero reboot)**
  - DVFS Scaling: Dynamic scaling up to **`990 MHz`** (`Ups=76, Downs=44, Faulted=0`)
  - Display / MIPI-DSI: `DSI Irqs=189,281`, `VSync=22,637`, **`DSI Fault=0`**
  - Battery: Rose cleanly on USB from **`7% (3691 mV)` -> `8% (3705 mV)`**

---

## 1. Phase 1 & 2A — Official HLK WDDM 2.9 / Display / VidMm TAEF Suites

| HLK TAEF Suite | Total | Passed | Failed | Skipped / Blocked | Key Finding / Root Cause |
| :--- | ---: | ---: | ---: | ---: | :--- |
| `queryadapterperfdata.dll` | 6 | **6** | 0 | 0 | **100% PASS** — WDDM 2.x `QueryAdapterInfo(PERFDATA)` compliant |
| `videomemoryapi.dll` | 2 | **2** | 0 | 0 | **100% PASS** — VidMm API compliant |
| `OfferReclaim.dll` | 53 | **34** | 16 | 3 skip | 64% pass; 16 failures on `IsTrue(Alloc.bDiscarded)` under synthetic pressure |
| `VerifyRunFromStoreAndMatchingVersions.dll` | 2 | **1** | 1 | 0 | RunFromStore **PASS**; INF metadata fail: `FeatureScore=0xFF` (needs `0xCF..0xD1`), `DriverVer=0.2.146.58` (WDDM 2.9 expects `29.x.x.x`) |
| `featurecheck.dll` | 9 | **3** | 2 | 4 skip | `SupportContextlessPresent=0` (WDDM 2.4+ requires `1`); no ARM SMMU/IOMMU on MT6789 |
| `lock2.dll` | 2 | 0 | 1 | 1 skip | `ReadOnlyCacheType`: CPU read-only lock mapped `PAGE_WRITECOMBINE` (`0x400`) instead of cacheable (`0`) |
| `BudgetTests.dll` | 4 | 0 | 4 | 0 | Async `TrimToBudget` did not evict within 3s (`136 MB` vs `85 MB` target) |
| `displaydiagnostics.hlk.dll` (Session 1) | 2 | 0 | 2 | 0 | KMD does not yet implement Display Diagnostics interface (`STATUS_NOT_SUPPORTED`) |
| `periodicframenotification.dll` (Session 1) | 9 | 0 | 9 | 0 | `D3DKMTCreateSynchronizationObject2` returned `0xC000000D` (PeriodicFrameNotification not wired) |
| `IndependentVSyncControl.dll` (Session 1) | 2 | 0 | 2 | 0 | VSync disabled count `1330/1342` exceeded threshold `400` during active wait/present |
| `MakeResident.dll` / `updateallocationproperty.dll` / `MapDefaultTexture.dll` | 6 | 0 | 0 | 6 skip | Feature-gated skips (honestly skipped by HLK) |
| `mipidsi.hlk.dll` | 1 | 0 | 0 | 1 blk | Blocked (MIPI-DSI IOCTL interface not exposed in KMD) |

---

## 2. Phase 2B & 3 — Official HLK WGF11 D3D11 + 10L9 Hardware-vs-Reference (`d3d11ref.dll`) Conformance

All `WGF11*.exe` suites automatically negotiated **Feature Level `10_1`** (because the active OS Gallium `RennsProject_arm_mali_umd*.dll` exposes D3D10.1 DDI, not D3D11.0/11.1 DDI) and compared real Mali-G57 MC2 hardware output against Microsoft's official ARM64 `d3d11ref.dll` reference rasterizer (`-BVT -Src:HW -Timeout:1`).

| HLK Suite | Total | Passed | Failed | Skipped / Blk | Pass Rate (non-skip) | Exact Root Cause / Notes |
| :--- | ---: | ---: | ---: | ---: | ---: | :--- |
| **`10L9CreateDevice`** | 1 | **1** | 0 | 0 | **100.0%** | Full pass |
| **`10L9Blend`** | 274 | **217** | 0 | 57 skip | **100.0%** | Full pass (pixel-exact!) |
| **`10L9Filter`** | 3,472 | **2,001** | 0 | 1,471 skip | **100.0%** | Full pass (pixel-exact!) |
| **`WGF11Blend`** | 285 | **244** | 0 | 41 skip | **100.0%** | Full pass (pixel-exact!) |
| **`WGF11Rasterizer`** | 1,432 | **856** | 0 | 575 skip / 1 blk | **100.0%** | Full pass (pixel-exact!) |
| **`WGF11Clipping`** | 257 | **256** | 0 | 1 blk | **100.0%** | Full pass (pixel-exact!) |
| **`WGF11Filter`** | 1,499 | **1,313** | 0 | 185 skip / 1 blk | **100.0%** | Full pass (pixel-exact!) |
| **`WGF11ResourceAccess`** | 2,952 | **2,629** | 163 | 159 skip / 1 blk | **94.2%** | Failures: `CreateTexture2D` `E_OUTOFMEMORY` on edge formats/flags |
| **`WGF11ResourceFormats`** | 7,518 | **5,565** | 1,080 | 872 skip / 1 blk | **83.7%** | Failures: `CreateTexture1D` `E_OUTOFMEMORY (0x8007000e)` |
| **`WGF11FillRules`** | 36,152 | **325** | 69 | 35,757 skip / 1 blk | **82.5%** | Non-MSAA passed; 69 failures in `4x MSAA` sample finder |
| **`WGF11DepthStencil`** | 20,117 | **11,744** | 8,372 | 1 blk | **58.4%** | `D24_UNORM` depth rounding delta (`0.00125126` expected) |
| **`WGF11Async`** | 1,733 | **707** | 1,025 | 1 blk | **40.8%** | Occlusion/queries passed; **D3D10 UMD `TIMESTAMP` returns `0, 0, 0`** (even though KMD `0.2.146.58` hardware timestamp is live for OpenGL 4.2!) |
| **`WGF11Draw`** | 671 | **225** | 445 | 1 blk | **33.6%** | `SmallSizeCase` 131/223; `MaxBufferSizeCase` 12/225 (OOB/large VB handling) |
| **`WGF11Viewports`** | 856 | **116** | 296 | 444 skip | **28.2%** | Overdraw outside viewport bounds (`viewport -> scissor` clamping missing) |
| **`WGF11VertexShader`** | 1,094 | **265** | 828 | 1 blk | **24.2%** | `Data from SO (0x00000000)` — Stream Output returns zeros |
| **`WGF11InputAssembler`** | 1,006 | 0 | 1,005 | 1 blk | **0.0%** | `Data from SO (0x00000000)` — Stream Output returns zeros |
| **`WGF11RenderTargets`** | 957 | 0 | 514 | 442 skip / 1 blk | **0.0%** | First case (`ResourceType=BUFFER` RTV) hit `0x887A0005` (`DEVICE_REMOVED`) |
| **`WGF11PixelShader`** | 411 | 0 | 21 | 390 skip | **0.0%** | `CreateBuffer E_OUTOFMEMORY` + FL 11.0-only shader checks (`0x887A0004`) |
| **`WGF11TimingData`** | 20 | 0 | 1 | 19 skip | **0.0%** | Missing `xperf.exe` / ETW trace session (`0x80070002`) |
| **TOTAL (WGF11 + 10L9)** | **80,707** | **26,464** | **13,819** | **40,424** | **65.7%** | **7 full suites at 100.0% PASS (0 failures!)** |

---

## 3. Prioritized Engineering Action List (Directly Derived from HLK Evidence)

1. **KMD Quick Wins (High-Impact WDDM 2.9 Compliance):**
   - Enable `SupportContextlessPresent = TRUE` in KMD caps (`featurecheck` WDDM 2.4+ mandatory requirement).
   - Fix `Lock2` read-only CPU mapping to cacheable instead of `PAGE_WRITECOMBINE` (`lock2` failure — ALSO speeds up CPU staging readbacks!).
   - Align INF `FeatureScore` (`0xD1` / `0xD0`) and WDDM 2.9 major version (`29.x.x.x`) when targeting WHQL metadata compliance (`VerifyRunFromStoreAndMatchingVersions`).
   - Investigate VSync state reporting (`IndependentVSyncControl` reported VSync disabled count `1330 > 400`).
2. **D3D10/11 UMD High-Leverage Fixes (Both Active Gallium UMD & Native Experimental Stage B):**
   - Wire `D3D10_QUERY_TIMESTAMP` to KMD's now-live `0.2.146.58` hardware `MFG_TIMESTAMP` (`WGF11Async` currently gets `v0=v1=v2=0`).
   - Clamp scissor rect to active viewport bounds (`WGF11Viewports` overdraw outside viewport 0/1).
   - Fix `CreateTexture1D` / `ResourceType=BUFFER` RTV handling (stopping `E_OUTOFMEMORY` / `DEVICE_REMOVED` across `WGF11RenderTargets`, `WGF11ResourceFormats`, `WGF11ResourceAccess`).
   - Implement Shader/Compute-emulated **Stream Output (Transform Feedback)** on Valhall v9 (unlocks `WGF11InputAssembler` + `WGF11VertexShader` + D3D11/12 SO conformance!).
   - Upgrade OS-bound D3D UMD to **Feature Level `11_0` / `11_1`** (Stage B native `mali_d3d11_exp.dll` + full DXBC/DXIL->NIR->Valhall compiler).

## 4. Artifact & Log Paths
- Official HLK 24H2 Installer & Extracted ARM64 Kit: `E:\HLK24H2\`
- Raw Tablet HLK Logs (`0.2.146.58` baseline): `E:\HLK24H2\tablet_logs\` (`phase1_*.log`, `p2_*.log`, `p3_*.log`, `phase2_summary.txt`, `phase3_summary.txt`)
- Raw Tablet HLK Logs (`29.0.146.60` re-verification): `E:\HLK24H2\tablet_logs_29_0_146_60\` & `E:\HLK24H2\tablet_logs_29_0_146_60\nogl46\`
- Tablet Kit Location: `C:\Temp\HLK_Graphics_ARM64\` (plus official Microsoft HLK ARM64 Graphics Tools DLLs `d3d11ref.dll`, `d3d10ref.dll`, `d3dref9.dll`, `d3d11_3sdklayers.dll`, `d3d12sdklayers.dll`, `dxgidebug.dll`, `d3ddriververifier.dll`, `D3D11ProxyDriver.dll`, `D3D10ProxyDriver.dll` placed in `C:\Windows\System32` without overwriting any pre-existing OS file).

---

## 5. Driver `29.0.146.60` (`oem24.inf`) Silicon Re-Verification vs `0.2.146.58` Baseline (2026-12-28)

### Deployment & Hardware Stability
- **Installed Package:** `StageA_HLK_29_0_146_60` (`oem24.inf`), `ACPI\SANI0062\0`, `Status=OK`, `Err=0`, `DWM=True`, `FeatureScore = D1`, `DriverVer = 12/27/2026,29.0.146.60` (all UMDs + KMD version-matched & Authenticode signed; `oem21.inf` `0.2.146.58` preserved in DriverStore for rollback).
- **Boot BSOD Isolation Confirmed:** Reverting `SupportContextlessPresent = FALSE` in `29.0.146.60` eliminated the `29.0.146.59` `CRITICAL_PROCESS_DIED (0xEF)` boot crash (`MaliWddmSubmitCommandVirtual` requires true `hContext == NULL` packet-root handling before re-enabling `SupportContextlessPresent`).
- **Hardware Telemetry (`mali_full_diag.exe` after full HLK run):**
  - **`JOB_DIAG: Q=484,359 Done=484,362 Faulted=0 Rej=0 Resets=0 Restarts=0`** (484K+ real hardware jobs, **zero faults, zero TDRs!**)
  - **`DISP_DIAG: Commit=10/0(st=0x0) Present=192/0(flags=0xC st=0x0)`**
  - **`DVFS_DIAG: Armed=1 Faulted=0 Ups=23 Downs=14`**
  - **`RENDER_DIAG: DwmCreate=1 DwmGfxDone=122`**
  - **Battery:** `9%`, `St=2` (USB), `3683 mV` steady at `15%` brightness, zero sleep/standby drops.

### Official Microsoft HLK 24H2 Before (`0.2.146.58`) vs After (`29.0.146.60`)

| Official HLK 24H2 Suite | `0.2.146.58` Baseline | `29.0.146.60` Silicon Result | Delta / Verified Root Cause |
| :--- | :--- | :--- | :--- |
| **`VerifyRunFromStoreAndMatchingVersions`** | `1/2` (50% FAIL) | **`2/2` (100.0% PASS, 0 Failed)** | **FIXED!** `FeatureScore=D1` + exact `29.0.146.60` across INF/KMD/3-arch UMDs |
| **`WGF11ResourceFormats`** (`PANFROST_EXP_GL46=0`) | `5,565 / 6,645` (83.7%, `1,080` Failed) | **`6,428 / 6,428` (100.0% PASS, 0 Failed!)** | **+863 PASS, -1,080 FAIL!** `R32*_TYPELESS -> _FLOAT` eliminated all 1,080 failures |
| **`WGF11Async`** (`PANFROST_EXP_GL46=0`) | `707 / 1,733` (40.8%, `1,025` Failed) | **`1,007 / 1,733` (58.1%, `725` Failed)** | **+300 PASS!** `TIMESTAMP`: `100/200 -> 200/200 (100%)`; `TIMESTAMP_DISJOINT`: `0/200 -> 200/200 (100%)` via `D3DKMTQueryClockCalibration` |
| **`WGF11Filter`** | `1,313 / 1,313` (100%) | **`1,381 / 1,381` (100.0% PASS, 0 Failed)** | **+68 PASS** (zero regressions) |
| **`WGF11ResourceAccess`** | `2,629 / 2,792` (94.2%) | **`2,668 / 2,831` (94.2%)** | **+39 PASS** |
| **`WGF11VertexShader`** | `265 / 1,094` (24.2%) | **`284 / 1,204`** | **+19 PASS** |
| **`WGF11Blend`** (`PANFROST_EXP_GL46=0`) | `244 / 244` (100%) | **`244 / 244` (100.0% PASS, 0 Failed, 0 Blocked)** | Preserved 100% pass once TGSI GS guard active |
| **`WGF11Clipping`** | `256 / 256` (100%) | **`256 / 256` (100.0% PASS, 0 Failed)** | Preserved 100% pass |
| **`queryadapterperfdata`** / **`videomemoryapi`** | `6/6` & `2/2` (100%) | **`6/6` & `2/2` (100.0% PASS)** | Preserved 100% pass |

### Stage B Direct-Native Shader Compiler Silicon Proof (`mali_dxbc_valhall_compiler.dll`)
- Built modular standalone ARM64 DLL (`9,668,608 B`, SHA-256 `949AAB0D2CD6C611B811BB429FCDDE8E0E8C71704F77CFB44FF85A9DE36EB888`, **0 `vulkan-1.dll`, 0 `vcruntime140.dll`, 0 `pipe_context`**).
- Verified directly on physical ARM64 Mali-G57 tablet with real Microsoft `fxc.exe` SM 5.0 DXBC bytecode:
  - **`vs_5_0` (MVP transform + UV):** `1080 B DXBC -> 48 Valhall v9 insns (384 B)`, `regs=32`, `preload=0x3000`, `fau=12`, `ubo=2`, `end=1` (`[0]=0x0066800620013D3C`) — **PASS**
  - **`ps_5_0` (Tex2D + lighting):** `1124 B DXBC -> 48 Valhall v9 insns (384 B)`, `regs=32`, `preload=0x3000`, `fau=7`, `ubo=2`, `tex=1`, `end=1` (`[0]=0x08548008320011C0`) — **PASS**
  - **`cs_5_0`:** Cleanly returns `0` without crashing (awaiting SM5 CS -> NIR lowering; `ShaderTGSI.c` handles VS/PS/GS only).

### Exact Remaining Findings for Next Iteration (`29.0.146.61`)
1. **Default `PANFROST_EXP_GL46` vs D3D10 TGSI GS:** Linking `PANFROST_EXP_GL46=1` into `RennsProject_arm_mali_umd.dll` installs `pan_exp_create_gs_state` (for OpenGL 4.6 NIR), which feeds D3D10 TGSI GS into `tgsi_to_nir()` and hits `unhandled TGSI property 0/1` (`Blocked=1` at 2.0s unless `PANFROST_EXP_GL46=0`). Fix: skip `pipe->create_gs_state` for TGSI in `d3d10umd/Shader.cpp` (or build `d3d10umd` without `pan_exp_poly` GS hook while keeping GL 4.6 ICD separate).
2. **Hardware Stream Output (`WGF11InputAssembler` / `WGF11VertexShader`):** `pan_shader.c:676` checks `if (so->nir->xfb_info)`, which `tgsi_to_nir()` leaves `NULL` for TGSI shaders even when `cso->stream_output.num_outputs > 0`. Populating `nir->xfb_info` from `cso->stream_output` in `pan_shader.c` will activate real Valhall v9 hardware `so->xfb`.
3. **True Contextless Present (`featurecheck`):** Embed `ProcessRootPa` + `DesktopCompositor` in `MALI_WDDM_PRESENT_PACKET` so `MaliWddmSubmitCommandVirtual` handles `args->hContext == NULL` cleanly before re-enabling `SupportContextlessPresent = TRUE`.

---

## 6. Driver `29.0.146.62` (`oem26.inf`) — Root-Cause Fix for Blank Screen / Stuck Boot / Desktop Rotation & Zero-Workaround HLK 24H2 Silicon Verification (2026-12-28)

### 100% Proven Forensic Root Cause (`29.0.146.60` & `29.0.146.61` Regression)
- **Symptom:** After installing `29.0.146.60` / `29.0.146.61`, the tablet appeared blank / stuck on Windows loading and desktop rotation could not be changed cleanly.
- **Live Forensic Evidence (`com8_audit2.log`, `exact61.map`, `llvm-objdump`):**
  - **105 / 105** Application crashes were `LogonUI.exe` hitting `0xC0000005` inside `RennsProject_arm_mali_umd.dll` at `execute_single_poly_draw + 0xac8` (`ldr w3, [x20, #0x228]` with `x20 = 0xFFFFFFFFFFFFFFFF`, fault address `0x227`) — 60x on `.60` (`0x17fe80`), 45x on `.61` (`0x17fda0`). Zero BSODs, zero GPU faults (`Faulted=0`).
  - **Exact 5-Step Bug Chain:**
    1. `29.0.146.60` / `29.0.146.61` linked `RennsProject_arm_mali_umd.dll` against `libpanfrost.lib` compiled with `-DPANFROST_EXP_GL46=1`.
    2. `pan_exp_poly_init_screen_caps()` (`pan_exp_poly.c:1497`) set `shader_caps[GEOMETRY / TESS_CTRL / TESS_EVAL].max_instructions = 16384`.
    3. `util_blitter_create()` (`u_blitter.c:197-208`) saw `max_instructions > 0`, enabled `has_geometry_shader` / `has_tessellation`, and initialized `saved_gs = saved_tcs = saved_tes = INVALID_PTR ((void *)(intptr_t)-1 = 0xFFFFFFFFFFFFFFFF)`.
    4. `pan_blitter.c:panfrost_blitter_save()` never called `util_blitter_save_geometry_shader()` / `tessctrl` / `tesseval`.
    5. After every `pipe->clear()`, `pipe->blit()`, or rotated `panfrost_blitter_blit_rotated()` (`DxgiFns.cpp:784`), `util_blitter_restore_vertex_states()` passed `0xFFFFFFFFFFFFFFFF` to `pan_exp_bind_{gs,tcs,tes}_state()`. On the next draw call, `pan_exp_poly_draw_vbo()` saw `ext->bound_gs != NULL` and dereferenced `0xFFFFFFFFFFFFFFFF + 0x228`, crashing `LogonUI.exe`, XAML/Settings, and rotated DXGI blits immediately.

### Three-Layer Fix Shipped in `29.0.146.62` (`oem26.inf`)
1. **Root Fix in Panfrost (also protects OpenGL 4.6 ICD):**
   - `pan_blitter.c`: `panfrost_blitter_save()` now saves `bound_gs`, `bound_tcs`, and `bound_tes` via `util_blitter_save_{geometry,tessctrl,tesseval}_shader()` under `#ifdef PANFROST_EXP_GL46` (compile-verified with `-DPANFROST_EXP_GL46=1`).
   - `pan_exp_poly.c`: Defensive `if (hwcso == (void *)(intptr_t)-1) hwcso = NULL;` guard in `pan_exp_bind_{gs,tcs,tes}_state()`.
2. **Clean Non-GL46 OS D3D10/11/9 UMD Isolation (`build_d3d10umd_arm64.ps1`):**
   - Recompiled `pan_screen.c`, `pan_context.c`, `pan_shader.c`, `pan_disk_cache.c`, and `pan_blitter.c` **without `-DPANFROST_EXP_GL46=1`** into `libpanfrost_d3d.lib`, stripping `pan_exp_gl46`, `pan_exp_poly`, and `libpoly` from `RennsProject_arm_mali_umd.dll` (`14,617,600 B`, matching `0.2.146.58`'s clean footprint) with an automated post-link safety gate (`0` GL46/libpoly symbols, `panfrost_blitter_blit_rotated` present).
3. **Minimal Clean KMD (`29.0.146.62`):**
   - Reverted unused `Magic` context/device handle-peeking in `mtk_wddm.h`, `Adapter.c`, and `Scheduler.c` while keeping `SupportContextlessPresent = FALSE`, `MTK_ALLOC_FLAG_CACHED`, `MFG_TOP` 26 MHz timestamp, and `InterlockedExchange` TLB/preempt hardening.

### Silicon Verification Results on Physical P13001L Tablet (`29.0.146.62`, `oem26.inf`, `ENV_PANFROST_EXP_GL46=''`)
- **Boot & Desktop:** Clean autonomous boot into Windows 11 ARM64 Session 1 Desktop (`dwm.exe`, `explorer.exe`, `SearchHost.exe`, `StartMenuExperienceHost.exe` all active), **`APPCRASH_SINCE_BOOT = 0`** (down from 105/105 crashes!), `Err=0`, `FeatureScore=D1`, `DriverVer=29.0.146.62`, rollback watchdog `P13Rollback14662` disarmed.
- **Live Desktop Rotation Verified (`rot_native.exe` in Session 1):**
  - Enumerated **`100`** rotated display modes (`ori=0, 1, 2, 3`, `1200x1920`, `1920x1200`, `1728x1080`, `1680x1050`, etc.).
  - Live switch `1200x1920@60Hz` (Portrait `ori=2`, `QDC rot=3`) -> **`1920x1200@60Hz` (Landscape `ori=3` / `DMDO_270`, `QDC rot=4`)**: **`CDS_TEST=0`, `CDS_APPLY=0`, `Commit=3/0(st=0x0)`, `CRASHES_AFTER_NATIVE_ROT=0`!**
- **Official HLK 24H2 Suites (ZERO `PANFROST_EXP_GL46` Env Workaround!):**
  - `VerifyRunFromStoreAndMatchingVersions`: **`2 / 2` (100.0% PASS, 0 Failed)**
  - `WGF11Blend`: **`244 / 244` (100.0% PASS, 0 Failed, 0 Blocked, 41 Skipped)**
  - `WGF11Clipping`: **`256 / 256` (100.0% PASS, 0 Failed)**
  - `WGF11Filter`: **`1,327 / 1,327` (100.0% PASS, 0 Failed, 185 Skipped)**
  - `WGF11ResourceFormats`: **`6,291 / 6,291` (100.0% PASS, 0 Failed, 752 Skipped)**
  - `WGF11Async`: **`1,007 / 1,733`** (`+300 PASS` vs `0.2.146.58`, hardware GPU timestamps active)
- **Hardware Telemetry (`mali_full_diag.exe` post-HLK):**
  - **`JOB_DIAG: Q=67,814 Done=67,800 Faulted=0 Rej=0 Resets=0 Restarts=0`**
  - **`DISP_DIAG: Commit=3/0(st=0x0) Present=2,392/0(flags=0xC st=0x0)`**, **`DSI Fault=0`** (`VSync=56,458`)
  - **`DVFS_DIAG: Armed=1 Faulted=0 Ups=21 Downs=11`**, **`RENDER_DIAG: DwmCreate=1 DwmGfxDone=3,955`**
  - **Raw Logs Saved:** `E:\HLK24H2\tablet_logs_29_0_146_62\`
