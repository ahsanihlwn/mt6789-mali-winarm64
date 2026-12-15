/* SPDX-License-Identifier: MIT */
#include "MaliDmaCommonExperiment.h"

NTSTATUS MaliDmaExperimentInit(WDFDEVICE Device, SIZE_T MaxLength,
    ULONG AlignmentMask, UINT64 AddressLimit, MALI_DMA_COMMON_EXPERIMENT *Dma)
{
    WDF_DMA_ENABLER_CONFIG Config;
    WDFDMAENABLER Enabler;
    NTSTATUS Status;
    if (!Device || !Dma || Dma->Enabler || !MaxLength || !AddressLimit ||
        (AlignmentMask & (AlignmentMask + 1u)) != 0 || AlignmentMask == MAXULONG)
        return STATUS_INVALID_PARAMETER;
    WDF_DMA_ENABLER_CONFIG_INIT(&Config, WdfDmaProfileScatterGather64, MaxLength);
    Status = WdfDmaEnablerCreate(Device, &Config, WDF_NO_OBJECT_ATTRIBUTES,
                                 &Enabler);
    if (!NT_SUCCESS(Status)) return Status;
    Dma->Enabler = Enabler;
    Dma->AddressLimit = AddressLimit;
    Dma->MaxLength = MaxLength;
    Dma->AlignmentMask = AlignmentMask;
    return STATUS_SUCCESS;
}

NTSTATUS MaliDmaExperimentAlloc(MALI_DMA_COMMON_EXPERIMENT *Dma, SIZE_T Length,
    MALI_DMA_BUFFER_EXPERIMENT *Buffer)
{
    WDFCOMMONBUFFER Object;
    WDF_COMMON_BUFFER_CONFIG Config;
    PHYSICAL_ADDRESS Logical;
    PVOID Cpu;
    UINT64 Start;
    NTSTATUS Status;
    if (!Dma || !Dma->Enabler || !Buffer || Buffer->Object || !Length ||
        Length > Dma->MaxLength || Length > MAXULONG - PAGE_SIZE)
        return STATUS_INVALID_PARAMETER;
    WDF_COMMON_BUFFER_CONFIG_INIT(&Config, Dma->AlignmentMask);
    Status = WdfCommonBufferCreateWithConfig(Dma->Enabler, Length, &Config,
                                             WDF_NO_OBJECT_ATTRIBUTES, &Object);
    if (!NT_SUCCESS(Status)) return Status;
    Cpu = WdfCommonBufferGetAlignedVirtualAddress(Object);
    Logical = WdfCommonBufferGetAlignedLogicalAddress(Object);
    Start = (UINT64)Logical.QuadPart;
    if (!Cpu || (Start & Dma->AlignmentMask) != 0 || Start > Dma->AddressLimit ||
        (UINT64)Length - 1u > Dma->AddressLimit - Start) {
        WdfObjectDelete(Object);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Buffer->Object = Object;
    Buffer->CpuAddress = Cpu;
    Buffer->DeviceAddress = Start;
    Buffer->Length = Length;
    return STATUS_SUCCESS;
}

VOID MaliDmaExperimentFree(MALI_DMA_BUFFER_EXPERIMENT *Buffer)
{
    if (!Buffer || !Buffer->Object) return;
    WdfObjectDelete(Buffer->Object);
    RtlZeroMemory(Buffer, sizeof(*Buffer));
}
