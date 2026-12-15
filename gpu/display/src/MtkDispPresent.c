/* MT6789 OVL0-to-DSI0 video flip submission and completion.
 * Interrupt bits and W0C semantics come from the vendor OVL and DSI code.
 * SPDX-License-Identifier: MIT
 */
#include "mtk_disp_present.h"
#ifdef _KERNEL_MODE
#include <windef.h>
#include <d3dkmddi.h>
#endif

#define OVL_IRQ_STATUS       0x008u
#define OVL_ENABLE           0x00cu
#define OVL_SOURCE_ENABLE    0x02cu
#define OVL_ENABLE_BIT       1u
#define OVL_RUNNING_BYPASS   0x00400001u
#define OVL_FLOW_STATUS      0x240u
#define OVL_FLOW_FSM         0x3ffu
#define OVL_FLOW_FSM_IDLE    1u
#define OVL_FLOW_OUTPUT_VALID (1u << 12)
#define OVL_FLOW_OUTPUT_IDLE (1u << 15)
#define OVL_FLOW_RDMA_IDLE   (0xfu << 16)
#define OVL_FLOW_RESET       (1u << 20)
#define OVL_FLOW_RUNNING     (1u << 27)
#define OVL_FLOW_MASK        (OVL_FLOW_FSM | OVL_FLOW_OUTPUT_VALID | OVL_FLOW_OUTPUT_IDLE | \
                             OVL_FLOW_RDMA_IDLE | OVL_FLOW_RESET | OVL_FLOW_RUNNING)
#define OVL_FLOW_IDLE        (OVL_FLOW_FSM_IDLE | OVL_FLOW_OUTPUT_IDLE | OVL_FLOW_RDMA_IDLE)
#define LARB_BUSY_STATUS     0x000u
#define OVL_DRAIN_LIMIT_US   1000u
#define OVL_FRAME_DONE       (1u << 1)
#define OVL_SCANOUT_ERRORS   0x3fe4u /* underflow, RDMA EOF/SMI faults, abnormal SOF */
#define DSI_IRQ_ENABLE       0x008u
#define DSI_IRQ_STATUS       0x00cu
#define DSI_MODE_CONTROL     0x014u
#define DSI_VIDEO_MODE_BITS  0x00130003u
#define DSI_FRAME_DONE       (1u << 4)
#define DSI_SCANOUT_ERRORS   ((1u << 12) | (1u << 14))

/* Stock MT6789 MM0 gates for APB, OVL0, DSI0 and the LARB0 path. */
#define MM0_CLOCK_GATES       0x100u
#define MM0_APB_GATE          (1u << 1)
#define MM0_DSI0_GATE         (1u << 19)
#define MM0_DSI_REG_GATES     (MM0_APB_GATE | MM0_DSI0_GATE)
#define MM0_OVL_LARB_GATES    (MM0_APB_GATE | (1u << 2) | (1u << 11) | (1u << 17) | (1u << 22) | (1u << 24))
#define MM0_INHERITED_GATES   (MM0_OVL_LARB_GATES | MM0_DSI0_GATE)
#define DSI_VSA              0x020u
#define DSI_VBP              0x024u
#define DSI_VFP              0x028u
#define DSI_VACT             0x02cu
#define DSI_HSA_BYTES        0x050u
#define DSI_HBP_BYTES        0x054u
#define DSI_HFP_BYTES        0x058u
#define M4U_ROOT_ADDRESS_MASK 0xffffff80u
#define M4U_INVALIDATE_STATUS 0x020u
#define MDP0_CLOCK_GATES      0x100u
#define MDP0_LARB_GATES       ((1u << 6) | (1u << 7))
#define LARB_PORT_CONTROL     0x380u
#define MTK_DISP_SCANOUT_LIMIT (1ull << 32)

static BOOLEAN MtkDispOvlClocksReady(const MTK_DISP_MMIO *Config)
{
    return Config->Read && !(Config->Read(Config->Context, MM0_CLOCK_GATES) & MM0_OVL_LARB_GATES);
}

static BOOLEAN MtkDispWaitForOvlDrain(const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_OVL_PAUSE *Pause)
{
    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    Pause->Drained = FALSE;
    if (!ovl->Read || !ovl->StallOneMicrosecond || !larb->Read)
        return FALSE;

    const UINT32 disabled = Pause->SavedEnable & ~OVL_ENABLE_BIT;
    for (UINT32 attempt = 0; attempt <= OVL_DRAIN_LIMIT_US; ++attempt) {
        if (!MtkDispOvlClocksReady(config) || ovl->Read(ovl->Context, OVL_ENABLE) != disabled)
            return FALSE;
        const UINT32 flow = ovl->Read(ovl->Context, OVL_FLOW_STATUS);
        const UINT32 busy = larb->Read(larb->Context, LARB_BUSY_STATUS);
        if (flow == 0xffffffffu || busy == 0xffffffffu)
            return FALSE;
        if ((flow & OVL_FLOW_MASK) == OVL_FLOW_IDLE && !busy) {
            Pause->Drained = TRUE;
            return TRUE;
        }
        if (attempt != OVL_DRAIN_LIMIT_US)
            ovl->StallOneMicrosecond(ovl->Context);
    }
    return FALSE;
}

BOOLEAN MtkDispPauseOvlFetch(const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_OVL_PAUSE *Pause)
{
    if (!Registers || !Pause || Pause->MayBePaused || Pause->Drained)
        return FALSE;

    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    if (!ovl->Read || !ovl->Write || !ovl->StallOneMicrosecond || !larb->Read || !MtkDispOvlClocksReady(config))
        return FALSE;

    const UINT32 enabled = ovl->Read(ovl->Context, OVL_ENABLE);
    if (enabled == 0xffffffffu || (enabled & OVL_RUNNING_BYPASS) != OVL_RUNNING_BYPASS)
        return FALSE;

    Pause->SavedEnable = enabled;
    Pause->MayBePaused = TRUE;
    ovl->Write(ovl->Context, OVL_ENABLE, enabled & ~OVL_ENABLE_BIT);
    return MtkDispWaitForOvlDrain(Registers, Pause);
}

BOOLEAN MtkDispResumeOvlFetch(const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_OVL_PAUSE *Pause)
{
    if (!Registers || !Pause || !Pause->MayBePaused ||
        (Pause->SavedEnable & OVL_RUNNING_BYPASS) != OVL_RUNNING_BYPASS)
        return FALSE;

    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    if (!ovl->Read || !ovl->Write || !MtkDispOvlClocksReady(config))
        return FALSE;

    const UINT32 enabled = ovl->Read(ovl->Context, OVL_ENABLE);
    if (enabled != Pause->SavedEnable) {
        if (enabled != (Pause->SavedEnable & ~OVL_ENABLE_BIT))
            return FALSE;
        ovl->Write(ovl->Context, OVL_ENABLE, Pause->SavedEnable);
        if (ovl->Read(ovl->Context, OVL_ENABLE) != Pause->SavedEnable)
            return FALSE;
    }

    *Pause = (MTK_DISP_OVL_PAUSE){0};
    return TRUE;
}

static BOOLEAN MtkDispOvlStillDrained(const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_OVL_PAUSE *Pause)
{
    if (!Registers || !Pause || !Pause->MayBePaused || !Pause->Drained)
        return FALSE;

    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    return ovl->Read && larb->Read && larb->Write && MtkDispOvlClocksReady(config) &&
           ovl->Read(ovl->Context, OVL_ENABLE) == (Pause->SavedEnable & ~OVL_ENABLE_BIT) &&
           (ovl->Read(ovl->Context, OVL_FLOW_STATUS) & OVL_FLOW_MASK) == OVL_FLOW_IDLE &&
           larb->Read(larb->Context, LARB_BUSY_STATUS) == 0;
}

static UINT32 MtkDispOvlBank0Control(UINT32 DirectControl)
{
    return (DirectControl & ~MTK_DISP_OVL0_BANK_MASK) | MTK_DISP_OVL0_MMU_ENABLE;
}

BOOLEAN MtkDispEnableOvlM4uRoute(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_OVL_PAUSE *Pause,
    const MTK_DISP_PRIMARY *BootPrimary, const MTK_DISP_M4U_STORAGE *Storage,
    const MTK_DISP_M4U_ROOT_LEASE *Root, MTK_DISP_OVL_ROUTE_LEASE *Route)
{
    if (!BootPrimary || !Route || Route->MayBeTranslated ||
        !MtkDispOvlStillDrained(Registers, Pause) ||
        !MtkDispM4uIsIdentityRange(Storage, BootPrimary->DisplayAddress, BootPrimary->MappedBytes) ||
        !MtkDispM4uRootIsActive(&Registers->Region[MTK_DISP_REGION_IOMMU], Root, Storage))
        return FALSE;

    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    const UINT32 direct = larb->Read(larb->Context, MTK_DISP_OVL0_NONSEC_CON);
    if (direct & MTK_DISP_OVL0_MMU_ENABLE)
        return FALSE;

    const UINT32 bank0 = MtkDispOvlBank0Control(direct);
    Route->DirectControl = direct;
    Route->MayBeTranslated = TRUE;
    larb->Write(larb->Context, MTK_DISP_OVL0_NONSEC_CON, bank0);
    return larb->Read(larb->Context, MTK_DISP_OVL0_NONSEC_CON) == bank0;
}

