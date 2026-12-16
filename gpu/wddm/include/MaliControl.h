/*
 * MaliControl.h - Modular Adrenalin-style Control & Telemetry SDK + KMD
 *                 Control Plane for MT6789 ARM Mali-G57 MC2 WDDM Driver.
 *
 * SPDX-License-Identifier: MIT
 *
 * Dual-mode single-header module (place in `gpu/wddm/include/MaliControl.h`):
 *
 *   [A] Kernel-Mode Driver (WDDM Miniport):
 *       - In ONE kernel .c file (e.g. PresentCopy.c or MaliControl.c):
 *           #define MALI_CONTROL_IMPLEMENTATION
 *           #include "MaliControl.h"
 *       - Hooks:
 *           1) Add `MALI_CONTROL_STATE Control;` to your device extension.
 *           2) StartDevice:  MaliControlInitialize(&ctx->Control);
 *           3) MaliWddmEscape:
 *                NTSTATUS s = MaliControlHandleEscape(&ctx->Control,
 *                    args->pPrivateDriverData, args->PrivateDriverDataSize);
 *                if (s != STATUS_NOT_SUPPORTED) return s;
 *           4) Mt6789Dvfs.c (before committing next OPP):
 *                targetHz = MaliControlClampClockHz(&adapter->Control,
 *                    targetHz, liveTempDeciC);
 *
 *   [B] User-Mode Control Center App / DLL (C, C++, C#/WinUI3 via P/Invoke):
 *       - Pure Win32 (dynamically loads gdi32.dll D3DKMT*, zero WDK needed).
 *       - In ONE user-mode .c/.cpp file (or a DLL wrapper with
 *         `#define MALI_CTRL_API __declspec(dllexport)`):
 *           #define MALI_CONTROL_CLIENT_IMPLEMENTATION
 *           #include "MaliControl.h"
 *       - Optionally `#include "MaliCapture.h"` before `MaliControl.h` (or keep
 *         both in `gpu/wddm/include/`) to enable built-in Native GPU Recording
 *         control (`MaliCtrlCaptureStart/AcquireFrame/ReleaseFrame/Stop`).
 */

#ifndef MALI_CONTROL_H
#define MALI_CONTROL_H

#include <stdint.h>

#ifndef MALI_CTRL_API
#define MALI_CTRL_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Shared Kernel / User-Mode Control Plane ABI
 * ========================================================================= */

#define MALI_CTRL_ABI_VERSION          1u

/* Escape magics for Adrenalin-style control plane */
#define MALI_CTRL_MAGIC_CAPS           0x4D435430u /* 'MCT0' */
#define MALI_CTRL_MAGIC_GET_TUNING     0x4D435431u /* 'MCT1' */
#define MALI_CTRL_MAGIC_SET_TUNING     0x4D435432u /* 'MCT2' */
#define MALI_CTRL_MAGIC_RESET_TUNING   0x4D435433u /* 'MCT3' */

/* MT6789 (Helio G99) safe hardware OPP bounds (from MtkClockData.h) */
#define MALI_CTRL_HW_MIN_HZ            390000000u  /* 390 MHz idle OPP */
#define MALI_CTRL_HW_MAX_SAFE_HZ       990000000u  /* 990 MHz @ 850 mV nominal boot max */
#define MALI_CTRL_HW_MAX_TABLE_HZ      1100000000u /* 1100 MHz @ 900 mV stock table max (opt-in) */
#define MALI_CTRL_HW_TEMP_MIN_DECIC    600u        /* 60.0 C minimum thermal ceiling */
#define MALI_CTRL_HW_TEMP_MAX_DECIC    950u        /* 95.0 C hard safety cap */
#define MALI_CTRL_HW_TEMP_DEFAULT_DC   850u        /* 85.0 C default throttle ceiling */
#define MALI_CTRL_OC_THERMAL_CAP_DC    780u        /* 78.0 C automatic >990 MHz fallback ceiling */

/* Tuning Flags bitmask */
#define MALI_CTRL_FLAG_OC_ENABLE       (1u << 0)   /* Explicit opt-in for stock OPPs > 990 MHz */

/* Performance profiles (AMD Adrenalin-style presets) */
typedef enum _MALI_CTRL_PROFILE {
    MaliCtrlProfileAuto        = 0, /* Stock dynamic DVFS (390 - 990 MHz) */
    MaliCtrlProfilePowerSave   = 1, /* Cap 545 MHz, lower thermal ceiling (75 C) */
    MaliCtrlProfileBalanced    = 2, /* 390 - 857 MHz, thermal ceiling 82 C */
    MaliCtrlProfilePerformance = 3, /* Min 700 MHz - Max 990 MHz, thermal ceiling 90 C */
    MaliCtrlProfileCustom      = 4, /* User-defined MinClockHz / MaxClockHz / Temp */
} MALI_CTRL_PROFILE;

/* Display scaling preference */
typedef enum _MALI_CTRL_SCALING_PREF {
    MaliCtrlScalingDefault     = 0, /* Defer to Windows VidPN setting */
    MaliCtrlScalingAspectFit   = 1, /* Preserve aspect ratio (letterbox/pillarbox) */
    MaliCtrlScalingStretch     = 2, /* Full-panel stretch */
    MaliCtrlScalingCentered    = 3, /* 1:1 unscaled centered */
} MALI_CTRL_SCALING_PREF;

/* Feature capability flags reported by KMD */
#define MALI_CTRL_CAP_DVFS_TUNING      (1u << 0)
#define MALI_CTRL_CAP_THERMAL_LIMIT    (1u << 1)
#define MALI_CTRL_CAP_NATIVE_CAPTURE   (1u << 2)
#define MALI_CTRL_CAP_CAPTURE_NV12     (1u << 3)
#define MALI_CTRL_CAP_SCALING_PREF     (1u << 4)
#define MALI_CTRL_CAP_STOCK_1100_OPTIN (1u << 5)

