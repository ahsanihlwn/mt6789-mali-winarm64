/* SPDX-License-Identifier: MIT */
/*
 * test_gpu_bridge.c - Host validation suite for shared gpu-bridge:
 *   1. Valhall v9 128-byte JM job chain builder & alignment validator
 *   2. DXGI format mapping, BCn subresource footprint, and WDDM shared surface checks
 *   3. DXBC (SM 4/5) + DXIL (SM 6.x) + raw DDI token shader parser
 *   4. Mock WDDM KMT backend (BO alloc/free, WRITE_VALUE ZERO, RenderPair, Batch, Fence)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mali_gpu_bridge.h"
#include "mali_valhall_jm.h"
#include "mali_dxgi_formats.h"
#include "mali_shader_ir.h"
#include "mali_wddm_runtime_cb.h"
#include "../../wddm/include/mali_wddm_allocation.h"

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s (line %d): %s\n", __FILE__, __LINE__, (msg)); \
        return 1; \
    } \
} while (0)

static int TestValhallJm(void)
{
    uint8_t buf[1024];
    memset(buf, 0, sizeof(buf));
    const uint64_t gpu_va = 0x10000000ull;

    /* Must reject misaligned GPU VA (not 128-byte aligned). */
    MaliValhallChain bad;
    CHECK(!MaliValhallChainInit(&bad, buf, gpu_va + 64ull, sizeof(buf)),
          "Misaligned 64B GPU VA must be rejected");

    MaliValhallChain ch;
    CHECK(MaliValhallChainInit(&ch, buf, gpu_va, sizeof(buf)), "Chain init");
    uint16_t j1 = MaliValhallEmitNull(&ch, 0u, false);
    uint16_t j2 = MaliValhallEmitCacheFlush(&ch, j1, true);
    uint16_t j3 = MaliValhallEmitWriteValueZero(&ch, gpu_va + 0x8000ull, j2, true);

    MaliValhallComputeDesc cd;
    memset(&cd, 0, sizeof(cd));
    cd.wg_size_x = 8u; cd.wg_size_y = 8u; cd.wg_size_z = 1u;
    cd.num_groups_x = 4u; cd.num_groups_y = 4u; cd.num_groups_z = 1u;
    cd.shader_desc_va = 0x20000000ull;
    cd.dep1 = j3;
    cd.barrier = true;
    uint16_t j4 = MaliValhallEmitCompute(&ch, &cd);

    CHECK(j1 == 1u && j2 == 2u && j3 == 3u && j4 == 4u, "Sequential 1-based job indices");
    CHECK(MaliValhallChainCount(&ch) == 4u, "4 jobs emitted");
    CHECK(MaliValhallChainHeadVa(&ch) == gpu_va, "Head VA matches base");

    uint32_t validated = 0u;
    CHECK(MaliValhallValidateChain(buf, gpu_va, sizeof(buf), &validated), "Validate 128B chain");
    CHECK(validated == 4u, "Validator walked all 4 jobs");

    /* Corrupt next pointer to a 64-byte offset -> validator must reject! */
    uint32_t *w0 = (uint32_t *)buf;
    w0[6] = (uint32_t)(gpu_va + 64ull);
    CHECK(!MaliValhallValidateChain(buf, gpu_va, sizeof(buf), &validated),
          "Validator must reject 64B stride link");

    printf("  [PASS] Valhall v9 128B JM descriptor builder & validator\n");
    return 0;
}

