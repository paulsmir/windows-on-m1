#ifndef APPLE_AGX_DRIVER_H
#define APPLE_AGX_DRIVER_H

/* The WDK display headers require the base NT, Win32 and GDI types first. */
// clang-format off
#include <ntddk.h>
#include <windef.h>
#include <winerror.h>
#include <wingdi.h>
#include <ntddvdeo.h>
#include <d3dkmddi.h>
#include <d3dkmthk.h>
#include <dispmprt.h>
// clang-format on

#include "apple_agx_memory.h"
#include "apple_agx_aperture.h"
#include "apple_agx_local_segment.h"
#include "apple_agx_physical_topology.h"
#include "apple_agx_physical_paging.h"
#include "apple_agx_software_aperture.h"
#include "apple_agx_gdi.h"
#include "apple_agx_dma_shadow.h"
#include "apple_agx_render_template.h"
#include "apple_agx_power.h"
#include "apple_agx_residency.h"
#include "apple_agx_recovery.h"
#include "apple_agx_scheduler.h"
#include "apple_agx_state.h"
#include "apple_agx_submission.h"
#include "apple_agx_backend_runtime.h"
#include "apple_agx_backend_memory_bridge.h"
#include "apple_agx_config_snapshot.h"
#include "apple_agx_device_control.h"
#include "apple_agx_firmware_provider.h"
#include "apple_agx_gfx_handoff.h"
#include "apple_agx_initdata_memory.h"
#include "apple_agx_platform_provider.h"
#include "apple_agx_platform_transport_validation.h"
#include "apple_agx_render_provider.h"
#include "apple_agx_uat_publication.h"
#include "apple_agx_asc_transport.h"
#include "apple_agx_asc_irq_inbox.h"
#include "apple_agx_rtkit_session.h"
#include "apple_agx_mapping.h"
#include "apple_agx_one_shot_abi.h"

#if defined(APPLE_AGX_G2_POWER_QUALIFICATION) ||                               \
    defined(APPLE_AGX_G2_MMIO_QUALIFICATION) ||                                \
    defined(APPLE_AGX_G2_LIFECYCLE_QUALIFICATION) ||                           \
    defined(APPLE_AGX_G2_FIRMWARE_QUALIFICATION) ||                            \
    defined(APPLE_AGX_G2_POWERED_STATUS_QUALIFICATION) ||                    \
    defined(APPLE_AGX_G2_RTKIT_QUALIFICATION) ||                              \
    defined(APPLE_AGX_G2_UAT_SNAPSHOT_QUALIFICATION)
#define APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS 1
#endif

#define APPLE_AGX_POOL_TAG 'xgAA'
#define APPLE_AGX_DEVICE_MAGIC 0x44584741u
#define APPLE_AGX_CONTEXT_MAGIC 0x43584741u
#define APPLE_AGX_ADMISSION_DMA_BUFFER_SIZE 4096u
#define APPLE_AGX_ADMISSION_ALLOCATION_LIST_SIZE 64u
#define APPLE_AGX_ADMISSION_PATCH_LIST_SIZE 64u
#define APPLE_AGX_GDI_ALLOCATION_LIST_SIZE 256u
#define APPLE_AGX_GDI_PATCH_LIST_SIZE 256u
#define APPLE_AGX_GDI_DMA_PRIVATE_SIZE 8192u
#define APPLE_AGX_GDI_ALLOCATION_MAGIC 0x49444741u
#define APPLE_AGX_GDI_ALLOCATION_VERSION 1u
#define APPLE_AGX_GDI_ALLOCATION_HANDLE_MAGIC 0x48444741u
#define APPLE_AGX_OPEN_ALLOCATION_MAGIC 0x4f584741u
/*
 * This value is the Apple UAT address-space identifier, not a dxgkrnl
 * context handle.  EXP208, the generated J313 contract, residency mappings,
 * TTBR publication, and queue work must all name the same hardware context.
 */
#define APPLE_AGX_RENDER_CONTEXT_ID J313_AGX_G2_CONTEXT_ID
#define APPLE_AGX_GDI_POOL_SIZE (64u * 1024u * 1024u)
#define APPLE_AGX_GDI_VISIBLE_POOL_SIZE (56u * 1024u * 1024u)
#define APPLE_AGX_RENDER_TEMPLATE_POOL_OFFSET APPLE_AGX_GDI_VISIBLE_POOL_SIZE
#define APPLE_AGX_RENDER_UAT_PAGE_CAPACITY 64u
/* One permanent GDI mapping plus 256 MiB of 16-KiB aperture leaves. */
#define APPLE_AGX_RENDER_UAT_MAPPING_CAPACITY 16385u

typedef struct _APPLE_AGX_GDI_ALLOCATION_PRIVATE {
  ULONG Magic;
  ULONG Version;
  D3DKMDT_GDISURFACETYPE Type;
  D3DDDIFORMAT Format;
  ULONG Width;
  ULONG Height;
  ULONG Pitch;
  ULONG BytesPerPixel;
  ULONGLONG Size;
  BOOLEAN CpuVisible;
  UCHAR Reserved[7];
} APPLE_AGX_GDI_ALLOCATION_PRIVATE;

typedef struct _APPLE_AGX_GDI_ALLOCATION {
  ULONG Magic;
  APPLE_AGX_GDI_ALLOCATION_PRIVATE Description;
} APPLE_AGX_GDI_ALLOCATION;

