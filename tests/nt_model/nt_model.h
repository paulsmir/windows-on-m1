/* SPDX-License-Identifier: MIT */
/*
 * The few kernel calls that own_port.c uses, for tests on the host.  Written
 * from the public documentation.  One thread runs at a time: the driver's
 * worker gets its turn from the test and gives it back when it waits, so every
 * run is the same.  Broken rules (IRQL, locks, leaks) abort.
 */
#ifndef NT_MODEL_H
#define NT_MODEL_H

#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void VOID, *PVOID, *HANDLE;
typedef unsigned char UCHAR, *PUCHAR, BOOLEAN, KIRQL;
typedef char CHAR;
typedef uint32_t ULONG, *PULONG;
typedef int32_t LONG, NTSTATUS;
typedef uint64_t ULONG64;
typedef int64_t LONGLONG;
typedef size_t SIZE_T;
typedef struct { uint16_t Length; } UNICODE_STRING;
typedef const char *PCUNICODE_STRING;
typedef union { LONGLONG QuadPart; } LARGE_INTEGER, PHYSICAL_ADDRESS, *PLARGE_INTEGER;
#define TRUE 1
#define FALSE 0
#define MAXLONGLONG INT64_MAX
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define NT_SUCCESS(s) ((s) >= 0)
#define NT_ASSERT(x) NtCheck(x)
#define _In_
#define _Out_
#define _Inout_
#define _In_opt_
#define __dsb(x) ((void)0)
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define RtlCopyMemory memcpy
#define RtlEqualMemory(a, b, n) (memcmp((a), (b), (n)) == 0)

#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_FAIL(n) ((NTSTATUS)(0xc0000000u + (n)))
#define STATUS_BUFFER_TOO_SMALL STATUS_FAIL(1)
#define STATUS_INSUFFICIENT_RESOURCES STATUS_FAIL(2)
#define STATUS_DEVICE_CONFIGURATION_ERROR STATUS_FAIL(3)
#define STATUS_DEVICE_HARDWARE_ERROR STATUS_FAIL(4)
#define STATUS_INVALID_DEVICE_STATE STATUS_FAIL(5)
#define STATUS_POSSIBLE_DEADLOCK STATUS_FAIL(6)
#define STATUS_NOT_SUPPORTED STATUS_FAIL(7)
#define STATUS_SHARING_VIOLATION STATUS_FAIL(8)
#define STATUS_DEVICE_NOT_READY STATUS_FAIL(9)
#define STATUS_REQUEST_NOT_ACCEPTED STATUS_FAIL(10)

static inline void NtCheckAt(bool ok, const char *file, int line, const char *text) {
  if (!ok) {
    fprintf(stderr, "%s:%d: %s\n", file, line, text);
    abort();
  }
}
#define NtCheck(x) NtCheckAt(!!(x), __FILE__, __LINE__, #x)

/* The test supplies these. */
static uint64_t NtClock(void); /* microseconds */
static void NtAdvance(uint64_t microseconds, bool passive);
static uint32_t NtRead(uintptr_t address);
static void NtWrite(uintptr_t address, uint32_t value);
static void *NtMap(uint64_t base, uint64_t size);
static void NtUnmap(void *address, uint64_t size);

static struct {
  KIRQL Irql;
  uint32_t Mutexes, Locks, WaitLocks;
  int32_t Allocated, Contiguous, References;
  uint32_t Calls, FailAt; /* the call that fails */
} Nt;

static bool NtFails(void) { return ++Nt.Calls == Nt.FailAt; }

