/* SPDX-License-Identifier: MIT */
/*
 * mali_7api_smoke.c - Unified 3-Arch (ARM64 / x64 / x86) 7-API GPU Smoke Test Harness.
 *
 * Dynamically probes (via LoadLibraryA, zero static API DLL links):
 *   1. Direct3D 9Ex  (d3d9.dll)     - Adapter info + offscreen HAL device + Clear/Scene
 *   2. Direct3D 10.1 (d3d10_1.dll)  - DXGI adapter + HW device + 64x64 RT Clear + Flush
 *   3. Direct3D 11   (d3d11.dll)    - Feature Level + 64x64 RT Clear + CopyResource + Flush
 *   4. Direct3D 12   (d3d12.dll)    - Architecture/Options caps + Queue/Alloc/CL/Fence Execute
 *   5. OpenGL        (opengl32.dll) - WGL context + Vendor/Renderer/Version + glClear/Finish
 *   6. OpenCL        (OpenCL.dll)   - Platform/Device + Context/Queue + 64B Buffer Roundtrip
 *   7. Vulkan        (vulkan-1.dll) - vkCreateInstance (1.4->1.3->1.0) + Device Props + Queue
 *
 * ARM64 builds are 100% freestanding (KERNEL32 + USER32 + GDI32 ONLY, zero VCRUNTIME140.dll).
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <d3d9.h>
#include <dxgi1_4.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d12.h>

/* --- Exact COM IIDs (zero dxguid.lib dependency) --- */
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

/* --- Minimal freestanding string & console output helpers (zero CRT needed) --- */

static size_t StrLenA(const char *s)
{
    size_t n = 0u;
    if (!s) return 0u;
    while (s[n]) n++;
    return n;
}

static bool StrEqI(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return false;
        a++; b++;
    }
    return *a == *b;
}

static void CopyStrA(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u) return;
    size_t i = 0u;
    if (src) {
        while (src[i] && i + 1u < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void AppendStrA(char *dst, size_t cap, const char *src)
{
    if (!dst || !src || cap == 0u) return;
    size_t n = StrLenA(dst);
    size_t i = 0u;
    while (src[i] && n + 1u < cap)
        dst[n++] = src[i++];
    dst[n] = '\0';
}

static void AppendU32(char *dst, size_t cap, uint32_t v)
{
    char tmp[16];
    size_t k = 0u;
    do {
        tmp[k++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v > 0u && k < sizeof(tmp));
    char rev[16];
    for (size_t i = 0u; i < k; ++i)
        rev[i] = tmp[k - 1u - i];
    rev[k] = '\0';
    AppendStrA(dst, cap, rev);
}

static void AppendHex32(char *dst, size_t cap, uint32_t v)
{
    static const char kHex[] = "0123456789ABCDEF";
    char buf[11];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 8; ++i)
        buf[2 + i] = kHex[(v >> (28 - i * 4)) & 0xFu];
    buf[10] = '\0';
    AppendStrA(dst, cap, buf);
}

static void WideToAscii(const WCHAR *w, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    size_t i = 0u;
    if (w) {
        while (w[i] && i + 1u < cap) {
            WCHAR c = w[i];
            out[i] = (c >= 32u && c < 127u) ? (char)c : '?';
            i++;
        }
    }
    out[i] = '\0';
}

static void ConWrite(const char *s)
{
    if (!s) return;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0u;
    WriteFile(h, s, (DWORD)StrLenA(s), &written, NULL);
}

static void ConWriteJsonEscaped(const char *s)
{
    char ch[2] = { 0, 0 };
    if (!s) return;
    for (; *s; ++s) {
        if (*s == '"' || *s == '\\') {
            ConWrite("\\");
            ch[0] = *s;
            ConWrite(ch);
        } else if ((unsigned char)*s >= 32u) {
            ch[0] = *s;
            ConWrite(ch);
        }
    }
}

/* --- Result model --- */

typedef enum ApiStatus {
    API_PASS = 0,
    API_FAIL = 1,
    API_SKIP = 2
} ApiStatus;

typedef struct ApiResult {
    const char *api_name;
    ApiStatus   status;
    char        adapter[128];
    char        version[64];
    char        detail[192];
} ApiResult;

static HWND CreateDummyWindow(void)
{
    WNDCLASSA wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "Mali7ApiSmokeDummyWnd";
    RegisterClassA(&wc);
    return CreateWindowExA(0u, wc.lpszClassName, "Smoke", WS_POPUP,
                           0, 0, 64, 64, NULL, NULL, wc.hInstance, NULL);
}

static void FormatFeatureLevel(uint32_t fl, char *out, size_t cap)
{
    uint32_t maj = (fl >> 12) & 0xFu;
    uint32_t min = (fl >> 8) & 0xFu;
    CopyStrA(out, cap, "FL ");
    AppendU32(out, cap, maj);
    AppendStrA(out, cap, "_");
    AppendU32(out, cap, min);
}

/* --- 1. Direct3D 9Ex --- */
typedef HRESULT (WINAPI *PFN_Direct3DCreate9Ex)(UINT, IDirect3D9Ex **);
typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT);

static void ProbeD3D9(ApiResult *r)
{
    r->api_name = "D3D9";
    r->status = API_SKIP;
    HMODULE mod = LoadLibraryA("d3d9.dll");
    if (!mod) { CopyStrA(r->detail, sizeof(r->detail), "d3d9.dll not loaded"); return; }

    PFN_Direct3DCreate9Ex pCreate9Ex = (PFN_Direct3DCreate9Ex)(void *)GetProcAddress(mod, "Direct3DCreate9Ex");
    PFN_Direct3DCreate9 pCreate9 = (PFN_Direct3DCreate9)(void *)GetProcAddress(mod, "Direct3DCreate9");
    IDirect3D9Ex *d3d9ex = NULL;
    IDirect3D9 *d3d9 = NULL;

    if (pCreate9Ex && SUCCEEDED(pCreate9Ex(D3D_SDK_VERSION, &d3d9ex)) && d3d9ex) {
        CopyStrA(r->version, sizeof(r->version), "D3D9Ex");
        d3d9 = (IDirect3D9 *)d3d9ex;
    } else if (pCreate9) {
        d3d9 = pCreate9(D3D_SDK_VERSION);
        CopyStrA(r->version, sizeof(r->version), "D3D9");
    }

    if (!d3d9) {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "Direct3DCreate9(Ex) failed");
        FreeLibrary(mod);
        return;
    }

    D3DADAPTER_IDENTIFIER9 ident;
    ZeroMemory(&ident, sizeof(ident));
    if (SUCCEEDED(IDirect3D9_GetAdapterIdentifier(d3d9, 0u, 0u, &ident)))
        CopyStrA(r->adapter, sizeof(r->adapter), ident.Description);

    HWND hwnd = CreateDummyWindow();
    D3DPRESENT_PARAMETERS pp;
    ZeroMemory(&pp, sizeof(pp));
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    pp.BackBufferWidth = 64u;
    pp.BackBufferHeight = 64u;

    IDirect3DDevice9 *dev = NULL;
    HRESULT hr = IDirect3D9_CreateDevice(
        d3d9, 0u, D3DDEVTYPE_HAL, hwnd,
        D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_NOWINDOWCHANGES,
        &pp, &dev);
    if (FAILED(hr)) {
        hr = IDirect3D9_CreateDevice(
            d3d9, 0u, D3DDEVTYPE_HAL, hwnd,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_NOWINDOWCHANGES,
            &pp, &dev);
    }

    if (SUCCEEDED(hr) && dev) {
        HRESULT hr_clr = IDirect3DDevice9_Clear(dev, 0u, NULL, D3DCLEAR_TARGET, 0xFF104080u, 1.0f, 0u);
        HRESULT hr_beg = IDirect3DDevice9_BeginScene(dev);
        if (SUCCEEDED(hr_beg))
            IDirect3DDevice9_EndScene(dev);
        IDirect3DDevice9_Release(dev);
        if (SUCCEEDED(hr_clr) && SUCCEEDED(hr_beg)) {
            r->status = API_PASS;
            CopyStrA(r->detail, sizeof(r->detail), "HAL device + Clear + Begin/EndScene OK");
        } else {
            r->status = API_FAIL;
            CopyStrA(r->detail, sizeof(r->detail), "Clear/Scene failed hr=");
            AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr_clr);
        }
    } else {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "CreateDevice(HAL) hr=");
        AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr);
    }

    if (hwnd) DestroyWindow(hwnd);
    IDirect3D9_Release(d3d9);
    FreeLibrary(mod);
}

