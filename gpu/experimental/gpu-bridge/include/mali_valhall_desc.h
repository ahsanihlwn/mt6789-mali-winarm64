/* SPDX-License-Identifier: MIT */
/*
 * mali_valhall_desc.h - Hardware-accurate ARM Mali-G57 MC2 (Valhall v9, JM)
 * descriptor encoders derived directly from Mesa panfrost/genxml/v9.xml
 * and verified against wddm/src/PresentCopyJob.c.
 */
#ifndef MALI_EXP_VALHALL_DESC_H
#define MALI_EXP_VALHALL_DESC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Exact descriptor byte sizes & alignments from Valhall v9.xml. */
#define MALI_V9_SHADER_PROGRAM_BYTES   32u
#define MALI_V9_BLEND_BYTES            16u
#define MALI_V9_DEPTH_STENCIL_BYTES    32u
#define MALI_V9_SAMPLER_BYTES          32u
#define MALI_V9_TEXTURE_BYTES          32u
#define MALI_V9_PLANE_BYTES            32u
#define MALI_V9_TILER_HEAP_BYTES       32u
#define MALI_V9_TILER_CONTEXT_BYTES   192u
#define MALI_V9_SHADER_ENV_BYTES       64u
#define MALI_V9_DRAW_DCD_BYTES        128u
#define MALI_V9_FRAMEBUFFER_BYTES     128u /* 64B Parameters + 64B Padding */
#define MALI_V9_RENDER_TARGET_BYTES    64u
#define MALI_V9_LOCAL_STORAGE_BYTES    32u
#define MALI_V9_ATTRIBUTE_BYTES        32u
#define MALI_V9_BUFFER_BYTES           32u
#define MALI_V9_RESOURCE_BYTES         16u
#define MALI_V9_ZS_CRC_BYTES           64u

/* v9.xml: ZS Format (Depth/Stencil writeback) */
typedef enum MaliV9ZsFormat {
    MALI_V9_ZS_D16   = 1u,
    MALI_V9_ZS_D24   = 2u,
    MALI_V9_ZS_D24X8 = 4u,
    MALI_V9_ZS_D24S8 = 5u,
    MALI_V9_ZS_D32   = 14u
} MaliV9ZsFormat;

/* v9.xml: Descriptor Type */
typedef enum MaliV9DescType {
    MALI_V9_DESC_NULL          = 0u,
    MALI_V9_DESC_SAMPLER       = 1u,
    MALI_V9_DESC_TEXTURE       = 2u,
    MALI_V9_DESC_ATTRIBUTE     = 5u,
    MALI_V9_DESC_DEPTH_STENCIL = 7u,
    MALI_V9_DESC_SHADER        = 8u,
    MALI_V9_DESC_BUFFER        = 9u,
    MALI_V9_DESC_PLANE         = 10u
} MaliV9DescType;

/* v9.xml: Shader stage */
typedef enum MaliV9ShaderStage {
    MALI_V9_STAGE_COMPUTE  = 1u,
    MALI_V9_STAGE_FRAGMENT = 2u,
    MALI_V9_STAGE_VERTEX   = 3u
} MaliV9ShaderStage;

/* v9.xml: Shader Register Allocation */
typedef enum MaliV9RegAlloc {
    MALI_V9_REG_ALLOC_64_PER_THREAD = 0u,
    MALI_V9_REG_ALLOC_32_PER_THREAD = 2u
} MaliV9RegAlloc;

/* v9.xml: Flush to zero mode */
typedef enum MaliV9FtzMode {
    MALI_V9_FTZ_PRESERVE = 0u,
    MALI_V9_FTZ_DX11     = 1u,
    MALI_V9_FTZ_ALWAYS   = 2u,
    MALI_V9_FTZ_ABRUPT   = 3u
} MaliV9FtzMode;

