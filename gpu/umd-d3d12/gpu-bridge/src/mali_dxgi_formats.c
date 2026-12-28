/* SPDX-License-Identifier: MIT */
/*
 * mali_dxgi_formats.c - Shared DXGI_FORMAT table & subresource layout math.
 */
#include "mali_dxgi_formats.h"
#include <stddef.h>

#define CAP_RGBA_RT (MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_RENDERABLE | MALI_FMT_CAP_BLENDABLE | \
                     MALI_FMT_CAP_VERTEX | MALI_FMT_CAP_BUFFER | MALI_FMT_CAP_UAV_TYPED | MALI_FMT_CAP_MSAA_4X)
#define CAP_RGBA_DISPLAY (CAP_RGBA_RT | MALI_FMT_CAP_DISPLAY)
#define CAP_SRGB_DISPLAY (MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_RENDERABLE | MALI_FMT_CAP_BLENDABLE | \
                          MALI_FMT_CAP_DISPLAY | MALI_FMT_CAP_MSAA_4X | MALI_FMT_CAP_SRGB)
#define CAP_INT_RT (MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_RENDERABLE | MALI_FMT_CAP_VERTEX | \
                    MALI_FMT_CAP_BUFFER | MALI_FMT_CAP_UAV_TYPED)
#define CAP_DEPTH (MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_DEPTH | MALI_FMT_CAP_MSAA_4X)
#define CAP_DS (MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_DEPTH | MALI_FMT_CAP_STENCIL | MALI_FMT_CAP_MSAA_4X)
#define CAP_BC (MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_COMPRESSED)
#define CAP_BC_SRGB (MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_COMPRESSED | MALI_FMT_CAP_SRGB)

