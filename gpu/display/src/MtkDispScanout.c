/*
 * Address-only flip for the inherited MT6789 OVL0 scanout geometry.
 * Register layout from the stock MediaTek MT6789 OVL driver.
 * SPDX-License-Identifier: MIT
 */
#include "mtk_disp_soc.h"

#define OVL_ENABLE            0x00cu
#define OVL_ROI_SIZE          0x020u
#define OVL_DATAPATH          0x024u
#define OVL_BG_FROM_UPSTREAM  (1u << 2)
#define OVL_ROI_BACKGROUND    0x028u
#define OVL_OPAQUE_BLACK      0xff000000u
#define OVL_SOURCE_ENABLE     0x02cu
#define OVL_LAYER_CONTROL     0x030u
#define OVL_LAYER_SIZE        0x038u
#define OVL_LAYER_POSITION    0x03cu
#define OVL_LAYER_PITCH_MSB   0x040u
#define OVL_LAYER_PITCH       0x044u
#define OVL_LAYER_ADDRESS     0xf40u
#define OVL_LAYER_ADDRESS_MSB 0xf4cu
#define OVL_LAYER_STRIDE      0x020u
#define OVL_LAYER_COUNT       4u
#define OVL_LAYER_CONSTANT_COLOR (1u << 28) /* CON_LSRC_RES: constant-color source */
#define OVL_LAYER_RGB_SWAP       (1u << 24) /* CON_RGB_SWAP: ABGR8888 / D3DDDIFMT_A8B8G8R8 (stock mediatek-drm.ko 0x01002000) */
#define OVL_LAYER_COLOR_BASE     0x25cu     /* DISP_REG_OVL_L0_CLR(n) = 0x25c + 4*n */
#define OVL_MISMATCHED_LAYOUT 0x30000700u /* non-memory source, flip, alpha (bit 24 RGB_SWAP permitted) */
#define OVL_FORMAT_MASK       0x0000f000u
#define OVL_FORMAT_XRGB8888   0x00002000u
#define OVL_PITCH_MSB_MASK    0x0001000fu /* second subbuffer or upper pitch bits */

#define DSI_STREAM_MODE_MASK  0x00000003u
#define DSI_NONCONTINUOUS     0x00130000u /* frame, mixed or sleep mode */

/* MT6789 DTS routes OVL0 through SUBSYS_1400XXXX and disp_dsi0_eof
 * through CMDQ_EVENT_DISP_DSI0_FRAME_DONE. The vendor mailbox uses shift 3. */
#define GCE_DSI0_FRAME_DONE   410u
#define GCE_SUBSYS_1400      1u
#define GCE_OVL0_SUBSYS_BASE  0x5000u
#define GCE_WFE              0x20u
#define GCE_WRITE_IMMEDIATE  0x90u
#define GCE_END              0x40u
#define GCE_RELATIVE_JUMP    0x10u
#define GCE_CLEAR_EVENT      0x80000000u
#define GCE_WAIT_AND_CLEAR   0x80008001u

static BOOLEAN MtkDispPrimaryIsAddressable(const MTK_DISP_PRIMARY *Primary)
{
    const UINT64 limit = 1ull << 32;
    if (!Primary->Width || Primary->Width > 0xfffu ||
        !Primary->Height || Primary->Height > 0xfffu ||
        Primary->Pitch < Primary->Width * 4u || Primary->Pitch > 0xffffu ||
        (Primary->Pitch & 3u) || !Primary->DisplayAddress ||
        (Primary->DisplayAddress & 3u) || Primary->DisplayAddress >= limit)
        return FALSE;

    const UINT64 span = (UINT64)(Primary->Height - 1u) * Primary->Pitch + Primary->Width * 4u;
    return span <= Primary->MappedBytes && span <= limit - Primary->DisplayAddress;
}

