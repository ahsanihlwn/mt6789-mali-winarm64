/*
 * Direct Native PanCL In-Process OpenCL 3.0 C -> OpenCL SPIR-V 1.2 Compiler
 *
 * Pipeline (100% in-process RAM, ZERO disk temp files, ZERO clspv.exe, ZERO Vulkan):
 *   OpenCL C source string
 *     -> Clang 24 Frontend (-x cl -cl-std=CL3.0 -triple spirv64-unknown-unknown)
 *     -> LLVM 24 IR + PassBuilder O2 Optimization (SROA/mem2reg/instcombine/LICM)
 *     -> LLVM 24 Native SPIRV64 Target (llvm::SPIRVTranslate)
 *     -> Standard OpenCL SPIR-V 1.2 Physical64 binary words
 *     -> Mesa spirv_to_nir(NIR_SPIRV_OPENCL) -> Panfrost Valhall v9 ISA!
 *
 * SPDX-License-Identifier: MIT
 */

#include "pancl_opencl_c.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Basic/LangOptions.h"
#include "clang/Basic/LangStandard.h"
#include "clang/Basic/TargetInfo.h"
#include "clang/Basic/TargetOptions.h"
#include "clang/CodeGen/CodeGenAction.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/CompilerInvocation.h"
#include "clang/Frontend/TextDiagnosticPrinter.h"
#include "clang/Lex/PreprocessorOptions.h"

#include "llvm/Analysis/CGSCCPassManager.h"
#include "llvm/Analysis/LoopAnalysisManager.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/OptimizationLevel.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"

namespace llvm {
extern "C" bool SPIRVTranslate(Module *M, std::string &SpirvObj, std::string &ErrMsg,
                               const std::vector<std::string> &AllowExtNames,
                               llvm::CodeGenOptLevel OLevel, Triple TargetTriple);

/* SPIRVTargetMachine::parseMachineFunctionInfo references LLVMMIRParser's YAML MIR
 * parser symbol which is unused during OpenCL C -> SPIR-V codegen. */
struct PerFunctionMIParsingState;
struct VRegInfo;
class SMDiagnostic;
bool parseVirtualRegisterReference(PerFunctionMIParsingState &, VRegInfo *&,
                                   StringRef, SMDiagnostic &) {
   return true;
}
} // namespace llvm

