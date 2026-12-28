/*
 * MT6789 WDDM resource and power lifecycle.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ntifs.h>
#include "mtk_wddm.h"
#include "MaliKmd.h"

#define MALI_PLATFORM_TAG 'PdwM'
#define MT6789_MALI_G57_GPU_ID 0x90930010u
#define MT6789_MALI_G57_SHADER_MASK 0x5u

/* r32p1 kbase GPU register map and TNAx r0p1 post-reset configuration. */
#define MALI_COHERENCY_ENABLE 0x304u
#define MALI_COHERENCY_NONE 0x1Fu
#define MALI_JM_CONFIG 0xF00u
#define MALI_SHADER_CONFIG 0xF04u
#define MALI_L2_MMU_CONFIG 0xF0Cu
#define MALI_L2_MMU_CONFIG_LIMIT_MASK 0x0003FF80u
#define MALI_JM_IDVS_GROUP_SIZE_DEFAULT (0xFu << 16)
#define MALI_SC_VAR_ALGORITHM (1u << 29)
/* Stock MT6789 gpufreq_mt6789.c (__gpufreq_set_timestamp):
 * MFG_TIMESTAMP (MFG_TOP + 0x130): bit[0]=enable, bit[1]=SoC 26 MHz timer. */
#define MALI_MFG_TIMESTAMP_OFS 0x130u
#define MALI_MFG_TIMESTAMP_SOC 0x00000003u

static NTSTATUS
MaliSetGpuConfigBits(PMALI_KMD_DEVICE hardware, ULONG offset, ULONG bits)
{
    ULONG before, after;
    NTSTATUS status = MaliHwReadReg(hardware, MTK_REGION_GPU, offset, &before);
    if (!NT_SUCCESS(status))
        return status;
    if (before == MAXULONG)
        return STATUS_DEVICE_HARDWARE_ERROR;

    status = MaliHwWriteReg(hardware, MTK_REGION_GPU, offset, before | bits);
    if (!NT_SUCCESS(status))
        return status;
    status = MaliHwReadReg(hardware, MTK_REGION_GPU, offset, &after);
    if (!NT_SUCCESS(status))
        return status;
    return after == (before | bits) ? STATUS_SUCCESS : STATUS_DEVICE_HARDWARE_ERROR;
}

NTSTATUS
MaliWddmApplyPostResetConfig(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    /* kbase sets COHERENCY_ENABLE = COHERENCY_NONE (0x1F), clears L2_MMU_CONFIG
     * read/write limit fields [17:7], enables the varying algorithm for
     * TTRX_2968_TTRX_3162, and keeps the default IDVS group size on MT6789. */
    ULONG value = 0;
    NTSTATUS status = MaliHwWriteReg(adapter->Hardware, MTK_REGION_GPU,
                                     MALI_COHERENCY_ENABLE, MALI_COHERENCY_NONE);
    if (!NT_SUCCESS(status))
        return status;
    status = MaliHwReadReg(adapter->Hardware, MTK_REGION_GPU, MALI_COHERENCY_ENABLE, &value);
    if (!NT_SUCCESS(status) || value == MAXULONG)
        return NT_SUCCESS(status) ? STATUS_DEVICE_HARDWARE_ERROR : status;

    status = MaliHwReadReg(adapter->Hardware, MTK_REGION_GPU, MALI_L2_MMU_CONFIG, &value);
    if (!NT_SUCCESS(status) || value == MAXULONG)
        return NT_SUCCESS(status) ? STATUS_DEVICE_HARDWARE_ERROR : status;
    value &= ~MALI_L2_MMU_CONFIG_LIMIT_MASK;
    status = MaliHwWriteReg(adapter->Hardware, MTK_REGION_GPU, MALI_L2_MMU_CONFIG, value);
    if (!NT_SUCCESS(status))
        return status;
    status = MaliHwReadReg(adapter->Hardware, MTK_REGION_GPU, MALI_L2_MMU_CONFIG, &value);
    if (!NT_SUCCESS(status) || value == MAXULONG || (value & MALI_L2_MMU_CONFIG_LIMIT_MASK))
        return NT_SUCCESS(status) ? STATUS_DEVICE_HARDWARE_ERROR : status;

    status = MaliSetGpuConfigBits(adapter->Hardware, MALI_SHADER_CONFIG,
                                  MALI_SC_VAR_ALGORITHM);
    if (!NT_SUCCESS(status))
        return status;
    status = MaliSetGpuConfigBits(adapter->Hardware, MALI_JM_CONFIG,
                                  MALI_JM_IDVS_GROUP_SIZE_DEFAULT);
    if (!NT_SUCCESS(status))
        return status;

    /* Enable MT6789 MFG_TOP 26 MHz SoC timestamp feed + Mali Valhall JM
     * CYCLE_COUNT_START so GPU_TIMESTAMP_HI/LO (0x09C/0x098) ticks for
     * DxgkDdiCalibrateGpuClock and direct OpenGL ARB_timer_query. Non-fatal. */
    if (adapter->Hardware->Soc &&
        adapter->Hardware->Soc->SocId == MALI_SOC_MT6789 &&
        adapter->Hardware->Base[MTK_REGION_MFG_TOP]) {
        (VOID)MaliHwWriteReg(adapter->Hardware, MTK_REGION_MFG_TOP,
                             MALI_MFG_TIMESTAMP_OFS, MALI_MFG_TIMESTAMP_SOC);
    }
    (VOID)MaliHwWriteReg(adapter->Hardware, MTK_REGION_GPU,
                         MALI_GPU_COMMAND, MALI_GPU_COMMAND_CYCLE_COUNT_START);
    return STATUS_SUCCESS;
}

