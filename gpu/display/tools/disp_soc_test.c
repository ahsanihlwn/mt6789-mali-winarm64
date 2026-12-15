/*
 * disp_soc_test.c  -  Host test for the display SoC descriptor table.
 *
 * Pure data checks: no device, no driver, no GPU. The point is that the
 * numbers that were measured from the vendor device tree stay internally
 * consistent (aligned, non-overlapping, IRQ mapping closed, scan-out chain
 * complete), so a future display miniport can trust the table.
 *
 * CRT-free, like the other host tools: own entry point, only kernel32 imported.
 *
 * SPDX-License-Identifier: MIT
 */
#include <windows.h>
#include <stdint.h>
#include "mtk_disp_soc.h"
#include "mtk_disp_panel.h"
#include "mtk_disp_gce.h"
#include "mtk_disp_m4u.h"
#include "mtk_disp_present.h"
#include "mtk_disp_copy.h"

static int g_Failures = 0;
static int g_Checks   = 0;

void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0; i < n; ++i)
        d[i] = s[i];
    return dst;
}

static void t_puts(const char *s)
{
    DWORD written = 0;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(h, s, (DWORD)lstrlenA(s), &written, NULL);
}

static void t_putu(uint32_t v)
{
    char buf[16];
    int  n = 0;
    if (v == 0) {
        buf[n++] = '0';
    }
    while (v) {
        buf[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    char out[16];
    for (int i = 0; i < n; ++i) {
        out[i] = buf[n - 1 - i];
    }
    out[n] = 0;
    t_puts(out);
}

static void check(int cond, const char *what)
{
    g_Checks++;
    if (!cond) {
        g_Failures++;
        t_puts("FAIL: ");
        t_puts(what);
        t_puts("\n");
    }
}

static void check_u32(int cond, const char *what, uint32_t got, uint32_t want)
{
    if (!cond) {
        g_Failures++;
        t_puts("FAIL: ");
        t_puts(what);
        t_puts(" got=");
        t_putu(got);
        t_puts(" want=");
        t_putu(want);
        t_puts("\n");
    }
    g_Checks++;
}

typedef struct _GCE_TEST_IO {
    UINT32 Registers[0x80 / 4];
    UINT32 Writes;
    UINT32 LastOffset;
    UINT32 Stalls;
    BOOLEAN ResetStuck;
    BOOLEAN SuspendStuck;
    BOOLEAN IgnoreEnable;
} GCE_TEST_IO;

static UINT32 ReadGce(void *context, UINT32 offset)
{
    const GCE_TEST_IO *device = context;
    return device->Registers[offset / 4];
}

static void WriteGce(void *context, UINT32 offset, UINT32 value)
{
    GCE_TEST_IO *device = context;
    ++device->Writes;
    device->LastOffset = offset;
    if (offset == 0x10) {
        device->Registers[offset / 4] &= value;
        return;
    }
    if (!offset && !device->ResetStuck) {
        device->Registers[0] = 0;
        device->Registers[0x0c / 4] = 0;
        return;
    }
    if (offset == 0x08 && value == 1 && !device->SuspendStuck)
        device->Registers[0x0c / 4] |= 2;
    if (offset == 0x04 && value == 1 && device->IgnoreEnable)
        return;
    device->Registers[offset / 4] = value;
}

static void StallGce(void *context)
{
    GCE_TEST_IO *device = context;
    ++device->Stalls;
}

static void CheckGceFlip(void)
{
    static GCE_TEST_IO device;
    const MTK_DISP_GCE_IO io = {ReadGce, WriteGce, StallGce, &device};
    MTK_DISP_GCE_FLIP flip = {0};
    const UINT64 packetAddress = 0x81234000ull;
    const UINT32 idleRegisters[] = {0x00, 0x04, 0x08, 0x10, 0x14};
    check(MtkDispGceThreadIsIdle(&io), "observe an idle GCE thread before taking ownership");
    for (SIZE_T i = 0; i < ARRAYSIZE(idleRegisters); ++i) {
        const UINT32 reg = idleRegisters[i] / 4;
        device.Registers[reg] = 1;
        check(!MtkDispGceThreadIsIdle(&io), "do not claim a thread with pending state");
        device.Registers[reg] = 0xffffffffu;
        check(!MtkDispGceThreadIsIdle(&io), "reject an inaccessible GCE thread");
        device.Registers[reg] = 0;
    }
    check(device.Writes == 0, "checking GCE ownership never resets or writes the thread");
    check(MtkDispGceSubmitFlip(&io, &flip, packetAddress + 1, 4) == MtkDispGceInvalid &&
          MtkDispGceSubmitFlip(&io, &flip, 0x7ffffffe8ull, 4) == MtkDispGceInvalid &&
          device.Writes == 0, "reject invalid DMA addresses before any mailbox write");
    device.Registers[0x04 / 4] = 1;
    check(MtkDispGceSubmitFlip(&io, &flip, packetAddress, 4) == MtkDispGceBusy &&
          device.Writes == 0, "leave an enabled GCE thread alone");
    device.Registers[0x04 / 4] = 0;
    device.Registers[0x10 / 4] = 0x13;
    check(MtkDispGceSubmitFlip(&io, &flip, packetAddress, 4) == MtkDispGceSubmitted &&
          flip.InFlight && device.LastOffset == 0x04 && device.Registers[0x10 / 4] == 0 &&
          device.Registers[0x14 / 4] == 0x13 && device.Registers[0x40 / 4] == 4 &&
          device.Registers[0x20 / 4] == (packetAddress >> 3) &&
          device.Registers[0x24 / 4] == (packetAddress >> 3) + 5,
          "program exact packet range, clear stale IRQ and enable last");
    const UINT32 writes = device.Writes;
    check(MtkDispGceSubmitFlip(&io, &flip, packetAddress, 4) == MtkDispGceBusy &&
          MtkDispGceCompleteFlip(&io, &flip) == MtkDispGcePending &&
          flip.InFlight && device.Writes == writes, "keep a single pending packet pinned");
    device.Registers[0x10 / 4] = 1;
    check(MtkDispGceCompleteFlip(&io, &flip) == MtkDispGceUnsafe && flip.InFlight,
          "ignore a done IRQ with the PC at the first instruction");
    device.Registers[0x20 / 4] = flip.EndPc - 1;
    check(MtkDispGceCompleteFlip(&io, &flip) == MtkDispGceExecuted && !flip.InFlight &&
          device.Registers[0x04 / 4] == 0 && device.Registers[0x14 / 4] == 0 &&
          device.Registers[0x10 / 4] == 0, "retire only after a terminal done IRQ and verified disable");

    check(MtkDispGceSubmitFlip(&io, &flip, packetAddress, 4) == MtkDispGceSubmitted,
          "reuse the retired GCE thread");
    device.Registers[0x10 / 4] = 0x13;
    device.Registers[0x20 / 4] = flip.EndPc;
    check(MtkDispGceCompleteFlip(&io, &flip) == MtkDispGceFault && !flip.InFlight,
          "give the fault precedence over done even at the final PC");
    check(MtkDispGceSubmitFlip(&io, &flip, packetAddress, 4) == MtkDispGceSubmitted,
          "submit a new packet after aborting a fault");
    device.SuspendStuck = TRUE;
    check(MtkDispGceAbortFlip(&io, &flip) == MtkDispGceUnsafe && flip.InFlight &&
          device.Stalls == 100, "retain DMA ownership if the thread cannot suspend");
    device.SuspendStuck = FALSE;
    check(MtkDispGceAbortFlip(&io, &flip) == MtkDispGceAborted && !flip.InFlight,
          "drain a stalled packet once suspend is reachable");
    device.ResetStuck = TRUE;
    check(MtkDispGceSubmitFlip(&io, &flip, packetAddress, 4) == MtkDispGceUnsafe &&
          !flip.InFlight && device.Registers[0x04 / 4] == 0 && device.Stalls == 110,
          "bound the reset poll and leave a stuck thread disabled");
    device.ResetStuck = FALSE;
    device.Registers[0] = 0;
    device.IgnoreEnable = TRUE;
    check(MtkDispGceSubmitFlip(&io, &flip, packetAddress, 4) == MtkDispGceUnsafe && flip.InFlight,
          "keep DMA pinned if task enable does not read back");
    check(MtkDispGceAbortFlip(&io, &flip) == MtkDispGceAborted && !flip.InFlight,
          "retire the uncertain DMA packet only after a verified abort");
}

static void CheckM4uTable(void)
{
    static UINT32 root[MTK_DISP_M4U_ROOT_ENTRIES];
    static UINT32 leaves[3 * MTK_DISP_M4U_LEAF_ENTRIES];
    static UINT64 frames[MTK_DISP_M4U_LEAF_ENTRIES + 1];
    static UINT64 nextFrames[] = {0x400003, 0x700004};
    MTK_DISP_M4U_STORAGE storage = {root, leaves, 0x80000000, 0x80010000, 3};
    MTK_DISP_M4U_MAPPING maps[] = {
        {0x91000000, frames, ARRAYSIZE(frames)},
        {0xf0000000, nextFrames, ARRAYSIZE(nextFrames)}
    };
    for (SIZE_T i = 0; i < ARRAYSIZE(frames); ++i)
        frames[i] = 0x100001u + i;
    frames[0] = 0x40000;
    frames[1] = 0x100001;
    frames[2] = 0x200002;
    root[1] = 0xffffffffu;
    leaves[2 * MTK_DISP_M4U_LEAF_ENTRIES + 10] = 0xffffffffu;
    check(MtkDispM4uBuildInactiveTable(&storage, maps, ARRAYSIZE(maps)),
          "create an inactive root for two display buffers");
    check(root[1] == 0 && root[0x910] == 0x80010009u &&
          root[0x911] == 0x80010409u && root[0xf00] == 0x80010809u &&
          root[0xfff] == 0 && root[0x1000] == 0 && root[0x3fff] == 0,
          "clear the full 34-bit root and link only the owned IOVA slots");
    check(leaves[0] == 0x40000c42u && leaves[1] == 0x00001e42u &&
          leaves[2] == 0x00002c52u &&
          leaves[MTK_DISP_M4U_LEAF_ENTRIES] == 0x00101e42u &&
          leaves[MTK_DISP_M4U_LEAF_ENTRIES + 1] == 0 &&
          leaves[2 * MTK_DISP_M4U_LEAF_ENTRIES] == 0x00003c62u &&
          leaves[2 * MTK_DISP_M4U_LEAF_ENTRIES + 1] == 0x00004e72u &&
          leaves[2 * MTK_DISP_M4U_LEAF_ENTRIES + 10] == 0,
          "encode a discontinuous PFN list and all three MTK physical address bits");
    check(MtkDispM4uCoversRange(&storage, 0x910ff000u, 8192) &&
          !MtkDispM4uCoversRange(&storage, 0x910ff000u, 8193) &&
          !MtkDispM4uCoversRange(&storage, 0x92000000u, 4096),
          "admit a mapped scanout through a leaf boundary and reject holes");

    const UINT32 original = root[0x910];
    nextFrames[1] = 0x800000;
    check(!MtkDispM4uBuildInactiveTable(&storage, maps, ARRAYSIZE(maps)) &&
          root[0x910] == original &&
          leaves[2 * MTK_DISP_M4U_LEAF_ENTRIES + 1] == 0x00004e72u,
          "reject an unaddressable PFN without partially rewriting either table");
    nextFrames[1] = 0x80010;
    check(!MtkDispM4uBuildInactiveTable(&storage, maps, ARRAYSIZE(maps)),
          "reject a scanout alias into the tables");
    nextFrames[1] = 0x700004;
    maps[1].Iova = 0x91100000;
    check(!MtkDispM4uBuildInactiveTable(&storage, maps, ARRAYSIZE(maps)),
          "reject overlapping display ranges");
    maps[1].Iova = 0xfff00000;
    maps[1].PageCount = 257;
    check(!MtkDispM4uBuildInactiveTable(&storage, maps, ARRAYSIZE(maps)),
          "reject an overrun into the next M4U domain");
    maps[1].PageCount = ARRAYSIZE(nextFrames);
    storage.LeafTables = 2;
    check(!MtkDispM4uBuildInactiveTable(&storage, maps, ARRAYSIZE(maps)),
          "reject exhausted leaf table storage");
    storage.LeafTables = 3;
    storage.LeafAddress = storage.RootAddress + 0x400;
    check(!MtkDispM4uBuildInactiveTable(&storage, maps, ARRAYSIZE(maps)),
          "reject root and leaf table physical aliasing");
}

static void CheckBootPrimaryMapping(void)
{
    static UINT32 root[MTK_DISP_M4U_ROOT_ENTRIES];
    static UINT32 leaves[11 * MTK_DISP_M4U_LEAF_ENTRIES];
    static UINT64 frames[2250];
    static UINT8 resident[512];
    const MTK_DISP_M4U_STORAGE storage = {root, leaves, 0x82000000, 0x82010000, 11};
    const MTK_DISP_PRIMARY boot = {0xfec0b000u, 9216000u, 1200, 1920, 4800};
    MTK_DISP_M4U_MAPPING mapping = {0};
    MTK_DISP_M4U_APERTURE aperture = {0xa0000000u, 0x200000u, 0, 0, resident, ARRAYSIZE(resident)};

    frames[0] = 42;
    check(!MtkDispM4uDescribeIdentityPrimary(&boot, frames, ARRAYSIZE(frames) - 1, &mapping) &&
          frames[0] == 42 && !mapping.Iova, "refuse incomplete framebuffer page storage");
    MTK_DISP_PRIMARY invalid = boot;
    invalid.MappedBytes += 4096;
    check(!MtkDispM4uDescribeIdentityPrimary(&invalid, frames, ARRAYSIZE(frames), &mapping) &&
          frames[0] == 42 && !mapping.Iova, "do not include pages beyond the exact POST image");
    invalid = boot;
    invalid.DisplayAddress += 4;
    check(!MtkDispM4uDescribeIdentityPrimary(&invalid, frames, ARRAYSIZE(frames), &mapping),
          "do not round down a POST address that starts inside a page");
    invalid = boot;
    invalid.DisplayAddress = 0xfff00000u;
    check(!MtkDispM4uDescribeIdentityPrimary(&invalid, frames, ARRAYSIZE(frames), &mapping),
          "do not wrap the identity range beyond the OVL address domain");
    check(MtkDispM4uDescribeIdentityPrimary(&boot, frames, ARRAYSIZE(frames), &mapping) &&
          mapping.Iova == 0xfec0b000u && mapping.PageCount == 2250 &&
          frames[0] == 0xfec0bu && frames[2249] == 0xff4d4u,
          "derive only the contiguous pages covering the actual board geometry");
    check(MtkDispM4uBuildInactiveWithAperture(&storage, &mapping, 1, &aperture) &&
          aperture.FirstLeaf == 9 && root[0xfec] == 0x82010009u && root[0xff4] == 0x82012009u &&
          root[0xa00] == 0x82012409u && root[0xa01] == 0x82012809u,
          "build the offset boot mapping and independent paging window");
    check(leaves[10] == 0 && leaves[11] == 0xfec0bc42u &&
          leaves[2260] == 0xff4d4c42u && leaves[2261] == 0 &&
          MtkDispM4uCoversRange(&storage, boot.DisplayAddress, boot.MappedBytes) &&
          !MtkDispM4uCoversRange(&storage, boot.DisplayAddress - 4096u, 4096u) &&
          !MtkDispM4uCoversRange(&storage, boot.DisplayAddress + boot.MappedBytes, 4096u),
          "leave preceding and following framebuffer neighbors unmapped");
    MTK_DISP_M4U_MAPPING sharedLeaf[] = {mapping, {0xff4d6000u, frames, 1}};
    check(!MtkDispM4uBuildInactiveTable(&storage, sharedLeaf, ARRAYSIZE(sharedLeaf)) &&
          leaves[10] == 0 && leaves[11] == 0xfec0bc42u,
          "reject a second mapping in an occupied leaf without rewriting the tree");
    aperture.Base = 0xff400000u;
    check(!MtkDispM4uBuildInactiveWithAperture(&storage, &mapping, 1, &aperture) &&
          root[0xff4] == 0x82012009u, "reject a paging window overlapping the last boot leaf");

    check(MtkDispM4uPostArenaLeafCount(&boot, 0xa0000000u, 0x200000u) == 11 &&
          !MtkDispM4uPostArenaLeafCount(&boot, 0xff400000u, 0x200000u) &&
          !MtkDispM4uPostArenaLeafCount(&boot, 0xfff00000u, 0x200000u) &&
          !MtkDispM4uPostArenaLeafCount(&boot, 0xa0001000u, 0x200000u),
          "size the exact root slots and reject overlapping or invalid paging windows");
    aperture.Base = 0xa0000000u;
    root[0xff4] = 0;
    resident[0] = 1;
    check(MtkDispM4uBuildPostArena(&storage, &boot, &aperture) &&
          aperture.FirstLeaf == 9 && root[0xff4] == 0x82012009u && root[0xa01] == 0x82012809u &&
          MtkDispM4uIsIdentityRange(&storage, boot.DisplayAddress, boot.MappedBytes) &&
          !resident[0] && !MtkDispM4uCoversRange(&storage, aperture.Base, 4096),
          "prepare the pinned POST map and a completely empty VidMm aperture without a PFN array");
    mapping.PageFrames = NULL;
    check(!MtkDispM4uBuildInactiveWithAperture(&storage, &mapping, 1, &aperture) &&
          root[0xff4] == 0x82012009u, "keep generic builders strict about missing backing PFNs");
}

typedef struct _M4U_TEST_IO {
    UINT32 Registers[0x130 / 4];
    UINT32 RootReadbackBits;
    UINT32 Writes;
    UINT32 Requests;
    UINT32 Stalls;
    UINT32 HoldAtRequest;
    UINT32 MissAckAtRequest;
    BOOLEAN DropRoot;
} M4U_TEST_IO;

static UINT32 ReadM4u(void *context, UINT32 offset)
{
    const M4U_TEST_IO *unit = context;
    return unit->Registers[offset / 4] | (offset ? 0 : unit->RootReadbackBits);
}

static void WriteM4u(void *context, UINT32 offset, UINT32 value)
{
    M4U_TEST_IO *unit = context;
    ++unit->Writes;
    if (!offset && unit->DropRoot) {
        unit->DropRoot = FALSE;
        return;
    }
    unit->Registers[offset / 4] = value;
    if (offset == 0x20 && value == 1) {
        ++unit->Requests;
        if (unit->Requests != unit->HoldAtRequest) {
            unit->Registers[0x20 / 4] = 0;
            if (unit->Requests != unit->MissAckAtRequest)
                unit->Registers[0x12c / 4] = 1;
        }
    }
}

static void StallM4u(void *context)
{
    M4U_TEST_IO *unit = context;
    ++unit->Stalls;
}

static void CheckM4uPublication(void)
{
    static M4U_TEST_IO unit;
    static UINT32 root[MTK_DISP_M4U_ROOT_ENTRIES];
    static UINT32 leaf[MTK_DISP_M4U_LEAF_ENTRIES];
    const MTK_DISP_MMIO io = {ReadM4u, WriteM4u, StallM4u, &unit};
    const MTK_DISP_M4U_STORAGE storage = {root, leaf, 0x82000000, 0x82010000, 1};
    MTK_DISP_M4U_ROOT_LEASE lease = {0};
    unit.Registers[0] = 0xf8000000u;
    check(MtkDispM4uPublishRoot(&io, &lease, 0, &storage) == MtkDispM4uRejected &&
          unit.Writes == 0 && !lease.CandidateMayBeReferenced, "reject an unexpected live M4U root");

    unit.Registers[0x12c / 4] = 1;
    check(MtkDispM4uPublishRoot(&io, &lease, 0xf8000000u, &storage) == MtkDispM4uPublished &&
          unit.Registers[0] == storage.RootAddress && unit.Registers[0x24 / 4] == 0 &&
          unit.Registers[0x28 / 4] == 0xfffff003u && unit.Registers[0x2c / 4] == 3 &&
          unit.Requests == 1 && !unit.Registers[0x12c / 4] && lease.CandidateMayBeReferenced,
          "publish the root with a fresh 34-bit two-level TLB acknowledgement");
    check(MtkDispM4uRootIsActive(&io, &lease, &storage), "admit presents on the confirmed root");
    check(MtkDispM4uPublishRoot(&io, &lease, 0xf8000000u, &storage) == MtkDispM4uRejected &&
          unit.Requests == 1, "reject overlapping M4U root changes");
    check(MtkDispM4uRestoreRoot(&io, &lease) == MtkDispM4uRestored &&
          unit.Registers[0] == 0xf8000000u && unit.Requests == 2 && !lease.CandidateMayBeReferenced &&
          !MtkDispM4uRootIsActive(&io, &lease, &storage),
          "restore and invalidate before releasing the candidate root");

    unit.DropRoot = TRUE;
    check(MtkDispM4uPublishRoot(&io, &lease, 0xf8000000u, &storage) == MtkDispM4uRestored &&
          unit.Registers[0] == 0xf8000000u && unit.Requests == 3 && !lease.CandidateMayBeReferenced,
          "verify restoration after a dropped PT base write");

    unit.HoldAtRequest = 4;
    check(MtkDispM4uPublishRoot(&io, &lease, 0xf8000000u, &storage) == MtkDispM4uUncertain &&
          unit.Registers[0] == storage.RootAddress && lease.CandidateMayBeReferenced &&
          unit.Requests == 4 && unit.Stalls == 1000 &&
          !MtkDispM4uRootIsActive(&io, &lease, &storage),
          "retain both mappings when the invalidation is still in flight");
    unit.Registers[0x20 / 4] = 0;
    unit.Registers[0x12c / 4] = 1;
    check(MtkDispM4uRestoreRoot(&io, &lease) == MtkDispM4uRestored &&
          unit.Registers[0] == 0xf8000000u && unit.Requests == 5 && !lease.CandidateMayBeReferenced,
          "drain a late acknowledgement and require a fresh one for restore");

    unit.MissAckAtRequest = 6;
    check(MtkDispM4uPublishRoot(&io, &lease, 0xf8000000u, &storage) == MtkDispM4uRestored &&
          unit.Registers[0] == 0xf8000000u && unit.Requests == 7 && unit.Stalls == 2000 &&
          !lease.CandidateMayBeReferenced,
          "restore if the invalidate command is idle but its acknowledgement is absent");

    unit.Registers[0] = 0;
    unit.RootReadbackBits = 4;
    check(ReadM4u(&unit, 0) == 4 &&
          MtkDispM4uPublishRoot(&io, &lease, 0, &storage) == MtkDispM4uPublished &&
          lease.OriginalRoot == 0 && MtkDispM4uRootIsActive(&io, &lease, &storage) &&
          unit.Registers[0] == storage.RootAddress &&
          MtkDispM4uRestoreRoot(&io, &lease) == MtkDispM4uRestored &&
          unit.Registers[0] == 0 && ReadM4u(&unit, 0) == 4,
          "compare the native M4U address field and write only the address");
    unit.Registers[0] = 0x80;
    check(MtkDispM4uPublishRoot(&io, &lease, 0, &storage) == MtkDispM4uRejected &&
          !lease.CandidateMayBeReferenced,
          "reject an unexpected low address bit in the live root");
}

static void CheckM4uAperture(void)
{
    static UINT32 root[MTK_DISP_M4U_ROOT_ENTRIES];
    static UINT32 leaves[3 * MTK_DISP_M4U_LEAF_ENTRIES];
    const UINT64 frames[] = {0x40000u, 0x700004u, 0x80008u};
    const MTK_DISP_M4U_STORAGE storage = {root, leaves, 0x82000000, 0x82010000, 3};
    const MTK_DISP_M4U_MAPPING boot = {0x90000000u, frames, 1};
    static UINT8 resident[512];
    MTK_DISP_M4U_APERTURE aperture = {0xa0000000u, 0x200000u, 0, 0, resident, ARRAYSIZE(resident)};
    MTK_DISP_M4U_APERTURE overlap = {boot.Iova, 0x100000u, 0, 0, resident, 256};
    static M4U_TEST_IO unit;
    const MTK_DISP_MMIO io = {ReadM4u, WriteM4u, StallM4u, &unit};
    MTK_DISP_M4U_ROOT_LEASE lease = {0};
    const UINT32 crossing = 0xa00ff000u;

    root[0x900] = 0x1234;
    check(!MtkDispM4uBuildInactiveWithAperture(&storage, &boot, 1, &overlap) && root[0x900] == 0x1234,
          "reject a reservation colliding with boot scanout before editing the table");
    check(MtkDispM4uBuildInactiveWithAperture(&storage, &boot, 1, &aperture) &&
          aperture.FirstLeaf == 1 && aperture.RootAddress == storage.RootAddress &&
          root[0xa00] == 0x82010409u && root[0xa01] == 0x82010809u && !leaves[MTK_DISP_M4U_LEAF_ENTRIES],
          "reserve empty leaves without covering them with resident pages");
    check(MtkDispM4uUpdateAperture(&io, &lease, &storage, &aperture, crossing, frames, 3, 0) == MtkDispM4uRejected &&
          unit.Writes == 0, "do not edit pages behind a root the hardware has not acquired");
    check(MtkDispM4uPublishRoot(&io, &lease, 0, &storage) == MtkDispM4uPublished,
          "publish a boot scanout alongside the empty paging window");

    const UINT64 badFrames[] = {frames[0], storage.RootAddress >> 12};
    UINT32 writes = unit.Writes;
    check(MtkDispM4uUpdateAperture(&io, &lease, &storage, &aperture, crossing, badFrames, 2, 0) == MtkDispM4uRejected &&
          unit.Writes == writes && !MtkDispM4uCoversRange(&storage, crossing, 4096),
          "reject a PFN entering table storage without mapping an earlier valid page");
    check(MtkDispM4uUpdateAperture(&io, &lease, &storage, &aperture, crossing, frames, 3, 0) == MtkDispM4uPublished &&
          unit.Registers[0] == storage.RootAddress && unit.Registers[0x24 / 4] == crossing &&
          unit.Registers[0x28 / 4] == 0xa0101000u && unit.Requests == 2 &&
          MtkDispM4uCoversRange(&storage, crossing, 12288) && MtkDispM4uCoversRange(&storage, boot.Iova, 4096),
          "page in a discontiguous surface across two leaves without replacing the live root");
    writes = unit.Writes;
    check(MtkDispM4uUpdateAperture(&io, &lease, &storage, &aperture, crossing, frames, 3, 0) == MtkDispM4uRejected &&
          MtkDispM4uUpdateAperture(&io, &lease, &storage, &aperture, 0xa01ff000u, frames, 2, 0) == MtkDispM4uRejected &&
          unit.Writes == writes, "reject overwrite of an owned page or overflow off the aperture");
    check(MtkDispM4uUpdateAperture(&io, &lease, &storage, &aperture, 0xa0100000u, NULL, 1, 0x80004u) == MtkDispM4uPublished &&
          MtkDispM4uCoversRange(&storage, crossing, 4096) && MtkDispM4uCoversRange(&storage, 0xa0101000u, 4096) &&
          MtkDispM4uCoversRange(&storage, crossing, 12288) &&
          leaves[2 * MTK_DISP_M4U_LEAF_ENTRIES] == 0x80004c42u &&
          !MtkDispM4uApertureAllowsScanout(&aperture, crossing, 12288),
          "retire to the VidMm placeholder without exposing it as scanout");
    check(MtkDispM4uUpdateAperture(&io, &lease, &storage, &aperture, 0xa0100000u, frames, 1, 0) == MtkDispM4uPublished &&
          MtkDispM4uApertureAllowsScanout(&aperture, crossing, 12288), "reuse a dummy-backed page after range invalidation");

    unit.MissAckAtRequest = unit.Requests + 1;
    check(MtkDispM4uUpdateAperture(&io, &lease, &storage, &aperture, crossing, NULL, 3, 0) == MtkDispM4uUncertain &&
          unit.Stalls == 1000 && lease.CandidateMayBeReferenced && !MtkDispM4uRootIsActive(&io, &lease, &storage),
          "keep the uncertain root and disable presents when range invalidation is not acknowledged");
    check(MtkDispM4uRestoreRoot(&io, &lease) == MtkDispM4uRestored && !lease.CandidateMayBeReferenced,
          "recover the previous root after the owner quiesces its requesters");
}

static UINT32 ReadOvl0(void *context, UINT32 offset)
{
    const UINT32 *registers = context;
    if ((offset & 3u) || offset >= 0x1000)
        return 0xffffffffu;
    return registers[offset / 4u];
}

static void CheckOvl0M4uRoute(void)
{
    static UINT32 registers[0x1000 / 4];
    const MTK_DISP_MMIO larb = {ReadOvl0, NULL, NULL, registers};
    registers[0x380 / 4] = 1;
    check(!MtkDispOvl0RoutesToM4uBank0(&larb), "LARB port 0 cannot prove the OVL0 port 2 route");
    registers[0x388 / 4] = 3;
    check(MtkDispOvl0RoutesToM4uBank0(&larb), "OVL0 port 2 uses M4U bank 0 with translation enabled");
    registers[0x388 / 4] = 0x1001;
    check(!MtkDispOvl0RoutesToM4uBank0(&larb), "one mismatched bank selector rejects the OVL0 route");
    registers[0x388 / 4] = 0xffffffffu;
    check(!MtkDispOvl0RoutesToM4uBank0(&larb), "unavailable LARB0 cannot prove the OVL0 route");
}

static void AckVideoIrq(void *context, UINT32 offset, UINT32 value)
{
    UINT32 *registers = context;
    if (offset < 0x1000)
        registers[offset / 4u] &= value;
}

static void WriteDsiFrameProbe(void *context, UINT32 offset, UINT32 value)
{
    UINT32 *reg = context;
    if (offset == 0x08 && !(reg[0] & 1u))
        reg[offset / 4u] = value;
    if (offset == 0x0c && (reg[0] & 4u))
        reg[0] &= ~4u;
    else if (offset == 0x0c && !(reg[0] & 2u))
        reg[offset / 4u] &= value;
}

static void CheckDsiFrameArm(void)
{
    static UINT32 config[0x104 / 4];
    static UINT32 ovl[0x010 / 4];
    static UINT32 dsi[0x018 / 4];
    static const MTK_DISP_VIDEO_REGISTERS reg = {.Region = {
        [MTK_DISP_REGION_SYS_CONFIG] = {ReadOvl0, NULL, NULL, config},
        [MTK_DISP_REGION_OVL0] = {ReadOvl0, NULL, NULL, ovl},
        [MTK_DISP_REGION_DSI0] = {ReadOvl0, WriteDsiFrameProbe, NULL, dsi}
    }};
    ovl[0x00c / 4] = 0x00400001u;
    dsi[0x014 / 4] = 3;
    dsi[0x00c / 4] = 17;
    config[0x100 / 4] = 1u << 19;
    check(MtkDispArmDsiFrameInterrupt(&reg, 3) == MtkDispDsiArmRejected && dsi[0x00c / 4] == 17,
          "leave the panel alone when DSI clocks are gated");
    config[0x100 / 4] = 0;
    dsi[0x008 / 4] = 2;
    check(MtkDispArmDsiFrameInterrupt(&reg, 3) == MtkDispDsiArmRejected && dsi[0x008 / 4] == 2,
          "leave an existing interrupt owner intact");
    dsi[0x008 / 4] = 0;
    check(MtkDispArmDsiFrameInterrupt(&reg, 1) == MtkDispDsiArmRejected && dsi[0x00c / 4] == 17,
          "reject a changed DSI video mode before arming");
    check(MtkDispArmDsiFrameInterrupt(&reg, 3) == MtkDispDsiArmActive &&
          dsi[0x008 / 4] == 16 && dsi[0x00c / 4] == 1,
          "arm only frame done and clear only the old frame status");
    const MTK_DISP_MMIO *io = &reg.Region[MTK_DISP_REGION_DSI0];
    check(MtkDispMaskDsiFrameInterrupt(io) && dsi[0x008 / 4] == 0,
          "restore the masked baseline after arming");
    dsi[0] = 1; /* drop the next enable write */
    check(MtkDispArmDsiFrameInterrupt(&reg, 3) == MtkDispDsiArmUnconfirmed && dsi[0x008 / 4] == 0,
          "require cleanup for an unconfirmed enable write");
}

static void WriteDirectTrialOvl(void *context, UINT32 offset, UINT32 value)
{
    UINT32 *reg = context;
    if (offset == 0x008u && !(reg[0] & 2u))
        reg[offset / 4u] &= value;
    if ((offset == 0xf60u || offset == 0x028u || offset == 0x02cu ||
         offset == 0x050u || offset == 0x260u) && !reg[0])
        reg[offset / 4u] = value;
}

static UINT32 directDsiReads;

static UINT32 ReadDirectTrialDsi(void *context, UINT32 offset)
{
    ++directDsiReads;
    return ReadOvl0(context, offset);
}

static void CheckDirectTrial(void)
{
    static UINT32 config[0x1000 / 4];
    static UINT32 ovl[0x1000 / 4];
    static UINT32 larb[0x1000 / 4];
    static UINT32 dsi[0x1000 / 4];
    static const MTK_DISP_VIDEO_REGISTERS reg = {.Region = {
        [MTK_DISP_REGION_SYS_CONFIG] = {ReadOvl0, NULL, NULL, config},
        [MTK_DISP_REGION_OVL0] = {ReadOvl0, WriteDirectTrialOvl, NULL, ovl},
        [MTK_DISP_REGION_SMI_LARB0] = {ReadOvl0, NULL, NULL, larb},
        [MTK_DISP_REGION_DSI0] = {ReadDirectTrialDsi, WriteDsiFrameProbe, NULL, dsi}
    }};
    const MTK_DISP_PRIMARY post = {0xfec0b000u, 9216000u, 1200, 1920, 4800};
    const MTK_DISP_PRIMARY buffer = {0xfce6c000u, 9216000u, 1200, 1920, 4800};
    static MTK_DISP_DIRECT_TRIAL trial;
    ovl[0x00c / 4] = 0x00400001u;
    ovl[0x008 / 4] = 3;
    ovl[0x020 / 4] = 0x078004b0u;
    ovl[0x02c / 4] = 2;
    ovl[0x050 / 4] = 0x000020ffu;
    ovl[0x058 / 4] = 0x078004b0u;
    ovl[0x064 / 4] = 4800;
    ovl[0xf60 / 4] = (UINT32)post.DisplayAddress;
    dsi[0x014 / 4] = 3;
    larb[0x388 / 4] = 1;
    check(!MtkDispPrepareDirectTrial(&reg, &post, &buffer, 3, &trial),
          "never submit a direct buffer while OVL is translated");
    larb[0x388 / 4] = 0;
    check(!MtkDispPrepareDirectTrial(&reg, &post, &post, 3, &trial) &&
          MtkDispPrepareDirectTrial(&reg, &post, &buffer, 3, &trial) && !MtkDispDirectTrialReferencesBuffer(&trial),
          "prepare only a separate buffer with the live POST layout");
    MtkDispAdvanceDirectTrial(&reg, &trial);
    check(ovl[0xf60 / 4] == buffer.DisplayAddress && ovl[0x008 / 4] == 1 &&
          MtkDispDirectTrialReferencesBuffer(&trial) && !trial.ObservedAddress,
          "write at a fresh DSI event and hold the buffer until POST returns");
    ovl[0x008 / 4] |= 2;
    ovl[0] = 1;
    MtkDispAdvanceDirectTrial(&reg, &trial);
    check(trial.ObservedAddress == buffer.DisplayAddress && ovl[0xf60 / 4] == buffer.DisplayAddress &&
          MtkDispDirectTrialReferencesBuffer(&trial), "retain a displayed buffer when the restore write is lost");
    ovl[0] = 0;
    MtkDispAdvanceDirectTrial(&reg, &trial);
    check(ovl[0xf60 / 4] == post.DisplayAddress && MtkDispDirectTrialReferencesBuffer(&trial),
          "retry the restore and wait for an actual POST frame");
    ovl[0x008 / 4] |= 2;
    MtkDispAdvanceDirectTrial(&reg, &trial);
    check(trial.Phase == MtkDispTrialRestored && !MtkDispDirectTrialReferencesBuffer(&trial),
          "release only after the POST address and a fresh OVL and DSI event");

    MTK_DISP_VIDEO_PRESENT present = {.Current = post, .DsiMode = 3};
    UINT64 visible = 0;
    dsi[0x008 / 4] = 16;
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &buffer, FALSE) == MtkDispVideoPending &&
          ovl[0xf60 / 4] == post.DisplayAddress, "queue a direct primary without an early hardware write");
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &post, FALSE) == MtkDispVideoRejected,
          "keep the queued primary when a second submission arrives");
    dsi[0x00c / 4] = 16;
    const UINT32 beforeGating = directDsiReads;
    config[0x100 / 4] = 1u << 19;
    check(!MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          directDsiReads == beforeGating && dsi[0x00c / 4] == 16 &&
          present.Phase == MtkDispVideoWaitDsiWrite && !visible,
          "avoid DSI register access while the DSI0 clock is gated");
    dsi[0x00c / 4] = 16;
    const UINT32 beforeBusy = directDsiReads;
    config[0x100 / 4] = 1u << 1;
    check(!MtkDispServiceDirectDsiFrameInterrupt(&reg, NULL, NULL) &&
          directDsiReads == beforeBusy && dsi[0x00c / 4] == 16,
          "avoid DSI register access during contention with the APB clock gated");
    config[0x100 / 4] = 1u << 2;
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, NULL, NULL) && dsi[0x00c / 4] == 0,
          "acknowledge a live DSI interrupt while unrelated OVL0 is gated");
    config[0x100 / 4] = 0;
    present = (MTK_DISP_VIDEO_PRESENT){.Current = post, .DsiMode = 3};
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &buffer, FALSE) == MtkDispVideoPending,
          "queue the test primary after restoring the display clocks");
    check(!MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible,
          "do not issue the flip without a real DSI interrupt");
    dsi[0] = 4;
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) == MtkDispDsiFrameAcknowledged &&
          dsi[0x008 / 4] == 16 && present.Phase == MtkDispVideoWaitDsiWrite && !visible,
          "retry a transient frame acknowledgement without retiring a flip or masking the IRQ");
    dsi[0] = 2;
    dsi[0x008 / 4] = 20;
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) == MtkDispDsiFrameMasked &&
          !visible && present.Phase == MtkDispVideoUncertain && ovl[0xf60 / 4] == post.DisplayAddress &&
          present.Pending.DisplayAddress == buffer.DisplayAddress,
          "quarantine a stuck DSI interrupt and retain both scanout surfaces");
    check(dsi[0x008 / 4] == 4 && dsi[0x00c / 4] == 16,
          "mask a stuck DSI frame interrupt while preserving other sources");
    check(!MtkDispServiceDirectDsiFrameInterrupt(&reg, NULL, NULL),
          "a quarantined DSI frame cannot claim the shared interrupt again");
    dsi[0] = 3;
    dsi[0x008 / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, NULL, NULL) == MtkDispDsiFrameUncontrolled &&
          dsi[0x008 / 4] == 16,
          "report a failed mask when acknowledgement and mask writes are both lost");
    dsi[0] = 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, NULL, NULL) == MtkDispDsiFrameMasked &&
          dsi[0x008 / 4] == 0,
          "mask a stuck interrupt even when a submission owns the flip state");
    dsi[0] = 0;
    dsi[0x008 / 4] = 16;
    ovl[0xf60 / 4] = (UINT32)post.DisplayAddress;
    present = (MTK_DISP_VIDEO_PRESENT){.Current = post, .DsiMode = 3};
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &buffer, FALSE) == MtkDispVideoPending,
          "queue the test primary again after resetting the register fixture");
    ovl[0] = 2; /* the OVL frame status does not clear */
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoWaitDsiWrite && ovl[0xf60 / 4] == post.DisplayAddress,
          "do not republish a stuck frame flag or start a flip without a fresh confirmation boundary");
    ovl[0] = 0;
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && visible == post.DisplayAddress &&
          ovl[0xf60 / 4] == buffer.DisplayAddress && (ovl[0x008 / 4] & 2) == 0 &&
          present.Phase == MtkDispVideoWaitFrame && present.Pending.DisplayAddress == buffer.DisplayAddress,
          "notify the completed old frame while starting the address change");
    ovl[0xf60 / 4] = (UINT32)post.DisplayAddress; /* hardware still scans the old buffer */
    ovl[0x008 / 4] |= 2;
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && visible == post.DisplayAddress &&
          present.Phase == MtkDispVideoWaitFrame && (ovl[0x008 / 4] & 2) == 0 &&
          !MtkDispCanPageVideoRange(&present, buffer.DisplayAddress, buffer.MappedBytes),
          "notify a fresh old frame during a delayed latch and keep the pending buffer pinned");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoWaitFrame, "do not repeat consumed frame evidence");
    ovl[0x064 / 4] = 4816;
    ovl[0x008 / 4] |= 2;
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoWaitFrame, "do not report the old address with a mismatched layout");
    ovl[0x064 / 4] = 4800;
    ovl[0xf60 / 4] = (UINT32)buffer.DisplayAddress;
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Current.DisplayAddress == post.DisplayAddress, "working address alone cannot retire POST");
    MTK_DISP_VIDEO_PRESENT stuck = present;
    ovl[0] = 2;
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &stuck, &visible) && !visible &&
          stuck.Phase == MtkDispVideoWaitFrame &&
          !MtkDispCanPageVideoRange(&stuck, post.DisplayAddress, post.MappedBytes) &&
          !MtkDispCanPageVideoRange(&stuck, buffer.DisplayAddress, buffer.MappedBytes),
          "retain both primaries when the new address reads back but frame status will not clear");
    ovl[0] = 0;
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && visible == buffer.DisplayAddress &&
          present.Phase == MtkDispVideoIdle && !present.Pending.MappedBytes, "a fresh full frame retires POST");
    ovl[0] = 2;
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoIdle, "do not report an idle frame whose OVL status will not clear");
    ovl[0] = 0;
    ovl[0x008 / 4] &= ~2u;
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &post, FALSE) == MtkDispVideoPending,
          "allow the next owned primary after the prior frame retires");
    larb[0x388 / 4] = 1;
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoUncertain && ovl[0xf60 / 4] == buffer.DisplayAddress &&
          present.Pending.DisplayAddress == post.DisplayAddress, "hold both primary lifetimes on a route change");

    larb[0x388 / 4] = 0;
    ovl[0xf60 / 4] = (UINT32)post.DisplayAddress;
    present = (MTK_DISP_VIDEO_PRESENT){.Current = post, .DsiMode = 3};
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &buffer, FALSE) == MtkDispVideoPending &&
          MtkDispQueueDirectPostRestore(&reg, &present, &post) &&
          !MtkDispCanPageVideoRange(&present, buffer.DisplayAddress, buffer.MappedBytes),
          "keep the replaced pending allocations pinned until POST retires them");
    ovl[0xf60 / 4] = (UINT32)buffer.DisplayAddress; /* original flip became visible before restore */
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          ovl[0xf60 / 4] == post.DisplayAddress && present.Phase == MtkDispVideoWaitFrame,
          "restore POST at the interrupt when the superseded flip was latched late");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && visible == post.DisplayAddress &&
          MtkDispCanPageVideoRange(&present, buffer.DisplayAddress, buffer.MappedBytes),
          "allow release after the restored POST scanout is confirmed");

    check(MtkDispQueueDirectPostRestore(&reg, &present, &post), "verify a POST restore even when POST is current");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoWaitFrame, "do not accept the prior POST frame as confirmation");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && visible == post.DisplayAddress &&
          present.Phase == MtkDispVideoIdle, "complete a same-address POST restore on the next fresh frame");

    ovl[0x028 / 4] = 0xff345678;
    check(MtkDispQueueDirectVisibility(&reg, &present, TRUE) == MtkDispVideoAlreadyCurrent &&
          MtkDispQueueDirectVisibility(&reg, &present, FALSE) == MtkDispVideoPending &&
          ovl[0x02c / 4] == 2 && ovl[0x028 / 4] == 0xff345678,
          "queue a hide without touching the active layer or background");
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &buffer, FALSE) == MtkDispVideoRejected,
          "wait for a visibility update before accepting a competing flip");
    check(!MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && ovl[0x02c / 4] == 2,
          "leave the source running until the DSI interrupt");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          ovl[0x02c / 4] == 0 && present.HiddenLayerMask == 2 && !visible &&
          ovl[0x00c / 4] == 0x00400001 && dsi[0x008 / 4] == 16,
          "hide just the primary without disabling OVL, DSI or its interrupt");
    check(ovl[0x028 / 4] == 0xff000000 && ovl[0x024 / 4] == 0,
          "use local opaque black while the primary is hidden");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.VisibilityPhase == MtkDispVisibilityConfirm, "wait for the previously active RDMA to drain");
    ovl[0x240 / 4] = 0x00020000;
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && visible == post.DisplayAddress &&
          present.VisibilityPhase == MtkDispVisibilityIdle, "report real hidden VSyncs using the programmed primary");
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &buffer, FALSE) == MtkDispVideoPending,
          "accept an allocation change while the layer is hidden");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoWaitFrame, "wait for a later DSI EOF before reporting a hidden flip");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == buffer.DisplayAddress && present.Phase == MtkDispVideoIdle && !ovl[0x02c / 4],
          "latch the replacement address without re-enabling scanout");
    check(MtkDispQueueDirectPostRestore(&reg, &present, &post),
          "restore the saved POST address while still hidden");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible,
          "begin hidden POST restoration on DSI EOF");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == post.DisplayAddress && MtkDispQueueDirectVisibility(&reg, &present, TRUE) == MtkDispVideoPending,
          "use the restored POST address on show");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          ovl[0x02c / 4] == 2 && present.VisibilityPhase == MtkDispVisibilityConfirm && !visible,
          "reenable only the original layer and await fresh scanout");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.VisibilityPhase == MtkDispVisibilityConfirm, "readback alone cannot confirm a visible transition");
    stuck = present;
    ovl[0] = 2;
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &stuck, &visible) && !visible &&
          stuck.VisibilityPhase == MtkDispVisibilityConfirm,
          "do not confirm show while OVL status will not clear");
    ovl[0] = 0;
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == post.DisplayAddress && present.VisibilityPhase == MtkDispVisibilityIdle,
          "confirm visible POST after a fresh OVL frame");
    ovl[0x024 / 4] = 4;
    ovl[0x028 / 4] = 0xff345678;
    UINT32 routedHidden = 0;
    check(MtkDispSetOvlLayerVisible(&reg.Region[MTK_DISP_REGION_OVL0], &post, FALSE, &routedHidden) &&
          routedHidden == 2 && ovl[0x028 / 4] == 0xff345678 && ovl[0x024 / 4] == 4 &&
          ovl[0x02c / 4] == 2 && ovl[0x260 / 4] == 0xff000000 && (ovl[0x050 / 4] & (1u << 28)),
          "hide upstream-routed layer using constant opaque black without exposing OVL0_2L");
    check(MtkDispSetOvlLayerVisible(&reg.Region[MTK_DISP_REGION_OVL0], &post, TRUE, &routedHidden) &&
          !routedHidden && ovl[0x02c / 4] == 2 && !(ovl[0x050 / 4] & (1u << 28)),
          "restore normal DRAM scanout on the upstream-routed path");
    /* Full ISR hide -> confirm -> hidden flip -> show roundtrip with OVL_BG_FROM_UPSTREAM. */
    ovl[0x008 / 4] = 0;
    check(MtkDispQueueDirectVisibility(&reg, &present, FALSE) == MtkDispVideoPending &&
          present.VisibilityPhase == MtkDispVisibilityHide,
          "queue upstream constant-black hide");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.VisibilityPhase == MtkDispVisibilityConfirm && present.HiddenLayerMask == 2 &&
          ovl[0x02c / 4] == 2 && ovl[0x260 / 4] == 0xff000000 && (ovl[0x050 / 4] & (1u << 28)),
          "apply constant black at DSI EOF and wait for OVL frame done");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.VisibilityPhase == MtkDispVisibilityConfirm,
          "do not confirm upstream constant-black hide before OVL_FRAME_DONE");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == post.DisplayAddress && present.VisibilityPhase == MtkDispVisibilityIdle,
          "confirm upstream constant-black hide after one solid-black frame");
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &buffer, FALSE) == MtkDispVideoPending,
          "accept allocation change while hidden in constant-black mode");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoWaitFrame && (ovl[0x050 / 4] & (1u << 28)),
          "latch hidden address update while keeping constant black active");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == buffer.DisplayAddress && present.Phase == MtkDispVideoIdle &&
          (ovl[0x050 / 4] & (1u << 28)),
          "retire hidden flip in constant-black mode");
    check(MtkDispQueueDirectPostRestore(&reg, &present, &post),
          "queue hidden POST restore in constant-black mode");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible,
          "write POST address while constant black stays active");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == post.DisplayAddress &&
          MtkDispQueueDirectVisibility(&reg, &present, TRUE) == MtkDispVideoPending,
          "queue show after hidden POST restore in constant-black mode");
    dsi[0x00c / 4] = 16;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.VisibilityPhase == MtkDispVisibilityConfirm && !(ovl[0x050 / 4] & (1u << 28)),
          "clear constant-color bit at DSI EOF on show");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] |= 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == post.DisplayAddress && present.VisibilityPhase == MtkDispVisibilityIdle &&
          !present.HiddenLayerMask,
          "confirm restored DRAM scanout after fresh OVL frame");
    ovl[0x024 / 4] = 0;
    ovl[0x02c / 4] = 3;
    check(MtkDispQueueDirectVisibility(&reg, &present, FALSE) == MtkDispVideoRejected && ovl[0x02c / 4] == 3,
          "do not hide an unowned multilayer route");
    ovl[0x02c / 4] = 2;
    ovl[0] = 1;
    dsi[0x00c / 4] = 16;
    check(MtkDispQueueDirectVisibility(&reg, &present, FALSE) == MtkDispVideoPending &&
          MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoUncertain && ovl[0x02c / 4] == 2,
          "keep allocations owned when a source control write did not take effect");

    /* 1-deep VBlank-pipelined 60 Hz flip state machine checks. */
    ovl[0] = 0;
    ovl[0x008 / 4] = 0;
    ovl[0x02c / 4] = 2;
    ovl[0xf60 / 4] = (UINT32)post.DisplayAddress;
    present = (MTK_DISP_VIDEO_PRESENT){.Current = post, .DsiMode = 3};
    const MTK_DISP_PRIMARY buffer2 = {0xfc000000u, 9216000u, 1200, 1920, 4800};
    const MTK_DISP_PRIMARY overlap = {0xfc8ca000u, 9216000u, 1200, 1920, 4800};
    check(MtkDispQueueDirectPipelinedPresent(&reg, &present, &buffer) == MtkDispVideoPending &&
          present.Phase == MtkDispVideoWaitDsiWrite,
          "pipelined present queues first flip from idle");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] = 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == post.DisplayAddress && present.Phase == MtkDispVideoWaitFrame &&
          ovl[0xf60 / 4] == buffer.DisplayAddress,
          "VSync 1 latches buffer1 and reports prior POST");
    check(MtkDispQueueDirectPipelinedPresent(&reg, &present, &overlap) == MtkDispVideoRejected &&
          present.Queued.MappedBytes == 0,
          "pipelined present rejects overlapping next surface");
    check(MtkDispQueueDirectPipelinedPresent(&reg, &present, &buffer2) == MtkDispVideoPending &&
          present.Phase == MtkDispVideoWaitFrame &&
          present.Queued.DisplayAddress == buffer2.DisplayAddress &&
          ovl[0xf60 / 4] == buffer.DisplayAddress &&
          !MtkDispCanPageVideoRange(&present, buffer2.DisplayAddress, buffer2.MappedBytes),
          "pipelined present accepts buffer2 during WaitFrame without mid-frame OVL write");
    check(MtkDispQueueDirectPipelinedPresent(&reg, &present, &buffer) == MtkDispVideoAlreadyCurrent &&
          present.Queued.MappedBytes == 0,
          "pipelined present matching Pending clears Queued");
    check(MtkDispQueueDirectPipelinedPresent(&reg, &present, &buffer2) == MtkDispVideoPending &&
          present.Queued.DisplayAddress == buffer2.DisplayAddress,
          "re-queue buffer2 while buffer1 scans out");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] = 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == buffer.DisplayAddress && present.Current.DisplayAddress == buffer.DisplayAddress &&
          present.Phase == MtkDispVideoWaitFrame && present.Pending.DisplayAddress == buffer2.DisplayAddress &&
          present.Queued.MappedBytes == 0 && ovl[0xf60 / 4] == buffer2.DisplayAddress,
          "VSync 2 retires buffer1 and latches queued buffer2 in the same VBlank");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] = 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == buffer2.DisplayAddress && present.Current.DisplayAddress == buffer2.DisplayAddress &&
          present.Phase == MtkDispVideoIdle && present.Pending.MappedBytes == 0,
          "VSync 3 retires buffer2 on the very next VSync and returns to idle");

    check(MtkDispQueueDirectVideoPresent(&reg, &present, &buffer, TRUE) == MtkDispVideoPending,
          "queue a steady-state visible flip for VBlank publication");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] = 0;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) && !visible &&
          present.Phase == MtkDispVideoWaitDsiWrite && ovl[0xf60 / 4] == buffer2.DisplayAddress,
          "wait for the old OVL frame to drain before flipping");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] = 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == buffer.DisplayAddress && present.Phase == MtkDispVideoIdle &&
          present.Current.DisplayAddress == buffer.DisplayAddress && !present.Pending.MappedBytes &&
          MtkDispCanPageVideoRange(&present, buffer2.DisplayAddress, buffer2.MappedBytes) &&
          !MtkDispCanPageVideoRange(&present, buffer.DisplayAddress, buffer.MappedBytes),
          "publish the verified new primary at the write VBlank and keep it resident");
    check(MtkDispQueueDirectVideoPresent(&reg, &present, &buffer2, TRUE) == MtkDispVideoPending,
          "accept the next flip immediately after VBlank publication");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] = 2;
    ovl[0] = 1;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == buffer.DisplayAddress && present.Phase == MtkDispVideoWaitFrame &&
          !MtkDispCanPageVideoRange(&present, buffer.DisplayAddress, buffer.MappedBytes) &&
          !MtkDispCanPageVideoRange(&present, buffer2.DisplayAddress, buffer2.MappedBytes),
          "retain both surfaces and report the old address when write readback is delayed");
    ovl[0] = 0;
    ovl[0xf60 / 4] = (UINT32)buffer2.DisplayAddress;
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] = 2;
    check(MtkDispServiceDirectDsiFrameInterrupt(&reg, &present, &visible) &&
          visible == buffer2.DisplayAddress && present.Phase == MtkDispVideoIdle,
          "retire a delayed flip after verified scanout");
}