/* VkFormat numeric values follow Khronos Vulkan 1.3 specification. */
static const MaliDxgiFormatInfo g_format_table[] = {
    /* 1..27: 128-bit & 64-bit & 32-bit float/int/unorm formats */
    {  1u,   0u, 1, 1, 16, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_BUFFER, "R32G32B32A32_TYPELESS" },
    {  2u, 109u, 1, 1, 16, 1, CAP_RGBA_RT, "R32G32B32A32_FLOAT" },
    {  3u, 107u, 1, 1, 16, 1, CAP_INT_RT,  "R32G32B32A32_UINT" },
    {  4u, 108u, 1, 1, 16, 1, CAP_INT_RT,  "R32G32B32A32_SINT" },
    {  6u, 106u, 1, 1, 12, 1, MALI_FMT_CAP_VERTEX | MALI_FMT_CAP_BUFFER | MALI_FMT_CAP_TEXTURE, "R32G32B32_FLOAT" },
    {  7u, 104u, 1, 1, 12, 1, MALI_FMT_CAP_VERTEX | MALI_FMT_CAP_BUFFER, "R32G32B32_UINT" },
    {  8u, 105u, 1, 1, 12, 1, MALI_FMT_CAP_VERTEX | MALI_FMT_CAP_BUFFER, "R32G32B32_SINT" },
    {  9u,   0u, 1, 1,  8, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_BUFFER, "R16G16B16A16_TYPELESS" },
    { 10u,  97u, 1, 1,  8, 1, CAP_RGBA_DISPLAY, "R16G16B16A16_FLOAT" },
    { 11u,  91u, 1, 1,  8, 1, CAP_RGBA_RT, "R16G16B16A16_UNORM" },
    { 12u,  95u, 1, 1,  8, 1, CAP_INT_RT,  "R16G16B16A16_UINT" },
    { 13u,  92u, 1, 1,  8, 1, CAP_RGBA_RT, "R16G16B16A16_SNORM" },
    { 14u,  96u, 1, 1,  8, 1, CAP_INT_RT,  "R16G16B16A16_SINT" },
    { 15u,   0u, 1, 1,  8, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_BUFFER, "R32G32_TYPELESS" },
    { 16u, 103u, 1, 1,  8, 1, CAP_RGBA_RT, "R32G32_FLOAT" },
    { 17u, 101u, 1, 1,  8, 1, CAP_INT_RT,  "R32G32_UINT" },
    { 18u, 102u, 1, 1,  8, 1, CAP_INT_RT,  "R32G32_SINT" },
    { 24u,  64u, 1, 1,  4, 1, CAP_RGBA_DISPLAY, "R10G10B10A2_UNORM" },
    { 25u,  68u, 1, 1,  4, 1, CAP_INT_RT,  "R10G10B10A2_UINT" },
    { 26u, 122u, 1, 1,  4, 1, CAP_RGBA_RT, "R11G11B10_FLOAT" },

    /* 27..65: Standard 8-bit/16-bit/32-bit render & depth formats */
    { 27u,   0u, 1, 1,  4, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_BUFFER, "R8G8B8A8_TYPELESS" },
    { 28u,  37u, 1, 1,  4, 1, CAP_RGBA_DISPLAY, "R8G8B8A8_UNORM" },
    { 29u,  43u, 1, 1,  4, 1, CAP_SRGB_DISPLAY, "R8G8B8A8_UNORM_SRGB" },
    { 30u,  41u, 1, 1,  4, 1, CAP_INT_RT,  "R8G8B8A8_UINT" },
    { 31u,  38u, 1, 1,  4, 1, CAP_RGBA_RT, "R8G8B8A8_SNORM" },
    { 32u,  42u, 1, 1,  4, 1, CAP_INT_RT,  "R8G8B8A8_SINT" },
    { 34u,  83u, 1, 1,  4, 1, CAP_RGBA_RT, "R16G16_FLOAT" },
    { 35u,  77u, 1, 1,  4, 1, CAP_RGBA_RT, "R16G16_UNORM" },
    { 36u,  81u, 1, 1,  4, 1, CAP_INT_RT,  "R16G16_UINT" },
    { 37u,  78u, 1, 1,  4, 1, CAP_RGBA_RT, "R16G16_SNORM" },
    { 38u,  82u, 1, 1,  4, 1, CAP_INT_RT,  "R16G16_SINT" },
    { 39u,   0u, 1, 1,  4, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_BUFFER, "R32_TYPELESS" },
    { 40u, 126u, 1, 1,  4, 1, CAP_DEPTH,   "D32_FLOAT" },
    { 41u, 100u, 1, 1,  4, 1, CAP_RGBA_RT, "R32_FLOAT" },
    { 42u,  98u, 1, 1,  4, 1, CAP_INT_RT,  "R32_UINT" },
    { 43u,  99u, 1, 1,  4, 1, CAP_INT_RT,  "R32_SINT" },
    { 44u,   0u, 1, 1,  4, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE, "R24G8_TYPELESS" },
    { 45u, 129u, 1, 1,  4, 1, CAP_DS,      "D24_UNORM_S8_UINT" },
    { 46u, 129u, 1, 1,  4, 1, MALI_FMT_CAP_TEXTURE, "R24_UNORM_X8_TYPELESS" },
    { 49u,  16u, 1, 1,  2, 1, CAP_RGBA_RT, "R8G8_UNORM" },
    { 50u,  20u, 1, 1,  2, 1, CAP_INT_RT,  "R8G8_UINT" },
    { 51u,  17u, 1, 1,  2, 1, CAP_RGBA_RT, "R8G8_SNORM" },
    { 52u,  21u, 1, 1,  2, 1, CAP_INT_RT,  "R8G8_SINT" },
    { 53u,   0u, 1, 1,  2, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_BUFFER, "R16_TYPELESS" },
    { 54u,  76u, 1, 1,  2, 1, CAP_RGBA_RT, "R16_FLOAT" },
    { 55u, 124u, 1, 1,  2, 1, CAP_DEPTH,   "D16_UNORM" },
    { 56u,  70u, 1, 1,  2, 1, CAP_RGBA_RT, "R16_UNORM" },
    { 57u,  74u, 1, 1,  2, 1, CAP_INT_RT,  "R16_UINT" },
    { 58u,  71u, 1, 1,  2, 1, CAP_RGBA_RT, "R16_SNORM" },
    { 59u,  75u, 1, 1,  2, 1, CAP_INT_RT,  "R16_SINT" },
    { 60u,   0u, 1, 1,  1, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_BUFFER, "R8_TYPELESS" },
    { 61u,   9u, 1, 1,  1, 1, CAP_RGBA_RT, "R8_UNORM" },
    { 62u,  13u, 1, 1,  1, 1, CAP_INT_RT,  "R8_UINT" },
    { 63u,  10u, 1, 1,  1, 1, CAP_RGBA_RT, "R8_SNORM" },
    { 64u,  14u, 1, 1,  1, 1, CAP_INT_RT,  "R8_SINT" },
    { 65u,   9u, 1, 1,  1, 1, MALI_FMT_CAP_TEXTURE | MALI_FMT_CAP_RENDERABLE | MALI_FMT_CAP_BLENDABLE, "A8_UNORM" },

    /* 70..99: BC1-BC7 compressed + BGRA/BGRX WDDM swapchain formats */
    { 70u,   0u, 4, 4,  8, 1, MALI_FMT_CAP_TYPELESS | CAP_BC, "BC1_TYPELESS" },
    { 71u, 133u, 4, 4,  8, 1, CAP_BC,      "BC1_UNORM" },
    { 72u, 134u, 4, 4,  8, 1, CAP_BC_SRGB, "BC1_UNORM_SRGB" },
    { 73u,   0u, 4, 4, 16, 1, MALI_FMT_CAP_TYPELESS | CAP_BC, "BC2_TYPELESS" },
    { 74u, 135u, 4, 4, 16, 1, CAP_BC,      "BC2_UNORM" },
    { 75u, 136u, 4, 4, 16, 1, CAP_BC_SRGB, "BC2_UNORM_SRGB" },
    { 76u,   0u, 4, 4, 16, 1, MALI_FMT_CAP_TYPELESS | CAP_BC, "BC3_TYPELESS" },
    { 77u, 137u, 4, 4, 16, 1, CAP_BC,      "BC3_UNORM" },
    { 78u, 138u, 4, 4, 16, 1, CAP_BC_SRGB, "BC3_UNORM_SRGB" },
    { 80u, 139u, 4, 4,  8, 1, CAP_BC,      "BC4_UNORM" },
    { 81u, 140u, 4, 4,  8, 1, CAP_BC,      "BC4_SNORM" },
    { 83u, 141u, 4, 4, 16, 1, CAP_BC,      "BC5_UNORM" },
    { 84u, 142u, 4, 4, 16, 1, CAP_BC,      "BC5_SNORM" },
    { 85u,   4u, 1, 1,  2, 1, CAP_RGBA_RT, "B5G6R5_UNORM" },
    { 86u,   6u, 1, 1,  2, 1, CAP_RGBA_RT, "B5G5R5A1_UNORM" },
    { 87u,  44u, 1, 1,  4, 1, CAP_RGBA_DISPLAY, "B8G8R8A8_UNORM" },
    { 88u,  44u, 1, 1,  4, 1, CAP_RGBA_DISPLAY, "B8G8R8X8_UNORM" },
    { 90u,   0u, 1, 1,  4, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE, "B8G8R8A8_TYPELESS" },
    { 91u,  50u, 1, 1,  4, 1, CAP_SRGB_DISPLAY, "B8G8R8A8_UNORM_SRGB" },
    { 92u,   0u, 1, 1,  4, 1, MALI_FMT_CAP_TYPELESS | MALI_FMT_CAP_TEXTURE, "B8G8R8X8_TYPELESS" },
    { 93u,  50u, 1, 1,  4, 1, CAP_SRGB_DISPLAY, "B8G8R8X8_UNORM_SRGB" },
    { 95u, 143u, 4, 4, 16, 1, CAP_BC,      "BC6H_UF16" },
    { 96u, 144u, 4, 4, 16, 1, CAP_BC,      "BC6H_SF16" },
    { 98u, 145u, 4, 4, 16, 1, CAP_BC,      "BC7_UNORM" },
    { 99u, 146u, 4, 4, 16, 1, CAP_BC_SRGB, "BC7_UNORM_SRGB" },
};