typedef struct _APPLE_AGX_OPEN_ALLOCATION {
  ULONG Magic;
  struct _APPLE_AGX_DEVICE *Device;
  D3DKMT_HANDLE RuntimeAllocation;
  APPLE_AGX_GDI_ALLOCATION_PRIVATE Description;
  BOOLEAN ReadOnly;
  UCHAR Reserved[3];
} APPLE_AGX_OPEN_ALLOCATION;

#define APPLE_AGX_GDI_SEGMENT_COUNT 2u
#define APPLE_AGX_GDI_APERTURE_SEGMENT_ID 1u
#define APPLE_AGX_GDI_LOCAL_SEGMENT_ID 2u
#define APPLE_AGX_GDI_APERTURE_VA_BASE 0x1600000000ULL
#define APPLE_AGX_GDI_APERTURE_SIZE 0x10000000ULL
#define APPLE_AGX_WDDM_PAGE_SIZE_64K 0x10000ULL
#define APPLE_AGX_SOFTWARE_APERTURE_PAGE_COUNT                               \
  (APPLE_AGX_GDI_APERTURE_SIZE / PAGE_SIZE)
#define APPLE_AGX_PAGING_DMA_MAGIC 0x50475841u /* "AXGP" */
#define APPLE_AGX_PAGING_DMA_VERSION 1u

typedef struct _APPLE_AGX_PAGING_DMA_MARKER {
  ULONG Magic;
  ULONG Version;
  ULONG RecordBytes;
  ULONG Reserved;
} APPLE_AGX_PAGING_DMA_MARKER;

typedef struct _APPLE_AGX_PAGING_PRIVATE_RECORD {
  APPLE_AGX_PAGING_DMA_MARKER Header;
  APPLE_AGX_PHYSICAL_PAGING_PLAN Plan;
  PMDL SystemMdl;
} APPLE_AGX_PAGING_PRIVATE_RECORD;

typedef struct _APPLE_AGX_VIDMM_MEMORY_STATE {
  BOOLEAN ApertureReady;
  BOOLEAN PagingReady;
  BOOLEAN UatReady;
  PHYSICAL_ADDRESS ApertureGpuBase;
  SIZE_T ApertureSize;
  SIZE_T ApertureCommitLimit;
} APPLE_AGX_VIDMM_MEMORY_STATE;

typedef struct _APPLE_AGX_DEVICE APPLE_AGX_DEVICE;

typedef struct _APPLE_AGX_CONTEXT {
  ULONG Magic;
  APPLE_AGX_DEVICE *Device;
  HANDLE RuntimeContext;
  APPLE_AGX_SCHEDULER_CONTEXT SchedulerContext;
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  BOOLEAN OneShotTestContext;
  APPLE_AGX_OPEN_ALLOCATION *OneShotAllocation;
  D3DKMT_HANDLE OneShotRuntimeAllocation;
#endif
} APPLE_AGX_CONTEXT;

#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
typedef enum _APPLE_AGX_ONE_SHOT_PHASE {
  AppleAgxOneShotDisabled = 0,
  AppleAgxOneShotArmed = 1,
  AppleAgxOneShotRenderAccepted = 2,
  AppleAgxOneShotPatchInProgress = 3,
  AppleAgxOneShotPatched = 4,
  AppleAgxOneShotInFlight = 5,
  AppleAgxOneShotWindowsCompleted = 6,
  AppleAgxOneShotQuiescedRetired = 7,
} APPLE_AGX_ONE_SHOT_PHASE;
#endif

typedef struct _APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR {
  PDXGKRNL_INTERFACE Interface;
  FAST_MUTEX TranslationMutex;
  PVOID TranslationAllocation;
} APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR;

typedef struct _APPLE_AGX_WINDOWS_UAT_PUBLICATION {
  PDXGKRNL_INTERFACE Interface;
  NTSTATUS LastStatus;
} APPLE_AGX_WINDOWS_UAT_PUBLICATION;

typedef struct _APPLE_AGX_WINDOWS_ASC_TRANSPORT {
  volatile UCHAR *Base;
  ULONG Length;
} APPLE_AGX_WINDOWS_ASC_TRANSPORT;

typedef struct _APPLE_AGX_POWER_SESSION {
  volatile UCHAR *Base;
  BOOLEAN Powered;
} APPLE_AGX_POWER_SESSION;

typedef struct _APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT_OPS {
  void *Context;
  APPLE_AGX_BACKEND_BOOL (*FlushForDevice)(
      void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes);
  APPLE_AGX_BACKEND_BOOL (*FlushForCpu)(
      void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes);
  APPLE_AGX_BACKEND_BOOL (*RingDoorbell)(
      void *Context, APPLE_AGX_BACKEND_U32 Doorbell);
  APPLE_AGX_BACKEND_BOOL (*Quiesce)(
      void *Context, APPLE_AGX_BACKEND_U32 Fence);
} APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT_OPS;

typedef struct _APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT {
  APPLE_AGX_PLATFORM_TRANSPORT_MEMORY Memory;
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT_OPS HardwareOps;
  BOOLEAN Initialized;
} APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT;

typedef struct _APPLE_AGX_WINDOWS_PLATFORM_FIRMWARE_OPS {
  void *Context;
  unsigned char (*IsPassiveLevel)(void *Context);
  unsigned long long (*NowMs)(void *Context);
  unsigned char (*PowerOn)(void *Context, unsigned long long DeadlineMs);
  unsigned char (*PowerOff)(void *Context, unsigned long long DeadlineMs);
  unsigned char (*BootAsc)(void *Context, unsigned long long DeadlineMs);
  unsigned char (*StopAsc)(void *Context, unsigned long long DeadlineMs);
  unsigned char (*StartEndpoint)(void *Context, unsigned int Endpoint,
                                 unsigned long long DeadlineMs);
  unsigned char (*StopEndpoint)(void *Context, unsigned int Endpoint,
                                unsigned long long DeadlineMs);
  unsigned char (*SendInitdata)(void *Context,
                                unsigned long long InitdataAddress,
                                unsigned long long DeadlineMs);
  unsigned char (*SendDeviceControlInit)(void *Context,
                                         unsigned long long DeadlineMs);
  unsigned char (*UpdateIdleTimestamp)(void *Context,
                                       unsigned long long DeadlineMs);
} APPLE_AGX_WINDOWS_PLATFORM_FIRMWARE_OPS;