/* ---- memory ---- */
#define POOL_FLAG_NON_PAGED 0
static PVOID ExAllocatePool2(int flags, SIZE_T size, ULONG tag) {
  (void)flags, (void)tag;
  NtCheck(Nt.Irql <= 2 && size);
  if (NtFails())
    return NULL;
  Nt.Allocated++;
  return calloc(1, size);
}
static void ExFreePool(PVOID p) {
  NtCheck(p && Nt.Irql <= 2);
  Nt.Allocated--;
  free(p);
}
#define ExFreePoolWithTag(p, tag) ExFreePool(p)
#define PAGE_READWRITE 1
#define PAGE_NOCACHE 2
#define PAGE_WRITECOMBINE 4
#define MM_ANY_NODE_OK 0
static struct NT_RUN { uint8_t *Cpu; uint64_t Physical; SIZE_T Size; } NtRun[128];
static uint64_t NtNextPhysical = 0x900001000ull;
static PVOID MmAllocateContiguousNodeMemory(SIZE_T size, PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high,
                                            PHYSICAL_ADDRESS boundary, int protect, int node) {
  (void)low, (void)high, (void)boundary, (void)node;
  NtCheck(Nt.Irql == 0 && protect == (PAGE_READWRITE | PAGE_WRITECOMBINE));
  if (NtFails())
    return NULL;
  for (int i = 0; i < 128; i++)
    if (!NtRun[i].Cpu) {
      NtRun[i] = (struct NT_RUN){aligned_alloc(0x1000, size), NtNextPhysical, size};
      memset(NtRun[i].Cpu, 0xa5, size);
      NtNextPhysical += size + 0x1000;
      Nt.Contiguous++;
      return NtRun[i].Cpu;
    }
  abort();
}
static void MmFreeContiguousMemory(PVOID p) {
  for (int i = 0; i < 128; i++)
    if (NtRun[i].Cpu == p) {
      free(p);
      NtRun[i].Cpu = NULL;
      Nt.Contiguous--;
      return;
    }
  abort();
}
static PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID p) {
  PHYSICAL_ADDRESS a = {0};
  for (int i = 0; i < 128; i++)
    if (NtRun[i].Cpu == p)
      a.QuadPart = (LONGLONG)NtRun[i].Physical;
  return a;
}
static uint8_t *NtPhysical(uint64_t physical) {
  for (int i = 0; i < 128; i++)
    if (NtRun[i].Cpu && physical - NtRun[i].Physical < NtRun[i].Size)
      return NtRun[i].Cpu + (physical - NtRun[i].Physical);
  return NULL;
}
static PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS base, SIZE_T size, int protect) {
  NtCheck(Nt.Irql == 0 && protect == (PAGE_READWRITE | PAGE_NOCACHE));
  return NtFails() ? NULL : NtMap((uint64_t)base.QuadPart, size);
}
#define MmUnmapIoSpace(p, n) NtUnmap((p), (n))
typedef struct { LARGE_INTEGER BaseAddress, NumberOfBytes; } PHYSICAL_MEMORY_RANGE,
    *PPHYSICAL_MEMORY_RANGE;
static PHYSICAL_MEMORY_RANGE NtMemory[4];
static PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void) {
  PPHYSICAL_MEMORY_RANGE copy = ExAllocatePool2(0, sizeof(NtMemory), 0);
  if (copy)
    memcpy(copy, NtMemory, sizeof(NtMemory));
  return copy;
}

/* ---- registers, time ---- */
#define READ_REGISTER_ULONG(p) NtRead((uintptr_t)(p))
#define WRITE_REGISTER_ULONG(p, v) NtWrite((uintptr_t)(p), (v))
#define KernelMode 0
#define Executive 0
#define KeGetCurrentIrql() (Nt.Irql)
#define PASSIVE_LEVEL 0
#define APC_LEVEL 1
static uint64_t KeQueryInterruptTimePrecise(ULONG64 *counter) {
  *counter = 0;
  return NtClock() * 10;
}
static void KeStallExecutionProcessor(ULONG us) {
  NtCheck(us <= 50);
  NtAdvance(us, false);
}
static NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, PLARGE_INTEGER time) {
  (void)mode, (void)alertable;
  NtCheck(Nt.Irql <= APC_LEVEL && time->QuadPart < 0);
  NtAdvance((uint64_t)-time->QuadPart / 10, Nt.Irql == 0 && Nt.WaitLocks == 0);
  return 0;
}

/* ---- locks ---- */
typedef struct { bool Held; } KSPIN_LOCK, FAST_MUTEX;
typedef struct NT_WAITLOCK { bool Held; } *WDFWAITLOCK;
static void KeInitializeSpinLock(KSPIN_LOCK *l) { l->Held = false; }
static void KeRaiseIrql(KIRQL irql, KIRQL *old) {
  NtCheck(irql >= Nt.Irql);
  *old = Nt.Irql;
  Nt.Irql = irql;
}
static void KeLowerIrql(KIRQL irql) {
  NtCheck(irql <= Nt.Irql && Nt.Locks == 0);
  Nt.Irql = irql;
}
static void KeAcquireSpinLockAtDpcLevel(KSPIN_LOCK *l) {
  NtCheck(Nt.Irql >= 2 && !l->Held);
  l->Held = true;
  Nt.Locks++;
}
static void KeReleaseSpinLockFromDpcLevel(KSPIN_LOCK *l) {
  NtCheck(l->Held);
  l->Held = false;
  Nt.Locks--;
}
static void ExInitializeFastMutex(FAST_MUTEX *m) { m->Held = false; }
static KIRQL NtMutexIrql;
static void ExAcquireFastMutex(FAST_MUTEX *m) {
  NtCheck(!m->Held && Nt.Irql <= 1);
  m->Held = true;
  NtMutexIrql = Nt.Irql;
  Nt.Irql = APC_LEVEL;
  Nt.Mutexes++;
}
static void ExReleaseFastMutex(FAST_MUTEX *m) {
  NtCheck(m->Held && Nt.Irql == 1);
  m->Held = false;
  Nt.Irql = NtMutexIrql;
  Nt.Mutexes--;
}
static void WdfWaitLockAcquire(WDFWAITLOCK l, PVOID timeout) {
  (void)timeout;
  NtCheck(!l->Held && Nt.Irql == 0);
  l->Held = true;
  Nt.WaitLocks++;
}
static void WdfWaitLockRelease(WDFWAITLOCK l) {
  NtCheck(l->Held);
  l->Held = false;
  Nt.WaitLocks--;
}

