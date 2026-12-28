/*
 * Direct Native PanCL In-Process OpenCL 3.0 C -> OpenCL SPIR-V 1.2 Compiler
 * (Clang 24 + LLVM 24 Native SPIRV64 Backend — ZERO clspv.exe, ZERO Vulkan, ZERO temp files)
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef PANCL_OPENCL_C_H
#define PANCL_OPENCL_C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Compiles an OpenCL C (1.2 / 2.0 / 3.0) source string in-process directly to
 * standard OpenCL SPIR-V 1.2 Physical64 words (`spirv64-unknown-unknown`).
 *
 * On success, allocates `*out_words` via malloc() (caller frees with free()),
 * sets `*out_word_count`, and returns true.
 * On failure, writes compiler diagnostics into `err_log` and returns false.
 */
bool pancl_compile_opencl_c_to_spirv(const char *source_text,
                                     size_t source_len,
                                     const char *build_options,
                                     uint32_t **out_words,
                                     size_t *out_word_count,
                                     char *err_log,
                                     size_t err_log_cap);

#ifdef __cplusplus
}
#endif

#endif /* PANCL_OPENCL_C_H */