static int TestDxgiFormats(void)
{
    const MaliDxgiFormatInfo *bgra = MaliDxgiGetFormatInfo(87u);
    CHECK(bgra != NULL && bgra->block_bytes == 4u && bgra->vk_format == 44u, "BGRA8 info");
    CHECK(MaliDxgiIsWddmSharedSurfaceFormat(87u), "BGRA8 is WDDM shared surface");
    CHECK(MaliDxgiIsWddmSharedSurfaceFormat(28u), "RGBA8 is WDDM shared surface");
    CHECK(!MaliDxgiIsWddmSharedSurfaceFormat(40u), "D32F is not shared BGRA surface");

    MaliSubresourceLayout sub;
    CHECK(MaliDxgiCalcSubresourceLayout(87u, 100u, 50u, 1u, 0u, 64u, &sub), "BGRA8 layout");
    CHECK(sub.row_pitch == 448u, "100*4=400 aligned to 64 => 448");
    CHECK(sub.total_bytes == 448ull * 50ull, "Total bytes matches");

    MaliSubresourceLayout bc7;
    CHECK(MaliDxgiCalcSubresourceLayout(98u, 16u, 16u, 1u, 0u, 64u, &bc7), "BC7 layout");
    CHECK(bc7.row_pitch == 64u && bc7.total_bytes == 256ull, "BC7 4x4 blocks");

    CHECK(MaliDxgiFormatSupportD3D10(28u) != 0u, "D3D10 RGBA8 support");
    CHECK((MaliDxgiFormatSupportD3D11(28u) & 0x02000000u) != 0u, "D3D11 RGBA8 typed UAV");
    CHECK(MaliDxgiFormatSupportD3D12(28u) != 0u, "D3D12 RGBA8 support");

    printf("  [PASS] DXGI format mapping & subresource math\n");
    return 0;
}

static int TestShaderIr(void)
{
    /* Build minimal DXBC container with SHEX chunk (CS 5.0). */
    uint8_t dxbc[128];
    memset(dxbc, 0, sizeof(dxbc));
    uint32_t *d = (uint32_t *)dxbc;
    d[0] = 0x43425844u; /* 'DXBC' */
    d[5] = 1u;          /* version */
    d[6] = 64u;         /* total size */
    d[7] = 1u;          /* chunk count */
    d[8] = 36u;         /* chunk[0] offset */
    /* Chunk header at byte 36 (dword 9): 'SHEX', size=20 */
    d[9]  = 0x58454853u; /* 'SHEX' */
    d[10] = 20u;
    /* Program token: type=5 (CS), major=5, minor=0 */
    d[11] = (5u << 16) | (5u << 4) | 0u;
    d[12] = 5u; /* dword count */

    MaliShaderProgramInfo info;
    CHECK(MaliShaderParseBytecode(dxbc, 64u, MALI_SHADER_STAGE_UNKNOWN, &info), "Parse DXBC");
    CHECK(info.format == MALI_SHADER_FMT_DXBC, "Format is DXBC");
    CHECK(info.stage == MALI_SHADER_STAGE_COMPUTE, "Stage is Compute");
    CHECK(info.major_version == 5u && info.minor_version == 0u, "SM 5.0");
    CHECK(info.has_shex && !info.has_dxil, "Has SHEX");
    CHECK(info.bytecode_hash != 0ull, "Non-zero FNV-1a hash");

    /* Build minimal DXIL container (SM 6.0 PS). */
    uint8_t dxil[128];
    memset(dxil, 0, sizeof(dxil));
    uint32_t *x = (uint32_t *)dxil;
    x[0] = 0x43425844u;
    x[5] = 1u;
    x[6] = 72u;
    x[7] = 1u;
    x[8] = 36u;
    x[9]  = 0x4C495844u; /* 'DXIL' */
    x[10] = 28u;
    x[11] = (0u << 16) | (6u << 4) | 0u; /* PS 6.0 */
    x[12] = 7u;

    MaliShaderProgramInfo dinfo;
    CHECK(MaliShaderParseBytecode(dxil, 72u, MALI_SHADER_STAGE_UNKNOWN, &dinfo), "Parse DXIL");
    CHECK(dinfo.format == MALI_SHADER_FMT_DXIL && dinfo.has_dxil, "Format is DXIL");
    CHECK(dinfo.stage == MALI_SHADER_STAGE_PIXEL && dinfo.major_version == 6u, "PS SM 6.0");

    printf("  [PASS] DXBC + DXIL shader IR container parser\n");
    return 0;
}

