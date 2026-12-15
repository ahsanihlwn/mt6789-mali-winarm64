/* SPDX-License-Identifier: MIT
 * Generic ARM64 KMDF Virtual PCIe Mirror Bus for SoC-integrated ARM Mali GPUs.
 *
 * Purpose:
 *   Provides a read-only, non-WDDM, zero-ghost-monitor PCIe 3.0 x16 software
 *   endpoint (PCI\VEN_13B5&DEV_9093&SUBSYS_678914C3&REV_00, Class 0x030200
 *   "3D Controller") alongside the real ACPI WDDM GPU (ACPI\SANI0062\0) so
 *   PCI-based hardware inspection utilities can query official ARM/MediaTek
 *   identifiers and an accurate bandwidth-matched PCIe 3.0 x16 link capability
 *   (15.75 GB/s vs MT6789 LPDDR4X-4266 17.06 GB/s).
 *
 * Safety invariants:
 *   - Zero MMIO, zero DMA, zero interrupts, zero BARs (BAR0..BAR5 read-only 0).
 *   - Never registers with dxgkrnl / VidPN -> guaranteed ZERO ghost monitors.
 *   - Uses official PCI-SIG Vendor IDs only (0x13B5 ARM Ltd, 0x14C3 MediaTek).
 *   - Clean live load/unload with zero reboot required.
 */
#include <ntifs.h>
#include <initguid.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".mtkpci"
#include <wdf.h>
#include <wdmguid.h>
#include <devpkey.h>
#include <pciprop.h>

typedef struct _MTK_PCIVIEW_PDO_CTX {
    UCHAR ConfigSpace[256];
} MTK_PCIVIEW_PDO_CTX;

typedef struct _MTK_PCIVIEW_BUS_CTX {
    WDFDEVICE ChildPdo;
    WDFTIMER  PropTimer;
} MTK_PCIVIEW_BUS_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_PCIVIEW_PDO_CTX, MtkPciViewPdoCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_PCIVIEW_BUS_CTX, MtkPciViewBusCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD MtkPciBusDeviceAdd;
EVT_WDF_DEVICE_D0_ENTRY MtkPciPdoD0Entry;
EVT_WDF_TIMER MtkPciPropTimerFunc;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS MtkPciPdoPnpPreprocess;

static PVOID volatile gMtkPciRelocAnchor = (PVOID)DriverEntry;

