/*
 * mtk_wddm.h  -  MediaTek Mali WDDM render-only miniport definitions.
 *
 * This is the CONTRACT between the UMD (PanVK ICD) and this KMD (MaliWddm.sys).
 * Design principles:
 *   - Render-only adapter (no display, no VidPn, no VidPnSource).
 *   - Two engines: 3D (job slot 0..1) + Compute (job slot 2) — matches Mali-G57 MC2.
 *   - Single VRAM segment (CARVEOUT from KMD) + system memory segment.
 *   - Multi-AS: each process gets its own address space (KMD ASID).
 *   - Non-contiguous allocations (scatter-gather) via PAGE_POOL.
 *   - GPU VA space managed by KMD; UMD gets handles, maps via IOCTL.
 *   - Sync: GPU fence (seqno) exposed as DXGK_SYNCHRONIZATION_OBJECT.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MTK_WDDM_H
#define MTK_WDDM_H

/*
 * This header assumes the following are ALREADY included by the .c file:
 *   #include <wdm.h>        (provides NTSTATUS, ULONG, UCHAR, PHYSICAL_ADDRESS, SIZE_T, etc.)
 *
 * Include order in .c files should be:
 *   #include <wdm.h>
 *   #include "mtk_wddm.h"
 *   #include "dxgkddi_miniport.h"  (includes dispmprt.h, d3dkmddi.h, d3dkmdt.h)
 *   #include "mtk_wddm_soc.h"
 *
 * NOTE: We include windef.h and dxgkddi_miniport.h HERE so that
 * WDDM types (DXGK_DRIVERCAPS, DXGK_GPUMMUCAPS, DRIVER_INITIALIZATION_DATA,
 * DXGKARG_*, etc.) are available for our struct definitions and function signatures.
 * The .c files should still include dxgkddi_miniport.h for their own use.
 */

/* Define scalar types needed by d3dukmdt.h (included by d3dkmdt.h -> d3dkmddi.h -> dispmprt.h)
 * These must match minwindef.h exactly to avoid redefinition conflicts.
 * Use typedef (not #define) so identical redefinitions in windef.h are allowed. */
typedef unsigned int UINT;
typedef unsigned long DWORD;
typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef int BOOL;
typedef long LONG;  /* already defined by ntdef.h, but harmless */

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif
#ifndef MAX_PATH
#define MAX_PATH 260
#endif

/* Include windef.h for complete POINT, RECT, SIZE, etc. definitions.
 * This MUST be before dxgkddi_miniport.h because d3dkmdt.h/d3dkmddi.h use these
 * as complete types (with fields), but dispmprt.h includes windef.h AFTER d3dkmddi.h. */
#include <windef.h>

/* Include WDDM DDI headers to get DXGK_* types */
#include "dxgkddi_miniport.h"
#include "mali_wddm_allocation.h"
#include "mali_wddm_features.h"

/* ========================================================================
 * Versioning / Interface between UMD and KMD
 * ======================================================================== */
#define MTK_WDDM_UMD_KMD_INTERFACE_VERSION    1

typedef struct _MTK_WDDM_UMD_KMD_INTERFACE {
    UINT Version;
    UINT Size;
    /* KMD callbacks for UMD */
    NTSTATUS (*KmdAllocGpuVa)(HANDLE KmdDeviceHandle, UINT64 Size, UINT32 Alignment, UINT32 Flags, UINT64 *pGpuVa, HANDLE *pAllocationHandle);
    NTSTATUS (*KmdFreeGpuVa)(HANDLE KmdDeviceHandle, HANDLE AllocationHandle);
    NTSTATUS (*KmdMapGpuVa)(HANDLE KmdDeviceHandle, HANDLE AllocationHandle, UINT64 GpuVa, UINT32 PageTableFlags);
    NTSTATUS (*KmdUnmapGpuVa)(HANDLE KmdDeviceHandle, HANDLE AllocationHandle, UINT64 GpuVa);
    NTSTATUS (*KmdCreateSyncObject)(HANDLE KmdDeviceHandle, UINT32 Type, HANDLE *pSyncObjectHandle);
    NTSTATUS (*KmdDestroySyncObject)(HANDLE KmdDeviceHandle, HANDLE SyncObjectHandle);
    NTSTATUS (*KmdSignalSyncObject)(HANDLE KmdDeviceHandle, HANDLE SyncObjectHandle, UINT64 FenceValue);
    NTSTATUS (*KmdWaitSyncObject)(HANDLE KmdDeviceHandle, HANDLE SyncObjectHandle, UINT64 FenceValue, UINT32 TimeoutMs);
    UINT8 Reserved[64];
} MTK_WDDM_UMD_KMD_INTERFACE;

/* ========================================================================
 * Private Driver Data Structures (UMD -> KMD)
 * ======================================================================== */
typedef struct _MTK_WDDM_CREATE_CONTEXT_PRIVATE_DATA {
    UINT Size;
    UINT32 NodeOrdinal;
    UINT32 EngineAffinity;
    UINT32 Flags;
    UINT64 PageDirectoryGpuVa;
} MTK_WDDM_CREATE_CONTEXT_PRIVATE_DATA;

typedef struct _MTK_WDDM_BUILD_PAGING_BUFFER_PRIVATE_DATA {
    UINT Size;
    UINT32 Operation;  /* MTK_PAGING_OP_* */
    UINT64 GpuVaStart;
    UINT64 GpuVaEnd;
    HANDLE AllocationHandle;
    UINT32 PageTableFlags;
} MTK_WDDM_BUILD_PAGING_BUFFER_PRIVATE_DATA;

/* ========================================================================
 * Paging Operations
 * ======================================================================== */
typedef enum _MTK_PAGING_OP {
    MTK_PAGING_OP_MAP        = 0,
    MTK_PAGING_OP_UNMAP      = 1,
    MTK_PAGING_OP_UPDATE     = 2,
    MTK_PAGING_OP_COPY       = 3,
} MTK_PAGING_OP;

