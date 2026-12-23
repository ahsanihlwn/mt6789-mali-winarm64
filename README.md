# ARM Mali-G57 MC2 (MediaTek MT6789) ALL-IN 6-API WDDM Driver for Windows 11 ARM64

This repo started out as a bare-metal MMIO bring-up experiment where display output and shaders were marked "out of scope." It went way past that.

Today this is a full **WDDM 2.9 display + 6-API 3D/compute driver (`0.2.146.56`)** running natively on Windows 11 ARM64 (tested on the itel VistaTab 30 Pro / MediaTek MT6789 / Mali-G57 MC2 Valhall `0x90930010`), replacing Microsoft Basic Display Adapter completely. Everything registers cleanly from a single DriverStore INF (`RennsProject_arm_mali.inf`) with **zero `System32` file patching** across **ARM64**, **x64**, and **32-bit x86 WoW64**.

![Task Manager GPU 0 - ARM Mali-G57 MC2](screenshots/taskmgr-gpu.png)

---

## What's actually working on hardware

- **Full WDDM 2.9 Display & 3D Miniport (`gpu/wddm/`, `gpu/display/`, `gpu/kmd/`)**
  - Direct hardware scanout over MT6789 `OVL0 -> RDMA0 -> DSI0` at native 60 Hz (no GOP fallback, zero ghost monitors).
  - Hardware `0° / 90° / 180° / 270°` rotation, multi-mode VidPN, PWM backlight control, and clean display-off / wake.
  - Multi-pair ISR command batching (`< 2 µs` hardware chaining inside the interrupt handler, up to 16 render pairs per submit) so DWM doesn't drown in kernel submit overhead.
  - **All 8/8 stock MT6789 GPU OPPs:** Safe `390–990 MHz @ 850 mV` boot default, plus opt-in stock **`1,100 MHz @ 900 mV`** rail control with automatic `78.0 °C` thermal fallback above `990 MHz`.
  - Real **LVTS die temperature** and LPDDR4X-4266 memory bandwidth telemetry exposed to Windows Task Manager and WDDM 2.4+ perf queries, plus companion PCIe telemetry view (`gpu/pcie-view/`).
  - **2×2 Bilinear Upright Landscape `MaliCapture`:** 95-instruction Valhall v9 compute scaler (`capture-scale.vasm`) with pre-DMA `KeFlushIoBuffers`, fault-fuse protection, and WDDM path-independent `Rotate270`, verified at `1920x1200` (1:1 bit-exact), `960x600`, and `1280x720` with zero dropped frames.
  - Windowed non-primary GPU-VA Present BitBlt with sRGB/BGRX support (`Memory.c`), fixing invisible Flutter/ANGLE windows (such as RustDesk).
  - Hardened early-boot rotation & `DxgkDdiPresent` safety (`0.2.146.56` KMD): locked handle-list lookup (`PresentTraceAllocations`) with `pAllocationInfo`-first probing (eliminating ARM64 PAN `0x3B` faults from unvalidated union reads), multi-page kernel-range validation + `RootMirrorLock` spinlock in `Adapter.c`, and non-threaded `IoAllocateIrp` + completion routine for `IRP_MN_QUERY_INTERFACE` in `DisplayPower.c`.