static NTSTATUS
MaliCheckLegacyBroker(void)
{
    const GUID interfaceId = MALI_KMD_DEVICE_INTERFACE_GUID;
    PWSTR interfaces = NULL;
    NTSTATUS status = IoGetDeviceInterfaces(&interfaceId, NULL, 0, &interfaces);

    if (NT_SUCCESS(status) && interfaces && *interfaces)
        status = STATUS_DEVICE_BUSY;
    if (interfaces)
        ExFreePool(interfaces);
    return status;
}

NTSTATUS
MaliWddmPlatformInitialize(MTK_WDDM_DEVICE_EXTENSION *adapter,
                          const DXGKRNL_INTERFACE *dxgk,
                          PHYSICAL_ADDRESS registers, ULONG length)
{
    PMALI_KMD_DEVICE hardware;
    PVOID gpu = NULL;
    NTSTATUS status;

    if (adapter->Hardware || !dxgk->DxgkCbMapMemory || !dxgk->DxgkCbUnmapMemory ||
        !dxgk->DxgkCbSynchronizeExecution || !dxgk->DxgkCbNotifyInterrupt ||
        !dxgk->DxgkCbQueueDpc || !dxgk->DxgkCbNotifyDpc)
        return STATUS_INVALID_DEVICE_STATE;

    status = MaliCheckLegacyBroker();
    if (!NT_SUCCESS(status))
        return status;

    hardware = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*hardware), MALI_PLATFORM_TAG);
    if (!hardware)
        return STATUS_INSUFFICIENT_RESOURCES;
    hardware->Soc = MtkGpuGetSocDescByName("MT6789");

    status = dxgk->DxgkCbMapMemory(dxgk->DeviceHandle, registers, length, FALSE,
                                  FALSE, MmNonCached, &gpu);
    if (NT_SUCCESS(status)) {
        status = MaliHwInitializeMappedGpu(hardware, gpu, length);
        if (NT_SUCCESS(status)) {
            adapter->Hardware = hardware;
            adapter->DxgkInterface = *dxgk;
            return STATUS_SUCCESS;
        }
        dxgk->DxgkCbUnmapMemory(dxgk->DeviceHandle, gpu);
    }

    ExFreePoolWithTag(hardware, MALI_PLATFORM_TAG);
    return status;
}

