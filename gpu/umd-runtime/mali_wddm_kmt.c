/* Experimental PanVK job-manager transport using native WDDM allocations. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mali_wddm_allocation.h"
#include "mali_wddm_features.h"
#include "mali_wddm_kmt.h"

#define GPU_PAGE_SIZE 4096u
#define JOB_HEADER_BYTES 32u
#define JOB_DONE 1u
#define ALLOCATION_BUCKET_BITS 9u
#define DEFAULT_MAX_INFLIGHT 8u
#define MAX_ALLOWED_INFLIGHT 16u
#define DEFERRED_FREE_MAX_BYTES (64ull * 1024ull * 1024ull)

typedef struct _MALI_KMT_BUFFER {
    struct _MALI_KMT_BUFFER *Next;
    struct _MALI_KMT_BUFFER *Prev;
    struct _MALI_KMT_BUFFER *HashNext;
    struct _MALI_KMT_BUFFER *SyncNext;
    struct _MALI_KMT_BUFFER *PendingSyncNext;
    struct _MALI_KMT_BUFFER *PendingSyncPrev;
    struct _MALI_KMT_BUFFER *DeferredNext;
    D3DKMT_HANDLE Allocation;
    D3DKMT_HANDLE Resource;
    UINT64 Address;
    UINT64 Bytes;
    void *Cpu;
    BOOL Locked;
    BOOL CpuMapped;
    BOOL Executable;
    BOOL SyncedOnce;
    BOOL InPendingSync;
    UINT64 DirtyStart;
    UINT64 DirtyEnd;
    UINT64 PendingFence[2];
    UINT64 RetireFence[2];
    BOOL GpuDirty;
    BOOL CoherentSync;
    BOOL SyncSelected;
    BOOL PostSync;
} MALI_KMT_BUFFER;

typedef struct _MALI_RENDER_FENCE {
    D3DKMT_HANDLE Object;
    const volatile UINT64 *CompletedValue;
    UINT64 NextValue;
} MALI_RENDER_FENCE;

static BOOL SyncBuffer(MALI_WDDM_KMT_DEVICE *device, const MALI_KMT_BUFFER *buffer);
static BOOL IsNodeFenceSignaled(const MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 value);
static BOOL QueueRenderFence(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 *value);
static BOOL QueueRenderCommand(const MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 job);
static BOOL QueueAtomicRenderPair(const MALI_WDDM_KMT_DEVICE *device, UINT64 tiler, UINT64 fragment);

struct _MALI_WDDM_KMT_DEVICE {
    D3DKMT_HANDLE Adapter;
    LUID AdapterLuid;
    D3DKMT_HANDLE Device;
    D3DKMT_HANDLE Contexts[2];
    MALI_RENDER_FENCE RenderFences[2];
    UINT64 SubmittedFence[2];
    UINT64 KbaseActiveFence0;
    MALI_WDDM_RENDER_PAIR_ENTRY BatchPairs[MALI_WDDM_RENDER_PAIR_BATCH_MAX];
    UINT32 BatchCount;
    D3DKMT_CREATEPAGINGQUEUE Paging;
    MALI_WDDM_GPU_FEATURES Features;
    MALI_KMT_BUFFER *Buffers;
    MALI_KMT_BUFFER *PendingSyncHead;
    MALI_KMT_BUFFER *DeferredFreeHead;
    MALI_KMT_BUFFER *DeferredFreeTail;
    UINT64 DeferredFreeBytes;
    MALI_KMT_BUFFER *AllocationBuckets[1u << ALLOCATION_BUCKET_BITS];
    SIZE_T InitialSyncCount;  /* CpuMapped buffers that have not been synced for a job. */
    SIZE_T DirtyBufferCount;  /* CpuMapped + SyncedOnce buffers with DirtyEnd != 0. */
    SRWLOCK Lock;
    SRWLOCK SubmitLock;
    CONDITION_VARIABLE BufferReady;
    UINT BufferWaiters;
    BOOL Lost;
    BOOL DrainRequired;
    BOOL SupportsAtomicPair;
    BOOL SupportsBatchPair;
    BOOL AsyncSubmit;
    BOOL CheckStatus;
    BOOL WcNoKmtSync;         /* Skip no-op D3DKMTInvalidateCache on WC aperture BOs. */
    UINT KbaseSyncMode; /* 0=coherent (batch non-WB BOs), 1=dirty (MEM_SYNC only), 2=all */
    UINT MaxInFlight;
    UINT IdleBatchKickoff;    /* Minimum queued pairs before mid-frame flush when GPU is idle. */
    LARGE_INTEGER QpcFreq;
    LONGLONG SpinBudgetTicks;
    LARGE_INTEGER CounterFrequency;
    LONGLONG UploadTicks;
    LONGLONG QueueTicks;
    LONGLONG InvalidateTicks;
    UINT JobsTimed;
    UINT LastTimingLogJobs;
    UINT RenderPairsTimed;
    UINT64 SyncCalls;
    UINT64 SyncBytes;
};

static BOOL KmtSucceeded(const char *step, NTSTATUS status)
{
    if (status >= 0)
        return TRUE;
    fprintf(stderr, "Mali WDDM %s status=%08lX\n", step, (ULONG)status);
    return FALSE;
}

static void CreateRenderFence(MALI_WDDM_KMT_DEVICE *device, MALI_RENDER_FENCE *fence)
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 create = {0};
    create.hDevice = device->Device;
    create.Info.Type = D3DDDI_MONITORED_FENCE;
    create.Info.Flags.NoGPUAccess = 1;
    create.Info.Flags.NoSignalMaxValueOnTdr = 1;
    if (KmtSucceeded("create render fence", D3DKMTCreateSynchronizationObject2(&create))) {
        fence->Object = create.hSyncObject;
        fence->CompletedValue = create.Info.MonitoredFence.FenceValueCPUVirtualAddress;
    }
}

static BOOL ReadGpuFeatures(D3DKMT_HANDLE adapter, MALI_WDDM_GPU_FEATURES *features)
{
    WCHAR key[512] = {0};
    UINT length = ARRAYSIZE(key);
    D3DKMT_QUERY_PHYSICAL_ADAPTER_PNP_KEY path = {0};
    D3DKMT_QUERYADAPTERINFO query = {0};
    D3DKMT_ESCAPE escape = {0};
    BOOL matched = FALSE;

    path.PnPKeyType = D3DKMT_PNP_KEY_HARDWARE;
    path.pDest = key;
    path.pCchDest = &length;
    query.hAdapter = adapter;
    query.Type = KMTQAITYPE_PHYSICALADAPTERPNPKEY;
    query.pPrivateDriverData = &path;
    query.PrivateDriverDataSize = sizeof(path);
    if (D3DKMTQueryAdapterInfo(&query) >= 0) {
        key[ARRAYSIZE(key) - 1] = 0;
        matched =
            FindStringOrdinal(FIND_ENDSWITH, key, -1, L"\\Enum\\ACPI\\SANI0004\\0", -1, TRUE) >= 0 ||
            FindStringOrdinal(FIND_ENDSWITH, key, -1,
                              L"\\Enum\\ACPI\\SANI0004\\0\\Device Parameters", -1, TRUE) >= 0 ||
            FindStringOrdinal(FIND_ENDSWITH, key, -1, L"\\Enum\\ACPI\\SANI0062\\0", -1, TRUE) >= 0 ||
            FindStringOrdinal(FIND_ENDSWITH, key, -1,
                              L"\\Enum\\ACPI\\SANI0062\\0\\Device Parameters", -1, TRUE) >= 0;
    } else {
        /* On 32-bit WoW64, KMTQAITYPE_PHYSICALADAPTERPNPKEY embeds pointers inside
         * an unthunked private buffer (STATUS_INVALID_PARAMETER). Fall back to
         * pointer-free KMTQAITYPE_ADAPTERREGISTRYINFO so only our Mali adapter
         * receives the driver-private feature escape. */
        D3DKMT_ADAPTERREGISTRYINFO regInfo = {0};
        D3DKMT_QUERYADAPTERINFO regQuery = {0};
        regQuery.hAdapter = adapter;
        regQuery.Type = KMTQAITYPE_ADAPTERREGISTRYINFO;
        regQuery.pPrivateDriverData = &regInfo;
        regQuery.PrivateDriverDataSize = sizeof(regInfo);
        if (D3DKMTQueryAdapterInfo(&regQuery) >= 0) {
            regInfo.AdapterString[ARRAYSIZE(regInfo.AdapterString) - 1] = 0;
            regInfo.BiosString[ARRAYSIZE(regInfo.BiosString) - 1] = 0;
            matched = wcsstr(regInfo.AdapterString, L"Mali") != NULL ||
                      wcsstr(regInfo.BiosString, L"MT6789") != NULL;
        }
    }
    if (!matched)
        return FALSE;
    features->Magic = MALI_WDDM_FEATURES_MAGIC;
    features->Version = MALI_WDDM_FEATURES_VERSION;
    escape.hAdapter = adapter;
    escape.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    escape.pPrivateDriverData = features;
    escape.PrivateDriverDataSize = sizeof(*features);
    return KmtSucceeded("GPU features", D3DKMTEscape(&escape)) &&
        features->Magic == MALI_WDDM_FEATURES_MAGIC && features->Version == MALI_WDDM_FEATURES_VERSION &&
        features->Values[0] == 0x90930010u;
}

