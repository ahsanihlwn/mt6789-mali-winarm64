/* SPDX-License-Identifier: MIT */
#ifndef MTK_DISP_VIDPN_H
#define MTK_DISP_VIDPN_H

#include "mtk_disp_panel.h"
#include "mtk_disp_soc.h"
#include <windef.h>
#include <d3dkmddi.h>
#include <dispmprt.h>

typedef struct _MTK_DISP_FIXED_VIDPN {
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
    D3DKMDT_GRAPHICS_RENDERING_FORMAT Rendering;
    D3DKMDT_VIDEO_SIGNAL_INFO Signal;
    BOOLEAN ScalingReady;
} MTK_DISP_FIXED_VIDPN;

typedef struct _MTK_DISP_VIDPN_COMMIT {
    D3DKMDT_GRAPHICS_RENDERING_FORMAT Rendering;
    DXGKARG_COMMITVIDPN_FLAGS Flags;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation;
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling;
    BOOLEAN HasPath;
} MTK_DISP_VIDPN_COMMIT;

/* Validate whether Width x Height is an exposed source mode for this panel
 * (either native panel dimensions or one of the lower-resolution scaled modes). */
BOOLEAN MtkDispVidPnIsSupportedSourceSize(
    UINT32 PanelWidth, UINT32 PanelHeight, UINT32 Width, UINT32 Height);

/* Return the 64-byte aligned Panfrost/VidPN row stride for a source mode. */
UINT32 MtkDispVidPnSourceStride(
    UINT32 PanelWidth, UINT32 PanelPitch, UINT32 Width);

/* Initialize one source and one target from a verified inherited primary.
 * Mode negotiation does not program the panel or enable display ownership. */
BOOLEAN MtkDispInitFixedVidPn(
    MTK_DISP_FIXED_VIDPN *Mode, const MTK_DISP_PANEL_DESC *Panel,
    const MTK_DISP_PRIMARY *Primary, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId);

/* Mode is NULL until the display owner has published the internal panel.
 * The port driver includes a zeroed terminator in ChildRelationsSize. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnQueryChildRelations(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGK_CHILD_DESCRIPTOR *Children, ULONG ChildRelationsSize);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnQueryChildStatus(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGK_CHILD_STATUS *Status);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnIsSupported(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    DXGKARG_ISSUPPORTEDVIDPN *Args);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnEnumCofuncModality(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    const DXGKARG_ENUMVIDPNCOFUNCMODALITY *Args);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnRecommendFunctional(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    const DXGKARG_RECOMMENDFUNCTIONALVIDPN *Args, BOOLEAN MonitorConnected);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnRecommendTopology(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    const DXGKARG_RECOMMENDVIDPNTOPOLOGY *Args);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnQueryHwCapability(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    DXGKARG_QUERYVIDPNHWCAPABILITY *Args);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnValidateActivePath(
    const MTK_DISP_FIXED_VIDPN *Mode, const D3DKMDT_VIDPN_PRESENT_PATH *Path);

/* Resolve source 0's active mode. Committed starts zeroed and changes only
 * on success. The owner serializes publication and flip submission, handles
 * hardware power/ownership and keeps outstanding DMA allocations pinned. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnResolveCommit(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    const DXGKARG_COMMITVIDPN *Args, BOOLEAN MonitorConnected,
    MTK_DISP_VIDPN_COMMIT *Committed);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnRecommendMonitorMode(
    const MTK_DISP_FIXED_VIDPN *Mode, const DXGKARG_RECOMMENDMONITORMODES *Args);

#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_1
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS MtkDispVidPnUpdateMonitorLink(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKARG_UPDATEMONITORLINKINFO *Args);
#endif

#endif
