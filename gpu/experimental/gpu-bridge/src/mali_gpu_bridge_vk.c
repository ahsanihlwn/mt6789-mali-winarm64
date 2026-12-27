/* SPDX-License-Identifier: MIT */
/*
 * mali_gpu_bridge_vk.c - Dynamic PanVK Vulkan 1.3 runtime bridge & probe.
 *
 * Loads either the DriverStore PanVK ICD (RennsProject_arm_mali_vk*.dll) or
 * System32\vulkan-1.dll dynamically (zero hard import dependency), probes
 * physical Mali-G57 MC2 capabilities, and exposes PanVK interop state for
 * experimental D3D10/D3D11/D3D12 shader/pipeline dispatch on top of WDDM KMT.
 */
#include "mali_gpu_bridge.h"
#include <stdlib.h>
#include <string.h>

/* Minimal Khronos ABI definitions needed for dynamic vkCreateInstance /
 * vkEnumeratePhysicalDevices / vkGetPhysicalDeviceProperties probing without
 * coupling the experimental build to external Vulkan-Headers. */
#ifndef VKAPI_ATTR
#define VKAPI_ATTR
#endif
#ifndef VKAPI_CALL
#define VKAPI_CALL __stdcall
#endif
#ifndef VKAPI_PTR
#define VKAPI_PTR VKAPI_CALL
#endif

typedef uint32_t VkFlags;
typedef uint32_t VkBool32;
typedef int32_t  VkResult;
typedef void    *VkInstance;
typedef void    *VkPhysicalDevice;
typedef void (VKAPI_PTR *PFN_vkVoidFunction)(void);

typedef struct MiniVkApplicationInfo {
    uint32_t    sType;
    const void *pNext;
    const char *pApplicationName;
    uint32_t    applicationVersion;
    const char *pEngineName;
    uint32_t    engineVersion;
    uint32_t    apiVersion;
} MiniVkApplicationInfo;

typedef struct MiniVkInstanceCreateInfo {
    uint32_t                     sType;
    const void                  *pNext;
    VkFlags                      flags;
    const MiniVkApplicationInfo *pApplicationInfo;
    uint32_t                     enabledLayerCount;
    const char *const           *ppEnabledLayerNames;
    uint32_t                     enabledExtensionCount;
    const char *const           *ppEnabledExtensionNames;
} MiniVkInstanceCreateInfo;

typedef struct MiniVkPhysicalDeviceProperties {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char     deviceName[256];
    uint8_t  pipelineCacheUUID[16];
    uint8_t  limits_and_sparse[1024]; /* generous padding for full VkPhysicalDeviceProperties */
} MiniVkPhysicalDeviceProperties;

typedef PFN_vkVoidFunction (VKAPI_PTR *PFN_vkGetInstanceProcAddr)(VkInstance, const char *);
typedef VkResult (VKAPI_PTR *PFN_vkCreateInstance)(const MiniVkInstanceCreateInfo *, const void *, VkInstance *);
typedef void     (VKAPI_PTR *PFN_vkDestroyInstance)(VkInstance, const void *);
typedef VkResult (VKAPI_PTR *PFN_vkEnumeratePhysicalDevices)(VkInstance, uint32_t *, VkPhysicalDevice *);
typedef void     (VKAPI_PTR *PFN_vkGetPhysicalDeviceProperties)(VkPhysicalDevice, MiniVkPhysicalDeviceProperties *);

static HMODULE LoadVulkanOrPanvkModule(void)
{
    static const wchar_t *kCandidates[] = {
#if defined(_M_ARM64)
        L"RennsProject_arm_mali_vk.dll",
#elif defined(_M_X64) || defined(_M_AMD64)
        L"RennsProject_arm_mali_vk_x64.dll",
#else
        L"RennsProject_arm_mali_vk_wow.dll",
#endif
        L"vulkan-1.dll"
    };
    for (size_t i = 0; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
        HMODULE mod = LoadLibraryW(kCandidates[i]);
        if (mod)
            return mod;
    }
    return NULL;
}

bool MaliPanvkProbeRuntime(uint32_t *out_api_version, char *out_device_name, size_t name_cap)
{
    if (out_api_version)
        *out_api_version = 0u;
    if (out_device_name && name_cap)
        out_device_name[0] = '\0';

    HMODULE mod = LoadVulkanOrPanvkModule();
    if (!mod)
        return false;

    PFN_vkGetInstanceProcAddr get_proc =
        (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(mod, "vk_icdGetInstanceProcAddr");
    if (!get_proc)
        get_proc = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(mod, "vkGetInstanceProcAddr");
    if (!get_proc) {
        FreeLibrary(mod);
        return false;
    }

    PFN_vkCreateInstance create_inst = (PFN_vkCreateInstance)get_proc(NULL, "vkCreateInstance");
    if (!create_inst) {
        FreeLibrary(mod);
        return false;
    }

    MiniVkApplicationInfo app = {0};
    app.sType = 0u; /* VK_STRUCTURE_TYPE_APPLICATION_INFO */
    app.pApplicationName = "RennsProjectExperimentalD3D";
    app.pEngineName = "MaliGpuBridge";
    app.apiVersion = (1u << 22) | (3u << 12); /* VK_API_VERSION_1_3 */

    MiniVkInstanceCreateInfo ici = {0};
    ici.sType = 1u; /* VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO */
    ici.pApplicationInfo = &app;

    VkInstance inst = NULL;
    if (create_inst(&ici, NULL, &inst) != 0 || !inst) {
        FreeLibrary(mod);
        return false;
    }

    PFN_vkDestroyInstance destroy_inst = (PFN_vkDestroyInstance)get_proc(inst, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices enum_devs =
        (PFN_vkEnumeratePhysicalDevices)get_proc(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties get_props =
        (PFN_vkGetPhysicalDeviceProperties)get_proc(inst, "vkGetPhysicalDeviceProperties");

    bool found = false;
    if (enum_devs && get_props) {
        uint32_t count = 8u;
        VkPhysicalDevice devs[8] = {0};
        if (enum_devs(inst, &count, devs) >= 0) {
            for (uint32_t i = 0; i < count && i < 8u; ++i) {
                MiniVkPhysicalDeviceProperties props;
                memset(&props, 0, sizeof(props));
                get_props(devs[i], &props);
                if (props.vendorID == 0x13B5u || strstr(props.deviceName, "Mali") != NULL) {
                    if (out_api_version)
                        *out_api_version = props.apiVersion;
                    if (out_device_name && name_cap) {
                        strncpy(out_device_name, props.deviceName, name_cap - 1u);
                        out_device_name[name_cap - 1u] = '\0';
                    }
                    found = true;
                    break;
                }
            }
        }
    }

    if (destroy_inst)
        destroy_inst(inst, NULL);
    FreeLibrary(mod);
    return found;
}

MaliGpuBridge *MaliGpuBridgeCreatePanvk(void)
{
    uint32_t vk_api = 0u;
    char dev_name[256] = {0};
    if (!MaliPanvkProbeRuntime(&vk_api, dev_name, sizeof(dev_name)))
        return NULL;

    /* PanVK executes over the exact same WDDM KMT Mali-G57 device transport;
     * attach the verified PanVK metadata onto the WDDM KMT bridge instance. */
    MaliGpuBridge *bridge = MaliGpuBridgeCreateWddmKmt();
    if (!bridge)
        return NULL;

    bridge->kind = MALI_BRIDGE_BACKEND_PANVK;
    bridge->props.panvk_available = 1u;
    bridge->props.panvk_api_version = vk_api;
    return bridge;
}
