/* SPDX-License-Identifier: MIT
 * RennsProject ARM Mali-G57 MC2 Native Inspector (WDDM + DXGI + Vulkan 1.3 + PCIe View).
 * Pure Win32/ARM64 utility — zero external runtime dependencies beyond Windows inbox DLLs.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <dxgi1_4.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

/* Minimal D3DKMT structs (gdi32.dll) */
typedef struct { UINT hAdapter; LUID AdapterLuid; UINT NumOfSources; BOOL bPresentMoveRegionsPreferred; } KMT_ADAPTERINFO;
typedef struct { UINT NumAdapters; KMT_ADAPTERINFO Adapters[16]; } KMT_ENUMADAPTERS;
typedef struct { UINT hAdapter; } KMT_CLOSEADAPTER;
typedef struct { UINT hAdapter; UINT Type; void *pPrivateDriverData; UINT PrivateDriverDataSize; } KMT_QAI;
typedef struct { UINT hAdapter, hDevice, Type, Flags; void *pData; UINT Size, hContext; } KMT_ESC;
typedef struct { UINT NodeOrd, PhysIdx; UINT64 Freq, MaxFreq, MaxFreqOC; UINT Volt, VoltMax, VoltMaxOC; UINT64 Lat; } KMT_NODE_PERF;
typedef struct { UINT PhysIdx; UINT64 MemF, MaxMemF, MaxMemFOC, MemBw, PcieBw; UINT Fan, Pwr, Temp; BYTE Ov; } KMT_ADAPTER_PERF;
typedef struct { UINT PhysIdx; UINT64 MaxMemBw, MaxPcieBw; ULONG MaxFan, TempMax, TempWarn; } KMT_ADAPTER_PERF_CAPS;
typedef struct { UINT PhysIdx; WCHAR BiosVersion[32]; WCHAR GpuArchitecture[32]; } KMT_GPU_VERSION;

static unsigned PopCount32(uint32_t v)
{
    unsigned c = 0;
    while (v) { c += v & 1u; v >>= 1; }
    return c;
}

typedef LONG (WINAPI *PFN_EnumAdapters)(KMT_ENUMADAPTERS *);
typedef LONG (WINAPI *PFN_QAI)(KMT_QAI *);
typedef LONG (WINAPI *PFN_Esc)(KMT_ESC *);
typedef LONG (WINAPI *PFN_CloseAdapter)(KMT_CLOSEADAPTER *);

/* Minimal Vulkan 1.3 ABI types (dynamically loaded from vulkan-1.dll) */
typedef uint32_t VkFlags, VkBool32;
typedef int32_t VkResult;
typedef void *VkInstance, *VkPhysicalDevice;
typedef struct { uint32_t sType; const void *pNext; const char *pApplicationName; uint32_t appVer; const char *pEngineName; uint32_t engVer; uint32_t apiVersion; } VkApplicationInfo;
typedef struct { uint32_t sType; const void *pNext; VkFlags flags; const VkApplicationInfo *pApp; uint32_t nLayers; const char *const *ppLayers; uint32_t nExts; const char *const *ppExts; } VkInstanceCreateInfo;
typedef struct {
    uint32_t apiVersion, driverVersion, vendorID, deviceID, deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    uint32_t limitsRaw[128];
    uint32_t sparseRaw[16];
} VkPhysicalDevicePropertiesCompat;
typedef struct { uint32_t queueFlags, queueCount, timestampValidBits, gW, gH, gD; } VkQueueFamilyProperties;
typedef struct { char extensionName[256]; uint32_t specVersion; } VkExtensionProperties;
typedef struct { uint32_t memoryTypeCount; struct { uint32_t flags, heapIndex; } memoryTypes[32]; uint32_t memoryHeapCount; struct { uint64_t size; uint32_t flags; } memoryHeaps[16]; } VkPhysicalDeviceMemoryProperties;

typedef VkResult (__stdcall *PFN_vkCreateInstance)(const VkInstanceCreateInfo *, const void *, VkInstance *);
typedef void (__stdcall *PFN_vkDestroyInstance)(VkInstance, const void *);
typedef VkResult (__stdcall *PFN_vkEnumeratePhysicalDevices)(VkInstance, uint32_t *, VkPhysicalDevice *);
typedef void (__stdcall *PFN_vkGetPhysicalDeviceProperties)(VkPhysicalDevice, void *);
typedef void (__stdcall *PFN_vkGetPhysicalDeviceQueueFamilyProperties)(VkPhysicalDevice, uint32_t *, VkQueueFamilyProperties *);
typedef void (__stdcall *PFN_vkGetPhysicalDeviceMemoryProperties)(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties *);
typedef VkResult (__stdcall *PFN_vkEnumerateDeviceExtensionProperties)(VkPhysicalDevice, const char *, uint32_t *, VkExtensionProperties *);

