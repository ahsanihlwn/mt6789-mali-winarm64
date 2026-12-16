/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef RENNSPROJECT_MT6789_GPU_RAILS_H
#define RENNSPROJECT_MT6789_GPU_RAILS_H

/* Private Windows kernel callback.
 * Read-only query: Argument1 = RENNSPROJECT_MT6789_GPU_RAILS_QUERY*, Argument2 = NULL.
 * Bounded voltage ramp (850..900 mV stock OPP window):
 *   Argument1 = RENNSPROJECT_MT6789_GPU_RAILS_QUERY* (receives post-ramp readback),
 *   Argument2 = RENNSPROJECT_MT6789_GPU_RAILS_SET*.
 * Both callers invoke at PASSIVE_LEVEL and keep structs valid through return. */
#define RENNSPROJECT_MT6789_GPU_RAILS_CALLBACK L"\\Callback\\RennsprojectMt6789GpuRailsV1"

typedef struct _RENNSPROJECT_MT6789_GPU_RAILS_QUERY {
    ULONG Size;
    NTSTATUS Status;
    ULONGLONG SampleQpc;
    ULONG VgpuSetUv;
    ULONG VsramActiveUv;
} RENNSPROJECT_MT6789_GPU_RAILS_QUERY;

C_ASSERT(sizeof(RENNSPROJECT_MT6789_GPU_RAILS_QUERY) == 24);

#define RENNSPROJECT_MT6789_GPU_RAILS_SET_MAGIC 0x5241494Cu /* 'RAIL' */
#define RENNSPROJECT_MT6789_GPU_RAIL_MIN_UV     850000u
#define RENNSPROJECT_MT6789_GPU_RAIL_MAX_UV     900000u
#define RENNSPROJECT_MT6789_GPU_RAIL_STEP_UV    6250u

typedef struct _RENNSPROJECT_MT6789_GPU_RAILS_SET {
    ULONG Magic;
    ULONG Size;
    ULONG TargetUv;
    NTSTATUS Status;
} RENNSPROJECT_MT6789_GPU_RAILS_SET;

C_ASSERT(sizeof(RENNSPROJECT_MT6789_GPU_RAILS_SET) == 16);

#endif
