/*
 * Copyright (c) 2022 Amazon.com, Inc. or its affiliates.
 * Copyright © 2018 Intel Corporation
 * SPDX-License-Identifier: MIT
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "compiler/nir/nir.h"
#include "util/blob.h"
#include "util/build_id.h"
#include "util/disk_cache.h"
#include "util/mesa-blake3.h"

#include "pan_context.h"
#include "pan_trace.h"

#ifdef ENABLE_SHADER_CACHE
static bool debug = false;

/**
 * Compute a disk cache key for the given uncompiled shader and shader key.
 */
static void
panfrost_disk_cache_compute_key(
   struct disk_cache *cache,
   const struct panfrost_uncompiled_shader *uncompiled,
   const struct panfrost_shader_key *shader_key, cache_key cache_key)
{
   uint8_t data[sizeof(uncompiled->nir_blake3) + sizeof(*shader_key)];

   memcpy(data, uncompiled->nir_blake3, sizeof(uncompiled->nir_blake3));
   memcpy(data + sizeof(uncompiled->nir_blake3), shader_key, sizeof(*shader_key));

   disk_cache_compute_key(cache, data, sizeof(data), cache_key);
}

/**
 * Store the given compiled shader in the disk cache.
 *
 * This should only be called on newly compiled shaders.  No checking is
 * done to prevent repeated stores of the same shader.
 */
void
panfrost_disk_cache_store(struct disk_cache *cache,
                          const struct panfrost_uncompiled_shader *uncompiled,
                          const struct panfrost_shader_key *key,
                          const struct panfrost_shader_binary *binary)
{
   if (!cache)
      return;

   PAN_TRACE_FUNC(PAN_TRACE_GL_DISK_CACHE);

   cache_key cache_key;
   panfrost_disk_cache_compute_key(cache, uncompiled, key, cache_key);

   if (debug) {
      char blake3[BLAKE3_HEX_LEN];
      _mesa_blake3_format(blake3, cache_key);
      fprintf(stderr, "[mesa disk cache] storing %s\n", blake3);
   }

   struct blob blob;
   blob_init(&blob);

   /* We write the following data to the cache blob:
    *
    * 1. Size of program binary
    * 2. Program binary
    * 3. Shader info
    * 4. System values
    */
   blob_write_uint32(&blob, binary->binary.size);
   blob_write_bytes(&blob, binary->binary.data, binary->binary.size);
   blob_write_bytes(&blob, &binary->info, sizeof(binary->info));
   blob_write_bytes(&blob, &binary->sysvals, sizeof(binary->sysvals));

   disk_cache_put(cache, cache_key, blob.data, blob.size, NULL);
   blob_finish(&blob);
}

/**
 * Search for a compiled shader in the disk cache.
 */
bool
panfrost_disk_cache_retrieve(struct disk_cache *cache,
                             const struct panfrost_uncompiled_shader *uncompiled,
                             const struct panfrost_shader_key *key,
                             struct panfrost_shader_binary *binary)
{
   if (!cache)
      return false;

   PAN_TRACE_FUNC(PAN_TRACE_GL_DISK_CACHE);

   cache_key cache_key;
   panfrost_disk_cache_compute_key(cache, uncompiled, key, cache_key);

   if (debug) {
      char blake3[BLAKE3_HEX_LEN];
      _mesa_blake3_format(blake3, cache_key);
      fprintf(stderr, "[mesa disk cache] retrieving %s: ", blake3);
   }

   size_t size;
   void *buffer = disk_cache_get(cache, cache_key, &size);

   if (debug)
      fprintf(stderr, "%s\n", buffer ? "found" : "missing");

   if (!buffer)
      return false;

   struct blob_reader blob;
   blob_reader_init(&blob, buffer, size);

   binary->binary = UTIL_DYNARRAY_INIT;

   uint32_t binary_size = blob_read_uint32(&blob);
   void *ptr = util_dynarray_resize_bytes(&binary->binary, binary_size, 1);

   blob_copy_bytes(&blob, ptr, binary_size);
   blob_copy_bytes(&blob, &binary->info, sizeof(binary->info));
   blob_copy_bytes(&blob, &binary->sysvals, sizeof(binary->sysvals));

   free(buffer);

   return true;
}

/**
 * Initialize the on-disk shader cache.
 */
