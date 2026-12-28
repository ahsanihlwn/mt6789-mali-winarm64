# ARM Mali-G57 MC2 (MediaTek MT6789) WDDM Driver for Windows 11 ARM64

This repo started out as a bare-metal MMIO bring-up experiment where display output and shaders were marked "out of scope." It went way past that.

Today this is a **full native WDDM 2.9 display + Direct3D (non-DXVK) + Vulkan + OpenGL/GLES + OpenCL driver (`29.0.146.67` live-verified, `29.0.146.68` staged)** running natively on Windows 11 ARM64 (tested on the itel VistaTab 30 Pro / MediaTek MT6789 / ARM Mali-G57 MC2 Valhall v9 `0x90930010`), replacing Microsoft Basic Display Adapter completely. Everything registers cleanly from a single DriverStore INF (`RennsProject_arm_mali.inf`) with **zero `System32` file patching** across **ARM64**, **x64**, and **32-bit x86 WoW64**.

**Key architectural milestone:** Direct3D (`D3D9/D3D9Ex`, `D3D10/10.1`, `D3D11`, and native `D3D12` UMD bring-up) runs **directly on Mali-G57 Valhall v9 and the native WDDM KMD — with zero DXVK and zero Vulkan translation overhead**. ARM64 OpenGL, EGL 1.5 / GLES 3.2, and OpenCL 3.0 likewise run **directly on Valhall v9** without Vulkan/Zink/clvk/ANGLE translation layers.

See [CHANGELOG.md](CHANGELOG.md) for the complete version-by-version history.

![Task Manager GPU 0 - ARM Mali-G57 MC2](screenshots/taskmgr-gpu.png)

---

## Architecture & Technologies Built

- **Full Native WDDM 2.9 Display & 3D Miniport (`gpu/wddm/`, `gpu/display/`, `gpu/kmd/`)**
  - Direct hardware scanout over MT6789 `OVL0 -> RDMA0 -> DSI0` at native 60 Hz (no GOP fallback, zero ghost monitors).
  - Hardware `0° / 90° / 180° / 270°` rotation, multi-mode VidPN, PWM backlight control, and full **Modern Standby (`S0ix`) `D0 <-> D3` display power & DVFS park** (`DisplayPower.c`, `Mt6789Dvfs.c`, verified across `>5 min` S0ix sleep/wake and physical power-button sleep/wake cycles).
  - Multi-pair ISR command batching (`< 2 µs` hardware chaining inside the interrupt handler, up to 16 render pairs per submit) + 8-pair idle kickoff in `mali_wddm_kmt.c`, cutting `D3DKMTSubmitCommand`/VidSch/DPC overhead across DWM and games.
  - Real **MT6789 26 MHz hardware `GPU_TIMESTAMP`** (`MFG_TOP` `0x13FBF130=0x3` + `CYCLE_COUNT_START`) for `D3DKMTQueryClockCalibration` / WDDM GPU timing.
  - **All 8/8 stock MT6789 GPU OPPs:** Safe `390–990 MHz @ 850 mV` boot default, plus opt-in stock **`1,100 MHz @ 900 mV`** rail control with automatic `78.0 °C` thermal fallback above `990 MHz`.
  - Real **LVTS die temperature** and LPDDR4X-4266 memory bandwidth telemetry exposed to Windows Task Manager and WDDM 2.4+ perf queries, plus companion PCIe telemetry view (`gpu/pcie-view/`).
  - **2×2 Bilinear Upright Landscape `MaliCapture`:** 95-instruction Valhall v9 compute scaler (`capture-scale.vasm`) with pre-DMA `KeFlushIoBuffers`, fault-fuse protection, and WDDM path-independent `Rotate270`, verified at `1920x1200`, `960x600`, and `1280x720` with zero dropped frames.
  - Hardened early-boot rotation & `DxgkDdiPresent` safety: locked handle-list lookup with `pAllocationInfo`-first probing, multi-page kernel-range validation + `RootMirrorLock` spinlock, and non-threaded `IoAllocateIrp` + completion routine in `DisplayPower.c`.

