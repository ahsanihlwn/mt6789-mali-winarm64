/* SPDX-License-Identifier: MIT */
#include <ntddk.h>
#include <initguid.h>
#include <wdmguid.h>
#include "mtk_wddm.h"
#include "MtkDisplayPowerProtocol.h"

static const GUID MaliDisplayPowerDeviceGuid = MTK_DISP_DEVINTERFACE_GUID_INIT;
static const GUID MaliDisplayPowerQueryGuid = MTK_DISP_QUERY_INTERFACE_GUID_INIT;

/* Keep interface names, not open files or target driver references. The
 * provider can stop or restart independently between display transitions. */
typedef struct _MALI_DISPLAY_POWER_PROVIDER {
    LIST_ENTRY Link;
    UNICODE_STRING Name;
    WCHAR Buffer[ANYSIZE_ARRAY];
} MALI_DISPLAY_POWER_PROVIDER;

static NTSTATUS NTAPI MaliDisplayPowerNotify(PVOID data, PVOID context)
{
    const DEVICE_INTERFACE_CHANGE_NOTIFICATION *event = data;
    MALI_DISPLAY_POWER *power = context;
    if (!event || !event->SymbolicLinkName || !event->SymbolicLinkName->Length)
        return STATUS_SUCCESS;

    const BOOLEAN arrival = RtlEqualMemory(&event->Event, &GUID_DEVICE_INTERFACE_ARRIVAL, sizeof(GUID));
    if (!arrival && !RtlEqualMemory(&event->Event, &GUID_DEVICE_INTERFACE_REMOVAL, sizeof(GUID)))
        return STATUS_SUCCESS;

    MALI_DISPLAY_POWER_PROVIDER *provider = NULL;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&power->Lock);
    for (LIST_ENTRY *entry = power->Providers.Flink; entry != &power->Providers; entry = entry->Flink) {
        MALI_DISPLAY_POWER_PROVIDER *candidate = CONTAINING_RECORD(entry, MALI_DISPLAY_POWER_PROVIDER, Link);
        if (RtlEqualUnicodeString(&candidate->Name, event->SymbolicLinkName, TRUE)) {
            provider = candidate;
            break;
        }
    }
    if (arrival && !provider) {
        const USHORT length = event->SymbolicLinkName->Length;
        provider = ExAllocatePool2(POOL_FLAG_PAGED, FIELD_OFFSET(MALI_DISPLAY_POWER_PROVIDER, Buffer) + length, 'PwDM');
        if (provider) {
            provider->Name = (UNICODE_STRING){length, length, provider->Buffer};
            RtlCopyMemory(provider->Buffer, event->SymbolicLinkName->Buffer, length);
            InsertTailList(&power->Providers, &provider->Link);
        }
    } else if (!arrival && provider) {
        RemoveEntryList(&provider->Link);
        ExFreePoolWithTag(provider, 'PwDM');
    }
    ExReleasePushLockExclusive(&power->Lock);
    KeLeaveCriticalRegion();
    return STATUS_SUCCESS;
}

NTSTATUS MaliDisplayPowerStart(MALI_DISPLAY_POWER *power, PDRIVER_OBJECT driver)
{
    InitializeListHead(&power->Providers);
    ExInitializePushLock(&power->Lock);
    return IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
        PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES, (PVOID)&MaliDisplayPowerDeviceGuid,
        driver, MaliDisplayPowerNotify, power, &power->Notification);
}

VOID MaliDisplayPowerStop(MALI_DISPLAY_POWER *power)
{
    if (power->Notification) {
        IoUnregisterPlugPlayNotificationEx(power->Notification);
        power->Notification = NULL;
    }
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&power->Lock);
    while (!IsListEmpty(&power->Providers)) {
        LIST_ENTRY *entry = RemoveHeadList(&power->Providers);
        ExFreePoolWithTag(CONTAINING_RECORD(entry, MALI_DISPLAY_POWER_PROVIDER, Link), 'PwDM');
    }
    ExReleasePushLockExclusive(&power->Lock);
    KeLeaveCriticalRegion();
}