BOOLEAN MtkDispRestoreOvlDirectRoute(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_OVL_PAUSE *Pause,
    MTK_DISP_OVL_ROUTE_LEASE *Route)
{
    if (!Route || !Route->MayBeTranslated || !MtkDispOvlStillDrained(Registers, Pause))
        return FALSE;

    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    const UINT32 selected = larb->Read(larb->Context, MTK_DISP_OVL0_NONSEC_CON);
    if (selected != Route->DirectControl) {
        if (selected != MtkDispOvlBank0Control(Route->DirectControl))
            return FALSE;
        larb->Write(larb->Context, MTK_DISP_OVL0_NONSEC_CON, Route->DirectControl);
        if (larb->Read(larb->Context, MTK_DISP_OVL0_NONSEC_CON) != Route->DirectControl)
            return FALSE;
    }

    *Route = (MTK_DISP_OVL_ROUTE_LEASE){0};
    return TRUE;
}

BOOLEAN MtkDispValidateDirectPostPrimary(
    const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *Ovl, const MTK_DISP_PRIMARY *BootPrimary)
{
    MTK_DISP_OVL_FLIP current;
    return Ovl && MtkDispOvl0BypassesM4u(Larb0) &&
           MtkDispPrepareOvlFlip(BootPrimary, BootPrimary, Ovl->Read, Ovl->Context, &current);
}

static BOOLEAN MtkDispValidVideoRange(UINT64 Address, UINT64 Bytes)
{
    return Address && Address < MTK_DISP_SCANOUT_LIMIT && Bytes && Bytes <= MTK_DISP_SCANOUT_LIMIT - Address;
}

static BOOLEAN MtkDispVideoOverlap(const MTK_DISP_PRIMARY *Primary, UINT64 Address, UINT64 Bytes)
{
    return Primary->MappedBytes && Address < Primary->DisplayAddress + Primary->MappedBytes &&
           Primary->DisplayAddress < Address + Bytes;
}

static BOOLEAN MtkDispSamePrimary(const MTK_DISP_PRIMARY *A, const MTK_DISP_PRIMARY *B)
{
    return A->DisplayAddress == B->DisplayAddress && A->MappedBytes == B->MappedBytes &&
           A->Width == B->Width && A->Height == B->Height && A->Pitch == B->Pitch;
}

BOOLEAN MtkDispTrackInitialPrimary(
    const MTK_DISP_MMIO *Ovl, const MTK_DISP_PRIMARY *Primary, MTK_DISP_VIDEO_PRESENT *Present)
{
    MTK_DISP_OVL_FLIP match;
    if (!Present || !Primary || !Ovl || !Ovl->Read || Present->Phase != MtkDispVideoIdle ||
        Present->Current.MappedBytes || Present->Pending.MappedBytes ||
        !MtkDispValidVideoRange(Primary->DisplayAddress, Primary->MappedBytes) ||
        (Ovl->Read(Ovl->Context, OVL_ENABLE) & OVL_RUNNING_BYPASS) != OVL_RUNNING_BYPASS ||
        !MtkDispPrepareOvlFlip(Primary, Primary, Ovl->Read, Ovl->Context, &match))
        return FALSE;

    Present->Current = *Primary;
    return TRUE;
}

static BOOLEAN MtkDispQuiescePostPrimary(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_POST_TAKEOVER *Takeover)
{
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    MTK_DISP_OVL_PAUSE *pause = &Takeover->Pause;
    if (!ovl->Read || !MtkDispOvlClocksReady(&Registers->Region[MTK_DISP_REGION_SYS_CONFIG]))
        return FALSE;

    if (pause->MayBePaused) {
        const UINT32 enabled = ovl->Read(ovl->Context, OVL_ENABLE);
        if (enabled == (pause->SavedEnable & ~OVL_ENABLE_BIT))
            return MtkDispOvlStillDrained(Registers, pause) || MtkDispWaitForOvlDrain(Registers, pause);
        if (enabled != pause->SavedEnable)
            return FALSE;
    }

    /* An unconfirmed resume can have restarted OVL. Check the live address
     * again and drain before changing translations. */
    MTK_DISP_OVL_FLIP match;
    if (!MtkDispPrepareOvlFlip(&Takeover->Primary, &Takeover->Primary, ovl->Read, ovl->Context, &match))
        return FALSE;
    *pause = (MTK_DISP_OVL_PAUSE){0};
    return MtkDispPauseOvlFetch(Registers, pause);
}

MTK_DISP_POST_RESULT MtkDispRestorePostScanout(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_M4U_ROOT_LEASE *Root,
    MTK_DISP_POST_TAKEOVER *Takeover, MTK_DISP_VIDEO_PRESENT *Present)
{
    if (!Registers || !Root || !Takeover || !Present || !Takeover->Primary.MappedBytes)
        return MtkDispPostRejected;
    if (Present->Phase != MtkDispVideoIdle || Present->Pending.MappedBytes ||
        (Present->Current.MappedBytes && !MtkDispSamePrimary(&Present->Current, &Takeover->Primary)))
        return MtkDispPostNeedsRecovery;

    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    const MTK_DISP_MMIO *m4u = &Registers->Region[MTK_DISP_REGION_IOMMU];
    if (Takeover->Route.MayBeTranslated || Root->CandidateMayBeReferenced) {
        if (!MtkDispQuiescePostPrimary(Registers, Takeover))
            return MtkDispPostNeedsRecovery;
        if (Takeover->Route.MayBeTranslated && !MtkDispRestoreOvlDirectRoute(Registers, &Takeover->Pause, &Takeover->Route))
            return MtkDispPostNeedsRecovery;
        if (!MtkDispOvl0BypassesM4u(larb) ||
            (Root->CandidateMayBeReferenced && MtkDispM4uRestoreRoot(m4u, Root) != MtkDispM4uRestored))
            return MtkDispPostNeedsRecovery;
    }

    if (Takeover->Pause.MayBePaused &&
        (!MtkDispOvlClocksReady(&Registers->Region[MTK_DISP_REGION_SYS_CONFIG]) ||
         !MtkDispOvl0BypassesM4u(larb) || !MtkDispResumeOvlFetch(Registers, &Takeover->Pause)))
        return MtkDispPostNeedsRecovery;

    *Takeover = (MTK_DISP_POST_TAKEOVER){0};
    *Present = (MTK_DISP_VIDEO_PRESENT){0};
    return MtkDispPostRestored;
}

MTK_DISP_POST_RESULT MtkDispTakeOverPostScanout(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_PRIMARY *Post,
    UINT32 ExpectedRoot, const MTK_DISP_M4U_STORAGE *Storage, MTK_DISP_M4U_ROOT_LEASE *Root,
    MTK_DISP_POST_TAKEOVER *Takeover, MTK_DISP_VIDEO_PRESENT *Present)
{
    if (!Registers || !Post || !Root || !Takeover || !Present || Root->CandidateMayBeReferenced ||
        Takeover->Primary.MappedBytes || Takeover->Pause.MayBePaused || Takeover->Route.MayBeTranslated ||
        Present->Phase != MtkDispVideoIdle || Present->Pending.MappedBytes || Present->Current.MappedBytes)
        return MtkDispPostRejected;

    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    const MTK_DISP_MMIO *m4u = &Registers->Region[MTK_DISP_REGION_IOMMU];
    MTK_DISP_VIDEO_PRESENT initial = {0};
    if (!larb->Write || !MtkDispOvlClocksReady(config) || !MtkDispOvl0BypassesM4u(larb) ||
        !MtkDispTrackInitialPrimary(ovl, Post, &initial) ||
        !MtkDispM4uIsIdentityRange(Storage, Post->DisplayAddress, Post->MappedBytes))
        return MtkDispPostRejected;

    Takeover->Primary = *Post;
    if (!MtkDispPauseOvlFetch(Registers, &Takeover->Pause) ||
        MtkDispM4uPublishRoot(m4u, Root, ExpectedRoot, Storage) != MtkDispM4uPublished ||
        !MtkDispEnableOvlM4uRoute(Registers, &Takeover->Pause, Post, Storage, Root, &Takeover->Route) ||
        !MtkDispResumeOvlFetch(Registers, &Takeover->Pause))
        return MtkDispRestorePostScanout(Registers, Root, Takeover, Present);

    *Present = initial;
    return MtkDispPostActive;
}

BOOLEAN MtkDispCanPageVideoRange(const MTK_DISP_VIDEO_PRESENT *Present, UINT64 Iova, UINT64 Bytes)
{
    return Present && Present->Phase != MtkDispVideoUncertain && Present->Current.MappedBytes &&
           MtkDispValidVideoRange(Iova, Bytes) && !MtkDispVideoOverlap(&Present->Current, Iova, Bytes) &&
           !MtkDispVideoOverlap(&Present->Pending, Iova, Bytes) &&
           !MtkDispVideoOverlap(&Present->RestoreAlternate, Iova, Bytes) &&
           !MtkDispVideoOverlap(&Present->Queued, Iova, Bytes);
}

