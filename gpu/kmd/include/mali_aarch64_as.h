/* SPDX-License-Identifier: MIT */
#ifndef MALI_AARCH64_AS_H
#define MALI_AARCH64_AS_H

#include <stdint.h>

/* Valhall JM AS0 registers from the MT6789 Mali-G57 MC2 r32p1 register map. */
#define MALI_AS0_TRANSTAB 0x2400u
#define MALI_AS0_MEMATTR  0x2408u
#define MALI_AS0_LOCKADDR 0x2410u
#define MALI_AS0_COMMAND  0x2418u
#define MALI_AS0_STATUS   0x2428u
#define MALI_AS0_TRANSCFG 0x2430u
#define MALI_AS_UPDATE    0x01u
#define MALI_AS_LOCK      0x02u
#define MALI_AS_FLUSH_MEM 0x05u
#define MALI_AS_ACTIVE    0x01u

#define MALI_AS0_CACHE_DEFAULT UINT64_C(0x88)
#define MALI_AS0_NONCOHERENT_4K UINT64_C(0x42000006)

typedef struct {
    void *Context;
    uint32_t (*Read)(void *context, uint32_t offset);
    int (*Write)(void *context, uint32_t offset, uint32_t value);
    void (*Stall)(void *context);
    unsigned PollLimit;
} MALI_AS0_IO;

static inline int
MaliAs0WaitIdle(const MALI_AS0_IO *io)
{
    for (unsigned i = 0; i < io->PollLimit; ++i) {
        uint32_t status = io->Read(io->Context, MALI_AS0_STATUS);
        if (status == UINT32_MAX)
            return 0;
        if (!(status & MALI_AS_ACTIVE))
            return 1;
        io->Stall(io->Context);
    }
    return 0;
}

static inline int
MaliAs0Write64(const MALI_AS0_IO *io, uint32_t offset, uint64_t value)
{
    return io->Write(io->Context, offset, (uint32_t)value) &&
           io->Write(io->Context, offset + sizeof(uint32_t), (uint32_t)(value >> 32));
}

static inline int
MaliAs0FlushAll(const MALI_AS0_IO *io)
{
    const uint64_t full48BitRange = 47; /* base 0, log2(2^48) - 1 */
    return MaliAs0WaitIdle(io) &&
           MaliAs0Write64(io, MALI_AS0_LOCKADDR, full48BitRange) &&
           io->Write(io->Context, MALI_AS0_COMMAND, MALI_AS_LOCK) &&
           MaliAs0WaitIdle(io) &&
           io->Write(io->Context, MALI_AS0_COMMAND, MALI_AS_FLUSH_MEM) &&
           MaliAs0WaitIdle(io);
}

/* Requires the powered GPU exclusively owned and every job slot idle.
 * An unsuccessful switch requires reset before another job or BO release. */
static inline int
MaliAs0Switch(const MALI_AS0_IO *io, uint64_t root, uint64_t attr, uint64_t config)
{
    return MaliAs0FlushAll(io) &&
           MaliAs0Write64(io, MALI_AS0_TRANSTAB, root) &&
           MaliAs0Write64(io, MALI_AS0_MEMATTR, attr) &&
           MaliAs0Write64(io, MALI_AS0_TRANSCFG, config) &&
           io->Write(io->Context, MALI_AS0_COMMAND, MALI_AS_UPDATE) &&
           MaliAs0WaitIdle(io);
}

#endif