static BOOLEAN MtkDispPrepareOvlLayer(
    const MTK_DISP_PRIMARY *Current,
    const MTK_DISP_PRIMARY *Next,
    MTK_DISP_READ_OVL0 Read,
    void *Context,
    UINT32 HiddenLayerMask,
    MTK_DISP_OVL_FLIP *Flip)
{
    if (!Current || !Next || !Read || !Flip ||
        !MtkDispPrimaryIsAddressable(Current) || !MtkDispPrimaryIsAddressable(Next) ||
        Next->Width != Current->Width || Next->Height != Current->Height ||
        Next->Pitch != Current->Pitch)
        return FALSE;

    const UINT32 geometry = (Current->Height << 16) | Current->Width;
    const UINT32 enabled = Read(Context, OVL_SOURCE_ENABLE);
    const BOOLEAN constantBlackHidden = HiddenLayerMask != 0 && enabled == HiddenLayerMask;
    const UINT32 layerMask = HiddenLayerMask ? HiddenLayerMask : enabled;
    if ((HiddenLayerMask && enabled && !constantBlackHidden) || !(Read(Context, OVL_ENABLE) & 1u) ||
        (Read(Context, OVL_ROI_SIZE) & 0x0fff0fffu) != geometry)
        return FALSE;

    for (UINT32 layer = 0; layer < OVL_LAYER_COUNT; ++layer) {
        if (layerMask != (1u << layer))
            continue;

        const UINT32 offset = layer * OVL_LAYER_STRIDE;
        const UINT32 control = Read(Context, offset + OVL_LAYER_CONTROL);
        const UINT32 expectedControl = constantBlackHidden ? OVL_LAYER_CONSTANT_COLOR : 0u;
        if ((control & OVL_MISMATCHED_LAYOUT) != expectedControl ||
            (constantBlackHidden && Read(Context, OVL_LAYER_COLOR_BASE + layer * 4u) != OVL_OPAQUE_BLACK) ||
            (control & OVL_FORMAT_MASK) != OVL_FORMAT_XRGB8888 ||
            (Read(Context, OVL_DATAPATH) & (1u << (layer + 4u))) ||
            Read(Context, offset + OVL_LAYER_POSITION) ||
            Read(Context, offset + OVL_LAYER_SIZE) != geometry ||
            (Read(Context, offset + OVL_LAYER_PITCH_MSB) & OVL_PITCH_MSB_MASK) ||
            (Read(Context, offset + OVL_LAYER_PITCH) & 0xffffu) != Current->Pitch ||
            (Read(Context, offset + OVL_LAYER_ADDRESS_MSB) & 0xfu) ||
            Read(Context, offset + OVL_LAYER_ADDRESS) != Current->DisplayAddress)
            return FALSE;

        Flip->AddressOffset = offset + OVL_LAYER_ADDRESS;
        Flip->PreviousAddress = (UINT32)Current->DisplayAddress;
        Flip->NextAddress = (UINT32)Next->DisplayAddress;
        return TRUE;
    }
    return FALSE;
}

BOOLEAN MtkDispPrepareOvlFlip(
    const MTK_DISP_PRIMARY *Current, const MTK_DISP_PRIMARY *Next, MTK_DISP_READ_OVL0 Read,
    void *Context, MTK_DISP_OVL_FLIP *Flip)
{
    return MtkDispPrepareOvlLayer(Current, Next, Read, Context, 0, Flip);
}

BOOLEAN MtkDispPrepareTrackedOvlFlip(
    const MTK_DISP_PRIMARY *Current, const MTK_DISP_PRIMARY *Next, const MTK_DISP_MMIO *Ovl,
    UINT32 HiddenLayerMask, MTK_DISP_OVL_FLIP *Flip)
{
    return Ovl && MtkDispPrepareOvlLayer(Current, Next, Ovl->Read, Ovl->Context, HiddenLayerMask, Flip);
}

