/*
 * RennsProject Direct Native PanCL Persistent Two-Tier SPIR-V Shader Cache
 * (L1 In-Process RAM Cache + L2 Atomic Win32 On-Disk Cache with BLAKE3)
 *
 * ZERO Vulkan, ZERO external runtime deps (pure Win32 + Mesa BLAKE3).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "pancl_disk_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "util/mesa-blake3.h"

#define PANCL_CACHE_MAGIC       0x4C435052u /* 'RPCL' */
#define PANCL_CACHE_VERSION     1u
#define PANCL_CACHE_SPIRV_MAGIC 0x07230203u
#define PANCL_CACHE_MAX_BYTES   (16u * 1024u * 1024u)
#define PANCL_CACHE_SETS        64u
#define PANCL_CACHE_WAYS        4u
#define PANCL_CACHE_PATH_CAP    512u

struct pancl_cache_file_hdr {
   uint32_t magic;
   uint32_t version;
   uint8_t key[BLAKE3_OUT_LEN];
   uint32_t spirv_bytes;
   uint32_t reserved;
   uint8_t payload_blake3[BLAKE3_OUT_LEN];
};

struct pancl_ram_entry {
   bool valid;
   uint8_t key[BLAKE3_OUT_LEN];
   uint32_t spirv_bytes;
   uint32_t *words;
};

struct pancl_ram_set {
   uint8_t next_victim;
   struct pancl_ram_entry ways[PANCL_CACHE_WAYS];
};

struct pancl_disk_cache {
   SRWLOCK lock;
   uint8_t driver_fingerprint[BLAKE3_OUT_LEN];
   bool disk_enabled;
   bool stats_enabled;
   wchar_t root_dir[PANCL_CACHE_PATH_CAP];
   uint8_t bucket_created[256];
   volatile LONG tmp_seq;
   volatile LONG ram_hits;
   volatile LONG disk_hits;
   volatile LONG misses;
   volatile LONG stores;
   volatile LONG disk_writes;
   volatile LONG corrupt_evictions;
   struct pancl_ram_set sets[PANCL_CACHE_SETS];
};

static bool
pancl_env_flag_enabled(const wchar_t *name)
{
   wchar_t buf[32];
   DWORD n = GetEnvironmentVariableW(name, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
   if (n == 0 || n >= (DWORD)(sizeof(buf) / sizeof(buf[0])))
      return false;
   return (buf[0] != L'0' && buf[0] != L'\0' && buf[0] != L'f' && buf[0] != L'F' &&
           buf[0] != L'n' && buf[0] != L'N');
}

static bool
pancl_ensure_dir_exists(const wchar_t *dir)
{
   if (!dir || !dir[0])
      return false;
   if (CreateDirectoryW(dir, NULL))
      return true;
   return GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool
pancl_mkdir_recursive(const wchar_t *path)
{
   wchar_t tmp[PANCL_CACHE_PATH_CAP];
   size_t len = wcslen(path);
   if (len == 0 || len >= PANCL_CACHE_PATH_CAP)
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
            pancl_ensure_dir_exists(tmp);
         tmp[i] = saved;
      }
   }
   return pancl_ensure_dir_exists(tmp);
}

static void
pancl_format_hex_w(const uint8_t *bytes, size_t count, wchar_t *out)
{
   static const wchar_t hex[16] = L"0123456789abcdef";
   for (size_t i = 0; i < count; ++i) {
      out[i * 2] = hex[(bytes[i] >> 4) & 0xFu];
      out[i * 2 + 1] = hex[bytes[i] & 0xFu];
   }
   out[count * 2] = L'\0';
}

static bool
pancl_build_entry_paths(const pancl_disk_cache *c,
                        const uint8_t key[BLAKE3_OUT_LEN],
                        wchar_t *bucket_dir, size_t bucket_cap,
                        wchar_t *file_path, size_t file_cap)
{
   if (!c || !c->disk_enabled)
      return false;

   wchar_t hex_key[BLAKE3_OUT_LEN * 2 + 1];
   pancl_format_hex_w(key, BLAKE3_OUT_LEN, hex_key);

   int nb = _snwprintf(bucket_dir, bucket_cap, L"%ls\\%c%c",
                       c->root_dir, hex_key[0], hex_key[1]);
   if (nb <= 0 || (size_t)nb >= bucket_cap)
      return false;

   int nf = _snwprintf(file_path, file_cap, L"%ls\\%ls.spvbin",
                       bucket_dir, hex_key);
   if (nf <= 0 || (size_t)nf >= file_cap)
      return false;

   return true;
}