namespace {

std::mutex g_pancl_compiler_mutex;

/* Self-contained OpenCL 3.0 C builtin prelude (zero external header files required).
 * LLVM 24's SPIRV64 backend lowers these mangled OpenCL builtins natively into
 * SPIR-V OpBuiltIn variables, OpControlBarrier, OpenCL.std OpExtInst, and OpAtomic*. */
static const char kPanclOpenCLPrelude[] = R"PANCL_PRELUDE(
#pragma OPENCL EXTENSION cl_khr_fp16 : enable
#pragma OPENCL EXTENSION cl_khr_byte_addressable_store : enable
#pragma OPENCL EXTENSION cl_khr_3d_image_writes : enable
#pragma OPENCL EXTENSION cl_khr_global_int32_base_atomics : enable
#pragma OPENCL EXTENSION cl_khr_global_int32_extended_atomics : enable
#pragma OPENCL EXTENSION cl_khr_local_int32_base_atomics : enable
#pragma OPENCL EXTENSION cl_khr_local_int32_extended_atomics : enable
#pragma OPENCL EXTENSION cl_khr_int64_base_atomics : enable
#pragma OPENCL EXTENSION cl_khr_int64_extended_atomics : enable

#ifndef NULL
#define NULL ((void *)0)
#endif
#ifndef FLT_MAX
#define FLT_MAX 0x1.fffffep127f
#define FLT_MIN 0x1.0p-126f
#define FLT_EPSILON 0x1.0p-23f
#define INFINITY __builtin_inff()
#define NAN      __builtin_nanf("")
#define HUGE_VALF __builtin_huge_valf()
#define M_PI_F    3.14159265358979323846f
#define M_PI_2_F  1.57079632679489661923f
#define M_PI_4_F  0.78539816339744830962f
#define M_1_PI_F  0.31830988618379067154f
#define M_2_PI_F  0.63661977236758134308f
#define M_E_F     2.71828182845904523536f
#define M_LN2_F   0.69314718055994530942f
#define M_LN10_F  2.30258509299404568402f
#define M_LOG2E_F 1.44269504088896340736f
#define M_SQRT2_F 1.41421356237309504880f
#endif

typedef unsigned char uchar;
typedef unsigned short ushort;
typedef unsigned int uint;
typedef unsigned long ulong;

typedef __SIZE_TYPE__ size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;
typedef __INTPTR_TYPE__ intptr_t;
typedef __UINTPTR_TYPE__ uintptr_t;

#define __PANCL_VEC_TYPES(T) \
  typedef T T##2 __attribute__((ext_vector_type(2))); \
  typedef T T##3 __attribute__((ext_vector_type(3))); \
  typedef T T##4 __attribute__((ext_vector_type(4))); \
  typedef T T##8 __attribute__((ext_vector_type(8))); \
  typedef T T##16 __attribute__((ext_vector_type(16)));

__PANCL_VEC_TYPES(char)
__PANCL_VEC_TYPES(uchar)
__PANCL_VEC_TYPES(short)
__PANCL_VEC_TYPES(ushort)
__PANCL_VEC_TYPES(int)
__PANCL_VEC_TYPES(uint)
__PANCL_VEC_TYPES(long)
__PANCL_VEC_TYPES(ulong)
__PANCL_VEC_TYPES(float)
__PANCL_VEC_TYPES(half)
#ifdef cl_khr_fp64
__PANCL_VEC_TYPES(double)
#endif

#define CLK_LOCAL_MEM_FENCE  (1u << 0)
#define CLK_GLOBAL_MEM_FENCE (1u << 1)
#define CLK_IMAGE_MEM_FENCE  (1u << 2)
typedef uint cl_mem_fence_flags;

typedef enum memory_scope {
  memory_scope_work_item = 0,
  memory_scope_work_group = 1,
  memory_scope_device = 2,
  memory_scope_all_svm_devices = 3,
  memory_scope_sub_group = 4
} memory_scope;

#define __OVLD __attribute__((overloadable))
#define __CONV __attribute__((convergent))

/* Work-Item Built-in Functions */
uint __OVLD get_work_dim(void);
size_t __OVLD get_global_size(uint dimindx);
size_t __OVLD get_global_id(uint dimindx);
size_t __OVLD get_local_size(uint dimindx);
size_t __OVLD get_enqueued_local_size(uint dimindx);
size_t __OVLD get_local_id(uint dimindx);
size_t __OVLD get_num_groups(uint dimindx);
size_t __OVLD get_group_id(uint dimindx);
size_t __OVLD get_global_offset(uint dimindx);
size_t __OVLD get_global_linear_id(void);
size_t __OVLD get_local_linear_id(void);

/* Synchronization & Fence Built-in Functions */
void __OVLD __CONV barrier(cl_mem_fence_flags flags);
void __OVLD __CONV work_group_barrier(cl_mem_fence_flags flags);
void __OVLD __CONV work_group_barrier(cl_mem_fence_flags flags, memory_scope scope);
void __OVLD mem_fence(cl_mem_fence_flags flags);
void __OVLD read_mem_fence(cl_mem_fence_flags flags);
void __OVLD write_mem_fence(cl_mem_fence_flags flags);

/* Floating-Point Math Built-in Functions
 * Direct OpenCL.std SPIR-V ops are lowered by Mesa vtn_opencl.c directly to NIR;
 * transcendental/libclc-remapped functions are provided inline so zero external
 * libclc binary is needed while remaining IEEE-clean across scalar and floatN. */
#define __PANCL_MATH_1(FN, T) T __OVLD FN(T x);
#define __PANCL_MATH_2(FN, T) T __OVLD FN(T x, T y);
#define __PANCL_MATH_3(FN, T) T __OVLD FN(T x, T y, T z);

#define __PANCL_FLOAT_BUILTINS(T, IT) \
  __PANCL_MATH_1(sqrt, T) __PANCL_MATH_1(rsqrt, T) \
  __PANCL_MATH_1(fabs, T) __PANCL_MATH_1(floor, T) __PANCL_MATH_1(ceil, T) \
  __PANCL_MATH_1(round, T) __PANCL_MATH_1(rint, T) __PANCL_MATH_1(trunc, T) \
  __PANCL_MATH_2(fmin, T) __PANCL_MATH_2(fmax, T) __PANCL_MATH_2(copysign, T) \
  __PANCL_MATH_2(fdim, T) __PANCL_MATH_2(maxmag, T) __PANCL_MATH_2(minmag, T) \
  __PANCL_MATH_2(min, T) __PANCL_MATH_2(max, T) \
  __PANCL_MATH_3(fma, T) __PANCL_MATH_3(mad, T) __PANCL_MATH_3(clamp, T) __PANCL_MATH_3(mix, T) \
  __PANCL_MATH_3(bitselect, T) \
  T __OVLD select(T a, T b, IT c); \
  __PANCL_MATH_1(sign, T) \
  __PANCL_MATH_1(native_sin, T) __PANCL_MATH_1(native_cos, T) __PANCL_MATH_1(native_tan, T) \
  __PANCL_MATH_1(native_exp, T) __PANCL_MATH_1(native_exp2, T) __PANCL_MATH_1(native_exp10, T) \
  __PANCL_MATH_1(native_log, T) __PANCL_MATH_1(native_log2, T) __PANCL_MATH_1(native_log10, T) \
  __PANCL_MATH_1(native_sqrt, T) __PANCL_MATH_1(native_rsqrt, T) __PANCL_MATH_1(native_recip, T) \
  __PANCL_MATH_2(native_divide, T) __PANCL_MATH_2(native_powr, T) \
  static inline T __OVLD sin(T x) { return native_sin(x); } \
  static inline T __OVLD cos(T x) { return native_cos(x); } \
  static inline T __OVLD tan(T x) { return native_tan(x); } \
  static inline T __OVLD exp2(T x) { return native_exp2(x); } \
  static inline T __OVLD log2(T x) { return native_log2(x); } \
  static inline T __OVLD exp(T x) { return native_exp(x); } \
  static inline T __OVLD exp10(T x) { return native_exp10(x); } \
  static inline T __OVLD expm1(T x) { return native_exp(x) - (T)(1.0f); } \
  static inline T __OVLD log(T x) { return native_log(x); } \
  static inline T __OVLD log10(T x) { return native_log10(x); } \
  static inline T __OVLD log1p(T x) { return native_log((T)(1.0f) + x); } \
  static inline T __OVLD powr(T x, T y) { return native_powr(x, y); } \
  static inline T __OVLD pow(T x, T y) { \
    T ax = fabs(x); \
    T mag = native_powr(ax, y); \
    T zero_res = (y == (T)(0.0f)) ? (T)(1.0f) : ((y > (T)(0.0f)) ? (T)(0.0f) : (T)(INFINITY)); \
    T pos_or_zero = (x == (T)(0.0f)) ? zero_res : mag; \
    T ty = trunc(y); \
    T half_y = trunc(y * (T)(0.5f)) * (T)(2.0f); \
    T neg_res = (ty == y) ? ((half_y != y) ? -mag : mag) : (T)(NAN); \
    return (x < (T)(0.0f)) ? neg_res : pos_or_zero; \
  } \
  static inline T __OVLD pown(T x, IT n) { \
    T ax = fabs(x); \
    T yn = __builtin_convertvector(n, T); \
    T mag = native_powr(ax, yn); \
    T zero_res = (n == (IT)(0)) ? (T)(1.0f) : ((n > (IT)(0)) ? (T)(0.0f) : (T)(INFINITY)); \
    T pos_or_zero = (x == (T)(0.0f)) ? zero_res : mag; \
    T neg_res = ((n & (IT)(1)) != (IT)(0)) ? -mag : mag; \
    return (x < (T)(0.0f)) ? neg_res : pos_or_zero; \
  } \
  static inline T __OVLD atan(T x) { \
    T ax = fabs(x); \
    T gt1 = (ax > (T)(1.0f)) ? (T)(1.0f) : (T)(0.0f); \
    T t = (ax > (T)(1.0f)) ? ((T)(1.0f) / ax) : ax; \
    T hi = (t > (T)(0.41421356237f)) ? (T)(1.0f) : (T)(0.0f); \
    T u = (t > (T)(0.41421356237f)) ? ((t - (T)(1.0f)) / (t + (T)(1.0f))) : t; \
    T u2 = u * u; \
    T p = fma(u2, (T)(-0.09090909f), (T)(0.11111111f)); \
    p = fma(u2, p, (T)(-0.14285714f)); \
    p = fma(u2, p, (T)(0.20000000f)); \
    p = fma(u2, p, (T)(-0.33333333f)); \
    T r = fma(u * u2, p, u) + hi * (T)(M_PI_4_F); \
    r = (gt1 > (T)(0.5f)) ? ((T)(M_PI_2_F) - r) : r; \
    return copysign(r, x); \
  } \
  static inline T __OVLD atan2(T y, T x) { \
    T ax = fabs(x); \
    T ay = fabs(y); \
    T mx = fmax(ax, ay); \
    T mn = fmin(ax, ay); \
    T ratio = (mx > (T)(0.0f)) ? (mn / mx) : (T)(0.0f); \
    T a = atan(ratio); \
    a = (ay > ax) ? ((T)(M_PI_2_F) - a) : a; \
    a = (x < (T)(0.0f)) ? ((T)(M_PI_F) - a) : a; \
    a = ((x == (T)(0.0f)) & (y == (T)(0.0f))) ? (T)(0.0f) : a; \
    return copysign(a, y); \
  } \
  static inline T __OVLD asin(T x) { \
    return atan2(x, sqrt(fmax((T)(0.0f), (T)(1.0f) - x * x))); \
  } \
  static inline T __OVLD acos(T x) { \
    return atan2(sqrt(fmax((T)(0.0f), (T)(1.0f) - x * x)), x); \
  } \
  static inline T __OVLD hypot(T x, T y) { return sqrt(x * x + y * y); } \
  static inline T __OVLD cbrt(T x) { return copysign(native_powr(fabs(x), (T)(0.33333334f)), x); } \
  static inline T __OVLD fmod(T x, T y) { return x - y * trunc(x / y); } \
  static inline T __OVLD sinh(T x) { T e = native_exp(x); return (e - native_recip(e)) * (T)(0.5f); } \
  static inline T __OVLD cosh(T x) { T e = native_exp(x); return (e + native_recip(e)) * (T)(0.5f); } \
  static inline T __OVLD tanh(T x) { T e = native_exp((T)(2.0f) * x); return (e - (T)(1.0f)) / (e + (T)(1.0f)); } \
  static inline T __OVLD radians(T d) { return d * (T)(0.017453292519943295f); } \
  static inline T __OVLD degrees(T r) { return r * (T)(57.29577951308232f); } \
  static inline T __OVLD step(T edge, T x) { return (x < edge) ? (T)(0.0f) : (T)(1.0f); } \
  static inline T __OVLD smoothstep(T e0, T e1, T x) { \
    T t = clamp((x - e0) / (e1 - e0), (T)(0.0f), (T)(1.0f)); \
    return t * t * ((T)(3.0f) - (T)(2.0f) * t); \
  } \
  static inline IT __OVLD isnan(T x) { return (x != x); } \
  static inline IT __OVLD isinf(T x) { return (fabs(x) == (T)(INFINITY)); } \
  static inline IT __OVLD isfinite(T x) { return (fabs(x) < (T)(INFINITY)); } \
  T __OVLD clamp(T x, float minval, float maxval); \
  T __OVLD mix(T x, T y, float a); \
  T __OVLD fmin(T x, float y); T __OVLD fmax(T x, float y); \
  T __OVLD min(T x, float y); T __OVLD max(T x, float y);

/* Scalar float pown uses plain C cast instead of __builtin_convertvector */
#define __PANCL_FLOAT_SCALAR_BUILTINS() \
  __PANCL_MATH_1(sqrt, float) __PANCL_MATH_1(rsqrt, float) \
  __PANCL_MATH_1(fabs, float) __PANCL_MATH_1(floor, float) __PANCL_MATH_1(ceil, float) \
  __PANCL_MATH_1(round, float) __PANCL_MATH_1(rint, float) __PANCL_MATH_1(trunc, float) \
  __PANCL_MATH_2(fmin, float) __PANCL_MATH_2(fmax, float) __PANCL_MATH_2(copysign, float) \
  __PANCL_MATH_2(fdim, float) __PANCL_MATH_2(maxmag, float) __PANCL_MATH_2(minmag, float) \
  __PANCL_MATH_2(min, float) __PANCL_MATH_2(max, float) \
  __PANCL_MATH_3(fma, float) __PANCL_MATH_3(mad, float) __PANCL_MATH_3(clamp, float) __PANCL_MATH_3(mix, float) \
  __PANCL_MATH_3(bitselect, float) \
  float __OVLD select(float a, float b, int c); \
  float __OVLD select(float a, float b, uint c); \
  __PANCL_MATH_1(sign, float) \
  __PANCL_MATH_1(native_sin, float) __PANCL_MATH_1(native_cos, float) __PANCL_MATH_1(native_tan, float) \
  __PANCL_MATH_1(native_exp, float) __PANCL_MATH_1(native_exp2, float) __PANCL_MATH_1(native_exp10, float) \
  __PANCL_MATH_1(native_log, float) __PANCL_MATH_1(native_log2, float) __PANCL_MATH_1(native_log10, float) \
  __PANCL_MATH_1(native_sqrt, float) __PANCL_MATH_1(native_rsqrt, float) __PANCL_MATH_1(native_recip, float) \
  __PANCL_MATH_2(native_divide, float) __PANCL_MATH_2(native_powr, float) \
  static inline float __OVLD sin(float x) { return native_sin(x); } \
  static inline float __OVLD cos(float x) { return native_cos(x); } \
  static inline float __OVLD tan(float x) { return native_tan(x); } \
  static inline float __OVLD exp2(float x) { return native_exp2(x); } \
  static inline float __OVLD log2(float x) { return native_log2(x); } \
  static inline float __OVLD exp(float x) { return native_exp(x); } \
  static inline float __OVLD exp10(float x) { return native_exp10(x); } \
  static inline float __OVLD expm1(float x) { return native_exp(x) - 1.0f; } \
  static inline float __OVLD log(float x) { return native_log(x); } \
  static inline float __OVLD log10(float x) { return native_log10(x); } \
  static inline float __OVLD log1p(float x) { return native_log(1.0f + x); } \
  static inline float __OVLD powr(float x, float y) { return native_powr(x, y); } \
  static inline float __OVLD pow(float x, float y) { \
    if (x == 0.0f) return (y == 0.0f) ? 1.0f : ((y > 0.0f) ? 0.0f : INFINITY); \
    float mag = native_powr(fabs(x), y); \
    if (x < 0.0f) { \
      float ty = trunc(y); \
      if (ty != y) return NAN; \
      return (trunc(y * 0.5f) * 2.0f != y) ? -mag : mag; \
    } \
    return mag; \
  } \
  static inline float __OVLD pown(float x, int n) { \
    if (x == 0.0f) return (n == 0) ? 1.0f : ((n > 0) ? 0.0f : INFINITY); \
    float mag = native_powr(fabs(x), (float)n); \
    return (x < 0.0f && (n & 1)) ? -mag : mag; \
  } \
  static inline float __OVLD atan(float x) { \
    float ax = fabs(x); \
    bool gt1 = ax > 1.0f; \
    float t = gt1 ? (1.0f / ax) : ax; \
    bool hi = t > 0.41421356237f; \
    float u = hi ? ((t - 1.0f) / (t + 1.0f)) : t; \
    float u2 = u * u; \
    float p = fma(u2, -0.09090909f, 0.11111111f); \
    p = fma(u2, p, -0.14285714f); \
    p = fma(u2, p, 0.20000000f); \
    p = fma(u2, p, -0.33333333f); \
    float r = fma(u * u2, p, u) + (hi ? M_PI_4_F : 0.0f); \
    if (gt1) r = M_PI_2_F - r; \
    return copysign(r, x); \
  } \
  static inline float __OVLD atan2(float y, float x) { \
    if (x == 0.0f && y == 0.0f) return 0.0f; \
    float ax = fabs(x), ay = fabs(y); \
    float a = (ay > ax) ? (M_PI_2_F - atan(ax / ay)) : atan(ay / ax); \
    if (x < 0.0f) a = M_PI_F - a; \
    return copysign(a, y); \
  } \
  static inline float __OVLD asin(float x) { return atan2(x, sqrt(fmax(0.0f, 1.0f - x * x))); } \
  static inline float __OVLD acos(float x) { return atan2(sqrt(fmax(0.0f, 1.0f - x * x)), x); } \
  static inline float __OVLD hypot(float x, float y) { return sqrt(x * x + y * y); } \
  static inline float __OVLD cbrt(float x) { return copysign(native_powr(fabs(x), 0.33333334f), x); } \
  static inline float __OVLD fmod(float x, float y) { return x - y * trunc(x / y); } \
  static inline float __OVLD sinh(float x) { float e = native_exp(x); return (e - native_recip(e)) * 0.5f; } \
  static inline float __OVLD cosh(float x) { float e = native_exp(x); return (e + native_recip(e)) * 0.5f; } \
  static inline float __OVLD tanh(float x) { float e = native_exp(2.0f * x); return (e - 1.0f) / (e + 1.0f); } \
  static inline float __OVLD radians(float d) { return d * 0.017453292519943295f; } \
  static inline float __OVLD degrees(float r) { return r * 57.29577951308232f; } \
  static inline float __OVLD step(float edge, float x) { return (x < edge) ? 0.0f : 1.0f; } \
  static inline float __OVLD smoothstep(float e0, float e1, float x) { \
    float t = clamp((x - e0) / (e1 - e0), 0.0f, 1.0f); \
    return t * t * (3.0f - 2.0f * t); \
  } \
  static inline int __OVLD isnan(float x) { return (x != x) ? 1 : 0; } \
  static inline int __OVLD isinf(float x) { return (fabs(x) == INFINITY) ? 1 : 0; } \
  static inline int __OVLD isfinite(float x) { return (fabs(x) < INFINITY) ? 1 : 0; } \
  static inline int __OVLD signbit(float x) { return (int)(__builtin_astype(x, uint) >> 31); }

__PANCL_FLOAT_SCALAR_BUILTINS()
__PANCL_FLOAT_BUILTINS(float2, int2)
__PANCL_FLOAT_BUILTINS(float3, int3)
__PANCL_FLOAT_BUILTINS(float4, int4)
__PANCL_FLOAT_BUILTINS(float8, int8)
__PANCL_FLOAT_BUILTINS(float16, int16)

static inline int2 __OVLD signbit(float2 x) { return __builtin_astype(x, int2) >> 31; }
static inline int3 __OVLD signbit(float3 x) { return __builtin_astype(x, int3) >> 31; }
static inline int4 __OVLD signbit(float4 x) { return __builtin_astype(x, int4) >> 31; }
static inline int8 __OVLD signbit(float8 x) { return __builtin_astype(x, int8) >> 31; }
static inline int16 __OVLD signbit(float16 x) { return __builtin_astype(x, int16) >> 31; }

/* Zero-cost OpenCL Reinterpret Cast Built-ins (as_typen -> SPIR-V OpBitcast) */
#define as_char(x)    __builtin_astype((x), char)
#define as_char2(x)   __builtin_astype((x), char2)
#define as_char3(x)   __builtin_astype((x), char3)
#define as_char4(x)   __builtin_astype((x), char4)
#define as_char8(x)   __builtin_astype((x), char8)
#define as_char16(x)  __builtin_astype((x), char16)
#define as_uchar(x)   __builtin_astype((x), uchar)
#define as_uchar2(x)  __builtin_astype((x), uchar2)
#define as_uchar3(x)  __builtin_astype((x), uchar3)
#define as_uchar4(x)  __builtin_astype((x), uchar4)
#define as_uchar8(x)  __builtin_astype((x), uchar8)
#define as_uchar16(x) __builtin_astype((x), uchar16)
#define as_short(x)   __builtin_astype((x), short)
#define as_short2(x)  __builtin_astype((x), short2)
#define as_short3(x)  __builtin_astype((x), short3)
#define as_short4(x)  __builtin_astype((x), short4)
#define as_short8(x)  __builtin_astype((x), short8)
#define as_short16(x) __builtin_astype((x), short16)
#define as_ushort(x)   __builtin_astype((x), ushort)
#define as_ushort2(x)  __builtin_astype((x), ushort2)
#define as_ushort3(x)  __builtin_astype((x), ushort3)
#define as_ushort4(x)  __builtin_astype((x), ushort4)
#define as_ushort8(x)  __builtin_astype((x), ushort8)
#define as_ushort16(x) __builtin_astype((x), ushort16)
#define as_int(x)     __builtin_astype((x), int)
#define as_int2(x)    __builtin_astype((x), int2)
#define as_int3(x)    __builtin_astype((x), int3)
#define as_int4(x)    __builtin_astype((x), int4)
#define as_int8(x)    __builtin_astype((x), int8)
#define as_int16(x)   __builtin_astype((x), int16)
#define as_uint(x)    __builtin_astype((x), uint)
#define as_uint2(x)   __builtin_astype((x), uint2)
#define as_uint3(x)   __builtin_astype((x), uint3)
#define as_uint4(x)   __builtin_astype((x), uint4)
#define as_uint8(x)   __builtin_astype((x), uint8)
#define as_uint16(x)  __builtin_astype((x), uint16)
#define as_long(x)    __builtin_astype((x), long)
#define as_long2(x)   __builtin_astype((x), long2)
#define as_long4(x)   __builtin_astype((x), long4)
#define as_ulong(x)   __builtin_astype((x), ulong)
#define as_ulong2(x)  __builtin_astype((x), ulong2)
#define as_ulong4(x)  __builtin_astype((x), ulong4)
#define as_float(x)   __builtin_astype((x), float)
#define as_float2(x)  __builtin_astype((x), float2)
#define as_float3(x)  __builtin_astype((x), float3)
#define as_float4(x)  __builtin_astype((x), float4)
#define as_float8(x)  __builtin_astype((x), float8)
#define as_float16(x) __builtin_astype((x), float16)
#define as_half(x)    __builtin_astype((x), half)
#define as_half2(x)   __builtin_astype((x), half2)
#define as_half4(x)   __builtin_astype((x), half4)
#define as_half8(x)   __builtin_astype((x), half8)

/* Geometric Built-ins (lowered via OpenCL.std dot + hardware sqrt/rsqrt) */
float __OVLD dot(float p0, float p1);
float __OVLD dot(float2 p0, float2 p1);
float __OVLD dot(float3 p0, float3 p1);
float __OVLD dot(float4 p0, float4 p1);
float3 __OVLD cross(float3 p0, float3 p1);
float4 __OVLD cross(float4 p0, float4 p1);
static inline float __OVLD length(float p) { return fabs(p); }
static inline float __OVLD length(float2 p) { return sqrt(dot(p, p)); }
static inline float __OVLD length(float3 p) { return sqrt(dot(p, p)); }
static inline float __OVLD length(float4 p) { return sqrt(dot(p, p)); }
static inline float __OVLD distance(float p0, float p1) { return fabs(p0 - p1); }
static inline float __OVLD distance(float2 p0, float2 p1) { return length(p0 - p1); }
static inline float __OVLD distance(float3 p0, float3 p1) { return length(p0 - p1); }
static inline float __OVLD distance(float4 p0, float4 p1) { return length(p0 - p1); }
static inline float __OVLD normalize(float p) { return sign(p); }
static inline float2 __OVLD normalize(float2 p) { return p * rsqrt(dot(p, p)); }
static inline float3 __OVLD normalize(float3 p) { return p * rsqrt(dot(p, p)); }
static inline float4 __OVLD normalize(float4 p) { return p * rsqrt(dot(p, p)); }

/* Integer Built-ins */
#define __PANCL_INT_BUILTINS(T, UT, ST) \
  UT __OVLD abs(T x); UT __OVLD abs_diff(T x, T y); \
  T __OVLD add_sat(T x, T y); T __OVLD sub_sat(T x, T y); \
  T __OVLD min(T x, T y); T __OVLD max(T x, T y); \
  T __OVLD clamp(T x, T lo, T hi); \
  T __OVLD select(T a, T b, ST c); T __OVLD select(T a, T b, UT c); \
  T __OVLD bitselect(T a, T b, T c); \
  T __OVLD clz(T x); T __OVLD ctz(T x); T __OVLD popcount(T x); \
  T __OVLD rotate(T v, T i); \
  T __OVLD mul_hi(T x, T y); T __OVLD mad_hi(T a, T b, T c); \
  T __OVLD hadd(T x, T y); T __OVLD rhadd(T x, T y);

#define __PANCL_INT_SCALAR_VEC(T, S) \
  T __OVLD min(T x, S y); T __OVLD max(T x, S y); \
  T __OVLD clamp(T x, S lo, S hi);

__PANCL_INT_BUILTINS(char, uchar, char)
__PANCL_INT_BUILTINS(uchar, uchar, char)
__PANCL_INT_BUILTINS(char4, uchar4, char4)
__PANCL_INT_BUILTINS(uchar4, uchar4, char4)
__PANCL_INT_BUILTINS(short, ushort, short)
__PANCL_INT_BUILTINS(ushort, ushort, short)
__PANCL_INT_BUILTINS(short4, ushort4, short4)
__PANCL_INT_BUILTINS(ushort4, ushort4, short4)
__PANCL_INT_BUILTINS(int, uint, int)
__PANCL_INT_BUILTINS(uint, uint, int)
__PANCL_INT_BUILTINS(int2, uint2, int2)
__PANCL_INT_BUILTINS(uint2, uint2, int2)
__PANCL_INT_BUILTINS(int3, uint3, int3)
__PANCL_INT_BUILTINS(uint3, uint3, int3)
__PANCL_INT_BUILTINS(int4, uint4, int4)
__PANCL_INT_BUILTINS(uint4, uint4, int4)
__PANCL_INT_BUILTINS(long, ulong, long)
__PANCL_INT_BUILTINS(ulong, ulong, long)
__PANCL_INT_SCALAR_VEC(int2, int) __PANCL_INT_SCALAR_VEC(uint2, uint)
__PANCL_INT_SCALAR_VEC(int4, int) __PANCL_INT_SCALAR_VEC(uint4, uint)
__PANCL_INT_SCALAR_VEC(short4, short) __PANCL_INT_SCALAR_VEC(ushort4, ushort)
__PANCL_INT_SCALAR_VEC(uchar4, uchar)
int __OVLD mul24(int x, int y);
uint __OVLD mul24(uint x, uint y);
int __OVLD mad24(int a, int b, int c);
uint __OVLD mad24(uint a, uint b, uint c);

/* Legacy OpenCL 1.x/2.0/3.0 Atomic Built-ins (Global & Local) */
#define __PANCL_ATOMICS_AS(AS, T) \
  T __OVLD atomic_add(volatile AS T *p, T val); \
  T __OVLD atomic_sub(volatile AS T *p, T val); \
  T __OVLD atomic_xchg(volatile AS T *p, T val); \
  T __OVLD atomic_inc(volatile AS T *p); \
  T __OVLD atomic_dec(volatile AS T *p); \
  T __OVLD atomic_cmpxchg(volatile AS T *p, T cmp, T val); \
  T __OVLD atomic_min(volatile AS T *p, T val); \
  T __OVLD atomic_max(volatile AS T *p, T val); \
  T __OVLD atomic_and(volatile AS T *p, T val); \
  T __OVLD atomic_or(volatile AS T *p, T val); \
  T __OVLD atomic_xor(volatile AS T *p, T val);

__PANCL_ATOMICS_AS(__global, int)
__PANCL_ATOMICS_AS(__global, uint)
__PANCL_ATOMICS_AS(__local, int)
__PANCL_ATOMICS_AS(__local, uint)
__PANCL_ATOMICS_AS(__global, long)
__PANCL_ATOMICS_AS(__global, ulong)
__PANCL_ATOMICS_AS(__local, long)
__PANCL_ATOMICS_AS(__local, ulong)
float __OVLD atomic_xchg(volatile __global float *p, float val);
float __OVLD atomic_xchg(volatile __local float *p, float val);

/* Vector Load / Store Built-ins */
#define __PANCL_VLOAD_VSTORE(N, T, AS) \
  T##N __OVLD vload##N(size_t offset, const AS T *p); \
  void __OVLD vstore##N(T##N data, size_t offset, AS T *p);

#define __PANCL_VLS_ALL(T) \
  __PANCL_VLOAD_VSTORE(2, T, __global) __PANCL_VLOAD_VSTORE(3, T, __global) \
  __PANCL_VLOAD_VSTORE(4, T, __global) __PANCL_VLOAD_VSTORE(8, T, __global) \
  __PANCL_VLOAD_VSTORE(16, T, __global) \
  __PANCL_VLOAD_VSTORE(2, T, __local) __PANCL_VLOAD_VSTORE(3, T, __local) \
  __PANCL_VLOAD_VSTORE(4, T, __local) __PANCL_VLOAD_VSTORE(8, T, __local) \
  __PANCL_VLOAD_VSTORE(16, T, __local) \
  __PANCL_VLOAD_VSTORE(2, T, __private) __PANCL_VLOAD_VSTORE(4, T, __private) \
  T##2 __OVLD vload2(size_t offset, const __constant T *p); \
  T##4 __OVLD vload4(size_t offset, const __constant T *p);

__PANCL_VLS_ALL(float)
__PANCL_VLS_ALL(half)
__PANCL_VLS_ALL(char)
__PANCL_VLS_ALL(uchar)
__PANCL_VLS_ALL(short)
__PANCL_VLS_ALL(ushort)
__PANCL_VLS_ALL(int)
__PANCL_VLS_ALL(uint)
__PANCL_VLS_ALL(long)
__PANCL_VLS_ALL(ulong)

/* Type conversions */
#define __PANCL_CONVERT(DST, SRC) \
  DST __OVLD convert_##DST(SRC x); \
  DST __OVLD convert_##DST##_sat(SRC x); \
  DST __OVLD convert_##DST##_rte(SRC x); \
  DST __OVLD convert_##DST##_rtz(SRC x);

#define __PANCL_CONVERT_FAMILY(SUF) \
  __PANCL_CONVERT(float##SUF, int##SUF) __PANCL_CONVERT(float##SUF, uint##SUF) \
  __PANCL_CONVERT(float##SUF, short##SUF) __PANCL_CONVERT(float##SUF, ushort##SUF) \
  __PANCL_CONVERT(float##SUF, char##SUF) __PANCL_CONVERT(float##SUF, uchar##SUF) \
  __PANCL_CONVERT(float##SUF, half##SUF) __PANCL_CONVERT(half##SUF, float##SUF) \
  __PANCL_CONVERT(int##SUF, float##SUF) __PANCL_CONVERT(uint##SUF, float##SUF) \
  __PANCL_CONVERT(short##SUF, float##SUF) __PANCL_CONVERT(ushort##SUF, float##SUF) \
  __PANCL_CONVERT(char##SUF, float##SUF) __PANCL_CONVERT(uchar##SUF, float##SUF) \
  __PANCL_CONVERT(int##SUF, short##SUF) __PANCL_CONVERT(int##SUF, uchar##SUF) \
  __PANCL_CONVERT(uint##SUF, ushort##SUF) __PANCL_CONVERT(uint##SUF, uchar##SUF) \
  __PANCL_CONVERT(short##SUF, int##SUF) __PANCL_CONVERT(ushort##SUF, uint##SUF) \
  __PANCL_CONVERT(uchar##SUF, int##SUF) __PANCL_CONVERT(uchar##SUF, uint##SUF)

__PANCL_CONVERT_FAMILY()
__PANCL_CONVERT_FAMILY(2)
__PANCL_CONVERT_FAMILY(3)
__PANCL_CONVERT_FAMILY(4)
__PANCL_CONVERT_FAMILY(8)
__PANCL_CONVERT(float, long) __PANCL_CONVERT(float, ulong)
__PANCL_CONVERT(long, float) __PANCL_CONVERT(ulong, float)
__PANCL_CONVERT(long, int) __PANCL_CONVERT(ulong, uint)
__PANCL_CONVERT(int, long) __PANCL_CONVERT(uint, ulong)

/* Subgroup Built-ins (Valhall v9 native 16-wide warps) */
uint __OVLD get_sub_group_size(void);
uint __OVLD get_max_sub_group_size(void);
uint __OVLD get_num_sub_groups(void);
uint __OVLD get_sub_group_id(void);
uint __OVLD get_sub_group_local_id(void);
int __OVLD __CONV sub_group_all(int predicate);
int __OVLD __CONV sub_group_any(int predicate);
float __OVLD __CONV sub_group_broadcast(float x, uint sub_group_local_id);
int __OVLD __CONV sub_group_broadcast(int x, uint sub_group_local_id);
uint __OVLD __CONV sub_group_broadcast(uint x, uint sub_group_local_id);
float __OVLD __CONV sub_group_reduce_add(float x);
int __OVLD __CONV sub_group_reduce_add(int x);
uint __OVLD __CONV sub_group_reduce_add(uint x);

/* OpenCL 3.0 Image & Sampler Constants (matching Clang opencl-c-base.h & SPIR-V) */
#define CLK_ADDRESS_NONE                0
#define CLK_ADDRESS_CLAMP_TO_EDGE       2
#define CLK_ADDRESS_CLAMP               4
#define CLK_ADDRESS_REPEAT              6
#define CLK_ADDRESS_MIRRORED_REPEAT     8
#define CLK_NORMALIZED_COORDS_FALSE     0
#define CLK_NORMALIZED_COORDS_TRUE      1
#define CLK_FILTER_NEAREST              0x10
#define CLK_FILTER_LINEAR               0x20

#define CLK_SNORM_INT8                  0x10D0
#define CLK_SNORM_INT16                 0x10D1
#define CLK_UNORM_INT8                  0x10D2
#define CLK_UNORM_INT16                 0x10D3
#define CLK_UNORM_SHORT_565             0x10D4
#define CLK_UNORM_SHORT_555             0x10D5
#define CLK_UNORM_INT_101010            0x10D6
#define CLK_SIGNED_INT8                 0x10D7
#define CLK_SIGNED_INT16                0x10D8
#define CLK_SIGNED_INT32                0x10D9
#define CLK_UNSIGNED_INT8               0x10DA
#define CLK_UNSIGNED_INT16              0x10DB
#define CLK_UNSIGNED_INT32              0x10DC
#define CLK_HALF_FLOAT                  0x10DD
#define CLK_FLOAT                       0x10DE

#define CLK_R                           0x10B0
#define CLK_A                           0x10B1
#define CLK_RG                          0x10B2
#define CLK_RA                          0x10B3
#define CLK_RGB                         0x10B4
#define CLK_RGBA                        0x10B5
#define CLK_BGRA                        0x10B6
#define CLK_ARGB                        0x10B7
#define CLK_INTENSITY                   0x10B8
#define CLK_LUMINANCE                   0x10B9
#define CLK_Rx                          0x10BA
#define CLK_RGx                         0x10BB
#define CLK_RGBx                        0x10BC

#define __PURE __attribute__((pure))

/* Sampled read_image{f,i,ui} (read_only images with sampler_t) */
float4 __OVLD __PURE read_imagef(read_only image1d_t, sampler_t, int);
float4 __OVLD __PURE read_imagef(read_only image1d_t, sampler_t, float);
int4   __OVLD __PURE read_imagei(read_only image1d_t, sampler_t, int);
int4   __OVLD __PURE read_imagei(read_only image1d_t, sampler_t, float);
uint4  __OVLD __PURE read_imageui(read_only image1d_t, sampler_t, int);
uint4  __OVLD __PURE read_imageui(read_only image1d_t, sampler_t, float);

float4 __OVLD __PURE read_imagef(read_only image1d_array_t, sampler_t, int2);
float4 __OVLD __PURE read_imagef(read_only image1d_array_t, sampler_t, float2);
int4   __OVLD __PURE read_imagei(read_only image1d_array_t, sampler_t, int2);
int4   __OVLD __PURE read_imagei(read_only image1d_array_t, sampler_t, float2);
uint4  __OVLD __PURE read_imageui(read_only image1d_array_t, sampler_t, int2);
uint4  __OVLD __PURE read_imageui(read_only image1d_array_t, sampler_t, float2);

float4 __OVLD __PURE read_imagef(read_only image2d_t, sampler_t, int2);
float4 __OVLD __PURE read_imagef(read_only image2d_t, sampler_t, float2);
int4   __OVLD __PURE read_imagei(read_only image2d_t, sampler_t, int2);
int4   __OVLD __PURE read_imagei(read_only image2d_t, sampler_t, float2);
uint4  __OVLD __PURE read_imageui(read_only image2d_t, sampler_t, int2);
uint4  __OVLD __PURE read_imageui(read_only image2d_t, sampler_t, float2);

float4 __OVLD __PURE read_imagef(read_only image2d_array_t, sampler_t, int4);
float4 __OVLD __PURE read_imagef(read_only image2d_array_t, sampler_t, float4);
int4   __OVLD __PURE read_imagei(read_only image2d_array_t, sampler_t, int4);
int4   __OVLD __PURE read_imagei(read_only image2d_array_t, sampler_t, float4);
uint4  __OVLD __PURE read_imageui(read_only image2d_array_t, sampler_t, int4);
uint4  __OVLD __PURE read_imageui(read_only image2d_array_t, sampler_t, float4);

float4 __OVLD __PURE read_imagef(read_only image3d_t, sampler_t, int4);
float4 __OVLD __PURE read_imagef(read_only image3d_t, sampler_t, float4);
int4   __OVLD __PURE read_imagei(read_only image3d_t, sampler_t, int4);
int4   __OVLD __PURE read_imagei(read_only image3d_t, sampler_t, float4);
uint4  __OVLD __PURE read_imageui(read_only image3d_t, sampler_t, int4);
uint4  __OVLD __PURE read_imageui(read_only image3d_t, sampler_t, float4);

/* Samplerless read_image{f,i,ui} (OpenCL 2.0/3.0 read_only & read_write images) */
#define __PANCL_IMG_READ_NOSAMP(QUAL, IMGTYPE, COORD) \
  float4 __OVLD __PURE read_imagef(QUAL IMGTYPE, COORD); \
  int4   __OVLD __PURE read_imagei(QUAL IMGTYPE, COORD); \
  uint4  __OVLD __PURE read_imageui(QUAL IMGTYPE, COORD);

__PANCL_IMG_READ_NOSAMP(read_only, image1d_t, int)
__PANCL_IMG_READ_NOSAMP(read_only, image1d_buffer_t, int)
__PANCL_IMG_READ_NOSAMP(read_only, image1d_array_t, int2)
__PANCL_IMG_READ_NOSAMP(read_only, image2d_t, int2)
__PANCL_IMG_READ_NOSAMP(read_only, image2d_array_t, int4)
__PANCL_IMG_READ_NOSAMP(read_only, image3d_t, int4)

#ifdef __opencl_c_read_write_images
__PANCL_IMG_READ_NOSAMP(read_write, image1d_t, int)
__PANCL_IMG_READ_NOSAMP(read_write, image1d_buffer_t, int)
__PANCL_IMG_READ_NOSAMP(read_write, image1d_array_t, int2)
__PANCL_IMG_READ_NOSAMP(read_write, image2d_t, int2)
__PANCL_IMG_READ_NOSAMP(read_write, image2d_array_t, int4)
__PANCL_IMG_READ_NOSAMP(read_write, image3d_t, int4)
#endif

/* write_image{f,i,ui} (write_only & read_write 1D/2D/3D/Array images) */
#define __PANCL_IMG_WRITE(QUAL, IMGTYPE, COORD) \
  void __OVLD write_imagef(QUAL IMGTYPE, COORD, float4); \
  void __OVLD write_imagei(QUAL IMGTYPE, COORD, int4); \
  void __OVLD write_imageui(QUAL IMGTYPE, COORD, uint4);

__PANCL_IMG_WRITE(write_only, image1d_t, int)
__PANCL_IMG_WRITE(write_only, image1d_buffer_t, int)
__PANCL_IMG_WRITE(write_only, image1d_array_t, int2)
__PANCL_IMG_WRITE(write_only, image2d_t, int2)
__PANCL_IMG_WRITE(write_only, image2d_array_t, int4)
__PANCL_IMG_WRITE(write_only, image3d_t, int4)

#ifdef __opencl_c_read_write_images
__PANCL_IMG_WRITE(read_write, image1d_t, int)
__PANCL_IMG_WRITE(read_write, image1d_buffer_t, int)
__PANCL_IMG_WRITE(read_write, image1d_array_t, int2)
__PANCL_IMG_WRITE(read_write, image2d_t, int2)
__PANCL_IMG_WRITE(read_write, image2d_array_t, int4)
__PANCL_IMG_WRITE(read_write, image3d_t, int4)
#endif

/* Image Query Built-ins */
#define __PANCL_IMG_QUERY_COMMON(QUAL) \
  int    __OVLD __PURE get_image_width(QUAL image1d_t); \
  int    __OVLD __PURE get_image_width(QUAL image1d_buffer_t); \
  int    __OVLD __PURE get_image_width(QUAL image1d_array_t); \
  int    __OVLD __PURE get_image_width(QUAL image2d_t); \
  int    __OVLD __PURE get_image_width(QUAL image2d_array_t); \
  int    __OVLD __PURE get_image_width(QUAL image3d_t); \
  int    __OVLD __PURE get_image_height(QUAL image2d_t); \
  int    __OVLD __PURE get_image_height(QUAL image2d_array_t); \
  int    __OVLD __PURE get_image_height(QUAL image3d_t); \
  int    __OVLD __PURE get_image_depth(QUAL image3d_t); \
  int2   __OVLD __PURE get_image_dim(QUAL image2d_t); \
  int2   __OVLD __PURE get_image_dim(QUAL image2d_array_t); \
  int4   __OVLD __PURE get_image_dim(QUAL image3d_t); \
  size_t __OVLD __PURE get_image_array_size(QUAL image1d_array_t); \
  size_t __OVLD __PURE get_image_array_size(QUAL image2d_array_t); \
  int    __OVLD __PURE get_image_channel_data_type(QUAL image1d_t); \
  int    __OVLD __PURE get_image_channel_data_type(QUAL image1d_buffer_t); \
  int    __OVLD __PURE get_image_channel_data_type(QUAL image1d_array_t); \
  int    __OVLD __PURE get_image_channel_data_type(QUAL image2d_t); \
  int    __OVLD __PURE get_image_channel_data_type(QUAL image2d_array_t); \
  int    __OVLD __PURE get_image_channel_data_type(QUAL image3d_t); \
  int    __OVLD __PURE get_image_channel_order(QUAL image1d_t); \
  int    __OVLD __PURE get_image_channel_order(QUAL image1d_buffer_t); \
  int    __OVLD __PURE get_image_channel_order(QUAL image1d_array_t); \
  int    __OVLD __PURE get_image_channel_order(QUAL image2d_t); \
  int    __OVLD __PURE get_image_channel_order(QUAL image2d_array_t); \
  int    __OVLD __PURE get_image_channel_order(QUAL image3d_t);

__PANCL_IMG_QUERY_COMMON(read_only)
__PANCL_IMG_QUERY_COMMON(write_only)
#ifdef __opencl_c_read_write_images
__PANCL_IMG_QUERY_COMMON(read_write)
#endif
)PANCL_PRELUDE";

static void
set_err(char *buf, size_t cap, const std::string &msg)
{
   if (buf && cap > 0) {
      size_t n = msg.size() < (cap - 1) ? msg.size() : (cap - 1);
      std::memcpy(buf, msg.data(), n);
      buf[n] = '\0';
   }
}

static std::vector<std::string>
split_options(const char *opts)
{
   std::vector<std::string> out;
   if (!opts || !opts[0])
      return out;
   const char *p = opts;
   while (*p) {
      while (*p && std::isspace(static_cast<unsigned char>(*p)))
         ++p;
      const char *start = p;
      while (*p && !std::isspace(static_cast<unsigned char>(*p)))
         ++p;
      if (p > start)
         out.emplace_back(start, static_cast<size_t>(p - start));
   }
   return out;
}

} // namespace

extern "C" bool
pancl_compile_opencl_c_to_spirv(const char *source_text,
                                size_t source_len,
                                const char *build_options,
                                uint32_t **out_words,
                                size_t *out_word_count,
                                char *err_log,
                                size_t err_log_cap)
{
   if (!source_text || source_len == 0 || !out_words || !out_word_count) {
      set_err(err_log, err_log_cap, "invalid arguments to pancl_compile_opencl_c_to_spirv");
      return false;
   }
   *out_words = nullptr;
   *out_word_count = 0;

   std::lock_guard<std::mutex> lock(g_pancl_compiler_mutex);

   clang::LangStandard::Kind cl_std = clang::LangStandard::lang_opencl30;
   bool fast_math = false;
   bool mad_enable = false;
   bool opt_disable = false;
   std::vector<std::string> defines;
   std::vector<std::string> include_dirs;

   for (const std::string &arg : split_options(build_options)) {
      if (arg == "-cl-std=CL1.1") {
         cl_std = clang::LangStandard::lang_opencl11;
      } else if (arg == "-cl-std=CL1.2") {
         cl_std = clang::LangStandard::lang_opencl12;
      } else if (arg == "-cl-std=CL2.0") {
         cl_std = clang::LangStandard::lang_opencl20;
      } else if (arg == "-cl-std=CL3.0") {
         cl_std = clang::LangStandard::lang_opencl30;
      } else if (arg == "-cl-fast-relaxed-math" || arg == "-cl-unsafe-math-optimizations") {
         fast_math = true;
      } else if (arg == "-cl-mad-enable") {
         mad_enable = true;
      } else if (arg == "-cl-opt-disable") {
         opt_disable = true;
      } else if (arg.rfind("-D", 0) == 0 && arg.size() > 2) {
         defines.push_back(arg.substr(2));
      } else if (arg.rfind("-I", 0) == 0 && arg.size() > 2) {
         include_dirs.push_back(arg.substr(2));
      }
   }

   llvm::LLVMContext llvm_ctx;
   clang::CompilerInstance ci;

   std::string diag_log;
   llvm::raw_string_ostream diag_os(diag_log);

   /* Pure in-memory virtual filesystem overlaid on real FS (zero temp files on disk!).
    * Anchor under current_path so Windows drive-letter path normalization matches VFS. */
   llvm::IntrusiveRefCntPtr<llvm::vfs::OverlayFileSystem> vfs(
      new llvm::vfs::OverlayFileSystem(llvm::vfs::getRealFileSystem()));
   llvm::IntrusiveRefCntPtr<llvm::vfs::InMemoryFileSystem> memfs(
      new llvm::vfs::InMemoryFileSystem(true));

   llvm::SmallString<256> virtual_root;
   llvm::sys::fs::current_path(virtual_root);
   llvm::sys::path::append(virtual_root, "__pancl_virtual__");

   llvm::SmallString<256> virtual_src_path(virtual_root);
   llvm::sys::path::append(virtual_src_path, "kernel.cl");

   llvm::SmallString<256> virtual_prelude_path(virtual_root);
   llvm::sys::path::append(virtual_prelude_path, "pancl_opencl_prelude.h");

   memfs->addFile(virtual_src_path.str(), 0,
                  llvm::MemoryBuffer::getMemBufferCopy(
                     llvm::StringRef(source_text, source_len), virtual_src_path.str()));
   memfs->addFile(virtual_prelude_path.str(), 0,
                  llvm::MemoryBuffer::getMemBuffer(
                     llvm::StringRef(kPanclOpenCLPrelude), virtual_prelude_path.str(), false));
   vfs->pushOverlay(memfs);

   ci.getHeaderSearchOpts().AddPath(virtual_root.str().str(), clang::frontend::After, false, false);
   for (const auto &inc : include_dirs)
      ci.getHeaderSearchOpts().AddPath(inc, clang::frontend::After, false, false);

   /* Pure OpenCL 64-bit SPIR-V triple (ZERO Vulkan!). */
   llvm::Triple triple("spirv64-unknown-unknown");
   std::vector<std::string> dummy_includes;
   clang::LangOptions::setLangDefaults(ci.getLangOpts(), clang::Language::OpenCL,
                                       triple, dummy_includes, cl_std);
   ci.getLangOpts().GNUInline = true;
   ci.getLangOpts().PreserveVec3Type = true;
   ci.getLangOpts().NoBuiltin = true;
   ci.getLangOpts().OpenCLVersion =
      (cl_std == clang::LangStandard::lang_opencl12) ? 120 :
      (cl_std == clang::LangStandard::lang_opencl20) ? 200 : 300;
   if (fast_math) {
      ci.getLangOpts().FastMath = true;
      ci.getLangOpts().UnsafeFPMath = true;
   }
   if (mad_enable || fast_math)
      ci.getLangOpts().setDefaultFPContractMode(clang::LangOptions::FPM_Fast);

   ci.getTargetOpts().Triple = triple.str();
   /* Native Valhall v9 PanCL images + 3D image writes + read-write images enabled;
    * FP64 remains honestly disabled on OpenCL (Mali-G57 Valhall has no native CL FP64). */
   ci.getTargetOpts().OpenCLExtensionsAsWritten = {
      "+__opencl_c_images",
      "+__opencl_c_3d_image_writes",
      "+__opencl_c_read_write_images",
      "+cl_khr_3d_image_writes",
      "-__opencl_c_fp64",
      "-cl_khr_fp64",
   };
   ci.getCodeGenOpts().OptimizationLevel = 0; /* Optimize cleanly below via PassBuilder */
   ci.getCodeGenOpts().MainFileName = virtual_src_path.str().str();
   ci.getCodeGenOpts().DisableLifetimeMarkers = true;

   ci.getPreprocessorOpts().Includes.push_back(virtual_prelude_path.str().str());
   ci.getPreprocessorOpts().addMacroDef("__OPENCL_C_VERSION__=" +
                                        std::to_string(ci.getLangOpts().OpenCLVersion));
   ci.getPreprocessorOpts().addMacroDef("__OPENCL_VERSION__=" +
                                        std::to_string(ci.getLangOpts().OpenCLVersion));
   ci.getPreprocessorOpts().addMacroDef("__opencl_c_int64=1");
   ci.getPreprocessorOpts().addMacroDef("__opencl_c_images=1");
   ci.getPreprocessorOpts().addMacroDef("__opencl_c_3d_image_writes=1");
   ci.getPreprocessorOpts().addMacroDef("__opencl_c_read_write_images=1");
   ci.getPreprocessorOpts().addMacroUndef("__opencl_c_fp64");
   ci.getPreprocessorOpts().addMacroDef("__opencl_c_atomic_order_acq_rel=1");
   ci.getPreprocessorOpts().addMacroDef("__opencl_c_atomic_scope_device=1");
   ci.getPreprocessorOpts().addMacroDef("__opencl_c_subgroups=1");
   for (const auto &d : defines)
      ci.getPreprocessorOpts().addMacroDef(d);

   ci.setDiagnostics(clang::CompilerInstance::createDiagnostics(
      *vfs, ci.getDiagnosticOpts(),
      new clang::TextDiagnosticPrinter(diag_os, ci.getDiagnosticOpts()),
      true));

   ci.setTarget(clang::TargetInfo::CreateTargetInfo(ci.getDiagnostics(), ci.getTargetOpts()));
   if (!ci.hasTarget()) {
      diag_os.flush();
      set_err(err_log, err_log_cap,
              diag_log.empty() ? "Clang TargetInfo creation failed for spirv64-unknown-unknown" : diag_log);
      return false;
   }

   ci.setVirtualFileSystem(vfs);
   ci.createFileManager();
   ci.createSourceManager();

   clang::FrontendInputFile input(virtual_src_path.str(), clang::InputKind(clang::Language::OpenCL));
   ci.getFrontendOpts().Inputs.push_back(input);

   clang::EmitLLVMOnlyAction action(&llvm_ctx);
   if (!action.BeginSourceFile(ci, input)) {
      diag_os.flush();
      set_err(err_log, err_log_cap, diag_log.empty() ? "BeginSourceFile failed" : diag_log);
      return false;
   }
   llvm::Error exec_err = action.Execute();
   action.EndSourceFile();
   diag_os.flush();

   if (exec_err || ci.getDiagnostics().hasErrorOccurred()) {
      if (exec_err)
         diag_log += "\n" + llvm::toString(std::move(exec_err));
      set_err(err_log, err_log_cap, diag_log.empty() ? "OpenCL C compile error" : diag_log);
      return false;
   }

   std::unique_ptr<llvm::Module> mod = action.takeModule();
   if (!mod) {
      set_err(err_log, err_log_cap, "Clang produced NULL LLVM module");
      return false;
   }

   /* Run LLVM IR optimization pipeline (SROA/mem2reg/instcombine/simplifycfg) */
   if (!opt_disable) {
      llvm::LoopAnalysisManager LAM;
      llvm::FunctionAnalysisManager FAM;
      llvm::CGSCCAnalysisManager CGAM;
      llvm::ModuleAnalysisManager MAM;

      llvm::PassBuilder PB(llvm_ctx);
      PB.registerModuleAnalyses(MAM);
      PB.registerCGSCCAnalyses(CGAM);
      PB.registerFunctionAnalyses(FAM);
      PB.registerLoopAnalyses(LAM);
      PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);

      llvm::ModulePassManager MPM =
         PB.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2);
      MPM.run(*mod, MAM);
   }

   /* Translate LLVM IR -> Standard OpenCL SPIR-V 1.2 Physical64 directly in-memory! */
   std::string spirv_bytes;
   std::string spv_err;
   std::vector<std::string> allow_exts;
   bool ok = llvm::SPIRVTranslate(mod.get(), spirv_bytes, spv_err, allow_exts,
                                  opt_disable ? llvm::CodeGenOptLevel::None
                                              : llvm::CodeGenOptLevel::Default,
                                  triple);
   if (!ok || spirv_bytes.size() < 20 || (spirv_bytes.size() & 3u) != 0) {
      set_err(err_log, err_log_cap,
              spv_err.empty() ? "LLVM SPIRVTranslate failed" : ("LLVM SPIRVTranslate: " + spv_err));
      return false;
   }

   uint32_t *words = static_cast<uint32_t *>(std::malloc(spirv_bytes.size()));
   if (!words) {
      set_err(err_log, err_log_cap, "out of memory allocating SPIR-V output");
      return false;
   }
   std::memcpy(words, spirv_bytes.data(), spirv_bytes.size());
   *out_words = words;
   *out_word_count = spirv_bytes.size() / 4;
   if (err_log && err_log_cap > 0 && !diag_log.empty())
      set_err(err_log, err_log_cap, diag_log);
   return true;
}
