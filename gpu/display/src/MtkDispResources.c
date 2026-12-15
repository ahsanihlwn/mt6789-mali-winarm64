/* Windows PnP ownership of the register windows used for MT6789 video flips.
 * SPDX-License-Identifier: MIT
 */
#include "mtk_disp_soc.h"
#include <windef.h>
#include <d3dkmddi.h>
#include <dispmprt.h>
#include <acpiioct.h>
#ifdef MALI_WDDM_MT6789_DVFS
#include "MtkFhctlMailbox.h"
#endif

static const UINT32 g_VideoRegions[] = {
    MTK_DISP_REGION_SYS_CONFIG,
    MTK_DISP_REGION_SMI_LARB0,
    MTK_DISP_REGION_OVL0,
    MTK_DISP_REGION_DSI0,
    MTK_DISP_REGION_IOMMU,
    MTK_DISP_REGION_GCE,
    MTK_DISP_REGION_SMI_LARB1,
    MTK_DISP_REGION_MDP_CONFIG,
    MTK_DISP_REGION_SMI_LARB2,
};

#define BASE_VIDEO_REGION_COUNT 6u

static NTSTATUS CollectVideoMemoryResources(
    const CM_PARTIAL_RESOURCE_LIST *List,
    const CM_PARTIAL_RESOURCE_DESCRIPTOR **Assigned, SIZE_T *Count)
{
    const MTK_DISP_SOC_DESC *soc = MtkDispGetSocDescByName("MT6789");
    if (!soc)
        return STATUS_NOT_SUPPORTED;

    for (ULONG i = 0; i < List->Count; ++i) {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *entry = &List->PartialDescriptors[i];
        if (entry->Type != CmResourceTypeMemory)
            continue;
        for (SIZE_T j = 0; j < ARRAYSIZE(g_VideoRegions); ++j) {
            const MTK_DISP_REGION *region = &soc->Regions[g_VideoRegions[j]];
            if (entry->u.Memory.Start.QuadPart != (LONGLONG)region->Base)
                continue;
            const USHORT access = entry->Flags & (CM_RESOURCE_MEMORY_READ_ONLY | CM_RESOURCE_MEMORY_WRITE_ONLY);
            const USHORT expected = j < BASE_VIDEO_REGION_COUNT ? 0 : CM_RESOURCE_MEMORY_READ_ONLY;
            if (Assigned[j] || entry->u.Memory.Length != region->Size || access != expected)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            Assigned[j] = entry;
            break;
        }
    }

    *Count = BASE_VIDEO_REGION_COUNT;
    for (SIZE_T i = BASE_VIDEO_REGION_COUNT; i < ARRAYSIZE(g_VideoRegions); ++i)
        if (Assigned[i])
            *Count = ARRAYSIZE(g_VideoRegions);
    for (SIZE_T i = 0; i < *Count; ++i)
        if (!Assigned[i])
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static UINT32 ReadResourceU32(const UCHAR *Value)
{
    return (UINT32)Value[0] | ((UINT32)Value[1] << 8) |
           ((UINT32)Value[2] << 16) | ((UINT32)Value[3] << 24);
}

/* Base profile has seven writable windows. Requester profile adds three
 * read-only windows. FHCTL profile adds the complete clock mailbox. Postdiv
 * profile also assigns MFGPLL CON1 to the adapter. All profiles have the
 * same six single-GSI records. */
static BOOLEAN MatchesDsiCrs(const UCHAR *Data, SIZE_T Length, SIZE_T VideoRegionCount)
{
    const UINT32 expectedGsi[] = {428, 429, 430, 431, 432, 333};
    const MTK_DISP_SOC_DESC *soc = MtkDispGetSocDescByName("MT6789");
    const UINT32 gpuRegionBit = 1u << ARRAYSIZE(g_VideoRegions);
    const UINT32 expectedMemory = gpuRegionBit | ((1u << VideoRegionCount) - 1u);
    UINT32 memorySeen = 0, interruptSeen = 0;
    SIZE_T offset = 0;
#ifdef MALI_WDDM_MT6789_DVFS
    static const struct {
        UINT32 Base;
        UINT32 Size;
        UCHAR Write;
    } mailbox[] = {
#define MAILBOX_ENTRY(Name, Base, Size, Write) {Base, Size, Write},
        MTK_FHCTL_RESOURCES(MAILBOX_ENTRY)
#undef MAILBOX_ENTRY
    };
    const UINT32 firstClockBit = ARRAYSIZE(g_VideoRegions) + 1u;
    const UINT32 clockBits = ((1u << ARRAYSIZE(mailbox)) - 1u) << firstClockBit;
    const UINT32 postdivBit = 1u << (firstClockBit + ARRAYSIZE(mailbox));
#endif
    if (!soc)
        return FALSE;

    while (Length - offset >= 3) {
        const UCHAR tag = Data[offset];
        const UINT32 bytes = Data[offset + 1] | ((UINT32)Data[offset + 2] << 8);
        offset += 3;
        if (bytes > Length - offset)
            return FALSE;
        const UCHAR *record = Data + offset;
        if (tag == 0x86 && bytes == 9) {
            const UINT32 base = ReadResourceU32(record + 1);
            const UINT32 size = ReadResourceU32(record + 5);
            UINT32 bit = base == 0x13000000u && size == 0x4000u && record[0] == 1 ? gpuRegionBit : 0;
            for (SIZE_T i = 0; i < ARRAYSIZE(g_VideoRegions); ++i) {
                const MTK_DISP_REGION *region = &soc->Regions[g_VideoRegions[i]];
                if (region->Base == base && region->Size == size && record[0] == (i < BASE_VIDEO_REGION_COUNT ? 1u : 0u))
                    bit = 1u << i;
            }
#ifdef MALI_WDDM_MT6789_DVFS
            if (!bit && VideoRegionCount == ARRAYSIZE(g_VideoRegions)) {
                if (base == MTK_MFG_POSTDIV_ADDRESS && size == MTK_MFG_POSTDIV_BYTES && record[0] == 1)
                    bit = postdivBit;
                for (SIZE_T i = 0; i < ARRAYSIZE(mailbox); ++i) {
                    if (mailbox[i].Base == base && mailbox[i].Size == size && mailbox[i].Write == record[0]) {
                        bit = 1u << (firstClockBit + i);
                        break;
                    }
                }
            }
#endif
            if (!bit || (memorySeen & bit))
                return FALSE;
            memorySeen |= bit;
        } else if (tag == 0x89 && bytes == 6 && record[0] == 1 && record[1] == 1) {
            /* Consumer, level, active high, exclusive, with one GSI. */
            const UINT32 gsi = ReadResourceU32(record + 2);
            UINT32 bit = 0;
            for (SIZE_T i = 0; i < ARRAYSIZE(expectedGsi); ++i)
                if (gsi == expectedGsi[i])
                    bit = 1u << i;
            if (!bit || (interruptSeen & bit))
                return FALSE;
            interruptSeen |= bit;
        } else {
            return FALSE;
        }
        offset += bytes;
    }

    BOOLEAN memoryMatches = memorySeen == expectedMemory;
#ifdef MALI_WDDM_MT6789_DVFS
    memoryMatches = memoryMatches || memorySeen == (expectedMemory | clockBits) ||
                    memorySeen == (expectedMemory | clockBits | postdivBit);
#endif
    return Length - offset == 2 && Data[offset] == 0x79 && Data[offset + 1] == 0 &&
           memoryMatches &&
           interruptSeen == ((1u << ARRAYSIZE(expectedGsi)) - 1u);
}

NTSTATUS MtkDispValidateDsiInterruptResources(
    const DXGKRNL_INTERFACE *Dxgk, const CM_PARTIAL_RESOURCE_LIST *Assigned)
{
    ULONG vectors[6];
    ULONG count = 0;
    if (!Dxgk || !Dxgk->DxgkCbEvalAcpiMethod || !Assigned)
        return STATUS_INVALID_PARAMETER;

    for (ULONG i = 0; i < Assigned->Count; ++i) {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *entry = &Assigned->PartialDescriptors[i];
        if (entry->Type != CmResourceTypeInterrupt)
            continue;
        if (count == ARRAYSIZE(vectors) ||
            (entry->Flags & (CM_RESOURCE_INTERRUPT_LATCHED | CM_RESOURCE_INTERRUPT_MESSAGE)) ||
            entry->ShareDisposition == CmResourceShareShared)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        const ULONG vector = entry->u.Interrupt.Vector;
        for (ULONG j = 0; j < count; ++j)
            if (vectors[j] == vector)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
        vectors[count++] = vector;
    }
    if (count != ARRAYSIZE(vectors))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    const CM_PARTIAL_RESOURCE_DESCRIPTOR *memory[ARRAYSIZE(g_VideoRegions)] = {0};
    SIZE_T regionCount;
    NTSTATUS status = CollectVideoMemoryResources(Assigned, memory, &regionCount);
    if (!NT_SUCCESS(status))
        return status;

    /* A translated interrupt vector is not an ACPI GSI. Verify identity
     * using the resource template evaluated on this device's namespace. */
    ACPI_EVAL_INPUT_BUFFER_COMPLEX input = {0};
    input.Signature = ACPI_EVAL_INPUT_BUFFER_COMPLEX_SIGNATURE;
    input.MethodNameAsUlong = 0x5352435fu; /* _CRS */
    input.Size = sizeof(input);
    ULONG outputStorage[80] = {0};
    ACPI_EVAL_OUTPUT_BUFFER *output = (ACPI_EVAL_OUTPUT_BUFFER *)outputStorage;
    status = Dxgk->DxgkCbEvalAcpiMethod(
        Dxgk->DeviceHandle, DISPLAY_ADAPTER_HW_ID, &input, sizeof(input), output, sizeof(outputStorage));
    if (!NT_SUCCESS(status))
        return status;

    const ULONG dataOffset = FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument[0].Data);
    const ULONG length = output->Length;
    if (output->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE ||
        length < dataOffset || length > sizeof(outputStorage) || output->Count != 1 ||
        output->Argument[0].Type != ACPI_METHOD_ARGUMENT_BUFFER ||
        output->Argument[0].DataLength > length - dataOffset ||
        !MatchesDsiCrs(output->Argument[0].Data, output->Argument[0].DataLength, regionCount))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    return STATUS_SUCCESS;
}

