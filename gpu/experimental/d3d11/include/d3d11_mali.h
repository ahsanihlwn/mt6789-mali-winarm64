/* SPDX-License-Identifier: MIT */
/*
 * d3d11_mali.h - Core types for the modular experimental Mali-G57 D3D11 / D3D11.1 UMD.
 *
 * Exposes Feature Level 11_0 and 11_1 (Compute Shaders on Node 1 JS1, UAVs,
 * Deferred Contexts / Command Lists, Indirect Draw/Dispatch, and DXGI 1.3 WSI)
 * directly over the shared Mali-G57 WDDM KMT + Valhall v9 JM GPU bridge.
 */
#ifndef MALI_EXP_D3D11_MALI_H
#define MALI_EXP_D3D11_MALI_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef D3D10DDI_MINOR_HEADER_VERSION
#define D3D10DDI_MINOR_HEADER_VERSION 2
#endif
#ifndef D3D11DDI_MINOR_HEADER_VERSION
#define D3D11DDI_MINOR_HEADER_VERSION 5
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

#define D3D11_MALI_MAX_RTS          8u
#define D3D11_MALI_MAX_UAVS         8u
#define D3D11_MALI_MAX_VBS          32u
#define D3D11_MALI_MAX_CBS          14u
#define D3D11_MALI_MAX_SRVS         32u
#define D3D11_MALI_MAX_SAMPLERS     16u
#define D3D11_MALI_MAX_VIEWPORTS    16u
#define D3D11_MALI_MAX_SO_TARGETS   4u
#define D3D11_MALI_CMD_BO_BYTES     (128u * 1024u)
#define D3D11_MALI_MAX_DEFERRED_OPS 512u

typedef struct MaliD3D11Adapter {
    D3D10DDI_HRTADAPTER     rt_adapter;
    D3DDDI_ADAPTERCALLBACKS callbacks;
    MaliGpuBridge          *bridge;
    MaliGpuProps            gpu_props;
    MaliWddmScanoutInfo     scanout;
    uint32_t                interface_version;
    uint32_t                runtime_version;
} MaliD3D11Adapter;

typedef struct MaliD3D11Resource {
    D3D10DDI_HRTRESOURCE  rt_resource;
    D3D10DDIRESOURCE_TYPE dimension;
    DXGI_FORMAT           format;
    uint32_t              width;
    uint32_t              height;
    uint32_t              depth;
    uint32_t              mip_levels;
    uint32_t              array_size;
    uint32_t              byte_stride;
    uint32_t              usage;
    uint32_t              bind_flags;
    uint32_t              map_flags;
    uint32_t              misc_flags;
    uint32_t              row_pitch;
    uint64_t              slice_pitch;
    uint32_t              priority;
    float                 min_lod;
    bool                  is_primary;
    bool                  is_shared;
    bool                  mapped;
    bool                  offered;
    MaliGpuBo             bo;
    MaliGpuFence          last_fence;
} MaliD3D11Resource;

typedef struct MaliD3D11Rtv {
    MaliD3D11Resource *resource;
    DXGI_FORMAT        format;
    uint32_t           mip_slice;
} MaliD3D11Rtv;

typedef struct MaliD3D11Dsv {
    MaliD3D11Resource *resource;
    DXGI_FORMAT        format;
    uint32_t           mip_slice;
    uint32_t           flags;
} MaliD3D11Dsv;

typedef struct MaliD3D11Srv {
    MaliD3D11Resource *resource;
    DXGI_FORMAT        format;
    uint32_t           most_detailed_mip;
    uint32_t           mip_levels;
} MaliD3D11Srv;

typedef struct MaliD3D11Uav {
    MaliD3D11Resource *resource;
    DXGI_FORMAT        format;
    uint32_t           first_element;
    uint32_t           num_elements;
    uint32_t           flags;
    uint32_t           structure_count;
} MaliD3D11Uav;

typedef struct MaliD3D11Shader {
    MaliShaderProgramInfo info;
    uint8_t              *bytecode_copy;
    uint32_t              bytecode_size;
    uint32_t              debug_binary_size;
    MaliGpuBo             shader_bo;
    uint64_t              spd_va;
    uint64_t              code_va;
    uint32_t              valhall_insns;
} MaliD3D11Shader;

typedef struct MaliD3D11BlendState {
    D3D11_1_DDI_BLEND_DESC desc;
} MaliD3D11BlendState;

typedef struct MaliD3D11DepthStencilState {
    D3D10_DDI_DEPTH_STENCIL_DESC desc;
} MaliD3D11DepthStencilState;

typedef struct MaliD3D11RasterizerState {
    D3D11_1_DDI_RASTERIZER_DESC desc;
} MaliD3D11RasterizerState;

typedef struct MaliD3D11Sampler {
    D3D10_DDI_SAMPLER_DESC desc;
} MaliD3D11Sampler;

typedef struct MaliD3D11ElementLayout {
    uint32_t num_elements;
    D3D10DDIARG_INPUT_ELEMENT_DESC elements[32];
} MaliD3D11ElementLayout;

typedef struct MaliD3D11Query {
    D3D10DDI_QUERY type;
    uint32_t       misc_flags;
    bool           active;
    bool           completed;
    MaliGpuFence   fence;
    uint64_t       timestamp_value;
    uint64_t       samples_passed;
} MaliD3D11Query;

