/* Fixed inherited display path enumeration for the MT6789 miniport.
 * SPDX-License-Identifier: MIT
 */
#include "mtk_disp_vidpn.h"

BOOLEAN MtkDispInitFixedVidPn(
    MTK_DISP_FIXED_VIDPN *Mode, const MTK_DISP_PANEL_DESC *Panel,
    const MTK_DISP_PRIMARY *Primary, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    MTK_DISP_PANEL_SIGNAL timing;
    if (!Mode || !Primary || TargetId >= D3DDDI_ID_ALL ||
        !MtkDispDescribePanelSignal(Panel, &timing) || Panel->ColorFormat != MTK_DISP_COLOR_RGB888 ||
        Primary->Width != Panel->Timing.Width || Primary->Height != Panel->Timing.Height ||
        Primary->Pitch < (UINT64)Primary->Width * 4u || (Primary->Pitch & 3u) ||
        Primary->MappedBytes < (UINT64)Primary->Pitch * Primary->Height)
        return FALSE;

    RtlZeroMemory(Mode, sizeof(*Mode));
    Mode->TargetId = TargetId;
    Mode->Rendering.PrimSurfSize.cx = Primary->Width;
    Mode->Rendering.PrimSurfSize.cy = Primary->Height;
    Mode->Rendering.VisibleRegionSize = Mode->Rendering.PrimSurfSize;
    Mode->Rendering.Stride = Primary->Pitch;
    Mode->Rendering.PixelFormat = D3DDDIFMT_A8R8G8B8;
    Mode->Rendering.ColorBasis = D3DKMDT_CB_SRGB;
    Mode->Rendering.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
    Mode->Signal.VideoStandard = D3DKMDT_VSS_OTHER;
    Mode->Signal.ActiveSize = Mode->Rendering.VisibleRegionSize;
    Mode->Signal.TotalSize.cx = timing.TotalWidth;
    Mode->Signal.TotalSize.cy = timing.TotalHeight;
    Mode->Signal.VSyncFreq.Numerator = Panel->RefreshMilliHz;
    Mode->Signal.VSyncFreq.Denominator = 1000;
    Mode->Signal.HSyncFreq.Numerator = timing.HorizontalFrequencyMilliHz;
    Mode->Signal.HSyncFreq.Denominator = 1000;
    Mode->Signal.PixelRate = (SIZE_T)timing.NominalPixelClockHz;
    Mode->Signal.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    return TRUE;
}

