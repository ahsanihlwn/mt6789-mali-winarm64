/* SPDX-License-Identifier: MIT */
#include "mali_present_job.h"
#include "mali_job_root.h"
#include "mali_mt6789_clock.h"

#define SOURCE_GPU_VA      0x0020fffff000ull
#define DESTINATION_GPU_VA 0x000100000000ull
#define COMMAND_GPU_VA     0x00fff0000000ull
#define IMAGE_BYTES        (1200ull * 1920ull * 4ull)
#define CONTROL_GUARD      0xfedcba98u

static UINT Checks;
static UINT Failures;

static VOID Check(BOOLEAN Pass, const CHAR *Name)
{
    ++Checks;
    if (Pass)
        return;
    ++Failures;
    CHAR line[128];
    DWORD written;
    lstrcpyA(line, "FAIL ");
    lstrcatA(line, Name);
    lstrcatA(line, "\r\n");
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)lstrlenA(line), &written, NULL);
}

static UINT64 Address(const UINT32 *Words)
{
    return ((UINT64)Words[1] << 32) | Words[0];
}

static VOID CopyPoint(MTK_DISP_COPY_ROTATION Rotation, UINT32 X, UINT32 Y,
                      UINT32 *OutX, UINT32 *OutY)
{
    switch (Rotation) {
    case MtkDispCopyIdentity:
        *OutX = X;
        *OutY = Y;
        return;
    case MtkDispCopyRotate90:
        *OutX = Y;
        *OutY = 1919u - X;
        return;
    case MtkDispCopyRotate180:
        *OutX = 1199u - X;
        *OutY = 1919u - Y;
        return;
    case MtkDispCopyRotate270:
        *OutX = 1199u - Y;
        *OutY = X;
        return;
    }
}

static VOID TestMode(MTK_DISP_COPY_ROTATION Rotation, BOOLEAN Partial)
{
    const BOOLEAN quarter = Rotation == MtkDispCopyRotate90 || Rotation == MtkDispCopyRotate270;
    const UINT32 width = quarter ? 1920u : 1200u;
    const UINT32 height = quarter ? 1200u : 1920u;
    const MTK_DISP_COPY_SURFACE source = {width, height, width * 4u, IMAGE_BYTES};
    const MTK_DISP_COPY_SURFACE panel = {1200u, 1920u, 4800u, IMAGE_BYTES};
    const MTK_DISP_COPY_REGION full = {0, 0, width, height};
    const MTK_DISP_COPY_REGION region = Partial ? (MTK_DISP_COPY_REGION){377, 112, 773, 715} : full;
    MTK_DISP_COPY_PLAN plan;
    UINT32 words[MALI_PRESENT_JOB_SHARED_BYTES / sizeof(UINT32) + 1u];
    words[ARRAYSIZE(words) - 1u] = CONTROL_GUARD;
    const BOOLEAN planned = MtkDispPlanPresentCopy(&source, &full, &panel, &full, &region, Rotation, &plan);
    Check(planned, "plan the observed landscape or portrait geometry");
    if (!planned)
        return;
    const BOOLEAN built = MaliPreparePresentCopyChain(words, sizeof(words), COMMAND_GPU_VA, SOURCE_GPU_VA,
                                     source.Bytes, DESTINATION_GPU_VA, panel.Bytes, &plan, 1);
    Check(built, "pack a Valhall job for the planned rectangle");
    if (!built)
        return;
    Check(words[ARRAYSIZE(words) - 1u] == CONTROL_GUARD, "preserve bytes after job");
    const UINT32 *job = words + MALI_PRESENT_JOB_OFFSET / sizeof(UINT32);
    Check(job[0] == 0 && job[4] == 0x00010008u && job[8] == 31u &&
          job[10] == (words[13] + 31u) / 32u && job[11] == words[1],
          "job header, group count and rows");
    Check(words[12] == 4800u && Address(job + 26) == COMMAND_GPU_VA + 0x200u &&
          Address(job + 28) == COMMAND_GPU_VA + 0x40u && Address(job + 30) == COMMAND_GPU_VA,
          "job pointers and destination pitch");
    const UINT64 sourceOrigin = Address(words + 8);
    const UINT64 targetOrigin = Address(words + 6);
    const INT64 stepX = (INT32)words[10];
    const INT64 stepY = (INT32)words[11];
    const UINT32 corners[][2] = {
        {0, 0}, {region.Width - 1u, 0},
        {0, region.Height - 1u}, {region.Width - 1u, region.Height - 1u}
    };
    for (UINT i = 0; i < ARRAYSIZE(corners); ++i) {
        const UINT32 x = region.X + corners[i][0], y = region.Y + corners[i][1];
        UINT32 dx = 0, dy = 0;
        CopyPoint(Rotation, x, y, &dx, &dy);
        const UINT64 target = DESTINATION_GPU_VA + (UINT64)dy * 4800u + 4u * dx;
        Check(target >= targetOrigin, "correct target corner origin");
        if (target < targetOrigin)
            continue;
        const UINT64 delta = target - targetOrigin;
        const UINT64 cellX = (delta % 4800u) / 4u;
        const UINT64 cellY = delta / 4800u;
        Check(cellX < words[13] && cellY < words[1], "corner is in packed dispatch");
        const INT64 sourceAddress = (INT64)sourceOrigin + (INT64)cellX * stepX + (INT64)cellY * stepY;
        Check(sourceAddress == (INT64)(SOURCE_GPU_VA + (UINT64)y * source.Pitch + 4u * x),
              "packed source fetch agrees with independent rotation");
    }
}

