#include "render_objects.h"

#define ADMISSION_OBJECT_NULL ((void *)0)

/* Returns the value found; the exchange happened when it equals Expected. */
#if defined(_MSC_VER)
long _InterlockedCompareExchange(long volatile *Target, long Value,
                                 long Expected);
#pragma intrinsic(_InterlockedCompareExchange)
static unsigned int ObjectsExchange(volatile unsigned int *Target,
                                    unsigned int Value, unsigned int Expected) {
  return (unsigned int)_InterlockedCompareExchange(
      (long volatile *)Target, (long)Value, (long)Expected);
}
#else
static unsigned int ObjectsExchange(volatile unsigned int *Target,
                                    unsigned int Value, unsigned int Expected) {
  (void)__atomic_compare_exchange_n(Target, &Expected, Value, 0,
                                    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  return Expected;
}
#endif

/* Adds Step (1, or -1 as an unsigned) unless the value is Limit; returns the
 * new value through Result and 0 when refused. */
static int ObjectsStep(volatile unsigned int *Target, unsigned int Step,
                       unsigned int Limit, unsigned int *Result) {
  unsigned int seen = ObjectsExchange(Target, 0u, 0u);
  for (;;) {
    unsigned int found;
    if (seen == Limit)
      return 0;
    found = ObjectsExchange(Target, seen + Step, seen);
    if (found == seen) {
      *Result = seen + Step;
      return 1;
    }
    seen = found;
  }
}

static void ObjectsTally(volatile unsigned int *Target) {
  unsigned int seen = ObjectsExchange(Target, 0u, 0u);
  for (;;) {
    unsigned int found = ObjectsExchange(Target, seen + 1u, seen);
    if (found == seen)
      return;
    seen = found;
  }
}

static void ObjectsRaise(volatile unsigned int *Target, unsigned int Value) {
  unsigned int seen = ObjectsExchange(Target, 0u, 0u);
  while (seen < Value) {
    unsigned int found = ObjectsExchange(Target, Value, seen);
    if (found == seen)
      return;
    seen = found;
  }
}

void AdmissionObjectsInitializeAdapter(ADMISSION_OBJECT_ADAPTER *Adapter) {
  if (Adapter == ADMISSION_OBJECT_NULL)
    return;
  Adapter->Magic = ADMISSION_OBJECT_ADAPTER_MAGIC;
  Adapter->Started = 0u;
  Adapter->DeviceCount = 0u;
  Adapter->PagingNode = 0u;
  Adapter->DevicePeak = 0u;
  Adapter->DevicesCreated = 0u;
  Adapter->DevicesDestroyed = 0u;
}

int AdmissionObjectsStartAdapter(ADMISSION_OBJECT_ADAPTER *Adapter) {
  if (Adapter == ADMISSION_OBJECT_NULL ||
      Adapter->Magic != ADMISSION_OBJECT_ADAPTER_MAGIC ||
      Adapter->Started != 0u || Adapter->DeviceCount != 0u)
    return 0;
  Adapter->Started = 1u;
  return 1;
}

int AdmissionObjectsStopAdapter(ADMISSION_OBJECT_ADAPTER *Adapter) {
  if (Adapter == ADMISSION_OBJECT_NULL ||
      Adapter->Magic != ADMISSION_OBJECT_ADAPTER_MAGIC ||
      Adapter->Started == 0u || Adapter->DeviceCount != 0u)
    return 0;
  Adapter->Started = 0u;
  return 1;
}

int AdmissionObjectsCreateDevice(ADMISSION_OBJECT_ADAPTER *Adapter,
                                 void *RuntimeHandle, unsigned int Flags,
                                 ADMISSION_OBJECT_DEVICE *Device) {
  ADMISSION_OBJECT_DEVICE candidate;
  unsigned int live;

  if (Adapter == ADMISSION_OBJECT_NULL ||
      Adapter->Magic != ADMISSION_OBJECT_ADAPTER_MAGIC ||
      Adapter->Started == 0u ||
      (RuntimeHandle == ADMISSION_OBJECT_NULL &&
       (Flags & ADMISSION_DEVICE_SYSTEM) == 0u) ||
      Device == ADMISSION_OBJECT_NULL ||
      (Flags & ~ADMISSION_DEVICE_VALID_FLAGS) != 0u)
    return 0;
  if (!ObjectsStep(&Adapter->DeviceCount, 1u,
                   ADMISSION_OBJECT_DEVICE_COUNT_END, &live))
    return 0;
  ObjectsRaise(&Adapter->DevicePeak, live);
  ObjectsTally(&Adapter->DevicesCreated);
  candidate.Magic = ADMISSION_OBJECT_DEVICE_MAGIC;
  candidate.Flags = Flags;
  candidate.Adapter = Adapter;
  candidate.RuntimeHandle = RuntimeHandle;
  candidate.ContextCount = 0u;
  candidate.AllocationCount = 0u;
  *Device = candidate;
  return 1;
}

int AdmissionObjectsDestroyDevice(ADMISSION_OBJECT_DEVICE *Device) {
  ADMISSION_OBJECT_ADAPTER *adapter;
  unsigned int live;

  if (Device == ADMISSION_OBJECT_NULL ||
      Device->Magic != ADMISSION_OBJECT_DEVICE_MAGIC ||
      Device->Adapter == ADMISSION_OBJECT_NULL ||
      Device->Adapter->Magic != ADMISSION_OBJECT_ADAPTER_MAGIC ||
      Device->ContextCount != 0u || Device->AllocationCount != 0u)
    return 0;
  adapter = Device->Adapter;
  if (!ObjectsStep(&adapter->DeviceCount, 0u - 1u, 0u, &live))
    return 0;
  ObjectsTally(&adapter->DevicesDestroyed);
  Device->Magic = 0u;
  Device->Adapter = ADMISSION_OBJECT_NULL;
  Device->RuntimeHandle = ADMISSION_OBJECT_NULL;
  return 1;
}

int AdmissionObjectsCreateContext(ADMISSION_OBJECT_DEVICE *Device,
                                  void *RuntimeHandle,
                                  unsigned int NodeOrdinal,
                                  unsigned int EngineAffinity,
                                  unsigned int Flags,
                                  ADMISSION_OBJECT_CONTEXT *Context) {
  ADMISSION_OBJECT_CONTEXT candidate;

  if (Device == ADMISSION_OBJECT_NULL ||
      Device->Magic != ADMISSION_OBJECT_DEVICE_MAGIC ||
      Device->Adapter == ADMISSION_OBJECT_NULL ||
      Device->Adapter->Magic != ADMISSION_OBJECT_ADAPTER_MAGIC ||
      Device->Adapter->Started == 0u ||
      (RuntimeHandle == ADMISSION_OBJECT_NULL &&
       (Flags & ADMISSION_CONTEXT_SYSTEM) == 0u) ||
      Context == ADMISSION_OBJECT_NULL ||
      (NodeOrdinal != 0u && (NodeOrdinal != 1u ||
       Device->Adapter->PagingNode != 1u || !(Flags & ADMISSION_CONTEXT_SYSTEM))) ||
      EngineAffinity != 1u ||
      (Flags & ~ADMISSION_CONTEXT_VALID_FLAGS) != 0u ||
      Device->ContextCount >= ADMISSION_OBJECT_MAX_CONTEXTS_PER_DEVICE)
    return 0;
  candidate.Magic = ADMISSION_OBJECT_CONTEXT_MAGIC;
  candidate.Flags = Flags;
  candidate.Device = Device;
  candidate.RuntimeHandle = RuntimeHandle;
  candidate.NodeOrdinal = NodeOrdinal;
  candidate.EngineAffinity = EngineAffinity;
  candidate.FenceOutstanding = 0u;
  *Context = candidate;
  ++Device->ContextCount;
  return 1;
}

int AdmissionObjectsDestroyContext(ADMISSION_OBJECT_CONTEXT *Context) {
  ADMISSION_OBJECT_DEVICE *device;

  if (Context == ADMISSION_OBJECT_NULL ||
      Context->Magic != ADMISSION_OBJECT_CONTEXT_MAGIC ||
      Context->Device == ADMISSION_OBJECT_NULL ||
      Context->Device->Magic != ADMISSION_OBJECT_DEVICE_MAGIC ||
      Context->Device->ContextCount == 0u || Context->FenceOutstanding != 0u)
    return 0;
  device = Context->Device;
  Context->Magic = 0u;
  Context->Device = ADMISSION_OBJECT_NULL;
  Context->RuntimeHandle = ADMISSION_OBJECT_NULL;
  --device->ContextCount;
  return 1;
}

int AdmissionObjectsG3ContextAllowed(unsigned int Flags) {
  return (Flags & (ADMISSION_CONTEXT_VIRTUAL_ADDRESSING |
                   ADMISSION_CONTEXT_SYSTEM | ADMISSION_CONTEXT_GDI)) != 0u;
}