NTSTATUS MtkDispVidPnQueryChildRelations(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGK_CHILD_DESCRIPTOR *Children, ULONG ChildRelationsSize)
{
    const ULONG count = Mode ? 2 : 1;
    if (!Children)
        return STATUS_INVALID_PARAMETER;
    if (ChildRelationsSize < count * sizeof(*Children))
        return STATUS_BUFFER_TOO_SMALL;

    RtlZeroMemory(Children, count * sizeof(*Children));
    if (Mode) {
        Children[0].ChildDeviceType = TypeVideoOutput;
        Children[0].ChildCapabilities.HpdAwareness = HpdAwarenessAlwaysConnected;
        Children[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_INTERNAL;
        Children[0].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
        Children[0].ChildUid = Mode->TargetId;
    }
    return STATUS_SUCCESS;
}

NTSTATUS MtkDispVidPnQueryChildStatus(const MTK_DISP_FIXED_VIDPN *Mode, DXGK_CHILD_STATUS *Status)
{
    if (!Status || !Mode || Status->ChildUid != Mode->TargetId)
        return STATUS_INVALID_PARAMETER;
    if (Status->Type != StatusConnection)
        return STATUS_NOT_SUPPORTED;

    Status->HotPlug.Connected = TRUE;
    return STATUS_SUCCESS;
}

typedef struct _MTK_DISP_SOURCE_RES {
    UINT32 Width;
    UINT32 Height;
} MTK_DISP_SOURCE_RES;

/* Supported unrotated (portrait) source modes for the 1200x1920 panel.
 * Windows automatically pairs these with 90/270-degree rotation to expose
 * landscape 1920x1200, 1728x1080, 1680x1050, 1440x900, 1280x800, 1280x720,
 * 1024x768, 960x600 and 800x600. */
static const MTK_DISP_SOURCE_RES MtkDispScaledSourceModes[] = {
    { 1080u, 1728u },
    { 1050u, 1680u },
    {  900u, 1440u },
    {  800u, 1280u },
    {  720u, 1280u },
    {  768u, 1024u },
    {  600u,  960u },
    {  600u,  800u },
};

BOOLEAN MtkDispVidPnIsSupportedSourceSize(
    UINT32 PanelWidth, UINT32 PanelHeight, UINT32 Width, UINT32 Height)
{
    if (!PanelWidth || !PanelHeight || !Width || !Height ||
        Width > PanelWidth || Height > PanelHeight)
        return FALSE;
    if (Width == PanelWidth && Height == PanelHeight)
        return TRUE;
    for (UINT32 i = 0; i < (UINT32)(sizeof(MtkDispScaledSourceModes) / sizeof(MtkDispScaledSourceModes[0])); ++i) {
        if (MtkDispScaledSourceModes[i].Width == Width &&
            MtkDispScaledSourceModes[i].Height == Height)
            return TRUE;
    }
    return FALSE;
}

UINT32 MtkDispVidPnSourceStride(
    UINT32 PanelWidth, UINT32 PanelPitch, UINT32 Width)
{
    if (Width == PanelWidth)
        return PanelPitch;
    /* Match MaliWddmBgraRowPitch (64-byte alignment required by Panfrost linear surfaces). */
    return (Width * 4u + 63u) & ~63u;
}

static BOOLEAN SameSize(D3DKMDT_2DREGION a, D3DKMDT_2DREGION b)
{
    return a.cx == b.cx && a.cy == b.cy;
}

static BOOLEAN SameFrequency(D3DDDI_RATIONAL a, D3DDDI_RATIONAL b)
{
    return a.Denominator && b.Denominator &&
           (UINT64)a.Numerator * b.Denominator == (UINT64)b.Numerator * a.Denominator;
}

static BOOLEAN SupportedRotation(D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation)
{
    return Rotation == D3DKMDT_VPPR_IDENTITY ||
           Rotation == D3DKMDT_VPPR_ROTATE90 ||
           Rotation == D3DKMDT_VPPR_ROTATE180 ||
           Rotation == D3DKMDT_VPPR_ROTATE270;
}

static BOOLEAN SupportedScaling(
    const MTK_DISP_FIXED_VIDPN *Mode, D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling)
{
    if (Scaling == D3DKMDT_VPPS_IDENTITY)
        return TRUE;
    return Mode && Mode->ScalingReady &&
           (Scaling == D3DKMDT_VPPS_CENTERED ||
            Scaling == D3DKMDT_VPPS_STRETCHED ||
            Scaling == D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX);
}

static BOOLEAN SupportedPath(const MTK_DISP_FIXED_VIDPN *Mode, const D3DKMDT_VIDPN_PRESENT_PATH *Path)
{
    const D3DKMDT_VIDPN_PRESENT_PATH_TRANSFORMATION *transform = &Path->ContentTransformation;
    return Path->VidPnSourceId == 0 && Path->VidPnTargetId == Mode->TargetId &&
           (SupportedScaling(Mode, transform->Scaling) || transform->Scaling == D3DKMDT_VPPS_UNPINNED ||
            transform->Scaling == D3DKMDT_VPPS_NOTSPECIFIED) &&
           (SupportedRotation(transform->Rotation) || transform->Rotation == D3DKMDT_VPPR_UNPINNED ||
            transform->Rotation == D3DKMDT_VPPR_NOTSPECIFIED) &&
           (Path->VidPnTargetColorBasis == D3DKMDT_CB_UNINITIALIZED || Path->VidPnTargetColorBasis == D3DKMDT_CB_SRGB) &&
           (Path->GammaRamp.Type == D3DDDI_GAMMARAMP_DEFAULT || Path->GammaRamp.Type == D3DDDI_GAMMARAMP_UNINITIALIZED) &&
           !Path->VisibleFromActiveTLOffset.cx && !Path->VisibleFromActiveTLOffset.cy &&
           !Path->VisibleFromActiveBROffset.cx && !Path->VisibleFromActiveBROffset.cy;
}

NTSTATUS MtkDispVidPnValidateActivePath(
    const MTK_DISP_FIXED_VIDPN *Mode, const D3DKMDT_VIDPN_PRESENT_PATH *Path)
{
    if (!Mode || !Path)
        return STATUS_INVALID_PARAMETER;
    if (Path->VidPnSourceId != 0 || Path->VidPnTargetId != Mode->TargetId)
        return STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY;
    if (!SupportedPath(Mode, Path) || !SupportedScaling(Mode, Path->ContentTransformation.Scaling) ||
        !SupportedRotation(Path->ContentTransformation.Rotation) ||
        Path->GammaRamp.Type != D3DDDI_GAMMARAMP_DEFAULT ||
        Path->CopyProtection.CopyProtectionType != D3DKMDT_VPPMT_NOPROTECTION)
        return STATUS_GRAPHICS_PATH_CONTENT_GEOMETRY_TRANSFORMATION_NOT_SUPPORTED;

    return STATUS_SUCCESS;
}

/* These routines release every pinned mode and existing set before selecting
 * replacements. A successful acquire may return a null, unpinned mode. */
static NTSTATUS CheckSourceMode(
    const MTK_DISP_FIXED_VIDPN *Mode, const DXGK_VIDPN_INTERFACE *Interface,
    D3DKMDT_HVIDPN VidPn, BOOLEAN *Unpinned, D3DKMDT_GRAPHICS_RENDERING_FORMAT *PinnedRendering)
{
    D3DKMDT_HVIDPNSOURCEMODESET set;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *source;
    NTSTATUS status = Interface->pfnAcquireSourceModeSet(VidPn, 0, &set, &source);
    if (!NT_SUCCESS(status))
        return status;

    const D3DKMDT_VIDPN_SOURCE_MODE *pinned = NULL;
    status = source->pfnAcquirePinnedModeInfo(set, &pinned);
    if (NT_SUCCESS(status)) {
        *Unpinned = pinned == NULL;
        if (pinned) {
            const D3DKMDT_GRAPHICS_RENDERING_FORMAT *format = &pinned->Format.Graphics;
            const D3DKMDT_GRAPHICS_RENDERING_FORMAT *expected = &Mode->Rendering;
            const BOOLEAN formatOk = format->PixelFormat == D3DDDIFMT_A8R8G8B8 ||
                                     format->PixelFormat == D3DDDIFMT_X8R8G8B8 ||
                                     format->PixelFormat == D3DDDIFMT_A8B8G8R8;
            const BOOLEAN nativeSize = SameSize(format->PrimSurfSize, expected->PrimSurfSize);
            const BOOLEAN sizeOk = nativeSize ||
                (Mode->ScalingReady && MtkDispVidPnIsSupportedSourceSize(
                    expected->PrimSurfSize.cx, expected->PrimSurfSize.cy,
                    format->PrimSurfSize.cx, format->PrimSurfSize.cy));
            const UINT32 expectedStride = MtkDispVidPnSourceStride(
                expected->PrimSurfSize.cx, expected->Stride, format->PrimSurfSize.cx);
            const BOOLEAN valid = pinned->Type == D3DKMDT_RMT_GRAPHICS &&
                sizeOk &&
                SameSize(format->VisibleRegionSize, format->PrimSurfSize) &&
                format->Stride == expectedStride && formatOk &&
                format->ColorBasis == expected->ColorBasis &&
                format->PixelValueAccessMode == expected->PixelValueAccessMode;
            if (valid && PinnedRendering)
                *PinnedRendering = *format;
            status = source->pfnReleaseModeInfo(set, pinned);
            if (NT_SUCCESS(status) && !valid)
                status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        }
    }
    const NTSTATUS released = Interface->pfnReleaseSourceModeSet(VidPn, set);
    return NT_SUCCESS(status) ? released : status;
}

static NTSTATUS CheckTargetMode(
    const MTK_DISP_FIXED_VIDPN *Mode, const DXGK_VIDPN_INTERFACE *Interface,
    D3DKMDT_HVIDPN VidPn, BOOLEAN *Unpinned)
{
    D3DKMDT_HVIDPNTARGETMODESET set;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *target;
    NTSTATUS status = Interface->pfnAcquireTargetModeSet(VidPn, Mode->TargetId, &set, &target);
    if (!NT_SUCCESS(status))
        return status;

    const D3DKMDT_VIDPN_TARGET_MODE *pinned = NULL;
    status = target->pfnAcquirePinnedModeInfo(set, &pinned);
    if (NT_SUCCESS(status)) {
        *Unpinned = pinned == NULL;
        if (pinned) {
            const D3DKMDT_VIDEO_SIGNAL_INFO *signal = &pinned->VideoSignalInfo;
            const D3DKMDT_VIDEO_SIGNAL_INFO *expected = &Mode->Signal;
            const BOOLEAN valid = SameSize(signal->ActiveSize, expected->ActiveSize) &&
                SameSize(signal->TotalSize, expected->TotalSize) && signal->PixelRate == expected->PixelRate &&
                SameFrequency(signal->VSyncFreq, expected->VSyncFreq) &&
                SameFrequency(signal->HSyncFreq, expected->HSyncFreq) &&
                signal->ScanLineOrdering == expected->ScanLineOrdering;
            status = target->pfnReleaseModeInfo(set, pinned);
            if (NT_SUCCESS(status) && !valid)
                status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        }
    }
    const NTSTATUS released = Interface->pfnReleaseTargetModeSet(VidPn, set);
    return NT_SUCCESS(status) ? released : status;
}

static NTSTATUS AddSourceMode(
    const MTK_DISP_FIXED_VIDPN *Mode, const DXGK_VIDPN_INTERFACE *Interface,
    D3DKMDT_HVIDPN VidPn, BOOLEAN Pin)
{
    D3DKMDT_HVIDPNSOURCEMODESET set;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *source;
    NTSTATUS status = Interface->pfnCreateNewSourceModeSet(VidPn, 0, &set, &source);
    if (!NT_SUCCESS(status))
        return status;

    D3DKMDT_VIDPN_SOURCE_MODE *mode;
    D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID id = 0;
    status = source->pfnCreateNewModeInfo(set, &mode);
    if (NT_SUCCESS(status)) {
        id = mode->Id;
        mode->Type = D3DKMDT_RMT_GRAPHICS;
        mode->Format.Graphics = Mode->Rendering;
        status = source->pfnAddMode(set, mode);
        if (!NT_SUCCESS(status))
            source->pfnReleaseModeInfo(set, mode);
    }
    if (NT_SUCCESS(status) && !Pin) {
        static const D3DDDIFORMAT kExtraFormats[] = {
            D3DDDIFMT_X8R8G8B8,
            D3DDDIFMT_A8B8G8R8,
        };
        for (UINT32 fi = 0; fi < 2u && NT_SUCCESS(status); ++fi) {
            D3DKMDT_VIDPN_SOURCE_MODE *extra = NULL;
            status = source->pfnCreateNewModeInfo(set, &extra);
            if (NT_SUCCESS(status)) {
                extra->Type = D3DKMDT_RMT_GRAPHICS;
                extra->Format.Graphics = Mode->Rendering;
                extra->Format.Graphics.PixelFormat = kExtraFormats[fi];
                status = source->pfnAddMode(set, extra);
                if (!NT_SUCCESS(status))
                    source->pfnReleaseModeInfo(set, extra);
            }
        }
        if (Mode->ScalingReady) {
            static const D3DDDIFORMAT kAllFormats[] = {
                D3DDDIFMT_A8R8G8B8,
                D3DDDIFMT_X8R8G8B8,
                D3DDDIFMT_A8B8G8R8,
            };
            const UINT32 scaledCount =
                (UINT32)(sizeof(MtkDispScaledSourceModes) / sizeof(MtkDispScaledSourceModes[0]));
            for (UINT32 ri = 0; ri < scaledCount && NT_SUCCESS(status); ++ri) {
                const UINT32 w = MtkDispScaledSourceModes[ri].Width;
                const UINT32 h = MtkDispScaledSourceModes[ri].Height;
                if (w > Mode->Rendering.PrimSurfSize.cx || h > Mode->Rendering.PrimSurfSize.cy ||
                    (w == Mode->Rendering.PrimSurfSize.cx && h == Mode->Rendering.PrimSurfSize.cy))
                    continue;
                const UINT32 stride = MtkDispVidPnSourceStride(
                    Mode->Rendering.PrimSurfSize.cx, Mode->Rendering.Stride, w);
                for (UINT32 fi = 0; fi < 3u && NT_SUCCESS(status); ++fi) {
                    D3DKMDT_VIDPN_SOURCE_MODE *scaled = NULL;
                    status = source->pfnCreateNewModeInfo(set, &scaled);
                    if (NT_SUCCESS(status)) {
                        scaled->Type = D3DKMDT_RMT_GRAPHICS;
                        scaled->Format.Graphics = Mode->Rendering;
                        scaled->Format.Graphics.PrimSurfSize.cx = w;
                        scaled->Format.Graphics.PrimSurfSize.cy = h;
                        scaled->Format.Graphics.VisibleRegionSize.cx = w;
                        scaled->Format.Graphics.VisibleRegionSize.cy = h;
                        scaled->Format.Graphics.Stride = stride;
                        scaled->Format.Graphics.PixelFormat = kAllFormats[fi];
                        status = source->pfnAddMode(set, scaled);
                        if (!NT_SUCCESS(status))
                            source->pfnReleaseModeInfo(set, scaled);
                    }
                }
            }
        }
    }
    if (!NT_SUCCESS(status)) {
        Interface->pfnReleaseSourceModeSet(VidPn, set);
        return status;
    }

    status = Interface->pfnAssignSourceModeSet(VidPn, 0, set);
    /* Assign consumes the handle on success and after validating its inputs. */
    if (status == STATUS_GRAPHICS_INVALID_VIDPN || status == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE ||
        status == STATUS_GRAPHICS_INVALID_VIDPN_SOURCEMODESET)
        Interface->pfnReleaseSourceModeSet(VidPn, set);
    if (!NT_SUCCESS(status) || !Pin)
        return status;

    status = Interface->pfnAcquireSourceModeSet(VidPn, 0, &set, &source);
    if (!NT_SUCCESS(status))
        return status;
    status = source->pfnPinMode(set, id);
    const NTSTATUS released = Interface->pfnReleaseSourceModeSet(VidPn, set);
    return NT_SUCCESS(status) ? released : status;
}

static NTSTATUS AddTargetMode(
    const MTK_DISP_FIXED_VIDPN *Mode, const DXGK_VIDPN_INTERFACE *Interface,
    D3DKMDT_HVIDPN VidPn, BOOLEAN Pin)
{
    D3DKMDT_HVIDPNTARGETMODESET set;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *target;
    NTSTATUS status = Interface->pfnCreateNewTargetModeSet(VidPn, Mode->TargetId, &set, &target);
    if (!NT_SUCCESS(status))
        return status;

    D3DKMDT_VIDPN_TARGET_MODE *mode;
    D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID id = 0;
    status = target->pfnCreateNewModeInfo(set, &mode);
    if (NT_SUCCESS(status)) {
        id = mode->Id;
        mode->VideoSignalInfo = Mode->Signal;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_2)
        mode->WireFormatAndPreference.Value = 0;
        mode->WireFormatAndPreference.Rgb = D3DKMDT_BITS_PER_COMPONENT_08;
        mode->WireFormatAndPreference.Preference = D3DKMDT_MP_PREFERRED;
#else
        mode->Preference = D3DKMDT_MP_PREFERRED;
#endif
        status = target->pfnAddMode(set, mode);
        if (!NT_SUCCESS(status))
            target->pfnReleaseModeInfo(set, mode);
    }
    if (!NT_SUCCESS(status)) {
        Interface->pfnReleaseTargetModeSet(VidPn, set);
        return status;
    }

    status = Interface->pfnAssignTargetModeSet(VidPn, Mode->TargetId, set);
    if (status == STATUS_GRAPHICS_INVALID_VIDPN || status == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET ||
        status == STATUS_GRAPHICS_INVALID_VIDPN_TARGETMODESET)
        Interface->pfnReleaseTargetModeSet(VidPn, set);
    if (!NT_SUCCESS(status) || !Pin)
        return status;

    status = Interface->pfnAcquireTargetModeSet(VidPn, Mode->TargetId, &set, &target);
    if (!NT_SUCCESS(status))
        return status;
    status = target->pfnPinMode(set, id);
    const NTSTATUS released = Interface->pfnReleaseTargetModeSet(VidPn, set);
    return NT_SUCCESS(status) ? released : status;
}

