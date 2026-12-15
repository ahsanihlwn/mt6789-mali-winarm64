/* SPDX-License-Identifier: MIT */
#ifndef MALI_WDDM_DIAG_H
#define MALI_WDDM_DIAG_H

#include <stdint.h>

#define MALI_WDDM_DIAG_MAGIC 0x4937534du
#define MALI_WDDM_DIAG_VERSION 1u

typedef struct _MALI_WDDM_DIAG_INFO {
    uint32_t Magic;
    uint32_t Version;
    uint32_t GpuId;
    uint32_t ShaderPresent;
    uint32_t NodeCount;
    uint32_t EngineState;
    uint32_t CompletedFence[2];
} MALI_WDDM_DIAG_INFO;

#define MALI_WDDM_RENDER_DIAG_MAGIC 0x524d5744u
#define MALI_WDDM_RENDER_DIAG_VERSION 1u

typedef struct _MALI_WDDM_RENDER_DIAG_INFO {
    uint32_t Magic;
    uint32_t Version;
    uint64_t CompositorCreations;
    uint64_t CompositorGraphicsCompleted;
} MALI_WDDM_RENDER_DIAG_INFO;

/* Appended only to Windows timeout reports with enough space. */
#define MALI_WDDM_TDR_MAGIC 0x5244544du
#define MALI_WDDM_TDR_VERSION 1u

typedef struct _MALI_WDDM_TDR_INFO {
    uint32_t Magic;
    uint32_t Version;
    uint32_t RegisterStatus;
    uint32_t EngineState;
    uint32_t ActiveNode;
    uint32_t ActiveSlot;
    uint32_t ActiveFence;
    uint32_t CompletedFence[2];
    uint32_t JobIrqRaw;
    uint32_t JobIrqMask;
    uint32_t SlotStatus;
    uint32_t MmuIrqRaw;
    uint32_t MmuFaultStatus;
    uint32_t GpuIrqRaw;
    uint32_t GpuFaultStatus;
} MALI_WDDM_TDR_INFO;

#define MALI_WDDM_JOB_DIAG_MAGIC 0x4a444947u
#define MALI_WDDM_JOB_DIAG_VERSION 1u

typedef struct _MALI_WDDM_JOB_DIAG_INFO {
    uint32_t Magic;
    uint32_t Version;
    uint32_t JobsQueued;
    uint32_t JobsCompleted;
    uint32_t JobsFaulted;
    uint32_t JobsRejected;
    uint32_t Resets;
    uint32_t Restarts;
    uint32_t LastFaultWhere;
    uint32_t LastNodeSlot;
    uint32_t LastSlotStatus;
    uint32_t LastJobIrqRaw;
    uint32_t LastMmuIrqRaw;
    uint32_t LastMmuFaultStatus;
    uint32_t LastGpuIrqRaw;
    uint32_t LastGpuFaultStatus;
    uint64_t LastJobAddr;
    uint64_t LastRoot;
    uint64_t LastMmuFaultAddr;
    uint64_t LastFaultFenceAndState;
} MALI_WDDM_JOB_DIAG_INFO;

#define MALI_WDDM_DISP_DIAG_MAGIC 0x44535044u
#define MALI_WDDM_DISP_DIAG_VERSION 1u

typedef struct _MALI_WDDM_DISP_DIAG_INFO {
    uint32_t Magic;
    uint32_t Version;
    uint32_t CommitOk;
    uint32_t CommitFail;
    uint32_t LastCommitStatus;
    uint32_t PresentOk;
    uint32_t PresentFail;
    uint32_t LastPresentFlags;
    uint32_t LastPresentStatus;
    uint32_t LastPresentHasDma;
    uint32_t SetAddrOk;
    uint32_t SetAddrFail;
    uint32_t LastSetAddrFlags;
    uint32_t LastSetAddrStatus;
    uint32_t LastSetAddrSegment;
    uint32_t SetVisShow;
    uint32_t SetVisHide;
    uint32_t SetVisFail;
    uint32_t LastVisStatus;
    uint32_t DsiIrqCount;
    uint32_t VsyncNotifiedCount;
    uint32_t LastDdiSeq;
    uint64_t LastSetAddrPhys;
    uint32_t PresentPhase;
    uint32_t VisibilityPhase;
    uint32_t HiddenLayerMask;
    uint32_t DsiFrameFaulted;
    uint32_t VsyncRequested;
    uint32_t CommittedHasPath;
    uint64_t CurrentPrimaryAddr;
    uint64_t PendingPrimaryAddr;
    uint64_t PostPrimaryAddr;
    uint64_t DirectSegmentAddr;
    uint32_t Mm0ClockGates;
    uint32_t OvlEnable;
    uint32_t OvlSrcCon;
    uint32_t OvlIrqStatus;
    uint32_t OvlFlowStatus;
    uint32_t OvlLayerAddr[4];
    uint32_t DsiIrqEnable;
    uint32_t DsiIrqStatus;
    uint32_t DsiMode;
    uint32_t DirectNonZeroSamples;
    uint32_t DirectTotalSamples;
    uint32_t DirectSamples[4];
    uint32_t SpmPwrStatus;
    uint32_t SpmPwrStatus2nd;
    uint32_t TopClkCfg4;
    uint32_t MfgPllCon0;
    uint32_t MfgPllCon1;
    uint32_t MfgPllCon3;
    uint32_t MfgTopCgCon;
    uint32_t InfraBcrmWayEn;
    uint32_t InfraProtSta1;
    uint32_t InfraProtSta1_1;
    uint32_t InfraProtSta1_2;
    uint32_t LastPresentDetail;
} MALI_WDDM_DISP_DIAG_INFO;

#define MALI_WDDM_CLOCK_DIAG_MAGIC 0x434B4C4Du
#define MALI_WDDM_CLOCK_DIAG_VERSION 1u

typedef struct _MALI_WDDM_CLOCK_DIAG_INFO {
    uint32_t Magic;
    uint32_t Version;
    uint32_t TopClockCfg4;
    uint32_t MainPllHz;
    uint32_t MfgPllHz;
    uint32_t SelectedParentHz;
    uint32_t GpuGateReg;
    uint32_t StableMux;
    uint32_t GpuPowered;
} MALI_WDDM_CLOCK_DIAG_INFO;

#define MALI_WDDM_LOAD_DIAG_MAGIC 0x44414f4cu
#define MALI_WDDM_LOAD_DIAG_VERSION 1u

typedef struct _MALI_WDDM_LOAD_DIAG_INFO {
    uint32_t Magic;
    uint32_t Version;
    uint64_t SampleQpc;
    uint64_t QpcFrequency;
    uint64_t BusyQpc;
    uint64_t QueueSampleQpc;
    uint64_t OldestQueuedQpc;
    uint32_t Epoch;
    uint32_t QueuedHardwareJobs; /* Includes a dequeued job still being prepared. */
} MALI_WDDM_LOAD_DIAG_INFO;

#define MALI_WDDM_DVFS_DIAG_MAGIC 0x53465644u
#define MALI_WDDM_DVFS_DIAG_VERSION 1u

typedef struct _MALI_WDDM_DVFS_DIAG_INFO {
    uint32_t Magic;
    uint32_t Version;
    uint32_t Armed;
    uint32_t Faulted;
    uint32_t LastStatus;
    uint32_t SelectedHz;
    uint32_t Ups;
    uint32_t Downs;
} MALI_WDDM_DVFS_DIAG_INFO;

#endif