static UINT32 inheritedBlockReads;
static UINT32 inheritedM4uReads;

static UINT32 ReadInheritedBlock(void *Context, UINT32 Offset)
{
    ++inheritedBlockReads;
    return ReadOvl0(Context, Offset);
}

static UINT32 ReadInheritedM4u(void *Context, UINT32 Offset)
{
    ++inheritedM4uReads;
    return ReadOvl0(Context, Offset);
}

static void CheckInheritedVideo(void)
{
    static MTK_DISP_VIDEO_REGISTERS io;
    static MTK_DISP_INHERITED_VIDEO result;
    static UINT32 config[0x1000 / 4];
    static UINT32 larb[0x1000 / 4];
    static UINT32 ovl[0x1000 / 4];
    static UINT32 dsi[0x1000 / 4];
    static UINT32 m4u[0x1000 / 4];
    const MTK_DISP_PANEL_DESC *panel = MtkDispGetPanelByName("m100t_ft8205_jt130wuf001a01_pen_wuxga");

    io.Region[MTK_DISP_REGION_SYS_CONFIG] = (MTK_DISP_MMIO){ReadOvl0, NULL, NULL, config};
    io.Region[MTK_DISP_REGION_SMI_LARB0] = (MTK_DISP_MMIO){ReadInheritedBlock, NULL, NULL, larb};
    io.Region[MTK_DISP_REGION_OVL0] = (MTK_DISP_MMIO){ReadInheritedBlock, NULL, NULL, ovl};
    io.Region[MTK_DISP_REGION_DSI0] = (MTK_DISP_MMIO){ReadInheritedBlock, NULL, NULL, dsi};
    io.Region[MTK_DISP_REGION_IOMMU] = (MTK_DISP_MMIO){ReadInheritedM4u, NULL, NULL, m4u};
    config[0x100 / 4] = 1u << 24;
    check(!MtkDispInspectInheritedVideo(&io, panel, &result) && !inheritedBlockReads && !inheritedM4uReads,
          "do not access gated downstream display registers");

    config[0x100 / 4] = 0;
    ovl[0x00c / 4] = 0x00400001u;
    ovl[0x020 / 4] = 0x078004b0u;
    ovl[0x02c / 4] = 2;
    ovl[0x050 / 4] = 0x000020ffu;
    ovl[0x058 / 4] = 0x078004b0u;
    ovl[0x064 / 4] = 4800;
    ovl[0xf60 / 4] = 0xfec0b000u;
    dsi[0x014 / 4] = 3;
    dsi[0x020 / 4] = 6;
    dsi[0x024 / 4] = 32;
    dsi[0x028 / 4] = 224;
    dsi[0x02c / 4] = 1920;
    dsi[0x058 / 4] = 36;
    check(MtkDispInspectInheritedVideo(&io, panel, &result) && result.Route == MtkDispOvlRouteDirect &&
          !inheritedM4uReads && result.DsiMode == 3 && result.Primary.DisplayAddress == 0xfec0b000u &&
          result.Primary.Pitch == 4800 && result.Primary.MappedBytes == 9216000 && result.HFrontPorchBytes == 36,
          "verify the direct full-screen panel and capture horizontal packet bytes");

    larb[0x388 / 4] = 0x1001u;
    check(!MtkDispInspectInheritedVideo(&io, panel, &result) && result.Route == MtkDispOvlRouteUnknown && !inheritedM4uReads,
          "preserve the display snapshot but reject unowned M4U routes");
    larb[0x388 / 4] = 1;
    m4u[0] = 4;
    check(!MtkDispInspectInheritedVideo(&io, panel, &result) && result.Route == MtkDispOvlRouteBank0 &&
          result.RawM4uRoot == 4 && inheritedM4uReads == 1, "a low control bit cannot be the translated table address");
    m4u[0] = 0x82000004u;
    check(MtkDispInspectInheritedVideo(&io, panel, &result) && result.RawM4uRoot == 0x82000004u && inheritedM4uReads == 2,
          "capture the actual live root for bank zero");

    dsi[0x028 / 4] = 222;
    check(!MtkDispInspectInheritedVideo(&io, panel, &result) && result.VFrontPorch == 222,
          "reject an inherited mode with a different panel timing");
    dsi[0x028 / 4] = 224;
    ovl[0xf6c / 4] = 1;
    check(!MtkDispInspectInheritedVideo(&io, panel, &result) && inheritedM4uReads == 3,
          "reject an unsupported high address without reading M4U");
}

