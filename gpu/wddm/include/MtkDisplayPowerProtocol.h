/* SPDX-License-Identifier: MIT
 * Generic Display Power & Backlight Kernel Interface (V1 ABI) for MT6789/Mali WDDM.
 * Binary-compatible with any modular display-power provider exposing the standard
 * device-interface and query-interface GUIDs below.
 */
#ifndef MTK_DISPLAY_POWER_PROTOCOL_H_
#define MTK_DISPLAY_POWER_PROTOCOL_H_

#include <ntddk.h>
#include <wdm.h>
#include <stdint.h>

#define MTK_DISP_PWR_PROTOCOL_VERSION  1U

/* Device Interface GUID: {D15B1301-6789-4A7C-9E32-53414E49000B} */
#define MTK_DISP_DEVINTERFACE_GUID_INIT \
  { 0xD15B1301U, 0x6789U, 0x4A7CU, { 0x9EU, 0x32U, 0x53U, 0x41U, 0x4EU, 0x49U, 0x00U, 0x0BU } }

/* Query Interface GUID: {D15B1301-6789-4B7D-A133-53414E49000B} */
#define MTK_DISP_QUERY_INTERFACE_GUID_INIT \
  { 0xD15B1301U, 0x6789U, 0x4B7DU, { 0xA1U, 0x33U, 0x53U, 0x41U, 0x4EU, 0x49U, 0x00U, 0x0BU } }

typedef enum _MTK_DISP_POWER_STATE {
  MTK_DISP_POWER_OFF = 0U,
  MTK_DISP_POWER_ON  = 1U,
  MTK_DISP_POWER_DIM = 2U
} MTK_DISP_POWER_STATE;

typedef enum _MTK_DISP_CALLER_TAG {
  MTK_DISP_CALLER_UNKNOWN      = 0U,
  MTK_DISP_CALLER_MALI_WDDM    = 1U,
  MTK_DISP_CALLER_WIN_CONSOLE  = 2U,
  MTK_DISP_CALLER_POWER_BUTTON = 3U,
  MTK_DISP_CALLER_USER_IOCTL   = 4U,
  MTK_DISP_CALLER_SAFETY_EXIT  = 5U
} MTK_DISP_CALLER_TAG;

#define MTK_DISP_FLAG_NONE              0x00000000U
#define MTK_DISP_FLAG_FORCE_REAPPLY     0x00000001U
#define MTK_DISP_FLAG_SKIP_GPU_CALLBACK 0x00000002U

typedef struct _MTK_DISP_PWR_STATE {
  uint32_t Version;
  uint32_t Size;
  uint32_t PowerState;
  uint32_t BrightnessPermille;
  uint32_t EffectiveDutyRaw;
  uint32_t PeriodRaw;
  uint32_t ClkDivRaw;
  uint32_t BootEn;
  uint32_t BootCon0;
  uint32_t BootCon1;
  uint32_t LastEn;
  uint32_t LastCon0;
  uint32_t LastCon1;
  uint32_t PwmInitialized;
  uint32_t PwmFault;
  uint32_t PwmTransitions;
  uint32_t LastCallerTag;
  int32_t  LastTransitionStatus;
  uint32_t ConsoleCallbackRegistered;
  uint32_t ConsoleDisplayState;
  uint32_t ConsoleEventCount;
  uint32_t FollowConsoleDisplayState;
  uint32_t PowerButtonLocalToggleFallback;
  uint32_t DimPercent;
  uint32_t MinDutyRaw;
  uint32_t GpuClientConnected;
  uint32_t GpuClientFlags;
  uint32_t GpuPreCallbackCount;
  uint32_t GpuPostCallbackCount;
  uint32_t GpuPowerBtnNotifyCount;
  uint32_t GpuConsoleNotifyCount;
  uint32_t VhfStarted;
  uint32_t PmicBridgeConnected;
  uint32_t PmicPollOkCount;
  uint32_t PmicPollErrCount;
  uint32_t KeypadPollCount;
  uint16_t LastPmicTopStatus;
  uint16_t LastKeypadMem1;
  uint8_t  PowerHeld;
  uint8_t  VolUpHeld;
  uint8_t  VolDownHeld;
  uint8_t  Reserved0;
  uint32_t PowerReleaseCount;
  uint32_t VolUpPressCount;
  uint32_t VolDownPressCount;
  uint32_t HidReportErrorCount;
} MTK_DISP_PWR_STATE;

typedef NTSTATUS (*PFN_MTK_GPU_PRE_STATE_CHANGE)(PVOID, uint32_t, uint32_t, uint32_t);
typedef VOID (*PFN_MTK_GPU_POST_STATE_CHANGE)(PVOID, uint32_t, uint32_t, uint32_t, NTSTATUS);
typedef VOID (*PFN_MTK_GPU_POWER_BUTTON_EVENT)(PVOID, uint32_t, uint32_t);
typedef VOID (*PFN_MTK_GPU_CONSOLE_DISPLAY_STATE)(PVOID, uint32_t);

typedef struct _MTK_DISP_GPU_CALLBACKS {
  uint32_t Size;
  uint32_t Version;
  uint32_t Flags;
  uint32_t Reserved;
  PVOID    ClientContext;
  PFN_MTK_GPU_PRE_STATE_CHANGE      OnPreDisplayStateChange;
  PFN_MTK_GPU_POST_STATE_CHANGE     OnPostDisplayStateChange;
  PFN_MTK_GPU_POWER_BUTTON_EVENT    OnPowerButtonEvent;
  PFN_MTK_GPU_CONSOLE_DISPLAY_STATE OnConsoleDisplayState;
} MTK_DISP_GPU_CALLBACKS;

typedef NTSTATUS (*PFN_MTK_DISP_SET_POWER)(PVOID, uint32_t, uint32_t, uint32_t);
typedef NTSTATUS (*PFN_MTK_DISP_SET_BRIGHTNESS)(PVOID, uint32_t, uint32_t, uint32_t);
typedef NTSTATUS (*PFN_MTK_DISP_GET_STATE)(PVOID, MTK_DISP_PWR_STATE *);
typedef NTSTATUS (*PFN_MTK_DISP_REGISTER_GPU_CLIENT)(PVOID, const MTK_DISP_GPU_CALLBACKS *, uint64_t *);
typedef NTSTATUS (*PFN_MTK_DISP_UNREGISTER_GPU_CLIENT)(PVOID, uint64_t);

typedef struct _MTK_DISPLAY_POWER_INTERFACE_V1 {
  INTERFACE                            Header;
  PFN_MTK_DISP_SET_POWER               SetDisplayPower;
  PFN_MTK_DISP_SET_BRIGHTNESS          SetBrightness;
  PFN_MTK_DISP_GET_STATE               GetState;
  PFN_MTK_DISP_REGISTER_GPU_CLIENT     RegisterGpuClient;
  PFN_MTK_DISP_UNREGISTER_GPU_CLIENT   UnregisterGpuClient;
} MTK_DISPLAY_POWER_INTERFACE_V1;

#endif
