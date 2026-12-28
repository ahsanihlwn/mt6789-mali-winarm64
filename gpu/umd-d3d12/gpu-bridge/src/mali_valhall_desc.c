/* SPDX-License-Identifier: MIT */
/*
 * mali_valhall_desc.c - Bit-accurate ARM Mali-G57 MC2 (Valhall v9) hardware
 * descriptor encoders derived from Mesa panfrost/genxml/v9.xml.
 */
#include "mali_valhall_desc.h"
#include "mali_valhall_jm.h"
#include <string.h>

static void PutU32(uint8_t *base, uint32_t word_idx, uint32_t v)
{
    memcpy(base + (size_t)word_idx * 4u, &v, sizeof(v));
}

static void PutU64(uint8_t *base, uint32_t word_idx, uint64_t v)
{
    PutU32(base, word_idx, (uint32_t)(v & 0xFFFFFFFFull));
    PutU32(base, word_idx + 1u, (uint32_t)(v >> 32));
}

static void PutF32(uint8_t *base, uint32_t word_idx, float f)
{
    uint32_t u = 0u;
    memcpy(&u, &f, sizeof(u));
    PutU32(base, word_idx, u);
}

static uint32_t Log2Pow2(uint32_t v)
{
    uint32_t r = 0u;
    while (v > 1u) {
        v >>= 1u;
        r++;
    }
    return r;
}

/* v9.xml:936 Shader Program (32 bytes, align 32)
 * Matches PresentCopyJob.c:122-123: Compute + 32/thread -> word0 = 0x80000018u. */
bool MaliV9PackShaderProgram(void *out_32b, const MaliV9ShaderProgramParams *p)
{
    if (!out_32b || !p || !p->binary_va || (p->binary_va & 7ull) != 0ull)
        return false;
    uint8_t *b = (uint8_t *)out_32b;
    memset(b, 0, MALI_V9_SHADER_PROGRAM_BYTES);

    uint32_t w0 = ((uint32_t)MALI_V9_DESC_SHADER & 0xFu) |
                  (((uint32_t)p->stage & 0xFu) << 4) |
                  (p->suppress_nan ? (1u << 16) : 0u) |
                  (((uint32_t)p->ftz_mode & 0x3u) << 17) |
                  (p->suppress_inf ? (1u << 19) : 0u) |
                  (p->requires_helper_threads ? (1u << 28) : 0u) |
                  (((uint32_t)p->reg_alloc & 0x3u) << 30);

    PutU32(b, 0u, w0);
    PutU32(b, 1u, (uint32_t)p->preload_mask);
    PutU64(b, 2u, p->binary_va);
    return true;
}

/* Map DXGI format to exact 22-bit Valhall v9 Blend Internal Conversion Pixel Format
 * verified against pan_format.c:22-55 & v9.xml (RGBA8_TB=237, RGB10_A2_TB=238,
 * R5G6B5_PU=227, RGBA16F=223, R32F=167, RGBA32F=191; sRGB=bit 20). */
static uint32_t MaliV9BlendConvFmtFromDxgi(uint32_t dxgi_format, bool srgb)
{
    uint32_t fmt = (237u << 12); /* MALI_RGBA8_TB | RGBA(0) */
    switch (dxgi_format) {
    case 24u: fmt = (238u << 12); break;              /* R10G10B10A2_UNORM -> RGB10_A2_TB */
    case 10u: fmt = (223u << 12); break;              /* R16G16B16A16_FLOAT -> RGBA16F */
    case 2u:  fmt = (191u << 12) | (1u << 22); break; /* R32G32B32A32_FLOAT -> RGBA32F (Raw) */
    case 41u:
    case 42u:
    case 43u: fmt = (167u << 12) | (1u << 22); break; /* R32_* -> R32F (Raw) */
    case 85u: fmt = (227u << 12) | 16u; break;        /* B5G6R5_UNORM -> R5G6B5_PU | RGB1(16) */
    default:  break;
    }
    if (srgb)
        fmt |= (1u << 20);
    return fmt;
}

/* v9.xml:610 Blend (16 bytes, align 16) */
bool MaliV9PackBlend(void *out_16b, const MaliV9BlendParams *p)
{
    if (!out_16b || !p || p->rt_index >= 8u)
        return false;
    uint8_t *b = (uint8_t *)out_16b;
    memset(b, 0, MALI_V9_BLEND_BYTES);

    /* Word 0: Load Dest[0], Enable[9], sRGB[10], RoundToFBPrecision[11], Blend Constant[31:16] */
    uint32_t w0 = (p->load_destination ? 1u : 0u) |
                  (1u << 9) |  /* Enable */
                  (p->srgb ? (1u << 10) : 0u) |
                  (1u << 11) | /* Round to FB precision */
                  ((uint32_t)p->constant_alpha << 16);

    /* Word 1: Blend Equation = RGB[11:0] | Alpha[23:12] | Color Mask[31:28]
     * Opaque equation: A=Src(2), B=Src(2), C=Zero(1) -> Src + Src*0 = Src.
     * Alpha-blend (SrcAlpha, InvSrcAlpha): A=Dest(3), B=SrcMinusDest(0), C=SrcAlpha(5). */
    uint32_t fn = p->enable
        ? ((3u << 0) | (0u << 4) | (5u << 8)) /* Dest + (Src - Dest) * SrcAlpha */
        : ((2u << 0) | (2u << 4) | (1u << 8)); /* Src + Src * 0 */
    uint32_t w1 = (fn & 0xFFFu) | ((fn & 0xFFFu) << 12) |
                  (((uint32_t)p->color_write_mask & 0xFu) << 28);

    /* Word 2..3: Internal Blend (Fixed-Function=2 or Opaque=1 or Off=3) */
    uint32_t mode = (p->color_write_mask == 0u) ? 3u : (p->enable ? 2u : 1u);
    uint32_t w2 = (mode & 0x3u) |
                  (3u << 3) | /* Num Comps = 4 (minus 1 = 3) */
                  (((uint32_t)p->rt_index & 0xFu) << 16);
    /* v9.xml:564 Internal Conversion: Memory Format[21:0] | Raw[22] | Register Format[26:24] = F32(1) */
    uint32_t w3 = (1u << 24) |
                  (p->internal_format ? (p->internal_format & 0x7FFFFFu)
                                      : ((237u << 12) | (p->srgb ? (1u << 20) : 0u)));

    PutU32(b, 0u, w0);
    PutU32(b, 1u, w1);
    PutU32(b, 2u, w2);
    PutU32(b, 3u, w3);
    return true;
}