static bool
pancl_read_exact(HANDLE h, void *buf, DWORD bytes)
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
pancl_write_exact(HANDLE h, const void *buf, DWORD bytes)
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
pancl_try_root(pancl_disk_cache *c, const wchar_t *base, bool append_subdirs)
{
   if (!base || !base[0])
      return false;

#if defined(_M_ARM64) || defined(__aarch64__)
   const wchar_t *arch = L"arm64";
#elif defined(_M_X64) || defined(__x86_64__)
   const wchar_t *arch = L"x64";
#else
   const wchar_t *arch = L"x86";
#endif

   int n;
   if (append_subdirs) {
      n = _snwprintf(c->root_dir, PANCL_CACHE_PATH_CAP,
                     L"%ls\\RennsProject\\PanCLCache\\v1\\%ls", base, arch);
   } else {
      n = _snwprintf(c->root_dir, PANCL_CACHE_PATH_CAP,
                     L"%ls\\v1\\%ls", base, arch);
   }
   if (n <= 0 || (size_t)n >= PANCL_CACHE_PATH_CAP)
      return false;

   return pancl_mkdir_recursive(c->root_dir);
}

pancl_disk_cache *
pancl_cache_create(const wchar_t *root_dir_override,
                   uint64_t gpu_id,
                   uint32_t address_bits)
{
   if (!root_dir_override && pancl_env_flag_enabled(L"PANCL_CACHE_DISABLE"))
      return NULL;

   pancl_disk_cache *c = (pancl_disk_cache *)calloc(1, sizeof(*c));
   if (!c)
      return NULL;

   InitializeSRWLock(&c->lock);
   c->stats_enabled = pancl_env_flag_enabled(L"PANCL_CACHE_STATS");

   /* Deterministic binary + ABI + target fingerprint */
   struct mesa_blake3 fp;
   _mesa_blake3_init(&fp);
   static const char tag[] = "RPCL-v1|" __DATE__ "|" __TIME__;
   _mesa_blake3_update(&fp, tag, sizeof(tag));

   uint64_t meta[6];
   meta[0] = (uint64_t)sizeof(void *);
   meta[1] = (uint64_t)PANCL_CACHE_ABI_VERSION;
   meta[2] = (uint64_t)PANCL_CACHE_VERSION;
   meta[3] = gpu_id;
   meta[4] = (uint64_t)address_bits;
   meta[5] = (uint64_t)sizeof(struct pancl_cache_file_hdr);
   _mesa_blake3_update(&fp, meta, sizeof(meta));

   HMODULE hmod = NULL;
   if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          (LPCWSTR)(uintptr_t)&pancl_cache_create,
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
   _mesa_blake3_final(&fp, c->driver_fingerprint);

   if (root_dir_override && root_dir_override[0]) {
      c->disk_enabled = pancl_try_root(c, root_dir_override, false);
   } else {
      wchar_t env_dir[MAX_PATH];
      DWORD n = GetEnvironmentVariableW(L"PANCL_CACHE_DIR", env_dir, MAX_PATH);
      if (n > 0 && n < MAX_PATH)
         c->disk_enabled = pancl_try_root(c, env_dir, false);
      if (!c->disk_enabled) {
         n = GetEnvironmentVariableW(L"LOCALAPPDATA", env_dir, MAX_PATH);
         if (n > 0 && n < MAX_PATH)
            c->disk_enabled = pancl_try_root(c, env_dir, true);
      }
      if (!c->disk_enabled) {
         n = GetEnvironmentVariableW(L"TEMP", env_dir, MAX_PATH);
         if (n > 0 && n < MAX_PATH)
            c->disk_enabled = pancl_try_root(c, env_dir, true);
      }
   }

   return c;
}

void
pancl_cache_destroy(pancl_disk_cache *c)
{
   if (!c)
      return;

   if (c->stats_enabled) {
      fprintf(stderr,
              "[pancl cache] ram_hits=%ld disk_hits=%ld misses=%ld stores=%ld "
              "disk_writes=%ld corrupt_evictions=%ld disk=%s\n",
              (long)c->ram_hits, (long)c->disk_hits, (long)c->misses,
              (long)c->stores, (long)c->disk_writes, (long)c->corrupt_evictions,
              c->disk_enabled ? "on" : "off");
   }

   for (unsigned s = 0; s < PANCL_CACHE_SETS; ++s) {
      for (unsigned w = 0; w < PANCL_CACHE_WAYS; ++w) {
         free(c->sets[s].ways[w].words);
      }
   }
   free(c);
}

