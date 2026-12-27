/* SPDX-License-Identifier: MIT */
/*
 * mali_shader_cache.h - Zero-stutter Two-Tier (L1 O(1) RAM + L2 Win32 Disk)
 * Valhall v9 Compiled Shader Pipeline Cache.
 *
 * Uses pure Win32 CreateFileA/ReadFile/WriteFile (zero stdio/VCRUNTIME140 on ARM64)
 * so compiled 64-bit Valhall v9 binaries survive across app/device restarts.
 */
#ifndef MALI_EXP_SHADER_CACHE_H
#define MALI_EXP_SHADER_CACHE_H

#include "mali_shader_compiler.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MALI_SHADER_CACHE_SLOTS 256u /* Power-of-two O(1) open-addressed table */

typedef struct MaliShaderCacheEntry {
    bool                      occupied;
    uint64_t                  key_hash;
    MaliShaderStage           stage;
    MaliValhallCompiledShader compiled;
} MaliShaderCacheEntry;

typedef struct MaliShaderCacheStats {
    uint64_t ram_hits;
    uint64_t disk_hits;
    uint64_t compiles;
    uint64_t disk_writes;
    uint32_t entries_live;
} MaliShaderCacheStats;

typedef struct MaliShaderCache {
    MaliShaderCacheEntry *entries;
    char                  disk_path[260];
    bool                  disk_enabled;
    MaliShaderCacheStats  stats;
} MaliShaderCache;

/* Initialize cache. Pass custom_disk_path = NULL to use %LOCALAPPDATA%\MaliExpCache\valhall_v9_shaders.bin,
 * or empty string "" to run RAM-only (for isolated unit tests). */
bool MaliShaderCacheInit(MaliShaderCache *cache, const char *custom_disk_path);

/* Flush pending entries if needed and free RAM table cleanly. */
void MaliShaderCacheDestroy(MaliShaderCache *cache);

/* Look up compiled Valhall v9 shader in L1 RAM (preloaded from L2 disk on init);
 * on miss, compile natively via MaliValhallCompileShader and persist to RAM + Disk. */
bool MaliShaderCacheCompileOrLookup(MaliShaderCache *cache,
                                    const void *bytecode, size_t byte_len,
                                    MaliShaderStage hint_stage,
                                    MaliValhallCompiledShader *out_compiled);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_SHADER_CACHE_H */
