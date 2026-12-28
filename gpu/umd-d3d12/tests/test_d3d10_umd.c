/* SPDX-License-Identifier: MIT */
/*
 * test_d3d10_umd.c - Host validation suite for experimental modular D3D10 / D3D10.1 UMD.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d10_modules.h"

HRESULT APIENTRY OpenAdapter10(D3D10DDIARG_OPENADAPTER *pOpenData);
HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *pOpenData);

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s (line %d): %s\n", __FILE__, __LINE__, (msg)); \
        return 1; \
    } \
} while (0)

int main(void)
{
    printf("[test_d3d10_umd] Running experimental D3D10 / D3D10.1 UMD tests...\n");
    MaliGpuBridgeSetDefaultBackend(MALI_BRIDGE_BACKEND_MOCK);

    /* 1. OpenAdapter10_2 + GetSupportedVersions */
    D3D10DDI_ADAPTERFUNCS ad_funcs;
    D3D10_2DDI_ADAPTERFUNCS ad2_funcs;
    memset(&ad_funcs, 0, sizeof(ad_funcs));
    memset(&ad2_funcs, 0, sizeof(ad2_funcs));

    D3D10DDIARG_OPENADAPTER open_arg;
    memset(&open_arg, 0, sizeof(open_arg));
    open_arg.Interface = D3D10_1_DDI_INTERFACE_VERSION;
    open_arg.pAdapterFuncs_2 = &ad2_funcs;

    CHECK(OpenAdapter10_2(&open_arg) == S_OK, "OpenAdapter10_2 succeeded");
    CHECK(open_arg.hAdapter.pDrvPrivate != NULL, "Adapter private handle created");
    CHECK(ad2_funcs.pfnGetSupportedVersions != NULL, "GetSupportedVersions populated");

    UINT32 num_vers = 0u;
    CHECK(ad2_funcs.pfnGetSupportedVersions(open_arg.hAdapter, &num_vers, NULL) == S_OK, "Query version count");
    CHECK(num_vers >= 2u, "Reports D3D10.0 + D3D10.1 versions");

    /* 2. CreateDevice (D3D10.1) */
    D3D10DDIARG_CALCPRIVATEDEVICESIZE dev_sz_arg;
    memset(&dev_sz_arg, 0, sizeof(dev_sz_arg));
    dev_sz_arg.Interface = D3D10_1_DDI_INTERFACE_VERSION;
    SIZE_T dev_sz = ad2_funcs.pfnCalcPrivateDeviceSize(open_arg.hAdapter, &dev_sz_arg);
    CHECK(dev_sz >= sizeof(MaliD3D10Device), "CalcPrivateDeviceSize valid");

    void *dev_mem = calloc(1u, dev_sz);
    CHECK(dev_mem != NULL, "Alloc device storage");

    D3D10_1DDI_DEVICEFUNCS f;
    DXGI1_1_DDI_BASE_FUNCTIONS dxgi_f;
    memset(&f, 0, sizeof(f));
    memset(&dxgi_f, 0, sizeof(dxgi_f));

    D3D10DDIARG_CREATEDEVICE create_dev;
    memset(&create_dev, 0, sizeof(create_dev));
    create_dev.Interface = D3D10_1_DDI_INTERFACE_VERSION;
    create_dev.hDrvDevice.pDrvPrivate = dev_mem;
    create_dev.p10_1DeviceFuncs = &f;
    create_dev.DXGIBaseDDI.pDXGIDDIBaseFunctions2 = &dxgi_f;

    CHECK(ad2_funcs.pfnCreateDevice(open_arg.hAdapter, &create_dev) == S_OK, "CreateDevice 10.1");
    CHECK(f.pfnDraw != NULL && f.pfnCreateResource != NULL && dxgi_f.pfnPresent != NULL,
          "Core D3D10.1 + DXGI1.1 tables populated");

    D3D10DDI_HDEVICE hDev = create_dev.hDrvDevice;
    MaliD3D10Device *dev = (MaliD3D10Device *)dev_mem;

    /* 3. Format & MSAA check */
    UINT fmt_caps = 0u;
    f.pfnCheckFormatSupport(hDev, DXGI_FORMAT_B8G8R8A8_UNORM, &fmt_caps);
    CHECK(fmt_caps != 0u, "BGRA8 supported");
    UINT msaa = 0u;
    f.pfnCheckMultisampleQualityLevels(hDev, DXGI_FORMAT_B8G8R8A8_UNORM, 4u, &msaa);
    CHECK(msaa == 1u, "4x MSAA supported on BGRA8");

    /* 4. Create 64x64 BGRA8 RenderTarget + RTV + ClearRTV */
    D3D10DDI_MIPINFO mip0 = { 64u, 64u, 1u, 64u, 64u, 1u };
    D3D10DDIARG_CREATERESOURCE rt_desc;
    memset(&rt_desc, 0, sizeof(rt_desc));
    rt_desc.pMipInfoList = &mip0;
    rt_desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    rt_desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    rt_desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
    rt_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rt_desc.SampleDesc.Count = 1u;
    rt_desc.MipLevels = 1u;
    rt_desc.ArraySize = 1u;

    SIZE_T r_sz = f.pfnCalcPrivateResourceSize(hDev, &rt_desc);
    void *rt_mem = calloc(1u, r_sz);
    D3D10DDI_HRESOURCE hRT = { rt_mem };
    D3D10DDI_HRTRESOURCE hRtRT = { (void *)0x1001 };
    f.pfnCreateResource(hDev, &rt_desc, hRT, hRtRT);
    MaliD3D10Resource *rt = (MaliD3D10Resource *)rt_mem;
    CHECK(rt->bo.handle != 0u && rt->bo.cpu_va != NULL, "RT BO allocated");

    D3D10DDIARG_CREATERENDERTARGETVIEW rtv_desc;
    memset(&rtv_desc, 0, sizeof(rtv_desc));
    rtv_desc.hDrvResource = hRT;
    rtv_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rtv_desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;

    void *rtv_mem = calloc(1u, f.pfnCalcPrivateRenderTargetViewSize(hDev, &rtv_desc));
    D3D10DDI_HRENDERTARGETVIEW hRTV = { rtv_mem };
    D3D10DDI_HRTRENDERTARGETVIEW hRtRTV = { (void *)0x2001 };
    f.pfnCreateRenderTargetView(hDev, &rtv_desc, hRTV, hRtRTV);

    FLOAT clear_col[4] = { 1.0f, 0.0f, 0.0f, 1.0f }; /* Red -> BGRA 0xFFFF0000 */
    f.pfnClearRenderTargetView(hDev, hRTV, clear_col);
    CHECK(*(uint32_t *)rt->bo.cpu_va == 0xFFFF0000u, "ClearRenderTargetView wrote BGRA red");

    /* 5. Create VS + PS shaders, bind RT, Viewport, Draw */
    UINT raw_vs[4] = { (1u << 16) | 0x40u, 4u, 0u, 0u }; /* VS SM 4.0 */
    UINT raw_ps[4] = { (0u << 16) | 0x40u, 4u, 0u, 0u }; /* PS SM 4.0 */
    D3D10DDIARG_STAGE_IO_SIGNATURES sigs;
    memset(&sigs, 0, sizeof(sigs));

    void *vs_mem = calloc(1u, f.pfnCalcPrivateShaderSize(hDev, raw_vs, &sigs));
    void *ps_mem = calloc(1u, f.pfnCalcPrivateShaderSize(hDev, raw_ps, &sigs));
    D3D10DDI_HSHADER hVS = { vs_mem }, hPS = { ps_mem };
    D3D10DDI_HRTSHADER hRtSh = { (void *)0x3001 };
    f.pfnCreateVertexShader(hDev, raw_vs, hVS, hRtSh, &sigs);
    f.pfnCreatePixelShader(hDev, raw_ps, hPS, hRtSh, &sigs);

    f.pfnVsSetShader(hDev, hVS);
    f.pfnPsSetShader(hDev, hPS);
    D3D10DDI_HDEPTHSTENCILVIEW null_dsv = { NULL };
    f.pfnSetRenderTargets(hDev, &hRTV, 1u, 0u, null_dsv);
    D3D10_DDI_VIEWPORT vp = { 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f };
    f.pfnSetViewports(hDev, 1u, 0u, &vp);
    f.pfnIaSetTopology(hDev, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    f.pfnDraw(hDev, 3u, 0u);
    CHECK(dev->draw_count == 1u, "Draw recorded & submitted to Valhall JM render pair");
    CHECK(dev->bridge->stats.render_pairs_submitted >= 1ull, "Bridge received render pair");

    /* 6. DXGI Present */
    DXGI_DDI_ARG_PRESENT pres;
    memset(&pres, 0, sizeof(pres));
    pres.hDevice = (DXGI_DDI_HDEVICE)(uintptr_t)dev_mem;
    pres.hSurfaceToPresent = (DXGI_DDI_HRESOURCE)(uintptr_t)rt_mem;
    CHECK(dxgi_f.pfnPresent(&pres) == S_OK, "DXGI Present succeeded");
    CHECK(dev->present_count == 1u, "Present counter incremented");

    /* 7. Clean teardown & zero BO leak check */
    f.pfnDestroyShader(hDev, hVS);
    f.pfnDestroyShader(hDev, hPS);
    f.pfnDestroyRenderTargetView(hDev, hRTV);
    f.pfnDestroyResource(hDev, hRT);
    free(vs_mem); free(ps_mem); free(rtv_mem); free(rt_mem);

    MaliGpuBridge *bridge = dev->bridge;
    f.pfnDestroyDevice(hDev);
    free(dev_mem);
    CHECK(bridge->stats.bos_allocated == bridge->stats.bos_freed && bridge->stats.bytes_live == 0ull,
          "Zero BO leaks after D3D10 teardown");
    CHECK(ad2_funcs.pfnCloseAdapter(open_arg.hAdapter) == S_OK, "CloseAdapter succeeded");

    printf("[test_d3d10_umd] ALL PASSED.\n");
    return 0;
}
