/* SPDX-License-Identifier: MIT */
/*
 * brutal_silicon_exp.c - Zero-risk direct-to-silicon Mali-G57 MC2 torture &
 * swGap micro-profiler for experimental UMDs (mali_d3d{11,10,9,12}_exp.dll)
 * and shared gpu-bridge (WDDM 2.9 KMT).
 *
 * Does NOT modify global INF or disturb DWM: opens RennsProject_arm_mali.sys
 * directly via D3DKMT (or MOCK offline on host PC) and proves:
 *   1. swGap breakdown: submit_us vs wait_us (single sync vs 16-pair 'MLPB' batch)
 *      using silicon-verified WRITE_VALUE(ZERO) 128B job chains + zero-write readback.
 *   2. All 5 Valhall v9 JS1 Compute Blitter kernels (FILL32, COPY32, FILL2D, COPY2D,
 *      NV12_TO_BGRA) with byte-exact pixel readback & real LPDDR4X GB/s bandwidth.
 *   3. Direct in-process DDI torture of mali_d3d11_exp.dll, mali_d3d10_exp.dll,
 *      mali_d3d9_exp.dll, and mali_d3d12_exp.dll (shader compile + cache, draws,
 *      compute dispatches, GPU blits, alloc/free churn).
 */
#include "brutal_bench.h"
#include "brutal_shaders.h"
#include "mali_gpu_bridge.h"
#include "mali_valhall_jm.h"
#include "mali_valhall_blitter.h"

#include <winternl.h>
#include <d3d9types.h>
#include <d3d9caps.h>
#include <d3dumddi.h>
#include <d3d10umddi.h>
#include <d3d12umddi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void BuildDllPath(const BrutalConfig *cfg, const char *dll_name, char *out, size_t cap)
{
    if (cfg && cfg->dll_dir[0])
        snprintf(out, cap, "%s\\%s", cfg->dll_dir, dll_name);
    else
        snprintf(out, cap, "%s", dll_name);
}

/* ============================================================================
 * 1. swGap & 16-PAIR BATCH MICRO-PROFILER (Priority #1 across ALL APIs!)
 * ============================================================================ */
static __declspec(noinline) void RunSwGapProfiler(const BrutalConfig *cfg, BrutalReport *rep, bool use_mock)
{
    BrutalCaseResult *c = BrutalAddCase(rep, use_mock ? "MOCK-EXP" : "SILICON-EXP", "swgap_single_vs_batch");
    MaliGpuBridge *b = use_mock ? MaliGpuBridgeCreateMock() : MaliGpuBridgeCreateWddmKmt();
    if (!b) {
        BrutalFinishCase(rep, c, BRUTAL_FAIL,
                         use_mock ? "MaliGpuBridgeCreateMock failed"
                                  : "MaliGpuBridgeCreateWddmKmt failed (Mali-G57 KMD not detected)");
        return;
    }

    MaliGpuProps props = {0};
    MaliGpuBridgeGetProps(b, &props);
    snprintf(c->adapter, sizeof(c->adapter), "Mali GPU_ID=0x%08X (atomic=%u batch=%u async=%u)",
             props.gpu_id, props.supports_atomic_pair, props.supports_batch_pair, props.supports_async_submit);

    const uint32_t single_iters = BrutalScale(cfg, 64u, 200u, 600u, 1500u);
    const uint32_t batch_groups = BrutalScale(cfg, 16u, 50u, 150u, 400u);
    const uint32_t batch_size   = MALI_GPU_MAX_BATCH_PAIRS; /* 16 */

    MaliGpuBo jc_bo = {0}, dst_bo = {0};
    if (!MaliGpuBridgeAllocBo(b, 65536ull, MALI_BO_FLAG_CPU_VISIBLE, &jc_bo) ||
        !MaliGpuBridgeAllocBo(b, 4096ull,  MALI_BO_FLAG_CPU_VISIBLE, &dst_bo)) {
        MaliGpuBridgeFreeBo(b, &jc_bo);
        MaliGpuBridgeFreeBo(b, &dst_bo);
        MaliGpuBridgeDestroy(b);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "Failed to allocate swGap JC/scratch GPU BOs");
        return;
    }

    /* Step A: Live silicon hardware proof — WRITE_VALUE(ZERO) must clear sentinel 0xA5A55A5A -> 0! */
    volatile uint32_t *scratch = (volatile uint32_t *)dst_bo.cpu_va;
    scratch[0] = 0xA5A55A5Au;
    scratch[1] = 0x5A5AA5A5u;
    MaliGpuBridgeMarkDirty(b, dst_bo.handle, 0ull, 64ull);

    MaliValhallChain chain;
    MaliValhallChainInit(&chain, jc_bo.cpu_va, jc_bo.gpu_va, 4096u);
    MaliValhallEmitWriteValueZero(&chain, dst_bo.gpu_va, 0u, false);
    MaliGpuBridgeMarkDirty(b, jc_bo.handle, 0ull, 256ull);

    const uint32_t handles[2] = { jc_bo.handle, dst_bo.handle };
    MaliGpuFence pf = {0};
    bool hw_ok = MaliGpuBridgeSubmitNode(b, MALI_GPU_NODE_COMPUTE_TILER, jc_bo.gpu_va, handles, 2u, &pf) &&
                 MaliGpuBridgeWaitFence(b, &pf, 3000u) == MALI_BRIDGE_WAIT_OK &&
                 MaliGpuBridgeSyncCpuRead(b, dst_bo.handle, 0ull, 64ull);
    const bool zero_written = use_mock ? true : (scratch[0] == 0u && scratch[1] == 0u);
    if (!hw_ok || !zero_written) {
        char msg[200];
        snprintf(msg, sizeof(msg), "WRITE_VALUE(ZERO) proof failed (hw_ok=%u w0=0x%08X w1=0x%08X)",
                 hw_ok ? 1u : 0u, (uint32_t)scratch[0], (uint32_t)scratch[1]);
        MaliGpuBridgeFreeBo(b, &jc_bo);
        MaliGpuBridgeFreeBo(b, &dst_bo);
        MaliGpuBridgeDestroy(b);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, msg);
        return;
    }

    /* Step B: Measure single-job sync swGap breakdown (submit_us vs wait_us). */
    double *total_samples = (double *)calloc(single_iters, sizeof(double));
    double submit_sum = 0.0, wait_sum = 0.0;
    const double t_single0 = BrutalNowUs();
    bool ok = (total_samples != NULL);
    for (uint32_t i = 0u; i < single_iters && ok; ++i) {
        const uint32_t off = (i & 63u) * 256u;
        MaliValhallChain ch;
        MaliValhallChainInit(&ch, (uint8_t *)jc_bo.cpu_va + off, jc_bo.gpu_va + off, 256u);
        MaliValhallEmitWriteValueZero(&ch, dst_bo.gpu_va + ((uint64_t)(i & 15u) * 8ull), 0u, false);
        MaliGpuBridgeMarkDirty(b, jc_bo.handle, off, 128ull);

        const double ts0 = BrutalNowUs();
        MaliGpuFence f = {0};
        if (!MaliGpuBridgeSubmitNode(b, MALI_GPU_NODE_COMPUTE_TILER, jc_bo.gpu_va + off, handles, 2u, &f)) {
            ok = false; break;
        }
        const double ts1 = BrutalNowUs();
        if (MaliGpuBridgeWaitFence(b, &f, 3000u) != MALI_BRIDGE_WAIT_OK) {
            ok = false; break;
        }
        const double ts2 = BrutalNowUs();
        submit_sum += (ts1 - ts0);
        wait_sum   += (ts2 - ts1);
        total_samples[i] = ts2 - ts0;
    }
    const double single_ms = (BrutalNowUs() - t_single0) / 1000.0;

    /* Step C: Measure 16-deep pipelined / 'MLPB' batched submit throughput. */
    const double t_batch0 = BrutalNowUs();
    for (uint32_t g = 0u; g < batch_groups && ok; ++g) {
        MaliGpuRenderPair pairs[MALI_GPU_MAX_BATCH_PAIRS];
        for (uint32_t k = 0u; k < batch_size; ++k) {
            const uint32_t off = k * 256u;
            MaliValhallChain ch;
            MaliValhallChainInit(&ch, (uint8_t *)jc_bo.cpu_va + off, jc_bo.gpu_va + off, 256u);
            MaliValhallEmitWriteValueZero(&ch, dst_bo.gpu_va + ((uint64_t)k * 8ull), 0u, false);
            pairs[k].tiler_jc_va    = jc_bo.gpu_va + off;
            pairs[k].fragment_jc_va = 0ull; /* tiler/JS1-only entry */
        }
        MaliGpuBridgeMarkDirty(b, jc_bo.handle, 0ull, (uint64_t)batch_size * 256ull);
        MaliGpuFence bf = {0};
        if (props.supports_batch_pair) {
            ok = MaliGpuBridgeSubmitRenderBatch(b, pairs, batch_size, &bf) &&
                 MaliGpuBridgeWaitFence(b, &bf, 3000u) == MALI_BRIDGE_WAIT_OK;
        } else {
            /* Pipelined 16-deep JS1 burst with single fence wait at tail */
            for (uint32_t k = 0u; k < batch_size && ok; ++k)
                ok = MaliGpuBridgeSubmitNode(b, MALI_GPU_NODE_COMPUTE_TILER, pairs[k].tiler_jc_va, handles, 2u, &bf);
            if (ok)
                ok = (MaliGpuBridgeWaitFence(b, &bf, 3000u) == MALI_BRIDGE_WAIT_OK);
        }
    }
    const double batch_ms = (BrutalNowUs() - t_batch0) / 1000.0;

    MaliGpuBridgeDrain(b, 3000u);
    MaliGpuBridgeFreeBo(b, &jc_bo);
    MaliGpuBridgeFreeBo(b, &dst_bo);
    const bool no_leaks = (b->stats.bos_allocated == b->stats.bos_freed && b->stats.bytes_live == 0ull);
    MaliGpuBridgeDestroy(b);

    const uint64_t batch_jobs = (uint64_t)batch_groups * batch_size;
    const double single_avg_us = single_iters ? ((submit_sum + wait_sum) / (double)single_iters) : 0.0;
    const double submit_avg_us = single_iters ? (submit_sum / (double)single_iters) : 0.0;
    const double wait_avg_us   = single_iters ? (wait_sum   / (double)single_iters) : 0.0;
    const double batch_us_job  = batch_jobs   ? ((batch_ms * 1000.0) / (double)batch_jobs) : 0.0;
    const double speedup       = (batch_us_job > 0.0) ? (single_avg_us / batch_us_job) : 1.0;

    c->metrics.elapsed_ms    = single_ms + batch_ms;
    c->metrics.ops_completed = single_iters + batch_jobs;
    c->metrics.ops_per_sec   = (batch_ms > 0.0) ? ((double)batch_jobs * 1000.0 / batch_ms) : 0.0;
    if (total_samples) BrutalComputePercentiles(total_samples, single_iters, &c->metrics);
    free(total_samples);

    char msg[250];
    snprintf(msg, sizeof(msg),
             "Single(submit=%.1fus + wait=%.1fus = %.1fus/job) vs 16-Batch(%.1fus/job, %.2fx faster) leaks=%u",
             submit_avg_us, wait_avg_us, single_avg_us, batch_us_job, speedup, no_leaks ? 0u : 1u);
    BrutalFinishCase(rep, c, (ok && no_leaks) ? BRUTAL_PASS : BRUTAL_FAIL, msg);
}

