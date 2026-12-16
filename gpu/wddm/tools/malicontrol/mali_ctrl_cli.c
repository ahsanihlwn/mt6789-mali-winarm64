/*
 * mali_ctrl_cli.c - Live verification CLI for MaliControl.h + MaliCapture.h
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MALI_CONTROL_CLIENT_IMPLEMENTATION
#include "MaliCapture.h"
#include "MaliControl.h"

static const char *ProfileName(uint32_t p)
{
    switch (p) {
    case MaliCtrlProfileAuto:        return "Auto";
    case MaliCtrlProfilePowerSave:   return "PowerSave";
    case MaliCtrlProfileBalanced:    return "Balanced";
    case MaliCtrlProfilePerformance: return "Performance";
    case MaliCtrlProfileCustom:      return "Custom";
    default:                         return "Unknown";
    }
}

static int SaveBgraBmp(const char *path, const uint8_t *data, uint32_t w, uint32_t h,
                       uint32_t pitch, int rgbSwap)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    const uint32_t rowBytes = w * 4u;
    const uint32_t imgBytes = rowBytes * h;
    uint8_t hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    const uint32_t fileSize = 54u + imgBytes;
    memcpy(hdr + 2, &fileSize, 4);
    const uint32_t off = 54u;
    memcpy(hdr + 10, &off, 4);
    const uint32_t biSize = 40u;
    memcpy(hdr + 14, &biSize, 4);
    memcpy(hdr + 18, &w, 4);
    const int32_t negH = -(int32_t)h; /* top-down DIB */
    memcpy(hdr + 22, &negH, 4);
    const uint16_t planes = 1u, bpp = 32u;
    memcpy(hdr + 26, &planes, 2);
    memcpy(hdr + 28, &bpp, 2);
    memcpy(hdr + 34, &imgBytes, 4);
    fwrite(hdr, 1, sizeof(hdr), f);
    uint8_t *line = rgbSwap ? (uint8_t *)malloc(rowBytes) : NULL;
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *src = data + (size_t)y * pitch;
        if (rgbSwap && line) {
            for (uint32_t x = 0; x < w; ++x) {
                line[x * 4 + 0] = src[x * 4 + 2];
                line[x * 4 + 1] = src[x * 4 + 1];
                line[x * 4 + 2] = src[x * 4 + 0];
                line[x * 4 + 3] = src[x * 4 + 3];
            }
            fwrite(line, 1, rowBytes, f);
        } else {
            fwrite(src, 1, rowBytes, f);
        }
    }
    if (line) free(line);
    fclose(f);
    return 1;
}

static void PrintTuning(const char *prefix, const MALI_CTRL_TUNING_CONFIG *c)
{
    printf("%sProfile=%s(%u) Min=%uMHz Max=%uMHz Thermal=%.1fC Scaling=%u Flags=0x%x\n",
           prefix, ProfileName(c->Profile), c->Profile,
           c->MinClockHz / 1000000u, c->MaxClockHz / 1000000u,
           c->ThermalLimitDeciC / 10.0, c->ScalingPref, c->Flags);
}

