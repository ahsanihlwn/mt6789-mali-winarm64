/* SPDX-License-Identifier: MIT */
#include <ntifs.h>
#include "mtk_wddm.h"
#include "MaliKmd.h"
#include "mali_mt6789_clock.h"
#include "MtkFhctlMailbox.h"
#include "MtkGpuOpp.h"
#include "MtkGpuThermal.h"
#include "MtkGpuThermalIoctl.h"
#include "RennsprojectMt6789GpuRails.h"

#define TOP_CFG4_OFFSET 0x050u
#define MFG_FHCTL_OWNER_OFFSET 0xe00u
#define MFG_FHCTL_CONFIG_OFFSET 0xeb4u
#define MFG_RATE_MASK (MTK_MFG_PCW_MASK | MTK_MFG_POSTDIV_MASK)
#define MFG_MUX 0x01060000u
#define MFG_FHCTL_MODE_MASK 7u
#define MFG_FHCTL_DFS_MODE 5u
#define QUALIFIED_RAIL_UV 850000u
#define MAX_TABLE_RAIL_UV 900000u
#define QUALIFIED_LOW_HZ 390000000u
#define QUALIFIED_HIGH_HZ 519000000u
#define POSTDIV_CAP_HZ 990000000u
#define POSTDIV_TABLE_CAP_HZ 1100000000u
#define POSTDIV_SETTLE_US 20u

/* GUID_CONSOLE_DISPLAY_STATE {6fe69556-704a-47a0-8f24-c28d936fda47}:
 * 0 = Display OFF, 1 = Display ON, 2 = Display DIM. */
static const GUID MaliConsoleDisplayStateGuid = {
    0x6fe69556u, 0x704au, 0x47a0u,
    { 0x8fu, 0x24u, 0xc2u, 0x8du, 0x93u, 0x6fu, 0xdau, 0x47u }
};

static bool IsDisplayOff(const MALI_MT6789_DVFS *dvfs)
{
    return ReadAcquire(&dvfs->VidPnHidden) != 0 || ReadAcquire(&dvfs->ConsoleOff) != 0;
}