static int TestMockBridge(void)
{
    MaliGpuBridge *b = MaliGpuBridgeCreateMock();
    CHECK(b != NULL, "Create mock bridge");

    MaliGpuProps props;
    CHECK(MaliGpuBridgeGetProps(b, &props), "Get props");
    CHECK(props.gpu_id == MALI_GPU_ID_G57_VALHALL_R0P0, "Mali-G57 Valhall r0p0 ID");
    CHECK(props.gpu_va_bits == 48u && props.timestamp_hz == MALI_GPU_TIMESTAMP_HZ, "48-bit VA & 26MHz");
    CHECK(props.supports_atomic_pair && props.supports_batch_pair, "Render pair & batch caps");

    /* Allocate JC BO + target buffer BO. */
    MaliGpuBo jc_bo, dst_bo;
    CHECK(MaliGpuBridgeAllocBo(b, 4096ull, MALI_BO_FLAG_CPU_VISIBLE, &jc_bo), "Alloc JC BO");
    CHECK(MaliGpuBridgeAllocBo(b, 4096ull, MALI_BO_FLAG_CPU_VISIBLE, &dst_bo), "Alloc target BO");
    CHECK((jc_bo.gpu_va & 0x7Full) == 0ull, "JC BO GPU VA 128B aligned");

    /* Fill target with sentinel, then emit WRITE_VALUE ZERO job and execute on mock GPU! */
    uint64_t *target = (uint64_t *)dst_bo.cpu_va;
    *target = 0xDEADBEEFCAFEBABEull;

    MaliValhallChain ch;
    CHECK(MaliValhallChainInit(&ch, jc_bo.cpu_va, jc_bo.gpu_va, (uint32_t)jc_bo.size), "Init JC");
    CHECK(MaliValhallEmitWriteValueZero(&ch, dst_bo.gpu_va, 0u, true) == 1u, "Emit WRITE_VALUE ZERO");

    uint32_t handles[2] = { jc_bo.handle, dst_bo.handle };
    MaliGpuFence fence;
    CHECK(MaliGpuBridgeSubmitNode(b, MALI_GPU_NODE_COMPUTE_TILER,
                                  MaliValhallChainHeadVa(&ch), handles, 2u, &fence),
          "Submit WRITE_VALUE ZERO");
    CHECK(MaliGpuBridgeWaitFence(b, &fence, 1000u) == MALI_BRIDGE_WAIT_OK, "Wait fence");
    CHECK(*target == 0ull, "Mock GPU executed WRITE_VALUE ZERO -> target zeroed!");

    /* Submit atomic render pair & batch. */
    MaliGpuBo pair_bo;
    CHECK(MaliGpuBridgeAllocBo(b, 4096ull, MALI_BO_FLAG_CPU_VISIBLE, &pair_bo), "Alloc pair BO");
    MaliValhallChain tch, fch;
    CHECK(MaliValhallChainInit(&tch, pair_bo.cpu_va, pair_bo.gpu_va, 128u), "Init tiler JC");
    CHECK(MaliValhallChainInit(&fch, (uint8_t *)pair_bo.cpu_va + 128u, pair_bo.gpu_va + 128u, 128u), "Init frag JC");
    MaliValhallTilerDesc td; memset(&td, 0, sizeof(td)); td.vertex_count = 3u; td.instance_count = 1u;
    MaliValhallFragmentDesc fd; memset(&fd, 0, sizeof(fd));
    fd.max_tile_x = 7u; fd.max_tile_y = 7u; fd.framebuffer_desc_va = dst_bo.gpu_va;
    CHECK(MaliValhallEmitTiler(&tch, &td) == 1u, "Emit Tiler");
    CHECK(MaliValhallEmitFragment(&fch, &fd) == 1u, "Emit Fragment");
    CHECK(MaliGpuBridgeSubmitRenderPair(b, MaliValhallChainHeadVa(&tch), MaliValhallChainHeadVa(&fch),
                                        &pair_bo.handle, 1u, &fence), "Submit atomic render pair");

    MaliGpuRenderPair pairs[2] = {
        { MaliValhallChainHeadVa(&tch), MaliValhallChainHeadVa(&fch) },
        { MaliValhallChainHeadVa(&tch), MaliValhallChainHeadVa(&fch) }
    };
    CHECK(MaliGpuBridgeSubmitRenderBatch(b, pairs, 2u, &fence), "Submit render pair batch");
    CHECK(MaliGpuBridgeDrain(b, 1000u) == MALI_BRIDGE_WAIT_OK, "Drain");

    /* Shared BGRA surface test. */
    MaliGpuBo surf;
    CHECK(MaliGpuBridgeAllocSharedSurface(b, 256u, 256u, 87u, &surf), "Alloc shared BGRA");
    CHECK(surf.row_pitch == 1024u && surf.size >= 256ull * 1024ull, "Shared BGRA pitch");

    /* Free all BOs and verify zero leaks. */
    CHECK(MaliGpuBridgeFreeBo(b, &surf), "Free shared surf");
    CHECK(MaliGpuBridgeFreeBo(b, &pair_bo), "Free pair BO");
    CHECK(MaliGpuBridgeFreeBo(b, &dst_bo), "Free dst BO");
    CHECK(MaliGpuBridgeFreeBo(b, &jc_bo), "Free jc BO");
    CHECK(b->stats.bos_allocated == b->stats.bos_freed && b->stats.bytes_live == 0ull,
          "Zero BO leaks");

    MaliGpuBridgeDestroy(b);
    printf("  [PASS] Mock WDDM KMT bridge (WRITE_VALUE ZERO, RenderPair, Batch, 0 leaks)\n");
    return 0;
}

