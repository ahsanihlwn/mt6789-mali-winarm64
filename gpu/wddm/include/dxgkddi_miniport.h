/*
 * dxgkddi_miniport.h  -  Minimal WDDM DDI definitions for render-only miniport.
 *
 * This provides the missing DXGKDDI_INTERFACE_VTABLE structure
 * and missing WDDM 2.x typedefs/structures that are normally in dxgkddi.h
 * (not included in WDK NuGet extract).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DXGKDDI_MINIPORT_H
#define DXGKDDI_MINIPORT_H

#include <d3dkmddi.h>
#include <dispmprt.h>

/* ========================================================================
 * Missing WDDM 2.x type definitions (normally in dxgkddi.h/d3dkmdt.h)
 * ======================================================================== */

typedef enum _DXGK_SYNCHRONIZATION_TYPE {
    DXGK_SYNCHRONIZATION_FENCE = 1,
    DXGK_SYNCHRONIZATION_CPU_NOTIFICATION = 2,
    DXGK_SYNCHRONIZATION_MUTEX = 3,
    DXGK_SYNCHRONIZATION_EVENT = 4,
    DXGK_SYNCHRONIZATION_TIMELINE = 5,
} DXGK_SYNCHRONIZATION_TYPE;

typedef enum _DXGK_PAGINGQUEUE_TYPE {
    DXGK_PAGINGQUEUE_TYPE_UNKNOWN = 0,
    DXGK_PAGINGQUEUE_TYPE_PAGING = 1,
    DXGK_PAGINGQUEUE_TYPE_DIRECT = 2,
    DXGK_PAGINGQUEUE_TYPE_COPY = 3,
} DXGK_PAGINGQUEUE_TYPE;

/* Missing DXGK_ENGINE_CAPS (normally in d3dkmdt.h) */
#define DXGK_ENGINE_CAPS_RENDER           0x00000001
#define DXGK_ENGINE_CAPS_COMPUTE          0x00000002
#define DXGK_ENGINE_CAPS_COPY             0x00000004
#define DXGK_ENGINE_CAPS_VIDEO_DECODE     0x00000008
#define DXGK_ENGINE_CAPS_VIDEO_ENCODE     0x00000010

/* Missing DXGK_SEGMENTFLAGS (normally in d3dkmdt.h) */
#define DXGK_SEGMENTFLAGS_APERTURE                    0x00000001
#define DXGK_SEGMENTFLAGS_VISIBLE_TO_DRIVER_ONLY      0x00000002
#define DXGK_SEGMENTFLAGS_SYSTEM_MEMORY               0x00000004
#define DXGK_SEGMENTFLAGS_COHERENT                    0x00000008
#define DXGK_SEGMENTFLAGS_USE_BANK_ALIGNMENT          0x00000010
#define DXGK_SEGMENTFLAGS_BANKED                      0x00000020
#define DXGK_SEGMENTFLAGS_SYNC_PHYSICAL_MEMORY        0x00000040

/* DXGKARG_MAPCPUVIRTUALADDRESS */
typedef struct _DXGKARG_MAPCPUVIRTUALADDRESS {
    HANDLE                  hAllocation;
    UINT64                  Offset;
    SIZE_T                  Size;
    PVOID*                  pVirtualAddress;
    UINT                    Flags;
} DXGKARG_MAPCPUVIRTUALADDRESS;

/* DXGKARG_UNMAPCPUVIRTUALADDRESS */
typedef struct _DXGKARG_UNMAPCPUVIRTUALADDRESS {
    HANDLE                  hAllocation;
    PVOID                   VirtualAddress;
    UINT                    Flags;
} DXGKARG_UNMAPCPUVIRTUALADDRESS;

/* DXGKARG_CREATESYNCHRONIZATIONOBJECT */
typedef struct _DXGKARG_CREATESYNCHRONIZATIONOBJECT {
    DXGK_SYNCHRONIZATION_TYPE   Type;
    UINT64                      InitialValue;
    HANDLE                      hSyncObject;
    UINT                        Flags;
} DXGKARG_CREATESYNCHRONIZATIONOBJECT;

