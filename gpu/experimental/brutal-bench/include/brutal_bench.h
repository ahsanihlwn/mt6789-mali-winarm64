/* SPDX-License-Identifier: MIT */
/*
 * brutal_bench.h - Dedicated Brutal Direct3D API & Valhall v9 Silicon Stress Suite.
 *
 * Supports two complementary testing modes:
 *   1. --mode system      : Hammers active OS Direct3D 11 / 10.1 / 9Ex / 12 runtimes
 *                           (draw storms, dynamic VB discard, MRT+DSV, CS 5.0 compute,
 *                            scissored clear + exact pixel readback, resource churn).
 *   2. --mode silicon-exp : Zero-risk direct-to-silicon torture of experimental UMDs
 *                           (mali_d3d{11,10,9,12}_exp.dll) & Mali-G57 WDDM KMT bridge
 *                           (swGap submit/wait latency profiler, 16-pair batch speedup,
 *                            5 Valhall v9 JS1 blitter kernels with byte-exact readback &
 *                            GB/s throughput, and DDI draw/compute/churn torture)
 *                           WITHOUT replacing global INF or disturbing DWM!
 */
#ifndef MALI_BRUTAL_BENCH_H
#define MALI_BRUTAL_BENCH_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum BrutalMode {
    BRUTAL_MODE_AUTO        = 0, /* Runs system + silicon-exp (if Mali KMD detected) */
    BRUTAL_MODE_SYSTEM      = 1, /* Active OS d3d11/d3d10_1/d3d9/d3d12 runtimes */
    BRUTAL_MODE_SILICON_EXP = 2, /* Direct Mali-G57 WDDM KMT + experimental DLLs (zero INF change) */
    BRUTAL_MODE_MOCK_EXP    = 3  /* Offline host verification of experimental DLLs via MOCK */
} BrutalMode;

typedef enum BrutalLevel {
    BRUTAL_LEVEL_QUICK   = 0,
    BRUTAL_LEVEL_NORMAL  = 1,
    BRUTAL_LEVEL_BRUTAL  = 2,
    BRUTAL_LEVEL_TORTURE = 3
} BrutalLevel;

typedef enum BrutalStatus {
    BRUTAL_PASS = 0,
    BRUTAL_FAIL = 1,
    BRUTAL_SKIP = 2
} BrutalStatus;

/* API selection bitmask (default "relevant" = SWGAP | BLITTER | D3D11 | D3D10 | D3D9). */
#define BRUTAL_API_SWGAP    0x01u
#define BRUTAL_API_BLITTER  0x02u
#define BRUTAL_API_D3D11    0x04u
#define BRUTAL_API_D3D10    0x08u
#define BRUTAL_API_D3D9     0x10u
#define BRUTAL_API_D3D12    0x20u
#define BRUTAL_API_RELEVANT (BRUTAL_API_SWGAP | BRUTAL_API_BLITTER | BRUTAL_API_D3D11 | BRUTAL_API_D3D10 | BRUTAL_API_D3D9)
#define BRUTAL_API_ALL      (BRUTAL_API_RELEVANT | BRUTAL_API_D3D12)

typedef struct BrutalConfig {
    BrutalMode  mode;
    BrutalLevel level;
    uint32_t    api_mask;
    bool        json_output;
    char        dll_dir[MAX_PATH];
} BrutalConfig;

typedef struct BrutalMetrics {
    uint64_t ops_completed;
    double   elapsed_ms;
    double   ops_per_sec;
    double   p50_us;
    double   p95_us;
    double   p99_us;
    double   max_us;
    double   bandwidth_gbps;
} BrutalMetrics;

#define BRUTAL_MAX_CASES 48u

typedef struct BrutalCaseResult {
    char          suite[32];
    char          name[64];
    BrutalStatus  status;
    BrutalMetrics metrics;
    char          adapter[128];
    char          detail[256];
} BrutalCaseResult;

typedef struct BrutalReport {
    BrutalCaseResult cases[BRUTAL_MAX_CASES];
    uint32_t         count;
    uint32_t         pass_count;
    uint32_t         fail_count;
    uint32_t         skip_count;
} BrutalReport;

/* Timing & statistics helpers (brutal_main.c) */
double BrutalNowUs(void);
void   BrutalComputePercentiles(double *samples_us, uint32_t n, BrutalMetrics *out_m);
uint32_t BrutalScale(const BrutalConfig *cfg, uint32_t q, uint32_t n, uint32_t b, uint32_t t);
BrutalCaseResult *BrutalAddCase(BrutalReport *rep, const char *suite, const char *name);
void   BrutalFinishCase(BrutalReport *rep, BrutalCaseResult *c, BrutalStatus st, const char *detail);

/* Suite runners */
void BrutalRunSystemD3DSuite(const BrutalConfig *cfg, BrutalReport *rep);
void BrutalRunSiliconExpSuite(const BrutalConfig *cfg, BrutalReport *rep, bool use_mock);

#ifdef __cplusplus
}
#endif

#endif /* MALI_BRUTAL_BENCH_H */
