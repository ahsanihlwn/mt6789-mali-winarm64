/* SPDX-License-Identifier: MIT */
#ifndef MALI_LOAD_POLICY_H
#define MALI_LOAD_POLICY_H

#include "mali_wddm_diag.h"

typedef struct _MALI_LOAD_POLICY {
    uint64_t HighBusyQpc;
    uint64_t LowIdleQpc;
} MALI_LOAD_POLICY;

typedef enum {
    MaliLoadInvalid,
    MaliLoadHold,
    MaliLoadRaiseBusy,
    MaliLoadRaiseQueue,
    MaliLoadLowerIdle,
    MaliLoadLowerThermal
} MALI_LOAD_DECISION;

typedef struct _MALI_LOAD_REQUEST {
    uint64_t ValidUntilQpc;
    uint32_t Epoch;
    uint32_t HardwareSubmissions;
    MALI_LOAD_DECISION Decision;
    uint32_t PowerMode;
} MALI_LOAD_REQUEST;

enum {
    MaliLoadPowerStable = 1u,
    MaliLoadPowerQuiesced = 2u,
    MaliLoadPowerFlags = MaliLoadPowerStable | MaliLoadPowerQuiesced
};

/* Store the flags and their generation together. A power transition can
 * abort and resume without changing the load epoch or the active clock. */
static inline uint32_t
MaliLoadSetPowerFlag(uint32_t current, uint32_t flag, int enabled)
{
    const uint32_t mask = MaliLoadPowerFlags;
    const uint32_t flags = current & mask;
    const uint32_t next = enabled ? flags | flag : flags & ~flag;
    return flags == next ? current : ((current & ~mask) + mask + 1u) | next;
}

static inline int
MaliLoadPowerBlocked(uint32_t powerMode)
{
    return (powerMode & MaliLoadPowerFlags) != 0;
}

static inline int
MaliLoadRequestInPowerMode(const MALI_LOAD_REQUEST *request, uint32_t powerMode)
{
    return request->PowerMode == powerMode && !MaliLoadPowerBlocked(powerMode);
}

static inline int
MaliLoadIsDownshift(MALI_LOAD_DECISION decision)
{
    return decision == MaliLoadLowerIdle || decision == MaliLoadLowerThermal;
}

static inline int
MaliLoadRequestCurrent(const MALI_LOAD_REQUEST *request, uint64_t now, uint32_t epoch,
                       uint32_t powerMode, uint32_t hardwareSubmissions, uint32_t pendingJobs)
{
    if (request->Epoch != epoch || now >= request->ValidUntilQpc ||
        !MaliLoadRequestInPowerMode(request, powerMode))
        return 0;
    if (request->Decision == MaliLoadLowerIdle)
        return pendingJobs == 0 && hardwareSubmissions == request->HardwareSubmissions;
    return request->Decision == MaliLoadRaiseBusy || request->Decision == MaliLoadRaiseQueue ||
           request->Decision == MaliLoadLowerThermal;
}

/* Decisions describe demand. The platform chooses a qualified clock, owns the
 * transition and enforces thermal and voltage limits separately. */
static inline MALI_LOAD_DECISION
MaliEvaluateLoadForPeriod(MALI_LOAD_POLICY *state,
                          const MALI_WDDM_LOAD_DIAG_INFO *previous,
                          const MALI_WDDM_LOAD_DIAG_INFO *current,
                          uint64_t frame)
{
    const uint64_t elapsed = current->SampleQpc - previous->SampleQpc;
    const uint64_t busy = current->BusyQpc - previous->BusyQpc;
    const uint32_t queued = current->QueuedHardwareJobs;
    uint64_t oldestAge = 0;

    if (!frame || frame > UINT64_MAX / 180u || current->QpcFrequency != previous->QpcFrequency ||
        current->Epoch != previous->Epoch || current->SampleQpc <= previous->SampleQpc ||
        elapsed < frame / 2 || elapsed > frame * 4 || elapsed > UINT64_MAX / 35u ||
        current->BusyQpc < previous->BusyQpc || busy > elapsed ||
        current->QueueSampleQpc > current->SampleQpc ||
        current->SampleQpc - current->QueueSampleQpc > current->QpcFrequency / 1000u ||
        (queued && (!current->OldestQueuedQpc || current->OldestQueuedQpc > current->QueueSampleQpc))) {
        state->HighBusyQpc = state->LowIdleQpc = 0;
        return MaliLoadInvalid;
    }
    if (queued)
        oldestAge = current->QueueSampleQpc - current->OldestQueuedQpc;

    /* Interactive Windows UI (DWM window drag, Acrylic blur, Start Menu,
     * OOBE transitions, Settings) can sit at 10-16% GPU busy during active
     * 60 Hz flips. Raise immediately at >=10% GPU busy over 1 frame and hold
     * for 3.0 s (180 frames) of true idle (<6.25% busy and empty queue) before
     * dropping back to 390 MHz so mid-transition/scroll downshifts never occur.
     * Thermal gate still downshifts immediately. */
    state->HighBusyQpc = (busy * 10u >= elapsed) ? state->HighBusyQpc + elapsed : 0;
    state->LowIdleQpc = (!queued && busy * 16u < elapsed) ? state->LowIdleQpc + elapsed : 0;

    if ((oldestAge >= frame / 3u && busy * 10u >= elapsed) || queued >= 2u) {
        state->HighBusyQpc = 0;
        return MaliLoadRaiseQueue;
    }
    if (state->HighBusyQpc >= frame) {
        state->HighBusyQpc = 0;
        return MaliLoadRaiseBusy;
    }
    if (state->LowIdleQpc >= frame * 180u) {
        state->LowIdleQpc = 0;
        return MaliLoadLowerIdle;
    }
    return MaliLoadHold;
}

static inline MALI_LOAD_DECISION
MaliEvaluateLoad(MALI_LOAD_POLICY *state,
                 const MALI_WDDM_LOAD_DIAG_INFO *previous,
                 const MALI_WDDM_LOAD_DIAG_INFO *current)
{
    return MaliEvaluateLoadForPeriod(state, previous, current, current->QpcFrequency / 60u);
}

#endif