static VOID TestChain(VOID)
{
    static UINT32 words[MALI_PRESENT_CHAIN_BYTES(3u) / sizeof(UINT32) + 1u];
    const MTK_DISP_COPY_PLAN plans[] = {
        {0, 0, 4, 128, 128, 8, 16}, {32, 32, 4, 128, 128, 8, 16}, {64, 64, 4, 128, 128, 16, 16}
    };
    const UINT32 secondRect = MALI_PRESENT_CHAIN_BYTES(1u) / sizeof(UINT32);
    const UINT32 thirdRect = MALI_PRESENT_CHAIN_BYTES(2u) / sizeof(UINT32);
    const UINT32 first = MALI_PRESENT_JOB_OFFSET / sizeof(UINT32);
    const UINT32 second = first + secondRect;
    const UINT32 third = first + thirdRect;
    words[ARRAYSIZE(words) - 1u] = CONTROL_GUARD;
    const BOOLEAN built = MaliPreparePresentCopyChain(words, sizeof(words), COMMAND_GPU_VA, SOURCE_GPU_VA,
                        IMAGE_BYTES, DESTINATION_GPU_VA, IMAGE_BYTES, plans, ARRAYSIZE(plans));
    Check(built, "build three-rectangle present chain");
    if (!built)
        return;
    Check(words[first + 4] == 0x00010008u && words[first + 5] == 0u &&
          Address(words + first + 6) == COMMAND_GPU_VA + MALI_PRESENT_CHAIN_BYTES(1u) + MALI_PRESENT_JOB_OFFSET,
          "link the first hardware job to the second");
    Check(words[second + 4] == 0x00020008u && words[second + 5] == 1u &&
          Address(words + second + 6) == COMMAND_GPU_VA + MALI_PRESENT_CHAIN_BYTES(2u) + MALI_PRESENT_JOB_OFFSET &&
          Address(words + secondRect + 8) == SOURCE_GPU_VA + 32u, "order the second hardware job");
    Check(words[third + 4] == 0x00030008u && words[third + 5] == 2u &&
          Address(words + third + 6) == 0 && Address(words + thirdRect + 8) == SOURCE_GPU_VA + 64u,
          "order the third hardware job and terminate the chain");
    Check(words[ARRAYSIZE(words) - 1u] == CONTROL_GUARD, "three jobs preserve trailing guard");
    Check(!MaliPresentCopyCompleted(words, sizeof(words), 3u), "initialized chain has no completed descriptors");
    words[first] = words[second] = 1u;
    Check(!MaliPresentCopyCompleted(words, sizeof(words), 3u), "prefix completion does not retire the chain");
    words[third] = 0x58u;
    Check(!MaliPresentCopyCompleted(words, sizeof(words), 3u), "faulted final descriptor does not retire the chain");
    words[third] = 1u;
    Check(MaliPresentCopyCompleted(words, sizeof(words), 3u) &&
          !MaliPresentCopyCompleted(words, MALI_PRESENT_CHAIN_BYTES(2u), 3u),
          "require all descriptors to report completion in a valid command buffer");
    Check(Address(words + first + 26) == COMMAND_GPU_VA + 0x200u &&
          Address(words + second + 26) == Address(words + first + 26) &&
          Address(words + third + 26) == Address(words + first + 26), "three jobs share the same GPU program");
    Check(Address(words + second + 30) == COMMAND_GPU_VA + MALI_PRESENT_CHAIN_BYTES(1u) &&
          Address(words + third + 30) == COMMAND_GPU_VA + MALI_PRESENT_CHAIN_BYTES(2u),
          "rectangle uniforms remain separate");
    Check(MALI_PRESENT_CHAIN_BYTES(3u) == 2048u && MALI_PRESENT_CHAIN_BYTES(MALI_PRESENT_MAX_RECTS) <= 4096u,
          "present chain fits the observed DMA budget");

    const MTK_DISP_COPY_PLAN badChain[] = {{0, 0, 4, 64, 64, 8, 16}, {0, 0, -4, 64, 64, 8, 16}};
    words[0] = CONTROL_GUARD;
    words[secondRect] = CONTROL_GUARD;
    Check(!MaliPreparePresentCopyChain(words, sizeof(words), COMMAND_GPU_VA, SOURCE_GPU_VA,
                         IMAGE_BYTES, DESTINATION_GPU_VA, IMAGE_BYTES, badChain, ARRAYSIZE(badChain)),
          "reject entire chain if second rectangle is invalid");
    Check(!MaliPreparePresentCopyChain(words, MALI_PRESENT_JOB_SHARED_BYTES, COMMAND_GPU_VA, SOURCE_GPU_VA,
                         IMAGE_BYTES, DESTINATION_GPU_VA, IMAGE_BYTES, plans, ARRAYSIZE(plans)),
          "reject a chain that does not fit in command space");
    Check(words[0] == CONTROL_GUARD && words[secondRect] == CONTROL_GUARD, "no partial commands on rejection");
}

