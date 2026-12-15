/*
 * mtk_disp_soc.h  -  Per-SoC descriptor for the MediaTek display subsystem
 *                   (MMSYS: OVL -> COLOR -> AAL -> GAMMA -> RDMA -> DSI).
 *
 * The same idea as mtk_gpu_soc.h: the driver logic is identical for every SoC,
 * only this table changes. Every address and interrupt below is taken from the
 * vendor kernel device tree
 * (arch/arm64/boot/dts/mediatek/mt6789.dts, Xiaomi "emerald" tree) - nothing
 * here is guessed. The DTS line each value comes from is quoted in the
 * matching comment.
 *
 * This is the data half of the display work (ladder L5 in DISPLAY-ANDROID.md):
 * it is what a Windows display miniport needs before it can touch a single
 * register, and it is what makes the driver portable to other MediaTek parts.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MTK_DISP_SOC_H
#define MTK_DISP_SOC_H

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#endif

#pragma pack(push, 8)

#define MTK_DISP_MAX_REGIONS 17
#define MTK_DISP_MAX_PATH     8
#define MTK_DISP_MAX_CLOCKS  16

/*
 * Named MMIO regions. Indices are stable: they are used by the path table and
 * by the register-access helpers.
 */
enum {
    MTK_DISP_REGION_SYS_CONFIG = 0, /* 0x14000000 dispsys_config (MUTEX/clock glue) */
    MTK_DISP_REGION_MUTEX,          /* 0x14001000 disp_mutex0                     */
    MTK_DISP_REGION_SMI_LARB0,      /* 0x14003000 smi_larb0                       */
    MTK_DISP_REGION_OVL0,           /* 0x14005000 disp_ovl0   (primary overlay)   */
    MTK_DISP_REGION_OVL0_2L,        /* 0x14006000 disp_ovl0_2l (2-layer variant)  */
    MTK_DISP_REGION_RDMA0,          /* 0x14007000 disp_rdma0  (memory -> stream)   */
    MTK_DISP_REGION_RSZ0,           /* 0x14008000 disp_rsz0                      */
    MTK_DISP_REGION_COLOR0,         /* 0x14009000 disp_color0                    */
    MTK_DISP_REGION_AAL0,           /* 0x1400C000 disp_aal0                      */
    MTK_DISP_REGION_GAMMA0,         /* 0x1400D000 disp_gamma0                    */
    MTK_DISP_REGION_DSI0,           /* 0x14013000 dsi0 host                      */
    MTK_DISP_REGION_DSI_PHY,        /* 0x11F60000 mipi_tx_config0 (DSI PHY/PLL)   */
    MTK_DISP_REGION_IOMMU,          /* 0x14016000 disp_iommu (M4U display)        */
    MTK_DISP_REGION_GCE,            /* 0x10228000 command queue engine           */
    MTK_DISP_REGION_SMI_LARB1,     /* 0x14004000 sibling display requester       */
    MTK_DISP_REGION_MDP_CONFIG,    /* 0x1f000000 MDP clock gates                 */
    MTK_DISP_REGION_SMI_LARB2,     /* 0x1f002000 MDP requester                   */
    MTK_DISP_REGION_COUNT
};

typedef struct _MTK_DISP_REGION {
    UINT64 Base;      /* physical base address                              */
    UINT32 Size;      /* register window size                                */
    PCSTR  Name;      /* DTS node name, for logs and for cross-checking     */
    UINT32 Spi;       /* vendor GIC SPI of this block, 0 if it has none      */
    UINT32 HasIrq;    /* 1 when Spi is meaningful                           */
} MTK_DISP_REGION;

/*
 * One step of the fixed DDP ("path") that carries a frame from memory to the
 * panel. On MT6789 the chain is fixed wiring, not runtime routing, so the
 * steps are data, not branches.
 */
typedef struct _MTK_DISP_PATH_STEP {
    UINT32 Region;    /* index into Regions[]                                */
    PCSTR  Clock;     /* clock that must be on for this step (DTS name)     */
} MTK_DISP_PATH_STEP;

typedef struct _MTK_DISP_SOC_DESC {
    PCSTR  Name;      /* "MT6789"                                            */
    UINT32 GsiBase;   /* Windows GSI = SPI + GsiBase (32 when GICD base = 0) */

    MTK_DISP_REGION Regions[MTK_DISP_MAX_REGIONS];
    UINT32 RegionCount;

    MTK_DISP_PATH_STEP Path[MTK_DISP_MAX_PATH];
    UINT32 PathLength;

    /*
     * Power and clock. The numeric identifiers live in dt-bindings
     * (mt6789-power.h / mt6789-disp.h) that are not part of the vendor tree
     * we have, so only the names are carried here and the control-register
     * offsets stay 0 ("unknown") until the scpsys source is available.
     */
    PCSTR  PowerDomainName;    /* "DISP"                                   */
    UINT32 PowerDomainId;      /* 0xFFFFFFFF when unknown                   */
    UINT32 PowerDomainCtlOfs;  /* SPM control register offset, 0 = unknown   */
    UINT32 PowerDomainStaMask; /* power-status bit mask, 0 = unknown        */

    PCSTR  Clocks[MTK_DISP_MAX_CLOCKS];
    UINT32 ClockCount;
} MTK_DISP_SOC_DESC;

/* Returns NULL if the SoC is unknown. */
const MTK_DISP_SOC_DESC *MtkDispGetSocDescByName(_In_ PCSTR Name);