/* v9.xml: Draw Mode */
typedef enum MaliV9DrawMode {
    MALI_V9_DRAW_NONE           = 0u,
    MALI_V9_DRAW_POINTS         = 1u,
    MALI_V9_DRAW_LINES          = 2u,
    MALI_V9_DRAW_LINES_ADJ      = 3u,
    MALI_V9_DRAW_LINE_STRIP     = 4u,
    MALI_V9_DRAW_LINE_STRIP_ADJ = 5u,
    MALI_V9_DRAW_LINE_LOOP      = 6u,
    MALI_V9_DRAW_TRIANGLES      = 8u,
    MALI_V9_DRAW_TRIANGLES_ADJ  = 9u,
    MALI_V9_DRAW_TRIANGLE_STRIP = 10u,
    MALI_V9_DRAW_TRIANGLE_STRIP_ADJ = 11u,
    MALI_V9_DRAW_TRIANGLE_FAN   = 12u
} MaliV9DrawMode;

/* v9.xml: Func */
typedef enum MaliV9Func {
    MALI_V9_FUNC_NEVER   = 0u,
    MALI_V9_FUNC_LESS    = 1u,
    MALI_V9_FUNC_EQUAL   = 2u,
    MALI_V9_FUNC_LEQUAL  = 3u,
    MALI_V9_FUNC_GREATER = 4u,
    MALI_V9_FUNC_NOTEQUAL= 5u,
    MALI_V9_FUNC_GEQUAL  = 6u,
    MALI_V9_FUNC_ALWAYS  = 7u
} MaliV9Func;

/* v9.xml: Stencil Op */
typedef enum MaliV9StencilOp {
    MALI_V9_STENCIL_KEEP      = 0u,
    MALI_V9_STENCIL_REPLACE   = 1u,
    MALI_V9_STENCIL_ZERO      = 2u,
    MALI_V9_STENCIL_INVERT    = 3u,
    MALI_V9_STENCIL_INCR_WRAP = 4u,
    MALI_V9_STENCIL_DECR_WRAP = 5u,
    MALI_V9_STENCIL_INCR_SAT  = 6u,
    MALI_V9_STENCIL_DECR_SAT  = 7u
} MaliV9StencilOp;

/* v9.xml: Block Format */
typedef enum MaliV9BlockFormat {
    MALI_V9_BLOCK_NO_WRITE      = 0u,
    MALI_V9_BLOCK_U_INTERLEAVED = 1u,
    MALI_V9_BLOCK_LINEAR        = 2u,
    MALI_V9_BLOCK_AFBC          = 12u
} MaliV9BlockFormat;

/* v9.xml: Color Buffer Internal Format */
typedef enum MaliV9InternalColorFmt {
    MALI_V9_IFMT_RAW      = 0u,
    MALI_V9_IFMT_R8G8B8A8 = 1u,
    MALI_V9_IFMT_R10G10B10A2 = 2u,
    MALI_V9_IFMT_R5G6B5A0 = 5u,
    MALI_V9_IFMT_R16F     = 16u,
    MALI_V9_IFMT_RG16F    = 17u,
    MALI_V9_IFMT_RGBA16F  = 18u,
    MALI_V9_IFMT_RAW32    = 34u,
    MALI_V9_IFMT_RAW64    = 35u,
    MALI_V9_IFMT_RAW128   = 36u
} MaliV9InternalColorFmt;

/* v9.xml: Color Format (writeback) */
typedef enum MaliV9WritebackFmt {
    MALI_V9_WBFMT_RAW32     = 3u,
    MALI_V9_WBFMT_RAW64     = 5u,
    MALI_V9_WBFMT_RAW128    = 7u,
    MALI_V9_WBFMT_R8        = 16u,
    MALI_V9_WBFMT_R8G8      = 17u,
    MALI_V9_WBFMT_R8G8B8A8  = 19u,
    MALI_V9_WBFMT_R5G6B5    = 21u,
    MALI_V9_WBFMT_R10G10B10A2 = 24u,
    MALI_V9_WBFMT_RGBA16F   = 19u /* Float Color Format RGBA16F = 19 */
} MaliV9WritebackFmt;

/* v9.xml: Channel swizzle helper (4 x 3-bit channels, R=0,G=1,B=2,A=3,0=4,1=5) */
#define MALI_V9_SWIZZLE(c0, c1, c2, c3) \
    (((uint32_t)(c0) & 7u) | (((uint32_t)(c1) & 7u) << 3) | \
     (((uint32_t)(c2) & 7u) << 6) | (((uint32_t)(c3) & 7u) << 9))