typedef struct _APPLE_AGX_WINDOWS_PLATFORM_OWNER_CONFIG {
  PHYSICAL_ADDRESS PowerBrokerAddress;
  PHYSICAL_ADDRESS GpuRegionAddress;
  PHYSICAL_ADDRESS HandoffRegionAddress;
  APPLE_AGX_WINDOWS_PLATFORM_FIRMWARE_OPS Firmware;
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT_OPS Transport;
  unsigned long long HandoffDeadlineMs;
  APPLE_AGX_BACKEND_U64 QueueTimeoutTicks;
} APPLE_AGX_WINDOWS_PLATFORM_OWNER_CONFIG;

typedef enum _APPLE_AGX_WINDOWS_PLATFORM_OWNER_STAGE {
  AppleAgxPlatformOwnerStageSnapshot = (1u << 0),
  AppleAgxPlatformOwnerStageMmio = (1u << 1),
  AppleAgxPlatformOwnerStageAsc = (1u << 2),
  AppleAgxPlatformOwnerStageHandoffMapped = (1u << 3),
  AppleAgxPlatformOwnerStageHandoffInitialized = (1u << 4),
  AppleAgxPlatformOwnerStageInitdata = (1u << 5),
  AppleAgxPlatformOwnerStageUatPublication = (1u << 6),
  AppleAgxPlatformOwnerStageRender = (1u << 7),
  AppleAgxPlatformOwnerStageTransport = (1u << 8),
  AppleAgxPlatformOwnerStageFirmware = (1u << 9),
  AppleAgxPlatformOwnerStageConfigured = (1u << 10),
} APPLE_AGX_WINDOWS_PLATFORM_OWNER_STAGE;

/*
 * Every pointer copied into APPLE_AGX_PLATFORM_PROVIDER_CONFIG must name an
 * object in this adapter-lifetime owner.  StartDevice stack locals are never
 * permitted in the production firmware/render/queue path.
 */
typedef struct _APPLE_AGX_WINDOWS_PLATFORM_OWNER {
  struct _APPLE_AGX_ADAPTER *Adapter;
  PDXGKRNL_INTERFACE Interface;
  ULONGLONG Generation;
  ULONGLONG QuiesceGeneration;
  ULONG QuiesceFence;
  BOOLEAN Quiesced;
  PHYSICAL_ADDRESS PowerBrokerAddress;
  PHYSICAL_ADDRESS GpuRegionAddress;
  PHYSICAL_ADDRESS HandoffRegionAddress;
  APPLE_AGX_CONFIG_SNAPSHOT Snapshot;
  APPLE_AGX_MEMORY_IO InitdataMemoryIo;
  APPLE_AGX_INITDATA_MEMORY_GRAPH Initdata;
  APPLE_AGX_WINDOWS_UAT_PUBLICATION UatPublication;
  APPLE_AGX_UAT_PUBLICATION_IO UatPublicationIo;
  APPLE_AGX_UAT_PUBLICATION_STATE FirmwareUatPublication;
  APPLE_AGX_RENDER_PROVIDER RenderProvider;
  APPLE_AGX_BACKEND_IO RenderIo;
  APPLE_AGX_MAPPING_STATE SgxMapping;
  APPLE_AGX_POWER_SESSION PowerSession;
  APPLE_AGX_WINDOWS_ASC_TRANSPORT AscTransport;
  APPLE_AGX_ASC_IO AscIo;
  APPLE_AGX_RTKIT_SESSION RtkitSession;
  APPLE_AGX_ASC_IRQ_INBOX AscIrqInbox;
  volatile UCHAR *HandoffBase;
  APPLE_AGX_GFX_HANDOFF_IO HandoffIo;
  APPLE_AGX_GFX_HANDOFF_STATE Handoff;
  APPLE_AGX_FIRMWARE_PROVIDER_PRIMITIVES FirmwarePrimitives;
  APPLE_AGX_FIRMWARE_PROVIDER FirmwareProvider;
  APPLE_AGX_FIRMWARE_IO FirmwareIo;
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT Transport;
  APPLE_AGX_PLATFORM_TRANSPORT_IO TransportIo;
  APPLE_AGX_G13_QUEUE_RUNTIME_IO QueueRuntimeIo;
  APPLE_AGX_PLATFORM_PROVIDER_CONFIG ProviderConfig;
  FAST_MUTEX FirmwareMutex;
  ULONG InitializedStages;
} APPLE_AGX_WINDOWS_PLATFORM_OWNER;

typedef enum _APPLE_AGX_POWER_RECEIPT {
  AppleAgxPowerReceiptAcquired = 1,
  AppleAgxPowerReceiptReleased,
} APPLE_AGX_POWER_RECEIPT;

