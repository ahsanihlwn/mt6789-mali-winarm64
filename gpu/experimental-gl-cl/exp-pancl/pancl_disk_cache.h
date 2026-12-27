/*
 * RennsProject Direct Native PanCL Persistent Two-Tier SPIR-V Shader Cache
 * (L1 In-Process RAM Cache + L2 Atomic Win32 On-Disk Cache with BLAKE3)
 *
 * Skips Clang 24 + LLVM 24 O2 + LLVMSPIRV translation on repeat clBuildProgram()
 * calls while invalidating automatically on any binary/prelude/options/source change.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef PANCL_DISK_CACHE_H
#define PANCL_DISK_CACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bump whenever kPanclOpenCLPrelude or SPIR-V lowering ABI changes. */
#define PANCL_CACHE_ABI_VERSION 2u

typedef struct pancl_disk_cache pancl_disk_cache;

typedef struct pancl_cache_stats {
   uint32_t ram_hits;
   uint32_t disk_hits;
   uint32_t misses;
   uint32_t stores;
   uint32_t disk_writes;
   uint32_t corrupt_evictions;
   bool disk_enabled;
} pancl_cache_stats;

/* Create an isolated cache instance (root_dir_override may be NULL to use
 * PANCL_CACHE_DIR / LOCALAPPDATA / TEMP). Returns NULL if disabled or OOM. */
pancl_disk_cache *pancl_cache_create(const wchar_t *root_dir_override,
                                     uint64_t gpu_id,
                                     uint32_t address_bits);

void pancl_cache_destroy(pancl_disk_cache *cache);

/* Process-wide singleton for pancl_icd.c (lazy thread-safe init). */
pancl_disk_cache *pancl_cache_get_default(uint64_t gpu_id, uint32_t address_bits);

/* Compute the deterministic 32-byte BLAKE3 key for (source, options). */
void pancl_cache_compute_key(const pancl_disk_cache *cache,
                             const char *source_text, size_t source_len,
                             const char *build_options,
                             uint8_t out_key[32]);

/* Look up compiled SPIR-V words in L1 RAM then L2 Disk.
 * On hit, allocates `*out_words` via malloc(), sets `*out_word_count`, returns true.
 * Corrupt or truncated disk entries are auto-deleted and treated as a safe miss. */
bool pancl_cache_lookup(pancl_disk_cache *cache,
                        const char *source_text, size_t source_len,
                        const char *build_options,
                        uint32_t **out_words, size_t *out_word_count);

/* Store validated SPIR-V words into L1 RAM and atomically into L2 Disk. */
void pancl_cache_store(pancl_disk_cache *cache,
                       const char *source_text, size_t source_len,
                       const char *build_options,
                       const uint32_t *words, size_t word_count);

/* Query counters & active disk state for telemetry and offline selftests. */
void pancl_cache_get_stats(const pancl_disk_cache *cache, pancl_cache_stats *out);

/* Resolve the exact on-disk path for a given key (useful for corruption selftests). */
bool pancl_cache_get_entry_path(const pancl_disk_cache *cache,
                                const uint8_t key[32],
                                wchar_t *out_path, size_t out_path_cap);

#ifdef __cplusplus
}
#endif

#endif /* PANCL_DISK_CACHE_H */