- **Full Native Direct3D 10 / 10.1 / 11 — Non-DXVK (`gpu/umd-d3d10/`, `gpu/umd-panfrost/`, `gpu/umd-runtime/`)**
  - Native 3-arch WDDM 2.x D3D10/10.1/11 UMD (**ARM64, x64, x86 WoW64**) compiled directly over Mesa Gallium + Panfrost Valhall v9 + native WDDM KMT (**zero DXVK, zero Vulkan translation**).
  - Powers the entire Windows 11 ARM64 desktop (DWM 60 FPS VSync, Mica, Acrylic blur, rounded corners, multi-window drag & palette composition, WinUI 3 / Settings, Task Manager, Edge, Store) with zero visual glitches or DWM crashes.
  - **DXBC Structured `SWITCH / CASE / DEFAULT / ENDSWITCH` Lowering (`ShaderTGSI.c`):** Lowers DXBC SM4.x/5.0 switch blocks to structured `BGNLOOP/UIF/ENDIF/BRK/ENDLOOP` (supporting grouped cases, `default` anywhere, fallthrough, nested switches, `break`/`breakc`/`return`, and outer-loop `continue`), validated by 6/6 real `fxc.exe` → `tgsi_to_nir` → `nir_validate_shader` host tests and **live-verified running Angry Birds 2 (`Unity 6000.3.27f2`, x64 UWP) with 0 crashes**.
  - **Automatic Background / Occluded App Frame Pacing (`DxgiFns.cpp`, `D3D9Umd.cpp`):** Dynamically paces unfocused/covered/minimized D3D9/10/11 windows (with UWP `ApplicationFrameWindow` detection, zero static `user32`/`dwmapi` imports, DWM/shell/headless exclusion, instant `<=25 ms` wake on focus switch, `MALI_BG_PACING=0` override).
  - Isolated non-GL46 OS D3D build (`build_d3d10umd_arm64.ps1`, `build_d3d10umd_x64_x86.py`) with static safety gates, tile-buffer fast-clear, AFBC internal render targets, zero-wait `MAP_WRITE_DISCARD`, permanent `bo_cache` mapping, async WDDM2 monitored-fence DXGI present/blt ordering, and two-tier RAM + disk shader cache.

- **Full Native Direct3D 9 / D3D9Ex SM 3.0 & DirectDraw — Non-DXVK (`gpu/umd-d3d10/`)**
  - Native WDDM 2.1 D3D9/D3D9Ex user-mode driver (`OpenAdapter` in Slot `[0]`) across **ARM64, x64, and x86 WoW64** directly over Panfrost Valhall v9 — zero `System32\d3d9.dll` modification and zero DXVK.
  - Supports Vertex/Pixel Shader 3.0, full FFP VS (`TEXCOORD0..7`, `COLOR0..1`) and 2-stage FFP pixel shader cascade, StateBlocks, `DepthFill`, `GenerateMipSubLevels`, MRT `Clear`, VS samplers, instancing, FourCC formats (`NULL`/`INTZ`/`ATI1`/`ATI2`/`V8U8`), `8192x8192` textures, `D3DPOOL_SYSTEMMEM` transfers, WDDM `D3D9LockAsync`/`D3D9UnlockAsync`/`D3D9Rename`, scissored partial `Clear()`, and WDDM2 monitored-fence `Present` sync.

- **Native Direct3D 12 UMD & DXBC-to-Valhall v9 Compiler (`gpu/umd-d3d12/`)**
  - Native 3-arch WDDM D3D12 UMD (`RennsProject_arm_mali_d3d12*.dll`) targeting `MALI_BRIDGE_BACKEND_WDDM_KMT` directly (**zero vkd3d-proton, zero Vulkan probe inside `OpenAdapter12`**), eliminating the `d3d12core` adapter-lock deadlock in Windows Task Manager (`Taskmgr.exe`) and WinUI apps.
  - Live-verified passing `OpenAdapter12`, `GetCaps`, and `FillDDITable` types `0..8` (including `D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES`). Full `CreateDevice` & command-list bring-up is continuing in the next D3D12 iteration.
  - Includes standalone native DXBC → NIR → Valhall v9 shader compiler (`dxbc-valhall-compiler/`) and modular WDDM KMT GPU bridge (`gpu-bridge/`).

- **Direct Native ARM64 OpenGL + EGL 1.5 / GLES 3.2 (`gpu/umd-panfrost/wgl-egl/`)**
  - Direct native ARM64 Panfrost WGL OpenGL ICD + native EGL 1.5 / GLES 3.2 libraries directly targeting Valhall v9 (**zero Zink, zero ANGLE, zero Vulkan**), while preserving clean WoW64 x86 OpenGL support (`gpu/umd-zink/`).

- **Direct Native ARM64 OpenCL 3.0 (`gpu/umd-pancl/`)**
  - Direct native ARM64 `PanCL` OpenCL 3.0 ICD (`RennsProject_arm_mali_cl.dll`): SPIR-V → NIR → Valhall v9 compute pipeline with online OpenCL C compiler and persistent disk cache (**zero clvk, zero Vulkan**).

- **Native 3-Arch Vulkan 1.3 (`gpu/umd-panvk/`)**
  - Native `PanVK` v9 Vulkan **1.3.363** ICD across **ARM64, x64, and x86 WoW64** registered directly from DriverStore (`167` device extensions, hardware BC1/BC2/BC3, Zero-Copy DXGI Flip-Model WSI, async 16-pair ISR retirement, Win32 Unified Disk Shader Cache, VidMm heap trim).