#define MALI_V9_SWIZZLE_RGBA MALI_V9_SWIZZLE(0u, 1u, 2u, 3u)
#define MALI_V9_SWIZZLE_BGRA MALI_V9_SWIZZLE(2u, 1u, 0u, 3u)

/* Preload bitmask helpers (R48..R63 -> bits 0..15, v9.xml:911) */
#define MALI_V9_PRELOAD_R55 (1u << 7)
#define MALI_V9_PRELOAD_R56 (1u << 8)
#define MALI_V9_PRELOAD_R57 (1u << 9)
#define MALI_V9_PRELOAD_R58 (1u << 10)
#define MALI_V9_PRELOAD_R59 (1u << 11)
#define MALI_V9_PRELOAD_R60 (1u << 12)
#define MALI_V9_PRELOAD_R61 (1u << 13)
#define MALI_V9_PRELOAD_R62 (1u << 14)
#define MALI_V9_PRELOAD_R63 (1u << 15)

/* --- Input parameter structs for each hardware descriptor --- */

typedef struct MaliV9ShaderProgramParams {
    MaliV9ShaderStage stage;
    MaliV9RegAlloc    reg_alloc;
    MaliV9FtzMode     ftz_mode;
    uint16_t          preload_mask;
    uint64_t          binary_va;
    bool              suppress_nan;
    bool              suppress_inf;
    bool              requires_helper_threads;
} MaliV9ShaderProgramParams;

typedef struct MaliV9BlendParams {
    uint8_t  rt_index;          /* 0..7 */
    uint8_t  color_write_mask;  /* RGBA 4-bit mask (0xF = all) */
    bool     enable;            /* false -> opaque/bypass */
    bool     srgb;
    bool     load_destination;
    uint16_t constant_alpha;    /* 16-bit unorm */
    uint32_t internal_format;   /* Pixel Format for Internal Conversion */
} MaliV9BlendParams;

typedef struct MaliV9DepthStencilParams {
    bool            depth_enable;
    bool            depth_write_enable;
    MaliV9Func      depth_func;
    bool            depth_bias_enable;
    float           depth_units;
    float           depth_factor;
    float           depth_bias_clamp;
    bool            stencil_enable;
    MaliV9Func      front_func;
    MaliV9StencilOp front_sfail;
    MaliV9StencilOp front_dfail;
    MaliV9StencilOp front_dpass;
    MaliV9Func      back_func;
    MaliV9StencilOp back_sfail;
    MaliV9StencilOp back_dfail;
    MaliV9StencilOp back_dpass;
    uint8_t         front_write_mask;
    uint8_t         back_write_mask;
    uint8_t         front_value_mask;
    uint8_t         back_value_mask;
    uint8_t         front_ref;
    uint8_t         back_ref;
} MaliV9DepthStencilParams;

typedef struct MaliV9RenderTargetParams {
    uint32_t               internal_offset; /* bytes, multiple of 16 */
    MaliV9InternalColorFmt internal_format;
    MaliV9WritebackFmt     writeback_format;
    MaliV9BlockFormat      block_format;
    uint32_t               swizzle;         /* MALI_V9_SWIZZLE(...) */
    bool                   write_enable;
    bool                   srgb;
    bool                   clean_tile_write;
    uint64_t               base_va;
    uint32_t               row_stride;
    uint32_t               surface_stride;
    uint32_t               clear_color[4];
} MaliV9RenderTargetParams;

typedef struct MaliV9FramebufferParams {
    uint16_t width;
    uint16_t height;
    uint16_t bound_min_x;
    uint16_t bound_min_y;
    uint16_t bound_max_x;
    uint16_t bound_max_y;
    uint8_t  sample_count;       /* 1, 4, 8 */
    uint8_t  tile_size;          /* 16 (standard) */
    uint8_t  rt_count;           /* 1..8 */
    uint32_t color_buf_alloc;    /* bytes (multiple of 1024, e.g. 4096) */
    bool     has_zs_crc;
    bool     z_write_enable;
    bool     s_write_enable;
    float    z_clear;
    uint8_t  s_clear;
    uint64_t tiler_ctx_va;
    uint64_t sample_locations_va;
} MaliV9FramebufferParams;