MALI_WDDM_KMT_DEVICE *MaliWddmKmtOpen(void)
{
    D3DKMT_ADAPTERINFO adapters[16];
    D3DKMT_ENUMADAPTERS2 list = {ARRAYSIZE(adapters), adapters};
    D3DKMT_CREATEDEVICE create = {0};
    MALI_WDDM_KMT_DEVICE *device = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*device));

    if (!device)
        return NULL;
    InitializeSRWLock(&device->Lock);
    InitializeSRWLock(&device->SubmitLock);
    InitializeConditionVariable(&device->BufferReady);
    if (GetEnvironmentVariableA("MALI_PANVK_TIMING", NULL, 0))
        QueryPerformanceFrequency(&device->CounterFrequency);
    if (QueryPerformanceFrequency(&device->QpcFreq) && device->QpcFreq.QuadPart > 0)
        device->SpinBudgetTicks = device->QpcFreq.QuadPart / 2000; /* 0.5 ms adaptive spin */
    BOOL forceSync = FALSE;
    {
        char cs[16] = {0};
        device->CheckStatus = GetEnvironmentVariableA("MALI_WDDM_CHECK_STATUS", cs, sizeof(cs)) == 1 && cs[0] == '1';
        forceSync = GetEnvironmentVariableA("MALI_WDDM_SYNC", cs, sizeof(cs)) == 1 && cs[0] == '1';
        /* All WDDM aperture allocations use FlagsWddm2.Cached=0 (MmWriteCombined),
         * so CPU writes stream directly to DRAM and only need MemoryBarrier()
         * before submit; D3DKMTInvalidateCache is a kernel no-op on WC pages. */
        device->WcNoKmtSync = !(GetEnvironmentVariableA("MALI_WDDM_FORCE_KMT_SYNC", cs, sizeof(cs)) == 1 && cs[0] == '1');
        device->MaxInFlight = DEFAULT_MAX_INFLIGHT;
        if (GetEnvironmentVariableA("MALI_WDDM_MAX_INFLIGHT", cs, sizeof(cs)) > 0) {
            int depth = atoi(cs);
            if (depth >= 1 && depth <= (int)MAX_ALLOWED_INFLIGHT)
                device->MaxInFlight = (UINT)depth;
        }
        device->IdleBatchKickoff = 8u;
        if (GetEnvironmentVariableA("MALI_WDDM_IDLE_BATCH", cs, sizeof(cs)) > 0) {
            int kick = atoi(cs);
            if (kick >= 1 && kick <= (int)MALI_WDDM_RENDER_PAIR_BATCH_MAX)
                device->IdleBatchKickoff = (UINT)kick;
        }
        device->KbaseSyncMode = 1u; /* Default: dirty (KBASE_IOCTL_MEM_SYNC + WC coherent, empirically 10/10 verified) */
        if (GetEnvironmentVariableA("MALI_KBASE_SYNC", cs, sizeof(cs)) > 0) {
            if (_stricmp(cs, "coherent") == 0 || strcmp(cs, "0") == 0)
                device->KbaseSyncMode = 0u;
            else if (_stricmp(cs, "dirty") == 0 || strcmp(cs, "1") == 0)
                device->KbaseSyncMode = 1u;
            else if (_stricmp(cs, "all") == 0 || strcmp(cs, "2") == 0)
                device->KbaseSyncMode = 2u;
        }
    }
    if (!KmtSucceeded("enumerate adapters", D3DKMTEnumAdapters2(&list)) || list.NumAdapters > ARRAYSIZE(adapters))
        goto fail;
    for (UINT i = 0; i < list.NumAdapters; ++i) {
        D3DKMT_CLOSEADAPTER close = {adapters[i].hAdapter};
        if (!device->Adapter && ReadGpuFeatures(close.hAdapter, &device->Features)) {
            device->Adapter = close.hAdapter;
            device->AdapterLuid = adapters[i].AdapterLuid;
        } else {
            D3DKMTCloseAdapter(&close);
        }
    }
    if (!device->Adapter)
        goto fail;
    create.hAdapter = device->Adapter;
    if (!KmtSucceeded("create device", D3DKMTCreateDevice(&create)))
        goto fail;
    device->Device = create.hDevice;
    device->Paging.hDevice = device->Device;
    if (!KmtSucceeded("create paging queue", D3DKMTCreatePagingQueue(&device->Paging)))
        goto fail;
    for (UINT i = 0; i < ARRAYSIZE(device->Contexts); ++i) {
        D3DKMT_CREATECONTEXTVIRTUAL context = {0};
        context.hDevice = device->Device;
        context.NodeOrdinal = i;
        context.EngineAffinity = 1;
        context.ClientHint = D3DKMT_CLIENTHINT_VULKAN;
        if (!KmtSucceeded("create graphics context", D3DKMTCreateContextVirtual(&context)))
            goto fail;
        device->Contexts[i] = context.hContext;
        CreateRenderFence(device, &device->RenderFences[i]);
    }
    {
        MALI_WDDM_RENDER_PAIR_CAP cap = {
            MALI_WDDM_RENDER_PAIR_CAP_MAGIC,
            MALI_WDDM_RENDER_PAIR_CAP_VERSION,
            0u, 0u
        };
        D3DKMT_ESCAPE capEsc = {0};
        capEsc.hAdapter = device->Adapter;
        capEsc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
        capEsc.pPrivateDriverData = &cap;
        capEsc.PrivateDriverDataSize = sizeof(cap);
        if (D3DKMTEscape(&capEsc) >= 0 &&
            (cap.Flags & MALI_WDDM_RENDER_PAIR_CAP_ISR_CHAIN) != 0u) {
            device->SupportsAtomicPair = TRUE;
            if ((cap.Flags & MALI_WDDM_RENDER_PAIR_CAP_BATCH) != 0u) {
                char nb[8] = {0};
                if (!(GetEnvironmentVariableA("MALI_WDDM_NO_BATCH", nb, sizeof(nb)) == 1 && nb[0] == '1'))
                    device->SupportsBatchPair = TRUE;
            }
        }
    }
    device->AsyncSubmit = device->SupportsAtomicPair &&
                          device->RenderFences[0].Object &&
                          device->RenderFences[0].CompletedValue &&
                          !device->CheckStatus && !forceSync;
    return device;

fail:
    MaliWddmKmtClose(device);
    return NULL;
}

BOOL MaliWddmKmtGetAdapterLuid(const MALI_WDDM_KMT_DEVICE *device, LUID *luid)
{
    if (!device || (!device->AdapterLuid.LowPart && !device->AdapterLuid.HighPart))
        return FALSE;
    *luid = device->AdapterLuid;
    return TRUE;
}

UINT32 MaliWddmKmtFeature(const MALI_WDDM_KMT_DEVICE *device, UINT32 offset)
{
    for (UINT i = 0; i < MALI_WDDM_FEATURE_COUNT; ++i)
        if (MaliWddmFeatureOffsets[i] == offset)
            return device->Features.Values[i];
    return 0;
}

static BOOL IsDirtyTracked(const MALI_KMT_BUFFER *buffer)
{
    return buffer->CpuMapped && buffer->SyncedOnce && buffer->DirtyEnd != 0;
}

static void UpdatePendingSyncList(MALI_WDDM_KMT_DEVICE *device, MALI_KMT_BUFFER *buffer)
{
    const BOOL needSync = buffer->CpuMapped && (!buffer->SyncedOnce || buffer->DirtyEnd != 0);
    if (needSync && !buffer->InPendingSync) {
        buffer->PendingSyncPrev = NULL;
        buffer->PendingSyncNext = device->PendingSyncHead;
        if (device->PendingSyncHead)
            device->PendingSyncHead->PendingSyncPrev = buffer;
        device->PendingSyncHead = buffer;
        buffer->InPendingSync = TRUE;
    } else if (!needSync && buffer->InPendingSync) {
        if (buffer->PendingSyncPrev)
            buffer->PendingSyncPrev->PendingSyncNext = buffer->PendingSyncNext;
        else if (device->PendingSyncHead == buffer)
            device->PendingSyncHead = buffer->PendingSyncNext;
        if (buffer->PendingSyncNext)
            buffer->PendingSyncNext->PendingSyncPrev = buffer->PendingSyncPrev;
        buffer->PendingSyncPrev = NULL;
        buffer->PendingSyncNext = NULL;
        buffer->InPendingSync = FALSE;
    }
}

static BOOL ReleaseBuffer(MALI_WDDM_KMT_DEVICE *device, MALI_KMT_BUFFER *buffer)
{
    BOOL clean = TRUE;

    if (buffer->CpuMapped && !buffer->SyncedOnce)
        --device->InitialSyncCount;
    if (IsDirtyTracked(buffer))
        --device->DirtyBufferCount;
    buffer->CpuMapped = FALSE;
    buffer->DirtyEnd = 0;
    UpdatePendingSyncList(device, buffer);
    if (buffer->Locked) {
        D3DKMT_UNLOCK2 unlock = {device->Device, buffer->Allocation};
        clean &= KmtSucceeded("unlock buffer", D3DKMTUnlock2(&unlock));
    }
    if (buffer->Address) {
        D3DKMT_FREEGPUVIRTUALADDRESS freeVa = {device->Adapter, buffer->Address, buffer->Bytes};
        clean &= KmtSucceeded("free buffer VA", D3DKMTFreeGpuVirtualAddress(&freeVa));
    }
    if (buffer->Allocation || buffer->Resource) {
        D3DKMT_DESTROYALLOCATION2 destroy = {0};
        destroy.hDevice = device->Device;
        destroy.hResource = buffer->Resource;
        if (!buffer->Resource) {
            destroy.phAllocationList = &buffer->Allocation;
            destroy.AllocationCount = 1;
        }
        clean &= KmtSucceeded("destroy buffer", D3DKMTDestroyAllocation2(&destroy));
    }
    HeapFree(GetProcessHeap(), 0, buffer);
    return clean;
}

void MaliWddmKmtClose(MALI_WDDM_KMT_DEVICE *device)
{
    BOOL contextsReleased = TRUE;
    if (!device)
        return;
    if ((device->BatchCount || device->SubmittedFence[0] || device->SubmittedFence[1]) &&
        MaliWddmKmtDrain(device, 5000) != MALI_WDDM_WAIT_OK) {
        device->DrainRequired = TRUE;
    }
    for (UINT i = 0; i < ARRAYSIZE(device->Contexts); ++i) {
        if (device->Contexts[i]) {
            D3DKMT_DESTROYCONTEXT destroy = {device->Contexts[i]};
            contextsReleased &= KmtSucceeded("destroy graphics context", D3DKMTDestroyContext(&destroy));
        }
        if (device->RenderFences[i].Object) {
            D3DKMT_DESTROYSYNCHRONIZATIONOBJECT destroy = {device->RenderFences[i].Object};
            KmtSucceeded("destroy render fence", D3DKMTDestroySynchronizationObject(&destroy));
        }
    }
    while (device->DeferredFreeHead) {
        MALI_KMT_BUFFER *buffer = device->DeferredFreeHead;
        device->DeferredFreeHead = buffer->DeferredNext;
        if (contextsReleased || !device->DrainRequired)
            ReleaseBuffer(device, buffer);
        else
            HeapFree(GetProcessHeap(), 0, buffer);
    }
    device->DeferredFreeTail = NULL;
    device->DeferredFreeBytes = 0;
    while (device->Buffers) {
        MALI_KMT_BUFFER *buffer = device->Buffers;
        device->Buffers = buffer->Next;
        if (contextsReleased || !device->DrainRequired)
            ReleaseBuffer(device, buffer);
        else
            HeapFree(GetProcessHeap(), 0, buffer);
    }
    if (device->Paging.hPagingQueue) {
        D3DDDI_DESTROYPAGINGQUEUE destroy = {device->Paging.hPagingQueue};
        KmtSucceeded("destroy paging queue", D3DKMTDestroyPagingQueue(&destroy));
    }
    if (device->Device) {
        D3DKMT_DESTROYDEVICE destroy = {device->Device};
        KmtSucceeded("destroy device", D3DKMTDestroyDevice(&destroy));
    }
    if (device->Adapter) {
        D3DKMT_CLOSEADAPTER close = {device->Adapter};
        KmtSucceeded("close adapter", D3DKMTCloseAdapter(&close));
    }
    if (device->JobsTimed) {
        const double toMs = 1000.0 / device->CounterFrequency.QuadPart;
        fprintf(stderr, "MALI_WDDM_TIMING jobs=%u upload_ms=%.3f queue_ms=%.3f invalidate_ms=%.3f"
                " sync_calls=%llu sync_bytes=%llu render_pairs=%u async=%u\n",
                device->JobsTimed, device->UploadTicks * toMs, device->QueueTicks * toMs,
                device->InvalidateTicks * toMs,
                (unsigned long long)device->SyncCalls, (unsigned long long)device->SyncBytes,
                device->RenderPairsTimed, (unsigned)device->AsyncSubmit);
    }
    HeapFree(GetProcessHeap(), 0, device);
}

