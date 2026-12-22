/*
 * MaliCapture.h - Standalone single-header native GPU framebuffer capture
 *                 module for MT6789 ARM Mali-G57 MC2 WDDM Miniport.
 *
 * SPDX-License-Identifier: MIT
 *
 * Design goals:
 *   - 100% decoupled from MTK_WDDM_DEVICE_EXTENSION / MALI_WDDM_SCANOUT layout
 *     so it drops cleanly into customized forks of mt6789-mali-winarm64.
 *   - Zero CPU reads from uncached scanout memory (DirectSegmentCpu / ShadowCpu):
 *     uses a self-contained 4-level Mali Valhall page table and executes a
 *     Valhall compute shader directly from the active scanout physical address
 *     into pinned, cached user-mode ring-buffer pages (zero kernel->user copy).
 *   - Supports two output modes:
 *       1) BGRA8 / ABGR8 (ready out-of-the-box, reuses MaliPrepareScaleChain
 *          with a downscale-capable planner for 1:1 or GPU-downscaled capture).
 *       2) Optional NV12 fast path (define MALI_CAPTURE_NV12_INC to point to
 *          your assembled capture-nv12.inc bytecode — cuts DRAM write traffic
 *          and ARM64 cache flush overhead by 62.5% for smooth 60 FPS).
 *   - DIRQL-safe, non-blocking flip notification with VSync jitter tolerance
 *     (never stalls VSync/DWM, never half-rates 60 Hz due to 16.5 ms jitter).
 *   - Safe teardown if the recording process exits or crashes while active.
 *
 * ---------------------------------------------------------------------------
 * QUICK INTEGRATION GUIDE (5 small hooks in your WDDM driver)
 * ---------------------------------------------------------------------------
 *
 * 1. Add `MALI_CAPTURE_STATE Capture;` to your adapter/device extension struct
 *    (or keep a single static instance if you only have one adapter).
 *    In ONE kernel .c file (e.g. PresentCopy.c or a new MaliCapture.c stub):
 *        #define MALI_CAPTURE_IMPLEMENTATION
 *        // Optional, once you assemble capture-nv12.inc with Mesa asm.py:
 *        // #define MALI_CAPTURE_NV12_INC "capture-nv12.inc"
 *        #include "MaliCapture.h"
 *    In other kernel files (Driver.c, Engine.c, Adapter.c) and in your
 *    user-mode recorder app, simply:
 *        #include "MaliCapture.h"
 *
 * 2. StartDevice / StopDevice (Driver.c):
 *        // After DirectSegmentDma is allocated:
 *        MaliCaptureInitialize(&ctx->Capture, ctx->DirectSegmentDma);
 *        // Before DirectSegmentDma is freed:
 *        MaliCaptureShutdown(&ctx->Capture);
 *
 * 3. Process Cleanup (Adapter.c -> DxgkDdiDestroyProcess):
 *        MaliCaptureStopForProcess(&adapter->Capture, PsGetCurrentProcess());
 *
 * 4. Control Plane (Driver.c -> MaliWddmEscape):
 *        NTSTATUS capStatus = MaliCaptureHandleEscape(
 *            &ctx->Capture, args->pPrivateDriverData, args->PrivateDriverDataSize);
 *        if (capStatus != STATUS_NOT_SUPPORTED)
 *            return capStatus;
 *
 * 5. Data Plane (Flip trigger + Async Worker + Job Completion):
 *    a) In MaliWddmSetVidPnSourceAddress (or DSI frame-done ISR/DPC):
 *        if (MaliCaptureNotifyFrame(&ctx->Capture,
 *                activePrimary.DisplayAddress,
 *                activePrimary.Width, activePrimary.Height,
 *                activePrimary.Pitch,
 *                activePrimary.MappedBytes,
 *                isRgbSwapped)) {
 *            if (KeGetCurrentIrql() <= DISPATCH_LEVEL)
 *                KeSetEvent(&mutCtx->Engine.WakeWorker, IO_NO_INCREMENT, FALSE);
 *            else
 *                mutCtx->DxgkInterface.DxgkCbQueueDpc(mutCtx->DxgkInterface.DeviceHandle);
 *        }
 *
 *    b) In Engine.c worker thread (right after MaliStartPendingScaleJob,
 *       only when 3D/DWM queues are idle so recording never steals priority):
 *        UINT64 capJob = 0, capRoot = 0;
 *        UINT32 capSlot = 0;
 *        if (MaliCaptureTryPrepareJob(&adapter->Capture, &capJob, &capRoot, &capSlot)) {
 *            // Submit (capJob, capRoot) on the compute job slot exactly like
 *            // MaliStartPendingScaleJob() does, and record ActiveCaptureSlot = capSlot.
 *            // If submission fails before hardware kick, call:
 *            //   MaliCaptureAbortJob(&adapter->Capture, capSlot);
 *        }
 *
 *    c) In Engine.c job-completion handler (when the capture job slot finishes):
 *        MaliCaptureCompleteJob(&adapter->Capture, completedSlot, succeeded);
 *
 * ---------------------------------------------------------------------------
 * OPTIONAL NV12 SHADER CONTRACT (for MALI_CAPTURE_NV12_INC)
 * ---------------------------------------------------------------------------
 * To enable 60 FPS native NV12 output on GPU, assemble a 2x2-block Valhall v9
 * compute shader using Mesa's `src/panfrost/compiler/bifrost/valhall/asm.py`
 * and convert the binary to a C byte array (`capture-nv12.inc`):
 *   python3 asm.py capture-nv12.vasm capture-nv12.bin
 *   xxd -i < capture-nv12.bin > capture-nv12.inc
 *
 * Uniform / thread-grid contract packed by MaliCapPrepareNv12Chain():
 *   - Global invocation (r60, r61) = (blockX, blockY) in [0, DstWidth/2) x [0, DstHeight/2)
 *   - Each thread samples a 2x2 block of source pixels using 16.16 fixed-point
 *     coordinates: sx0 = (2*blockX * StepX) >> 16, sx1 = ((2*blockX+1) * StepX) >> 16,
 *                  sy0 = (2*blockY * StepY) >> 16, sy1 = ((2*blockY+1) * StepY) >> 16
 *   - Converts 4 pixels to BT.601 studio/full-range Y (4 bytes written as 2x u16
 *     at DstY + (2*blockY)*DstPitch + 2*blockX and DstY + (2*blockY+1)*DstPitch + 2*blockX)
 *     and 1 averaged (U, V) pair (1x u16 written at DstUv + blockY*DstPitch + 2*blockX).
 *   - Uniform registers:
 *       u3      = 64-bit DstYBaseVa  (MALI_CAP_DST_VA)
 *       u4      = 64-bit SrcBaseVa   (MALI_CAP_SRC_VA)
 *       u5      = 64-bit DstUvBaseVa (MALI_CAP_DST_VA + UvOffset)
 *       u6.w0   = DstWidth / 2       (block count X)
 *       u6.w1   = DstPitch           (bytes per Y row and per UV row)
 *       u7.w0   = StepX              (16.16 fixed-point: (SrcWidth << 16) / DstWidth)
 *       u7.w1   = StepY              (16.16 fixed-point: (SrcHeight << 16) / DstHeight)
 *       u8.w0   = SrcPitch           (bytes per source row)
 *       u8.w1   = Flags              (bit 0 = RgbSwap: 0=BGRA8, 1=ABGR8)
 * ---------------------------------------------------------------------------
 */

#ifndef MALI_CAPTURE_H
#define MALI_CAPTURE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Shared Kernel / User-Mode Escape ABI
 * ========================================================================= */

#define MALI_CAPTURE_ABI_VERSION          1u
#define MALI_CAPTURE_MAGIC_START          0x43415031u /* 'CAP1' */
#define MALI_CAPTURE_MAGIC_STOP           0x43415032u /* 'CAP2' */
#define MALI_CAPTURE_MAGIC_STATUS         0x43415033u /* 'CAP3' */
#define MALI_CAPTURE_RING_MAGIC           0x4D434150u /* 'MCAP' */

#define MALI_CAPTURE_MIN_SLOTS            2u
#define MALI_CAPTURE_MAX_SLOTS            8u
#define MALI_CAPTURE_MAX_SLOT_BYTES       (10u * 1024u * 1024u) /* 5x L3 tables = 2560 pages */

/* Flags for MALI_CAPTURE_START_ESCAPE.Flags */
#define MALI_CAPTURE_FLAG_SKIP_UNCHANGED  (1u << 0) /* Skip GPU copy if scanout PA did not change */
#define MALI_CAPTURE_FLAG_ASPECT_FIT      (1u << 1) /* Aspect-ratio letterbox/pillarbox on downscale */
#define MALI_CAPTURE_FLAG_STRETCH         (1u << 2) /* Stretch to DstWidth x DstHeight */
#define MALI_CAPTURE_FLAG_NV12            (1u << 3) /* Output NV12 (requires MALI_CAPTURE_NV12_INC) */
#define MALI_CAPTURE_FLAG_ROT_OVERRIDE    (1u << 4) /* Use explicit rotation from bits [6:5] */
#define MALI_CAPTURE_FLAG_ROT_SHIFT       5u        /* 0=Identity, 1=Rot90, 2=Rot180, 3=Rot270 */

/* Pixel format written into each ring slot */
#define MALI_CAPTURE_FMT_BGRA8888         0u
#define MALI_CAPTURE_FMT_ABGR8888         1u
#define MALI_CAPTURE_FMT_NV12             2u

/* Slot metadata flags */
#define MALI_CAPTURE_SLOT_FLAG_RGB_SWAP   (1u << 0) /* Source OVL0 layer had OVL_LAYER_RGB_SWAP */

