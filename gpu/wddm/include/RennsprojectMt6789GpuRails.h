/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef RENNSPROJECT_MT6789_GPU_RAILS_H
#define RENNSPROJECT_MT6789_GPU_RAILS_H

/* Private Windows kernel callback. Invoke at PASSIVE_LEVEL with this query as
   Argument1 and NULL as Argument2. The caller keeps the query through return. */
#define RENNSPROJECT_MT6789_GPU_RAILS_CALLBACK L"\\Callback\\RennsprojectMt6789GpuRailsV1"

typedef struct _RENNSPROJECT_MT6789_GPU_RAILS_QUERY {
    ULONG Size;
    NTSTATUS Status;
    ULONGLONG SampleQpc;
    ULONG VgpuSetUv;
    ULONG VsramActiveUv;
} RENNSPROJECT_MT6789_GPU_RAILS_QUERY;

C_ASSERT(sizeof(RENNSPROJECT_MT6789_GPU_RAILS_QUERY) == 24);

#endif