static VOID TestPresentPasses(VOID)
{
    const MTK_DISP_COPY_SURFACE source = {1920, 1200, 7680, IMAGE_BYTES};
    const MTK_DISP_COPY_SURFACE panel = {1200, 1920, 4800, IMAGE_BYTES};
    const RECT desktop = {0, 0, 1920, 1200};
    RECT dirty[10];
    for (UINT i = 0; i < ARRAYSIZE(dirty); ++i) {
        const LONG left = (LONG)i * 10;
        dirty[i] = (RECT){left, 10, left + 5, 15};
    }

    static MALI_PRESENT_COPY_PASS pass;
    static UINT32 words[4096u / sizeof(UINT32)];
    const MALI_PRESENT_PASS_RESULT first = MaliPlanPresentCopyPass(&source, &desktop, &panel, &desktop,
        dirty, ARRAYSIZE(dirty), 0, MtkDispCopyRotate90, sizeof(words), &pass);
    Check(first == MaliPresentPassMore && pass.Count == 8 && pass.NextRect == 8,
          "first WDDM pass is bounded to eight jobs");
    Check(pass.Plans[0].SourceOffset == 10u * 7680u + 4u * 4u &&
          pass.Plans[0].DestinationOffset == 1915u * 4800u + 10u * 4u,
          "logical dirty rectangle is placed into the physical portrait raster");
    Check(MaliPreparePresentCopyChain(words, sizeof(words), COMMAND_GPU_VA, SOURCE_GPU_VA, IMAGE_BYTES,
          DESTINATION_GPU_VA, IMAGE_BYTES, pass.Plans, pass.Count), "pack complete first WDDM pass");

    const MALI_PRESENT_PASS_RESULT next = MaliPlanPresentCopyPass(&source, &desktop, &panel, &desktop,
        dirty, ARRAYSIZE(dirty), pass.NextRect, MtkDispCopyRotate90, sizeof(words), &pass);
    Check(next == MaliPresentPassComplete && pass.Count == 2 && pass.NextRect == 10,
          "second WDDM pass resumes at the next rectangle");
    Check(pass.Plans[0].SourceOffset == 10u * 7680u + 84u * 4u &&
          pass.Plans[1].SourceOffset == 10u * 7680u + 94u * 4u,
          "only unprocessed rectangles appear in the second pass");

    Check(MaliPlanPresentCopyPass(&source, &desktop, &panel, &desktop, dirty, ARRAYSIZE(dirty), 0,
          MtkDispCopyRotate90, MALI_PRESENT_CHAIN_BYTES(3u) - 1u, &pass) == MaliPresentPassMore &&
          pass.Count == 2 && pass.NextRect == 2, "budget one byte below three jobs fits only two");
    Check(MaliPlanPresentCopyPass(&source, &desktop, &panel, &desktop, NULL, 0, 0,
          MtkDispCopyRotate90, sizeof(words), &pass) == MaliPresentPassComplete &&
          pass.Count == 1 && pass.Plans[0].Width == 1200 && pass.Plans[0].Height == 1920,
          "no dirty list copies the full destination");
    Check(MaliPlanPresentCopyPass(&source, &desktop, &panel, &desktop, dirty, ARRAYSIZE(dirty), 0,
          MtkDispCopyRotate90, MALI_PRESENT_JOB_SHARED_BYTES - 1, &pass) == MaliPresentPassNoSpace,
          "request fresh buffer if it cannot hold the first job");

    const UINT64 oldOffset = pass.Plans[0].DestinationOffset;
    dirty[1].left = -1;
    Check(MaliPlanPresentCopyPass(&source, &desktop, &panel, &desktop, dirty, ARRAYSIZE(dirty), 0,
          MtkDispCopyRotate90, sizeof(words), &pass) == MaliPresentPassInvalid &&
          pass.Count == 1 && pass.NextRect == 1 && pass.Plans[0].DestinationOffset == oldOffset,
          "invalid second rectangle does not publish the first plan");
    Check(MaliPlanPresentCopyPass(&source, &desktop, &panel, &desktop, NULL, 1, 0,
          MtkDispCopyRotate90, sizeof(words), &pass) == MaliPresentPassInvalid,
          "reject nonempty rectangle count without a list");
    Check(MaliPlanPresentCopyPass(&source, &desktop, &panel, &desktop, dirty, ARRAYSIZE(dirty), ARRAYSIZE(dirty),
          MtkDispCopyRotate90, sizeof(words), &pass) == MaliPresentPassInvalid, "reject exhausted resume index");
    const RECT stretched = {0, 0, 1919, 1200};
    Check(MaliPlanPresentCopyPass(&source, &desktop, &panel, &stretched, NULL, 0, 0,
          MtkDispCopyRotate90, sizeof(words), &pass) == MaliPresentPassInvalid, "rotate path requires equal-size blit");
}