/* ========================================================================
 * Engine / Node Definitions (matches Mali-G57 MC2: 2 shader cores, 1 compute)
 * ======================================================================== */
#define MTK_WDDM_MAX_ENGINES        3
#define MTK_WDDM_ENGINE_3D         0
#define MTK_WDDM_ENGINE_COMPUTE    1
#define MTK_WDDM_NODE_3D           0
#define MTK_WDDM_NODE_COMPUTE      1
#define MTK_WDDM_NODE_COUNT        2

/* ========================================================================
 * Memory Segment Definitions
 * ======================================================================== */
#define MTK_WDDM_SEGMENT_VRAM       0   /* CARVEOUT from KMD (CMA) */
#define MTK_WDDM_SEGMENT_SYSMEM     1   /* System memory (non-local) */
#define MTK_WDDM_SEGMENT_COUNT      2
#define MALI_WDDM_APERTURE_SET     (1u << (MALI_WDDM_APERTURE_SEGMENT - 1u))
#define MALI_WDDM_SCANOUT_SET      (1u << (MALI_WDDM_SCANOUT_SEGMENT - 1u))
#ifdef MALI_WDDM_DIRECT_MEMORY
#define MALI_WDDM_DIRECT_SEGMENT_BYTES (32u * 1024u * 1024u)
typedef struct _MALI_WDDM_DIRECT_FILL {
    HANDLE Allocation;
    UINT64 AllocationOffset;
    UINT64 VirtualAddress;
    UINT64 SegmentOffset;
    UINT64 Bytes;
    struct _MALI_WDDM_DIRECT_FILL *Next;
} MALI_WDDM_DIRECT_FILL;
#endif
#define MALI_WDDM_MAX_PA           ((1ull << 40) - 1)

/* ========================================================================
 * Adapter Capabilities (reported via QueryAdapterInfo)
 * ======================================================================== */
#define MTK_WDDM_MAX_QUEUES_PER_ENGINE    8
#define MTK_WDDM_MAX_ALLOCATIONS_PER_SUBMIT  64
#define MTK_WDDM_MAX_PATCH_LOCATIONS       256
#define MTK_WDDM_GPU_VA_BITS               48   /* 48-bit GPU VA (256 TB) */
#define MTK_WDDM_GPU_VA_BASE               0x0000000100000000ULL  /* 4 GB base */

/* ========================================================================
 * Private Driver Data (passed via DXGKARG_CREATEDEVICE->pPrivateDriverData)
 * ======================================================================== */
typedef struct _MTK_WDDM_CREATE_DEVICE_PRIVATE_DATA {
    UINT32 Size;
    UINT32 UmdInterfaceVersion;       /* Must match MTK_WDDM_UMD_KMD_INTERFACE_VERSION */
    /* UMD fills: */
    HANDLE UmdDeviceHandle;           /* Opaque UMD device handle for callbacks */
    /* KMD fills on return: */
    HANDLE KmdDeviceHandle;           /* Opaque KMD device handle for UMD calls */
    MTK_WDDM_UMD_KMD_INTERFACE *pKmdInterface; /* KMD vtable */
} MTK_WDDM_CREATE_DEVICE_PRIVATE_DATA;

/* ========================================================================
 * Private Allocation Data (passed via DXGKARG_CREATEALLOCATION->pPrivateDriverData)
 * ======================================================================== */
typedef struct _MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA2 {
    UINT32 Size;
    UINT32 Flags;                     /* MTK_ALLOC_FLAG_* */
    UINT32 SegmentId;                 /* MTK_WDDM_SEGMENT_* */
    UINT32 Alignment;                 /* 0 = default (4KB) */
    UINT64 GpuVaHint;                 /* 0 = any */
} MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA2;

#define MTK_ALLOC_FLAG_NONE          0x00000000
#ifndef MTK_ALLOC_FLAG_CACHED
#define MTK_ALLOC_FLAG_CACHED        0x00000001u
#endif
#define MTK_ALLOC_FLAG_UNCACHED      0x00000002
#define MTK_ALLOC_FLAG_PROTECTED     0x00000004
#define MTK_ALLOC_FLAG_SPARSE        0x00000010
#define MTK_ALLOC_FLAG_SCANOUT       0x00000020  /* Not used (render-only) */

/* ========================================================================
 * Private Context Data (passed via DXGKARG_CREATECONTEXT->pPrivateDriverData)
 * ======================================================================== */
typedef struct _MTK_WDDM_CREATE_CONTEXT_PRIVATE_DATA2 {
    UINT32 Size;
    UINT32 NodeOrdinal;               /* MTK_WDDM_NODE_* */
    UINT32 EngineAffinity;            /* Bitmask of MTK_WDDM_ENGINE_* */
    UINT32 Flags;                     /* MTK_CONTEXT_FLAG_* */
    UINT64 PageDirectoryGpuVa;        /* Per-process page directory (0 = shared) */
} MTK_WDDM_CREATE_CONTEXT_PRIVATE_DATA2;

#define MTK_CONTEXT_FLAG_NONE        0x00000000
#define MTK_CONTEXT_FLAG_HIGH_PRIO   0x00000001
#define MTK_CONTEXT_FLAG_COMPUTE     0x00000002

/* ========================================================================
 * Submit Command Private Data (DXGKARG_SUBMITCOMMAND->pPrivateDriverData)
 * ======================================================================== */
typedef struct _MTK_WDDM_SUBMIT_COMMAND_PRIVATE_DATA {
    UINT32 Size;
    UINT32 Flags;                     /* MTK_SUBMIT_FLAG_* */
    UINT32 SyncObjectCount;           /* Number of sync objects in pSyncObjects */
    HANDLE *pSyncObjects;             /* Array of sync object handles to wait/signal */
    UINT64 *pFenceValues;             /* Corresponding fence values */
    UINT32 PatchLocationCount;
    /* Patch locations follow in same buffer (DXGK_PATCHLOCATIONLIST) */
} MTK_WDDM_SUBMIT_COMMAND_PRIVATE_DATA;