static BOOL WaitForPaging(const D3DKMT_CREATEPAGINGQUEUE *paging, UINT64 fence)
{
    const volatile UINT64 *completed = paging->FenceValueCPUVirtualAddress;
    if (!fence)
        return TRUE;
    if (!completed)
        return FALSE;
    if (*completed >= fence)
        return TRUE;
    for (UINT spin = 0; spin < 4000u; ++spin) {
        if (*completed >= fence)
            return TRUE;
        YieldProcessor();
    }

    if (!paging->hSyncObject)
        return *completed >= fence;
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!event)
        return *completed >= fence;
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {
        .hDevice = paging->hDevice,
        .ObjectCount = 1,
        .ObjectHandleArray = &paging->hSyncObject,
        .FenceValueArray = &fence,
        .hAsyncEvent = event,
    };
    /* The residency fence wakes the thread when the pages are ready.
     * Check the actual fence as well, including any completion at timeout. */
    if (KmtSucceeded("arm paging fence", D3DKMTWaitForSynchronizationObjectFromCpu(&wait)))
        WaitForSingleObject(event, 5000);
    CloseHandle(event);
    return *completed >= fence;
}

static BOOL MapBuffer(MALI_WDDM_KMT_DEVICE *device, MALI_KMT_BUFFER *buffer, BOOL executable)
{
    D3DDDI_MAPGPUVIRTUALADDRESS mapping = {0};
    D3DDDI_MAKERESIDENT resident = {0};
    D3DKMT_LOCK2 lock = {0};

    mapping.hPagingQueue = device->Paging.hPagingQueue;
    mapping.hAllocation = buffer->Allocation;
    mapping.SizeInPages = buffer->Bytes / GPU_PAGE_SIZE;
    mapping.Protection.Write = TRUE;
    mapping.Protection.Execute = !!executable;
    if (!KmtSucceeded("map buffer VA", D3DKMTMapGpuVirtualAddress(&mapping)) || !mapping.VirtualAddress)
        return FALSE;
    buffer->Address = mapping.VirtualAddress;

    resident.hPagingQueue = device->Paging.hPagingQueue;
    resident.NumAllocations = 1;
    resident.AllocationList = &buffer->Allocation;
    if (!KmtSucceeded("make buffer resident", D3DKMTMakeResident(&resident)) ||
        !WaitForPaging(&device->Paging, max(mapping.PagingFenceValue, resident.PagingFenceValue)))
        return FALSE;

    /* The kbase shim currently requires a stable process VA for each BO. */
    lock.hDevice = device->Device;
    lock.hAllocation = buffer->Allocation;
    if (!KmtSucceeded("lock buffer", D3DKMTLock2(&lock)))
        return FALSE;
    buffer->Locked = TRUE;
    if (!lock.pData)
        return FALSE;
    buffer->Cpu = lock.pData;
    /* Clean & invalidate freshly allocated/zeroed pages once before GPU use,
     * including PAN_BO_INVISIBLE allocations (tiler_heap, invisible_pool, TLS)
     * that are never mmap'd and would otherwise retain dirty CPU cache lines. */
    {
        D3DKMT_INVALIDATECACHE initCache = {device->Device, buffer->Allocation, 0, (SIZE_T)buffer->Bytes};
        if (!KmtSucceeded("initialize CPU mapping", D3DKMTInvalidateCache(&initCache)))
            return FALSE;
    }
    return TRUE;
}

static MALI_KMT_BUFFER **AllocationBucket(MALI_WDDM_KMT_DEVICE *device, D3DKMT_HANDLE handle)
{
    /* Use the high bits of the product so handles with zero low bits spread out. */
    const UINT32 hash = handle * 0x9e3779b1u;
    return &device->AllocationBuckets[hash >> (32u - ALLOCATION_BUCKET_BITS)];
}

static MALI_KMT_BUFFER *FindBuffer(MALI_WDDM_KMT_DEVICE *device, D3DKMT_HANDLE handle)
{
    for (MALI_KMT_BUFFER *buffer = *AllocationBucket(device, handle); buffer; buffer = buffer->HashNext)
        if (buffer->Allocation == handle)
            return buffer;
    return NULL;
}

/* The submit lock serializes packets. A different caller may operate on
 * other allocations while the packet's fence is pending. */
static MALI_KMT_BUFFER *FindReadyBuffer(MALI_WDDM_KMT_DEVICE *device, D3DKMT_HANDLE handle)
{
    MALI_KMT_BUFFER *buffer;
    while ((buffer = FindBuffer(device, handle)) && buffer->SyncSelected) {
        ++device->BufferWaiters;
        SleepConditionVariableSRW(&device->BufferReady, &device->Lock, INFINITE, 0);
        --device->BufferWaiters;
    }
    return buffer;
}

static void TrackBuffer(MALI_WDDM_KMT_DEVICE *device, MALI_KMT_BUFFER *buffer, MALI_UMD_BO *output)
{
    buffer->Prev = NULL;
    buffer->Next = device->Buffers;
    if (device->Buffers)
        device->Buffers->Prev = buffer;
    device->Buffers = buffer;
    MALI_KMT_BUFFER **bucket = AllocationBucket(device, buffer->Allocation);
    buffer->HashNext = *bucket;
    *bucket = buffer;
    output->Handle = buffer->Allocation;
    output->Size = buffer->Bytes;
    output->GpuVa = buffer->Address;
    output->CpuVa = buffer->Cpu;
    output->Flags = 0;
}

static BOOL CreateBuffer(MALI_WDDM_KMT_DEVICE *device, MALI_KMT_BUFFER *buffer,
                         const MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA *desc, BOOL shared)
{
    D3DKMT_CREATEALLOCATION create = {0};
    D3DDDI_ALLOCATIONINFO2 info = {0};
    create.hDevice = device->Device;
    create.NumAllocations = 1;
    create.pAllocationInfo2 = &info;
    create.Flags.CreateResource = !!shared;
    create.Flags.CreateShared = !!shared;
    create.Flags.NtSecuritySharing = !!shared;
    info.pPrivateDriverData = (void *)desc;
    info.PrivateDriverDataSize = desc->Size;
    if (!KmtSucceeded("allocate buffer", D3DKMTCreateAllocation(&create)))
        return FALSE;
    buffer->Allocation = info.hAllocation;
    buffer->Resource = create.hResource;
    buffer->Bytes = desc->AllocationSize;
    return buffer->Allocation && (!shared || buffer->Resource);
}

static void ReapDeferredBuffersLocked(MALI_WDDM_KMT_DEVICE *device, BOOL forceDrain)
{
    MALI_KMT_BUFFER *prev = NULL;
    MALI_KMT_BUFFER *cur = device->DeferredFreeHead;
    while (cur) {
        MALI_KMT_BUFFER *next = cur->DeferredNext;
        const BOOL ready = IsNodeFenceSignaled(device, 0, cur->RetireFence[0]) &&
                           IsNodeFenceSignaled(device, 1, cur->RetireFence[1]);
        if (ready) {
            if (prev)
                prev->DeferredNext = next;
            else
                device->DeferredFreeHead = next;
            if (device->DeferredFreeTail == cur)
                device->DeferredFreeTail = prev;
            if (device->DeferredFreeBytes >= cur->Bytes)
                device->DeferredFreeBytes -= cur->Bytes;
            else
                device->DeferredFreeBytes = 0;
            cur->DeferredNext = NULL;
            const BOOL ok = ReleaseBuffer(device, cur);
            device->Lost |= !ok;
        } else {
            prev = cur;
        }
        cur = next;
    }
    if (!forceDrain || !device->DeferredFreeHead || device->Lost)
        return;

    /* If deferred bytes exceed cap, wait on the oldest zombie's fence once. */
    UINT64 oldestFence[2] = {
        device->DeferredFreeHead->RetireFence[0],
        device->DeferredFreeHead->RetireFence[1]
    };
    ReleaseSRWLockExclusive(&device->Lock);
    const MALI_WDDM_WAIT_RESULT dr = MaliWddmKmtWaitFences(device, oldestFence, 5000);
    AcquireSRWLockExclusive(&device->Lock);
    if (dr != MALI_WDDM_WAIT_OK) {
        device->DrainRequired = TRUE;
        return;
    }
    ReapDeferredBuffersLocked(device, FALSE);
}

BOOL MaliWddmKmtAlloc(MALI_WDDM_KMT_DEVICE *device, UINT64 bytes, BOOL executable, MALI_UMD_BO *output)
{
    MTK_WDDM_CREATE_ALLOCATION_PRIVATE_DATA desc = {
        sizeof(desc), MALI_WDDM_APERTURE_SEGMENT, MTK_ALLOC_FLAG_CPU_VISIBLE, GPU_PAGE_SIZE, bytes
    };
    if (!bytes || (bytes & (GPU_PAGE_SIZE - 1u)))
        return FALSE;
    MALI_KMT_BUFFER *buffer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*buffer));
    if (!buffer)
        return FALSE;
    if (executable)
        desc.Flags |= MTK_ALLOC_FLAG_EXECUTABLE;
    buffer->Executable = !!executable;

    AcquireSRWLockExclusive(&device->Lock);
    if (device->DeferredFreeHead && !device->Lost && !device->DrainRequired)
        ReapDeferredBuffersLocked(device, device->DeferredFreeBytes >= DEFERRED_FREE_MAX_BYTES);
    BOOL result = !device->Lost && CreateBuffer(device, buffer, &desc, FALSE) &&
                  MapBuffer(device, buffer, executable);
    if (result)
        TrackBuffer(device, buffer, output);
    else
        ReleaseBuffer(device, buffer);
    ReleaseSRWLockExclusive(&device->Lock);
    return result;
}

BOOL MaliWddmKmtCreateSharedBgra(MALI_WDDM_KMT_DEVICE *device, UINT width, UINT height,
                                MALI_UMD_BO *output, HANDLE *shared)
{
    MALI_WDDM_BGRA_ALLOCATION desc;
    OBJECT_ATTRIBUTES attributes = {0};
    HANDLE handle = NULL;

    if (!device || !output || !shared || !MaliWddmDescribeBgra(width, height, &desc))
        return FALSE;
    *shared = NULL;
    MALI_KMT_BUFFER *buffer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*buffer));
    if (!buffer)
        return FALSE;
    attributes.Length = sizeof(attributes);

    AcquireSRWLockExclusive(&device->Lock);
    BOOL result = !device->Lost && CreateBuffer(device, buffer, &desc.Base, TRUE) &&
                  MapBuffer(device, buffer, FALSE) &&
                  KmtSucceeded("share BGRA resource", D3DKMTShareObjects(1, &buffer->Resource,
                                   &attributes, SHARED_ALLOCATION_ALL_ACCESS, &handle)) && handle;
    if (result) {
        TrackBuffer(device, buffer, output);
        *shared = handle;
    } else {
        if (handle)
            CloseHandle(handle);
        ReleaseBuffer(device, buffer);
    }
    ReleaseSRWLockExclusive(&device->Lock);
    return result;
}