/* ---- Mock WDDM 2.9 runtime callback harness for MaliWddmRuntimeCtx ---- */
typedef struct MockWddmRtState {
    uint32_t alloc_count;
    uint32_t dealloc_count;
    uint32_t map_count;
    uint32_t unmap_count;
    uint32_t resident_count;
    uint32_t lock_count;
    uint32_t unlock_count;
    uint32_t invalidate_count;
    uint32_t paging_create_count;
    uint32_t paging_destroy_count;
    uint32_t ctx_create_count;
    uint32_t ctx_destroy_count;
    uint32_t last_alloc_priv_size;
    uint32_t last_alloc_segment;
    uint32_t last_alloc_primary_flag;
    uint64_t paging_fence_mem;
    uint8_t  backing_buf[4096];
} MockWddmRtState;

static MockWddmRtState g_mock_rt;

static HRESULT APIENTRY MockQueryAdapterInfoCb(HANDLE hAdapter, const D3DDDICB_QUERYADAPTERINFO *pData)
{
    (void)hAdapter;
    if (!pData || !pData->pPrivateDriverData ||
        pData->PrivateDriverDataSize < sizeof(MALI_WDDM_UMD_PRIVATE_INFO))
        return E_INVALIDARG;
    MALI_WDDM_UMD_PRIVATE_INFO *info = (MALI_WDDM_UMD_PRIVATE_INFO *)pData->pPrivateDriverData;
    memset(info, 0, sizeof(*info));
    info->Version            = 1u;
    info->Size               = sizeof(*info);
    info->ScanoutMagic       = MALI_WDDM_SCANOUT_INFO_MAGIC;
    info->Width              = 1920u;
    info->Height             = 1200u;
    info->Pitch              = 7680u;
    info->RefreshNumerator   = 60u;
    info->RefreshDenominator = 1u;
    return S_OK;
}