static BOOLEAN MtkDispVideoIoValid(const MTK_DISP_VIDEO_IO *Io)
{
    return Io && Io->Gce && Io->Ovl && Io->Dsi &&
           Io->Ovl->Read && Io->Ovl->Write && Io->Dsi->Read && Io->Dsi->Write;
}

static BOOLEAN MtkDispVideoLinkHealthy(const MTK_DISP_VIDEO_IO *Io, UINT32 Mode)
{
    const UINT32 enable = Io->Ovl->Read(Io->Ovl->Context, OVL_ENABLE);
    return enable != 0xffffffffu && (enable & OVL_RUNNING_BYPASS) == OVL_RUNNING_BYPASS &&
           (Io->Dsi->Read(Io->Dsi->Context, DSI_MODE_CONTROL) & DSI_VIDEO_MODE_BITS) == Mode &&
           !(Io->Ovl->Read(Io->Ovl->Context, OVL_IRQ_STATUS) & OVL_SCANOUT_ERRORS) &&
           !(Io->Dsi->Read(Io->Dsi->Context, DSI_IRQ_STATUS) & DSI_SCANOUT_ERRORS);
}

BOOLEAN MtkDispInspectInheritedVideo(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_PANEL_DESC *Panel,
    MTK_DISP_INHERITED_VIDEO *Inherited)
{
    if (!Registers || !Panel || !Inherited)
        return FALSE;

    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_MMIO *dsi = &Registers->Region[MTK_DISP_REGION_DSI0];
    const MTK_DISP_MMIO *m4u = &Registers->Region[MTK_DISP_REGION_IOMMU];
    if (!config->Read || !larb->Read || !ovl->Read || !dsi->Read)
        return FALSE;

    MTK_DISP_INHERITED_VIDEO state = {0};
    state.ClockGates = config->Read(config->Context, MM0_CLOCK_GATES);
    if (state.ClockGates & MM0_INHERITED_GATES) {
        *Inherited = state;
        return FALSE;
    }
    if (MtkDispOvl0BypassesM4u(larb)) {
        state.Route = MtkDispOvlRouteDirect;
    } else if (MtkDispOvl0RoutesToM4uBank0(larb) && m4u->Read) {
        state.Route = MtkDispOvlRouteBank0;
    }

    state.DsiMode = dsi->Read(dsi->Context, DSI_MODE_CONTROL) & DSI_VIDEO_MODE_BITS;
    const MTK_DISP_VIDEO_IO io = {NULL, ovl, dsi};
    if (!(state.DsiMode & 3u) || (state.DsiMode & ~3u) || !MtkDispVideoLinkHealthy(&io, state.DsiMode) ||
        !MtkDispReadOvlPrimary(ovl, &state.Primary)) {
        *Inherited = state;
        return FALSE;
    }
    if (state.Route == MtkDispOvlRouteBank0)
        state.RawM4uRoot = m4u->Read(m4u->Context, 0);

    state.VSyncLines = dsi->Read(dsi->Context, DSI_VSA);
    state.VBackPorch = dsi->Read(dsi->Context, DSI_VBP);
    state.VFrontPorch = dsi->Read(dsi->Context, DSI_VFP);
    state.VActive = dsi->Read(dsi->Context, DSI_VACT);
    state.HSyncBytes = dsi->Read(dsi->Context, DSI_HSA_BYTES);
    state.HBackPorchBytes = dsi->Read(dsi->Context, DSI_HBP_BYTES);
    state.HFrontPorchBytes = dsi->Read(dsi->Context, DSI_HFP_BYTES);
    *Inherited = state;
    const BOOLEAN route = state.Route == MtkDispOvlRouteDirect ||
        (state.Route == MtkDispOvlRouteBank0 && state.RawM4uRoot != 0xffffffffu &&
         (state.RawM4uRoot & M4U_ROOT_ADDRESS_MASK));
    return route && state.Primary.Width == Panel->Timing.Width && state.Primary.Height == Panel->Timing.Height &&
           state.VSyncLines == Panel->Timing.VSyncLen && state.VBackPorch == Panel->Timing.VBackPorch &&
           state.VFrontPorch == Panel->Timing.VFrontPorch && state.VActive == Panel->Timing.Height &&
           state.HSyncBytes != 0xffffffffu && state.HBackPorchBytes != 0xffffffffu && state.HFrontPorchBytes != 0xffffffffu;
}

BOOLEAN MtkDispCheckDirectDisplayRequesters(const MTK_DISP_VIDEO_REGISTERS *Registers)
{
    if (!Registers)
        return FALSE;
    const MTK_DISP_MMIO *mm = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *mdp = &Registers->Region[MTK_DISP_REGION_MDP_CONFIG];
    const MTK_DISP_MMIO *m4u = &Registers->Region[MTK_DISP_REGION_IOMMU];
    if (!MtkDispOvlClocksReady(mm) || !mdp->Read || !m4u->Read ||
        (mdp->Read(mdp->Context, MDP0_CLOCK_GATES) & MDP0_LARB_GATES) ||
        (m4u->Read(m4u->Context, 0) & M4U_ROOT_ADDRESS_MASK) ||
        (m4u->Read(m4u->Context, M4U_INVALIDATE_STATUS) & 3u))
        return FALSE;

    static const struct { UINT32 Region, Ports; } larbs[] = {
        {MTK_DISP_REGION_SMI_LARB0, 4}, {MTK_DISP_REGION_SMI_LARB1, 5}, {MTK_DISP_REGION_SMI_LARB2, 5},
    };
    for (SIZE_T i = 0; i < sizeof(larbs) / sizeof(larbs[0]); ++i) {
        const MTK_DISP_MMIO *larb = &Registers->Region[larbs[i].Region];
        if (!larb->Read)
            return FALSE;
        const UINT32 before = larb->Read(larb->Context, LARB_BUSY_STATUS);
        if (before == 0xffffffffu || (i && before))
            return FALSE;
        for (UINT32 port = 0; port < larbs[i].Ports; ++port)
            if (larb->Read(larb->Context, LARB_PORT_CONTROL + port * sizeof(UINT32)) & MTK_DISP_OVL0_MMU_ENABLE)
                return FALSE;
        const UINT32 after = larb->Read(larb->Context, LARB_BUSY_STATUS);
        if (after == 0xffffffffu || (i && after))
            return FALSE;
    }
    return MtkDispOvlClocksReady(mm) && !(mdp->Read(mdp->Context, MDP0_CLOCK_GATES) & MDP0_LARB_GATES) &&
           !(m4u->Read(m4u->Context, 0) & M4U_ROOT_ADDRESS_MASK) &&
           !(m4u->Read(m4u->Context, M4U_INVALIDATE_STATUS) & 3u);
}

MTK_DISP_VIDEO_RESULT MtkDispQueueVideoPresent(
    const MTK_DISP_VIDEO_IO *Io, MTK_DISP_VIDEO_PRESENT *Present,
    MTK_DISP_GCE_FLIP *GceFlip, MTK_DISP_DSI0_FLIP_PACKET *Packet, UINT64 PacketAddress,
    const MTK_DISP_PRIMARY *Current, const MTK_DISP_PRIMARY *Next, UINT32 Priority)
{
    if (!MtkDispVideoIoValid(Io) || !Present || !GceFlip || !Packet || !Current || !Next ||
        Present->Phase != MtkDispVideoIdle || Present->Pending.MappedBytes || GceFlip->InFlight ||
        !MtkDispValidVideoRange(Current->DisplayAddress, Current->MappedBytes) ||
        !MtkDispValidVideoRange(Next->DisplayAddress, Next->MappedBytes))
        return MtkDispVideoRejected;
    const BOOLEAN alreadyCurrent = MtkDispSamePrimary(Current, Next);
    if (alreadyCurrent ? !Present->Current.MappedBytes :
                         MtkDispVideoOverlap(Current, Next->DisplayAddress, Next->MappedBytes))
        return MtkDispVideoRejected;
    if (Present->Current.MappedBytes && !MtkDispSamePrimary(&Present->Current, Current))
        return MtkDispVideoRejected;

    const UINT32 mode = Io->Dsi->Read(Io->Dsi->Context, DSI_MODE_CONTROL) & DSI_VIDEO_MODE_BITS;
    MTK_DISP_OVL_FLIP address;
    if (!(mode & 3u) || (mode & ~3u) || !MtkDispVideoLinkHealthy(Io, mode) ||
        !MtkDispPrepareOvlFlip(Current, Next, Io->Ovl->Read, Io->Ovl->Context, &address))
        return MtkDispVideoRejected;
    if (alreadyCurrent)
        return MtkDispVideoAlreadyCurrent;
    if (!MtkDispBuildDsi0VideoFlipPacket(Current, Next, mode, Io->Ovl->Read, Io->Ovl->Context, Packet))
        return MtkDispVideoRejected;

#ifdef _KERNEL_MODE
    KeMemoryBarrier();
#endif
    const MTK_DISP_GCE_RESULT submitted = MtkDispGceSubmitFlip(Io->Gce, GceFlip, PacketAddress, Priority);
    if (submitted != MtkDispGceSubmitted && submitted != MtkDispGceUnsafe)
        return MtkDispVideoRejected;

    Present->Address = address;
    Present->Current = *Current;
    Present->Pending = *Next;
    Present->DsiMode = mode;
    if (submitted == MtkDispGceUnsafe) {
        Present->Phase = MtkDispVideoUncertain;
        return MtkDispVideoNeedsRecovery;
    }
    Present->Phase = MtkDispVideoWaitGce;
    return MtkDispVideoPending;
}