#define MTK_SUBMIT_FLAG_NONE         0x00000000
#define MTK_SUBMIT_FLAG_WAIT         0x00000001
#define MTK_SUBMIT_FLAG_SIGNAL       0x00000002
#define MTK_SUBMIT_FLAG_NO_IMPLICIT_SYNC 0x00000004

/* ========================================================================
 * Build Paging Buffer Private Data (DXGKARG_BUILDPAGINGBUFFER->pPrivateDriverData)
 * ======================================================================== */
typedef struct _MTK_WDDM_BUILD_PAGING_BUFFER_PRIVATE_DATA2 {
    UINT32 Size;
    UINT32 Operation;                 /* MTK_PAGING_OP_* */
    UINT64 GpuVaStart;
    UINT64 GpuVaEnd;
    UINT32 PageTableFlags;            /* MTK_PAGE_TABLE_FLAG_* */
    HANDLE AllocationHandle;          /* For map/unmap */
    UINT64 AllocationOffset;          /* Offset into allocation */
} MTK_WDDM_BUILD_PAGING_BUFFER_PRIVATE_DATA2;

#define MTK_PAGE_TABLE_FLAG_NONE        0x00000000
#define MTK_PAGE_TABLE_FLAG_READ        0x00000001
#define MTK_PAGE_TABLE_FLAG_WRITE       0x00000002
#define MTK_PAGE_TABLE_FLAG_EXECUTE     0x00000004
#define MTK_PAGE_TABLE_FLAG_COHERENT    0x00000008   /* Inner shareable */
#define MTK_PAGE_TABLE_FLAG_NON_CACHED  0x00000010   /* Override to non-cached */

/* ========================================================================
 * Sync Object Types
 * ======================================================================== */
typedef enum _MTK_SYNC_OBJ_TYPE {
    MTK_SYNC_OBJ_TYPE_TIMELINE = 0,   /* GPU fence (seqno) */
    MTK_SYNC_OBJ_TYPE_BINARY   = 1,   /* CPU event */
} MTK_SYNC_OBJ_TYPE;

/* ========================================================================
 * Adapter Context (per-adapter, stored in device extension KmdInterface)
 * Uses real WDDM types from dxgkddi_miniport.h
 * ======================================================================== */
struct _MTK_WDDM_SOC_DESC;
typedef enum _MALI_WDDM_ENGINE_PHASE {
    MaliEngineIdle,
    MaliEngineRunning,
    MaliEngineResetRequired,
    MaliEngineResetComplete
} MALI_WDDM_ENGINE_PHASE;

#ifdef MALI_WDDM_PAGING_COPY
/* Written by BuildPagingBuffer and copied into the internal queue at submit. */
typedef struct _MALI_WDDM_COPY_PACKET {
    UINT64 Root;
    UINT64 Source;
    UINT64 Destination;
    UINT Bytes;
    UINT Generation;
    UINT Signature;
    UINT Reserved;
} MALI_WDDM_COPY_PACKET;

/* Accessed under SubmitMutex while the adapter is active. */
typedef struct _MALI_WDDM_PAGING_COPY_STATE {
    PUCHAR Cpu;
    PHYSICAL_ADDRESS Address;
    HANDLE Process;
    UINT64 RootAddress;
    UINT Generation;
    BOOLEAN RootFlushed;
} MALI_WDDM_PAGING_COPY_STATE;
#endif

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
#include "../../display/include/mtk_disp_soc.h"
#include "mali_present_job.h"

#define MALI_PRESENT_PACKET_SIGNATURE    0x5072534du /* 'mSrP' */
#define MALI_PRESENT_PACKET_FLAG_DEST_PA 0x00000001u

typedef struct _MALI_WDDM_PRESENT_PACKET {
    UINT32 Signature;
    UINT32 Flags;
    UINT64 SourceVa;
    UINT64 SourceBytes;
    UINT64 DestVa;
    UINT64 DestPa;
    UINT64 DestBytes;
    MALI_PRESENT_COPY_PASS Pass;
} MALI_WDDM_PRESENT_PACKET;

typedef struct _MALI_WDDM_PRESENT_COPY_STATE {
    PUCHAR Cpu;
    PHYSICAL_ADDRESS Address;
    UINT64 RootMirrorScratch[PAGE_SIZE / sizeof(UINT64)];
} MALI_WDDM_PRESENT_COPY_STATE;

typedef struct _MALI_WDDM_SCANOUT_SCALE_STATE {
    BOOLEAN Ready;
    PUCHAR PagesCpu;
    PHYSICAL_ADDRESS PagesAddress;
    PUCHAR ShadowCpu[2];
    MTK_DISP_PRIMARY ShadowPrimary[2];
    UINT64 ShadowLogicalAddress[2];
    volatile LONG PendingLock;
    MTK_DISP_PRIMARY PendingSource;
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING PendingScaling;
    BOOLEAN PendingFlipOnNextVSync;
    volatile LONG RequestSeq;
    volatile LONG DispatchedSeq;
    volatile LONG CompletedSeq;
    volatile LONG PendingOvlFlip;
    UINT32 ReadyShadowIdx;
    LONG ReadyShadowSeq;
    BOOLEAN ReadyFlipOnNextVSync;
    UINT32 LastQueuedShadowIdx;
    KEVENT ModeChangeDone;
} MALI_WDDM_SCANOUT_SCALE_STATE;
#endif

#include "mali_wddm_features.h"