#ifdef APPLE_AGX_G2_RTKIT_QUALIFICATION
#define APPLE_AGX_RTKIT_BOOT_FLAG_BEGUN (1u << 0)
#define APPLE_AGX_RTKIT_BOOT_FLAG_HELLO_SEEN (1u << 1)
#define APPLE_AGX_RTKIT_BOOT_FLAG_ENDPOINT_MAP_COMPLETE (1u << 2)
#define APPLE_AGX_RTKIT_BOOT_FLAG_IOP_POWER_READY (1u << 3)
#define APPLE_AGX_RTKIT_BOOT_FLAG_AP_POWER_REQUESTED (1u << 4)
#define APPLE_AGX_RTKIT_BOOT_FLAG_AP_POWER_READY (1u << 5)
#define APPLE_AGX_RTKIT_BOOT_FLAG_RUNNING (1u << 6)
#define APPLE_AGX_RTKIT_BOOT_FLAG_CPU_READY (1u << 7)
#define APPLE_AGX_RTKIT_MAILBOX_BEFORE_INIT_VALID (1u << 0)
#define APPLE_AGX_RTKIT_MAILBOX_AFTER_INIT_VALID (1u << 1)
#define APPLE_AGX_RTKIT_MAILBOX_INBOX_FAILURE_VALID (1u << 2)
#define APPLE_AGX_RTKIT_MAILBOX_OUTBOX_FAILURE_VALID (1u << 3)

typedef struct _APPLE_AGX_RTKIT_QUALIFICATION_RESULT {
  NTSTATUS BootStatus;
  NTSTATUS StopStatus;
  ULONG BootPhase;
  ULONG BootFlags;
  ULONG NegotiatedVersion;
  NTSTATUS FinalCpuStatusReadStatus;
  ULONG FinalCpuStatus;
  ULONG MailboxSnapshotFlags;
  ULONG InboxControlBeforeInit;
  ULONG InboxControlAfterInit;
  ULONG InboxControlAtFailure;
  ULONG OutboxControlAtFailure;
} APPLE_AGX_RTKIT_QUALIFICATION_RESULT;
#endif

typedef struct _APPLE_AGX_ADAPTER {
  PDEVICE_OBJECT PhysicalDeviceObject;
  APPLE_AGX_STATE State;
  APPLE_AGX_SCHEDULER Scheduler;
  APPLE_AGX_SUBMISSION_QUEUE SubmissionQueue;
  APPLE_AGX_BACKEND_RUNTIME BackendRuntime;
  APPLE_AGX_BACKEND_IO BackendIo;
  APPLE_AGX_BACKEND_IO BackendPlatformIo;
  APPLE_AGX_PLATFORM_PROVIDER BackendPlatformProvider;
  APPLE_AGX_PLATFORM_PROVIDER_CONFIG BackendPlatformProviderConfig;
  APPLE_AGX_BACKEND_MEMORY_BRIDGE BackendMemory;
  APPLE_AGX_WINDOWS_PLATFORM_OWNER PlatformOwner;
  ULONGLONG PlatformOwnerGeneration;
  BOOLEAN BackendRuntimeStarted;
  BOOLEAN BackendPlatformProviderConfigReady;
  APPLE_AGX_SUBMISSION_ENTRY *SubmissionEntries;
  ULONG SubmissionEntryCount;
  PIO_WORKITEM SubmissionWorkItem;
  KEVENT SubmissionWorkerIdle;
  LONG SubmissionWorkerScheduled;
  BOOLEAN SubmissionWorkerStopping;
  LONG ResetRequested;
  LONG AscIrqEnabled;
  LONG DpcIngressEnabled;
  LONG AscWakeDpcPending;
  LONG AscPassivePollPending;
  LONG DxgkNotifyDpcPending;
  APPLE_AGX_COMPLETION_TRANSACTION CompletionTransaction;
  KSPIN_LOCK SchedulerLock;
  FAST_MUTEX RecoveryMutex;
  BOOLEAN RecoveryMutexInitialized;
  BOOLEAN AdapterResetPending;
  APPLE_AGX_RECOVERY_TRANSACTION Recovery;
  DXGKRNL_INTERFACE DxgkInterface;
  BOOLEAN DxgkInterfaceValid;
  APPLE_AGX_VIDMM_MEMORY_STATE VidMmMemory;
  APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR GdiMemoryAllocator;
  APPLE_AGX_MEMORY_IO GdiMemoryIo;
  APPLE_AGX_GDI_MEMORY_POOL GdiMemoryPool;
  APPLE_AGX_RENDER_TEMPLATE_ROOTS RenderTemplateRoots;
  BOOLEAN RenderTemplateReady;
  APPLE_AGX_SOFTWARE_APERTURE SoftwareAperture;
  APPLE_AGX_SOFTWARE_APERTURE_ENTRY *SoftwareApertureEntries;
  FAST_MUTEX PagingMutex;
  BOOLEAN PagingMutexInitialized;
  APPLE_AGX_RESIDENCY_CONTEXT RenderResidency;
  APPLE_AGX_MEMORY_OBJECT *RenderUatMemoryObjects;
  APPLE_AGX_UAT_PAGE *RenderUatPages;
  APPLE_AGX_UAT_MAPPING *RenderUatMappings;
  /*
   * False until QuerySegment, aperture paging and Apple UAT publication form
   * one tested memory-residency contract.  Allocation metadata may be built
   * before then, but must not be admitted to VidMm.
   */
  BOOLEAN GdiMemoryReady;
  APPLE_AGX_MAPPING_STATE MappingState;
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  LONG OneShotContextClaimed;
  LONG OneShotPhase;
  APPLE_AGX_CONTEXT *OneShotContext;
  ULONG OneShotFence;
  ULONG OneShotNodeOrdinal;
  ULONG OneShotEngineOrdinal;
  LONG OneShotDiagnosticMismatch;
#endif

} APPLE_AGX_ADAPTER;