static NTSTATUS CheckOrEnumerateVidPn(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    D3DKMDT_HVIDPN VidPn, const DXGKARG_ENUMVIDPNCOFUNCMODALITY *Args,
    MTK_DISP_VIDPN_COMMIT *CommittedPath)
{
    const DXGK_VIDPN_INTERFACE *vidpnOps;
    NTSTATUS status = Query(VidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpnOps);
    if (!NT_SUCCESS(status))
        return status;

    const DXGK_VIDPNTOPOLOGY_INTERFACE *topology;
    D3DKMDT_HVIDPNTOPOLOGY handle;
    status = vidpnOps->pfnGetTopology(VidPn, &handle, &topology);
    if (!NT_SUCCESS(status))
        return status;

    SIZE_T paths;
    status = topology->pfnGetNumPaths(handle, &paths);
    if (!NT_SUCCESS(status) || !paths)
        return status;
    if (paths != 1)
        return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;

    const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
    status = topology->pfnAcquireFirstPathInfo(handle, &path);
    if (!NT_SUCCESS(status))
        return status;
    if (!path)
        return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;

    const BOOLEAN acceptable = SupportedPath(Mode, path) &&
        (!CommittedPath || (SupportedScaling(Mode, path->ContentTransformation.Scaling) &&
                               SupportedRotation(path->ContentTransformation.Rotation)));
    D3DKMDT_VIDPN_PRESENT_PATH support = *path;
    status = topology->pfnReleasePathInfo(handle, path);
    if (!NT_SUCCESS(status))
        return status;
    if (!acceptable)
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;

    BOOLEAN sourceUnpinned, targetUnpinned;
    D3DKMDT_GRAPHICS_RENDERING_FORMAT pinnedRendering = Mode->Rendering;
    status = CheckSourceMode(Mode, vidpnOps, VidPn, &sourceUnpinned, &pinnedRendering);
    if (!NT_SUCCESS(status))
        return status;
    status = CheckTargetMode(Mode, vidpnOps, VidPn, &targetUnpinned);
    if (!NT_SUCCESS(status))
        return status;
    const BOOLEAN isNativeSource = sourceUnpinned ||
        SameSize(pinnedRendering.PrimSurfSize, Mode->Rendering.PrimSurfSize);
    if (!sourceUnpinned && !isNativeSource &&
        support.ContentTransformation.Scaling == D3DKMDT_VPPS_IDENTITY)
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    if (CommittedPath) {
        if (sourceUnpinned || targetUnpinned)
            return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        CommittedPath->HasPath = TRUE;
        CommittedPath->Rendering = pinnedRendering;
        CommittedPath->Rotation = support.ContentTransformation.Rotation;
        CommittedPath->Scaling = support.ContentTransformation.Scaling;
        return STATUS_SUCCESS;
    }
    if (!Args)
        return STATUS_SUCCESS;

    if (sourceUnpinned && !(Args->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE && Args->EnumPivot.VidPnSourceId == 0)) {
        status = AddSourceMode(Mode, vidpnOps, VidPn, FALSE);
        if (!NT_SUCCESS(status))
            return status;
    }
    if (targetUnpinned && !(Args->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET && Args->EnumPivot.VidPnTargetId == Mode->TargetId)) {
        status = AddTargetMode(Mode, vidpnOps, VidPn, FALSE);
        if (!NT_SUCCESS(status))
            return status;
    }

    const BOOLEAN pathPivot = Args->EnumPivot.VidPnSourceId == 0 && Args->EnumPivot.VidPnTargetId == Mode->TargetId;
    D3DKMDT_VIDPN_PRESENT_PATH_TRANSFORMATION *transform = &support.ContentTransformation;
    const BOOLEAN updateScaling = transform->Scaling == D3DKMDT_VPPS_UNPINNED &&
        !(pathPivot && Args->EnumPivotType == D3DKMDT_EPT_SCALING);
    const BOOLEAN updateRotation = transform->Rotation == D3DKMDT_VPPR_UNPINNED &&
        !(pathPivot && Args->EnumPivotType == D3DKMDT_EPT_ROTATION);
    if (updateScaling) {
        RtlZeroMemory(&transform->ScalingSupport, sizeof(transform->ScalingSupport));
        if (isNativeSource)
            transform->ScalingSupport.Identity = 1;
        if (Mode->ScalingReady) {
            transform->ScalingSupport.Centered = 1;
            transform->ScalingSupport.Stretched = 1;
            transform->ScalingSupport.AspectRatioCenteredMax = 1;
        }
    }
    if (updateRotation) {
        RtlZeroMemory(&transform->RotationSupport, sizeof(transform->RotationSupport));
        transform->RotationSupport.Identity = 1;
        transform->RotationSupport.Rotate90 = 1;
        transform->RotationSupport.Rotate180 = 1;
        transform->RotationSupport.Rotate270 = 1;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM1_3_PATH_INDEPENDENT_ROTATION)
        transform->RotationSupport.Offset0 = 1;
#endif
    }
    return (updateScaling || updateRotation) ? topology->pfnUpdatePathSupportInfo(handle, &support) : STATUS_SUCCESS;
}