static BOOL OpenBgra(MALI_WDDM_KMT_DEVICE *device, MALI_KMT_BUFFER *buffer, HANDLE shared,
                     const MALI_WDDM_BGRA_ALLOCATION *expected)
{
    D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE query = {0};
    D3DKMT_OPENRESOURCEFROMNTHANDLE open = {0};
    D3DDDI_OPENALLOCATIONINFO2 info = {0};
    MALI_WDDM_BGRA_ALLOCATION actual = {0};
    BYTE runtimeData[4096];

    query.hDevice = device->Device;
    query.hNtHandle = shared;
    if (!KmtSucceeded("query shared BGRA", D3DKMTQueryResourceInfoFromNtHandle(&query)) ||
        query.NumAllocations != 1 || query.TotalPrivateDriverDataSize != sizeof(actual) ||
        query.PrivateRuntimeDataSize > sizeof(runtimeData) || query.ResourcePrivateDriverDataSize)
        return FALSE;

    open.hDevice = device->Device;
    open.hNtHandle = shared;
    open.NumAllocations = 1;
    open.pOpenAllocationInfo2 = &info;
    open.pTotalPrivateDriverDataBuffer = &actual;
    open.TotalPrivateDriverDataBufferSize = sizeof(actual);
    if (query.PrivateRuntimeDataSize) {
        open.pPrivateRuntimeData = runtimeData;
        open.PrivateRuntimeDataSize = query.PrivateRuntimeDataSize;
    }
    if (!KmtSucceeded("open shared BGRA", D3DKMTOpenResourceFromNtHandle(&open)))
        return FALSE;
    buffer->Resource = open.hResource;
    buffer->Allocation = info.hAllocation;
    buffer->Bytes = expected->Base.AllocationSize;
    /* d3d10umd tags RGBA8_UNORM shared textures with Reserved = DXGI_FORMAT_R8G8B8A8_UNORM (28). */
    if (actual.Reserved == 28u)
        actual.Reserved = 0u;
    if (!buffer->Resource || !buffer->Allocation || memcmp(&actual, expected, sizeof(actual))) {
        fprintf(stderr, "Mali WDDM shared BGRA metadata mismatch\n");
        return FALSE;
    }
    return TRUE;
}

BOOL MaliWddmKmtOpenSharedBgra(MALI_WDDM_KMT_DEVICE *device, HANDLE shared, UINT width, UINT height,
                              MALI_UMD_BO *output)
{
    MALI_WDDM_BGRA_ALLOCATION expected;
    if (!device || !shared || !output || !MaliWddmDescribeBgra(width, height, &expected))
        return FALSE;
    MALI_KMT_BUFFER *buffer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*buffer));
    if (!buffer)
        return FALSE;

    AcquireSRWLockExclusive(&device->Lock);
    BOOL result = !device->Lost && OpenBgra(device, buffer, shared, &expected) &&
                  MapBuffer(device, buffer, FALSE);
    if (result)
        TrackBuffer(device, buffer, output);
    else
        ReleaseBuffer(device, buffer);
    ReleaseSRWLockExclusive(&device->Lock);
    return result;
}

static BOOL HasRenderFence(const MALI_RENDER_FENCE *fence)
{
    return fence->Object && fence->CompletedValue;
}

static BOOL IsNodeFenceSignaled(const MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 value)
{
    if (!value)
        return TRUE;
    const MALI_RENDER_FENCE *fence = &device->RenderFences[node];
    if (!HasRenderFence(fence))
        return TRUE;
    return *fence->CompletedValue >= value;
}

static MALI_WDDM_WAIT_RESULT WaitForRenderFenceTimeout(MALI_WDDM_KMT_DEVICE *device, UINT node,
                                                       UINT64 value, DWORD timeoutMs)
{
    if (!value)
        return MALI_WDDM_WAIT_OK;
    const MALI_RENDER_FENCE *fence = &device->RenderFences[node];
    if (!HasRenderFence(fence))
        return MALI_WDDM_WAIT_OK;
    if (*fence->CompletedValue >= value)
        return MALI_WDDM_WAIT_OK;
    if (timeoutMs == 0)
        return MALI_WDDM_WAIT_BUSY;

    DWORD remainingMs = timeoutMs;
    if (device->SpinBudgetTicks > 0 && device->QpcFreq.QuadPart > 0) {
        LONGLONG spinLimit = device->SpinBudgetTicks;
        if (timeoutMs != INFINITE) {
            const LONGLONG maxTicks = ((LONGLONG)timeoutMs * device->QpcFreq.QuadPart) / 1000;
            if (maxTicks < spinLimit)
                spinLimit = maxTicks;
        }
        LARGE_INTEGER t0, now;
        QueryPerformanceCounter(&t0);
        for (UINT spin = 0;; ++spin) {
            if (*fence->CompletedValue >= value)
                return MALI_WDDM_WAIT_OK;
            YieldProcessor();
            if ((spin & 63u) == 63u) {
                QueryPerformanceCounter(&now);
                const LONGLONG elapsed = now.QuadPart - t0.QuadPart;
                if (elapsed >= spinLimit) {
                    if (timeoutMs != INFINITE) {
                        const DWORD elapsedMs = (DWORD)((elapsed * 1000) / device->QpcFreq.QuadPart);
                        remainingMs = elapsedMs >= timeoutMs ? 0 : (timeoutMs - elapsedMs);
                    }
                    break;
                }
            }
        }
    }
    if (*fence->CompletedValue >= value)
        return MALI_WDDM_WAIT_OK;
    if (timeoutMs != INFINITE && remainingMs == 0)
        return MALI_WDDM_WAIT_BUSY;

    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!event)
        return *fence->CompletedValue >= value ? MALI_WDDM_WAIT_OK : MALI_WDDM_WAIT_ERROR;
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {
        .hDevice = device->Device, .ObjectCount = 1,
        .ObjectHandleArray = &fence->Object, .FenceValueArray = &value,
        .hAsyncEvent = event,
    };
    if (*fence->CompletedValue >= value) {
        CloseHandle(event);
        return MALI_WDDM_WAIT_OK;
    }
    if (!KmtSucceeded("arm render fence", D3DKMTWaitForSynchronizationObjectFromCpu(&wait))) {
        CloseHandle(event);
        return MALI_WDDM_WAIT_ERROR;
    }
    const DWORD result = WaitForSingleObject(event, remainingMs);
    CloseHandle(event);
    if (*fence->CompletedValue >= value)
        return MALI_WDDM_WAIT_OK;
    if (result == WAIT_TIMEOUT)
        return MALI_WDDM_WAIT_BUSY;
    fprintf(stderr, "Mali WDDM render fence wait failed node=%u wait=%08lX\n", node, result);
    return MALI_WDDM_WAIT_ERROR;
}

static BOOL QueueRenderPairBatch(const MALI_WDDM_KMT_DEVICE *device,
                                 const MALI_WDDM_RENDER_PAIR_ENTRY *pairs, UINT32 count)
{
    if (!count)
        return TRUE;
    if (count == 1u) {
        if (pairs[0].TilerAddress && pairs[0].FragmentAddress)
            return QueueAtomicRenderPair(device, pairs[0].TilerAddress, pairs[0].FragmentAddress);
        if (!pairs[0].TilerAddress && pairs[0].FragmentAddress)
            return QueueRenderCommand(device, 0, pairs[0].FragmentAddress);
    }
    MALI_WDDM_RENDER_PAIR_BATCH_CMD batch = {0};
    batch.Magic = MALI_WDDM_RENDER_PAIR_BATCH_MAGIC;
    batch.Version = MALI_WDDM_RENDER_PAIR_BATCH_VERSION;
    batch.Count = count;
    memcpy(batch.Pairs, pairs, count * sizeof(pairs[0]));
    D3DKMT_SUBMITCOMMAND submit = {0};
    submit.Commands = pairs[0].TilerAddress ? pairs[0].TilerAddress : pairs[0].FragmentAddress;
    submit.CommandLength = JOB_HEADER_BYTES;
    submit.BroadcastContextCount = 1;
    submit.BroadcastContext[0] = device->Contexts[0];
    submit.pPrivateDriverData = &batch;
    submit.PrivateDriverDataSize = sizeof(batch);
    return KmtSucceeded("queue Mali batch render pairs", D3DKMTSubmitCommand(&submit));
}

/* Caller holds both SubmitLock and Lock exclusively. Submits any queued Node 0
 * render-pair batch in a single WDDM SubmitCommand and signals the internal
 * render fence (optionally piggybacked with an external Present sync object). */
static BOOL FlushBatchNode0Locked(MALI_WDDM_KMT_DEVICE *device, BOOL signalExternal,
                                  D3DKMT_HANDLE extSync, UINT64 extVal)
{
    const UINT32 count = device->BatchCount;
    if (count > 0u) {
        MemoryBarrier();
        const BOOL submitted = QueueRenderPairBatch(device, device->BatchPairs, count);
        device->BatchCount = 0u;
        if (!submitted) {
            device->DrainRequired = TRUE;
            device->Lost = TRUE;
            return FALSE;
        }
    }
    if (count > 0u && signalExternal && HasRenderFence(&device->RenderFences[0])) {
        const UINT64 internalVal = ++device->RenderFences[0].NextValue;
        D3DKMT_HANDLE objs[2] = { extSync, device->RenderFences[0].Object };
        UINT64 vals[2] = { extVal, internalVal };
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal = {
            .ObjectCount = 2,
            .ObjectHandleArray = objs,
            .BroadcastContextCount = 1,
            .BroadcastContextArray = &device->Contexts[0],
            .MonitoredFenceValueArray = vals,
        };
        if (D3DKMTSignalSynchronizationObjectFromGpu2(&signal) < 0) {
            --device->RenderFences[0].NextValue;
            device->DrainRequired = TRUE;
            device->Lost = TRUE;
            return FALSE;
        }
        device->SubmittedFence[0] = internalVal;
        return TRUE;
    }
    if (count > 0u) {
        UINT64 fenceValue = 0;
        if (!QueueRenderFence(device, 0, &fenceValue)) {
            device->DrainRequired = TRUE;
            device->Lost = TRUE;
            return FALSE;
        }
        device->SubmittedFence[0] = fenceValue;
    }
    if (signalExternal) {
        D3DKMT_HANDLE obj = extSync;
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal = {
            .ObjectCount = 1,
            .ObjectHandleArray = &obj,
            .BroadcastContextCount = 1,
            .BroadcastContextArray = &device->Contexts[0],
            .MonitoredFenceValueArray = &extVal,
        };
        if (D3DKMTSignalSynchronizationObjectFromGpu2(&signal) < 0)
            return FALSE;
    }
    return TRUE;
}

static void EnsureBatchSubmitted(MALI_WDDM_KMT_DEVICE *device, UINT64 node0Fence)
{
    if (!device || !node0Fence)
        return;
    /* Fast lock-free check: only take locks if waiting on a still-queued batch. */
    if (node0Fence <= device->SubmittedFence[0] && !device->BatchCount)
        return;
    AcquireSRWLockExclusive(&device->SubmitLock);
    AcquireSRWLockExclusive(&device->Lock);
    if (!device->Lost && device->BatchCount && node0Fence > device->SubmittedFence[0])
        FlushBatchNode0Locked(device, FALSE, 0, 0);
    ReleaseSRWLockExclusive(&device->Lock);
    ReleaseSRWLockExclusive(&device->SubmitLock);
}

BOOL MaliWddmKmtIsFenceSignaled(const MALI_WDDM_KMT_DEVICE *device, const UINT64 fence[2])
{
    if (!device || !fence)
        return TRUE;
    if (device->Lost)
        return FALSE;
    if (fence[0] && fence[0] > device->SubmittedFence[0] && device->BatchCount)
        EnsureBatchSubmitted((MALI_WDDM_KMT_DEVICE *)device, fence[0]);
    return IsNodeFenceSignaled(device, 0, fence[0]) && IsNodeFenceSignaled(device, 1, fence[1]);
}