typedef struct MaliV9SamplerParams {
    uint8_t wrap_s;           /* v9.xml Wrap Mode (8=Repeat, 9=ClampToEdge, 11=ClampToBorder, 12=Mirror) */
    uint8_t wrap_t;
    uint8_t wrap_r;
    bool    minify_nearest;
    bool    magnify_nearest;
    uint8_t mipmap_mode;      /* 0=Nearest, 1=None, 3=Trilinear */
    uint8_t max_anisotropy;   /* 1..16 */
    uint8_t compare_func;     /* MaliV9Func */
    bool    normalized_coords;
    float   border_color[4];
} MaliV9SamplerParams;

typedef struct MaliV9TextureParams {
    uint8_t  dimension;       /* 0=Cube, 1=1D, 2=2D, 3=3D */
    uint32_t pixel_format;    /* 22-bit Valhall v9 Pixel Format */
    uint16_t width;
    uint16_t height;
    uint16_t depth;
    uint16_t array_size;
    uint8_t  mip_levels;
    uint8_t  sample_count;    /* 1, 2, 4, 8 */
    uint32_t swizzle;
    uint64_t plane_va;        /* GPU VA of Generic Plane descriptor array */
    bool     normalize_coords;
} MaliV9TextureParams;

typedef struct MaliV9GenericPlaneParams {
    uint8_t  clump_ordering;  /* 1=U-Interleaved, 2=Linear */
    uint8_t  clump_format;    /* 0=RAW8, 1=RAW16, 2=RAW32, 3=RAW64, 4=RAW128 */
    uint32_t size_bytes;
    uint64_t base_va;
    uint32_t row_stride;
    uint32_t slice_stride;
} MaliV9GenericPlaneParams;

typedef struct MaliV9TilerHeapParams {
    uint32_t size_bytes;      /* 4096-byte aligned */
    uint64_t base_va;
    uint64_t bottom_va;
    uint64_t top_va;
    uint8_t  chunk_size_code; /* 0=256K, 1=512K, 2=1M, 3=2M */
} MaliV9TilerHeapParams;

typedef struct MaliV9TilerContextParams {
    uint64_t polygon_list_va;
    uint64_t heap_desc_va;
    uint16_t fb_width;
    uint16_t fb_height;
    uint16_t hierarchy_mask;  /* default 0x00FF */
    uint8_t  layer_count;     /* default 1 */
    bool     first_provoking_vertex;
} MaliV9TilerContextParams;

typedef struct MaliV9ShaderEnvParams {
    uint32_t attribute_offset;
    uint8_t  fau_count;       /* number of 64-bit FAU slots (0..64) */
    uint64_t resources_va;
    uint64_t shader_program_va;
    uint64_t thread_storage_va;
    uint64_t fau_va;
} MaliV9ShaderEnvParams;

typedef struct MaliV9DrawDcdParams {
    bool                  front_face_ccw;
    bool                  cull_front;
    bool                  cull_back;
    bool                  multisample_enable;
    bool                  alpha_to_coverage;
    uint16_t              sample_mask;
    uint8_t               rt_mask;
    uint64_t              vertex_array_va;
    uint16_t              vertex_packet_stride;
    uint16_t              vertex_attrib_stride;
    float                 min_z;
    float                 max_z;
    uint64_t              depth_stencil_va;
    uint64_t              blend_array_va;
    uint8_t               blend_count;
    uint64_t              occlusion_va;
    MaliV9ShaderEnvParams fragment_env;
} MaliV9DrawDcdParams;

typedef struct MaliV9AttributeParams {
    uint8_t  attribute_type;  /* 1=1D, 2=1D POT Divisor, 3=1D NPOT Divisor, 6=Vertex Packet */
    bool     offset_enable;
    uint32_t pixel_format;    /* 22-bit Valhall v9 Pixel Format */
    uint8_t  table;           /* Resource table index (0..63) */
    uint8_t  frequency;       /* 0=Vertex, 1=Instance */
    int32_t  offset;          /* Byte offset within vertex stride */
    uint32_t buffer_index;    /* Buffer descriptor index within table */
    uint32_t stride;          /* Vertex stride in bytes */
} MaliV9AttributeParams;