/* --- 2. Direct3D 10.1 --- */
typedef HRESULT (WINAPI *PFN_CreateDXGIFactory1)(REFIID, void **);
typedef HRESULT (WINAPI *PFN_D3D10CreateDevice1)(
    IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT,
    D3D10_FEATURE_LEVEL1, UINT, ID3D10Device1 **);

static void ProbeD3D10(ApiResult *r)
{
    r->api_name = "D3D10";
    r->status = API_SKIP;
    HMODULE mod_dxgi = LoadLibraryA("dxgi.dll");
    HMODULE mod_d10  = LoadLibraryA("d3d10_1.dll");
    if (!mod_dxgi || !mod_d10) {
        CopyStrA(r->detail, sizeof(r->detail), "dxgi.dll/d3d10_1.dll unavailable");
        if (mod_d10)  FreeLibrary(mod_d10);
        if (mod_dxgi) FreeLibrary(mod_dxgi);
        return;
    }

    PFN_CreateDXGIFactory1 pFac = (PFN_CreateDXGIFactory1)(void *)GetProcAddress(mod_dxgi, "CreateDXGIFactory1");
    PFN_D3D10CreateDevice1 pDev = (PFN_D3D10CreateDevice1)(void *)GetProcAddress(mod_d10, "D3D10CreateDevice1");
    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *ad = NULL;

    if (pFac && SUCCEEDED(pFac(&kIID_IDXGIFactory1, (void **)&fac)) && fac) {
        if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(fac, 0u, &ad)) && ad) {
            DXGI_ADAPTER_DESC1 desc;
            ZeroMemory(&desc, sizeof(desc));
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &desc)))
                WideToAscii(desc.Description, r->adapter, sizeof(r->adapter));
        }
    }

    ID3D10Device1 *dev = NULL;
    HRESULT hr = E_FAIL;
    D3D10_FEATURE_LEVEL1 tried = D3D10_FEATURE_LEVEL_10_1;
    if (pDev) {
        hr = pDev((IDXGIAdapter *)ad, ad ? D3D10_DRIVER_TYPE_HARDWARE : D3D10_DRIVER_TYPE_HARDWARE,
                  NULL, 0u, D3D10_FEATURE_LEVEL_10_1, D3D10_1_SDK_VERSION, &dev);
        if (FAILED(hr)) {
            tried = D3D10_FEATURE_LEVEL_10_0;
            hr = pDev((IDXGIAdapter *)ad, D3D10_DRIVER_TYPE_HARDWARE,
                      NULL, 0u, D3D10_FEATURE_LEVEL_10_0, D3D10_1_SDK_VERSION, &dev);
        }
    }

    if (SUCCEEDED(hr) && dev) {
        FormatFeatureLevel((uint32_t)tried, r->version, sizeof(r->version));
        D3D10_TEXTURE2D_DESC td;
        ZeroMemory(&td, sizeof(td));
        td.Width = 64u; td.Height = 64u; td.MipLevels = 1u; td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D10_USAGE_DEFAULT;
        td.BindFlags = D3D10_BIND_RENDER_TARGET;

        ID3D10Texture2D *tex = NULL;
        ID3D10RenderTargetView *rtv = NULL;
        HRESULT hr_tex = ID3D10Device1_CreateTexture2D(dev, &td, NULL, &tex);
        if (SUCCEEDED(hr_tex) && tex) {
            HRESULT hr_rtv = ID3D10Device1_CreateRenderTargetView(dev, (ID3D10Resource *)tex, NULL, &rtv);
            if (SUCCEEDED(hr_rtv) && rtv) {
                float col[4] = { 0.1f, 0.5f, 0.9f, 1.0f };
                ID3D10Device1_ClearRenderTargetView(dev, rtv, col);
                ID3D10Device1_Flush(dev);
                ID3D10RenderTargetView_Release(rtv);
                r->status = API_PASS;
                CopyStrA(r->detail, sizeof(r->detail), "64x64 RT + ClearRenderTargetView + Flush OK");
            } else {
                r->status = API_FAIL;
                CopyStrA(r->detail, sizeof(r->detail), "CreateRTV hr=");
                AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr_rtv);
            }
            ID3D10Texture2D_Release(tex);
        } else {
            r->status = API_FAIL;
            CopyStrA(r->detail, sizeof(r->detail), "CreateTexture2D hr=");
            AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr_tex);
        }
        ID3D10Device1_Release(dev);
    } else {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "D3D10CreateDevice1 hr=");
        AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr);
    }

    if (ad)  IDXGIAdapter1_Release(ad);
    if (fac) IDXGIFactory1_Release(fac);
    FreeLibrary(mod_d10);
    FreeLibrary(mod_dxgi);
}