NTSTATUS MtkDispVidPnIsSupported(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query, DXGKARG_ISSUPPORTEDVIDPN *Args)
{
    if (!Mode || !Query || !Args)
        return STATUS_INVALID_PARAMETER;

    const NTSTATUS status = Args->hDesiredVidPn ? CheckOrEnumerateVidPn(Mode, Query, Args->hDesiredVidPn, NULL, NULL)
                                               : STATUS_SUCCESS;
    Args->IsVidPnSupported = NT_SUCCESS(status);
    if (status == STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY || status == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED)
        return STATUS_SUCCESS;
    return status;
}

NTSTATUS MtkDispVidPnEnumCofuncModality(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query, const DXGKARG_ENUMVIDPNCOFUNCMODALITY *Args)
{
    if (!Mode || !Query || !Args || !Args->hConstrainingVidPn)
        return STATUS_INVALID_PARAMETER;
    return CheckOrEnumerateVidPn(Mode, Query, Args->hConstrainingVidPn, Args, NULL);
}

static NTSTATUS AddFixedPanelPath(const MTK_DISP_FIXED_VIDPN *Mode,
                                  D3DKMDT_HVIDPNTOPOLOGY Topology,
                                  const DXGK_VIDPNTOPOLOGY_INTERFACE *Operations)
{
    D3DKMDT_VIDPN_PRESENT_PATH *path;
    NTSTATUS status = Operations->pfnCreateNewPathInfo(Topology, &path);
    if (!NT_SUCCESS(status))
        return status;

    RtlZeroMemory(path, sizeof(*path));
    path->VidPnSourceId = 0;
    path->VidPnTargetId = Mode->TargetId;
    path->ImportanceOrdinal = D3DKMDT_VPPI_PRIMARY;
    path->ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    path->ContentTransformation.ScalingSupport.Identity = 1;
    if (Mode->ScalingReady) {
        path->ContentTransformation.ScalingSupport.Centered = 1;
        path->ContentTransformation.ScalingSupport.Stretched = 1;
        path->ContentTransformation.ScalingSupport.AspectRatioCenteredMax = 1;
    }
    path->ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    path->ContentTransformation.RotationSupport.Identity = 1;
    path->ContentTransformation.RotationSupport.Rotate90 = 1;
    path->ContentTransformation.RotationSupport.Rotate180 = 1;
    path->ContentTransformation.RotationSupport.Rotate270 = 1;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM1_3_PATH_INDEPENDENT_ROTATION)
    path->ContentTransformation.RotationSupport.Offset0 = 1;
