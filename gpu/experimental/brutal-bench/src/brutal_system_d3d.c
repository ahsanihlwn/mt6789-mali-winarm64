/* SPDX-License-Identifier: MIT */
/*
 * brutal_system_d3d.c - Brutal OS-level Direct3D 11 / 10.1 / 9Ex / 12 stress tests.
 *
 * Uses dynamic LoadLibraryA (zero static links to d3d*.dll / dxguid.lib / d3dcompiler)
 * and precompiled DXBC shaders from brutal_shaders.h so it runs cleanly on minimal
 * Windows 11 IoT Enterprise LTSC ARM64, x64 Prism, and x86 WoW64.
 */
#include "brutal_bench.h"
#include "brutal_shaders.h"

#include <d3d9.h>
#include <dxgi1_4.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d12.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Exact COM IIDs (zero dxguid.lib dependency). */
static const GUID kIID_IDXGIFactory1 =
    { 0x770aae78u, 0xf26fu, 0x4dbau, { 0xa8u, 0x29u, 0x25u, 0x3cu, 0x83u, 0xd1u, 0xb3u, 0x87u } };
static const GUID kIID_ID3D12Device =
    { 0x189819f1u, 0x1db6u, 0x4b57u, { 0xbeu, 0x54u, 0x18u, 0x21u, 0x33u, 0x9bu, 0x85u, 0xf7u } };
static const GUID kIID_ID3D12CommandQueue =
    { 0x0ec870a6u, 0x5d7eu, 0x4c22u, { 0x8cu, 0xfcu, 0x5bu, 0xaau, 0xe0u, 0x76u, 0x16u, 0xedu } };
static const GUID kIID_ID3D12CommandAllocator =
    { 0x6102dee4u, 0xaf59u, 0x4b09u, { 0xb9u, 0x99u, 0xb4u, 0x4du, 0x73u, 0xf0u, 0x9bu, 0x24u } };
static const GUID kIID_ID3D12GraphicsCommandList =
    { 0x5b160d0fu, 0xac1bu, 0x4185u, { 0x8bu, 0xa8u, 0xb3u, 0xaeu, 0x42u, 0xa5u, 0xa4u, 0x55u } };
static const GUID kIID_ID3D12Fence =
    { 0x0a753dcfu, 0xc4d8u, 0x4b91u, { 0xadu, 0xf6u, 0xbeu, 0x5au, 0x60u, 0xd9u, 0x5au, 0x76u } };
static const GUID kIID_ID3D12Resource =
    { 0x696442beu, 0xa72eu, 0x4059u, { 0xbcu, 0x79u, 0x5bu, 0x5cu, 0x98u, 0x04u, 0x0fu, 0xadu } };

typedef struct BrutalVtx {
    float pos[4];
    float col[4];
} BrutalVtx;

static void WideToAscii(const WCHAR *w, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    size_t i = 0u;
    if (w) {
        while (w[i] && i + 1u < cap) {
            out[i] = (w[i] >= 32u && w[i] < 127u) ? (char)w[i] : '?';
            i++;
        }
    }
    out[i] = '\0';
}

static bool PixelNear(uint8_t actual, uint8_t expected, int tol)
{
    int d = (int)actual - (int)expected;
    return (d >= -tol) && (d <= tol);
}

static HWND CreateBenchWindow(void)
{
    WNDCLASSA wc = {0};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "MaliBrutalBenchWnd";
    RegisterClassA(&wc);
    return CreateWindowExA(0u, wc.lpszClassName, "MaliBrutal", WS_POPUP,
                           0, 0, 256, 256, NULL, NULL, wc.hInstance, NULL);
}

/* ============================================================================
 * 1. DIRECT3D 11 BRUTAL SUITE (Priority #1 — DWM / Desktop / Modern Games)
 * ============================================================================ */
typedef HRESULT (WINAPI *PFN_CreateDXGIFactory1)(REFIID, void **);
typedef HRESULT (WINAPI *PFN_D3D11CreateDevice)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

