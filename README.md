# ARM Mali-G57 MC2 (MediaTek MT6789) WDDM Driver for Windows 11 ARM64

Full native **WDDM 2.9** display, 3D, and compute driver for **ARM Mali-G57 MC2 (MediaTek MT6789 / Helio G99)** on **Windows 11 ARM64**, maintained as part of the **[SAN UEFI I](https://ahsanihlwn.github.io/SAN_UEFI_Utility/)** (**SAN UEFI**, Generation **I** — by **RennsProject**) ecosystem.

Everything installs cleanly from a single DriverStore package (`RennsProject_arm_mali.inf`) with **zero `System32` patching** across **ARM64**, **x64**, and **32-bit x86 WoW64**.

**Full Native Direct3D (Non-DXVK):** Direct3D 9/9Ex, Direct3D 10/10.1, Direct3D 11 (working), and Direct3D 12 (in progress) target Mali-G57 Valhall v9 and the native WDDM kernel driver directly — **without DXVK or Vulkan translation layers**. ARM64 OpenGL, EGL/GLES 3.2, OpenCL 3.0, and Vulkan 1.3 likewise run natively on the GPU.

See [CHANGELOG.md](CHANGELOG.md) for version history.

![Task Manager GPU 0 - ARM Mali-G57 MC2](screenshots/taskmgr-gpu.png)

---

## Supported APIs

| API | Architectures | Backend | Status |
|---|---|---|---|
| **WDDM 2.9 Display & Power** | ARM64 (KMD) | Native `OVL0 -> RDMA0 -> DSI0` + Mali-G57 | **Working** |
| **Direct3D 10 / 10.1 / 11** | ARM64, x64, x86 | **Full Native (Non-DXVK)** | **Working** |
| **Direct3D 9 / D3D9Ex (SM 3.0)** | ARM64, x64, x86 | **Full Native (Non-DXVK)** | **Working** |
| **Vulkan 1.3** | ARM64, x64, x86 | **Native (`PanVK` v9)** | **Working** |
| **OpenGL & EGL 1.5 / GLES 3.2** | ARM64 (+ x86 WoW64) | **Direct Native (`Panfrost`)** | **Working** |
| **OpenCL 3.0** | ARM64 (+ x86 WoW64) | **Direct Native (`PanCL`)** | **Working** |
| **Direct3D 12** | ARM64, x64, x86 | **Native UMD (Non-vkd3d)** | **In Progress** |

---

## Key Features

- **Native Display Engine & Modern Standby (`S0ix`)**
  - Direct 60 Hz hardware scanout over MT6789 `OVL0 -> RDMA0 -> DSI0` (replaces Microsoft Basic Display Adapter completely).
  - Hardware `0° / 90° / 180° / 270°` rotation, multi-mode VidPN, PWM backlight control, and clean display-off / wake.
  - Full **Modern Standby (`S0ix`)** power management with automatic GPU clock downshift and idle parking when the display turns off.

- **Full Native Direct3D (Non-DXVK)**
  - **Direct3D 10 / 10.1 / 11:** Full hardware acceleration for the Windows 11 desktop (60 FPS DWM, Mica, Acrylic blur, rounded corners, WinUI 3, Settings, Task Manager, browsers) and 3D games (including Unity titles).
  - **Direct3D 9 / D3D9Ex:** Shader Model 3.0 and fixed-function acceleration for classic desktop apps and games directly on Mali hardware.
  - **Direct3D 12 (In Progress):** Native WDDM D3D12 UMD and standalone DXBC-to-Valhall v9 shader compiler targeting the WDDM KMD directly without vkd3d-proton.
  - **Performance & Power Features:** Multi-pair ISR hardware command batching (up to 16 render pairs per kernel submit), AFBC lossless internal compression, tile-buffer fast-clear, persistent RAM + disk shader cache, and **automatic background/occluded frame pacing** to lower CPU, GPU, and battery usage when windows are minimized or hidden behind other apps.

- **Direct Native OpenGL, EGL/GLES 3.2 & OpenCL 3.0**
  - **OpenGL & EGL 1.5 / GLES 3.2 (ARM64):** Runs directly on Mali-G57 via native Panfrost WGL/EGL without Zink, ANGLE, or Vulkan translation.
  - **OpenCL 3.0 (ARM64):** Native `PanCL` ICD compiling SPIR-V and online OpenCL C directly to Valhall v9 compute shaders with persistent disk caching (no clvk / no Vulkan).

- **Native Vulkan 1.3 (`PanVK` v9)**
  - Registers globally from DriverStore across ARM64, x64, and x86 WoW64.
  - Exposes Vulkan 1.3 with 167 device extensions, hardware BC1/BC2/BC3 texture compression, Zero-Copy DXGI Flip-Model WSI, dynamic rendering, timeline semaphores, and a unified disk shader cache.

- **DVFS, Telemetry, Capture & Control (`RMax` + `MaliControlSDK`)**
  - All 8 stock MT6789 GPU frequency steps: `390–990 MHz @ 850 mV` by default, plus opt-in `1,100 MHz @ 900 mV` with automatic thermal protection.
  - Real on-die temperature, GPU clock, memory bandwidth, and 26 MHz hardware GPU timestamps exposed to Windows Task Manager and WDDM perf queries.
  - **Hardware `MaliCapture`:** Valhall v9 bilinear compute scaler for upright landscape screenshots and video recording.
  - **`RMax` & `mali_ctrl_cli`:** Native WinUI 3 companion app and CLI for live telemetry, clock/thermal profiles, screenshots, and `.mp4` recording.

### Current Limitations

- **Direct3D 12:** Native D3D12 support is still under active bring-up; Direct3D 9/10/11 and Vulkan 1.3 are ready for daily desktop and gaming use.
- **Hardware Video Decode/Encode:** MediaTek VDEC/VENC is a separate SoC block outside the Mali GPU.

---

## Live Hardware Screenshots

### Windows 11 Desktop (Hardware-Accelerated DWM + Mica)
![Windows 11 Desktop with Mica](screenshots/desktop-mica.png)

### Live GPU Telemetry, DVFS & Vulkan 1.3 (`mali_gpu_info.exe`, `mali_ctrl_cli.exe`, `rmax.exe`)
![ARM Mali-G57 MC2 Live Telemetry and Vulkan 1.3](screenshots/gpu-telemetry-vulkan.png)

---

## Repository Layout

Clean standalone driver source code only (no prebuilt binaries or signing keys):

```text
gpu/
├── wddm/              WDDM 2.9 miniport, ISR batching, DVFS, Modern Standby, MaliCapture, MaliControl SDK
├── display/           MT6789 OVL0/RDMA0/DSI0/PWM0 display engine + host tests
├── kmd/               Mali Valhall v9 MMU, job slot & power/L2 core layer
├── pcie-view/         Optional PCIe telemetry view driver
├── umd-runtime/       WDDM KMT <-> DRM/kbase bridge (ARM64 + x64 + x86)
├── umd-d3d10/         Native Direct3D 9/9Ex + 10/10.1/11 UMD (non-DXVK) & 3-arch build scripts
├── umd-d3d12/         Native Direct3D 12 UMD (non-vkd3d), Valhall bridge & DXBC->Valhall compiler
├── umd-panfrost/      Panfrost Valhall v9 backend + native ARM64 WGL/EGL/GLES 3.2
├── umd-pancl/         Native ARM64 OpenCL 3.0 ICD (SPIR-V & OpenCL C -> Valhall v9)
├── umd-panvk/         Native Vulkan 1.3 (PanVK v9) ICD & DXGI Flip-Model WSI
├── umd-zink/          WoW64 OpenGL fallback patch
├── tools/
│   ├── rmax/          Rust WinUI 3 GPU Control Suite
│   └── mali_gpu_info.c
└── RennsProject_arm_mali.inf
```

---

## Building the KMD & Host Tests

```powershell
# Run display SoC host unit tests
powershell -ExecutionPolicy Bypass -File gpu\display\tools\build-disp-soc-test.ps1

# Build ARM64 WDDM KMD (RennsProject_arm_mali.sys)
powershell -ExecutionPolicy Bypass -File gpu\wddm\tools\build-wddm.ps1 `
    -StartOnce -StartupTrace -StartupTraceEtwOnly `
    -DisplayControl -DirectDisplayControl -ColdDisplayProbe `
    -DisplayPowerClient -PagingCopy -PresentResidency -ClockLoadProbe -Mt6789Dvfs `
    -FileVersion 29.0.146.68
```

> **Installing updates on a live desktop:** Install the WDDM display driver deferred (`DiInstallDriverW` with deferred flag or Device Manager update) followed by a reboot. Do not force-uninstall an active display driver while DWM is running.

## License

MIT (see [LICENSE](LICENSE)). Mesa Gallium / Panfrost / PanVK patches follow Mesa's MIT license.