typedef struct _OVL_DRAIN_TEST {
    const UINT32 *OvlLayout;
    UINT32 Gates, Enable, Flow, LarbStatus, PortControl;
    UINT32 Reads, Writes, Stalls, RouteWrites;
    BOOLEAN DrainOnStall, DropWrite, DropRouteWrite;
} OVL_DRAIN_TEST;

static UINT32 ReadDrainGates(void *context, UINT32 offset)
{
    const OVL_DRAIN_TEST *state = context;
    return offset == 0x100 ? state->Gates : 0xffffffffu;
}

static UINT32 ReadDrainOvl(void *context, UINT32 offset)
{
    OVL_DRAIN_TEST *state = context;
    ++state->Reads;
    if (offset == 0x00c)
        return state->Enable;
    if (offset == 0x240)
        return state->Flow;
    return state->OvlLayout ? state->OvlLayout[offset / 4] : 0xffffffffu;
}

static UINT32 ReadDrainLarb(void *context, UINT32 offset)
{
    OVL_DRAIN_TEST *state = context;
    ++state->Reads;
    if (offset == 0)
        return state->LarbStatus;
    return offset == 0x388 ? state->PortControl : 0xffffffffu;
}

static void WriteDrainLarb(void *context, UINT32 offset, UINT32 value)
{
    OVL_DRAIN_TEST *state = context;
    ++state->RouteWrites;
    if (offset == 0x388 && !state->DropRouteWrite)
        state->PortControl = value;
}