MALI_WDDM_WAIT_RESULT MaliWddmKmtWaitFences(MALI_WDDM_KMT_DEVICE *device,
                                            const UINT64 fence[2], DWORD timeoutMs)
{
    if (!device || !fence)
        return MALI_WDDM_WAIT_OK;
    if (device->Lost)
        return MALI_WDDM_WAIT_ERROR;
    if (!fence[0] && !fence[1])
        return MALI_WDDM_WAIT_OK;
    if (fence[0] > device->SubmittedFence[0])
        EnsureBatchSubmitted(device, fence[0]);
    if (device->Lost)
        return MALI_WDDM_WAIT_ERROR;

    LARGE_INTEGER start = {0};
    const BOOL bounded = timeoutMs != 0 && timeoutMs != INFINITE && device->QpcFreq.QuadPart > 0;
    if (bounded)
        QueryPerformanceCounter(&start);

    for (UINT node = 0; node < 2u; ++node) {
        if (!fence[node])
            continue;
        DWORD rem = timeoutMs;
        if (bounded && node > 0) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            const DWORD elapsedMs = (DWORD)(((now.QuadPart - start.QuadPart) * 1000) / device->QpcFreq.QuadPart);
            rem = elapsedMs >= timeoutMs ? 0 : (timeoutMs - elapsedMs);
        }
        const MALI_WDDM_WAIT_RESULT wr = WaitForRenderFenceTimeout(device, node, fence[node], rem);
        if (wr != MALI_WDDM_WAIT_OK)
            return wr;
    }
    return MALI_WDDM_WAIT_OK;
}

MALI_WDDM_WAIT_RESULT MaliWddmKmtDrain(MALI_WDDM_KMT_DEVICE *device, DWORD timeoutMs)
{
    if (!device)
        return MALI_WDDM_WAIT_OK;
    if (device->BatchCount) {
        AcquireSRWLockExclusive(&device->SubmitLock);
        AcquireSRWLockExclusive(&device->Lock);
        if (!device->Lost && device->BatchCount)
            FlushBatchNode0Locked(device, FALSE, 0, 0);
        ReleaseSRWLockExclusive(&device->Lock);
        ReleaseSRWLockExclusive(&device->SubmitLock);
    }
    AcquireSRWLockShared(&device->Lock);
    const BOOL lost = device->Lost;
    const UINT64 snap[2] = { device->SubmittedFence[0], device->SubmittedFence[1] };
    ReleaseSRWLockShared(&device->Lock);
    if (lost)
        return MALI_WDDM_WAIT_ERROR;
    return MaliWddmKmtWaitFences(device, snap, timeoutMs);
}

/* Caller holds device->Lock exclusively. Releases and re-acquires Lock if waiting. */
static MALI_WDDM_WAIT_RESULT WaitForBufferIdleLocked(MALI_WDDM_KMT_DEVICE *device, UINT32 handle,
                                                     DWORD timeoutMs, MALI_KMT_BUFFER **outBuffer)
{
    LARGE_INTEGER start = {0};
    const BOOL bounded = timeoutMs != 0 && timeoutMs != INFINITE && device->QpcFreq.QuadPart > 0;
    if (bounded)
        QueryPerformanceCounter(&start);

    for (;;) {
        MALI_KMT_BUFFER *buffer = FindReadyBuffer(device, handle);
        *outBuffer = buffer;
        if (device->Lost)
            return MALI_WDDM_WAIT_ERROR;
        if (!buffer)
            return MALI_WDDM_WAIT_OK;

        UINT64 pending[2] = { buffer->PendingFence[0], buffer->PendingFence[1] };
        if (device->KbaseActiveFence0 > pending[0])
            pending[0] = device->KbaseActiveFence0;
        /* Unowned 4 KiB descriptor/shader slabs (ctx->descs, ctx->shaders) may be
         * referenced by in-flight or queued-batch jobs without appearing in allocations[]. */
        if (buffer->Executable || buffer->Bytes <= GPU_PAGE_SIZE) {
            const UINT64 activeNode0 = device->BatchCount
                ? (device->RenderFences[0].NextValue + 1u)
                : device->SubmittedFence[0];
            if (activeNode0 > pending[0])
                pending[0] = activeNode0;
            if (device->SubmittedFence[1] > pending[1])
                pending[1] = device->SubmittedFence[1];
        }
        if (IsNodeFenceSignaled(device, 0, pending[0]) && IsNodeFenceSignaled(device, 1, pending[1])) {
            buffer->PendingFence[0] = 0;
            buffer->PendingFence[1] = 0;
            return MALI_WDDM_WAIT_OK;
        }
        if (timeoutMs == 0)
            return MALI_WDDM_WAIT_BUSY;

        DWORD rem = timeoutMs;
        if (bounded) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            const DWORD elapsedMs = (DWORD)(((now.QuadPart - start.QuadPart) * 1000) / device->QpcFreq.QuadPart);
            if (elapsedMs >= timeoutMs)
                return MALI_WDDM_WAIT_BUSY;
            rem = timeoutMs - elapsedMs;
        }

        ReleaseSRWLockExclusive(&device->Lock);
        const MALI_WDDM_WAIT_RESULT wr = MaliWddmKmtWaitFences(device, pending, rem);
        AcquireSRWLockExclusive(&device->Lock);
        if (wr != MALI_WDDM_WAIT_OK) {
            *outBuffer = NULL;
            return wr;
        }
    }
}

BOOL MaliWddmKmtFree(MALI_WDDM_KMT_DEVICE *device, UINT32 handle)
{
    MALI_KMT_BUFFER *ready = NULL;
    BOOL released = FALSE;

    AcquireSRWLockExclusive(&device->Lock);
    if (device->DeferredFreeHead && !device->Lost && !device->DrainRequired)
        ReapDeferredBuffersLocked(device, FALSE);
    /* Snapshot all in-flight work before freeing ANY GPU VA: the caller has already
     * unlinked this BO from the DRM table so no newer submit can reference it, while
     * any already-submitted job (including via unowned shader/descriptor pools) must
     * finish before D3DKMTFreeGpuVirtualAddress unmaps its pages. */
    ready = FindReadyBuffer(device, handle);
    if (device->Lost || !ready || device->DrainRequired) {
        ReleaseSRWLockExclusive(&device->Lock);
        return FALSE;
    }

    /* Unlink from live tables immediately so no newer submit can see it. */
    if (ready->Prev)
        ready->Prev->Next = ready->Next;
    else if (device->Buffers == ready)
        device->Buffers = ready->Next;
    if (ready->Next)
        ready->Next->Prev = ready->Prev;
    ready->Prev = NULL;
    ready->Next = NULL;

    MALI_KMT_BUFFER **bucket = AllocationBucket(device, handle);
    while (*bucket && *bucket != ready)
        bucket = &(*bucket)->HashNext;
    if (*bucket)
        *bucket = ready->HashNext;
    ready->HashNext = NULL;

    if (ready->CpuMapped && !ready->SyncedOnce)
        --device->InitialSyncCount;
    if (IsDirtyTracked(ready))
        --device->DirtyBufferCount;
    ready->CpuMapped = FALSE;
    ready->DirtyEnd = 0;
    UpdatePendingSyncList(device, ready);

    UINT64 activeNode0 = device->SubmittedFence[0];
    if (device->KbaseActiveFence0 > activeNode0)
        activeNode0 = device->KbaseActiveFence0;
    if (device->BatchCount && (ready->Executable || ready->Bytes <= GPU_PAGE_SIZE))
        activeNode0 = device->RenderFences[0].NextValue + 1u;
    UINT64 snap[2] = {
        max(activeNode0, ready->PendingFence[0]),
        max(device->SubmittedFence[1], ready->PendingFence[1])
    };
    if (IsNodeFenceSignaled(device, 0, snap[0]) && IsNodeFenceSignaled(device, 1, snap[1])) {
        released = ReleaseBuffer(device, ready);
        device->Lost |= !released;
    } else {
        /* Non-blocking zombie queue: retire pages once snap[] signals without
         * stalling the UI/compositor thread mid-frame. */
        ready->RetireFence[0] = snap[0];
        ready->RetireFence[1] = snap[1];
        ready->DeferredNext = NULL;
        if (device->DeferredFreeTail)
            device->DeferredFreeTail->DeferredNext = ready;
        else
            device->DeferredFreeHead = ready;
        device->DeferredFreeTail = ready;
        device->DeferredFreeBytes += ready->Bytes;
        released = TRUE;
        if (device->DeferredFreeBytes >= DEFERRED_FREE_MAX_BYTES)
            ReapDeferredBuffersLocked(device, TRUE);
    }
    ReleaseSRWLockExclusive(&device->Lock);
    return released;
}

static BOOL SyncRange(MALI_WDDM_KMT_DEVICE *device, const MALI_KMT_BUFFER *buffer,
                      UINT64 offset, UINT64 bytes)
{
    if (device->WcNoKmtSync)
        return TRUE;
    D3DKMT_INVALIDATECACHE cache = {device->Device, buffer->Allocation, (SIZE_T)offset, (SIZE_T)bytes};
    if (device->CounterFrequency.QuadPart) {
        ++device->SyncCalls;
        device->SyncBytes += bytes;
    }
    return KmtSucceeded("synchronize CPU mapping", D3DKMTInvalidateCache(&cache));
}

static BOOL SyncBuffer(MALI_WDDM_KMT_DEVICE *device, const MALI_KMT_BUFFER *buffer)
{
    return SyncRange(device, buffer, 0, buffer->Bytes);
}

BOOL MaliWddmKmtMarkCpuMapped(MALI_WDDM_KMT_DEVICE *device, UINT32 handle)
{
    BOOL mapped = FALSE;
    AcquireSRWLockExclusive(&device->Lock);
    MALI_KMT_BUFFER *buffer = FindReadyBuffer(device, handle);
    if (!device->Lost && buffer) {
        if ((!buffer->CpuMapped || buffer->GpuDirty) &&
            WaitForBufferIdleLocked(device, handle, 5000, &buffer) != MALI_WDDM_WAIT_OK) {
            buffer = NULL;
        }
        if (buffer && !device->Lost) {
            const BOOL wasPending = buffer->CpuMapped && !buffer->SyncedOnce;
            const BOOL wasDirty = IsDirtyTracked(buffer);
            /* MapBuffer() already cleaned freshly allocated pages once; only re-sync
             * here if the GPU wrote to this mapping since the last CPU read. */
            if (buffer->GpuDirty) {
                mapped = SyncBuffer(device, buffer);
                if (mapped)
                    buffer->GpuDirty = FALSE;
            } else {
                mapped = TRUE;
            }
            buffer->CpuMapped = mapped;
            if (mapped) {
                if (device->KbaseSyncMode == 1u) {
                    /* WB_MMAP BOs use explicit KBASE_IOCTL_MEM_SYNC ranges; WC coherent BOs
                     * do not need an upfront full-BO cache flush on first submit. */
                    if (wasPending)
                        --device->InitialSyncCount;
                    buffer->SyncedOnce = TRUE;
                    buffer->DirtyStart = 0;
                    buffer->DirtyEnd = 0;
                } else {
                    if (!wasPending)
                        ++device->InitialSyncCount;
                    buffer->SyncedOnce = FALSE;
                    buffer->DirtyStart = 0;
                    buffer->DirtyEnd = buffer->Bytes;
                }
            } else if (wasPending) {
                --device->InitialSyncCount;
            }
            if (wasDirty && !IsDirtyTracked(buffer))
                --device->DirtyBufferCount;
            else if (!wasDirty && IsDirtyTracked(buffer))
                ++device->DirtyBufferCount;
            UpdatePendingSyncList(device, buffer);
        }
    }
    ReleaseSRWLockExclusive(&device->Lock);
    return mapped;
}

