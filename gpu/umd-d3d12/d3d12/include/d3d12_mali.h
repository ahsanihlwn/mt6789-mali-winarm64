/* SPDX-License-Identifier: MIT */
/*
 * d3d12_mali.h - Core data structures for experimental modular Direct3D 12 UMD
 * targeting ARM Mali-G57 MC2 (Valhall v9, Job Manager) via shared gpu-bridge.
 */
#ifndef MALI_EXP_D3D12_H
#define MALI_EXP_D3D12_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef D3D_UMD_INTERFACE_VERSION
#define D3D_UMD_INTERFACE_VERSION 0x5002 /* WDDM 2.0 */
#endif
#ifndef D3D12DDI_MINOR_HEADER_VERSION
#define D3D12DDI_MINOR_HEADER_VERSION 3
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
#ifndef _D3D12_CONSTANTS
#define _D3D12_CONSTANTS
#endif
#ifndef _D3D12DDI_CONSTANTS
#define _D3D12DDI_CONSTANTS
#endif
#include <d3d12umddi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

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

#define MALI_D3D12_MAX_RTVS               8u
#define MALI_D3D12_MAX_VBS               32u
#define MALI_D3D12_MAX_SO_TARGETS         4u
#define MALI_D3D12_MAX_VIEWPORTS         16u
#define MALI_D3D12_MAX_ROOT_PARAMS       64u
#define MALI_D3D12_MAX_ROOT_CONSTANTS    64u
#define MALI_D3D12_DESCRIPTOR_BYTES      64u
#define MALI_D3D12_JC_ARENA_BYTES     (64u * 1024u)

typedef struct MaliD3D12Adapter {
    D3D12DDI_HRTADAPTER     rt_adapter;
    D3DDDI_ADAPTERCALLBACKS callbacks;
    MaliGpuBridge          *bridge;
    MaliGpuProps            gpu_props;
    MaliWddmScanoutInfo     scanout;
} MaliD3D12Adapter;

typedef struct MaliD3D12Device {
    MaliD3D12Adapter                     *adapter;
    MaliGpuBridge                        *bridge;
    D3D12DDI_HRTDEVICE                    rt_device;
    D3DDDI_DEVICECALLBACKS                kt_callbacks;
    MaliWddmRuntimeCtx                    rt_ctx;
    D3D12DDI_CORELAYER_DEVICECALLBACKS_0003 um_callbacks;
    UINT                                  interface_version;
    UINT                                  runtime_version;
    D3D12DDI_CREATE_DEVICE_FLAGS          flags;
    uint64_t                              draw_count;
    uint64_t                              dispatch_count;
    uint64_t                              execute_count;
    uint64_t                              present_count;
    MaliV9Blitter                         blitter;
    MaliShaderCache                       shader_cache;
} MaliD3D12Device;

typedef struct MaliD3D12Heap {
    MaliD3D12Device            *dev;
    HANDLE                      rt_resource;
    D3D12DDIARG_CREATEHEAP_0001 desc;
    MaliGpuBo                   bo;
    bool                        owns_bo;
    bool                        resident;
    bool                        offered;
    uint32_t                    map_count;
} MaliD3D12Heap;

typedef struct MaliD3D12Resource {
    MaliD3D12Device                *dev;
    MaliD3D12Heap                  *heap;
    D3D12DDI_HRTRESOURCE            rt_resource;
    D3D12DDIARG_CREATERESOURCE_0003 desc;
    D3D12DDI_CLEAR_VALUES           clear_value;
    bool                            has_clear_value;
    MaliGpuBo                       bo;
    bool                            owns_bo;
    uint64_t                        heap_offset;
    uint64_t                        total_bytes;
    uint32_t                        row_pitch;
    D3D12DDI_RESOURCE_STATES        current_state;
    bool                            resident;
    bool                            offered;
} MaliD3D12Resource;

typedef enum MaliD3D12DescriptorKind {
    MALI_D3D12_DESC_NONE    = 0,
    MALI_D3D12_DESC_CBV     = 1,
    MALI_D3D12_DESC_SRV     = 2,
    MALI_D3D12_DESC_UAV     = 3,
    MALI_D3D12_DESC_SAMPLER = 4,
    MALI_D3D12_DESC_RTV     = 5,
    MALI_D3D12_DESC_DSV     = 6
} MaliD3D12DescriptorKind;

