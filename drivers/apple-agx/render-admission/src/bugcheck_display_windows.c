/* DxgkDdiSystemDisplayEnable / DxgkDdiSystemDisplayWrite: the picture of a stop
 * error.  dxgkrnl calls both at any IRQL with the other CPUs stopped, before the
 * dump is written, so nothing here allocates, waits on an object or touches
 * pageable memory.  The boot framebuffer is mapped at StartDevice; Enable hands
 * the panel back to it (broker RELEASE, polled) and Write copies with the CPU.
 * The GPU has no mapping of that framebuffer: work it still runs cannot reach it.
 * Opt-in (service value Wom1BugcheckDisplay=1): without it the DDIs are absent. */
#include "render_admission.h"
#include "apple_agx_bugcheck_display.h"

#define ADMISSION_BUGCHECK_STALL_US 50u
#define ADMISSION_BUGCHECK_MAX_POLLS 60000u /* 3 s, StopDevice allows 2 s */

static BOOLEAN AdmissionBugcheckOn;

_Use_decl_annotations_ VOID AdmissionBugcheckDisplayRegister(
    PUNICODE_STRING RegistryPath, DRIVER_INITIALIZATION_DATA *Initialization) {
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING name;
  HANDLE key = NULL;
  ULONG bytes = 0u;
  union {
    ULONGLONG Alignment;
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
  } data;
  PKEY_VALUE_PARTIAL_INFORMATION value =
      (PKEY_VALUE_PARTIAL_INFORMATION)data.Buffer;
  InitializeObjectAttributes(&attributes, RegistryPath,
                             OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (!NT_SUCCESS(ZwOpenKey(&key, KEY_QUERY_VALUE, &attributes)))
    return;
  RtlInitUnicodeString(&name, L"Wom1BugcheckDisplay");
  if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, value,
                                 sizeof(data.Buffer), &bytes)) &&
      value->Type == REG_DWORD && value->DataLength == sizeof(ULONG) &&
      *(const ULONG *)value->Data == 1u)
    AdmissionBugcheckOn = TRUE;
  ZwClose(key);
  if (!AdmissionBugcheckOn)
    return;
  Initialization->DxgkDdiSystemDisplayEnable = AdmissionDdiSystemDisplayEnable;
  Initialization->DxgkDdiSystemDisplayWrite = AdmissionDdiSystemDisplayWrite;
}

_Use_decl_annotations_ VOID AdmissionBugcheckDisplayMap(ADMISSION_CONTEXT *Context) {
  const DXGK_DISPLAY_INFORMATION *post = &Context->PostDisplayInformation;
  if (!AdmissionBugcheckOn || Context->BugcheckSurface != NULL ||
      post->Width == 0u || post->Height == 0u || post->Pitch / 4u < post->Width)
    return;
  if (AdmissionPostSurfaceMap((ULONGLONG)post->PhysicAddress.QuadPart,
                              (ULONGLONG)post->Pitch * post->Height,
                              &Context->BugcheckSurface) != ADMISSION_STOP_FILL_DONE)
    Context->BugcheckSurface = NULL;
}

_Use_decl_annotations_ VOID AdmissionBugcheckDisplayUnmap(ADMISSION_CONTEXT *Context) {
  PVOID surface = Context->BugcheckSurface;
  Context->BugcheckSurface = NULL;
  if (surface != NULL)
    MmUnmapIoSpace(surface, (SIZE_T)Context->PostDisplayInformation.Pitch *
                                Context->PostDisplayInformation.Height);
}

static APPLE_AGX_SCANOUT_BOOL AdmissionBugcheckPause(void *Context) {
  UNREFERENCED_PARAMETER(Context);
  KeStallExecutionProcessor(ADMISSION_BUGCHECK_STALL_US);
  return APPLE_AGX_SCANOUT_TRUE;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiSystemDisplayEnable(
    PVOID MiniportDeviceContext, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
    PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS Flags, UINT *Width, UINT *Height,
    D3DDDIFORMAT *ColorFormat) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  APPLE_AGX_SCANOUT_CLIENT client;
  UNREFERENCED_PARAMETER(TargetId); /* one panel, always connected */
  UNREFERENCED_PARAMETER(Flags);
  if (context == NULL || Width == NULL || Height == NULL || ColorFormat == NULL ||
      context->BugcheckSurface == NULL ||
      !AdmissionScanoutClientCopy(context, &client))
    return STATUS_NOT_SUPPORTED;
  client.Io.Pause = AdmissionBugcheckPause;
  if (AppleAgxBugcheckTakeOver(&client, ADMISSION_BUGCHECK_MAX_POLLS) !=
      AppleAgxScanoutOk)
    return STATUS_UNSUCCESSFUL;
  RtlZeroMemory(context->BugcheckSurface,
                (SIZE_T)context->PostDisplayInformation.Pitch *
                    context->PostDisplayInformation.Height);
  KeMemoryBarrier();
  *Width = context->PostDisplayInformation.Width;
  *Height = context->PostDisplayInformation.Height;
  *ColorFormat = D3DDDIFMT_A8R8G8B8;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ VOID AdmissionDdiSystemDisplayWrite(
    PVOID MiniportDeviceContext, PVOID Source, UINT SourceWidth,
    UINT SourceHeight, UINT SourceStride, UINT PositionX, UINT PositionY) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  APPLE_AGX_BUGCHECK_SURFACE surface;
  if (context == NULL || context->BugcheckSurface == NULL)
    return;
  surface.Pixels = (volatile unsigned char *)context->BugcheckSurface;
  surface.Width = context->PostDisplayInformation.Width;
  surface.Height = context->PostDisplayInformation.Height;
  surface.Pitch = context->PostDisplayInformation.Pitch;
  AppleAgxBugcheckWrite(&surface, (const unsigned char *)Source, SourceWidth,
                        SourceHeight, SourceStride, PositionX, PositionY);
  KeMemoryBarrier();
}