static NTSTATUS NTAPI MaliDisplayPowerQueryComplete(
    PDEVICE_OBJECT deviceObject, PIRP irp, PVOID context)
{
    UNREFERENCED_PARAMETER(deviceObject);
    UNREFERENCED_PARAMETER(irp);
    KeSetEvent((PKEVENT)context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS MaliDisplayPowerQueryInterface(PDEVICE_OBJECT target, MTK_DISPLAY_POWER_INTERFACE_V1 *iface)
{
    if (!target || target->StackSize <= 0 || !iface)
        return STATUS_INVALID_PARAMETER;

    PIRP irp = IoAllocateIrp(target->StackSize, FALSE);
    if (!irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    KEVENT complete;
    KeInitializeEvent(&complete, NotificationEvent, FALSE);

    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_PNP;
    stack->MinorFunction = IRP_MN_QUERY_INTERFACE;
    stack->Parameters.QueryInterface.InterfaceType = &MaliDisplayPowerQueryGuid;
    stack->Parameters.QueryInterface.Size = sizeof(*iface);
    stack->Parameters.QueryInterface.Version = MTK_DISP_PWR_PROTOCOL_VERSION;
    stack->Parameters.QueryInterface.Interface = (PINTERFACE)iface;
    stack->Parameters.QueryInterface.InterfaceSpecificData = NULL;
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    irp->IoStatus.Information = 0;

    IoSetCompletionRoutine(irp, MaliDisplayPowerQueryComplete, &complete, TRUE, TRUE, TRUE);
    NTSTATUS status = IoCallDriver(target, irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&complete, Executive, KernelMode, FALSE, NULL);
        status = irp->IoStatus.Status;
    }
    IoFreeIrp(irp);
    return status;
}

NTSTATUS MaliDisplayPowerSetVisibility(MALI_DISPLAY_POWER *power, BOOLEAN visible)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;

    WCHAR buffer[512];
    UNICODE_STRING name = {0, sizeof(buffer), buffer};
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&power->Lock);
    const LIST_ENTRY *entry = power->Providers.Flink;
    /* The miniport exposes one internal output. If more than one provider
     * is advertised, wait for explicit routing instead of picking a panel. */
    if (entry != &power->Providers && entry->Flink == &power->Providers) {
        const MALI_DISPLAY_POWER_PROVIDER *provider = CONTAINING_RECORD(entry, MALI_DISPLAY_POWER_PROVIDER, Link);
        if (provider->Name.Length < sizeof(buffer))
            RtlCopyUnicodeString(&name, &provider->Name);
    }
    ExReleasePushLockShared(&power->Lock);
    KeLeaveCriticalRegion();
    if (!name.Length)
        return STATUS_NOT_SUPPORTED;

    PFILE_OBJECT file;
    PDEVICE_OBJECT target;
    NTSTATUS status = IoGetDeviceObjectPointer(&name, FILE_READ_DATA | FILE_WRITE_DATA, &file, &target);
    if (!NT_SUCCESS(status))
        return status;

    MTK_DISPLAY_POWER_INTERFACE_V1 iface = {0};
    status = MaliDisplayPowerQueryInterface(target, &iface);
    if (NT_SUCCESS(status)) {
        if (iface.Header.Size < sizeof(iface) || iface.Header.Version != MTK_DISP_PWR_PROTOCOL_VERSION ||
            !iface.Header.InterfaceDereference || !iface.SetDisplayPower || !iface.GetState) {
            status = STATUS_REVISION_MISMATCH;
        } else if (!visible) {
            status = iface.SetDisplayPower(iface.Header.Context, MTK_DISP_POWER_OFF,
                                           MTK_DISP_FLAG_NONE, MTK_DISP_CALLER_MALI_WDDM);
        } else {
            MTK_DISP_PWR_STATE state = {0};
            status = iface.GetState(iface.Header.Context, &state);
            if (NT_SUCCESS(status) && state.BrightnessPermille &&
                (state.ConsoleDisplayState == MTK_DISP_POWER_ON || state.ConsoleDisplayState == MTK_DISP_POWER_DIM))
                status = iface.SetDisplayPower(iface.Header.Context, state.ConsoleDisplayState,
                                               MTK_DISP_FLAG_NONE, MTK_DISP_CALLER_MALI_WDDM);
        }
        if (iface.Header.InterfaceDereference)
            iface.Header.InterfaceDereference(iface.Header.Context);
    }
    ObDereferenceObject(file);
    return status;
}