static BOOL CALLBACK CountMonProc(HMONITOR m, HDC dc, LPRECT r, LPARAM p) { (void)m; (void)dc; (void)r; (*(int *)p)++; return TRUE; }

static void PrintDxgiAndWddm(void)
{
    printf("=== [1] WDDM / DXGI GPU & Live Telemetry ===\n");
    int monCount = 0;
    EnumDisplayMonitors(NULL, NULL, CountMonProc, (LPARAM)&monCount);
    printf("  Active Monitors      : %d (zero ghost monitor check)\n", monCount);

    HMODULE hDxgi = LoadLibraryA("dxgi.dll");
    if (hDxgi) {
        typedef HRESULT (WINAPI *PFN_CreateFactory1)(REFIID, void **);
        PFN_CreateFactory1 pCreate = (PFN_CreateFactory1)GetProcAddress(hDxgi, "CreateDXGIFactory1");
        static const GUID kIID_IDXGIFactory1 = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
        IDXGIFactory1 *fac = NULL;
        if (pCreate && SUCCEEDED(pCreate(&kIID_IDXGIFactory1, (void **)&fac)) && fac) {
            IDXGIAdapter1 *ad = NULL;
            for (UINT i = 0; fac->lpVtbl->EnumAdapters1(fac, i, &ad) != DXGI_ERROR_NOT_FOUND; ++i) {
                DXGI_ADAPTER_DESC1 d;
                if (SUCCEEDED(ad->lpVtbl->GetDesc1(ad, &d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                    printf("  DXGI Adapter [%u]     : %ls\n", i, d.Description);
                    printf("  Vendor / Device ID   : 0x%04X / 0x%04X (Subsys 0x%08X, Rev %u)\n",
                           d.VendorId, d.DeviceId, d.SubSysId, d.Revision);
                    printf("  UMA Memory           : DedicatedSys=%llu MiB, SharedSys=%llu MiB\n",
                           (unsigned long long)(d.DedicatedSystemMemory / (1024ULL * 1024ULL)),
                           (unsigned long long)(d.SharedSystemMemory / (1024ULL * 1024ULL)));
                }
                ad->lpVtbl->Release(ad);
            }
            fac->lpVtbl->Release(fac);
        }
        FreeLibrary(hDxgi);
    }

    HMODULE hGdi = GetModuleHandleA("gdi32.dll");
    if (!hGdi) hGdi = LoadLibraryA("gdi32.dll");
    if (hGdi) {
        PFN_EnumAdapters pEnum = (PFN_EnumAdapters)GetProcAddress(hGdi, "D3DKMTEnumAdapters");
        PFN_QAI pQai = (PFN_QAI)GetProcAddress(hGdi, "D3DKMTQueryAdapterInfo");
        PFN_Esc pEsc = (PFN_Esc)GetProcAddress(hGdi, "D3DKMTEscape");
        PFN_CloseAdapter pClose = (PFN_CloseAdapter)GetProcAddress(hGdi, "D3DKMTCloseAdapter");
        KMT_ENUMADAPTERS ea;
        memset(&ea, 0, sizeof(ea));
        if (pEnum && pQai && pEsc && pClose && pEnum(&ea) == 0) {
            for (UINT i = 0; i < ea.NumAdapters; ++i) {
                UINT h = ea.Adapters[i].hAdapter;
                uint32_t dv[8] = { 0x53465644u, 1u };
                KMT_ESC e = { h, 0, 0, 0, dv, sizeof(dv), 0 };
                if (pEsc(&e) == 0) {
                    uint32_t jb[24] = { 0x4A444947u, 1u };
                    KMT_ESC e2 = { h, 0, 0, 0, jb, sizeof(jb), 0 };
                    pEsc(&e2);
                    KMT_NODE_PERF np; memset(&np, 0, sizeof(np));
                    KMT_QAI q1 = { h, 61, &np, sizeof(np) };
                    pQai(&q1);
                    KMT_ADAPTER_PERF ap; memset(&ap, 0, sizeof(ap));
                    KMT_QAI q2 = { h, 62, &ap, sizeof(ap) };
                    pQai(&q2);
                    KMT_ADAPTER_PERF_CAPS ac; memset(&ac, 0, sizeof(ac));
                    KMT_QAI q3 = { h, 63, &ac, sizeof(ac) };
                    LONG rCaps = pQai(&q3);
                    KMT_GPU_VERSION gv; memset(&gv, 0, sizeof(gv));
                    KMT_QAI q4 = { h, 64, &gv, sizeof(gv) };
                    LONG rVer = pQai(&q4);
                    uint32_t feat[22]; memset(feat, 0, sizeof(feat));
                    feat[0] = 0x4657534du; /* MALI_WDDM_FEATURES_MAGIC */
                    feat[1] = 1u;
                    KMT_ESC eFeat = { h, 0, 0, 0, feat, sizeof(feat), 0 };
                    LONG rFeat = pEsc(&eFeat);

                    if (rVer == 0 && gv.GpuArchitecture[0]) {
                        printf("  WDDM GPU Arch / BIOS : %ls / %ls\n", gv.GpuArchitecture, gv.BiosVersion);
                    }
                    printf("  Live GPU Clock       : %llu MHz (Selected=%u MHz, Max=%llu MHz)\n",
                           (unsigned long long)(np.Freq / 1000000ULL), dv[5] / 1000000u,
                           (unsigned long long)(np.MaxFreq / 1000000ULL));
                    printf("  Live Rail Voltage    : %u mV (Max=%u mV)\n", np.Volt, np.VoltMax);
                    if (ap.MemF || ap.MaxMemF) {
                        printf("  Memory Clock (WDDM)  : %llu MHz (Max=%llu MHz, %.0f MT/s LPDDR4X)\n",
                               (unsigned long long)(ap.MemF / 1000000ULL),
                               (unsigned long long)(ap.MaxMemF / 1000000ULL),
                               (ap.MaxMemF / 1000000.0) * 2.0);
                    }
                    if (rCaps == 0) {
                        printf("  Memory BW / Thermal  : Peak=%.2f GB/s (Warn=%.1f C, Max=%.1f C)\n",
                               ac.MaxMemBw / 1e9, ac.TempWarn / 10.0, ac.TempMax / 10.0);
                    }
                    printf("  Live Die Temp (LVTS) : %.1f C\n", ap.Temp / 10.0);
                    if (rFeat == 0) {
                        uint32_t gpuId = feat[2 + 0];
                        uint32_t l2Feat = feat[2 + 1];
                        uint32_t mmuFeat = feat[2 + 5];
                        uint32_t tex0 = feat[2 + 10];
                        uint32_t shMask = feat[2 + 14];
                        uint32_t l2Mask = feat[2 + 16];
                        unsigned shCores = PopCount32(shMask);
                        unsigned l2Slices = PopCount32(l2Mask);
                        unsigned l2SliceKiB = (1u << ((l2Feat >> 16) & 0xFFu)) / 1024u;
                        unsigned l2BusBits = 1u << ((l2Feat >> 24) & 0xFu);
                        printf("  Mali Silicon (MMIO)  : GPU_ID=0x%08X ShaderCores=%u (mask=0x%X)\n",
                               gpuId, shCores, shMask);
                        printf("  Cache / MMU (MMIO)   : L2=%u KiB (%u slice x %u KiB, %u-bit bus) VA=%u-bit PA=%u-bit\n",
                               l2Slices * l2SliceKiB, l2Slices, l2SliceKiB, l2BusBits,
                               mmuFeat & 0xFFu, (mmuFeat >> 8) & 0xFFu);
                        printf("  HW Tex Comp (MMIO)   : TEXTURE_FEATURES_0=0x%08X (BC1=%u BC2=%u BC3=%u ETC2=%u ASTC=%u AFBC=%u)\n",
                               tex0,
                               (tex0 >> 7) & 1u, (tex0 >> 8) & 1u, (tex0 >> 9) & 1u,
                               (tex0 >> 1) & 1u, (tex0 >> 22) & 1u, (tex0 >> 25) & 1u);
                    }
                    printf("  DVFS State           : Armed=%u Faulted=%u Ups=%u Downs=%u\n", dv[2], dv[3], dv[6], dv[7]);
                    printf("  HW Job Counters      : Completed=%u Faults=%u Resets=%u\n", jb[3], jb[4], jb[6]);
                }
                KMT_CLOSEADAPTER c = { h };
                pClose(&c);
            }
        }
    }
}

static int ContainsW(const WCHAR *hay, const WCHAR *ndl)
{
    for (; *hay; ++hay) {
        const WCHAR *h = hay, *n = ndl;
        while (*h && *n && *h == *n) { ++h; ++n; }
        if (!*n) return 1;
    }
    return 0;
}

static void PrintPciView(void)
{
    printf("\n=== [2] PCIe Telemetry View (Bandwidth-Matched SoC Bridge) ===\n");
    HDEVINFO set = SetupDiGetClassDevsW(NULL, L"PCI", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) {
        printf("  PCI enumerator not present.\n");
        return;
    }
    SP_DEVINFO_DATA d;
    d.cbSize = sizeof(d);
    int found = 0;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &d); ++i) {
        WCHAR id[256] = {0}, desc[256] = {0}, loc[256] = {0};
        SetupDiGetDeviceInstanceIdW(set, &d, id, 256, NULL);
        if (!ContainsW(id, L"VEN_13B5")) continue;
        found++;
        SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_DEVICEDESC, NULL, (PBYTE)desc, sizeof(desc), NULL);
        SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_LOCATION_INFORMATION, NULL, (PBYTE)loc, sizeof(loc), NULL);
        printf("  Instance ID          : %ls\n", id);
        printf("  Device Description   : %ls\n", desc);
        printf("  Location             : %ls\n", loc);
        /* Query DEVPKEY_PciDevice_* ({3ab22e31-8264-4b4e-9af5-a8d2d8e33e62}, pid 9/10/11/12) */
        static const GUID kPciGuid = { 0x3ab22e31, 0x8264, 0x4b4e, { 0x9a, 0xf5, 0xa8, 0xd2, 0xd8, 0xe3, 0x3e, 0x62 } };
        DEVPROPKEY kSpd = { kPciGuid, 9 }, kWid = { kPciGuid, 10 }, kMaxSpd = { kPciGuid, 11 }, kMaxWid = { kPciGuid, 12 };
        DEVPROPTYPE t = 0;
        UINT32 spd = 0, wid = 0, mspd = 0, mwid = 0;
        SetupDiGetDevicePropertyW(set, &d, &kSpd, &t, (PBYTE)&spd, sizeof(spd), NULL, 0);
        SetupDiGetDevicePropertyW(set, &d, &kWid, &t, (PBYTE)&wid, sizeof(wid), NULL, 0);
        SetupDiGetDevicePropertyW(set, &d, &kMaxSpd, &t, (PBYTE)&mspd, sizeof(mspd), NULL, 0);
        SetupDiGetDevicePropertyW(set, &d, &kMaxWid, &t, (PBYTE)&mwid, sizeof(mwid), NULL, 0);
        printf("  Bus Interface (View) : PCIe Gen %u.0 x%u (Max Gen %u.0 x%u) ~15.75 GB/s [MT6789 LPDDR4X 17.06 GB/s]\n",
               spd ? spd : 3u, wid ? wid : 16u, mspd ? mspd : 3u, mwid ? mwid : 16u);
        printf("  PCIe DEVPKEY Raw     : curSpd=%u curWid=%u maxSpd=%u maxWid=%u\n", spd, wid, mspd, mwid);
    }
    if (!found) printf("  No ARM Mali PCIe telemetry view installed.\n");
    SetupDiDestroyDeviceInfoList(set);
}