static MTK_DISP_VIDEO_RESULT MtkDispVideoFault(MTK_DISP_VIDEO_PRESENT *Present)
{
    Present->Queued = (MTK_DISP_PRIMARY){0};
    Present->Phase = MtkDispVideoUncertain;
    return MtkDispVideoNeedsRecovery;
}

static MTK_DISP_VIDEO_RESULT MtkDispAdvanceVideoPresent(
    const MTK_DISP_VIDEO_IO *Io, MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_FLIP *GceFlip,
    BOOLEAN CapturedDsiFrame)
{
    if (!MtkDispVideoIoValid(Io) || !Present || !GceFlip || Present->Phase == MtkDispVideoIdle)
        return MtkDispVideoRejected;
    if (Present->Phase == MtkDispVideoUncertain || !MtkDispVideoLinkHealthy(Io, Present->DsiMode))
        return MtkDispVideoFault(Present);

    if (Present->Phase == MtkDispVideoWaitGce) {
        const MTK_DISP_GCE_RESULT result = CapturedDsiFrame ?
            MtkDispGceCompleteFlipAtInterrupt(Io->Gce, GceFlip) : MtkDispGceCompleteFlip(Io->Gce, GceFlip);
        if (result == MtkDispGcePending)
            return MtkDispVideoPending;
        if (result != MtkDispGceExecuted)
            return MtkDispVideoFault(Present);
        Present->Phase = MtkDispVideoWaitWorkingAddress;
    }

    const UINT32 working = Io->Ovl->Read(Io->Ovl->Context, Present->Address.AddressOffset);
    if (Present->Phase == MtkDispVideoWaitWorkingAddress) {
        if (working == Present->Address.PreviousAddress)
            return MtkDispVideoPending;
        if (working != Present->Address.NextAddress)
            return MtkDispVideoFault(Present);

        Io->Ovl->Write(Io->Ovl->Context, OVL_IRQ_STATUS, ~OVL_FRAME_DONE);
        Io->Dsi->Write(Io->Dsi->Context, DSI_IRQ_STATUS, ~DSI_FRAME_DONE);
        if (!(Io->Ovl->Read(Io->Ovl->Context, OVL_IRQ_STATUS) & OVL_FRAME_DONE) &&
            !(Io->Dsi->Read(Io->Dsi->Context, DSI_IRQ_STATUS) & DSI_FRAME_DONE))
            Present->Phase = MtkDispVideoWaitFrame;
        return MtkDispVideoPending;
    }

    if (Present->Phase != MtkDispVideoWaitFrame || working != Present->Address.NextAddress)
        return MtkDispVideoFault(Present);
    if (!(Io->Ovl->Read(Io->Ovl->Context, OVL_IRQ_STATUS) & OVL_FRAME_DONE) ||
        (!CapturedDsiFrame && !(Io->Dsi->Read(Io->Dsi->Context, DSI_IRQ_STATUS) & DSI_FRAME_DONE)))
        return MtkDispVideoPending;
    if (!MtkDispVideoLinkHealthy(Io, Present->DsiMode) ||
        Io->Ovl->Read(Io->Ovl->Context, Present->Address.AddressOffset) != Present->Address.NextAddress)
        return MtkDispVideoFault(Present);

    Io->Ovl->Write(Io->Ovl->Context, OVL_IRQ_STATUS, ~OVL_FRAME_DONE);
    if (!CapturedDsiFrame)
        Io->Dsi->Write(Io->Dsi->Context, DSI_IRQ_STATUS, ~DSI_FRAME_DONE);
    Present->Current = Present->Pending;
    Present->Pending = (MTK_DISP_PRIMARY){0};
    Present->Phase = MtkDispVideoIdle;
    return MtkDispVideoScanoutObserved;
}

MTK_DISP_VIDEO_RESULT MtkDispObserveVideoPresent(
    const MTK_DISP_VIDEO_IO *Io, MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_FLIP *GceFlip)
{
    return MtkDispAdvanceVideoPresent(Io, Present, GceFlip, FALSE);
}

MTK_DISP_VIDEO_RESULT MtkDispReturnToPostPrimary(
    const MTK_DISP_VIDEO_IO *Io, MTK_DISP_VIDEO_PRESENT *Present,
    MTK_DISP_GCE_FLIP *GceFlip, MTK_DISP_DSI0_FLIP_PACKET *Packet, UINT64 PacketAddress,
    const MTK_DISP_PRIMARY *Post)
{
    if (!MtkDispVideoIoValid(Io) || !Present || !GceFlip || !Packet || !Post ||
        !MtkDispValidVideoRange(Post->DisplayAddress, Post->MappedBytes))
        return MtkDispVideoRejected;

    const UINT32 enabled = Io->Dsi->Read(Io->Dsi->Context, DSI_IRQ_ENABLE);
    if (enabled == 0xffffffffu || (enabled & DSI_FRAME_DONE))
        return MtkDispVideoRejected;

    if (Present->Phase != MtkDispVideoIdle) {
        const MTK_DISP_VIDEO_RESULT result = MtkDispObserveVideoPresent(Io, Present, GceFlip);
        if (result != MtkDispVideoScanoutObserved)
            return result;
        return MtkDispSamePrimary(&Present->Current, Post) ? MtkDispVideoScanoutObserved : MtkDispVideoPending;
    }

    return MtkDispQueueVideoPresent(Io, Present, GceFlip, Packet, PacketAddress, &Present->Current, Post, 0);
}

static BOOLEAN MtkDispHandleDsiFrameInterrupt(const MTK_DISP_MMIO *Dsi, BOOLEAN *Cleared)
{
    if (!Dsi || !Dsi->Read || !Dsi->Write)
        return FALSE;
    const UINT32 enabled = Dsi->Read(Dsi->Context, DSI_IRQ_ENABLE);
    if (enabled == 0xffffffffu || !(enabled & DSI_FRAME_DONE))
        return FALSE;
    const UINT32 status = Dsi->Read(Dsi->Context, DSI_IRQ_STATUS);
    if (status == 0xffffffffu || !(status & DSI_FRAME_DONE))
        return FALSE;

    Dsi->Write(Dsi->Context, DSI_IRQ_STATUS, ~DSI_FRAME_DONE);
    const UINT32 remaining = Dsi->Read(Dsi->Context, DSI_IRQ_STATUS);
    if (Cleared)
        *Cleared = !(remaining & DSI_FRAME_DONE);
    return TRUE;
}

BOOLEAN MtkDispAcknowledgeDsiFrameInterrupt(const MTK_DISP_MMIO *Dsi)
{
    return MtkDispHandleDsiFrameInterrupt(Dsi, NULL);
}

MTK_DISP_DSI_ARM_RESULT MtkDispArmDsiFrameInterrupt(
    const MTK_DISP_VIDEO_REGISTERS *Registers, UINT32 VideoMode)
{
    if (!Registers || !VideoMode || VideoMode > 3u)
        return MtkDispDsiArmRejected;
    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_MMIO *dsi = &Registers->Region[MTK_DISP_REGION_DSI0];
    const MTK_DISP_VIDEO_IO io = {NULL, ovl, dsi};
    if (!config->Read || !ovl->Read || !dsi->Read || !dsi->Write ||
        (config->Read(config->Context, MM0_CLOCK_GATES) & MM0_INHERITED_GATES) ||
        dsi->Read(dsi->Context, DSI_IRQ_ENABLE) != 0 || !MtkDispVideoLinkHealthy(&io, VideoMode))
        return MtkDispDsiArmRejected;

    /* Only fresh frames may contribute to the interrupt cadence. Preserve
     * every other DSI status bit, including underrun and FIFO faults. */
    dsi->Write(dsi->Context, DSI_IRQ_STATUS, ~DSI_FRAME_DONE);
    if (dsi->Read(dsi->Context, DSI_IRQ_STATUS) & (DSI_FRAME_DONE | DSI_SCANOUT_ERRORS))
        return MtkDispDsiArmRejected;

    dsi->Write(dsi->Context, DSI_IRQ_ENABLE, DSI_FRAME_DONE);
    return dsi->Read(dsi->Context, DSI_IRQ_ENABLE) == DSI_FRAME_DONE ?
           MtkDispDsiArmActive : MtkDispDsiArmUnconfirmed;
}

