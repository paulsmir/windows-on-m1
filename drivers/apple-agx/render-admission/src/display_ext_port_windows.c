/* SPDX-License-Identifier: MIT */
/*
 * The ports of the USB-C driver.  A port is found through its device
 * interface, may come and go at any time, and serves the first pipe that is
 * free.  Rules of the interface: apple_port_interface.h.
 *
 * PnP notifications: Microsoft Learn, IoRegisterPlugPlayNotification and
 * "Using PnP Device Interface Change Notification" / "... Target Device ...".
 */
#include <initguid.h>

#include "display_ext.h"

#include <wdmguid.h>

/* ---- which pipe gets which port --------------------------------------------- */

/* PortLock is held. */
static VOID Tell(DEX_UNIT *unit, const DEX_PORT *port) {
  RtlZeroMemory(&unit->News, sizeof(unit->News));
  unit->News.Offer = TRUE;
  unit->News.Epoch = port->Offer.Epoch;
  unit->News.Lanes = port->Offer.Value;
  unit->News.Port = port->Offer.Port;
  unit->News.Plugged = port->Plugged;
}

/* PortLock is held.  Returns the pipes that have to look, one bit each. */
static ULONG Assign(DEX_ADAPTER *a) {
  ULONG i, wake = 0u;
  PLIST_ENTRY e;

  for (e = a->Ports.Flink; e != &a->Ports; e = e->Flink) {
    DEX_PORT *port = CONTAINING_RECORD(e, DEX_PORT, Link);

    if (!port->Offered || port->Closed || port->Unit != NULL)
      continue;
    for (i = 0u; i < a->Units; ++i)
      if (a->Unit[i]->Port == NULL && !a->Unit[i]->Pipe.Dead) {
        port->Unit = a->Unit[i];
        a->Unit[i]->Port = port;
        Tell(a->Unit[i], port);
        wake |= 1u << i;
        break;
      }
  }
  return wake;
}

static VOID Wake(DEX_ADAPTER *a, ULONG units) {
  ULONG i;

  for (i = 0u; i < a->Units; ++i)
    if ((units >> i & 1u) != 0u)
      DexUnitWake(a->Unit[i]);
}

/* The port driver holds its lock: store and leave. */
static VOID PortEvent(PVOID Context, const APPLE_PORT_EVENT *Event) {
  DEX_PORT *port = Context;
  DEX_ADAPTER *a = port->Adapter;
  DEX_PORT_NEWS *news;
  ULONG wake = 0u;
  KIRQL irql;

  KeAcquireSpinLock(&a->PortLock, &irql);
  if (Event->Kind == ApplePortEventAvailable) {
    port->Offered = TRUE;
    port->Offer = *Event;
    port->Plugged = FALSE;
    if (port->Unit != NULL)
      Tell(port->Unit, port);
    else
      wake = Assign(a);
  } else if (Event->Epoch == port->Offer.Epoch) {
    news = port->Unit != NULL ? &port->Unit->News : NULL;
    switch (Event->Kind) {
    case ApplePortEventHpd:
      port->Plugged = Event->Value != 0u;
      if (news != NULL) {
        news->Plugged = port->Plugged;
        if (!port->Plugged)
          news->Low = TRUE; /* also if it is high again before anyone looks */
      }
      break;
    case ApplePortEventHpdPulse:
      if (news != NULL)
        ++news->Pulses;
      break;
    case ApplePortEventGoing:
      port->Offered = FALSE;
      if (news != NULL) {
        news->Going = TRUE;
        news->Deadline = Event->Deadline;
      }
      break;
    default:
      break;
    }
  }
  if (port->Unit != NULL)
    wake |= 1u << (port->Unit->Target - 1u);
  KeReleaseSpinLock(&a->PortLock, irql);
  Wake(a, wake);
}

/* ---- the worker's side --------------------------------------------------------- */