static HRESULT APIENTRY MockAllocateCb(HANDLE hDevice, D3DDDICB_ALLOCATE *pData)
{
    (void)hDevice;
    if (!pData || pData->NumAllocations != 1u || !pData->pAllocationInfo2)
        return E_INVALIDARG;
    D3DDDI_ALLOCATIONINFO2 *info = &pData->pAllocationInfo2[0];
    g_mock_rt.alloc_count++;
    g_mock_rt.last_alloc_priv_size    = info->PrivateDriverDataSize;
    g_mock_rt.last_alloc_primary_flag = info->Flags.Primary;
    if (info->pPrivateDriverData && info->PrivateDriverDataSize >= sizeof(MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA)) {
        const MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA *base =
            (const MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA *)info->pPrivateDriverData;
        g_mock_rt.last_alloc_segment = base->SegmentId;
    }
    info->hAllocation = 0x5000u + g_mock_rt.alloc_count;
    pData->hKMResource = 0x6000u + g_mock_rt.alloc_count;
    return S_OK;
}

static HRESULT APIENTRY MockDeallocateCb(HANDLE hDevice, const D3DDDICB_DEALLOCATE *pData)
{
    (void)hDevice; (void)pData;
    g_mock_rt.dealloc_count++;
    return S_OK;
}

static HRESULT APIENTRY MockCreatePagingQueueCb(HANDLE hDevice, D3DDDICB_CREATEPAGINGQUEUE *pData)
{
    (void)hDevice;
    g_mock_rt.paging_create_count++;
    g_mock_rt.paging_fence_mem = 100ull;
    pData->hPagingQueue = 0x7001u;
    pData->hSyncObject  = 0x7002u;
    pData->FenceValueCPUVirtualAddress = &g_mock_rt.paging_fence_mem;
    return S_OK;
}

static HRESULT APIENTRY MockDestroyPagingQueueCb(HANDLE hDevice, const D3DDDI_DESTROYPAGINGQUEUE *pData)
{
    (void)hDevice; (void)pData;
    g_mock_rt.paging_destroy_count++;
    return S_OK;
}

static HRESULT APIENTRY MockMapGpuVaCb(HANDLE hDevice, D3DDDI_MAPGPUVIRTUALADDRESS *pData)
{
    (void)hDevice;
    g_mock_rt.map_count++;
    pData->VirtualAddress   = 0x0000004000000000ull + ((uint64_t)g_mock_rt.map_count << 24);
    pData->PagingFenceValue = 10ull;
    return S_OK;
}

static HRESULT APIENTRY MockFreeGpuVaCb(HANDLE hDevice, const D3DDDICB_FREEGPUVIRTUALADDRESS *pData)
{
    (void)hDevice; (void)pData;
    g_mock_rt.unmap_count++;
    return S_OK;
}

static HRESULT APIENTRY MockMakeResidentCb(HANDLE hDevice, D3DDDI_MAKERESIDENT *pData)
{
    (void)hDevice;
    g_mock_rt.resident_count++;
    pData->PagingFenceValue = 10ull;
    return S_OK;
}

static HRESULT APIENTRY MockLock2Cb(HANDLE hDevice, D3DDDICB_LOCK2 *pData)
{
    (void)hDevice;
    g_mock_rt.lock_count++;
    pData->pData = g_mock_rt.backing_buf;
    return S_OK;
}

static HRESULT APIENTRY MockUnlock2Cb(HANDLE hDevice, const D3DDDICB_UNLOCK2 *pData)
{
    (void)hDevice; (void)pData;
    g_mock_rt.unlock_count++;
    return S_OK;
}

static HRESULT APIENTRY MockInvalidateCacheCb(HANDLE hDevice, const D3DDDICB_INVALIDATECACHE *pData)
{
    (void)hDevice; (void)pData;
    g_mock_rt.invalidate_count++;
    return S_OK;
}

static HRESULT APIENTRY MockCreateContextVirtualCb(HANDLE hDevice, D3DDDICB_CREATECONTEXTVIRTUAL *pData)
{
    (void)hDevice;
    g_mock_rt.ctx_create_count++;
    pData->hContext = (HANDLE)(uintptr_t)0x8001u;
    return S_OK;
}

static HRESULT APIENTRY MockDestroyContextCb(HANDLE hDevice, const D3DDDICB_DESTROYCONTEXT *pData)
{
    (void)hDevice; (void)pData;
    g_mock_rt.ctx_destroy_count++;
    return S_OK;
}

