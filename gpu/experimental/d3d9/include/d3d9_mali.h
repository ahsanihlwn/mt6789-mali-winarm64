/* SPDX-License-Identifier: MIT */
/*
 * d3d9_mali.h - Core structs for modular native Direct3D 9 / 9Ex WDDM UMD
 * targeting ARM Mali-G57 MC2 (Valhall v9, Job Manager) directly via gpu-bridge.
 * Zero Vulkan / DXVK / D3D9On12 backend dependency.
 */
#ifndef MALI_EXP_D3D9_MALI_H
#define MALI_EXP_D3D9_MALI_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef D3D_UMD_INTERFACE_VERSION
#define D3D_UMD_INTERFACE_VERSION 0x5002
#endif
#ifndef WIN32_NO_STATUS
#define WIN32_NO_STATUS
#endif
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <winternl.h>
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
#include <d3d9types.h>
#include <d3d9caps.h>
#include <d3dumddi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "mali_gpu_bridge.h"
#include "mali_wddm_runtime_cb.h"
#include "mali_valhall_jm.h"
#include "mali_valhall_desc.h"
#include "mali_valhall_blitter.h"
#include "mali_dxgi_formats.h"
#include "mali_shader_compiler.h"
#include "mali_shader_cache.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MALI_D3D9_MAX_RTS       4u
#define MALI_D3D9_MAX_STREAMS  16u
#define MALI_D3D9_MAX_TEXTURES 16u
#define MALI_D3D9_MAX_CONSTS  256u
#define MALI_D3D9_CMD_BO_BYTES (128u * 1024u)

typedef struct MaliD3D9Adapter {
    HANDLE                  rt_adapter;
    D3DDDI_ADAPTERCALLBACKS callbacks;
    MaliGpuBridge          *bridge;
    MaliGpuProps            gpu_props;
    MaliWddmScanoutInfo     scanout;
} MaliD3D9Adapter;

typedef struct MaliD3D9Resource {
    struct MaliD3D9Device *dev;
    HANDLE                 rt_resource;
    D3DDDIFORMAT           format;
    uint32_t               dxgi_format;
    uint32_t               width;
    uint32_t               height;
    uint32_t               bpp;
    uint32_t               row_pitch;
    uint64_t               total_bytes;
    D3DDDI_RESOURCEFLAGS   flags;
    MaliGpuBo              bo;
    MaliGpuFence           last_fence;
    uint32_t               lock_count;
} MaliD3D9Resource;

typedef struct MaliD3D9Shader {
    struct MaliD3D9Device *dev;
    MaliShaderStage        stage;
    uint32_t               code_bytes;
    MaliGpuBo              shader_bo;
    uint64_t               spd_va;
    uint64_t               code_va;
    uint32_t               valhall_insns;
} MaliD3D9Shader;

typedef struct MaliD3D9VertexDecl {
    uint32_t num_elements;
    D3DDDIVERTEXELEMENT elements[32];
} MaliD3D9VertexDecl;

typedef struct MaliD3D9Device {
    MaliD3D9Adapter       *adapter;
    MaliGpuBridge         *bridge;
    HANDLE                 rt_device;
    D3DDDI_DEVICECALLBACKS callbacks;
    MaliWddmRuntimeCtx     rt_ctx;
    UINT                   interface_version;
    UINT                   runtime_version;

    MaliGpuBo              cmd_bo;
    uint32_t               cmd_cursor;
    MaliGpuBo              const_bo;
    MaliV9Blitter          blitter;
    MaliShaderCache        shader_cache;
    MaliGpuFence           last_fence;

    /* Bound graphics state */
    MaliD3D9Resource      *rts[MALI_D3D9_MAX_RTS];
    MaliD3D9Resource      *dsv;
    MaliD3D9Resource      *streams[MALI_D3D9_MAX_STREAMS];
    uint32_t               stream_offsets[MALI_D3D9_MAX_STREAMS];
    uint32_t               stream_strides[MALI_D3D9_MAX_STREAMS];
    MaliD3D9Resource      *index_buf;
    uint32_t               index_stride;
    MaliD3D9Resource      *textures[MALI_D3D9_MAX_TEXTURES];
    MaliD3D9Shader        *vs;
    MaliD3D9Shader        *ps;
    MaliD3D9VertexDecl    *vdecl;

    D3DDDIARG_VIEWPORTINFO viewport;
    RECT                   scissor;
    bool                   scissor_enable;
    bool                   blend_enable;
    bool                   depth_enable;
    bool                   depth_write;
    uint32_t               depth_func;
    uint32_t               cull_mode;
    uint8_t                color_write_mask;

    float                  vs_const_f[MALI_D3D9_MAX_CONSTS * 4u];
    float                  ps_const_f[MALI_D3D9_MAX_CONSTS * 4u];

    uint64_t               draw_count;
    uint64_t               clear_count;
    uint64_t               blt_count;
    uint64_t               present_count;
    uint64_t               flush_count;
} MaliD3D9Device;

uint32_t MaliD3D9FormatToDxgi(D3DDDIFORMAT fmt, uint32_t *out_bpp);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_D3D9_MALI_H */