/* ---- events, DPCs, the worker ---- */
typedef struct { bool Set; } KEVENT;
typedef enum { SynchronizationEvent } NT_EVENT_TYPE;
#define IO_NO_INCREMENT 0
static void KeInitializeEvent(KEVENT *e, NT_EVENT_TYPE type, BOOLEAN set) {
  (void)type;
  e->Set = set;
}
static void KeSetEvent(KEVENT *e, int increment, BOOLEAN wait) {
  (void)increment, (void)wait;
  NtCheck(Nt.Irql <= 2);
  e->Set = true;
}
typedef struct KDPC KDPC, *PKDPC;
typedef VOID KDEFERRED_ROUTINE(PKDPC, PVOID, PVOID, PVOID);
struct KDPC { KDEFERRED_ROUTINE *Routine; PVOID Context; bool Queued; };
static PKDPC NtDpc[8];
static void KeInitializeDpc(PKDPC d, KDEFERRED_ROUTINE *routine, PVOID context) {
  *d = (KDPC){routine, context, false};
}
static void KeInsertQueueDpc(PKDPC d, PVOID a, PVOID b) {
  (void)a, (void)b;
  if (d->Queued)
    return;
  for (int i = 0; i < 8; i++)
    if (!NtDpc[i]) {
      NtDpc[i] = d;
      d->Queued = true;
      return;
    }
  abort();
}
static void KeFlushQueuedDpcs(void) {
  NtCheck(Nt.Irql == 0);
  for (int i = 0; i < 8; i++)
    if (NtDpc[i]) {
      PKDPC d = NtDpc[i];
      NtDpc[i] = NULL;
      d->Queued = false;
      Nt.Irql = 2;
      d->Routine(d, d->Context, NULL, NULL);
      Nt.Irql = 0;
    }
}

#define HighImportance 2
#define ALL_PROCESSOR_GROUPS 0xffff
typedef struct { ULONG Index; } PROCESSOR_NUMBER;
#define KeSetImportanceDpc(d, i) ((void)(d))
#define KeGetCurrentProcessorNumberEx(p) 7u
#define KeQueryActiveProcessorCountEx(g) 8u
static NTSTATUS KeGetProcessorNumberFromIndex(ULONG i, PROCESSOR_NUMBER *n) {
  n->Index = i;
  return 0;
}
static NTSTATUS KeSetTargetProcessorDpcEx(PKDPC d, PROCESSOR_NUMBER *n) {
  NtCheck(!d->Queued && n->Index == 0); /* another one than the current */
  return 0;
}