static NTSTATUS MaliDisplayPowerOpenUnique(
    MALI_DISPLAY_POWER *power,
    PFILE_OBJECT *outFile,
    MTK_DISPLAY_POWER_INTERFACE_V1 *outIface)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;

    WCHAR buffer[512];
    UNICODE_STRING name = {0, sizeof(buffer), buffer};
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&power->Lock);
    const LIST_ENTRY *entry = power->Providers.Flink;
    if (entry != &power->Providers && entry->Flink == &power->Providers) {
        const MALI_DISPLAY_POWER_PROVIDER *provider = CONTAINING_RECORD(entry, MALI_DISPLAY_POWER_PROVIDER, Link);
        if (provider->Name.Length < sizeof(buffer))
            RtlCopyUnicodeString(&name, &provider->Name);
    }
    ExReleasePushLockShared(&power->Lock);
    KeLeaveCriticalRegion();
    if (!name.Length)
        return STATUS_NOT_SUPPORTED;

    PFILE_OBJECT file = NULL;
    PDEVICE_OBJECT target = NULL;
    NTSTATUS status = IoGetDeviceObjectPointer(&name, FILE_READ_DATA | FILE_WRITE_DATA, &file, &target);
    if (!NT_SUCCESS(status))
        return status;

    RtlZeroMemory(outIface, sizeof(*outIface));
    status = MaliDisplayPowerQueryInterface(target, outIface);
    if (!NT_SUCCESS(status) ||
        outIface->Header.Size < sizeof(*outIface) ||
        outIface->Header.Version != MTK_DISP_PWR_PROTOCOL_VERSION ||
        !outIface->Header.InterfaceDereference ||
        !outIface->GetState || !outIface->SetBrightness) {
        if (NT_SUCCESS(status) && outIface->Header.InterfaceDereference)
            outIface->Header.InterfaceDereference(outIface->Header.Context);
        ObDereferenceObject(file);
        return NT_SUCCESS(status) ? STATUS_REVISION_MISMATCH : status;
    }

    *outFile = file;
    return STATUS_SUCCESS;
}

NTSTATUS MaliDisplayPowerGetBrightness(MALI_DISPLAY_POWER *power, UCHAR *brightnessPercent)
{
    if (!power || !brightnessPercent)
        return STATUS_INVALID_PARAMETER;

    PFILE_OBJECT file = NULL;
    MTK_DISPLAY_POWER_INTERFACE_V1 iface = {0};
    NTSTATUS status = MaliDisplayPowerOpenUnique(power, &file, &iface);
    if (!NT_SUCCESS(status)) {
        *brightnessPercent = 100u;
        return STATUS_SUCCESS;
    }

    MTK_DISP_PWR_STATE state = {0};
    status = iface.GetState(iface.Header.Context, &state);
    if (NT_SUCCESS(status)) {
        ULONG pct = (state.BrightnessPermille + 5u) / 10u;
        if (pct < 2u)
            pct = 2u;
        if (pct > 100u)
            pct = 100u;
        *brightnessPercent = (UCHAR)pct;
    }
    iface.Header.InterfaceDereference(iface.Header.Context);
    ObDereferenceObject(file);
    return status;
}

NTSTATUS MaliDisplayPowerSetBrightness(MALI_DISPLAY_POWER *power, UCHAR brightnessPercent)
{
    if (!power)
        return STATUS_INVALID_PARAMETER;
    if (brightnessPercent < 2u)
        brightnessPercent = 2u;
    if (brightnessPercent > 100u)
        brightnessPercent = 100u;

    PFILE_OBJECT file = NULL;
    MTK_DISPLAY_POWER_INTERFACE_V1 iface = {0};
    NTSTATUS status = MaliDisplayPowerOpenUnique(power, &file, &iface);
    if (!NT_SUCCESS(status))
        return STATUS_SUCCESS;

    status = iface.SetBrightness(iface.Header.Context,
                                 (uint32_t)brightnessPercent * 10u,
                                 MTK_DISP_FLAG_NONE,
                                 MTK_DISP_CALLER_MALI_WDDM);
    iface.Header.InterfaceDereference(iface.Header.Context);
    ObDereferenceObject(file);
    return status;
}