BOOLEAN MtkDispMaskDsiFrameInterrupt(const MTK_DISP_MMIO *Dsi)
{
    if (!Dsi || !Dsi->Read || !Dsi->Write)
        return FALSE;
    const UINT32 enabled = Dsi->Read(Dsi->Context, DSI_IRQ_ENABLE);
    if (enabled == 0xffffffffu)
        return FALSE;
    const UINT32 masked = enabled & ~DSI_FRAME_DONE;
    if (enabled != masked)
        Dsi->Write(Dsi->Context, DSI_IRQ_ENABLE, masked);
    return Dsi->Read(Dsi->Context, DSI_IRQ_ENABLE) == masked;
}

static BOOLEAN MtkDispDirectPathReady(const MTK_DISP_VIDEO_REGISTERS *Registers, UINT32 Mode)
{
    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_MMIO *dsi = &Registers->Region[MTK_DISP_REGION_DSI0];
    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    if (!Mode || Mode > 3u || !config->Read || !ovl->Read || !ovl->Write || !dsi->Read ||
        (config->Read(config->Context, MM0_CLOCK_GATES) & MM0_INHERITED_GATES))
        return FALSE;
    const UINT32 enable = ovl->Read(ovl->Context, OVL_ENABLE);
    return enable != 0xffffffffu && (enable & OVL_RUNNING_BYPASS) == OVL_RUNNING_BYPASS &&
           (dsi->Read(dsi->Context, DSI_MODE_CONTROL) & DSI_VIDEO_MODE_BITS) == Mode &&
           MtkDispOvl0BypassesM4u(larb);
}

BOOLEAN MtkDispPrepareDirectTrial(
    const MTK_DISP_VIDEO_REGISTERS *Registers, const MTK_DISP_PRIMARY *Post,
    const MTK_DISP_PRIMARY *Buffer, UINT32 VideoMode, MTK_DISP_DIRECT_TRIAL *Trial)
{
    if (!Registers || !Post || !Buffer || !Trial || Trial->Phase != MtkDispTrialIdle ||
        !MtkDispValidVideoRange(Post->DisplayAddress, Post->MappedBytes) ||
        !MtkDispValidVideoRange(Buffer->DisplayAddress, Buffer->MappedBytes) ||
        MtkDispVideoOverlap(Post, Buffer->DisplayAddress, Buffer->MappedBytes) ||
        !MtkDispDirectPathReady(Registers, VideoMode))
        return FALSE;

    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_VIDEO_IO io = {NULL, ovl, &Registers->Region[MTK_DISP_REGION_DSI0]};
    MTK_DISP_OVL_FLIP address;
    if (!MtkDispVideoLinkHealthy(&io, VideoMode) ||
        !MtkDispPrepareOvlFlip(Post, Buffer, ovl->Read, ovl->Context, &address))
        return FALSE;

    *Trial = (MTK_DISP_DIRECT_TRIAL){*Post, *Buffer, address, VideoMode, 0, MtkDispTrialReady};
    return TRUE;
}

BOOLEAN MtkDispDirectTrialReferencesBuffer(const MTK_DISP_DIRECT_TRIAL *Trial)
{
    return Trial && (Trial->Phase == MtkDispTrialBufferPending || Trial->Phase == MtkDispTrialPostPending);
}

void MtkDispAdvanceDirectTrial(const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_DIRECT_TRIAL *Trial)
{
    if (!Registers || !Trial || Trial->Phase == MtkDispTrialIdle || Trial->Phase == MtkDispTrialRestored ||
        !MtkDispDirectPathReady(Registers, Trial->VideoMode))
        return;

    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_VIDEO_IO io = {NULL, ovl, &Registers->Region[MTK_DISP_REGION_DSI0]};
    const UINT32 working = ovl->Read(ovl->Context, Trial->Address.AddressOffset);
    const BOOLEAN post = working == Trial->Address.PreviousAddress;
    if (!post && working != Trial->Address.NextAddress)
        return;
    const MTK_DISP_PRIMARY *visible = post ? &Trial->Post : &Trial->Buffer;
    MTK_DISP_OVL_FLIP readback;
    if (!MtkDispPrepareOvlFlip(visible, &Trial->Post, ovl->Read, ovl->Context, &readback) ||
        readback.AddressOffset != Trial->Address.AddressOffset)
        return;

    const UINT32 ovlStatus = ovl->Read(ovl->Context, OVL_IRQ_STATUS);
    if (ovlStatus == 0xffffffffu)
        return;
    if (Trial->Phase == MtkDispTrialReady) {
        if (!post || !MtkDispVideoLinkHealthy(&io, Trial->VideoMode))
            return;
        ovl->Write(ovl->Context, OVL_IRQ_STATUS, ~OVL_FRAME_DONE);
        if (ovl->Read(ovl->Context, OVL_IRQ_STATUS) & OVL_FRAME_DONE)
            return;
        Trial->Phase = MtkDispTrialBufferPending;
        ovl->Write(ovl->Context, readback.AddressOffset, Trial->Address.NextAddress);
        (void)ovl->Read(ovl->Context, readback.AddressOffset);
        return;
    }

    if (Trial->Phase == MtkDispTrialBufferPending && !post && (ovlStatus & OVL_FRAME_DONE) &&
        MtkDispVideoLinkHealthy(&io, Trial->VideoMode))
        Trial->ObservedAddress = working;

    if (Trial->Phase == MtkDispTrialPostPending && post && (ovlStatus & OVL_FRAME_DONE)) {
        Trial->Phase = MtkDispTrialRestored;
        return;
    }

    /* Recheck a fresh OVL frame after restoring the address, even when the
     * trial write was never visible. A delayed restore is retried at EOF. */
    ovl->Write(ovl->Context, OVL_IRQ_STATUS, ~OVL_FRAME_DONE);
    if (!(ovl->Read(ovl->Context, OVL_IRQ_STATUS) & OVL_FRAME_DONE))
        Trial->Phase = MtkDispTrialPostPending;
    if (!post) {
        ovl->Write(ovl->Context, readback.AddressOffset, Trial->Address.PreviousAddress);
        (void)ovl->Read(ovl->Context, readback.AddressOffset);
    }
}

MTK_DISP_VIDEO_RESULT MtkDispQueueDirectVideoPresent(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present,
    const MTK_DISP_PRIMARY *Next, BOOLEAN ReportAtVblank)
{
    if (!Registers || !Present || !Next || Present->Phase != MtkDispVideoIdle ||
        Present->VisibilityPhase != MtkDispVisibilityIdle ||
        Present->Pending.MappedBytes || !MtkDispDirectPathReady(Registers, Present->DsiMode) ||
        !MtkDispValidVideoRange(Present->Current.DisplayAddress, Present->Current.MappedBytes) ||
        !MtkDispValidVideoRange(Next->DisplayAddress, Next->MappedBytes))
        return MtkDispVideoRejected;

    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_VIDEO_IO io = {NULL, ovl, &Registers->Region[MTK_DISP_REGION_DSI0]};
    MTK_DISP_OVL_FLIP flip;
    const BOOLEAN same = MtkDispSamePrimary(&Present->Current, Next);
    /* Direct OVL0 bypass spans one permanently mapped contiguous segment;
     * VidMm can legally relocate a ModeChange primary to an address that
     * overlaps the retiring surface (e.g. returning from 800x600 to 1920x1200).
     * Rejecting that flip deadlocks dxgkrnl into a visibility hide/show flicker loop. */
    if (!MtkDispVideoLinkHealthy(&io, Present->DsiMode) ||
        !MtkDispPrepareTrackedOvlFlip(&Present->Current, Next, ovl, Present->HiddenLayerMask, &flip))
        return MtkDispVideoRejected;
    if (same)
        return MtkDispVideoAlreadyCurrent;

    Present->Address = flip;
    Present->Pending = *Next;
    Present->RestoreAlternate = (MTK_DISP_PRIMARY){0};
    Present->Queued = (MTK_DISP_PRIMARY){0};
    Present->ReportFlipAtVblank = ReportAtVblank;
    Present->Phase = MtkDispVideoWaitDsiWrite;
    return MtkDispVideoPending;
}

MTK_DISP_VIDEO_RESULT MtkDispQueueDirectPipelinedPresent(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present,
    const MTK_DISP_PRIMARY *Next)
{
    if (!Registers || !Present || !Next)
        return MtkDispVideoRejected;
    if (Present->Phase == MtkDispVideoIdle)
        return MtkDispQueueDirectVideoPresent(Registers, Present, Next, FALSE);
    if (Present->Phase != MtkDispVideoWaitFrame ||
        Present->VisibilityPhase != MtkDispVisibilityIdle ||
        !Present->Pending.MappedBytes ||
        !MtkDispDirectPathReady(Registers, Present->DsiMode) ||
        !MtkDispValidVideoRange(Present->Pending.DisplayAddress, Present->Pending.MappedBytes) ||
        !MtkDispValidVideoRange(Next->DisplayAddress, Next->MappedBytes))
        return MtkDispVideoRejected;

    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_VIDEO_IO io = {NULL, ovl, &Registers->Region[MTK_DISP_REGION_DSI0]};
    if (Next->Width != Present->Pending.Width || Next->Height != Present->Pending.Height ||
        Next->Pitch != Present->Pending.Pitch || Next->MappedBytes != Present->Pending.MappedBytes ||
        !MtkDispVideoLinkHealthy(&io, Present->DsiMode))
        return MtkDispVideoRejected;

    const BOOLEAN sameAsPending = MtkDispSamePrimary(&Present->Pending, Next);
    if (!sameAsPending && MtkDispVideoOverlap(&Present->Pending, Next->DisplayAddress, Next->MappedBytes))
        return MtkDispVideoRejected;
    if (sameAsPending) {
        Present->Queued = (MTK_DISP_PRIMARY){0};
        return MtkDispVideoAlreadyCurrent;
    }

    Present->Queued = *Next;
    return MtkDispVideoPending;
}