BOOL MaliWddmKmtNeedsCpuDirtyTracking(const MALI_WDDM_KMT_DEVICE *device)
{
    return device && !device->WcNoKmtSync;
}

BOOL MaliWddmKmtMarkCpuDirty(MALI_WDDM_KMT_DEVICE *device, UINT32 handle,
                             UINT64 offset, UINT64 bytes)
{
    BOOL ok = FALSE;
    if (!device || !handle)
        return FALSE;
    if (device->WcNoKmtSync)
        return TRUE;
    AcquireSRWLockExclusive(&device->Lock);
    MALI_KMT_BUFFER *buffer = FindReadyBuffer(device, handle);
    if (!device->Lost) {
        if (buffer && offset < buffer->Bytes) {
            const BOOL wasDirty = IsDirtyTracked(buffer);
            const UINT64 end = bytes ? offset + min(bytes, buffer->Bytes - offset) : buffer->Bytes;
            const UINT64 startPage = offset & ~(UINT64)(GPU_PAGE_SIZE - 1u);
            const UINT64 toPageEnd = (0ull - end) & (GPU_PAGE_SIZE - 1u);
            const UINT64 endPage = end + min(toPageEnd, buffer->Bytes - end);
            buffer->DirtyStart = buffer->DirtyEnd ? min(buffer->DirtyStart, startPage) : startPage;
            buffer->DirtyEnd = max(buffer->DirtyEnd, endPage);
            if (!wasDirty && IsDirtyTracked(buffer))
                ++device->DirtyBufferCount;
            UpdatePendingSyncList(device, buffer);
            ok = TRUE;
        }
    }
    ReleaseSRWLockExclusive(&device->Lock);
    return ok;
}

MALI_WDDM_WAIT_RESULT MaliWddmKmtWaitBo(MALI_WDDM_KMT_DEVICE *device, UINT32 handle,
                                        DWORD timeoutMs)
{
    if (!device || !handle)
        return MALI_WDDM_WAIT_ERROR;
    /* Fast shared-lock poll path for non-blocking BO-cache queries on WC aperture BOs. */
    if (timeoutMs == 0u && device->WcNoKmtSync) {
        AcquireSRWLockShared(&device->Lock);
        MALI_WDDM_WAIT_RESULT wr = MALI_WDDM_WAIT_OK;
        if (device->Lost) {
            wr = MALI_WDDM_WAIT_ERROR;
        } else {
            const MALI_KMT_BUFFER *buffer = FindBuffer(device, handle);
            if (!buffer) {
                wr = MALI_WDDM_WAIT_ERROR;
            } else {
                UINT64 f0 = buffer->PendingFence[0];
                UINT64 f1 = buffer->PendingFence[1];
                if (device->KbaseActiveFence0 > f0)
                    f0 = device->KbaseActiveFence0;
                if (buffer->Executable) {
                    const UINT64 activeNode0 = device->BatchCount
                        ? (device->RenderFences[0].NextValue + 1u)
                        : device->SubmittedFence[0];
                    if (activeNode0 > f0)
                        f0 = activeNode0;
                    if (device->SubmittedFence[1] > f1)
                        f1 = device->SubmittedFence[1];
                }
                if (buffer->SyncSelected ||
                    !IsNodeFenceSignaled(device, 0, f0) ||
                    !IsNodeFenceSignaled(device, 1, f1)) {
                    wr = MALI_WDDM_WAIT_BUSY;
                }
            }
        }
        ReleaseSRWLockShared(&device->Lock);
        return wr;
    }
    AcquireSRWLockExclusive(&device->Lock);
    MALI_KMT_BUFFER *buffer = NULL;
    MALI_WDDM_WAIT_RESULT wr = WaitForBufferIdleLocked(device, handle, timeoutMs, &buffer);
    if (wr == MALI_WDDM_WAIT_OK && buffer && buffer->CpuMapped && buffer->GpuDirty) {
        if (SyncBuffer(device, buffer))
            buffer->GpuDirty = FALSE;
        else
            wr = MALI_WDDM_WAIT_ERROR;
    }
    ReleaseSRWLockExclusive(&device->Lock);
    return wr;
}

BOOL MaliWddmKmtSetCoherentSync(MALI_WDDM_KMT_DEVICE *device, UINT32 handle, BOOL coherent)
{
    BOOL ok = FALSE;
    if (!device || !handle)
        return FALSE;
    AcquireSRWLockExclusive(&device->Lock);
    MALI_KMT_BUFFER *buffer = FindReadyBuffer(device, handle);
    if (!device->Lost && buffer) {
        buffer->CoherentSync = !!coherent;
        ok = TRUE;
    }
    ReleaseSRWLockExclusive(&device->Lock);
    return ok;
}

void MaliWddmKmtMarkCoherentDirty(MALI_WDDM_KMT_DEVICE *device)
{
    if (!device || device->KbaseSyncMode != 0u)
        return;
    AcquireSRWLockExclusive(&device->Lock);
    if (!device->Lost) {
        for (MALI_KMT_BUFFER *buffer = device->Buffers; buffer; buffer = buffer->Next) {
            if (!buffer->CpuMapped || !buffer->CoherentSync)
                continue;
            const BOOL wasDirty = IsDirtyTracked(buffer);
            buffer->DirtyStart = 0;
            buffer->DirtyEnd = buffer->Bytes;
            if (!wasDirty && IsDirtyTracked(buffer))
                ++device->DirtyBufferCount;
            UpdatePendingSyncList(device, buffer);
        }
    }
    ReleaseSRWLockExclusive(&device->Lock);
}

BOOL MaliWddmKmtSyncCpuRead(MALI_WDDM_KMT_DEVICE *device, UINT32 handle)
{
    return MaliWddmKmtWaitBo(device, handle, 5000) == MALI_WDDM_WAIT_OK;
}

BOOL MaliWddmKmtSyncCpuReadRange(MALI_WDDM_KMT_DEVICE *device, UINT32 handle,
                                 UINT64 offset, UINT64 bytes)
{
    if (!device || !handle)
        return FALSE;
    AcquireSRWLockExclusive(&device->Lock);
    MALI_KMT_BUFFER *buffer = NULL;
    MALI_WDDM_WAIT_RESULT wr = WaitForBufferIdleLocked(device, handle, 5000, &buffer);
    BOOL ok = (wr == MALI_WDDM_WAIT_OK);
    if (ok && buffer && buffer->CpuMapped && offset < buffer->Bytes) {
        const UINT64 end = bytes ? offset + min(bytes, buffer->Bytes - offset) : buffer->Bytes;
        const UINT64 startPage = offset & ~(UINT64)(GPU_PAGE_SIZE - 1u);
        const UINT64 toPageEnd = (0ull - end) & (GPU_PAGE_SIZE - 1u);
        const UINT64 endPage = end + min(toPageEnd, buffer->Bytes - end);
        ok = SyncRange(device, buffer, startPage, endPage - startPage);
        if (ok && startPage == 0 && endPage >= buffer->Bytes)
            buffer->GpuDirty = FALSE;
    }
    ReleaseSRWLockExclusive(&device->Lock);
    return ok;
}

static void AddSyncBuffer(MALI_KMT_BUFFER **selected, MALI_KMT_BUFFER *buffer, BOOL postSync)
{
    if (postSync && buffer->CpuMapped)
        buffer->PostSync = TRUE;
    if (!buffer->SyncSelected) {
        buffer->SyncSelected = TRUE;
        buffer->SyncNext = *selected;
        *selected = buffer;
    }
}

static BOOL ContainsJob(const MALI_KMT_BUFFER *buffer, UINT64 job)
{
    return buffer->CpuMapped && buffer->Cpu && buffer->Bytes >= JOB_HEADER_BYTES &&
           job >= buffer->Address && job - buffer->Address <= buffer->Bytes - JOB_HEADER_BYTES;
}

static MALI_KMT_BUFFER *SelectSubmitBuffersPair(MALI_WDDM_KMT_DEVICE *device, UINT64 job,
    UINT64 fragment, const UINT32 *allocations, UINT count, MALI_KMT_BUFFER **selected,
    const MALI_KMT_BUFFER **fragmentDescriptorOut)
{
    MALI_KMT_BUFFER *descriptor = NULL;
    MALI_KMT_BUFFER *fragDescriptor = NULL;
    if (fragmentDescriptorOut)
        *fragmentDescriptorOut = NULL;

    if (allocations) {
        for (UINT i = 0; i < count; ++i) {
            MALI_KMT_BUFFER *buffer = FindBuffer(device, allocations[i]);
            if (!buffer)
                return NULL;
            AddSyncBuffer(selected, buffer, !buffer->Executable);
            if (!descriptor && ContainsJob(buffer, job))
                descriptor = buffer;
            if (fragment && !fragDescriptor && ContainsJob(buffer, fragment))
                fragDescriptor = buffer;
        }
        /* O(K) walk over only buffers with pending initial or dirty CPU sync
         * (instead of O(N) scanning all device->Buffers on every DWM batch). */
        for (MALI_KMT_BUFFER *buffer = device->PendingSyncHead; buffer; buffer = buffer->PendingSyncNext) {
            BOOL matched = FALSE;
            if (!descriptor && ContainsJob(buffer, job)) {
                descriptor = buffer;
                matched = TRUE;
            }
            if (fragment && !fragDescriptor && ContainsJob(buffer, fragment)) {
                fragDescriptor = buffer;
                matched = TRUE;
            }
            AddSyncBuffer(selected, buffer, matched);
        }
        if (descriptor && (!fragment || fragDescriptor)) {
            AddSyncBuffer(selected, descriptor, TRUE);
            if (fragDescriptor)
                AddSyncBuffer(selected, fragDescriptor, TRUE);
            if (fragmentDescriptorOut)
                *fragmentDescriptorOut = fragDescriptor;
            return descriptor;
        }
    }

    /* Fallback when allocations==NULL (kbase/legacy) or descriptor slab wasn't in
     * allocations[] or PendingSyncHead. */
    for (MALI_KMT_BUFFER *buffer = device->Buffers; buffer; buffer = buffer->Next) {
        const BOOL hasJob = !descriptor && ContainsJob(buffer, job);
        const BOOL hasFrag = fragment && !fragDescriptor && ContainsJob(buffer, fragment);
        if (hasJob)
            descriptor = buffer;
        if (hasFrag)
            fragDescriptor = buffer;
        if (!allocations) {
            AddSyncBuffer(selected, buffer, TRUE);
        } else if (hasJob || hasFrag) {
            AddSyncBuffer(selected, buffer, TRUE);
            if (descriptor && (!fragment || fragDescriptor))
                break;
        }
    }
    if (descriptor)
        AddSyncBuffer(selected, descriptor, TRUE);
    if (fragDescriptor)
        AddSyncBuffer(selected, fragDescriptor, TRUE);
    if (fragmentDescriptorOut)
        *fragmentDescriptorOut = fragDescriptor;
    return (descriptor && (!fragment || fragDescriptor)) ? descriptor : NULL;
}

