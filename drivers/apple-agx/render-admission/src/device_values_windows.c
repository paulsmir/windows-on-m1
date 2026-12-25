/* Device-key values of the display functions (brightness, colour
 * test): the REG_DWORD switches and the REG_BINARY receipts. PASSIVE_LEVEL
 * only. */
#include "render_admission.h"

_Use_decl_annotations_ ULONG AdmissionDeviceDword(ADMISSION_CONTEXT *Context,
                                                  PCWSTR ValueName,
                                                  ULONG Default) {
  HANDLE key = NULL;
  UNICODE_STRING name;
  ULONG bytes = 0u, result = Default;
  union {
    ULONGLONG Alignment;
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
  } data;
  PKEY_VALUE_PARTIAL_INFORMATION value =
      (PKEY_VALUE_PARTIAL_INFORMATION)data.Buffer;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_QUERY_VALUE, &key)))
    return Default;
  RtlInitUnicodeString(&name, ValueName);
  if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation,
                                 value, sizeof(data.Buffer), &bytes)) &&
      value->Type == REG_DWORD && value->DataLength == sizeof(ULONG))
    result = *(const ULONG *)value->Data;
  ZwClose(key);
  return result;
}

_Use_decl_annotations_ NTSTATUS AdmissionDeviceValueWrite(
    ADMISSION_CONTEXT *Context, PCWSTR ValueName, ULONG Type,
    const VOID *Data, ULONG Bytes) {
  HANDLE key = NULL;
  UNICODE_STRING name;
  NTSTATUS status;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  status = IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                   PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key);
  if (!NT_SUCCESS(status))
    return status;
  RtlInitUnicodeString(&name, ValueName);
  status = ZwSetValueKey(key, &name, 0u, Type, (PVOID)Data, Bytes);
  ZwClose(key);
  return status;
}