NTSTATUS
MaliWddmPlatformPowerUp(MTK_WDDM_DEVICE_EXTENSION *adapter, BOOLEAN bindEngine)
{
    PMALI_KMD_DEVICE hardware = adapter->Hardware;
    MALI_KMD_PWR_STATUS power;
    NTSTATUS status;
    ULONG slots = 0;
    ULONG ready = 0;

    if (!hardware)
        return STATUS_INVALID_DEVICE_STATE;
    if (bindEngine && adapter->Engine.Registers)
        return STATUS_SUCCESS;
    if (adapter->PowerSequenceStarted)
        return STATUS_INVALID_DEVICE_STATE;

    status = MaliCheckLegacyBroker();
    if (!NT_SUCCESS(status))
        return status;

    MaliHwGetPwrStatus(hardware, &power);
    if (!power.MfgMaskExpected || power.RawPwrStatus == MAXULONG ||
        power.RawPwrStatus2nd == MAXULONG ||
        ((power.RawPwrStatus | power.RawPwrStatus2nd) & power.MfgMaskExpected))
        return STATUS_DEVICE_BUSY;

    adapter->PowerSequenceStarted = TRUE;
    status = MaliHwPowerOn(hardware);
    if (!NT_SUCCESS(status))
        return status;

    MaliHwReadReg(hardware, MTK_REGION_GPU, MALI_JS_PRESENT, &slots);
    MaliHwReadReg(hardware, MTK_REGION_GPU, hardware->Soc->ShaderReadyOfs, &ready);
    if (hardware->GpuIdRegister != MT6789_MALI_G57_GPU_ID ||
        hardware->ShaderPresent != MT6789_MALI_G57_SHADER_MASK || ready != MT6789_MALI_G57_SHADER_MASK ||
        (slots & 3u) != 3u || (slots & ~7u))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    MaliHwWriteReg(hardware, MTK_REGION_GPU, MALI_GPU_IRQ_MASK, 0);
    MaliHwWriteReg(hardware, MTK_REGION_GPU, MALI_JOB_IRQ_MASK, 0);
    MaliHwWriteReg(hardware, MTK_REGION_GPU, MALI_MMU_IRQ_MASK, 0);
    if (bindEngine) {
        status = MaliWddmApplyPostResetConfig(adapter);
        if (!NT_SUCCESS(status))
            return status;

        adapter->GpuId = hardware->GpuIdRegister;
        adapter->ShaderPresent = hardware->ShaderPresent;
        if (!adapter->GpuFeatures.Version) {
            MALI_WDDM_GPU_FEATURES features = {MALI_WDDM_FEATURES_MAGIC, MALI_WDDM_FEATURES_VERSION, {0}};
            for (UINT i = 0; i < MALI_WDDM_FEATURE_COUNT; ++i) {
                ULONG value;
                status = MaliHwReadReg(hardware, MTK_REGION_GPU, MaliWddmFeatureOffsets[i], &value);
                if (!NT_SUCCESS(status)) {
                    features.Version = 0;
                    break;
                }
                features.Values[i] = value;
            }
            adapter->GpuFeatures = features;
        }
        adapter->Engine.LoadedRoot = 0;
        RtlZeroMemory(adapter->Engine.JobChainFlag, sizeof(adapter->Engine.JobChainFlag));
        InterlockedExchange(&adapter->Engine.State, MaliEngineIdle);
        InterlockedExchangePointer((PVOID volatile *)&adapter->Engine.Registers,
                                   hardware->Base[MTK_REGION_GPU]);
    }
    return STATUS_SUCCESS;
}

static BOOLEAN
MaliDetachInterrupts(PVOID context)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = context;
    PMALI_KMD_DEVICE hardware = adapter->Hardware;
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
    MaliLoadInvalidate(&adapter->Engine.Load);
#endif

    MaliHwWriteReg(hardware, MTK_REGION_GPU, MALI_GPU_IRQ_MASK, 0);
    MaliHwWriteReg(hardware, MTK_REGION_GPU, MALI_JOB_IRQ_MASK, 0);
    MaliHwWriteReg(hardware, MTK_REGION_GPU, MALI_MMU_IRQ_MASK, 0);
    InterlockedExchangePointer((PVOID volatile *)&adapter->Engine.Registers, NULL);
    return TRUE;
}

NTSTATUS
MaliWddmPlatformPowerDown(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    BOOLEAN detached = FALSE;
    NTSTATUS status;

    if (!adapter->PowerSequenceStarted)
        return STATUS_SUCCESS;

    if (adapter->Engine.Registers) {
        status = dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, MaliDetachInterrupts,
                                                  adapter, 0, &detached);
        if (!NT_SUCCESS(status) || !detached)
            return NT_SUCCESS(status) ? STATUS_IO_DEVICE_ERROR : status;
    }

    status = MaliHwPowerOffOwnedGpu(adapter->Hardware);
    if (NT_SUCCESS(status)) {
        adapter->PowerSequenceStarted = FALSE;
        adapter->Engine.LoadedRoot = 0;
        RtlZeroMemory(adapter->Engine.JobChainFlag, sizeof(adapter->Engine.JobChainFlag));
    }
    return status;
}