const MaliDxgiFormatInfo *MaliDxgiGetFormatInfo(uint32_t dxgi_format)
{
    const size_t count = sizeof(g_format_table) / sizeof(g_format_table[0]);
    for (size_t i = 0; i < count; ++i) {
        if (g_format_table[i].dxgi_format == dxgi_format)
            return &g_format_table[i];
    }
    return NULL;
}

static uint32_t AlignUpU32(uint32_t val, uint32_t align)
{
    if (align <= 1u)
        return val;
    return (val + align - 1u) & ~(align - 1u);
}

static uint64_t AlignUpU64(uint64_t val, uint64_t align)
{
    if (align <= 1ull)
        return val;
    return (val + align - 1ull) & ~(align - 1ull);
}

bool MaliDxgiCalcSubresourceLayout(uint32_t dxgi_format,
                                   uint32_t width, uint32_t height, uint32_t depth,
                                   uint32_t mip_level, uint32_t row_align,
                                   MaliSubresourceLayout *out_layout)
{
    if (!out_layout || width == 0u || height == 0u || depth == 0u)
        return false;

    const MaliDxgiFormatInfo *info = MaliDxgiGetFormatInfo(dxgi_format);
    const uint32_t bw = info ? info->block_width : 1u;
    const uint32_t bh = info ? info->block_height : 1u;
    const uint32_t bb = info ? info->block_bytes : 4u;
    const uint32_t align = row_align ? row_align : 64u;

    uint32_t mw = width >> (mip_level < 31u ? mip_level : 31u);
    uint32_t mh = height >> (mip_level < 31u ? mip_level : 31u);
    uint32_t md = depth >> (mip_level < 31u ? mip_level : 31u);
    if (mw == 0u) mw = 1u;
    if (mh == 0u) mh = 1u;
    if (md == 0u) md = 1u;

    const uint32_t blocks_x = (mw + bw - 1u) / bw;
    const uint32_t blocks_y = (mh + bh - 1u) / bh;
    const uint32_t raw_row = blocks_x * bb;
    const uint32_t row_pitch = AlignUpU32(raw_row, align);
    const uint64_t slice_pitch = (uint64_t)row_pitch * (uint64_t)blocks_y;
    const uint64_t total_bytes = slice_pitch * (uint64_t)md;

    out_layout->offset = 0ull;
    out_layout->row_pitch = row_pitch;
    out_layout->slice_pitch = slice_pitch;
    out_layout->total_bytes = total_bytes;
    out_layout->mip_width = mw;
    out_layout->mip_height = mh;
    out_layout->mip_depth = md;
    return true;
}

