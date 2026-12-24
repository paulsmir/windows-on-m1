/* TBX-S2a 2/3: the display-target table (display_targets.c) at StartDevice
 * and in the child DDIs.  FULL GRAPHICS (see display_targets.h).
 *
 * Behind Wom1ExternalDisplays (REG_DWORD 1 in the device key), default off.
 * External instances come from the m1n1 broker instance pages: one ACPI
 * memory resource of the GPU device at ADMISSION_DISPLAY_INSTANCE_BASE
 * (provisional IPA 0x300030000, IPA-GSIV registry), instance k (k >= 1) at
 * +(k - 1) * ADMISSION_DISPLAY_INSTANCE_STRIDE.  The connector block layout
 * is the TBX broker ABI v2 (BROKER_EXT_ABI.md section 7; model
 * drivers/apple-extdisplay/common/include/axd_extconn.h on the TBX line).
 * Without the switch, the resource, the count in the panel broker's
 * capabilities (checked before the pages are touched: an m1n1 without them
 * does not trap the range), or a page that agrees with it, the driver keeps
 * one source and one child, exactly as before. */
#include "render_admission.h"
#include "display_targets.h"

/* Connector block, ABI v2 */
#define AXD_REG_MAGIC 0x200u
#define AXD_REG_VERSION 0x204u
#define AXD_REG_STATE 0x208u
#define AXD_REG_EDID_LENGTH 0x214u
#define AXD_REG_MODE_COUNT 0x218u
#define AXD_REG_MODE_LIST_SEQ 0x21cu
#define AXD_REG_MODE_SELECT 0x220u
#define AXD_REG_MODE_RECORD 0x228u
#define AXD_REG_INSTANCE 0x254u
#define AXD_EDID_WINDOW 0x400u
#define AXD_EDID_MAX 1024u
#define AXD_MAGIC 0x43445841u
#define AXD_VERSION 2u
#define AXD_STATE_CONNECTED 2u
#define AXD_MODE_FLAG_PREFERRED 1u

static ULONG InstanceRead(ADMISSION_CONTEXT *Context, ULONG Instance, ULONG Offset) {
  volatile UCHAR *page = (volatile UCHAR *)Context->DisplayInstancePages +
                         (SIZE_T)(Instance - 1u) * (SIZE_T)ADMISSION_DISPLAY_INSTANCE_STRIDE;
  return READ_REGISTER_ULONG((volatile ULONG *)(page + Offset));
}

static VOID InstanceWrite(ADMISSION_CONTEXT *Context, ULONG Instance, ULONG Offset,
                          ULONG Value) {
  volatile UCHAR *page = (volatile UCHAR *)Context->DisplayInstancePages +
                         (SIZE_T)(Instance - 1u) * (SIZE_T)ADMISSION_DISPLAY_INSTANCE_STRIDE;
  WRITE_REGISTER_ULONG((volatile ULONG *)(page + Offset), Value);
}

static BOOLEAN AdmissionExternalDisplaysRequested(ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  UNICODE_STRING name;
  ULONG bytes = 0u;
  BOOLEAN enabled = FALSE;
  union {
    ULONGLONG Alignment;
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
  } data;
  PKEY_VALUE_PARTIAL_INFORMATION value = (PKEY_VALUE_PARTIAL_INFORMATION)data.Buffer;

  if (Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE, KEY_QUERY_VALUE, &key)))
    return FALSE;
  RtlInitUnicodeString(&name, L"Wom1ExternalDisplays");
  if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, value,
                                 sizeof(data.Buffer), &bytes)) &&
      value->Type == REG_DWORD && value->DataLength == sizeof(ULONG) &&
      *(const ULONG *)value->Data == 1u)
    enabled = TRUE;
  ZwClose(key);
  return enabled;
}

static BOOLEAN InstanceResourceAssigned(ADMISSION_CONTEXT *Context) {
  PCM_RESOURCE_LIST resources = Context->DeviceInformation.TranslatedResourceList;
  ULONG fullIndex, partialIndex;

  if (resources == NULL)
    return FALSE;
  for (fullIndex = 0u; fullIndex < resources->Count; ++fullIndex) {
    PCM_FULL_RESOURCE_DESCRIPTOR full = &resources->List[fullIndex];
    for (partialIndex = 0u; partialIndex < full->PartialResourceList.Count; ++partialIndex) {
      PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &full->PartialResourceList.PartialDescriptors[partialIndex];
      if (d->Type == CmResourceTypeMemory &&
          (ULONGLONG)d->u.Memory.Start.QuadPart == ADMISSION_DISPLAY_INSTANCE_BASE &&
          d->u.Memory.Length == ADMISSION_DISPLAY_INSTANCE_SIZE)
        return TRUE;
    }
  }
  return FALSE;
}