BOOLEAN MtkDispQueueDirectPostRestore(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present,
    const MTK_DISP_PRIMARY *Post)
{
    if (!Registers || !Present || !Post || !Present->Current.MappedBytes ||
        Present->VisibilityPhase != MtkDispVisibilityIdle ||
        !MtkDispValidVideoRange(Post->DisplayAddress, Post->MappedBytes) ||
        !MtkDispDirectPathReady(Registers, Present->DsiMode))
        return FALSE;

    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_VIDEO_IO io = {NULL, ovl, &Registers->Region[MTK_DISP_REGION_DSI0]};
    MTK_DISP_PRIMARY visible = Present->Current;
    MTK_DISP_PRIMARY alternate = Present->Pending;
    MTK_DISP_OVL_FLIP flip;
    if (!MtkDispVideoLinkHealthy(&io, Present->DsiMode))
        return FALSE;
    if (!MtkDispPrepareTrackedOvlFlip(&visible, Post, ovl, Present->HiddenLayerMask, &flip)) {
        visible = Present->Pending;
        if (!MtkDispPrepareTrackedOvlFlip(&visible, Post, ovl, Present->HiddenLayerMask, &flip))
            return FALSE;
        alternate = Present->Current;
    }

    /* A canceled flip may still be pending in the hardware. Explicitly
     * program POST again and wait for its frame even if POST reads back now. */
    Present->Address = flip;
    Present->Current = visible;
    Present->Pending = *Post;
    Present->RestoreAlternate = alternate;
    Present->Queued = (MTK_DISP_PRIMARY){0};
    Present->ReportFlipAtVblank = FALSE;
    Present->Phase = MtkDispVideoWaitDsiWrite;
    return TRUE;
}

MTK_DISP_VIDEO_RESULT MtkDispQueueDirectVisibility(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present, BOOLEAN Visible)
{
    if (!Registers || !Present || Present->Phase != MtkDispVideoIdle ||
        Present->VisibilityPhase != MtkDispVisibilityIdle ||
        !MtkDispDirectPathReady(Registers, Present->DsiMode))
        return MtkDispVideoRejected;

    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_VIDEO_IO io = {NULL, ovl, &Registers->Region[MTK_DISP_REGION_DSI0]};
    MTK_DISP_OVL_FLIP layout;
    if (!MtkDispVideoLinkHealthy(&io, Present->DsiMode) ||
        !MtkDispPrepareTrackedOvlFlip(&Present->Current, &Present->Current, ovl,
                                      Present->HiddenLayerMask, &layout))
        return MtkDispVideoRejected;

    if (Visible == !Present->HiddenLayerMask)
        return MtkDispVideoAlreadyCurrent;
    Present->VisibilityPhase = Visible ? MtkDispVisibilityShow : MtkDispVisibilityHide;
    Present->Queued = (MTK_DISP_PRIMARY){0};
    return MtkDispVideoPending;
}

static BOOLEAN MtkDispClearOvlFrame(const MTK_DISP_MMIO *Ovl)
{
    Ovl->Write(Ovl->Context, OVL_IRQ_STATUS, ~OVL_FRAME_DONE);
    return !(Ovl->Read(Ovl->Context, OVL_IRQ_STATUS) & OVL_FRAME_DONE);
}

MTK_DISP_DSI_FRAME_RESULT MtkDispServiceDirectDsiFrameInterrupt(
    const MTK_DISP_VIDEO_REGISTERS *Registers, MTK_DISP_VIDEO_PRESENT *Present,
    UINT64 *FrameAddress)
{
    if (FrameAddress)
        *FrameAddress = 0;
    if (!Registers)
        return MtkDispDsiFrameUnhandled;
    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    /* A GPU interrupt can arrive while the panel clocks are gated. */
    if (!config->Read || (config->Read(config->Context, MM0_CLOCK_GATES) & MM0_DSI_REG_GATES))
        return MtkDispDsiFrameUnhandled;
    const MTK_DISP_MMIO *dsi = &Registers->Region[MTK_DISP_REGION_DSI0];
    BOOLEAN cleared;
    if (!MtkDispHandleDsiFrameInterrupt(dsi, &cleared))
        return MtkDispDsiFrameUnhandled;
    if (!cleared) {
        /* Confirm once more in case a new EOF arrived during readback.
         * Neither observation can retire a flip. */
        dsi->Write(dsi->Context, DSI_IRQ_STATUS, ~DSI_FRAME_DONE);
        if (!(dsi->Read(dsi->Context, DSI_IRQ_STATUS) & DSI_FRAME_DONE))
            return MtkDispDsiFrameAcknowledged;
        /* A level interrupt that cannot be dismissed must be masked. */
        if (Present)
            MtkDispVideoFault(Present);
        return MtkDispMaskDsiFrameInterrupt(dsi) ? MtkDispDsiFrameMasked : MtkDispDsiFrameUncontrolled;
    }
    if (!Present || Present->Phase == MtkDispVideoUncertain)
        return MtkDispDsiFrameAcknowledged;

    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    const MTK_DISP_VIDEO_IO io = {NULL, ovl, dsi};
    if (!MtkDispDirectPathReady(Registers, Present->DsiMode) || !MtkDispVideoLinkHealthy(&io, Present->DsiMode)) {
        MtkDispVideoFault(Present);
        return MtkDispDsiFrameAcknowledged;
    }

    const UINT32 status = ovl->Read(ovl->Context, OVL_IRQ_STATUS);
    if (status == 0xffffffffu)
        return MtkDispDsiFrameAcknowledged;

    if (Present->VisibilityPhase == MtkDispVisibilityHide ||
        Present->VisibilityPhase == MtkDispVisibilityShow) {
        const BOOLEAN visible = Present->VisibilityPhase == MtkDispVisibilityShow;
        if (!MtkDispClearOvlFrame(ovl))
            return MtkDispDsiFrameAcknowledged;
        if (!MtkDispSetOvlLayerVisible(ovl, &Present->Current, visible, &Present->HiddenLayerMask)) {
            MtkDispVideoFault(Present);
            return MtkDispDsiFrameAcknowledged;
        }
        Present->VisibilityPhase = MtkDispVisibilityConfirm;
        return MtkDispDsiFrameAcknowledged;
    }
    if (Present->VisibilityPhase == MtkDispVisibilityConfirm) {
        MTK_DISP_OVL_FLIP layout;
        if (!MtkDispPrepareTrackedOvlFlip(&Present->Current, &Present->Current, ovl,
                                          Present->HiddenLayerMask, &layout)) {
            MtkDispVideoFault(Present);
            return MtkDispDsiFrameAcknowledged;
        }
        if (Present->HiddenLayerMask) {
            if (ovl->Read(ovl->Context, OVL_SOURCE_ENABLE) == Present->HiddenLayerMask) {
                /* Constant-color black hide over an upstream OVL route: confirm
                 * one hardware frame completes with the black layer active. */
                if (!(status & OVL_FRAME_DONE) || !MtkDispClearOvlFrame(ovl))
                    return MtkDispDsiFrameAcknowledged;
            } else {
                const UINT32 flow = ovl->Read(ovl->Context, OVL_FLOW_STATUS);
                const UINT32 idle = Present->HiddenLayerMask << 16;
                if (flow == 0xffffffffu || (flow & idle) != idle)
                    return MtkDispDsiFrameAcknowledged;
            }
        } else if (!(status & OVL_FRAME_DONE) || !MtkDispClearOvlFrame(ovl)) {
            return MtkDispDsiFrameAcknowledged;
        }
        Present->VisibilityPhase = MtkDispVisibilityIdle;
        if (FrameAddress)
            *FrameAddress = layout.PreviousAddress;
        return MtkDispDsiFrameAcknowledged;
    }

    if (Present->Phase == MtkDispVideoWaitDsiWrite) {
        MTK_DISP_OVL_FLIP flip;
        if (!MtkDispPrepareTrackedOvlFlip(&Present->Current, &Present->Pending, ovl, Present->HiddenLayerMask, &flip)) {
            if (!MtkDispPrepareTrackedOvlFlip(&Present->RestoreAlternate, &Present->Pending, ovl, Present->HiddenLayerMask, &flip)) {
                MtkDispVideoFault(Present);
                return MtkDispDsiFrameAcknowledged;
            }
            const MTK_DISP_PRIMARY previous = Present->Current;
            Present->Current = Present->RestoreAlternate;
            Present->RestoreAlternate = previous;
        }
        if (flip.AddressOffset != Present->Address.AddressOffset) {
            MtkDispVideoFault(Present);
            return MtkDispDsiFrameAcknowledged;
        }
        const BOOLEAN visible = !Present->HiddenLayerMask;
        const BOOLEAN oldFrameDone = (status & OVL_FRAME_DONE) != 0;
        const BOOLEAN reportAtVblank = Present->ReportFlipAtVblank && visible;
        if (reportAtVblank && !oldFrameDone)
            return MtkDispDsiFrameAcknowledged;
        if (MtkDispClearOvlFrame(ovl)) {
            Present->Address = flip;
            Present->Phase = MtkDispVideoWaitFrame;
            ovl->Write(ovl->Context, flip.AddressOffset, flip.NextAddress);
            const UINT32 working = ovl->Read(ovl->Context, flip.AddressOffset);
            if (reportAtVblank && working == flip.NextAddress) {
                /* The old frame drained and bypass-shadow hardware now points
                 * at the next surface. Publish it at this VBlank. */
                Present->Current = Present->Pending;
                Present->Pending = (MTK_DISP_PRIMARY){0};
                Present->RestoreAlternate = (MTK_DISP_PRIMARY){0};
                Present->Phase = MtkDispVideoIdle;
                if (FrameAddress)
                    *FrameAddress = working;
            } else if (FrameAddress && oldFrameDone && visible) {
                *FrameAddress = flip.PreviousAddress;
            }
        }
        return MtkDispDsiFrameAcknowledged;
    }

    if (Present->Phase == MtkDispVideoWaitFrame) {
        const UINT32 working = ovl->Read(ovl->Context, Present->Address.AddressOffset);
        if (working == Present->Address.PreviousAddress && working != Present->Address.NextAddress) {
            if ((status & OVL_FRAME_DONE) && MtkDispClearOvlFrame(ovl)) {
                MTK_DISP_OVL_FLIP current;
                if (FrameAddress && !Present->HiddenLayerMask &&
                    MtkDispPrepareTrackedOvlFlip(&Present->Current, &Present->Current, ovl, 0, &current) &&
                    current.AddressOffset == Present->Address.AddressOffset)
                    *FrameAddress = current.PreviousAddress;
            }
            return MtkDispDsiFrameAcknowledged;
        }
        MTK_DISP_OVL_FLIP confirmed;
        if (working != Present->Address.NextAddress ||
            !MtkDispPrepareTrackedOvlFlip(&Present->Pending, &Present->Pending, ovl, Present->HiddenLayerMask, &confirmed) ||
            confirmed.AddressOffset != Present->Address.AddressOffset) {
            MtkDispVideoFault(Present);
            return MtkDispDsiFrameAcknowledged;
        }
        const BOOLEAN frameDone = (status & OVL_FRAME_DONE) && MtkDispClearOvlFrame(ovl);
        if (!frameDone && !Present->HiddenLayerMask)
            return MtkDispDsiFrameAcknowledged;
        Present->Current = Present->Pending;
        Present->Pending = (MTK_DISP_PRIMARY){0};
        Present->RestoreAlternate = (MTK_DISP_PRIMARY){0};
        if (FrameAddress)
            *FrameAddress = confirmed.PreviousAddress;
        if (Present->Queued.MappedBytes && !Present->HiddenLayerMask) {
            const MTK_DISP_PRIMARY nextQueued = Present->Queued;
            Present->Queued = (MTK_DISP_PRIMARY){0};
            MTK_DISP_OVL_FLIP nextFlip;
            if (!MtkDispSamePrimary(&Present->Current, &nextQueued) &&
                MtkDispPrepareTrackedOvlFlip(&Present->Current, &nextQueued, ovl,
                                             Present->HiddenLayerMask, &nextFlip) &&
                nextFlip.AddressOffset == Present->Address.AddressOffset) {
                Present->Address = nextFlip;
                Present->Pending = nextQueued;
                Present->Phase = MtkDispVideoWaitFrame;
                ovl->Write(ovl->Context, nextFlip.AddressOffset, nextFlip.NextAddress);
                (void)ovl->Read(ovl->Context, nextFlip.AddressOffset);
                return MtkDispDsiFrameAcknowledged;
            }
        }
        Present->Queued = (MTK_DISP_PRIMARY){0};
        Present->Phase = MtkDispVideoIdle;
        return MtkDispDsiFrameAcknowledged;
    }

    if (Present->Phase == MtkDispVideoIdle) {
        const BOOLEAN frameDone = (status & OVL_FRAME_DONE) && MtkDispClearOvlFrame(ovl);
        MTK_DISP_OVL_FLIP visible;
        if ((frameDone || Present->HiddenLayerMask) && FrameAddress &&
            MtkDispPrepareTrackedOvlFlip(&Present->Current, &Present->Current,
                                         ovl, Present->HiddenLayerMask, &visible))
            *FrameAddress = visible.PreviousAddress;
    }
    return MtkDispDsiFrameAcknowledged;
}