VOID DexPortNews(DEX_UNIT *Unit, DEX_PORT_NEWS *News) {
  DEX_ADAPTER *a = Unit->Adapter;
  ULONG wake = 0u;
  KIRQL irql;

  KeAcquireSpinLock(&a->PortLock, &irql);
  if (Unit->Port != NULL &&
      (Unit->Pipe.Dead || (!Unit->Pipe.PortOffered && !Unit->News.Offer))) {
    /* It is done with this port: another port, or another pipe, may wait. */
    Unit->Port->Unit = NULL;
    Unit->Port = NULL;
    wake = Assign(a);
  }
  *News = Unit->News;
  Unit->News.Offer = Unit->News.Low = Unit->News.Going = FALSE;
  Unit->News.Pulses = 0u;
  KeReleaseSpinLock(&a->PortLock, irql);
  Wake(a, wake & ~(1u << (Unit->Target - 1u)));
}

/* The port stays until ExReleaseRundownProtection. */
static DEX_PORT *Enter(DEX_UNIT *unit) {
  DEX_ADAPTER *a = unit->Adapter;
  DEX_PORT *port;
  KIRQL irql;

  if (DexGone(a))
    return NULL;
  KeAcquireSpinLock(&a->PortLock, &irql);
  port = unit->Port;
  if (port != NULL && !ExAcquireRundownProtection(&port->Calls))
    port = NULL;
  KeReleaseSpinLock(&a->PortLock, irql);
  return port;
}

BOOLEAN DexPortAcquire(DEX_UNIT *Unit, ULONG Epoch) {
  DEX_PORT *port = Enter(Unit);
  NTSTATUS status = STATUS_DEVICE_NOT_CONNECTED;

  if (port != NULL) {
    status = port->Interface.Acquire(port->Interface.Header.Context, Epoch,
                                     Unit->Row->Pipe);
    ExReleaseRundownProtection(&port->Calls);
  }
  if (!NT_SUCCESS(status)) {
    KIRQL irql;

    /* This offer is over; do not take it a second time. */
    KeAcquireSpinLock(&Unit->Adapter->PortLock, &irql);
    if (Unit->Port != NULL && Unit->Port->Offer.Epoch == Epoch)
      Unit->Port->Offered = FALSE;
    KeReleaseSpinLock(&Unit->Adapter->PortLock, irql);
  }
  return NT_SUCCESS(status);
}

BOOLEAN DexPortLink(DEX_UNIT *Unit, ULONG Kind, ULONG Value, ULONG Value2) {
  DEX_PORT *port = Enter(Unit);
  NTSTATUS status;

  if (port == NULL)
    return FALSE;
  status = port->Interface.Link(port->Interface.Header.Context,
                                Unit->Pipe.Epoch, Kind, Value, Value2);
  ExReleaseRundownProtection(&port->Calls);
  return NT_SUCCESS(status);
}

VOID DexPortRelease(DEX_UNIT *Unit, ULONG Epoch) {
  DEX_PORT *port = Enter(Unit);

  if (port == NULL)
    return;
  (VOID)port->Interface.Release(port->Interface.Header.Context, Epoch);
  ExReleaseRundownProtection(&port->Calls);
}

/* ---- arrival and removal ---------------------------------------------------------- */

static NTSTATUS QueryInterface(PDEVICE_OBJECT device,
                               APPLE_PORT_INTERFACE *table) {
  IO_STATUS_BLOCK result;
  PIO_STACK_LOCATION stack;
  KEVENT event;
  NTSTATUS status;
  PIRP irp;

  KeInitializeEvent(&event, NotificationEvent, FALSE);
  irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, device, NULL, 0u, NULL, &event,
                                     &result);
  if (irp == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
  stack = IoGetNextIrpStackLocation(irp);
  stack->MinorFunction = IRP_MN_QUERY_INTERFACE;
  stack->Parameters.QueryInterface.InterfaceType = &GUID_APPLE_PORT_INTERFACE;
  stack->Parameters.QueryInterface.Size = sizeof(*table);
  stack->Parameters.QueryInterface.Version = APPLE_PORT_INTERFACE_VERSION;
  stack->Parameters.QueryInterface.Interface = &table->Header;
  stack->Parameters.QueryInterface.InterfaceSpecificData = NULL;
  status = IoCallDriver(device, irp);
  if (status == STATUS_PENDING) {
    (VOID)KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
    status = result.Status;
  }
  return status;
}