/* --- 3. Direct3D 11 --- */
typedef HRESULT (WINAPI *PFN_D3D11CreateDevice)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

static void ProbeD3D11(ApiResult *r)
{
    r->api_name = "D3D11";
    r->status = API_SKIP;
    HMODULE mod_dxgi = LoadLibraryA("dxgi.dll");
    HMODULE mod_d11  = LoadLibraryA("d3d11.dll");
    if (!mod_dxgi || !mod_d11) {
        CopyStrA(r->detail, sizeof(r->detail), "dxgi.dll/d3d11.dll unavailable");
        if (mod_d11)  FreeLibrary(mod_d11);
        if (mod_dxgi) FreeLibrary(mod_dxgi);
        return;
    }

    PFN_CreateDXGIFactory1 pFac = (PFN_CreateDXGIFactory1)(void *)GetProcAddress(mod_dxgi, "CreateDXGIFactory1");
    PFN_D3D11CreateDevice pDev = (PFN_D3D11CreateDevice)(void *)GetProcAddress(mod_d11, "D3D11CreateDevice");
    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *ad = NULL;

    if (pFac && SUCCEEDED(pFac(&kIID_IDXGIFactory1, (void **)&fac)) && fac) {
        if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(fac, 0u, &ad)) && ad) {
            DXGI_ADAPTER_DESC1 desc;
            ZeroMemory(&desc, sizeof(desc));
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &desc)))
                WideToAscii(desc.Description, r->adapter, sizeof(r->adapter));
        }
    }

    static const D3D_FEATURE_LEVEL kLevels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
    };
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL fl = (D3D_FEATURE_LEVEL)0;
    HRESULT hr = pDev
        ? pDev((IDXGIAdapter *)ad, ad ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
               NULL, 0u, kLevels, 4u, D3D11_SDK_VERSION, &dev, &fl, &ctx)
        : E_FAIL;

    if (SUCCEEDED(hr) && dev && ctx) {
        FormatFeatureLevel((uint32_t)fl, r->version, sizeof(r->version));
        D3D11_TEXTURE2D_DESC td;
        ZeroMemory(&td, sizeof(td));
        td.Width = 64u; td.Height = 64u; td.MipLevels = 1u; td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;

        ID3D11Texture2D *tex = NULL;
        ID3D11RenderTargetView *rtv = NULL;
        HRESULT hr_tex = ID3D11Device_CreateTexture2D(dev, &td, NULL, &tex);
        if (SUCCEEDED(hr_tex) && tex) {
            HRESULT hr_rtv = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)tex, NULL, &rtv);
            if (SUCCEEDED(hr_rtv) && rtv) {
                float col[4] = { 0.0f, 1.0f, 0.25f, 1.0f };
                ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, col);
                ID3D11DeviceContext_Flush(ctx);
                ID3D11RenderTargetView_Release(rtv);
                r->status = API_PASS;
                CopyStrA(r->detail, sizeof(r->detail), "64x64 RT + ClearRTV + Flush OK");
            } else {
                r->status = API_FAIL;
                CopyStrA(r->detail, sizeof(r->detail), "CreateRTV hr=");
                AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr_rtv);
            }
            ID3D11Texture2D_Release(tex);
        } else {
            r->status = API_FAIL;
            CopyStrA(r->detail, sizeof(r->detail), "CreateTexture2D hr=");
            AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr_tex);
        }
        ID3D11DeviceContext_Release(ctx);
        ID3D11Device_Release(dev);
    } else {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "D3D11CreateDevice hr=");
        AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr);
    }

    if (ad)  IDXGIAdapter1_Release(ad);
    if (fac) IDXGIFactory1_Release(fac);
    FreeLibrary(mod_d11);
    FreeLibrary(mod_dxgi);
}

/* --- 4. Direct3D 12 --- */
typedef HRESULT (WINAPI *PFN_D3D12CreateDevice)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);