typedef struct _MALI_WDDM_JOB {
    UINT64 Address;
    UINT64 FragmentAddress;
    UINT64 Root;
    UINT Node;
    UINT Fence;
    BOOLEAN SkipHardware;
    BOOLEAN DesktopCompositor;
    UINT32 BatchCount;
    MALI_WDDM_RENDER_PAIR_ENTRY BatchPairs[MALI_WDDM_RENDER_PAIR_BATCH_MAX];
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
    UINT64 QueuedQpc;
#endif
#ifdef MALI_WDDM_PAGING_COPY
    MALI_WDDM_COPY_PACKET Copy; /* Bytes is zero for non-paging packets. */
#endif
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    HANDLE PresentProcess;
    MALI_WDDM_PRESENT_PACKET Present;
#endif
} MALI_WDDM_JOB;

/* DXGK_VIDSCHCAPS.HwQueuePacketCap is a four-bit per-node limit. */
#define MALI_WDDM_PENDING_JOBS (MTK_WDDM_NODE_COUNT * 32u)
#define MALI_WDDM_TIMESTAMP_BITS 64u
#define MALI_WDDM_PTES_PER_TABLE (PAGE_SIZE / sizeof(UINT64))

#include "mali_wddm_diag.h"
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
#include "mali_engine_load.h"
#endif

typedef struct _MALI_WDDM_ENGINE_STATE {
    /* Supplied by the exclusive powered owner of the translated GPU resource. */
    PUCHAR Registers;
    FAST_MUTEX SubmitMutex;
    volatile LONG State;
    UINT ActiveNode;
    UINT ActiveSlot;
    UINT ActiveFence;
    BOOLEAN ActiveDesktopCompositor;
    UINT64 PendingFragmentAddr;
    UINT PendingFragmentSlot;
    UINT ActiveTilerSlot;
    UINT32 ActiveBatchCount;
    UINT32 ActiveBatchIndex;
    MALI_WDDM_RENDER_PAIR_ENTRY ActiveBatchPairs[MALI_WDDM_RENDER_PAIR_BATCH_MAX];
    UINT64 ActiveShaderMask;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    UINT32 ActivePresentCount;
    BOOLEAN ActiveInternalScale;
    UINT32 ActiveScaleShadowIdx;
    LONG ActiveScaleSeq;
    UINT64 ActiveScaleSourcePa;
    BOOLEAN ActiveScaleFlipOnNextVSync;
    BOOLEAN ActiveInternalCapture;
    UINT32 ActiveCaptureSlot;
    volatile LONG PendingCaptureComplete;
    UINT32 PendingCaptureSlot;
    BOOLEAN PendingCaptureOk;
#endif
    UINT CompletedFence[MTK_WDDM_MAX_ENGINES];
    BOOLEAN JobChainFlag[MTK_WDDM_MAX_ENGINES];
    volatile LONG64 CompositorCreations;
    volatile LONG64 CompositorGraphicsCompleted;
    UINT64 LoadedRoot;
    volatile LONG PageTableDirty;
#ifdef MALI_WDDM_PAGING_COPY
    UINT64 PagingSourceRoot;
#endif
    KSPIN_LOCK QueueLock;
    MALI_WDDM_JOB Pending[MALI_WDDM_PENDING_JOBS];
    UINT PendingCount;
    /* 1-deep pre-staged same-root job for < 3 us ISR-to-ISR chaining.
     * Synchronized with MaliServiceJobInterrupt via DxgkCbSynchronizeExecution. */
    volatile LONG NextReady;
    MALI_WDDM_JOB NextJob;
    UINT NextSlot;
    UINT NextFragmentSlot;
    UINT NextTilerSlot;
    UINT64 NextShaderMask;
    volatile LONG64 Preempt[MTK_WDDM_NODE_COUNT];
    KEVENT WakeWorker;
    KEVENT PagingJobRetired;
    volatile LONG PagingWaitActive;
    HANDLE Worker;
    volatile LONG StopWorker;
    UINT64 ActiveJobAddr;
    UINT64 ActiveRoot;
    MALI_WDDM_JOB_DIAG_INFO JobDiag;
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
    MALI_ENGINE_LOAD Load;
    /* QueueLock serializes admission and dequeue. The interrupt-synchronized
     * job start also clears this timestamp, so access it atomically. */
    volatile LONG64 PreparingQueuedQpc;
#ifdef MALI_WDDM_MT6789_DVFS
    volatile LONG HardwareAdmissions;
#endif
#endif
} MALI_WDDM_ENGINE_STATE;

typedef struct _MALI_WDDM_PAGE_TABLE_MDL {
    MDL Header;
    PFN_NUMBER PageFrame;
} MALI_WDDM_PAGE_TABLE_MDL;

C_ASSERT(FIELD_OFFSET(MALI_WDDM_PAGE_TABLE_MDL, PageFrame) == sizeof(MDL));

typedef struct _MTK_WDDM_ADAPTER {
    VOID *WdfDevice;
    const struct _MTK_WDDM_SOC_DESC *pSocDesc;
    DXGK_DRIVERCAPS DriverCaps;
    DXGK_GPUMMUCAPS GpuMmuCaps;
    HANDLE KmdInterfaceHandle;
} MTK_WDDM_ADAPTER;

/* Published once before StartDevice succeeds, after the display owner
 * verifies the fixed output and acquires the M4U aperture. Bytes is zero
 * for a render-only start. Keep the segment identity stable until Stop. */
typedef struct _MALI_WDDM_PRIMARY_MODE {
    UINT32 Width;
    UINT32 Height;
    UINT32 Pitch;
    UINT32 ApertureBase;
    UINT32 ApertureBytes;
    D3DDDI_RATIONAL RefreshRate;
} MALI_WDDM_PRIMARY_MODE;