BOOLEAN MtkDispSetOvlLayerVisible(
    const MTK_DISP_MMIO *Ovl, const MTK_DISP_PRIMARY *Current, BOOLEAN Visible, UINT32 *HiddenLayerMask)
{
    MTK_DISP_OVL_FLIP layout;
    if (!Ovl || !Ovl->Read || !Ovl->Write || !HiddenLayerMask ||
        !MtkDispPrepareTrackedOvlFlip(Current, Current, Ovl, *HiddenLayerMask, &layout))
        return FALSE;
    if (Visible == !*HiddenLayerMask)
        return TRUE;

    const UINT32 layer = (layout.AddressOffset - OVL_LAYER_ADDRESS) / OVL_LAYER_STRIDE;
    const UINT32 offset = layer * OVL_LAYER_STRIDE;
    const UINT32 mask = 1u << layer;
    if (!Visible) {
        if (Ovl->Read(Ovl->Context, OVL_DATAPATH) & OVL_BG_FROM_UPSTREAM) {
            /* When OVL0 takes its background from upstream (OVL0_2L still holds
             * LK's vendor logo.img), keep the owned full-screen layer enabled as
             * a hardware constant-color opaque black layer so zero logo pixels
             * leak through and zero DRAM reads occur while blanked. */
            const UINT32 colorReg = OVL_LAYER_COLOR_BASE + layer * 4u;
            const UINT32 control = Ovl->Read(Ovl->Context, offset + OVL_LAYER_CONTROL);
            Ovl->Write(Ovl->Context, colorReg, OVL_OPAQUE_BLACK);
            Ovl->Write(Ovl->Context, offset + OVL_LAYER_CONTROL, control | OVL_LAYER_CONSTANT_COLOR);
            if (Ovl->Read(Ovl->Context, colorReg) != OVL_OPAQUE_BLACK ||
                !(Ovl->Read(Ovl->Context, offset + OVL_LAYER_CONTROL) & OVL_LAYER_CONSTANT_COLOR) ||
                Ovl->Read(Ovl->Context, OVL_SOURCE_ENABLE) != mask)
                return FALSE;
        } else {
            /* Local background path: force ROI background black and clear SRC_CON. */
            if (Ovl->Read(Ovl->Context, OVL_ROI_BACKGROUND) != OVL_OPAQUE_BLACK)
                Ovl->Write(Ovl->Context, OVL_ROI_BACKGROUND, OVL_OPAQUE_BLACK);
            Ovl->Write(Ovl->Context, OVL_SOURCE_ENABLE, 0);
            if (Ovl->Read(Ovl->Context, OVL_SOURCE_ENABLE) != 0)
                return FALSE;
        }
        *HiddenLayerMask = mask;
        return TRUE;
    }

    const UINT32 control = Ovl->Read(Ovl->Context, offset + OVL_LAYER_CONTROL);
    if (control & OVL_LAYER_CONSTANT_COLOR) {
        Ovl->Write(Ovl->Context, offset + OVL_LAYER_CONTROL, control & ~OVL_LAYER_CONSTANT_COLOR);
        if (Ovl->Read(Ovl->Context, offset + OVL_LAYER_CONTROL) & OVL_LAYER_CONSTANT_COLOR)
            return FALSE;
    }
    if (Ovl->Read(Ovl->Context, OVL_SOURCE_ENABLE) != mask) {
        Ovl->Write(Ovl->Context, OVL_SOURCE_ENABLE, mask);
        if (Ovl->Read(Ovl->Context, OVL_SOURCE_ENABLE) != mask)
            return FALSE;
    }
    *HiddenLayerMask = 0;
    return TRUE;
}