/*
 * User-mode allocates ONE contiguous virtual memory block (VirtualAlloc,
 * page-aligned):
 *   [ Page 0 (4 KiB): MALI_CAPTURE_RING_HEADER ]
 *   [ Slot 0 (SlotStrideBytes, page-aligned)   ]
 *   [ Slot 1 (SlotStrideBytes, page-aligned)   ]
 *   ...
 *   [ Slot N-1                                 ]
 *
 * Consumer protocol (lock-free SPSC):
 *   1. Wait on FrameEventHandle (or check Header->WriteIndex != Header->ReadIndex).
 *   2. idx = Header->ReadIndex % Header->SlotCount.
 *   3. Read SlotMeta[idx] and pixel data at Base + 4096 + idx * SlotStrideBytes.
 *      For NV12, Y plane is at offset 0 (Pitch * Height bytes) and interleaved UV
 *      plane is at offset SlotMeta[idx].UvOffset (Pitch * (Height / 2) bytes).
 *   4. MemoryBarrier(); Header->ReadIndex++ (atomic release).
 */
typedef struct _MALI_CAPTURE_SLOT_META {
    uint64_t FrameSeq;
    uint64_t QpcTimestamp;
    uint32_t Width;
    uint32_t Height;
    uint32_t Pitch;
    uint32_t PixelFormat;
    uint32_t Flags;
    uint32_t UvOffset;           /* Non-zero for NV12 (DstPitch * DstHeight) */
} MALI_CAPTURE_SLOT_META;

typedef struct _MALI_CAPTURE_RING_HEADER {
    uint32_t Magic;              /* MALI_CAPTURE_RING_MAGIC */
    uint32_t Version;            /* MALI_CAPTURE_ABI_VERSION */
    uint32_t SlotCount;          /* 2..8 */
    uint32_t SlotStrideBytes;    /* Page-aligned size of each pixel slot */
    uint32_t DstWidth;
    uint32_t DstHeight;
    uint32_t DstPitch;
    uint32_t PixelFormat;        /* Active output format (MALI_CAPTURE_FMT_*) */
    volatile uint32_t WriteIndex; /* Monotonic counter incremented by KMD */
    volatile uint32_t ReadIndex;  /* Monotonic counter incremented by user-mode */
    uint64_t DroppedRingFull;
    uint64_t DroppedGpuBusy;
    uint64_t SkippedUnchanged;
    MALI_CAPTURE_SLOT_META Slots[MALI_CAPTURE_MAX_SLOTS];
} MALI_CAPTURE_RING_HEADER;

typedef struct _MALI_CAPTURE_START_ESCAPE {
    uint32_t Magic;              /* MALI_CAPTURE_MAGIC_START */
    uint32_t Version;            /* MALI_CAPTURE_ABI_VERSION */
    uint64_t RingUserAddress;    /* Page-aligned user VA (Header + Slots) */
    uint64_t RingTotalBytes;     /* 4096 + SlotCount * SlotStrideBytes */
    uint64_t FrameEventHandle;   /* Optional Win32 CreateEvent HANDLE (0 = none) */
    uint32_t SlotCount;          /* MALI_CAPTURE_MIN_SLOTS..MALI_CAPTURE_MAX_SLOTS */
    uint32_t SlotStrideBytes;    /* Page-aligned, >= required frame bytes */
    uint32_t DstWidth;           /* 0 = match active scanout width (even for NV12) */
    uint32_t DstHeight;          /* 0 = match active scanout height (even for NV12) */
    uint32_t DstPitch;           /* 0 = auto (DstWidth*4 for RGB, DstWidth for NV12) */
    uint32_t TargetFps;          /* 0 = uncapped (every flip), e.g. 30 or 60 */
    uint32_t Flags;              /* MALI_CAPTURE_FLAG_* */
    uint32_t OutStatus;          /* Filled by KMD (0 = OK) */
} MALI_CAPTURE_START_ESCAPE;

typedef struct _MALI_CAPTURE_STOP_ESCAPE {
    uint32_t Magic;              /* MALI_CAPTURE_MAGIC_STOP */
    uint32_t Version;            /* MALI_CAPTURE_ABI_VERSION */
    uint32_t Reserved;
    uint32_t OutStopped;         /* 1 if a session was active and stopped */
} MALI_CAPTURE_STOP_ESCAPE;

typedef struct _MALI_CAPTURE_STATUS_ESCAPE {
    uint32_t Magic;              /* MALI_CAPTURE_MAGIC_STATUS */
    uint32_t Version;            /* MALI_CAPTURE_ABI_VERSION */
    uint32_t Ready;              /* 1 if GPU page tables are allocated */
    uint32_t Active;             /* 1 if a capture session is currently running */
    uint32_t InFlight;           /* 1 if a GPU capture job is executing */
    uint32_t TargetFps;
    uint32_t DstWidth;
    uint32_t DstHeight;
    uint32_t DstPitch;
    uint32_t WriteIndex;
    uint32_t ReadIndex;
    uint32_t Nv12Supported;      /* 1 if compiled with MALI_CAPTURE_NV12_INC */
    uint64_t FramesCaptured;
    uint64_t DroppedRingFull;
    uint64_t DroppedGpuBusy;
    uint64_t SkippedUnchanged;
    uint64_t LastSrcPhysAddr;
    uint64_t LastCaptureQpc;
} MALI_CAPTURE_STATUS_ESCAPE;

/* =========================================================================
 * Kernel-Mode State & Public API
 * ========================================================================= */
#ifdef _KERNEL_MODE

#if !defined(_NTIFS_) && !defined(_WDMDDK_)
#include <ntifs.h>
#endif
#include "mali_aarch64_pte.h"
#include "mali_job_root.h"
#include "mali_present_job.h"

typedef struct _MALI_CAPTURE_FRAME_REQ {
    UINT64 SrcPhysAddr;
    UINT64 SrcBytes;
    UINT64 QpcTimestamp;
    UINT32 SrcWidth;
    UINT32 SrcHeight;
    UINT32 SrcPitch;
    BOOLEAN RgbSwap;
    UCHAR Rotation;   /* 0=Identity, 1=Rot90, 2=Rot180, 3=Rot270 (matches PresentCopy) */
    UCHAR Reserved[2];
} MALI_CAPTURE_FRAME_REQ;

typedef struct _MALI_CAPTURE_STATE {
    /* Persistent GPU PT common buffer (15 pages = 60 KiB, allocated at StartDevice) */
    PDMA_ADAPTER DmaAdapter;
    PUCHAR PagesCpu;
    PHYSICAL_ADDRESS PagesAddress;
    BOOLEAN Ready;

    /* Session lock (PASSIVE_LEVEL control plane: START / STOP / Shutdown) */
    FAST_MUTEX SessionMutex;

    /* Active session state */
    volatile LONG Active;
    volatile LONG StopRequested;
    volatile LONG JobInFlight;
    PEPROCESS OwnerProcess;

    /* Pinned user-mode ring buffer */
    PMDL HeaderMdl;
    MALI_CAPTURE_RING_HEADER *HeaderSysVa;
    PMDL SlotMdls[MALI_CAPTURE_MAX_SLOTS];
    UINT32 SlotCount;
    UINT32 SlotStrideBytes;
    UINT32 SlotPages;
    PKEVENT FrameEvent;

    /* Capture configuration */
    UINT32 DstWidth;
    UINT32 DstHeight;
    UINT32 DstPitch;
    UINT32 TargetFps;
    UINT32 Flags;
    UINT64 MinInterval100ns;
    UINT64 LastAcceptedTime100ns;
    UINT64 LastCapturedSrcAddr;

    /* Page-table caching to avoid redundant L3Src rewrites on repeated PA */
    UINT64 LastMappedSrcAddr;
    UINT64 LastMappedSrcBytes;

    /* Lock-free handoff from DIRQL/DISPATCH flip hook -> Engine worker */
    volatile LONG PendingLock;
    volatile LONG RequestSeq;
    volatile LONG DispatchedSeq;
    MALI_CAPTURE_FRAME_REQ PendingFrame;

    /* Currently executing job metadata */
    UINT32 ActiveSlotIndex;
    MALI_CAPTURE_FRAME_REQ ActiveFrame;

    /* Telemetry */
    volatile LONG64 FramesCaptured;
    volatile LONG64 DroppedRingFull;
    volatile LONG64 DroppedGpuBusy;
    volatile LONG64 SkippedUnchanged;
    volatile LONG64 LastCaptureQpc;
} MALI_CAPTURE_STATE;

/* Lifecycle (call at PASSIVE_LEVEL from StartDevice / StopDevice) */
NTSTATUS MaliCaptureInitialize(MALI_CAPTURE_STATE *State, PDMA_ADAPTER DmaAdapter);
VOID MaliCaptureShutdown(MALI_CAPTURE_STATE *State);

/* Safety cleanup if owner process terminates without calling STOP */
VOID MaliCaptureStopForProcess(MALI_CAPTURE_STATE *State, PEPROCESS Process);

/* Escape dispatcher (call at PASSIVE_LEVEL from MaliWddmEscape).
 * Returns STATUS_NOT_SUPPORTED if PrivateData is not a MaliCapture escape. */
NTSTATUS MaliCaptureHandleEscape(MALI_CAPTURE_STATE *State,
                                 PVOID PrivateData,
                                 UINT32 PrivateDataSize);

/* DIRQL-safe flip/VSync hook. Returns TRUE when caller should wake Engine worker. */
BOOLEAN MaliCaptureNotifyFrameEx(MALI_CAPTURE_STATE *State,
                                 UINT64 SrcPhysAddr,
                                 UINT32 SrcWidth,
                                 UINT32 SrcHeight,
                                 UINT32 SrcPitch,
                                 UINT64 SrcBytes,
                                 BOOLEAN RgbSwap,
                                 UCHAR Rotation);