typedef struct MaliD3D11StageBindings {
    MaliD3D11Shader   *shader;
    MaliD3D11Resource *cbs[D3D11_MALI_MAX_CBS];
    uint32_t           cb_first[D3D11_MALI_MAX_CBS];
    uint32_t           cb_num[D3D11_MALI_MAX_CBS];
    MaliD3D11Srv      *srvs[D3D11_MALI_MAX_SRVS];
    MaliD3D11Sampler  *samplers[D3D11_MALI_MAX_SAMPLERS];
} MaliD3D11StageBindings;

/* Recorded deferred-context command packet. */
typedef enum MaliD3D11DeferredOpKind {
    MALI_D3D11_OP_DRAW = 1,
    MALI_D3D11_OP_DISPATCH = 2,
    MALI_D3D11_OP_CLEAR_RTV = 3,
    MALI_D3D11_OP_CLEAR_UAV_UINT = 4
} MaliD3D11DeferredOpKind;

typedef struct MaliD3D11DeferredOp {
    MaliD3D11DeferredOpKind kind;
    void                   *target;
    uint32_t                a;
    uint32_t                b;
    uint32_t                c;
    uint32_t                d;
    float                   rgba[4];
    uint32_t                uval[4];
} MaliD3D11DeferredOp;

typedef struct MaliD3D11CommandList {
    uint32_t             op_count;
    MaliD3D11DeferredOp *ops;
    bool                 recycled;
} MaliD3D11CommandList;

typedef struct MaliD3D11Device {
    MaliD3D11Adapter       *adapter;
    MaliGpuBridge          *bridge;
    D3D10DDI_HRTDEVICE      rt_device;
    D3D10DDI_HRTCORELAYER   rt_core_layer;
    D3DDDI_DEVICECALLBACKS  kt_callbacks;
    MaliWddmRuntimeCtx      rt_ctx;
    D3D11DDI_CORELAYER_DEVICECALLBACKS um_callbacks;
    const DXGI_DDI_BASE_CALLBACKS     *dxgi_callbacks;
    uint32_t                interface_version;
    uint32_t                runtime_version;
    bool                    is_deferred;
    struct MaliD3D11Device *parent_immediate;
    HRESULT                 last_error;

    /* Per-device GPU command/descriptor BOs, Compute Blitter, and Two-Tier Shader Cache. */
    MaliGpuBo               cmd_bo;
    uint32_t                cmd_cursor;
    MaliV9Blitter           blitter;
    MaliShaderCache         shader_cache;
    MaliGpuFence            last_submit_fence;
    uint64_t                draw_count;
    uint64_t                dispatch_count;
    uint64_t                cmdlist_exec_count;
    uint64_t                present_count;
    uint64_t                flush_count;

    /* Deferred recording buffer (non-NULL when is_deferred == true). */
    MaliD3D11DeferredOp    *deferred_ops;
    uint32_t                deferred_count;

    /* Pipeline state snapshot (VS/HS/DS/GS/PS/CS + UAVs). */
    D3D10_DDI_PRIMITIVE_TOPOLOGY topology;
    MaliD3D11ElementLayout      *input_layout;
    MaliD3D11Resource           *vbs[D3D11_MALI_MAX_VBS];
    uint32_t                     vb_strides[D3D11_MALI_MAX_VBS];
    uint32_t                     vb_offsets[D3D11_MALI_MAX_VBS];
    MaliD3D11Resource           *index_buffer;
    DXGI_FORMAT                  index_format;
    uint32_t                     index_offset;
    MaliD3D11Resource           *so_targets[D3D11_MALI_MAX_SO_TARGETS];
    uint32_t                     so_offsets[D3D11_MALI_MAX_SO_TARGETS];

    MaliD3D11StageBindings       vs;
    MaliD3D11StageBindings       hs;
    MaliD3D11StageBindings       ds;
    MaliD3D11StageBindings       gs;
    MaliD3D11StageBindings       ps;
    MaliD3D11StageBindings       cs;
    MaliD3D11Uav                *cs_uavs[D3D11_MALI_MAX_UAVS];
    MaliD3D11Uav                *om_uavs[D3D11_MALI_MAX_UAVS];

    MaliD3D11BlendState         *blend_state;
    float                        blend_factor[4];
    uint32_t                     sample_mask;
    MaliD3D11DepthStencilState  *ds_state;
    uint32_t                     stencil_ref;
    MaliD3D11RasterizerState    *rs_state;

    uint32_t                     num_viewports;
    D3D10_DDI_VIEWPORT           viewports[D3D11_MALI_MAX_VIEWPORTS];
    uint32_t                     num_scissors;
    D3D10_DDI_RECT               scissors[D3D11_MALI_MAX_VIEWPORTS];

    uint32_t                     num_rtvs;
    MaliD3D11Rtv                *rtvs[D3D11_MALI_MAX_RTS];
    MaliD3D11Dsv                *dsv;

    MaliD3D11Query              *predicate;
    BOOL                         predicate_value;
    uint32_t                     text_filter_width;
    uint32_t                     text_filter_height;
} MaliD3D11Device;

static inline MaliD3D11Adapter *D3D11CastAdapter(D3D10DDI_HADAPTER h)
{
    return (MaliD3D11Adapter *)h.pDrvPrivate;
}

static inline MaliD3D11Device *D3D11CastDevice(D3D10DDI_HDEVICE h)
{
    return (MaliD3D11Device *)h.pDrvPrivate;
}

static inline void D3D11SetDeviceError(MaliD3D11Device *dev, HRESULT hr)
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

#endif /* MALI_EXP_D3D11_MALI_H */