/* v9.xml:1554 Depth/stencil (32 bytes, align 32) */
bool MaliV9PackDepthStencil(void *out_32b, const MaliV9DepthStencilParams *p)
{
    if (!out_32b || !p)
        return false;
    uint8_t *b = (uint8_t *)out_32b;
    memset(b, 0, MALI_V9_DEPTH_STENCIL_BYTES);

    const uint32_t ff = p->stencil_enable ? (uint32_t)p->front_func : (uint32_t)MALI_V9_FUNC_ALWAYS;
    const uint32_t bf = p->stencil_enable ? (uint32_t)p->back_func  : (uint32_t)MALI_V9_FUNC_ALWAYS;
    uint32_t w0 = ((uint32_t)MALI_V9_DESC_DEPTH_STENCIL & 0xFu) |
                  ((ff & 7u) << 4) |
                  (((uint32_t)p->front_sfail & 7u) << 7) |
                  (((uint32_t)p->front_dfail & 7u) << 10) |
                  (((uint32_t)p->front_dpass & 7u) << 13) |
                  ((bf & 7u) << 16) |
                  (((uint32_t)p->back_sfail & 7u) << 19) |
                  (((uint32_t)p->back_dfail & 7u) << 22) |
                  (((uint32_t)p->back_dpass & 7u) << 25) |
                  (p->stencil_enable ? (1u << 31) : 0u);

    uint32_t w1 = ((uint32_t)p->front_write_mask) |
                  ((uint32_t)p->back_write_mask << 8) |
                  ((uint32_t)p->front_value_mask << 16) |
                  ((uint32_t)p->back_value_mask << 24);

    uint32_t w2 = ((uint32_t)p->front_ref) | ((uint32_t)p->back_ref << 8);

    uint32_t dfunc = p->depth_enable ? (uint32_t)p->depth_func : (uint32_t)MALI_V9_FUNC_ALWAYS;
    /* Word 4: Depth cull enable[22]=1, Clamp [0,1][24:23]=1, Depth source FixedFunc[26:25]=2 */
    uint32_t w4 = (1u << 22) |
                  (1u << 23) |
                  (2u << 25) |
                  ((p->depth_enable && p->depth_write_enable) ? (1u << 27) : 0u) |
                  (p->depth_bias_enable ? (1u << 28) : 0u) |
                  ((dfunc & 7u) << 29);

    PutU32(b, 0u, w0);
    PutU32(b, 1u, w1);
    PutU32(b, 2u, w2);
    PutU32(b, 4u, w4);
    PutF32(b, 5u, p->depth_units);
    PutF32(b, 6u, p->depth_factor);
    PutF32(b, 7u, p->depth_bias_clamp);
    return true;
}

/* v9.xml:1244 RGB Render Target (64 bytes, align 64) */
bool MaliV9PackRenderTarget(void *out_64b, const MaliV9RenderTargetParams *p)
{
    if (!out_64b || !p)
        return false;
    if (p->write_enable && !p->base_va)
        return false;
    uint8_t *b = (uint8_t *)out_64b;
    memset(b, 0, MALI_V9_RENDER_TARGET_BYTES);

    uint32_t w0 = (((p->internal_offset >> 4) & 0xFFFu) << 4) |
                  (((uint32_t)p->internal_format & 0x3Fu) << 26);

    uint32_t w1 = (p->write_enable ? 1u : 0u) |
                  (((uint32_t)p->writeback_format & 0x1Fu) << 3) |
                  (((uint32_t)p->block_format & 0xFu) << 8) |
                  (p->srgb ? (1u << 14) : 0u) |
                  ((p->swizzle & 0xFFFu) << 16) |
                  (p->clean_tile_write ? (1u << 31) : 0u);

    PutU32(b, 0u, w0);
    PutU32(b, 1u, w1);
    /* Writeback buffer (RT Buffer) at word 8..11 */
    PutU64(b, 8u, p->base_va);
    PutU32(b, 10u, p->row_stride);
    PutU32(b, 11u, p->surface_stride);
    /* Clear color at word 12..15 */
    PutU32(b, 12u, p->clear_color[0]);
    PutU32(b, 13u, p->clear_color[1]);
    PutU32(b, 14u, p->clear_color[2]);
    PutU32(b, 15u, p->clear_color[3]);
    return true;
}

/* v9.xml: ZS CRC Extension (64 bytes, align 64) — ZS Target writeback */
bool MaliV9PackZsTarget(void *out_64b, const MaliV9ZsTargetParams *p)
{
    if (!out_64b || !p || !p->base_va)
        return false;
    uint8_t *b = (uint8_t *)out_64b;
    memset(b, 0, MALI_V9_ZS_CRC_BYTES);

    uint32_t w0 = ((uint32_t)p->write_format & 0xFu) |
                  (((uint32_t)p->block_format & 0xFu) << 4) |
                  (p->clean_tile_write ? (1u << 31) : 0u);
    PutU32(b, 0u, w0);
    PutU64(b, 8u, p->base_va);
    PutU32(b, 10u, p->row_stride);
    PutU32(b, 11u, p->surface_stride);
    /* pan_desc.c:289-290: Valhall D24S8 requires S Writeback Base == ZS Writeback Base */
    if (p->write_format == MALI_V9_ZS_D24S8)
        PutU64(b, 12u, p->base_va);
    return true;
}

/* v9.xml: Attribute (32 bytes, align 32) */
bool MaliV9PackAttribute(void *out_32b, const MaliV9AttributeParams *p)
{
    if (!out_32b || !p)
        return false;
    uint8_t *b = (uint8_t *)out_32b;
    memset(b, 0, MALI_V9_ATTRIBUTE_BYTES);

    uint8_t atype = p->attribute_type ? p->attribute_type : 1u; /* 1=1D */
    uint32_t fmt = p->pixel_format ? p->pixel_format : ((191u << 12) | 0u); /* RGBA32F default */
    uint32_t w0 = ((uint32_t)MALI_V9_DESC_ATTRIBUTE & 0xFu) |
                  (((uint32_t)atype & 0xFu) << 4) |
                  (p->offset_enable ? (1u << 8) : 0u) |
                  ((fmt & 0x3FFFFFu) << 10);
    uint32_t w1 = ((uint32_t)p->table & 0x3Fu) |
                  (((uint32_t)p->frequency & 3u) << 6);
    PutU32(b, 0u, w0);
    PutU32(b, 1u, w1);
    PutU32(b, 2u, (uint32_t)p->offset);
    PutU32(b, 3u, p->buffer_index);
    PutU32(b, 4u, p->stride);
    return true;
}

/* v9.xml: Buffer (32 bytes, align 32) */
bool MaliV9PackBuffer(void *out_32b, const MaliV9BufferParams *p)
{
    if (!out_32b || !p || !p->address || !p->size_bytes)
        return false;
    uint8_t *b = (uint8_t *)out_32b;
    memset(b, 0, MALI_V9_BUFFER_BYTES);

    uint8_t btype = p->buffer_type ? p->buffer_type : 1u; /* 1=Simple */
    uint32_t w0 = ((uint32_t)MALI_V9_DESC_BUFFER & 0xFu) |
                  (((uint32_t)btype & 0xFu) << 4);
    PutU32(b, 0u, w0);
    PutU32(b, 1u, p->size_bytes);
    PutU64(b, 2u, p->address);
    PutU32(b, 4u, p->stride);
    return true;
}

/* v9.xml: Resource (16 bytes, align 64 for table base) — panvk_vX_cmd_desc_state.c:303 */
bool MaliV9PackResource(void *out_16b, const MaliV9ResourceParams *p)
{
    if (!out_16b || !p)
        return false;
    uint8_t *b = (uint8_t *)out_16b;
    memset(b, 0, MALI_V9_RESOURCE_BYTES);

    const uint64_t addr56 = p->address & 0x00FFFFFFFFFFFFFFull;
    const uint32_t w0 = (uint32_t)(addr56 & 0xFFFFFFFFull);
    const uint32_t w1 = (uint32_t)((addr56 >> 32) & 0x00FFFFFFull) |
                        (p->contains_descriptors ? (1u << 24) : 0u);
    PutU32(b, 0u, w0);
    PutU32(b, 1u, w1);
    PutU64(b, 2u, p->size_bytes);
    return true;
}