BOOLEAN MaliCaptureNotifyFrame(MALI_CAPTURE_STATE *State,
                               UINT64 SrcPhysAddr,
                               UINT32 SrcWidth,
                               UINT32 SrcHeight,
                               UINT32 SrcPitch,
                               UINT64 SrcBytes,
                               BOOLEAN RgbSwap);

/* Worker-thread job preparation (call when GPU compute slot is idle).
 * Returns TRUE and outputs (OutJobAddress, OutRootAddress, OutSlotIndex) if a
 * capture job is ready to kick on Mali JS. */
BOOLEAN MaliCaptureTryPrepareJob(MALI_CAPTURE_STATE *State,
                                 UINT64 *OutJobAddress,
                                 UINT64 *OutRootAddress,
                                 UINT32 *OutSlotIndex);

/* Call if hardware submission fails after MaliCaptureTryPrepareJob returned TRUE. */
VOID MaliCaptureAbortJob(MALI_CAPTURE_STATE *State, UINT32 SlotIndex);

/* Call from Engine job completion (DPC or worker) when the capture job finishes. */
VOID MaliCaptureCompleteJob(MALI_CAPTURE_STATE *State,
                            UINT32 SlotIndex,
                            BOOLEAN HardwareSucceeded);

/* =========================================================================
 * Implementation (define MALI_CAPTURE_IMPLEMENTATION in ONE .c file)
 * ========================================================================= */
#ifdef MALI_CAPTURE_IMPLEMENTATION

/* 15-page self-contained 4-level Mali Valhall page table layout (60 KiB):
 *   0:     Root (L0)
 *   1:     Level1 (L1)
 *   2:     Level2 (L2)
 *   3:     Level3Control (L3 @ VA 0x0000_0000, RWX; Control at page 1 = 0x1000)
 *   4..8:  Level3Src[0..4] (5x L3 = 2560 pages = 10 MiB @ VA 0x0020_0000, RO NX)
 *   9..13: Level3Dst[0..4] (5x L3 = 2560 pages = 10 MiB @ VA 0x00C0_0000, RW NX)
 *   14:    Control (4 KiB executable compute shader + job descriptor)
 */
enum {
    MaliCapPageRoot = 0,
    MaliCapPageLevel1,
    MaliCapPageLevel2,
    MaliCapPageLevel3Control,
    MaliCapPageLevel3Src0,
    MaliCapPageLevel3Src1,
    MaliCapPageLevel3Src2,
    MaliCapPageLevel3Src3,
    MaliCapPageLevel3Src4,
    MaliCapPageLevel3Dst0,
    MaliCapPageLevel3Dst1,
    MaliCapPageLevel3Dst2,
    MaliCapPageLevel3Dst3,
    MaliCapPageLevel3Dst4,
    MaliCapPageControl,
    MaliCapPageCount
};

#define MALI_CAP_L3_TABLES       5u
#define MALI_CAP_MAX_PAGES       (MALI_CAP_L3_TABLES * MALI_JOB_ROOT_ENTRIES)
#define MALI_CAP_CONTROL_VA      0x00001000ull
#define MALI_CAP_SRC_VA          0x00200000ull
#define MALI_CAP_DST_VA          0x00C00000ull

/* Valhall compute descriptor layout (matches PresentCopyJob.c;
 * 0x300..0x800 gives 1280 B = 160 instructions for bilinear / NV12 shaders). */
#define MALI_CAP_WORKGROUP_X     32u
#define MALI_CAP_WORKGROUP_OFF   0x100u
#define MALI_CAP_PROGRAM_OFF     0x200u
#define MALI_CAP_SHADER_OFF      0x300u
#define MALI_CAP_THREAD_DATA_OFF 0x800u
#define MALI_CAP_CONTROL_BYTES   0x900u

static __inline UINT64 *MaliCapPage(const MALI_CAPTURE_STATE *State, UINT Page)
{
    return (UINT64 *)(State->PagesCpu + (SIZE_T)Page * PAGE_SIZE);
}

static __inline UINT64 MaliCapPagePa(const MALI_CAPTURE_STATE *State, UINT Page)
{
    return (UINT64)State->PagesAddress.QuadPart + (UINT64)Page * PAGE_SIZE;
}

static __inline VOID MaliCapPutAddr(UINT32 *Words, UINT64 Addr)
{
    Words[0] = (UINT32)Addr;
    Words[1] = (UINT32)(Addr >> 32);
}

static PUCHAR MaliCapAllocIdentityCommonBuffer(PDMA_ADAPTER Dma, ULONG Bytes, PHYSICAL_ADDRESS *AddrOut)
{
    if (!Dma || !Bytes || (Bytes & (PAGE_SIZE - 1u)) || !AddrOut)
        return NULL;
    if (!Dma->DmaOperations || !Dma->DmaOperations->AllocateCommonBufferEx ||
        !Dma->DmaOperations->FreeCommonBuffer)
        return NULL;

    PHYSICAL_ADDRESS limit = {.QuadPart = MAXULONG};
    PHYSICAL_ADDRESS addr = {0};
    PUCHAR cpu = Dma->DmaOperations->AllocateCommonBufferEx(Dma, &limit, Bytes, &addr, FALSE, 0);
    if (!cpu)
        return NULL;

    BOOLEAN valid = addr.QuadPart > 0 &&
        (UINT64)addr.QuadPart <= (1ull << 32) - Bytes &&
        !(((UINT64)addr.QuadPart | (UINT_PTR)cpu) & (PAGE_SIZE - 1u));
    for (ULONG off = 0; valid && off < Bytes; off += PAGE_SIZE) {
        if (MmGetPhysicalAddress(cpu + off).QuadPart != addr.QuadPart + off)
            valid = FALSE;
    }

    if (!valid) {
        Dma->DmaOperations->FreeCommonBuffer(Dma, Bytes, addr, cpu, FALSE);
        return NULL;
    }

    RtlZeroMemory(cpu, Bytes);
    *AddrOut = addr;
    return cpu;
}

static VOID MaliCapMapContiguousL3(UINT64 *L3Base, UINT Tables, UINT64 PhysAddr, UINT64 Bytes, BOOLEAN ReadOnly)
{
    const UINT totalSlots = Tables * MALI_JOB_ROOT_ENTRIES;
    const UINT mapPages = (UINT)((Bytes + PAGE_SIZE - 1u) / PAGE_SIZE);
    for (UINT p = 0; p < totalSlots; ++p) {
        if (p < mapPages)
            L3Base[p] = MaliPteEncodePage(PhysAddr + (UINT64)p * PAGE_SIZE, ReadOnly, TRUE);
        else
            L3Base[p] = MALI_PTE_INVALID;
    }
}

/* Maps arbitrary scattered user-mode physical pages (from a locked MDL)
 * into contiguous GPU VA space so Mali writes directly into user RAM. */
static BOOLEAN MaliCapMapMdlToL3(UINT64 *L3Base, UINT Tables, PMDL Mdl, UINT PageCount)
{
    const UINT totalSlots = Tables * MALI_JOB_ROOT_ENTRIES;
    if (!Mdl || !PageCount || PageCount > totalSlots)
        return FALSE;

    const PPFN_NUMBER pfns = MmGetMdlPfnArray(Mdl);
    if (!pfns)
        return FALSE;

    for (UINT p = 0; p < totalSlots; ++p) {
        if (p < PageCount) {
            const UINT64 pa = ((UINT64)pfns[p]) << PAGE_SHIFT;
            if (!MaliPteAddressValid(pa))
                return FALSE;
            L3Base[p] = MaliPteEncodePage(pa, FALSE, TRUE);
        } else {
            L3Base[p] = MALI_PTE_INVALID;
        }
    }
    return TRUE;
}

/* Supports 1:1 native copy, downscaling, and aspect-preserving scaling.
 * Unlike MaliPlanScaleViewport() (upscale-only), this validates the exact
 * 32-bit IMUL.i32 bounds of present-scale.vasm for downscaling as well. */
static BOOLEAN MaliCapPlanScale(UINT32 SrcWidth, UINT32 SrcHeight, UINT32 SrcPitch,
                                UINT32 DstWidth, UINT32 DstHeight, UINT32 DstPitch,
                                UINT32 Flags, MALI_SCALE_PLAN *Plan)
{
    if (!Plan || !SrcWidth || !SrcHeight || !DstWidth || !DstHeight ||
        DstWidth > 0xffffu || DstHeight > 0xffffu ||
        SrcPitch < SrcWidth * 4u || (SrcPitch & 3u) || SrcPitch > 0x7fffffffu ||
        DstPitch < DstWidth * 4u || (DstPitch & 3u) || DstPitch > 0x7fffffffu)
        return FALSE;

    UINT32 vpX = 0u;
    UINT32 vpY = 0u;
    UINT32 vpW = DstWidth;
    UINT32 vpH = DstHeight;

    if ((Flags & MALI_CAPTURE_FLAG_ASPECT_FIT) && !(Flags & MALI_CAPTURE_FLAG_STRETCH)) {
        const UINT64 lhs = (UINT64)SrcWidth * DstHeight;
        const UINT64 rhs = (UINT64)SrcHeight * DstWidth;
        if (lhs < rhs) {
            vpH = DstHeight;
            vpW = (UINT32)(lhs / SrcHeight);
            if (!vpW) vpW = 1u;
            if (vpW > DstWidth) vpW = DstWidth;
            vpX = (DstWidth - vpW) / 2u;
        } else if (lhs > rhs) {
            vpW = DstWidth;
            vpH = (UINT32)(rhs / SrcWidth);
            if (!vpH) vpH = 1u;
            if (vpH > DstHeight) vpH = DstHeight;
            vpY = (DstHeight - vpH) / 2u;
        }
    }

    const UINT64 stepX64 = ((UINT64)SrcWidth << 16) / vpW;
    const UINT64 stepY64 = ((UINT64)SrcHeight << 16) / vpH;
    if (!stepX64 || !stepY64 || stepX64 > 0x7FFFFFFFull || stepY64 > 0x7FFFFFFFull)
        return FALSE;

    /* Ensure present-scale.vasm's IMUL.i32 (x * StepX) never overflows 32-bit signed
     * and never samples outside [0, SrcWidth) x [0, SrcHeight). */
    if (((UINT64)(vpW - 1u) * stepX64) > 0x7FFFFFFFull ||
        ((UINT64)(vpH - 1u) * stepY64) > 0x7FFFFFFFull)
        return FALSE;
    if ((((UINT64)(vpW - 1u) * stepX64) >> 16) >= SrcWidth ||
        (((UINT64)(vpH - 1u) * stepY64) >> 16) >= SrcHeight)
        return FALSE;

    Plan->SrcWidth = SrcWidth;
    Plan->SrcHeight = SrcHeight;
    Plan->SrcPitch = SrcPitch;
    Plan->DstWidth = DstWidth;
    Plan->DstHeight = DstHeight;
    Plan->DstPitch = DstPitch;
    Plan->VpX = vpX;
    Plan->VpY = vpY;
    Plan->VpW = vpW;
    Plan->VpH = vpH;
    Plan->StepX = (UINT32)stepX64;
    Plan->StepY = (UINT32)stepY64;
    return TRUE;
}