typedef struct MaliD3D12DescriptorEntry {
    uint32_t           kind;
    DXGI_FORMAT        format;
    uint32_t           dimension;
    uint32_t           stride_or_filter;
    uint64_t           gpu_va;
    uint64_t           size_bytes;
    MaliD3D12Resource *resource;
    uint32_t           mip_slice;
    uint32_t           first_array;
    uint32_t           array_size;
    uint32_t           component_mapping;
    uint32_t           flags;
    uint32_t           reserved0;
} MaliD3D12DescriptorEntry;

typedef char MaliD3D12DescriptorSizeCheck[
    (sizeof(MaliD3D12DescriptorEntry) <= MALI_D3D12_DESCRIPTOR_BYTES) ? 1 : -1];

typedef struct MaliD3D12DescriptorSlot {
    union {
        MaliD3D12DescriptorEntry entry;
        uint8_t                  raw[MALI_D3D12_DESCRIPTOR_BYTES];
    };
} MaliD3D12DescriptorSlot;

typedef struct MaliD3D12DescriptorHeap {
    MaliD3D12Device               *dev;
    D3D12DDI_DESCRIPTOR_HEAP_TYPE  type;
    UINT                           num_descriptors;
    D3D12DDI_DESCRIPTOR_HEAP_FLAGS flags;
    UINT                           node_mask;
    MaliGpuBo                      gpu_bo;
    bool                           has_gpu_bo;
    MaliD3D12DescriptorSlot       *slots;
} MaliD3D12DescriptorHeap;

typedef struct MaliD3D12RootParamCopy {
    D3D12DDI_ROOT_PARAMETER_TYPE type;
    D3D12DDI_SHADER_VISIBILITY   visibility;
    UINT                         num_ranges;
    D3D12DDI_DESCRIPTOR_RANGE   *ranges;
    D3D12DDI_ROOT_CONSTANTS      constants;
    D3D12DDI_ROOT_DESCRIPTOR     descriptor;
} MaliD3D12RootParamCopy;

typedef struct MaliD3D12RootSignature {
    MaliD3D12Device              *dev;
    D3D12DDI_ROOT_SIGNATURE_FLAGS flags;
    UINT                          node_mask;
    UINT                          num_params;
    MaliD3D12RootParamCopy       *params;
    UINT                          num_static_samplers;
    D3D12DDI_STATIC_SAMPLER      *static_samplers;
} MaliD3D12RootSignature;

typedef struct MaliD3D12ElementLayout {
    UINT                          num_elements;
    D3D12DDIARG_INPUT_ELEMENT_DESC *elements;
} MaliD3D12ElementLayout;

typedef struct MaliD3D12BlendState {
    D3D12DDI_BLEND_DESC desc;
} MaliD3D12BlendState;

typedef struct MaliD3D12DepthStencilState {
    D3D12DDI_DEPTH_STENCIL_DESC desc;
} MaliD3D12DepthStencilState;

typedef struct MaliD3D12RasterizerState {
    D3D12DDI_RASTERIZER_DESC desc;
} MaliD3D12RasterizerState;

typedef struct MaliD3D12Shader {
    MaliD3D12Device       *dev;
    MaliShaderStage        stage;
    MaliShaderProgramInfo  info;
    MaliD3D12RootSignature *root_sig;
    D3D12DDI_CREATE_SHADER_FLAGS flags;
    uint32_t               so_num_entries;
    uint32_t               so_rasterized_stream;
    MaliGpuBo              shader_bo;
    uint64_t               spd_va;
    uint64_t               code_va;
    uint32_t               valhall_insns;
} MaliD3D12Shader;

typedef struct MaliD3D12PipelineState {
    MaliD3D12Device                      *dev;
    bool                                  is_compute;
    MaliD3D12Shader                      *cs;
    MaliD3D12Shader                      *vs;
    MaliD3D12Shader                      *ps;
    MaliD3D12Shader                      *gs;
    MaliD3D12Shader                      *hs;
    MaliD3D12Shader                      *ds;
    MaliD3D12RootSignature               *root_sig;
    MaliD3D12BlendState                  *blend;
    MaliD3D12RasterizerState             *rasterizer;
    MaliD3D12DepthStencilState           *depth_stencil;
    MaliD3D12ElementLayout               *layout;
    UINT                                  sample_mask;
    D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE ib_strip_cut;
    D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE      topology_type;
    UINT                                  num_render_targets;
    DXGI_FORMAT                           rtv_formats[MALI_D3D12_MAX_RTVS];
    DXGI_FORMAT                           dsv_format;
    DXGI_SAMPLE_DESC                      sample_desc;
    UINT                                  node_mask;
    uint64_t                              pso_hash;
} MaliD3D12PipelineState;