BOOLEAN MtkDispServiceDsiFrameInterrupt(
    const MTK_DISP_VIDEO_IO *Io, MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_FLIP *GceFlip,
    MTK_DISP_VIDEO_RESULT *Result)
{
    if (!Io || !Result || !MtkDispAcknowledgeDsiFrameInterrupt(Io->Dsi))
        return FALSE;
    *Result = MtkDispAdvanceVideoPresent(Io, Present, GceFlip, TRUE);
    return TRUE;
}

UINT64 MtkDispConfirmedVideoAddress(const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_VIDEO_PRESENT *Present)
{
    if (!MtkDispVideoIoValid(Io) || !Present || Present->Phase != MtkDispVideoIdle ||
        Present->Pending.MappedBytes || !Present->Current.MappedBytes)
        return 0;

    const UINT32 mode = Io->Dsi->Read(Io->Dsi->Context, DSI_MODE_CONTROL) & DSI_VIDEO_MODE_BITS;
    MTK_DISP_OVL_FLIP working;
    if (!(mode & 3u) || (mode & ~3u) || !MtkDispVideoLinkHealthy(Io, mode) ||
        !MtkDispPrepareOvlFlip(&Present->Current, &Present->Current, Io->Ovl->Read, Io->Ovl->Context, &working))
        return 0;
    return working.PreviousAddress;
}

#ifdef _KERNEL_MODE
BOOLEAN MtkDispGetDirectPostPrimary(
    const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *Ovl,
    const DXGK_DISPLAY_INFORMATION *Post, MTK_DISP_PRIMARY *BootPrimary)
{
    if (!Post || !BootPrimary || Post->PhysicAddress.QuadPart <= 0 ||
        (Post->ColorFormat != D3DDDIFMT_X8R8G8B8 && Post->ColorFormat != D3DDDIFMT_A8R8G8B8))
        return FALSE;

    const MTK_DISP_PRIMARY state = {
        (UINT64)Post->PhysicAddress.QuadPart,
        (UINT64)Post->Pitch * Post->Height,
        Post->Width, Post->Height, Post->Pitch
    };
    if (!MtkDispValidateDirectPostPrimary(Larb0, Ovl, &state))
        return FALSE;
    *BootPrimary = state;
    return TRUE;
}