static VOID FillMaliG57PciConfigSpace(UCHAR cfg[256])
{
    RtlZeroMemory(cfg, 256);

    /* 0x00: Vendor ID = 0x13B5 (ARM Ltd), Device ID = 0x9093 (Mali-G57 Valhall) */
    *(PUSHORT)(cfg + 0x00) = 0x13B5u;
    *(PUSHORT)(cfg + 0x02) = 0x9093u;

    /* 0x04: Command = 0 (no MMIO/IO decode), Status = 0x0010 (Capabilities List) */
    *(PUSHORT)(cfg + 0x04) = 0x0000u;
    *(PUSHORT)(cfg + 0x06) = 0x0010u;

    /* 0x08: Rev 0x00, ProgIF 0x00, SubClass 0x02 (3D Controller), BaseClass 0x03 (Display) */
    cfg[0x08] = 0x00u;
    cfg[0x09] = 0x00u;
    cfg[0x0A] = 0x02u;
    cfg[0x0B] = 0x03u;

    /* 0x0C..0x0F: CacheLineSize=16 (64B), Latency=0, HeaderType=0x00 (Type 0), BIST=0 */
    cfg[0x0C] = 0x10u;
    cfg[0x0D] = 0x00u;
    cfg[0x0E] = 0x00u;
    cfg[0x0F] = 0x00u;

    /* 0x10..0x27: BAR0..BAR5 strictly 0 (read-only) — zero MMIO conflict */
    /* 0x2C: Subsystem Vendor = 0x14C3 (MediaTek Inc.), Subsystem Device = 0x6789 (MT6789) */
    *(PUSHORT)(cfg + 0x2C) = 0x14C3u;
    *(PUSHORT)(cfg + 0x2E) = 0x6789u;

    /* 0x34: Capabilities Pointer -> 0x40 */
    cfg[0x34] = 0x40u;

    /* 0x3C: Interrupt Line = 0xFF (none), Interrupt Pin = 0x00 (none) */
    cfg[0x3C] = 0xFFu;
    cfg[0x3D] = 0x00u;

    /* 0x40: PCI Express Capability Structure (Cap ID 0x10, Next 0x00, v2 Endpoint) */
    cfg[0x40] = 0x10u;          /* PCI_CAPABILITY_ID_PCI_EXPRESS */
    cfg[0x41] = 0x00u;          /* End of capability list */
    *(PUSHORT)(cfg + 0x42) = 0x0002u; /* Version = 2, Device/Port Type = 0 (PCIe Endpoint) */

    /* 0x44: Device Capabilities (MaxPayload = 256B -> 1) */
    *(PULONG)(cfg + 0x44) = 0x00000001u;
    /* 0x48: Device Control = 0x0020 (256B payload), Device Status = 0x0000 */
    *(PUSHORT)(cfg + 0x48) = 0x0020u;
    *(PUSHORT)(cfg + 0x4A) = 0x0000u;

    /* 0x4C: Link Capabilities:
     *   Bits  3:0  Max Link Speed = 3 (8.0 GT/s, PCIe Gen 3)
     *   Bits  9:4  Max Link Width = 16 (x16 -> 15.75 GB/s matching MT6789 LPDDR4X 17.06 GB/s)
     *   Bits 31:24 Port Number    = 1 */
    *(PULONG)(cfg + 0x4C) = (1u << 24) | (16u << 4) | 3u;

    /* 0x50: Link Control = 0x0000 */
    *(PUSHORT)(cfg + 0x50) = 0x0000u;

    /* 0x52: Link Status:
     *   Bits 3:0 Current Link Speed    = 3 (PCIe Gen 3)
     *   Bits 9:4 Negotiated Link Width = 16 (x16) */
    *(PUSHORT)(cfg + 0x52) = (USHORT)((16u << 4) | 3u);

    /* 0x6C: Link Capabilities 2 (Supported Link Speeds Vector: Gen1|Gen2|Gen3 = bits 1..3 = 0x0E) */
    *(PULONG)(cfg + 0x6C) = 0x0000000Eu;
    /* 0x70: Link Control 2 (Target Link Speed = 3 -> Gen 3) */
    *(PUSHORT)(cfg + 0x70) = 0x0003u;
}

static ULONG ReadConfigSpace(const UCHAR cfg[256], PVOID Buffer, ULONG Offset, ULONG Length)
{
    if (!Buffer || Length == 0) return 0;
    if (Offset >= 256u) {
        RtlFillMemory(Buffer, Length, 0xFF);
        return Length;
    }
    ULONG avail = 256u - Offset;
    ULONG copy = (Length < avail) ? Length : avail;
    RtlCopyMemory(Buffer, cfg + Offset, copy);
    if (Length > copy) {
        RtlFillMemory((PUCHAR)Buffer + copy, Length - copy, 0xFF);
    }
    return Length;
}

static ULONG BusGetBusData(PVOID Context, ULONG DataType, PVOID Buffer, ULONG Offset, ULONG Length)
{
    MTK_PCIVIEW_PDO_CTX *ctx = (MTK_PCIVIEW_PDO_CTX *)Context;
    if (!ctx || DataType != PCI_WHICHSPACE_CONFIG) return 0;
    return ReadConfigSpace(ctx->ConfigSpace, Buffer, Offset, Length);
}

static ULONG BusSetBusData(PVOID Context, ULONG DataType, PVOID Buffer, ULONG Offset, ULONG Length)
{
    /* Strictly read-only config space mirror: accept writes cleanly as no-ops so BAR probing
     * sees BAR0..BAR5 == 0x00000000 and never allocates conflicting MMIO windows. */
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Buffer);
    UNREFERENCED_PARAMETER(Offset);
    if (DataType != PCI_WHICHSPACE_CONFIG) return 0;
    return Length;
}