/* DXGKARG_DESTROYSYNCHRONIZATIONOBJECT */
typedef struct _DXGKARG_DESTROYSYNCHRONIZATIONOBJECT {
    HANDLE                      hSyncObject;
} DXGKARG_DESTROYSYNCHRONIZATIONOBJECT;

/* DXGKARG_SIGNALSYNCHRONIZATIONOBJECT */
typedef struct _DXGKARG_SIGNALSYNCHRONIZATIONOBJECT {
    HANDLE                      hSyncObject;
    UINT64                      FenceValue;
} DXGKARG_SIGNALSYNCHRONIZATIONOBJECT;

/* DXGKARG_WAITSYNCHRONIZATIONOBJECT */
typedef struct _DXGKARG_WAITSYNCHRONIZATIONOBJECT {
    HANDLE                      hSyncObject;
    UINT64                      FenceValue;
    UINT                        Timeout;
    UINT                        Flags;
} DXGKARG_WAITSYNCHRONIZATIONOBJECT;

/* DXGKARG_CREATEPAGINGQUEUE */
typedef struct _DXGKARG_CREATEPAGINGQUEUE {
    DXGK_PAGINGQUEUE_TYPE   Type;
    UINT                    Priority;
    HANDLE                  hPagingQueue;
    HANDLE                  hSyncObject;
    UINT64                  PhysicalAddress;
    SIZE_T                  Size;
    UINT                    Flags;
} DXGKARG_CREATEPAGINGQUEUE;

/* DXGKARG_DESTROYPAGINGQUEUE */
typedef struct _DXGKARG_DESTROYPAGINGQUEUE {
    HANDLE                  hPagingQueue;
} DXGKARG_DESTROYPAGINGQUEUE;

/* DXGKARG_UPDATEPAGINGQUEUE */
typedef struct _DXGKARG_UPDATEPAGINGQUEUE {
    HANDLE                  hPagingQueue;
    UINT64                  FenceValue;
    UINT                    Flags;
} DXGKARG_UPDATEPAGINGQUEUE;

/* Missing WDK typedefs (WDK only defines IN_CONST_* versions) */
typedef _Inout_ DXGKARG_OPENALLOCATION* INOUT_PDXGKARG_OPENALLOCATION;
typedef _Inout_ DXGKARG_MAPCPUVIRTUALADDRESS* INOUT_PDXGKARG_MAPCPUVIRTUALADDRESS;
typedef _Inout_ DXGKARG_CREATESYNCHRONIZATIONOBJECT* INOUT_PDXGKARG_CREATESYNCHRONIZATIONOBJECT;
typedef _Inout_ DXGKARG_CREATEPAGINGQUEUE* INOUT_PDXGKARG_CREATEPAGINGQUEUE;
typedef _Inout_ DXGKARG_UPDATEPAGINGQUEUE* INOUT_PDXGKARG_UPDATEPAGINGQUEUE;
typedef _In_ CONST DXGKARG_UNMAPCPUVIRTUALADDRESS* IN_CONST_PDXGKARG_UNMAPCPUVIRTUALADDRESS;
typedef _In_ CONST DXGKARG_DESTROYALLOCATION* IN_CONST_PDXGKARG_DESTROYALLOCATION;
typedef _In_ CONST DXGKARG_CLOSEALLOCATION* IN_CONST_PDXGKARG_CLOSEALLOCATION;
typedef _Inout_ DXGKARG_CREATECONTEXT* INOUT_PDXGKARG_CREATECONTEXT;
typedef _In_ CONST DXGKARG_SUBMITCOMMAND* IN_CONST_PDXGKARG_SUBMITCOMMAND;
typedef _In_ DXGKARG_BUILDPAGINGBUFFER* IN_PDXGKARG_BUILDPAGINGBUFFER;
typedef _In_ CONST DXGKARG_DESTROYSYNCHRONIZATIONOBJECT* IN_CONST_PDXGKARG_DESTROYSYNCHRONIZATIONOBJECT;
typedef _In_ CONST DXGKARG_SIGNALSYNCHRONIZATIONOBJECT* IN_CONST_PDXGKARG_SIGNALSYNCHRONIZATIONOBJECT;
typedef _In_ CONST DXGKARG_WAITSYNCHRONIZATIONOBJECT* IN_CONST_PDXGKARG_WAITSYNCHRONIZATIONOBJECT;
typedef _Inout_ DXGKARG_QUERYCURRENTFENCE* INOUT_PDXGKARG_QUERYCURRENTFENCE;
typedef _Inout_ DXGKARG_CREATEPAGINGQUEUE* INOUT_PDXGKARG_CREATEPAGINGQUEUE;
typedef _In_ CONST DXGKARG_DESTROYPAGINGQUEUE* IN_CONST_PDXGKARG_DESTROYPAGINGQUEUE;
typedef _In_ CONST DXGKARG_UPDATEPAGINGQUEUE* IN_CONST_PDXGKARG_UPDATEPAGINGQUEUE;