NTSTATUS MtkDispUnmapVideoRegisters(const DXGKRNL_INTERFACE *Dxgk, MTK_DISP_VIDEO_REGISTERS *Registers)
{
    if (!Dxgk || !Dxgk->DxgkCbUnmapMemory || !Registers)
        return STATUS_INVALID_PARAMETER;

    NTSTATUS result = STATUS_SUCCESS;
    for (SIZE_T i = ARRAYSIZE(g_VideoRegions); i > 0; --i) {
        MTK_DISP_MMIO *region = &Registers->Region[g_VideoRegions[i - 1u]];
        if (!region->Context)
            continue;
        const NTSTATUS status = Dxgk->DxgkCbUnmapMemory(Dxgk->DeviceHandle, region->Context);
        if (NT_SUCCESS(status))
            RtlZeroMemory(region, sizeof(*region));
        else if (NT_SUCCESS(result))
            result = status;
    }
    return result;
}

NTSTATUS MtkDispMapVideoRegisters(
    const DXGKRNL_INTERFACE *Dxgk, PDEVICE_OBJECT DisplayPdo, MTK_DISP_VIDEO_REGISTERS *Registers)
{
    if (!Dxgk || !Dxgk->DxgkCbGetDeviceInformation || !Dxgk->DxgkCbMapMemory ||
        !Dxgk->DxgkCbUnmapMemory || !DisplayPdo || !Registers)
        return STATUS_INVALID_PARAMETER;

    for (SIZE_T i = 0; i < ARRAYSIZE(g_VideoRegions); ++i)
        if (Registers->Region[g_VideoRegions[i]].Context)
            return STATUS_DEVICE_BUSY;

    DXGK_DEVICE_INFO info = {0};
    NTSTATUS status = Dxgk->DxgkCbGetDeviceInformation(Dxgk->DeviceHandle, &info);
    if (!NT_SUCCESS(status))
        return status;
    if (info.PhysicalDeviceObject != DisplayPdo || !info.TranslatedResourceList ||
        info.TranslatedResourceList->Count != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    const CM_PARTIAL_RESOURCE_LIST *list = &info.TranslatedResourceList->List[0].PartialResourceList;
    const CM_PARTIAL_RESOURCE_DESCRIPTOR *assigned[ARRAYSIZE(g_VideoRegions)] = {0};
    SIZE_T count;
    status = CollectVideoMemoryResources(list, assigned, &count);
    if (!NT_SUCCESS(status))
        return status;

    for (SIZE_T i = 0; i < count; ++i) {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *entry = assigned[i];
        MTK_DISP_MMIO *region = &Registers->Region[g_VideoRegions[i]];
        PVOID mapping = NULL;
        status = Dxgk->DxgkCbMapMemory(Dxgk->DeviceHandle, entry->u.Memory.Start,
                                      entry->u.Memory.Length, FALSE, FALSE, MmNonCached, &mapping);
        if (!NT_SUCCESS(status))
            break;
        region->Context = mapping;
        if (!MtkDispBindMmio(region, mapping)) {
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            break;
        }
        if (i >= BASE_VIDEO_REGION_COUNT)
            region->Write = NULL;
    }

    if (!NT_SUCCESS(status)) {
        const NTSTATUS rollback = MtkDispUnmapVideoRegisters(Dxgk, Registers);
        if (!NT_SUCCESS(rollback))
            return rollback;
    }
    return status;
}