/* Packs a single-job Valhall v9 compute shader that un-rotates the physical
 * scanout (Identity / 90 / 180 / 270) AND scales/aspect-fits directly into the
 * caller's upright landscape/portrait capture buffer in one GPU pass. */
static BOOLEAN MaliCapPrepareRotatedScaleChain(VOID *Control, UINT32 ControlBytes, UINT64 ControlVa,
                                               UINT64 SourceVa, UINT64 SourceBytes,
                                               UINT64 DestVa, UINT64 DestBytes,
                                               UINT32 PhysWidth, UINT32 PhysHeight, UINT32 PhysPitch,
                                               UCHAR Rotation,
                                               UINT32 DstWidth, UINT32 DstHeight, UINT32 DstPitch,
                                               UINT32 Flags)
{
    static const UINT8 rotScaleShader[] = {
#include "capture-scale.inc"
    };
    _Static_assert(MALI_CAP_SHADER_OFF + sizeof(rotScaleShader) <= MALI_CAP_THREAD_DATA_OFF,
                   "Rotated capture shader exceeds control page thread-data boundary");

    if (!Control || ((UINT_PTR)Control & 3u) || ControlBytes < MALI_CAP_CONTROL_BYTES ||
        (ControlVa & 127u) || !PhysWidth || !PhysHeight ||
        PhysPitch < PhysWidth * 4u || (PhysPitch & 3u) || PhysPitch > 0x7fffffffu ||
        (UINT64)PhysPitch * PhysHeight > SourceBytes)
        return FALSE;

    const BOOLEAN quarterTurn = (Rotation == 1u || Rotation == 3u);
    const UINT32 logW = quarterTurn ? PhysHeight : PhysWidth;
    const UINT32 logH = quarterTurn ? PhysWidth : PhysHeight;

    MALI_SCALE_PLAN plan = {0};
    if (!MaliCapPlanScale(logW, logH, logW * 4u, DstWidth, DstHeight, DstPitch, Flags, &plan))
        return FALSE;

    const UINT64 minDst = (UINT64)plan.DstPitch * plan.DstHeight;
    if (DestBytes < minDst)
        return FALSE;

    UINT64 originOff = 0ull;
    INT32 colStep = 4;
    INT32 rowStep = (INT32)PhysPitch;
    switch (Rotation) {
    case 0u: /* Identity */
        break;
    case 1u: /* Rotate90: phys_x = sy, phys_y = (PhysH-1) - sx */
        originOff = (UINT64)(PhysHeight - 1u) * PhysPitch;
        colStep = -(INT32)PhysPitch;
        rowStep = 4;
        break;
    case 2u: /* Rotate180: phys_x = (PhysW-1) - sx, phys_y = (PhysH-1) - sy */
        originOff = (UINT64)(PhysHeight - 1u) * PhysPitch + (UINT64)(PhysWidth - 1u) * 4u;
        colStep = -4;
        rowStep = -(INT32)PhysPitch;
        break;
    case 3u: /* Rotate270: phys_x = (PhysW-1) - sy, phys_y = sx */
        originOff = (UINT64)(PhysWidth - 1u) * 4u;
        colStep = (INT32)PhysPitch;
        rowStep = -4;
        break;
    default:
        return FALSE;
    }

    /* Center-align bilinear tap offset when downscaling; exact 0 at 1:1 native. */
    UINT32 offX = (plan.StepX > 0x10000u) ? ((plan.StepX - 0x10000u) >> 1) : 0u;
    UINT32 offY = (plan.StepY > 0x10000u) ? ((plan.StepY - 0x10000u) >> 1) : 0u;
    if ((((UINT64)(plan.VpW - 1u) * plan.StepX + offX) >> 16) >= logW ||
        ((UINT64)(plan.VpW - 1u) * plan.StepX + offX) > 0x7FFFFFFFull)
        offX = 0u;
    if ((((UINT64)(plan.VpH - 1u) * plan.StepY + offY) >> 16) >= logH ||
        ((UINT64)(plan.VpH - 1u) * plan.StepY + offY) > 0x7FFFFFFFull)
        offY = 0u;

    /* Validate exact signed 32-bit extrema across full [0, logW-1] x [0, logH-1]
     * since the 2x2 bilinear filter clamps neighbor taps to (logW-1, logH-1). */
    const UINT64 maxSx = (UINT64)(logW - 1u);
    const UINT64 maxSy = (UINT64)(logH - 1u);
    const INT64 dx = (INT64)colStep * (INT64)maxSx;
    const INT64 dy = (INT64)rowStep * (INT64)maxSy;
    const INT64 first = (dx < 0 ? dx : 0) + (dy < 0 ? dy : 0);
    const INT64 last  = (dx > 0 ? dx : 0) + (dy > 0 ? dy : 0);
    if (first < (-0x7fffffffLL - 1) || last > 0x7fffffffLL ||
        originOff < (UINT64)(-first) || originOff >= SourceBytes ||
        (UINT64)last + 4u > SourceBytes - originOff)
        return FALSE;

    UINT32 *words = (UINT32 *)Control;
    for (UINT32 i = 0; i < MALI_CAP_CONTROL_BYTES / sizeof(*words); ++i)
        words[i] = 0u;

    UINT32 *program = words + MALI_CAP_PROGRAM_OFF / sizeof(*program);
    UINT8 *code = (UINT8 *)words + MALI_CAP_SHADER_OFF;
    for (UINT32 i = 0; i < sizeof(rotScaleShader); ++i)
        code[i] = rotScaleShader[i];
    program[0] = 0x80000018u;
    program[1] = (1u << 12) | (1u << 13);
    MaliCapPutAddr(program + 2, ControlVa + MALI_CAP_SHADER_OFF);

    const UINT32 groups = (plan.DstWidth + MALI_CAP_WORKGROUP_X - 1u) / MALI_CAP_WORKGROUP_X;
    words[0] = groups;
    words[1] = plan.DstHeight;
    words[2] = 1u;
    MaliCapPutAddr(words + 4, ControlVa + MALI_CAP_THREAD_DATA_OFF);
    MaliCapPutAddr(words + 6, DestVa);                  /* u3: DstBaseVa */
    MaliCapPutAddr(words + 8, SourceVa + originOff);    /* u4: SrcOriginVa */
    words[10] = plan.DstWidth;                          /* u5.w0 */
    words[11] = plan.DstPitch;                          /* u5.w1 */
    words[12] = plan.VpX;                               /* u6.w0 */
    words[13] = plan.VpW;                               /* u6.w1 */
    words[14] = plan.VpY;                               /* u7.w0 */
    words[15] = plan.VpH;                               /* u7.w1 */
    words[16] = plan.StepX;                             /* u8.w0 */
    words[17] = plan.StepY;                             /* u8.w1 */
    words[18] = (UINT32)colStep;                        /* u9.w0 */
    words[19] = (UINT32)rowStep;                        /* u9.w1 */
    words[20] = 0xFF000000u;                            /* u10.w0: BorderColor */
    words[21] = 0x00FF00FFu;                            /* u10.w1: RB/GA mask */
    words[22] = logW - 1u;                              /* u11.w0: maxX clamp */
    words[23] = logH - 1u;                              /* u11.w1: maxY clamp */
    words[24] = offX;                                   /* u12.w0: 16.16 center offset X */
    words[25] = offY;                                   /* u12.w1: 16.16 center offset Y */
    words[26] = 0xFF00FF00u;                            /* u13.w0: GA output mask */
    words[27] = 256u;                                   /* u13.w1: 256 - w base */
    words[28] = 0x000000FFu;                            /* u14.w0: 8-bit weight mask */
    words[29] = 0x08080808u;                            /* u14.w1: shift-by-8 constant */
    words[30] = 1u;                                     /* u15.w0: +1 neighbor step */
    words[31] = 0u;                                     /* u15.w1: reserved */

    UINT32 *workgroup = words + MALI_CAP_WORKGROUP_OFF / sizeof(*workgroup);
    workgroup[1] = MALI_CAP_WORKGROUP_X - 1u;

    UINT32 *job = words + MALI_PRESENT_JOB_OFFSET / sizeof(*job);
    job[4] = (1u << 16) | (4u << 1);
    job[5] = 0u;
    MaliCapPutAddr(job + 6, 0ull);
    job[8] = MALI_CAP_WORKGROUP_X - 1u;
    job[9] = 1u;
    job[10] = groups;
    job[11] = plan.DstHeight;
    job[12] = 1u;
    job[17] = 16u; /* 16 x 64-bit FAU slots (u0..u15) */
    MaliCapPutAddr(job + 26, ControlVa + MALI_CAP_PROGRAM_OFF);
    MaliCapPutAddr(job + 28, ControlVa + MALI_CAP_WORKGROUP_OFF);
    MaliCapPutAddr(job + 30, ControlVa);
    return TRUE;
}