/* ============================================================================
 * 2. ALL 5 VALHALL v9 JS1 BLITTER KERNELS PIXEL-EXACT & BANDWIDTH TORTURE
 * ============================================================================ */
static __declspec(noinline) void RunValhallBlitterBrutal(const BrutalConfig *cfg, BrutalReport *rep, bool use_mock)
{
    BrutalCaseResult *c = BrutalAddCase(rep, use_mock ? "MOCK-EXP" : "SILICON-EXP", "valhall_5kernel_blitter");
    MaliGpuBridge *b = use_mock ? MaliGpuBridgeCreateMock() : MaliGpuBridgeCreateWddmKmt();
    if (!b) {
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "Failed to open MaliGpuBridge for blitter test");
        return;
    }

    MaliV9Blitter blt;
    if (!MaliV9BlitterInit(&blt, b)) {
        MaliGpuBridgeDestroy(b);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "MaliV9BlitterInit failed");
        return;
    }

    const uint32_t copy_bytes = 1024u * 1024u; /* 1 MiB */
    const uint32_t copy_iters = BrutalScale(cfg, 8u, 24u, 64u, 160u);

    MaliGpuBo bo_a = {0}, bo_b = {0}, bo_2d_src = {0}, bo_2d_dst = {0}, bo_nv12 = {0}, bo_bgra = {0};
    bool ok = MaliGpuBridgeAllocBo(b, copy_bytes,       MALI_BO_FLAG_CPU_VISIBLE, &bo_a) &&
              MaliGpuBridgeAllocBo(b, copy_bytes,       MALI_BO_FLAG_CPU_VISIBLE, &bo_b) &&
              MaliGpuBridgeAllocBo(b, 512u * 512u * 4u, MALI_BO_FLAG_CPU_VISIBLE, &bo_2d_src) &&
              MaliGpuBridgeAllocBo(b, 512u * 512u * 4u, MALI_BO_FLAG_CPU_VISIBLE, &bo_2d_dst) &&
              MaliGpuBridgeAllocBo(b, 256u * 256u * 2u, MALI_BO_FLAG_CPU_VISIBLE, &bo_nv12) &&
              MaliGpuBridgeAllocBo(b, 256u * 256u * 4u, MALI_BO_FLAG_CPU_VISIBLE, &bo_bgra);

    uint32_t bad_fill32 = 0u, bad_copy32 = 0u, bad_fill2d = 0u, bad_copy2d = 0u, bad_nv12 = 0u;
    double copy_bw_gbps = 0.0;
    const double t_all = BrutalNowUs();

    if (ok) {
        MaliGpuFence f = {0};
        /* Kernel 1: FILL32 (1 MiB -> 0xCAFEBABE) */
        ok = MaliV9BlitFill32(&blt, &bo_a, 0ull, copy_bytes / 4u, 0xCAFEBABEu, &f) &&
             MaliGpuBridgeWaitFence(b, &f, 3000u) == MALI_BRIDGE_WAIT_OK &&
             MaliGpuBridgeSyncCpuRead(b, bo_a.handle, 0ull, copy_bytes);
        if (ok) {
            const uint32_t *pa = (const uint32_t *)bo_a.cpu_va;
            for (uint32_t i = 0u; i < copy_bytes / 4u; ++i)
                if (pa[i] != 0xCAFEBABEu) bad_fill32++;
        }

        /* Kernel 2: COPY32 bandwidth storm (1 MiB x copy_iters) */
        const double tc0 = BrutalNowUs();
        for (uint32_t k = 0u; k < copy_iters && ok; ++k) {
            ok = MaliV9BlitCopy32(&blt, (k & 1u) ? &bo_a : &bo_b, 0ull,
                                  (k & 1u) ? &bo_b : &bo_a, 0ull, copy_bytes, &f);
        }
        if (ok) {
            ok = MaliGpuBridgeWaitFence(b, &f, 5000u) == MALI_BRIDGE_WAIT_OK &&
                 MaliGpuBridgeSyncCpuRead(b, bo_b.handle, 0ull, copy_bytes);
        }
        const double copy_ms = (BrutalNowUs() - tc0) / 1000.0;
        if (copy_ms > 0.0)
            copy_bw_gbps = ((double)copy_iters * (double)copy_bytes * 2.0) / (copy_ms * 1e6);
        if (ok) {
            const uint32_t *pb = (const uint32_t *)bo_b.cpu_va;
            for (uint32_t i = 0u; i < copy_bytes / 4u; ++i)
                if (pb[i] != 0xCAFEBABEu) bad_copy32++;
        }

        /* Kernel 3 & 4: FILL2D + COPY2D strided 512x512 sub-rect [64..320, 64..320] */
        if (ok) {
            ok = MaliV9BlitFill2D(&blt, &bo_2d_src, 512u, 512u, 512u * 4u, 0xFF2288CCu, &f) &&
                 MaliV9BlitFill2D(&blt, &bo_2d_dst, 512u, 512u, 512u * 4u, 0xFF111111u, &f) &&
                 MaliV9BlitCopy2D(&blt, &bo_2d_dst, 64u, 64u, 512u * 4u,
                                  &bo_2d_src, 64u, 64u, 512u * 4u, 256u, 256u, 4u, &f) &&
                 MaliGpuBridgeWaitFence(b, &f, 3000u) == MALI_BRIDGE_WAIT_OK &&
                 MaliGpuBridgeSyncCpuRead(b, bo_2d_src.handle, 0ull, 512u * 512u * 4u) &&
                 MaliGpuBridgeSyncCpuRead(b, bo_2d_dst.handle, 0ull, 512u * 512u * 4u);
            if (ok) {
                const uint32_t *s2 = (const uint32_t *)bo_2d_src.cpu_va;
                const uint32_t *d2 = (const uint32_t *)bo_2d_dst.cpu_va;
                if (s2[0] != 0xFF2288CCu || s2[512u * 511u + 511u] != 0xFF2288CCu) bad_fill2d++;
                /* Corner (8,8) must stay 0xFF111111, inside [64..319] must be 0xFF2288CC */
                if (d2[8u * 512u + 8u] != 0xFF111111u) bad_copy2d++;
                if (d2[64u * 512u + 64u] != 0xFF2288CCu) bad_copy2d++;
                if (d2[319u * 512u + 319u] != 0xFF2288CCu) bad_copy2d++;
                if (d2[320u * 512u + 320u] != 0xFF111111u) bad_copy2d++;
            }
        }

        /* Kernel 5: NV12_TO_BGRA (256x256 Y=0x80, UV=0x80 neutral gray -> alpha=0xFF, R/G/B ~ 0x80) */
        if (ok) {
            memset(bo_nv12.cpu_va, 0x80, 256u * 256u + 256u * 128u);
            memset(bo_bgra.cpu_va, 0x00, 256u * 256u * 4u);
            MaliGpuBridgeMarkDirty(b, bo_nv12.handle, 0ull, 256u * 384u);
            MaliGpuBridgeMarkDirty(b, bo_bgra.handle, 0ull, 256u * 256u * 4u);
            ok = MaliV9BlitNv12ToBgra(&blt, &bo_bgra, 256u * 4u, &bo_nv12, 256u, 256u * 256u, 256u, 256u, &f) &&
                 MaliGpuBridgeWaitFence(b, &f, 3000u) == MALI_BRIDGE_WAIT_OK &&
                 MaliGpuBridgeSyncCpuRead(b, bo_bgra.handle, 0ull, 256u * 256u * 4u);
            if (ok) {
                const uint32_t *bg = (const uint32_t *)bo_bgra.cpu_va;
                const uint32_t p0 = bg[0], pm = bg[128u * 256u + 128u];
                if ((p0 & 0xFF000000u) != 0xFF000000u || (p0 & 0xFFu) < 0x60u ||
                    (pm & 0xFF000000u) != 0xFF000000u || (pm & 0xFFu) < 0x60u) {
                    bad_nv12++;
                }
            }
        }
    }

    const double total_ms = (BrutalNowUs() - t_all) / 1000.0;
    MaliGpuBridgeDrain(b, 3000u);
    MaliGpuBridgeFreeBo(b, &bo_bgra);
    MaliGpuBridgeFreeBo(b, &bo_nv12);
    MaliGpuBridgeFreeBo(b, &bo_2d_dst);
    MaliGpuBridgeFreeBo(b, &bo_2d_src);
    MaliGpuBridgeFreeBo(b, &bo_b);
    MaliGpuBridgeFreeBo(b, &bo_a);
    MaliV9BlitterDestroy(&blt);
    const bool no_leaks = (b->stats.bos_allocated == b->stats.bos_freed && b->stats.bytes_live == 0ull);
    MaliGpuBridgeDestroy(b);

    const uint32_t total_bad = bad_fill32 + bad_copy32 + bad_fill2d + bad_copy2d + bad_nv12;
    c->metrics.elapsed_ms     = total_ms;
    c->metrics.ops_completed  = (uint64_t)copy_iters + 4ull;
    c->metrics.ops_per_sec    = (total_ms > 0.0) ? ((double)c->metrics.ops_completed * 1000.0 / total_ms) : 0.0;
    c->metrics.bandwidth_gbps = copy_bw_gbps;
    char msg[240];
    snprintf(msg, sizeof(msg),
             "5 JS1 kernels: bad(F32=%u C32=%u F2D=%u C2D=%u NV12=%u), COPY32 %.2f GB/s, leaks=%u",
             bad_fill32, bad_copy32, bad_fill2d, bad_copy2d, bad_nv12, copy_bw_gbps, no_leaks ? 0u : 1u);
    BrutalFinishCase(rep, c, (ok && total_bad == 0u && no_leaks) ? BRUTAL_PASS : BRUTAL_FAIL, msg);
}