- **Global Native Direct3D 9 / D3D9Ex SM 3.0 & DirectDraw (`gpu/umd-d3d10/`)**
  - Native WDDM 2.1 D3D9/D3D9Ex user-mode driver (`OpenAdapter` in Slot `[0]`) across **ARM64, x64, and x86 WoW64** — zero `System32\d3d9.dll` modification.
  - Supports Vertex/Pixel Shader 3.0, full FFP VS (`TEXCOORD0..7`, `COLOR0..1`) and 2-stage FFP pixel shader cascade, StateBlocks, `DepthFill`, `GenerateMipSubLevels`, MRT `Clear`, VS samplers, instancing, FourCC formats (`NULL`/`INTZ`/`ATI1`/`ATI2`/`V8U8`), `8192x8192` textures, and full `D3DPOOL_SYSTEMMEM` transfers (`pSysMem` / `Blt` / `TexBlt` / `BufBlt`).
  - Spec-compliant WDDM `D3D9LockAsync`/`D3D9UnlockAsync`/`D3D9Rename`, scissored partial `Clear()` + viewport/scissor clipping (`pan_blitter.c`), and WDDM2 monitored-fence `Present` sync for single-buffered `D3DSWAPEFFECT_COPY` — unblocking apps hardcoded to `System32\d3d9.dll` (including unmodified `TLauncher 2.9382` / Java2D + JavaFX without flicker or tile overwrite) and passing `dxdiag` / 3-arch `MT_STRESS_STATEBLOCK_TEARDOWN`.

- **3-Arch Direct3D 10 / 11 Hardware Acceleration (`gpu/umd-d3d10/`, `gpu/umd-panfrost/`, `gpu/umd-runtime/`)**
  - Now ships for **ARM64, x64, and x86 WoW64** in the same package.
  - Powers the entire Windows 11 ARM64 desktop (DWM, Mica, Acrylic blur, rounded corners, multi-window compositing, WinUI 3 / Settings, Edge, Task Manager) smoothly with zero visual glitches, including the fix for the UWP Settings resize/minimize solid-blue lock and real fence-backed `D3D10DDI_QUERY_EVENT`.
  - Includes tile-buffer fast-clear, AFBC hardware lossless compression on internal render targets, zero-wait `MAP_WRITE_DISCARD`, permanent `bo_cache` mapping, async DXGI present/blt ordering, and a two-tier RAM + disk shader cache.

- **3-Arch Vulkan 1.3 (`PanVK` v9) — ARM64 + x64 + x86 WoW64 (`gpu/umd-panvk/`)**
  - Registers directly from DriverStore through `RennsProject_arm_mali.inf` (no manual DLL copying or environment variables needed).
  - Exposes **Vulkan 1.3.363** with **167 device extensions**, hardware **BC1/BC2/BC3** texture compression, `VK_KHR_swapchain`, `VK_KHR_swapchain_mutable_format`, dynamic rendering, timeline semaphores, sync2, buffer device address, and descriptor indexing.
  - Upgraded with **Zero-Copy DXGI Flip-Model WSI**, async `kbase` 16-pair ISR retirement, **Win32 Unified Disk Shader Cache** (`%LOCALAPPDATA%\RennsProject\ShaderCache`, `5.75×` warm shader speedup), DXVK loader deadlock fix, and VidMm heap trim (`393 -> 80 MiB`).
  - Works with **DXVK 2.6.2** (D3D11 FL 11_1 over Vulkan) on WoW64 x86, x64, and ARM64. 3D game optimization is still ongoing work — once gaming performance is where it should be, proper game benchmarks will follow.

- **Global OpenGL 4.6 Core & Compatibility Profile (`Mesa Zink` WGL ICD, `gpu/umd-zink/`)**
  - Registered globally from DriverStore for **x64 and x86 WoW64** on top of `PanVK` 1.3 (`GLSL 4.60`, compute SSBOs, WGL swapchain refcount fix, `zink_batch.c` null guard, hardware-accelerated OpenGL apps like VLC `--vout=glwin32`).

- **Global OpenCL 3.0 (`clvk` ICD + static `clspv`)**
  - Registered globally from DriverStore for **x64 and x86 WoW64** over `PanVK` 1.3, bundled with static `clspv.exe` (embedded `libclc` builtins) for full online OpenCL C -> SPIR-V kernel compilation.