#ifdef MALI_WDDM_DISPLAY_PROBE
#include "../../display/include/mtk_disp_soc.h"
#endif
#ifdef MALI_WDDM_DISPLAY_IRQ_PROBE
#define MALI_DSI_PROBE_SAMPLES 6
#ifdef MALI_WDDM_DIRECT_FLIP_PROBE
#include "../../display/include/mtk_disp_present.h"
#endif
typedef struct _MALI_DSI_PROBE {
    UINT32 Mode;
    volatile LONG Armed;
    volatile LONG Busy;
    volatile LONG Count;
    ULONG64 Ticks[MALI_DSI_PROBE_SAMPLES];
    BOOLEAN Assigned;
#ifdef MALI_WDDM_DIRECT_FLIP_PROBE
    MTK_DISP_DIRECT_TRIAL Trial;
    MTK_DISP_DIRECT_SURFACES TrialSurfaces;
    volatile LONG TrialPending;
#ifdef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
    PVOID GpuPages;
    PHYSICAL_ADDRESS GpuPagesAddress;
#endif
#endif
} MALI_DSI_PROBE;
#endif
#ifdef MALI_WDDM_DISPLAY_CONTROL
#include "../../display/include/mtk_disp_present.h"

typedef struct _MALI_WDDM_SCANOUT {
    MTK_DISP_VIDEO_REGISTERS Registers;
    MTK_DISP_POST_TAKEOVER Takeover;
    DXGK_DISPLAY_INFORMATION PostDisplay;
    MTK_DISP_VIDEO_IO Io;
    const MTK_DISP_MMIO *Larb0;
    const MTK_DISP_MMIO *M4u;
    MTK_DISP_M4U_ARENA Arena;
    MTK_DISP_GCE_BUFFER Buffer;
    MTK_DISP_VIDEO_PRESENT Present;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    MTK_DISP_FIXED_VIDPN FixedMode;
    /* Once a flip is queued, POST must be verified before releasing DMA. */
    BOOLEAN AddressMayHaveChanged;
    /* A failed DSI acknowledgement stops new presents and VSync reports. */
    volatile LONG DsiFrameFaulted;
    MALI_WDDM_SCANOUT_SCALE_STATE Scale;
#endif
    /* Clear ownership under the Dxgk interrupt synchronization callback. */
    BOOLEAN DsiInterruptOwned;
    volatile LONG Stopping;
    /* DIRQL submitters must not wait on an interrupted paging or mode call. */
    volatile LONG Busy;
    /* The DSI ISR publishes only a proven scanout address. The WDDM DPC
     * drains it at the canonical interrupt synchronization level. */
    volatile LONG VsyncRequested;
} MALI_WDDM_SCANOUT;
#endif

#ifdef MALI_WDDM_DISPLAY_POWER_CLIENT
typedef struct _MALI_DISPLAY_POWER {
    EX_PUSH_LOCK Lock;
    LIST_ENTRY Providers;
    PVOID Notification;
} MALI_DISPLAY_POWER;

NTSTATUS MaliDisplayPowerStart(MALI_DISPLAY_POWER *Power, PDRIVER_OBJECT Driver);
VOID MaliDisplayPowerStop(MALI_DISPLAY_POWER *Power);
NTSTATUS MaliDisplayPowerSetVisibility(MALI_DISPLAY_POWER *Power, BOOLEAN Visible);
NTSTATUS MaliDisplayPowerGetBrightness(MALI_DISPLAY_POWER *Power, UCHAR *BrightnessPercent);
NTSTATUS MaliDisplayPowerSetBrightness(MALI_DISPLAY_POWER *Power, UCHAR BrightnessPercent);
#endif

/* ========================================================================
 * Device Extension (per-PDO)
 * Uses real DRIVER_INITIALIZATION_DATA from dispmprt.h
 * ======================================================================== */
#ifdef MALI_WDDM_MT6789_DVFS
#include "mali_mt6789_dvfs.h"
#endif
#include "MaliControl.h"
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
#include "MaliCapture.h"
#endif

typedef struct _MTK_WDDM_DEVICE_EXTENSION {
    PDEVICE_OBJECT PhysicalDeviceObject;
    PVOID KmdInterface;
    MTK_WDDM_ADAPTER Adapter;          /* embedded adapter context */
    MALI_WDDM_PRIMARY_MODE PrimaryMode;
#ifdef MALI_WDDM_DISPLAY_POWER_CLIENT
    MALI_DISPLAY_POWER DisplayPower;
#endif
#ifdef MALI_WDDM_DIRECT_MEMORY
    PDMA_ADAPTER DirectSegmentDma;
    PVOID DirectSegmentCpu;
    PHYSICAL_ADDRESS DirectSegmentAddress;
    PVOID volatile DirectPagingProcess;
    HANDLE DirectFillProcess;
    MALI_WDDM_DIRECT_FILL *DirectFills;
#ifdef MALI_WDDM_PAGING_COPY
    MALI_WDDM_PAGING_COPY_STATE PagingCopy;
#endif
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    MALI_WDDM_PRESENT_COPY_STATE PresentCopy;
#endif
#endif
#ifdef MALI_WDDM_DISPLAY_PROBE
    MTK_DISP_VIDEO_REGISTERS DisplayProbeRegisters;
#endif
#ifdef MALI_WDDM_DISPLAY_IRQ_PROBE
    MALI_DSI_PROBE DsiProbe;
#endif
#ifdef MALI_WDDM_DISPLAY_CONTROL
    /* The display owner publishes this alongside PrimaryMode before Start
     * reports a source. Scanout storage lives through RemoveDevice. */
    const MTK_DISP_FIXED_VIDPN *DisplayMode;
    MALI_WDDM_SCANOUT *Scanout;
    MTK_DISP_VIDPN_COMMIT CommittedDisplay;
    BOOLEAN DsiInterruptAssigned;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    MALI_WDDM_SCANOUT DirectScanout;
#endif
#endif
    DXGKRNL_INTERFACE DxgkInterface;   /* saved from DxgkDdiStartDevice */
    MALI_WDDM_ENGINE_STATE Engine;
#ifdef MALI_WDDM_MT6789_DVFS
    MALI_MT6789_DVFS Dvfs;
#endif
    /* CPU paging updates one table page at a time under Engine.SubmitMutex. */
    MALI_WDDM_PAGE_TABLE_MDL PageTableMdl;
    UINT64 EncodedPageTable[MALI_WDDM_PTES_PER_TABLE];
    struct _MALI_KMD_DEVICE *Hardware;
    BOOLEAN PowerSequenceStarted;
    SIZE_T GpuAccessibleRam;
    ULONG GpuId;
    ULONG ShaderPresent;
    MALI_WDDM_GPU_FEATURES GpuFeatures;
    PHYSICAL_ADDRESS VramBase;
    SIZE_T VramSize;
    UINT64 GpuVaBase;
    UINT64 GpuVaLimit;
    UINT32 EngineCount;
    BOOLEAN TimelineSemaphoresSupported;
    HANDLE KmdGlobalHandle;
    PDEVICE_OBJECT Pdo;
    PUNICODE_STRING RegistryPath;
    MALI_WDDM_DISP_DIAG_INFO DispDiag;
    MALI_CONTROL_STATE Control;
#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
    MALI_CAPTURE_STATE Capture;
#endif
#ifdef MALI_WDDM_MT6789_DVFS
    MALI_MT6789_DVFS_THERMAL DvfsThermal;
#endif
} MTK_WDDM_DEVICE_EXTENSION;