void
panfrost_disk_cache_init(struct panfrost_screen *screen)
{
   const char *renderer = screen->base.get_name(&screen->base);

   const struct build_id_note *note =
      build_id_find_nhdr_for_addr(panfrost_disk_cache_init);
   assert(note && build_id_length(note) == BUILD_ID_EXPECTED_HASH_LENGTH); /* sha1 */

   const uint8_t *id_sha1 = build_id_data(note);
   assert(id_sha1);

   char timestamp[BLAKE3_HEX_LEN];
   _mesa_sha1_format(timestamp, id_sha1);

   /* Consider any flags affecting the compile when caching */
   uint64_t driver_flags = screen->dev.debug;
   driver_flags |= ((uint64_t)pan_get_compiler_flags(screen->dev.arch)) << 32;

   screen->disk_cache = disk_cache_create(renderer, timestamp, driver_flags);
}

void
panfrost_disk_cache_destroy(struct panfrost_screen *screen)
{
   if (screen->disk_cache) {
      disk_cache_destroy(screen->disk_cache);
      screen->disk_cache = NULL;
   }
}

#elif defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

/* Zero-dependency two-tier Win32 shader cache (in-process RAM + persistent disk)
 * for ARM64 and WoW64 x86 WDDM UMD builds where Mesa's POSIX/zlib disk_cache
 * is not compiled in.
 */

#define PAN_WIN_CACHE_MAGIC       0x534D5052u /* 'RPMS' */
#define PAN_WIN_CACHE_VERSION     1u
#define PAN_WIN_CACHE_MAX_BINARY  (4u * 1024u * 1024u)
#define PAN_WIN_CACHE_SETS        256u
#define PAN_WIN_CACHE_WAYS        4u
#define PAN_WIN_CACHE_PATH_CAP    512u

struct pan_win_cache_file_hdr {
   uint32_t magic;
   uint32_t version;
   uint8_t key[BLAKE3_OUT_LEN];
   uint32_t binary_size;
   uint32_t info_size;
   uint32_t sysvals_size;
   uint32_t reserved;
   uint8_t payload_blake3[BLAKE3_OUT_LEN];
};

struct pan_win_ram_entry {
   bool valid;
   uint8_t key[BLAKE3_OUT_LEN];
   uint32_t binary_size;
   void *binary_data;
   struct pan_shader_info info;
   struct panfrost_sysvals sysvals;
};

struct pan_win_ram_set {
   uint8_t next_victim;
   struct pan_win_ram_entry ways[PAN_WIN_CACHE_WAYS];
};

struct pan_win_shader_cache {
   SRWLOCK lock;
   uint8_t driver_fingerprint[BLAKE3_OUT_LEN];
   bool disk_enabled;
   bool stats_enabled;
   wchar_t root_dir[PAN_WIN_CACHE_PATH_CAP];
   uint8_t bucket_created[256];
   volatile LONG tmp_seq;
   volatile LONG ram_hits;
   volatile LONG disk_hits;
   volatile LONG misses;
   volatile LONG stores;
   volatile LONG disk_writes;
#ifdef PANFROST_EXP_GL46
   volatile LONG corrupt_evictions;
#endif
   struct pan_win_ram_set sets[PAN_WIN_CACHE_SETS];
};

