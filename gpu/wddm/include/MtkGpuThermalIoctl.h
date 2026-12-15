/* SPDX-License-Identifier: MIT */
#ifndef MTK_GPU_THERMAL_IOCTL_H
#define MTK_GPU_THERMAL_IOCTL_H

#define MTK_GPU_THERMAL_READ       CTL_CODE(FILE_DEVICE_UNKNOWN, 0x883, METHOD_BUFFERED, FILE_READ_ACCESS)
#define MTK_GPU_THERMAL_READ_TIMED CTL_CODE(FILE_DEVICE_UNKNOWN, 0x884, METHOD_BUFFERED, FILE_READ_ACCESS)
#define MTK_GPU_THERMAL_CALLBACK   L"\\Callback\\MtkGpuThermalSample"
/* Legacy board thermal provider callback (compatible ABI v2). */
#define MTK_GPU_THERMAL_CALLBACK_COMPAT L"\\Callback\\P13GpuThermalSample"

typedef enum {
    MtkGpuThermalValid,
    MtkGpuThermalNoFirmware,
    MtkGpuThermalGateClosed,
    MtkGpuThermalNotSampling
} MTK_GPU_THERMAL_STATUS;

typedef struct {
    ULONG Size;
    ULONG Version;
    ULONG Status;
    ULONG Gate;
    ULONG Golden;
    ULONG Clock;
    ULONG Monitor;
    ULONG Calibration1;
    ULONG Calibration2;
    ULONG Raw1;
    ULONG Raw2;
    LONG MilliC1;
    LONG MilliC2;
} MTK_GPU_THERMAL_SAMPLE;

typedef struct {
    MTK_GPU_THERMAL_SAMPLE Sensor;
    ULONG Reserved;
    /* QPC immediately before the first raw conversion read. Zero on failure. */
    ULONGLONG SampleQpc;
} MTK_GPU_THERMAL_TIMED_SAMPLE;

#endif