/* ========================================================================
 * Function pointer typedefs for WDDM 2.x functions (must be before VTable)
 * ======================================================================== */

typedef NTSTATUS (APIENTRY *PDXGKDDI_MAPCPUVIRTUALADDRESS)(
    IN_CONST_HANDLE hAdapter,
    _Inout_ DXGKARG_MAPCPUVIRTUALADDRESS* pMapCpuVirtualAddress
);

typedef NTSTATUS (APIENTRY *PDXGKDDI_UNMAPCPUVIRTUALADDRESS)(
    IN_CONST_HANDLE hAdapter,
    _In_ CONST DXGKARG_UNMAPCPUVIRTUALADDRESS* pUnmapCpuVirtualAddress
);

typedef NTSTATUS (APIENTRY *PDXGKDDI_CREATESYNCHRONIZATIONOBJECT)(
    IN_CONST_HANDLE hAdapter,
    _Inout_ DXGKARG_CREATESYNCHRONIZATIONOBJECT* pCreateSyncObject
);

typedef NTSTATUS (APIENTRY *PDXGKDDI_DESTROYSYNCHRONIZATIONOBJECT)(
    IN_CONST_HANDLE hAdapter,
    _In_ CONST DXGKARG_DESTROYSYNCHRONIZATIONOBJECT* pDestroySyncObject
);

typedef NTSTATUS (APIENTRY *PDXGKDDI_SIGNALSYNCHRONIZATIONOBJECT)(
    IN_CONST_HANDLE hAdapter,
    _In_ CONST DXGKARG_SIGNALSYNCHRONIZATIONOBJECT* pSignalSyncObject
);

typedef NTSTATUS (APIENTRY *PDXGKDDI_WAITSYNCHRONIZATIONOBJECT)(
    IN_CONST_HANDLE hAdapter,
    _In_ CONST DXGKARG_WAITSYNCHRONIZATIONOBJECT* pWaitSyncObject
);

typedef NTSTATUS (APIENTRY *PDXGKDDI_CREATEPAGINGQUEUE)(
    IN_CONST_HANDLE hAdapter,
    _Inout_ DXGKARG_CREATEPAGINGQUEUE* pCreatePagingQueue
);

typedef NTSTATUS (APIENTRY *PDXGKDDI_DESTROYPAGINGQUEUE)(
    IN_CONST_HANDLE hAdapter,
    _In_ CONST DXGKARG_DESTROYPAGINGQUEUE* pDestroyPagingQueue
);

typedef NTSTATUS (APIENTRY *PDXGKDDI_UPDATEPAGINGQUEUE)(
    IN_CONST_HANDLE hAdapter,
    _Inout_ DXGKARG_UPDATEPAGINGQUEUE* pUpdatePagingQueue
);

/* OpenAllocation - WDK has PDXGKDDI_OPENALLOCATIONINFO but not PDXGKDDI_OPENALLOCATION */
typedef NTSTATUS (APIENTRY *PDXGKDDI_OPENALLOCATION)(
    IN_CONST_HANDLE hDevice,
    _Inout_ DXGKARG_OPENALLOCATION* pOpenAllocation
);

/* ========================================================================
 * DXGKDDI_INTERFACE_VTABLE  -  Main DDI function table
 * Uses WDK-defined PDXGKDDI_* function pointer typedefs from d3dkmddi.h/dispmprt.h
 * and our own typedefs for missing WDDM 2.x functions.
 * ======================================================================== */