static bool
pan_win_env_flag_enabled(const wchar_t *name)
{
   wchar_t buf[32];
   DWORD n = GetEnvironmentVariableW(name, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
   if (n == 0 || n >= (DWORD)(sizeof(buf) / sizeof(buf[0])))
      return false;
   return (buf[0] != L'0' && buf[0] != L'\0' && buf[0] != L'f' && buf[0] != L'F' &&
           buf[0] != L'n' && buf[0] != L'N');
}

static bool
pan_win_ensure_dir_exists(const wchar_t *dir)
{
   if (!dir || !dir[0])
      return false;
   if (CreateDirectoryW(dir, NULL))
      return true;
   DWORD err = GetLastError();
   return err == ERROR_ALREADY_EXISTS;
}

static bool
pan_win_mkdir_recursive(const wchar_t *path)
{
   wchar_t tmp[PAN_WIN_CACHE_PATH_CAP];
   size_t len = wcslen(path);
   if (len == 0 || len >= PAN_WIN_CACHE_PATH_CAP)
      return false;
   memcpy(tmp, path, (len + 1) * sizeof(wchar_t));

   while (len > 3 && (tmp[len - 1] == L'\\' || tmp[len - 1] == L'/'))
      tmp[--len] = L'\0';

   size_t start = 0;
   if (len >= 2 && tmp[1] == L':')
      start = 3;
   else if (len >= 2 && tmp[0] == L'\\' && tmp[1] == L'\\')
      start = 2;

   for (size_t i = start; i < len; ++i) {
      if (tmp[i] == L'\\' || tmp[i] == L'/') {
         wchar_t saved = tmp[i];
         tmp[i] = L'\0';
         if (tmp[0] != L'\0')
            pan_win_ensure_dir_exists(tmp);
         tmp[i] = saved;
      }
   }
   return pan_win_ensure_dir_exists(tmp);
}

static void
pan_win_format_hex_w(const uint8_t *bytes, size_t count, wchar_t *out)
{
   static const wchar_t hex[16] = L"0123456789abcdef";
   for (size_t i = 0; i < count; ++i) {
      out[i * 2] = hex[(bytes[i] >> 4) & 0xFu];
      out[i * 2 + 1] = hex[bytes[i] & 0xFu];
   }
   out[count * 2] = L'\0';
}

static bool
pan_win_build_entry_paths(const struct pan_win_shader_cache *wc,
                          const uint8_t key[BLAKE3_OUT_LEN],
                          wchar_t *bucket_dir, size_t bucket_cap,
                          wchar_t *file_path, size_t file_cap)
{
   wchar_t hex_key[BLAKE3_OUT_LEN * 2 + 1];
   pan_win_format_hex_w(key, BLAKE3_OUT_LEN, hex_key);

   int nb = _snwprintf(bucket_dir, bucket_cap, L"%ls\\%c%c",
                       wc->root_dir, hex_key[0], hex_key[1]);
   if (nb <= 0 || (size_t)nb >= bucket_cap)
      return false;

   int nf = _snwprintf(file_path, file_cap, L"%ls\\%ls.bin",
                       bucket_dir, hex_key);
   if (nf <= 0 || (size_t)nf >= file_cap)
      return false;

   return true;
}

static void
pan_win_compute_key(const struct pan_win_shader_cache *wc,
                    const struct panfrost_uncompiled_shader *uncompiled,
                    const struct panfrost_shader_key *shader_key,
                    uint8_t out_key[BLAKE3_OUT_LEN])
{
   struct mesa_blake3 hasher;
   _mesa_blake3_init(&hasher);
   _mesa_blake3_update(&hasher, wc->driver_fingerprint, sizeof(wc->driver_fingerprint));
   _mesa_blake3_update(&hasher, uncompiled->nir_blake3, sizeof(uncompiled->nir_blake3));
   _mesa_blake3_update(&hasher, shader_key, sizeof(*shader_key));
   _mesa_blake3_final(&hasher, out_key);
}

static void
pan_win_compute_payload_hash(const void *bin_data, uint32_t bin_size,
                             const struct pan_shader_info *info,
                             const struct panfrost_sysvals *sysvals,
                             uint8_t out_hash[BLAKE3_OUT_LEN])
{
   struct mesa_blake3 hasher;
   _mesa_blake3_init(&hasher);
   if (bin_size > 0 && bin_data)
      _mesa_blake3_update(&hasher, bin_data, bin_size);
   _mesa_blake3_update(&hasher, info, sizeof(*info));
   _mesa_blake3_update(&hasher, sysvals, sizeof(*sysvals));
   _mesa_blake3_final(&hasher, out_hash);
}

static void
pan_win_ram_insert(struct pan_win_shader_cache *wc,
                   const uint8_t key[BLAKE3_OUT_LEN],
                   const void *bin_data, uint32_t bin_size,
                   const struct pan_shader_info *info,
                   const struct panfrost_sysvals *sysvals)
{
   void *copy = NULL;
   if (bin_size > 0) {
      copy = malloc(bin_size);
      if (!copy)
         return;
      memcpy(copy, bin_data, bin_size);
   }

   AcquireSRWLockExclusive(&wc->lock);

   struct pan_win_ram_set *set = &wc->sets[key[0]];
   for (unsigned w = 0; w < PAN_WIN_CACHE_WAYS; ++w) {
      if (set->ways[w].valid &&
          memcmp(set->ways[w].key, key, BLAKE3_OUT_LEN) == 0) {
         ReleaseSRWLockExclusive(&wc->lock);
         free(copy);
         return;
      }
   }

   unsigned slot = set->next_victim & (PAN_WIN_CACHE_WAYS - 1u);
   for (unsigned w = 0; w < PAN_WIN_CACHE_WAYS; ++w) {
      if (!set->ways[w].valid) {
         slot = w;
         break;
      }
   }
   set->next_victim = (uint8_t)((slot + 1u) & (PAN_WIN_CACHE_WAYS - 1u));

   struct pan_win_ram_entry *e = &set->ways[slot];
   void *old_buf = e->binary_data;
   e->valid = true;
   memcpy(e->key, key, BLAKE3_OUT_LEN);
   e->binary_size = bin_size;
   e->binary_data = copy;
   e->info = *info;
   e->sysvals = *sysvals;

   ReleaseSRWLockExclusive(&wc->lock);
   free(old_buf);
}

static bool
pan_win_ram_lookup(struct pan_win_shader_cache *wc,
                   const uint8_t key[BLAKE3_OUT_LEN],
                   struct panfrost_shader_binary *out)
{
   bool found = false;

   AcquireSRWLockShared(&wc->lock);

   const struct pan_win_ram_set *set = &wc->sets[key[0]];
   for (unsigned w = 0; w < PAN_WIN_CACHE_WAYS; ++w) {
      const struct pan_win_ram_entry *e = &set->ways[w];
      if (!e->valid || memcmp(e->key, key, BLAKE3_OUT_LEN) != 0)
         continue;

      out->binary = UTIL_DYNARRAY_INIT;
      if (e->binary_size > 0) {
         void *dst = util_dynarray_resize_bytes(&out->binary, e->binary_size, 1);
         if (!dst) {
            util_dynarray_fini(&out->binary);
            break;
         }
         memcpy(dst, e->binary_data, e->binary_size);
      }
      out->info = e->info;
      out->sysvals = e->sysvals;
      found = true;
      break;
   }

   ReleaseSRWLockShared(&wc->lock);
   return found;
}

static bool
pan_win_read_exact(HANDLE h, void *buf, DWORD bytes)
{
   uint8_t *p = (uint8_t *)buf;
   DWORD done = 0;
   while (done < bytes) {
      DWORD chunk = 0;
      if (!ReadFile(h, p + done, bytes - done, &chunk, NULL) || chunk == 0)
         return false;
      done += chunk;
   }
   return true;
}

static bool
pan_win_write_exact(HANDLE h, const void *buf, DWORD bytes)
{
   const uint8_t *p = (const uint8_t *)buf;
   DWORD done = 0;
   while (done < bytes) {
      DWORD chunk = 0;
      if (!WriteFile(h, p + done, bytes - done, &chunk, NULL) || chunk == 0)
         return false;
      done += chunk;
   }
   return true;
}

static bool
pan_win_disk_lookup(struct pan_win_shader_cache *wc,
                    const uint8_t key[BLAKE3_OUT_LEN],
                    struct panfrost_shader_binary *out)
{
   if (!wc->disk_enabled)
      return false;

   wchar_t bucket_dir[PAN_WIN_CACHE_PATH_CAP];
   wchar_t file_path[PAN_WIN_CACHE_PATH_CAP];
   if (!pan_win_build_entry_paths(wc, key, bucket_dir, PAN_WIN_CACHE_PATH_CAP,
                                  file_path, PAN_WIN_CACHE_PATH_CAP))
      return false;

   HANDLE h = CreateFileW(file_path, GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_DELETE,
                          NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   if (h == INVALID_HANDLE_VALUE)
      return false;

   LARGE_INTEGER fsz;
   bool ok = false;
   bool corrupt = false;
   struct pan_win_cache_file_hdr hdr;
   void *code_buf = NULL;
   struct pan_shader_info info;
   struct panfrost_sysvals sysvals;

   if (!GetFileSizeEx(h, &fsz) ||
       fsz.QuadPart < (LONGLONG)sizeof(hdr) ||
       fsz.QuadPart > (LONGLONG)(sizeof(hdr) + PAN_WIN_CACHE_MAX_BINARY +
                                 sizeof(info) + sizeof(sysvals))) {
      corrupt = true;
      goto done;
   }

   if (!pan_win_read_exact(h, &hdr, (DWORD)sizeof(hdr))) {
      corrupt = true;
      goto done;
   }

   if (hdr.magic != PAN_WIN_CACHE_MAGIC ||
       hdr.version != PAN_WIN_CACHE_VERSION ||
       memcmp(hdr.key, key, BLAKE3_OUT_LEN) != 0 ||
       hdr.binary_size > PAN_WIN_CACHE_MAX_BINARY ||
       hdr.info_size != (uint32_t)sizeof(info) ||
       hdr.sysvals_size != (uint32_t)sizeof(sysvals)) {
      corrupt = true;
      goto done;
   }

   LONGLONG expected_size = (LONGLONG)sizeof(hdr) + (LONGLONG)hdr.binary_size +
                            (LONGLONG)sizeof(info) + (LONGLONG)sizeof(sysvals);
   if (fsz.QuadPart != expected_size) {
      corrupt = true;
      goto done;
   }

   if (hdr.binary_size > 0) {
      code_buf = malloc(hdr.binary_size);
      if (!code_buf)
         goto done;
      if (!pan_win_read_exact(h, code_buf, (DWORD)hdr.binary_size)) {
         corrupt = true;
         goto done;
      }
   }

   if (!pan_win_read_exact(h, &info, (DWORD)sizeof(info)) ||
       !pan_win_read_exact(h, &sysvals, (DWORD)sizeof(sysvals))) {
      corrupt = true;
      goto done;
   }

   uint8_t check_hash[BLAKE3_OUT_LEN];
   pan_win_compute_payload_hash(code_buf, hdr.binary_size, &info, &sysvals, check_hash);
   if (memcmp(check_hash, hdr.payload_blake3, BLAKE3_OUT_LEN) != 0) {
      corrupt = true;
      goto done;
   }

   out->binary = UTIL_DYNARRAY_INIT;
   if (hdr.binary_size > 0) {
      void *dst = util_dynarray_resize_bytes(&out->binary, hdr.binary_size, 1);
      if (!dst) {
         util_dynarray_fini(&out->binary);
         goto done;
      }
      memcpy(dst, code_buf, hdr.binary_size);
   }
   out->info = info;
   out->sysvals = sysvals;
   ok = true;

done:
   CloseHandle(h);
   if (corrupt) {
      DeleteFileW(file_path);
#ifdef PANFROST_EXP_GL46
      InterlockedIncrement(&wc->corrupt_evictions);
#endif
   }
   if (ok)
      pan_win_ram_insert(wc, key, code_buf, hdr.binary_size, &info, &sysvals);
   free(code_buf);
   return ok;
}

static void
pan_win_disk_store(struct pan_win_shader_cache *wc,
                   const uint8_t key[BLAKE3_OUT_LEN],
                   const struct panfrost_shader_binary *binary)
{
   if (!wc->disk_enabled)
      return;
   if (binary->binary.size > PAN_WIN_CACHE_MAX_BINARY)
      return;

   wchar_t bucket_dir[PAN_WIN_CACHE_PATH_CAP];
   wchar_t file_path[PAN_WIN_CACHE_PATH_CAP];
   if (!pan_win_build_entry_paths(wc, key, bucket_dir, PAN_WIN_CACHE_PATH_CAP,
                                  file_path, PAN_WIN_CACHE_PATH_CAP))
      return;

   if (GetFileAttributesW(file_path) != INVALID_FILE_ATTRIBUTES)
      return;

   if (!wc->bucket_created[key[0]]) {
      if (pan_win_ensure_dir_exists(bucket_dir))
         wc->bucket_created[key[0]] = 1;
      else
         return;
   }

   LONG seq = InterlockedIncrement(&wc->tmp_seq);
   wchar_t tmp_path[PAN_WIN_CACHE_PATH_CAP];
   int nt = _snwprintf(tmp_path, PAN_WIN_CACHE_PATH_CAP,
                       L"%ls.t%lu.%lu.%ld",
                       file_path,
                       (unsigned long)GetCurrentProcessId(),
                       (unsigned long)GetCurrentThreadId(),
                       (long)seq);
   if (nt <= 0 || (size_t)nt >= PAN_WIN_CACHE_PATH_CAP)
      return;

   HANDLE h = CreateFileW(tmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);
   if (h == INVALID_HANDLE_VALUE)
      return;

   struct pan_win_cache_file_hdr hdr;
   memset(&hdr, 0, sizeof(hdr));
   hdr.magic = PAN_WIN_CACHE_MAGIC;
   hdr.version = PAN_WIN_CACHE_VERSION;
   memcpy(hdr.key, key, BLAKE3_OUT_LEN);
   hdr.binary_size = (uint32_t)binary->binary.size;
   hdr.info_size = (uint32_t)sizeof(binary->info);
   hdr.sysvals_size = (uint32_t)sizeof(binary->sysvals);
   pan_win_compute_payload_hash(binary->binary.data, hdr.binary_size,
                                &binary->info, &binary->sysvals,
                                hdr.payload_blake3);

   bool ok = pan_win_write_exact(h, &hdr, (DWORD)sizeof(hdr));
   if (ok && hdr.binary_size > 0)
      ok = pan_win_write_exact(h, binary->binary.data, (DWORD)hdr.binary_size);
   if (ok)
      ok = pan_win_write_exact(h, &binary->info, (DWORD)sizeof(binary->info));
   if (ok)
      ok = pan_win_write_exact(h, &binary->sysvals, (DWORD)sizeof(binary->sysvals));

   CloseHandle(h);

   if (ok && MoveFileExW(tmp_path, file_path, MOVEFILE_REPLACE_EXISTING)) {
      InterlockedIncrement(&wc->disk_writes);
   } else {
      DeleteFileW(tmp_path);
   }
}

static bool
pan_win_try_root(struct pan_win_shader_cache *wc, const wchar_t *base,
                 bool append_subdirs)
{
   if (!base || !base[0])
      return false;

#ifdef PANFROST_EXP_GL46
#if defined(_M_ARM64) || defined(__aarch64__)
   const wchar_t *arch = L"arm64";
#elif defined(_M_X64) || defined(__x86_64__)
   const wchar_t *arch = L"x64";
#else
   const wchar_t *arch = L"x86";
#endif
#else
   const wchar_t *arch = (sizeof(void *) == 8) ? L"arm64" : L"x86";
#endif
   int n;
   if (append_subdirs) {
#ifdef PANFROST_EXP_GL46
      n = _snwprintf(wc->root_dir, PAN_WIN_CACHE_PATH_CAP,
                     L"%ls\\RennsProject\\MaliShaderCacheExp\\v1\\%ls", base, arch);
#else
      n = _snwprintf(wc->root_dir, PAN_WIN_CACHE_PATH_CAP,
                     L"%ls\\RennsProject\\MaliShaderCache\\v1\\%ls", base, arch);
#endif
   } else {
      n = _snwprintf(wc->root_dir, PAN_WIN_CACHE_PATH_CAP,
                     L"%ls\\v1\\%ls", base, arch);
   }
   if (n <= 0 || (size_t)n >= PAN_WIN_CACHE_PATH_CAP)
      return false;

   return pan_win_mkdir_recursive(wc->root_dir);
}

void
panfrost_disk_cache_store(struct disk_cache *cache,
                          const struct panfrost_uncompiled_shader *uncompiled,
                          const struct panfrost_shader_key *key,
                          const struct panfrost_shader_binary *binary)
{
   if (!cache || !uncompiled || !key || !binary)
      return;

   PAN_TRACE_FUNC(PAN_TRACE_GL_DISK_CACHE);

   struct pan_win_shader_cache *wc = (struct pan_win_shader_cache *)cache;
   uint8_t cache_key[BLAKE3_OUT_LEN];
   pan_win_compute_key(wc, uncompiled, key, cache_key);

   InterlockedIncrement(&wc->stores);
   pan_win_ram_insert(wc, cache_key, binary->binary.data,
                      (uint32_t)binary->binary.size,
                      &binary->info, &binary->sysvals);
   pan_win_disk_store(wc, cache_key, binary);
}

bool
panfrost_disk_cache_retrieve(struct disk_cache *cache,
                             const struct panfrost_uncompiled_shader *uncompiled,
                             const struct panfrost_shader_key *key,
                             struct panfrost_shader_binary *binary)
{
   if (!cache || !uncompiled || !key || !binary)
      return false;

   PAN_TRACE_FUNC(PAN_TRACE_GL_DISK_CACHE);

   struct pan_win_shader_cache *wc = (struct pan_win_shader_cache *)cache;
   uint8_t cache_key[BLAKE3_OUT_LEN];
   pan_win_compute_key(wc, uncompiled, key, cache_key);

   if (pan_win_ram_lookup(wc, cache_key, binary)) {
      InterlockedIncrement(&wc->ram_hits);
      return true;
   }

   if (pan_win_disk_lookup(wc, cache_key, binary)) {
      InterlockedIncrement(&wc->disk_hits);
      return true;
   }

   InterlockedIncrement(&wc->misses);
   return false;
}

void
panfrost_disk_cache_init(struct panfrost_screen *screen)
{
   if (!screen)
      return;

   if (pan_win_env_flag_enabled(L"MALI_SHADER_CACHE_DISABLE")
#ifdef PANFROST_EXP_GL46
       || pan_win_env_flag_enabled(L"PANFROST_EXP_CACHE_DISABLE")
#endif
   ) {
      screen->disk_cache = NULL;
      return;
   }

   struct pan_win_shader_cache *wc =
      (struct pan_win_shader_cache *)calloc(1, sizeof(*wc));
   if (!wc) {
      screen->disk_cache = NULL;
      return;
   }

   InitializeSRWLock(&wc->lock);
   wc->stats_enabled = pan_win_env_flag_enabled(L"MALI_SHADER_CACHE_STATS")
#ifdef PANFROST_EXP_GL46
                       || pan_win_env_flag_enabled(L"PANFROST_EXP_CACHE_STATS")
#endif
   ;

   /* Build a deterministic driver + ABI + PE-image fingerprint so any driver
    * rebuild, struct layout change, or compiler flag change automatically
    * invalidates stale cached shaders. */
   struct mesa_blake3 fp;
   _mesa_blake3_init(&fp);
#ifdef PANFROST_EXP_GL46
   static const char tag[] = "RPMS-exp-gl46-v2|" __DATE__ "|" __TIME__;
#else
   static const char tag[] = "RPMS-v1|" __DATE__ "|" __TIME__;
#endif
   _mesa_blake3_update(&fp, tag, sizeof(tag));

   const char *renderer = screen->base.get_name(&screen->base);
   if (renderer)
      _mesa_blake3_update(&fp, renderer, strlen(renderer));

   uint64_t meta[8];
   meta[0] = (uint64_t)sizeof(void *);
   meta[1] = (uint64_t)sizeof(struct pan_shader_info);
   meta[2] = (uint64_t)sizeof(struct panfrost_sysvals);
   meta[3] = (uint64_t)sizeof(struct panfrost_shader_key);
   meta[4] = (uint64_t)screen->dev.debug;
   meta[5] = ((uint64_t)screen->dev.arch << 32) |
             (uint64_t)pan_get_compiler_flags(screen->dev.arch);
   meta[6] = (uint64_t)panfrost_device_gpu_id(&screen->dev);
   meta[7] = (uint64_t)PAN_WIN_CACHE_VERSION;
   _mesa_blake3_update(&fp, meta, sizeof(meta));

   HMODULE hmod = NULL;
   if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          (LPCWSTR)(uintptr_t)&panfrost_disk_cache_init,
                          &hmod) && hmod) {
      const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)hmod;
      if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 &&
          dos->e_lfanew < 4096) {
         const IMAGE_NT_HEADERS *nt =
            (const IMAGE_NT_HEADERS *)((const uint8_t *)hmod + dos->e_lfanew);
         if (nt->Signature == IMAGE_NT_SIGNATURE) {
            uint32_t pe_sig[3];
            pe_sig[0] = nt->FileHeader.TimeDateStamp;
            pe_sig[1] = nt->OptionalHeader.SizeOfImage;
            pe_sig[2] = nt->OptionalHeader.CheckSum;
            _mesa_blake3_update(&fp, pe_sig, sizeof(pe_sig));
         }
      }
   }
   _mesa_blake3_final(&fp, wc->driver_fingerprint);

   wchar_t env_dir[MAX_PATH];
   DWORD n = 0;