static void WriteDrainOvl(void *context, UINT32 offset, UINT32 value)
{
    OVL_DRAIN_TEST *state = context;
    ++state->Writes;
    if (offset == 0x00c && !state->DropWrite)
        state->Enable = value;
}

static void StallDrainOvl(void *context)
{
    OVL_DRAIN_TEST *state = context;
    ++state->Stalls;
    if (state->DrainOnStall) {
        state->LarbStatus = 0;
        state->Flow = 0x000f8001u;
    }
}

static void CheckOvlDrain(void)
{
    static OVL_DRAIN_TEST state = {.Enable = 0x00400009u, .Flow = 0x000f8001u};
    static const MTK_DISP_VIDEO_REGISTERS regs = {.Region = {
        [MTK_DISP_REGION_SYS_CONFIG] = {ReadDrainGates, NULL, NULL, &state},
        [MTK_DISP_REGION_OVL0] = {ReadDrainOvl, WriteDrainOvl, StallDrainOvl, &state},
        [MTK_DISP_REGION_SMI_LARB0] = {ReadDrainLarb, NULL, NULL, &state},
    }};
    MTK_DISP_OVL_PAUSE pause = {0};
    state.Gates = 1u << 22;
    check(!MtkDispPauseOvlFetch(&regs, &pause) && !state.Reads && !state.Writes &&
          !pause.MayBePaused, "skip display access while a LARB clock is gated");
    state.Gates = 0;
    state.LarbStatus = 2;
    state.DrainOnStall = TRUE;
    check(MtkDispPauseOvlFetch(&regs, &pause) && pause.Drained && pause.MayBePaused &&
          state.Enable == 0x00400008u && state.Writes == 1 && state.Stalls == 1,
          "hold OVL disabled until the LARB drains and preserve other enable bits");
    check(!MtkDispPauseOvlFetch(&regs, &pause) && state.Writes == 1,
          "do not overwrite an active pause lease");
    state.DropWrite = TRUE;
    check(!MtkDispResumeOvlFetch(&regs, &pause) && pause.MayBePaused && pause.Drained &&
          state.Enable == 0x00400008u, "keep the lease when a restore write does not latch");
    state.DropWrite = FALSE;
    check(MtkDispResumeOvlFetch(&regs, &pause) && !pause.MayBePaused && !pause.Drained &&
          state.Enable == 0x00400009u, "verify the original enable value on resume");

    state.Stalls = 0;
    state.DrainOnStall = FALSE;
    state.Flow = 0x000b8001u; /* One source remains active although LARB is idle. */
    check(!MtkDispPauseOvlFetch(&regs, &pause) && pause.MayBePaused && !pause.Drained &&
          state.Stalls == 1000, "bound the wait and require all four RDMA engines idle");
    check(MtkDispResumeOvlFetch(&regs, &pause) && !pause.MayBePaused,
          "restore the original display when the preflight drain timed out");
    state.Flow = 0xffffffffu;
    state.Stalls = 0;
    check(!MtkDispPauseOvlFetch(&regs, &pause) && pause.MayBePaused && !pause.Drained &&
          !state.Stalls, "do not treat unavailable status as idle");
    state.Enable ^= 0x8;
    const UINT32 writes = state.Writes;
    check(!MtkDispResumeOvlFetch(&regs, &pause) && state.Writes == writes && pause.MayBePaused,
          "do not overwrite an unexpected enable value on rollback");
}