/* v9.xml:1109, 1432 Framebuffer Parameters (64B) + Padding (64B) = 128 bytes */
bool MaliV9PackFramebuffer(void *out_128b, const MaliV9FramebufferParams *p)
{
    if (!out_128b || !p || !p->width || !p->height || !p->rt_count || p->rt_count > 8u)
        return false;
    uint8_t *b = (uint8_t *)out_128b;
    memset(b, 0, MALI_V9_FRAMEBUFFER_BYTES);

    uint32_t samples = p->sample_count ? p->sample_count : 1u;
    /* Effective Tile Size is PIXEL COUNT per tile (16x16 = 256 -> log2(256) = 8, pan_desc.c:1508). */
    uint32_t tile_dim = p->tile_size ? p->tile_size : 16u;
    uint32_t tile_pixels = (tile_dim <= 32u) ? (tile_dim * tile_dim) : tile_dim;
    /* Clamp tile buffer allocation to Mali-G57 hardware budget (<= 4096 bytes, 1 KiB aligned). */
    uint32_t cb_alloc = p->color_buf_alloc ? p->color_buf_alloc : 1024u;
    if (cb_alloc > 4096u) cb_alloc = 4096u;
    cb_alloc = (cb_alloc + 1023u) & ~1023u;
    uint16_t max_x = p->bound_max_x ? p->bound_max_x : (uint16_t)(p->width - 1u);
    uint16_t max_y = p->bound_max_y ? p->bound_max_y : (uint16_t)(p->height - 1u);

    PutU64(b, 4u, p->sample_locations_va);
    PutU32(b, 8u, (uint32_t)(p->width - 1u) | ((uint32_t)(p->height - 1u) << 16));
    PutU32(b, 9u, (uint32_t)p->bound_min_x | ((uint32_t)p->bound_min_y << 16));
    PutU32(b, 10u, (uint32_t)max_x | ((uint32_t)max_y << 16));

    uint32_t sample_pattern = (samples >= 4u) ? 2u : 0u; /* 0=Single, 2=Rotated 4x */
    /* Tie-Break Rule = MINUS_180_IN_0_OUT (2), verified against pan_desc.c:824. */
    uint32_t w11 = (Log2Pow2(samples) & 7u) |
                   ((sample_pattern & 7u) << 3) |
                   (2u << 6) | /* Tie-Break Rule = MINUS_180_IN_0_OUT */
                   ((Log2Pow2(tile_pixels) & 0xFu) << 9) |
                   (1u << 14) | /* First provoking vertex (matches Tiler Context) */
                   (1u << 15) | /* Point sprite coord origin max Y */
                   (((uint32_t)(p->rt_count - 1u) & 0xFu) << 19) |
                   (((cb_alloc >> 10) & 0xFFu) << 24);
    PutU32(b, 11u, w11);

    uint32_t w12 = ((uint32_t)p->s_clear) |
                   (p->s_write_enable ? (1u << 8) : 0u) |
                   (1u << 16) | /* Z Internal Format = D24 (1, pan_desc.c:1518 default) */
                   (p->z_write_enable ? (1u << 18) : 0u) |
                   (p->has_zs_crc ? (1u << 21) : 0u);
    PutU32(b, 12u, w12);
    PutF32(b, 13u, p->z_clear);
    PutU64(b, 14u, p->tiler_ctx_va);
    return true;
}

/* v9.xml:1437 Framebuffer pointer encoding for Fragment Job Payload word 2..3 */
uint64_t MaliV9MakeFramebufferPointer(uint64_t fb_desc_va, uint8_t rt_count, bool has_zs_crc)
{
    if (!fb_desc_va || (fb_desc_va & 0x3Full) != 0ull)
        return 0ull;
    uint32_t rt_m1 = (rt_count > 0u) ? ((uint32_t)(rt_count - 1u) & 0xFu) : 0u;
    return (fb_desc_va & ~0x3Full) |
           ((uint64_t)rt_m1 << 2) |
           (has_zs_crc ? 2ull : 0ull) |
           1ull; /* Type = 1 (MFBD) */
}

/* v9.xml:663 Sampler (32 bytes, align 32) */
bool MaliV9PackSampler(void *out_32b, const MaliV9SamplerParams *p)
{
    if (!out_32b || !p)
        return false;
    uint8_t *b = (uint8_t *)out_32b;
    memset(b, 0, MALI_V9_SAMPLER_BYTES);

    uint8_t ws = p->wrap_s ? p->wrap_s : 9u; /* Clamp to Edge */
    uint8_t wt = p->wrap_t ? p->wrap_t : 9u;
    uint8_t wr = p->wrap_r ? p->wrap_r : 9u;
    uint8_t aniso = p->max_anisotropy ? p->max_anisotropy : 1u;

    uint32_t w0 = ((uint32_t)MALI_V9_DESC_SAMPLER & 0xFu) |
                  (((uint32_t)wr & 0xFu) << 8) |
                  (((uint32_t)wt & 0xFu) << 12) |
                  (((uint32_t)ws & 0xFu) << 16) |
                  (1u << 21) | /* Round to nearest even */
                  (1u << 23) | /* Seamless cube map */
                  (p->normalized_coords ? (1u << 25) : 0u) |
                  (1u << 26) | /* Clamp integer array indices */
                  (p->minify_nearest ? (1u << 27) : 0u) |
                  (p->magnify_nearest ? (1u << 28) : 0u) |
                  (((uint32_t)p->mipmap_mode & 3u) << 30);

    uint32_t w1 = (((uint32_t)p->compare_func & 7u) << 13) |
                  ((0x0FFFu) << 16); /* Max LOD */

    uint32_t w2 = (((uint32_t)(aniso - 1u) & 0x1Fu) << 16) |
                  ((aniso > 1u ? 3u : 0u) << 24); /* Anisotropic vs Isotropic */

    PutU32(b, 0u, w0);
    PutU32(b, 1u, w1);
    PutU32(b, 2u, w2);
    PutF32(b, 4u, p->border_color[0]);
    PutF32(b, 5u, p->border_color[1]);
    PutF32(b, 6u, p->border_color[2]);
    PutF32(b, 7u, p->border_color[3]);
    return true;
}

/* v9.xml:800 Texture (32 bytes, align 32) */
bool MaliV9PackTexture(void *out_32b, const MaliV9TextureParams *p)
{
    if (!out_32b || !p || !p->width || !p->height || !p->plane_va)
        return false;
    uint8_t *b = (uint8_t *)out_32b;
    memset(b, 0, MALI_V9_TEXTURE_BYTES);

    uint8_t mips = p->mip_levels ? p->mip_levels : 1u;
    uint8_t samples = p->sample_count ? p->sample_count : 1u;
    uint16_t arr = p->array_size ? p->array_size : 1u;
    uint16_t dep = p->depth ? p->depth : 1u;

    uint32_t w0 = ((uint32_t)MALI_V9_DESC_TEXTURE & 0xFu) |
                  (((uint32_t)p->dimension & 7u) << 4) |
                  (p->normalize_coords ? (1u << 9) : 0u) |
                  ((p->pixel_format & 0x3FFFFFu) << 10);
    uint32_t w1 = (uint32_t)(p->width - 1u) | ((uint32_t)(p->height - 1u) << 16);
    uint32_t w2 = (p->swizzle & 0xFFFu) |
                  (((uint32_t)(mips - 1u) & 0x1Fu) << 16);
    uint32_t w3 = ((Log2Pow2(samples) & 7u) << 13) |
                  (((uint32_t)(mips - 1u) << 8) << 16);

    PutU32(b, 0u, w0);
    PutU32(b, 1u, w1);
    PutU32(b, 2u, w2);
    PutU32(b, 3u, w3);
    PutU64(b, 4u, p->plane_va);
    PutU32(b, 6u, (uint32_t)(arr - 1u));
    PutU32(b, 7u, (uint32_t)(dep - 1u));
    return true;
}

