/* SPDX-License-Identifier: MIT */
/*
 * brutal_main.c - Entry point, CLI, QPC microsecond percentile engine, and JSON/table
 * reporter for mali_direct_brutal.exe (ARM64 / x64 / x86).
 */
#include "brutal_bench.h"
#include "mali_gpu_bridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double g_qpc_to_us = 0.0;

static void InitTimer(void)
{
    LARGE_INTEGER freq = {0};
    QueryPerformanceFrequency(&freq);
    g_qpc_to_us = (freq.QuadPart > 0) ? (1000000.0 / (double)freq.QuadPart) : 1.0;
}

double BrutalNowUs(void)
{
    LARGE_INTEGER now = {0};
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * g_qpc_to_us;
}

static int CmpDouble(const void *a, const void *b)
{
    const double da = *(const double *)a;
    const double db = *(const double *)b;
    return (da < db) ? -1 : ((da > db) ? 1 : 0);
}

void BrutalComputePercentiles(double *samples_us, uint32_t n, BrutalMetrics *out_m)
{
    if (!samples_us || !n || !out_m) return;
    qsort(samples_us, n, sizeof(double), CmpDouble);
    out_m->p50_us = samples_us[(size_t)((n - 1u) * 50u / 100u)];
    out_m->p95_us = samples_us[(size_t)((n - 1u) * 95u / 100u)];
    out_m->p99_us = samples_us[(size_t)((n - 1u) * 99u / 100u)];
    out_m->max_us = samples_us[n - 1u];
}

uint32_t BrutalScale(const BrutalConfig *cfg, uint32_t q, uint32_t n, uint32_t b, uint32_t t)
{
    if (!cfg) return n;
    switch (cfg->level) {
    case BRUTAL_LEVEL_QUICK:   return q;
    case BRUTAL_LEVEL_NORMAL:  return n;
    case BRUTAL_LEVEL_BRUTAL:  return b;
    case BRUTAL_LEVEL_TORTURE: return t;
    default:                   return n;
    }
}

BrutalCaseResult *BrutalAddCase(BrutalReport *rep, const char *suite, const char *name)
{
    if (!rep || rep->count >= BRUTAL_MAX_CASES) return NULL;
    BrutalCaseResult *c = &rep->cases[rep->count++];
    memset(c, 0, sizeof(*c));
    c->status = BRUTAL_SKIP;
    if (suite) snprintf(c->suite, sizeof(c->suite), "%s", suite);
    if (name)  snprintf(c->name,  sizeof(c->name),  "%s", name);
    return c;
}

void BrutalFinishCase(BrutalReport *rep, BrutalCaseResult *c, BrutalStatus st, const char *detail)
{
    if (!c) return;
    c->status = st;
    if (detail && detail[0])
        snprintf(c->detail, sizeof(c->detail), "%s", detail);
    if (rep) {
        if (st == BRUTAL_PASS) rep->pass_count++;
        else if (st == BRUTAL_FAIL) rep->fail_count++;
        else rep->skip_count++;
    }
}

static const char *ArchName(void)
{
#if defined(_M_ARM64) || defined(__aarch64__)
    return "ARM64";
#elif defined(_M_X64) || defined(__x86_64__)
    return "x64";
#else
    return "x86";
#endif
}

static const char *ModeName(BrutalMode m)
{
    switch (m) {
    case BRUTAL_MODE_AUTO:        return "auto";
    case BRUTAL_MODE_SYSTEM:      return "system";
    case BRUTAL_MODE_SILICON_EXP: return "silicon-exp";
    case BRUTAL_MODE_MOCK_EXP:    return "mock-exp";
    default:                      return "unknown";
    }
}

static const char *LevelName(BrutalLevel l)
{
    switch (l) {
    case BRUTAL_LEVEL_QUICK:   return "quick";
    case BRUTAL_LEVEL_NORMAL:  return "normal";
    case BRUTAL_LEVEL_BRUTAL:  return "brutal";
    case BRUTAL_LEVEL_TORTURE: return "torture";
    default:                   return "normal";
    }
}

static const char *StatusName(BrutalStatus s)
{
    return (s == BRUTAL_PASS) ? "PASS" : ((s == BRUTAL_FAIL) ? "FAIL" : "SKIP");
}

static void PrintJsonStr(const char *s)
{
    putchar('"');
    if (s) {
        for (; *s; ++s) {
            if (*s == '"' || *s == '\\') { putchar('\\'); putchar(*s); }
            else if ((unsigned char)*s >= 32u) putchar(*s);
        }
    }
    putchar('"');
}