typedef struct _MALI_CTRL_CAPS_ESCAPE {
    uint32_t Magic;              /* MALI_CTRL_MAGIC_CAPS */
    uint32_t Version;            /* MALI_CTRL_ABI_VERSION */
    uint32_t Capabilities;       /* Bitmask of MALI_CTRL_CAP_* */
    uint32_t HwMinClockHz;
    uint32_t HwMaxClockHz;
    uint32_t HwMinTempDeciC;
    uint32_t HwMaxTempDeciC;
    uint32_t Reserved;
} MALI_CTRL_CAPS_ESCAPE;

typedef struct _MALI_CTRL_TUNING_CONFIG {
    uint32_t Profile;            /* MALI_CTRL_PROFILE */
    uint32_t MinClockHz;         /* Clamped to [HwMinClockHz, MaxClockHz] */
    uint32_t MaxClockHz;         /* Clamped to [MinClockHz, HwMaxClockHz] */
    uint32_t ThermalLimitDeciC;  /* Clamped to [600, 950] (60.0 C - 95.0 C) */
    uint32_t ScalingPref;        /* MALI_CTRL_SCALING_PREF */
    uint32_t Flags;              /* Reserved for future toggles (e.g. boost) */
} MALI_CTRL_TUNING_CONFIG;

typedef struct _MALI_CTRL_TUNING_ESCAPE {
    uint32_t Magic;              /* GET / SET / RESET_TUNING */
    uint32_t Version;            /* MALI_CTRL_ABI_VERSION */
    uint32_t OutStatus;          /* 0 = OK */
    uint32_t Reserved;
    MALI_CTRL_TUNING_CONFIG Config;
} MALI_CTRL_TUNING_ESCAPE;

/* =========================================================================
 * Kernel-Mode Control Plane (WDDM Miniport)
 * ========================================================================= */
#ifdef _KERNEL_MODE

#if !defined(_NTIFS_) && !defined(_WDMDDK_)
#include <ntifs.h>
#endif

typedef struct _MALI_CONTROL_STATE {
    KSPIN_LOCK Lock;
    BOOLEAN Initialized;
    BOOLEAN CaptureAvailable;
    BOOLEAN CaptureNv12Available;
    UCHAR Reserved;
    MALI_CTRL_TUNING_CONFIG Tuning;
} MALI_CONTROL_STATE;

VOID MaliControlInitialize(MALI_CONTROL_STATE *State,
                           BOOLEAN CaptureAvailable,
                           BOOLEAN CaptureNv12Available);

/* Call inside MaliWddmEscape(). Returns STATUS_NOT_SUPPORTED if not ours. */
NTSTATUS MaliControlHandleEscape(MALI_CONTROL_STATE *State,
                                 PVOID PrivateData,
                                 UINT32 PrivateDataSize);

/* Snapshot current tuning safely at any IRQL <= DISPATCH_LEVEL. */
VOID MaliControlGetTuning(MALI_CONTROL_STATE *State, MALI_CTRL_TUNING_CONFIG *OutConfig);

/* Apply user profile + thermal ceiling safely inside Mt6789Dvfs.c.
 * Always enforces hardware safety floor/ceiling regardless of user request. */
UINT32 MaliControlClampClockHz(MALI_CONTROL_STATE *State,
                               UINT32 RequestedHz,
                               ULONG LiveTempDeciC);

#ifdef MALI_CONTROL_IMPLEMENTATION

static VOID MaliCtrlApplyPresetDefaults(MALI_CTRL_PROFILE Profile, MALI_CTRL_TUNING_CONFIG *Cfg)
{
    Cfg->Profile = (UINT32)Profile;
    switch (Profile) {
    case MaliCtrlProfilePowerSave:
        Cfg->MinClockHz = MALI_CTRL_HW_MIN_HZ;
        Cfg->MaxClockHz = 545000000u;
        Cfg->ThermalLimitDeciC = 750u;
        break;
    case MaliCtrlProfileBalanced:
        Cfg->MinClockHz = MALI_CTRL_HW_MIN_HZ;
        Cfg->MaxClockHz = 857000000u;
        Cfg->ThermalLimitDeciC = 820u;
        break;
    case MaliCtrlProfilePerformance:
        Cfg->MinClockHz = 700000000u;
        Cfg->MaxClockHz = MALI_CTRL_HW_MAX_SAFE_HZ;
        Cfg->ThermalLimitDeciC = 900u;
        break;
    case MaliCtrlProfileAuto:
    default:
        Cfg->Profile = (UINT32)MaliCtrlProfileAuto;
        Cfg->MinClockHz = MALI_CTRL_HW_MIN_HZ;
        Cfg->MaxClockHz = MALI_CTRL_HW_MAX_SAFE_HZ;
        Cfg->ThermalLimitDeciC = MALI_CTRL_HW_TEMP_DEFAULT_DC;
        break;
    }
}

static VOID MaliCtrlSanitizeConfig(MALI_CTRL_TUNING_CONFIG *Cfg)
{
    if (Cfg->Profile > (UINT32)MaliCtrlProfileCustom)
        Cfg->Profile = (UINT32)MaliCtrlProfileAuto;

    if (Cfg->Profile != (UINT32)MaliCtrlProfileCustom) {
        const UINT32 scaling = Cfg->ScalingPref;
        const UINT32 flags = Cfg->Flags & ~MALI_CTRL_FLAG_OC_ENABLE;
        MaliCtrlApplyPresetDefaults((MALI_CTRL_PROFILE)Cfg->Profile, Cfg);
        Cfg->ScalingPref = scaling;
        Cfg->Flags = flags;
    } else {
        const UINT32 maxAllowed = (Cfg->Flags & MALI_CTRL_FLAG_OC_ENABLE)
            ? MALI_CTRL_HW_MAX_TABLE_HZ : MALI_CTRL_HW_MAX_SAFE_HZ;
        if (Cfg->MinClockHz < MALI_CTRL_HW_MIN_HZ)
            Cfg->MinClockHz = MALI_CTRL_HW_MIN_HZ;
        if (Cfg->MinClockHz > maxAllowed)
            Cfg->MinClockHz = maxAllowed;
        if (Cfg->MaxClockHz < Cfg->MinClockHz)
            Cfg->MaxClockHz = Cfg->MinClockHz;
        if (Cfg->MaxClockHz > maxAllowed)
            Cfg->MaxClockHz = maxAllowed;
        if (Cfg->ThermalLimitDeciC < MALI_CTRL_HW_TEMP_MIN_DECIC)
            Cfg->ThermalLimitDeciC = MALI_CTRL_HW_TEMP_MIN_DECIC;
        if (Cfg->ThermalLimitDeciC > MALI_CTRL_HW_TEMP_MAX_DECIC)
            Cfg->ThermalLimitDeciC = MALI_CTRL_HW_TEMP_MAX_DECIC;
    }

    if (Cfg->ScalingPref > (UINT32)MaliCtrlScalingCentered)
        Cfg->ScalingPref = (UINT32)MaliCtrlScalingDefault;
}