uint64_t MaliDxgiCalcResourceBytes(uint32_t dxgi_format,
                                   uint32_t width, uint32_t height, uint32_t depth,
                                   uint32_t mip_levels, uint32_t array_size,
                                   uint32_t row_align)
{
    if (width == 0u)
        return 4096ull;
    if (height == 0u) height = 1u;
    if (depth == 0u) depth = 1u;
    if (mip_levels == 0u) mip_levels = 1u;
    if (array_size == 0u) array_size = 1u;

    /* Raw byte buffer (DXGI_FORMAT_UNKNOWN = 0). */
    if (dxgi_format == 0u)
        return AlignUpU64((uint64_t)width, 4096ull);

    uint64_t slice_chain = 0ull;
    for (uint32_t mip = 0u; mip < mip_levels; ++mip) {
        MaliSubresourceLayout sub = {0};
        if (!MaliDxgiCalcSubresourceLayout(dxgi_format, width, height, depth, mip, row_align, &sub))
            break;
        slice_chain += AlignUpU64(sub.total_bytes, 64ull);
    }

    const uint64_t total = slice_chain * (uint64_t)array_size;
    return AlignUpU64(total ? total : 4096ull, 4096ull);
}

/* D3D10_DDI_FORMAT_SUPPORT_* / D3D11_FORMAT_SUPPORT_* standard bit flags. */
static uint32_t BaseFormatSupportBits(const MaliDxgiFormatInfo *info)
{
    if (!info)
        return 0u;

    uint32_t bits = 0u;
    if (info->caps & MALI_FMT_CAP_TEXTURE) {
        bits |= 0x00000001u; /* SHADER_SAMPLE */
        bits |= 0x00000004u; /* MIP / TEXTURE2D / TEXTURE3D */
        bits |= 0x00000010u; /* TEXTURE1D/2D/3D/CUBE */
        bits |= 0x00000020u;
        bits |= 0x00000040u;
        bits |= 0x00000080u;
        bits |= 0x00001000u; /* SHADER_LOAD */
    }
    if (info->caps & MALI_FMT_CAP_RENDERABLE)
        bits |= 0x00000002u; /* RENDERTARGET */
    if (info->caps & MALI_FMT_CAP_BLENDABLE)
        bits |= 0x00000008u; /* BLENDABLE */
    if (info->caps & (MALI_FMT_CAP_DEPTH | MALI_FMT_CAP_STENCIL))
        bits |= 0x00010000u; /* DEPTH_STENCIL */
    if (info->caps & MALI_FMT_CAP_VERTEX)
        bits |= 0x00000100u; /* IA_VERTEX_BUFFER */
    if (info->caps & MALI_FMT_CAP_BUFFER)
        bits |= 0x00000200u; /* BUFFER */
    if (info->caps & MALI_FMT_CAP_DISPLAY)
        bits |= 0x00080000u; /* DISPLAY */
    if (info->caps & MALI_FMT_CAP_MSAA_4X)
        bits |= 0x00040000u; /* MULTISAMPLE_RENDERTARGET / RESOLVE */
    return bits;
}