#endif
    path->VidPnTargetColorBasis = D3DKMDT_CB_SRGB;
    path->VidPnTargetColorCoeffDynamicRanges = (D3DKMDT_COLOR_COEFF_DYNAMIC_RANGES){8, 8, 8, 0};
    path->Content = D3DKMDT_VPPC_GRAPHICS;
    path->CopyProtection.CopyProtectionType = D3DKMDT_VPPMT_NOPROTECTION;
    path->CopyProtection.CopyProtectionSupport.NoProtection = 1;
    path->GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT;
    status = Operations->pfnAddPath(Topology, path);
    if (!NT_SUCCESS(status))
        Operations->pfnReleasePathInfo(Topology, path);
    return status;
}

NTSTATUS MtkDispVidPnRecommendTopology(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    const DXGKARG_RECOMMENDVIDPNTOPOLOGY *Args)
{
    if (!Mode || !Query || !Args || !Args->hVidPn)
        return STATUS_INVALID_PARAMETER;
    if (Args->VidPnSourceId != 0 && Args->VidPnSourceId != D3DDDI_ID_ALL)
        return STATUS_GRAPHICS_NO_RECOMMENDED_VIDPN_TOPOLOGY;

    const DXGK_VIDPN_INTERFACE *vidpn;
    NTSTATUS status = Query(Args->hVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpn);
    if (!NT_SUCCESS(status))
        return status;
    D3DKMDT_HVIDPNTOPOLOGY handle;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *topology;
    status = vidpn->pfnGetTopology(Args->hVidPn, &handle, &topology);
    if (!NT_SUCCESS(status))
        return status;
    SIZE_T count;
    status = topology->pfnGetNumPaths(handle, &count);
    if (!NT_SUCCESS(status))
        return status;
    if (count)
        return STATUS_GRAPHICS_NO_RECOMMENDED_VIDPN_TOPOLOGY;
    return AddFixedPanelPath(Mode, handle, topology);
}