/* v9.xml:831 Generic Plane (32 bytes, align 32) */
bool MaliV9PackGenericPlane(void *out_32b, const MaliV9GenericPlaneParams *p)
{
    if (!out_32b || !p || !p->base_va || !p->size_bytes)
        return false;
    uint8_t *b = (uint8_t *)out_32b;
    memset(b, 0, MALI_V9_PLANE_BYTES);

    uint32_t w0 = ((uint32_t)MALI_V9_DESC_PLANE & 0xFu) |
                  (1u << 4) | /* Plane Type = Generic (1) */
                  (((uint32_t)p->clump_ordering & 0xFu) << 8) |
                  (((uint32_t)p->clump_format & 0xFFu) << 24);
    PutU32(b, 0u, w0);
    PutU32(b, 1u, p->size_bytes);
    PutU64(b, 2u, p->base_va);
    PutU32(b, 4u, p->row_stride);
    PutU32(b, 6u, p->slice_stride);
    return true;
}

/* v9.xml:1372 Tiler Heap (32 bytes, align 32) */
bool MaliV9PackTilerHeap(void *out_32b, const MaliV9TilerHeapParams *p)
{
    if (!out_32b || !p || !p->base_va || p->size_bytes < 4096u || (p->size_bytes & 4095u) != 0u)
        return false;
    uint8_t *b = (uint8_t *)out_32b;
    memset(b, 0, MALI_V9_TILER_HEAP_BYTES);

    uint32_t w0 = ((uint32_t)MALI_V9_DESC_BUFFER & 0xFu) |
                  (2u << 4) | /* Buffer Type = Tiler heap (2) */
                  (((uint32_t)p->chunk_size_code & 3u) << 8);
    PutU32(b, 0u, w0);
    PutU32(b, 1u, p->size_bytes);
    PutU64(b, 2u, p->base_va);
    PutU64(b, 4u, p->bottom_va ? p->bottom_va : p->base_va);
    PutU64(b, 6u, p->top_va ? p->top_va : (p->base_va + p->size_bytes));
    return true;
}

/* v9.xml:1413 Tiler Context (192 bytes, align 64) */
bool MaliV9PackTilerContext(void *out_192b, const MaliV9TilerContextParams *p)
{
    if (!out_192b || !p || !p->fb_width || !p->fb_height)
        return false;
    uint8_t *b = (uint8_t *)out_192b;
    memset(b, 0, MALI_V9_TILER_CONTEXT_BYTES);

    uint16_t hmask = p->hierarchy_mask ? p->hierarchy_mask : 0x00FFu;
    uint8_t layers = p->layer_count ? p->layer_count : 1u;

    PutU64(b, 0u, p->polygon_list_va);
    PutU32(b, 2u, ((uint32_t)hmask & 0x1FFFu) |
                  (p->first_provoking_vertex ? (1u << 18) : 0u));
    PutU32(b, 3u, (uint32_t)(p->fb_width - 1u) | ((uint32_t)(p->fb_height - 1u) << 16));
    PutU32(b, 4u, (uint32_t)(layers - 1u) & 0xFFu);
    PutU64(b, 6u, p->heap_desc_va);
    return true;
}

/* v9.xml:1515 Shader Environment (64 bytes, align 64) */
bool MaliV9PackShaderEnv(void *out_64b, const MaliV9ShaderEnvParams *p)
{
    if (!out_64b || !p)
        return false;
    uint8_t *b = (uint8_t *)out_64b;
    memset(b, 0, MALI_V9_SHADER_ENV_BYTES);

    PutU32(b, 0u, p->attribute_offset);
    PutU32(b, 1u, (uint32_t)p->fau_count);
    PutU64(b, 8u, p->resources_va);
    PutU64(b, 10u, p->shader_program_va);
    PutU64(b, 12u, p->thread_storage_va);
    PutU64(b, 14u, p->fau_va);
    return true;
}

/* v9.xml:1620 Draw Call Descriptor (128 bytes, align 64) */
bool MaliV9PackDrawDcd(void *out_128b, const MaliV9DrawDcdParams *p)
{
    if (!out_128b || !p)
        return false;
    uint8_t *b = (uint8_t *)out_128b;
    memset(b, 0, MALI_V9_DRAW_DCD_BYTES);

    /* Word 0: DCD Flags 0 */
    uint32_t f0 = (1u << 0) | /* Allow forward pixel to kill */
                  (1u << 1) | /* Allow forward pixel to be killed */
                  (1u << 6) | /* Allow primitive reorder */
                  (p->front_face_ccw ? (1u << 16) : 0u) |
                  (p->cull_front ? (1u << 17) : 0u) |
                  (p->cull_back ? (1u << 18) : 0u) |
                  (p->multisample_enable ? (1u << 19) : 0u) |
                  (p->alpha_to_coverage ? (1u << 22) : 0u);
    /* Word 1: DCD Flags 1 */
    uint32_t f1 = ((uint32_t)p->sample_mask) | (((uint32_t)p->rt_mask) << 16);

    PutU32(b, 0u, f0);
    PutU32(b, 1u, f1);

    /* Words 2..4: Vertex Array — v9.xml:1389-1398 & pan_jm.c:555:
     * Valhall IDVS Malloc Vertex Job MUST set Packet=1 and leave Pointer/Strides 0
     * (written by hardware in packet mode). */
    PutU64(b, 2u, 1ull);
    PutU32(b, 4u, 0u);

    /* Words 6..7: Min Z / Max Z */
    PutF32(b, 6u, p->min_z);
    PutF32(b, 7u, p->max_z);

    /* Words 10..11: Depth/stencil VA */
    PutU64(b, 10u, p->depth_stencil_va);

    /* Words 12..13: Blend count[3:0] | Blend VA[63:4] */
    uint64_t blend_field = (p->blend_array_va & ~0xFull) | ((uint64_t)(p->blend_count & 0xFu));
    PutU64(b, 12u, blend_field);

    /* Words 14..15: Occlusion query VA */
    PutU64(b, 14u, p->occlusion_va);

    /* Words 16..31 (offset +64): Fragment Shader Environment */
    return MaliV9PackShaderEnv(b + 64u, &p->fragment_env);
}

/* v9.xml:958 Local Storage (32 bytes, align 64).
 * Matches pan_desc.c:1001-1017 & PresentCopyJob.c:143:
 *   - tls_size_log2 == 0: word 0 = 0, word 1 = 31 (No Workgroup Mem), words 2..3 = 0.
 *   - tls_size_log2 > 0 : 4 KiB aligned TLS base packed as (va >> 8) with AddressMode=PACKED(1). */
bool MaliV9PackLocalStorage(void *out_32b, uint64_t tls_base_va, uint32_t tls_size_log2)
{
    if (!out_32b)
        return false;
    uint8_t *b = (uint8_t *)out_32b;
    memset(b, 0, MALI_V9_LOCAL_STORAGE_BYTES);

    PutU32(b, 0u, tls_size_log2 & 0x1Fu);
    PutU32(b, 1u, 31u); /* WLS Instances = No Workgroup Mem (log2(0x80000000)=31) */
    if (tls_size_log2 > 0u && tls_base_va != 0ull) {
        if ((tls_base_va & 4095ull) != 0ull)
            return false;
        const uint64_t packed_ptr = (tls_base_va >> 8) & 0x0000FFFFFFFFFFFFull;
        PutU32(b, 2u, (uint32_t)(packed_ptr & 0xFFFFFFFFull));
        PutU32(b, 3u, (uint32_t)(packed_ptr >> 32) | (1u << 28)); /* Address Mode = PACKED (1) */
    }
    return true;
}

/* --- D3D -> Valhall v9 mapping helpers --- */

