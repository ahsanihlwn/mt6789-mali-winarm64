# ARM Mali-G57 MC2 (MT6789 / Helio G99) WDDM & Vulkan Driver for Windows 11 ARM64

This repo started out as a bare-metal MMIO bring-up experiment where display output and shaders were marked "out of scope." It went way past that.

Today this is a full **WDDM 2.9 display + 3D driver** running natively on Windows 11 ARM64 (tested on the itel VistaTab 30 Pro / MediaTek MT6789 / Mali-G57 MC2 Valhall `0x90930010`), replacing Microsoft Basic Display Adapter completely. The Windows 11 desktop runs smoothly at 60 Hz with full DWM hardware acceleration, Mica/Acrylic transparency, hardware display rotation, brightness control, live DVFS clock scaling, LVTS thermal telemetry in Task Manager, and working Vulkan 1.3 (`PanVK` v9) for both ARM64 and 32-bit x86 WoW64 apps.

![Task Manager GPU 0 - ARM Mali-G57 MC2](screenshots/taskmgr-gpu.png)

---

## What's actually working on hardware

- **Full WDDM 2.9 Display & 3D Miniport (`gpu/wddm/`, `gpu/display/`, `gpu/kmd/`)**
  - Direct hardware scanout over MT6789 `OVL0 -> RDMA0 -> DSI0` at native 60 Hz (no GOP fallback, zero ghost monitors).
  - Hardware `0° / 90° / 180° / 270°` rotation, multi-mode VidPN, PWM backlight control, and clean display-off / wake.
  - Multi-pair ISR command batching (`< 2 µs` hardware chaining inside the interrupt handler, up to 16 render pairs per submit) so DWM doesn't drown in kernel submit overhead.
  - Live **MT6789 MFG DVFS** (`390 MHz` idle up to `990 MHz @ 850 mV` under load) and real **LVTS die temperature** + LPDDR4X memory bandwidth telemetry exposed to Windows Task Manager and WDDM 2.4+ perf queries.
  - Companion PCIe telemetry view (`gpu/pcie-view/`) so tools that look for a PCIe-style device view can read bandwidth-matched SoC metrics cleanly.

- **Direct3D 10 / 11 Hardware Acceleration (`gpu/umd-d3d10/`, `gpu/umd-panfrost/`, `gpu/umd-runtime/`)**
  - Powers the entire Windows 11 ARM64 desktop (DWM, Mica, Acrylic blur, rounded corners, multi-window compositing, WinUI 3 / Settings, Edge, Task Manager) smoothly with zero visual glitches.
  - Supports both native **ARM64** and **32-bit x86 WoW64** applications out of the box via a single INF package.
  - Includes tile-buffer fast-clear, AFBC hardware lossless compression on internal render targets, zero-wait `MAP_WRITE_DISCARD`, permanent `bo_cache` mapping, async DXGI present/blt ordering, and a two-tier RAM + disk shader cache.

- **Vulkan 1.3 (`PanVK` v9) — Native ARM64 + WoW64 x86 (`gpu/umd-panvk/`)**
  - Registers directly from DriverStore through `RennsProject_arm_mali.inf` (no manual DLL copying or environment variables needed).
  - Exposes **Vulkan 1.3.363** with **167 device extensions**, hardware **BC1/BC2/BC3** texture compression, `VK_KHR_swapchain`, dynamic rendering, timeline semaphores, sync2, buffer device address, and descriptor indexing.
  - Works with **DXVK** (D3D9/10/11 over Vulkan) on WoW64 x86 and ARM64. 3D game optimization is still ongoing work — once gaming performance is where it should be, proper game benchmarks will follow.

---

## Live hardware screenshots

### Windows 11 Desktop (DWM Hardware Accelerated + Mica)
![Windows 11 Desktop with Mica](screenshots/desktop-mica.png)

### Live GPU Telemetry, DVFS, PCIe View & Vulkan 1.3 (`mali_gpu_info.exe`)
![ARM Mali-G57 MC2 Live Telemetry and Vulkan 1.3](screenshots/gpu-telemetry-vulkan.png)

---

## Repository layout

Everything inside `gpu/` is clean standalone driver source code (no stale bring-up notes or build artifacts):

```text
gpu/
├── wddm/              WDDM 2.9 miniport driver, ISR batching, DVFS, telemetry, build scripts
├── display/           MT6789 OVL0/RDMA0/DSI0/PWM0 display engine + host tests
├── kmd/               Mali Valhall MMU, job slot & power/L2 core layer
├── pcie-view/         Optional PCIe 3.0 x16 SoC telemetry view driver
├── umd-runtime/       WDDM KMT <-> DRM/kbase bridge (ARM64 + x86)
├── umd-d3d10/         Mesa Gallium D3D10/11 UMD frontend patches
├── umd-panfrost/      Mesa Panfrost Valhall v9 patches & Win32 shader cache
├── umd-panvk/         Mesa PanVK v9 Vulkan 1.3 patches (ARM64 + x86)
├── tools/             Native ARM64 GPU telemetry & Vulkan inspector (mali_gpu_info.c)
└── RennsProject_arm_mali.inf
```

---

## Building the KMD & running host tests

Host unit tests and the standalone ARM64 WDDM miniport (`MaliWddm.sys`) build directly with Clang + WDK:

```powershell
# Run display SoC host unit tests
powershell -ExecutionPolicy Bypass -File gpu\display\tools\build-disp-soc-test.ps1

# Build standalone ARM64 WDDM KMD
powershell -ExecutionPolicy Bypass -File gpu\wddm\tools\build-wddm.ps1 `
    -StartOnce -StartupTrace -StartupTraceEtwOnly `
    -DisplayControl -DirectDisplayControl -ColdDisplayProbe `
    -DisplayPowerClient -PagingCopy -PresentResidency -ClockLoadProbe -Mt6789Dvfs `
    -FileVersion 0.2.146.29
```

> **Note when updating on a live desktop:** Install the WDDM display driver deferred (`DiInstallDriverW` with deferred flag or Device Manager update) followed by a reboot. Live-restarting an active WDDM display miniport while DWM is running will bugcheck (`0x3B`).

## License

MIT (see [LICENSE](LICENSE)). Mesa Gallium / Panfrost / PanVK patches follow Mesa's MIT license.