NTSTATUS
MaliWddmPlatformRelease(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    PMALI_KMD_DEVICE hardware = adapter->Hardware;
    DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    PVOID gpu;
    NTSTATUS status;

    if (!hardware)
        return STATUS_SUCCESS;

    status = MaliWddmPlatformPowerDown(adapter);
    if (!NT_SUCCESS(status))
        return status;

    gpu = hardware->Base[MTK_REGION_GPU];
    MaliHwCleanup(hardware);
    dxgk->DxgkCbUnmapMemory(dxgk->DeviceHandle, gpu);
    ExFreePoolWithTag(hardware, MALI_PLATFORM_TAG);
    adapter->Hardware = NULL;
    RtlZeroMemory(dxgk, sizeof(*dxgk));
    return STATUS_SUCCESS;
}

#ifdef MALI_WDDM_START_ONCE
NTSTATUS
MaliWddmConsumeStartLease(VOID)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    HANDLE key;
    NTSTATUS status;

#ifdef MALI_WDDM_COLD_DISPLAY_PROBE
    /* The RAM-only ACPI identity authorizes one hardware start per boot. */
    ULONG disposition;
    RtlInitUnicodeString(&name,
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\RennsProjectMaliColdConsumed");
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, NULL);
    status = ZwCreateKey(&key, KEY_QUERY_VALUE, &attributes, 0, NULL, REG_OPTION_VOLATILE, &disposition);
    if (!NT_SUCCESS(status))
        return status;
    ZwClose(key);
    return disposition == REG_CREATED_NEW_KEY ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
#else
    /* The bridge creates this key as volatile before a single bind. Consume
     * it before touching the GPU so a crash cannot cause a startup loop. */
    RtlInitUnicodeString(&name, MALI_WDDM_START_LEASE_PATH);
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, NULL);
    status = ZwOpenKey(&key, DELETE, &attributes);
    if (!NT_SUCCESS(status))
        return STATUS_DEVICE_NOT_READY;
    status = ZwDeleteKey(key);
    ZwClose(key);
    return status;
#endif
}

#endif

#ifdef MALI_WDDM_POWER_PROBE
NTSTATUS
MaliWddmPlatformProbe(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    UNICODE_STRING name;
    PMALI_KMD_DEVICE hardware = adapter->Hardware;
    MALI_KMD_PWR_STATUS power;
    ULONG result[12] = {0};
    HANDLE key;
    NTSTATUS status;

    MaliHwGetPwrStatus(hardware, &power);
    result[0] = power.RawPwrStatus;
    result[1] = power.RawPwrStatus2nd;
    result[2] = MaliWddmPlatformPowerUp(adapter, FALSE);
    result[3] = hardware->GpuIdRegister;
    result[4] = hardware->ShaderPresent;
    if (NT_SUCCESS((NTSTATUS)result[2])) {
        MaliHwReadReg(hardware, MTK_REGION_GPU, MALI_JS_PRESENT, &result[5]);
        MaliHwReadReg(hardware, MTK_REGION_GPU, hardware->Soc->ShaderReadyOfs, &result[6]);
    }
    MaliHwGetPwrStatus(hardware, &power);
    result[7] = power.RawPwrStatus;
    result[8] = power.RawPwrStatus2nd;
    result[9] = MaliWddmPlatformPowerDown(adapter);
    MaliHwGetPwrStatus(hardware, &power);
    result[10] = power.RawPwrStatus;
    result[11] = power.RawPwrStatus2nd;

    RtlInitUnicodeString(&name, L"MaliPowerProbe");
    status = IoOpenDeviceRegistryKey(adapter->PhysicalDeviceObject, PLUGPLAY_REGKEY_DRIVER,
                                     KEY_SET_VALUE, &key);
    if (NT_SUCCESS(status)) {
        status = ZwSetValueKey(key, &name, 0, REG_BINARY, result, sizeof(result));
        ZwClose(key);
    }
    if (!NT_SUCCESS((NTSTATUS)result[9]))
        return (NTSTATUS)result[9];
    return NT_SUCCESS((NTSTATUS)result[2]) ? status : (NTSTATUS)result[2];
}
#endif