NTSTATUS MtkDispVidPnQueryHwCapability(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    DXGKARG_QUERYVIDPNHWCAPABILITY *Args)
{
    if (!Mode || !Query || !Args || !Args->hFunctionalVidPn)
        return STATUS_INVALID_PARAMETER;
    if (Args->SourceId != 0 || Args->TargetId != Mode->TargetId)
        return STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY;

    MTK_DISP_VIDPN_COMMIT path = {0};
    const NTSTATUS status = CheckOrEnumerateVidPn(Mode, Query, Args->hFunctionalVidPn, NULL, &path);
    if (!NT_SUCCESS(status))
        return status;
    if (!path.HasPath)
        return STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY;

    /* The fixed path is local, unrotated RGB with identity scaling. */
    Args->VidPnHWCaps = (D3DKMDT_VIDPN_HW_CAPABILITY){0};
    return STATUS_SUCCESS;
}

NTSTATUS MtkDispVidPnRecommendFunctional(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    const DXGKARG_RECOMMENDFUNCTIONALVIDPN *Args, BOOLEAN MonitorConnected)
{
    if (!Mode || !Query || !Args || !Args->hRecommendedFunctionalVidPn)
        return STATUS_INVALID_PARAMETER;
    if (!MonitorConnected)
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;

    const D3DKMDT_HVIDPN vidpn = Args->hRecommendedFunctionalVidPn;
    const DXGK_VIDPN_INTERFACE *vidpnOps;
    NTSTATUS status = Query(vidpn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpnOps);
    if (!NT_SUCCESS(status))
        return status;

    D3DKMDT_HVIDPNTOPOLOGY handle;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *topology;
    status = vidpnOps->pfnGetTopology(vidpn, &handle, &topology);
    if (!NT_SUCCESS(status))
        return status;
    SIZE_T count;
    status = topology->pfnGetNumPaths(handle, &count);
    if (!NT_SUCCESS(status))
        return status;
    if (count)
        return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;

    status = AddFixedPanelPath(Mode, handle, topology);
    if (!NT_SUCCESS(status))
        return status;

    status = AddSourceMode(Mode, vidpnOps, vidpn, TRUE);
    if (NT_SUCCESS(status))
        status = AddTargetMode(Mode, vidpnOps, vidpn, TRUE);
    if (!NT_SUCCESS(status)) {
        /* The caller owns any assigned mode sets in the failed VidPN. */
        const NTSTATUS removed = topology->pfnRemovePath(handle, 0, Mode->TargetId);
        if (!NT_SUCCESS(removed))
            return removed;
    }
    return status;
}