typedef struct MaliD3D12QueryHeap {
    MaliD3D12Device         *dev;
    D3D12DDI_QUERY_HEAP_TYPE type;
    UINT                     count;
    UINT                     node_mask;
    MaliGpuBo                results_bo;
    bool                     has_bo;
} MaliD3D12QueryHeap;

typedef struct MaliD3D12CommandSignature {
    MaliD3D12Device                *dev;
    UINT                            byte_stride;
    UINT                            num_args;
    D3D12DDI_INDIRECT_ARGUMENT_DESC *args;
    MaliD3D12RootSignature         *root_sig;
    UINT                            node_mask;
} MaliD3D12CommandSignature;

typedef struct MaliD3D12Fence {
    MaliD3D12Device     *dev;
    UINT                 fence_count;
    D3D12DDI_FENCE_FLAGS flags;
    uint64_t             value_va;
    uint64_t             monitored_va;
    uint64_t             signaled_value;
    uint64_t             completed_value;
} MaliD3D12Fence;

typedef enum MaliD3D12CmdOp {
    MALI_D3D12_CMD_NOP = 0,
    MALI_D3D12_CMD_BARRIER,
    MALI_D3D12_CMD_CLEAR_RTV,
    MALI_D3D12_CMD_CLEAR_DSV,
    MALI_D3D12_CMD_CLEAR_UAV_UINT,
    MALI_D3D12_CMD_CLEAR_UAV_FLOAT,
    MALI_D3D12_CMD_COPY_BUFFER,
    MALI_D3D12_CMD_COPY_TEXTURE,
    MALI_D3D12_CMD_COPY_RESOURCE,
    MALI_D3D12_CMD_RESOLVE,
    MALI_D3D12_CMD_DRAW,
    MALI_D3D12_CMD_DRAW_INDEXED,
    MALI_D3D12_CMD_DISPATCH,
    MALI_D3D12_CMD_EXECUTE_INDIRECT,
    MALI_D3D12_CMD_QUERY_BEGIN,
    MALI_D3D12_CMD_QUERY_END,
    MALI_D3D12_CMD_QUERY_RESOLVE,
    MALI_D3D12_CMD_BLT
} MaliD3D12CmdOp;

typedef struct MaliD3D12CmdPacket {
    MaliD3D12CmdOp op;
    union {
        struct {
            D3D12DDI_RESOURCE_BARRIER_TYPE type;
            MaliD3D12Resource             *resource;
            D3D12DDI_RESOURCE_STATES       state_before;
            D3D12DDI_RESOURCE_STATES       state_after;
        } barrier;
        struct {
            MaliD3D12Resource *rtv_res;
            DXGI_FORMAT        format;
            float              color[4];
        } clear_rtv;
        struct {
            MaliD3D12Resource *dsv_res;
            UINT               clear_flags;
            float              depth;
            UINT8              stencil;
        } clear_dsv;
        struct {
            MaliD3D12Resource *uav_res;
            UINT               values_u[4];
            float              values_f[4];
        } clear_uav;
        struct {
            MaliD3D12Resource *dst;
            UINT64             dst_offset;
            MaliD3D12Resource *src;
            UINT64             src_offset;
            UINT64             num_bytes;
        } copy_buf;
        struct {
            MaliD3D12Resource *dst;
            MaliD3D12Resource *src;
            UINT               dst_x;
            UINT               dst_y;
            UINT               dst_z;
        } copy_tex;
        struct {
            MaliD3D12PipelineState    *pso;
            MaliD3D12Resource         *rtv0;
            MaliD3D12Resource         *extra_rtvs[7];
            uint8_t                    num_rtvs;
            MaliD3D12Resource         *dsv;
            DXGI_FORMAT                dsv_format;
            D3D12DDI_PRIMITIVE_TOPOLOGY topology;
            UINT                       vertex_or_index_count;
            UINT                       instance_count;
            UINT                       start_vertex_or_index;
            INT                        base_vertex;
            UINT                       start_instance;
            uint64_t                   ib_va;
            DXGI_FORMAT                ib_format;
            uint64_t                   vb0_va;
            uint32_t                   vb0_stride;
            uint32_t                   vb0_size;
            bool                       has_scissor;
            D3D12DDI_RECT              scissor;
            uint16_t                   max_tile_x;
            uint16_t                   max_tile_y;
            uint64_t                   fau_va;
        } draw;
        struct {
            MaliD3D12PipelineState *pso;
            UINT                    groups_x;
            UINT                    groups_y;
            UINT                    groups_z;
            uint64_t                fau_va;
        } dispatch;
        struct {
            MaliD3D12CommandSignature *sig;
            UINT                       max_count;
            MaliD3D12Resource         *arg_res;
            UINT64                     arg_offset;
        } indirect;
        struct {
            MaliD3D12QueryHeap *heap;
            D3D12DDI_QUERY_TYPE type;
            UINT                start_index;
            UINT                count;
            MaliD3D12Resource  *dst_buf;
            UINT64              dst_offset;
        } query;
    } u;
} MaliD3D12CmdPacket;