BOOLEAN MtkDispSetOvlRgbSwap(const MTK_DISP_MMIO *Ovl, BOOLEAN RgbSwap)
{
    if (!Ovl || !Ovl->Read || !Ovl->Write)
        return FALSE;

    const UINT32 enabled = Ovl->Read(Ovl->Context, OVL_SOURCE_ENABLE);
    for (UINT32 layer = 0; layer < OVL_LAYER_COUNT; ++layer) {
        if (enabled != (1u << layer))
            continue;
        const UINT32 reg = layer * OVL_LAYER_STRIDE + OVL_LAYER_CONTROL;
        const UINT32 cur = Ovl->Read(Ovl->Context, reg);
        const UINT32 next = RgbSwap ? (cur | OVL_LAYER_RGB_SWAP) : (cur & ~OVL_LAYER_RGB_SWAP);
        if (next != cur) {
            Ovl->Write(Ovl->Context, reg, next);
            (void)Ovl->Read(Ovl->Context, reg);
        }
        return TRUE;
    }
    return FALSE;
}

BOOLEAN MtkDispReadOvlPrimary(const MTK_DISP_MMIO *Ovl, MTK_DISP_PRIMARY *Primary)
{
    if (!Ovl || !Ovl->Read || !Primary)
        return FALSE;

    const UINT32 enabled = Ovl->Read(Ovl->Context, OVL_SOURCE_ENABLE);
    for (UINT32 layer = 0; layer < OVL_LAYER_COUNT; ++layer) {
        if (enabled != (1u << layer))
            continue;

        const UINT32 offset = layer * OVL_LAYER_STRIDE;
        const UINT32 size = Ovl->Read(Ovl->Context, OVL_LAYER_SIZE + offset);
        const UINT32 pitch = Ovl->Read(Ovl->Context, OVL_LAYER_PITCH + offset) & 0xffffu;
        const UINT32 height = size >> 16;
        const MTK_DISP_PRIMARY state = {
            Ovl->Read(Ovl->Context, OVL_LAYER_ADDRESS + offset), (UINT64)pitch * height,
            size & 0xffffu, height, pitch
        };
        MTK_DISP_OVL_FLIP layout;
        if (!MtkDispPrepareOvlFlip(&state, &state, Ovl->Read, Ovl->Context, &layout))
            return FALSE;
        *Primary = state;
        return TRUE;
    }
    return FALSE;
}

static UINT64 MtkDispGceCommand(UINT32 Opcode, UINT32 Subsystem, UINT32 Argument, UINT32 Value)
{
    return ((UINT64)Opcode << 56) | ((UINT64)Subsystem << 48) |
           ((UINT64)Argument << 32) | Value;
}

BOOLEAN MtkDispBuildDsi0VideoFlipPacket(
    const MTK_DISP_PRIMARY *Current,
    const MTK_DISP_PRIMARY *Next,
    UINT32 DsiModeControl,
    MTK_DISP_READ_OVL0 Read,
    void *Context,
    MTK_DISP_DSI0_FLIP_PACKET *Packet)
{
    MTK_DISP_OVL_FLIP flip;
    if (!Packet || !(DsiModeControl & DSI_STREAM_MODE_MASK) ||
        (DsiModeControl & DSI_NONCONTINUOUS) ||
        !MtkDispPrepareOvlFlip(Current, Next, Read, Context, &flip))
        return FALSE;

    Packet->Commands[0] = MtkDispGceCommand(GCE_WFE, 0, GCE_DSI0_FRAME_DONE, GCE_CLEAR_EVENT);
    Packet->Commands[1] = MtkDispGceCommand(GCE_WFE, 0, GCE_DSI0_FRAME_DONE, GCE_WAIT_AND_CLEAR);
    Packet->Commands[2] = MtkDispGceCommand(GCE_WRITE_IMMEDIATE, GCE_SUBSYS_1400,
                                          GCE_OVL0_SUBSYS_BASE + flip.AddressOffset, flip.NextAddress);
    Packet->Commands[3] = MtkDispGceCommand(GCE_END, 0, 0, 1);
    Packet->Commands[4] = MtkDispGceCommand(GCE_RELATIVE_JUMP, 0, 0, 1);
    return TRUE;
}