NTSTATUS MtkDispVidPnResolveCommit(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKCB_QUERYVIDPNINTERFACE Query,
    const DXGKARG_COMMITVIDPN *Args, BOOLEAN MonitorConnected,
    MTK_DISP_VIDPN_COMMIT *Committed)
{
    if (!Mode || !Query || !Args || !Committed || !Args->hFunctionalVidPn || Args->Flags.Reserved ||
        (Args->AffectedVidPnSourceId != 0 && Args->AffectedVidPnSourceId != D3DDDI_ID_ALL) ||
        (Args->MonitorConnectivityChecks != D3DKMDT_MCC_IGNORE &&
         Args->MonitorConnectivityChecks != D3DKMDT_MCC_ENFORCE))
        return STATUS_INVALID_PARAMETER;

    MTK_DISP_VIDPN_COMMIT next = {0};
    const NTSTATUS status = CheckOrEnumerateVidPn(Mode, Query, Args->hFunctionalVidPn, NULL, &next);
    if (!NT_SUCCESS(status))
        return status;
    if (next.HasPath && Args->MonitorConnectivityChecks == D3DKMDT_MCC_ENFORCE && !MonitorConnected)
        return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
    next.Flags = Args->Flags;
    *Committed = next;
    return STATUS_SUCCESS;
}