VOID MaliControlInitialize(MALI_CONTROL_STATE *State,
                           BOOLEAN CaptureAvailable,
                           BOOLEAN CaptureNv12Available)
{
    if (!State)
        return;
    RtlZeroMemory(State, sizeof(*State));
    KeInitializeSpinLock(&State->Lock);
    State->CaptureAvailable = CaptureAvailable;
    State->CaptureNv12Available = CaptureNv12Available;
    MaliCtrlApplyPresetDefaults(MaliCtrlProfileAuto, &State->Tuning);
    State->Tuning.ScalingPref = (UINT32)MaliCtrlScalingDefault;
    State->Initialized = TRUE;
}

VOID MaliControlGetTuning(MALI_CONTROL_STATE *State, MALI_CTRL_TUNING_CONFIG *OutConfig)
{
    if (!State || !OutConfig || !State->Initialized)
        return;
    KIRQL oldIrql;
    KeAcquireSpinLock(&State->Lock, &oldIrql);
    *OutConfig = State->Tuning;
    KeReleaseSpinLock(&State->Lock, oldIrql);
}

UINT32 MaliControlClampClockHz(MALI_CONTROL_STATE *State,
                               UINT32 RequestedHz,
                               ULONG LiveTempDeciC)
{
    if (!State || !State->Initialized)
        return RequestedHz;

    MALI_CTRL_TUNING_CONFIG cfg;
    MaliControlGetTuning(State, &cfg);

    UINT32 hz = RequestedHz;
    if (hz < cfg.MinClockHz)
        hz = cfg.MinClockHz;
    if (hz > cfg.MaxClockHz)
        hz = cfg.MaxClockHz;

    /* Automatically step back to safe 990 MHz @ 850 mV when die reaches 78.0 C */
    if (hz > MALI_CTRL_HW_MAX_SAFE_HZ && LiveTempDeciC && LiveTempDeciC >= MALI_CTRL_OC_THERMAL_CAP_DC) {
        hz = MALI_CTRL_HW_MAX_SAFE_HZ;
    }

    /* Enforce user thermal ceiling (step down smoothly when above ceiling) */
    if (LiveTempDeciC && LiveTempDeciC >= cfg.ThermalLimitDeciC) {
        const ULONG over = LiveTempDeciC - cfg.ThermalLimitDeciC;
        if (over >= 50u) {
            hz = MALI_CTRL_HW_MIN_HZ;
        } else if (hz > 596000000u) {
            hz = 596000000u;
        }
    }
    return hz;
}