static INIT_ONCE g_default_cache_once = INIT_ONCE_STATIC_INIT;
static pancl_disk_cache *g_default_cache = NULL;

typedef struct pancl_default_cache_init_args {
   uint64_t gpu_id;
   uint32_t address_bits;
} pancl_default_cache_init_args;

static BOOL CALLBACK
pancl_default_cache_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
   (void)once; (void)ctx;
   const pancl_default_cache_init_args *args =
      (const pancl_default_cache_init_args *)param;
   g_default_cache = pancl_cache_create(
      NULL,
      args ? args->gpu_id : 0x90930010ull,
      args ? args->address_bits : 64u);
   return TRUE;
}

pancl_disk_cache *
pancl_cache_get_default(uint64_t gpu_id, uint32_t address_bits)
{
   pancl_default_cache_init_args args = { gpu_id, address_bits };
   InitOnceExecuteOnce(&g_default_cache_once, pancl_default_cache_init_cb,
                       &args, NULL);
   return g_default_cache;
}

void
pancl_cache_compute_key(const pancl_disk_cache *c,
                        const char *source_text, size_t source_len,
                        const char *build_options,
                        uint8_t out_key[32])
{
   struct mesa_blake3 h;
   _mesa_blake3_init(&h);
   if (c)
      _mesa_blake3_update(&h, c->driver_fingerprint, sizeof(c->driver_fingerprint));

   const char *opts = build_options ? build_options : "";
   uint64_t opts_len = (uint64_t)strlen(opts);
   uint64_t src_len64 = (uint64_t)source_len;

   _mesa_blake3_update(&h, &opts_len, sizeof(opts_len));
   if (opts_len > 0)
      _mesa_blake3_update(&h, opts, (size_t)opts_len);

   _mesa_blake3_update(&h, &src_len64, sizeof(src_len64));
   if (source_text && source_len > 0)
      _mesa_blake3_update(&h, source_text, source_len);

   _mesa_blake3_final(&h, out_key);
}

static void
pancl_ram_insert(pancl_disk_cache *c, const uint8_t key[BLAKE3_OUT_LEN],
                 const uint32_t *words, uint32_t spirv_bytes)
{
   uint32_t *copy = (uint32_t *)malloc(spirv_bytes);
   if (!copy)
      return;
   memcpy(copy, words, spirv_bytes);

   AcquireSRWLockExclusive(&c->lock);
   struct pancl_ram_set *set = &c->sets[key[0] & (PANCL_CACHE_SETS - 1u)];
   for (unsigned w = 0; w < PANCL_CACHE_WAYS; ++w) {
      if (set->ways[w].valid &&
          memcmp(set->ways[w].key, key, BLAKE3_OUT_LEN) == 0) {
         ReleaseSRWLockExclusive(&c->lock);
         free(copy);
         return;
      }
   }

   unsigned slot = set->next_victim & (PANCL_CACHE_WAYS - 1u);
   for (unsigned w = 0; w < PANCL_CACHE_WAYS; ++w) {
      if (!set->ways[w].valid) {
         slot = w;
         break;
      }
   }
   set->next_victim = (uint8_t)((slot + 1u) & (PANCL_CACHE_WAYS - 1u));

   struct pancl_ram_entry *e = &set->ways[slot];
   uint32_t *old = e->words;
   e->valid = true;
   memcpy(e->key, key, BLAKE3_OUT_LEN);
   e->spirv_bytes = spirv_bytes;
   e->words = copy;

   ReleaseSRWLockExclusive(&c->lock);
   free(old);
}

static bool
pancl_ram_lookup(pancl_disk_cache *c, const uint8_t key[BLAKE3_OUT_LEN],
                 uint32_t **out_words, size_t *out_word_count)
{
   bool found = false;
   AcquireSRWLockShared(&c->lock);
   const struct pancl_ram_set *set = &c->sets[key[0] & (PANCL_CACHE_SETS - 1u)];
   for (unsigned w = 0; w < PANCL_CACHE_WAYS; ++w) {
      const struct pancl_ram_entry *e = &set->ways[w];
      if (!e->valid || memcmp(e->key, key, BLAKE3_OUT_LEN) != 0)
         continue;
      uint32_t *copy = (uint32_t *)malloc(e->spirv_bytes);
      if (!copy)
         break;
      memcpy(copy, e->words, e->spirv_bytes);
      *out_words = copy;
      *out_word_count = e->spirv_bytes / 4u;
      found = true;
      break;
   }
   ReleaseSRWLockShared(&c->lock);
   return found;
}