static void RunSystemD3D11(const BrutalConfig *cfg, BrutalReport *rep)
{
    HMODULE mod_dxgi = LoadLibraryA("dxgi.dll");
    HMODULE mod_d11  = LoadLibraryA("d3d11.dll");
    if (!mod_dxgi || !mod_d11) {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D11", "init");
        BrutalFinishCase(rep, c, BRUTAL_SKIP, "dxgi.dll/d3d11.dll unavailable");
        if (mod_d11) FreeLibrary(mod_d11);
        if (mod_dxgi) FreeLibrary(mod_dxgi);
        return;
    }

    PFN_CreateDXGIFactory1 pFac = (PFN_CreateDXGIFactory1)(void *)GetProcAddress(mod_dxgi, "CreateDXGIFactory1");
    PFN_D3D11CreateDevice  pDev = (PFN_D3D11CreateDevice)(void *)GetProcAddress(mod_d11, "D3D11CreateDevice");
    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *ad = NULL;
    char adapter_name[128] = {0};
    if (pFac && SUCCEEDED(pFac(&kIID_IDXGIFactory1, (void **)&fac)) && fac) {
        if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(fac, 0u, &ad)) && ad) {
            DXGI_ADAPTER_DESC1 desc = {0};
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &desc)))
                WideToAscii(desc.Description, adapter_name, sizeof(adapter_name));
        }
    }

    static const D3D_FEATURE_LEVEL kLevels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
    };
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL fl = (D3D_FEATURE_LEVEL)0;
    HRESULT hr = pDev ? pDev((IDXGIAdapter *)ad, ad ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                             NULL, 0u, kLevels, 4u, D3D11_SDK_VERSION, &dev, &fl, &ctx) : E_FAIL;
    if (FAILED(hr) || !dev || !ctx) {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D11", "create_device");
        char msg[128];
        snprintf(msg, sizeof(msg), "D3D11CreateDevice failed hr=0x%08lX", (unsigned long)hr);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, msg);
        if (ad) IDXGIAdapter1_Release(ad);
        if (fac) IDXGIFactory1_Release(fac);
        FreeLibrary(mod_d11); FreeLibrary(mod_dxgi);
        return;
    }

    /* --- Case 1A: Pixel Integrity + Scissored Sub-Rect Clear + 4x MRT --- */
    {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D11", "mrt4_scissor_pixel_proof");
        snprintf(c->adapter, sizeof(c->adapter), "%s (FL %X_%X)", adapter_name, ((UINT)fl >> 12) & 0xFu, ((UINT)fl >> 8) & 0xFu);
        const double t0 = BrutalNowUs();

        D3D11_TEXTURE2D_DESC td = {0};
        td.Width = 256u; td.Height = 256u; td.MipLevels = 1u; td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;

        ID3D11Texture2D *rt[4] = {0};
        ID3D11RenderTargetView *rtv[4] = {0};
        bool ok = true;
        for (int i = 0; i < 4 && ok; ++i) {
            ok = SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt[i])) &&
                 SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt[i], NULL, &rtv[i]));
        }

        D3D11_TEXTURE2D_DESC stgd = td;
        stgd.Usage = D3D11_USAGE_STAGING; stgd.BindFlags = 0u; stgd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D *stg0 = NULL, *stg1 = NULL;
        ok = ok && SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &stgd, NULL, &stg0)) &&
                   SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &stgd, NULL, &stg1));

        ID3D11VertexShader *vs = NULL;
        ID3D11PixelShader  *ps = NULL;
        ID3D11InputLayout  *il = NULL;
        ID3D11Buffer       *vb = NULL;
        ID3D11RasterizerState *rs = NULL;

        static const D3D11_INPUT_ELEMENT_DESC ied[2] = {
            { "POSITION", 0u, DXGI_FORMAT_R32G32B32A32_FLOAT, 0u, 0u,  D3D11_INPUT_PER_VERTEX_DATA, 0u },
            { "COLOR",    0u, DXGI_FORMAT_R32G32B32A32_FLOAT, 0u, 16u, D3D11_INPUT_PER_VERTEX_DATA, 0u }
        };
        /* Fullscreen quad covering [-1,1] painted RGBA = (0.25, 0.50, 0.75, 1.0) -> BGRA ~ (191,128,64,255) */
        static const BrutalVtx quad[6] = {
            { { -1.0f, -1.0f, 0.5f, 1.0f }, { 0.25f, 0.50f, 0.75f, 1.0f } },
            { { -1.0f,  1.0f, 0.5f, 1.0f }, { 0.25f, 0.50f, 0.75f, 1.0f } },
            { {  1.0f,  1.0f, 0.5f, 1.0f }, { 0.25f, 0.50f, 0.75f, 1.0f } },
            { { -1.0f, -1.0f, 0.5f, 1.0f }, { 0.25f, 0.50f, 0.75f, 1.0f } },
            { {  1.0f,  1.0f, 0.5f, 1.0f }, { 0.25f, 0.50f, 0.75f, 1.0f } },
            { {  1.0f, -1.0f, 0.5f, 1.0f }, { 0.25f, 0.50f, 0.75f, 1.0f } }
        };
        D3D11_BUFFER_DESC vbd = { sizeof(quad), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0u, 0u, 0u };
        D3D11_SUBRESOURCE_DATA vsd = { quad, 0u, 0u };
        D3D11_RASTERIZER_DESC rsd = { D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0.0f, 0.0f, TRUE, TRUE, FALSE, FALSE };

        ok = ok && SUCCEEDED(ID3D11Device_CreateVertexShader(dev, kBrutalVs40, sizeof(kBrutalVs40), NULL, &vs))
                && SUCCEEDED(ID3D11Device_CreatePixelShader(dev, kBrutalPs40Mrt, sizeof(kBrutalPs40Mrt), NULL, &ps))
                && SUCCEEDED(ID3D11Device_CreateInputLayout(dev, ied, 2u, kBrutalVs40, sizeof(kBrutalVs40), &il))
                && SUCCEEDED(ID3D11Device_CreateBuffer(dev, &vbd, &vsd, &vb))
                && SUCCEEDED(ID3D11Device_CreateRasterizerState(dev, &rsd, &rs));

        if (ok) {
            const float bg[4] = { 0.90f, 0.10f, 0.10f, 1.0f };
            for (int i = 0; i < 4; ++i)
                ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv[i], bg);

            ID3D11DeviceContext_OMSetRenderTargets(ctx, 4u, rtv, NULL);
            D3D11_VIEWPORT vp = { 0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 1.0f };
            ID3D11DeviceContext_RSSetViewports(ctx, 1u, &vp);
            ID3D11DeviceContext_RSSetState(ctx, rs);
            /* Scissor draw ONLY to center [64..192, 64..192]: corners must stay red bg! */
            D3D11_RECT sc = { 64, 64, 192, 192 };
            ID3D11DeviceContext_RSSetScissorRects(ctx, 1u, &sc);
            UINT stride = sizeof(BrutalVtx), off = 0u;
            ID3D11DeviceContext_IASetInputLayout(ctx, il);
            ID3D11DeviceContext_IASetVertexBuffers(ctx, 0u, 1u, &vb, &stride, &off);
            ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0u);
            ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0u);
            ID3D11DeviceContext_Draw(ctx, 6u, 0u);

            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stg0, (ID3D11Resource *)rt[0]);
            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stg1, (ID3D11Resource *)rt[1]);
            ID3D11DeviceContext_Flush(ctx);

            D3D11_MAPPED_SUBRESOURCE m0 = {0}, m1 = {0};
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stg0, 0u, D3D11_MAP_READ, 0u, &m0)) &&
                SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stg1, 0u, D3D11_MAP_READ, 0u, &m1))) {
                const uint8_t *p0 = (const uint8_t *)m0.pData;
                const uint8_t *p1 = (const uint8_t *)m1.pData;
                /* Corner (8,8) must be un-overwritten Clear red: B~26, G~26, R~230 */
                const uint8_t *c0 = p0 + 8u * m0.RowPitch + 8u * 4u;
                /* Center (128,128) RT0 = (R=64, G=128, B=191) -> BGRA = (191, 128, 64) */
                const uint8_t *mid0 = p0 + 128u * m0.RowPitch + 128u * 4u;
                /* Center (128,128) RT1 = swizzled (R=G=128, G=B=191, B=R=64) -> BGRA = (64, 191, 128) */
                const uint8_t *mid1 = p1 + 128u * m1.RowPitch + 128u * 4u;

                const bool corner_ok = PixelNear(c0[2], 230, 4) && PixelNear(c0[1], 26, 4) && PixelNear(c0[0], 26, 4);
                const bool rt0_ok    = PixelNear(mid0[2], 64, 4) && PixelNear(mid0[1], 128, 4) && PixelNear(mid0[0], 191, 4);
                const bool rt1_ok    = PixelNear(mid1[2], 128, 4) && PixelNear(mid1[1], 191, 4) && PixelNear(mid1[0], 64, 4);

                char msg[240];
                snprintf(msg, sizeof(msg),
                         "CornerRGB=(%u,%u,%u) RT0_MidRGB=(%u,%u,%u) RT1_MidRGB=(%u,%u,%u)",
                         c0[2], c0[1], c0[0], mid0[2], mid0[1], mid0[0], mid1[2], mid1[1], mid1[0]);
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stg1, 0u);
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stg0, 0u);
                c->metrics.elapsed_ms = (BrutalNowUs() - t0) / 1000.0;
                c->metrics.ops_completed = 1u;
                BrutalFinishCase(rep, c, (corner_ok && rt0_ok && rt1_ok) ? BRUTAL_PASS : BRUTAL_FAIL, msg);
            } else {
                BrutalFinishCase(rep, c, BRUTAL_FAIL, "Staging texture Map(READ) failed");
            }
        } else {
            BrutalFinishCase(rep, c, BRUTAL_FAIL, "Failed creating 4xMRT/shader resources");
        }

        if (rs) ID3D11RasterizerState_Release(rs);
        if (vb) ID3D11Buffer_Release(vb);
        if (il) ID3D11InputLayout_Release(il);
        if (ps) ID3D11PixelShader_Release(ps);
        if (vs) ID3D11VertexShader_Release(vs);
        if (stg1) ID3D11Texture2D_Release(stg1);
        if (stg0) ID3D11Texture2D_Release(stg0);
        for (int i = 0; i < 4; ++i) {
            if (rtv[i]) ID3D11RenderTargetView_Release(rtv[i]);
            if (rt[i])  ID3D11Texture2D_Release(rt[i]);
        }
    }

    /* --- Case 1B: Brutal Draw-Call + Dynamic WRITE_DISCARD VB Storm --- */
    {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D11", "draw_discard_storm");
        snprintf(c->adapter, sizeof(c->adapter), "%s", adapter_name);
        const uint32_t frames = BrutalScale(cfg, 16u, 40u, 100u, 240u);
        const uint32_t draws_per_frame = BrutalScale(cfg, 64u, 128u, 256u, 512u);

        D3D11_TEXTURE2D_DESC td = { 512u, 512u, 1u, 1u, DXGI_FORMAT_B8G8R8A8_UNORM, {1u, 0u},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0u, 0u };
        D3D11_TEXTURE2D_DESC dd = { 512u, 512u, 1u, 1u, DXGI_FORMAT_D24_UNORM_S8_UINT, {1u, 0u},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0u, 0u };
        ID3D11Texture2D *rt = NULL, *ds = NULL;
        ID3D11RenderTargetView *rtv = NULL;
        ID3D11DepthStencilView *dsv = NULL;
        ID3D11VertexShader *vs = NULL;
        ID3D11PixelShader  *ps = NULL;
        ID3D11InputLayout  *il = NULL;
        ID3D11Buffer *vb = NULL, *ib = NULL;
        ID3D11Query  *evq = NULL;

        static const D3D11_INPUT_ELEMENT_DESC ied[2] = {
            { "POSITION", 0u, DXGI_FORMAT_R32G32B32A32_FLOAT, 0u, 0u,  D3D11_INPUT_PER_VERTEX_DATA, 0u },
            { "COLOR",    0u, DXGI_FORMAT_R32G32B32A32_FLOAT, 0u, 16u, D3D11_INPUT_PER_VERTEX_DATA, 0u }
        };
        static const uint16_t idx[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
        D3D11_BUFFER_DESC vbd = { sizeof(BrutalVtx) * 4u, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0u, 0u };
        D3D11_BUFFER_DESC ibd = { sizeof(idx), D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER, 0u, 0u, 0u };
        D3D11_SUBRESOURCE_DATA isd = { idx, 0u, 0u };
        D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0u };

        bool ok = SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt)) &&
                  SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv)) &&
                  SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &dd, NULL, &ds)) &&
                  SUCCEEDED(ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)ds, NULL, &dsv)) &&
                  SUCCEEDED(ID3D11Device_CreateVertexShader(dev, kBrutalVs40, sizeof(kBrutalVs40), NULL, &vs)) &&
                  SUCCEEDED(ID3D11Device_CreatePixelShader(dev, kBrutalPs40Single, sizeof(kBrutalPs40Single), NULL, &ps)) &&
                  SUCCEEDED(ID3D11Device_CreateInputLayout(dev, ied, 2u, kBrutalVs40, sizeof(kBrutalVs40), &il)) &&
                  SUCCEEDED(ID3D11Device_CreateBuffer(dev, &vbd, NULL, &vb)) &&
                  SUCCEEDED(ID3D11Device_CreateBuffer(dev, &ibd, &isd, &ib)) &&
                  SUCCEEDED(ID3D11Device_CreateQuery(dev, &qd, &evq));

        double *frame_us = (double *)calloc(frames, sizeof(double));
        if (ok && frame_us) {
            D3D11_VIEWPORT vp = { 0.0f, 0.0f, 512.0f, 512.0f, 0.0f, 1.0f };
            UINT stride = sizeof(BrutalVtx), off = 0u;
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1u, &rtv, dsv);
            ID3D11DeviceContext_RSSetViewports(ctx, 1u, &vp);
            ID3D11DeviceContext_RSSetState(ctx, NULL);
            ID3D11DeviceContext_IASetInputLayout(ctx, il);
            ID3D11DeviceContext_IASetIndexBuffer(ctx, ib, DXGI_FORMAT_R16_UINT, 0u);
            ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0u);
            ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0u);

            const double t_all = BrutalNowUs();
            for (uint32_t f = 0u; f < frames && ok; ++f) {
                const double tf0 = BrutalNowUs();
                const float clr[4] = { (float)(f & 7u) * 0.1f, 0.2f, 0.3f, 1.0f };
                ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clr);
                ID3D11DeviceContext_ClearDepthStencilView(ctx, dsv, D3D11_CLEAR_DEPTH, 1.0f, 0u);
                for (uint32_t d = 0u; d < draws_per_frame; ++d) {
                    D3D11_MAPPED_SUBRESOURCE mv = {0};
                    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mv))) {
                        ok = false; break;
                    }
                    BrutalVtx *v = (BrutalVtx *)mv.pData;
                    const float x = -0.8f + (float)(d & 15u) * 0.1f;
                    const float y = -0.8f + (float)((d >> 4) & 15u) * 0.1f;
                    const float z = 0.9f - (float)d * 0.001f;
                    const float cr = (float)(d & 7u) / 7.0f;
                    v[0] = (BrutalVtx){ { x,        y,        z, 1.0f }, { cr, 0.5f, 0.8f, 1.0f } };
                    v[1] = (BrutalVtx){ { x,        y + 0.09f, z, 1.0f }, { cr, 0.5f, 0.8f, 1.0f } };
                    v[2] = (BrutalVtx){ { x + 0.09f, y + 0.09f, z, 1.0f }, { cr, 0.5f, 0.8f, 1.0f } };
                    v[3] = (BrutalVtx){ { x + 0.09f, y,        z, 1.0f }, { cr, 0.5f, 0.8f, 1.0f } };
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)vb, 0u);
                    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0u, 1u, &vb, &stride, &off);
                    ID3D11DeviceContext_DrawIndexed(ctx, 6u, 0u, 0);
                }
                ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)evq);
                ID3D11DeviceContext_Flush(ctx);
                BOOL done = FALSE;
                const double w0 = BrutalNowUs();
                while (!done && (BrutalNowUs() - w0) < 3000000.0) {
                    if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)evq, &done, sizeof(done), 0u) == S_OK && done)
                        break;
                    YieldProcessor();
                }
                if (!done) ok = false;
                frame_us[f] = BrutalNowUs() - tf0;
            }
            const double total_ms = (BrutalNowUs() - t_all) / 1000.0;
            const uint64_t total_draws = (uint64_t)frames * draws_per_frame;
            c->metrics.ops_completed = total_draws;
            c->metrics.elapsed_ms    = total_ms;
            c->metrics.ops_per_sec   = (total_ms > 0.0) ? ((double)total_draws * 1000.0 / total_ms) : 0.0;
            BrutalComputePercentiles(frame_us, frames, &c->metrics);
            char msg[220];
            snprintf(msg, sizeof(msg), "%u frames x %u indexed+discard draws (%llu total, %.1f FPS)",
                     frames, draws_per_frame, (unsigned long long)total_draws,
                     total_ms > 0.0 ? ((double)frames * 1000.0 / total_ms) : 0.0);
            BrutalFinishCase(rep, c, ok ? BRUTAL_PASS : BRUTAL_FAIL, msg);
        } else {
            BrutalFinishCase(rep, c, BRUTAL_FAIL, "Failed setup for D3D11 draw storm");
        }
        free(frame_us);
        if (evq) ID3D11Query_Release(evq);
        if (ib)  ID3D11Buffer_Release(ib);
        if (vb)  ID3D11Buffer_Release(vb);
        if (il)  ID3D11InputLayout_Release(il);
        if (ps)  ID3D11PixelShader_Release(ps);
        if (vs)  ID3D11VertexShader_Release(vs);
        if (dsv) ID3D11DepthStencilView_Release(dsv);
        if (ds)  ID3D11Texture2D_Release(ds);
        if (rtv) ID3D11RenderTargetView_Release(rtv);
        if (rt)  ID3D11Texture2D_Release(rt);
    }

    /* --- Case 1C: DirectCompute CS 5.0 + UAV Bit-Exact Verification --- */
    {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D11", "directcompute_cs50_uav");
        snprintf(c->adapter, sizeof(c->adapter), "%s", adapter_name);
        if (fl < D3D_FEATURE_LEVEL_11_0) {
            BrutalFinishCase(rep, c, BRUTAL_SKIP, "Active D3D11 driver exposes FL < 11_0 (CS 5.0 requires FL 11_0+)");
        } else {
            const uint32_t elems = BrutalScale(cfg, 4096u, 16384u, 65536u, 131072u);
            const uint32_t iters = BrutalScale(cfg, 8u, 20u, 60u, 150u);
            D3D11_BUFFER_DESC ubd = { elems * 4u, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS,
                                      0u, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4u };
            D3D11_BUFFER_DESC sbd = { elems * 4u, D3D11_USAGE_STAGING, 0u, D3D11_CPU_ACCESS_READ, 0u, 0u };
            ID3D11Buffer *ubuf = NULL, *sbuf = NULL;
            ID3D11UnorderedAccessView *uav = NULL;
            ID3D11ComputeShader *cs = NULL;
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud = { DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER, {{ 0u, elems, 0u }} };

            bool ok = SUCCEEDED(ID3D11Device_CreateBuffer(dev, &ubd, NULL, &ubuf)) &&
                      SUCCEEDED(ID3D11Device_CreateBuffer(dev, &sbd, NULL, &sbuf)) &&
                      SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)ubuf, &ud, &uav)) &&
                      SUCCEEDED(ID3D11Device_CreateComputeShader(dev, kBrutalCs50, sizeof(kBrutalCs50), NULL, &cs));
            if (ok) {
                const double t0 = BrutalNowUs();
                ID3D11DeviceContext_CSSetShader(ctx, cs, NULL, 0u);
                ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0u, 1u, &uav, NULL);
                for (uint32_t k = 0u; k < iters; ++k)
                    ID3D11DeviceContext_Dispatch(ctx, elems / 64u, 1u, 1u);
                ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)sbuf, (ID3D11Resource *)ubuf);
                ID3D11DeviceContext_Flush(ctx);

                D3D11_MAPPED_SUBRESOURCE mr = {0};
                uint32_t bad = 0u;
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sbuf, 0u, D3D11_MAP_READ, 0u, &mr))) {
                    const uint32_t *out = (const uint32_t *)mr.pData;
                    for (uint32_t x = 0u; x < elems; ++x) {
                        uint32_t v = (x * 2654435761u) ^ 0xA5A55A5Au;
                        v = ((v << 7) | (v >> 25)) + x;
                        if (out[x] != v) bad++;
                    }
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sbuf, 0u);
                } else {
                    ok = false;
                }
                const double ms = (BrutalNowUs() - t0) / 1000.0;
                c->metrics.elapsed_ms = ms;
                c->metrics.ops_completed = (uint64_t)elems * iters;
                c->metrics.ops_per_sec = (ms > 0.0) ? ((double)iters * 1000.0 / ms) : 0.0;
                char msg[200];
                snprintf(msg, sizeof(msg), "%u dispatches x %u threads, bad=%u (bit-exact verify)", iters, elems, bad);
                BrutalFinishCase(rep, c, (ok && bad == 0u) ? BRUTAL_PASS : BRUTAL_FAIL, msg);
            } else {
                BrutalFinishCase(rep, c, BRUTAL_FAIL, "Failed creating CS 5.0 / UAV resources");
            }
            if (cs) ID3D11ComputeShader_Release(cs);
            if (uav) ID3D11UnorderedAccessView_Release(uav);
            if (sbuf) ID3D11Buffer_Release(sbuf);
            if (ubuf) ID3D11Buffer_Release(ubuf);
        }
    }

    /* --- Case 1D: Rapid Texture2D + RTV Alloc/Clear/Destroy Churn --- */
    {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D11", "resource_alloc_churn");
        snprintf(c->adapter, sizeof(c->adapter), "%s", adapter_name);
        const uint32_t count = BrutalScale(cfg, 64u, 192u, 512u, 1024u);
        const double t0 = BrutalNowUs();
        bool ok = true;
        for (uint32_t i = 0u; i < count && ok; ++i) {
            D3D11_TEXTURE2D_DESC td = { 128u + (i & 3u) * 64u, 128u, 1u, 1u, DXGI_FORMAT_B8G8R8A8_UNORM,
                                        {1u, 0u}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0u, 0u };
            ID3D11Texture2D *t = NULL;
            ID3D11RenderTargetView *r = NULL;
            if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &t)) &&
                SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)t, NULL, &r))) {
                const float col[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
                ID3D11DeviceContext_ClearRenderTargetView(ctx, r, col);
                ID3D11RenderTargetView_Release(r);
                ID3D11Texture2D_Release(t);
            } else {
                ok = false;
            }
            if ((i & 31u) == 31u) ID3D11DeviceContext_Flush(ctx);
        }
        ID3D11DeviceContext_Flush(ctx);
        const double ms = (BrutalNowUs() - t0) / 1000.0;
        c->metrics.elapsed_ms = ms;
        c->metrics.ops_completed = count;
        c->metrics.ops_per_sec = (ms > 0.0) ? ((double)count * 1000.0 / ms) : 0.0;
        char msg[160];
        snprintf(msg, sizeof(msg), "%u Texture2D+RTV create/clear/destroy cycles", count);
        BrutalFinishCase(rep, c, ok ? BRUTAL_PASS : BRUTAL_FAIL, msg);
    }

    ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
    if (ad) IDXGIAdapter1_Release(ad);
    if (fac) IDXGIFactory1_Release(fac);
    FreeLibrary(mod_d11);
    FreeLibrary(mod_dxgi);
}