typedef struct MaliV9BufferParams {
    uint8_t  buffer_type;     /* 1=Simple, 2=TilerHeap, 3=Structure, 4=VertexPacket */
    uint32_t size_bytes;
    uint64_t address;
    uint32_t stride;
} MaliV9BufferParams;

typedef struct MaliV9ResourceParams {
    uint64_t address;              /* 56-bit GPU VA of descriptor table */
    bool     contains_descriptors;
    uint64_t size_bytes;
} MaliV9ResourceParams;

typedef struct MaliV9ZsTargetParams {
    MaliV9ZsFormat    write_format;
    MaliV9BlockFormat block_format; /* 2=Linear, 1=U-Interleaved */
    bool              clean_tile_write;
    uint64_t          base_va;
    uint32_t          row_stride;
    uint32_t          surface_stride;
} MaliV9ZsTargetParams;

/* --- Hardware descriptor packers (all return false on invalid params) --- */

bool     MaliV9PackShaderProgram(void *out_32b, const MaliV9ShaderProgramParams *p);
bool     MaliV9PackBlend(void *out_16b, const MaliV9BlendParams *p);
bool     MaliV9PackDepthStencil(void *out_32b, const MaliV9DepthStencilParams *p);
bool     MaliV9PackRenderTarget(void *out_64b, const MaliV9RenderTargetParams *p);
bool     MaliV9PackZsTarget(void *out_64b, const MaliV9ZsTargetParams *p);
bool     MaliV9PackFramebuffer(void *out_128b, const MaliV9FramebufferParams *p);
uint64_t MaliV9MakeFramebufferPointer(uint64_t fb_desc_va, uint8_t rt_count, bool has_zs_crc);
bool     MaliV9PackSampler(void *out_32b, const MaliV9SamplerParams *p);
bool     MaliV9PackTexture(void *out_32b, const MaliV9TextureParams *p);
bool     MaliV9PackGenericPlane(void *out_32b, const MaliV9GenericPlaneParams *p);
bool     MaliV9PackAttribute(void *out_32b, const MaliV9AttributeParams *p);
bool     MaliV9PackBuffer(void *out_32b, const MaliV9BufferParams *p);
bool     MaliV9PackResource(void *out_16b, const MaliV9ResourceParams *p);
bool     MaliV9PackTilerHeap(void *out_32b, const MaliV9TilerHeapParams *p);
bool     MaliV9PackTilerContext(void *out_192b, const MaliV9TilerContextParams *p);
bool     MaliV9PackShaderEnv(void *out_64b, const MaliV9ShaderEnvParams *p);
bool     MaliV9PackDrawDcd(void *out_128b, const MaliV9DrawDcdParams *p);
bool     MaliV9PackLocalStorage(void *out_32b, uint64_t tls_base_va, uint32_t tls_size_log2);

/* --- D3D -> Valhall v9 mapping helpers --- */

MaliV9DrawMode  MaliV9DrawModeFromD3DTopology(uint32_t d3d_topology);
MaliV9Func      MaliV9FuncFromD3DCompare(uint32_t d3d_cmp);
MaliV9StencilOp MaliV9StencilOpFromD3D(uint32_t d3d_op);
MaliV9ZsFormat  MaliV9ZsFmtFromDxgi(uint32_t dxgi_format);
bool            MaliV9RenderTargetFmtFromDxgi(uint32_t dxgi_format,
                                              MaliV9InternalColorFmt *out_ifmt,
                                              MaliV9WritebackFmt *out_wbfmt,
                                              uint32_t *out_swizzle,
                                              bool *out_srgb);

/* --- High-level 2304 B Valhall v9 IDVS Draw Bundle & 256 B Compute Bundle packers ---
 * Packs silicon-accurate 384B MALLOC_VERTEX_JOB (Type=11, with Indexed/Varying support) +
 * 128B FRAGMENT_JOB (Type=9) + Framebuffer + optional ZS_CRC_EXT + MRT RT0..RT7 +
 * Sample Locations + Depth/Stencil + Blend[0..7] + TLS + Tiler Heap + Tiler Context +
 * VS/PS Resource Tables (Vertex Attribute/Buffer + SRV Plane/Texture/Sampler). */