static bool
pancl_disk_lookup(pancl_disk_cache *c, const uint8_t key[BLAKE3_OUT_LEN],
                  uint32_t **out_words, size_t *out_word_count)
{
   if (!c->disk_enabled)
      return false;

   wchar_t bucket_dir[PANCL_CACHE_PATH_CAP];
   wchar_t file_path[PANCL_CACHE_PATH_CAP];
   if (!pancl_build_entry_paths(c, key, bucket_dir, PANCL_CACHE_PATH_CAP,
                                file_path, PANCL_CACHE_PATH_CAP))
      return false;

   HANDLE h = CreateFileW(file_path, GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_DELETE,
                          NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   if (h == INVALID_HANDLE_VALUE)
      return false;

   LARGE_INTEGER fsz;
   bool ok = false;
   bool corrupt = false;
   struct pancl_cache_file_hdr hdr;
   uint32_t *words = NULL;

   if (!GetFileSizeEx(h, &fsz) ||
       fsz.QuadPart < (LONGLONG)(sizeof(hdr) + 20u) ||
       fsz.QuadPart > (LONGLONG)(sizeof(hdr) + PANCL_CACHE_MAX_BYTES)) {
      corrupt = true;
      goto done;
   }

   if (!pancl_read_exact(h, &hdr, (DWORD)sizeof(hdr))) {
      corrupt = true;
      goto done;
   }

   if (hdr.magic != PANCL_CACHE_MAGIC ||
       hdr.version != PANCL_CACHE_VERSION ||
       memcmp(hdr.key, key, BLAKE3_OUT_LEN) != 0 ||
       hdr.spirv_bytes < 20u ||
       hdr.spirv_bytes > PANCL_CACHE_MAX_BYTES ||
       (hdr.spirv_bytes & 3u) != 0) {
      corrupt = true;
      goto done;
   }

   if (fsz.QuadPart != (LONGLONG)sizeof(hdr) + (LONGLONG)hdr.spirv_bytes) {
      corrupt = true;
      goto done;
   }

   words = (uint32_t *)malloc(hdr.spirv_bytes);
   if (!words)
      goto done;

   if (!pancl_read_exact(h, words, (DWORD)hdr.spirv_bytes)) {
      corrupt = true;
      goto done;
   }

   if (words[0] != PANCL_CACHE_SPIRV_MAGIC) {
      corrupt = true;
      goto done;
   }

   uint8_t check_hash[BLAKE3_OUT_LEN];
   _mesa_blake3_compute(words, hdr.spirv_bytes, check_hash);
   if (memcmp(check_hash, hdr.payload_blake3, BLAKE3_OUT_LEN) != 0) {
      corrupt = true;
      goto done;
   }

   *out_words = words;
   *out_word_count = hdr.spirv_bytes / 4u;
   ok = true;

done:
   CloseHandle(h);
   if (corrupt) {
      DeleteFileW(file_path);
      InterlockedIncrement(&c->corrupt_evictions);
   }
   if (ok) {
      pancl_ram_insert(c, key, words, hdr.spirv_bytes);
   } else {
      free(words);
   }
   return ok;
}

static void
pancl_disk_store(pancl_disk_cache *c, const uint8_t key[BLAKE3_OUT_LEN],
                 const uint32_t *words, uint32_t spirv_bytes)
{
   if (!c->disk_enabled || spirv_bytes < 20u || spirv_bytes > PANCL_CACHE_MAX_BYTES)
      return;

   wchar_t bucket_dir[PANCL_CACHE_PATH_CAP];
   wchar_t file_path[PANCL_CACHE_PATH_CAP];
   if (!pancl_build_entry_paths(c, key, bucket_dir, PANCL_CACHE_PATH_CAP,
                                file_path, PANCL_CACHE_PATH_CAP))
      return;

   if (GetFileAttributesW(file_path) != INVALID_FILE_ATTRIBUTES)
      return;

   if (!c->bucket_created[key[0]]) {
      if (pancl_ensure_dir_exists(bucket_dir))
         c->bucket_created[key[0]] = 1;
      else
         return;
   }

   LONG seq = InterlockedIncrement(&c->tmp_seq);
   wchar_t tmp_path[PANCL_CACHE_PATH_CAP];
   int nt = _snwprintf(tmp_path, PANCL_CACHE_PATH_CAP,
                       L"%ls.t%lu.%lu.%ld",
                       file_path,
                       (unsigned long)GetCurrentProcessId(),
                       (unsigned long)GetCurrentThreadId(),
                       (long)seq);
   if (nt <= 0 || (size_t)nt >= PANCL_CACHE_PATH_CAP)
      return;

   HANDLE h = CreateFileW(tmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);
   if (h == INVALID_HANDLE_VALUE)
      return;

   struct pancl_cache_file_hdr hdr;
   memset(&hdr, 0, sizeof(hdr));
   hdr.magic = PANCL_CACHE_MAGIC;
   hdr.version = PANCL_CACHE_VERSION;
   memcpy(hdr.key, key, BLAKE3_OUT_LEN);
   hdr.spirv_bytes = spirv_bytes;
   _mesa_blake3_compute(words, spirv_bytes, hdr.payload_blake3);

   bool ok = pancl_write_exact(h, &hdr, (DWORD)sizeof(hdr)) &&
             pancl_write_exact(h, words, (DWORD)spirv_bytes);
   CloseHandle(h);

   if (ok && MoveFileExW(tmp_path, file_path, MOVEFILE_REPLACE_EXISTING)) {
      InterlockedIncrement(&c->disk_writes);
   } else {
      DeleteFileW(tmp_path);
   }
}

bool
pancl_cache_lookup(pancl_disk_cache *c,
                   const char *source_text, size_t source_len,
                   const char *build_options,
                   uint32_t **out_words, size_t *out_word_count)
{
   if (!c || !source_text || source_len == 0 || !out_words || !out_word_count)
      return false;

   uint8_t key[BLAKE3_OUT_LEN];
   pancl_cache_compute_key(c, source_text, source_len, build_options, key);

   if (pancl_ram_lookup(c, key, out_words, out_word_count)) {
      InterlockedIncrement(&c->ram_hits);
      return true;
   }

   if (pancl_disk_lookup(c, key, out_words, out_word_count)) {
      InterlockedIncrement(&c->disk_hits);
      return true;
   }

   InterlockedIncrement(&c->misses);
   return false;
}

void
pancl_cache_store(pancl_disk_cache *c,
                  const char *source_text, size_t source_len,
                  const char *build_options,
                  const uint32_t *words, size_t word_count)
{
   if (!c || !source_text || source_len == 0 || !words || word_count < 5)
      return;
   if (words[0] != PANCL_CACHE_SPIRV_MAGIC)
      return;
   size_t bytes = word_count * 4u;
   if (bytes > PANCL_CACHE_MAX_BYTES)
      return;

   uint8_t key[BLAKE3_OUT_LEN];
   pancl_cache_compute_key(c, source_text, source_len, build_options, key);

   InterlockedIncrement(&c->stores);
   pancl_ram_insert(c, key, words, (uint32_t)bytes);
   pancl_disk_store(c, key, words, (uint32_t)bytes);
}

void
pancl_cache_get_stats(const pancl_disk_cache *c, pancl_cache_stats *out)
{
   if (!out)
      return;
   memset(out, 0, sizeof(*out));
   if (!c)
      return;
   out->ram_hits = (uint32_t)c->ram_hits;
   out->disk_hits = (uint32_t)c->disk_hits;
   out->misses = (uint32_t)c->misses;
   out->stores = (uint32_t)c->stores;
   out->disk_writes = (uint32_t)c->disk_writes;
   out->corrupt_evictions = (uint32_t)c->corrupt_evictions;
   out->disk_enabled = c->disk_enabled;
}

bool
pancl_cache_get_entry_path(const pancl_disk_cache *c,
                           const uint8_t key[32],
                           wchar_t *out_path, size_t out_path_cap)
{
   if (!c || !key || !out_path || out_path_cap == 0)
      return false;
   wchar_t bucket_dir[PANCL_CACHE_PATH_CAP];
   return pancl_build_entry_paths(c, key, bucket_dir, PANCL_CACHE_PATH_CAP,
                                  out_path, out_path_cap);
}