static void CheckOvlRouteLease(void)
{
    static OVL_DRAIN_TEST state = {.Enable = 0x00400001u, .Flow = 0x000f8001u, .PortControl = 0x1234ab38u};
    static M4U_TEST_IO unit;
    static UINT32 root[MTK_DISP_M4U_ROOT_ENTRIES];
    static UINT32 leaf[2 * MTK_DISP_M4U_LEAF_ENTRIES];
    static const MTK_DISP_VIDEO_REGISTERS regs = {.Region = {
        [MTK_DISP_REGION_SYS_CONFIG] = {ReadDrainGates, NULL, NULL, &state},
        [MTK_DISP_REGION_OVL0] = {ReadDrainOvl, WriteDrainOvl, StallDrainOvl, &state},
        [MTK_DISP_REGION_SMI_LARB0] = {ReadDrainLarb, WriteDrainLarb, NULL, &state},
        [MTK_DISP_REGION_IOMMU] = {ReadM4u, WriteM4u, StallM4u, &unit},
    }};
    const MTK_DISP_M4U_STORAGE storage = {root, leaf, 0x82000000u, 0x82010000u, 2};
    const MTK_DISP_PRIMARY boot = {0xfecff000u, 8192, 1024, 2, 4096};
    UINT64 pages[2];
    MTK_DISP_M4U_MAPPING mapping;
    MTK_DISP_M4U_ROOT_LEASE pt = {0};
    MTK_DISP_OVL_PAUSE pause = {0};
    MTK_DISP_OVL_ROUTE_LEASE route = {0};
    const MTK_DISP_MMIO *m4u = &regs.Region[MTK_DISP_REGION_IOMMU];
    const UINT32 direct = state.PortControl;
    const UINT32 bank0 = 0x12340039u;

    check(MtkDispM4uDescribeIdentityPrimary(&boot, pages, 2, &mapping) &&
          MtkDispM4uBuildInactiveTable(&storage, &mapping, 1) &&
          MtkDispM4uPublishRoot(m4u, &pt, 0, &storage) == MtkDispM4uPublished,
          "prepare the POST identity map across two LARB table slots");
    check(!MtkDispEnableOvlM4uRoute(&regs, &pause, &boot, &storage, &pt, &route) && !state.RouteWrites,
          "require a drained OVL lease before changing the live route");
    check(MtkDispPauseOvlFetch(&regs, &pause), "stop OVL fetching for the route change");

    const UINT32 identityPte = leaf[MTK_DISP_M4U_LEAF_ENTRIES];
    leaf[MTK_DISP_M4U_LEAF_ENTRIES] ^= 0x1000u;
    check(MtkDispM4uCoversRange(&storage, boot.DisplayAddress, boot.MappedBytes) &&
          !MtkDispEnableOvlM4uRoute(&regs, &pause, &boot, &storage, &pt, &route) && !state.RouteWrites,
          "reject a valid mapping to the wrong physical page");
    leaf[MTK_DISP_M4U_LEAF_ENTRIES] = identityPte;
    unit.Registers[0] ^= 0x10000u;
    check(!MtkDispEnableOvlM4uRoute(&regs, &pause, &boot, &storage, &pt, &route) && !state.RouteWrites,
          "refuse changes without the confirmed live root");
    unit.Registers[0] ^= 0x10000u;

    state.DropRouteWrite = TRUE;
    check(!MtkDispEnableOvlM4uRoute(&regs, &pause, &boot, &storage, &pt, &route) &&
          state.RouteWrites == 1 && route.MayBeTranslated && state.PortControl == direct,
          "retain the original route after an unconfirmed write");
    check(MtkDispRestoreOvlDirectRoute(&regs, &pause, &route) && state.RouteWrites == 1 && !route.MayBeTranslated,
          "release the lease once original direct routing is read back");

    state.DropRouteWrite = FALSE;
    check(MtkDispEnableOvlM4uRoute(&regs, &pause, &boot, &storage, &pt, &route) &&
          route.MayBeTranslated && state.PortControl == bank0 && state.RouteWrites == 2,
          "change only the bank selectors and enable bit");
    state.LarbStatus = 1;
    check(!MtkDispRestoreOvlDirectRoute(&regs, &pause, &route) && state.RouteWrites == 2 && route.MayBeTranslated,
          "recheck drain status before restoring the direct route");
    state.LarbStatus = 0;
    state.PortControl ^= 0x100;
    check(!MtkDispRestoreOvlDirectRoute(&regs, &pause, &route) && state.RouteWrites == 2 && route.MayBeTranslated,
          "refuse to restore over another client's change");
    state.PortControl = bank0;
    state.DropRouteWrite = TRUE;
    check(!MtkDispRestoreOvlDirectRoute(&regs, &pause, &route) && state.RouteWrites == 3 && route.MayBeTranslated,
          "retain both mappings after an unconfirmed restore");
    state.DropRouteWrite = FALSE;
    check(MtkDispRestoreOvlDirectRoute(&regs, &pause, &route) && state.PortControl == direct &&
          !route.MayBeTranslated && MtkDispM4uRestoreRoot(m4u, &pt) == MtkDispM4uRestored &&
          MtkDispResumeOvlFetch(&regs, &pause), "restore direct routing before releasing the root and resuming OVL");

    static UINT32 layout[0x1000 / 4];
    state.OvlLayout = layout;
    layout[0x020 / 4] = (boot.Height << 16) | boot.Width;
    layout[0x02c / 4] = 2;
    layout[0x050 / 4] = 0x000020ffu;
    layout[0x058 / 4] = layout[0x020 / 4];
    layout[0x064 / 4] = boot.Pitch;
    layout[0xf60 / 4] = (UINT32)boot.DisplayAddress;
    MTK_DISP_POST_TAKEOVER takeover = {0};
    MTK_DISP_VIDEO_PRESENT present = {0};
    const UINT32 ovlWrites = state.Writes;
    layout[0xf60 / 4] ^= 0x1000u;
    check(MtkDispTakeOverPostScanout(&regs, &boot, 0, &storage, &pt, &takeover, &present) == MtkDispPostRejected &&
          state.Writes == ovlWrites && !pt.CandidateMayBeReferenced && !takeover.Primary.MappedBytes,
          "no register writes if Windows POST differs from the visible primary");
    layout[0xf60 / 4] ^= 0x1000u;

    state.DropRouteWrite = TRUE;
    check(MtkDispTakeOverPostScanout(&regs, &boot, 0, &storage, &pt, &takeover, &present) == MtkDispPostRestored &&
          state.Enable == 0x00400001u && state.PortControl == direct && unit.Registers[0] == 0 &&
          !pt.CandidateMayBeReferenced && !takeover.Primary.MappedBytes && !present.Current.MappedBytes,
          "roll back to the inherited framebuffer when translation does not latch");
    state.DropRouteWrite = FALSE;
    check(MtkDispTakeOverPostScanout(&regs, &boot, 0, &storage, &pt, &takeover, &present) == MtkDispPostActive &&
          state.Enable == 0x00400001u && state.PortControl == bank0 && pt.CandidateConfirmed &&
          present.Current.DisplayAddress == boot.DisplayAddress && !MtkDispCanPageVideoRange(&present, boot.DisplayAddress, 4096),
          "adopt the same visible framebuffer under M4U and protect its pages");

    present.Current.DisplayAddress += 0x1000u;
    check(MtkDispRestorePostScanout(&regs, &pt, &takeover, &present) == MtkDispPostNeedsRecovery &&
          takeover.Route.MayBeTranslated && state.Enable == 0x00400001u,
          "do not release the translated route while another framebuffer is visible");
    present.Current.DisplayAddress = boot.DisplayAddress;
    state.LarbStatus = 1;
    check(MtkDispRestorePostScanout(&regs, &pt, &takeover, &present) == MtkDispPostNeedsRecovery &&
          state.Enable == 0x00400000u && state.PortControl == bank0 && pt.CandidateMayBeReferenced,
          "retain translations and the pause lease after the OVL drain times out");
    state.LarbStatus = 0;
    unit.DropRoot = TRUE;
    check(MtkDispRestorePostScanout(&regs, &pt, &takeover, &present) == MtkDispPostNeedsRecovery &&
          state.Enable == 0x00400000u && state.PortControl == direct && pt.CandidateMayBeReferenced,
          "keep fetch stopped after port restore until root restore is confirmed");
    check(MtkDispRestorePostScanout(&regs, &pt, &takeover, &present) == MtkDispPostRestored &&
          state.Enable == 0x00400001u && unit.Registers[0] == 0 && !pt.CandidateMayBeReferenced &&
          !takeover.Primary.MappedBytes && !present.Current.MappedBytes,
          "retry root restore and resume the original POST scanout");
}