/*
 * Defining APPLE_AGX_WINDOWS_PRODUCTION_BACKEND without a real provider is an
 * intentional link failure.  Windows must not admit a render adapter backed
 * by placeholder firmware, queue, context, or completion callbacks.
 */
#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AppleAgxWindowsBackendConfigurePlatformProvider(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _In_ const APPLE_AGX_PLATFORM_PROVIDER_CONFIG *Config);
NTSTATUS AppleAgxWindowsBackendPopulatePlatformIo(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _Inout_ APPLE_AGX_BACKEND_IO *Io);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AppleAgxWindowsBackendReleasePlatformIo(
    _Inout_ APPLE_AGX_ADAPTER *Adapter);
#endif
NTSTATUS AppleAgxWindowsBackendMemorySyncInitialize(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _Out_ APPLE_AGX_BACKEND_MEMORY_SYNC_IO *Io);
VOID AppleAgxScheduleSubmissionWorkerForFirmwareWake(
    _Inout_ APPLE_AGX_ADAPTER *Adapter);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AppleAgxWindowsBackendStart(_Inout_ APPLE_AGX_ADAPTER *Adapter);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AppleAgxWindowsBackendStop(_Inout_ APPLE_AGX_ADAPTER *Adapter);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AppleAgxCloseAscIrqIngress(_Inout_ APPLE_AGX_ADAPTER *Adapter);
_IRQL_requires_(PASSIVE_LEVEL)
VOID AppleAgxOpenAscIrqIngress(_Inout_ APPLE_AGX_ADAPTER *Adapter);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AppleAgxWindowsPlatformOwnerPrepareRestart(
    _Inout_ APPLE_AGX_ADAPTER *Adapter);

struct _APPLE_AGX_DEVICE {
  ULONG Magic;
  APPLE_AGX_ADAPTER *Adapter;
  HANDLE RuntimeDevice;
  DXGK_CREATEDEVICEFLAGS Flags;
  ULONG ContextCount;
  LONG AllocationCount;
};

typedef enum _APPLE_AGX_ADD_STAGE {
  AppleAgxAddEntered = 1,
  AppleAgxAddReturned,
} APPLE_AGX_ADD_STAGE;

typedef enum _APPLE_AGX_START_STAGE {
  AppleAgxStartEntered = 1,
  AppleAgxStartDeviceInformation,
  AppleAgxStartResourcesValidated,
  AppleAgxStartStateValidated,
  AppleAgxStartBrokerAddress,
  AppleAgxStartBrokerTransaction,
  AppleAgxStartPowerAcquired,
  AppleAgxStartPowerReleased,
  AppleAgxStartAdmitted,
  AppleAgxStartFailClosed,
} APPLE_AGX_START_STAGE;

#if defined(APPLE_AGX_G2_MMIO_QUALIFICATION) ||                               \
    defined(APPLE_AGX_G2_POWERED_STATUS_QUALIFICATION)
typedef enum _APPLE_AGX_MMIO_STAGE {
  AppleAgxMmioMapped = 1,
  AppleAgxMmioSubviewValidated,
  AppleAgxMmioUnmapped,
} APPLE_AGX_MMIO_STAGE;
#endif

DXGKDDI_ADD_DEVICE AppleAgxDdiAddDevice;
DXGKDDI_START_DEVICE AppleAgxDdiStartDevice;
DXGKDDI_STOP_DEVICE AppleAgxDdiStopDevice;
DXGKDDI_REMOVE_DEVICE AppleAgxDdiRemoveDevice;
DXGKDDI_DISPATCH_IO_REQUEST AppleAgxDdiDispatchIoRequest;
DXGKDDI_INTERRUPT_ROUTINE AppleAgxDdiInterruptRoutine;
DXGKDDI_DPC_ROUTINE AppleAgxDdiDpcRoutine;
DXGKDDI_QUERY_CHILD_RELATIONS AppleAgxDdiQueryChildRelations;
DXGKDDI_QUERY_CHILD_STATUS AppleAgxDdiQueryChildStatus;
DXGKDDI_QUERY_DEVICE_DESCRIPTOR AppleAgxDdiQueryDeviceDescriptor;
DXGKDDI_SET_POWER_STATE AppleAgxDdiSetPowerState;
DXGKDDI_RESET_DEVICE AppleAgxDdiResetDevice;
DXGKDDI_UNLOAD AppleAgxDdiUnload;
DXGKDDI_QUERYADAPTERINFO AppleAgxDdiQueryAdapterInfo;
NTSTATUS AppleAgxDdiQuerySegment4(
    _In_ APPLE_AGX_ADAPTER *Adapter,
    _In_ const DXGKARG_QUERYADAPTERINFO *QueryAdapterInfo);
NTSTATUS AppleAgxWindowsGdiMemoryPoolCreate(
    _Inout_ APPLE_AGX_ADAPTER *Adapter, _In_ SIZE_T Bytes);
NTSTATUS AppleAgxWindowsGdiMemoryPoolDestroy(
    _Inout_ APPLE_AGX_ADAPTER *Adapter);
NTSTATUS AppleAgxSubmitPagingCommand(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _In_ const DXGKARG_SUBMITCOMMAND *SubmitCommand);
BOOLEAN AppleAgxCompleteSubmission(
    _Inout_ APPLE_AGX_ADAPTER *Adapter, _In_ UINT SubmissionFenceId,
    _In_ UINT NodeOrdinal, _In_ UINT EngineOrdinal);
