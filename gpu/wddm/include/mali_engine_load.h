/* SPDX-License-Identifier: MIT */
#ifndef MALI_ENGINE_LOAD_H
#define MALI_ENGINE_LOAD_H

#include <stdint.h>

/* One shared hardware job may run at a time on this backend. The interrupt
 * lock serializes changes to this accumulator and snapshots of it. */
typedef struct _MALI_ENGINE_LOAD {
    uint64_t StartQpc;
    uint64_t CompletedBusyQpc;
    uint32_t Epoch;
    uint32_t Active;
} MALI_ENGINE_LOAD;

static inline void MaliLoadStart(MALI_ENGINE_LOAD *load, uint64_t qpc)
{
    load->StartQpc = qpc;
    load->Active = 1;
}

static inline uint64_t MaliLoadBusyAt(const MALI_ENGINE_LOAD *load, uint64_t qpc)
{
    return load->CompletedBusyQpc + (load->Active ? qpc - load->StartQpc : 0);
}

static inline void MaliLoadComplete(MALI_ENGINE_LOAD *load, uint64_t qpc)
{
    load->CompletedBusyQpc = MaliLoadBusyAt(load, qpc);
    load->Active = 0;
}

static inline void MaliLoadInvalidate(MALI_ENGINE_LOAD *load)
{
    load->Active = 0;
    load->CompletedBusyQpc = 0;
    ++load->Epoch;
}

#endif
