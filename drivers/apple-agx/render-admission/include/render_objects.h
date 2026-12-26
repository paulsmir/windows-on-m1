#ifndef APPLE_AGX_RENDER_OBJECTS_H
#define APPLE_AGX_RENDER_OBJECTS_H

#define ADMISSION_OBJECT_ADAPTER_MAGIC 0x414f4152u /* "RAOA" */
#define ADMISSION_OBJECT_DEVICE_MAGIC 0x444f4152u  /* "RAOD" */
#define ADMISSION_OBJECT_CONTEXT_MAGIC 0x434f4152u /* "RAOC" */

/* No quota on live devices: every process that draws holds one or more, the
 * desktop decides how many, and nonpaged pool bounds them. A quota of 64
 * refused Portal 2 and Counter-Strike on 2026-12-24 (OBS-GAMES). The count
 * only stops at the end of its range. */
#define ADMISSION_OBJECT_DEVICE_COUNT_END 0xffffffffu
#define ADMISSION_OBJECT_MAX_CONTEXTS_PER_DEVICE 64u

#define ADMISSION_DEVICE_SYSTEM (1u << 0)
#define ADMISSION_DEVICE_GDI (1u << 1)
#define ADMISSION_DEVICE_VALID_FLAGS                                 \
  (ADMISSION_DEVICE_SYSTEM | ADMISSION_DEVICE_GDI)

#define ADMISSION_CONTEXT_SYSTEM (1u << 0)
#define ADMISSION_CONTEXT_GDI (1u << 1)
#define ADMISSION_CONTEXT_VIRTUAL_ADDRESSING (1u << 2)
#define ADMISSION_CONTEXT_TEST (1u << 5)
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
#define ADMISSION_CONTEXT_VALID_FLAGS                                \
  (ADMISSION_CONTEXT_SYSTEM | ADMISSION_CONTEXT_GDI |                \
   ADMISSION_CONTEXT_VIRTUAL_ADDRESSING | ADMISSION_CONTEXT_TEST)
#else
#define ADMISSION_CONTEXT_VALID_FLAGS                                \
  (ADMISSION_CONTEXT_SYSTEM | ADMISSION_CONTEXT_GDI)
#endif

/* Wom1DeviceGate: what DxgkDdiCreateDevice answered and why. */
#define ADMISSION_DEVICE_GATE_ADMITTED 0u
#define ADMISSION_DEVICE_GATE_ARGUMENTS 1u
#define ADMISSION_DEVICE_GATE_NOT_STARTED 2u
#define ADMISSION_DEVICE_GATE_FLAGS 3u
#define ADMISSION_DEVICE_GATE_RUNTIME_HANDLE 4u
#define ADMISSION_DEVICE_GATE_POOL 5u
#define ADMISSION_DEVICE_GATE_OBJECTS 6u
#define ADMISSION_DEVICE_GATE_PROCESS 7u

typedef struct _ADMISSION_OBJECT_ADAPTER {
  unsigned int Magic;
  unsigned int Started;
  /* Create/DestroyDevice are Level Zero DDIs: threads of different processes
   * change these at the same time, so only objects.c changes them, atomically.
   * DeviceCount == DevicesCreated - DevicesDestroyed (mod 2^32). */
  volatile unsigned int DeviceCount;
  unsigned int PagingNode;
  volatile unsigned int DevicePeak;
  volatile unsigned int DevicesCreated;
  volatile unsigned int DevicesDestroyed;
} ADMISSION_OBJECT_ADAPTER;

typedef struct _ADMISSION_OBJECT_DEVICE {
  unsigned int Magic;
  unsigned int Flags;
  ADMISSION_OBJECT_ADAPTER *Adapter;
  void *RuntimeHandle;
  unsigned int ContextCount;
  unsigned int AllocationCount;
} ADMISSION_OBJECT_DEVICE;

typedef struct _ADMISSION_OBJECT_CONTEXT {
  unsigned int Magic;
  unsigned int Flags;
  ADMISSION_OBJECT_DEVICE *Device;
  void *RuntimeHandle;
  unsigned int NodeOrdinal;
  unsigned int EngineAffinity;
  unsigned int FenceOutstanding;
} ADMISSION_OBJECT_CONTEXT;

void AdmissionObjectsInitializeAdapter(ADMISSION_OBJECT_ADAPTER *Adapter);
int AdmissionObjectsStartAdapter(ADMISSION_OBJECT_ADAPTER *Adapter);
int AdmissionObjectsStopAdapter(ADMISSION_OBJECT_ADAPTER *Adapter);
int AdmissionObjectsCreateDevice(ADMISSION_OBJECT_ADAPTER *Adapter,
                                 void *RuntimeHandle, unsigned int Flags,
                                 ADMISSION_OBJECT_DEVICE *Device);
int AdmissionObjectsDestroyDevice(ADMISSION_OBJECT_DEVICE *Device);
int AdmissionObjectsCreateContext(ADMISSION_OBJECT_DEVICE *Device,
                                  void *RuntimeHandle,
                                  unsigned int NodeOrdinal,
                                  unsigned int EngineAffinity,
                                  unsigned int Flags,
                                  ADMISSION_OBJECT_CONTEXT *Context);
int AdmissionObjectsDestroyContext(ADMISSION_OBJECT_CONTEXT *Context);
/* B23 (D1a): under G3 every user context runs in its process graph, so it
 * must use VirtualAddressing. Only the system (paging) and GDI contexts
 * that dxgkrnl itself creates may come without it. Returns 1 if admitted. */
int AdmissionObjectsG3ContextAllowed(unsigned int Flags);

#endif /* APPLE_AGX_RENDER_OBJECTS_H */