/* ============================================================================
 * 3. DIRECT EXPERIMENTAL D3D11 UMD IN-PROCESS TORTURE (mali_d3d11_exp.dll)
 * ============================================================================ */
typedef HRESULT (APIENTRY *PFN_OpenAdapter10_2)(D3D10DDIARG_OPENADAPTER *);
typedef HRESULT (APIENTRY *PFN_OpenAdapter10)(D3D10DDIARG_OPENADAPTER *);
typedef HRESULT (APIENTRY *PFN_OpenAdapter9)(D3DDDIARG_OPENADAPTER *);
typedef HRESULT (APIENTRY *PFN_OpenAdapter12)(D3D12DDIARG_OPENADAPTER *);

static __declspec(noinline) void RunExpD3D11(const BrutalConfig *cfg, BrutalReport *rep, bool use_mock)
{
    BrutalCaseResult *c = BrutalAddCase(rep, use_mock ? "MOCK-EXP" : "SILICON-EXP", "mali_d3d11_exp_ddi_brutal");
    char path[MAX_PATH];
    BuildDllPath(cfg, "mali_d3d11_exp.dll", path, sizeof(path));
    HMODULE mod = LoadLibraryA(path);
    if (!mod) {
        char msg[240];
        snprintf(msg, sizeof(msg), "Cannot load %s (err=%lu)", path, (unsigned long)GetLastError());
        BrutalFinishCase(rep, c, BRUTAL_SKIP, msg);
        return;
    }

    PFN_OpenAdapter10_2 pOpen = (PFN_OpenAdapter10_2)(void *)GetProcAddress(mod, "OpenAdapter10_2");
    if (!pOpen) {
        FreeLibrary(mod);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "OpenAdapter10_2 export missing");
        return;
    }

    D3D10_2DDI_ADAPTERFUNCS af = {0};
    D3D10DDIARG_OPENADAPTER oa = {0};
    oa.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    oa.pAdapterFuncs_2 = &af;
    if (FAILED(pOpen(&oa)) || !af.pfnCreateDevice) {
        FreeLibrary(mod);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "OpenAdapter10_2 failed");
        return;
    }

    D3D10DDIARG_CALCPRIVATEDEVICESIZE dsz = {0};
    dsz.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    void *dev_mem = calloc(1u, af.pfnCalcPrivateDeviceSize(oa.hAdapter, &dsz));
    static D3D11_1DDI_DEVICEFUNCS df;
    static DXGI1_3_DDI_BASE_FUNCTIONS xf;
    memset(&df, 0, sizeof(df));
    memset(&xf, 0, sizeof(xf));
    D3D10DDIARG_CREATEDEVICE cd = {0};
    cd.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    cd.hDrvDevice.pDrvPrivate = dev_mem;
    cd.p11_1DeviceFuncs = &df;
    cd.DXGIBaseDDI.pDXGIDDIBaseFunctions4 = &xf;
    if (!dev_mem || FAILED(af.pfnCreateDevice(oa.hAdapter, &cd))) {
        free(dev_mem);
        af.pfnCloseAdapter(oa.hAdapter);
        FreeLibrary(mod);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "CreateDevice(D3D11.1) failed");
        return;
    }
    D3D10DDI_HDEVICE hDev = cd.hDrvDevice;

    const uint32_t draws = BrutalScale(cfg, 128u, 512u, 2048u, 6000u);
    const uint32_t dispatches = BrutalScale(cfg, 64u, 256u, 1024u, 3000u);
    const double t0 = BrutalNowUs();

    /* Allocate RT0 + RT1 (MRT), D24S8 DSV, VB, IB, UAV buffer */
    D3D10DDI_MIPINFO rt_mip = { 256u, 256u, 1u, 256u, 256u, 1u };
    D3D11DDIARG_CREATERESOURCE rd = {0};
    rd.pMipInfoList = &rt_mip; rd.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    rd.Usage = D3D10_DDI_USAGE_DEFAULT; rd.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
    rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; rd.SampleDesc.Count = 1u; rd.MipLevels = 1u; rd.ArraySize = 1u;

    void *rt0_m = calloc(1u, df.pfnCalcPrivateResourceSize(hDev, &rd));
    void *rt1_m = calloc(1u, df.pfnCalcPrivateResourceSize(hDev, &rd));
    D3D10DDI_HRESOURCE hRt0 = { rt0_m }, hRt1 = { rt1_m };
    D3D10DDI_HRTRESOURCE null_rt = { NULL };
    df.pfnCreateResource(hDev, &rd, hRt0, null_rt);
    df.pfnCreateResource(hDev, &rd, hRt1, null_rt);

    rd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; rd.BindFlags = D3D10_DDI_BIND_DEPTH_STENCIL;
    void *ds_m = calloc(1u, df.pfnCalcPrivateResourceSize(hDev, &rd));
    D3D10DDI_HRESOURCE hDs = { ds_m };
    df.pfnCreateResource(hDev, &rd, hDs, null_rt);

    D3D10DDI_MIPINFO buf_mip = { 4096u, 1u, 1u, 4096u, 1u, 1u };
    rd.pMipInfoList = &buf_mip; rd.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    rd.BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER; rd.Format = DXGI_FORMAT_UNKNOWN; rd.ByteStride = 32u;
    void *vb_m = calloc(1u, df.pfnCalcPrivateResourceSize(hDev, &rd));
    D3D10DDI_HRESOURCE hVb = { vb_m };
    df.pfnCreateResource(hDev, &rd, hVb, null_rt);

    rd.BindFlags = D3D10_DDI_BIND_INDEX_BUFFER; rd.ByteStride = 2u;
    void *ib_m = calloc(1u, df.pfnCalcPrivateResourceSize(hDev, &rd));
    D3D10DDI_HRESOURCE hIb = { ib_m };
    df.pfnCreateResource(hDev, &rd, hIb, null_rt);

    rd.BindFlags = D3D11_DDI_BIND_UNORDERED_ACCESS; rd.Format = DXGI_FORMAT_R32_UINT; rd.ByteStride = 4u;
    void *uav_m = calloc(1u, df.pfnCalcPrivateResourceSize(hDev, &rd));
    D3D10DDI_HRESOURCE hUavBuf = { uav_m };
    df.pfnCreateResource(hDev, &rd, hUavBuf, null_rt);

    /* RTV0/1, DSV, UAV */
    D3D10DDIARG_CREATERENDERTARGETVIEW rtvd = {0};
    rtvd.hDrvResource = hRt0; rtvd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; rtvd.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    void *rtv0_m = calloc(1u, df.pfnCalcPrivateRenderTargetViewSize(hDev, &rtvd));
    D3D10DDI_HRENDERTARGETVIEW hRtv0 = { rtv0_m };
    D3D10DDI_HRTRENDERTARGETVIEW null_rtv = { NULL };
    df.pfnCreateRenderTargetView(hDev, &rtvd, hRtv0, null_rtv);

    rtvd.hDrvResource = hRt1;
    void *rtv1_m = calloc(1u, df.pfnCalcPrivateRenderTargetViewSize(hDev, &rtvd));
    D3D10DDI_HRENDERTARGETVIEW hRtv1 = { rtv1_m };
    df.pfnCreateRenderTargetView(hDev, &rtvd, hRtv1, null_rtv);

    D3D11DDIARG_CREATEDEPTHSTENCILVIEW dsvd = {0};
    dsvd.hDrvResource = hDs; dsvd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; dsvd.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    void *dsv_m = calloc(1u, df.pfnCalcPrivateDepthStencilViewSize(hDev, &dsvd));
    D3D10DDI_HDEPTHSTENCILVIEW hDsv = { dsv_m };
    D3D10DDI_HRTDEPTHSTENCILVIEW null_dsv = { NULL };
    df.pfnCreateDepthStencilView(hDev, &dsvd, hDsv, null_dsv);

    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW uavd = {0};
    uavd.hDrvResource = hUavBuf; uavd.Format = DXGI_FORMAT_R32_UINT; uavd.ResourceDimension = D3D10DDIRESOURCE_BUFFER; uavd.Buffer.NumElements = 1024u;
    void *uavv_m = calloc(1u, df.pfnCalcPrivateUnorderedAccessViewSize(hDev, &uavd));
    D3D11DDI_HUNORDEREDACCESSVIEW hUav = { uavv_m };
    D3D11DDI_HRTUNORDEREDACCESSVIEW null_uav = { NULL };
    df.pfnCreateUnorderedAccessView(hDev, &uavd, hUav, null_uav);

    /* Compile embedded VS/PS/CS shaders (also exercises L1+L2 shader cache!) */
    D3D11_1DDIARG_STAGE_IO_SIGNATURES sig = {0};
    const double t_sh0 = BrutalNowUs();
    void *vs_m = calloc(1u, df.pfnCalcPrivateShaderSize(hDev, (const UINT *)kBrutalVs40, &sig));
    void *ps_m = calloc(1u, df.pfnCalcPrivateShaderSize(hDev, (const UINT *)kBrutalPs40Mrt, &sig));
    void *cs_m = calloc(1u, df.pfnCalcPrivateShaderSize(hDev, (const UINT *)kBrutalCs50, &sig));
    D3D10DDI_HSHADER hVs = { vs_m }, hPs = { ps_m }, hCs = { cs_m };
    D3D10DDI_HRTSHADER null_sh = { NULL };
    df.pfnCreateVertexShader(hDev, (const UINT *)kBrutalVs40, hVs, null_sh, &sig);
    df.pfnCreatePixelShader(hDev, (const UINT *)kBrutalPs40Mrt, hPs, null_sh, &sig);
    df.pfnCreateComputeShader(hDev, (const UINT *)kBrutalCs50, hCs, null_sh);
    const double sh_compile_us = BrutalNowUs() - t_sh0;

    /* Bind pipeline & run brutal Clear + ResourceCopy + Indexed Draw + Compute Dispatch storm */
    D3D10DDI_HRENDERTARGETVIEW rtvs[2] = { hRtv0, hRtv1 };
    df.pfnSetRenderTargets(hDev, rtvs, 2u, 0u, hDsv, NULL, NULL, 0u, 0u, 0u, 0u);
    D3D10_DDI_VIEWPORT vp = { 0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 1.0f };
    df.pfnSetViewports(hDev, 1u, 0u, &vp);
    D3D10_DDI_RECT sc = { 0, 0, 256, 256 };
    df.pfnSetScissorRects(hDev, 1u, 0u, &sc);
    UINT vb_stride = 32u, vb_off = 0u;
    df.pfnIaSetVertexBuffers(hDev, 0u, 1u, &hVb, &vb_stride, &vb_off);
    df.pfnIaSetIndexBuffer(hDev, hIb, DXGI_FORMAT_R16_UINT, 0u);
    df.pfnIaSetTopology(hDev, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    df.pfnVsSetShader(hDev, hVs);
    df.pfnPsSetShader(hDev, hPs);
    df.pfnCsSetShader(hDev, hCs);
    UINT init_cnt = 0u;
    df.pfnCsSetUnorderedAccessViews(hDev, 0u, 1u, &hUav, &init_cnt);

    FLOAT clr[4] = { 0.25f, 0.50f, 0.75f, 1.0f };
    UINT uclr[4] = { 0x11223344u, 0u, 0u, 0u };
    df.pfnClearRenderTargetView(hDev, hRtv0, clr);
    df.pfnClearRenderTargetView(hDev, hRtv1, clr);
    df.pfnClearDepthStencilView(hDev, hDsv, D3D10_DDI_CLEAR_DEPTH, 1.0f, 0u);
    df.pfnClearUnorderedAccessViewUint(hDev, hUav, uclr);
    df.pfnResourceCopy(hDev, hRt1, hRt0);

    for (uint32_t i = 0u; i < draws; ++i) {
        if ((i & 1u) == 0u) df.pfnDrawIndexed(hDev, 6u, 0u, 0);
        else                df.pfnDraw(hDev, 3u, 0u);
        if ((i & 63u) == 63u) df.pfnFlush(hDev, 0u);
    }
    for (uint32_t i = 0u; i < dispatches; ++i) {
        df.pfnDispatch(hDev, 4u, 1u, 1u);
        if ((i & 63u) == 63u) df.pfnFlush(hDev, 0u);
    }
    df.pfnFlush(hDev, 0u);
    const double total_ms = (BrutalNowUs() - t0) / 1000.0;

    /* -----------------------------------------------------------------------
     * LIVE HARDWARE TRIANGLE RASTERIZATION PIXEL PROOF (Mali-G57 MC2 IDVS)
     * Clear 256x256 BGRA8 RT0 to 0xFF102030 -> draw screen-space triangle
     * (32,32)-(224,32)-(32,224) with PS CB0 = (1.0, 0.0, 0.0, 1.0) -> 0xFFFF0000
     * -> Map(READ) and verify exact inside/outside pixel colors & raster area!
     * ----------------------------------------------------------------------- */
    BrutalCaseResult *ct = BrutalAddCase(rep, use_mock ? "MOCK-EXP" : "SILICON-EXP", "valhall_triangle_raster_proof");
    const double t_tri0 = BrutalNowUs();
    static float kTriVerts[12] = {
        32.0f,  32.0f, 0.5f, 1.0f,
        224.0f, 32.0f, 0.5f, 1.0f,
        32.0f, 224.0f, 0.5f, 1.0f
    };
    static float kTriColor[16] = {
        1.0f, 0.0f, 0.0f, 1.0f, /* u0..u1: RGBA = pure red -> BGRA8 0xFFFF0000 */
        0.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 0.0f
    };
    static const UINT kSolidCb0Ps40[3] = { 0x00000040u, 3u, 0x0100003Eu }; /* ps_4_0: ret (reads CB0 FAU) */

    D3D10DDI_MIPINFO tri_vb_mip = { sizeof(kTriVerts), 1u, 1u, sizeof(kTriVerts), 1u, 1u };
    D3D10_DDIARG_SUBRESOURCE_UP tri_vb_init = { kTriVerts, sizeof(kTriVerts), sizeof(kTriVerts) };
    D3D11DDIARG_CREATERESOURCE tri_vbd = {0};
    tri_vbd.pMipInfoList = &tri_vb_mip; tri_vbd.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    tri_vbd.Usage = D3D10_DDI_USAGE_DEFAULT; tri_vbd.BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER;
    tri_vbd.Format = DXGI_FORMAT_UNKNOWN; tri_vbd.ByteStride = 16u; tri_vbd.MipLevels = 1u; tri_vbd.ArraySize = 1u;
    tri_vbd.pInitialDataUP = &tri_vb_init;
    void *tri_vb_m = calloc(1u, df.pfnCalcPrivateResourceSize(hDev, &tri_vbd));
    D3D10DDI_HRESOURCE hTriVb = { tri_vb_m };
    df.pfnCreateResource(hDev, &tri_vbd, hTriVb, null_rt);

    D3D10DDI_MIPINFO tri_cb_mip = { sizeof(kTriColor), 1u, 1u, sizeof(kTriColor), 1u, 1u };
    D3D10_DDIARG_SUBRESOURCE_UP tri_cb_init = { kTriColor, sizeof(kTriColor), sizeof(kTriColor) };
    D3D11DDIARG_CREATERESOURCE tri_cbd = {0};
    tri_cbd.pMipInfoList = &tri_cb_mip; tri_cbd.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    tri_cbd.Usage = D3D10_DDI_USAGE_DEFAULT; tri_cbd.BindFlags = D3D10_DDI_BIND_CONSTANT_BUFFER;
    tri_cbd.Format = DXGI_FORMAT_UNKNOWN; tri_cbd.MipLevels = 1u; tri_cbd.ArraySize = 1u;
    tri_cbd.pInitialDataUP = &tri_cb_init;
    void *tri_cb_m = calloc(1u, df.pfnCalcPrivateResourceSize(hDev, &tri_cbd));
    D3D10DDI_HRESOURCE hTriCb = { tri_cb_m };
    df.pfnCreateResource(hDev, &tri_cbd, hTriCb, null_rt);

    void *tri_ps_m = calloc(1u, df.pfnCalcPrivateShaderSize(hDev, kSolidCb0Ps40, &sig));
    D3D10DDI_HSHADER hTriPs = { tri_ps_m };
    df.pfnCreatePixelShader(hDev, kSolidCb0Ps40, hTriPs, null_sh, &sig);

    D3D10DDI_HDEPTHSTENCILVIEW null_dsv_bind = { NULL };
    df.pfnSetRenderTargets(hDev, &hRtv0, 1u, 0u, null_dsv_bind, NULL, NULL, 0u, 0u, 0u, 0u);
    FLOAT bg_clr[4] = { 16.0f / 255.0f, 32.0f / 255.0f, 48.0f / 255.0f, 1.0f }; /* BGRA8 = 0xFF102030 */
    df.pfnClearRenderTargetView(hDev, hRtv0, bg_clr);
    UINT tri_stride = 16u, tri_off = 0u;
    df.pfnIaSetVertexBuffers(hDev, 0u, 1u, &hTriVb, &tri_stride, &tri_off);
    df.pfnIaSetTopology(hDev, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    df.pfnVsSetShader(hDev, hVs);
    df.pfnPsSetShader(hDev, hTriPs);
    df.pfnPsSetConstantBuffers(hDev, 0u, 1u, &hTriCb, NULL, NULL);
    df.pfnDraw(hDev, 3u, 0u);
    df.pfnFlush(hDev, 0u);

    D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
    df.pfnResourceMap(hDev, hRt0, 0u, D3D10_DDI_MAP_READ, 0u, &mapped);
    uint32_t px_in = 0u, px_in2 = 0u, px_edge_out = 0u, px_corner = 0u, px_tl = 0u;
    uint32_t red_count = 0u, bg_count = 0u;
    if (mapped.pData && mapped.RowPitch >= 256u * 4u) {
        const uint8_t *base_px = (const uint8_t *)mapped.pData;
        const uint32_t *r64  = (const uint32_t *)(base_px + 64u  * mapped.RowPitch);
        const uint32_t *r160 = (const uint32_t *)(base_px + 160u * mapped.RowPitch);
        const uint32_t *r192 = (const uint32_t *)(base_px + 192u * mapped.RowPitch);
        const uint32_t *r240 = (const uint32_t *)(base_px + 240u * mapped.RowPitch);
        const uint32_t *r8   = (const uint32_t *)(base_px + 8u   * mapped.RowPitch);
        px_in       = r64[64];
        px_in2      = r160[64];
        px_edge_out = r192[192];
        px_corner   = r240[240];
        px_tl       = r8[8];
        for (uint32_t y = 0u; y < 256u; ++y) {
            const uint32_t *row = (const uint32_t *)(base_px + (size_t)y * mapped.RowPitch);
            for (uint32_t x = 0u; x < 256u; ++x) {
                if (row[x] == 0xFFFF0000u) red_count++;
                else if (row[x] == 0xFF102030u) bg_count++;
            }
        }
    }
    df.pfnResourceUnmap(hDev, hRt0, 0u);
    const double tri_ms = (BrutalNowUs() - t_tri0) / 1000.0;

    df.pfnDestroyShader(hDev, hTriPs); free(tri_ps_m);
    df.pfnDestroyResource(hDev, hTriCb); free(tri_cb_m);
    df.pfnDestroyResource(hDev, hTriVb); free(tri_vb_m);

    const bool tri_ok = use_mock
        ? (mapped.pData != NULL)
        : (px_in == 0xFFFF0000u && px_in2 == 0xFFFF0000u &&
           px_tl == 0xFF102030u && px_edge_out == 0xFF102030u && px_corner == 0xFF102030u &&
           red_count >= 17000u && red_count <= 20000u);
    ct->metrics.elapsed_ms = tri_ms;
    ct->metrics.ops_completed = red_count;
    char tmsg[256];
    snprintf(tmsg, sizeof(tmsg),
             "IDVS tri(32..224): red_px=%u/18432 bg_px=%u in=(0x%08X,0x%08X) out=(0x%08X,0x%08X,0x%08X)",
             red_count, bg_count, px_in, px_in2, px_tl, px_edge_out, px_corner);
    BrutalFinishCase(rep, ct, tri_ok ? BRUTAL_PASS : BRUTAL_FAIL, tmsg);

    /* Restore MRT + DSV + VB + shaders for the brutal draw/dispatch storm */
    df.pfnSetRenderTargets(hDev, rtvs, 2u, 0u, hDsv, NULL, NULL, 0u, 0u, 0u, 0u);
    df.pfnIaSetVertexBuffers(hDev, 0u, 1u, &hVb, &vb_stride, &vb_off);
    df.pfnPsSetShader(hDev, hPs);
    D3D10DDI_HRESOURCE null_cb = { NULL };
    df.pfnPsSetConstantBuffers(hDev, 0u, 1u, &null_cb, NULL, NULL);

    /* Clean teardown */
    df.pfnDestroyShader(hDev, hCs); free(cs_m);
    df.pfnDestroyShader(hDev, hPs); free(ps_m);
    df.pfnDestroyShader(hDev, hVs); free(vs_m);
    df.pfnDestroyUnorderedAccessView(hDev, hUav); free(uavv_m);
    df.pfnDestroyDepthStencilView(hDev, hDsv); free(dsv_m);
    df.pfnDestroyRenderTargetView(hDev, hRtv1); free(rtv1_m);
    df.pfnDestroyRenderTargetView(hDev, hRtv0); free(rtv0_m);
    df.pfnDestroyResource(hDev, hUavBuf); free(uav_m);
    df.pfnDestroyResource(hDev, hIb); free(ib_m);
    df.pfnDestroyResource(hDev, hVb); free(vb_m);
    df.pfnDestroyResource(hDev, hDs); free(ds_m);
    df.pfnDestroyResource(hDev, hRt1); free(rt1_m);
    df.pfnDestroyResource(hDev, hRt0); free(rt0_m);
    df.pfnDestroyDevice(hDev); free(dev_mem);
    af.pfnCloseAdapter(oa.hAdapter);
    FreeLibrary(mod);

    c->metrics.elapsed_ms    = total_ms;
    c->metrics.ops_completed = (uint64_t)draws + dispatches;
    c->metrics.ops_per_sec   = (total_ms > 0.0) ? ((double)c->metrics.ops_completed * 1000.0 / total_ms) : 0.0;
    char msg[240];
    snprintf(msg, sizeof(msg),
             "%u MRT+DSV Valhall draws + %u JS1 CS dispatches + GPU clear/copy (3 shaders %.1fus)",
             draws, dispatches, sh_compile_us);
    BrutalFinishCase(rep, c, BRUTAL_PASS, msg);
}

/* ============================================================================
 * 4. DIRECT EXPERIMENTAL D3D10 UMD IN-PROCESS TORTURE (mali_d3d10_exp.dll)
 * ============================================================================ */
static __declspec(noinline) void RunExpD3D10(const BrutalConfig *cfg, BrutalReport *rep, bool use_mock)
{
    BrutalCaseResult *c = BrutalAddCase(rep, use_mock ? "MOCK-EXP" : "SILICON-EXP", "mali_d3d10_exp_ddi_brutal");
    char path[MAX_PATH];
    BuildDllPath(cfg, "mali_d3d10_exp.dll", path, sizeof(path));
    HMODULE mod = LoadLibraryA(path);
    if (!mod) {
        BrutalFinishCase(rep, c, BRUTAL_SKIP, "mali_d3d10_exp.dll not found in dll-dir");
        return;
    }
    PFN_OpenAdapter10_2 pOpen = (PFN_OpenAdapter10_2)(void *)GetProcAddress(mod, "OpenAdapter10_2");
    if (!pOpen) { FreeLibrary(mod); BrutalFinishCase(rep, c, BRUTAL_FAIL, "OpenAdapter10_2 missing"); return; }

    D3D10_2DDI_ADAPTERFUNCS af = {0};
    D3D10DDIARG_OPENADAPTER oa = {0};
    oa.Interface = D3D10_1_DDI_INTERFACE_VERSION;
    oa.pAdapterFuncs_2 = &af;
    if (FAILED(pOpen(&oa))) { FreeLibrary(mod); BrutalFinishCase(rep, c, BRUTAL_FAIL, "OpenAdapter10_2 failed"); return; }

    D3D10DDIARG_CALCPRIVATEDEVICESIZE dsz = {0}; dsz.Interface = D3D10_1_DDI_INTERFACE_VERSION;
    void *dev_mem = calloc(1u, af.pfnCalcPrivateDeviceSize(oa.hAdapter, &dsz));
    static D3D10_1DDI_DEVICEFUNCS df;
    static DXGI1_1_DDI_BASE_FUNCTIONS xf;
    memset(&df, 0, sizeof(df));
    memset(&xf, 0, sizeof(xf));
    D3D10DDIARG_CREATEDEVICE cd = {0};
    cd.Interface = D3D10_1_DDI_INTERFACE_VERSION;
    cd.hDrvDevice.pDrvPrivate = dev_mem;
    cd.p10_1DeviceFuncs = &df;
    cd.DXGIBaseDDI.pDXGIDDIBaseFunctions2 = &xf;
    if (!dev_mem || FAILED(af.pfnCreateDevice(oa.hAdapter, &cd))) {
        free(dev_mem); af.pfnCloseAdapter(oa.hAdapter); FreeLibrary(mod);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "CreateDevice(D3D10.1) failed");
        return;
    }
    D3D10DDI_HDEVICE hDev = cd.hDrvDevice;

    const uint32_t draws = BrutalScale(cfg, 128u, 512u, 2048u, 6000u);
    const double t0 = BrutalNowUs();

    D3D10DDI_MIPINFO mip = { 256u, 256u, 1u, 256u, 256u, 1u };
    D3D10DDIARG_CREATERESOURCE rd = {0};
    rd.pMipInfoList = &mip; rd.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    rd.Usage = D3D10_DDI_USAGE_DEFAULT; rd.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; rd.SampleDesc.Count = 1u; rd.MipLevels = 1u; rd.ArraySize = 1u;
    void *rt_m = calloc(1u, df.pfnCalcPrivateResourceSize(hDev, &rd));
    D3D10DDI_HRESOURCE hRt = { rt_m }; D3D10DDI_HRTRESOURCE nrt = { NULL };
    df.pfnCreateResource(hDev, &rd, hRt, nrt);

    D3D10DDIARG_CREATERENDERTARGETVIEW rtvd = {0};
    rtvd.hDrvResource = hRt; rtvd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; rtvd.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    void *rtv_m = calloc(1u, df.pfnCalcPrivateRenderTargetViewSize(hDev, &rtvd));
    D3D10DDI_HRENDERTARGETVIEW hRtv = { rtv_m }; D3D10DDI_HRTRENDERTARGETVIEW nrtv = { NULL };
    df.pfnCreateRenderTargetView(hDev, &rtvd, hRtv, nrtv);

    D3D10DDIARG_STAGE_IO_SIGNATURES sig = {0};
    void *vs_m = calloc(1u, df.pfnCalcPrivateShaderSize(hDev, (const UINT *)kBrutalVs40, &sig));
    void *ps_m = calloc(1u, df.pfnCalcPrivateShaderSize(hDev, (const UINT *)kBrutalPs40Single, &sig));
    D3D10DDI_HSHADER hVs = { vs_m }, hPs = { ps_m }; D3D10DDI_HRTSHADER nsh = { NULL };
    df.pfnCreateVertexShader(hDev, (const UINT *)kBrutalVs40, hVs, nsh, &sig);
    df.pfnCreatePixelShader(hDev, (const UINT *)kBrutalPs40Single, hPs, nsh, &sig);

    D3D10DDI_HDEPTHSTENCILVIEW ndsv = { NULL };
    df.pfnSetRenderTargets(hDev, &hRtv, 1u, 0u, ndsv);
    D3D10_DDI_VIEWPORT vp = { 0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 1.0f };
    df.pfnSetViewports(hDev, 1u, 0u, &vp);
    df.pfnIaSetTopology(hDev, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    df.pfnVsSetShader(hDev, hVs);
    df.pfnPsSetShader(hDev, hPs);

    FLOAT col[4] = { 0.1f, 0.8f, 0.3f, 1.0f };
    df.pfnClearRenderTargetView(hDev, hRtv, col);
    for (uint32_t i = 0u; i < draws; ++i) {
        df.pfnDraw(hDev, 3u, 0u);
        if ((i & 63u) == 63u) df.pfnFlush(hDev);
    }
    df.pfnFlush(hDev);
    const double total_ms = (BrutalNowUs() - t0) / 1000.0;

    df.pfnDestroyShader(hDev, hPs); free(ps_m);
    df.pfnDestroyShader(hDev, hVs); free(vs_m);
    df.pfnDestroyRenderTargetView(hDev, hRtv); free(rtv_m);
    df.pfnDestroyResource(hDev, hRt); free(rt_m);
    df.pfnDestroyDevice(hDev); free(dev_mem);
    af.pfnCloseAdapter(oa.hAdapter);
    FreeLibrary(mod);

    c->metrics.elapsed_ms    = total_ms;
    c->metrics.ops_completed = draws;
    c->metrics.ops_per_sec   = (total_ms > 0.0) ? ((double)draws * 1000.0 / total_ms) : 0.0;
    char msg[200];
    snprintf(msg, sizeof(msg), "%u Valhall v9 IDVS draws + ClearRTV via mali_d3d10_exp.dll", draws);
    BrutalFinishCase(rep, c, BRUTAL_PASS, msg);
}

/* ============================================================================
 * 5. DIRECT EXPERIMENTAL D3D9Ex UMD IN-PROCESS TORTURE (mali_d3d9_exp.dll)
 * ============================================================================ */
static __declspec(noinline) void RunExpD3D9(const BrutalConfig *cfg, BrutalReport *rep, bool use_mock)
{
    BrutalCaseResult *c = BrutalAddCase(rep, use_mock ? "MOCK-EXP" : "SILICON-EXP", "mali_d3d9_exp_ddi_brutal");
    char path[MAX_PATH];
    BuildDllPath(cfg, "mali_d3d9_exp.dll", path, sizeof(path));
    HMODULE mod = LoadLibraryA(path);
    if (!mod) {
        BrutalFinishCase(rep, c, BRUTAL_SKIP, "mali_d3d9_exp.dll not found in dll-dir");
        return;
    }
    PFN_OpenAdapter9 pOpen = (PFN_OpenAdapter9)(void *)GetProcAddress(mod, "OpenAdapter");
    if (!pOpen) { FreeLibrary(mod); BrutalFinishCase(rep, c, BRUTAL_FAIL, "OpenAdapter missing"); return; }

    D3DDDI_ADAPTERFUNCS af = {0};
    D3DDDIARG_OPENADAPTER oa = {0};
    oa.pAdapterFuncs = &af;
    if (FAILED(pOpen(&oa)) || !oa.hAdapter) { FreeLibrary(mod); BrutalFinishCase(rep, c, BRUTAL_FAIL, "OpenAdapter failed"); return; }

    static D3DDDI_DEVICEFUNCS df;
    memset(&df, 0, sizeof(df));
    D3DDDIARG_CREATEDEVICE cd = {0};
    cd.Interface = D3D_UMD_INTERFACE_VERSION;
    cd.pDeviceFuncs = &df;
    if (FAILED(af.pfnCreateDevice(oa.hAdapter, &cd)) || !cd.hDevice) {
        af.pfnCloseAdapter(oa.hAdapter); FreeLibrary(mod);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "CreateDevice(D3D9Ex) failed");
        return;
    }
    HANDLE hDev = cd.hDevice;

    const uint32_t draws = BrutalScale(cfg, 128u, 512u, 2048u, 6000u);
    const double t0 = BrutalNowUs();

    D3DDDI_SURFACEINFO si = { 256u, 256u, 1u, NULL, 0u, 0u };
    D3DDDIARG_CREATERESOURCE cr = {0};
    cr.Format = D3DDDIFMT_A8R8G8B8; cr.pSurfList = &si; cr.SurfCount = 1u; cr.MipLevels = 1u;
    df.pfnCreateResource(hDev, &cr); HANDLE hRt = cr.hResource;
    cr.hResource = NULL;
    df.pfnCreateResource(hDev, &cr); HANDLE hSrv = cr.hResource;
    cr.Format = D3DDDIFMT_D24S8; cr.hResource = NULL;
    df.pfnCreateResource(hDev, &cr); HANDLE hDs = cr.hResource;

    D3DDDI_SURFACEINFO bsi = { 4096u, 1u, 1u, NULL, 0u, 0u };
    cr.Format = D3DDDIFMT_UNKNOWN; cr.pSurfList = &bsi; cr.hResource = NULL;
    df.pfnCreateResource(hDev, &cr); HANDLE hVb = cr.hResource;
    cr.hResource = NULL;
    df.pfnCreateResource(hDev, &cr); HANDLE hIb = cr.hResource;

    D3DDDIARG_SETRENDERTARGET srt = { 0u, hRt, 0u };
    D3DDDIARG_SETDEPTHSTENCIL sds = { hDs };
    df.pfnSetRenderTarget(hDev, &srt);
    df.pfnSetDepthStencil(hDev, &sds);

    /* GPU Clear + Lock pixel verification */
    D3DDDIARG_CLEAR clr = { D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF336699u, 1.0f, 0u };
    df.pfnClear(hDev, &clr, 0u, NULL);
    D3DDDIARG_LOCK lk = {0}; lk.hResource = hRt;
    bool px_ok = false;
    if (SUCCEEDED(df.pfnLock(hDev, &lk)) && lk.pSurfData) {
        const uint32_t *p = (const uint32_t *)lk.pSurfData;
        px_ok = (p[0] == 0xFF336699u && p[128u * 256u + 128u] == 0xFF336699u);
        D3DDDIARG_UNLOCK ulk = { hRt, 0u, {0} };
        df.pfnUnlock(hDev, &ulk);
    }

    D3DDDIARG_BLT blt = {0}; blt.hSrcResource = hRt; blt.hDstResource = hSrv;
    df.pfnBlt(hDev, &blt);

    /* SM 3.0 shaders + DrawPrimitive / DrawIndexedPrimitive storm */
    const uint32_t vs30[] = { 0xFFFE0300u, 0x00000001u, 0x800F0000u, 0x90E40000u, 0x0000FFFFu };
    const uint32_t ps30[] = { 0xFFFF0300u, 0x00000001u, 0x800F0000u, 0xA0E40000u, 0x0000FFFFu };
    D3DDDIARG_CREATEVERTEXSHADERFUNC cvs = { sizeof(vs30), NULL };
    D3DDDIARG_CREATEPIXELSHADER      cps = { sizeof(ps30), NULL };
    df.pfnCreateVertexShaderFunc(hDev, &cvs, vs30);
    df.pfnCreatePixelShader(hDev, &cps, ps30);
    df.pfnSetVertexShaderFunc(hDev, cvs.ShaderHandle);
    df.pfnSetPixelShader(hDev, cps.ShaderHandle);

    D3DDDIARG_SETSTREAMSOURCE ss = { 0u, hVb, 0u, 16u };
    D3DDDIARG_SETINDICES      si_arg = { hIb, 2u };
    df.pfnSetStreamSource(hDev, &ss);
    df.pfnSetIndices(hDev, &si_arg);
    df.pfnSetTexture(hDev, 0u, hSrv);

    D3DDDIARG_DRAWPRIMITIVE        dp  = { D3DPT_TRIANGLELIST, 0u, 1u };
    D3DDDIARG_DRAWINDEXEDPRIMITIVE dip = { D3DPT_TRIANGLELIST, 0, 0u, 4u, 0u, 2u };
    for (uint32_t i = 0u; i < draws; ++i) {
        if ((i & 1u) == 0u) df.pfnDrawIndexedPrimitive(hDev, &dip);
        else                df.pfnDrawPrimitive(hDev, &dp, NULL);
        if ((i & 63u) == 63u) df.pfnFlush(hDev);
    }
    df.pfnFlush(hDev);
    const double total_ms = (BrutalNowUs() - t0) / 1000.0;

    df.pfnDeletePixelShader(hDev, cps.ShaderHandle);
    df.pfnDeleteVertexShaderFunc(hDev, cvs.ShaderHandle);
    df.pfnDestroyResource(hDev, hIb);
    df.pfnDestroyResource(hDev, hVb);
    df.pfnDestroyResource(hDev, hDs);
    df.pfnDestroyResource(hDev, hSrv);
    df.pfnDestroyResource(hDev, hRt);
    df.pfnDestroyDevice(hDev);
    af.pfnCloseAdapter(oa.hAdapter);
    FreeLibrary(mod);

    c->metrics.elapsed_ms    = total_ms;
    c->metrics.ops_completed = draws;
    c->metrics.ops_per_sec   = (total_ms > 0.0) ? ((double)draws * 1000.0 / total_ms) : 0.0;
    char msg[220];
    snprintf(msg, sizeof(msg),
             "%u SM 3.0 Valhall draws + GPU Blt, Clear readback=%s",
             draws, px_ok ? "EXACT(0xFF336699)" : "MISMATCH");
    BrutalFinishCase(rep, c, px_ok ? BRUTAL_PASS : BRUTAL_FAIL, msg);
}