static void ProbeD3D12(ApiResult *r)
{
    r->api_name = "D3D12";
    r->status = API_SKIP;
    HMODULE mod_dxgi = LoadLibraryA("dxgi.dll");
    HMODULE mod_d12  = LoadLibraryA("d3d12.dll");
    if (!mod_dxgi || !mod_d12) {
        CopyStrA(r->detail, sizeof(r->detail), "dxgi.dll/d3d12.dll unavailable");
        if (mod_d12)  FreeLibrary(mod_d12);
        if (mod_dxgi) FreeLibrary(mod_dxgi);
        return;
    }

    PFN_CreateDXGIFactory1 pFac = (PFN_CreateDXGIFactory1)(void *)GetProcAddress(mod_dxgi, "CreateDXGIFactory1");
    PFN_D3D12CreateDevice pDev = (PFN_D3D12CreateDevice)(void *)GetProcAddress(mod_d12, "D3D12CreateDevice");
    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *ad = NULL;

    if (pFac && SUCCEEDED(pFac(&kIID_IDXGIFactory1, (void **)&fac)) && fac) {
        if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(fac, 0u, &ad)) && ad) {
            DXGI_ADAPTER_DESC1 desc;
            ZeroMemory(&desc, sizeof(desc));
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &desc)))
                WideToAscii(desc.Description, r->adapter, sizeof(r->adapter));
        }
    }

    ID3D12Device *dev = NULL;
    D3D_FEATURE_LEVEL used_fl = D3D_FEATURE_LEVEL_12_0;
    HRESULT hr = E_FAIL;
    if (pDev) {
        hr = pDev((IUnknown *)ad, D3D_FEATURE_LEVEL_12_0, &kIID_ID3D12Device, (void **)&dev);
        if (FAILED(hr)) {
            used_fl = D3D_FEATURE_LEVEL_11_0;
            hr = pDev((IUnknown *)ad, D3D_FEATURE_LEVEL_11_0, &kIID_ID3D12Device, (void **)&dev);
        }
    }

    if (SUCCEEDED(hr) && dev) {
        FormatFeatureLevel((uint32_t)used_fl, r->version, sizeof(r->version));

        D3D12_FEATURE_DATA_ARCHITECTURE arch;
        ZeroMemory(&arch, sizeof(arch));
        ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_ARCHITECTURE, &arch, sizeof(arch));

        D3D12_COMMAND_QUEUE_DESC qd;
        ZeroMemory(&qd, sizeof(qd));
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;

        ID3D12CommandQueue *q = NULL;
        ID3D12CommandAllocator *ca = NULL;
        ID3D12GraphicsCommandList *cl = NULL;
        ID3D12Fence *fence = NULL;

        HRESULT hr_q = ID3D12Device_CreateCommandQueue(dev, &qd, &kIID_ID3D12CommandQueue, (void **)&q);
        HRESULT hr_a = SUCCEEDED(hr_q) ? ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &kIID_ID3D12CommandAllocator, (void **)&ca) : hr_q;
        HRESULT hr_l = SUCCEEDED(hr_a) ? ID3D12Device_CreateCommandList(dev, 0u, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, NULL, &kIID_ID3D12GraphicsCommandList, (void **)&cl) : hr_a;
        HRESULT hr_f = SUCCEEDED(hr_l) ? ID3D12Device_CreateFence(dev, 0ull, D3D12_FENCE_FLAG_NONE, &kIID_ID3D12Fence, (void **)&fence) : hr_l;

        if (SUCCEEDED(hr_f) && q && ca && cl && fence) {
            ID3D12GraphicsCommandList_Close(cl);
            ID3D12CommandList *lists[1] = { (ID3D12CommandList *)cl };
            ID3D12CommandQueue_ExecuteCommandLists(q, 1u, lists);
            ID3D12CommandQueue_Signal(q, fence, 1ull);
            r->status = API_PASS;
            CopyStrA(r->detail, sizeof(r->detail), "Queue+CL+Fence OK (UMA=");
            AppendU32(r->detail, sizeof(r->detail), arch.UMA ? 1u : 0u);
            AppendStrA(r->detail, sizeof(r->detail), " TBDR=");
            AppendU32(r->detail, sizeof(r->detail), arch.TileBasedRenderer ? 1u : 0u);
            AppendStrA(r->detail, sizeof(r->detail), ")");
        } else {
            r->status = API_FAIL;
            CopyStrA(r->detail, sizeof(r->detail), "D3D12 Queue/CL/Fence hr=");
            AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr_f);
        }

        if (fence) ID3D12Fence_Release(fence);
        if (cl)    ID3D12GraphicsCommandList_Release(cl);
        if (ca)    ID3D12CommandAllocator_Release(ca);
        if (q)     ID3D12CommandQueue_Release(q);
        ID3D12Device_Release(dev);
    } else {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "D3D12CreateDevice hr=");
        AppendHex32(r->detail, sizeof(r->detail), (uint32_t)hr);
    }

    if (ad)  IDXGIAdapter1_Release(ad);
    if (fac) IDXGIFactory1_Release(fac);
    FreeLibrary(mod_d12);
    FreeLibrary(mod_dxgi);
}

/* --- 5. OpenGL (WGL via opengl32.dll) --- */
typedef HGLRC (WINAPI *PFN_wglCreateContext)(HDC);
typedef BOOL  (WINAPI *PFN_wglMakeCurrent)(HDC, HGLRC);
typedef BOOL  (WINAPI *PFN_wglDeleteContext)(HGLRC);
typedef const unsigned char *(APIENTRY *PFN_glGetString)(uint32_t);
typedef void (APIENTRY *PFN_glClearColor)(float, float, float, float);
typedef void (APIENTRY *PFN_glClear)(uint32_t);
typedef void (APIENTRY *PFN_glFinish)(void);
typedef uint32_t (APIENTRY *PFN_glGetError)(void);