NTSTATUS MaliControlHandleEscape(MALI_CONTROL_STATE *State,
                                 PVOID PrivateData,
                                 UINT32 PrivateDataSize)
{
    if (!State || !State->Initialized || !PrivateData || PrivateDataSize < sizeof(UINT32) * 2u)
        return STATUS_NOT_SUPPORTED;

    const UINT32 magic = *(const UINT32 *)PrivateData;

    if (magic == MALI_CTRL_MAGIC_CAPS && PrivateDataSize == sizeof(MALI_CTRL_CAPS_ESCAPE)) {
        MALI_CTRL_CAPS_ESCAPE *out = (MALI_CTRL_CAPS_ESCAPE *)PrivateData;
        if (out->Version != MALI_CTRL_ABI_VERSION)
            return STATUS_INVALID_PARAMETER;
        UINT32 caps = MALI_CTRL_CAP_DVFS_TUNING | MALI_CTRL_CAP_THERMAL_LIMIT |
                      MALI_CTRL_CAP_SCALING_PREF | MALI_CTRL_CAP_STOCK_1100_OPTIN;
        if (State->CaptureAvailable)
            caps |= MALI_CTRL_CAP_NATIVE_CAPTURE;
        if (State->CaptureNv12Available)
            caps |= MALI_CTRL_CAP_CAPTURE_NV12;
        out->Capabilities = caps;
        out->HwMinClockHz = MALI_CTRL_HW_MIN_HZ;
        out->HwMaxClockHz = MALI_CTRL_HW_MAX_SAFE_HZ;
        out->HwMinTempDeciC = MALI_CTRL_HW_TEMP_MIN_DECIC;
        out->HwMaxTempDeciC = MALI_CTRL_HW_TEMP_MAX_DECIC;
        out->Reserved = 0u;
        return STATUS_SUCCESS;
    }

    if (PrivateDataSize == sizeof(MALI_CTRL_TUNING_ESCAPE) &&
        (magic == MALI_CTRL_MAGIC_GET_TUNING ||
         magic == MALI_CTRL_MAGIC_SET_TUNING ||
         magic == MALI_CTRL_MAGIC_RESET_TUNING)) {
        MALI_CTRL_TUNING_ESCAPE *esc = (MALI_CTRL_TUNING_ESCAPE *)PrivateData;
        if (esc->Version != MALI_CTRL_ABI_VERSION)
            return STATUS_INVALID_PARAMETER;

        KIRQL oldIrql;
        KeAcquireSpinLock(&State->Lock, &oldIrql);
        if (magic == MALI_CTRL_MAGIC_SET_TUNING) {
            MALI_CTRL_TUNING_CONFIG next = esc->Config;
            MaliCtrlSanitizeConfig(&next);
            State->Tuning = next;
        } else if (magic == MALI_CTRL_MAGIC_RESET_TUNING) {
            MaliCtrlApplyPresetDefaults(MaliCtrlProfileAuto, &State->Tuning);
            State->Tuning.ScalingPref = (UINT32)MaliCtrlScalingDefault;
            State->Tuning.Flags = 0u;
        }
        esc->Config = State->Tuning;
        esc->OutStatus = 0u;
        KeReleaseSpinLock(&State->Lock, oldIrql);
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_SUPPORTED;
}

#endif /* MALI_CONTROL_IMPLEMENTATION */

/* =========================================================================
 * User-Mode Control Center SDK (Adrenalin-like UI / CLI / DLL Backend)
 * ========================================================================= */
#else /* !_KERNEL_MODE */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string.h>

/* Include MaliCapture.h ABI automatically if available in include path */
#if defined(__has_include)
#  if __has_include("MaliCapture.h")
#    include "MaliCapture.h"
#  endif
#endif

typedef struct _MALI_CTRL_SESSION MALI_CTRL_SESSION;

typedef struct _MALI_CTRL_HARDWARE_INFO {
    uint32_t GpuId;
    uint32_t ShaderCores;
    uint32_t L2Slices;
    uint32_t L2SliceKiB;
    uint32_t Capabilities;       /* MALI_CTRL_CAP_* (0 if KMD control plane not hooked yet) */
    uint32_t HwMinClockHz;
    uint32_t HwMaxClockHz;
    uint64_t MaxMemBandwidthBps;
    float    TempWarnC;
    float    TempMaxC;
    wchar_t  GpuArchitecture[32];
    wchar_t  BiosVersion[32];
} MALI_CTRL_HARDWARE_INFO;

typedef struct _MALI_CTRL_TELEMETRY {
    /* Live clocks & rails */
    uint32_t GpuClockMHz;
    uint32_t GpuSelectedMHz;
    uint32_t GpuMaxClockMHz;
    uint32_t VoltageMv;
    uint32_t VoltageMaxMv;
    uint32_t MemClockMHz;
    uint32_t MemMaxClockMHz;
    float    DieTempC;

    /* Live utilization (computed from delta BusyQpc / SampleQpc across calls) */
    float    GpuUtilizationPct;
    uint32_t QueuedHardwareJobs;

    /* DVFS & engine counters */
    uint32_t DvfsArmed;
    uint32_t DvfsUps;
    uint32_t DvfsDowns;
    uint32_t JobsCompleted;
    uint32_t JobsFaulted;
    uint32_t Resets;

    /* Display & compositor counters */
    uint32_t PresentOk;
    uint32_t VsyncCount;
    uint64_t CompositorCompleted;
} MALI_CTRL_TELEMETRY;

/* Core session lifecycle */
MALI_CTRL_API MALI_CTRL_SESSION *MaliCtrlOpen(void);
MALI_CTRL_API void MaliCtrlClose(MALI_CTRL_SESSION *Session);

/* Hardware info & live telemetry (works even on stock unmodified driver!) */
MALI_CTRL_API int MaliCtrlQueryHardwareInfo(MALI_CTRL_SESSION *Session,
                                            MALI_CTRL_HARDWARE_INFO *OutInfo);
MALI_CTRL_API int MaliCtrlQueryTelemetry(MALI_CTRL_SESSION *Session,
                                         MALI_CTRL_TELEMETRY *OutTelemetry);

/* Adrenalin-style tuning control (requires MaliControlHandleEscape hooked in KMD) */
MALI_CTRL_API int MaliCtrlGetTuning(MALI_CTRL_SESSION *Session,
                                    MALI_CTRL_TUNING_CONFIG *OutConfig);
MALI_CTRL_API int MaliCtrlSetTuning(MALI_CTRL_SESSION *Session,
                                    const MALI_CTRL_TUNING_CONFIG *Config,
                                    MALI_CTRL_TUNING_CONFIG *OutApplied);
MALI_CTRL_API int MaliCtrlResetTuning(MALI_CTRL_SESSION *Session,
                                      MALI_CTRL_TUNING_CONFIG *OutApplied);

#ifdef MALI_CAPTURE_H
/* Built-in Native GPU Recording Control (wraps MaliCapture.h ring buffer + Event) */
typedef struct _MALI_CTRL_CAPTURED_FRAME {
    const void *Data;            /* Pointer to pixel data inside pinned ring slot */
    uint32_t    SlotIndex;
    uint32_t    Width;
    uint32_t    Height;
    uint32_t    Pitch;
    uint32_t    PixelFormat;     /* MALI_CAPTURE_FMT_* */
    uint32_t    UvOffset;        /* Non-zero for NV12 */
    uint64_t    FrameSeq;
    uint64_t    QpcTimestamp;
} MALI_CTRL_CAPTURED_FRAME;

MALI_CTRL_API int MaliCtrlCaptureStart(MALI_CTRL_SESSION *Session,
                                       uint32_t DstWidth,
                                       uint32_t DstHeight,
                                       uint32_t TargetFps,
                                       uint32_t SlotCount,
                                       uint32_t Flags);
MALI_CTRL_API int MaliCtrlCaptureAcquireFrame(MALI_CTRL_SESSION *Session,
                                              uint32_t TimeoutMs,
                                              MALI_CTRL_CAPTURED_FRAME *OutFrame);
MALI_CTRL_API void MaliCtrlCaptureReleaseFrame(MALI_CTRL_SESSION *Session);
MALI_CTRL_API int MaliCtrlCaptureStop(MALI_CTRL_SESSION *Session);
MALI_CTRL_API int MaliCtrlCaptureQueryStatus(MALI_CTRL_SESSION *Session,
                                             MALI_CAPTURE_STATUS_ESCAPE *OutStatus);
#endif /* MALI_CAPTURE_H */

/* =========================================================================
 * User-Mode SDK Implementation
 * ========================================================================= */
#ifdef MALI_CONTROL_CLIENT_IMPLEMENTATION

/* Minimal D3DKMT ABI (matches gpu/tools/mali_gpu_info.c) */
typedef struct { UINT hAdapter; LUID AdapterLuid; UINT NumOfSources; BOOL bPresentMoveRegionsPreferred; } MALI_KMT_ADAPTERINFO;
typedef struct { UINT NumAdapters; MALI_KMT_ADAPTERINFO Adapters[16]; } MALI_KMT_ENUMADAPTERS;
typedef struct { UINT hAdapter; } MALI_KMT_CLOSEADAPTER;
typedef struct { UINT hAdapter; UINT Type; void *pPrivateDriverData; UINT PrivateDriverDataSize; } MALI_KMT_QAI;
typedef struct { UINT hAdapter, hDevice, Type, Flags; void *pData; UINT Size, hContext; } MALI_KMT_ESC;
typedef struct { UINT NodeOrd, PhysIdx; UINT64 Freq, MaxFreq, MaxFreqOC; UINT Volt, VoltMax, VoltMaxOC; UINT64 Lat; } MALI_KMT_NODE_PERF;
typedef struct { UINT PhysIdx; UINT64 MemF, MaxMemF, MaxMemFOC, MemBw, PcieBw; UINT Fan, Pwr, Temp; BYTE Ov; } MALI_KMT_ADAPTER_PERF;
typedef struct { UINT PhysIdx; UINT64 MaxMemBw, MaxPcieBw; ULONG MaxFan, TempMax, TempWarn; } MALI_KMT_ADAPTER_PERF_CAPS;
typedef struct { UINT PhysIdx; WCHAR BiosVersion[32]; WCHAR GpuArchitecture[32]; } MALI_KMT_GPU_VERSION;

typedef LONG (WINAPI *PFN_MaliKmtEnumAdapters)(MALI_KMT_ENUMADAPTERS *);
typedef LONG (WINAPI *PFN_MaliKmtQai)(MALI_KMT_QAI *);
typedef LONG (WINAPI *PFN_MaliKmtEsc)(MALI_KMT_ESC *);
typedef LONG (WINAPI *PFN_MaliKmtCloseAdapter)(MALI_KMT_CLOSEADAPTER *);

/* Existing WDDM diagnostic escape structs (from mali_wddm_diag.h) */
#define MALI_ESC_MAGIC_DVFS     0x53465644u
#define MALI_ESC_MAGIC_LOAD     0x44414f4cu
#define MALI_ESC_MAGIC_JOB      0x4a444947u
#define MALI_ESC_MAGIC_DISP     0x44535044u
#define MALI_ESC_MAGIC_RENDER   0x524d5744u
#define MALI_ESC_MAGIC_FEATURES 0x4657534du

typedef struct {
    uint32_t Magic, Version;
    uint64_t SampleQpc, QpcFrequency, BusyQpc, QueueSampleQpc, OldestQueuedQpc;
    uint32_t Epoch, QueuedHardwareJobs;
} MALI_ESC_LOAD_DIAG;

typedef struct {
    uint32_t Magic, Version, Armed, Faulted, LastStatus, SelectedHz, Ups, Downs;
} MALI_ESC_DVFS_DIAG;

typedef struct {
    uint32_t Magic, Version;
    uint64_t CompositorCreations, CompositorGraphicsCompleted;
} MALI_ESC_RENDER_DIAG;

struct _MALI_CTRL_SESSION {
    HMODULE                 Gdi32;
    PFN_MaliKmtQai          QueryAdapterInfo;
    PFN_MaliKmtEsc          Escape;
    PFN_MaliKmtCloseAdapter CloseAdapter;
    UINT                    AdapterHandle;

    /* Delta state for GPU utilization % */
    uint64_t                PrevSampleQpc;
    uint64_t                PrevBusyQpc;
    uint32_t                PrevEpoch;

#ifdef MALI_CAPTURE_H
    void                   *RingBase;
    uint64_t                RingTotalBytes;
    HANDLE                  FrameEvent;
    int                     CaptureActive;
#endif
};

static uint32_t MaliCtrlPopCount32(uint32_t v)
{
    uint32_t c = 0;
    while (v) { c += v & 1u; v >>= 1; }
    return c;
}

static LONG MaliCtrlEscapeRaw(MALI_CTRL_SESSION *S, void *Buf, uint32_t Size)
{
    MALI_KMT_ESC esc;
    memset(&esc, 0, sizeof(esc));
    esc.hAdapter = S->AdapterHandle;
    esc.pData = Buf;
    esc.Size = Size;
    return S->Escape(&esc);
}

MALI_CTRL_API MALI_CTRL_SESSION *MaliCtrlOpen(void)
{
    HMODULE gdi = GetModuleHandleA("gdi32.dll");
    if (!gdi) gdi = LoadLibraryA("gdi32.dll");
    if (!gdi) return NULL;

    PFN_MaliKmtEnumAdapters pEnum = (PFN_MaliKmtEnumAdapters)GetProcAddress(gdi, "D3DKMTEnumAdapters");
    PFN_MaliKmtQai pQai = (PFN_MaliKmtQai)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
    PFN_MaliKmtEsc pEsc = (PFN_MaliKmtEsc)GetProcAddress(gdi, "D3DKMTEscape");
    PFN_MaliKmtCloseAdapter pClose = (PFN_MaliKmtCloseAdapter)GetProcAddress(gdi, "D3DKMTCloseAdapter");
    if (!pEnum || !pQai || !pEsc || !pClose)
        return NULL;

    MALI_KMT_ENUMADAPTERS ea;
    memset(&ea, 0, sizeof(ea));
    if (pEnum(&ea) != 0)
        return NULL;

    UINT foundAdapter = 0;
    for (UINT i = 0; i < ea.NumAdapters; ++i) {
        UINT h = ea.Adapters[i].hAdapter;
        uint32_t feat[22];
        memset(feat, 0, sizeof(feat));
        feat[0] = MALI_ESC_MAGIC_FEATURES;
        feat[1] = 1u;
        MALI_KMT_ESC e = { h, 0, 0, 0, feat, (UINT)sizeof(feat), 0 };
        if (pEsc(&e) == 0 && !foundAdapter) {
            foundAdapter = h;
        } else {
            MALI_KMT_CLOSEADAPTER c = { h };
            pClose(&c);
        }
    }

    if (!foundAdapter)
        return NULL;

    MALI_CTRL_SESSION *s = (MALI_CTRL_SESSION *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    if (!s) {
        MALI_KMT_CLOSEADAPTER c = { foundAdapter };
        pClose(&c);
        return NULL;
    }

    s->Gdi32 = gdi;
    s->QueryAdapterInfo = pQai;
    s->Escape = pEsc;
    s->CloseAdapter = pClose;
    s->AdapterHandle = foundAdapter;
    return s;
}

MALI_CTRL_API void MaliCtrlClose(MALI_CTRL_SESSION *Session)
{
    if (!Session) return;
#ifdef MALI_CAPTURE_H
    if (Session->CaptureActive)
        MaliCtrlCaptureStop(Session);
#endif
    if (Session->AdapterHandle && Session->CloseAdapter) {
        MALI_KMT_CLOSEADAPTER c = { Session->AdapterHandle };
        Session->CloseAdapter(&c);
    }
    HeapFree(GetProcessHeap(), 0, Session);
}

MALI_CTRL_API int MaliCtrlQueryHardwareInfo(MALI_CTRL_SESSION *Session,
                                            MALI_CTRL_HARDWARE_INFO *OutInfo)
{
    if (!Session || !OutInfo) return 0;
    memset(OutInfo, 0, sizeof(*OutInfo));

    uint32_t feat[22];
    memset(feat, 0, sizeof(feat));
    feat[0] = MALI_ESC_MAGIC_FEATURES;
    feat[1] = 1u;
    if (MaliCtrlEscapeRaw(Session, feat, (uint32_t)sizeof(feat)) == 0) {
        OutInfo->GpuId = feat[2];
        const uint32_t l2Feat = feat[3];
        OutInfo->ShaderCores = MaliCtrlPopCount32(feat[16]);
        OutInfo->L2Slices = MaliCtrlPopCount32(feat[18]);
        OutInfo->L2SliceKiB = (1u << ((l2Feat >> 16) & 0xFFu)) / 1024u;
    }

    MALI_KMT_ADAPTER_PERF_CAPS ac;
    memset(&ac, 0, sizeof(ac));
    MALI_KMT_QAI qCaps = { Session->AdapterHandle, 63u, &ac, (UINT)sizeof(ac) };
    if (Session->QueryAdapterInfo(&qCaps) == 0) {
        OutInfo->MaxMemBandwidthBps = ac.MaxMemBw;
        OutInfo->TempWarnC = ac.TempWarn / 10.0f;
        OutInfo->TempMaxC = ac.TempMax / 10.0f;
    }

    MALI_KMT_GPU_VERSION gv;
    memset(&gv, 0, sizeof(gv));
    MALI_KMT_QAI qVer = { Session->AdapterHandle, 64u, &gv, (UINT)sizeof(gv) };
    if (Session->QueryAdapterInfo(&qVer) == 0) {
        memcpy(OutInfo->GpuArchitecture, gv.GpuArchitecture, sizeof(OutInfo->GpuArchitecture));
        memcpy(OutInfo->BiosVersion, gv.BiosVersion, sizeof(OutInfo->BiosVersion));
    }

    MALI_CTRL_CAPS_ESCAPE caps;
    memset(&caps, 0, sizeof(caps));
    caps.Magic = MALI_CTRL_MAGIC_CAPS;
    caps.Version = MALI_CTRL_ABI_VERSION;
    if (MaliCtrlEscapeRaw(Session, &caps, (uint32_t)sizeof(caps)) == 0) {
        OutInfo->Capabilities = caps.Capabilities;
        OutInfo->HwMinClockHz = caps.HwMinClockHz;
        OutInfo->HwMaxClockHz = caps.HwMaxClockHz;
    } else {
        OutInfo->HwMinClockHz = MALI_CTRL_HW_MIN_HZ;
        OutInfo->HwMaxClockHz = MALI_CTRL_HW_MAX_SAFE_HZ;
    }
    return 1;
}

MALI_CTRL_API int MaliCtrlQueryTelemetry(MALI_CTRL_SESSION *Session,
                                         MALI_CTRL_TELEMETRY *OutTelemetry)
{
    if (!Session || !OutTelemetry) return 0;
    memset(OutTelemetry, 0, sizeof(*OutTelemetry));

    MALI_KMT_NODE_PERF np;
    memset(&np, 0, sizeof(np));
    MALI_KMT_QAI q1 = { Session->AdapterHandle, 61u, &np, (UINT)sizeof(np) };
    if (Session->QueryAdapterInfo(&q1) == 0) {
        OutTelemetry->GpuClockMHz = (uint32_t)(np.Freq / 1000000ULL);
        OutTelemetry->GpuMaxClockMHz = (uint32_t)(np.MaxFreq / 1000000ULL);
        OutTelemetry->VoltageMv = np.Volt;
        OutTelemetry->VoltageMaxMv = np.VoltMax;
    }

    MALI_KMT_ADAPTER_PERF ap;
    memset(&ap, 0, sizeof(ap));
    MALI_KMT_QAI q2 = { Session->AdapterHandle, 62u, &ap, (UINT)sizeof(ap) };
    if (Session->QueryAdapterInfo(&q2) == 0) {
        OutTelemetry->MemClockMHz = (uint32_t)(ap.MemF / 1000000ULL);
        OutTelemetry->MemMaxClockMHz = (uint32_t)(ap.MaxMemF / 1000000ULL);
        OutTelemetry->DieTempC = ap.Temp / 10.0f;
    }

    MALI_ESC_DVFS_DIAG dv;
    memset(&dv, 0, sizeof(dv));
    dv.Magic = MALI_ESC_MAGIC_DVFS;
    dv.Version = 1u;
    if (MaliCtrlEscapeRaw(Session, &dv, (uint32_t)sizeof(dv)) == 0) {
        OutTelemetry->DvfsArmed = dv.Armed;
        OutTelemetry->GpuSelectedMHz = dv.SelectedHz / 1000000u;
        OutTelemetry->DvfsUps = dv.Ups;
        OutTelemetry->DvfsDowns = dv.Downs;
    }

    MALI_ESC_LOAD_DIAG ld;
    memset(&ld, 0, sizeof(ld));
    ld.Magic = MALI_ESC_MAGIC_LOAD;
    ld.Version = 1u;
    if (MaliCtrlEscapeRaw(Session, &ld, (uint32_t)sizeof(ld)) == 0) {
        OutTelemetry->QueuedHardwareJobs = ld.QueuedHardwareJobs;
        if (Session->PrevSampleQpc && ld.Epoch == Session->PrevEpoch &&
            ld.SampleQpc > Session->PrevSampleQpc && ld.BusyQpc >= Session->PrevBusyQpc) {
            const double dt = (double)(ld.SampleQpc - Session->PrevSampleQpc);
            const double db = (double)(ld.BusyQpc - Session->PrevBusyQpc);
            float pct = (float)((db * 100.0) / dt);
            if (pct < 0.0f) pct = 0.0f;
            if (pct > 100.0f) pct = 100.0f;
            OutTelemetry->GpuUtilizationPct = pct;
        }
        Session->PrevSampleQpc = ld.SampleQpc;
        Session->PrevBusyQpc = ld.BusyQpc;
        Session->PrevEpoch = ld.Epoch;
    }

    uint32_t jb[24];
    memset(jb, 0, sizeof(jb));
    jb[0] = MALI_ESC_MAGIC_JOB;
    jb[1] = 1u;
    if (MaliCtrlEscapeRaw(Session, jb, (uint32_t)sizeof(jb)) == 0) {
        OutTelemetry->JobsCompleted = jb[3];
        OutTelemetry->JobsFaulted = jb[4];
        OutTelemetry->Resets = jb[6];
    }

    uint32_t dd[68];
    memset(dd, 0, sizeof(dd));
    dd[0] = MALI_ESC_MAGIC_DISP;
    dd[1] = 1u;
    if (MaliCtrlEscapeRaw(Session, dd, 272u) == 0) {
        OutTelemetry->PresentOk = dd[5];
        OutTelemetry->VsyncCount = dd[20];
    }

    MALI_ESC_RENDER_DIAG rd;
    memset(&rd, 0, sizeof(rd));
    rd.Magic = MALI_ESC_MAGIC_RENDER;
    rd.Version = 1u;
    if (MaliCtrlEscapeRaw(Session, &rd, (uint32_t)sizeof(rd)) == 0) {
        OutTelemetry->CompositorCompleted = rd.CompositorGraphicsCompleted;
    }
    return 1;
}

MALI_CTRL_API int MaliCtrlGetTuning(MALI_CTRL_SESSION *Session,
                                    MALI_CTRL_TUNING_CONFIG *OutConfig)
{
    if (!Session || !OutConfig) return 0;
    MALI_CTRL_TUNING_ESCAPE esc;
    memset(&esc, 0, sizeof(esc));
    esc.Magic = MALI_CTRL_MAGIC_GET_TUNING;
    esc.Version = MALI_CTRL_ABI_VERSION;
    if (MaliCtrlEscapeRaw(Session, &esc, (uint32_t)sizeof(esc)) != 0)
        return 0;
    *OutConfig = esc.Config;
    return 1;
}

MALI_CTRL_API int MaliCtrlSetTuning(MALI_CTRL_SESSION *Session,
                                    const MALI_CTRL_TUNING_CONFIG *Config,
                                    MALI_CTRL_TUNING_CONFIG *OutApplied)
{
    if (!Session || !Config) return 0;
    MALI_CTRL_TUNING_ESCAPE esc;
    memset(&esc, 0, sizeof(esc));
    esc.Magic = MALI_CTRL_MAGIC_SET_TUNING;
    esc.Version = MALI_CTRL_ABI_VERSION;
    esc.Config = *Config;
    if (MaliCtrlEscapeRaw(Session, &esc, (uint32_t)sizeof(esc)) != 0)
        return 0;
    if (OutApplied) *OutApplied = esc.Config;
    return 1;
}

MALI_CTRL_API int MaliCtrlResetTuning(MALI_CTRL_SESSION *Session,
                                      MALI_CTRL_TUNING_CONFIG *OutApplied)
{
    if (!Session) return 0;
    MALI_CTRL_TUNING_ESCAPE esc;
    memset(&esc, 0, sizeof(esc));
    esc.Magic = MALI_CTRL_MAGIC_RESET_TUNING;
    esc.Version = MALI_CTRL_ABI_VERSION;
    if (MaliCtrlEscapeRaw(Session, &esc, (uint32_t)sizeof(esc)) != 0)
        return 0;
    if (OutApplied) *OutApplied = esc.Config;
    return 1;
}

#ifdef MALI_CAPTURE_H
static uint32_t MaliCtrlAlignPage(uint32_t v)
{
    return (v + 4095u) & ~4095u;
}

MALI_CTRL_API int MaliCtrlCaptureStart(MALI_CTRL_SESSION *Session,
                                       uint32_t DstWidth,
                                       uint32_t DstHeight,
                                       uint32_t TargetFps,
                                       uint32_t SlotCount,
                                       uint32_t Flags)
{
    if (!Session || Session->CaptureActive || !DstWidth || !DstHeight)
        return 0;
    if (SlotCount < MALI_CAPTURE_MIN_SLOTS || SlotCount > MALI_CAPTURE_MAX_SLOTS)
        SlotCount = 4u;

    const int isNv12 = (Flags & MALI_CAPTURE_FLAG_NV12) != 0;
    const uint32_t pitch = isNv12 ? DstWidth : (DstWidth * 4u);
    const uint32_t frameBytes = isNv12 ? (pitch * DstHeight + pitch * (DstHeight / 2u))
                                       : (pitch * DstHeight);
    const uint32_t slotStride = MaliCtrlAlignPage(frameBytes);
    if (!slotStride || slotStride > MALI_CAPTURE_MAX_SLOT_BYTES)
        return 0;

    const uint64_t totalBytes = 4096ULL + (uint64_t)SlotCount * slotStride;
    void *ring = VirtualAlloc(NULL, (SIZE_T)totalBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!ring)
        return 0;
    memset(ring, 0, (SIZE_T)totalBytes);

    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!ev) {
        VirtualFree(ring, 0, MEM_RELEASE);
        return 0;
    }

    uint32_t effFlags = Flags;
    if (!(effFlags & MALI_CAPTURE_FLAG_ROT_OVERRIDE)) {
        typedef BOOL (WINAPI *PFN_EnumDispW)(LPCWSTR, DWORD, DEVMODEW *);
        HMODULE u32 = GetModuleHandleA("user32.dll");
        if (!u32) u32 = LoadLibraryA("user32.dll");
        PFN_EnumDispW pEnumDisp = u32 ? (PFN_EnumDispW)GetProcAddress(u32, "EnumDisplaySettingsW") : NULL;
        if (pEnumDisp) {
            DEVMODEW dm;
            memset(&dm, 0, sizeof(dm));
            dm.dmSize = (WORD)sizeof(dm);
            if (pEnumDisp(NULL, ENUM_CURRENT_SETTINGS, &dm) &&
                (dm.dmFields & DM_DISPLAYORIENTATION)) {
                const uint32_t rot = (uint32_t)(dm.dmDisplayOrientation & 3u);
                if (rot != 0u) {
                    effFlags |= MALI_CAPTURE_FLAG_ROT_OVERRIDE | (rot << MALI_CAPTURE_FLAG_ROT_SHIFT);
                }
            }
        }
    }

    MALI_CAPTURE_START_ESCAPE req;
    memset(&req, 0, sizeof(req));
    req.Magic = MALI_CAPTURE_MAGIC_START;
    req.Version = MALI_CAPTURE_ABI_VERSION;
    req.RingUserAddress = (uint64_t)(uintptr_t)ring;
    req.RingTotalBytes = totalBytes;
    req.FrameEventHandle = (uint64_t)(uintptr_t)ev;
    req.SlotCount = SlotCount;
    req.SlotStrideBytes = slotStride;
    req.DstWidth = DstWidth;
    req.DstHeight = DstHeight;
    req.DstPitch = pitch;
    req.TargetFps = TargetFps;
    req.Flags = effFlags;

    if (MaliCtrlEscapeRaw(Session, &req, (uint32_t)sizeof(req)) != 0 || req.OutStatus != 0) {
        CloseHandle(ev);
        VirtualFree(ring, 0, MEM_RELEASE);
        return 0;
    }

    Session->RingBase = ring;
    Session->RingTotalBytes = totalBytes;
    Session->FrameEvent = ev;
    Session->CaptureActive = 1;
    return 1;
}

MALI_CTRL_API int MaliCtrlCaptureAcquireFrame(MALI_CTRL_SESSION *Session,
                                              uint32_t TimeoutMs,
                                              MALI_CTRL_CAPTURED_FRAME *OutFrame)
{
    if (!Session || !Session->CaptureActive || !Session->RingBase || !OutFrame)
        return 0;

    MALI_CAPTURE_RING_HEADER *hdr = (MALI_CAPTURE_RING_HEADER *)Session->RingBase;
    if (hdr->WriteIndex == hdr->ReadIndex) {
        if (!Session->FrameEvent || WaitForSingleObject(Session->FrameEvent, TimeoutMs) != WAIT_OBJECT_0)
            return 0;
        if (hdr->WriteIndex == hdr->ReadIndex)
            return 0;
    }

    MemoryBarrier();
    const uint32_t idx = hdr->ReadIndex % hdr->SlotCount;
    const MALI_CAPTURE_SLOT_META *m = &hdr->Slots[idx];
    OutFrame->Data = (const uint8_t *)Session->RingBase + 4096u + (size_t)idx * hdr->SlotStrideBytes;
    OutFrame->SlotIndex = idx;
    OutFrame->Width = m->Width;
    OutFrame->Height = m->Height;
    OutFrame->Pitch = m->Pitch;
    OutFrame->PixelFormat = m->PixelFormat;
    OutFrame->UvOffset = m->UvOffset;
    OutFrame->FrameSeq = m->FrameSeq;
    OutFrame->QpcTimestamp = m->QpcTimestamp;
    return 1;
}

MALI_CTRL_API void MaliCtrlCaptureReleaseFrame(MALI_CTRL_SESSION *Session)
{
    if (!Session || !Session->CaptureActive || !Session->RingBase)
        return;
    MALI_CAPTURE_RING_HEADER *hdr = (MALI_CAPTURE_RING_HEADER *)Session->RingBase;
    MemoryBarrier();
    InterlockedIncrement((volatile LONG *)&hdr->ReadIndex);
}

MALI_CTRL_API int MaliCtrlCaptureStop(MALI_CTRL_SESSION *Session)
{
    if (!Session || !Session->CaptureActive)
        return 0;

    MALI_CAPTURE_STOP_ESCAPE req;
    memset(&req, 0, sizeof(req));
    req.Magic = MALI_CAPTURE_MAGIC_STOP;
    req.Version = MALI_CTRL_ABI_VERSION;
    MaliCtrlEscapeRaw(Session, &req, (uint32_t)sizeof(req));

    if (Session->FrameEvent) {
        CloseHandle(Session->FrameEvent);
        Session->FrameEvent = NULL;
    }
    if (Session->RingBase) {
        VirtualFree(Session->RingBase, 0, MEM_RELEASE);
        Session->RingBase = NULL;
        Session->RingTotalBytes = 0;
    }
    Session->CaptureActive = 0;
    return 1;
}

MALI_CTRL_API int MaliCtrlCaptureQueryStatus(MALI_CTRL_SESSION *Session,
                                             MALI_CAPTURE_STATUS_ESCAPE *OutStatus)
{
    if (!Session || !OutStatus) return 0;
    memset(OutStatus, 0, sizeof(*OutStatus));
    OutStatus->Magic = MALI_CAPTURE_MAGIC_STATUS;
    OutStatus->Version = MALI_CTRL_ABI_VERSION;
    return MaliCtrlEscapeRaw(Session, OutStatus, (uint32_t)sizeof(*OutStatus)) == 0 ? 1 : 0;
}
#endif /* MALI_CAPTURE_H */

#endif /* MALI_CONTROL_CLIENT_IMPLEMENTATION */
#endif /* !_KERNEL_MODE */

#ifdef __cplusplus
}
#endif

#endif /* MALI_CONTROL_H */