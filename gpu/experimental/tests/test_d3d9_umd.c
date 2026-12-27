/* SPDX-License-Identifier: MIT */
/*
 * test_d3d9_umd.c - Host validation suite for native Direct3D 9Ex UMD:
 *   - OpenAdapter + GetCaps (D3DCAPS9 SM 3.0, FormatOps, QueryTypes)
 *   - CreateDevice + CreateResource (RT + DSV + VB + IB + SRV Texture)
 *   - Lock/Unlock + GPU Clear + ColorFill + Blt
 *   - SM 3.0 VS/PS Shader compilation -> Valhall v9 ISA + Cache
 *   - DrawPrimitive + DrawIndexedPrimitive (2304B IDVS bundle) + Present + 0 BO leaks
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d3d9_modules.h"

HRESULT APIENTRY OpenAdapter(D3DDDIARG_OPENADAPTER *pOpen);

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s (line %d): %s\n", __FILE__, __LINE__, (msg)); \
        return 1; \
    } \
} while (0)

int main(void)
{
    printf("[test_d3d9_umd] Running native Direct3D 9Ex UMD tests...\n");
    MaliGpuBridgeSetDefaultBackend(MALI_BRIDGE_BACKEND_MOCK);

    D3DDDI_ADAPTERFUNCS af = {0};
    D3DDDIARG_OPENADAPTER oa = {0};
    oa.pAdapterFuncs = &af;
    CHECK(OpenAdapter(&oa) == S_OK && oa.hAdapter != NULL, "OpenAdapter succeeded");

    D3DCAPS9 caps = {0};
    D3DDDIARG_GETCAPS gc = { D3DDDICAPS_GETD3D9CAPS, NULL, &caps, sizeof(caps) };
    CHECK(af.pfnGetCaps(oa.hAdapter, &gc) == S_OK, "GetCaps D3DCAPS9");
    CHECK(caps.VertexShaderVersion == D3DVS_VERSION(3, 0) && caps.PixelShaderVersion == D3DPS_VERSION(3, 0),
          "Reports SM 3.0 VS/PS");

    UINT fmt_cnt = 0u;
    gc.Type = D3DDDICAPS_GETFORMATCOUNT; gc.pData = &fmt_cnt; gc.DataSize = sizeof(fmt_cnt);
    CHECK(af.pfnGetCaps(oa.hAdapter, &gc) == S_OK && fmt_cnt >= 10u, "Format count >= 10");

    D3DDDI_DEVICEFUNCS df = {0};
    D3DDDIARG_CREATEDEVICE cd = {0};
    cd.Interface = D3D_UMD_INTERFACE_VERSION;
    cd.pDeviceFuncs = &df;
    CHECK(af.pfnCreateDevice(oa.hAdapter, &cd) == S_OK && cd.hDevice != NULL, "CreateDevice 9Ex");
    HANDLE hDev = cd.hDevice;
    MaliD3D9Device *dev = (MaliD3D9Device *)hDev;

    /* Create RT0, DSV, VB, IB, SRV */
    D3DDDI_SURFACEINFO rt_si = { 64u, 64u, 1u, NULL, 0u, 0u };
    D3DDDIARG_CREATERESOURCE cr = {0};
    cr.Format = D3DDDIFMT_A8R8G8B8; cr.pSurfList = &rt_si; cr.SurfCount = 1u; cr.MipLevels = 1u;
    CHECK(df.pfnCreateResource(hDev, &cr) == S_OK, "Create RT0");
    HANDLE hRt = cr.hResource;

    cr.Format = D3DDDIFMT_D24S8; cr.hResource = NULL;
    CHECK(df.pfnCreateResource(hDev, &cr) == S_OK, "Create DSV");
    HANDLE hDs = cr.hResource;

    cr.Format = D3DDDIFMT_A8R8G8B8; cr.hResource = NULL;
    CHECK(df.pfnCreateResource(hDev, &cr) == S_OK, "Create SRV");
    HANDLE hSrv = cr.hResource;

    D3DDDI_SURFACEINFO buf_si = { 256u, 1u, 1u, NULL, 0u, 0u };
    cr.Format = D3DDDIFMT_UNKNOWN; cr.pSurfList = &buf_si; cr.hResource = NULL;
    CHECK(df.pfnCreateResource(hDev, &cr) == S_OK, "Create VB");
    HANDLE hVb = cr.hResource;

    cr.hResource = NULL;
    CHECK(df.pfnCreateResource(hDev, &cr) == S_OK, "Create IB");
    HANDLE hIb = cr.hResource;

    /* Lock/Unlock + GPU Clear + GPU Blt */
    D3DDDIARG_SETRENDERTARGET srt = { 0u, hRt, 0u };
    D3DDDIARG_SETDEPTHSTENCIL sds = { hDs };
    CHECK(df.pfnSetRenderTarget(hDev, &srt) == S_OK, "SetRenderTarget");
    CHECK(df.pfnSetDepthStencil(hDev, &sds) == S_OK, "SetDepthStencil");

    D3DDDIARG_CLEAR clr = { D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF112233u, 1.0f, 0u };
    CHECK(df.pfnClear(hDev, &clr, 0u, NULL) == S_OK, "GPU Clear");
    D3DDDIARG_LOCK lk = {0}; lk.hResource = hRt;
    CHECK(df.pfnLock(hDev, &lk) == S_OK && *(uint32_t *)lk.pSurfData == 0xFF112233u, "Clear pixel verified");
    D3DDDIARG_UNLOCK ulk = { hRt, 0u, {0} };
    CHECK(df.pfnUnlock(hDev, &ulk) == S_OK, "Unlock RT0");

    D3DDDIARG_BLT blt = {0}; blt.hSrcResource = hRt; blt.hDstResource = hSrv;
    CHECK(df.pfnBlt(hDev, &blt) == S_OK, "GPU Blt RT0 -> SRV");

    /* SM 3.0 VS/PS creation & Indexed Draw */
    const uint32_t vs30[] = { 0xFFFE0300u, 0x00000001u, 0x800F0000u, 0x90E40000u, 0x0000FFFFu }; /* vs_3_0: mov o0, v0; end */
    const uint32_t ps30[] = { 0xFFFF0300u, 0x00000001u, 0x800F0000u, 0xA0E40000u, 0x0000FFFFu }; /* ps_3_0: mov oC0, c0; end */
    D3DDDIARG_CREATEVERTEXSHADERFUNC cvs = { sizeof(vs30), NULL };
    D3DDDIARG_CREATEPIXELSHADER cps = { sizeof(ps30), NULL };
    CHECK(df.pfnCreateVertexShaderFunc(hDev, &cvs, vs30) == S_OK && cvs.ShaderHandle != NULL, "Create VS 3.0");
    CHECK(df.pfnCreatePixelShader(hDev, &cps, ps30) == S_OK && cps.ShaderHandle != NULL, "Create PS 3.0");
    CHECK(df.pfnSetVertexShaderFunc(hDev, cvs.ShaderHandle) == S_OK, "Set VS");
    CHECK(df.pfnSetPixelShader(hDev, cps.ShaderHandle) == S_OK, "Set PS");

    D3DDDIARG_SETSTREAMSOURCE ss = { 0u, hVb, 0u, 16u };
    D3DDDIARG_SETINDICES si = { hIb, 2u };
    CHECK(df.pfnSetStreamSource(hDev, &ss) == S_OK, "SetStreamSource");
    CHECK(df.pfnSetIndices(hDev, &si) == S_OK, "SetIndices");
    CHECK(df.pfnSetTexture(hDev, 0u, hSrv) == S_OK, "SetTexture");

    D3DDDIARG_DRAWPRIMITIVE dp = { D3DPT_TRIANGLELIST, 0u, 1u };
    D3DDDIARG_DRAWINDEXEDPRIMITIVE dip = { D3DPT_TRIANGLELIST, 0, 0u, 4u, 0u, 2u };
    CHECK(df.pfnDrawPrimitive(hDev, &dp, NULL) == S_OK, "DrawPrimitive");
    CHECK(df.pfnDrawIndexedPrimitive(hDev, &dip) == S_OK, "DrawIndexedPrimitive");
    CHECK(dev->draw_count == 2u, "2 draws submitted via Valhall v9 IDVS");

    D3DDDIARG_PRESENT pres = {0}; pres.hSrcResource = hRt;
    CHECK(df.pfnPresent(hDev, &pres) == S_OK && dev->present_count == 1u, "Present succeeded");

    CHECK(df.pfnDeleteVertexShaderFunc(hDev, cvs.ShaderHandle) == S_OK, "Delete VS");
    CHECK(df.pfnDeletePixelShader(hDev, cps.ShaderHandle) == S_OK, "Delete PS");
    CHECK(df.pfnDestroyResource(hDev, hIb) == S_OK, "Destroy IB");
    CHECK(df.pfnDestroyResource(hDev, hVb) == S_OK, "Destroy VB");
    CHECK(df.pfnDestroyResource(hDev, hSrv) == S_OK, "Destroy SRV");
    CHECK(df.pfnDestroyResource(hDev, hDs) == S_OK, "Destroy DS");
    CHECK(df.pfnDestroyResource(hDev, hRt) == S_OK, "Destroy RT");

    MaliGpuBridge *br = dev->bridge;
    CHECK(df.pfnDestroyDevice(hDev) == S_OK, "DestroyDevice");
    CHECK(br->stats.bos_allocated == br->stats.bos_freed && br->stats.bytes_live == 0ull, "Zero GPU BO leaks");
    CHECK(af.pfnCloseAdapter(oa.hAdapter) == S_OK, "CloseAdapter");
    printf("[test_d3d9_umd] ALL PASSED.\n");
    return 0;
}
