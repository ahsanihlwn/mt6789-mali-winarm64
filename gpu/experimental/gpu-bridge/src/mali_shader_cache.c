/* SPDX-License-Identifier: MIT */
/*
 * mali_shader_cache.c - Two-tier L1 RAM + L2 Win32 Disk Valhall v9 shader cache.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "mali_shader_cache.h"
#include "mali_mesa_dxil_bridge.h"
#include <stdlib.h>
#include <string.h>

#define MALI_CACHE_RECORD_MAGIC   0x4339564Du /* 'MV9C' */
#define MALI_CACHE_RECORD_VERSION 3u

typedef struct MaliDiskCacheHeader {
    uint32_t magic;
    uint32_t version;
    uint64_t key_hash;
    uint32_t stage;
    uint32_t v9_stage;
    uint16_t preload_mask;
    uint16_t flags;
    uint32_t insn_count;
    uint32_t lowered_ops;
    uint32_t tg_x;
    uint32_t tg_y;
    uint32_t tg_z;
    uint64_t payload_checksum;
} MaliDiskCacheHeader;

static uint64_t MixKey(uint64_t bytecode_hash, MaliShaderStage stage)
{
    uint64_t k = bytecode_hash ^ ((uint64_t)stage * 0x9E3779B97F4A7C15ull);
    k ^= k >> 33;
    k *= 0xFF51AFD7ED558CCDull;
    k ^= k >> 33;
    return k ? k : 1ull;
}

static size_t StrLenC(const char *s)
{
    size_t n = 0u;
    if (!s) return 0u;
    while (s[n]) n++;
    return n;
}

static void CopyStrC(char *dst, size_t cap, const char *src)
{
    size_t i = 0u;
    if (!dst || cap == 0u) return;
    if (src) {
        while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
    }
    dst[i] = '\0';
}

static void AppendStrC(char *dst, size_t cap, const char *src)
{
    size_t n = StrLenC(dst);
    size_t i = 0u;
    if (!dst || !src || cap == 0u) return;
    while (src[i] && n + 1u < cap)
        dst[n++] = src[i++];
    dst[n] = '\0';
}

static void InsertRam(MaliShaderCache *cache, uint64_t key, MaliShaderStage stage,
                      const MaliValhallCompiledShader *compiled)
{
    if (!cache || !cache->entries || !compiled)
        return;
    const uint32_t mask = MALI_SHADER_CACHE_SLOTS - 1u;
    uint32_t slot = (uint32_t)key & mask;
    for (uint32_t probe = 0u; probe < MALI_SHADER_CACHE_SLOTS; ++probe) {
        MaliShaderCacheEntry *e = &cache->entries[(slot + probe) & mask];
        if (!e->occupied || (e->key_hash == key && e->stage == stage)) {
            if (!e->occupied)
                cache->stats.entries_live++;
            e->occupied = true;
            e->key_hash = key;
            e->stage    = stage;
            e->compiled = *compiled;
            return;
        }
    }
    /* Table full: evict direct-mapped slot cleanly. */
    MaliShaderCacheEntry *e = &cache->entries[slot];
    e->occupied = true;
    e->key_hash = key;
    e->stage    = stage;
    e->compiled = *compiled;
}

static const MaliShaderCacheEntry *LookupRam(const MaliShaderCache *cache, uint64_t key, MaliShaderStage stage)
{
    if (!cache || !cache->entries)
        return NULL;
    const uint32_t mask = MALI_SHADER_CACHE_SLOTS - 1u;
    uint32_t slot = (uint32_t)key & mask;
    for (uint32_t probe = 0u; probe < MALI_SHADER_CACHE_SLOTS; ++probe) {
        const MaliShaderCacheEntry *e = &cache->entries[(slot + probe) & mask];
        if (!e->occupied)
            return NULL;
        if (e->key_hash == key && e->stage == stage)
            return e;
    }
    return NULL;
}