MaliV9DrawMode MaliV9DrawModeFromD3DTopology(uint32_t d3d_topology)
{
    switch (d3d_topology) {
    case 1u:  return MALI_V9_DRAW_POINTS;             /* POINTLIST */
    case 2u:  return MALI_V9_DRAW_LINES;              /* LINELIST */
    case 3u:  return MALI_V9_DRAW_LINE_STRIP;         /* LINESTRIP */
    case 4u:  return MALI_V9_DRAW_TRIANGLES;          /* TRIANGLELIST */
    case 5u:  return MALI_V9_DRAW_TRIANGLE_STRIP;     /* TRIANGLESTRIP */
    case 10u: return MALI_V9_DRAW_LINES_ADJ;          /* LINELIST_ADJ */
    case 11u: return MALI_V9_DRAW_LINE_STRIP_ADJ;     /* LINESTRIP_ADJ */
    case 12u: return MALI_V9_DRAW_TRIANGLES_ADJ;      /* TRIANGLELIST_ADJ */
    case 13u: return MALI_V9_DRAW_TRIANGLE_STRIP_ADJ; /* TRIANGLESTRIP_ADJ */
    default:  return MALI_V9_DRAW_TRIANGLES;
    }
}

MaliV9Func MaliV9FuncFromD3DCompare(uint32_t d3d_cmp)
{
    switch (d3d_cmp) {
    case 1u: return MALI_V9_FUNC_NEVER;
    case 2u: return MALI_V9_FUNC_LESS;
    case 3u: return MALI_V9_FUNC_EQUAL;
    case 4u: return MALI_V9_FUNC_LEQUAL;
    case 5u: return MALI_V9_FUNC_GREATER;
    case 6u: return MALI_V9_FUNC_NOTEQUAL;
    case 7u: return MALI_V9_FUNC_GEQUAL;
    case 8u: return MALI_V9_FUNC_ALWAYS;
    default: return MALI_V9_FUNC_LESS;
    }
}

MaliV9StencilOp MaliV9StencilOpFromD3D(uint32_t d3d_op)
{
    switch (d3d_op) {
    case 1u: return MALI_V9_STENCIL_KEEP;
    case 2u: return MALI_V9_STENCIL_ZERO;
    case 3u: return MALI_V9_STENCIL_REPLACE;
    case 4u: return MALI_V9_STENCIL_INCR_SAT;
    case 5u: return MALI_V9_STENCIL_DECR_SAT;
    case 6u: return MALI_V9_STENCIL_INVERT;
    case 7u: return MALI_V9_STENCIL_INCR_WRAP;
    case 8u: return MALI_V9_STENCIL_DECR_WRAP;
    default: return MALI_V9_STENCIL_KEEP;
    }
}

bool MaliV9RenderTargetFmtFromDxgi(uint32_t dxgi_format,
                                   MaliV9InternalColorFmt *out_ifmt,
                                   MaliV9WritebackFmt *out_wbfmt,
                                   uint32_t *out_swizzle,
                                   bool *out_srgb)
{
    MaliV9InternalColorFmt ifmt = MALI_V9_IFMT_R8G8B8A8;
    MaliV9WritebackFmt wbfmt = MALI_V9_WBFMT_R8G8B8A8;
    uint32_t swz = MALI_V9_SWIZZLE_RGBA;
    bool srgb = false;

    switch (dxgi_format) {
    case 87u: /* B8G8R8A8_UNORM */
    case 88u: /* B8G8R8X8_UNORM */
        swz = MALI_V9_SWIZZLE_BGRA;
        break;
    case 91u: /* B8G8R8A8_UNORM_SRGB */
    case 93u: /* B8G8R8X8_UNORM_SRGB */
        swz = MALI_V9_SWIZZLE_BGRA;
        srgb = true;
        break;
    case 28u: /* R8G8B8A8_UNORM */
        break;
    case 29u: /* R8G8B8A8_UNORM_SRGB */
        srgb = true;
        break;
    case 24u: /* R10G10B10A2_UNORM */
        ifmt = MALI_V9_IFMT_R10G10B10A2;
        wbfmt = MALI_V9_WBFMT_R10G10B10A2;
        break;
    case 10u: /* R16G16B16A16_FLOAT */
        ifmt = MALI_V9_IFMT_RGBA16F;
        wbfmt = MALI_V9_WBFMT_RGBA16F;
        break;
    case 2u:  /* R32G32B32A32_FLOAT */
        ifmt = MALI_V9_IFMT_RAW128;
        wbfmt = MALI_V9_WBFMT_RAW128;
        break;
    case 41u: /* R32_FLOAT */
    case 42u: /* R32_UINT */
    case 43u: /* R32_SINT */
        ifmt = MALI_V9_IFMT_RAW32;
        wbfmt = MALI_V9_WBFMT_RAW32;
        break;
    case 61u: /* R8_UNORM */
        wbfmt = MALI_V9_WBFMT_R8;
        break;
    case 85u: /* B5G6R5_UNORM */
        ifmt = MALI_V9_IFMT_R5G6B5A0;
        wbfmt = MALI_V9_WBFMT_R5G6B5;
        swz = MALI_V9_SWIZZLE_BGRA;
        break;
    default:
        /* Fallback to linear R8G8B8A8 for unknown experimental formats. */
        break;
    }

    if (out_ifmt)    *out_ifmt = ifmt;
    if (out_wbfmt)   *out_wbfmt = wbfmt;
    if (out_swizzle) *out_swizzle = swz;
    if (out_srgb)    *out_srgb = srgb;
    return true;
}

MaliV9ZsFormat MaliV9ZsFmtFromDxgi(uint32_t dxgi_format)
{
    switch (dxgi_format) {
    case 55u: return MALI_V9_ZS_D16;   /* DXGI_FORMAT_D16_UNORM */
    case 45u: return MALI_V9_ZS_D24S8; /* DXGI_FORMAT_D24_UNORM_S8_UINT */
    case 40u:
    case 20u: return MALI_V9_ZS_D32;   /* DXGI_FORMAT_D32_FLOAT / D32_FLOAT_S8X24_UINT */
    default:  return MALI_V9_ZS_D24S8;
    }
}

/* 2304-byte (0x900) aligned Valhall v9 Full Graphics IDVS Draw Bundle (v9.xml exact):
 *   +0x000 (384B): Malloc Vertex Job (Type=11, align 128; Indexed + Varying + Scissor)
 *   +0x180 (128B): Fragment Job (Type=9, align 128)
 *   +0x200 (128B): Framebuffer Parameters (64B) + Padding (64B)
 *   +0x280 (up to 576B): optional ZS_CRC_EXT (64B) immediately followed by RT0..RT7 (64B each)
 *   +0x4C0 ( 64B): Sample Locations table (1x MSAA centered 0.5,0.5 -> 0x88)
 *   +0x500 ( 32B): Depth/Stencil Descriptor (align 32)
 *   +0x540 ( 32B): Local Storage TLS (align 64 per v9.xml:958)
 *   +0x560 ( 32B): Tiler Heap Descriptor -> dedicated 256 KiB Tiler Heap BO
 *   +0x580 (128B): Blend[0..7] Descriptor Array (up to 8 x 16B, align 64)
 *   +0x600 (192B): Tiler Context Descriptor -> dedicated 64 KiB Polygon List BO (align 64)
 *   +0x6C0 ( 64B): VS Resource Table (Resource[0] -> VS Descriptor Table at +0x740)
 *   +0x700 ( 64B): PS Resource Table (Resource[0] -> PS Descriptor Table at +0x7C0)
 *   +0x740 (128B): VS Descriptor Table (VB0 Buffer + Position/TexCoord Attributes)
 *   +0x7C0 (128B): PS Descriptor Table (SRV0 Generic Plane + Texture + Sampler0) */