typedef struct _DXGKDDI_INTERFACE_VTABLE {
    USHORT Size;
    USHORT Version;

    /* Core DDI functions (from d3dkmddi.h) */
    PDXGKDDI_QUERYADAPTERINFO           DxgkQueryAdapterInfo;
    PDXGKDDI_CREATEDEVICE               DxgkCreateDevice;
    PDXGKDDI_DESTROYDEVICE              DxgkDestroyDevice;
    PDXGKDDI_OPENALLOCATION             DxgkOpenAllocation;
    PDXGKDDI_CLOSEALLOCATION            DxgkCloseAllocation;
    PDXGKDDI_CREATEALLOCATION           DxgkCreateAllocation;
    PDXGKDDI_DESTROYALLOCATION          DxgkDestroyAllocation;
    PDXGKDDI_CREATECONTEXT              DxgkCreateContext;
    PDXGKDDI_DESTROYCONTEXT             DxgkDestroyContext;
    PDXGKDDI_SUBMITCOMMAND              DxgkSubmitCommand;
    PDXGKDDI_BUILDPAGINGBUFFER          DxgkBuildPagingBuffer;
    PDXGKDDI_RENDER                     DxgkRenderKm;
    PDXGKDDI_QUERYCURRENTFENCE          DxgkQueryCurrentFence;

    /* WDDM 2.x+ DDI functions (our typedefs for missing WDK types) */
    PDXGKDDI_MAPCPUVIRTUALADDRESS       DxgkMapCpuVirtualAddress;
    PDXGKDDI_UNMAPCPUVIRTUALADDRESS     DxgkUnmapCpuVirtualAddress;
    PDXGKDDI_CREATESYNCHRONIZATIONOBJECT DxgkCreateSynchronizationObject;
    PDXGKDDI_DESTROYSYNCHRONIZATIONOBJECT DxgkDestroySynchronizationObject;
    PDXGKDDI_SIGNALSYNCHRONIZATIONOBJECT DxgkSignalSynchronizationObject;
    PDXGKDDI_WAITSYNCHRONIZATIONOBJECT  DxgkWaitSynchronizationObject;
    PDXGKDDI_CREATEPAGINGQUEUE          DxgkCreatePagingQueue;
    PDXGKDDI_DESTROYPAGINGQUEUE         DxgkDestroyPagingQueue;
    PDXGKDDI_UPDATEPAGINGQUEUE          DxgkUpdatePagingQueue;

    /* Unload - from dispmprt.h: VOID APIENTRY DXGKDDI_UNLOAD(VOID) */
    PDXGKDDI_UNLOAD                     DxgkUnload;

} DXGKDDI_INTERFACE_VTABLE;

/* ========================================================================
 * Missing WDK structures (guard against Windows SDK d3dkmdt.h)
 * ======================================================================== */

#ifndef DXGK_UMD_DRIVER_PRIVATE_DATA_DEFINED
#define DXGK_UMD_DRIVER_PRIVATE_DATA_DEFINED
/* DXGK_UMD_DRIVER_PRIVATE_DATA - For DXGKQAITYPE_UMDRIVERPRIVATE */
typedef struct _DXGK_UMD_DRIVER_PRIVATE_DATA {
    UINT Version;
    UINT Size;
} DXGK_UMD_DRIVER_PRIVATE_DATA;
#endif

/* DXGKARG_GETNODEMETADATA is typedef'd to DXGK_NODEMETADATA in Windows SDK d3dkmdt.h */
/* We use the Windows SDK's DXGK_NODEMETADATA structure */
/* Version constant for DXGKARG_GETNODEMETADATA (not in Windows SDK) */
#ifndef DXGKARG_GETNODEMETADATA_VERSION
#define DXGKARG_GETNODEMETADATA_VERSION  1
#endif

/* Device type caps */
#ifndef DXGK_DEVICETYPECAPS_RENDER_ONLY
#define DXGK_DEVICETYPECAPS_RENDER_ONLY  0x00000001
#endif

/* ========================================================================
 * FILE_DEVICE_GPU  -  Device type for GPU (if not in ntddk.h)
 * ======================================================================== */
#ifndef FILE_DEVICE_GPU
#define FILE_DEVICE_GPU           0x0000003B
#endif

#endif /* DXGKDDI_MINIPORT_H */