/* Windows GSI for a vendor SPI, or 0xFFFFFFFF when the block has no IRQ. */
UINT32 MtkDispGsiFromSpi(_In_ const MTK_DISP_SOC_DESC *Desc, _In_ UINT32 Spi);

typedef struct _MTK_DISP_PRIMARY {
    UINT64 DisplayAddress;
    UINT64 MappedBytes;
    UINT32 Width;
    UINT32 Height;
    UINT32 Pitch;
} MTK_DISP_PRIMARY;

typedef UINT32 (*MTK_DISP_READ_OVL0)(_In_opt_ void *Context, UINT32 Offset);

typedef struct _MTK_DISP_MMIO {
    MTK_DISP_READ_OVL0 Read;
    void (*Write)(void *Context, UINT32 Offset, UINT32 Value);
    void (*StallOneMicrosecond)(void *Context);
    void *Context;
} MTK_DISP_MMIO;

typedef struct _MTK_DISP_VIDEO_REGISTERS {
    MTK_DISP_MMIO Region[MTK_DISP_REGION_COUNT];
} MTK_DISP_VIDEO_REGISTERS;

#ifdef _KERNEL_MODE
/* Bind ordered register access to a caller-owned noncached mapping. */
BOOLEAN MtkDispBindMmio(MTK_DISP_MMIO *Io, void *Region);

struct _DXGKRNL_INTERFACE;

/* Verify the firmware _CRS plus the assigned Windows interrupt descriptors.
 * Only the subsequent display owner can mark the live IRQ path ready. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispValidateDsiInterruptResources(
    const struct _DXGKRNL_INTERFACE *Dxgk, const CM_PARTIAL_RESOURCE_LIST *Assigned);

/* Start with zeroed Registers and use the adapter's Dxgk interface and PDO.
 * Map only complete translated PnP resources. No hardware access takes place
 * while mapping. Call Unmap after quiescing the display and command DMA. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispMapVideoRegisters(
    const struct _DXGKRNL_INTERFACE *Dxgk,
    PDEVICE_OBJECT DisplayPdo,
    MTK_DISP_VIDEO_REGISTERS *Registers);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispUnmapVideoRegisters(
    const struct _DXGKRNL_INTERFACE *Dxgk,
    MTK_DISP_VIDEO_REGISTERS *Registers);
#endif

typedef struct _MTK_DISP_OVL_FLIP {
    UINT32 AddressOffset;
    UINT32 PreviousAddress;
    UINT32 NextAddress;
} MTK_DISP_OVL_FLIP;

/* Decode the single active OVL primary. MappedBytes is the span required
 * by the decoded layout. The output provides no allocation ownership. */
/* HiddenLayerMask is zero for ordinary scanout and the previously
 * validated single-layer enable bit when scanout is hidden. */
BOOLEAN MtkDispPrepareTrackedOvlFlip(
    const MTK_DISP_PRIMARY *Current, const MTK_DISP_PRIMARY *Next, const MTK_DISP_MMIO *Ovl,
    UINT32 HiddenLayerMask, MTK_DISP_OVL_FLIP *Flip);
BOOLEAN MtkDispSetOvlLayerVisible(
    const MTK_DISP_MMIO *Ovl, const MTK_DISP_PRIMARY *Current, BOOLEAN Visible, UINT32 *HiddenLayerMask);
BOOLEAN MtkDispSetOvlRgbSwap(
    const MTK_DISP_MMIO *Ovl, BOOLEAN RgbSwap);

BOOLEAN MtkDispReadOvlPrimary(
    const MTK_DISP_MMIO *Ovl, MTK_DISP_PRIMARY *Primary);

/* Both surfaces must have a pinned, contiguous mapping in the display DMA
 * address space and use the existing little-endian XRGB8888 layout. The
 * caller owns OVL0 and serializes this read with mode changes and flips.
 * The returned offset is relative to the caller's OVL0 mapping. */
BOOLEAN MtkDispPrepareOvlFlip(
    _In_ const MTK_DISP_PRIMARY *Current,
    _In_ const MTK_DISP_PRIMARY *Next,
    _In_ MTK_DISP_READ_OVL0 Read,
    _In_opt_ void *Context,
    _Out_ MTK_DISP_OVL_FLIP *Flip);

#define MTK_DISP_DSI0_FLIP_COMMANDS 5u

typedef struct _MTK_DISP_DSI0_FLIP_PACKET {
    UINT64 Commands[MTK_DISP_DSI0_FLIP_COMMANDS];
} MTK_DISP_DSI0_FLIP_PACKET;

/* DsiModeControl is the current DSI0 MODE_CTRL value from the display owner.
 * The owner serializes mode changes, keeps both DMA mappings pinned, and
 * exclusively owns the DSI0 frame-done token. GCE completion reports that
 * the register write ran. The caller still verifies the scanout transition
 * before retiring the old mapping or notifying Dxgkrnl. */
BOOLEAN MtkDispBuildDsi0VideoFlipPacket(
    _In_ const MTK_DISP_PRIMARY *Current,
    _In_ const MTK_DISP_PRIMARY *Next,
    UINT32 DsiModeControl,
    _In_ MTK_DISP_READ_OVL0 Read,
    _In_opt_ void *Context,
    _Out_ MTK_DISP_DSI0_FLIP_PACKET *Packet);

#pragma pack(pop)

#endif /* MTK_DISP_SOC_H */