static void CheckVideoPresent(void)
{
    static GCE_TEST_IO gce;
    static UINT32 ovl[0x1000 / 4];
    static UINT32 dsi[0x1000 / 4];
    const MTK_DISP_MMIO gceIo = {ReadGce, WriteGce, StallGce, &gce};
    const MTK_DISP_MMIO ovlIo = {ReadOvl0, AckVideoIrq, NULL, ovl};
    const MTK_DISP_MMIO dsiIo = {ReadOvl0, AckVideoIrq, NULL, dsi};
    const MTK_DISP_VIDEO_IO io = {&gceIo, &ovlIo, &dsiIo};
    MTK_DISP_GCE_FLIP flip = {0};
    MTK_DISP_VIDEO_PRESENT present = {0};
    MTK_DISP_DSI0_FLIP_PACKET packet = {0};
    const MTK_DISP_PRIMARY current = {0xfec0b000u, 9216000u, 1200, 1920, 4800};
    const MTK_DISP_PRIMARY next = {0x81000000u, 9216000u, 1200, 1920, 4800};
    ovl[0x00c / 4] = 1;
    ovl[0x020 / 4] = 0x078004b0u;
    ovl[0x02c / 4] = 2;
    ovl[0x050 / 4] = 0x000020ffu;
    ovl[0x058 / 4] = 0x078004b0u;
    ovl[0x064 / 4] = 4800;
    ovl[0xf60 / 4] = (UINT32)current.DisplayAddress;
    dsi[0x014 / 4] = 1;
    check(!MtkDispCanPageVideoRange(&present, next.DisplayAddress, 4096) &&
          !MtkDispTrackInitialPrimary(&ovlIo, &current, &present),
          "paging requires an adopted primary from OVL working registers");
    check(MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &current, &next, 4) ==
          MtkDispVideoRejected && gce.Writes == 0, "reject an unproven OVL working-register view");
    ovl[0x00c / 4] = 0x00400001u;
    ovl[0x008 / 4] = 3;
    dsi[0x00c / 4] = 17;
    check(MtkDispTrackInitialPrimary(&ovlIo, &current, &present) &&
          !MtkDispCanPageVideoRange(&present, current.DisplayAddress - 4096, 8192) &&
          MtkDispCanPageVideoRange(&present, next.DisplayAddress, 4096),
          "protect any paging request touching the initial visible surface");
    check(MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &current, &current, 4) ==
          MtkDispVideoAlreadyCurrent && !gce.Writes && present.Phase == MtkDispVideoIdle &&
          !present.Pending.MappedBytes, "accept the verified current surface without rewriting it");
    ovl[0xf60 / 4] = (UINT32)next.DisplayAddress;
    check(MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &current, &current, 4) ==
          MtkDispVideoRejected && !gce.Writes, "reject a repeated surface when working readback has changed");
    ovl[0xf60 / 4] = (UINT32)current.DisplayAddress;
    MTK_DISP_PRIMARY overlap = current;
    overlap.DisplayAddress += 4096;
    check(MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &current, &overlap, 4) ==
          MtkDispVideoRejected && !gce.Writes, "refuse a flip between overlapping ranges");
    check(MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &current, &next, 4) ==
          MtkDispVideoPending && flip.InFlight && present.Phase == MtkDispVideoWaitGce,
          "queue the GCE packet against the actual OVL and DSI mode");
    check(!MtkDispCanPageVideoRange(&present, current.DisplayAddress, 4096) &&
          !MtkDispCanPageVideoRange(&present, next.DisplayAddress, 4096) &&
          MtkDispCanPageVideoRange(&present, 0x90000000, 4096),
          "protect both the visible surface and the pending surface during a flip");
    check(MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &current, &current, 4) ==
          MtkDispVideoRejected && flip.InFlight && present.Pending.DisplayAddress == next.DisplayAddress,
          "a repeated current surface cannot cancel an in-flight flip");
    check(MtkDispObserveVideoPresent(&io, &present, &flip) == MtkDispVideoPending &&
          flip.InFlight && dsi[0x00c / 4] == 17,
          "ignore stale frame status while the command is running");
    gce.Registers[0x10 / 4] = 1;
    gce.Registers[0x20 / 4] = flip.EndPc;
    check(MtkDispObserveVideoPresent(&io, &present, &flip) == MtkDispVideoPending &&
          !flip.InFlight && present.Phase == MtkDispVideoWaitWorkingAddress,
          "GCE retirement does not retire the current scanout buffer");
    check(!MtkDispCanPageVideoRange(&present, current.DisplayAddress, 4096),
          "GCE completion cannot release pages still being fetched by OVL");
    ovl[0xf60 / 4] = (UINT32)next.DisplayAddress;
    check(MtkDispObserveVideoPresent(&io, &present, &flip) == MtkDispVideoPending &&
          present.Phase == MtkDispVideoWaitFrame && ovl[0x008 / 4] == 1 &&
          dsi[0x00c / 4] == 1, "clear only old frame-done bits after seeing the new address");
    ovl[0x008 / 4] |= 2;
    check(MtkDispObserveVideoPresent(&io, &present, &flip) == MtkDispVideoPending,
          "an OVL frame without a corresponding DSI frame does not complete");
    dsi[0x00c / 4] |= 16;
    check(MtkDispObserveVideoPresent(&io, &present, &flip) == MtkDispVideoScanoutObserved &&
          present.Phase == MtkDispVideoIdle && present.Address.NextAddress == next.DisplayAddress &&
          ovl[0x008 / 4] == 1 && dsi[0x00c / 4] == 1, "report a fresh frame from both controllers");
    check(MtkDispCanPageVideoRange(&present, current.DisplayAddress, current.MappedBytes) &&
          !MtkDispCanPageVideoRange(&present, next.DisplayAddress, 4096) &&
          !present.Pending.MappedBytes && present.Current.DisplayAddress == next.DisplayAddress,
          "release the previous surface only after OVL and DSI show the replacement");

    check(MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &next, &current, 4) ==
          MtkDispVideoPending, "queue a second present after verified scanout");
    dsi[0x00c / 4] |= (1u << 12) | 16;
    check(MtkDispObserveVideoPresent(&io, &present, &flip) == MtkDispVideoNeedsRecovery &&
          present.Phase == MtkDispVideoUncertain && flip.InFlight,
          "an underrun with frame-done status retains both buffers");
    check(MtkDispGceAbortFlip(&gceIo, &flip) == MtkDispGceAborted &&
          MtkDispObserveVideoPresent(&io, &present, &flip) == MtkDispVideoNeedsRecovery,
          "DMA command abort alone does not clear scanout uncertainty");
    check(present.Current.DisplayAddress == next.DisplayAddress && present.Pending.DisplayAddress == current.DisplayAddress &&
          !MtkDispCanPageVideoRange(&present, 0x90000000, 4096),
          "quarantine display paging after an uncertain scanout");

    static MTK_DISP_VIDEO_PRESENT unsafe;
    dsi[0x00c / 4] = 0;
    gce.Registers[0] = 1;
    check(MtkDispTrackInitialPrimary(&ovlIo, &next, &unsafe) &&
          MtkDispQueueVideoPresent(&io, &unsafe, &flip, &packet, 0x81234000, &next, &current, 4) == MtkDispVideoNeedsRecovery &&
          unsafe.Current.DisplayAddress == next.DisplayAddress && unsafe.Pending.DisplayAddress == current.DisplayAddress &&
          !MtkDispCanPageVideoRange(&unsafe, current.DisplayAddress, 4096),
          "a failed GCE startup still records both allocations for recovery");

    gce = (GCE_TEST_IO){0};
    present = (MTK_DISP_VIDEO_PRESENT){0};
    dsi[0x008 / 4] = 0;
    dsi[0x00c / 4] = 17;
    MTK_DISP_VIDEO_RESULT irqResult = MtkDispVideoAlreadyCurrent;
    check(!MtkDispServiceDsiFrameInterrupt(&io, &present, &flip, &irqResult) &&
          dsi[0x00c / 4] == 17 && irqResult == MtkDispVideoAlreadyCurrent,
          "an unenabled DSI frame does not claim a shared line");
    dsi[0x008 / 4] = 20;
    dsi[0x00c / 4] = 4;
    check(!MtkDispServiceDsiFrameInterrupt(&io, &present, &flip, &irqResult) &&
          dsi[0x00c / 4] == 4, "leave a DSI TE interrupt to its own handler");
    dsi[0x00c / 4] = 20;
    check(MtkDispMaskDsiFrameInterrupt(&dsiIo) && dsi[0x008 / 4] == 4 && dsi[0x00c / 4] == 20,
          "mask only the frame interrupt while preserving its pending event");
    dsi[0x008 / 4] = 0xffffffffu;
    check(!MtkDispMaskDsiFrameInterrupt(&dsiIo) && dsi[0x008 / 4] == 0xffffffffu,
          "reject an unavailable DSI interrupt-enable register");
    dsi[0x008 / 4] = 16;
    dsi[0x00c / 4] = 0xffffffffu;
    check(!MtkDispServiceDsiFrameInterrupt(&io, &present, &flip, &irqResult) &&
          dsi[0x00c / 4] == 0xffffffffu, "unavailable DSI status is never a frame");
    dsi[0x00c / 4] = 17;
    check(MtkDispTrackInitialPrimary(&ovlIo, &next, &present) &&
          MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &next, &current, 4) ==
          MtkDispVideoPending, "queue a flip for interrupt-driven completion");
    check(MtkDispServiceDsiFrameInterrupt(&io, &present, &flip, &irqResult) &&
          irqResult == MtkDispVideoPending && dsi[0x00c / 4] == 1 &&
          present.Phase == MtkDispVideoWaitGce && flip.InFlight,
          "dismiss a real DSI interrupt while the GCE packet is still running");
    gce.Registers[0x10 / 4] = 1;
    gce.Registers[0x20 / 4] = flip.EndPc;
    ovl[0xf60 / 4] = (UINT32)current.DisplayAddress;
    ovl[0x008 / 4] = 3;
    dsi[0x00c / 4] = 17;
    check(MtkDispServiceDsiFrameInterrupt(&io, &present, &flip, &irqResult) &&
          irqResult == MtkDispVideoPending && present.Phase == MtkDispVideoWaitFrame &&
          present.Current.DisplayAddress == next.DisplayAddress && ovl[0x008 / 4] == 1,
          "a DSI event captured before the working-address barrier cannot retire a buffer");
    check(!MtkDispConfirmedVideoAddress(&io, &present),
          "an address latched before verified scanout cannot be reported to Windows");
    dsi[0x00c / 4] = 17;
    check(MtkDispServiceDsiFrameInterrupt(&io, &present, &flip, &irqResult) &&
          irqResult == MtkDispVideoPending && present.Current.DisplayAddress == next.DisplayAddress,
          "a new DSI interrupt still requires the OVL frame");
    dsi[0x00c / 4] = 17;
    ovl[0x008 / 4] = 3;
    check(MtkDispServiceDsiFrameInterrupt(&io, &present, &flip, &irqResult) &&
          irqResult == MtkDispVideoScanoutObserved && present.Current.DisplayAddress == current.DisplayAddress &&
          present.Phase == MtkDispVideoIdle && ovl[0x008 / 4] == 1 && dsi[0x00c / 4] == 1,
          "retire through a new DSI IRQ only after the OVL frame and clean address");
    check(MtkDispConfirmedVideoAddress(&io, &present) == current.DisplayAddress,
          "read the verified, displayed primary for a frame notification");
    ovl[0xf60 / 4] = (UINT32)next.DisplayAddress;
    check(!MtkDispConfirmedVideoAddress(&io, &present),
          "reject a changed working address even with an idle tracker");
    ovl[0xf60 / 4] = (UINT32)current.DisplayAddress;
    dsi[0x014 / 4] = 0;
    check(!MtkDispConfirmedVideoAddress(&io, &present),
          "exclude command mode from the video VSync address path");
    dsi[0x014 / 4] = 1;
    check(MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &current, &next, 4) ==
          MtkDispVideoPending, "queue a flip for IRQ fault handling");
    gce.Registers[0x10 / 4] = 0x12;
    gce.SuspendStuck = TRUE;
    dsi[0x00c / 4] = 17;
    const UINT32 previousStalls = gce.Stalls;
    check(MtkDispServiceDsiFrameInterrupt(&io, &present, &flip, &irqResult) &&
          irqResult == MtkDispVideoNeedsRecovery && present.Phase == MtkDispVideoUncertain &&
          flip.InFlight && gce.Stalls == previousStalls && !gce.Registers[0x08 / 4],
          "a fault in IRQ context quarantines both surfaces without waiting for GCE suspend");
    check(!MtkDispConfirmedVideoAddress(&io, &present),
          "do not report a scanout address after a GCE fault");

    gce = (GCE_TEST_IO){0};
    flip = (MTK_DISP_GCE_FLIP){0};
    present = (MTK_DISP_VIDEO_PRESENT){0};
    dsi[0x00c / 4] = 0;
    check(MtkDispTrackInitialPrimary(&ovlIo, &current, &present) &&
          MtkDispReturnToPostPrimary(&io, &present, &flip, &packet, 0x81234000, &current) == MtkDispVideoRejected &&
          !gce.Writes, "reject POST polling while the frame interrupt is active");
    dsi[0x008 / 4] = 0;
    check(MtkDispReturnToPostPrimary(&io, &present, &flip, &packet, 0x81234000, &current) == MtkDispVideoAlreadyCurrent &&
          !gce.Writes, "confirm the verified POST buffer without an extra flip");
    check(MtkDispQueueVideoPresent(&io, &present, &flip, &packet, 0x81234000, &current, &next, 4) ==
          MtkDispVideoPending, "start a desktop flip before releasing POST ownership");
    gce.Registers[0x10 / 4] = 1;
    gce.Registers[0x20 / 4] = flip.EndPc;
    ovl[0xf60 / 4] = (UINT32)next.DisplayAddress;
    check(MtkDispReturnToPostPrimary(&io, &present, &flip, &packet, 0x81234000, &current) == MtkDispVideoPending &&
          present.Phase == MtkDispVideoWaitFrame, "drain the older desktop flip before returning to POST");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] = 2;
    check(MtkDispReturnToPostPrimary(&io, &present, &flip, &packet, 0x81234000, &current) == MtkDispVideoPending &&
          present.Phase == MtkDispVideoIdle && present.Current.DisplayAddress == next.DisplayAddress,
          "completion of an older desktop flip does not authorize restoring direct routing");
    check(MtkDispReturnToPostPrimary(&io, &present, &flip, &packet, 0x81234000, &current) == MtkDispVideoPending &&
          present.Phase == MtkDispVideoWaitGce && present.Pending.DisplayAddress == current.DisplayAddress &&
          !MtkDispCanPageVideoRange(&present, next.DisplayAddress, next.MappedBytes),
          "hold the desktop framebuffer until the saved POST primary is visible");
    gce.Registers[0x10 / 4] = 1;
    gce.Registers[0x20 / 4] = flip.EndPc;
    ovl[0xf60 / 4] = (UINT32)current.DisplayAddress;
    check(MtkDispReturnToPostPrimary(&io, &present, &flip, &packet, 0x81234000, &current) == MtkDispVideoPending &&
          present.Phase == MtkDispVideoWaitFrame, "wait for a new scanout after the POST address is latched");
    dsi[0x00c / 4] = 16;
    ovl[0x008 / 4] = 2;
    check(MtkDispReturnToPostPrimary(&io, &present, &flip, &packet, 0x81234000, &current) == MtkDispVideoScanoutObserved &&
          present.Phase == MtkDispVideoIdle && present.Current.DisplayAddress == current.DisplayAddress,
          "allow return to direct routing after a fresh POST frame");
}