NTSTATUS MtkDispVidPnRecommendMonitorMode(
    const MTK_DISP_FIXED_VIDPN *Mode, const DXGKARG_RECOMMENDMONITORMODES *Args)
{
    if (!Mode || !Args || Args->VideoPresentTargetId != Mode->TargetId || !Args->pMonitorSourceModeSetInterface)
        return STATUS_INVALID_PARAMETER;

    const DXGK_MONITORSOURCEMODESET_INTERFACE *monitor = Args->pMonitorSourceModeSetInterface;
    D3DKMDT_MONITOR_SOURCE_MODE *mode;
    NTSTATUS status = monitor->pfnCreateNewModeInfo(Args->hMonitorSourceModeSet, &mode);
    if (!NT_SUCCESS(status))
        return status;

    mode->VideoSignalInfo = Mode->Signal;
    mode->ColorBasis = D3DKMDT_CB_SRGB;
    mode->ColorCoeffDynamicRanges = (D3DKMDT_COLOR_COEFF_DYNAMIC_RANGES){8, 8, 8, 0};
    mode->Origin = D3DKMDT_MCO_DRIVER;
    mode->Preference = D3DKMDT_MP_PREFERRED;
    status = monitor->pfnAddMode(Args->hMonitorSourceModeSet, mode);
    if (!NT_SUCCESS(status))
        monitor->pfnReleaseModeInfo(Args->hMonitorSourceModeSet, mode);
    return (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) ? STATUS_SUCCESS : status;
}

#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_1
NTSTATUS MtkDispVidPnUpdateMonitorLink(
    const MTK_DISP_FIXED_VIDPN *Mode, DXGKARG_UPDATEMONITORLINKINFO *Args)
{
    if (!Mode || !Args)
        return STATUS_INVALID_PARAMETER;
    if (Args->VideoPresentTargetId != Mode->TargetId)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;

    /* The inherited RGB888 link is fixed SDR. The target mode advertises
     * its wire format; these fields describe optional link features. */
    Args->MonitorLinkInfo.Capabilities.Value = 0;
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_4
    Args->MonitorLinkInfo.DitheringSupport.Value = 0;
#endif
    return STATUS_SUCCESS;
}
#endif