- **`RMax` GPU Control & Game Compatibility Suite + `MaliControlSDK` (`gpu/tools/rmax/`, `gpu/wddm/tools/malicontrol/`)**
  - Native Rust WinUI 3 app (`rmax.exe`) backed by `MaliControl.dll` (`ARM64`/`x64`/`x86`, `KERNEL32.dll`-only) and `mali_ctrl_cli.exe`: live 6-API stack health status, DVFS & thermal control (`--oc`), native `MaliCapture` WIC PNG screenshots and Media Foundation H.264/HEVC `.mp4` + WASAPI AAC audio recording, Windows System-Managed Pagefile Guard, and 1-click per-game `DXVK 2.6.2` compatibility profiles.

### Honest hardware boundaries

- **Direct3D 12 (`vkd3d-proton`):** `vkd3d-proton` is supported in `RMax`'s per-game manager, but Valhall v9 JM hardware genuinely lacks hardware transform-feedback counters (`transformFeedbackQueries = false`, `transformFeedbackDraw = false`), so `vkd3d-proton` currently refuses `D3D12CreateDevice`. We expose truthful hardware caps rather than spoofing unsupported features.
- **MediaTek VENC/VDEC:** Hardware video encode/decode is a separate MediaTek SoC block outside Mali.

---

## Live hardware screenshots

### Windows 11 Desktop (DWM Hardware Accelerated + Mica)
![Windows 11 Desktop with Mica](screenshots/desktop-mica.png)

### Live GPU Telemetry, 6-API Status, DVFS & Vulkan 1.3 (`mali_gpu_info.exe`, `mali_ctrl_cli.exe`, `rmax.exe`)
![ARM Mali-G57 MC2 Live Telemetry, 6-API Status and Vulkan 1.3](screenshots/gpu-telemetry-vulkan.png)

---

## Repository layout

Everything inside `gpu/` is clean standalone driver source code (no stale bring-up notes or build artifacts):

```text
gpu/
├── wddm/              WDDM 2.9 miniport, ISR batching, DVFS, MaliCapture, MaliControl SDK
├── display/           MT6789 OVL0/RDMA0/DSI0/PWM0 display engine + host tests
├── kmd/               Mali Valhall MMU, job slot & power/L2 core layer
├── pcie-view/         Optional PCIe 3.0 x16 SoC telemetry view driver
├── umd-runtime/       WDDM KMT <-> DRM/kbase bridge (ARM64 + x64 + x86)
├── umd-d3d10/         Mesa Gallium D3D10/11 + Global WDDM 2.1 D3D9/D3D9Ex SM3.0 UMD
├── umd-panfrost/      Mesa Panfrost Valhall v9 patches, scissored Clear & Win32 shader cache
├── umd-panvk/         Mesa PanVK v9 Vulkan 1.3, DXGI Flip-Model WSI & disk cache
├── umd-zink/          Mesa Zink OpenGL 4.6 patches
├── tools/
│   ├── rmax/          Rust WinUI 3 GPU Control & Game Compatibility Suite
│   └── mali_gpu_info.c
└── RennsProject_arm_mali.inf
```

---

## Building the KMD & running host tests

Host unit tests and the standalone ARM64 WDDM miniport (`RennsProject_arm_mali.sys`) build directly with Clang + WDK:

```powershell
# Run display SoC host unit tests
powershell -ExecutionPolicy Bypass -File gpu\display\tools\build-disp-soc-test.ps1

# Build standalone ARM64 WDDM KMD
powershell -ExecutionPolicy Bypass -File gpu\wddm\tools\build-wddm.ps1 `
    -StartOnce -StartupTrace -StartupTraceEtwOnly `
    -DisplayControl -DirectDisplayControl -ColdDisplayProbe `
    -DisplayPowerClient -PagingCopy -PresentResidency -ClockLoadProbe -Mt6789Dvfs `
    -FileVersion 0.2.146.56
```

> **Note when updating on a live desktop:** Install the WDDM display driver deferred (`DiInstallDriverW` with deferred flag or Device Manager update) followed by a reboot. Live-restarting an active WDDM display miniport while DWM is running will bugcheck (`0x3B`).

## License

MIT (see [LICENSE](LICENSE)). Mesa Gallium / Panfrost / PanVK patches follow Mesa's MIT license.