static NTSTATUS MaliDvfsConsoleDisplayCallback(
    _In_ LPCGUID SettingGuid,
    _In_reads_bytes_(ValueLength) PVOID Value,
    _In_ ULONG ValueLength,
    _Inout_opt_ PVOID Context)
{
    MALI_MT6789_DVFS *dvfs = (MALI_MT6789_DVFS *)Context;
    if (!dvfs || !SettingGuid || !Value || ValueLength < sizeof(ULONG))
        return STATUS_SUCCESS;
    if (RtlEqualMemory(SettingGuid, &MaliConsoleDisplayStateGuid, sizeof(GUID))) {
        const ULONG state = *(const ULONG *)Value;
        const LONG off = (state == 0u) ? 1L : 0L;
        const LONG prev = InterlockedExchange(&dvfs->ConsoleOff, off);
        if (prev != off)
            KeSetEvent(&dvfs->WakeEvent, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_SUCCESS;
}

enum { Tx, Rx, Send, Set, Clear, Receive };
static const struct {
    ULONG Address;
    ULONG Length;
    ULONG Protection;
} MailboxResources[] = {
#define MAILBOX_ENTRY(Name, Base, Size, Write) [Name] = {Base, Size, (Write) ? PAGE_READWRITE : PAGE_READONLY},
    MTK_FHCTL_RESOURCES(MAILBOX_ENTRY)
#undef MAILBOX_ENTRY
};

C_ASSERT(ARRAYSIZE(MailboxResources) == ARRAYSIZE(((MALI_MT6789_DVFS *)0)->Mailbox));

/* The board publishes the FHCTL channel through ACPI. These read-only
 * snapshots use the same MT6789 registers as the GPCK firmware method.
 * SPM stays with the existing GPU power owner. No AML runs during a hop. */
static ULONG ReadMfgRate(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    const MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    const MTK_GPU_SOC_DESC *soc = adapter->Hardware->Soc;
    const ULONG before = READ_REGISTER_ULONG((PULONG)dvfs->TopClockReadback);
    const ULONG con0 = READ_REGISTER_ULONG((PULONG)(dvfs->ApmixedReadback + soc->MfPllConOfs[0]));
    const ULONG con1 = READ_REGISTER_ULONG((PULONG)(dvfs->ApmixedReadback + soc->MfPllConOfs[1]));
    const ULONG con3 = READ_REGISTER_ULONG((PULONG)(dvfs->ApmixedReadback + soc->MfPllConOfs[3]));
    const ULONG owner = READ_REGISTER_ULONG((PULONG)(dvfs->ApmixedReadback + MFG_FHCTL_OWNER_OFFSET));
    const ULONG mode = READ_REGISTER_ULONG((PULONG)(dvfs->ApmixedReadback + MFG_FHCTL_CONFIG_OFFSET)) &
                       MFG_FHCTL_MODE_MASK;
    const ULONG segment = READ_REGISTER_ULONG(dvfs->SegmentReadback);
    MALI_KMD_PWR_STATUS power;
    MaliHwGetPwrStatus(adapter->Hardware, &power);
    if (before != MFG_MUX || READ_REGISTER_ULONG((PULONG)dvfs->TopClockReadback) != before ||
        !power.Powered || (segment & 0xffu) || (con3 & 3u) != 1u ||
        (owner & (1u << MTK_FHCTL_PLL_ID)) ||
        (mode != 0 && mode != MFG_FHCTL_DFS_MODE) || !MaliMt6789PllHz(con0, con1))
        return 0;
    return con1 & MFG_RATE_MASK;
}

/* Open for each query so a provider restart can replace the named object. */
static NTSTATUS InvokeRails(MALI_MT6789_DVFS *dvfs,
                            RENNSPROJECT_MT6789_GPU_RAILS_QUERY *rails,
                            RENNSPROJECT_MT6789_GPU_RAILS_SET *setReq)
{
    if (MaliLoadPowerBlocked((UINT32)ReadAcquire(&dvfs->PowerMode)) || KeReadStateEvent(&dvfs->StopEvent))
        return STATUS_CANCELLED;

    DECLARE_CONST_UNICODE_STRING(name, RENNSPROJECT_MT6789_GPU_RAILS_CALLBACK);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, (PUNICODE_STRING)&name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    PCALLBACK_OBJECT callback;
    const NTSTATUS status = ExCreateCallback(&callback, &attributes, FALSE, FALSE);
    if (!NT_SUCCESS(status))
        return status;
    *rails = (RENNSPROJECT_MT6789_GPU_RAILS_QUERY){.Size = sizeof(*rails), .Status = STATUS_DEVICE_NOT_READY};
    ExNotifyCallback(callback, rails, setReq);
    ObDereferenceObject(callback);
    if (MaliLoadPowerBlocked((UINT32)ReadAcquire(&dvfs->PowerMode)) || KeReadStateEvent(&dvfs->StopEvent))
        return STATUS_CANCELLED;
    if (setReq && setReq->Status != STATUS_SUCCESS)
        return setReq->Status;
    if (rails->Status != STATUS_SUCCESS)
        return rails->Status;
    if (rails->Size != sizeof(*rails) || !rails->SampleQpc)
        return STATUS_DEVICE_DATA_ERROR;
    if (rails->VgpuSetUv < QUALIFIED_RAIL_UV || rails->VgpuSetUv > MAX_TABLE_RAIL_UV ||
        rails->VsramActiveUv != rails->VgpuSetUv ||
        ((rails->VgpuSetUv - 500000u) % RENNSPROJECT_MT6789_GPU_RAIL_STEP_UV) != 0u)
        return STATUS_DEVICE_NOT_READY;
    InterlockedExchange(&dvfs->LastRailUv, (LONG)rails->VgpuSetUv);
    return STATUS_SUCCESS;
}

static const MTK_GPU_OPP *FindOppByRate(ULONG rate)
{
    if (!rate)
        return NULL;
    for (UINT i = 0; i < ARRAYSIZE(MtkNominalGpuOpps); ++i) {
        const MTK_GPU_OPP *opp = &MtkNominalGpuOpps[i];
        if (opp->Hz <= POSTDIV_TABLE_CAP_HZ &&
            MtkMfgRateForOpp(opp, MAX_TABLE_RAIL_UV, MAX_TABLE_RAIL_UV) == rate) {
            return opp;
        }
    }
    return NULL;
}

static ULONG RequiredRailUvForOpp(const MTK_GPU_OPP *opp)
{
    if (!opp)
        return QUALIFIED_RAIL_UV;
    ULONG uv = opp->VgpuUv >= opp->VsramUv ? opp->VgpuUv : opp->VsramUv;
    if (uv < QUALIFIED_RAIL_UV)
        uv = QUALIFIED_RAIL_UV;
    if (uv > MAX_TABLE_RAIL_UV)
        uv = MAX_TABLE_RAIL_UV;
    return uv;
}

static bool IsStockTableOcEnabled(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_CTRL_TUNING_CONFIG cfg = {0};
    MaliControlGetTuning(&adapter->Control, &cfg);
    return (cfg.Profile == (UINT32)MaliCtrlProfileCustom) &&
           ((cfg.Flags & MALI_CTRL_FLAG_OC_ENABLE) != 0u) &&
           (cfg.MaxClockHz > POSTDIV_CAP_HZ);
}

static UINT64 BoostDeadline(MTK_WDDM_DEVICE_EXTENSION *adapter, UINT32 powerMode, UINT64 now)
{
    const MALI_MT6789_DVFS_THERMAL *thermal = &adapter->DvfsThermal;
    KIRQL irql;
    KeAcquireSpinLock(&adapter->Dvfs.Lock, &irql);
    const UINT64 deadline = thermal->PowerMode == powerMode && thermal->BoostDeadline > now ?
                            thermal->BoostDeadline : 0;
    KeReleaseSpinLock(&adapter->Dvfs.Lock, irql);
    return deadline;
}

static void QueryThermalCallback(PCWSTR callbackName, MTK_GPU_THERMAL_TIMED_SAMPLE *temperature)
{
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, callbackName);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    PCALLBACK_OBJECT callback;
    if (NT_SUCCESS(ExCreateCallback(&callback, &attributes, FALSE, FALSE))) {
        ExNotifyCallback(callback, temperature, NULL);
        ObDereferenceObject(callback);
    }
}

static bool RefreshThermalGate(MTK_WDDM_DEVICE_EXTENSION *adapter, UINT32 powerMode)
{
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    MALI_MT6789_DVFS_THERMAL *thermal = &adapter->DvfsThermal;
    MTK_GPU_THERMAL_TIMED_SAMPLE temperature = {
        .Sensor = {.Size = sizeof(temperature), .Version = 2, .Status = MtkGpuThermalNotSampling}
    };
    QueryThermalCallback(MTK_GPU_THERMAL_CALLBACK, &temperature);

    const UINT64 now = KeQueryPerformanceCounter(NULL).QuadPart;
    KIRQL irql;
    KeAcquireSpinLock(&dvfs->Lock, &irql);
    const UINT64 previous = thermal->PowerMode == powerMode ? thermal->BoostDeadline : 0;
    UINT64 deadline = 0;
    if (temperature.Sensor.Size == sizeof(temperature) && temperature.Sensor.Version == 2 &&
        temperature.Sensor.Status == MtkGpuThermalValid && temperature.Reserved == 0 &&
        powerMode == (UINT32)ReadAcquire(&dvfs->PowerMode)) {
        const INT32 maxMilliC = temperature.Sensor.MilliC1 >= temperature.Sensor.MilliC2
            ? temperature.Sensor.MilliC1 : temperature.Sensor.MilliC2;
        if (maxMilliC > 0 && maxMilliC < 150000)
            InterlockedExchange(&thermal->LastTempDeciC, (LONG)(maxMilliC / 100));
        deadline = MtkGpuBoostDeadline(previous, now, temperature.SampleQpc, thermal->MaxAgeQpc,
                                       temperature.Sensor.MilliC1, temperature.Sensor.MilliC2);
    }
    thermal->PowerMode = powerMode;
    thermal->BoostDeadline = deadline;
    KeReleaseSpinLock(&dvfs->Lock, irql);
    return deadline != 0;
}

static uint32_t ReadMailbox(const void *context, uint32_t address)
{
    const MALI_MT6789_DVFS *dvfs = context;
    for (UINT i = 0; i < ARRAYSIZE(MailboxResources); ++i) {
        if (MailboxResources[i].Address == address && MailboxResources[i].Protection == PAGE_READONLY)
            return READ_REGISTER_ULONG(dvfs->Mailbox[i]);
    }
    return UINT32_MAX;
}

static void WriteMailbox(const void *context, uint32_t address, uint32_t value)
{
    const MALI_MT6789_DVFS *dvfs = context;
    if (address >= MTK_FHCTL_TX && address < MTK_FHCTL_TX + MailboxResources[Tx].Length) {
        WRITE_REGISTER_ULONG((PULONG)((PUCHAR)dvfs->Mailbox[Tx] + address - MTK_FHCTL_TX), value);
    } else if (address == MTK_FHCTL_SET) {
        WRITE_REGISTER_ULONG(dvfs->Mailbox[Set], value);
    } else if (address == MTK_FHCTL_CLEAR) {
        WRITE_REGISTER_ULONG(dvfs->Mailbox[Clear], value);
    }
}

static void StallMailbox(const void *context, uint32_t microseconds)
{
    UNREFERENCED_PARAMETER(context);
    KeStallExecutionProcessor(microseconds);
}

static UINT32 HardwareSubmissions(const MALI_WDDM_ENGINE_STATE *engine)
{
    return (UINT32)ReadAcquire(&engine->HardwareAdmissions);
}

static NTSTATUS TransportStatus(MTK_FHCTL_RESULT result)
{
    switch (result) {
    case MtkFhctlOk: return STATUS_SUCCESS;
    case MtkFhctlBusy: return STATUS_DEVICE_BUSY;
    case MtkFhctlTimeout: return STATUS_IO_TIMEOUT;
    default: return STATUS_IO_DEVICE_ERROR;
    }
}

/* Only the governor prepares requests. The same lock hands the channel
 * from its tag query to the render worker's committed DFS request. */
static bool CanPrepare(MALI_MT6789_DVFS *dvfs, bool discardPrepared)
{
    KIRQL irql;
    KeAcquireSpinLock(&dvfs->Lock, &irql);
    if (discardPrepared)
        dvfs->Prepared.ToRate = 0;
    const bool available = !MaliLoadPowerBlocked((UINT32)ReadAcquire(&dvfs->PowerMode)) && !dvfs->Report.Faulted &&
                           !dvfs->Prepared.ToRate && !dvfs->Committing;
    KeReleaseSpinLock(&dvfs->Lock, irql);
    return available;
}

static ULONG SnapQualifiedOppRate(uint32_t clampedHz, bool allowTable)
{
    const uint32_t capHz = allowTable ? POSTDIV_TABLE_CAP_HZ : POSTDIV_CAP_HZ;
    const uint32_t capUv = allowTable ? MAX_TABLE_RAIL_UV : QUALIFIED_RAIL_UV;
    uint32_t bestHz = 0;
    ULONG bestRate = 0;
    for (UINT i = 0; i < ARRAYSIZE(MtkNominalGpuOpps); ++i) {
        const MTK_GPU_OPP *opp = &MtkNominalGpuOpps[i];
        if (opp->Hz <= capHz && opp->Hz <= clampedHz && opp->Hz > bestHz) {
            const ULONG rate = MtkMfgRateForOpp(opp, capUv, capUv);
            if (rate) {
                bestHz = opp->Hz;
                bestRate = rate;
            }
        }
    }
    if (bestRate)
        return bestRate;
    return MtkNominalMfgRate(QUALIFIED_LOW_HZ, QUALIFIED_RAIL_UV, QUALIFIED_RAIL_UV);
}

/* Return the next single stock OPP strictly above currentHz (<= capHz). */
static uint32_t NextSingleOppAbove(uint32_t currentHz, uint32_t capHz)
{
    uint32_t bestHz = capHz;
    bool found = false;
    for (UINT i = 0; i < ARRAYSIZE(MtkNominalGpuOpps); ++i) {
        const MTK_GPU_OPP *opp = &MtkNominalGpuOpps[i];
        if (opp->Hz > currentHz && opp->Hz <= capHz) {
            if (!found || opp->Hz < bestHz) {
                bestHz = opp->Hz;
                found = true;
            }
        }
    }
    return found ? bestHz : currentHz;
}

static ULONG TargetRate(MTK_WDDM_DEVICE_EXTENSION *adapter, const MALI_MT6789_DVFS *dvfs,
                        ULONG current, MALI_LOAD_DECISION decision)
{
    /* Fast 3-tier stock 850 mV ramp (390 -> 790 -> 990 MHz): jumps straight to
     * 790 MHz on first busy frame and 990 MHz on second frame. Above 990 MHz
     * (opt-in stock MT6789 table only), always climbs strictly 1 OPP per tick. */
    static const uint32_t WideTiersHz[] = { 990000000u, 790000000u, 390000000u };
    const ULONG liveTempDeciC = (ULONG)InterlockedCompareExchange(&adapter->DvfsThermal.LastTempDeciC, 0, 0);
    const bool wide = dvfs->PostdividerWrite != NULL;
    if (!wide) {
        const ULONG low = MtkNominalMfgRate(QUALIFIED_LOW_HZ, QUALIFIED_RAIL_UV, QUALIFIED_RAIL_UV);
        const ULONG high = MtkNominalMfgRate(QUALIFIED_HIGH_HZ, QUALIFIED_RAIL_UV, QUALIFIED_RAIL_UV);
        if (current != low && current != high)
            return 0;
        const uint32_t reqHz = MaliLoadIsDownshift(decision) ? QUALIFIED_LOW_HZ : QUALIFIED_HIGH_HZ;
        const uint32_t clampedHz = MaliControlClampClockHz(&adapter->Control, reqHz, liveTempDeciC);
        return (clampedHz >= QUALIFIED_HIGH_HZ) ? high : low;
    }

    const ULONG low = MtkNominalMfgRate(QUALIFIED_LOW_HZ, QUALIFIED_RAIL_UV, QUALIFIED_RAIL_UV);
    const ULONG highestSafe = MtkNominalMfgRate(WideTiersHz[0], QUALIFIED_RAIL_UV, QUALIFIED_RAIL_UV);
    if (!low || !highestSafe)
        return 0;

    /* Recognize ANY valid stock MT6789 OPP (390..1100 MHz) so downshifts from >990 MHz always work. */
    const MTK_GPU_OPP *curOpp = FindOppByRate(current);
    if (!curOpp)
        return 0;
    const uint32_t currentHz = curOpp->Hz;
    const bool ocEnabled = IsStockTableOcEnabled(adapter);
    const uint32_t capHz = ocEnabled ? POSTDIV_TABLE_CAP_HZ : POSTDIV_CAP_HZ;

    uint32_t targetHz = currentHz;
    if (MaliLoadIsDownshift(decision)) {
        targetHz = (currentHz > POSTDIV_CAP_HZ) ? POSTDIV_CAP_HZ : QUALIFIED_LOW_HZ;
    } else if (decision == MaliLoadRaiseQueue) {
        if (currentHz < POSTDIV_CAP_HZ) {
            targetHz = POSTDIV_CAP_HZ;
        } else if (ocEnabled) {
            targetHz = NextSingleOppAbove(currentHz, capHz);
        } else {
            targetHz = POSTDIV_CAP_HZ;
        }
    } else if (decision != MaliLoadHold) {
        if (currentHz < POSTDIV_CAP_HZ) {
            targetHz = POSTDIV_CAP_HZ;
            for (UINT i = ARRAYSIZE(WideTiersHz); i > 0; --i) {
                if (WideTiersHz[i - 1] > currentHz) {
                    targetHz = WideTiersHz[i - 1];
                    break;
                }
            }
        } else if (ocEnabled) {
            targetHz = NextSingleOppAbove(currentHz, capHz);
        } else {
            targetHz = POSTDIV_CAP_HZ;
        }
    }

    uint32_t clampedHz = (IsDisplayOff(dvfs) && MaliLoadIsDownshift(decision))
        ? targetHz
        : MaliControlClampClockHz(&adapter->Control, targetHz, liveTempDeciC);

    /* Never leap more than 1 stock OPP upward above 990 MHz in a single hop,
     * even when custom MinClockHz > 990 MHz is set: climb smoothly 1 OPP/tick. */
    if (clampedHz > POSTDIV_CAP_HZ && clampedHz > currentHz) {
        const uint32_t stepCap = (currentHz < POSTDIV_CAP_HZ)
            ? POSTDIV_CAP_HZ : NextSingleOppAbove(currentHz, capHz);
        if (clampedHz > stepCap)
            clampedHz = stepCap;
    }

    return SnapQualifiedOppRate(clampedHz, ocEnabled);
}

static bool PrepareHop(MTK_WDDM_DEVICE_EXTENSION *adapter, const MALI_LOAD_REQUEST *load)
{
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    const ULONG rate = ReadMfgRate(adapter);
    const ULONG target = TargetRate(adapter, dvfs, rate, load->Decision);
    MALI_MT6789_HOP hop = {0};
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    bool faulted = false;

    if (target && rate == target) {
        status = STATUS_SUCCESS;
    } else if (target) {
        const MTK_GPU_OPP *curOpp = FindOppByRate(rate);
        const MTK_GPU_OPP *tgtOpp = FindOppByRate(target);
        const ULONG curReqUv = RequiredRailUvForOpp(curOpp);
        const ULONG tgtReqUv = RequiredRailUvForOpp(tgtOpp);
        /* IRONCLAD RULE: voltage must ALWAYS cover max(current, target) BEFORE
         * any frequency hop. Voltage is NEVER lowered before frequency drops. */
        const ULONG neededUv = (curReqUv >= tgtReqUv) ? curReqUv : tgtReqUv;

        RENNSPROJECT_MT6789_GPU_RAILS_QUERY rails;
        NTSTATUS railStatus = InvokeRails(dvfs, &rails, NULL);
        if (railStatus == STATUS_SUCCESS && rails.VgpuSetUv < neededUv) {
            RENNSPROJECT_MT6789_GPU_RAILS_SET setReq = {
                .Magic = RENNSPROJECT_MT6789_GPU_RAILS_SET_MAGIC,
                .Size = sizeof(setReq),
                .TargetUv = neededUv,
                .Status = STATUS_DEVICE_NOT_READY
            };
            railStatus = InvokeRails(dvfs, &rails, &setReq);
        }
        if (railStatus == STATUS_SUCCESS &&
            (rails.VgpuSetUv < neededUv || rails.VsramActiveUv < neededUv)) {
            railStatus = STATUS_DEVICE_NOT_READY;
        }
        if (railStatus == STATUS_SUCCESS) {
            /* The battery callback runs before taking SubmitMutex. The FHCTL
             * exchange uses the same mutex as commit and hardware teardown. */
            status = STATUS_RETRY;
            if (ExTryToAcquireFastMutex(&adapter->Engine.SubmitMutex)) {
                const UINT64 now = KeQueryPerformanceCounter(NULL).QuadPart;
                const UINT64 thermalLimit = MaliLoadIsDownshift(load->Decision) ? UINT64_MAX :
                                            BoostDeadline(adapter, load->PowerMode, now);
                if (!adapter->Engine.StopWorker &&
                    MaliLoadRequestInPowerMode(load, (UINT32)ReadAcquire(&dvfs->PowerMode)) &&
                    rails.SampleQpc && rails.SampleQpc <= now &&
                    now - rails.SampleQpc < dvfs->RailAgeQpc && now < load->ValidUntilQpc &&
                    now < thermalLimit &&
                    ReadMfgRate(adapter) == rate) {
                    const MTK_FHCTL_IO mailbox = {dvfs, ReadMailbox, WriteMailbox, StallMailbox};
                    const uint32_t query[MTK_FHCTL_TX_WORDS] = {MTK_FHCTL_GET_TRANSACTION_ID};
                    uint32_t tag;
                    status = TransportStatus(MtkFhctlExchange(&mailbox, query, &tag));
                    if (NT_SUCCESS(status)) {
                        hop = (MALI_MT6789_HOP){*load, rate, target, tag ^ 1u};
                        hop.Load.ValidUntilQpc = min(load->ValidUntilQpc, rails.SampleQpc + dvfs->RailAgeQpc);
                        hop.Load.ValidUntilQpc = min(hop.Load.ValidUntilQpc, thermalLimit);
                        if ((UINT64)KeQueryPerformanceCounter(NULL).QuadPart >= hop.Load.ValidUntilQpc) {
                            hop.ToRate = 0;
                            status = STATUS_RETRY;
                        }
                    } else {
                        faulted = status != STATUS_DEVICE_BUSY;
                    }
                }
                ExReleaseFastMutex(&adapter->Engine.SubmitMutex);
            }
        } else {
            status = railStatus;
        }
    }

    KIRQL irql;
    KeAcquireSpinLock(&dvfs->Lock, &irql);
    if (hop.ToRate && (adapter->Engine.StopWorker ||
        !MaliLoadRequestInPowerMode(load, (UINT32)ReadAcquire(&dvfs->PowerMode)))) {
        hop.ToRate = 0;
        status = STATUS_RETRY;
    }
    dvfs->Prepared = hop;
    dvfs->Report.SelectedHz = MaliMt6789PllHz(1, rate);
    dvfs->Report.LastStatus = (UINT32)status;
    dvfs->Report.Faulted |= faulted;
    KeReleaseSpinLock(&dvfs->Lock, irql);
    if (hop.ToRate)
        KeSetEvent(&adapter->Engine.WakeWorker, IO_NO_INCREMENT, FALSE);
    return faulted || (target && (rate == target || (dvfs->PostdividerWrite && hop.ToRate)));
}

static VOID ClockWorker(PVOID context)
{
    MTK_WDDM_DEVICE_EXTENSION *adapter = context;
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    const MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    MALI_LOAD_POLICY policy = {0};
    MALI_WDDM_LOAD_DIAG_INFO previous = {0};
    MALI_LOAD_REQUEST wanted = {0};
    UINT32 previousPowerMode = 0;
    bool parked = false;
    PVOID waitObjs[2] = { &dvfs->StopEvent, &dvfs->WakeEvent };

    KeLeaveCriticalRegion();
    for (;;) {
        if (parked) {
            InterlockedExchange(&dvfs->Parked, 1);
            InterlockedIncrement(&dvfs->ParkCount);
        }
        PLARGE_INTEGER timeout = parked ? NULL : &dvfs->Period;
        const NTSTATUS waitStatus = KeWaitForMultipleObjects(
            2, waitObjs, WaitAny, Executive, KernelMode, FALSE, timeout, NULL);
        if (parked) {
            InterlockedExchange(&dvfs->Parked, 0);
            parked = false;
            wanted = (MALI_LOAD_REQUEST){0};
            previous = (MALI_WDDM_LOAD_DIAG_INFO){0};
            policy = (MALI_LOAD_POLICY){0};
        }
        if (waitStatus == STATUS_WAIT_0 || engine->StopWorker)
            break;

        const UINT32 powerMode = (UINT32)ReadAcquire(&dvfs->PowerMode);
        if (MaliLoadPowerBlocked(powerMode)) {
            previousPowerMode = powerMode;
            wanted = (MALI_LOAD_REQUEST){0};
            previous = (MALI_WDDM_LOAD_DIAG_INFO){0};
            policy = (MALI_LOAD_POLICY){0};
            CanPrepare(dvfs, true);
            /* D3 / quiesced / stable power: park at 0 Hz until Resume or Stop. */
            parked = true;
            continue;
        }

        const UINT32 submissions = HardwareSubmissions(engine);
        MALI_WDDM_LOAD_DIAG_INFO sample;
        if (powerMode != previousPowerMode ||
            !NT_SUCCESS(MaliWddmSnapshotLoad(adapter, &sample))) {
            previousPowerMode = powerMode;
            wanted = (MALI_LOAD_REQUEST){0};
            previous = (MALI_WDDM_LOAD_DIAG_INFO){0};
            policy = (MALI_LOAD_POLICY){0};
            CanPrepare(dvfs, true);
            continue;
        }

        if (IsDisplayOff(dvfs)) {
            /* Display OFF (Modern Standby / monitor blank): immediately drive GPU
             * down to QUALIFIED_LOW_HZ (390 MHz) and relax PMIC rails to 850 mV,
             * then park ClockWorker at 0 Hz (infinite wait) until Display ON. */
            policy = (MALI_LOAD_POLICY){0};
            previous = sample;
            const ULONG curRate = ReadMfgRate(adapter);
            const ULONG floorRate = TargetRate(adapter, dvfs, curRate, MaliLoadLowerThermal);
            if (floorRate && curRate && curRate != floorRate) {
                wanted = (MALI_LOAD_REQUEST){
                    .ValidUntilQpc = sample.SampleQpc + 4 * dvfs->FrameQpc,
                    .Epoch = sample.Epoch,
                    .HardwareSubmissions = submissions,
                    .Decision = MaliLoadLowerThermal,
                    .PowerMode = powerMode
                };
                if (CanPrepare(dvfs, true) && PrepareHop(adapter, &wanted))
                    wanted = (MALI_LOAD_REQUEST){0};
            } else {
                wanted = (MALI_LOAD_REQUEST){0};
                if ((ULONG)InterlockedCompareExchange(&dvfs->LastRailUv, 0, 0) > QUALIFIED_RAIL_UV &&
                    CanPrepare(dvfs, false)) {
                    const MTK_GPU_OPP *curOppNow = FindOppByRate(curRate);
                    const ULONG floorUv = curOppNow ? RequiredRailUvForOpp(curOppNow) : QUALIFIED_RAIL_UV;
                    if ((ULONG)InterlockedCompareExchange(&dvfs->LastRailUv, 0, 0) > floorUv) {
                        RENNSPROJECT_MT6789_GPU_RAILS_QUERY q;
                        RENNSPROJECT_MT6789_GPU_RAILS_SET s = {
                            .Magic = RENNSPROJECT_MT6789_GPU_RAILS_SET_MAGIC,
                            .Size = sizeof(s),
                            .TargetUv = floorUv,
                            .Status = STATUS_DEVICE_NOT_READY
                        };
                        (VOID)InvokeRails(dvfs, &q, &s);
                    }
                }
                if (CanPrepare(dvfs, false) || dvfs->Report.Faulted) {
                    const ULONG settledRate = ReadMfgRate(adapter);
                    const ULONG settledFloor = TargetRate(adapter, dvfs, settledRate, MaliLoadLowerThermal);
                    const ULONG settledUv = (ULONG)InterlockedCompareExchange(&dvfs->LastRailUv, 0, 0);
                    const MTK_GPU_OPP *settledOpp = FindOppByRate(settledRate);
                    const ULONG settledFloorUv = settledOpp ? RequiredRailUvForOpp(settledOpp) : QUALIFIED_RAIL_UV;
                    if (dvfs->Report.Faulted || !settledRate || !settledFloor ||
                        (settledRate == settledFloor && settledUv <= settledFloorUv)) {
                        parked = true;
                    }
                }
            }
            continue;
        }

        const bool allowBoost = RefreshThermalGate(adapter, powerMode);
        const MALI_LOAD_DECISION decision = allowBoost ?
            MaliEvaluateLoadForPeriod(&policy, &previous, &sample, dvfs->FrameQpc) : MaliLoadLowerThermal;
        previous = sample;
        if (!allowBoost)
            policy = (MALI_LOAD_POLICY){0};
        MALI_LOAD_DECISION effDecision = decision;
        if (effDecision == MaliLoadHold) {
            const ULONG curRate = ReadMfgRate(adapter);
            const ULONG clampedRate = TargetRate(adapter, dvfs, curRate, MaliLoadHold);
            if (clampedRate && clampedRate != curRate) {
                effDecision = (MaliMt6789PllHz(1, clampedRate) < MaliMt6789PllHz(1, curRate))
                    ? MaliLoadLowerThermal : MaliLoadRaiseQueue;
            }
        }
        if (effDecision != MaliLoadHold) {
            wanted = (MALI_LOAD_REQUEST){
                .ValidUntilQpc = sample.SampleQpc + 4 * dvfs->FrameQpc,
                .Epoch = sample.Epoch,
                .HardwareSubmissions = submissions,
                .Decision = effDecision,
                .PowerMode = powerMode
            };
        }
        const bool valid = MaliLoadRequestCurrent(&wanted, sample.SampleQpc, sample.Epoch,
                                                   (UINT32)ReadAcquire(&dvfs->PowerMode),
                                                   submissions, sample.QueuedHardwareJobs);
        if (CanPrepare(dvfs, !valid || effDecision != MaliLoadHold) && valid &&
            PrepareHop(adapter, &wanted))
            wanted = (MALI_LOAD_REQUEST){0};
        if (!valid)
            wanted = (MALI_LOAD_REQUEST){0};

        /* Post-downshift rail relaxation: ONLY lower PMIC rails AFTER hardware
         * frequency has already settled at a lower OPP and no hop is pending. */
        if ((ULONG)InterlockedCompareExchange(&dvfs->LastRailUv, 0, 0) > QUALIFIED_RAIL_UV &&
            CanPrepare(dvfs, false)) {
            const ULONG curRateNow = ReadMfgRate(adapter);
            const MTK_GPU_OPP *curOppNow = FindOppByRate(curRateNow);
            if (curOppNow) {
                const ULONG curReqUvNow = RequiredRailUvForOpp(curOppNow);
                const ULONG wantRateNow = TargetRate(adapter, dvfs, curRateNow, MaliLoadHold);
                const MTK_GPU_OPP *wantOppNow = FindOppByRate(wantRateNow);
                const ULONG wantReqUvNow = wantOppNow ? RequiredRailUvForOpp(wantOppNow) : curReqUvNow;
                const ULONG floorUv = (curReqUvNow >= wantReqUvNow) ? curReqUvNow : wantReqUvNow;
                if ((ULONG)InterlockedCompareExchange(&dvfs->LastRailUv, 0, 0) > floorUv) {
                    RENNSPROJECT_MT6789_GPU_RAILS_QUERY q;
                    RENNSPROJECT_MT6789_GPU_RAILS_SET s = {
                        .Magic = RENNSPROJECT_MT6789_GPU_RAILS_SET_MAGIC,
                        .Size = sizeof(s),
                        .TargetUv = floorUv,
                        .Status = STATUS_DEVICE_NOT_READY
                    };
                    (VOID)InvokeRails(dvfs, &q, &s);
                }
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS SubmitRate(const MTK_FHCTL_IO *mailbox, ULONG rate, ULONG tag)
{
    const uint32_t request[MTK_FHCTL_TX_WORDS] = {
        [0] = MTK_FHCTL_GENERAL_DFS,
        [1] = MTK_FHCTL_PLL_ID,
        [2] = rate & MTK_MFG_PCW_MASK,
        [3] = (rate & MTK_MFG_POSTDIV_MASK) >> MTK_MFG_POSTDIV_SHIFT,
        [8] = tag,
    };
    return TransportStatus(MtkFhctlSubmit(mailbox, request));
}

static ULONG IntermediateRate(const MALI_MT6789_HOP *hop)
{
    /* MCUPM leaves the divider alone. The intermediate state keeps /4
     * with the /2 endpoint's PCW, in either direction. */
    const ULONG divide = max(hop->FromRate & MTK_MFG_POSTDIV_MASK,
                             hop->ToRate & MTK_MFG_POSTDIV_MASK);
    if (divide == 0 || !((hop->FromRate ^ hop->ToRate) & MTK_MFG_POSTDIV_MASK))
        return 0;
    const ULONG pcw = (hop->FromRate & MTK_MFG_POSTDIV_MASK) == divide ?
                     hop->ToRate : hop->FromRate;
    return divide | (pcw & MTK_MFG_PCW_MASK);
}

static bool MailboxIdle(const MALI_MT6789_DVFS *dvfs)
{
    return !(ReadMailbox(dvfs, MTK_FHCTL_SEND) & MTK_FHCTL_TX_MASK) &&
           !(ReadMailbox(dvfs, MTK_FHCTL_RECEIVE) & MTK_FHCTL_RX_MASK);
}

/* The caller owns SubmitMutex. Require an idle channel and the exact
 * pre-write register, and preserve all fields outside the stock divider. */
static bool WritePostdivider(MTK_WDDM_DEVICE_EXTENSION *adapter, ULONG expected, ULONG target)
{
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    if (!dvfs->PostdividerWrite || ((expected ^ target) & ~MTK_MFG_POSTDIV_MASK) ||
        !MailboxIdle(dvfs) || ReadMfgRate(adapter) != expected)
        return false;
    const ULONG con1 = READ_REGISTER_ULONG(dvfs->PostdividerWrite);
    if ((con1 & MFG_RATE_MASK) != expected)
        return false;
    WRITE_REGISTER_ULONG(dvfs->PostdividerWrite,
                         (con1 & ~MTK_MFG_POSTDIV_MASK) | (target & MTK_MFG_POSTDIV_MASK));
    return true;
}

/* SubmitMutex covers the idle check, one bounded hardware transaction and
 * its readback. The battery and ACPI paths never execute in this section. */
void MaliMt6789DvfsCommitPrepared(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    MALI_WDDM_ENGINE_STATE *engine = &adapter->Engine;
    MALI_MT6789_HOP hop;
    KIRQL irql;
    KeAcquireSpinLock(&dvfs->Lock, &irql);
    hop = dvfs->Prepared;
    if (!hop.ToRate) {
        KeReleaseSpinLock(&dvfs->Lock, irql);
        return;
    }
    dvfs->Committing = true;
    dvfs->Prepared.ToRate = 0;
    KeReleaseSpinLock(&dvfs->Lock, irql);

    NTSTATUS status = STATUS_RETRY;
    ULONG rate = 0;
    bool faulted = false;
    const UINT32 powerMode = (UINT32)ReadAcquire(&dvfs->PowerMode);
    if (!engine->StopWorker && engine->Registers && engine->State == MaliEngineIdle &&
        MaliLoadRequestInPowerMode(&hop.Load, powerMode)) {
        rate = ReadMfgRate(adapter);
        status = STATUS_DEVICE_NOT_READY;
        if (rate == hop.FromRate && MaliWddmClockSlotsIdle(adapter)) {
            const MTK_FHCTL_IO mailbox = {dvfs, ReadMailbox, WriteMailbox, StallMailbox};
            const ULONG intermediate = IntermediateRate(&hop);
            const bool lowers = MaliLoadIsDownshift(hop.Load.Decision);
            const bool dividerFirst = intermediate && lowers;
            bool dividerWritten = false, submitted = false, verified = false;
            /* Serialize admission with the first clock change. A downshift
             * that has changed the divider must finish even if a new job
             * queues during settling. SubmitMutex keeps hardware idle. */
            KeAcquireSpinLock(&engine->QueueLock, &irql);
            status = STATUS_RETRY;
            const UINT64 now = KeQueryPerformanceCounter(NULL).QuadPart;
            if ((lowers || BoostDeadline(adapter, powerMode, now)) &&
                MaliLoadRequestCurrent(&hop.Load, now,
                                       engine->Load.Epoch, powerMode, HardwareSubmissions(engine),
                                       engine->PendingCount + (InterlockedCompareExchange(&engine->NextReady, 0, 0) ? 1u : 0u))) {
                if (dividerFirst) {
                    dividerWritten = WritePostdivider(adapter, hop.FromRate, intermediate);
                } else {
                    status = SubmitRate(&mailbox, hop.ToRate, hop.Tag);
                    submitted = NT_SUCCESS(status);
                }
            }
            KeReleaseSpinLock(&engine->QueueLock, irql);
            if (dividerWritten) {
                KeStallExecutionProcessor(POSTDIV_SETTLE_US);
                status = ReadMfgRate(adapter) == intermediate ?
                         SubmitRate(&mailbox, hop.ToRate, hop.Tag) : STATUS_IO_DEVICE_ERROR;
                submitted = NT_SUCCESS(status);
            }
            if (submitted) {
                uint32_t reply;
                status = TransportStatus(MtkFhctlWait(&mailbox, &reply));
                verified = NT_SUCCESS(status) && reply == hop.Tag;
                rate = verified ? ReadMfgRate(adapter) : 0;
                if (verified && intermediate && !dividerFirst) {
                    if (rate != intermediate ||
                        (UINT64)KeQueryPerformanceCounter(NULL).QuadPart >= hop.Load.ValidUntilQpc ||
                        !WritePostdivider(adapter, intermediate, hop.ToRate)) {
                        status = STATUS_IO_DEVICE_ERROR;
                    } else {
                        KeStallExecutionProcessor(POSTDIV_SETTLE_US);
                        rate = ReadMfgRate(adapter);
                    }
                }
                if (NT_SUCCESS(status) && rate != hop.ToRate)
                    status = STATUS_IO_DEVICE_ERROR;
            }
            if ((dividerWritten || submitted) && !NT_SUCCESS(status)) {
                dvfs->Uncertain = hop;
                dvfs->RequestIssued = submitted;
                dvfs->ReplyVerified = verified;
                InterlockedExchange(&engine->State, MaliEngineResetRequired);
                faulted = true;
            }
        }
    }

    KeAcquireSpinLock(&dvfs->Lock, &irql);
    if (NT_SUCCESS(status)) {
        if (MaliLoadIsDownshift(hop.Load.Decision))
            ++dvfs->Report.Downs;
        else
            ++dvfs->Report.Ups;
    }
    if (rate || faulted)
        dvfs->Report.SelectedHz = faulted ? 0 : MaliMt6789PllHz(1, rate);
    dvfs->Report.LastStatus = (UINT32)status;
    dvfs->Report.Faulted |= faulted;
    dvfs->Committing = false;
    KeReleaseSpinLock(&dvfs->Lock, irql);
}

static ULONG RecoverIntermediateRate(MTK_WDDM_DEVICE_EXTENSION *adapter, ULONG rate,
                                     const MTK_FHCTL_IO *mailbox)
{
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    const ULONG low = MtkNominalMfgRate(QUALIFIED_LOW_HZ, QUALIFIED_RAIL_UV, QUALIFIED_RAIL_UV);
    if (!low || !rate || rate != IntermediateRate(&dvfs->Uncertain) ||
        ((low ^ rate) & MTK_MFG_POSTDIV_MASK) ||
        !adapter->Engine.Registers || !MaliWddmClockSlotsIdle(adapter))
        return 0;

    /* Recover to the /4 floor at a lower PCW. Do not complete a stale
     * boost after the rail sample has expired. Claim a fresh tag when
     * the first divider write took effect without a submitted command. */
    uint32_t tag = dvfs->Uncertain.Tag;
    if (!dvfs->RequestIssued) {
        const uint32_t query[MTK_FHCTL_TX_WORDS] = {MTK_FHCTL_GET_TRANSACTION_ID};
        if (MtkFhctlExchange(mailbox, query, &tag) != MtkFhctlOk)
            return 0;
    }
    if (ReadMfgRate(adapter) != rate || !NT_SUCCESS(SubmitRate(mailbox, low, tag ^ 1u)))
        return 0;

    dvfs->Uncertain.FromRate = rate;
    dvfs->Uncertain.ToRate = low;
    dvfs->Uncertain.Tag = tag ^ 1u;
    dvfs->RequestIssued = true;
    uint32_t reply;
    dvfs->ReplyVerified = MtkFhctlWait(mailbox, &reply) == MtkFhctlOk &&
                          reply == dvfs->Uncertain.Tag;
    return dvfs->ReplyVerified && ReadMfgRate(adapter) == low ? low : 0;
}

/* SubmitMutex also covers timeout recovery. A timed-out command owns any
 * late acknowledgement. A plain doorbell-idle sample cannot prove it ran. */
bool MaliMt6789DvfsClockKnown(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    if (!dvfs->Uncertain.ToRate)
        return true;
    if (!dvfs->ApmixedReadback)
        return false;

    const MTK_FHCTL_IO mailbox = {dvfs, ReadMailbox, WriteMailbox, StallMailbox};
    if (dvfs->RequestIssued && !dvfs->ReplyVerified) {
        uint32_t reply;
        dvfs->ReplyVerified = MtkFhctlTryReceive(&mailbox, &reply) == MtkFhctlOk &&
                              reply == dvfs->Uncertain.Tag;
    }
    if (dvfs->RequestIssued && !dvfs->ReplyVerified)
        return false;
    if (!MailboxIdle(dvfs))
        return false;

    ULONG rate = ReadMfgRate(adapter);
    if ((rate != dvfs->Uncertain.FromRate && rate != dvfs->Uncertain.ToRate) ||
        !TargetRate(adapter, dvfs, rate, MaliLoadLowerIdle))
        rate = RecoverIntermediateRate(adapter, rate, &mailbox);
    if (!rate)
        return false;
    dvfs->Uncertain.ToRate = 0;
    KIRQL irql;
    KeAcquireSpinLock(&dvfs->Lock, &irql);
    dvfs->Report.SelectedHz = MaliMt6789PllHz(1, rate);
    KeReleaseSpinLock(&dvfs->Lock, irql);
    return true;
}

static void SetQuiesced(MALI_MT6789_DVFS *dvfs, bool enabled)
{
    const UINT32 mode = (UINT32)ReadAcquire(&dvfs->PowerMode);
    InterlockedExchange(&dvfs->PowerMode, (LONG)MaliLoadSetPowerFlag(mode, MaliLoadPowerQuiesced, enabled));
}

/* SubmitMutex excludes DFS commit during the power transition. A governor
 * already fetching rails can finish its read but cannot publish a hop. */
bool MaliMt6789DvfsQuiesce(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!MaliMt6789DvfsClockKnown(adapter))
        return false;

    SetQuiesced(&adapter->Dvfs, true);
    (VOID)CanPrepare(&adapter->Dvfs, true);
    KeSetEvent(&adapter->Dvfs.WakeEvent, IO_NO_INCREMENT, FALSE);
    return true;
}

/* Called under SubmitMutex on D0, or before starting the governor. */
void MaliMt6789DvfsResume(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    SetQuiesced(&adapter->Dvfs, false);
    KeSetEvent(&adapter->Dvfs.WakeEvent, IO_NO_INCREMENT, FALSE);
}

void MaliMt6789DvfsSetDisplayHidden(MTK_WDDM_DEVICE_EXTENSION *adapter, BOOLEAN hidden)
{
    if (!adapter)
        return;
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    const LONG next = hidden ? 1L : 0L;
    const LONG prev = InterlockedExchange(&dvfs->VidPnHidden, next);
    if (prev != next)
        KeSetEvent(&dvfs->WakeEvent, IO_NO_INCREMENT, FALSE);
}

/* Called at PASSIVE_LEVEL OUTSIDE SubmitMutex before entering D3. Relaxes PMIC
 * Vgpu/Vsram down to 850 mV ONLY if the current hardware OPP is already safe
 * at 850 mV (honoring voltage-before-frequency). */
void MaliMt6789DvfsRelaxRailForPowerDown(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    if (!dvfs->ApmixedReadback || !dvfs->TopClockReadback || !dvfs->SegmentReadback)
        return;
    if ((ULONG)InterlockedCompareExchange(&dvfs->LastRailUv, 0, 0) <= QUALIFIED_RAIL_UV)
        return;
    const ULONG curRate = ReadMfgRate(adapter);
    const MTK_GPU_OPP *curOpp = FindOppByRate(curRate);
    if (!curOpp || RequiredRailUvForOpp(curOpp) > QUALIFIED_RAIL_UV)
        return;
    RENNSPROJECT_MT6789_GPU_RAILS_QUERY q;
    RENNSPROJECT_MT6789_GPU_RAILS_SET s = {
        .Magic = RENNSPROJECT_MT6789_GPU_RAILS_SET_MAGIC,
        .Size = sizeof(s),
        .TargetUv = QUALIFIED_RAIL_UV,
        .Status = STATUS_DEVICE_NOT_READY
    };
    (VOID)InvokeRails(dvfs, &q, &s);
}

static PVOID MapClockRange(ULONGLONG address, ULONG length, ULONG protection)
{
    PHYSICAL_ADDRESS start = {.QuadPart = address};
    return MmMapIoSpaceEx(start, length, protection | PAGE_NOCACHE);
}

void MaliMt6789DvfsStop(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    if (dvfs->ConsolePowerHandle) {
        PoUnregisterPowerSettingCallback(dvfs->ConsolePowerHandle);
        dvfs->ConsolePowerHandle = NULL;
    }
    if (dvfs->Worker) {
        KeSetEvent(&dvfs->StopEvent, IO_NO_INCREMENT, FALSE);
        ZwWaitForSingleObject(dvfs->Worker, FALSE, NULL);
        ZwClose(dvfs->Worker);
        dvfs->Worker = NULL;
    }
    InterlockedExchange(&dvfs->VidPnHidden, 0);
    InterlockedExchange(&dvfs->ConsoleOff, 0);
    InterlockedExchange(&dvfs->Parked, 0);
    /* The render worker has already joined, or startup failed before a
     * prepared hop could be published. Neither thread can use these maps. */
    for (UINT i = 0; i < ARRAYSIZE(MailboxResources); ++i) {
        if (dvfs->Mailbox[i]) {
            MmUnmapIoSpace(dvfs->Mailbox[i], MailboxResources[i].Length);
            dvfs->Mailbox[i] = NULL;
        }
    }
    if (dvfs->ApmixedReadback) {
        MmUnmapIoSpace(dvfs->ApmixedReadback, adapter->Hardware->Soc->Regions[MTK_REGION_APMIXED].Size);
        dvfs->ApmixedReadback = NULL;
    }
    if (dvfs->TopClockReadback) {
        MmUnmapIoSpace(dvfs->TopClockReadback, sizeof(ULONG));
        dvfs->TopClockReadback = NULL;
    }
    if (dvfs->SegmentReadback) {
        MmUnmapIoSpace(dvfs->SegmentReadback, sizeof(ULONG));
        dvfs->SegmentReadback = NULL;
    }
    if (dvfs->PostdividerWrite) {
        MmUnmapIoSpace(dvfs->PostdividerWrite, MTK_MFG_POSTDIV_BYTES);
        dvfs->PostdividerWrite = NULL;
    }

    KIRQL irql;
    KeAcquireSpinLock(&dvfs->Lock, &irql);
    dvfs->Prepared = (MALI_MT6789_HOP){0};
    dvfs->Report.Armed = 0;
    dvfs->Report.SelectedHz = 0;
    KeReleaseSpinLock(&dvfs->Lock, irql);
}

void MaliMt6789DvfsStart(MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    const MTK_GPU_SOC_DESC *soc = adapter->Hardware->Soc;
    const DXGKRNL_INTERFACE *dxgk = &adapter->DxgkInterface;
    DXGK_DEVICE_INFO info = {0};
    LARGE_INTEGER frequency;
    KeQueryPerformanceCounter(&frequency);
    const D3DDDI_RATIONAL refresh = adapter->PrimaryMode.RefreshRate;
    if (dvfs->Report.Faulted || soc->SocId != MALI_SOC_MT6789 ||
        !refresh.Numerator || !refresh.Denominator || frequency.QuadPart <= 0 ||
        (UINT64)frequency.QuadPart > MAXULONGLONG / refresh.Denominator ||
        !dxgk->DxgkCbGetDeviceInformation ||
        !NT_SUCCESS(dxgk->DxgkCbGetDeviceInformation(dxgk->DeviceHandle, &info)) ||
        info.PhysicalDeviceObject != adapter->PhysicalDeviceObject ||
        !info.TranslatedResourceList || info.TranslatedResourceList->Count != 1)
        return;

    dvfs->FrameQpc = (UINT64)frequency.QuadPart * refresh.Denominator / refresh.Numerator;
    dvfs->RailAgeQpc = (UINT64)frequency.QuadPart / 50u;
    adapter->DvfsThermal.MaxAgeQpc = (UINT64)frequency.QuadPart / 4u;
    dvfs->Period.QuadPart = -(INT64)((10000000ull * refresh.Denominator) / refresh.Numerator);
    if (!dvfs->FrameQpc || dvfs->FrameQpc > MAXULONGLONG / 90u ||
        !dvfs->RailAgeQpc || !adapter->DvfsThermal.MaxAgeQpc || !dvfs->Period.QuadPart)
        return;

    const CM_PARTIAL_RESOURCE_LIST *resources = &info.TranslatedResourceList->List[0].PartialResourceList;
    for (UINT i = 0; i < ARRAYSIZE(MailboxResources); ++i) {
        ULONG matches = 0;
        for (ULONG j = 0; j < resources->Count; ++j) {
            const CM_PARTIAL_RESOURCE_DESCRIPTOR *r = &resources->PartialDescriptors[j];
            const USHORT access = r->Flags & (CM_RESOURCE_MEMORY_READ_ONLY | CM_RESOURCE_MEMORY_WRITE_ONLY);
            if (r->Type == CmResourceTypeMemory && r->u.Memory.Start.QuadPart == MailboxResources[i].Address &&
                r->u.Memory.Length == MailboxResources[i].Length &&
                access == (MailboxResources[i].Protection == PAGE_READONLY ?
                           CM_RESOURCE_MEMORY_READ_ONLY : CM_RESOURCE_MEMORY_READ_WRITE))
                ++matches;
        }
        if (matches != 1)
            goto fail;
        dvfs->Mailbox[i] = MapClockRange(MailboxResources[i].Address, MailboxResources[i].Length,
                                         MailboxResources[i].Protection);
        if (!dvfs->Mailbox[i])
            goto fail;
    }

    dvfs->ApmixedReadback = MapClockRange(soc->Regions[MTK_REGION_APMIXED].Base,
                                          soc->Regions[MTK_REGION_APMIXED].Size, PAGE_READONLY);
    dvfs->TopClockReadback = MapClockRange(soc->Regions[MTK_REGION_TOPCKGEN].Base + TOP_CFG4_OFFSET,
                                          sizeof(ULONG), PAGE_READONLY);
    dvfs->SegmentReadback = MapClockRange(MTK_FHCTL_SEGMENT_FUSE, sizeof(ULONG), PAGE_READONLY);
    if (!dvfs->ApmixedReadback || !dvfs->TopClockReadback || !dvfs->SegmentReadback)
        goto fail;

    ULONG postdivMatches = 0;
    for (ULONG i = 0; i < resources->Count; ++i) {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *r = &resources->PartialDescriptors[i];
        if (r->Type != CmResourceTypeMemory || r->u.Memory.Start.QuadPart != MTK_MFG_POSTDIV_ADDRESS)
            continue;
        if (++postdivMatches != 1 || r->u.Memory.Length != MTK_MFG_POSTDIV_BYTES ||
            (r->Flags & (CM_RESOURCE_MEMORY_READ_ONLY | CM_RESOURCE_MEMORY_WRITE_ONLY)) ||
            r->ShareDisposition == CmResourceShareShared)
            goto fail;
    }
    if (postdivMatches) {
        if (soc->Regions[MTK_REGION_APMIXED].Base + soc->MfPllConOfs[1] != MTK_MFG_POSTDIV_ADDRESS)
            goto fail;
        dvfs->PostdividerWrite = MapClockRange(MTK_MFG_POSTDIV_ADDRESS, MTK_MFG_POSTDIV_BYTES,
                                               PAGE_READWRITE);
        if (!dvfs->PostdividerWrite)
            goto fail;
    }

    const ULONG rate = ReadMfgRate(adapter);
    if (!TargetRate(adapter, dvfs, rate, MaliLoadLowerIdle))
        goto fail;

    KeInitializeEvent(&dvfs->StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&dvfs->WakeEvent, SynchronizationEvent, FALSE);
    InterlockedExchange(&dvfs->VidPnHidden, 0);
    InterlockedExchange(&dvfs->ConsoleOff, 0);
    InterlockedExchange(&dvfs->Parked, 0);
    InterlockedExchange(&dvfs->ParkCount, 0);
    MaliMt6789DvfsResume(adapter);
    (VOID)PoRegisterPowerSettingCallback(
        NULL,
        &MaliConsoleDisplayStateGuid,
        MaliDvfsConsoleDisplayCallback,
        dvfs,
        &dvfs->ConsolePowerHandle);
    KIRQL irql;
    KeAcquireSpinLock(&dvfs->Lock, &irql);
    adapter->DvfsThermal.BoostDeadline = 0;
    dvfs->Report.Armed = 1;
    dvfs->Report.LastStatus = STATUS_SUCCESS;
    dvfs->Report.SelectedHz = MaliMt6789PllHz(1, rate);
    dvfs->Report.Ups = 0;
    dvfs->Report.Downs = 0;
    InterlockedExchange(&dvfs->LastRailUv, (LONG)QUALIFIED_RAIL_UV);
    KeReleaseSpinLock(&dvfs->Lock, irql);

    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE worker;
    if (NT_SUCCESS(PsCreateSystemThread(&worker, SYNCHRONIZE, &attributes,
                                        NULL, NULL, ClockWorker, adapter))) {
        dvfs->Worker = worker;
        return;
    }

fail:
    MaliMt6789DvfsStop(adapter);
    KeAcquireSpinLock(&dvfs->Lock, &irql);
    dvfs->Report.LastStatus = (UINT32)STATUS_DEVICE_NOT_READY;
    KeReleaseSpinLock(&dvfs->Lock, irql);
}

NTSTATUS MaliMt6789DvfsQuery(MTK_WDDM_DEVICE_EXTENSION *adapter, MALI_WDDM_DVFS_DIAG_INFO *info)
{
    MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    KIRQL irql;
    KeAcquireSpinLock(&dvfs->Lock, &irql);
    const MALI_WDDM_DVFS_DIAG_INFO report = dvfs->Report;
    KeReleaseSpinLock(&dvfs->Lock, irql);
    info->Armed = report.Armed;
    info->Faulted = report.Faulted;
    info->LastStatus = report.LastStatus;
    info->SelectedHz = adapter->Engine.Registers ? report.SelectedHz : 0;
    info->Ups = report.Ups;
    info->Downs = report.Downs;
    return STATUS_SUCCESS;
}

UINT32 MaliMt6789DvfsGetLiveHz(const MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter || !adapter->Engine.Registers)
        return 0;
    const MALI_MT6789_DVFS *dvfs = &adapter->Dvfs;
    if (dvfs->ApmixedReadback && adapter->Hardware && adapter->Hardware->Soc) {
        const MTK_GPU_SOC_DESC *soc = adapter->Hardware->Soc;
        const ULONG con0 = READ_REGISTER_ULONG((PULONG)(dvfs->ApmixedReadback + soc->MfPllConOfs[0]));
        const ULONG con1 = READ_REGISTER_ULONG((PULONG)(dvfs->ApmixedReadback + soc->MfPllConOfs[1]));
        const UINT32 hz = MaliMt6789PllHz(con0, con1);
        if (hz)
            return hz;
    }
    return dvfs->Report.SelectedHz;
}

ULONG MaliMt6789DvfsGetLiveTempDeciC(const MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter)
        return 0;
    const LONG deciC = InterlockedCompareExchange((volatile LONG *)&adapter->DvfsThermal.LastTempDeciC, 0, 0);
    return deciC > 0 ? (ULONG)deciC : 0u;
}

ULONG MaliMt6789DvfsGetLiveRailMv(const MTK_WDDM_DEVICE_EXTENSION *adapter)
{
    if (!adapter)
        return 850u;
    const LONG uv = InterlockedCompareExchange((volatile LONG *)&adapter->Dvfs.LastRailUv, 0, 0);
    if (uv >= (LONG)QUALIFIED_RAIL_UV && uv <= (LONG)MAX_TABLE_RAIL_UV)
        return (ULONG)(uv / 1000L);
    return 850u;
}