#ifdef MALI_CAPTURE_NV12_INC
/* Packs a single-job Valhall v9 compute shader for 2x2-block BGRA8/ABGR8 -> NV12.
 * Uses the uniform contract documented in the file header. */
static BOOLEAN MaliCapPrepareNv12Chain(VOID *Control, UINT32 ControlBytes, UINT64 ControlVa,
                                       UINT64 SourceVa, UINT64 SourceBytes,
                                       UINT64 DestYVa, UINT64 DestUvVa, UINT64 DestBytes,
                                       UINT32 SrcWidth, UINT32 SrcHeight, UINT32 SrcPitch,
                                       UINT32 DstWidth, UINT32 DstHeight, UINT32 DstPitch,
                                       BOOLEAN RgbSwap)
{
    static const UINT8 nv12Shader[] = {
#include MALI_CAPTURE_NV12_INC
    };
    _Static_assert(MALI_CAP_SHADER_OFF + sizeof(nv12Shader) <= MALI_CAP_THREAD_DATA_OFF,
                   "NV12 Valhall shader exceeds control page thread-data boundary");

    if (!Control || ControlBytes < MALI_PRESENT_JOB_SHARED_BYTES ||
        !SrcWidth || !SrcHeight || !DstWidth || !DstHeight ||
        (DstWidth & 1u) || (DstHeight & 1u) ||
        DstPitch < DstWidth || (DstPitch & 1u))
        return FALSE;

    const UINT64 minSrc = (UINT64)SrcPitch * SrcHeight;
    const UINT64 uvOff = (UINT64)DstPitch * DstHeight;
    const UINT64 minDst = uvOff + (UINT64)DstPitch * (DstHeight / 2u);
    if (SourceBytes < minSrc || DestBytes < minDst || DestUvVa != DestYVa + uvOff)
        return FALSE;

    const UINT64 stepX64 = ((UINT64)SrcWidth << 16) / DstWidth;
    const UINT64 stepY64 = ((UINT64)SrcHeight << 16) / DstHeight;
    if (!stepX64 || !stepY64 ||
        ((UINT64)(DstWidth - 1u) * stepX64) > 0x7FFFFFFFull ||
        ((UINT64)(DstHeight - 1u) * stepY64) > 0x7FFFFFFFull ||
        (((UINT64)(DstWidth - 1u) * stepX64) >> 16) >= SrcWidth ||
        (((UINT64)(DstHeight - 1u) * stepY64) >> 16) >= SrcHeight)
        return FALSE;

    UINT32 *words = (UINT32 *)Control;
    for (UINT32 i = 0; i < MALI_PRESENT_JOB_SHARED_BYTES / sizeof(*words); ++i)
        words[i] = 0u;

    UINT32 *program = words + MALI_CAP_PROGRAM_OFF / sizeof(*program);
    UINT8 *code = (UINT8 *)words + MALI_CAP_SHADER_OFF;
    for (UINT32 i = 0; i < sizeof(nv12Shader); ++i)
        code[i] = nv12Shader[i];
    program[0] = 0x80000018u;
    program[1] = (1u << 12) | (1u << 13);
    MaliCapPutAddr(program + 2, ControlVa + MALI_CAP_SHADER_OFF);

    const UINT32 halfW = DstWidth / 2u;
    const UINT32 halfH = DstHeight / 2u;
    const UINT32 groupsX = (halfW + MALI_CAP_WORKGROUP_X - 1u) / MALI_CAP_WORKGROUP_X;

    words[0] = groupsX;
    words[1] = halfH;
    words[2] = 1u;
    MaliCapPutAddr(words + 4, ControlVa + MALI_CAP_THREAD_DATA_OFF);
    MaliCapPutAddr(words + 6, DestYVa);               /* u3: DstYBaseVa */
    MaliCapPutAddr(words + 8, SourceVa);              /* u4: SrcBaseVa */
    MaliCapPutAddr(words + 10, DestUvVa);             /* u5: DstUvBaseVa */
    words[12] = halfW;                                /* u6.w0 */
    words[13] = DstPitch;                             /* u6.w1 */
    words[14] = (UINT32)stepX64;                      /* u7.w0 */
    words[15] = (UINT32)stepY64;                      /* u7.w1 */
    words[16] = SrcPitch;                             /* u8.w0 */
    words[17] = RgbSwap ? 1u : 0u;                    /* u8.w1 */

    UINT32 *workgroup = words + MALI_CAP_WORKGROUP_OFF / sizeof(*workgroup);
    workgroup[1] = MALI_CAP_WORKGROUP_X - 1u;

    UINT32 *job = words + MALI_PRESENT_JOB_OFFSET / sizeof(*job);
    job[4] = (1u << 16) | (4u << 1);                  /* Valhall v9 Compute job */
    job[5] = 0u;
    MaliCapPutAddr(job + 6, 0ull);
    job[8] = MALI_CAP_WORKGROUP_X - 1u;
    job[9] = 1u;
    job[10] = groupsX;
    job[11] = halfH;
    job[12] = 1u;
    job[17] = 9u;                                     /* 9 uniform pairs (u0..u8) */
    MaliCapPutAddr(job + 26, ControlVa + MALI_CAP_PROGRAM_OFF);
    MaliCapPutAddr(job + 28, ControlVa + MALI_CAP_WORKGROUP_OFF);
    MaliCapPutAddr(job + 30, ControlVa);
    return TRUE;
}
#endif /* MALI_CAPTURE_NV12_INC */

static VOID MaliCapReleaseSessionLocked(MALI_CAPTURE_STATE *State)
{
    InterlockedExchange(&State->Active, 0);
    InterlockedExchange(&State->StopRequested, 1);

    /* Wait briefly for any in-flight GPU capture job to finish before unlocking
     * user-mode MDLs (prevents DMA writes to freed physical pages). */
    const ULONG64 waitStart = KeQueryInterruptTime();
    while (InterlockedCompareExchange(&State->JobInFlight, 0, 0) != 0) {
        if (KeQueryInterruptTime() - waitStart > 5000000ull) /* 500 ms safety cap */
            break;
        LARGE_INTEGER delay = {.QuadPart = -10000}; /* 1 ms */
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }

    if (State->FrameEvent) {
        ObDereferenceObject(State->FrameEvent);
        State->FrameEvent = NULL;
    }

    for (UINT32 i = 0; i < MALI_CAPTURE_MAX_SLOTS; ++i) {
        if (State->SlotMdls[i]) {
            MmUnlockPages(State->SlotMdls[i]);
            IoFreeMdl(State->SlotMdls[i]);
            State->SlotMdls[i] = NULL;
        }
    }

    if (State->HeaderMdl) {
        MmUnlockPages(State->HeaderMdl);
        IoFreeMdl(State->HeaderMdl);
        State->HeaderMdl = NULL;
        State->HeaderSysVa = NULL;
    }

    State->OwnerProcess = NULL;
    State->SlotCount = 0;
    State->SlotStrideBytes = 0;
    State->SlotPages = 0;
    State->DstWidth = 0;
    State->DstHeight = 0;
    State->DstPitch = 0;
    State->TargetFps = 0;
    State->Flags = 0;
    State->MinInterval100ns = 0;
    State->LastAcceptedTime100ns = 0;
    State->LastCapturedSrcAddr = 0;
    State->LastMappedSrcAddr = 0;
    State->LastMappedSrcBytes = 0;
    InterlockedExchange(&State->StopRequested, 0);
}

NTSTATUS MaliCaptureInitialize(MALI_CAPTURE_STATE *State, PDMA_ADAPTER DmaAdapter)
{
    if (!State || !DmaAdapter)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(State, sizeof(*State));
    ExInitializeFastMutex(&State->SessionMutex);
    State->DmaAdapter = DmaAdapter;

    PHYSICAL_ADDRESS ptAddr = {0};
    PUCHAR ptCpu = MaliCapAllocIdentityCommonBuffer(DmaAdapter, MaliCapPageCount * PAGE_SIZE, &ptAddr);
    if (!ptCpu)
        return STATUS_INSUFFICIENT_RESOURCES;

    State->PagesCpu = ptCpu;
    State->PagesAddress = ptAddr;

    UINT64 *root = MaliCapPage(State, MaliCapPageRoot);
    UINT64 *l1 = MaliCapPage(State, MaliCapPageLevel1);
    UINT64 *l2 = MaliCapPage(State, MaliCapPageLevel2);
    UINT64 *l3Ctrl = MaliCapPage(State, MaliCapPageLevel3Control);
    for (UINT i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i) {
        root[i] = MALI_PTE_INVALID;
        l1[i] = MALI_PTE_INVALID;
        l2[i] = MALI_PTE_INVALID;
        l3Ctrl[i] = MALI_PTE_INVALID;
    }
    root[0] = MaliPteEncodeTable(MaliCapPagePa(State, MaliCapPageLevel1));
    l1[0] = MaliPteEncodeTable(MaliCapPagePa(State, MaliCapPageLevel2));
    l2[0] = MaliPteEncodeTable(MaliCapPagePa(State, MaliCapPageLevel3Control));
    l3Ctrl[1] = MaliPteEncodePage(MaliCapPagePa(State, MaliCapPageControl), FALSE, FALSE);

    for (UINT t = 0; t < MALI_CAP_L3_TABLES; ++t) {
        UINT64 *l3Src = MaliCapPage(State, MaliCapPageLevel3Src0 + t);
        UINT64 *l3Dst = MaliCapPage(State, MaliCapPageLevel3Dst0 + t);
        for (UINT i = 0; i < MALI_JOB_ROOT_ENTRIES; ++i) {
            l3Src[i] = MALI_PTE_INVALID;
            l3Dst[i] = MALI_PTE_INVALID;
        }
        l2[1u + t] = MaliPteEncodeTable(MaliCapPagePa(State, MaliCapPageLevel3Src0 + t));
        l2[6u + t] = MaliPteEncodeTable(MaliCapPagePa(State, MaliCapPageLevel3Dst0 + t));
    }

    KeMemoryBarrier();
    State->Ready = TRUE;
    return STATUS_SUCCESS;
}