/* ============================================================================
 * 2. DIRECT3D 10.1 BRUTAL SUITE (Priority #1b)
 * ============================================================================ */
typedef HRESULT (WINAPI *PFN_D3D10CreateDevice1)(
    IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT,
    D3D10_FEATURE_LEVEL1, UINT, ID3D10Device1 **);

static void RunSystemD3D10(const BrutalConfig *cfg, BrutalReport *rep)
{
    HMODULE mod_dxgi = LoadLibraryA("dxgi.dll");
    HMODULE mod_d10  = LoadLibraryA("d3d10_1.dll");
    if (!mod_dxgi || !mod_d10) {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D10", "init");
        BrutalFinishCase(rep, c, BRUTAL_SKIP, "dxgi.dll/d3d10_1.dll unavailable");
        if (mod_d10) FreeLibrary(mod_d10);
        if (mod_dxgi) FreeLibrary(mod_dxgi);
        return;
    }

    PFN_CreateDXGIFactory1 pFac = (PFN_CreateDXGIFactory1)(void *)GetProcAddress(mod_dxgi, "CreateDXGIFactory1");
    PFN_D3D10CreateDevice1 pDev = (PFN_D3D10CreateDevice1)(void *)GetProcAddress(mod_d10, "D3D10CreateDevice1");
    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *ad = NULL;
    char adapter_name[128] = {0};
    if (pFac && SUCCEEDED(pFac(&kIID_IDXGIFactory1, (void **)&fac)) && fac) {
        if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(fac, 0u, &ad)) && ad) {
            DXGI_ADAPTER_DESC1 desc = {0};
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &desc)))
                WideToAscii(desc.Description, adapter_name, sizeof(adapter_name));
        }
    }

    ID3D10Device1 *dev = NULL;
    HRESULT hr = pDev ? pDev((IDXGIAdapter *)ad, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0u,
                             D3D10_FEATURE_LEVEL_10_1, D3D10_1_SDK_VERSION, &dev) : E_FAIL;
    if (FAILED(hr) && pDev) {
        hr = pDev((IDXGIAdapter *)ad, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0u,
                  D3D10_FEATURE_LEVEL_10_0, D3D10_1_SDK_VERSION, &dev);
    }

    BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D10", "draw_storm_and_readback");
    snprintf(c->adapter, sizeof(c->adapter), "%s", adapter_name);
    if (FAILED(hr) || !dev) {
        char msg[128];
        snprintf(msg, sizeof(msg), "D3D10CreateDevice1 failed hr=0x%08lX", (unsigned long)hr);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, msg);
        if (ad) IDXGIAdapter1_Release(ad);
        if (fac) IDXGIFactory1_Release(fac);
        FreeLibrary(mod_d10); FreeLibrary(mod_dxgi);
        return;
    }

    const uint32_t draws = BrutalScale(cfg, 512u, 2048u, 8192u, 20000u);
    D3D10_TEXTURE2D_DESC td = { 256u, 256u, 1u, 1u, DXGI_FORMAT_B8G8R8A8_UNORM, {1u, 0u},
                                D3D10_USAGE_DEFAULT, D3D10_BIND_RENDER_TARGET, 0u, 0u };
    D3D10_TEXTURE2D_DESC sd = { 256u, 256u, 1u, 1u, DXGI_FORMAT_B8G8R8A8_UNORM, {1u, 0u},
                                D3D10_USAGE_STAGING, 0u, D3D10_CPU_ACCESS_READ, 0u };
    ID3D10Texture2D *rt = NULL, *stg = NULL;
    ID3D10RenderTargetView *rtv = NULL;
    ID3D10VertexShader *vs = NULL;
    ID3D10PixelShader  *ps = NULL;
    ID3D10InputLayout  *il = NULL;
    ID3D10Buffer       *vb = NULL;
    static const D3D10_INPUT_ELEMENT_DESC ied[2] = {
        { "POSITION", 0u, DXGI_FORMAT_R32G32B32A32_FLOAT, 0u, 0u,  D3D10_INPUT_PER_VERTEX_DATA, 0u },
        { "COLOR",    0u, DXGI_FORMAT_R32G32B32A32_FLOAT, 0u, 16u, D3D10_INPUT_PER_VERTEX_DATA, 0u }
    };
    static const BrutalVtx quad[6] = {
        { { -1.0f, -1.0f, 0.5f, 1.0f }, { 0.125f, 0.75f, 0.50f, 1.0f } },
        { { -1.0f,  1.0f, 0.5f, 1.0f }, { 0.125f, 0.75f, 0.50f, 1.0f } },
        { {  1.0f,  1.0f, 0.5f, 1.0f }, { 0.125f, 0.75f, 0.50f, 1.0f } },
        { { -1.0f, -1.0f, 0.5f, 1.0f }, { 0.125f, 0.75f, 0.50f, 1.0f } },
        { {  1.0f,  1.0f, 0.5f, 1.0f }, { 0.125f, 0.75f, 0.50f, 1.0f } },
        { {  1.0f, -1.0f, 0.5f, 1.0f }, { 0.125f, 0.75f, 0.50f, 1.0f } }
    };
    D3D10_BUFFER_DESC vbd = { sizeof(quad), D3D10_USAGE_DYNAMIC, D3D10_BIND_VERTEX_BUFFER, D3D10_CPU_ACCESS_WRITE, 0u };
    bool ok = SUCCEEDED(ID3D10Device1_CreateTexture2D(dev, &td, NULL, &rt)) &&
              SUCCEEDED(ID3D10Device1_CreateTexture2D(dev, &sd, NULL, &stg)) &&
              SUCCEEDED(ID3D10Device1_CreateRenderTargetView(dev, (ID3D10Resource *)rt, NULL, &rtv)) &&
              SUCCEEDED(ID3D10Device1_CreateVertexShader(dev, kBrutalVs40, sizeof(kBrutalVs40), &vs)) &&
              SUCCEEDED(ID3D10Device1_CreatePixelShader(dev, kBrutalPs40Single, sizeof(kBrutalPs40Single), &ps)) &&
              SUCCEEDED(ID3D10Device1_CreateInputLayout(dev, ied, 2u, kBrutalVs40, sizeof(kBrutalVs40), &il)) &&
              SUCCEEDED(ID3D10Device1_CreateBuffer(dev, &vbd, NULL, &vb));

    if (ok) {
        const double t0 = BrutalNowUs();
        D3D10_VIEWPORT vp = { 0, 0, 256u, 256u, 0.0f, 1.0f };
        UINT stride = sizeof(BrutalVtx), off = 0u;
        const float bg[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        ID3D10Device1_OMSetRenderTargets(dev, 1u, &rtv, NULL);
        ID3D10Device1_RSSetViewports(dev, 1u, &vp);
        ID3D10Device1_IASetInputLayout(dev, il);
        ID3D10Device1_IASetPrimitiveTopology(dev, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D10Device1_VSSetShader(dev, vs);
        ID3D10Device1_PSSetShader(dev, ps);
        ID3D10Device1_ClearRenderTargetView(dev, rtv, bg);

        for (uint32_t i = 0u; i < draws && ok; ++i) {
            void *p = NULL;
            if (FAILED(ID3D10Buffer_Map(vb, D3D10_MAP_WRITE_DISCARD, 0u, &p))) { ok = false; break; }
            memcpy(p, quad, sizeof(quad));
            ID3D10Buffer_Unmap(vb);
            ID3D10Device1_IASetVertexBuffers(dev, 0u, 1u, &vb, &stride, &off);
            ID3D10Device1_Draw(dev, 6u, 0u);
            if ((i & 255u) == 255u) ID3D10Device1_Flush(dev);
        }
        ID3D10Device1_CopyResource(dev, (ID3D10Resource *)stg, (ID3D10Resource *)rt);
        ID3D10Device1_Flush(dev);

        D3D10_MAPPED_TEXTURE2D mt = {0};
        if (ok && SUCCEEDED(ID3D10Texture2D_Map(stg, 0u, D3D10_MAP_READ, 0u, &mt))) {
            const uint8_t *px = (const uint8_t *)mt.pData + 128u * mt.RowPitch + 128u * 4u;
            const bool px_ok = PixelNear(px[2], 32, 4) && PixelNear(px[1], 191, 4) && PixelNear(px[0], 128, 4);
            ID3D10Texture2D_Unmap(stg, 0u);
            const double ms = (BrutalNowUs() - t0) / 1000.0;
            c->metrics.elapsed_ms = ms;
            c->metrics.ops_completed = draws;
            c->metrics.ops_per_sec = (ms > 0.0) ? ((double)draws * 1000.0 / ms) : 0.0;
            char msg[200];
            snprintf(msg, sizeof(msg), "%u dynamic-VB draws, center RGB=(%u,%u,%u)", draws, px[2], px[1], px[0]);
            BrutalFinishCase(rep, c, px_ok ? BRUTAL_PASS : BRUTAL_FAIL, msg);
        } else {
            BrutalFinishCase(rep, c, BRUTAL_FAIL, "D3D10 staging readback failed");
        }
    } else {
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "Failed creating D3D10.1 resources");
    }

    if (vb) ID3D10Buffer_Release(vb);
    if (il) ID3D10InputLayout_Release(il);
    if (ps) ID3D10PixelShader_Release(ps);
    if (vs) ID3D10VertexShader_Release(vs);
    if (rtv) ID3D10RenderTargetView_Release(rtv);
    if (stg) ID3D10Texture2D_Release(stg);
    if (rt) ID3D10Texture2D_Release(rt);
    ID3D10Device1_Release(dev);
    if (ad) IDXGIAdapter1_Release(ad);
    if (fac) IDXGIFactory1_Release(fac);
    FreeLibrary(mod_d10);
    FreeLibrary(mod_dxgi);
}