#define MALI_V9_DRAW_BUNDLE_BYTES    2304u
#define MALI_V9_COMPUTE_BUNDLE_BYTES  256u

typedef struct MaliV9DrawBundleArgs {
    uint32_t vertex_count;
    uint32_t instance_count;
    uint32_t d3d_topology;
    uint8_t  index_type;            /* 0=Non-Indexed, 1=U8, 2=U16, 3=U32 */
    int32_t  base_vertex_offset;
    uint32_t instance_offset;
    uint64_t indices_va;            /* GPU VA of Index Buffer when index_type != 0 */
    uint8_t  rt_count;              /* 0 or 1..8 (0 treated as 1) */
    uint16_t rt_width;
    uint16_t rt_height;
    uint32_t rt_dxgi_format;
    uint32_t rt_row_stride;
    uint64_t rt_base_va;
    uint64_t extra_rt_base_va[7];   /* MRT RT1..RT7 GPU VAs */
    uint32_t extra_rt_dxgi_format[7];
    uint32_t extra_rt_row_stride[7];
    uint64_t zs_base_va;            /* Optional Depth/Stencil target GPU VA (emits ZS_CRC_EXT) */
    uint32_t zs_row_stride;
    uint32_t zs_dxgi_format;
    uint64_t vb0_va;
    uint32_t vb0_stride;
    uint32_t vb0_size_bytes;
    uint64_t vs_spd_va;
    uint64_t varying_spd_va;        /* Optional Secondary Varying shader SPD VA */
    uint16_t varying_stride;        /* Varying output bytes per vertex when varying_spd_va != 0 */
    uint64_t ps_spd_va;
    uint64_t fau_va;                /* VS (and fallback PS) FAU uniform buffer VA */
    uint64_t ps_fau_va;             /* Optional dedicated PS FAU uniform buffer VA */
    bool     rt_clear_enable;       /* Set true only when clearing RT via hardware tile clear */
    uint32_t rt_clear_color[4];     /* Hardware tile clear color words when rt_clear_enable=true */
    uint64_t srv0_base_va;          /* Optional PS SRV0 texture base VA */
    uint16_t srv0_width;
    uint16_t srv0_height;
    uint32_t srv0_row_stride;
    uint32_t srv0_dxgi_format;
    bool     sampler0_nearest;
    uint64_t tiler_heap_bo_va;      /* Dedicated 256 KiB Tiler Heap GPU VA (4 KiB aligned) */
    uint32_t tiler_heap_bo_bytes;
    uint64_t polygon_list_bo_va;    /* Dedicated 64 KiB Polygon List GPU VA (4 KiB aligned) */
    bool     use_scissor;
    uint16_t scissor_min_x;
    uint16_t scissor_min_y;
    uint16_t scissor_max_x;         /* inclusive */
    uint16_t scissor_max_y;         /* inclusive */
    bool     blend_enable;
    uint8_t  color_write_mask;
    bool     depth_enable;
    bool     depth_write_enable;
    uint32_t d3d_depth_func;
    bool     cull_front;
    bool     cull_back;
    bool     front_ccw;
} MaliV9DrawBundleArgs;

typedef struct MaliV9ComputeBundleArgs {
    uint32_t wg_x;
    uint32_t wg_y;
    uint32_t wg_z;
    uint32_t groups_x;
    uint32_t groups_y;
    uint32_t groups_z;
    uint64_t cs_spd_va;
    uint64_t fau_va;
    uint64_t uav0_va;               /* Optional inline FAU u3 (UAV0 base VA) */
    uint64_t srv0_va;               /* Optional inline FAU u4 (SRV0 base VA) */
} MaliV9ComputeBundleArgs;

bool MaliV9BuildDrawBundle(void *slice_cpu_1024b, uint64_t slice_gpu_va,
                           const MaliV9DrawBundleArgs *args,
                           uint64_t *out_tiler_jc_va,
                           uint64_t *out_frag_jc_va);

bool MaliV9BuildComputeBundle(void *slice_cpu_256b, uint64_t slice_gpu_va,
                              const MaliV9ComputeBundleArgs *args,
                              uint64_t *out_compute_jc_va);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_VALHALL_DESC_H */