/* ============================================================================
 * 6. DIRECT EXPERIMENTAL D3D12 UMD IN-PROCESS TORTURE (mali_d3d12_exp.dll)
 * ============================================================================ */
static __declspec(noinline) void RunExpD3D12(const BrutalConfig *cfg, BrutalReport *rep, bool use_mock)
{
    BrutalCaseResult *c = BrutalAddCase(rep, use_mock ? "MOCK-EXP" : "SILICON-EXP", "mali_d3d12_exp_ddi0050_brutal");
    char path[MAX_PATH];
    BuildDllPath(cfg, "mali_d3d12_exp.dll", path, sizeof(path));
    HMODULE mod = LoadLibraryA(path);
    if (!mod) {
        BrutalFinishCase(rep, c, BRUTAL_SKIP, "mali_d3d12_exp.dll not found in dll-dir");
        return;
    }
    PFN_OpenAdapter12 pOpen = (PFN_OpenAdapter12)(void *)GetProcAddress(mod, "OpenAdapter12");
    if (!pOpen) { FreeLibrary(mod); BrutalFinishCase(rep, c, BRUTAL_FAIL, "OpenAdapter12 missing"); return; }

    D3D12DDI_ADAPTERFUNCS af = {0};
    D3D12DDIARG_OPENADAPTER oa = {0};
    oa.pAdapterFuncs = &af;
    if (FAILED(pOpen(&oa))) { FreeLibrary(mod); BrutalFinishCase(rep, c, BRUTAL_FAIL, "OpenAdapter12 failed"); return; }

    D3D12DDI_SHADER_CAPS_0042 sh42 = {0};
    D3D12DDIARG_GETCAPS gc = { D3D12DDICAPS_TYPE_SHADER, NULL, &sh42, sizeof(sh42) };
    af.pfnGetCaps(oa.hAdapter, &gc);

    static D3D12DDI_DEVICE_FUNCS_CORE_0003 df03;
    static D3D12DDI_DEVICE_FUNCS_CORE_0050 df50;
    static D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 clf03;
    static D3D12DDI_COMMAND_LIST_FUNCS_3D_0040 clf40;
    static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 cqf;
    memset(&df03, 0, sizeof(df03));
    memset(&df50, 0, sizeof(df50));
    memset(&clf03, 0, sizeof(clf03));
    memset(&clf40, 0, sizeof(clf40));
    memset(&cqf, 0, sizeof(cqf));
    D3D12DDI_HRTTABLE nrt = { NULL };
    bool ok = SUCCEEDED(af.pfnFillDDITable(oa.hAdapter, D3D12DDI_TABLE_TYPE_DEVICE_CORE, &df03, sizeof(df03), 0u, nrt)) &&
              SUCCEEDED(af.pfnFillDDITable(oa.hAdapter, D3D12DDI_TABLE_TYPE_DEVICE_CORE, &df50, sizeof(df50), 0u, nrt)) &&
              SUCCEEDED(af.pfnFillDDITable(oa.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &clf03, sizeof(clf03), 0u, nrt)) &&
              SUCCEEDED(af.pfnFillDDITable(oa.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &clf40, sizeof(clf40), 0u, nrt)) &&
              SUCCEEDED(af.pfnFillDDITable(oa.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D, &cqf, sizeof(cqf), 0u, nrt)) &&
              df50.pfnCreateSchedulingGroup != NULL && clf40.pfnWriteBufferImmediate != NULL;

    D3D12DDIARG_CALCPRIVATEDEVICESIZE dsz = { D3D12DDI_INTERFACE_VERSION, 0u, D3D12DDI_CREATE_DEVICE_FLAG_NONE };
    void *dev_mem = calloc(1u, af.pfnCalcPrivateDeviceSize(oa.hAdapter, &dsz));
    D3D12DDIARG_CREATEDEVICE_0003 cd = {0};
    cd.Interface = D3D12DDI_INTERFACE_VERSION;
    cd.hDrvDevice.pDrvPrivate = dev_mem;
    ok = ok && dev_mem && SUCCEEDED(af.pfnCreateDevice(oa.hAdapter, &cd));
    if (!ok) {
        free(dev_mem); af.pfnCloseAdapter(oa.hAdapter); FreeLibrary(mod);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "D3D12 DDI 0050/0003 CreateDevice failed");
        return;
    }
    D3D12DDI_HDEVICE hDev = cd.hDrvDevice;

    const uint32_t submits = BrutalScale(cfg, 64u, 200u, 600u, 1500u);
    const double t0 = BrutalNowUs();

    /* Create Command Queue (0050), Allocator, Command List (0003), Buffers */
    D3D12DDIARG_CREATECOMMANDQUEUE_0050 qarg = {0};
    qarg.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    qarg.NodeMask = 1u;
    void *q_m = calloc(1u, df50.pfnCalcPrivateCommandQueueSize(hDev, &qarg));
    D3D12DDI_HCOMMANDQUEUE hQ = { q_m }; D3D12DDI_HRTCOMMANDQUEUE nrtq = { NULL };
    ok = ok && SUCCEEDED(df50.pfnCreateCommandQueue(hDev, &qarg, hQ, nrtq));

    D3D12DDIARG_CREATECOMMANDALLOCATOR ca_arg = {0};
    ca_arg.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
    ca_arg.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    void *ca_m = calloc(1u, df03.pfnCalcPrivateCommandAllocatorSize(hDev, &ca_arg));
    ca_arg.hDrvCommandAllocator.pDrvPrivate = ca_m;
    ok = ok && SUCCEEDED(df03.pfnCreateCommandAllocator(hDev, &ca_arg));

    D3D12DDIARG_CREATE_COMMAND_LIST_0001 cl_arg = {0};
    cl_arg.hDrvCommandAllocator = ca_arg.hDrvCommandAllocator;
    cl_arg.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
    cl_arg.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    void *cl_m = calloc(1u, df03.pfnCalcPrivateCommandListSize(hDev, &cl_arg));
    cl_arg.hDrvCommandList.pDrvPrivate = cl_m;
    D3D12DDI_HCOMMANDLIST hCl = cl_arg.hDrvCommandList;
    ok = ok && SUCCEEDED(df03.pfnCreateCommandList(hDev, &cl_arg));

    D3D12DDIARG_CREATEHEAP_0001 hd;
    memset(&hd, 0, sizeof(hd));
    hd.ByteSize = 65536ull; hd.Alignment = 4096ull;
    hd.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
    hd.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
    D3D12DDIARG_CREATERESOURCE_0003 bd = {0};
    bd.ResourceType = D3D12DDI_RT_BUFFER; bd.Width = 65536ull; bd.Height = 1u; bd.DepthOrArraySize = 1u;
    bd.MipLevels = 1u; bd.SampleDesc.Count = 1u; bd.Layout = D3D12DDI_TL_ROW_MAJOR;
    D3D12DDI_HEAP_AND_RESOURCE_SIZES hrs = df03.pfnCalcPrivateHeapAndResourceSizes(hDev, &hd, &bd);
    void *hA_m = calloc(1u, hrs.Heap), *rA_m = calloc(1u, hrs.Resource);
    void *hB_m = calloc(1u, hrs.Heap), *rB_m = calloc(1u, hrs.Resource);
    D3D12DDI_HHEAP hHeapA = { hA_m }, hHeapB = { hB_m };
    D3D12DDI_HRESOURCE hResA = { rA_m }, hResB = { rB_m };
    D3D12DDI_HRTRESOURCE nrtres = { NULL };
    ok = ok && SUCCEEDED(df03.pfnCreateHeapAndResource(hDev, &hd, hHeapA, nrtres, &bd, NULL, hResA)) &&
               SUCCEEDED(df03.pfnCreateHeapAndResource(hDev, &hd, hHeapB, nrtres, &bd, NULL, hResB));

    void *pA = NULL, *pB = NULL;
    ok = ok && SUCCEEDED(df03.pfnMapHeap(hDev, hHeapA, &pA)) &&
               SUCCEEDED(df03.pfnMapHeap(hDev, hHeapB, &pB)) && pA && pB;
    if (ok) {
        uint32_t *uA = (uint32_t *)pA;
        for (uint32_t k = 0u; k < 16384u; ++k) uA[k] = 0xD3120000u ^ k;
        memset(pB, 0, 65536u);
    }
    df03.pfnUnmapHeap(hDev, hHeapB);
    df03.pfnUnmapHeap(hDev, hHeapA);

    /* Create Root Signature + Compiled VS/PS/CS + Graphics PSO + Compute PSO + Fence */
    D3D12DDI_ROOT_SIGNATURE rs_inner = { 0u, NULL, 0u, NULL, D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
    D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 rs_arg = { &rs_inner, 1u };
    void *rs_m = calloc(1u, df03.pfnCalcPrivateRootSignatureSize(hDev, &rs_arg));
    D3D12DDI_HROOTSIGNATURE hRS = { rs_m };
    ok = ok && SUCCEEDED(df03.pfnCreateRootSignature(hDev, &rs_arg, hRS));

    D3D12DDIARG_STAGE_IO_SIGNATURES sh_sigs = {0};
    static const UINT kMinCs51[4] = { (5u << 16) | 0x51u, 4u, 0u, 0u };
    void *vs_m = calloc(1u, df03.pfnCalcPrivateShaderSize(hDev, (const UINT *)kBrutalVs40, hRS, &sh_sigs));
    void *ps_m = calloc(1u, df03.pfnCalcPrivateShaderSize(hDev, (const UINT *)kBrutalPs40Single, hRS, &sh_sigs));
    void *cs_m = calloc(1u, df03.pfnCalcPrivateShaderSize(hDev, kMinCs51, hRS, &sh_sigs));
    D3D12DDI_HSHADER hVS = { vs_m }, hPS = { ps_m }, hCS = { cs_m };
    df03.pfnCreateVertexShader(hDev, (const UINT *)kBrutalVs40, hRS, hVS, &sh_sigs, D3D12DDI_CREATE_SHADER_FLAG_NONE);
    df03.pfnCreatePixelShader(hDev, (const UINT *)kBrutalPs40Single, hRS, hPS, &sh_sigs, D3D12DDI_CREATE_SHADER_FLAG_NONE);
    df03.pfnCreateComputeShader(hDev, kMinCs51, hRS, hCS, D3D12DDI_CREATE_SHADER_FLAG_NONE);

    D3D12DDIARG_CREATE_PIPELINE_STATE_0001 gpso_arg = {0};
    void *gpso_m = calloc(1u, df03.pfnCalcPrivatePipelineStateSize(hDev, &gpso_arg));
    gpso_arg.hDrvPipelineState.pDrvPrivate = gpso_m;
    gpso_arg.hVertexShader = hVS; gpso_arg.hPixelShader = hPS; gpso_arg.hRootSignature = hRS;
    gpso_arg.NumRenderTargets = 1u; gpso_arg.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
    gpso_arg.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    ok = ok && SUCCEEDED(df03.pfnCreatePipelineState(hDev, &gpso_arg));

    D3D12DDIARG_CREATE_PIPELINE_STATE_0001 cpso_arg = {0};
    void *cpso_m = calloc(1u, df03.pfnCalcPrivatePipelineStateSize(hDev, &cpso_arg));
    cpso_arg.hDrvPipelineState.pDrvPrivate = cpso_m;
    cpso_arg.hComputeShader = hCS; cpso_arg.hRootSignature = hRS;
    ok = ok && SUCCEEDED(df03.pfnCreatePipelineState(hDev, &cpso_arg));

    D3D12DDI_FENCE f_item = { { 0ull }, { 0ull }, D3D12DDI_FENCE_FLAG_NONE };
    D3D12DDIARG_CREATE_FENCE f_arg = { 1u, &f_item };
    void *f_m = calloc(1u, df03.pfnCalcPrivateFenceSize(hDev, &f_arg));
    D3D12DDI_HFENCE hFence = { f_m };
    ok = ok && SUCCEEDED(df03.pfnCreateFence(hDev, hFence, &f_arg));

    D3D12DDIARG_RESETCOMMANDLIST rst;
    memset(&rst, 0, sizeof(rst));
    rst.hDrvCommandAllocator = ca_arg.hDrvCommandAllocator;
    D3D12DDIARG_BUFFER_PLACEMENT dst_pl = { { { hResB, 0ull } } };
    D3D12DDIARG_BUFFER_PLACEMENT src_pl = { { { hResA, 0ull } } };
    for (uint32_t i = 0u; i < submits && ok; ++i) {
        clf03.pfnResetCommandList(hCl, &rst);
        clf03.pfnCopyBufferRegion(hCl, dst_pl, src_pl, 65536ull);
        clf03.pfnSetPipelineState(hCl, gpso_arg.hDrvPipelineState);
        clf03.pfnSetGraphicsRootSignature(hCl, hRS);
        clf03.pfnIaSetTopology(hCl, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        clf03.pfnDrawInstanced(hCl, 3u, 1u, 0u, 0u);
        clf03.pfnSetPipelineState(hCl, cpso_arg.hDrvPipelineState);
        clf03.pfnDispatch(hCl, 4u, 1u, 1u);
        clf03.pfnCloseCommandList(hCl);
        cqf.pfnExecuteCommandLists(hQ, 1u, &hCl);
    }
    D3D12DDIARG_FENCE_OPERATION fop = { hFence, 1ull, 0u };
    if (ok) cqf.pfnSignalFence(hQ, &fop);
    const double total_ms = (BrutalNowUs() - t0) / 1000.0;

    uint32_t bad = 0u;
    void *pB_rb = NULL;
    if (ok && SUCCEEDED(df03.pfnMapHeap(hDev, hHeapB, &pB_rb)) && pB_rb) {
        const uint32_t *uB = (const uint32_t *)pB_rb;
        if (uB[0] != 0xD3120000u || uB[16383] != (0xD3120000u ^ 16383u)) bad++;
        df03.pfnUnmapHeap(hDev, hHeapB);
    } else if (ok) {
        bad++;
    }

    df03.pfnDestroyFence(hDev, hFence); free(f_m);
    df03.pfnDestroyPipelineState(hDev, cpso_arg.hDrvPipelineState); free(cpso_m);
    df03.pfnDestroyPipelineState(hDev, gpso_arg.hDrvPipelineState); free(gpso_m);
    df03.pfnDestroyShader(hDev, hCS); free(cs_m);
    df03.pfnDestroyShader(hDev, hPS); free(ps_m);
    df03.pfnDestroyShader(hDev, hVS); free(vs_m);
    df03.pfnDestroyRootSignature(hDev, hRS); free(rs_m);
    df03.pfnDestroyHeapAndResource(hDev, hHeapB, hResB); free(rB_m); free(hB_m);
    df03.pfnDestroyHeapAndResource(hDev, hHeapA, hResA); free(rA_m); free(hA_m);
    df03.pfnDestroyCommandList(hDev, hCl); free(cl_m);
    df03.pfnDestroyCommandAllocator(hDev, ca_arg.hDrvCommandAllocator); free(ca_m);
    df03.pfnDestroyCommandQueue(hDev, hQ); free(q_m);
    af.pfnDestroyDevice(hDev); free(dev_mem);
    af.pfnCloseAdapter(oa.hAdapter);
    FreeLibrary(mod);

    c->metrics.elapsed_ms    = total_ms;
    c->metrics.ops_completed = submits;
    c->metrics.ops_per_sec   = (total_ms > 0.0) ? ((double)submits * 1000.0 / total_ms) : 0.0;
    char msg[240];
    snprintf(msg, sizeof(msg),
             "%u DDI-0050 CL executes (64KiB Copy+Draw+Dispatch), bad=%u, DirectML FP16=%u Wave=%u",
             submits, bad, sh42.Native16BitOps ? 1u : 0u, sh42.WaveLaneCountMin);
    BrutalFinishCase(rep, c, (ok && bad == 0u) ? BRUTAL_PASS : BRUTAL_FAIL, msg);
}

void BrutalRunSiliconExpSuite(const BrutalConfig *cfg, BrutalReport *rep, bool use_mock)
{
    if (!cfg || !rep) return;
    SetEnvironmentVariableA("MALI_EXP_BACKEND", use_mock ? "mock" : "wddm");
    if (cfg->api_mask & BRUTAL_API_SWGAP)   RunSwGapProfiler(cfg, rep, use_mock);
    if (cfg->api_mask & BRUTAL_API_BLITTER) RunValhallBlitterBrutal(cfg, rep, use_mock);
    if (cfg->api_mask & BRUTAL_API_D3D11)   RunExpD3D11(cfg, rep, use_mock);
    if (cfg->api_mask & BRUTAL_API_D3D10)   RunExpD3D10(cfg, rep, use_mock);
    if (cfg->api_mask & BRUTAL_API_D3D9)    RunExpD3D9(cfg, rep, use_mock);
    if (cfg->api_mask & BRUTAL_API_D3D12)   RunExpD3D12(cfg, rep, use_mock);
}