BOOLEAN AppleAgxPrepareSubmissionCompletion(
    _Inout_ APPLE_AGX_ADAPTER *Adapter, _In_ UINT SubmissionFenceId,
    _In_ UINT NodeOrdinal, _In_ UINT EngineOrdinal);
BOOLEAN AppleAgxBackendCompleteWindows(
    _In_ void *Context, _In_ APPLE_AGX_U32 SubmissionFence,
    _In_ APPLE_AGX_U32 NodeOrdinal, _In_ APPLE_AGX_U32 EngineOrdinal,
    _In_ APPLE_AGX_BACKEND_COMPLETION_STATUS Status);
BOOLEAN AppleAgxBackendRetireWindows(
    _In_ void *Context, _In_ APPLE_AGX_U32 SubmissionFence,
    _In_ APPLE_AGX_U32 NodeOrdinal, _In_ APPLE_AGX_U32 EngineOrdinal);
NTSTATUS AppleAgxSubmissionResourcesInitialize(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _In_ ULONG RequiredDmaQueueEntry);
VOID AppleAgxSubmissionResourcesDestroy(
    _Inout_ APPLE_AGX_ADAPTER *Adapter);
_IRQL_requires_(PASSIVE_LEVEL)
VOID AppleAgxSubmissionAdmissionStop(
    _Inout_ APPLE_AGX_ADAPTER *Adapter);
NTSTATUS AppleAgxQueueSubmission(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _In_ const APPLE_AGX_SUBMISSION *Submission,
    _In_opt_ APPLE_AGX_CONTEXT *Context,
    _In_opt_ const VOID *PrivateData, _In_ ULONG PrivateDataBytes,
    _In_ ULONG PrivateDataStart, _In_ ULONG PrivateDataEnd,
    _In_ ULONG DmaSubmissionStart, _In_ ULONG DmaSubmissionEnd);
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
BOOLEAN AppleAgxOneShotTokenValid(
    _In_reads_bytes_opt_(TokenBytes) const VOID *Token, _In_ UINT TokenBytes,
    _In_ UINT NodeOrdinal, _In_ UINT EngineAffinity);
BOOLEAN AppleAgxOneShotRenderValid(
    _In_ const APPLE_AGX_CONTEXT *Context,
    _In_ const DXGKARG_RENDER *Render);
VOID AppleAgxOneShotRecordAcceptedFence(
    _Inout_ APPLE_AGX_ADAPTER *Adapter, _In_ APPLE_AGX_CONTEXT *Context,
    _In_ const APPLE_AGX_SUBMISSION *Submission);
VOID AppleAgxOneShotRecordCompletedFence(
    _Inout_ APPLE_AGX_ADAPTER *Adapter, _In_ ULONG Fence,
    _In_ ULONG NodeOrdinal, _In_ ULONG EngineOrdinal);
VOID AppleAgxOneShotRecordQuiescedRetirement(
    _Inout_ APPLE_AGX_ADAPTER *Adapter, _In_ ULONG Fence,
    _In_ ULONG NodeOrdinal, _In_ ULONG EngineOrdinal);
#endif
NTSTATUS AppleAgxExecutePagingSubmission(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _In_ const APPLE_AGX_SUBMISSION_ENTRY *Entry);
BOOLEAN AppleAgxGdiAllocationDescriptionValid(
    _In_ const APPLE_AGX_GDI_ALLOCATION_PRIVATE *Description);

/*
 * A full WDDM miniport must publish the render-only callback contract before
 * dxgkrnl will start the adapter.  These entry points intentionally remain
 * fail-closed: they validate no hardware, create no GPU objects, touch no
 * registers, and return STATUS_NOT_SUPPORTED until their individual contracts
 * are implemented and qualified.
 */
DXGKDDI_NOTIFY_ACPI_EVENT AppleAgxDdiNotifyAcpiEvent;
DXGKDDI_QUERY_INTERFACE AppleAgxDdiQueryInterface;
VOID AppleAgxDdiControlEtwLogging(_In_ BOOLEAN Enable, _In_ ULONG Flags,
                                  _In_ UCHAR Level);