/* ============================================================================
 * 3. DIRECT3D 9Ex BRUTAL SUITE (Priority #2 — GTA SA / GTA IV / TLauncher Killer!)
 * ============================================================================ */
typedef HRESULT (WINAPI *PFN_Direct3DCreate9Ex)(UINT, IDirect3D9Ex **);
typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT);

typedef struct D3D9RhwVtx {
    float    x, y, z, rhw;
    D3DCOLOR col;
} D3D9RhwVtx;

static void RunSystemD3D9(const BrutalConfig *cfg, BrutalReport *rep)
{
    HMODULE mod = LoadLibraryA("d3d9.dll");
    if (!mod) {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D9", "init");
        BrutalFinishCase(rep, c, BRUTAL_SKIP, "d3d9.dll unavailable");
        return;
    }

    PFN_Direct3DCreate9Ex p9Ex = (PFN_Direct3DCreate9Ex)(void *)GetProcAddress(mod, "Direct3DCreate9Ex");
    PFN_Direct3DCreate9   p9   = (PFN_Direct3DCreate9)(void *)GetProcAddress(mod, "Direct3DCreate9");
    IDirect3D9Ex *d3d9ex = NULL;
    IDirect3D9   *d3d9   = NULL;
    if (p9Ex && SUCCEEDED(p9Ex(D3D_SDK_VERSION, &d3d9ex)) && d3d9ex)
        d3d9 = (IDirect3D9 *)d3d9ex;
    else if (p9)
        d3d9 = p9(D3D_SDK_VERSION);

    if (!d3d9) {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D9", "create_d3d9");
        BrutalFinishCase(rep, c, BRUTAL_FAIL, "Direct3DCreate9(Ex) failed");
        FreeLibrary(mod);
        return;
    }

    char adapter_name[128] = {0};
    D3DADAPTER_IDENTIFIER9 ident = {0};
    if (SUCCEEDED(IDirect3D9_GetAdapterIdentifier(d3d9, 0u, 0u, &ident)))
        snprintf(adapter_name, sizeof(adapter_name), "%s", ident.Description);

    HWND hwnd = CreateBenchWindow();
    D3DPRESENT_PARAMETERS pp = {0};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    pp.BackBufferWidth = 256u;
    pp.BackBufferHeight = 256u;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;

    IDirect3DDevice9 *dev = NULL;
    HRESULT hr = IDirect3D9_CreateDevice(d3d9, 0u, D3DDEVTYPE_HAL, hwnd,
                                         D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_NOWINDOWCHANGES,
                                         &pp, &dev);
    if (FAILED(hr)) {
        hr = IDirect3D9_CreateDevice(d3d9, 0u, D3DDEVTYPE_HAL, hwnd,
                                     D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_NOWINDOWCHANGES,
                                     &pp, &dev);
    }
    if (FAILED(hr) || !dev) {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D9", "create_device");
        snprintf(c->adapter, sizeof(c->adapter), "%s", adapter_name);
        char msg[128];
        snprintf(msg, sizeof(msg), "CreateDevice(HAL) failed hr=0x%08lX", (unsigned long)hr);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, msg);
        if (hwnd) DestroyWindow(hwnd);
        IDirect3D9_Release(d3d9);
        FreeLibrary(mod);
        return;
    }

    /* --- Case 3A: Scissored Clear + ColorFill + FFP Draw + GetRenderTargetData Proof --- */
    {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D9", "scissor_clear_pixel_proof");
        snprintf(c->adapter, sizeof(c->adapter), "%s", adapter_name);
        const double t0 = BrutalNowUs();

        IDirect3DSurface9 *rt = NULL, *sys = NULL;
        bool ok = SUCCEEDED(IDirect3DDevice9_CreateRenderTarget(dev, 256u, 256u, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0u, FALSE, &rt, NULL)) &&
                  SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, 256u, 256u, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL));
        if (ok) {
            IDirect3DDevice9_SetRenderTarget(dev, 0u, rt);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, FALSE);
            IDirect3DDevice9_Clear(dev, 0u, NULL, D3DCLEAR_TARGET, 0xFF102030u, 1.0f, 0u);

            /* Scissored sub-rect clear to green (0xFF20C040) at [64..192, 64..192] */
            RECT sc = { 64, 64, 192, 192 };
            IDirect3DDevice9_SetScissorRect(dev, &sc);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, TRUE);
            IDirect3DDevice9_Clear(dev, 0u, NULL, D3DCLEAR_TARGET, 0xFF20C040u, 1.0f, 0u);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, FALSE);

            /* Draw a small bright yellow RHW quad in center [100..156] via DrawPrimitiveUP */
            IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
            IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
            static const D3D9RhwVtx q[4] = {
                { 100.0f, 100.0f, 0.5f, 1.0f, 0xFFE0D020u },
                { 156.0f, 100.0f, 0.5f, 1.0f, 0xFFE0D020u },
                { 100.0f, 156.0f, 0.5f, 1.0f, 0xFFE0D020u },
                { 156.0f, 156.0f, 0.5f, 1.0f, 0xFFE0D020u }
            };
            if (SUCCEEDED(IDirect3DDevice9_BeginScene(dev))) {
                IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2u, q, sizeof(D3D9RhwVtx));
                IDirect3DDevice9_EndScene(dev);
            }

            if (SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, rt, sys))) {
                D3DLOCKED_RECT lr = {0};
                if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
                    const uint8_t *p = (const uint8_t *)lr.pBits;
                    const uint8_t *p_bg  = p + 8u * lr.Pitch + 8u * 4u;     /* BGRA=(0x30,0x20,0x10) */
                    const uint8_t *p_sc  = p + 72u * lr.Pitch + 72u * 4u;   /* BGRA=(0x40,0xC0,0x20) */
                    const uint8_t *p_mid = p + 128u * lr.Pitch + 128u * 4u; /* BGRA=(0x20,0xD0,0xE0) */
                    const bool bg_ok  = PixelNear(p_bg[2], 0x10, 3) && PixelNear(p_bg[1], 0x20, 3) && PixelNear(p_bg[0], 0x30, 3);
                    const bool sc_ok  = PixelNear(p_sc[2], 0x20, 3) && PixelNear(p_sc[1], 0xC0, 3) && PixelNear(p_sc[0], 0x40, 3);
                    const bool mid_ok = PixelNear(p_mid[2], 0xE0, 3) && PixelNear(p_mid[1], 0xD0, 3) && PixelNear(p_mid[0], 0x20, 3);
                    char msg[220];
                    snprintf(msg, sizeof(msg),
                             "BgRGB=(%u,%u,%u) ScissorRGB=(%u,%u,%u) QuadRGB=(%u,%u,%u)",
                             p_bg[2], p_bg[1], p_bg[0], p_sc[2], p_sc[1], p_sc[0], p_mid[2], p_mid[1], p_mid[0]);
                    IDirect3DSurface9_UnlockRect(sys);
                    c->metrics.elapsed_ms = (BrutalNowUs() - t0) / 1000.0;
                    c->metrics.ops_completed = 1u;
                    BrutalFinishCase(rep, c, (bg_ok && sc_ok && mid_ok) ? BRUTAL_PASS : BRUTAL_FAIL, msg);
                } else {
                    BrutalFinishCase(rep, c, BRUTAL_FAIL, "LockRect on readback surface failed");
                }
            } else {
                BrutalFinishCase(rep, c, BRUTAL_FAIL, "GetRenderTargetData failed");
            }
        } else {
            BrutalFinishCase(rep, c, BRUTAL_FAIL, "CreateRenderTarget/OffscreenPlainSurface failed");
        }
        if (sys) IDirect3DSurface9_Release(sys);
        if (rt)  IDirect3DSurface9_Release(rt);
    }

    /* --- Case 3B: GTA SA/IV Dynamic VB DISCARD + StateBlock + DrawIndexed Storm --- */
    {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D9", "discard_vb_stateblock_storm");
        snprintf(c->adapter, sizeof(c->adapter), "%s", adapter_name);
        const uint32_t frames = BrutalScale(cfg, 16u, 40u, 100u, 240u);
        const uint32_t draws_per_frame = BrutalScale(cfg, 64u, 128u, 256u, 512u);

        IDirect3DVertexBuffer9 *vb = NULL;
        IDirect3DIndexBuffer9  *ib = NULL;
        IDirect3DStateBlock9   *sb = NULL;
        IDirect3DQuery9        *evq = NULL;
        bool ok = SUCCEEDED(IDirect3DDevice9_CreateVertexBuffer(dev, sizeof(D3D9RhwVtx) * 4u,
                                                                D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY,
                                                                D3DFVF_XYZRHW | D3DFVF_DIFFUSE, D3DPOOL_DEFAULT, &vb, NULL)) &&
                  SUCCEEDED(IDirect3DDevice9_CreateIndexBuffer(dev, sizeof(uint16_t) * 6u,
                                                               D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, NULL));
        if (ok) {
            void *ip = NULL;
            if (SUCCEEDED(IDirect3DIndexBuffer9_Lock(ib, 0u, 0u, &ip, 0u))) {
                static const uint16_t idx[6] = { 0u, 1u, 2u, 2u, 1u, 3u };
                memcpy(ip, idx, sizeof(idx));
                IDirect3DIndexBuffer9_Unlock(ib);
            }
            IDirect3DDevice9_CreateStateBlock(dev, D3DSBT_ALL, &sb);
            IDirect3DDevice9_CreateQuery(dev, D3DQUERYTYPE_EVENT, &evq);
        }

        double *frame_us = (double *)calloc(frames, sizeof(double));
        if (ok && frame_us) {
            IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
            IDirect3DDevice9_SetIndices(dev, ib);
            IDirect3DDevice9_SetStreamSource(dev, 0u, vb, 0u, sizeof(D3D9RhwVtx));
            const double t_all = BrutalNowUs();
            for (uint32_t f = 0u; f < frames && ok; ++f) {
                const double tf0 = BrutalNowUs();
                if (sb && (f & 7u) == 0u) IDirect3DStateBlock9_Capture(sb);
                IDirect3DDevice9_Clear(dev, 0u, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF102030u, 1.0f, 0u);
                if (SUCCEEDED(IDirect3DDevice9_BeginScene(dev))) {
                    for (uint32_t d = 0u; d < draws_per_frame; ++d) {
                        void *vp = NULL;
                        if (FAILED(IDirect3DVertexBuffer9_Lock(vb, 0u, 0u, &vp, D3DLOCK_DISCARD))) { ok = false; break; }
                        D3D9RhwVtx *v = (D3D9RhwVtx *)vp;
                        const float x = (float)((d & 15u) * 14u);
                        const float y = (float)(((d >> 4) & 15u) * 14u);
                        const D3DCOLOR col = 0xFF000000u | ((d * 17u) & 0xFFFFFFu);
                        v[0] = (D3D9RhwVtx){ x,        y,        0.5f, 1.0f, col };
                        v[1] = (D3D9RhwVtx){ x + 12.f, y,        0.5f, 1.0f, col };
                        v[2] = (D3D9RhwVtx){ x,        y + 12.f, 0.5f, 1.0f, col };
                        v[3] = (D3D9RhwVtx){ x + 12.f, y + 12.f, 0.5f, 1.0f, col };
                        IDirect3DVertexBuffer9_Unlock(vb);
                        IDirect3DDevice9_DrawIndexedPrimitive(dev, D3DPT_TRIANGLELIST, 0, 0u, 4u, 0u, 2u);
                    }
                    IDirect3DDevice9_EndScene(dev);
                }
                if (sb && (f & 7u) == 3u) IDirect3DStateBlock9_Apply(sb);
                if (evq) {
                    IDirect3DQuery9_Issue(evq, D3DISSUE_END);
                    BOOL done = FALSE;
                    const double w0 = BrutalNowUs();
                    while (!done && (BrutalNowUs() - w0) < 3000000.0) {
                        if (IDirect3DQuery9_GetData(evq, &done, sizeof(done), D3DGETDATA_FLUSH) == S_OK && done)
                            break;
                        YieldProcessor();
                    }
                }
                frame_us[f] = BrutalNowUs() - tf0;
            }
            const double total_ms = (BrutalNowUs() - t_all) / 1000.0;
            const uint64_t total_draws = (uint64_t)frames * draws_per_frame;
            c->metrics.elapsed_ms = total_ms;
            c->metrics.ops_completed = total_draws;
            c->metrics.ops_per_sec = (total_ms > 0.0) ? ((double)total_draws * 1000.0 / total_ms) : 0.0;
            BrutalComputePercentiles(frame_us, frames, &c->metrics);
            char msg[220];
            snprintf(msg, sizeof(msg), "%u frames x %u DISCARD+DrawIndexed + StateBlocks (%.1f FPS)",
                     frames, draws_per_frame, total_ms > 0.0 ? ((double)frames * 1000.0 / total_ms) : 0.0);
            BrutalFinishCase(rep, c, ok ? BRUTAL_PASS : BRUTAL_FAIL, msg);
        } else {
            BrutalFinishCase(rep, c, BRUTAL_FAIL, "Failed setup for D3D9 dynamic VB storm");
        }
        free(frame_us);
        if (evq) IDirect3DQuery9_Release(evq);
        if (sb)  IDirect3DStateBlock9_Release(sb);
        if (ib)  IDirect3DIndexBuffer9_Release(ib);
        if (vb)  IDirect3DVertexBuffer9_Release(vb);
    }

    IDirect3DDevice9_Release(dev);
    if (hwnd) DestroyWindow(hwnd);
    IDirect3D9_Release(d3d9);
    FreeLibrary(mod);
}