VOID MaliCaptureShutdown(MALI_CAPTURE_STATE *State)
{
    if (!State || !State->Ready)
        return;

    ExAcquireFastMutex(&State->SessionMutex);
    MaliCapReleaseSessionLocked(State);
    State->Ready = FALSE;
    ExReleaseFastMutex(&State->SessionMutex);

    if (State->PagesCpu && State->DmaAdapter && State->DmaAdapter->DmaOperations &&
        State->DmaAdapter->DmaOperations->FreeCommonBuffer) {
        State->DmaAdapter->DmaOperations->FreeCommonBuffer(
            State->DmaAdapter, MaliCapPageCount * PAGE_SIZE,
            State->PagesAddress, State->PagesCpu, FALSE);
    }
    State->PagesCpu = NULL;
    State->PagesAddress.QuadPart = 0;
    State->DmaAdapter = NULL;
}

VOID MaliCaptureStopForProcess(MALI_CAPTURE_STATE *State, PEPROCESS Process)
{
    if (!State || !State->Ready || !Process)
        return;
    if (InterlockedCompareExchange(&State->Active, 0, 0) == 0)
        return;

    ExAcquireFastMutex(&State->SessionMutex);
    if (State->OwnerProcess == Process)
        MaliCapReleaseSessionLocked(State);
    ExReleaseFastMutex(&State->SessionMutex);
}

static NTSTATUS MaliCapStartSession(MALI_CAPTURE_STATE *State, MALI_CAPTURE_START_ESCAPE *Req)
{
    if (!State->Ready)
        return STATUS_DEVICE_NOT_READY;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_LEVEL;

    const BOOLEAN wantNv12 = (Req->Flags & MALI_CAPTURE_FLAG_NV12) != 0;
#ifndef MALI_CAPTURE_NV12_INC
    if (wantNv12) {
        Req->OutStatus = (UINT32)STATUS_NOT_SUPPORTED;
        return STATUS_NOT_SUPPORTED;
    }
#endif

    if (!Req->RingUserAddress || (Req->RingUserAddress & (PAGE_SIZE - 1u)) ||
        Req->SlotCount < MALI_CAPTURE_MIN_SLOTS || Req->SlotCount > MALI_CAPTURE_MAX_SLOTS ||
        !Req->SlotStrideBytes || (Req->SlotStrideBytes & (PAGE_SIZE - 1u)) ||
        Req->SlotStrideBytes > MALI_CAPTURE_MAX_SLOT_BYTES)
        return STATUS_INVALID_PARAMETER;

    const UINT64 requiredTotal = (UINT64)PAGE_SIZE + (UINT64)Req->SlotCount * Req->SlotStrideBytes;
    if (Req->RingTotalBytes < requiredTotal ||
        Req->RingUserAddress + requiredTotal < Req->RingUserAddress)
        return STATUS_INVALID_PARAMETER;

    if ((Req->DstWidth && !Req->DstHeight) || (!Req->DstWidth && Req->DstHeight))
        return STATUS_INVALID_PARAMETER;

    UINT32 resolvedPitch = 0u;
    if (Req->DstWidth) {
        if (wantNv12) {
            if ((Req->DstWidth & 1u) || (Req->DstHeight & 1u))
                return STATUS_INVALID_PARAMETER;
            resolvedPitch = Req->DstPitch ? Req->DstPitch : Req->DstWidth;
            const UINT64 nv12Bytes = (UINT64)resolvedPitch * Req->DstHeight +
                                     (UINT64)resolvedPitch * (Req->DstHeight / 2u);
            if (resolvedPitch < Req->DstWidth || (resolvedPitch & 1u) ||
                nv12Bytes > Req->SlotStrideBytes)
                return STATUS_INVALID_PARAMETER;
        } else {
            resolvedPitch = Req->DstPitch ? Req->DstPitch : Req->DstWidth * 4u;
            if (resolvedPitch < Req->DstWidth * 4u || (resolvedPitch & 3u) ||
                (UINT64)resolvedPitch * Req->DstHeight > Req->SlotStrideBytes)
                return STATUS_INVALID_PARAMETER;
        }
    }

    ExAcquireFastMutex(&State->SessionMutex);
    if (InterlockedCompareExchange(&State->Active, 0, 0) != 0) {
        ExReleaseFastMutex(&State->SessionMutex);
        return STATUS_DEVICE_BUSY;
    }

    NTSTATUS status = STATUS_SUCCESS;
    PMDL headerMdl = NULL;
    MALI_CAPTURE_RING_HEADER *headerVa = NULL;
    PMDL slotMdls[MALI_CAPTURE_MAX_SLOTS] = {0};
    PKEVENT frameEvent = NULL;

    if (Req->FrameEventHandle) {
        status = ObReferenceObjectByHandle(
            (HANDLE)(ULONG_PTR)Req->FrameEventHandle,
            EVENT_MODIFY_STATE,
            *ExEventObjectType,
            UserMode,
            (PVOID *)&frameEvent,
            NULL);
        if (!NT_SUCCESS(status))
            goto Fail;
    }

    headerMdl = IoAllocateMdl((PVOID)(ULONG_PTR)Req->RingUserAddress, PAGE_SIZE, FALSE, FALSE, NULL);
    if (!headerMdl) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    __try {
        MmProbeAndLockPages(headerMdl, UserMode, IoWriteAccess);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        IoFreeMdl(headerMdl);
        headerMdl = NULL;
        status = GetExceptionCode();
        goto Fail;
    }

    headerVa = (MALI_CAPTURE_RING_HEADER *)MmGetSystemAddressForMdlSafe(headerMdl, NormalPagePriority);
    if (!headerVa) {
        MmUnlockPages(headerMdl);
        IoFreeMdl(headerMdl);
        headerMdl = NULL;
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    for (UINT32 i = 0; i < Req->SlotCount; ++i) {
        const ULONG_PTR slotUserVa = (ULONG_PTR)Req->RingUserAddress + PAGE_SIZE +
                                     (ULONG_PTR)i * Req->SlotStrideBytes;
        slotMdls[i] = IoAllocateMdl((PVOID)slotUserVa, Req->SlotStrideBytes, FALSE, FALSE, NULL);
        if (!slotMdls[i]) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto Fail;
        }
        __try {
            MmProbeAndLockPages(slotMdls[i], UserMode, IoWriteAccess);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            IoFreeMdl(slotMdls[i]);
            slotMdls[i] = NULL;
            status = GetExceptionCode();
            goto Fail;
        }
    }

    /* Initialize shared ring header */
    RtlZeroMemory(headerVa, sizeof(*headerVa));
    headerVa->Magic = MALI_CAPTURE_RING_MAGIC;
    headerVa->Version = MALI_CAPTURE_ABI_VERSION;
    headerVa->SlotCount = Req->SlotCount;
    headerVa->SlotStrideBytes = Req->SlotStrideBytes;
    headerVa->DstWidth = Req->DstWidth;
    headerVa->DstHeight = Req->DstHeight;
    headerVa->DstPitch = resolvedPitch;
    headerVa->PixelFormat = wantNv12 ? MALI_CAPTURE_FMT_NV12 : MALI_CAPTURE_FMT_BGRA8888;

    State->HeaderMdl = headerMdl;
    State->HeaderSysVa = headerVa;
    for (UINT32 i = 0; i < Req->SlotCount; ++i) {
        State->SlotMdls[i] = slotMdls[i];
        /* ARM64 non-coherent DMA safety: clean+invalidate any OS demand-zeroed
         * dirty CPU cache lines BEFORE Mali ever writes pixels into this slot. */
        KeFlushIoBuffers(slotMdls[i], FALSE, TRUE);
    }
    State->FrameEvent = frameEvent;
    State->OwnerProcess = PsGetCurrentProcess();
    State->SlotCount = Req->SlotCount;
    State->SlotStrideBytes = Req->SlotStrideBytes;
    State->SlotPages = Req->SlotStrideBytes / PAGE_SIZE;
    State->DstWidth = Req->DstWidth;
    State->DstHeight = Req->DstHeight;
    State->DstPitch = resolvedPitch;
    State->TargetFps = Req->TargetFps;
    State->Flags = Req->Flags;

    /* Apply 10% VSync-jitter tolerance so 60 Hz DSI timing variance (~16.5 ms)
     * never causes accidental half-rate drops to 30 FPS when TargetFps == 60. */
    if (Req->TargetFps) {
        const UINT64 exact100ns = 10000000ull / Req->TargetFps;
        State->MinInterval100ns = (exact100ns * 9ull) / 10ull;
    } else {
        State->MinInterval100ns = 0ull;
    }
    State->LastAcceptedTime100ns = 0;
    State->LastCapturedSrcAddr = 0;
    State->LastMappedSrcAddr = 0;
    State->LastMappedSrcBytes = 0;

    InterlockedExchange64(&State->FramesCaptured, 0);
    InterlockedExchange64(&State->DroppedRingFull, 0);
    InterlockedExchange64(&State->DroppedGpuBusy, 0);
    InterlockedExchange64(&State->SkippedUnchanged, 0);
    InterlockedExchange64(&State->LastCaptureQpc, 0);
    InterlockedExchange(&State->StopRequested, 0);
    InterlockedExchange(&State->RequestSeq, 0);
    InterlockedExchange(&State->DispatchedSeq, 0);

    KeMemoryBarrier();
    InterlockedExchange(&State->Active, 1);
    Req->OutStatus = 0u;
    ExReleaseFastMutex(&State->SessionMutex);
    return STATUS_SUCCESS;

Fail:
    for (UINT32 i = 0; i < MALI_CAPTURE_MAX_SLOTS; ++i) {
        if (slotMdls[i]) {
            MmUnlockPages(slotMdls[i]);
            IoFreeMdl(slotMdls[i]);
        }
    }
    if (headerMdl) {
        MmUnlockPages(headerMdl);
        IoFreeMdl(headerMdl);
    }
    if (frameEvent)
        ObDereferenceObject(frameEvent);
    Req->OutStatus = (UINT32)status;
    ExReleaseFastMutex(&State->SessionMutex);
    return status;
}