#ifdef PANFROST_EXP_GL46
   n = GetEnvironmentVariableW(L"PANFROST_EXP_CACHE_DIR", env_dir, MAX_PATH);
   if (n > 0 && n < MAX_PATH) {
      wc->disk_enabled = pan_win_try_root(wc, env_dir, false);
   }
#endif
   if (!wc->disk_enabled) {
      n = GetEnvironmentVariableW(L"MALI_SHADER_CACHE_DIR", env_dir, MAX_PATH);
      if (n > 0 && n < MAX_PATH) {
         wc->disk_enabled = pan_win_try_root(wc, env_dir, false);
      }
   }
   if (!wc->disk_enabled) {
      n = GetEnvironmentVariableW(L"LOCALAPPDATA", env_dir, MAX_PATH);
      if (n > 0 && n < MAX_PATH)
         wc->disk_enabled = pan_win_try_root(wc, env_dir, true);
   }
   if (!wc->disk_enabled) {
      n = GetEnvironmentVariableW(L"TEMP", env_dir, MAX_PATH);
      if (n > 0 && n < MAX_PATH)
         wc->disk_enabled = pan_win_try_root(wc, env_dir, true);
   }

   screen->disk_cache = (struct disk_cache *)wc;
}

void
panfrost_disk_cache_destroy(struct panfrost_screen *screen)
{
   if (!screen || !screen->disk_cache)
      return;

   struct pan_win_shader_cache *wc =
      (struct pan_win_shader_cache *)screen->disk_cache;
   screen->disk_cache = NULL;

   if (wc->stats_enabled) {
      fprintf(stderr,
              "[mali shader cache] ram_hits=%ld disk_hits=%ld misses=%ld stores=%ld disk_writes=%ld disk=%s\n",
              (long)wc->ram_hits, (long)wc->disk_hits, (long)wc->misses,
              (long)wc->stores, (long)wc->disk_writes,
              wc->disk_enabled ? "on" : "off");
   }

   for (unsigned s = 0; s < PAN_WIN_CACHE_SETS; ++s) {
      for (unsigned w = 0; w < PAN_WIN_CACHE_WAYS; ++w) {
         free(wc->sets[s].ways[w].binary_data);
      }
   }

   free(wc);
}

