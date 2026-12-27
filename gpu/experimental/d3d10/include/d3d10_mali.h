/* SPDX-License-Identifier: MIT */
/*
 * d3d10_mali.h - Core types for the modular experimental Mali-G57 D3D10/10.1 UMD.
 *
 * Talks directly to the ARM Mali-G57 MC2 GPU through experimental/gpu-bridge
 * (identical WDDM KMT + Valhall v9 JM transport used by PanVK Vulkan 1.3).
 */
#ifndef MALI_EXP_D3D10_MALI_H
#define MALI_EXP_D3D10_MALI_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef D3D10DDI_MINOR_HEADER_VERSION
#define D3D10DDI_MINOR_HEADER_VERSION 2
#endif
#ifndef D3D11DDI_MINOR_HEADER_VERSION
#define D3D11DDI_MINOR_HEADER_VERSION 1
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
#ifndef _D3D10_CONSTANTS
#define _D3D10_CONSTANTS
#endif
#ifndef _D3D10_1_CONSTANTS
#define _D3D10_1_CONSTANTS
#endif
#include <d3d10umddi.h>
#include <stdint.h>
#include <stdbool.h>

#include "mali_gpu_bridge.h"
#include "mali_wddm_runtime_cb.h"
#include "mali_valhall_jm.h"
#include "mali_valhall_desc.h"
#include "mali_valhall_blitter.h"
#include "mali_dxgi_formats.h"
#include "mali_shader_ir.h"
#include "mali_shader_compiler.h"
#include "mali_shader_cache.h"