static VOID TestPrivateJobRoot(VOID)
{
    static UINT64 mirror[MALI_JOB_ROOT_ENTRIES];
    static UINT64 privateRoot[MALI_JOB_ROOT_ENTRIES];
    static UINT32 words[4096u / sizeof(UINT32)];
    static const MALI_PRESENT_COPY_PASS pass = {
        .Count = 1, .NextRect = 1, .Plans = {{0, 0, 4, 128, 128, 8, 16}}
    };
    const UINT64 slotBytes = 1ull << MALI_JOB_ROOT_SHIFT;
    const UINT64 source = slotBytes - 4096u;
    const UINT64 destination = 2u * slotBytes;
    const UINT64 branch = 0x7000u;
    const UINT64 controlVa = 510u * slotBytes;
    mirror[0] = MaliPteEncodeTable(0x1000u);
    mirror[1] = MaliPteEncodeTable(0x2000u);
    mirror[2] = MaliPteEncodeTable(0x3000u);
    mirror[511] = MaliPteEncodeTable(0x4000u);
    mirror[510] = MALI_PTE_INVALID;

    const UINT64 head = MaliPreparePresentJobRoot(privateRoot, mirror, branch, words, sizeof(words),
                                                   source, 8192, destination, 4096, &pass);
    Check(head == controlVa + MALI_PRESENT_JOB_OFFSET && privateRoot[510] == MaliPteEncodeTable(branch),
          "place executable job in the highest vacant root slot");
    BOOLEAN preserved = TRUE;
    for (UINT i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i) {
        if (i != 510 && privateRoot[i] != mirror[i])
            preserved = FALSE;
    }
    Check(preserved && mirror[510] == MALI_PTE_INVALID, "preserve all VidMm root entries");
    Check(Address(words + (0x200u / sizeof(*words)) + 2u) == controlVa + 0x300u &&
          Address(words + 8u) == source && Address(words + 6u) == destination,
          "relocate executable shader and preserve both allocation addresses");

    words[0] = CONTROL_GUARD;
    privateRoot[0] = CONTROL_GUARD;
    mirror[1] = MALI_PTE_INVALID;
    Check(!MaliPreparePresentJobRoot(privateRoot, mirror, branch, words, sizeof(words),
                                     source, 8192, destination, 4096, &pass) &&
          words[0] == CONTROL_GUARD && privateRoot[0] == CONTROL_GUARD,
          "refuse a missing parent in a range that crosses root slots");
    Check(!MaliJobRootCoversRange(mirror, MALI_JOB_GPU_VA_LIMIT - 4096u, 8192u) &&
          !MaliJobRootCoversRange(mirror, source, 0), "reject empty and out-of-range GPU addresses");
    Check(!MaliBuildJobRoot(privateRoot, mirror, branch + 1u) && privateRoot[0] == CONTROL_GUARD,
          "refuse an unaligned private page table");
    Check(!MaliBuildJobRoot(mirror, mirror, branch) && mirror[510] == MALI_PTE_INVALID,
          "refuse to publish the private branch into the VidMm root");
    for (UINT i = 1; i < MALI_JOB_ROOT_ENTRIES; ++i)
        mirror[i] = MaliPteEncodeTable(0x1000u);
    Check(!MaliBuildJobRoot(privateRoot, mirror, branch) && privateRoot[0] == CONTROL_GUARD,
          "refuse a full root rather than overwrite a Windows mapping");
}

