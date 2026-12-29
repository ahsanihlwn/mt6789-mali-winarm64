# Changelog

All notable changes to the **ARM Mali-G57 MC2 (MediaTek MT6789) WDDM Driver for Windows 11 ARM64** (`RennsProject_arm_mali`) are documented in this file.

## [29.0.146.68] - 2026-12-30 *(Live Silicon Verified)*

### Performance & Power
- **Automatic Background / Occluded App Frame Pacing (`gpu/umd-d3d10/DxgiFns.cpp`, `D3D9Umd.cpp`):**
  - Added lightweight dynamic pacing in `_Present`, present `_Blt`, and `D3D9Present` for unfocused/covered/minimized apps (targeting ~15 FPS when partially visible in background and ~5 FPS when minimized, shell-cloaked, or fully covered behind another maximized window).
  - Detects both Win32 windows and UWP apps hosted inside `ApplicationFrameWindow`, excludes DWM/Shell/Taskmgr/headless processes, uses dynamic `GetModuleHandleA` resolution (zero new static DLL imports), wakes within `<= 25 ms` on foreground switch, and supports `MALI_BG_PACING=0` override.
- **Render-Pair Batching Optimization (`gpu/umd-runtime/mali_wddm_kmt.c`):**
  - Raised the idle-GPU mid-frame kickoff threshold from `2` pairs to `8` pairs (`MALI_WDDM_IDLE_BATCH` tunable, `1..16`), preventing 2-pair micro-flushes during 10–50 pass DWM and game frames while preserving immediate frame-end flush on `Present`/`Flush`.

### Packaging & Naming Cleanup
- Restored clean canonical naming across INF, catalog, Device Manager, and Task Manager:
  - `RennsProject_arm_mali.inf` / `RennsProject_arm_mali.cat`
  - `MaliWddmDesc = "ARM Mali-G57 MC2"`, `DiskName = "Mali WDDM Driver Disk"`
  - Clean native module names: `RennsProject_arm_mali_d3d12*.dll`, `RennsProject_arm_mali_cl.dll`, `RennsProject_arm_mali_dxbc.dll`.
- **Live tablet verification (`oem58.inf`):** `ARM Mali-G57 MC2` `29.0.146.68` active cleanly in Task Manager / Device Manager (`17/17` critical PnP devices `OK`, `0` DWM/GPU crashes, `Faults=0 Resets=0`, `990 MHz`, `49.7–50.3°C`, `Inf2Cat /os:10_GE_ARM64` 0E/0W, 0 `PANFROST_EXP_GL46` leakage in OS UMDs).

---

## [29.0.146.67] - 2026-12-29 *(Live Silicon Verified)*

### Fixed
- **Unity 6 / Angry Birds 2 (`0xC0000409`) Crash Fix — DXBC `SWITCH` Lowering (`gpu/umd-d3d10/ShaderTGSI.c`):**
  - Lowered `TGSI_OPCODE_SWITCH`, `CASE`, `DEFAULT`, and `ENDSWITCH` (the only 4 TGSI opcodes unhandled by Mesa `tgsi_to_nir.c`) into structured `BGNLOOP / UIF / ENDIF / BRK / ENDLOOP`, supporting grouped cases, `default` in any position, fallthrough, nested switches, `break`/`breakc`/`return`, and `continue` to enclosing loops.
  - Verified with 6/6 real `fxc.exe` SM4.1 `[forcecase]` shaders → `Shader_tgsi_translate` → `tgsi_to_nir_noscreen` → `nir_validate_shader` (`test_dxbc_switch.c`).
  - **Live tablet verification:** Angry Birds 2 (`Unity 6000.3.27f2`, x64 UWP) launches cleanly through `Game:Initialize`, login, and live 3D gameplay (`0` crashes, `0` GPU faults).
- **Task Manager (`Taskmgr.exe`) Deadlock Fix (`gpu/umd-d3d12/d3d12/src/d3d12_adapter.c`):**
  - Bound `OpenAdapter12` directly to `MALI_BRIDGE_BACKEND_WDDM_KMT` instead of probing `RennsProject_arm_mali_vk.dll` (`vkCreateInstance`) inside `d3d12core`'s adapter lock.
  - Implemented `D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES (8)` (`FillDDITable type=8` now returns `S_OK` on live Windows 11 ARM64).
  - **Live tablet verification:** `Taskmgr.exe` opens and runs smoothly natively with zero environment variable workarounds (`has_mali_vk=0`).

---

## [29.0.146.66] - 2026-12-28 *(Live Silicon Verified)*

### Added & Verified
- **Modern Standby (`S0ix`) GPU Display Power & DVFS Park (`gpu/wddm/src/Mt6789Dvfs.c`, `Driver.c`, `mali_load_policy.h`):**
  - Added `GUID_CONSOLE_DISPLAY_STATE` callback and `VidPnHidden` detection to immediately downshift GPU clocks to `390 MHz / 850 mV` and park the DVFS worker at `0 Hz` during display-off / Modern Standby.
  - Verified pre- and post-sleep (`>5 min` S0ix cycles + physical power-button sleep/wake): post-sleep Desktop VSync **`60.06 FPS`** (`p50=16.65 ms`, `0` DWM drops), Uncapped **`463.10 FPS`**, 12-window Drag & Palette **`59.09 FPS`** (`PASS_ZERO_GHOST`), 3D Game **`191.96 FPS` (720p) / `99.17 FPS` (1920×1200)**, `244,604` GPU jobs with `Faulted=0`, `Resets=0`.

---

## [29.0.146.60 – 29.0.146.62] - 2026-12-27 *(Live Silicon Verified)*

### Added & Fixed
- **Full Native Direct3D / Direct Native ARM64 OpenGL / Direct Native ARM64 OpenCL Stack (Non-DXVK / Non-Zink / Non-clvk):**
  - Shipped isolated non-GL46 3-arch Direct3D 9/10/11 UMDs (`RennsProject_arm_mali_umd*.dll`) directly over Panfrost Valhall v9 + native WDDM KMT.
  - Fixed `u_blitter` `INVALID_PTR` crash (`gpu/umd-panfrost/pan_blitter.c`), verified live hardware display rotation and Windows 11 24H2 HLK compatibility tests.
  - Added Direct Native ARM64 Panfrost OpenGL + EGL 1.5 / GLES 3.2 (`gpu/umd-panfrost/wgl-egl/`), Direct Native ARM64 `PanCL` OpenCL 3.0 ICD (`gpu/umd-pancl/`), standalone DXBC → Valhall v9 compiler (`gpu/umd-d3d12/dxbc-valhall-compiler/`), and modular native D3D12 UMD (`gpu/umd-d3d12/`).
- **Hardware 26 MHz `GPU_TIMESTAMP` (`gpu/kmd/src/MaliHw.c`, `gpu/wddm/src/Engine.c`):**
  - Mapped `MFG_TOP` (`0x13FBF130=0x3`) and enabled `CYCLE_COUNT_START` for real hardware GPU clock calibration (`D3DKMTQueryClockCalibration`).

---

## [0.2.146.55 – 0.2.146.56] - 2026-12-23 *(Live Silicon Verified)*

### Added & Fixed
- Hardened early-boot rotation & `DxgkDdiPresent` safety against ARM64 PAN `0x3B` faults (`Adapter.c`, `DisplayPower.c`).
- Global native WDDM 2.1 D3D9/D3D9Ex SM3.0 UMD (`D3D9LockAsync`/`D3D9Rename`, FFP, scissored `Clear()`), 2×2 Bilinear `MaliCapture` Valhall compute scaler, and `RMax` WinUI 3 control suite.