#ifdef MALI_WDDM_DISPLAY_IRQ_PROBE
BOOLEAN MaliWddmSampleDsiInterrupt(MTK_WDDM_DEVICE_EXTENSION *Adapter);
#endif

typedef struct _MTK_WDDM_PROCESS MTK_WDDM_PROCESS;

#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
UINT64 MaliWddmPresentTraceProcessId(const MTK_WDDM_PROCESS *Process);
VOID MaliWddmTracePrimaryGpuMapping(
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update);
#endif

#define MALI_WDDM_DEVICE_MAGIC  0x444C574Du /* 'DWLM' */
#define MALI_WDDM_CONTEXT_MAGIC 0x434C574Du /* 'CWLM' */

typedef struct _MTK_WDDM_LOGICAL_DEVICE {
    UINT32 Magic;
    MTK_WDDM_DEVICE_EXTENSION *Adapter;
    MTK_WDDM_PROCESS *Process;
    BOOLEAN DesktopCompositor;
#if defined(MALI_WDDM_DIRECT_DISPLAY_CONTROL) && defined(MALI_WDDM_STARTUP_TRACE_ETW_ONLY)
    LIST_ENTRY PresentTraceAllocations;
    EX_PUSH_LOCK PresentTraceLock;
#endif
} MTK_WDDM_LOGICAL_DEVICE;

#ifdef MALI_WDDM_DIRECT_DISPLAY_CONTROL
NTSTATUS MaliWddmValidateDirectPresent(const MTK_WDDM_LOGICAL_DEVICE *Device,
                                      DXGKARG_PRESENT *Args);
VOID MaliWddmReferenceProcess(MTK_WDDM_PROCESS *Process);
VOID MaliWddmReleaseProcessHandle(MTK_WDDM_PROCESS *Process);
VOID MaliWddmRecordProcessRoot(const MTK_WDDM_DEVICE_EXTENSION *Adapter, HANDLE ProcessHandle,
                              UINT64 RootAddress, const volatile UINT64 *Table);
UINT64 MaliWddmGetProcessRootAddress(const MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                    const MTK_WDDM_PROCESS *Process);
BOOLEAN MaliWddmReadProcessRoot(const MTK_WDDM_DEVICE_EXTENSION *Adapter, HANDLE ProcessHandle,
                               UINT64 ExpectedRoot, UINT64 *MirrorOut);
NTSTATUS MaliWddmAllocatePresentCopy(MTK_WDDM_DEVICE_EXTENSION *Adapter);
VOID MaliWddmReleasePresentCopy(MTK_WDDM_DEVICE_EXTENSION *Adapter);
NTSTATUS MaliWddmAllocateScanoutScale(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                     const MTK_DISP_PRIMARY *PanelPrimary);
VOID MaliWddmReleaseScanoutScale(MTK_WDDM_DEVICE_EXTENSION *Adapter);
BOOLEAN MaliWddmIsPresentPacket(const VOID *PrivateData, UINT Size);
NTSTATUS MaliWddmReadPresentPacketVirtual(const DXGKARG_SUBMITCOMMANDVIRTUAL *Args,
                                         MALI_WDDM_PRESENT_PACKET *Packet);
NTSTATUS MaliWddmReadPresentPacket(const DXGKARG_SUBMITCOMMAND *Args,
                                  MALI_WDDM_PRESENT_PACKET *Packet);
BOOLEAN MaliWddmPreparePresentCopy(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                  HANDLE ProcessHandle, UINT64 ExpectedRoot,
                                  const MALI_WDDM_PRESENT_PACKET *Packet,
                                  UINT64 *JobAddress, UINT64 *RootAddress);
BOOLEAN MaliWddmVerifyPresentCopyDone(const MTK_WDDM_DEVICE_EXTENSION *Adapter, UINT32 PlanCount);
BOOLEAN MaliWddmPrepareScanoutScaleJob(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                      const MTK_DISP_PRIMARY *SourcePrimary,
                                      D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling,
                                      UINT32 ShadowIndex,
                                      UINT64 *JobAddress, UINT64 *RootAddress);
BOOLEAN MaliWddmVerifyScanoutScaleDone(const MTK_WDDM_DEVICE_EXTENSION *Adapter);
VOID MaliWddmQueueScaledShadowFlip(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                  UINT32 ShadowIndex, LONG Seq, BOOLEAN FlipOnNextVSync);
NTSTATUS MaliWddmSubmitPresentCopy(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                  UINT Node, UINT Fence, UINT64 Root,
                                  MTK_WDDM_PROCESS *Process, BOOLEAN DesktopCompositor,
                                  const MALI_WDDM_PRESENT_PACKET *Packet);