#ifdef PANFROST_EXP_GL46
#include "pan_exp_gl46.h"

void
pan_exp_disk_cache_get_stats(struct disk_cache *cache,
                             struct pan_exp_cache_stats *out)
{
   if (!out)
      return;
   memset(out, 0, sizeof(*out));
   if (!cache)
      return;
   const struct pan_win_shader_cache *wc =
      (const struct pan_win_shader_cache *)cache;
   out->ram_hits = (uint32_t)wc->ram_hits;
   out->disk_hits = (uint32_t)wc->disk_hits;
   out->misses = (uint32_t)wc->misses;
   out->stores = (uint32_t)wc->stores;
   out->disk_writes = (uint32_t)wc->disk_writes;
   out->corrupt_evictions = (uint32_t)wc->corrupt_evictions;
   out->disk_enabled = wc->disk_enabled;
}

bool
pan_exp_disk_cache_get_entry_path(struct disk_cache *cache,
                                  const struct panfrost_uncompiled_shader *uncompiled,
                                  const struct panfrost_shader_key *key,
                                  wchar_t *out_path, size_t out_path_cap)
{
   if (!cache || !uncompiled || !key || !out_path || out_path_cap == 0)
      return false;
   const struct pan_win_shader_cache *wc =
      (const struct pan_win_shader_cache *)cache;
   if (!wc->disk_enabled)
      return false;
   uint8_t cache_key[BLAKE3_OUT_LEN];
   pan_win_compute_key(wc, uncompiled, key, cache_key);
   wchar_t bucket_dir[PAN_WIN_CACHE_PATH_CAP];
   return pan_win_build_entry_paths(wc, cache_key, bucket_dir,
                                    PAN_WIN_CACHE_PATH_CAP,
                                    out_path, out_path_cap);
}
#endif

#else

void
panfrost_disk_cache_store(struct disk_cache *cache,
                          const struct panfrost_uncompiled_shader *uncompiled,
                          const struct panfrost_shader_key *key,
                          const struct panfrost_shader_binary *binary)
{
   (void)cache;
   (void)uncompiled;
   (void)key;
   (void)binary;
}

bool
panfrost_disk_cache_retrieve(struct disk_cache *cache,
                             const struct panfrost_uncompiled_shader *uncompiled,
                             const struct panfrost_shader_key *key,
                             struct panfrost_shader_binary *binary)
{
   (void)cache;
   (void)uncompiled;
   (void)key;
   (void)binary;
   return false;
}

void
panfrost_disk_cache_init(struct panfrost_screen *screen)
{
   (void)screen;
}

void
panfrost_disk_cache_destroy(struct panfrost_screen *screen)
{
   (void)screen;
}

#endif