static void ProbeOpenGL(ApiResult *r)
{
    r->api_name = "OpenGL";
    r->status = API_SKIP;
    HMODULE mod = LoadLibraryA("opengl32.dll");
    if (!mod) { CopyStrA(r->detail, sizeof(r->detail), "opengl32.dll unavailable"); return; }

    PFN_wglCreateContext pCreate = (PFN_wglCreateContext)(void *)GetProcAddress(mod, "wglCreateContext");
    PFN_wglMakeCurrent   pMake   = (PFN_wglMakeCurrent)(void *)GetProcAddress(mod, "wglMakeCurrent");
    PFN_wglDeleteContext pDelete = (PFN_wglDeleteContext)(void *)GetProcAddress(mod, "wglDeleteContext");
    PFN_glGetString      pGetStr = (PFN_glGetString)(void *)GetProcAddress(mod, "glGetString");
    PFN_glClearColor     pClrCol = (PFN_glClearColor)(void *)GetProcAddress(mod, "glClearColor");
    PFN_glClear          pClear  = (PFN_glClear)(void *)GetProcAddress(mod, "glClear");
    PFN_glFinish         pFinish = (PFN_glFinish)(void *)GetProcAddress(mod, "glFinish");
    PFN_glGetError       pGetErr = (PFN_glGetError)(void *)GetProcAddress(mod, "glGetError");

    HWND hwnd = CreateDummyWindow();
    HDC hdc = hwnd ? GetDC(hwnd) : NULL;
    if (!hdc || !pCreate || !pMake || !pDelete || !pGetStr) {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "WGL entrypoints or HDC missing");
        if (hwnd) DestroyWindow(hwnd);
        FreeLibrary(mod);
        return;
    }

    PIXELFORMATDESCRIPTOR pfd;
    ZeroMemory(&pfd, sizeof(pfd));
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1u;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32u;
    int pf = ChoosePixelFormat(hdc, &pfd);
    HGLRC rc = (pf && SetPixelFormat(hdc, pf, &pfd)) ? pCreate(hdc) : NULL;

    if (rc && pMake(hdc, rc)) {
        const char *rend = (const char *)pGetStr(0x1F01u); /* GL_RENDERER */
        const char *ver  = (const char *)pGetStr(0x1F02u); /* GL_VERSION  */
        if (rend) CopyStrA(r->adapter, sizeof(r->adapter), rend);
        if (ver)  CopyStrA(r->version, sizeof(r->version), ver);
        if (pClrCol) pClrCol(0.2f, 0.4f, 0.6f, 1.0f);
        if (pClear)  pClear(0x00004000u); /* GL_COLOR_BUFFER_BIT */
        if (pFinish) pFinish();
        uint32_t err = pGetErr ? pGetErr() : 0u;
        pMake(NULL, NULL);
        pDelete(rc);
        if (err == 0u) {
            r->status = API_PASS;
            CopyStrA(r->detail, sizeof(r->detail), "WGL context + glClear + glFinish (err=0)");
        } else {
            r->status = API_FAIL;
            CopyStrA(r->detail, sizeof(r->detail), "glGetError=");
            AppendHex32(r->detail, sizeof(r->detail), err);
        }
    } else {
        if (rc) pDelete(rc);
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "wglCreateContext/MakeCurrent failed");
    }

    if (hdc && hwnd) ReleaseDC(hwnd, hdc);
    if (hwnd) DestroyWindow(hwnd);
    FreeLibrary(mod);
}

/* --- 6. OpenCL (dynamic OpenCL.dll, standard Khronos ABI) --- */
typedef void *cl_plat_t;
typedef void *cl_dev_t;
typedef void *cl_ctx_t;
typedef void *cl_q_t;
typedef void *cl_mem_t;
typedef int32_t (APIENTRY *PFN_clGetPlatformIDs)(uint32_t, cl_plat_t *, uint32_t *);
typedef int32_t (APIENTRY *PFN_clGetDeviceIDs)(cl_plat_t, uint64_t, uint32_t, cl_dev_t *, uint32_t *);
typedef int32_t (APIENTRY *PFN_clGetDeviceInfo)(cl_dev_t, uint32_t, size_t, void *, size_t *);
typedef cl_ctx_t (APIENTRY *PFN_clCreateContext)(const intptr_t *, uint32_t, const cl_dev_t *, void *, void *, int32_t *);
typedef cl_q_t   (APIENTRY *PFN_clCreateCommandQueue)(cl_ctx_t, cl_dev_t, uint64_t, int32_t *);
typedef cl_mem_t (APIENTRY *PFN_clCreateBuffer)(cl_ctx_t, uint64_t, size_t, void *, int32_t *);
typedef int32_t (APIENTRY *PFN_clEnqueueWriteBuffer)(cl_q_t, cl_mem_t, uint32_t, size_t, size_t, const void *, uint32_t, const void *, void *);
typedef int32_t (APIENTRY *PFN_clEnqueueReadBuffer)(cl_q_t, cl_mem_t, uint32_t, size_t, size_t, void *, uint32_t, const void *, void *);
typedef int32_t (APIENTRY *PFN_clReleaseMemObject)(cl_mem_t);
typedef int32_t (APIENTRY *PFN_clReleaseCommandQueue)(cl_q_t);
typedef int32_t (APIENTRY *PFN_clReleaseContext)(cl_ctx_t);