NTSTATUS MtkDispAcquirePostPrimary(
    const DXGKRNL_INTERFACE *Dxgk, const MTK_DISP_VIDEO_REGISTERS *Registers,
    DXGK_DISPLAY_INFORMATION *Post, MTK_DISP_PRIMARY *BootPrimary)
{
    if (!Dxgk || !Registers || !Post || !BootPrimary)
        return STATUS_INVALID_PARAMETER;
    if (!Dxgk->DxgkCbAcquirePostDisplayOwnership)
        return STATUS_NOT_SUPPORTED;

    const MTK_DISP_MMIO *config = &Registers->Region[MTK_DISP_REGION_SYS_CONFIG];
    const MTK_DISP_MMIO *larb = &Registers->Region[MTK_DISP_REGION_SMI_LARB0];
    const MTK_DISP_MMIO *ovl = &Registers->Region[MTK_DISP_REGION_OVL0];
    if (!MtkDispOvlClocksReady(config) || !MtkDispOvl0BypassesM4u(larb))
        return STATUS_DEVICE_NOT_READY;

    DXGK_DISPLAY_INFORMATION captured = {0};
    const NTSTATUS status = Dxgk->DxgkCbAcquirePostDisplayOwnership(Dxgk->DeviceHandle, &captured);
    if (!NT_SUCCESS(status))
        return status;
    *Post = captured;

    if (!MtkDispOvlClocksReady(config) || !MtkDispGetDirectPostPrimary(larb, ovl, &captured, BootPrimary))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

NTSTATUS MtkDispAllocateDirectSurfaces(
    PDMA_ADAPTER Adapter, const MTK_DISP_PRIMARY *Post, MTK_DISP_DIRECT_SURFACES *Surfaces)
{
    if (!Adapter || !Post || !Surfaces || Surfaces->CpuAddress || !Post->Width || !Post->Height ||
        (UINT64)Post->Width * 4u > Post->Pitch || (Post->Pitch & 3u) ||
        Post->MappedBytes != (UINT64)Post->Pitch * Post->Height ||
        (Post->MappedBytes & (PAGE_SIZE - 1u)) || Post->MappedBytes > MAXULONG / 2u ||
        !MtkDispValidVideoRange(Post->DisplayAddress, Post->MappedBytes))
        return STATUS_INVALID_PARAMETER;

    const DMA_OPERATIONS *ops = Adapter->DmaOperations;
    if (!ops || ops->Size < FIELD_OFFSET(DMA_OPERATIONS, AllocateCommonBufferEx) +
                            sizeof(ops->AllocateCommonBufferEx) ||
        !ops->AllocateCommonBufferEx || !ops->FreeCommonBuffer)
        return STATUS_NOT_SUPPORTED;

    const ULONG bytes = (ULONG)(Post->MappedBytes * 2u);
    PHYSICAL_ADDRESS limit = {.QuadPart = MAXULONG}, logical;
    void *memory = ops->AllocateCommonBufferEx(Adapter, &limit, bytes, &logical, FALSE, 0);
    if (!memory)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (((ULONG_PTR)memory & (PAGE_SIZE - 1u)) || (logical.QuadPart & (PAGE_SIZE - 1u)) ||
        !MtkDispValidVideoRange((UINT64)logical.QuadPart, bytes) ||
        MtkDispVideoOverlap(Post, (UINT64)logical.QuadPart, bytes)) {
        ops->FreeCommonBuffer(Adapter, bytes, logical, memory, FALSE);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* OVL0 is in bypass. Only accept an identity common buffer; the DMA
     * address remains the value supplied by the PDO's DMA adapter. */
    for (ULONG offset = 0; offset < bytes; offset += PAGE_SIZE) {
        if (MmGetPhysicalAddress((PUCHAR)memory + offset).QuadPart != logical.QuadPart + offset) {
            ops->FreeCommonBuffer(Adapter, bytes, logical, memory, FALSE);
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    }

    RtlZeroMemory(memory, bytes);
    Surfaces->DmaAdapter = Adapter;
    Surfaces->CpuAddress = memory;
    Surfaces->Primary[0] = Surfaces->Primary[1] = *Post;
    Surfaces->Primary[0].DisplayAddress = (UINT64)logical.QuadPart;
    Surfaces->Primary[1].DisplayAddress = (UINT64)logical.QuadPart + Post->MappedBytes;
    return STATUS_SUCCESS;
}

void MtkDispFreeDirectSurfaces(MTK_DISP_DIRECT_SURFACES *Surfaces)
{
    if (Surfaces && Surfaces->CpuAddress) {
        PDMA_ADAPTER adapter = Surfaces->DmaAdapter;
        const PHYSICAL_ADDRESS logical = {.QuadPart = (LONGLONG)Surfaces->Primary[0].DisplayAddress};
        adapter->DmaOperations->FreeCommonBuffer(adapter, (ULONG)(Surfaces->Primary[0].MappedBytes * 2u),
                                                 logical, Surfaces->CpuAddress, FALSE);
        RtlZeroMemory(Surfaces, sizeof(*Surfaces));
    }
}

static BOOLEAN MtkDispMappedPrimaryResident(const MTK_DISP_M4U_ARENA *Arena, const MTK_DISP_PRIMARY *Primary)
{
    return Primary && MtkDispM4uApertureAllowsScanout(&Arena->Aperture, Primary->DisplayAddress, Primary->MappedBytes) &&
           MtkDispM4uCoversRange(&Arena->Tables, Primary->DisplayAddress, Primary->MappedBytes);
}

BOOLEAN MtkDispTrackInitialMappedPrimary(
    const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena, const MTK_DISP_PRIMARY *Primary, MTK_DISP_VIDEO_PRESENT *Present)
{
    return Io && Arena && MtkDispOvl0RoutesToM4uBank0(Larb0) &&
           MtkDispM4uRootIsActive(M4u, &Arena->Lease, &Arena->Tables) &&
           MtkDispMappedPrimaryResident(Arena, Primary) && MtkDispTrackInitialPrimary(Io->Ovl, Primary, Present);
}

MTK_DISP_VIDEO_RESULT MtkDispReturnToMappedPostPrimary(
    const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena, const MTK_DISP_POST_TAKEOVER *Takeover,
    MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_BUFFER *Buffer)
{
    if (!Takeover || !Takeover->Route.MayBeTranslated || !Present || !Buffer || !Buffer->Packet)
        return MtkDispVideoRejected;
    const MTK_DISP_PRIMARY *post = &Takeover->Primary;
    if (!Arena || !MtkDispOvl0RoutesToM4uBank0(Larb0) ||
        !MtkDispM4uRootIsActive(M4u, &Arena->Lease, &Arena->Tables) ||
        !MtkDispM4uIsIdentityRange(&Arena->Tables, post->DisplayAddress, post->MappedBytes) ||
        !MtkDispMappedPrimaryResident(Arena, &Present->Current) ||
        (Present->Pending.MappedBytes && !MtkDispMappedPrimaryResident(Arena, &Present->Pending)))
        return MtkDispVideoFault(Present);

    return MtkDispReturnToPostPrimary(Io, Present, &Buffer->Flip, Buffer->Packet,
                                     Buffer->LogicalAddress.QuadPart, post);
}

MTK_DISP_VIDEO_RESULT MtkDispQueueMappedVideoPresent(
    const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena, const MTK_DISP_VIDPN_COMMIT *Committed,
    MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_BUFFER *Buffer,
    const MTK_DISP_PRIMARY *Current, const MTK_DISP_PRIMARY *Next, UINT32 Priority)
{
    if (!Committed || !Committed->HasPath || Committed->Flags.PathPoweredOff ||
        !MtkDispVideoIoValid(Io) || !Arena || !Buffer || !Buffer->Packet ||
        !Present || Present->Phase != MtkDispVideoIdle || Present->Pending.MappedBytes ||
        Buffer->Flip.InFlight || !Present->Current.MappedBytes || !Current || !Next ||
        !MtkDispSamePrimary(&Present->Current, Current) ||
        Current->Width != Committed->Rendering.PrimSurfSize.cx ||
        Current->Height != Committed->Rendering.PrimSurfSize.cy ||
        Current->Pitch != Committed->Rendering.Stride ||
        !MtkDispOvl0RoutesToM4uBank0(Larb0) ||
        !MtkDispM4uRootIsActive(M4u, &Arena->Lease, &Arena->Tables) ||
        !MtkDispMappedPrimaryResident(Arena, Current))
        return MtkDispVideoRejected;

    if (!MtkDispSamePrimary(Current, Next) && !MtkDispMappedPrimaryResident(Arena, Next))
        return MtkDispVideoRejected;

    return MtkDispQueueVideoPresent(Io, Present, &Buffer->Flip, Buffer->Packet,
                                    Buffer->LogicalAddress.QuadPart, Current, Next, Priority);
}

MTK_DISP_VIDEO_RESULT MtkDispObserveMappedVideoPresent(
    const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena,
    MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_BUFFER *Buffer)
{
    if (!Present || !Buffer || Present->Phase == MtkDispVideoIdle)
        return MtkDispVideoRejected;
    if (!Arena || !MtkDispOvl0RoutesToM4uBank0(Larb0) ||
        !MtkDispM4uRootIsActive(M4u, &Arena->Lease, &Arena->Tables))
        return MtkDispVideoFault(Present);
    return MtkDispObserveVideoPresent(Io, Present, &Buffer->Flip);
}

BOOLEAN MtkDispServiceMappedDsiFrameInterrupt(
    const MTK_DISP_VIDEO_IO *Io, const MTK_DISP_MMIO *Larb0, const MTK_DISP_MMIO *M4u,
    const MTK_DISP_M4U_ARENA *Arena, MTK_DISP_VIDEO_PRESENT *Present, MTK_DISP_GCE_BUFFER *Buffer,
    UINT64 *FrameAddress)
{
    if (FrameAddress)
        *FrameAddress = 0;
    if (!Io || !MtkDispAcknowledgeDsiFrameInterrupt(Io->Dsi))
        return FALSE;
    if (!Present || !Buffer)
        return TRUE;
    if (!Arena || !MtkDispOvl0RoutesToM4uBank0(Larb0) ||
        !MtkDispM4uRootIsActive(M4u, &Arena->Lease, &Arena->Tables)) {
        MtkDispVideoFault(Present);
        return TRUE;
    }
    if (Present->Phase != MtkDispVideoIdle)
        MtkDispAdvanceVideoPresent(Io, Present, &Buffer->Flip, TRUE);
    if (FrameAddress) {
        /* The inherited primary can be outside the VidMm segment until
         * the first modeset. It must never be reported as a VidMm flip. */
        const MTK_DISP_PRIMARY *current = &Present->Current;
        const UINT64 limit = (UINT64)Arena->Aperture.Base + Arena->Aperture.Bytes;
        if (current->DisplayAddress >= Arena->Aperture.Base && current->DisplayAddress < limit &&
            current->MappedBytes <= limit - current->DisplayAddress)
            *FrameAddress = MtkDispConfirmedVideoAddress(Io, Present);
    }
    return TRUE;
}
#endif