static BOOL SyncSubmitBuffers(MALI_WDDM_KMT_DEVICE *device, MALI_KMT_BUFFER *selected,
                              BOOL postOnly, BOOL syncAllMapped)
{
    for (MALI_KMT_BUFFER *buffer = selected; buffer; buffer = buffer->SyncNext) {
        if (!buffer->CpuMapped)
            continue;
        if (postOnly) {
            if (buffer->PostSync)
                buffer->GpuDirty = TRUE;
            continue;
        }
        const BOOL wasDirty = IsDirtyTracked(buffer);
        if (syncAllMapped || !buffer->SyncedOnce) {
            if (!SyncBuffer(device, buffer))
                return FALSE;
        } else if (buffer->DirtyEnd &&
                   !SyncRange(device, buffer, buffer->DirtyStart, buffer->DirtyEnd - buffer->DirtyStart)) {
            return FALSE;
        }
        if (!buffer->SyncedOnce)
            --device->InitialSyncCount;
        buffer->SyncedOnce = TRUE;
        buffer->DirtyStart = 0;
        buffer->DirtyEnd = 0;
        if (wasDirty)
            --device->DirtyBufferCount;
        UpdatePendingSyncList(device, buffer);
    }
    return TRUE;
}

static void ClearSubmitBuffers(MALI_KMT_BUFFER *selected)
{
    while (selected) {
        MALI_KMT_BUFFER *next = selected->SyncNext;
        selected->SyncSelected = FALSE;
        selected->PostSync = FALSE;
        selected->SyncNext = NULL;
        selected = next;
    }
}

BOOL MaliWddmKmtSupportsRenderPair(const MALI_WDDM_KMT_DEVICE *device)
{
    return device && HasRenderFence(&device->RenderFences[0]) && HasRenderFence(&device->RenderFences[1]);
}

static BOOL QueueRenderFence(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 *value)
{
    MALI_RENDER_FENCE *fence = &device->RenderFences[node];
    *value = ++fence->NextValue;
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal = {
        .ObjectCount = 1, .ObjectHandleArray = &fence->Object,
        .BroadcastContextCount = 1, .BroadcastContextArray = &device->Contexts[node],
        .MonitoredFenceValueArray = value,
    };
    return KmtSucceeded("queue render fence", D3DKMTSignalSynchronizationObjectFromGpu2(&signal));
}

static BOOL WaitForRenderFence(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 value)
{
    return WaitForRenderFenceTimeout(device, node, value, 5000) == MALI_WDDM_WAIT_OK;
}

static BOOL WaitForRenderCommand(MALI_WDDM_KMT_DEVICE *device, UINT node)
{
    if (!HasRenderFence(&device->RenderFences[node])) {
        D3DKMT_WAITFORIDLE wait = {device->Device};
        return KmtSucceeded("wait for Mali command", D3DKMTWaitForIdle(&wait));
    }
    UINT64 value;
    return QueueRenderFence(device, node, &value) && WaitForRenderFence(device, node, value);
}

static BOOL QueueRenderCommand(const MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 job)
{
    D3DKMT_SUBMITCOMMAND submit = {0};
    submit.Commands = job;
    submit.CommandLength = JOB_HEADER_BYTES;
    submit.BroadcastContextCount = 1;
    submit.BroadcastContext[0] = device->Contexts[node];
    return KmtSucceeded("queue Mali command", D3DKMTSubmitCommand(&submit));
}

static BOOL QueueAtomicRenderPair(const MALI_WDDM_KMT_DEVICE *device, UINT64 tiler, UINT64 fragment)
{
    MALI_WDDM_RENDER_PAIR_CMD pair = {
        MALI_WDDM_RENDER_PAIR_CMD_MAGIC,
        MALI_WDDM_RENDER_PAIR_CMD_VERSION,
        fragment
    };
    D3DKMT_SUBMITCOMMAND submit = {0};
    submit.Commands = tiler;
    submit.CommandLength = JOB_HEADER_BYTES;
    submit.BroadcastContextCount = 1;
    submit.BroadcastContext[0] = device->Contexts[0];
    submit.pPrivateDriverData = &pair;
    submit.PrivateDriverDataSize = sizeof(pair);
    return KmtSucceeded("queue Mali atomic render pair", D3DKMTSubmitCommand(&submit));
}

/* Node 1 runs vertex/tiler and node 0 runs fragment on the qualified G57.
 * The caller retains the allocation set and its tiler heap through both. */
static BOOL FinishRenderPair(MALI_WDDM_KMT_DEVICE *device, UINT64 fragment)
{
    UINT64 tilerValue, fragmentValue;
    if (!QueueRenderFence(device, 1, &tilerValue))
        return FALSE;
    const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wait = {
        .hContext = device->Contexts[0],
        .ObjectCount = 1, .ObjectHandleArray = &device->RenderFences[1].Object,
        .MonitoredFenceValueArray = &tilerValue,
    };
    return KmtSucceeded("queue fragment dependency", D3DKMTWaitForSynchronizationObjectFromGpu(&wait)) &&
           QueueRenderCommand(device, 0, fragment) &&
           QueueRenderFence(device, 0, &fragmentValue) &&
           WaitForRenderFence(device, 0, fragmentValue) &&
           *device->RenderFences[1].CompletedValue == tilerValue;
}

static BOOL CheckRenderStatus(MALI_WDDM_KMT_DEVICE *device, const MALI_KMT_BUFFER *descriptor,
                              UINT64 job, UINT node)
{
    const UINT64 offset = job - descriptor->Address;
    const UINT64 statusPage = offset & ~(UINT64)(GPU_PAGE_SIZE - 1u);
    const volatile UINT32 *status = (const volatile UINT32 *)((const BYTE *)descriptor->Cpu + offset);
    if (!SyncRange(device, descriptor, statusPage, GPU_PAGE_SIZE))
        return FALSE;
    if (*status == JOB_DONE)
        return TRUE;
    fprintf(stderr, "Mali WDDM job node=%u status=%08X\n", node, *status);
    return FALSE;
}