static void LoadFromDisk(MaliShaderCache *cache)
{
    if (!cache || !cache->disk_enabled || !cache->disk_path[0])
        return;
    HANDLE h = CreateFileA(cache->disk_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;

    for (;;) {
        MaliDiskCacheHeader hdr;
        DWORD got = 0u;
        if (!ReadFile(h, &hdr, (DWORD)sizeof(hdr), &got, NULL) || got != sizeof(hdr))
            break;
        if (hdr.magic != MALI_CACHE_RECORD_MAGIC ||
            hdr.version != MALI_CACHE_RECORD_VERSION ||
            hdr.insn_count == 0u || hdr.insn_count > MALI_VALHALL_MAX_COMPILED_INSNS) {
            break;
        }

        MaliValhallCompiledShader sh;
        memset(&sh, 0, sizeof(sh));
        const DWORD payload_bytes = hdr.insn_count * (DWORD)sizeof(uint64_t);
        if (!ReadFile(h, sh.insns, payload_bytes, &got, NULL) || got != payload_bytes)
            break;

        const uint64_t chk = MaliShaderHashBytes(sh.insns, payload_bytes);
        if (chk != hdr.payload_checksum)
            break;

        sh.info.stage         = (MaliShaderStage)hdr.stage;
        sh.info.bytecode_hash = hdr.key_hash;
        sh.info.threadgroup_x = hdr.tg_x;
        sh.info.threadgroup_y = hdr.tg_y;
        sh.info.threadgroup_z = hdr.tg_z;
        sh.v9_stage           = (MaliV9ShaderStage)hdr.v9_stage;
        sh.preload_mask       = hdr.preload_mask;
        sh.insn_count         = hdr.insn_count;
        sh.lowered_d3d_ops    = hdr.lowered_ops;
        sh.used_fallback_stub = (hdr.flags & 1u) != 0u;
        sh.validated          = MaliVaValidateProgram(sh.insns, sh.insn_count, true);
        if (sh.validated) {
            InsertRam(cache, hdr.key_hash, (MaliShaderStage)hdr.stage, &sh);
            cache->stats.disk_hits++;
        }
    }
    CloseHandle(h);
}

static void AppendToDisk(MaliShaderCache *cache, uint64_t key, MaliShaderStage stage,
                         const MaliValhallCompiledShader *sh)
{
    if (!cache || !cache->disk_enabled || !cache->disk_path[0] || !sh || !sh->insn_count)
        return;

    HANDLE h = CreateFileA(cache->disk_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;

    MaliDiskCacheHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic            = MALI_CACHE_RECORD_MAGIC;
    hdr.version          = MALI_CACHE_RECORD_VERSION;
    hdr.key_hash         = key;
    hdr.stage            = (uint32_t)stage;
    hdr.v9_stage         = (uint32_t)sh->v9_stage;
    hdr.preload_mask     = sh->preload_mask;
    hdr.flags            = sh->used_fallback_stub ? 1u : 0u;
    hdr.insn_count       = sh->insn_count;
    hdr.lowered_ops      = sh->lowered_d3d_ops;
    hdr.tg_x             = sh->info.threadgroup_x;
    hdr.tg_y             = sh->info.threadgroup_y;
    hdr.tg_z             = sh->info.threadgroup_z;
    hdr.payload_checksum = MaliShaderHashBytes(sh->insns, (size_t)sh->insn_count * sizeof(uint64_t));

    DWORD wr = 0u;
    const DWORD payload_bytes = sh->insn_count * (DWORD)sizeof(uint64_t);
    if (WriteFile(h, &hdr, (DWORD)sizeof(hdr), &wr, NULL) && wr == sizeof(hdr) &&
        WriteFile(h, sh->insns, payload_bytes, &wr, NULL) && wr == payload_bytes) {
        cache->stats.disk_writes++;
    }
    CloseHandle(h);
}

bool MaliShaderCacheInit(MaliShaderCache *cache, const char *custom_disk_path)
{
    if (!cache)
        return false;
    memset(cache, 0, sizeof(*cache));

    cache->entries = (MaliShaderCacheEntry *)calloc(MALI_SHADER_CACHE_SLOTS, sizeof(MaliShaderCacheEntry));
    if (!cache->entries)
        return false;

    if (custom_disk_path == NULL) {
        char local_app[200];
        DWORD len = GetEnvironmentVariableA("LOCALAPPDATA", local_app, (DWORD)sizeof(local_app));
        if (len > 0u && len < sizeof(local_app) - 48u) {
            CopyStrC(cache->disk_path, sizeof(cache->disk_path), local_app);
            AppendStrC(cache->disk_path, sizeof(cache->disk_path), "\\MaliExpCache");
            CreateDirectoryA(cache->disk_path, NULL);
            AppendStrC(cache->disk_path, sizeof(cache->disk_path), "\\valhall_v9_shaders.bin");
            cache->disk_enabled = true;
        }
    } else if (custom_disk_path[0] != '\0') {
        CopyStrC(cache->disk_path, sizeof(cache->disk_path), custom_disk_path);
        cache->disk_enabled = true;
    }

    if (cache->disk_enabled)
        LoadFromDisk(cache);

    /* Opportunistically attach mali_dxbc_valhall_compiler.dll if deployed alongside UMD. */
    (void)MaliMesaDxilBridgeInit();
    return true;
}

void MaliShaderCacheDestroy(MaliShaderCache *cache)
{
    if (!cache)
        return;
    free(cache->entries);
    memset(cache, 0, sizeof(*cache));
}

bool MaliShaderCacheCompileOrLookup(MaliShaderCache *cache,
                                    const void *bytecode, size_t byte_len,
                                    MaliShaderStage hint_stage,
                                    MaliValhallCompiledShader *out_compiled)
{
    if (!out_compiled)
        return false;

    const uint64_t raw_hash = (bytecode && byte_len > 0u)
                                  ? MaliShaderHashBytes(bytecode, byte_len)
                                  : (0xCAFEBABE00000000ull | (uint64_t)hint_stage);
    const uint64_t key = MixKey(raw_hash, hint_stage);

    if (cache && cache->entries) {
        const MaliShaderCacheEntry *hit = LookupRam(cache, key, hint_stage);
        if (hit) {
            *out_compiled = hit->compiled;
            cache->stats.ram_hits++;
            return true;
        }
    }

    if (!MaliValhallCompileShader(bytecode, byte_len, hint_stage, out_compiled))
        return false;

    if (cache && cache->entries) {
        cache->stats.compiles++;
        InsertRam(cache, key, hint_stage, out_compiled);
        AppendToDisk(cache, key, hint_stage, out_compiled);
    }
    return true;
}