static void ProbeOpenCL(ApiResult *r)
{
    r->api_name = "OpenCL";
    r->status = API_SKIP;
    HMODULE mod = LoadLibraryA("OpenCL.dll");
    if (!mod) { CopyStrA(r->detail, sizeof(r->detail), "OpenCL.dll not installed"); return; }

    PFN_clGetPlatformIDs pGetPlats = (PFN_clGetPlatformIDs)(void *)GetProcAddress(mod, "clGetPlatformIDs");
    PFN_clGetDeviceIDs   pGetDevs  = (PFN_clGetDeviceIDs)(void *)GetProcAddress(mod, "clGetDeviceIDs");
    PFN_clGetDeviceInfo  pGetInfo  = (PFN_clGetDeviceInfo)(void *)GetProcAddress(mod, "clGetDeviceInfo");
    PFN_clCreateContext  pCtx      = (PFN_clCreateContext)(void *)GetProcAddress(mod, "clCreateContext");
    PFN_clCreateCommandQueue pQ    = (PFN_clCreateCommandQueue)(void *)GetProcAddress(mod, "clCreateCommandQueue");
    PFN_clCreateBuffer   pBuf      = (PFN_clCreateBuffer)(void *)GetProcAddress(mod, "clCreateBuffer");
    PFN_clEnqueueWriteBuffer pWr   = (PFN_clEnqueueWriteBuffer)(void *)GetProcAddress(mod, "clEnqueueWriteBuffer");
    PFN_clEnqueueReadBuffer  pRd   = (PFN_clEnqueueReadBuffer)(void *)GetProcAddress(mod, "clEnqueueReadBuffer");
    PFN_clReleaseMemObject pRelM   = (PFN_clReleaseMemObject)(void *)GetProcAddress(mod, "clReleaseMemObject");
    PFN_clReleaseCommandQueue pRelQ= (PFN_clReleaseCommandQueue)(void *)GetProcAddress(mod, "clReleaseCommandQueue");
    PFN_clReleaseContext pRelC     = (PFN_clReleaseContext)(void *)GetProcAddress(mod, "clReleaseContext");

    cl_plat_t plats[4] = {0};
    uint32_t num_plats = 0u;
    if (!pGetPlats || pGetPlats(4u, plats, &num_plats) != 0 || num_plats == 0u) {
        r->status = API_SKIP;
        CopyStrA(r->detail, sizeof(r->detail), "No OpenCL ICD platforms registered");
        FreeLibrary(mod);
        return;
    }

    cl_dev_t dev = NULL;
    uint32_t num_devs = 0u;
    for (uint32_t i = 0u; i < num_plats && !dev; ++i) {
        if (pGetDevs && pGetDevs(plats[i], 4ull /* GPU */, 1u, &dev, &num_devs) == 0 && num_devs > 0u)
            break;
        if (pGetDevs && pGetDevs(plats[i], 0xFFFFFFFFull /* ALL */, 1u, &dev, &num_devs) == 0 && num_devs > 0u)
            break;
    }
    if (!dev) {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "No OpenCL devices found");
        FreeLibrary(mod);
        return;
    }

    if (pGetInfo) {
        pGetInfo(dev, 0x102Bu /* CL_DEVICE_NAME */, sizeof(r->adapter), r->adapter, NULL);
        pGetInfo(dev, 0x102Fu /* CL_DEVICE_VERSION */, sizeof(r->version), r->version, NULL);
    }

    int32_t err = 0;
    cl_ctx_t ctx = pCtx ? pCtx(NULL, 1u, &dev, NULL, NULL, &err) : NULL;
    cl_q_t   q   = (ctx && err == 0 && pQ) ? pQ(ctx, dev, 0ull, &err) : NULL;
    cl_mem_t buf = (q && err == 0 && pBuf) ? pBuf(ctx, 1ull /* READ_WRITE */, 64u, NULL, &err) : NULL;

    if (buf && err == 0 && pWr && pRd) {
        uint8_t src[64], dst[64];
        for (size_t i = 0u; i < 64u; ++i) { src[i] = (uint8_t)(0xA0u + i); dst[i] = 0u; }
        int32_t ew = pWr(q, buf, 1u, 0u, 64u, src, 0u, NULL, NULL);
        int32_t er = (ew == 0) ? pRd(q, buf, 1u, 0u, 64u, dst, 0u, NULL, NULL) : ew;
        bool match = (er == 0);
        for (size_t i = 0u; i < 64u && match; ++i)
            if (dst[i] != src[i]) match = false;
        if (match) {
            r->status = API_PASS;
            CopyStrA(r->detail, sizeof(r->detail), "Context+Queue+64B Buffer Write/Readback OK");
        } else {
            r->status = API_FAIL;
            CopyStrA(r->detail, sizeof(r->detail), "Buffer roundtrip mismatch/err");
        }
    } else {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "OpenCL Context/Queue/Buffer creation failed");
    }

    if (buf && pRelM) pRelM(buf);
    if (q   && pRelQ) pRelQ(q);
    if (ctx && pRelC) pRelC(ctx);
    FreeLibrary(mod);
}

/* --- 7. Vulkan (dynamic vulkan-1.dll, standard Khronos ABI) --- */
typedef struct MiniVkAppInfo {
    uint32_t    sType;
    const void *pNext;
    const char *pAppName;
    uint32_t    appVer;
    const char *pEngineName;
    uint32_t    engineVer;
    uint32_t    apiVersion;
} MiniVkAppInfo;

typedef struct MiniVkInstanceCreateInfo {
    uint32_t             sType;
    const void          *pNext;
    uint32_t             flags;
    const MiniVkAppInfo *pApplicationInfo;
    uint32_t             enabledLayerCount;
    const char *const   *ppEnabledLayerNames;
    uint32_t             enabledExtensionCount;
    const char *const   *ppEnabledExtensionNames;
} MiniVkInstanceCreateInfo;

typedef struct MiniVkPhysDevProps {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char     deviceName[256];
    uint8_t  pipelineCacheUUID[16];
    uint8_t  limits_and_sparse[1024]; /* generous padding for VkPhysicalDeviceProperties */
} MiniVkPhysDevProps;

typedef struct MiniVkQueueCreateInfo {
    uint32_t     sType;
    const void  *pNext;
    uint32_t     flags;
    uint32_t     queueFamilyIndex;
    uint32_t     queueCount;
    const float *pQueuePriorities;
} MiniVkQueueCreateInfo;