#ifdef __cplusplus
extern "C" {
#endif

#define D3D10_MALI_MAX_RTS           8u
#define D3D10_MALI_MAX_VBS           16u
#define D3D10_MALI_MAX_CBS           14u
#define D3D10_MALI_MAX_SRVS          32u
#define D3D10_MALI_MAX_SAMPLERS      16u
#define D3D10_MALI_MAX_VIEWPORTS     16u
#define D3D10_MALI_MAX_SO_TARGETS    4u
#define D3D10_MALI_CMD_BO_BYTES      (64u * 1024u)

typedef struct MaliD3D10Adapter {
    D3D10DDI_HRTADAPTER    rt_adapter;
    D3DDDI_ADAPTERCALLBACKS callbacks;
    MaliGpuBridge         *bridge;
    MaliGpuProps           gpu_props;
    MaliWddmScanoutInfo    scanout;
    uint32_t               interface_version;
    uint32_t               runtime_version;
} MaliD3D10Adapter;

typedef struct MaliD3D10Resource {
    D3D10DDI_HRTRESOURCE   rt_resource;
    D3D10DDIRESOURCE_TYPE  dimension;
    DXGI_FORMAT            format;
    uint32_t               width;
    uint32_t               height;
    uint32_t               depth;
    uint32_t               mip_levels;
    uint32_t               array_size;
    uint32_t               usage;
    uint32_t               bind_flags;
    uint32_t               map_flags;
    uint32_t               misc_flags;
    uint32_t               row_pitch;
    uint64_t               slice_pitch;
    uint32_t               priority;
    bool                   is_primary;
    bool                   is_shared;
    bool                   mapped;
    MaliGpuBo              bo;
    MaliGpuFence           last_fence;
} MaliD3D10Resource;

typedef struct MaliD3D10Rtv {
    MaliD3D10Resource *resource;
    DXGI_FORMAT        format;
    uint32_t           mip_slice;
    uint32_t           first_array_slice;
    uint32_t           array_size;
} MaliD3D10Rtv;

typedef struct MaliD3D10Dsv {
    MaliD3D10Resource *resource;
    DXGI_FORMAT        format;
    uint32_t           mip_slice;
    uint32_t           first_array_slice;
    uint32_t           array_size;
} MaliD3D10Dsv;

typedef struct MaliD3D10Srv {
    MaliD3D10Resource *resource;
    DXGI_FORMAT        format;
    uint32_t           most_detailed_mip;
    uint32_t           mip_levels;
} MaliD3D10Srv;

typedef struct MaliD3D10Shader {
    MaliShaderProgramInfo info;
    uint8_t              *bytecode_copy;
    uint32_t              bytecode_size;
    MaliGpuBo             shader_bo;
    uint64_t              spd_va;
    uint64_t              code_va;
    uint32_t              valhall_insns;
} MaliD3D10Shader;

typedef struct MaliD3D10BlendState {
    D3D10_1_DDI_BLEND_DESC desc;
} MaliD3D10BlendState;

typedef struct MaliD3D10DepthStencilState {
    D3D10_DDI_DEPTH_STENCIL_DESC desc;
} MaliD3D10DepthStencilState;

typedef struct MaliD3D10RasterizerState {
    D3D10_DDI_RASTERIZER_DESC desc;
} MaliD3D10RasterizerState;

typedef struct MaliD3D10Sampler {
    D3D10_DDI_SAMPLER_DESC desc;
} MaliD3D10Sampler;

typedef struct MaliD3D10ElementLayout {
    uint32_t num_elements;
    D3D10DDIARG_INPUT_ELEMENT_DESC elements[32];
} MaliD3D10ElementLayout;

typedef struct MaliD3D10Query {
    D3D10DDI_QUERY type;
    uint32_t       misc_flags;
    bool           active;
    bool           completed;
    MaliGpuFence   fence;
    uint64_t       timestamp_value;
    uint64_t       samples_passed;
} MaliD3D10Query;

typedef struct MaliD3D10StageBindings {
    MaliD3D10Shader   *shader;
    MaliD3D10Resource *cbs[D3D10_MALI_MAX_CBS];
    MaliD3D10Srv      *srvs[D3D10_MALI_MAX_SRVS];
    MaliD3D10Sampler  *samplers[D3D10_MALI_MAX_SAMPLERS];
} MaliD3D10StageBindings;

typedef struct MaliD3D10Device {
    MaliD3D10Adapter       *adapter;
    MaliGpuBridge          *bridge;
    D3D10DDI_HRTDEVICE      rt_device;
    D3D10DDI_HRTCORELAYER   rt_core_layer;
    D3DDDI_DEVICECALLBACKS  kt_callbacks;
    MaliWddmRuntimeCtx      rt_ctx;
    D3D10DDI_CORELAYER_DEVICECALLBACKS um_callbacks;
    const DXGI_DDI_BASE_CALLBACKS     *dxgi_callbacks;
    uint32_t                interface_version;
    uint32_t                runtime_version;
    HRESULT                 last_error;

    /* Per-device GPU command/descriptor arena, Compute Blitter, and Two-Tier Shader Cache. */
    MaliGpuBo               cmd_bo;
    uint32_t                cmd_cursor;
    MaliV9Blitter           blitter;
    MaliShaderCache         shader_cache;
    MaliGpuFence            last_submit_fence;
    uint64_t                draw_count;
    uint64_t                present_count;
    uint64_t                flush_count;

    /* Pipeline state snapshot. */
    D3D10_DDI_PRIMITIVE_TOPOLOGY topology;
    MaliD3D10ElementLayout      *input_layout;
    MaliD3D10Resource           *vbs[D3D10_MALI_MAX_VBS];
    uint32_t                     vb_strides[D3D10_MALI_MAX_VBS];
    uint32_t                     vb_offsets[D3D10_MALI_MAX_VBS];
    MaliD3D10Resource           *index_buffer;
    DXGI_FORMAT                  index_format;
    uint32_t                     index_offset;
    MaliD3D10Resource           *so_targets[D3D10_MALI_MAX_SO_TARGETS];
    uint32_t                     so_offsets[D3D10_MALI_MAX_SO_TARGETS];

    MaliD3D10StageBindings       vs;
    MaliD3D10StageBindings       gs;
    MaliD3D10StageBindings       ps;

    MaliD3D10BlendState         *blend_state;
    float                        blend_factor[4];
    uint32_t                     sample_mask;
    MaliD3D10DepthStencilState  *ds_state;
    uint32_t                     stencil_ref;
    MaliD3D10RasterizerState    *rs_state;

    uint32_t                     num_viewports;
    D3D10_DDI_VIEWPORT           viewports[D3D10_MALI_MAX_VIEWPORTS];
    uint32_t                     num_scissors;
    D3D10_DDI_RECT               scissors[D3D10_MALI_MAX_VIEWPORTS];

    uint32_t                     num_rtvs;
    MaliD3D10Rtv                *rtvs[D3D10_MALI_MAX_RTS];
    MaliD3D10Dsv                *dsv;

    MaliD3D10Query              *predicate;
    BOOL                         predicate_value;
    uint32_t                     text_filter_width;
    uint32_t                     text_filter_height;
} MaliD3D10Device;

static inline MaliD3D10Adapter *D3D10CastAdapter(D3D10DDI_HADAPTER h)
{
    return (MaliD3D10Adapter *)h.pDrvPrivate;
}

static inline MaliD3D10Device *D3D10CastDevice(D3D10DDI_HDEVICE h)
{
    return (MaliD3D10Device *)h.pDrvPrivate;
}

static inline void D3D10SetDeviceError(MaliD3D10Device *dev, HRESULT hr)
{
    if (!dev)
        return;
    dev->last_error = hr;
    if (dev->um_callbacks.pfnSetErrorCb)
        dev->um_callbacks.pfnSetErrorCb(dev->rt_core_layer, hr);
}

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_D3D10_MALI_H */
