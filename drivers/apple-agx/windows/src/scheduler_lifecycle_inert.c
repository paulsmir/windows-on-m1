#include "apple_agx_driver.h"

/*
 * Link-isolated lifecycle qualification scheduler contract.  This object
 * deliberately contains no backend, ASC, UAT, queue, or firmware reference.
 * It preserves the mandatory WDDM callback surface while refusing command
 * admission and keeping status/debug queries deterministic and hardware inert.
 */

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, AppleAgxDdiQueryDependentEngineGroup)
#pragma alloc_text(PAGE, AppleAgxDdiCollectDbgInfo)
#pragma alloc_text(PAGE, AppleAgxDdiResetFromTimeout)
#pragma alloc_text(PAGE, AppleAgxDdiRestartFromTimeout)
#endif

_Use_decl_annotations_ NTSTATUS AppleAgxDdiResetFromTimeout(HANDLE Adapter) {
  UNREFERENCED_PARAMETER(Adapter);
  PAGED_CODE();
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiRestartFromTimeout(HANDLE Adapter) {
  UNREFERENCED_PARAMETER(Adapter);
  PAGED_CODE();
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiSubmitCommand(
    HANDLE Adapter, const DXGKARG_SUBMITCOMMAND *SubmitCommand) {
  UNREFERENCED_PARAMETER(Adapter);
  UNREFERENCED_PARAMETER(SubmitCommand);
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryCurrentFence(
    HANDLE Adapter, DXGKARG_QUERYCURRENTFENCE *CurrentFence) {
  UNREFERENCED_PARAMETER(Adapter);
  if (CurrentFence == NULL)
    return STATUS_INVALID_PARAMETER;
  CurrentFence->CurrentFence = 0u;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiPreemptCommand(
    HANDLE Adapter, const DXGKARG_PREEMPTCOMMAND *PreemptCommand) {
  UNREFERENCED_PARAMETER(Adapter);
  UNREFERENCED_PARAMETER(PreemptCommand);
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryDependentEngineGroup(
    HANDLE Adapter, DXGKARG_QUERYDEPENDENTENGINEGROUP *DependentGroup) {
  UNREFERENCED_PARAMETER(Adapter);
  PAGED_CODE();
  if (DependentGroup == NULL)
    return STATUS_INVALID_PARAMETER;
  DependentGroup->DependentNodeOrdinalMask = 1ULL;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryEngineStatus(
    HANDLE Adapter, DXGKARG_QUERYENGINESTATUS *EngineStatus) {
  UNREFERENCED_PARAMETER(Adapter);
  if (EngineStatus == NULL || EngineStatus->NodeOrdinal != 0u ||
      EngineStatus->EngineOrdinal != 0u)
    return STATUS_INVALID_PARAMETER;
  EngineStatus->EngineStatus.Value = 0u;
  EngineStatus->EngineStatus.Responsive = 1u;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiResetEngine(
    HANDLE Adapter, DXGKARG_RESETENGINE *ResetEngine) {
  UNREFERENCED_PARAMETER(Adapter);
  if (ResetEngine == NULL || ResetEngine->NodeOrdinal != 0u ||
      ResetEngine->EngineOrdinal != 0u)
    return STATUS_INVALID_PARAMETER;
  ResetEngine->LastAbortedFenceId = 0u;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiCollectDbgInfo(
    HANDLE Adapter, const DXGKARG_COLLECTDBGINFO *CollectDbgInfo) {
  UNREFERENCED_PARAMETER(Adapter);
  PAGED_CODE();
  if (CollectDbgInfo == NULL ||
      (CollectDbgInfo->BufferSize != 0u && CollectDbgInfo->pBuffer == NULL))
    return STATUS_INVALID_PARAMETER;
  if (CollectDbgInfo->BufferSize != 0u)
    RtlZeroMemory(CollectDbgInfo->pBuffer, CollectDbgInfo->BufferSize);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiGetNodeMetadata(
    HANDLE Adapter, UINT NodeOrdinal, DXGKARG_GETNODEMETADATA *NodeMetadata) {
  static const WCHAR name[] = L"Apple AGX lifecycle qualification";
  UINT index;

  UNREFERENCED_PARAMETER(Adapter);
  if (NodeMetadata == NULL || NodeOrdinal != 0u)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(NodeMetadata, sizeof(*NodeMetadata));
  NodeMetadata->EngineType = DXGK_ENGINE_TYPE_3D;
  for (index = 0u;
       index + 1u < RTL_NUMBER_OF(NodeMetadata->FriendlyName) && name[index];
       ++index)
    NodeMetadata->FriendlyName[index] = name[index];
  NodeMetadata->FriendlyName[index] = L'\0';
  return STATUS_SUCCESS;
}