- **`RMax` GPU Control Suite & `MaliControlSDK` (`gpu/tools/rmax/`, `gpu/wddm/tools/malicontrol/`)**
  - Native Rust WinUI 3 app (`rmax.exe`) backed by `MaliControl.dll` (`ARM64`/`x64`/`x86`) and `mali_ctrl_cli.exe`: live telemetry, DVFS & thermal control (`--oc`), native `MaliCapture` PNG screenshots and `.mp4` + AAC recording, and Pagefile Guard.

### Honest hardware boundaries

- **Direct3D 12 (`CreateDevice`):** Native `RennsProject_arm_mali_d3d12*.dll` passes `OpenAdapter12`, `GetCaps`, and `FillDDITable` (types `0..8`) with zero Task Manager deadlock; `D3D12CreateDevice` currently returns `0x887A0020` pending remaining device/command-list DDI table completion. Valhall v9 JM hardware lacks hardware transform-feedback query counters (`transformFeedbackQueries = false`), so we report truthful hardware caps rather than spoofing unsupported features.
- **MediaTek VENC/VDEC:** Hardware video encode/decode is a separate MediaTek SoC block outside Mali; software CPU decoding (e.g. `msmpeg2vdec.dll`) is used until a dedicated VDEC driver exists.

---

## Live hardware screenshots

### Windows 11 Desktop (DWM Hardware Accelerated + Mica)
![Windows 11 Desktop with Mica](screenshots/desktop-mica.png)

### Live GPU Telemetry, API Status, DVFS & Vulkan 1.3 (`mali_gpu_info.exe`, `mali_ctrl_cli.exe`, `rmax.exe`)
![ARM Mali-G57 MC2 Live Telemetry and Vulkan 1.3](screenshots/gpu-telemetry-vulkan.png)

---

## Repository layout

Everything inside `gpu/` is clean standalone driver source code (no prebuilt binaries or signing keys):

```text
gpu/
├── wddm/              WDDM 2.9 miniport, ISR 16-pair batching, FHCTL DVFS, S0ix power, MaliCapture, MaliControl SDK
├── display/           MT6789 OVL0/RDMA0/DSI0/PWM0 display engine + host tests
├── kmd/               Mali Valhall v9 MMU/AS0, job slot & power/L2 core layer
├── pcie-view/         Optional PCIe 3.0 x16 SoC telemetry view driver
├── umd-runtime/       Native WDDM KMT <-> DRM/kbase bridge (ARM64 + x64 + x86) & GPU clock calibration
├── umd-d3d10/         Native Direct3D 9/9Ex + 10/10.1/11 UMD (non-DXVK), DXBC switch lowering, BG pacing & 3-arch build scripts
├── umd-d3d12/         Native Direct3D 12 UMD (non-vkd3d), Valhall GPU bridge, DXBC->Valhall compiler & host tests
├── umd-panfrost/      Panfrost Valhall v9 patches (non-GL46 D3D path + native ARM64 WGL/EGL/GLES 3.2)
├── umd-pancl/         Native ARM64 OpenCL 3.0 ICD (SPIR-V -> NIR -> Valhall v9 + online OpenCL C + disk cache)
├── umd-panvk/         Native Vulkan 1.3 (PanVK v9) ICD, DXGI Flip-Model WSI & disk cache
├── umd-zink/          Legacy WoW64 OpenGL fallback patch
├── tools/
│   ├── rmax/          Rust WinUI 3 GPU Control Suite
│   └── mali_gpu_info.c
└── RennsProject_arm_mali.inf
```

---

## Building the KMD & UMDs

```powershell
# Run display SoC host unit tests
powershell -ExecutionPolicy Bypass -File gpu\display\tools\build-disp-soc-test.ps1

# Build standalone ARM64 WDDM KMD (RennsProject_arm_mali.sys)
powershell -ExecutionPolicy Bypass -File gpu\wddm\tools\build-wddm.ps1 `
    -StartOnce -StartupTrace -StartupTraceEtwOnly `
    -DisplayControl -DirectDisplayControl -ColdDisplayProbe `
    -DisplayPowerClient -PagingCopy -PresentResidency -ClockLoadProbe -Mt6789Dvfs `
    -FileVersion 29.0.146.68
```

> **Note when updating on a live desktop:** Always install the WDDM display driver deferred (`DiInstallDriverW` with deferred flag `0x40` or Device Manager update) followed by a clean reboot. Never live-uninstall or hot-restart an active WDDM display miniport while DWM is running.

## License

MIT (see [LICENSE](LICENSE)). Mesa Gallium / Panfrost / PanVK patches follow Mesa's MIT license.