NTSTATUS MaliCaptureHandleEscape(MALI_CAPTURE_STATE *State, PVOID PrivateData, UINT32 PrivateDataSize)
{
    if (!State || !PrivateData || PrivateDataSize < sizeof(UINT32) * 2u)
        return STATUS_NOT_SUPPORTED;

    const UINT32 magic = *(const UINT32 *)PrivateData;
    if (magic == MALI_CAPTURE_MAGIC_START && PrivateDataSize == sizeof(MALI_CAPTURE_START_ESCAPE)) {
        MALI_CAPTURE_START_ESCAPE *req = (MALI_CAPTURE_START_ESCAPE *)PrivateData;
        if (req->Version != MALI_CAPTURE_ABI_VERSION)
            return STATUS_INVALID_PARAMETER;
        return MaliCapStartSession(State, req);
    }

    if (magic == MALI_CAPTURE_MAGIC_STOP && PrivateDataSize == sizeof(MALI_CAPTURE_STOP_ESCAPE)) {
        MALI_CAPTURE_STOP_ESCAPE *req = (MALI_CAPTURE_STOP_ESCAPE *)PrivateData;
        if (req->Version != MALI_CAPTURE_ABI_VERSION)
            return STATUS_INVALID_PARAMETER;
        if (KeGetCurrentIrql() != PASSIVE_LEVEL)
            return STATUS_INVALID_LEVEL;
        ExAcquireFastMutex(&State->SessionMutex);
        const BOOLEAN wasActive = InterlockedCompareExchange(&State->Active, 0, 0) != 0;
        if (wasActive)
            MaliCapReleaseSessionLocked(State);
        req->OutStopped = wasActive ? 1u : 0u;
        ExReleaseFastMutex(&State->SessionMutex);
        return STATUS_SUCCESS;
    }

    if (magic == MALI_CAPTURE_MAGIC_STATUS && PrivateDataSize == sizeof(MALI_CAPTURE_STATUS_ESCAPE)) {
        MALI_CAPTURE_STATUS_ESCAPE *out = (MALI_CAPTURE_STATUS_ESCAPE *)PrivateData;
        if (out->Version != MALI_CAPTURE_ABI_VERSION)
            return STATUS_INVALID_PARAMETER;
        out->Ready = State->Ready ? 1u : 0u;
        out->Active = InterlockedCompareExchange(&State->Active, 0, 0) ? 1u : 0u;
        out->InFlight = InterlockedCompareExchange(&State->JobInFlight, 0, 0) ? 1u : 0u;
        out->TargetFps = State->TargetFps;
        out->DstWidth = State->DstWidth;
        out->DstHeight = State->DstHeight;
        out->DstPitch = State->DstPitch;
        out->WriteIndex = (out->Active && State->HeaderSysVa) ? State->HeaderSysVa->WriteIndex : 0u;
        out->ReadIndex = (out->Active && State->HeaderSysVa) ? State->HeaderSysVa->ReadIndex : 0u;
#ifdef MALI_CAPTURE_NV12_INC
        out->Nv12Supported = 1u;
#else
        out->Nv12Supported = 0u;
#endif
        out->FramesCaptured = (UINT64)InterlockedCompareExchange64(&State->FramesCaptured, 0, 0);
        out->DroppedRingFull = (UINT64)InterlockedCompareExchange64(&State->DroppedRingFull, 0, 0);
        out->DroppedGpuBusy = (UINT64)InterlockedCompareExchange64(&State->DroppedGpuBusy, 0, 0);
        out->SkippedUnchanged = (UINT64)InterlockedCompareExchange64(&State->SkippedUnchanged, 0, 0);
        out->LastSrcPhysAddr = State->LastCapturedSrcAddr;
        out->LastCaptureQpc = (UINT64)InterlockedCompareExchange64(&State->LastCaptureQpc, 0, 0);
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_SUPPORTED;
}

BOOLEAN MaliCaptureNotifyFrameEx(MALI_CAPTURE_STATE *State,
                                 UINT64 SrcPhysAddr,
                                 UINT32 SrcWidth,
                                 UINT32 SrcHeight,
                                 UINT32 SrcPitch,
                                 UINT64 SrcBytes,
                                 BOOLEAN RgbSwap,
                                 UCHAR Rotation)
{
    if (!State || !State->Ready || !SrcPhysAddr || !SrcWidth || !SrcHeight || !SrcPitch)
        return FALSE;
    if (InterlockedCompareExchange(&State->Active, 0, 0) == 0 ||
        InterlockedCompareExchange(&State->StopRequested, 0, 0) != 0)
        return FALSE;

    const ULONG64 now100ns = KeQueryInterruptTime();
    if (State->MinInterval100ns &&
        State->LastAcceptedTime100ns &&
        (now100ns - State->LastAcceptedTime100ns) < State->MinInterval100ns) {
        return FALSE;
    }

    if ((State->Flags & MALI_CAPTURE_FLAG_SKIP_UNCHANGED) &&
        SrcPhysAddr == State->LastCapturedSrcAddr) {
        InterlockedIncrement64(&State->SkippedUnchanged);
        return FALSE;
    }

    /* Try-lock without spinning long (safe at DIRQL) */
    if (InterlockedCompareExchange(&State->PendingLock, 1, 0) != 0) {
        InterlockedIncrement64(&State->DroppedGpuBusy);
        return FALSE;
    }

    const LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
    State->PendingFrame.SrcPhysAddr = SrcPhysAddr;
    State->PendingFrame.SrcBytes = SrcBytes ? SrcBytes : ((UINT64)SrcPitch * SrcHeight);
    State->PendingFrame.QpcTimestamp = (UINT64)qpc.QuadPart;
    State->PendingFrame.SrcWidth = SrcWidth;
    State->PendingFrame.SrcHeight = SrcHeight;
    State->PendingFrame.SrcPitch = SrcPitch;
    State->PendingFrame.RgbSwap = RgbSwap;
    State->PendingFrame.Rotation = Rotation & 3u;
    State->LastAcceptedTime100ns = now100ns;
    InterlockedIncrement(&State->RequestSeq);
    InterlockedExchange(&State->PendingLock, 0);
    return TRUE;
}

BOOLEAN MaliCaptureNotifyFrame(MALI_CAPTURE_STATE *State,
                               UINT64 SrcPhysAddr,
                               UINT32 SrcWidth,
                               UINT32 SrcHeight,
                               UINT32 SrcPitch,
                               UINT64 SrcBytes,
                               BOOLEAN RgbSwap)
{
    return MaliCaptureNotifyFrameEx(State, SrcPhysAddr, SrcWidth, SrcHeight,
                                    SrcPitch, SrcBytes, RgbSwap, 0u);
}

BOOLEAN MaliCaptureTryPrepareJob(MALI_CAPTURE_STATE *State,
                                 UINT64 *OutJobAddress,
                                 UINT64 *OutRootAddress,
                                 UINT32 *OutSlotIndex)
{
    if (!State || !State->Ready || !OutJobAddress || !OutRootAddress || !OutSlotIndex)
        return FALSE;
    if (InterlockedCompareExchange(&State->Active, 0, 0) == 0 ||
        InterlockedCompareExchange(&State->StopRequested, 0, 0) != 0)
        return FALSE;

    const LONG reqSeq = InterlockedCompareExchange(&State->RequestSeq, 0, 0);
    if (reqSeq == InterlockedCompareExchange(&State->DispatchedSeq, 0, 0))
        return FALSE;

    if (InterlockedCompareExchange(&State->JobInFlight, 1, 0) != 0)
        return FALSE;

    /* Re-check stop after claiming JobInFlight so teardown cannot race */
    if (InterlockedCompareExchange(&State->Active, 0, 0) == 0 ||
        InterlockedCompareExchange(&State->StopRequested, 0, 0) != 0 ||
        !State->HeaderSysVa) {
        InterlockedExchange(&State->JobInFlight, 0);
        return FALSE;
    }

    while (InterlockedCompareExchange(&State->PendingLock, 1, 0) != 0)
        YieldProcessor();
    MALI_CAPTURE_FRAME_REQ req = State->PendingFrame;
    const LONG snappedSeq = InterlockedCompareExchange(&State->RequestSeq, 0, 0);
    InterlockedExchange(&State->PendingLock, 0);
    InterlockedExchange(&State->DispatchedSeq, snappedSeq);

    /* Check SPSC ring availability */
    MALI_CAPTURE_RING_HEADER *hdr = State->HeaderSysVa;
    const UINT32 writeIdx = hdr->WriteIndex;
    const UINT32 readIdx = hdr->ReadIndex;
    if ((writeIdx - readIdx) >= State->SlotCount) {
        const LONG64 dropped = InterlockedIncrement64(&State->DroppedRingFull);
        hdr->DroppedRingFull = (UINT64)dropped;
        InterlockedExchange(&State->JobInFlight, 0);
        return FALSE;
    }

    const UINT32 slotIdx = writeIdx % State->SlotCount;
    const BOOLEAN wantNv12 = (State->Flags & MALI_CAPTURE_FLAG_NV12) != 0;
    if (State->Flags & MALI_CAPTURE_FLAG_ROT_OVERRIDE) {
        req.Rotation = (UCHAR)((State->Flags >> MALI_CAPTURE_FLAG_ROT_SHIFT) & 3u);
    } else if (req.Rotation == 0u && req.SrcWidth < req.SrcHeight &&
               State->DstWidth > State->DstHeight) {
        /* WDDM 1.3+ Path-Independent Rotation on portrait-native panel:
         * DWM renders landscape pre-rotated into 1200x1920 with KMD Rotation=IDENTITY. */
        req.Rotation = 3u;
    }
    const BOOLEAN quarterTurn = (req.Rotation == 1u || req.Rotation == 3u);
    const UINT32 logW = quarterTurn ? req.SrcHeight : req.SrcWidth;
    const UINT32 logH = quarterTurn ? req.SrcWidth : req.SrcHeight;
    const UINT32 dstW = State->DstWidth ? State->DstWidth : logW;
    const UINT32 dstH = State->DstHeight ? State->DstHeight : logH;
    const UINT32 dstPitch = State->DstPitch ? State->DstPitch : (wantNv12 ? dstW : (dstW * 4u));
    const UINT64 dstBytes = wantNv12
        ? ((UINT64)dstPitch * dstH + (UINT64)dstPitch * (dstH / 2u))
        : ((UINT64)dstPitch * dstH);

    if (req.SrcBytes > (UINT64)MALI_CAP_MAX_PAGES * PAGE_SIZE ||
        dstBytes > State->SlotStrideBytes ||
        !MaliPteAddressValid(req.SrcPhysAddr)) {
        InterlockedExchange(&State->JobInFlight, 0);
        return FALSE;
    }

    /* Skip redundant L3Src PTE rewrites when scanout address/size is unchanged */
    if (req.SrcPhysAddr != State->LastMappedSrcAddr || req.SrcBytes != State->LastMappedSrcBytes) {
        MaliCapMapContiguousL3(MaliCapPage(State, MaliCapPageLevel3Src0),
                               MALI_CAP_L3_TABLES, req.SrcPhysAddr, req.SrcBytes, TRUE);
        State->LastMappedSrcAddr = req.SrcPhysAddr;
        State->LastMappedSrcBytes = req.SrcBytes;
    }

    if (!MaliCapMapMdlToL3(MaliCapPage(State, MaliCapPageLevel3Dst0),
                           MALI_CAP_L3_TABLES, State->SlotMdls[slotIdx], State->SlotPages)) {
        InterlockedExchange(&State->JobInFlight, 0);
        return FALSE;
    }

    /* Pre-DMA cache clean+invalidate on ARM64 so dirty CPU cache lines NEVER
     * evict on top of Mali's non-coherent DMA writes (fixes 1-row black stripes). */
    KeFlushIoBuffers(State->SlotMdls[slotIdx], FALSE, TRUE);

    BOOLEAN packed = FALSE;
    if (wantNv12) {
#ifdef MALI_CAPTURE_NV12_INC
        const UINT64 uvOff = (UINT64)dstPitch * dstH;
        packed = MaliCapPrepareNv12Chain(
            MaliCapPage(State, MaliCapPageControl), PAGE_SIZE,
            MALI_CAP_CONTROL_VA,
            MALI_CAP_SRC_VA, req.SrcBytes,
            MALI_CAP_DST_VA, MALI_CAP_DST_VA + uvOff, State->SlotStrideBytes,
            req.SrcWidth, req.SrcHeight, req.SrcPitch,
            dstW, dstH, dstPitch, req.RgbSwap);
#endif
    } else {
        packed = MaliCapPrepareRotatedScaleChain(
            MaliCapPage(State, MaliCapPageControl), PAGE_SIZE,
            MALI_CAP_CONTROL_VA,
            MALI_CAP_SRC_VA, req.SrcBytes,
            MALI_CAP_DST_VA, State->SlotStrideBytes,
            req.SrcWidth, req.SrcHeight, req.SrcPitch,
            req.Rotation,
            dstW, dstH, dstPitch, State->Flags);
    }

    if (!packed) {
        InterlockedExchange(&State->JobInFlight, 0);
        return FALSE;
    }

    State->ActiveSlotIndex = slotIdx;
    State->ActiveFrame = req;
    KeMemoryBarrier();

    *OutJobAddress = MALI_CAP_CONTROL_VA + MALI_PRESENT_JOB_OFFSET;
    *OutRootAddress = MaliCapPagePa(State, MaliCapPageRoot);
    *OutSlotIndex = slotIdx;
    return TRUE;
}

VOID MaliCaptureAbortJob(MALI_CAPTURE_STATE *State, UINT32 SlotIndex)
{
    UNREFERENCED_PARAMETER(SlotIndex);
    if (!State)
        return;
    InterlockedIncrement64(&State->DroppedGpuBusy);
    InterlockedExchange(&State->JobInFlight, 0);
}

VOID MaliCaptureCompleteJob(MALI_CAPTURE_STATE *State, UINT32 SlotIndex, BOOLEAN HardwareSucceeded)
{
    if (!State || !State->Ready)
        return;

    KeMemoryBarrier();
    const BOOLEAN verified = HardwareSucceeded &&
        MaliPresentCopyCompleted(MaliCapPage(State, MaliCapPageControl), PAGE_SIZE, 1u);

    if (verified &&
        InterlockedCompareExchange(&State->StopRequested, 0, 0) == 0 &&
        State->HeaderSysVa &&
        SlotIndex < State->SlotCount &&
        State->SlotMdls[SlotIndex]) {

        /* Ensure ARM64 CPU caches see Mali's DMA writes into cached user pages. */
        KeFlushIoBuffers(State->SlotMdls[SlotIndex], TRUE, TRUE);

        MALI_CAPTURE_RING_HEADER *hdr = State->HeaderSysVa;
        const BOOLEAN isNv12 = (State->Flags & MALI_CAPTURE_FLAG_NV12) != 0;
        const BOOLEAN quarterTurn = (State->ActiveFrame.Rotation == 1u || State->ActiveFrame.Rotation == 3u);
        const UINT32 logW = quarterTurn ? State->ActiveFrame.SrcHeight : State->ActiveFrame.SrcWidth;
        const UINT32 logH = quarterTurn ? State->ActiveFrame.SrcWidth : State->ActiveFrame.SrcHeight;
        const UINT32 dstW = State->DstWidth ? State->DstWidth : logW;
        const UINT32 dstH = State->DstHeight ? State->DstHeight : logH;
        const UINT32 dstPitch = State->DstPitch ? State->DstPitch : (isNv12 ? dstW : (dstW * 4u));
        const LONG64 seq = InterlockedIncrement64(&State->FramesCaptured);

        MALI_CAPTURE_SLOT_META *meta = &hdr->Slots[SlotIndex];
        meta->FrameSeq = (UINT64)seq;
        meta->QpcTimestamp = State->ActiveFrame.QpcTimestamp;
        meta->Width = dstW;
        meta->Height = dstH;
        meta->Pitch = dstPitch;
        meta->PixelFormat = isNv12
            ? MALI_CAPTURE_FMT_NV12
            : (State->ActiveFrame.RgbSwap ? MALI_CAPTURE_FMT_ABGR8888 : MALI_CAPTURE_FMT_BGRA8888);
        meta->Flags = State->ActiveFrame.RgbSwap ? MALI_CAPTURE_SLOT_FLAG_RGB_SWAP : 0u;
        meta->UvOffset = isNv12 ? (dstPitch * dstH) : 0u;

        hdr->DstWidth = dstW;
        hdr->DstHeight = dstH;
        hdr->DstPitch = dstPitch;
        hdr->PixelFormat = meta->PixelFormat;
        hdr->DroppedGpuBusy = (UINT64)InterlockedCompareExchange64(&State->DroppedGpuBusy, 0, 0);
        hdr->SkippedUnchanged = (UINT64)InterlockedCompareExchange64(&State->SkippedUnchanged, 0, 0);

        State->LastCapturedSrcAddr = State->ActiveFrame.SrcPhysAddr;
        InterlockedExchange64(&State->LastCaptureQpc, (LONG64)State->ActiveFrame.QpcTimestamp);

        /* Publish frame with release ordering before waking user-mode consumer. */
        KeMemoryBarrier();
        InterlockedIncrement((volatile LONG *)&hdr->WriteIndex);

        if (State->FrameEvent)
            KeSetEvent(State->FrameEvent, IO_NO_INCREMENT, FALSE);
    } else if (!HardwareSucceeded) {
        /* Stop session on hardware fault so a failed capture shader can never
         * re-trigger consecutive TDRs or bugcheck the display stack. */
        InterlockedExchange(&State->StopRequested, 1);
        if (State->FrameEvent)
            KeSetEvent(State->FrameEvent, IO_NO_INCREMENT, FALSE);
    }

    InterlockedExchange(&State->JobInFlight, 0);
}

#endif /* MALI_CAPTURE_IMPLEMENTATION */
#endif /* _KERNEL_MODE */

#ifdef __cplusplus
}
#endif

#endif /* MALI_CAPTURE_H */