#endif
#ifdef MALI_WDDM_PRESENT_RESIDENCY
NTSTATUS MaliWddmNotifyPrimaryResidency(const MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                       const DXGK_BUILDPAGINGBUFFER_NOTIFYRESIDENCY *Notify);
/* Allocation is a referenced CreateAllocation handle. A nonzero token is
 * the last notification, not a pin or proof that earlier paging has retired. */
UINT64 MaliWddmReadPrimaryResidency(HANDLE Allocation, UINT64 *DisplayAddress);
#endif
DXGKDDI_PRESENT MaliWddmPresent;

/* ========================================================================
 * Function Declarations (DDI callbacks that exist in this WDK)
 * ======================================================================== */

DXGKDDI_INTERRUPT_ROUTINE MaliWddmInterruptRoutine;
DXGKDDI_DPC_ROUTINE MaliWddmDpcRoutine;
DXGKDDI_RESETFROMTIMEOUT MaliWddmResetFromTimeout;
DXGKDDI_RESTARTFROMTIMEOUT MaliWddmRestartFromTimeout;
struct _MALI_WDDM_TDR_INFO;
VOID MaliWddmCaptureTimeout(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                           struct _MALI_WDDM_TDR_INFO *Info);
DXGKDDI_PREEMPTCOMMAND MaliWddmPreemptCommand;
DXGKDDI_CALIBRATEGPUCLOCK MaliWddmCalibrateGpuClock;
DXGKDDI_FORMATHISTORYBUFFER MaliWddmFormatHistoryBuffer;
DXGKDDI_SETSTABLEPOWERSTATE MaliWddmSetStablePowerState;
#ifdef MALI_WDDM_CLOCK_LOAD_PROBE
NTSTATUS MaliWddmSnapshotLoad(MTK_WDDM_DEVICE_EXTENSION *adapter,
                              MALI_WDDM_LOAD_DIAG_INFO *info);
#endif
DXGKDDI_CREATEPROCESS MaliWddmCreateProcess;
DXGKDDI_DESTROYPROCESS MaliWddmDestroyProcess;
DXGKDDI_DESCRIBEALLOCATION MaliWddmDescribeAllocation;
DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA MaliWddmGetStandardAllocationData;
struct _MTK_DISP_PRIMARY;
BOOLEAN MaliWddmPrimaryModeReady(const MTK_WDDM_DEVICE_EXTENSION *Adapter);
/* A referenced primary allocation and segment-relative offset from VidMm.
 * The display owner separately verifies residency before submission. */
BOOLEAN MaliWddmResolvePrimaryMemory(
    const MTK_WDDM_DEVICE_EXTENSION *Adapter, HANDLE Allocation,
    UINT SegmentId, UINT64 SegmentOffset, struct _MTK_DISP_PRIMARY *Primary);
#ifdef MALI_WDDM_DISPLAY_CONTROL
NTSTATUS MaliWddmResolveSourceAddress(
    const MTK_WDDM_DEVICE_EXTENSION *Adapter, const DXGKARG_SETVIDPNSOURCEADDRESS *Args,
    MTK_DISP_PRIMARY *Primary);
#ifndef MALI_WDDM_DIRECT_DISPLAY_CONTROL
NTSTATUS MaliWddmPageScanout(
    MTK_WDDM_DEVICE_EXTENSION *Adapter, const DXGKARG_BUILDPAGINGBUFFER *Args);
#endif
#endif
NTSTATUS MaliWddmPlatformInitialize(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                   const DXGKRNL_INTERFACE *Dxgk,
                                   PHYSICAL_ADDRESS Registers, ULONG Length);
NTSTATUS MaliWddmPlatformPowerUp(MTK_WDDM_DEVICE_EXTENSION *Adapter, BOOLEAN BindEngine);
NTSTATUS MaliWddmApplyPostResetConfig(MTK_WDDM_DEVICE_EXTENSION *Adapter);
NTSTATUS MaliWddmPlatformPowerDown(MTK_WDDM_DEVICE_EXTENSION *Adapter);
NTSTATUS MaliWddmPlatformRelease(MTK_WDDM_DEVICE_EXTENSION *Adapter);
#ifdef MALI_WDDM_GPU_DIRECT_FLIP_PROBE
#define MALI_DIRECT_PROBE_GPU_BYTES (5u * PAGE_SIZE)
NTSTATUS MaliWddmRenderScanoutProbe(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                  PVOID GpuPages, UINT64 GpuPagesAddress,
                                  volatile ULONG *Pixels, UINT64 OutputAddress,
                                  ULONG *VerifiedWords);
#endif
#ifdef MALI_WDDM_POWER_PROBE
NTSTATUS MaliWddmPlatformProbe(MTK_WDDM_DEVICE_EXTENSION *Adapter);
#endif
#ifdef MALI_WDDM_START_ONCE
#define MALI_WDDM_START_LEASE_PATH L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\RennsProjectMaliWddmStartOnce"
NTSTATUS MaliWddmConsumeStartLease(VOID);
#endif
NTSTATUS MaliWddmStartEngineWorker(MTK_WDDM_DEVICE_EXTENSION *Adapter);
VOID MaliWddmStopEngineWorker(MTK_WDDM_DEVICE_EXTENSION *Adapter);
NTSTATUS MaliWddmSubmitHardwareJob(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                  const DXGKARG_SUBMITCOMMANDVIRTUAL *Args,
                                  UINT64 Root, BOOLEAN DesktopCompositor);
NTSTATUS MaliWddmSubmitFence(MTK_WDDM_DEVICE_EXTENSION *Adapter, UINT Node, UINT Fence);
#ifdef MALI_WDDM_PAGING_COPY
NTSTATUS MaliWddmAllocatePagingCopy(MTK_WDDM_DEVICE_EXTENSION *adapter);
VOID MaliWddmReleasePagingCopy(MTK_WDDM_DEVICE_EXTENSION *adapter);
VOID MaliWddmRecordPagingRoot(MTK_WDDM_DEVICE_EXTENSION *adapter, HANDLE process,
                            UINT64 address, const volatile UINT64 *table);