DXGKDDI_CREATEDEVICE AppleAgxDdiCreateDevice;
DXGKDDI_DESTROYDEVICE AppleAgxDdiDestroyDevice;
DXGKDDI_CREATEALLOCATION AppleAgxDdiCreateAllocation;
DXGKDDI_DESTROYALLOCATION AppleAgxDdiDestroyAllocation;
DXGKDDI_DESCRIBEALLOCATION AppleAgxDdiDescribeAllocation;
DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA
AppleAgxDdiGetStandardAllocationDriverData;
DXGKDDI_OPENALLOCATIONINFO AppleAgxDdiOpenAllocation;
DXGKDDI_CLOSEALLOCATION AppleAgxDdiCloseAllocation;
DXGKDDI_PATCH AppleAgxDdiPatch;
DXGKDDI_SUBMITCOMMAND AppleAgxDdiSubmitCommand;
DXGKDDI_BUILDPAGINGBUFFER AppleAgxDdiBuildPagingBuffer;
DXGKDDI_PREEMPTCOMMAND AppleAgxDdiPreemptCommand;
DXGKDDI_RENDER AppleAgxDdiRender;
DXGKDDI_PRESENT AppleAgxDdiPresent;
DXGKDDI_RESETFROMTIMEOUT AppleAgxDdiResetFromTimeout;
DXGKDDI_RESTARTFROMTIMEOUT AppleAgxDdiRestartFromTimeout;
DXGKDDI_ESCAPE AppleAgxDdiEscape;
DXGKDDI_COLLECTDBGINFO AppleAgxDdiCollectDbgInfo;
DXGKDDI_QUERYCURRENTFENCE AppleAgxDdiQueryCurrentFence;
DXGKDDI_CONTROLINTERRUPT AppleAgxDdiControlInterrupt;
DXGKDDI_CREATECONTEXT AppleAgxDdiCreateContext;
DXGKDDI_DESTROYCONTEXT AppleAgxDdiDestroyContext;
DXGKDDI_RENDERKM AppleAgxDdiRenderKm;
DXGKDDI_QUERYDEPENDENTENGINEGROUP AppleAgxDdiQueryDependentEngineGroup;
DXGKDDI_QUERYENGINESTATUS AppleAgxDdiQueryEngineStatus;
DXGKDDI_RESETENGINE AppleAgxDdiResetEngine;
DXGKDDI_CANCELCOMMAND AppleAgxDdiCancelCommand;
DXGKDDISETPOWERCOMPONENTFSTATE AppleAgxDdiSetPowerComponentFState;
DXGKDDIPOWERRUNTIMECONTROLREQUEST AppleAgxDdiPowerRuntimeControlRequest;
DXGKDDI_GETNODEMETADATA AppleAgxDdiGetNodeMetadata;
DXGKDDI_SUBMITCOMMANDVIRTUAL AppleAgxDdiSubmitCommandVirtual;
DXGKDDI_CREATEPROCESS AppleAgxDdiCreateProcess;
DXGKDDI_DESTROYPROCESS AppleAgxDdiDestroyProcess;
DXGKDDI_CALIBRATEGPUCLOCK AppleAgxDdiCalibrateGpuClock;
DXGKDDI_SETSTABLEPOWERSTATE AppleAgxDdiSetStablePowerState;

NTSTATUS
AppleAgxValidateTranslatedResources(_In_ PCM_RESOURCE_LIST TranslatedResources);
NTSTATUS
AppleAgxGetPowerBrokerAddress(_In_ PCM_RESOURCE_LIST TranslatedResources,
                              _Out_ PPHYSICAL_ADDRESS PowerBrokerAddress);
NTSTATUS
AppleAgxGetGpuRegionAddress(_In_ PCM_RESOURCE_LIST TranslatedResources,
                            _Out_ PPHYSICAL_ADDRESS GpuRegionAddress);
NTSTATUS
AppleAgxGetHandoffRegionAddress(_In_ PCM_RESOURCE_LIST TranslatedResources,
                                _Out_ PPHYSICAL_ADDRESS HandoffRegionAddress);
NTSTATUS AppleAgxQualifyPowerBroker(_In_ PDXGKRNL_INTERFACE DxgkInterface,
                                    _In_ PHYSICAL_ADDRESS PowerBrokerAddress);
NTSTATUS AppleAgxWindowsMemoryInitialize(
    _In_ PDXGKRNL_INTERFACE DxgkInterface,
    _Out_ APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator,
    _Out_ APPLE_AGX_MEMORY_IO *Io);
BOOLEAN AppleAgxWindowsMemoryObjectIsNonCached(
    _In_ const APPLE_AGX_MEMORY_OBJECT *Object);
NTSTATUS AppleAgxWindowsBindTranslationScratch(
    _Inout_ APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator,
    _In_ PVOID AllocationHandle);
VOID AppleAgxWindowsUnbindTranslationScratch(
    _Inout_ APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator,
    _In_ PVOID AllocationHandle);
NTSTATUS AppleAgxWindowsTranslateAdlPages(
    _Inout_ APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator,
    _In_ const DXGK_ADL *Adl, _In_ SIZE_T AdlOffset,
    _In_ SIZE_T PageCount,
    _Out_writes_(PageCount) ULONGLONG *PhysicalPages);
NTSTATUS AppleAgxWindowsTranslateMdlPages(
    _Inout_ APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator,
    _In_ PMDL Mdl, _In_ SIZE_T MdlOffset, _In_ SIZE_T PageCount,
    _Out_writes_(PageCount) ULONGLONG *PhysicalPages);
NTSTATUS AppleAgxWindowsPagingInitialize(_Inout_ APPLE_AGX_ADAPTER *Adapter);
NTSTATUS AppleAgxWindowsPagingDestroy(_Inout_ APPLE_AGX_ADAPTER *Adapter);
NTSTATUS AppleAgxWindowsUatPublicationInitialize(
    _In_ PDXGKRNL_INTERFACE DxgkInterface,
    _Out_ APPLE_AGX_WINDOWS_UAT_PUBLICATION *Publication,
    _Out_ APPLE_AGX_UAT_PUBLICATION_IO *Io);
NTSTATUS AppleAgxWindowsPlatformTransportInitialize(
    _In_ const APPLE_AGX_CHANNEL_MEMORY_OWNER *Channels,
    _In_ const APPLE_AGX_RENDER_SHARED_MEMORY_OWNER *Render,
    _In_ const APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT_OPS *HardwareOps,
    _Out_ APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT *Transport,
    _Out_ APPLE_AGX_PLATFORM_TRANSPORT_IO *Io);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AppleAgxWindowsPlatformOwnerInitialize(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _In_ const APPLE_AGX_WINDOWS_PLATFORM_OWNER_CONFIG *Config);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AppleAgxWindowsPlatformOwnerDestroy(
    _Inout_ APPLE_AGX_ADAPTER *Adapter);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AppleAgxWindowsBuildPlatformOwnerConfig(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _In_ PCM_RESOURCE_LIST TranslatedResources,
    _Out_ APPLE_AGX_WINDOWS_PLATFORM_OWNER_CONFIG *Config);