static VOID TestScaleJobs(VOID)
{
    static const struct {
        UINT32 W, H;
        UINT32 AspectVpX, AspectVpY, AspectVpW, AspectVpH;
    } modes[] = {
        { 1080, 1728,   0,   0, 1200, 1920 },
        { 1050, 1680,   0,   0, 1200, 1920 },
        {  900, 1440,   0,   0, 1200, 1920 },
        {  800, 1280,   0,   0, 1200, 1920 },
        {  720, 1280,  60,   0, 1080, 1920 }, /* 16:9 HD -> letterbox 60px each side in portrait X */
        {  768, 1024,   0, 160, 1200, 1600 }, /* 4:3 XGA -> pillarbox 160px each side in portrait Y */
        {  600,  960,   0,   0, 1200, 1920 }, /* 2x exact integer scale */
        {  600,  800,   0, 160, 1200, 1600 }, /* 4:3 SVGA */
    };
    static UINT32 words[4096u / sizeof(UINT32) + 1u];
    const UINT64 scaleCtrlVa = 0x1000ull;
    const UINT64 scaleSrcVa = 0x200000ull;
    const UINT64 scaleDstVa = 0xC00000ull;

    for (UINT i = 0; i < ARRAYSIZE(modes); ++i) {
        const UINT32 srcPitch = modes[i].W * 4u;
        const UINT64 srcBytes = ((UINT64)srcPitch * modes[i].H + 4095ull) & ~4095ull;
        MALI_SCALE_PLAN plan = {0};

        Check(MaliPlanScaleViewport(modes[i].W, modes[i].H, srcPitch, 1200, 1920, 4800,
                                    MaliScaleAspectCentered, &plan), "plan aspect-preserving scale");
        Check(plan.VpX == modes[i].AspectVpX && plan.VpY == modes[i].AspectVpY &&
              plan.VpW == modes[i].AspectVpW && plan.VpH == modes[i].AspectVpH,
              "exact aspect viewport geometry");
        Check((((UINT64)(plan.VpW - 1u) * plan.StepX) >> 16) < modes[i].W &&
              (((UINT64)(plan.VpH - 1u) * plan.StepY) >> 16) < modes[i].H,
              "aspect scale max sample stays strictly in bounds");

        words[ARRAYSIZE(words) - 1u] = CONTROL_GUARD;
        Check(MaliPrepareScaleChain(words, 4096u, scaleCtrlVa, scaleSrcVa, srcBytes,
                                    scaleDstVa, IMAGE_BYTES, &plan),
              "pack Valhall scale compute chain");
        Check(words[ARRAYSIZE(words) - 1u] == CONTROL_GUARD, "scale chain preserves guard");
        const UINT32 *job = words + MALI_PRESENT_JOB_OFFSET / sizeof(UINT32);
        Check(job[4] == 0x00010008u && job[17] == 10u &&
              Address(job + 26) == scaleCtrlVa + 0x200u &&
              Address(job + 28) == scaleCtrlVa + 0x100u &&
              Address(job + 30) == scaleCtrlVa &&
              words[0x100u / 4u + 1u] == 31u &&
              words[19] == 0xFF000000u,
              "scale job header, FAU count=10, workgroup=0x100 and opaque black border");

        Check(MaliPlanScaleViewport(modes[i].W, modes[i].H, srcPitch, 1200, 1920, 4800,
                                    MaliScaleStretched, &plan) &&
              plan.VpX == 0 && plan.VpY == 0 && plan.VpW == 1200 && plan.VpH == 1920,
              "stretched mode fills entire panel");
        Check(MaliPlanScaleViewport(modes[i].W, modes[i].H, srcPitch, 1200, 1920, 4800,
                                    MaliScaleCentered, &plan) &&
              plan.VpW == modes[i].W && plan.VpH == modes[i].H &&
              plan.StepX == 0x10000u && plan.StepY == 0x10000u,
              "centered mode uses 1:1 step");
    }

    MALI_SCALE_PLAN badPlan = {0};
    Check(!MaliPlanScaleViewport(1920, 1200, 7680, 1200, 1920, 4800, MaliScaleAspectCentered, &badPlan),
          "reject unrotated source larger than panel width");
    Check(MaliPlanScaleViewport(600, 800, 2400, 1200, 1920, 4800, MaliScaleAspectCentered, &badPlan),
          "valid plan for negative chain tests");
    Check(!MaliPrepareScaleChain(words, 4096u, 0ull, scaleSrcVa, 600ull * 800ull * 4ull,
                                 scaleDstVa, IMAGE_BYTES, &badPlan),
          "reject null ControlVa for scale chain");
    Check(!MaliPrepareScaleChain(words, 4096u, scaleCtrlVa, scaleSrcVa, 4096ull,
                                 scaleDstVa, IMAGE_BYTES, &badPlan),
          "reject undersized source buffer for scale chain");
}