/* Read instance k's connector block into the table; returns the
 * IndicateChildStatus decision. */
static BOOLEAN RefreshInstance(ADMISSION_CONTEXT *Context, ULONG Instance) {
  ADMISSION_DISPLAY_MODE modes[ADMISSION_DISPLAY_MODES_MAX];
  ULONG count = 0u, i, state, seq;

  if (InstanceRead(Context, Instance, AXD_REG_MAGIC) != AXD_MAGIC ||
      InstanceRead(Context, Instance, AXD_REG_VERSION) != AXD_VERSION)
    return FALSE;
  state = InstanceRead(Context, Instance, AXD_REG_STATE);
  seq = InstanceRead(Context, Instance, AXD_REG_MODE_LIST_SEQ);
  if (state == AXD_STATE_CONNECTED) {
    count = InstanceRead(Context, Instance, AXD_REG_MODE_COUNT);
    if (count > ADMISSION_DISPLAY_MODES_MAX)
      count = ADMISSION_DISPLAY_MODES_MAX;
    for (i = 0u; i < count; ++i) {
      ULONG totals;
      InstanceWrite(Context, Instance, AXD_REG_MODE_SELECT, i);
      RtlZeroMemory(&modes[i], sizeof(modes[i]));
      modes[i].Width = InstanceRead(Context, Instance, AXD_REG_MODE_RECORD + 0x00u);
      modes[i].Height = InstanceRead(Context, Instance, AXD_REG_MODE_RECORD + 0x04u);
      modes[i].RefreshMilliHz = InstanceRead(Context, Instance, AXD_REG_MODE_RECORD + 0x08u);
      modes[i].PixelClockKHz = InstanceRead(Context, Instance, AXD_REG_MODE_RECORD + 0x0cu);
      modes[i].Preferred =
          (InstanceRead(Context, Instance, AXD_REG_MODE_RECORD + 0x10u) &
           AXD_MODE_FLAG_PREFERRED) ? 1u : 0u;
      totals = InstanceRead(Context, Instance, AXD_REG_MODE_RECORD + 0x18u);
      modes[i].HTotal = totals & 0xffffu;
      modes[i].VTotal = totals >> 16;
    }
    /* The list may have changed while it was read: take it only if the
     * sequence is the same before and after (m1n1 bumps it on change). */
    if (InstanceRead(Context, Instance, AXD_REG_MODE_LIST_SEQ) != seq)
      return TRUE; /* report a change; the next refresh reads a stable list */
  }
  return AdmissionDisplayTargetsConnector(&Context->DisplayTargets, Instance,
                                          state == AXD_STATE_CONNECTED, seq, modes, count)
             ? TRUE : FALSE;
}

/* The panel scan-out block's capabilities; 0 without the broker. */
static ULONG PanelCapabilities(ADMISSION_CONTEXT *Context) {
  if (Context->BrokerBase == NULL)
    return 0u;
  return READ_REGISTER_ULONG(
      (volatile ULONG *)(Context->BrokerBase + APPLE_AGX_SCANOUT_MMIO_OFFSET +
                         APPLE_AGX_SCANOUT_REG_CAPABILITIES));
}