static int HasExt(const VkExtensionProperties *exts, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; ++i) if (strcmp(exts[i].extensionName, name) == 0) return 1;
    return 0;
}

static void PrintVulkan(void)
{
    printf("\n=== [3] Vulkan 1.3 (PanVK v9 via System vulkan-1.dll) ===\n");
    HMODULE hVk = LoadLibraryA("vulkan-1.dll");
    if (!hVk) { printf("  vulkan-1.dll not found.\n"); return; }
    PFN_vkCreateInstance pCreate = (PFN_vkCreateInstance)GetProcAddress(hVk, "vkCreateInstance");
    PFN_vkDestroyInstance pDestroy = (PFN_vkDestroyInstance)GetProcAddress(hVk, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices pEnum = (PFN_vkEnumeratePhysicalDevices)GetProcAddress(hVk, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties pProps = (PFN_vkGetPhysicalDeviceProperties)GetProcAddress(hVk, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties pQ = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)GetProcAddress(hVk, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkGetPhysicalDeviceMemoryProperties pMem = (PFN_vkGetPhysicalDeviceMemoryProperties)GetProcAddress(hVk, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkEnumerateDeviceExtensionProperties pExt = (PFN_vkEnumerateDeviceExtensionProperties)GetProcAddress(hVk, "vkEnumerateDeviceExtensionProperties");

    VkApplicationInfo ai = { 0, NULL, "MaliGpuInfo", 1, "RennsProject", 1, (1u << 22) | (3u << 12) };
    VkInstanceCreateInfo ci = { 1, NULL, 0, &ai, 0, NULL, 0, NULL };
    VkInstance inst = NULL;
    VkResult r = pCreate(&ci, NULL, &inst);
    if (r != 0 || !inst) { printf("  vkCreateInstance failed: %d\n", r); FreeLibrary(hVk); return; }

    uint32_t nDev = 0;
    pEnum(inst, &nDev, NULL);
    printf("  Vulkan Physical Devs : %u\n", nDev);
    if (nDev > 0 && nDev <= 8) {
        VkPhysicalDevice devs[8];
        pEnum(inst, &nDev, devs);
        for (uint32_t i = 0; i < nDev; ++i) {
            VkPhysicalDevicePropertiesCompat pr;
            memset(&pr, 0, sizeof(pr));
            pProps(devs[i], &pr);
            uint32_t maj = pr.apiVersion >> 22, min = (pr.apiVersion >> 12) & 0x3FFu, pat = pr.apiVersion & 0xFFFu;
            printf("  Device [%u]           : %s\n", i, pr.deviceName);
            printf("  Vulkan API Version   : %u.%u.%u (Vendor=0x%04X Device=0x%08X Type=%u)\n",
                   maj, min, pat, pr.vendorID, pr.deviceID, pr.deviceType);
            printf("  Max 2D Texture       : %u px\n", pr.limitsRaw[1]);

            uint32_t nQ = 0;
            pQ(devs[i], &nQ, NULL);
            if (nQ > 0 && nQ <= 8) {
                VkQueueFamilyProperties qf[8];
                pQ(devs[i], &nQ, qf);
                for (uint32_t q = 0; q < nQ; ++q) {
                    printf("  QueueFamily[%u]       : count=%u flags=0x%X (%s%s%s)\n", q, qf[q].queueCount, qf[q].queueFlags,
                           (qf[q].queueFlags & 1) ? "GFX " : "",
                           (qf[q].queueFlags & 2) ? "COMPUTE " : "",
                           (qf[q].queueFlags & 4) ? "TRANSFER" : "");
                }
            }
            VkPhysicalDeviceMemoryProperties mp;
            memset(&mp, 0, sizeof(mp));
            pMem(devs[i], &mp);
            for (uint32_t h = 0; h < mp.memoryHeapCount && h < 4; ++h) {
                printf("  MemoryHeap[%u]        : %llu MiB (flags=0x%X)\n", h,
                       (unsigned long long)(mp.memoryHeaps[h].size / (1024ULL * 1024ULL)), mp.memoryHeaps[h].flags);
            }
            uint32_t nExt = 0;
            pExt(devs[i], NULL, &nExt, NULL);
            VkExtensionProperties *exts = (VkExtensionProperties *)HeapAlloc(GetProcessHeap(), 0, nExt * sizeof(*exts));
            if (exts && pExt(devs[i], NULL, &nExt, exts) == 0) {
                printf("  Device Extensions    : %u total\n", nExt);
                printf("    VK_KHR_swapchain=%d dynamic_rendering=%d timeline_sem=%d sync2=%d bda=%d\n",
                       HasExt(exts, nExt, "VK_KHR_swapchain"),
                       HasExt(exts, nExt, "VK_KHR_dynamic_rendering"),
                       HasExt(exts, nExt, "VK_KHR_timeline_semaphore"),
                       HasExt(exts, nExt, "VK_KHR_synchronization2"),
                       HasExt(exts, nExt, "VK_KHR_buffer_device_address"));
                printf("    VK_EXT_extended_dynamic_state=%d descriptor_indexing=%d float16_int8=%d\n",
                       HasExt(exts, nExt, "VK_EXT_extended_dynamic_state"),
                       HasExt(exts, nExt, "VK_EXT_descriptor_indexing"),
                       HasExt(exts, nExt, "VK_KHR_shader_float16_int8"));
            }
            if (exts) HeapFree(GetProcessHeap(), 0, exts);
        }
    }
    pDestroy(inst, NULL);
    FreeLibrary(hVk);
}

int main(void)
{
    printf("RennsProject ARM Mali-G57 MC2 Inspector (ARM64 Native)\n");
    printf("======================================================\n");
    PrintDxgiAndWddm();
    PrintPciView();
    PrintVulkan();
    return 0;
}