typedef VOID KSTART_ROUTINE(PVOID);
typedef struct NT_THREAD {
  pthread_t Id;
  KSTART_ROUTINE *Routine;
  PVOID Context;
  bool Turn, Ended; /* Turn: the worker runs, else the test */
  KEVENT *Waits;
  uint64_t Until; /* 0 = no limit */
} NT_THREAD, *PKTHREAD;
static NT_THREAD NtWorkers[2], NtMain; /* one worker per device */
static int NtDevice;                   /* the device that has its turn */
#define NtWorker (NtWorkers[NtDevice])
static pthread_mutex_t NtBaton = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t NtTurn = PTHREAD_COND_INITIALIZER;
static _Thread_local NT_THREAD *NtSelf; /* a worker, or NULL: the test */
#define NtIsWorker (NtSelf != NULL)
static PKTHREAD KeGetCurrentThread(void) { return NtSelf ? NtSelf : &NtMain; }
static void NtHand(NT_THREAD *worker, bool toWorker) {
  pthread_mutex_lock(&NtBaton);
  worker->Turn = toWorker;
  pthread_cond_broadcast(&NtTurn);
  while (worker->Turn == toWorker)
    pthread_cond_wait(&NtTurn, &NtBaton);
  pthread_mutex_unlock(&NtBaton);
}
static void *NtThreadMain(void *self) {
  NtSelf = self;
  pthread_mutex_lock(&NtBaton);
  while (!NtSelf->Turn)
    pthread_cond_wait(&NtTurn, &NtBaton);
  pthread_mutex_unlock(&NtBaton);
  NtSelf->Routine(NtSelf->Context);
  abort();
}
static void PsTerminateSystemThread(NTSTATUS status) {
  (void)status;
  NtCheck(NtIsWorker && Nt.Irql == 0 && Nt.WaitLocks == 0);
  pthread_mutex_lock(&NtBaton);
  NtSelf->Ended = true;
  NtSelf->Turn = false;
  pthread_cond_broadcast(&NtTurn);
  pthread_mutex_unlock(&NtBaton);
  pthread_exit(NULL);
}
/* One turn of the worker if it has a reason. */
static bool NtRunWorker(void) {
  if (NtWorker.Routine == NULL || NtWorker.Ended)
    return false;
  if (NtWorker.Waits && !NtWorker.Waits->Set &&
      (NtWorker.Until == 0 || NtClock() < NtWorker.Until))
    return false;
  NtHand(&NtWorker, true);
  return true;
}
static NTSTATUS KeWaitForSingleObject(PVOID object, int reason, int mode, BOOLEAN alertable,
                                      PLARGE_INTEGER time) {
  (void)reason, (void)mode, (void)alertable;
  NtCheck(Nt.Irql == 0 && Nt.WaitLocks == 0);
  if (!NtIsWorker) {
    NtCheck(object == &NtWorker);
    for (int i = 0; !NtWorker.Ended; i++) {
      NtCheck(i < 10);
      NtRunWorker();
    }
    pthread_join(NtWorker.Id, NULL);
    NtWorker.Routine = NULL;
    return 0;
  }
  NtSelf->Waits = object;
  NtSelf->Until = time ? NtClock() + (uint64_t)-time->QuadPart / 10 + 1 : 0;
  NtHand(NtSelf, false);
  NtSelf->Waits->Set = false;
  return 0;
}
typedef struct { int Unused; } OBJECT_ATTRIBUTES;
#define InitializeObjectAttributes(a, b, c, d, e) ((a)->Unused = 0)
#define SYNCHRONIZE 0
static int NtThreadType, *PsThreadType = &NtThreadType;
static NTSTATUS PsCreateSystemThread(HANDLE *h, int access, OBJECT_ATTRIBUTES *a, PVOID p, PVOID c,
                                     KSTART_ROUTINE *routine, PVOID context) {
  (void)access, (void)a, (void)p, (void)c;
  if (NtFails())
    return STATUS_INSUFFICIENT_RESOURCES;
  NtWorker = (NT_THREAD){.Routine = routine, .Context = context};
  NtCheck(pthread_create(&NtWorker.Id, NULL, NtThreadMain, &NtWorker) == 0);
  *h = &NtWorker;
  return 0;
}
static NTSTATUS ObReferenceObjectByHandle(HANDLE h, int access, int type, int mode, PVOID *object,
                                          PVOID information) {
  (void)access, (void)type, (void)mode, (void)information;
  *object = h;
  Nt.References++;
  return 0;
}
static void ObDereferenceObject(PVOID o) { (void)o, Nt.References--; }
#define ZwClose(h) ((void)(h))

/* ---- KMDF, UrsCx, firmware table, trace ---- */
typedef void *WDFDRIVER, *WDFDEVICE, *WDFKEY, *WDFINTERRUPT;
static VOID WdfInterruptReportInactive(WDFINTERRUPT i); /* the test */
typedef struct { uint32_t Data1; uint8_t Rest[12]; } GUID;
#define DEFINE_GUID(n, a, ...) static const GUID n = {a, {0}}
typedef struct {
  uint16_t Size, Version;
  PVOID Context;
  VOID (*InterfaceReference)(PVOID);
  VOID (*InterfaceDereference)(PVOID);
} INTERFACE;
typedef struct { WDFDEVICE ParentObject; } WDF_OBJECT_ATTRIBUTES;
#define WDF_OBJECT_ATTRIBUTES_INIT(a) ((a)->ParentObject = NULL)
#define WDF_NO_OBJECT_ATTRIBUTES NULL
typedef struct { INTERFACE *Table; } WDF_QUERY_INTERFACE_CONFIG;
#define WDF_QUERY_INTERFACE_CONFIG_INIT(c, t, g, f) ((c)->Table = (t))
static uint64_t NtInterfaces[2][16];
#define NtInterface (NtInterfaces[NtDevice])
static NTSTATUS WdfDeviceAddQueryInterface(WDFDEVICE d, WDF_QUERY_INTERFACE_CONFIG *c) {
  (void)d;
  memcpy(NtInterface, c->Table, c->Table->Size);
  return 0;
}
#define WdfDeviceCreateDeviceInterface(d, g, r) ((void)(d), (void)(g), STATUS_SUCCESS)
#define WdfObjectReference(o) ((void)(o), Nt.References++)
#define WdfObjectDereference(o) ((void)(o), Nt.References--)
static struct NT_WAITLOCK NtWaitLock[2];
static NTSTATUS WdfWaitLockCreate(WDF_OBJECT_ATTRIBUTES *a, WDFWAITLOCK *l) {
  (void)a;
  *l = &NtWaitLock[NtDevice];
  (*l)->Held = false;
  return 0;
}
#define DECLARE_CONST_UNICODE_STRING(name, text) static const char *name##Text = #name; \
  const char **name##Pointer = &name##Text; const char name = 0; (void)name##Pointer