static void CheckDirectDisplayRequesters(void)
{
    static UINT32 mm[0x1000 / 4], mdp[0x1000 / 4], m4u[0x1000 / 4];
    static UINT32 larb[3][0x1000 / 4];
    static MTK_DISP_VIDEO_REGISTERS regs = {.Region = {
        [MTK_DISP_REGION_SYS_CONFIG] = {ReadOvl0, NULL, NULL, mm},
        [MTK_DISP_REGION_MDP_CONFIG] = {ReadOvl0, NULL, NULL, mdp},
        [MTK_DISP_REGION_IOMMU] = {ReadOvl0, NULL, NULL, m4u},
        [MTK_DISP_REGION_SMI_LARB0] = {ReadOvl0, NULL, NULL, larb[0]},
        [MTK_DISP_REGION_SMI_LARB1] = {ReadOvl0, NULL, NULL, larb[1]},
        [MTK_DISP_REGION_SMI_LARB2] = {ReadOvl0, NULL, NULL, larb[2]},
    }};
    larb[0][0] = 1;
    m4u[0] = 4;
    check(MtkDispCheckDirectDisplayRequesters(&regs), "admit a direct boot framebuffer with an unused M4U root");
    larb[1][0x390 / 4] = 0x101;
    check(!MtkDispCheckDirectDisplayRequesters(&regs), "reject even a translated sibling port selecting another bank");
    larb[1][0x390 / 4] = 0;
    larb[2][0] = 1;
    check(!MtkDispCheckDirectDisplayRequesters(&regs), "reject an outstanding MDP transaction");
    larb[2][0] = 0;
    mdp[0x100 / 4] = 1u << 6;
    check(!MtkDispCheckDirectDisplayRequesters(&regs), "reject a gated MDP requester");
    mdp[0x100 / 4] = 0;
    m4u[0] = 0x82000004u;
    check(!MtkDispCheckDirectDisplayRequesters(&regs), "reject a bank with a different owner's active root");
    m4u[0] = 4;
    regs.Region[MTK_DISP_REGION_SMI_LARB2].Read = NULL;
    check(!MtkDispCheckDirectDisplayRequesters(&regs), "reject an unavailable sibling register window");
}

static void CheckPrimaryFlip(void)
{
    /* Primary plane from the photographed P13001L R8 capture, with alpha
     * normalized as LkHandoffDxe does before publishing the BGRX GOP. */
    static UINT32 registers[0x1000 / 4];
    registers[0x00c / 4] = 0x00400001u;
    registers[0x020 / 4] = 0x078004b0u;
    registers[0x02c / 4] = 2;
    registers[0x050 / 4] = 0x000020ffu;
    registers[0x058 / 4] = 0x078004b0u;
    registers[0x064 / 4] = 4800;
    registers[0xf60 / 4] = 0xfec0b000u;
    const MTK_DISP_PRIMARY current = {0xfec0b000u, 9216000u, 1200, 1920, 4800};
    MTK_DISP_PRIMARY next = {0x80000000u, 9216000u, 1200, 1920, 4800};
    static UINT32 larbRegisters[0x1000 / 4];
    const MTK_DISP_MMIO larb = {ReadOvl0, NULL, NULL, larbRegisters};
    const MTK_DISP_MMIO ovl = {ReadOvl0, NULL, NULL, registers};
    check(MtkDispValidateDirectPostPrimary(&larb, &ovl, &current),
          "match the POST framebuffer to a direct OVL0 fetch");
    check(!MtkDispValidateDirectPostPrimary(&larb, &ovl, &next),
          "reject a different physical POST address");
    larbRegisters[0x388 / 4] = 1;
    check(!MtkDispValidateDirectPostPrimary(&larb, &ovl, &current),
          "reject a physical POST address when OVL0 uses translation");
    larbRegisters[0x388 / 4] = 0xffffffffu;
    check(!MtkDispValidateDirectPostPrimary(&larb, &ovl, &current),
          "reject a physical POST address without an available LARB0 route");
    MTK_DISP_OVL_FLIP flip = {0};
    check(MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip) &&
          flip.AddressOffset == 0xf60u && flip.PreviousAddress == current.DisplayAddress &&
          flip.NextAddress == next.DisplayAddress, "plan a same-mode flip on OVL0 layer 1");
    check(registers[0xf60 / 4] == current.DisplayAddress, "planning leaves OVL shadow address alone");
    next.Pitch = 4864;
    check(!MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip),
          "reject a different row pitch");
    next.Pitch = 4800;
    next.MappedBytes--;
    check(!MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip),
          "reject incomplete display DMA mapping");
    next.MappedBytes++;
    next.DisplayAddress = 0xfffff000u;
    check(!MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip),
          "reject a visible surface crossing the 32-bit address boundary");
    next.DisplayAddress = 0x80000000u;
    registers[0x050 / 4] = 0x000021ffu;
    check(!MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip),
          "reject the original LK layer with alpha enabled");
    registers[0x050 / 4] = 0x000020ffu;
    registers[0x02c / 4] = 3;
    check(!MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip),
          "reject more than one enabled OVL0 layer");
    registers[0x02c / 4] = 2;
    registers[0x024 / 4] = 1u << 5;
    check(!MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip),
          "reject a compressed OVL0 layer");
    registers[0x024 / 4] = 0;
    registers[0xf6c / 4] = 1;
    check(!MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip),
          "reject a nonzero upper address");
    registers[0xf6c / 4] = 0;
    registers[0x060 / 4] = 1;
    check(!MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip),
          "reject a nonzero upper pitch");
    registers[0x060 / 4] = 0;

    MTK_DISP_DSI0_FLIP_PACKET packet = {0};
    check(MtkDispBuildDsi0VideoFlipPacket(&current, &next, 1, ReadOvl0, registers, &packet),
          "encode the video-mode flip batch");
    check(packet.Commands[0] == 0x2000019a80000000ull &&
          packet.Commands[1] == 0x2000019a80008001ull &&
          packet.Commands[2] == 0x90015f6080000000ull &&
          packet.Commands[3] == 0x4000000000000001ull &&
          packet.Commands[4] == 0x1000000000000001ull,
          "match the MT6789 event, OVL0 subsystem write and GCE terminal words");
    check(!MtkDispBuildDsi0VideoFlipPacket(&current, &next, 0, ReadOvl0, registers, &packet) &&
          !MtkDispBuildDsi0VideoFlipPacket(&current, &next, 0x00010001u, ReadOvl0, registers, &packet) &&
          !MtkDispBuildDsi0VideoFlipPacket(&current, &next, 0x00020001u, ReadOvl0, registers, &packet) &&
          !MtkDispBuildDsi0VideoFlipPacket(&current, &next, 0x00100001u, ReadOvl0, registers, &packet),
          "reject command, frame-triggered, mixed and sleeping modes");
    registers[0xf60 / 4] = 0xfe323000u;
    check(!MtkDispPrepareOvlFlip(&current, &next, ReadOvl0, registers, &flip),
          "reject a stale current address");
    check(!MtkDispBuildDsi0VideoFlipPacket(&current, &next, 1, ReadOvl0, registers, &packet),
          "refuse a packet with stale scanout state");
}


static void CheckCopyPlan(void)
{
    const MTK_DISP_COPY_SURFACE src = {5, 4, 24, 96};
    const MTK_DISP_COPY_SURFACE dst = {5, 5, 28, 140};
    const MTK_DISP_COPY_REGION source = {1, 1, 3, 2};
    static const UINT32 expected[4][6] = {
        {11, 12, 13, 21, 22, 23},
        {13, 23, 12, 22, 11, 21},
        {23, 22, 21, 13, 12, 11},
        {21, 11, 22, 12, 23, 13},
    };
    UINT32 image[24] = {0};
    for (UINT32 y = 0; y < src.Height; ++y)
        for (UINT32 x = 0; x < src.Width; ++x)
            image[y * (src.Pitch / 4u) + x] = y * 10u + x;

    for (unsigned i = 0; i < 4; ++i) {
        const MTK_DISP_COPY_REGION box = {2, 1, (i & 1u) ? 2u : 3u, (i & 1u) ? 3u : 2u};
        MTK_DISP_COPY_PLAN plan = {0};
        const BOOLEAN valid = MtkDispPlanCopy(&src, &source, &dst, &box, MtkDispCopyIdentity + i, &plan);
        check(valid, "plan a padded, offset 32-bit present copy");
        if (!valid)
            continue;
        check(plan.DestinationOffset == 36 && plan.DestinationPitch == dst.Pitch &&
              plan.Width == box.Width && plan.Height == box.Height,
              "preserve destination placement and pitch for every rotation");
        for (UINT32 y = 0; y < plan.Height; ++y) {
            for (UINT32 x = 0; x < plan.Width; ++x) {
                const INT64 offset = (INT64)plan.SourceOffset + (INT64)x * plan.SourceXStep +
                                     (INT64)y * plan.SourceYStep;
                check(offset >= 0 && offset < (INT64)src.Bytes &&
                      image[offset / 4] == expected[i][y * plan.Width + x],
                      "copy rotation preserves the expected labeled source pixel");
            }
        }
    }

    MTK_DISP_COPY_PLAN plan = {.Width = 99};
    const MTK_DISP_COPY_REGION invalid = {(UINT32)-1, 1, 3, 2};
    check(!MtkDispPlanCopy(&src, &invalid, &dst, &source, MtkDispCopyIdentity, &plan) &&
          plan.Width == 99, "reject invalid source without publishing a plan");
    const MTK_DISP_COPY_SURFACE truncated = {5, 4, 24, 95};
    check(!MtkDispPlanCopy(&truncated, &source, &dst, &source, MtkDispCopyIdentity, &plan),
          "reject a surface whose backing store cannot contain its pitch and height");
    check(!MtkDispPlanCopy(&src, &source, &dst, &source, MtkDispCopyRotate90, &plan),
          "reject a quarter-turn without destination dimensions exchanged");
    check(!MtkDispPlanCopy(&src, &source, &dst, &source, 0, &plan),
          "reject an unspecified rotation");
}