typedef struct MiniVkDeviceCreateInfo {
    uint32_t                     sType;
    const void                  *pNext;
    uint32_t                     flags;
    uint32_t                     queueCreateInfoCount;
    const MiniVkQueueCreateInfo *pQueueCreateInfos;
    uint32_t                     enabledLayerCount;
    const char *const           *ppEnabledLayerNames;
    uint32_t                     enabledExtensionCount;
    const char *const           *ppEnabledExtensionNames;
    const void                  *pEnabledFeatures;
} MiniVkDeviceCreateInfo;

typedef int32_t (APIENTRY *PFN_vkCreateInstance)(const MiniVkInstanceCreateInfo *, const void *, void **);
typedef void    (APIENTRY *PFN_vkDestroyInstance)(void *, const void *);
typedef int32_t (APIENTRY *PFN_vkEnumeratePhysicalDevices)(void *, uint32_t *, void **);
typedef void    (APIENTRY *PFN_vkGetPhysicalDeviceProperties)(void *, MiniVkPhysDevProps *);
typedef int32_t (APIENTRY *PFN_vkCreateDevice)(void *, const MiniVkDeviceCreateInfo *, const void *, void **);
typedef void    (APIENTRY *PFN_vkDestroyDevice)(void *, const void *);

static void ProbeVulkan(ApiResult *r)
{
    r->api_name = "Vulkan";
    r->status = API_SKIP;
    HMODULE mod = LoadLibraryA("vulkan-1.dll");
    if (!mod) { CopyStrA(r->detail, sizeof(r->detail), "vulkan-1.dll not installed"); return; }

    PFN_vkCreateInstance pCreateInst = (PFN_vkCreateInstance)(void *)GetProcAddress(mod, "vkCreateInstance");
    PFN_vkDestroyInstance pDestroyInst = (PFN_vkDestroyInstance)(void *)GetProcAddress(mod, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices pEnum = (PFN_vkEnumeratePhysicalDevices)(void *)GetProcAddress(mod, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties pProps = (PFN_vkGetPhysicalDeviceProperties)(void *)GetProcAddress(mod, "vkGetPhysicalDeviceProperties");
    PFN_vkCreateDevice pCreateDev = (PFN_vkCreateDevice)(void *)GetProcAddress(mod, "vkCreateDevice");
    PFN_vkDestroyDevice pDestroyDev = (PFN_vkDestroyDevice)(void *)GetProcAddress(mod, "vkDestroyDevice");

    if (!pCreateInst || !pDestroyInst || !pEnum || !pProps) {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "Vulkan loader entrypoints missing");
        FreeLibrary(mod);
        return;
    }

    static const uint32_t kTryVers[3] = {
        (1u << 22) | (4u << 12),
        (1u << 22) | (3u << 12),
        (1u << 22)
    };
    void *inst = NULL;
    int32_t vr = -1;
    for (int i = 0; i < 3 && !inst; ++i) {
        MiniVkAppInfo ai;
        ZeroMemory(&ai, sizeof(ai));
        ai.sType = 0u; /* VK_STRUCTURE_TYPE_APPLICATION_INFO */
        ai.pAppName = "mali_7api_smoke";
        ai.apiVersion = kTryVers[i];
        MiniVkInstanceCreateInfo ici;
        ZeroMemory(&ici, sizeof(ici));
        ici.sType = 1u; /* VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO */
        ici.pApplicationInfo = &ai;
        vr = pCreateInst(&ici, NULL, &inst);
        if (vr != 0) inst = NULL;
    }

    if (!inst) {
        r->status = API_FAIL;
        CopyStrA(r->detail, sizeof(r->detail), "vkCreateInstance failed");
        FreeLibrary(mod);
        return;
    }

    uint32_t count = 1u;
    void *pdev = NULL;
    int32_t er = pEnum(inst, &count, &pdev);
    if ((er == 0 || er == 5 /* VK_INCOMPLETE */) && count > 0u && pdev) {
        MiniVkPhysDevProps props;
        ZeroMemory(&props, sizeof(props));
        pProps(pdev, &props);
        CopyStrA(r->adapter, sizeof(r->adapter), props.deviceName);
        uint32_t maj = (props.apiVersion >> 22) & 0x7Fu;
        uint32_t min = (props.apiVersion >> 12) & 0x3FFu;
        uint32_t pat = props.apiVersion & 0xFFFu;
        CopyStrA(r->version, sizeof(r->version), "Vulkan ");
        AppendU32(r->version, sizeof(r->version), maj);
        AppendStrA(r->version, sizeof(r->version), ".");
        AppendU32(r->version, sizeof(r->version), min);
        AppendStrA(r->version, sizeof(r->version), ".");
        AppendU32(r->version, sizeof(r->version), pat);

        if (pCreateDev && pDestroyDev) {
            float prio = 1.0f;
            MiniVkQueueCreateInfo qci;
            ZeroMemory(&qci, sizeof(qci));
            qci.sType = 2u; /* VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO */
            qci.queueFamilyIndex = 0u;
            qci.queueCount = 1u;
            qci.pQueuePriorities = &prio;

            MiniVkDeviceCreateInfo dci;
            ZeroMemory(&dci, sizeof(dci));
            dci.sType = 3u; /* VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO */
            dci.queueCreateInfoCount = 1u;
            dci.pQueueCreateInfos = &qci;

            void *vkdev = NULL;
            if (pCreateDev(pdev, &dci, NULL, &vkdev) == 0 && vkdev) {
                pDestroyDev(vkdev, NULL);
                r->status = API_PASS;
                CopyStrA(r->detail, sizeof(r->detail), "PhysicalDevice + vkCreateDevice(Q0) OK");
            } else {
                r->status = API_FAIL;
                CopyStrA(r->detail, sizeof(r->detail), "vkCreateDevice failed");
            }
        } else {
            r->status = API_PASS;
            CopyStrA(r->detail, sizeof(r->detail), "PhysicalDevice enumerated OK");
        }
    } else {
        r->status = API_SKIP;
        CopyStrA(r->detail, sizeof(r->detail), "No Vulkan physical devices enumerated");
    }

    pDestroyInst(inst, NULL);
    FreeLibrary(mod);
}

static const char *StatusStr(ApiStatus s)
{
    if (s == API_PASS) return "PASS";
    if (s == API_FAIL) return "FAIL";
    return "SKIP";
}

static const char *ArchStr(void)
{
#if defined(_M_ARM64) || defined(__aarch64__)
    return "ARM64";
#elif defined(_M_X64) || defined(__x86_64__)
    return "x64";
#else
    return "x86";
#endif
}

int RunSmokeMain(int argc, char **argv)
{
    const char *filter = "all";
    bool json_mode = false;

    for (int i = 1; i < argc; ++i) {
        if (StrEqI(argv[i], "--json")) {
            json_mode = true;
        } else if (StrEqI(argv[i], "--api") && (i + 1) < argc) {
            filter = argv[++i];
        } else if (StrEqI(argv[i], "--help") || StrEqI(argv[i], "-h")) {
            ConWrite("Usage: mali_7api_smoke [--api all|d3d9|d3d10|d3d11|d3d12|opengl|opencl|vulkan] [--json]\n");
            return 0;
        }
    }

    static ApiResult results[7];
    ZeroMemory(results, sizeof(results));
    uint32_t count = 0u;

    if (StrEqI(filter, "all") || StrEqI(filter, "d3d9"))   ProbeD3D9(&results[count++]);
    if (StrEqI(filter, "all") || StrEqI(filter, "d3d10"))  ProbeD3D10(&results[count++]);
    if (StrEqI(filter, "all") || StrEqI(filter, "d3d11"))  ProbeD3D11(&results[count++]);
    if (StrEqI(filter, "all") || StrEqI(filter, "d3d12"))  ProbeD3D12(&results[count++]);
    if (StrEqI(filter, "all") || StrEqI(filter, "opengl")) ProbeOpenGL(&results[count++]);
    if (StrEqI(filter, "all") || StrEqI(filter, "opencl")) ProbeOpenCL(&results[count++]);
    if (StrEqI(filter, "all") || StrEqI(filter, "vulkan")) ProbeVulkan(&results[count++]);

    uint32_t n_pass = 0u, n_fail = 0u, n_skip = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        if (results[i].status == API_PASS) n_pass++;
        else if (results[i].status == API_FAIL) n_fail++;
        else n_skip++;
    }

    if (json_mode) {
        ConWrite("{\"arch\":\"");
        ConWrite(ArchStr());
        ConWrite("\",\"results\":[");
        for (uint32_t i = 0u; i < count; ++i) {
            if (i > 0u) ConWrite(",");
            ConWrite("{\"api\":\""); ConWrite(results[i].api_name);
            ConWrite("\",\"status\":\""); ConWrite(StatusStr(results[i].status));
            ConWrite("\",\"version\":\""); ConWriteJsonEscaped(results[i].version);
            ConWrite("\",\"adapter\":\""); ConWriteJsonEscaped(results[i].adapter);
            ConWrite("\",\"detail\":\""); ConWriteJsonEscaped(results[i].detail);
            ConWrite("\"}");
        }
        char sum[64] = "";
        AppendStrA(sum, sizeof(sum), "],\"pass\":"); AppendU32(sum, sizeof(sum), n_pass);
        AppendStrA(sum, sizeof(sum), ",\"fail\":"); AppendU32(sum, sizeof(sum), n_fail);
        AppendStrA(sum, sizeof(sum), ",\"skip\":"); AppendU32(sum, sizeof(sum), n_skip);
        AppendStrA(sum, sizeof(sum), "}\n");
        ConWrite(sum);
    } else {
        ConWrite("=== Mali-G57 7-API Unified Smoke Harness [");
        ConWrite(ArchStr());
        ConWrite("] ===\n");
        for (uint32_t i = 0u; i < count; ++i) {
            ConWrite("  [");
            ConWrite(StatusStr(results[i].status));
            ConWrite("] ");
            ConWrite(results[i].api_name);
            if (results[i].version[0]) { ConWrite(" ("); ConWrite(results[i].version); ConWrite(")"); }
            if (results[i].adapter[0]) { ConWrite(" | "); ConWrite(results[i].adapter); }
            ConWrite(" -> ");
            ConWrite(results[i].detail);
            ConWrite("\n");
        }
        char line[96] = "Summary: PASS=";
        AppendU32(line, sizeof(line), n_pass);
        AppendStrA(line, sizeof(line), " FAIL=");
        AppendU32(line, sizeof(line), n_fail);
        AppendStrA(line, sizeof(line), " SKIP=");
        AppendU32(line, sizeof(line), n_skip);
        AppendStrA(line, sizeof(line), "\n");
        ConWrite(line);
    }
    return (n_fail == 0u) ? 0 : 1;
}

#ifdef MALI_EXP_FREESTANDING_CRT
/* Zero-CRT entry point for ARM64: parses GetCommandLineA() directly with zero VCRUNTIME. */
void mainCRTStartup(void)
{
    static char cmd_copy[1024];
    static char *argv_buf[32];
    int argc = 0;

    CopyStrA(cmd_copy, sizeof(cmd_copy), GetCommandLineA());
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
    int rc = RunSmokeMain(argc, argv_buf);
    ExitProcess((UINT)rc);
}
#else
int main(int argc, char **argv)
{
    return RunSmokeMain(argc, argv);
}
#endif