VOID mainCRTStartup(VOID)
{
    const UINT32 storedMfg = MaliMt6789PllHz(0x3F1u, 0x031E0000u);
    Check(storedMfg == 390000000u, "decode observed programmed MFGPLL");
    Check(MaliMt6789GpuClockHz(0x01020000u, 2400000000u, storedMfg) == 400000000u,
          "observed mux selects MAINPLL divided by six");
    Check(MaliMt6789GpuClockHz(0x01060000u, 2400000000u, storedMfg) == storedMfg,
          "MFGPLL is reported only when selected");
    Check(!MaliMt6789GpuClockHz(0x01020000u, 0u, storedMfg) &&
          !MaliMt6789GpuClockHz(0x01820000u, 2400000000u, storedMfg) &&
          !MaliMt6789GpuClockHz(0xDEAD0002u, 2400000000u, storedMfg),
          "unread reference PLL, gated reference and failed mux reads remain unknown");
    for (MTK_DISP_COPY_ROTATION mode = MtkDispCopyIdentity; mode <= MtkDispCopyRotate270; ++mode) {
        TestMode(mode, FALSE);
        TestMode(mode, TRUE);
    }
    TestChain();
    TestPresentPasses();
    TestPrivateJobRoot();
    TestScaleJobs();
    UINT32 control[MALI_PRESENT_JOB_SHARED_BYTES / sizeof(UINT32)];
    control[0] = CONTROL_GUARD;
    const MTK_DISP_COPY_PLAN good = {0, 0, 4, 64, 64, 16, 16};
    MTK_DISP_COPY_PLAN invalid = good;
    invalid.SourceXStep = -4;
    Check(!MaliPreparePresentCopyChain(control, sizeof(control), COMMAND_GPU_VA, SOURCE_GPU_VA,
                       IMAGE_BYTES, DESTINATION_GPU_VA, IMAGE_BYTES, &invalid, 1), "reject negative source underflow");
    invalid = good;
    invalid.SourceYStep = 0x40000000;
    Check(!MaliPreparePresentCopyChain(control, sizeof(control), COMMAND_GPU_VA, SOURCE_GPU_VA,
                       1ull << 36, DESTINATION_GPU_VA, IMAGE_BYTES, &invalid, 1), "reject a signed shader delta overflow");
    invalid = good;
    invalid.DestinationPitch = 0x40000000;
    Check(!MaliPreparePresentCopyChain(control, sizeof(control), COMMAND_GPU_VA, SOURCE_GPU_VA,
                       IMAGE_BYTES, DESTINATION_GPU_VA, 1ull << 36, &invalid, 1), "reject an unsigned destination delta overflow");
    Check(!MaliPreparePresentCopyChain(control, sizeof(control), COMMAND_GPU_VA, SOURCE_GPU_VA,
                       IMAGE_BYTES, DESTINATION_GPU_VA, 1023, &good, 1), "reject a short destination allocation");
    Check(!MaliPreparePresentCopyChain(control, sizeof(control), COMMAND_GPU_VA, SOURCE_GPU_VA,
                       IMAGE_BYTES, SOURCE_GPU_VA + 4u, IMAGE_BYTES, &good, 1), "reject source/destination overlap");
    Check(!MaliPreparePresentCopyChain(control, sizeof(control), SOURCE_GPU_VA, SOURCE_GPU_VA,
                       IMAGE_BYTES, DESTINATION_GPU_VA, IMAGE_BYTES, &good, 1), "reject descriptor overlap");
    Check(!MaliPreparePresentCopyChain(control, sizeof(control), COMMAND_GPU_VA, (1ull << 48) - 4u,
                       IMAGE_BYTES, DESTINATION_GPU_VA, IMAGE_BYTES, &good, 1), "reject an out-of-range GPU VA");
    Check(!MaliPreparePresentCopyChain(control, sizeof(control) - 4u, COMMAND_GPU_VA, SOURCE_GPU_VA,
                       IMAGE_BYTES, DESTINATION_GPU_VA, IMAGE_BYTES, &good, 1), "reject a short control buffer");
    Check(control[0] == CONTROL_GUARD, "rejected work preserves command storage");
    CHAR summary[80];
    DWORD written;
    wsprintfA(summary, "Valhall present job checks=%u failures=%u\r\n", Checks, Failures);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), summary, (DWORD)lstrlenA(summary), &written, NULL);
    ExitProcess(Failures ? 1 : 0);
}

