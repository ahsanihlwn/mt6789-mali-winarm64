/* SPDX-License-Identifier: MIT */
/*
 * test_d3d11_umd.c - Host validation suite for experimental modular D3D11 / D3D11.1 UMD:
 *   - OpenAdapter10_2 + GetCaps (FL11_1, Compute, TBDR, UMA)
 *   - Compute Shader (SM 5.0) + UAV + Dispatch on Node 1
 *   - Deferred Context -> CommandList record & ExecuteCommandList replay
 *   - Graphics Draw + DXGI 1.3 Present1 + zero BO leak audit
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d11_modules.h"

HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *pOpenData);

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s (line %d): %s\n", __FILE__, __LINE__, (msg)); \
        return 1; \
    } \
} while (0)

int main(void)
{
    printf("[test_d3d11_umd] Running experimental D3D11 / D3D11.1 UMD tests...\n");
    MaliGpuBridgeSetDefaultBackend(MALI_BRIDGE_BACKEND_MOCK);

    /* 1. OpenAdapter10_2 + GetCaps */
    D3D10_2DDI_ADAPTERFUNCS ad_funcs;
    memset(&ad_funcs, 0, sizeof(ad_funcs));
    D3D10DDIARG_OPENADAPTER open_arg;
    memset(&open_arg, 0, sizeof(open_arg));
    open_arg.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    open_arg.pAdapterFuncs_2 = &ad_funcs;

    CHECK(OpenAdapter10_2(&open_arg) == S_OK, "OpenAdapter10_2 succeeded");
    CHECK(ad_funcs.pfnGetCaps != NULL, "GetCaps available");

    D3D11DDI_THREADING_CAPS th_caps;
    memset(&th_caps, 0, sizeof(th_caps));
    D3D10_2DDIARG_GETCAPS gc;
    memset(&gc, 0, sizeof(gc));
    gc.Type = D3D11DDICAPS_THREADING;
    gc.pData = &th_caps;
    gc.DataSize = sizeof(th_caps);
    CHECK(ad_funcs.pfnGetCaps(open_arg.hAdapter, &gc) == S_OK, "GetCaps THREADING");
    CHECK(th_caps.Caps & D3D11DDICAPS_FREETHREADED, "Supports concurrent creates + command lists");

    D3D11DDI_SHADER_CAPS sh_caps;
    memset(&sh_caps, 0, sizeof(sh_caps));
    gc.Type = D3D11DDICAPS_SHADER;
    gc.pData = &sh_caps;
    gc.DataSize = sizeof(sh_caps);
    CHECK(ad_funcs.pfnGetCaps(open_arg.hAdapter, &gc) == S_OK, "GetCaps SHADER");

    /* 2. CreateDevice (WDDM 1.3 / D3D11.1) */
    D3D10DDIARG_CALCPRIVATEDEVICESIZE dev_sz_arg;
    memset(&dev_sz_arg, 0, sizeof(dev_sz_arg));
    dev_sz_arg.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    SIZE_T dev_sz = ad_funcs.pfnCalcPrivateDeviceSize(open_arg.hAdapter, &dev_sz_arg);
    void *dev_mem = calloc(1u, dev_sz);

    D3D11_1DDI_DEVICEFUNCS f;
    DXGI1_3_DDI_BASE_FUNCTIONS dxgi_f;
    memset(&f, 0, sizeof(f));
    memset(&dxgi_f, 0, sizeof(dxgi_f));

    D3D10DDIARG_CREATEDEVICE create_dev;
    memset(&create_dev, 0, sizeof(create_dev));
    create_dev.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    create_dev.hDrvDevice.pDrvPrivate = dev_mem;
    create_dev.p11_1DeviceFuncs = &f;
    create_dev.DXGIBaseDDI.pDXGIDDIBaseFunctions4 = &dxgi_f;

    CHECK(ad_funcs.pfnCreateDevice(open_arg.hAdapter, &create_dev) == S_OK, "CreateDevice 11.1");
    CHECK(f.pfnDispatch != NULL && f.pfnCommandListExecute != NULL && dxgi_f.pfnPresent1 != NULL,
          "D3D11.1 compute + command list + DXGI 1.3 populated");

    D3D10DDI_HDEVICE hDev = create_dev.hDrvDevice;
    MaliD3D11Device *dev = (MaliD3D11Device *)dev_mem;

    /* 3. Verify honest DirectFlip = FALSE */
    BOOL direct_flip = TRUE;
    D3D10DDI_HRESOURCE null_res = { NULL };
    f.pfnCheckDirectFlipSupport(hDev, null_res, null_res, 0u, &direct_flip);
    CHECK(direct_flip == FALSE, "DirectFlip honestly reports FALSE");

    /* 4. Create RWBuffer + UAV + Compute Shader + Dispatch */
    D3D10DDI_MIPINFO buf_mip = { 4096u, 1u, 1u, 4096u, 1u, 1u };
    D3D11DDIARG_CREATERESOURCE buf_desc;
    memset(&buf_desc, 0, sizeof(buf_desc));
    buf_desc.pMipInfoList = &buf_mip;
    buf_desc.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    buf_desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    buf_desc.BindFlags = D3D11_DDI_BIND_UNORDERED_ACCESS | D3D10_DDI_BIND_SHADER_RESOURCE;
    buf_desc.Format = DXGI_FORMAT_R32_UINT;
    buf_desc.MipLevels = 1u;
    buf_desc.ArraySize = 1u;
    buf_desc.ByteStride = 4u;

    void *buf_mem = calloc(1u, f.pfnCalcPrivateResourceSize(hDev, &buf_desc));
    D3D10DDI_HRESOURCE hBuf = { buf_mem };
    D3D10DDI_HRTRESOURCE hRtBuf = { (void *)0x1101 };
    f.pfnCreateResource(hDev, &buf_desc, hBuf, hRtBuf);

    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW uav_desc;
    memset(&uav_desc, 0, sizeof(uav_desc));
    uav_desc.hDrvResource = hBuf;
    uav_desc.Format = DXGI_FORMAT_R32_UINT;
    uav_desc.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    uav_desc.Buffer.NumElements = 1024u;
    void *uav_mem = calloc(1u, f.pfnCalcPrivateUnorderedAccessViewSize(hDev, &uav_desc));
    D3D11DDI_HUNORDEREDACCESSVIEW hUAV = { uav_mem };
    D3D11DDI_HRTUNORDEREDACCESSVIEW hRtUAV = { (void *)0x1201 };
    f.pfnCreateUnorderedAccessView(hDev, &uav_desc, hUAV, hRtUAV);

    UINT clear_u[4] = { 0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u };
    f.pfnClearUnorderedAccessViewUint(hDev, hUAV, clear_u);
    MaliD3D11Resource *buf_res = (MaliD3D11Resource *)buf_mem;
    CHECK(((uint32_t *)buf_res->bo.cpu_va)[0] == 0x11223344u, "ClearUAVUint filled buffer");

    UINT raw_cs[4] = { (5u << 16) | 0x50u, 4u, 0u, 0u }; /* CS SM 5.0 */
    void *cs_mem = calloc(1u, f.pfnCalcPrivateShaderSize(hDev, raw_cs, NULL));
    D3D10DDI_HSHADER hCS = { cs_mem };
    D3D10DDI_HRTSHADER hRtCS = { (void *)0x1301 };
    f.pfnCreateComputeShader(hDev, raw_cs, hCS, hRtCS);
    f.pfnCsSetShader(hDev, hCS);
    UINT init_cnt = 0xFFFFFFFFu;
    f.pfnCsSetUnorderedAccessViews(hDev, 0u, 1u, &hUAV, &init_cnt);
    f.pfnDispatch(hDev, 8u, 4u, 1u);
    CHECK(dev->dispatch_count == 1u, "Compute Dispatch submitted to Node 1");

    /* 5. Deferred Context -> Record Draw & Dispatch -> CommandListExecute */
    D3D11DDIARG_CALCPRIVATEDEFERREDCONTEXTSIZE dc_sz_arg;
    memset(&dc_sz_arg, 0, sizeof(dc_sz_arg));
    SIZE_T dc_sz = f.pfnCalcPrivateDeferredContextSize(hDev, &dc_sz_arg);
    void *dc_mem = calloc(1u, dc_sz);
    D3D11_1DDI_DEVICEFUNCS dc_f;
    memset(&dc_f, 0, sizeof(dc_f));
    D3D11DDIARG_CREATEDEFERREDCONTEXT dc_arg;
    memset(&dc_arg, 0, sizeof(dc_arg));
    dc_arg.hDrvContext.pDrvPrivate = dc_mem;
    dc_arg.p11_1ContextFuncs = &dc_f;
    f.pfnCreateDeferredContext(hDev, &dc_arg);

    D3D10DDI_HDEVICE hDC = dc_arg.hDrvContext;
    dc_f.pfnDraw(hDC, 6u, 0u);
    dc_f.pfnDispatch(hDC, 2u, 2u, 1u);

    D3D11DDIARG_CREATECOMMANDLIST cl_arg;
    memset(&cl_arg, 0, sizeof(cl_arg));
    cl_arg.hDeferredContext = hDC;
    void *cl_mem = calloc(1u, f.pfnCalcPrivateCommandListSize(hDev, &cl_arg));
    D3D11DDI_HCOMMANDLIST hCL = { cl_mem };
    D3D11DDI_HRTCOMMANDLIST hRtCL = { (void *)0x1401 };
    f.pfnCreateCommandList(hDev, &cl_arg, hCL, hRtCL);

    f.pfnCommandListExecute(hDev, hCL);
    CHECK(dev->draw_count == 1u && dev->dispatch_count == 2u,
          "Deferred CommandList replayed Draw + Dispatch onto immediate device");

    /* 6. DXGI Present1 */
    DXGI_DDI_ARG_PRESENT1 p1;
    memset(&p1, 0, sizeof(p1));
    p1.hDevice = (DXGI_DDI_HDEVICE)(uintptr_t)dev_mem;
    CHECK(dxgi_f.pfnPresent1(&p1) == S_OK, "DXGI Present1 succeeded");

    /* 7. Teardown & zero BO leak audit */
    f.pfnDestroyCommandList(hDev, hCL);
    dc_f.pfnDestroyDevice(hDC);
    f.pfnDestroyShader(hDev, hCS);
    f.pfnDestroyUnorderedAccessView(hDev, hUAV);
    f.pfnDestroyResource(hDev, hBuf);
    free(cl_mem); free(dc_mem); free(cs_mem); free(uav_mem); free(buf_mem);

    MaliGpuBridge *bridge = dev->bridge;
    f.pfnDestroyDevice(hDev);
    free(dev_mem);
    CHECK(bridge->stats.bos_allocated == bridge->stats.bos_freed && bridge->stats.bytes_live == 0ull,
          "Zero BO leaks after D3D11 teardown");
    CHECK(ad_funcs.pfnCloseAdapter(open_arg.hAdapter) == S_OK, "CloseAdapter succeeded");

    printf("[test_d3d11_umd] ALL PASSED.\n");
    return 0;
}