int main(int argc, char **argv)
{
    const char *cmd = (argc >= 2) ? argv[1] : "info";
    MALI_CTRL_SESSION *s = MaliCtrlOpen();
    if (!s) {
        fprintf(stderr, "ERROR: MaliCtrlOpen failed (adapter not found)\n");
        return 1;
    }

    int rc = 0;
    if (strcmp(cmd, "info") == 0) {
        MALI_CTRL_HARDWARE_INFO info;
        if (!MaliCtrlQueryHardwareInfo(s, &info)) {
            fprintf(stderr, "ERROR: MaliCtrlQueryHardwareInfo failed\n");
            rc = 2;
        } else {
            printf("GpuId=0x%08X Cores=%u L2=%ux%uKiB Caps=0x%02X ClockRange=%u..%uMHz TempWarn=%.1fC TempMax=%.1fC\n",
                   info.GpuId, info.ShaderCores, info.L2Slices, info.L2SliceKiB,
                   info.Capabilities, info.HwMinClockHz / 1000000u, info.HwMaxClockHz / 1000000u,
                   info.TempWarnC, info.TempMaxC);
            printf("CapsDetail: DVFS=%u THERMAL=%u CAPTURE=%u NV12=%u SCALING=%u OC1100=%u\n",
                   !!(info.Capabilities & MALI_CTRL_CAP_DVFS_TUNING),
                   !!(info.Capabilities & MALI_CTRL_CAP_THERMAL_LIMIT),
                   !!(info.Capabilities & MALI_CTRL_CAP_NATIVE_CAPTURE),
                   !!(info.Capabilities & MALI_CTRL_CAP_CAPTURE_NV12),
                   !!(info.Capabilities & MALI_CTRL_CAP_SCALING_PREF),
                   !!(info.Capabilities & MALI_CTRL_CAP_STOCK_1100_OPTIN));
            MALI_CTRL_TUNING_CONFIG cfg;
            if (MaliCtrlGetTuning(s, &cfg))
                PrintTuning("CurrentTuning: ", &cfg);
            else
                printf("CurrentTuning: UNSUPPORTED\n");
        }
    } else if (strcmp(cmd, "telemetry") == 0) {
        MALI_CTRL_TELEMETRY t1, t2;
        MaliCtrlQueryTelemetry(s, &t1);
        Sleep(500);
        if (!MaliCtrlQueryTelemetry(s, &t2)) {
            fprintf(stderr, "ERROR: MaliCtrlQueryTelemetry failed\n");
            rc = 2;
        } else {
            printf("Clk=%uMHz(sel=%uMHz max=%uMHz) V=%umV Mem=%uMHz Temp=%.1fC Util=%.1f%% Q=%u Jobs=%u Faults=%u Resets=%u Pres=%u VSync=%u\n",
                   t2.GpuClockMHz, t2.GpuSelectedMHz, t2.GpuMaxClockMHz,
                   t2.VoltageMv, t2.MemClockMHz, t2.DieTempC,
                   t2.GpuUtilizationPct, t2.QueuedHardwareJobs,
                   t2.JobsCompleted, t2.JobsFaulted, t2.Resets,
                   t2.PresentOk, t2.VsyncCount);
        }
    } else if (strcmp(cmd, "get") == 0) {
        MALI_CTRL_TUNING_CONFIG cfg;
        if (MaliCtrlGetTuning(s, &cfg)) PrintTuning("", &cfg);
        else { fprintf(stderr, "ERROR: MaliCtrlGetTuning failed\n"); rc = 2; }
    } else if (strcmp(cmd, "reset") == 0) {
        MALI_CTRL_TUNING_CONFIG applied;
        if (MaliCtrlResetTuning(s, &applied)) PrintTuning("Reset: ", &applied);
        else { fprintf(stderr, "ERROR: MaliCtrlResetTuning failed\n"); rc = 2; }
    } else if (strcmp(cmd, "set") == 0 && argc >= 3) {
        MALI_CTRL_TUNING_CONFIG req = {0}, applied = {0};
        if (strcmp(argv[2], "auto") == 0) req.Profile = MaliCtrlProfileAuto;
        else if (strcmp(argv[2], "powersave") == 0) req.Profile = MaliCtrlProfilePowerSave;
        else if (strcmp(argv[2], "balanced") == 0) req.Profile = MaliCtrlProfileBalanced;
        else if (strcmp(argv[2], "performance") == 0) req.Profile = MaliCtrlProfilePerformance;
        else if (strcmp(argv[2], "custom") == 0) {
            req.Profile = MaliCtrlProfileCustom;
            req.MinClockHz = 390000000u;
            req.MaxClockHz = 990000000u;
            req.ThermalLimitDeciC = 850u;
            req.ScalingPref = 0u;
            req.Flags = 0u;
            int pos = 0;
            for (int i = 3; i < argc; ++i) {
                if (strcmp(argv[i], "--oc") == 0) {
                    req.Flags |= MALI_CTRL_FLAG_OC_ENABLE;
                } else {
                    if (pos == 0) req.MinClockHz = (uint32_t)atoi(argv[i]) * 1000000u;
                    else if (pos == 1) req.MaxClockHz = (uint32_t)atoi(argv[i]) * 1000000u;
                    else if (pos == 2) req.ThermalLimitDeciC = (uint32_t)atoi(argv[i]) * 10u;
                    else if (pos == 3) req.ScalingPref = (uint32_t)atoi(argv[i]);
                    pos++;
                }
            }
        } else {
            fprintf(stderr, "Unknown profile: %s\n", argv[2]);
            rc = 3;
        }
        if (rc == 0) {
            if (MaliCtrlSetTuning(s, &req, &applied)) PrintTuning("Applied: ", &applied);
            else { fprintf(stderr, "ERROR: MaliCtrlSetTuning failed\n"); rc = 2; }
        }
    } else if (strcmp(cmd, "capture") == 0 && argc >= 3) {
        const char *outBmp = argv[2];
        const uint32_t w = (argc >= 4) ? (uint32_t)atoi(argv[3]) : 960u;
        const uint32_t h = (argc >= 5) ? (uint32_t)atoi(argv[4]) : 600u;
        const uint32_t fps = (argc >= 6) ? (uint32_t)atoi(argv[5]) : 30u;
        MALI_CAPTURE_STATUS_ESCAPE st;
        if (MaliCtrlCaptureQueryStatus(s, &st)) {
            printf("PreCapture: Ready=%u Active=%u Nv12=%u\n", st.Ready, st.Active, st.Nv12Supported);
        }
        if (!MaliCtrlCaptureStart(s, w, h, fps, 4u, MALI_CAPTURE_FLAG_ASPECT_FIT)) {
            fprintf(stderr, "ERROR: MaliCtrlCaptureStart failed\n");
            rc = 2;
        } else {
            int got = 0;
            uint32_t nonBlack = 0;
            for (int i = 0; i < 5; ++i) {
                MALI_CTRL_CAPTURED_FRAME fr;
                if (MaliCtrlCaptureAcquireFrame(s, 1500u, &fr)) {
                    got++;
                    if (got == 1) {
                        const uint8_t *p = (const uint8_t *)fr.Data;
                        for (uint32_t y = 0; y < fr.Height; y += 16) {
                            for (uint32_t x = 0; x < fr.Width; x += 16) {
                                const uint8_t *px = p + (size_t)y * fr.Pitch + x * 4u;
                                if ((int)px[0] + px[1] + px[2] > 15) nonBlack++;
                            }
                        }
                        SaveBgraBmp(outBmp, p, fr.Width, fr.Height, fr.Pitch,
                                    fr.PixelFormat == MALI_CAPTURE_FMT_ABGR8888);
                    }
                    printf("Frame#%d seq=%llu %ux%u pitch=%u fmt=%u slot=%u\n",
                           got, (unsigned long long)fr.FrameSeq, fr.Width, fr.Height,
                           fr.Pitch, fr.PixelFormat, fr.SlotIndex);
                    MaliCtrlCaptureReleaseFrame(s);
                    if (got >= 3) break;
                }
            }
            if (MaliCtrlCaptureQueryStatus(s, &st)) {
                printf("PostCapture: Captured=%llu DropRing=%llu DropBusy=%llu Skip=%llu nonBlack=%u\n",
                       (unsigned long long)st.FramesCaptured,
                       (unsigned long long)st.DroppedRingFull,
                       (unsigned long long)st.DroppedGpuBusy,
                       (unsigned long long)st.SkippedUnchanged, nonBlack);
            }
            MaliCtrlCaptureStop(s);
            if (got == 0) rc = 4;
        }
    } else {
        fprintf(stderr, "Usage: mali_ctrl_cli <info|telemetry|get|reset|set <profile>|capture <out.bmp> [w h fps]>\n");
        rc = 3;
    }

    MaliCtrlClose(s);
    return rc;
}

#ifdef MALI_MINIMAL_CRT
#pragma function(memset, memcpy)
void *memset(void *dst, int val, size_t n) {
    volatile unsigned char *p = (volatile unsigned char *)dst;
    while (n--) *p++ = (unsigned char)val;
    return dst;
}
void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}
int mainCRTStartup(void)
{
    char *cmd = GetCommandLineA();
    char *argv[32];
    int argc = 0;
    static char buf[2048];
    size_t n = strlen(cmd);
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    memcpy(buf, cmd, n);
    buf[n] = '\0';
    char *p = buf;
    while (*p && argc < 32) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') {
            p++;
            argv[argc++] = p;
            while (*p && *p != '"') p++;
            if (*p == '"') *p++ = '\0';
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) *p++ = '\0';
        }
    }
    int rc = main(argc, argv);
    fflush(stdout);
    fflush(stderr);
    ExitProcess((UINT)rc);
    return rc;
}
#endif
