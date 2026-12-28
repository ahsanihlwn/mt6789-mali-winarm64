/* SPDX-License-Identifier: MIT */
/*
 * test_d3d12_umd.c - Host validation suite for experimental modular D3D12 DDI 0003 UMD:
 *   - OpenAdapter12 + GetSupportedVersions + GetCaps (UMA, TBDR, 48-bit VA, FL 12_0, Tier 2)
 *   - FillDDITable (DEVICE_CORE, COMMAND_LIST_3D, COMMAND_QUEUE_3D, DXGI 1.4)
 *   - Committed Heap+Resource + MapHeap + Upload->Default CopyBufferRegion
 *   - Descriptor Heaps (RTV + CBV_SRV_UAV shader-visible) + CreateRTV/CBV + CopyDescriptorsSimple
 *   - Root Signature + DXIL Shader + Graphics/Compute PSO
 *   - Command Allocator + Command List (Barrier, ClearRTV, CopyBuffer, DrawInstanced, Dispatch)
 *   - Command Queue ExecuteCommandLists + SignalFence + DXGI Present + zero BO leak audit
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_modules.h"

HRESULT APIENTRY OpenAdapter12(D3D12DDIARG_OPENADAPTER *pOpen);

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s (line %d): %s\n", __FILE__, __LINE__, (msg)); \
        return 1; \
    } \
} while (0)

int main(void)
{
    printf("[test_d3d12_umd] Running experimental D3D12 DDI 0003 UMD tests...\n");
    MaliGpuBridgeSetDefaultBackend(MALI_BRIDGE_BACKEND_MOCK);

    /* 1. OpenAdapter12 */
    D3D12DDI_ADAPTERFUNCS ad_funcs;
    memset(&ad_funcs, 0, sizeof(ad_funcs));
    D3D12DDIARG_OPENADAPTER open_arg;
    memset(&open_arg, 0, sizeof(open_arg));
    open_arg.pAdapterFuncs = &ad_funcs;

    CHECK(OpenAdapter12(&open_arg) == S_OK, "OpenAdapter12 succeeded");
    D3D12DDI_HADAPTER hAd = open_arg.hAdapter;

    UINT32 ver_count = 0u;
    CHECK(ad_funcs.pfnGetSupportedVersions(hAd, &ver_count, NULL) == S_OK && ver_count == 3u,
          "GetSupportedVersions count == 3 (0050, 0022, 0003)");
    UINT64 vers[4] = {0};
    CHECK(ad_funcs.pfnGetSupportedVersions(hAd, &ver_count, vers) == S_OK, "GetSupportedVersions list");
    CHECK(vers[0] == D3D12DDI_SUPPORTED_0050, "Reports D3D12DDI_SUPPORTED_0050");
    CHECK(vers[1] == D3D12DDI_SUPPORTED_0022, "Reports D3D12DDI_SUPPORTED_0022");
    CHECK(vers[2] == D3D12DDI_SUPPORTED_0003, "Reports D3D12DDI_SUPPORTED_0003");

    /* 2. Adapter Caps (UMA, TBDR, 48-bit GPUVA, FL 12_0) */
    D3D12DDI_MEMORY_ARCHITECTURE_CAPS mem_caps = {0};
    D3D12DDIARG_GETCAPS gc = { D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, NULL, &mem_caps, sizeof(mem_caps) };
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && mem_caps.UMA && !mem_caps.CacheCoherent,
          "Honest UMA + non-cache-coherent WC caps");

    D3D12DDI_ARCHITECTURE_INFO_DATA arch_caps = {0};
    gc.Type = D3D12DDICAPS_TYPE_ARCHITECTURE_INFO; gc.pData = &arch_caps; gc.DataSize = sizeof(arch_caps);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && arch_caps.TileBasedDeferredRenderer, "TBDR = TRUE");

    D3D12DDI_GPUVA_CAPS_0004 va_caps = {0};
    gc.Type = D3D12DDICAPS_TYPE_GPUVA_CAPS; gc.pData = &va_caps; gc.DataSize = sizeof(va_caps);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && va_caps.MaxGPUVirtualAddressBitsPerResource == 48u,
          "48-bit GPU VA");

    D3D12DDI_3DPIPELINELEVEL fl = (D3D12DDI_3DPIPELINELEVEL)0;
    gc.Type = D3D12DDICAPS_TYPE_3DPIPELINESUPPORT; gc.pData = &fl; gc.DataSize = sizeof(fl);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && fl == D3D12DDI_3DPIPELINELEVEL_12_0, "FL 12_0");

    D3D12DDI_SHADER_CAPS_0042 sh42 = {0};
    gc.Type = D3D12DDICAPS_TYPE_SHADER; gc.pData = &sh42; gc.DataSize = sizeof(sh42);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && sh42.Native16BitOps && sh42.WaveLaneCountMin == 16u,
          "Valhall v9 SHADER_CAPS_0042 (FP16 + 16-wide warps)");

    D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050 hws50 = { 99u };
    gc.Type = D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS; gc.pData = &hws50; gc.DataSize = sizeof(hws50);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && hws50.ComputeQueuesPer3DQueue == 0u, "Honest SW scheduling 0050");

    /* 2b. Windows 11 Build 26100 DDI 0011..0050 required caps queries */
    UINT sm_cnt = 0u;
    D3D12DDI_SHADER_MODEL sm_list[2] = { 0 };
    D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 sm_q = { &sm_cnt, NULL };
    gc.Type = D3D12DDICAPS_TYPE_0011_SHADER_MODELS; gc.pInfo = NULL; gc.pData = &sm_q; gc.DataSize = sizeof(sm_q);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && sm_cnt == 1u, "ShaderModels 0011 count == 1");
    sm_q.pShaderModelsSupported = sm_list;
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && sm_list[0] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011, "ShaderModels 0011 SM 5.1");

    D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 tl26 = { 0 };
    gc.Type = D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT; gc.pInfo = NULL; gc.pData = &tl26; gc.DataSize = sizeof(tl26);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && tl26.SupportsRowMajorTexture && tl26.DeviceDependentLayoutCount == 0u, "TextureLayout 0022/0026");

    D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023 qp23 = { (D3D12DDI_COMMAND_QUEUE_FLAGS)99u };
    gc.Type = D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY; gc.pInfo = NULL; gc.pData = &qp23; gc.DataSize = sizeof(qp23);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && qp23.SupportedQueueFlagsForGlobalRealtimeQueues == 0u, "QueuePriority 0023");

    D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030 pr30 = { 0u, (D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_FLAGS_0030)99u };
    gc.Type = D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT; gc.pInfo = NULL; gc.pData = &pr30; gc.DataSize = sizeof(pr30);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && pr30.Support == D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_FLAG_0030_NONE, "ProtectedSession 0030");

    BOOL comp_only = TRUE;
    gc.Type = D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY; gc.pInfo = NULL; gc.pData = &comp_only; gc.DataSize = sizeof(comp_only);
    CHECK(ad_funcs.pfnGetCaps(hAd, &gc) == S_OK && comp_only == FALSE, "AdapterComputeOnly 0033 == FALSE");

    /* 3. Fill all DDI Tables (0003 + 0022 + 0050) */
    D3D12DDI_DEVICE_FUNCS_CORE_0003 df;
    D3D12DDI_DEVICE_FUNCS_CORE_0022 df22;
    D3D12DDI_DEVICE_FUNCS_CORE_0050 df50;
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 clf;
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0022 clf22;
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0040 clf40;
    D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 cqf;
    DXGI1_4_DDI_BASE_FUNCTIONS dxgi_f;
    D3D12DDI_HRTTABLE null_rt = { NULL };

    CHECK(ad_funcs.pfnFillDDITable(hAd, D3D12DDI_TABLE_TYPE_DEVICE_CORE, &df, sizeof(df), 0u, null_rt) == S_OK, "Fill DEVICE_CORE 0003");
    CHECK(ad_funcs.pfnFillDDITable(hAd, D3D12DDI_TABLE_TYPE_DEVICE_CORE, &df22, sizeof(df22), 0u, null_rt) == S_OK && df22.pfnCreatePipelineLibrary != NULL, "Fill DEVICE_CORE 0022");
    CHECK(ad_funcs.pfnFillDDITable(hAd, D3D12DDI_TABLE_TYPE_DEVICE_CORE, &df50, sizeof(df50), 0u, null_rt) == S_OK && df50.pfnCreateCommandRecorder != NULL && df50.pfnCreateSchedulingGroup != NULL, "Fill DEVICE_CORE 0050");
    CHECK(ad_funcs.pfnFillDDITable(hAd, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &clf, sizeof(clf), 0u, null_rt) == S_OK, "Fill COMMAND_LIST_3D 0003");
    CHECK(ad_funcs.pfnFillDDITable(hAd, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &clf22, sizeof(clf22), 0u, null_rt) == S_OK && clf22.pfnClearRootArguments != NULL, "Fill COMMAND_LIST_3D 0022");
    CHECK(ad_funcs.pfnFillDDITable(hAd, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &clf40, sizeof(clf40), 0u, null_rt) == S_OK && clf40.pfnWriteBufferImmediate != NULL, "Fill COMMAND_LIST_3D 0040");
    CHECK(ad_funcs.pfnFillDDITable(hAd, D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D, &cqf, sizeof(cqf), 0u, null_rt) == S_OK, "Fill COMMAND_QUEUE_3D");
    CHECK(ad_funcs.pfnFillDDITable(hAd, D3D12DDI_TABLE_TYPE_DXGI, &dxgi_f, sizeof(dxgi_f), 0u, null_rt) == S_OK, "Fill DXGI 1.4");

    /* 4. CreateDevice */
    D3D12DDIARG_CALCPRIVATEDEVICESIZE dsz_arg = { D3D12DDI_INTERFACE_VERSION, 0u, D3D12DDI_CREATE_DEVICE_FLAG_NONE };
    void *dev_mem = calloc(1u, ad_funcs.pfnCalcPrivateDeviceSize(hAd, &dsz_arg));
    D3D12DDIARG_CREATEDEVICE_0003 cdev;
    memset(&cdev, 0, sizeof(cdev));
    cdev.Interface = D3D12DDI_INTERFACE_VERSION;
    cdev.hDrvDevice.pDrvPrivate = dev_mem;
    CHECK(ad_funcs.pfnCreateDevice(hAd, &cdev) == S_OK, "CreateDevice 12");
    D3D12DDI_HDEVICE hDev = cdev.hDrvDevice;
    MaliD3D12Device *dev = (MaliD3D12Device *)dev_mem;

    /* 5. Committed Buffer A (upload) + Buffer B (default) + RenderTarget Texture2D */
    D3D12DDIARG_CREATEHEAP_0001 heap_desc;
    memset(&heap_desc, 0, sizeof(heap_desc));
    heap_desc.ByteSize = 4096ull;
    heap_desc.Alignment = 4096ull;
    heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
    heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;

    D3D12DDIARG_CREATERESOURCE_0003 buf_desc;
    memset(&buf_desc, 0, sizeof(buf_desc));
    buf_desc.ResourceType = D3D12DDI_RT_BUFFER;
    buf_desc.Width = 256ull;
    buf_desc.Height = 1u;
    buf_desc.DepthOrArraySize = 1u;
    buf_desc.MipLevels = 1u;
    buf_desc.Format = DXGI_FORMAT_UNKNOWN;
    buf_desc.SampleDesc.Count = 1u;
    buf_desc.Layout = D3D12DDI_TL_ROW_MAJOR;

    D3D12DDI_HEAP_AND_RESOURCE_SIZES hrs = df.pfnCalcPrivateHeapAndResourceSizes(hDev, &heap_desc, &buf_desc);
    void *hA_mem = calloc(1u, hrs.Heap), *rA_mem = calloc(1u, hrs.Resource);
    void *hB_mem = calloc(1u, hrs.Heap), *rB_mem = calloc(1u, hrs.Resource);
    D3D12DDI_HHEAP hHeapA = { hA_mem }, hHeapB = { hB_mem };
    D3D12DDI_HRESOURCE hResA = { rA_mem }, hResB = { rB_mem };
    D3D12DDI_HRTRESOURCE null_rt_res = { NULL };

    CHECK(df.pfnCreateHeapAndResource(hDev, &heap_desc, hHeapA, null_rt_res, &buf_desc, NULL, hResA) == S_OK, "Create BufA");
    CHECK(df.pfnCreateHeapAndResource(hDev, &heap_desc, hHeapB, null_rt_res, &buf_desc, NULL, hResB) == S_OK, "Create BufB");

    void *mappedA = NULL;
    CHECK(df.pfnMapHeap(hDev, hHeapA, &mappedA) == S_OK && mappedA != NULL, "MapHeap A");
    memset(mappedA, 0xA5, 256u);
    df.pfnUnmapHeap(hDev, hHeapA);

    D3D12DDIARG_CREATERESOURCE_0003 rt_desc = buf_desc;
    rt_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
    rt_desc.Width = 64ull; rt_desc.Height = 64u;
    rt_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rt_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
    D3D12DDIARG_CREATEHEAP_0001 rt_heap_desc = heap_desc;
    rt_heap_desc.ByteSize = 64ull * 256ull;
    void *hRT_heap_mem = calloc(1u, hrs.Heap), *rRT_mem = calloc(1u, hrs.Resource);
    D3D12DDI_HHEAP hRTHeap = { hRT_heap_mem };
    D3D12DDI_HRESOURCE hRT = { rRT_mem };
    CHECK(df.pfnCreateHeapAndResource(hDev, &rt_heap_desc, hRTHeap, null_rt_res, &rt_desc, NULL, hRT) == S_OK, "Create RT");

    /* 6. Descriptor Heaps (RTV + Shader-visible CBV_SRV_UAV) + Views */
    D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 rtv_dh_desc = { D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 4u, D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE, 1u };
    D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 cbv_dh_desc = { D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 8u, D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 1u };
    void *rtv_dh_mem = calloc(1u, df.pfnCalcPrivateDescriptorHeapSize(hDev, &rtv_dh_desc));
    void *cbv_dh_mem = calloc(1u, df.pfnCalcPrivateDescriptorHeapSize(hDev, &cbv_dh_desc));
    D3D12DDI_HDESCRIPTORHEAP hRtvDH = { rtv_dh_mem }, hCbvDH = { cbv_dh_mem };
    CHECK(df.pfnCreateDescriptorHeap(hDev, &rtv_dh_desc, hRtvDH) == S_OK, "Create RTV DescriptorHeap");
    CHECK(df.pfnCreateDescriptorHeap(hDev, &cbv_dh_desc, hCbvDH) == S_OK, "Create CBV DescriptorHeap");

    UINT desc_sz = df.pfnGetDescriptorSizeInBytes(hDev, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
    CHECK(desc_sz == MALI_D3D12_DESCRIPTOR_BYTES, "Descriptor size = 64B");
    D3D12DDI_CPU_DESCRIPTOR_HANDLE rtv_cpu = df.pfnGetCPUDescriptorHandleForHeapStart(hDev, hRtvDH);
    D3D12DDI_CPU_DESCRIPTOR_HANDLE cbv_cpu = df.pfnGetCPUDescriptorHandleForHeapStart(hDev, hCbvDH);
    D3D12DDI_GPU_DESCRIPTOR_HANDLE cbv_gpu = df.pfnGetGPUDescriptorHandleForHeapStart(hDev, hCbvDH);
    CHECK(rtv_cpu.ptr != 0u && cbv_cpu.ptr != 0u && cbv_gpu.ptr != 0ull, "Valid CPU & GPU descriptor handles");

    D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 rtv_v;
    memset(&rtv_v, 0, sizeof(rtv_v));
    rtv_v.hDrvResource = hRT;
    rtv_v.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rtv_v.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
    df.pfnCreateRenderTargetView(hDev, &rtv_v, rtv_cpu);

    D3D12DDI_CONSTANT_BUFFER_VIEW_DESC cbv_v = { df.pfnCheckResourceVirtualAddress(hDev, hResB), 256u, 0u };
    df.pfnCreateConstantBufferView(hDev, &cbv_v, cbv_cpu);
    D3D12DDI_CPU_DESCRIPTOR_HANDLE cbv_cpu_1 = { cbv_cpu.ptr + desc_sz };
    df.pfnCopyDescriptorsSimple(hDev, 1u, cbv_cpu_1, cbv_cpu, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    /* 7. Root Signature + Shaders + Graphics PSO */
    D3D12DDI_ROOT_SIGNATURE rs_inner = { 0u, NULL, 0u, NULL, D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
    D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 rs_arg = { &rs_inner, 1u };
    void *rs_mem = calloc(1u, df.pfnCalcPrivateRootSignatureSize(hDev, &rs_arg));
    D3D12DDI_HROOTSIGNATURE hRS = { rs_mem };
    CHECK(df.pfnCreateRootSignature(hDev, &rs_arg, hRS) == S_OK, "CreateRootSignature");

    UINT raw_vs[4] = { (1u << 16) | 0x51u, 4u, 0u, 0u }; /* VS SM 5.1 */
    UINT raw_ps[4] = { (0u << 16) | 0x51u, 4u, 0u, 0u }; /* PS SM 5.1 */
    UINT raw_cs[4] = { (5u << 16) | 0x51u, 4u, 0u, 0u }; /* CS SM 5.1 */
    D3D12DDIARG_STAGE_IO_SIGNATURES sigs = {0};
    void *vs_mem = calloc(1u, df.pfnCalcPrivateShaderSize(hDev, raw_vs, hRS, &sigs));
    void *ps_mem = calloc(1u, df.pfnCalcPrivateShaderSize(hDev, raw_ps, hRS, &sigs));
    void *cs_mem = calloc(1u, df.pfnCalcPrivateShaderSize(hDev, raw_cs, hRS, &sigs));
    D3D12DDI_HSHADER hVS = { vs_mem }, hPS = { ps_mem }, hCS = { cs_mem };
    df.pfnCreateVertexShader(hDev, raw_vs, hRS, hVS, &sigs, D3D12DDI_CREATE_SHADER_FLAG_NONE);
    df.pfnCreatePixelShader(hDev, raw_ps, hRS, hPS, &sigs, D3D12DDI_CREATE_SHADER_FLAG_NONE);
    df.pfnCreateComputeShader(hDev, raw_cs, hRS, hCS, D3D12DDI_CREATE_SHADER_FLAG_NONE);
    CHECK(((MaliD3D12Shader *)vs_mem)->spd_va != 0ull && ((MaliD3D12Shader *)vs_mem)->valhall_insns > 0u,
          "VS compiled to Valhall v9 ISA + SPD BO");
    CHECK(((MaliD3D12Shader *)ps_mem)->spd_va != 0ull && ((MaliD3D12Shader *)ps_mem)->valhall_insns > 0u,
          "PS compiled to Valhall v9 ISA + SPD BO");
    CHECK(((MaliD3D12Shader *)cs_mem)->spd_va != 0ull && ((MaliD3D12Shader *)cs_mem)->valhall_insns > 0u,
          "CS compiled to Valhall v9 ISA + SPD BO");

    D3D12DDIARG_CREATE_PIPELINE_STATE_0001 pso_arg;
    memset(&pso_arg, 0, sizeof(pso_arg));
    void *pso_mem = calloc(1u, df.pfnCalcPrivatePipelineStateSize(hDev, &pso_arg));
    pso_arg.hDrvPipelineState.pDrvPrivate = pso_mem;
    pso_arg.hVertexShader = hVS;
    pso_arg.hPixelShader = hPS;
    pso_arg.hRootSignature = hRS;
    pso_arg.NumRenderTargets = 1u;
    pso_arg.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
    pso_arg.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    CHECK(df.pfnCreatePipelineState(hDev, &pso_arg) == S_OK, "Create Graphics PSO");

    /* 8. Command Queue + Allocator + Command List + Fence */
    D3D12DDIARG_CREATECOMMANDQUEUE_0001 cq_arg;
    memset(&cq_arg, 0, sizeof(cq_arg));
    cq_arg.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    cq_arg.NodeMask = 1u;
    void *cq_mem = calloc(1u, df.pfnCalcPrivateCommandQueueSize(hDev, &cq_arg));
    cq_arg.hDrvCommandQueue.pDrvPrivate = cq_mem;
    CHECK(df.pfnCreateCommandQueue(hDev, &cq_arg) == S_OK, "CreateCommandQueue");

    D3D12DDIARG_CREATECOMMANDALLOCATOR ca_arg;
    memset(&ca_arg, 0, sizeof(ca_arg));
    ca_arg.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
    ca_arg.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    void *ca_mem = calloc(1u, df.pfnCalcPrivateCommandAllocatorSize(hDev, &ca_arg));
    ca_arg.hDrvCommandAllocator.pDrvPrivate = ca_mem;
    CHECK(df.pfnCreateCommandAllocator(hDev, &ca_arg) == S_OK, "CreateCommandAllocator");

    D3D12DDIARG_CREATE_COMMAND_LIST_0001 cl_arg;
    memset(&cl_arg, 0, sizeof(cl_arg));
    cl_arg.hDrvCommandAllocator = ca_arg.hDrvCommandAllocator;
    cl_arg.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
    cl_arg.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    void *cl_mem = calloc(1u, df.pfnCalcPrivateCommandListSize(hDev, &cl_arg));
    cl_arg.hDrvCommandList.pDrvPrivate = cl_mem;
    CHECK(df.pfnCreateCommandList(hDev, &cl_arg) == S_OK, "CreateCommandList");

    D3D12DDI_FENCE f_item = { { 0ull }, { 0ull }, D3D12DDI_FENCE_FLAG_NONE };
    D3D12DDIARG_CREATE_FENCE f_arg = { 1u, &f_item };
    void *f_mem = calloc(1u, df.pfnCalcPrivateFenceSize(hDev, &f_arg));
    D3D12DDI_HFENCE hFence = { f_mem };
    CHECK(df.pfnCreateFence(hDev, hFence, &f_arg) == S_OK, "CreateFence");

    /* 9. Record Command List: Barrier + ClearRTV + CopyBuffer + DrawInstanced + Dispatch */
    D3D12DDI_HCOMMANDLIST hCL = cl_arg.hDrvCommandList;
    D3D12DDIARG_RESOURCE_BARRIER_0003 bar;
    memset(&bar, 0, sizeof(bar));
    bar.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
    bar.Transition.hResource = hRT;
    bar.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_COMMON;
    bar.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_RENDER_TARGET;
    clf.pfnResourceBarrier(hCL, 1u, &bar);

    FLOAT clear_green[4] = { 0.0f, 1.0f, 0.0f, 1.0f }; /* BGRA 0xFF00FF00 */
    clf.pfnClearRenderTargetView(hCL, rtv_cpu, clear_green, 0u, NULL);

    D3D12DDIARG_BUFFER_PLACEMENT dst_pl = { { { hResB, 0ull } } };
    D3D12DDIARG_BUFFER_PLACEMENT src_pl = { { { hResA, 0ull } } };
    clf.pfnCopyBufferRegion(hCL, dst_pl, src_pl, 256ull);

    clf.pfnSetPipelineState(hCL, pso_arg.hDrvPipelineState);
    clf.pfnSetGraphicsRootSignature(hCL, hRS);
    clf.pfnOMSetRenderTargets(hCL, 1u, &rtv_cpu, FALSE, NULL);
    D3D12DDI_VIEWPORT vp = { 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f };
    clf.pfnRsSetViewports(hCL, 1u, &vp);
    clf.pfnIaSetTopology(hCL, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    clf.pfnDrawInstanced(hCL, 3u, 1u, 0u, 0u);
    clf.pfnDispatch(hCL, 4u, 2u, 1u);
    clf.pfnCloseCommandList(hCL);

    /* 10. ExecuteCommandLists + SignalFence + Verify Effects */
    cqf.pfnExecuteCommandLists(cq_arg.hDrvCommandQueue, 1u, &hCL);

    D3D12DDIARG_FENCE_OPERATION fop = { hFence, 7ull, 0u };
    cqf.pfnSignalFence(cq_arg.hDrvCommandQueue, &fop);

    MaliD3D12Fence *fence_obj = (MaliD3D12Fence *)f_mem;
    MaliD3D12CommandQueue *q_obj = (MaliD3D12CommandQueue *)cq_mem;
    MaliD3D12Resource *resB = (MaliD3D12Resource *)rB_mem;
    MaliD3D12Resource *resRT = (MaliD3D12Resource *)rRT_mem;

    CHECK(fence_obj->completed_value == 7ull, "Fence signaled & completed at value 7");
    CHECK(q_obj->submitted_draws == 1u && q_obj->submitted_dispatches == 1u &&
          q_obj->submitted_copies == 1u && q_obj->barriers_flushed == 1u,
          "Queue executed Barrier + Copy + Draw (RenderPair) + Dispatch (Node 1)");
    CHECK(((uint8_t *)resB->bo.cpu_va)[0] == 0xA5 && ((uint8_t *)resB->bo.cpu_va)[255] == 0xA5,
          "CopyBufferRegion transferred 256 bytes A->B via GPU Blitter");
    CHECK(*(uint32_t *)resRT->bo.cpu_va == 0xFF00FF00u,
          "ClearRenderTargetView filled RT with BGRA green via GPU Blitter");
    CHECK(dev->blitter.gpu_clears >= 1u && dev->blitter.gpu_copies >= 1u,
          "D3D12 Clear & Copy routed through native Valhall v9 Compute Blitter");

    /* 11. DXGI 1.4 Present */
    DXGI_DDI_ARG_PRESENT pres;
    memset(&pres, 0, sizeof(pres));
    pres.hDevice = (DXGI_DDI_HDEVICE)(uintptr_t)dev_mem;
    CHECK(dxgi_f.pfnPresent(&pres) == S_OK && dev->present_count == 1u, "DXGI 1.4 Present");

    /* 12. Clean Teardown & Zero BO Leak Verification */
    df.pfnDestroyFence(hDev, hFence);
    df.pfnDestroyCommandList(hDev, hCL);
    df.pfnDestroyCommandAllocator(hDev, ca_arg.hDrvCommandAllocator);
    df.pfnDestroyCommandQueue(hDev, cq_arg.hDrvCommandQueue);
    df.pfnDestroyPipelineState(hDev, pso_arg.hDrvPipelineState);
    df.pfnDestroyShader(hDev, hVS);
    df.pfnDestroyShader(hDev, hPS);
    df.pfnDestroyShader(hDev, hCS);
    df.pfnDestroyRootSignature(hDev, hRS);
    df.pfnDestroyDescriptorHeap(hDev, hRtvDH);
    df.pfnDestroyDescriptorHeap(hDev, hCbvDH);
    df.pfnDestroyHeapAndResource(hDev, hRTHeap, hRT);
    df.pfnDestroyHeapAndResource(hDev, hHeapB, hResB);
    df.pfnDestroyHeapAndResource(hDev, hHeapA, hResA);

    free(f_mem); free(cl_mem); free(ca_mem); free(cq_mem); free(pso_mem);
    free(vs_mem); free(ps_mem); free(cs_mem); free(rs_mem);
    free(rtv_dh_mem); free(cbv_dh_mem);
    free(hRT_heap_mem); free(rRT_mem); free(hB_mem); free(rB_mem); free(hA_mem); free(rA_mem);

    MaliGpuBridge *bridge = dev->bridge;
    ad_funcs.pfnDestroyDevice(hDev);
    free(dev_mem);
    CHECK(bridge->stats.bos_allocated == bridge->stats.bos_freed && bridge->stats.bytes_live == 0ull,
          "Zero BO leaks after D3D12 teardown");
    CHECK(ad_funcs.pfnCloseAdapter(hAd) == S_OK, "CloseAdapter succeeded");

    printf("[test_d3d12_umd] ALL PASSED.\n");
    return 0;
}