#define KEY_READ 0
static uint32_t NtSwitch[3], NtSwitchRead;
#define WdfDriverOpenParametersRegistryKey(d, a, o, k) ((void)(d), *(k) = NULL, NtSwitchRead = 0, 0)
static NTSTATUS WdfRegistryQueryULong(WDFKEY k, const char *name, ULONG *value) {
  (void)k, (void)name;
  *value = NtSwitch[NtSwitchRead++];
  return 0;
}
#define WdfRegistryClose(k) ((void)(k))
typedef enum { CmResourceTypeInterrupt = 2, CmResourceTypeMemory = 3 } NT_RESOURCE;
typedef struct {
  NT_RESOURCE Type;
  union {
    struct { PHYSICAL_ADDRESS Start; ULONG Length; } Memory;
    struct { ULONG Level; } Interrupt;
  } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;
typedef struct { ULONG Count; CM_PARTIAL_RESOURCE_DESCRIPTOR D[16]; } *WDFCMRESLIST;
#define WdfCmResourceListGetCount(l) ((l)->Count)
#define WdfCmResourceListGetDescriptor(l, i) (&(l)->D[i])

typedef enum { UrsHardwareEventDetach, UrsHardwareEventPortTypeDfp } URS_HARDWARE_EVENT;
static void UrsReportHardwareEvent(WDFDEVICE d, URS_HARDWARE_EVENT e); /* the test */

#define AuxKlibInitialize() STATUS_SUCCESS
static const void *NtTable;
static uint32_t NtTableSize;
static NTSTATUS AuxKlibGetSystemFirmwareTable(ULONG provider, ULONG id, PVOID buffer, ULONG size,
                                              PULONG got) {
  NtCheck(provider == 0x41435049 && id == 0x54505041);
  *got = NtTableSize;
  if (NtTableSize == 0)
    return STATUS_NOT_SUPPORTED;
  if (size < NtTableSize)
    return STATUS_BUFFER_TOO_SMALL;
  memcpy(buffer, NtTable, NtTableSize);
  return 0;
}
#define RtlStringCbVPrintfA(b, n, f, a) (vsnprintf((b), (n), (f), (a)) < 0 ? -1 : 0)

static int NtTraceOn;
static void NtTrace(const char *name, int count, ...) {
  va_list a;

  NtCheck(Nt.Irql <= 2);
  if (!NtTraceOn)
    return;
  printf("%8llu %s", (unsigned long long)(NtClock() / 1000), name);
  va_start(a, count);
  for (int i = 0; i < count; i++)
    printf(" %llx", va_arg(a, unsigned long long));
  va_end(a);
  printf("\n");
}
#define NT_N(a, b, c, d, e, f, g, h, n, ...) n
#define TraceLoggingWrite(p, name, ...) \
  NtTrace(name, NT_N(__VA_ARGS__, 8, 7, 6, 5, 4, 3, 2, 1, 0), __VA_ARGS__)
#define TRACELOGGING_DEFINE_PROVIDER(name, text, guid) extern int name##Provider
#define TraceLoggingRegister(p) ((void)0)
#define TraceLoggingUnregister(p) ((void)0)
#define TraceLoggingUInt32(v, n) (unsigned long long)(v)
#define TraceLoggingHexUInt32 TraceLoggingUInt32
#define TraceLoggingHexUInt64 TraceLoggingUInt32
#define TraceLoggingBoolean TraceLoggingUInt32
#define TraceLoggingNTStatus TraceLoggingUInt32
#define TraceLoggingString(v, n) (unsigned long long)(uintptr_t)(v)

#endif