uint32_t MaliDxgiFormatSupportD3D10(uint32_t dxgi_format)
{
    return BaseFormatSupportBits(MaliDxgiGetFormatInfo(dxgi_format));
}

uint32_t MaliDxgiFormatSupportD3D11(uint32_t dxgi_format)
{
    const MaliDxgiFormatInfo *info = MaliDxgiGetFormatInfo(dxgi_format);
    uint32_t bits = BaseFormatSupportBits(info);
    if (info && (info->caps & MALI_FMT_CAP_UAV_TYPED))
        bits |= 0x02000000u; /* TYPED_UNORDERED_ACCESS_VIEW */
    return bits;
}

uint32_t MaliDxgiFormatSupportD3D12(uint32_t dxgi_format)
{
    const MaliDxgiFormatInfo *info = MaliDxgiGetFormatInfo(dxgi_format);
    uint32_t bits = MaliDxgiFormatSupportD3D11(dxgi_format);
    if (info && (info->caps & MALI_FMT_CAP_RENDERABLE))
        bits |= 0x00004000u; /* MIP_AUTOGEN / CAST_WITHIN_BIT_LAYOUT */
    return bits;
}

bool MaliDxgiIsWddmSharedSurfaceFormat(uint32_t dxgi_format)
{
    switch (dxgi_format) {
    case 28u: /* DXGI_FORMAT_R8G8B8A8_UNORM */
    case 29u: /* DXGI_FORMAT_R8G8B8A8_UNORM_SRGB */
    case 87u: /* DXGI_FORMAT_B8G8R8A8_UNORM */
    case 88u: /* DXGI_FORMAT_B8G8R8X8_UNORM */
    case 91u: /* DXGI_FORMAT_B8G8R8A8_UNORM_SRGB */
    case 93u: /* DXGI_FORMAT_B8G8R8X8_UNORM_SRGB */
        return true;
    default:
        return false;
    }
}