VOID MaliWddmRecordPagingFlush(MTK_WDDM_DEVICE_EXTENSION *adapter,
                             const DXGK_BUILDPAGINGBUFFER_FLUSHTLB *flush);
VOID MaliWddmForgetPagingRoot(MTK_WDDM_DEVICE_EXTENSION *adapter, HANDLE process);
NTSTATUS MaliWddmBuildPagingCopy(MTK_WDDM_DEVICE_EXTENSION *adapter, DXGKARG_BUILDPAGINGBUFFER *args);
NTSTATUS MaliWddmReadPagingCopy(const DXGKARG_SUBMITCOMMAND *args, MALI_WDDM_COPY_PACKET *copy);
NTSTATUS MaliWddmReadPagingCopyVirtual(const DXGKARG_SUBMITCOMMANDVIRTUAL *args, MALI_WDDM_COPY_PACKET *copy);
NTSTATUS MaliWddmSubmitPagingCopy(MTK_WDDM_DEVICE_EXTENSION *adapter, UINT node, UINT fence,
                                const MALI_WDDM_COPY_PACKET *copy);
BOOLEAN MaliWddmPreparePagingCopy(const MTK_WDDM_DEVICE_EXTENSION *adapter,
                                 const MALI_WDDM_COPY_PACKET *copy, UINT64 *address, UINT64 *rootAddress);
#endif
NTSTATUS MaliWddmQueryHardwareFence(MTK_WDDM_DEVICE_EXTENSION *Adapter,
                                   DXGKARG_QUERYCURRENTFENCE *Args);
NTSTATUS MaliWddmFlushIdleTlb(MALI_WDDM_ENGINE_STATE *Engine);

/* Adapter */
NTSTATUS MtkWddmAdapterInitialize(_In_ struct _MTK_WDDM_DEVICE_EXTENSION *DevExt,
                                  _In_ const struct _MTK_WDDM_SOC_DESC *pSocDesc);
NTSTATUS MtkWddmAdapterQueryAdapterInfo(_In_opt_ PVOID DeviceContext, _In_ const DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo);
NTSTATUS MtkWddmDxgkGetNodeMetadata(IN_CONST_HANDLE hAdapter,
                                    UINT NodeOrdinalAndAdapterIndex,
                                    OUT_PDXGKARG_GETNODEMETADATA pGetNodeMetadata);
NTSTATUS MtkWddmAdapterCreateDevice(_In_opt_ PVOID DeviceContext, _Inout_ INOUT_PDXGKARG_CREATEDEVICE pCreateDevice);
NTSTATUS MtkWddmAdapterDestroyDevice(IN_CONST_HANDLE hDevice);
VOID MtkWddmAdapterUnload(_In_opt_ PVOID DeviceContext);

/* Memory */
NTSTATUS MtkWddmMemoryCreateAllocation(_In_opt_ PVOID DeviceContext, _Inout_ INOUT_PDXGKARG_CREATEALLOCATION pCreateAllocation);
NTSTATUS MtkWddmMemoryDestroyAllocation(_In_opt_ PVOID DeviceContext, _In_ IN_CONST_PDXGKARG_DESTROYALLOCATION pDestroyAllocation);
NTSTATUS MtkWddmMemoryOpenAllocation(_In_opt_ PVOID DeviceContext, _In_ const DXGKARG_OPENALLOCATION *pOpenAllocation);
NTSTATUS MtkWddmMemoryCloseAllocation(_In_opt_ PVOID DeviceContext, _In_ IN_CONST_PDXGKARG_CLOSEALLOCATION pCloseAllocation);

/* Scheduler */
DXGKDDI_CREATECONTEXT MtkWddmDxgkCreateContext;
DXGKDDI_DESTROYCONTEXT MtkWddmDxgkDestroyContext;
NTSTATUS MtkWddmSchedulerSubmitCommand(_In_opt_ PVOID DeviceContext, _In_ IN_CONST_PDXGKARG_SUBMITCOMMAND pSubmitCommand);
NTSTATUS MtkWddmDxgkRenderKm(_In_ IN_CONST_HANDLE hContext, _Inout_ INOUT_PDXGKARG_RENDER pRenderKmArgs);
NTSTATUS MtkWddmSchedulerQueryCurrentFence(_In_opt_ PVOID DeviceContext, _Inout_ INOUT_PDXGKARG_QUERYCURRENTFENCE pQueryCurrentFence);

/* GPU VA / Paging Queue */
NTSTATUS MtkWddmGpuVaBuildPagingBuffer(_In_opt_ PVOID DeviceContext, _In_ IN_PDXGKARG_BUILDPAGINGBUFFER pBuildPagingBuffer);
#ifdef MALI_WDDM_DIRECT_MEMORY
VOID MaliWddmClearDirectFills(MTK_WDDM_DEVICE_EXTENSION *Adapter, HANDLE Process);
#endif

/* SoC Descriptor */
extern const struct _MTK_WDDM_SOC_DESC *MtkWddmGetSocDesc(_In_ UINT16 SocId);

/* ========================================================================
 * Helper Macros
 * ======================================================================== */
#define MTK_WDDM_ALIGN_UP(x, a)    (((x) + (a) - 1) & ~((a) - 1))
#define MTK_WDDM_ALIGN_DOWN(x, a)  ((x) & ~((a) - 1))
#define MTK_WDDM_PAGE_SIZE         0x1000
#define MTK_WDDM_PAGE_MASK         (MTK_WDDM_PAGE_SIZE - 1)

/* Include SoC descriptor header (needs MTK_WDDM_MAX_ENGINES, MTK_WDDM_SEGMENT_COUNT) */
#include "mtk_wddm_soc.h"

#endif /* MTK_WDDM_H */