/* No call goes to the port afterwards.  PortMutex is held. */
static VOID Close(DEX_PORT *port) {
  DEX_ADAPTER *a = port->Adapter;
  ULONG wake = 0u;
  KIRQL irql;

  if (port->Closed)
    return;
  (VOID)port->Interface.Listen(port->Interface.Header.Context, NULL, NULL);
  KeAcquireSpinLock(&a->PortLock, &irql);
  port->Closed = TRUE;
  port->Offered = FALSE;
  if (port->Unit != NULL) {
    port->Unit->News.Offer = FALSE;
    port->Unit->News.Going = TRUE;
    port->Unit->News.Deadline = KeQueryInterruptTime() / 10u;
    wake = 1u << (port->Unit->Target - 1u);
  }
  KeReleaseSpinLock(&a->PortLock, irql);
  Wake(a, wake);
  ExWaitForRundownProtectionRelease(&port->Calls);
  port->Interface.Header.InterfaceDereference(port->Interface.Header.Context);
  ObDereferenceObject(port->File);
}

/* Closed before, and no notification comes any more.  PortMutex is held. */
static VOID Unlink(DEX_PORT *port) {
  DEX_ADAPTER *a = port->Adapter;
  KIRQL irql;

  KeAcquireSpinLock(&a->PortLock, &irql);
  RemoveEntryList(&port->Link);
  if (port->Unit != NULL)
    port->Unit->Port = NULL;
  KeReleaseSpinLock(&a->PortLock, irql);
}

static VOID Forget(DEX_PORT *port) {
  Unlink(port);
  ExFreePoolWithTag(port, DEX_TAG);
}

DRIVER_NOTIFICATION_CALLBACK_ROUTINE PortLeaves;