static BOOL SubmitRenderEx(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 job, UINT64 fragment,
                           const UINT32 *allocations, UINT count, UINT64 outFence[2])
{
    if (outFence) {
        outFence[0] = 0;
        outFence[1] = 0;
    }
    if (!device || node >= ARRAYSIZE(device->Contexts) || !job || ((job | fragment) & 15u) ||
        (!allocations && count))
        return FALSE;

    MALI_KMT_BUFFER *selected = NULL;
    const MALI_KMT_BUFFER *fragmentDescriptor = NULL;
    LARGE_INTEGER begin, uploaded, finished, invalidated;
    const BOOL timed = device->CounterFrequency.QuadPart != 0;
    BOOL passed = FALSE;
    UINT64 throttleFence = 0;

    AcquireSRWLockExclusive(&device->SubmitLock);
    AcquireSRWLockExclusive(&device->Lock);
    if (device->Lost)
        goto done;

    BOOL atomicPair = fragment && device->SupportsAtomicPair;
    BOOL useAsync = device->AsyncSubmit && (atomicPair || (!fragment && node == 0));

    /* Preserve strict cross-node ordering: before submitting a synchronous
     * Node 1 job (e.g. compute) or non-atomic pair, flush & drain Node 0 work
     * so the GPU sees prior render results cleanly. */
    if (!useAsync) {
        if (device->BatchCount && !FlushBatchNode0Locked(device, FALSE, 0, 0))
            goto done;
        if (!IsNodeFenceSignaled(device, 0, device->SubmittedFence[0])) {
            const UINT64 drain[2] = { device->SubmittedFence[0], 0 };
            ReleaseSRWLockExclusive(&device->Lock);
            const MALI_WDDM_WAIT_RESULT dr = MaliWddmKmtWaitFences(device, drain, 5000);
            AcquireSRWLockExclusive(&device->Lock);
            if (dr != MALI_WDDM_WAIT_OK || device->Lost) {
                device->DrainRequired = TRUE;
                device->Lost = TRUE;
                goto done;
            }
        }
    }

    if (timed)
        QueryPerformanceCounter(&begin);

    /* Fast path for async WC aperture submissions: accumulate up to 16 render
     * passes into a single KMD ISR-chained batch packet (cutting ~90% of
     * D3DKMTSubmitCommand/VidSch/DPC overhead). D3D10/11 (allocations!=NULL)
     * uses adaptive 2-pair idle kickoff; PanVK kbase (allocations==NULL) tracks
     * O(1) KbaseActiveFence0 and flushes at 16 pairs or end of JOB_SUBMIT. */
    if (useAsync && device->WcNoKmtSync && !device->CheckStatus) {
        if (timed)
            QueryPerformanceCounter(&uploaded);
        if (device->SupportsBatchPair) {
            const UINT64 fenceTag = device->RenderFences[0].NextValue + 1u;
            if (allocations) {
                for (UINT i = 0; i < count; ++i) {
                    MALI_KMT_BUFFER *b = FindBuffer(device, allocations[i]);
                    if (b && fenceTag > b->PendingFence[0])
                        b->PendingFence[0] = fenceTag;
                }
            } else if (fenceTag > device->KbaseActiveFence0) {
                device->KbaseActiveFence0 = fenceTag;
            }
            if (outFence) {
                outFence[0] = fenceTag;
                outFence[1] = 0;
            }
            MALI_WDDM_RENDER_PAIR_ENTRY *slot = &device->BatchPairs[device->BatchCount++];
            if (atomicPair) {
                slot->TilerAddress = job;
                slot->FragmentAddress = fragment;
            } else {
                slot->TilerAddress = 0ull;
                slot->FragmentAddress = job;
            }
            passed = TRUE;
            const BOOL gpuIdle = allocations && IsNodeFenceSignaled(device, 0, device->SubmittedFence[0]);
            if (device->BatchCount >= MALI_WDDM_RENDER_PAIR_BATCH_MAX ||
                (gpuIdle && device->BatchCount >= device->IdleBatchKickoff)) {
                if (FlushBatchNode0Locked(device, FALSE, 0, 0)) {
                    const UINT64 fv = device->SubmittedFence[0];
                    /* DXGI Present sync bounds in-flight frames to 2; keep
                     * mid-frame batch cap generous so heavy frames never stall. */
                    if (fv > 16u)
                        throttleFence = fv - 16u;
                } else {
                    passed = FALSE;
                }
            }
            if (timed) {
                QueryPerformanceCounter(&finished);
                invalidated = finished;
                device->UploadTicks += uploaded.QuadPart - begin.QuadPart;
                device->QueueTicks += finished.QuadPart - uploaded.QuadPart;
                device->InvalidateTicks += invalidated.QuadPart - finished.QuadPart;
                ++device->JobsTimed;
                if (passed && fragment)
                    ++device->RenderPairsTimed;
            }
            goto done;
        }
        /* Legacy single-pair fallback when running on an older KMD without BATCH cap. */
        MemoryBarrier();
        BOOL fastSubmitted = atomicPair
            ? QueueAtomicRenderPair(device, job, fragment)
            : QueueRenderCommand(device, 0, job);
        if (fastSubmitted) {
            UINT64 fenceValue = 0;
            if (QueueRenderFence(device, 0, &fenceValue)) {
                device->SubmittedFence[0] = fenceValue;
                if (allocations) {
                    for (UINT i = 0; i < count; ++i) {
                        MALI_KMT_BUFFER *b = FindBuffer(device, allocations[i]);
                        if (b && fenceValue > b->PendingFence[0])
                            b->PendingFence[0] = fenceValue;
                    }
                } else if (fenceValue > device->KbaseActiveFence0) {
                    device->KbaseActiveFence0 = fenceValue;
                }
                if (outFence) {
                    outFence[0] = fenceValue;
                    outFence[1] = 0;
                }
                if (fenceValue > device->MaxInFlight)
                    throttleFence = fenceValue - device->MaxInFlight;
                passed = TRUE;
            }
            if (timed) {
                QueryPerformanceCounter(&finished);
                invalidated = finished;
                device->UploadTicks += uploaded.QuadPart - begin.QuadPart;
                device->QueueTicks += finished.QuadPart - uploaded.QuadPart;
                device->InvalidateTicks += invalidated.QuadPart - finished.QuadPart;
                ++device->JobsTimed;
                if (passed && fragment)
                    ++device->RenderPairsTimed;
            }
            goto done;
        } else if (atomicPair) {
            device->SupportsAtomicPair = FALSE;
            device->AsyncSubmit = FALSE;
            atomicPair = FALSE;
            useAsync = FALSE;
        }
    }
    if (device->BatchCount && !FlushBatchNode0Locked(device, FALSE, 0, 0))
        goto done;

    const MALI_KMT_BUFFER *descriptor = SelectSubmitBuffersPair(
        device, job, fragment, allocations, count, &selected, &fragmentDescriptor);
    if (!descriptor)
        goto done;
    if (!SyncSubmitBuffers(device, selected, FALSE, allocations == NULL && device->KbaseSyncMode == 2u))
        goto done;
    if (timed)
        QueryPerformanceCounter(&uploaded);
    MemoryBarrier();

    BOOL submitted = FALSE;
    if (atomicPair) {
        submitted = QueueAtomicRenderPair(device, job, fragment);
        if (!submitted) {
            device->SupportsAtomicPair = FALSE;
            device->AsyncSubmit = FALSE;
            atomicPair = FALSE;
            useAsync = FALSE;
        }
    }
    if (!atomicPair)
        submitted = QueueRenderCommand(device, node, job);

    if (submitted && useAsync) {
        UINT64 fenceValue = 0;
        if (QueueRenderFence(device, 0, &fenceValue)) {
            device->SubmittedFence[0] = fenceValue;
            for (MALI_KMT_BUFFER *b = selected; b; b = b->SyncNext) {
                if (fenceValue > b->PendingFence[0])
                    b->PendingFence[0] = fenceValue;
                if (b->CpuMapped && b->PostSync)
                    b->GpuDirty = TRUE;
            }
            if (outFence) {
                outFence[0] = fenceValue;
                outFence[1] = 0;
            }
            if (fenceValue > device->MaxInFlight)
                throttleFence = fenceValue - device->MaxInFlight;
            passed = TRUE;
        } else {
            device->DrainRequired = TRUE;
        }
        if (timed) {
            QueryPerformanceCounter(&finished);
            invalidated = finished;
        }
    } else {
        BOOL retired = FALSE;
        if (submitted) {
            ReleaseSRWLockExclusive(&device->Lock);
            retired = atomicPair
                ? WaitForRenderCommand(device, 0)
                : (fragment ? FinishRenderPair(device, fragment) : WaitForRenderCommand(device, node));
            AcquireSRWLockExclusive(&device->Lock);
            /* If retirement cannot be proven, keep those mappings live until
             * context teardown during device close. */
            device->DrainRequired = !retired;
        }
        if (timed)
            QueryPerformanceCounter(&finished);
        passed = retired &&
                 (!device->CheckStatus ||
                  (CheckRenderStatus(device, descriptor, job, node) &&
                   (!fragment || CheckRenderStatus(device, fragmentDescriptor, fragment, 0)))) &&
                 SyncSubmitBuffers(device, selected, TRUE, FALSE);
        if (timed)
            QueryPerformanceCounter(&invalidated);
    }

    if (timed) {
        device->UploadTicks += uploaded.QuadPart - begin.QuadPart;
        device->QueueTicks += finished.QuadPart - uploaded.QuadPart;
        device->InvalidateTicks += invalidated.QuadPart - finished.QuadPart;
        ++device->JobsTimed;
        if (passed && fragment)
            ++device->RenderPairsTimed;
        if (device->JobsTimed - device->LastTimingLogJobs >= 500u) {
            device->LastTimingLogJobs = device->JobsTimed;
            const double toMs = 1000.0 / device->CounterFrequency.QuadPart;
            fprintf(stderr, "MALI_WDDM_TIMING jobs=%u upload_ms=%.3f queue_ms=%.3f invalidate_ms=%.3f"
                    " sync_calls=%llu sync_bytes=%llu render_pairs=%u async=%u kbase_sync=%u\n",
                    device->JobsTimed, device->UploadTicks * toMs, device->QueueTicks * toMs,
                    device->InvalidateTicks * toMs,
                    (unsigned long long)device->SyncCalls, (unsigned long long)device->SyncBytes,
                    device->RenderPairsTimed, (unsigned)device->AsyncSubmit,
                    device->KbaseSyncMode);
            fflush(stderr);
        }
    }
    if (!passed) {
        fprintf(stderr, "Mali WDDM render retirement failed node=%u paired=%u async=%u\n",
                node, !!fragment, !!useAsync);
        device->Lost = TRUE;
    }

done:
    ClearSubmitBuffers(selected);
    if (selected && device->BufferWaiters)
        WakeAllConditionVariable(&device->BufferReady);
    ReleaseSRWLockExclusive(&device->Lock);

    if (passed && throttleFence && !IsNodeFenceSignaled(device, 0, throttleFence)) {
        if (WaitForRenderFenceTimeout(device, 0, throttleFence, 5000) != MALI_WDDM_WAIT_OK) {
            AcquireSRWLockExclusive(&device->Lock);
            device->DrainRequired = TRUE;
            device->Lost = TRUE;
            ReleaseSRWLockExclusive(&device->Lock);
            passed = FALSE;
        }
    }

    ReleaseSRWLockExclusive(&device->SubmitLock);
    return passed;
}

BOOL MaliWddmKmtSubmitForAllocationsEx(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 job,
                                       const UINT32 *allocations, UINT count, UINT64 outFence[2])
{
    return SubmitRenderEx(device, node, job, 0, allocations, count, outFence);
}

BOOL MaliWddmKmtSubmitForAllocations(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 job,
                                    const UINT32 *allocations, UINT count)
{
    UINT64 fence[2] = {0, 0};
    if (!SubmitRenderEx(device, node, job, 0, allocations, count, fence))
        return FALSE;
    return (!fence[0] && !fence[1]) ||
           MaliWddmKmtWaitFences(device, fence, 5000) == MALI_WDDM_WAIT_OK;
}

BOOL MaliWddmKmtSubmitRenderPairEx(MALI_WDDM_KMT_DEVICE *device, UINT64 tiler, UINT64 fragment,
                                   const UINT32 *allocations, UINT count, UINT64 outFence[2])
{
    return fragment && MaliWddmKmtSupportsRenderPair(device) &&
           SubmitRenderEx(device, 1, tiler, fragment, allocations, count, outFence);
}

BOOL MaliWddmKmtSubmitRenderPair(MALI_WDDM_KMT_DEVICE *device, UINT64 tiler, UINT64 fragment,
                                const UINT32 *allocations, UINT count)
{
    UINT64 fence[2] = {0, 0};
    if (!MaliWddmKmtSubmitRenderPairEx(device, tiler, fragment, allocations, count, fence))
        return FALSE;
    return (!fence[0] && !fence[1]) ||
           MaliWddmKmtWaitFences(device, fence, 5000) == MALI_WDDM_WAIT_OK;
}

BOOL MaliWddmKmtSubmit(MALI_WDDM_KMT_DEVICE *device, UINT node, UINT64 job)
{
    return MaliWddmKmtSubmitForAllocations(device, node, job, NULL, 0);
}

UINT32 MaliWddmKmtOpenSyncFromNtHandle(MALI_WDDM_KMT_DEVICE *device, HANDLE ntHandle)
{
    if (!device || !ntHandle)
        return 0;
    D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 open = {0};
    open.hNtHandle = ntHandle;
    open.hDevice = device->Device;
    if (D3DKMTOpenSyncObjectFromNtHandle2(&open) < 0)
        return 0;
    return open.hSyncObject;
}

UINT32 MaliWddmKmtBridgeExternalSync(MALI_WDDM_KMT_DEVICE *device, UINT32 externalSyncHandle)
{
    if (!device || !externalSyncHandle)
        return 0;
    OBJECT_ATTRIBUTES oa = {0};
    HANDLE ntHandle = NULL;
    D3DKMT_HANDLE obj = externalSyncHandle;
    oa.Length = sizeof(oa);
    if (D3DKMTShareObjects(1, &obj, &oa, GENERIC_ALL, &ntHandle) < 0 || !ntHandle) {
        ntHandle = NULL;
        if (D3DKMTShareObjects(1, &obj, &oa, SHARED_ALLOCATION_ALL_ACCESS, &ntHandle) < 0 || !ntHandle)
            return 0;
    }
    UINT32 local = MaliWddmKmtOpenSyncFromNtHandle(device, ntHandle);
    CloseHandle(ntHandle);
    return local;
}

void MaliWddmKmtDestroySync(MALI_WDDM_KMT_DEVICE *device, UINT32 syncHandle)
{
    if (!device || !syncHandle)
        return;
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT destroy = {syncHandle};
    D3DKMTDestroySynchronizationObject(&destroy);
}

BOOL MaliWddmKmtSignalExternalSyncNode0(MALI_WDDM_KMT_DEVICE *device, UINT32 syncHandle, UINT64 value)
{
    if (!device || !syncHandle || !device->Contexts[0])
        return FALSE;
    AcquireSRWLockExclusive(&device->SubmitLock);
    AcquireSRWLockExclusive(&device->Lock);
    BOOL ok = FALSE;
    if (!device->Lost)
        ok = FlushBatchNode0Locked(device, TRUE, syncHandle, value);
    ReleaseSRWLockExclusive(&device->Lock);
    ReleaseSRWLockExclusive(&device->SubmitLock);
    return ok;
}

BOOL MaliWddmKmtFlushBatchNode0(MALI_WDDM_KMT_DEVICE *device)
{
    if (!device)
        return TRUE;
    if (!device->BatchCount)
        return !device->Lost;
    AcquireSRWLockExclusive(&device->SubmitLock);
    AcquireSRWLockExclusive(&device->Lock);
    BOOL ok = !device->Lost;
    if (ok && device->BatchCount)
        ok = FlushBatchNode0Locked(device, FALSE, 0, 0);
    ReleaseSRWLockExclusive(&device->Lock);
    ReleaseSRWLockExclusive(&device->SubmitLock);
    return ok;
}