typedef struct MaliD3D12CommandAllocator {
    MaliD3D12Device            *dev;
    D3D12DDI_COMMAND_LIST_TYPE  type;
    D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags;
    MaliD3D12CmdPacket         *packets;
    uint32_t                    packet_used;
    uint32_t                    packet_cap;
    MaliGpuBo                   jc_bo;
    bool                        has_jc_bo;
    uint32_t                    jc_cursor;
} MaliD3D12CommandAllocator;

typedef struct MaliD3D12RootBindings {
    MaliD3D12RootSignature        *root_sig;
    D3D12DDI_GPU_DESCRIPTOR_HANDLE tables[MALI_D3D12_MAX_ROOT_PARAMS];
    D3D12DDI_GPU_VIRTUAL_ADDRESS   root_va[MALI_D3D12_MAX_ROOT_PARAMS];
    uint32_t                       constants[MALI_D3D12_MAX_ROOT_CONSTANTS];
} MaliD3D12RootBindings;

typedef struct MaliD3D12CommandList {
    MaliD3D12Device            *dev;
    D3D12DDI_HRTCOMMANDLIST     rt_cmd_list;
    MaliD3D12CommandAllocator  *allocator;
    D3D12DDI_COMMAND_LIST_TYPE  type;
    D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags;
    UINT64                      id;
    D3D12DDI_COMMAND_LIST_FLAGS flags;
    UINT                        node_mask;
    bool                        closed;

    /* Slice of packets inside allocator (or owned fallback list if reset/bundle). */
    MaliD3D12CmdPacket         *packets;
    uint32_t                    packet_count;
    uint32_t                    packet_cap;

    /* Active recording state */
    MaliD3D12PipelineState          *pso;
    MaliD3D12RootBindings            gfx_root;
    MaliD3D12RootBindings            cmp_root;
    MaliD3D12DescriptorHeap         *desc_heaps[2];
    UINT                             num_desc_heaps;
    D3D12DDI_PRIMITIVE_TOPOLOGY      topology;
    D3D12DDI_VIEWPORT                viewports[MALI_D3D12_MAX_VIEWPORTS];
    UINT                             num_viewports;
    D3D12DDI_RECT                    scissors[MALI_D3D12_MAX_VIEWPORTS];
    UINT                             num_scissors;
    FLOAT                            blend_factor[4];
    UINT                             stencil_ref;
    D3D12DDI_INDEX_BUFFER_VIEW       ib_view;
    D3D12DDI_VERTEX_BUFFER_VIEW      vb_views[MALI_D3D12_MAX_VBS];
    D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW so_views[MALI_D3D12_MAX_SO_TARGETS];
    MaliD3D12DescriptorSlot         *rtvs[MALI_D3D12_MAX_RTVS];
    UINT                             num_rtvs;
    MaliD3D12DescriptorSlot         *dsv;
    MaliD3D12Resource               *pred_res;
    UINT64                           pred_offset;
    D3D12DDI_PREDICATION_OP          pred_op;
    UINT64                           last_marker;
} MaliD3D12CommandList;

typedef struct MaliD3D12CommandQueue {
    MaliD3D12Device            *dev;
    D3D12DDI_HRTCOMMANDQUEUE    rt_queue;
    D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags;
    UINT                        node_mask;
    MaliGpuFence                last_fence;
    uint64_t                    submitted_lists;
    uint64_t                    submitted_draws;
    uint64_t                    submitted_dispatches;
    uint64_t                    submitted_copies;
    uint64_t                    barriers_flushed;
    uint64_t                    fence_signals;
    uint64_t                    fence_waits;
} MaliD3D12CommandQueue;

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_D3D12_H */