/* PortMutex is held. */
static NTSTATUS Open(DEX_ADAPTER *a, PCUNICODE_STRING name) {
  DEX_PORT *port;
  NTSTATUS status;

  port = ExAllocatePool2(POOL_FLAG_NON_PAGED,
                         sizeof(*port) + (SIZE_T)name->Length, DEX_TAG);
  if (port == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  port->Adapter = a;
  RtlCopyMemory(port->Text, name->Buffer, name->Length);
  port->Name.Buffer = port->Text;
  port->Name.Length = port->Name.MaximumLength = name->Length;
  ExInitializeRundownProtection(&port->Calls);
  status = IoGetDeviceObjectPointer(&port->Name, FILE_READ_ATTRIBUTES, &port->File,
                                    &port->Device);
  if (!NT_SUCCESS(status)) {
    ExFreePoolWithTag(port, DEX_TAG);
    return status;
  }
  status = QueryInterface(port->Device, &port->Interface);
  if (!NT_SUCCESS(status)) {
    ObDereferenceObject(port->File);
    ExFreePoolWithTag(port, DEX_TAG);
    return status;
  }
  ExInterlockedInsertTailList(&a->Ports, &port->Link, &a->PortLock);
  /* Without this the port could not be removed any more. */
  status = IoRegisterPlugPlayNotification(EventCategoryTargetDeviceChange, 0u,
                                          port->File, DexDriverObject(),
                                          PortLeaves, port, &port->Notification);
  if (!NT_SUCCESS(status)) {
    Close(port);
    Forget(port);
    return status;
  }
  status = port->Interface.Listen(port->Interface.Header.Context, PortEvent,
                                  port);
  /* It stays in the list, closed, until its device or the adapter goes: to end
   * the notification waits for PortLeaves, which may wait for PortMutex. */
  if (!NT_SUCCESS(status))
    Close(port);
  return status;
}

static VOID LockPorts(DEX_ADAPTER *a) {
  KeEnterCriticalRegion();
  ExAcquireFastMutexUnsafe(&a->PortMutex); /* PASSIVE stays */
}
static VOID UnlockPorts(DEX_ADAPTER *a) {
  ExReleaseFastMutexUnsafe(&a->PortMutex);
  KeLeaveCriticalRegion();
}

_Use_decl_annotations_ NTSTATUS PortLeaves(PVOID NotificationStructure,
                                           PVOID Context) {
  const TARGET_DEVICE_REMOVAL_NOTIFICATION *n = NotificationStructure;
  DEX_PORT *port = Context;
  DEX_ADAPTER *a = port->Adapter;

  if (!ExAcquireRundownProtection(&a->PortCallbacks))
    return STATUS_SUCCESS; /* the adapter stops and closes everything itself */
  LockPorts(a);
  if (IsEqualGUID(&n->Event, &GUID_TARGET_DEVICE_QUERY_REMOVE)) {
    Close(port);
  } else if (IsEqualGUID(&n->Event, &GUID_TARGET_DEVICE_REMOVE_COMPLETE)) {
    Close(port);
    (VOID)IoUnregisterPlugPlayNotificationEx(port->Notification);
    Forget(port);
  } else if (IsEqualGUID(&n->Event, &GUID_TARGET_DEVICE_REMOVE_CANCELLED)) {
    /* It stays after all: open it again, with a new notification. */
    Close(port);
    (VOID)IoUnregisterPlugPlayNotificationEx(port->Notification);
    Unlink(port);
    DexRecord(L"Wom1DisplayExtPortKept", (ULONG)Open(a, &port->Name));
    ExFreePoolWithTag(port, DEX_TAG);
  }
  UnlockPorts(a);
  ExReleaseRundownProtection(&a->PortCallbacks);
  return STATUS_SUCCESS;
}

DRIVER_NOTIFICATION_CALLBACK_ROUTINE PortArrives;
_Use_decl_annotations_ NTSTATUS PortArrives(PVOID NotificationStructure,
                                            PVOID Context) {
  const DEVICE_INTERFACE_CHANGE_NOTIFICATION *n = NotificationStructure;
  DEX_ADAPTER *a = Context;

  if (!IsEqualGUID(&n->Event, &GUID_DEVICE_INTERFACE_ARRIVAL) ||
      !ExAcquireRundownProtection(&a->PortCallbacks))
    return STATUS_SUCCESS;
  LockPorts(a);
  DexRecord(L"Wom1DisplayExtPort", (ULONG)Open(a, n->SymbolicLinkName));
  UnlockPorts(a);
  ExReleaseRundownProtection(&a->PortCallbacks);
  return STATUS_SUCCESS;
}

NTSTATUS DexPortsStart(DEX_ADAPTER *Adapter) {
  NTSTATUS status;

  ExReInitializeRundownProtection(&Adapter->PortCallbacks);
  status = IoRegisterPlugPlayNotification(
      EventCategoryDeviceInterfaceChange,
      PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
      (PVOID)&GUID_APPLE_PORT_INTERFACE, DexDriverObject(), PortArrives,
      Adapter, &Adapter->PortNotification);
  if (!NT_SUCCESS(status))
    Adapter->PortNotification = NULL;
  return status;
}

VOID DexPortsStop(DEX_ADAPTER *Adapter) {
  if (Adapter->PortNotification != NULL)
    (VOID)IoUnregisterPlugPlayNotificationEx(Adapter->PortNotification);
  Adapter->PortNotification = NULL;
  /* A notification that comes later finds the door closed. */
  ExWaitForRundownProtectionRelease(&Adapter->PortCallbacks);
  ExRundownCompleted(&Adapter->PortCallbacks);
  LockPorts(Adapter);
  while (!IsListEmpty(&Adapter->Ports)) {
    DEX_PORT *port = CONTAINING_RECORD(Adapter->Ports.Flink, DEX_PORT, Link);

    Close(port);
    (VOID)IoUnregisterPlugPlayNotificationEx(port->Notification);
    Forget(port);
  }
  UnlockPorts(Adapter);
}