static void CheckPresentCopyPlan(void)
{
    const MTK_DISP_COPY_SURFACE src = {7, 6, 32, 192};
    const MTK_DISP_COPY_SURFACE dst = {9, 7, 40, 280};
    const MTK_DISP_COPY_REGION source = {2, 2, 4, 3};
    const MTK_DISP_COPY_REGION logical = {1, 1, 4, 3};
    const MTK_DISP_COPY_REGION dirty[] = {{1, 1, 2, 1}, {3, 2, 2, 2}};
    UINT32 srcPixels[48];
    for (unsigned i = 0; i < 48; ++i)
        srcPixels[i] = 0x12340000u + i;

    static const UINT32 blank[70];
    for (unsigned turn = 0; turn < 4; ++turn) {
        UINT32 actual[70], expected[70];
        memcpy(actual, blank, sizeof(actual));
        memcpy(expected, blank, sizeof(expected));
        const UINT32 logicalWidth = (turn & 1u) ? dst.Height : dst.Width;
        const UINT32 logicalHeight = (turn & 1u) ? dst.Width : dst.Height;
        for (unsigned i = 0; i < 2; ++i) {
            const MTK_DISP_COPY_REGION *rect = &dirty[i];
            MTK_DISP_COPY_PLAN plan;
            const BOOLEAN ok = MtkDispPlanPresentCopy(&src, &source, &dst, &logical, rect,
                                                      MtkDispCopyIdentity + turn, &plan);
            check(ok, "plan each logical dirty present rectangle");
            if (!ok)
                continue;

            for (unsigned y = 0; y < rect->Height; ++y) {
                for (unsigned x = 0; x < rect->Width; ++x) {
                    const unsigned u = rect->X + x;
                    const unsigned v = rect->Y + y;
                    unsigned px = u, py = v;
                    switch (turn) {
                    case 1: px = v; py = logicalWidth - u - 1u; break;
                    case 2: px = logicalWidth - u - 1u; py = logicalHeight - v - 1u; break;
                    case 3: px = logicalHeight - v - 1u; py = u; break;
                    }
                    const unsigned sx = source.X + u - logical.X;
                    const unsigned sy = source.Y + v - logical.Y;
                    expected[py * 10u + px] = srcPixels[sy * 8u + sx];
                }
            }
            for (unsigned y = 0; y < plan.Height; ++y) {
                for (unsigned x = 0; x < plan.Width; ++x) {
                    const INT64 read = (INT64)plan.SourceOffset + (INT64)x * plan.SourceXStep +
                                       (INT64)y * plan.SourceYStep;
                    const UINT64 write = plan.DestinationOffset + (UINT64)y * dst.Pitch + (UINT64)x * 4u;
                    const BOOLEAN fits = read >= 0 && read + 4 <= (INT64)sizeof(srcPixels) &&
                                         write + 4 <= sizeof(actual);
                    check(fits, "present copy addresses stay within both surfaces");
                    if (fits)
                        actual[write / 4u] = srcPixels[read / 4];
                }
            }
        }
        for (unsigned i = 0; i < 70; ++i)
            check(actual[i] == expected[i], "rotated dirty rect preserves unmarked pixels and row padding");
    }

    MTK_DISP_COPY_PLAN plan = {.Width = 99};
    const MTK_DISP_COPY_REGION outside = {4, 1, 2, 1};
    const MTK_DISP_COPY_REGION overflow = {1, 1, (UINT32)-1, 1};
    const MTK_DISP_COPY_REGION stretched = {1, 1, 5, 3};
    check(!MtkDispPlanPresentCopy(&src, &source, &dst, &logical, &outside, MtkDispCopyRotate90, &plan) &&
          !MtkDispPlanPresentCopy(&src, &source, &dst, &logical, &overflow, MtkDispCopyRotate90, &plan) &&
          !MtkDispPlanPresentCopy(&src, &source, &dst, &stretched, NULL, MtkDispCopyRotate90, &plan) &&
          plan.Width == 99, "invalid present leaves the output plan untouched");

    const MTK_DISP_COPY_SURFACE desktop = {1920, 1200, 7680, 9216000};
    const MTK_DISP_COPY_SURFACE panel = {1200, 1920, 4800, 9216000};
    const MTK_DISP_COPY_REGION full = {0, 0, 1920, 1200};
    check(MtkDispPlanPresentCopy(&desktop, &full, &panel, &full, NULL, MtkDispCopyRotate90, &plan) &&
          plan.Width == 1200 && plan.Height == 1920 && plan.SourceOffset == 7676 &&
          plan.DestinationOffset == 0 && plan.SourceXStep == 7680 && plan.SourceYStep == -4,
          "plan the 1920x1200 request observed in the native trace");
}

int main(void)
{
    CheckCopyPlan();
    CheckPresentCopyPlan();
    CheckPrimaryFlip();
    CheckGceFlip();
    CheckDsiFrameArm();
    CheckDirectTrial();
    CheckM4uTable();
    CheckBootPrimaryMapping();
    CheckM4uPublication();
    CheckM4uAperture();
    CheckOvlDrain();
    CheckOvlRouteLease();
    CheckOvl0M4uRoute();
    CheckInheritedVideo();
    CheckVideoPresent();
    CheckDirectDisplayRequesters();
    const MTK_DISP_SOC_DESC *d = MtkDispGetSocDescByName("MT6789");
    check(d != NULL, "MT6789 descriptor found");
    check(MtkDispGetSocDescByName("MT9999") == NULL, "unknown SoC rejected");
    check(MtkDispGetSocDescByName(NULL) == NULL, "NULL name rejected");

    if (!d) {
        t_puts("cannot continue without the descriptor\n");
        return 1;
    }

    check_u32(d->GsiBase == 32, "GSI base is 32 (GICD GSI base 0)", d->GsiBase, 32);
    check_u32(d->RegionCount == MTK_DISP_REGION_COUNT, "region count matches the enum",
              d->RegionCount, MTK_DISP_REGION_COUNT);
    check_u32(d->RegionCount <= MTK_DISP_MAX_REGIONS, "region count fits the table",
              d->RegionCount, MTK_DISP_MAX_REGIONS);
    check_u32(d->PathLength > 0, "scan-out path is not empty", d->PathLength, 1);
    check_u32(d->PathLength <= MTK_DISP_MAX_PATH, "path fits the table",
              d->PathLength, MTK_DISP_MAX_PATH);

    /* Every region is filled, page aligned and page sized. */
    for (uint32_t i = 0; i < d->RegionCount; ++i) {
        const MTK_DISP_REGION *r = &d->Regions[i];
        check(r->Base != 0, "region base non-zero");
        check((r->Base & 0xFFFu) == 0, "region base 4 KiB aligned");
        check(r->Size != 0, "region size non-zero");
        check((r->Size & (r->Size - 1)) == 0, "region size is a power of two");
        check(r->Name != NULL && r->Name[0] != 0, "region name present");
        if (r->HasIrq) {
            check(r->Spi != 0, "region with IRQ has a non-zero SPI");
        }
    }

    /* No two regions overlap. */
    for (uint32_t i = 0; i < d->RegionCount; ++i) {
        for (uint32_t j = i + 1; j < d->RegionCount; ++j) {
            const MTK_DISP_REGION *a = &d->Regions[i];
            const MTK_DISP_REGION *b = &d->Regions[j];
            int overlap = (a->Base < b->Base + b->Size) && (b->Base < a->Base + a->Size);
            check(!overlap, "regions do not overlap");
        }
    }

    /* The scan-out chain starts at the overlay and ends at the DSI host. */
    check_u32(d->Path[0].Region == MTK_DISP_REGION_OVL0, "scan-out path starts at OVL0",
              d->Path[0].Region, MTK_DISP_REGION_OVL0);
    check_u32(d->Path[d->PathLength - 1].Region == MTK_DISP_REGION_DSI0,
              "scan-out path ends at the DSI host",
              d->Path[d->PathLength - 1].Region, MTK_DISP_REGION_DSI0);

    /* Every step points at a real region and names a clock. */
    for (uint32_t i = 0; i < d->PathLength; ++i) {
        check(d->Path[i].Region < d->RegionCount, "path step region in range");
        check(d->Path[i].Clock != NULL && d->Path[i].Clock[0] != 0, "path step has a clock");
        int found = 0;
        for (uint32_t c = 0; c < d->ClockCount; ++c) {
            const char *a = d->Clocks[c];
            const char *b = d->Path[i].Clock;
            while (*a && *a == *b) { ++a; ++b; }
            if (*a == 0 && *b == 0) { found = 1; break; }
        }
        check(found, "path step clock is in the clock list");
    }

    /* GSI mapping is closed: every SPI with an IRQ maps to SPI + GsiBase. */
    for (uint32_t i = 0; i < d->RegionCount; ++i) {
        const MTK_DISP_REGION *r = &d->Regions[i];
        if (!r->HasIrq) {
            continue;
        }
        check_u32(MtkDispGsiFromSpi(d, r->Spi) == r->Spi + d->GsiBase,
                  "GSI = SPI + GsiBase",
                  MtkDispGsiFromSpi(d, r->Spi), r->Spi + d->GsiBase);
    }
    check_u32(MtkDispGsiFromSpi(d, 0xFFFF) == 0xFFFFFFFFu, "unknown SPI has no GSI",
              MtkDispGsiFromSpi(d, 0xFFFF), 0xFFFFFFFFu);
    check_u32(MtkDispGsiFromSpi(NULL, 287) == 0xFFFFFFFFu, "NULL descriptor has no GSI",
              MtkDispGsiFromSpi(NULL, 287), 0xFFFFFFFFu);

    /* The DSI PHY is a different block from the DSI host. */
    check(d->Regions[MTK_DISP_REGION_DSI0].Base != d->Regions[MTK_DISP_REGION_DSI_PHY].Base,
          "DSI host and DSI PHY are distinct blocks");

    /* --- panel descriptor ------------------------------------------------- */
    const MTK_DISP_PANEL_DESC *p =
        MtkDispGetPanelByName("m100t_ft8205_jt130wuf001a01_pen_wuxga");
    check(p != NULL, "P13001L panel descriptor found");
    check(MtkDispGetPanelByName("m100t_nonexistent") == NULL, "unknown panel rejected");
    check(MtkDispGetPanelByName(NULL) == NULL, "NULL panel name rejected");

    if (p) {
        check(p->Lanes >= 1 && p->Lanes <= 8, "panel lane count is sane");
        check(p->ColorFormat == MTK_DISP_COLOR_RGB888 ||
              p->ColorFormat == MTK_DISP_COLOR_RGB666 ||
              p->ColorFormat == MTK_DISP_COLOR_RGB565, "panel colour format is known");
        check(p->RefreshMilliHz > 0, "panel refresh rate is set");
        check(p->Timing.Width > 0 && p->Timing.Height > 0, "panel active size is set");
        MTK_DISP_PANEL_SIGNAL signal = {0};
        check(MtkDispDescribePanelSignal(p, &signal) && signal.TotalWidth == 1238 &&
              signal.TotalHeight == 2182 && signal.HorizontalFrequencyMilliHz == 131050920 &&
              signal.NominalPixelClockHz == 162241039,
              "derive the FT8205 signal from the LK porches and measured refresh");
        MTK_DISP_PANEL_DESC invalid = *p;
        invalid.Flags |= MTK_DISP_PANEL_FLAG_PORCHES_PENDING;
        check(!MtkDispDescribePanelSignal(&invalid, &signal), "unknown porches do not yield a mode");
        invalid = *p;
        invalid.Timing.VFrontPorch = 0xffffffffu;
        check(!MtkDispDescribePanelSignal(&invalid, &signal), "reject oversized totals before frequency arithmetic");
        check(p->IcName != NULL && p->IcName[0] != 0, "panel IC name is set");
        check(p->PanelCode != NULL && p->PanelCode[0] != 0, "panel code is set");

        /* If the init blob is not captured, the flags must say so. */
        if (p->InitialCommand == NULL) {
            check((p->Flags & MTK_DISP_PANEL_FLAG_INIT_CAPTURED) == 0,
                  "uncaptured init sequence is flagged");
        } else {
            check(p->InitialCommandLen > 0, "captured init sequence has a length");
        }
        if (p->Timing.PixelClockHz == 0) {
            check((p->Flags & MTK_DISP_PANEL_FLAG_PHY_RATE_PENDING) != 0,
                  "unknown pixel clock is flagged");
        }
    }

    t_puts(g_Failures ? "disp_soc_test: FAIL\n" : "disp_soc_test: PASS\n");
    t_puts("checks=");
    t_putu((uint32_t)g_Checks);
    t_puts(" failures=");
    t_putu((uint32_t)g_Failures);
    t_puts("\n");
    return g_Failures ? 1 : 0;
}

void mainCRTStartup(void)
{
    ExitProcess((UINT)main());
}