static void PrintReport(const BrutalConfig *cfg, const BrutalReport *rep)
{
    if (cfg->json_output) {
        printf("{\"arch\":\"%s\",\"mode\":\"%s\",\"level\":\"%s\",\"pass\":%u,\"fail\":%u,\"skip\":%u,\"cases\":[",
               ArchName(), ModeName(cfg->mode), LevelName(cfg->level),
               rep->pass_count, rep->fail_count, rep->skip_count);
        for (uint32_t i = 0u; i < rep->count; ++i) {
            const BrutalCaseResult *c = &rep->cases[i];
            if (i > 0u) putchar(',');
            printf("{\"suite\":"); PrintJsonStr(c->suite);
            printf(",\"name\":"); PrintJsonStr(c->name);
            printf(",\"status\":\"%s\"", StatusName(c->status));
            printf(",\"adapter\":"); PrintJsonStr(c->adapter);
            printf(",\"ops\":%llu,\"elapsed_ms\":%.3f,\"ops_per_sec\":%.1f,"
                   "\"p50_us\":%.2f,\"p95_us\":%.2f,\"p99_us\":%.2f,\"max_us\":%.2f,\"bw_gbps\":%.3f,\"detail\":",
                   (unsigned long long)c->metrics.ops_completed,
                   c->metrics.elapsed_ms, c->metrics.ops_per_sec,
                   c->metrics.p50_us, c->metrics.p95_us, c->metrics.p99_us, c->metrics.max_us,
                   c->metrics.bandwidth_gbps);
            PrintJsonStr(c->detail);
            putchar('}');
        }
        printf("]}\n");
        return;
    }

    printf("================================================================================\n");
    printf(" MALI-G57 DIRECT API BRUTAL STRESS & LATENCY BENCHMARK [%s | %s | %s]\n",
           ArchName(), ModeName(cfg->mode), LevelName(cfg->level));
    printf("================================================================================\n");
    for (uint32_t i = 0u; i < rep->count; ++i) {
        const BrutalCaseResult *c = &rep->cases[i];
        printf("[%4s] %-11s | %-28s | %8.2f ms",
               StatusName(c->status), c->suite, c->name, c->metrics.elapsed_ms);
        if (c->metrics.ops_per_sec > 0.0)
            printf(" | %9.1f ops/s", c->metrics.ops_per_sec);
        if (c->metrics.p50_us > 0.0)
            printf(" | p50=%6.1fus p95=%6.1fus p99=%6.1fus",
                   c->metrics.p50_us, c->metrics.p95_us, c->metrics.p99_us);
        if (c->metrics.bandwidth_gbps > 0.0)
            printf(" | %.2f GB/s", c->metrics.bandwidth_gbps);
        printf("\n       -> %s", c->detail);
        if (c->adapter[0])
            printf("  [%s]", c->adapter);
        printf("\n");
    }
    printf("--------------------------------------------------------------------------------\n");
    printf("SUMMARY: PASS=%u  FAIL=%u  SKIP=%u  (Total=%u)\n",
           rep->pass_count, rep->fail_count, rep->skip_count, rep->count);
    printf("================================================================================\n");
}

static void PrintUsage(void)
{
    printf("Usage: mali_direct_brutal [options]\n"
           "  --mode   auto|system|silicon-exp|mock-exp   (default: auto)\n"
           "  --api    relevant|all|swgap|blitter|d3d11|d3d10|d3d9|d3d12 (default: relevant)\n"
           "  --level  quick|normal|brutal|torture        (default: brutal)\n"
           "  --dll-dir <dir>  Folder containing mali_d3d{9,10,11,12}_exp.dll (default: exe dir)\n"
           "  --json           Emit machine-readable JSON report\n");
}

static uint32_t ParseApiMask(const char *s)
{
    if (!s || _stricmp(s, "relevant") == 0) return BRUTAL_API_RELEVANT;
    if (_stricmp(s, "all") == 0)            return BRUTAL_API_ALL;
    uint32_t mask = 0u;
    if (strstr(s, "swgap")   || _stricmp(s, "swgap") == 0)   mask |= BRUTAL_API_SWGAP;
    if (strstr(s, "blitter") || _stricmp(s, "blitter") == 0) mask |= BRUTAL_API_BLITTER;
    if (strstr(s, "d3d11")   || _stricmp(s, "d3d11") == 0)   mask |= BRUTAL_API_D3D11;
    if (strstr(s, "d3d10")   || _stricmp(s, "d3d10") == 0)   mask |= BRUTAL_API_D3D10;
    if (strstr(s, "d3d9")    || _stricmp(s, "d3d9") == 0)    mask |= BRUTAL_API_D3D9;
    if (strstr(s, "d3d12")   || _stricmp(s, "d3d12") == 0)   mask |= BRUTAL_API_D3D12;
    return mask ? mask : BRUTAL_API_RELEVANT;
}