static int TestWddmRuntimeBridge(void)
{
    memset(&g_mock_rt, 0, sizeof(g_mock_rt));
    MaliGpuBridge *b = MaliGpuBridgeCreateMock();
    CHECK(b != NULL, "Create mock bridge for runtime test");

    /* 1. Scanout discovery via AdapterCallbacks */
    D3DDDI_ADAPTERCALLBACKS ad_cb;
    memset(&ad_cb, 0, sizeof(ad_cb));
    ad_cb.pfnQueryAdapterInfoCb = MockQueryAdapterInfoCb;
    MaliWddmScanoutInfo scanout;
    CHECK(MaliWddmRuntimeQueryScanout((HANDLE)(uintptr_t)0x1111u, &ad_cb, &scanout), "QueryScanout");
    CHECK(scanout.valid && scanout.width == 1920u && scanout.height == 1200u && scanout.pitch == 7680u,
          "Scanout geometry 1920x1200 pitch=7680");

    /* 2. Init runtime context */
    D3DDDI_DEVICECALLBACKS kt;
    memset(&kt, 0, sizeof(kt));
    kt.pfnAllocateCb              = MockAllocateCb;
    kt.pfnDeallocateCb            = MockDeallocateCb;
    kt.pfnCreatePagingQueueCb     = MockCreatePagingQueueCb;
    kt.pfnDestroyPagingQueueCb    = MockDestroyPagingQueueCb;
    kt.pfnMapGpuVirtualAddressCb  = MockMapGpuVaCb;
    kt.pfnFreeGpuVirtualAddressCb = MockFreeGpuVaCb;
    kt.pfnMakeResidentCb          = MockMakeResidentCb;
    kt.pfnLock2Cb                 = MockLock2Cb;
    kt.pfnUnlock2Cb               = MockUnlock2Cb;
    kt.pfnInvalidateCacheCb       = MockInvalidateCacheCb;
    kt.pfnCreateContextVirtualCb  = MockCreateContextVirtualCb;
    kt.pfnDestroyContextCb        = MockDestroyContextCb;

    MaliWddmRuntimeCtx rt;
    MaliWddmRuntimeInit(&rt, b, (HANDLE)(uintptr_t)0x2222u, &kt, &scanout);
    CHECK(rt.has_alloc_cb && rt.has_paging_cb && rt.has_context_cb, "All runtime callback flags set");

    /* 3. Allocate scanout Primary surface (must use MALI_WDDM_PRIMARY_ALLOCATION on segment 2) */
    MaliGpuBo primary_bo;
    CHECK(MaliWddmRuntimeAllocSurface(&rt, (HANDLE)(uintptr_t)0x3001u, 1920u, 1200u, 87u, true, true, &primary_bo),
          "Alloc Primary scanout surface");
    CHECK(g_mock_rt.last_alloc_priv_size == sizeof(MALI_WDDM_PRIMARY_ALLOCATION), "Primary priv struct size");
    CHECK(g_mock_rt.last_alloc_segment == MALI_WDDM_SCANOUT_SEGMENT, "Primary uses SCANOUT segment 2");
    CHECK(g_mock_rt.last_alloc_primary_flag == 1u, "Primary flag set");
    CHECK((primary_bo.flags & (MALI_BO_FLAG_RUNTIME_OWNED | MALI_BO_FLAG_SCANOUT)) ==
          (MALI_BO_FLAG_RUNTIME_OWNED | MALI_BO_FLAG_SCANOUT), "Primary BO flags");
    CHECK(primary_bo.row_pitch == 7680u && primary_bo.gpu_va != 0ull && primary_bo.cpu_va != NULL, "Primary mapped");

    /* 4. Allocate shared offscreen RGBA8 surface (must use MALI_WDDM_BGRA_ALLOCATION on segment 1) */
    MaliGpuBo shared_bo;
    CHECK(MaliWddmRuntimeAllocSurface(&rt, (HANDLE)(uintptr_t)0x3002u, 256u, 256u, 28u, false, true, &shared_bo),
          "Alloc shared RGBA8 surface");
    CHECK(g_mock_rt.last_alloc_priv_size == sizeof(MALI_WDDM_BGRA_ALLOCATION), "BGRA priv struct size");
    CHECK(g_mock_rt.last_alloc_segment == MALI_WDDM_APERTURE_SEGMENT, "Shared uses APERTURE segment 1");
    CHECK(g_mock_rt.last_alloc_primary_flag == 0u, "Non-primary flag clear");
    CHECK(shared_bo.row_pitch == 1024u, "256*4 = 1024 pitch");

    /* 5. Cross-process OpenResource import (BGRA + Primary) */
    MALI_WDDM_BGRA_ALLOCATION ext_bgra;
    CHECK(MaliWddmDescribeBgra(128u, 64u, &ext_bgra), "Describe ext BGRA");
    ext_bgra.Reserved = 28u;
    MaliGpuBo opened_bo;
    uint32_t ow = 0u, oh = 0u, ofmt = 0u;
    CHECK(MaliWddmRuntimeOpenSurface(&rt, 0x9001u, &ext_bgra, sizeof(ext_bgra), true,
                                     &opened_bo, &ow, &oh, &ofmt), "Open cross-process BGRA");
    CHECK(ow == 128u && oh == 64u && ofmt == 28u && (opened_bo.flags & MALI_BO_FLAG_RUNTIME_OPENED) != 0u,
          "Opened surface metadata & flag");

    /* 6. Cache invalidate + Present ordering */
    MaliWddmRuntimeSyncCpuRead(&rt, &shared_bo);
    CHECK(g_mock_rt.invalidate_count == 1u, "InvalidateCacheCb invoked");
    HANDLE hCtx = NULL;
    CHECK(SUCCEEDED(MaliWddmRuntimeOrderPresent(&rt, &hCtx)) && hCtx != NULL, "OrderPresent returned hContext");

    /* 7. Free surfaces: opened must NOT call DeallocateCb; owned MUST call DeallocateCb */
    MaliWddmRuntimeFreeSurface(&rt, &opened_bo, (HANDLE)(uintptr_t)0x3003u);
    CHECK(g_mock_rt.dealloc_count == 0u, "Opened surface must not deallocate owner");
    MaliWddmRuntimeFreeSurface(&rt, &shared_bo, (HANDLE)(uintptr_t)0x3002u);
    MaliWddmRuntimeFreeSurface(&rt, &primary_bo, (HANDLE)(uintptr_t)0x3001u);
    CHECK(g_mock_rt.dealloc_count == 2u, "Owned surfaces deallocated");
    CHECK(g_mock_rt.map_count == 3u && g_mock_rt.unmap_count == 3u, "All GPU VA unmapped");
    CHECK(g_mock_rt.lock_count == 3u && g_mock_rt.unlock_count == 3u, "All CPU locks balanced");

    MaliWddmRuntimeDestroy(&rt);
    CHECK(g_mock_rt.paging_create_count == 1u && g_mock_rt.paging_destroy_count == 1u, "Paging queue destroyed");
    CHECK(g_mock_rt.ctx_create_count == 1u && g_mock_rt.ctx_destroy_count == 1u, "Present context destroyed");

    MaliGpuBridgeDestroy(b);
    printf("  [PASS] WDDM 2.9 runtime callback bridge (Scanout, Primary, Shared, OpenResource, Present)\n");
    return 0;
}

int main(void)
{
    printf("[test_gpu_bridge] Running shared Mali-G57 gpu-bridge tests...\n");
    if (TestValhallJm() != 0) return 1;
    if (TestDxgiFormats() != 0) return 1;
    if (TestShaderIr() != 0) return 1;
    if (TestMockBridge() != 0) return 1;
    if (TestWddmRuntimeBridge() != 0) return 1;
    printf("[test_gpu_bridge] ALL PASSED.\n");
    return 0;
}