/* ============================================================================
 * 4. DIRECT3D 12 BRUTAL SUITE (Secondary #3 — Fence swGap & Buffer Copy Proof)
 * ============================================================================ */
typedef HRESULT (WINAPI *PFN_D3D12CreateDevice)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);

static void RunSystemD3D12(const BrutalConfig *cfg, BrutalReport *rep)
{
    HMODULE mod_dxgi = LoadLibraryA("dxgi.dll");
    HMODULE mod_d12  = LoadLibraryA("d3d12.dll");
    if (!mod_dxgi || !mod_d12) {
        BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D12", "init");
        BrutalFinishCase(rep, c, BRUTAL_SKIP, "dxgi.dll/d3d12.dll unavailable");
        if (mod_d12) FreeLibrary(mod_d12);
        if (mod_dxgi) FreeLibrary(mod_dxgi);
        return;
    }

    PFN_CreateDXGIFactory1 pFac = (PFN_CreateDXGIFactory1)(void *)GetProcAddress(mod_dxgi, "CreateDXGIFactory1");
    PFN_D3D12CreateDevice  pDev = (PFN_D3D12CreateDevice)(void *)GetProcAddress(mod_d12, "D3D12CreateDevice");
    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *ad = NULL;
    char adapter_name[128] = {0};
    if (pFac && SUCCEEDED(pFac(&kIID_IDXGIFactory1, (void **)&fac)) && fac) {
        if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(fac, 0u, &ad)) && ad) {
            DXGI_ADAPTER_DESC1 desc = {0};
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &desc)))
                WideToAscii(desc.Description, adapter_name, sizeof(adapter_name));
        }
    }

    ID3D12Device *dev = NULL;
    HRESULT hr = pDev ? pDev((IUnknown *)ad, D3D_FEATURE_LEVEL_12_0, &kIID_ID3D12Device, (void **)&dev) : E_FAIL;
    if (FAILED(hr) && pDev)
        hr = pDev((IUnknown *)ad, D3D_FEATURE_LEVEL_11_0, &kIID_ID3D12Device, (void **)&dev);

    BrutalCaseResult *c = BrutalAddCase(rep, "SYS-D3D12", "copy_fence_latency_storm");
    snprintf(c->adapter, sizeof(c->adapter), "%s", adapter_name);
    if (FAILED(hr) || !dev) {
        char msg[160];
        snprintf(msg, sizeof(msg), "D3D12CreateDevice unavailable hr=0x%08lX", (unsigned long)hr);
        BrutalFinishCase(rep, c, BRUTAL_SKIP, msg);
        if (ad) IDXGIAdapter1_Release(ad);
        if (fac) IDXGIFactory1_Release(fac);
        FreeLibrary(mod_d12); FreeLibrary(mod_dxgi);
        return;
    }

    D3D12_FEATURE_DATA_ARCHITECTURE arch = {0};
    D3D12_FEATURE_DATA_D3D12_OPTIONS4 o4 = {0};
    ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_ARCHITECTURE, &arch, sizeof(arch));
    ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_D3D12_OPTIONS4, &o4, sizeof(o4));

    const uint32_t iters = BrutalScale(cfg, 64u, 200u, 500u, 1500u);
    const uint32_t copy_bytes = 256u * 1024u;

    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0u };
    ID3D12CommandQueue *q = NULL;
    ID3D12CommandAllocator *ca = NULL;
    ID3D12GraphicsCommandList *cl = NULL;
    ID3D12Fence *fence = NULL;
    ID3D12Resource *r_up = NULL, *r_def = NULL, *r_rb = NULL;
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);

    D3D12_HEAP_PROPERTIES hp_up  = { D3D12_HEAP_TYPE_UPLOAD,   D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0u, 0u };
    D3D12_HEAP_PROPERTIES hp_def = { D3D12_HEAP_TYPE_DEFAULT,  D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0u, 0u };
    D3D12_HEAP_PROPERTIES hp_rb  = { D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0u, 0u };
    D3D12_RESOURCE_DESC rd = { D3D12_RESOURCE_DIMENSION_BUFFER, 0ull, copy_bytes, 1u, 1u, 1u,
                               DXGI_FORMAT_UNKNOWN, {1u, 0u}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE };

    HRESULT hr_step = S_OK;
    const char *step_name = "event";
    bool ok = (ev != NULL);
    if (ok) { step_name = "CreateCommandQueue";     hr_step = ID3D12Device_CreateCommandQueue(dev, &qd, &kIID_ID3D12CommandQueue, (void **)&q); ok = SUCCEEDED(hr_step); }
    if (ok) { step_name = "CreateCommandAllocator"; hr_step = ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &kIID_ID3D12CommandAllocator, (void **)&ca); ok = SUCCEEDED(hr_step); }
    if (ok) { step_name = "CreateCommandList";      hr_step = ID3D12Device_CreateCommandList(dev, 0u, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, NULL, &kIID_ID3D12GraphicsCommandList, (void **)&cl); ok = SUCCEEDED(hr_step); }
    if (ok) { step_name = "CreateFence";            hr_step = ID3D12Device_CreateFence(dev, 0ull, D3D12_FENCE_FLAG_NONE, &kIID_ID3D12Fence, (void **)&fence); ok = SUCCEEDED(hr_step); }
    if (ok) { step_name = "CreateResource(UPLOAD)"; hr_step = ID3D12Device_CreateCommittedResource(dev, &hp_up,  D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &kIID_ID3D12Resource, (void **)&r_up); ok = SUCCEEDED(hr_step); }
    if (ok) { step_name = "CreateResource(DEF)";    hr_step = ID3D12Device_CreateCommittedResource(dev, &hp_def, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,    NULL, &kIID_ID3D12Resource, (void **)&r_def); ok = SUCCEEDED(hr_step); }
    if (ok) { step_name = "CreateResource(RB)";     hr_step = ID3D12Device_CreateCommittedResource(dev, &hp_rb,  D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,    NULL, &kIID_ID3D12Resource, (void **)&r_rb); ok = SUCCEEDED(hr_step); }

    double *lat_us = (double *)calloc(iters, sizeof(double));
    if (ok && lat_us) {
        ID3D12GraphicsCommandList_Close(cl);
        void *up_ptr = NULL;
        D3D12_RANGE zero_r = { 0u, 0u };
        ID3D12Resource_Map(r_up, 0u, &zero_r, &up_ptr);
        uint32_t *u32 = (uint32_t *)up_ptr;
        for (uint32_t k = 0u; k < copy_bytes / 4u; ++k) u32[k] = 0xCAFE0000u ^ (k * 2654435761u);
        ID3D12Resource_Unmap(r_up, 0u, NULL);

        const double t_all = BrutalNowUs();
        for (uint32_t i = 0u; i < iters && ok; ++i) {
            const double ts = BrutalNowUs();
            ID3D12CommandAllocator_Reset(ca);
            ID3D12GraphicsCommandList_Reset(cl, ca, NULL);
            ID3D12GraphicsCommandList_CopyBufferRegion(cl, r_def, 0ull, r_up, 0ull, copy_bytes);
            D3D12_RESOURCE_BARRIER b = {0};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = r_def;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
            ID3D12GraphicsCommandList_ResourceBarrier(cl, 1u, &b);
            ID3D12GraphicsCommandList_CopyBufferRegion(cl, r_rb, 0ull, r_def, 0ull, copy_bytes);
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
            b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
            ID3D12GraphicsCommandList_ResourceBarrier(cl, 1u, &b);
            ID3D12GraphicsCommandList_Close(cl);

            ID3D12CommandList *lists[1] = { (ID3D12CommandList *)cl };
            ID3D12CommandQueue_ExecuteCommandLists(q, 1u, lists);
            const UINT64 fv = (UINT64)(i + 1u);
            ID3D12CommandQueue_Signal(q, fence, fv);
            if (ID3D12Fence_GetCompletedValue(fence) < fv) {
                ID3D12Fence_SetEventOnCompletion(fence, fv, ev);
                if (WaitForSingleObject(ev, 5000u) != WAIT_OBJECT_0) ok = false;
            }
            lat_us[i] = BrutalNowUs() - ts;
        }
        const double total_ms = (BrutalNowUs() - t_all) / 1000.0;

        /* Verify readback payload bit-for-bit */
        void *rb_ptr = NULL;
        D3D12_RANGE full_r = { 0u, copy_bytes };
        uint32_t bad = 0u;
        if (ok && SUCCEEDED(ID3D12Resource_Map(r_rb, 0u, &full_r, &rb_ptr))) {
            const uint32_t *r32 = (const uint32_t *)rb_ptr;
            for (uint32_t k = 0u; k < copy_bytes / 4u; ++k) {
                if (r32[k] != (0xCAFE0000u ^ (k * 2654435761u))) bad++;
            }
            ID3D12Resource_Unmap(r_rb, 0u, &zero_r);
        } else {
            ok = false;
        }

        c->metrics.elapsed_ms     = total_ms;
        c->metrics.ops_completed  = iters;
        c->metrics.ops_per_sec    = (total_ms > 0.0) ? ((double)iters * 1000.0 / total_ms) : 0.0;
        c->metrics.bandwidth_gbps = (total_ms > 0.0) ? (((double)iters * (double)copy_bytes * 2.0) / (total_ms * 1e6)) : 0.0;
        BrutalComputePercentiles(lat_us, iters, &c->metrics);
        char msg[240];
        snprintf(msg, sizeof(msg), "%u x 256KiB 2-hop copy+fence, bad=%u (UMA=%u TBDR=%u FP16=%u)",
                 iters, bad, arch.UMA ? 1u : 0u, arch.TileBasedRenderer ? 1u : 0u,
                 o4.Native16BitShaderOpsSupported ? 1u : 0u);
        BrutalFinishCase(rep, c, (ok && bad == 0u) ? BRUTAL_PASS : BRUTAL_FAIL, msg);
    } else {
        char emsg[160];
        snprintf(emsg, sizeof(emsg), "D3D12 setup failed at %s hr=0x%08lX", step_name, (unsigned long)hr_step);
        BrutalFinishCase(rep, c, BRUTAL_FAIL, emsg);
    }

    free(lat_us);
    if (ev)    CloseHandle(ev);
    if (r_rb)  ID3D12Resource_Release(r_rb);
    if (r_def) ID3D12Resource_Release(r_def);
    if (r_up)  ID3D12Resource_Release(r_up);
    if (fence) ID3D12Fence_Release(fence);
    if (cl)    ID3D12GraphicsCommandList_Release(cl);
    if (ca)    ID3D12CommandAllocator_Release(ca);
    if (q)     ID3D12CommandQueue_Release(q);
    ID3D12Device_Release(dev);
    if (ad)  IDXGIAdapter1_Release(ad);
    if (fac) IDXGIFactory1_Release(fac);
    FreeLibrary(mod_d12);
    FreeLibrary(mod_dxgi);
}

void BrutalRunSystemD3DSuite(const BrutalConfig *cfg, BrutalReport *rep)
{
    if (!cfg || !rep) return;
    if (cfg->api_mask & BRUTAL_API_D3D11) RunSystemD3D11(cfg, rep);
    if (cfg->api_mask & BRUTAL_API_D3D10) RunSystemD3D10(cfg, rep);
    if (cfg->api_mask & BRUTAL_API_D3D9)  RunSystemD3D9(cfg, rep);
    if (cfg->api_mask & BRUTAL_API_D3D12) RunSystemD3D12(cfg, rep);
}