static void DefaultDllDir(char *out_dir, size_t cap)
{
    char exe_path[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameA(NULL, exe_path, MAX_PATH);
    if (n == 0u || n >= MAX_PATH) {
        snprintf(out_dir, cap, ".");
        return;
    }
    for (DWORD i = n; i > 0u; --i) {
        if (exe_path[i - 1u] == '\\' || exe_path[i - 1u] == '/') {
            exe_path[i - 1u] = '\0';
            break;
        }
    }
    snprintf(out_dir, cap, "%s", exe_path);
}

int RunBrutalMain(int argc, char **argv)
{
    InitTimer();

    BrutalConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode     = BRUTAL_MODE_AUTO;
    cfg.level    = BRUTAL_LEVEL_BRUTAL;
    cfg.api_mask = BRUTAL_API_RELEVANT;
    DefaultDllDir(cfg.dll_dir, sizeof(cfg.dll_dir));

    for (int i = 1; i < argc; ++i) {
        if (_stricmp(argv[i], "--help") == 0 || _stricmp(argv[i], "-h") == 0) {
            PrintUsage();
            return 0;
        } else if (_stricmp(argv[i], "--json") == 0) {
            cfg.json_output = true;
        } else if (_stricmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (_stricmp(m, "system") == 0)           cfg.mode = BRUTAL_MODE_SYSTEM;
            else if (_stricmp(m, "silicon-exp") == 0) cfg.mode = BRUTAL_MODE_SILICON_EXP;
            else if (_stricmp(m, "mock-exp") == 0)    cfg.mode = BRUTAL_MODE_MOCK_EXP;
            else                                      cfg.mode = BRUTAL_MODE_AUTO;
        } else if (_stricmp(argv[i], "--level") == 0 && i + 1 < argc) {
            const char *l = argv[++i];
            if (_stricmp(l, "quick") == 0)        cfg.level = BRUTAL_LEVEL_QUICK;
            else if (_stricmp(l, "normal") == 0)  cfg.level = BRUTAL_LEVEL_NORMAL;
            else if (_stricmp(l, "torture") == 0) cfg.level = BRUTAL_LEVEL_TORTURE;
            else                                  cfg.level = BRUTAL_LEVEL_BRUTAL;
        } else if (_stricmp(argv[i], "--api") == 0 && i + 1 < argc) {
            cfg.api_mask = ParseApiMask(argv[++i]);
        } else if (_stricmp(argv[i], "--dll-dir") == 0 && i + 1 < argc) {
            snprintf(cfg.dll_dir, sizeof(cfg.dll_dir), "%s", argv[++i]);
        }
    }

    static BrutalReport report;
    memset(&report, 0, sizeof(report));

    if (cfg.mode == BRUTAL_MODE_SYSTEM || cfg.mode == BRUTAL_MODE_AUTO) {
        BrutalRunSystemD3DSuite(&cfg, &report);
    }

    if (cfg.mode == BRUTAL_MODE_SILICON_EXP) {
        BrutalRunSiliconExpSuite(&cfg, &report, false);
    } else if (cfg.mode == BRUTAL_MODE_MOCK_EXP) {
        BrutalRunSiliconExpSuite(&cfg, &report, true);
    } else if (cfg.mode == BRUTAL_MODE_AUTO) {
        /* Auto-probe whether real Mali-G57 WDDM KMD is present on this machine. */
        MaliGpuBridge *probe = MaliGpuBridgeCreateWddmKmt();
        if (probe) {
            MaliGpuBridgeDestroy(probe);
            BrutalRunSiliconExpSuite(&cfg, &report, false);
        } else {
            BrutalCaseResult *c = BrutalAddCase(&report, "SILICON-EXP", "mali_kmd_autodetect");
            BrutalFinishCase(&report, c, BRUTAL_SKIP,
                             "No live Mali-G57 WDDM KMD on this host (use --mode mock-exp offline, or run on tablet)");
        }
    }

    PrintReport(&cfg, &report);
    return (report.fail_count == 0u) ? 0 : 1;
}

#ifdef MALI_EXP_FREESTANDING_CRT
void mainCRTStartup(void)
{
    static char cmd_copy[1024];
    static char *argv_buf[32];
    int argc = 0;

    snprintf(cmd_copy, sizeof(cmd_copy), "%s", GetCommandLineA());
    char *p = cmd_copy;
    while (*p && argc < 32) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') {
            p++;
            argv_buf[argc++] = p;
            while (*p && *p != '"') p++;
            if (*p == '"') *p++ = '\0';
        } else {
            argv_buf[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) *p++ = '\0';
        }
    }
    int rc = RunBrutalMain(argc, argv_buf);
    fflush(stdout);
    ExitProcess((UINT)rc);
}
#else
int main(int argc, char **argv)
{
    return RunBrutalMain(argc, argv);
}
#endif