bool MaliV9BuildDrawBundle(void *slice_cpu_2304b, uint64_t slice_gpu_va,
                           const MaliV9DrawBundleArgs *args,
                           uint64_t *out_tiler_jc_va,
                           uint64_t *out_frag_jc_va)
{
    if (!slice_cpu_2304b || !slice_gpu_va || (slice_gpu_va & 0x7Full) != 0ull ||
        !args || !args->vertex_count || !args->instance_count) {
        return false;
    }

    uint8_t *base = (uint8_t *)slice_cpu_2304b;
    memset(base, 0, MALI_V9_DRAW_BUNDLE_BYTES);

    const uint16_t w = args->rt_width ? args->rt_width : 64u;
    const uint16_t h = args->rt_height ? args->rt_height : 64u;
    uint8_t rt_count = args->rt_count ? args->rt_count : 1u;
    if (rt_count > 8u) rt_count = 8u;
    const bool has_zs = (args->zs_base_va != 0ull);

    const uint64_t fb_va       = slice_gpu_va + 0x200ull;
    const uint64_t samp_va     = slice_gpu_va + 0x4C0ull;
    const uint64_t ds_va       = slice_gpu_va + 0x500ull;
    const uint64_t tls_va      = slice_gpu_va + 0x540ull;
    const uint64_t thp_va      = slice_gpu_va + 0x560ull;
    const uint64_t bl_va       = slice_gpu_va + 0x580ull;
    const uint64_t tctx_va     = slice_gpu_va + 0x600ull;
    const uint64_t vs_restab   = slice_gpu_va + 0x6C0ull;
    const uint64_t ps_restab   = slice_gpu_va + 0x700ull;
    const uint64_t vs_desctab  = slice_gpu_va + 0x740ull;
    const uint64_t ps_desctab  = slice_gpu_va + 0x7C0ull;

    /* Fallback 64-byte single-sampled position (0.5,0.5 = 128,128 in 8:8 fixed point);
     * preferred 256-byte full mali_sample_positions LUT lives at args->polygon_list_bo_va. */
    PutU32(base + 0x4C0u, 0u, 0x00800080u);
    const uint64_t sample_lut_va = args->polygon_list_bo_va ? args->polygon_list_bo_va : samp_va;

    /* 1. Local Storage + Tiler Heap + Tiler Context (pan_jm.c:415-442: polygon_list=0 on Valhall v9) */
    MaliV9PackLocalStorage(base + 0x540u, 0ull, 0u);

    MaliV9TilerHeapParams thp = {0};
    thp.size_bytes = args->tiler_heap_bo_bytes ? args->tiler_heap_bo_bytes : (256u * 1024u);
    thp.base_va    = args->tiler_heap_bo_va ? args->tiler_heap_bo_va : slice_gpu_va;
    MaliV9PackTilerHeap(base + 0x560u, &thp);

    /* Exact pan_select_tiler_hierarchy_mask(w, h, max_levels=8) from pan_util.h:83-98 */
    const uint32_t max_wh = (w > h) ? (uint32_t)w : (uint32_t)h;
    const uint32_t tiles_max = (max_wh + 15u) / 16u;
    uint32_t last_bit = 0u;
    for (uint32_t t = tiles_max; t > 0u; t >>= 1) last_bit++;
    uint32_t hmask = 0x00FFu;
    if (last_bit > 8u) hmask <<= (last_bit - 8u);

    MaliV9TilerContextParams tcp = {0};
    tcp.polygon_list_va        = 0ull; /* Dynamically allocated from Tiler Heap by Valhall HW */
    tcp.heap_desc_va           = thp_va;
    tcp.fb_width               = w;
    tcp.fb_height              = h;
    tcp.hierarchy_mask         = (uint16_t)(hmask & 0x1FFFu);
    tcp.layer_count            = 1u;
    tcp.first_provoking_vertex = true;
    MaliV9PackTilerContext(base + 0x600u, &tcp);

    /* 2. Compute exact Mali-G57 tile size & color buffer allocation (<= 4096 B, pan_desc.c:382-400) */
    uint32_t rt_bpp[8] = {0};
    uint32_t total_bpp = 0u;
    for (uint8_t i = 0u; i < rt_count; ++i) {
        const uint32_t r_fmt = (i == 0u) ? args->rt_dxgi_format : args->extra_rt_dxgi_format[i - 1u];
        uint32_t bpp = 4u;
        if (r_fmt == 10u) bpp = 8u;       /* RGBA16F */
        else if (r_fmt == 2u) bpp = 16u;  /* RGBA32F */
        rt_bpp[i] = bpp;
        total_bpp += bpp;
    }
    if (total_bpp == 0u) total_bpp = 4u;
    uint32_t bpp_pow2 = 1u;
    while (bpp_pow2 < total_bpp) bpp_pow2 <<= 1;
    uint32_t tile_pixels = 4096u / bpp_pow2;
    if (tile_pixels > 256u) tile_pixels = 256u;
    if (tile_pixels < 16u)  tile_pixels = 16u;
    uint32_t cbuf_alloc = (total_bpp * tile_pixels + 1023u) & ~1023u;
    if (cbuf_alloc > 4096u) cbuf_alloc = 4096u;
    if (cbuf_alloc < 1024u) cbuf_alloc = 1024u;

    /* Framebuffer (128B) + optional ZS_CRC_EXT (64B) + contiguous RT0..RT7 (64B each) */
    MaliV9FramebufferParams fbp = {0};
    fbp.width               = w;
    fbp.height              = h;
    fbp.rt_count            = rt_count;
    fbp.sample_count        = 1u;
    fbp.tile_size           = tile_pixels; /* pixel count (256=16x16, 128=16x8, ...) */
    fbp.color_buf_alloc     = cbuf_alloc;
    fbp.has_zs_crc          = has_zs;
    fbp.z_write_enable      = has_zs;
    fbp.z_clear             = 1.0f;
    fbp.tiler_ctx_va        = tctx_va;
    fbp.sample_locations_va = sample_lut_va;
    MaliV9PackFramebuffer(base + 0x200u, &fbp);

    uint32_t rt_offset = 0x280u;
    if (has_zs) {
        MaliV9ZsTargetParams zsp = {0};
        zsp.write_format     = MaliV9ZsFmtFromDxgi(args->zs_dxgi_format);
        zsp.block_format     = MALI_V9_BLOCK_LINEAR;
        zsp.clean_tile_write = true;
        zsp.base_va          = args->zs_base_va;
        zsp.row_stride       = args->zs_row_stride ? args->zs_row_stride : ((uint32_t)w * 4u);
        MaliV9PackZsTarget(base + rt_offset, &zsp);
        rt_offset += MALI_V9_ZS_CRC_BYTES;
    }

    uint8_t rt_mask = 0u;
    uint32_t cbuf_cursor = 0u;
    for (uint8_t i = 0u; i < rt_count; ++i) {
        const uint64_t r_va  = (i == 0u) ? args->rt_base_va     : args->extra_rt_base_va[i - 1u];
        const uint32_t r_fmt = (i == 0u) ? args->rt_dxgi_format : args->extra_rt_dxgi_format[i - 1u];
        const uint32_t r_str = (i == 0u) ? args->rt_row_stride  : args->extra_rt_row_stride[i - 1u];

        MaliV9InternalColorFmt ifmt = MALI_V9_IFMT_R8G8B8A8;
        MaliV9WritebackFmt wbfmt = MALI_V9_WBFMT_R8G8B8A8;
        uint32_t swz = MALI_V9_SWIZZLE_BGRA;
        bool srgb = false;
        MaliV9RenderTargetFmtFromDxgi(r_fmt ? r_fmt : 87u, &ifmt, &wbfmt, &swz, &srgb);

        MaliV9RenderTargetParams rtp = {0};
        rtp.internal_offset  = cbuf_cursor;
        rtp.internal_format  = ifmt;
        rtp.writeback_format = wbfmt;
        rtp.block_format     = MALI_V9_BLOCK_LINEAR;
        rtp.swizzle          = swz;
        rtp.srgb             = srgb;
        rtp.write_enable     = (r_va != 0ull);
        rtp.clean_tile_write = args->rt_clear_enable;
        rtp.base_va          = r_va;
        rtp.row_stride       = r_str ? r_str : ((uint32_t)w * 4u);
        if (i == 0u && args->rt_clear_enable) {
            rtp.clear_color[0] = args->rt_clear_color[0];
            rtp.clear_color[1] = args->rt_clear_color[1];
            rtp.clear_color[2] = args->rt_clear_color[2];
            rtp.clear_color[3] = args->rt_clear_color[3];
        }
        MaliV9PackRenderTarget(base + rt_offset + (uint32_t)i * MALI_V9_RENDER_TARGET_BYTES, &rtp);
        cbuf_cursor += rt_bpp[i] * tile_pixels;

        MaliV9BlendParams bp = {0};
        bp.rt_index         = i;
        bp.color_write_mask = args->color_write_mask ? args->color_write_mask : 0xFu;
        bp.enable           = args->blend_enable;
        bp.srgb             = srgb;
        bp.internal_format  = MaliV9BlendConvFmtFromDxgi(r_fmt ? r_fmt : 87u, srgb);
        MaliV9PackBlend(base + 0x580u + (uint32_t)i * MALI_V9_BLEND_BYTES, &bp);
        rt_mask |= (uint8_t)(1u << i);
    }

    /* 3. Depth/Stencil + VS/PS Valhall v9 Resource & Descriptor Tables */
    MaliV9DepthStencilParams dsp = {0};
    dsp.depth_enable       = args->depth_enable;
    dsp.depth_write_enable = args->depth_write_enable;
    dsp.depth_func         = MaliV9FuncFromD3DCompare(args->d3d_depth_func);
    MaliV9PackDepthStencil(base + 0x500u, &dsp);

    /* Always provide a valid VS Resource Table (table 0: Buffer[0] + Attribute[1]).
     * When vb0_va == 0, bind the zeroed 64-byte dummy buffer at slice+0x780 so VS LD_ATTR_IMM
     * safely loads (0,0,0,0) instead of faulting on VB-less calls.
     * Per panvk_vX_cmd_desc_state.c:317, ShaderEnvironment.Resources encodes (table_va | res_count)! */
    const uint64_t zero_pad_va = slice_gpu_va + 0x780ull;
    const uint32_t vstride = (args->vb0_va != 0ull) ? (args->vb0_stride ? args->vb0_stride : 16u) : 0u;
    const uint32_t vsize   = (args->vb0_va != 0ull)
                                 ? (args->vb0_size_bytes ? args->vb0_size_bytes : (args->vertex_count * vstride))
                                 : 64u;
    MaliV9BufferParams vbp = {0};
    vbp.buffer_type = 1u; /* Simple */
    vbp.size_bytes  = vsize ? vsize : 64u;
    vbp.address     = args->vb0_va ? args->vb0_va : zero_pad_va;
    vbp.stride      = 0u; /* Simple buffer leaves word 4 zero (v9.xml:496) */
    MaliV9PackBuffer(base + 0x740u, &vbp);

    MaliV9AttributeParams ap = {0};
    ap.attribute_type = 1u; /* 1D */
    ap.offset_enable  = true; /* Required on Valhall v9 (pan_cmdstream.c:3624) */
    ap.pixel_format   = (191u << 12); /* MALI_RGBA32F | RGBA(0) */
    ap.table          = 0u;
    ap.frequency      = 0u; /* Vertex */
    ap.offset         = 0;
    ap.buffer_index   = 0u;
    ap.stride         = vstride;
    MaliV9PackAttribute(base + 0x760u, &ap);

    MaliV9ResourceParams vs_rp = {0};
    vs_rp.address              = vs_desctab;
    vs_rp.contains_descriptors = true;
    vs_rp.size_bytes           = 64u; /* 2 x 32B descriptors: Buffer[0], Attribute[1] */
    MaliV9PackResource(base + 0x6C0u, &vs_rp);
    const uint64_t vs_res_ptr = vs_restab | 1ull;

    uint64_t ps_res_ptr = 0ull;
    if (args->srv0_base_va != 0ull) {
        const uint16_t tw = args->srv0_width ? args->srv0_width : w;
        const uint16_t th = args->srv0_height ? args->srv0_height : h;
        const uint32_t tstr = args->srv0_row_stride ? args->srv0_row_stride : ((uint32_t)tw * 4u);

        MaliV9GenericPlaneParams pp = {0};
        pp.clump_ordering = 2u; /* Linear */
        pp.clump_format   = 2u; /* RAW32 */
        pp.size_bytes     = tstr * (uint32_t)th;
        pp.base_va        = args->srv0_base_va;
        pp.row_stride     = tstr;
        MaliV9PackGenericPlane(base + 0x7C0u, &pp);

        MaliV9TextureParams tp = {0};
        tp.dimension        = 2u; /* 2D */
        tp.pixel_format     = (187u << 12); /* MALI_RGBA8_UNORM */
        tp.width            = tw;
        tp.height           = th;
        tp.mip_levels       = 1u;
        tp.sample_count     = 1u;
        tp.swizzle          = (args->srv0_dxgi_format == 87u || args->srv0_dxgi_format == 91u)
                                  ? MALI_V9_SWIZZLE_BGRA : MALI_V9_SWIZZLE_RGBA;
        tp.plane_va         = ps_desctab; /* Generic Plane at +0x7C0 */
        tp.normalize_coords = true;
        MaliV9PackTexture(base + 0x7E0u, &tp);

        MaliV9SamplerParams sp = {0};
        sp.wrap_s            = 9u; /* Clamp to Edge */
        sp.wrap_t            = 9u;
        sp.wrap_r            = 9u;
        sp.minify_nearest    = args->sampler0_nearest;
        sp.magnify_nearest   = args->sampler0_nearest;
        sp.normalized_coords = true;
        MaliV9PackSampler(base + 0x800u, &sp);

        MaliV9ResourceParams rp = {0};
        rp.address              = ps_desctab;
        rp.contains_descriptors = true;
        rp.size_bytes           = 96u; /* Plane + Texture + Sampler */
        MaliV9PackResource(base + 0x700u, &rp);
        ps_res_ptr = ps_restab | 1ull;
    }

    /* 4. Draw Call Descriptor (DCD) + VS Position / Optional Secondary Varying ShaderEnv */
    const bool has_varying = (args->varying_spd_va != 0ull);
    const uint16_t attrib_stride = has_varying ? (args->varying_stride ? args->varying_stride : 16u) : 0u;
    const uint16_t pkt_stride = (uint16_t)(16u + attrib_stride);
    const uint64_t eff_ps_fau = args->ps_fau_va ? args->ps_fau_va : (args->fau_va ? args->fau_va : zero_pad_va);
    const uint64_t eff_vs_fau = args->fau_va ? args->fau_va : zero_pad_va;

    uint8_t dcd_tmp[MALI_V9_DRAW_DCD_BYTES];
    MaliV9DrawDcdParams dcd = {0};
    dcd.front_face_ccw                 = args->front_ccw;
    dcd.cull_front                     = args->cull_front;
    dcd.cull_back                      = args->cull_back;
    dcd.sample_mask                    = 0xFFFFu;
    dcd.rt_mask                        = rt_mask;
    dcd.vertex_array_va                = args->vb0_va;
    dcd.vertex_packet_stride           = pkt_stride;
    dcd.vertex_attrib_stride           = attrib_stride;
    dcd.min_z                          = 0.0f;
    dcd.max_z                          = 1.0f;
    dcd.depth_stencil_va               = ds_va;
    dcd.blend_array_va                 = bl_va;
    dcd.blend_count                    = rt_count;
    dcd.fragment_env.resources_va      = ps_res_ptr;
    dcd.fragment_env.shader_program_va = args->ps_spd_va ? args->ps_spd_va : slice_gpu_va;
    dcd.fragment_env.thread_storage_va = tls_va;
    dcd.fragment_env.fau_va            = eff_ps_fau;
    dcd.fragment_env.fau_count         = 4u;
    MaliV9PackDrawDcd(dcd_tmp, &dcd);

    uint8_t vs_env_tmp[MALI_V9_SHADER_ENV_BYTES];
    MaliV9ShaderEnvParams vs_env = {0};
    vs_env.resources_va      = vs_res_ptr;
    vs_env.shader_program_va = args->vs_spd_va ? args->vs_spd_va : slice_gpu_va;
    vs_env.thread_storage_va = tls_va;
    vs_env.fau_va            = eff_vs_fau;
    vs_env.fau_count         = 4u;
    MaliV9PackShaderEnv(vs_env_tmp, &vs_env);

    uint8_t var_env_tmp[MALI_V9_SHADER_ENV_BYTES];
    if (has_varying) {
        MaliV9ShaderEnvParams var_env = vs_env;
        var_env.shader_program_va = args->varying_spd_va;
        MaliV9PackShaderEnv(var_env_tmp, &var_env);
    }

    /* 5. Emit 384B Malloc Vertex Job (JS1, Type=11) + 128B Fragment Job (JS0, Type=9) */
    MaliValhallChain vc, fc;
    if (!MaliValhallChainInit(&vc, base + 0x000u, slice_gpu_va + 0x000ull, MALI_VALHALL_MALLOC_VERTEX_BYTES) ||
        !MaliValhallChainInit(&fc, base + 0x180u, slice_gpu_va + 0x180ull, MALI_VALHALL_JC_STRIDE)) {
        return false;
    }

    const uint16_t sc_min_x = args->use_scissor ? args->scissor_min_x : 0u;
    const uint16_t sc_min_y = args->use_scissor ? args->scissor_min_y : 0u;
    const uint16_t sc_max_x = (args->use_scissor && args->scissor_max_x < w) ? args->scissor_max_x : (uint16_t)(w - 1u);
    const uint16_t sc_max_y = (args->use_scissor && args->scissor_max_y < h) ? args->scissor_max_y : (uint16_t)(h - 1u);

    MaliValhallMallocVertexDesc mv = {0};
    mv.draw_mode            = (uint8_t)MaliV9DrawModeFromD3DTopology(args->d3d_topology);
    mv.index_type           = (args->indices_va != 0ull) ? (args->index_type & 3u) : 0u;
    mv.base_vertex_offset   = args->base_vertex_offset;
    mv.instance_offset      = args->instance_offset;
    mv.index_count          = args->vertex_count;
    mv.instance_count       = args->instance_count;
    mv.vertex_packet_stride = pkt_stride;
    mv.vertex_attrib_stride = attrib_stride;
    mv.tiler_ctx_va         = tctx_va;
    mv.scissor_min_x        = sc_min_x;
    mv.scissor_min_y        = sc_min_y;
    mv.scissor_max_x        = sc_max_x;
    mv.scissor_max_y        = sc_max_y;
    mv.primitive_size       = 1.0f;
    mv.indices_va           = (mv.index_type != 0u) ? args->indices_va : 0ull;
    mv.low_depth_cull       = true;
    mv.high_depth_cull      = true;
    mv.secondary_shader     = has_varying;
    mv.draw_dcd_128b        = dcd_tmp;
    mv.position_env_64b     = vs_env_tmp;
    mv.varying_env_64b      = has_varying ? var_env_tmp : NULL;
    mv.barrier              = true;

    MaliValhallFragmentDesc fd = {0};
    fd.min_tile_x          = 0u;
    fd.min_tile_y          = 0u;
    fd.max_tile_x          = (uint16_t)((w - 1u) / 16u);
    fd.max_tile_y          = (uint16_t)((h - 1u) / 16u);
    fd.framebuffer_desc_va = MaliV9MakeFramebufferPointer(fb_va, rt_count, has_zs);
    fd.barrier             = true;

    if (!MaliValhallEmitMallocVertex(&vc, &mv) || !MaliValhallEmitFragment(&fc, &fd))
        return false;

    if (out_tiler_jc_va) *out_tiler_jc_va = MaliValhallChainHeadVa(&vc);
    if (out_frag_jc_va)  *out_frag_jc_va  = MaliValhallChainHeadVa(&fc);
    return true;
}