VOID AdmissionDisplayTargetsStart(ADMISSION_CONTEXT *Context, ULONG *Sources, ULONG *Children) {
  ADMISSION_DISPLAY_MODE panel;
  ULONG instances = 1u, capabilities, k;
  PHYSICAL_ADDRESS base;

  RtlZeroMemory(&panel, sizeof(panel));
  panel.Width = APPLE_AGX_SCANOUT_J313_WIDTH;
  panel.Height = APPLE_AGX_SCANOUT_J313_HEIGHT;
  panel.RefreshMilliHz = 60000u;
  Context->DisplayInstancePages = NULL;
  KeInitializeSpinLock(&Context->DisplayTargetsLock);
  capabilities = PanelCapabilities(Context);
  if (AdmissionExternalDisplaysRequested(Context) && InstanceResourceAssigned(Context) &&
      AdmissionDisplayInstancesAdvertised(capabilities) > 1u) {
    base.QuadPart = (LONGLONG)ADMISSION_DISPLAY_INSTANCE_BASE;
    Context->DisplayInstancePages = (volatile UCHAR *)MmMapIoSpaceEx(
        base, (SIZE_T)ADMISSION_DISPLAY_INSTANCE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (Context->DisplayInstancePages != NULL &&
        InstanceRead(Context, 1u, AXD_REG_MAGIC) == AXD_MAGIC &&
        InstanceRead(Context, 1u, AXD_REG_VERSION) == AXD_VERSION)
      instances = AdmissionDisplayInstanceCount(
          capabilities, InstanceRead(Context, 1u, AXD_REG_INSTANCE));
  }
#if !defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)
  /* Fail closed until the VidPN, present and vsync DDIs accept target 1
   * (TBX-S2a 3/3 defines APPLE_AGX_EXTERNAL_DISPLAY_VIDPN): a child that
   * every VidPN DDI rejects must not be reported. */
  instances = 1u;
#endif
  AdmissionDisplayTargetsInit(&Context->DisplayTargets,
                              Context->DisplayInstancePages != NULL ? 1u : 0u, instances,
                              0u /* clone: patch 3 */, &panel);
  for (k = 1u; k < Context->DisplayTargets.Count; ++k)
    (void)RefreshInstance(Context, k);
#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)
  /* review finding 2: hot-plug interrupts on from the start */
  if (Context->DisplayInstancePages != NULL && Context->DisplayTargets.Count > 1u)
    AdmissionDisplayInstancesArm(Context);
#endif
  *Sources = Context->DisplayTargets.Count;
  *Children = Context->DisplayTargets.Count;
}

VOID AdmissionDisplayTargetsQuiesce(ADMISSION_CONTEXT *Context) {
#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)
  AdmissionDisplayInstancesQuiesce(Context);
#else
  UNREFERENCED_PARAMETER(Context);
#endif
}

/* Called after the interrupt is disconnected (review finding 4): no ISR
 * can be reading a page while it is unmapped. */
VOID AdmissionDisplayTargetsStop(ADMISSION_CONTEXT *Context) {
  if (Context->DisplayInstancePages != NULL)
    MmUnmapIoSpace((PVOID)Context->DisplayInstancePages,
                   (SIZE_T)ADMISSION_DISPLAY_INSTANCE_SIZE);
  Context->DisplayInstancePages = NULL;
}

NTSTATUS AdmissionDisplayTargetsChildRelations(ADMISSION_CONTEXT *Context,
                                               PDXGK_CHILD_DESCRIPTOR Children, ULONG Size) {
  ULONG i;
  ADMISSION_DISPLAY_CHILD child;

  /* dxgkrnl passes NumberOfChildren + 1 entries */
  if (Size < (Context->DisplayTargets.Count + 1u) * sizeof(DXGK_CHILD_DESCRIPTOR))
    return STATUS_BUFFER_TOO_SMALL;
  RtlZeroMemory(Children, Size);
  for (i = 0u; i < Context->DisplayTargets.Count; ++i) {
    if (!AdmissionDisplayTargetsChild(&Context->DisplayTargets, i, &child))
      return STATUS_INVALID_PARAMETER;
    Children[i].ChildDeviceType = TypeVideoOutput;
    /* Internal: the documented portable-panel contract (unchanged).
     * External DP: the connector reports plug and unplug. */
    Children[i].ChildCapabilities.HpdAwareness = HpdAwarenessInterruptible;
    Children[i].ChildCapabilities.Type.VideoOutput.InterfaceTechnology =
        child.Output == AdmissionDisplayOutputInternal ? D3DKMDT_VOT_INTERNAL
                                                       : D3DKMDT_VOT_DISPLAYPORT_EXTERNAL;
    Children[i].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness =
        D3DKMDT_MOA_NONE;
    Children[i].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
    Children[i].AcpiUid = child.AcpiUid;
    Children[i].ChildUid = child.ChildUid;
  }
  return STATUS_SUCCESS;
}

NTSTATUS AdmissionDisplayTargetsChildStatus(ADMISSION_CONTEXT *Context,
                                            PDXGK_CHILD_STATUS ChildStatus) {
  if (!AdmissionDisplayTargetsTargetOk(&Context->DisplayTargets, ChildStatus->ChildUid))
    return STATUS_INVALID_PARAMETER;
  if (ChildStatus->Type != StatusConnection)
    return STATUS_NOT_SUPPORTED;
  {
    KIRQL irql;
    KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
    if (ChildStatus->ChildUid != 0u && Context->DisplayInstancePages != NULL)
      (void)RefreshInstance(Context, ChildStatus->ChildUid);
    ChildStatus->HotPlug.Connected =
        AdmissionDisplayTargetsConnected(&Context->DisplayTargets, ChildStatus->ChildUid)
            ? TRUE : FALSE;
    KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
  }
  return STATUS_SUCCESS;
}

/* DxgkDdiQueryDeviceDescriptor: the panel has none (unchanged); an external
 * child returns its EDID window in 128-byte blocks, or "no descriptor"
 * when m1n1 published no EDID. */
NTSTATUS AdmissionDisplayTargetsDescriptor(ADMISSION_CONTEXT *Context, ULONG ChildUid,
                                           PDXGK_DEVICE_DESCRIPTOR Descriptor) {
  ULONG length, i;
  UCHAR *out;

  if (!AdmissionDisplayTargetsTargetOk(&Context->DisplayTargets, ChildUid))
    return STATUS_INVALID_PARAMETER;
  if (ChildUid == 0u || Context->DisplayInstancePages == NULL)
    return STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED;
  if (!AdmissionDisplayTargetsConnected(&Context->DisplayTargets, ChildUid))
    return STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED;
  length = InstanceRead(Context, ChildUid, AXD_REG_EDID_LENGTH);
  if (length == 0u || length > AXD_EDID_MAX || (length % ADMISSION_DISPLAY_EDID_BLOCK) != 0u)
    return STATUS_MONITOR_NO_DESCRIPTOR;
  if (Descriptor->DescriptorOffset >= length)
    return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
  if (Descriptor->DescriptorBuffer == NULL ||
      Descriptor->DescriptorLength > length - Descriptor->DescriptorOffset)
    return STATUS_INVALID_PARAMETER;
  out = (UCHAR *)Descriptor->DescriptorBuffer;
  for (i = 0u; i < Descriptor->DescriptorLength; ++i) {
    ULONG at = Descriptor->DescriptorOffset + i;
    ULONG word = InstanceRead(Context, ChildUid, AXD_EDID_WINDOW + (at & ~3u));
    out[i] = (UCHAR)((word >> (8u * (at & 3u))) & 0xffu);
  }
  return STATUS_SUCCESS;
}

/* The connector-change bit of the shared scanout vINTID (instance mask in
 * IRQ_STATUS, m1n1 S1p-b): refresh every external target and tell dxgkrnl
 * about each change.  Callable at <= DISPATCH_LEVEL
 * (DXGKCB_INDICATE_CHILD_STATUS, dispmprt.h). */
VOID AdmissionDisplayTargetsHotplug(ADMISSION_CONTEXT *Context) {
  ULONG k;
  DXGK_CHILD_STATUS status;

  if (Context->DisplayInstancePages == NULL || Context->Interface.DxgkCbIndicateChildStatus == NULL)
    return;
  ULONG changed = 0u, connected = 0u;
  KIRQL irql;

  /* refresh under the lock, tell dxgkrnl after releasing it */
  KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
  for (k = 1u; k < Context->DisplayTargets.Count; ++k) {
    if (!RefreshInstance(Context, k))
      continue;
    changed |= 1u << k;
    if (AdmissionDisplayTargetsConnected(&Context->DisplayTargets, k))
      connected |= 1u << k;
  }
  KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
  for (k = 1u; k < ADMISSION_DISPLAY_TARGETS_MAX; ++k) {
    if (!(changed & (1u << k)))
      continue;
    RtlZeroMemory(&status, sizeof(status));
    status.Type = StatusConnection;
    status.ChildUid = k;
    status.HotPlug.Connected = (connected & (1u << k)) ? TRUE : FALSE;
    (void)Context->Interface.DxgkCbIndicateChildStatus(Context->Interface.DeviceHandle,
                                                       &status);
  }
}