static VOID BusInterfaceRef(PVOID Context)   { UNREFERENCED_PARAMETER(Context); }
static VOID BusInterfaceDeref(PVOID Context) { UNREFERENCED_PARAMETER(Context); }

static BOOLEAN BusTranslateBusAddress(
    PVOID Context, PHYSICAL_ADDRESS BusAddress, ULONG Length,
    PULONG AddressSpace, PPHYSICAL_ADDRESS TranslatedAddress)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Length);
    if (!AddressSpace || !TranslatedAddress) return FALSE;
    *TranslatedAddress = BusAddress;
    return TRUE;
}

static PDMA_ADAPTER BusGetDmaAdapter(PVOID Context, PDEVICE_DESCRIPTION Desc, PULONG NumMapRegs)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Desc);
    if (NumMapRegs) *NumMapRegs = 0;
    return NULL;
}

NTSTATUS MtkPciPdoPnpPreprocess(WDFDEVICE Device, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    MTK_PCIVIEW_PDO_CTX *ctx = MtkPciViewPdoCtx(Device);

    if (sp->MajorFunction == IRP_MJ_PNP &&
        sp->MinorFunction == IRP_MN_READ_CONFIG &&
        sp->Parameters.ReadWriteConfig.WhichSpace == PCI_WHICHSPACE_CONFIG) {
        ULONG n = ReadConfigSpace(
            ctx->ConfigSpace,
            sp->Parameters.ReadWriteConfig.Buffer,
            sp->Parameters.ReadWriteConfig.Offset,
            sp->Parameters.ReadWriteConfig.Length);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = n;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    if (sp->MajorFunction == IRP_MJ_PNP &&
        sp->MinorFunction == IRP_MN_WRITE_CONFIG &&
        sp->Parameters.ReadWriteConfig.WhichSpace == PCI_WHICHSPACE_CONFIG) {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = sp->Parameters.ReadWriteConfig.Length;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(Device, Irp);
}

static VOID SetU32DevProp(PDEVICE_OBJECT Pdo, const DEVPROPKEY *Key, UINT32 Val)
{
    (VOID)IoSetDevicePropertyData(Pdo, Key, LOCALE_NEUTRAL, 0, DEVPROP_TYPE_UINT32, sizeof(Val), &Val);
}

static VOID ApplyPciDeviceProps(PDEVICE_OBJECT wdmPdo)
{
    if (!wdmPdo) return;
    SetU32DevProp(wdmPdo, &DEVPKEY_PciDevice_DeviceType, DevProp_PciDevice_DeviceType_PciExpressEndpoint);
    SetU32DevProp(wdmPdo, &DEVPKEY_PciDevice_BaseClass, 0x03u);
    SetU32DevProp(wdmPdo, &DEVPKEY_PciDevice_SubClass, 0x02u);
    SetU32DevProp(wdmPdo, &DEVPKEY_PciDevice_ProgIf, 0x00u);
    SetU32DevProp(wdmPdo, &DEVPKEY_PciDevice_CurrentLinkSpeed, 3u); /* PCIe Gen 3 (8.0 GT/s) */
    SetU32DevProp(wdmPdo, &DEVPKEY_PciDevice_MaxLinkSpeed, 3u);
    SetU32DevProp(wdmPdo, &DEVPKEY_PciDevice_CurrentLinkWidth, DevProp_PciExpressDevice_LinkWidth_By_16);
    SetU32DevProp(wdmPdo, &DEVPKEY_PciDevice_MaxLinkWidth, DevProp_PciExpressDevice_LinkWidth_By_16);
    SetU32DevProp(wdmPdo, &DEVPKEY_PciDevice_ExpressSpecVersion, DevProp_PciExpressDevice_Spec_Version_11);
}

NTSTATUS MtkPciPdoD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    UNREFERENCED_PARAMETER(PreviousState);
    ApplyPciDeviceProps(WdfDeviceWdmGetDeviceObject(Device));
    return STATUS_SUCCESS;
}

VOID MtkPciPropTimerFunc(WDFTIMER Timer)
{
    WDFDEVICE busDev = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    MTK_PCIVIEW_BUS_CTX *bctx = MtkPciViewBusCtx(busDev);
    if (bctx && bctx->ChildPdo) {
        ApplyPciDeviceProps(WdfDeviceWdmGetDeviceObject(bctx->ChildPdo));
    }
}

static NTSTATUS CreateMaliPciMirrorPdo(WDFDEVICE BusDevice)
{
    PWDFDEVICE_INIT pInit = WdfPdoInitAllocate(BusDevice);
    if (!pInit) return STATUS_INSUFFICIENT_RESOURCES;

    NTSTATUS st = STATUS_SUCCESS;
    WDFDEVICE child = NULL;

    WdfDeviceInitSetDeviceType(pInit, FILE_DEVICE_BUS_EXTENDER);

    DECLARE_CONST_UNICODE_STRING(devId, L"PCI\\VEN_13B5&DEV_9093&SUBSYS_678914C3&REV_00");
    DECLARE_CONST_UNICODE_STRING(instId, L"0&00000000&0&00");
    DECLARE_CONST_UNICODE_STRING(hw1, L"PCI\\VEN_13B5&DEV_9093&SUBSYS_678914C3&REV_00");
    DECLARE_CONST_UNICODE_STRING(hw2, L"PCI\\VEN_13B5&DEV_9093&SUBSYS_678914C3");
    DECLARE_CONST_UNICODE_STRING(hw3, L"PCI\\VEN_13B5&DEV_9093&CC_030200");
    DECLARE_CONST_UNICODE_STRING(hw4, L"PCI\\VEN_13B5&DEV_9093&CC_0302");
    DECLARE_CONST_UNICODE_STRING(cid1, L"PCI\\VEN_13B5&DEV_9093&REV_00");
    DECLARE_CONST_UNICODE_STRING(cid2, L"PCI\\VEN_13B5&DEV_9093");
    DECLARE_CONST_UNICODE_STRING(cid3, L"PCI\\VEN_13B5&CC_030200");
    DECLARE_CONST_UNICODE_STRING(cid4, L"PCI\\VEN_13B5&CC_0302");
    DECLARE_CONST_UNICODE_STRING(cid5, L"PCI\\VEN_13B5");
    DECLARE_CONST_UNICODE_STRING(cid6, L"PCI\\CC_030200");
    DECLARE_CONST_UNICODE_STRING(cid7, L"PCI\\CC_0302");
    DECLARE_CONST_UNICODE_STRING(desc, L"ARM Mali-G57 MC2 (PCIe 3.0 x16 View)");
    DECLARE_CONST_UNICODE_STRING(loc, L"PCI bus 0, device 0, function 0");

    st = WdfPdoInitAssignDeviceID(pInit, &devId);
    if (NT_SUCCESS(st)) st = WdfPdoInitAssignInstanceID(pInit, &instId);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(pInit, &hw1);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(pInit, &hw2);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(pInit, &hw3);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(pInit, &hw4);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(pInit, &cid1);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(pInit, &cid2);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(pInit, &cid3);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(pInit, &cid4);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(pInit, &cid5);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(pInit, &cid6);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(pInit, &cid7);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddDeviceText(pInit, &desc, &loc, 0x0409);
    if (NT_SUCCESS(st)) WdfPdoInitSetDefaultLocale(pInit, 0x0409);

    UCHAR minorFuncs[2] = { IRP_MN_READ_CONFIG, IRP_MN_WRITE_CONFIG };
    if (NT_SUCCESS(st)) {
        st = WdfDeviceInitAssignWdmIrpPreprocessCallback(
            pInit, MtkPciPdoPnpPreprocess, IRP_MJ_PNP, minorFuncs, ARRAYSIZE(minorFuncs));
    }

    if (!NT_SUCCESS(st)) {
        WdfDeviceInitFree(pInit);
        return st;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS pnpCbs;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCbs);
    pnpCbs.EvtDeviceD0Entry = MtkPciPdoD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(pInit, &pnpCbs);

    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_PCIVIEW_PDO_CTX);
    st = WdfDeviceCreate(&pInit, &attrs, &child);
    if (!NT_SUCCESS(st)) {
        if (pInit) WdfDeviceInitFree(pInit);
        return st;
    }

    MTK_PCIVIEW_PDO_CTX *ctx = MtkPciViewPdoCtx(child);
    FillMaliG57PciConfigSpace(ctx->ConfigSpace);

    WDF_DEVICE_PNP_CAPABILITIES pnpCaps;
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&pnpCaps);
    pnpCaps.Removable = WdfFalse;
    pnpCaps.EjectSupported = WdfFalse;
    pnpCaps.SurpriseRemovalOK = WdfFalse;
    pnpCaps.Address = 0;   /* Dev 0, Func 0 */
    pnpCaps.UINumber = 0;
    WdfDeviceSetPnpCapabilities(child, &pnpCaps);

    BUS_INTERFACE_STANDARD busIface;
    RtlZeroMemory(&busIface, sizeof(busIface));
    busIface.Size = sizeof(busIface);
    busIface.Version = 1;
    busIface.Context = ctx;
    busIface.InterfaceReference = BusInterfaceRef;
    busIface.InterfaceDereference = BusInterfaceDeref;
    busIface.TranslateBusAddress = BusTranslateBusAddress;
    busIface.GetDmaAdapter = BusGetDmaAdapter;
    busIface.SetBusData = BusSetBusData;
    busIface.GetBusData = BusGetBusData;

    WDF_QUERY_INTERFACE_CONFIG qi;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&qi, (PINTERFACE)&busIface, &GUID_BUS_INTERFACE_STANDARD, NULL);
    st = WdfDeviceAddQueryInterface(child, &qi);
    if (!NT_SUCCESS(st)) {
        WdfObjectDelete(child);
        return st;
    }

    st = WdfFdoAddStaticChild(BusDevice, child);
    if (!NT_SUCCESS(st)) {
        WdfObjectDelete(child);
        return st;
    }

    MTK_PCIVIEW_BUS_CTX *bctx = MtkPciViewBusCtx(BusDevice);
    if (bctx) {
        bctx->ChildPdo = child;
        WDF_TIMER_CONFIG tcfg;
        WDF_TIMER_CONFIG_INIT(&tcfg, MtkPciPropTimerFunc);
        tcfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES tattrs;
        WDF_OBJECT_ATTRIBUTES_INIT(&tattrs);
        tattrs.ParentObject = BusDevice;
        tattrs.ExecutionLevel = WdfExecutionLevelPassive;
        if (NT_SUCCESS(WdfTimerCreate(&tcfg, &tattrs, &bctx->PropTimer))) {
            WdfTimerStart(bctx->PropTimer, WDF_REL_TIMEOUT_IN_MS(1500));
        }
    }

    return STATUS_SUCCESS;
}

NTSTATUS MtkPciBusDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    UNREFERENCED_PARAMETER(Driver);
    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_BUS_EXTENDER);

    WDF_OBJECT_ATTRIBUTES battrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&battrs, MTK_PCIVIEW_BUS_CTX);
    WDFDEVICE device = NULL;
    NTSTATUS st = WdfDeviceCreate(&DeviceInit, &battrs, &device);
    if (!NT_SUCCESS(st)) return st;

    PNP_BUS_INFORMATION busInfo;
    busInfo.BusTypeGuid = GUID_BUS_TYPE_PCI;
    busInfo.LegacyBusType = PCIBus;
    busInfo.BusNumber = 0;
    WdfDeviceSetBusInformationForChildren(device, &busInfo);

    return CreateMaliPciMirrorPdo(device);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    (void)gMtkPciRelocAnchor;
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, MtkPciBusDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