NTSTATUS AppleAgxReadConfigSnapshot(
    _In_ PDXGKRNL_INTERFACE DxgkInterface,
    _In_ PHYSICAL_ADDRESS PowerBrokerAddress,
    _Out_ APPLE_AGX_CONFIG_SNAPSHOT *Snapshot);
#ifdef APPLE_AGX_G2_UAT_SNAPSHOT_QUALIFICATION
NTSTATUS AppleAgxWindowsInspectUatRoots(
    _In_ PDXGKRNL_INTERFACE DxgkInterface,
    _In_ PHYSICAL_ADDRESS GpuRegionAddress,
    _In_ const APPLE_AGX_CONFIG_SNAPSHOT *Snapshot,
    _Out_ APPLE_AGX_UAT_ROOT_SNAPSHOT *Roots);
void AppleAgxRecordUatRootSnapshot(
    _In_ PDEVICE_OBJECT DeviceObject, _In_ NTSTATUS ConfigStatus,
    _In_ NTSTATUS SnapshotStatus,
    _In_opt_ const APPLE_AGX_UAT_ROOT_SNAPSHOT *Roots);
#endif
#ifdef APPLE_AGX_G2_RTKIT_QUALIFICATION
NTSTATUS AppleAgxQualifyRtkitReadyStop(
    _In_reads_bytes_(AscLength) volatile UCHAR *AscBase, _In_ ULONG AscLength,
    _Out_ APPLE_AGX_RTKIT_QUALIFICATION_RESULT *Result);
void AppleAgxRecordRtkitQualification(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ const APPLE_AGX_RTKIT_QUALIFICATION_RESULT *Result);
#endif
NTSTATUS
AppleAgxQualifyMmioMapping(_In_ PDXGKRNL_INTERFACE DxgkInterface,
                           _Out_ APPLE_AGX_MAPPING_STATE *MappingState);
NTSTATUS
AppleAgxReleaseMmioMapping(_In_ PDXGKRNL_INTERFACE DxgkInterface,
                           _Inout_ APPLE_AGX_MAPPING_STATE *MappingState);
#if defined(APPLE_AGX_G2_MMIO_QUALIFICATION) ||                               \
    defined(APPLE_AGX_G2_POWERED_STATUS_QUALIFICATION)
void AppleAgxRecordMmioQualification(
    _In_ PDEVICE_OBJECT DeviceObject, _In_ APPLE_AGX_MMIO_STAGE Stage,
    _In_ NTSTATUS Status, _In_opt_ const APPLE_AGX_MAPPING_STATE *MappingState);
#endif
void AppleAgxLogStartStage(_In_opt_ PDEVICE_OBJECT DeviceObject,
                           _In_ APPLE_AGX_START_STAGE Stage,
                           _In_ NTSTATUS Status);
void AppleAgxRecordDriverEntryBoundary(_In_ PUNICODE_STRING RegistryPath,
                                       _In_ ULONG Stage, _In_ NTSTATUS Status);
void AppleAgxRecordAddDeviceBoundary(_In_ PDEVICE_OBJECT DeviceObject,
                                     _In_ APPLE_AGX_ADD_STAGE Stage,
                                     _In_ NTSTATUS Status);
void AppleAgxRecordStartDeviceBoundary(_In_ PDEVICE_OBJECT DeviceObject,
                                       _In_ APPLE_AGX_START_STAGE Stage,
                                       _In_ NTSTATUS Status);
void AppleAgxRecordQueryAdapterInfoBoundary(
    _In_ PDEVICE_OBJECT DeviceObject, _In_ DXGK_QUERYADAPTERINFOTYPE Type,
    _In_ ULONG OutputDataSize, _In_ NTSTATUS Status);
void AppleAgxRecordFailClosedAdapterBoundary(_In_ HANDLE Adapter,
                                              _In_ ULONG CallbackId,
                                              _In_ NTSTATUS Status);
void AppleAgxRecordTranslatedResources(_In_ PDEVICE_OBJECT DeviceObject,
                                       _In_opt_ PCM_RESOURCE_LIST
                                           TranslatedResources);

NTSTATUS AppleAgxFirmwareTransportInitialize(
    _In_reads_bytes_(AscLength) volatile UCHAR *AscBase, _In_ ULONG AscLength,
    _Out_ APPLE_AGX_WINDOWS_ASC_TRANSPORT *Transport,
    _Out_ APPLE_AGX_ASC_IO *Io);
NTSTATUS
AppleAgxQualifyAscCpuStatus(_In_reads_bytes_(AscLength) volatile UCHAR *AscBase,
                            _In_ ULONG AscLength, _Out_ PULONG CpuStatus);
void AppleAgxRecordAscCpuStatus(_In_ PDEVICE_OBJECT DeviceObject,
                                _In_ NTSTATUS Status, _In_ ULONG CpuStatus);

NTSTATUS AppleAgxPowerSessionBegin(
    _In_ PDXGKRNL_INTERFACE DxgkInterface,
    _In_ PHYSICAL_ADDRESS PowerBrokerAddress,
    _Out_ APPLE_AGX_POWER_SESSION *Session);
NTSTATUS AppleAgxPowerSessionEnd(_In_ PDXGKRNL_INTERFACE DxgkInterface,
                                 _Inout_ APPLE_AGX_POWER_SESSION *Session);
void AppleAgxRecordPowerSession(_In_ PDEVICE_OBJECT DeviceObject,
                                _In_ APPLE_AGX_POWER_RECEIPT Receipt,
                                _In_ NTSTATUS Status);

#endif /* APPLE_AGX_DRIVER_H */
