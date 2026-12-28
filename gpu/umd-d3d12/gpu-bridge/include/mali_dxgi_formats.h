/* SPDX-License-Identifier: MIT */
/*
 * mali_dxgi_formats.h - Shared DXGI_FORMAT <-> Vulkan/Valhall format table
 * and subresource footprint calculation used by experimental D3D10/D3D11/D3D12.
 */
#ifndef MALI_EXP_DXGI_FORMATS_H
#define MALI_EXP_DXGI_FORMATS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MALI_FMT_CAP_TEXTURE     0x00000001u
#define MALI_FMT_CAP_RENDERABLE  0x00000002u
#define MALI_FMT_CAP_BLENDABLE   0x00000004u
#define MALI_FMT_CAP_DEPTH       0x00000008u
#define MALI_FMT_CAP_STENCIL     0x00000010u
#define MALI_FMT_CAP_VERTEX      0x00000020u
#define MALI_FMT_CAP_BUFFER      0x00000040u
#define MALI_FMT_CAP_UAV_TYPED   0x00000080u
#define MALI_FMT_CAP_DISPLAY     0x00000100u
#define MALI_FMT_CAP_MSAA_4X     0x00000200u
#define MALI_FMT_CAP_COMPRESSED  0x00000400u
#define MALI_FMT_CAP_SRGB        0x00000800u
#define MALI_FMT_CAP_TYPELESS    0x00001000u

typedef struct MaliDxgiFormatInfo {
    uint32_t    dxgi_format;
    uint32_t    vk_format;
    uint8_t     block_width;
    uint8_t     block_height;
    uint8_t     block_bytes;
    uint8_t     plane_count;
    uint32_t    caps;
    const char *name;
} MaliDxgiFormatInfo;

typedef struct MaliSubresourceLayout {
    uint64_t offset;
    uint32_t row_pitch;
    uint64_t slice_pitch;
    uint64_t total_bytes;
    uint32_t mip_width;
    uint32_t mip_height;
    uint32_t mip_depth;
} MaliSubresourceLayout;

const MaliDxgiFormatInfo *MaliDxgiGetFormatInfo(uint32_t dxgi_format);

bool     MaliDxgiCalcSubresourceLayout(uint32_t dxgi_format,
                                       uint32_t width, uint32_t height, uint32_t depth,
                                       uint32_t mip_level, uint32_t row_align,
                                       MaliSubresourceLayout *out_layout);

uint64_t MaliDxgiCalcResourceBytes(uint32_t dxgi_format,
                                   uint32_t width, uint32_t height, uint32_t depth,
                                   uint32_t mip_levels, uint32_t array_size,
                                   uint32_t row_align);

uint32_t MaliDxgiFormatSupportD3D10(uint32_t dxgi_format);
uint32_t MaliDxgiFormatSupportD3D11(uint32_t dxgi_format);
uint32_t MaliDxgiFormatSupportD3D12(uint32_t dxgi_format);

bool     MaliDxgiIsWddmSharedSurfaceFormat(uint32_t dxgi_format);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_DXGI_FORMATS_H */
