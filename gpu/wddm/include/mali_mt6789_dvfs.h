/* SPDX-License-Identifier: MIT */
#ifndef MALI_MT6789_DVFS_H
#define MALI_MT6789_DVFS_H

#include <stdbool.h>
#include "mali_load_policy.h"

typedef struct _MALI_MT6789_HOP {
    MALI_LOAD_REQUEST Load;
    ULONG FromRate;
    ULONG ToRate;
    ULONG Tag;
} MALI_MT6789_HOP;

typedef struct _MALI_MT6789_DVFS_THERMAL {
    UINT64 MaxAgeQpc;
    UINT64 BoostDeadline;
    UINT32 PowerMode;
    volatile LONG LastTempDeciC;
} MALI_MT6789_DVFS_THERMAL;

typedef struct _MALI_MT6789_DVFS {
    PVOID Mailbox[6];
    PUCHAR ApmixedReadback;
    PUCHAR TopClockReadback;
    PULONG SegmentReadback;
    PULONG PostdividerWrite;
    KEVENT StopEvent;
    KEVENT WakeEvent;
    HANDLE Worker;
    PVOID ConsolePowerHandle;
    volatile LONG VidPnHidden;
    volatile LONG ConsoleOff;
    volatile LONG Parked;
    volatile LONG ParkCount;
    UINT64 FrameQpc;
    UINT64 RailAgeQpc;
    LARGE_INTEGER Period;
    /* Stable-power and quiesce flags with a generation. Updates run under SubmitMutex. */
    volatile LONG PowerMode;
    /* Lock protects the thermal deadline, prepared request and diagnostics. */
    KSPIN_LOCK Lock;
    MALI_MT6789_HOP Prepared;
    bool Committing;
    MALI_WDDM_DVFS_DIAG_INFO Report;
    /* Accessed only under the engine submit mutex. */
    MALI_MT6789_HOP Uncertain;
    bool RequestIssued;
    bool ReplyVerified;
    volatile LONG LastRailUv;
} MALI_MT6789_DVFS;

struct _MTK_WDDM_DEVICE_EXTENSION;
void MaliMt6789DvfsStart(struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
void MaliMt6789DvfsCommitPrepared(struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
bool MaliMt6789DvfsClockKnown(struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
bool MaliMt6789DvfsQuiesce(struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
void MaliMt6789DvfsResume(struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
void MaliMt6789DvfsSetDisplayHidden(struct _MTK_WDDM_DEVICE_EXTENSION *adapter, BOOLEAN hidden);
void MaliMt6789DvfsRelaxRailForPowerDown(struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
void MaliMt6789DvfsStop(struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
BOOLEAN MaliWddmClockSlotsIdle(struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
NTSTATUS MaliMt6789DvfsQuery(struct _MTK_WDDM_DEVICE_EXTENSION *adapter, MALI_WDDM_DVFS_DIAG_INFO *info);
UINT32 MaliMt6789DvfsGetLiveHz(const struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
ULONG MaliMt6789DvfsGetLiveTempDeciC(const struct _MTK_WDDM_DEVICE_EXTENSION *adapter);
ULONG MaliMt6789DvfsGetLiveRailMv(const struct _MTK_WDDM_DEVICE_EXTENSION *adapter);

#endif