/* 256-byte aligned Valhall v9 Compute Bundle layout:
 *   +0x00 (128B): Compute Job Chain (JS1)
 *   +0x80 ( 32B): Local Storage (TLS) */
bool MaliV9BuildComputeBundle(void *slice_cpu_256b, uint64_t slice_gpu_va,
                              const MaliV9ComputeBundleArgs *args,
                              uint64_t *out_compute_jc_va)
{
    if (!slice_cpu_256b || !slice_gpu_va || (slice_gpu_va & 0x7Full) != 0ull ||
        !args || !args->groups_x || !args->groups_y || !args->groups_z) {
        return false;
    }

    uint8_t *base = (uint8_t *)slice_cpu_256b;
    memset(base, 0, MALI_V9_COMPUTE_BUNDLE_BYTES);

    const uint64_t tls_va = slice_gpu_va + 0x80ull;
    MaliV9PackLocalStorage(base + 0x80u, 0ull, 0u);

    /* Optional inline 64B FAU table at +0xC0 (u0..u7) when UAV0/SRV0 are bound without explicit CB0. */
    uint64_t eff_fau_va = args->fau_va;
    uint8_t  eff_fau_cnt = args->fau_va ? 4u : 0u;
    if (!eff_fau_va && (args->uav0_va || args->srv0_va)) {
        PutU64(base + 0xC0u, 6u, args->uav0_va); /* u3 = UAV0 GPU VA */
        PutU64(base + 0xC0u, 8u, args->srv0_va); /* u4 = SRV0 GPU VA */
        eff_fau_va  = slice_gpu_va + 0xC0ull;
        eff_fau_cnt = 7u;
    }

    MaliValhallChain ch;
    if (!MaliValhallChainInit(&ch, base, slice_gpu_va, MALI_VALHALL_JC_STRIDE))
        return false;

    MaliValhallComputeDesc cd = {0};
    cd.wg_size_x = args->wg_x ? args->wg_x : 1u;
    cd.wg_size_y = args->wg_y ? args->wg_y : 1u;
    cd.wg_size_z = args->wg_z ? args->wg_z : 1u;
    cd.num_groups_x = args->groups_x;
    cd.num_groups_y = args->groups_y;
    cd.num_groups_z = args->groups_z;
    cd.shader_desc_va = args->cs_spd_va ? args->cs_spd_va : slice_gpu_va;
    cd.thread_storage_va = tls_va;
    cd.fau_va = eff_fau_va;
    cd.fau_count = eff_fau_cnt;
    cd.barrier = true;

    if (!MaliValhallEmitCompute(&ch, &cd))
        return false;

    if (out_compute_jc_va) *out_compute_jc_va = MaliValhallChainHeadVa(&ch);
    return true;
}
