#include "render_admission.h"
#include <TraceLoggingProvider.h>
#include "render_etw.h"

/* The handle and its storage are in the default (nonpaged) data and const
 * segments of this file: no data_seg/const_seg pragma applies here. */
TRACELOGGING_DEFINE_PROVIDER(AdmissionEtwProvider, ADMISSION_ETW_PROVIDER_NAME,
    (0x16ed8006, 0x3c68, 0x5e2f, 0xb2, 0xd9, 0xd8, 0x72, 0x95, 0x37, 0x1a, 0x1b));

/* Registering a registered handle is "a serious error" (header): DriverEntry
 * and the unload each run once per image, the flag keeps it so. */
static LONG AdmissionEtwRegistered;

_IRQL_requires_max_(PASSIVE_LEVEL)
void AdmissionEtwRegister(void) {
  if (InterlockedCompareExchange(&AdmissionEtwRegistered, 1, 0) != 0)
    return;
  (void)TraceLoggingRegister(AdmissionEtwProvider);
}

_IRQL_requires_max_(PASSIVE_LEVEL)
void AdmissionEtwUnregister(void) {
  if (InterlockedCompareExchange(&AdmissionEtwRegistered, 0, 1) != 1)
    return;
  TraceLoggingUnregister(AdmissionEtwProvider);
}

int AdmissionEtwJobTimingEnabled(void) {
  return TraceLoggingProviderEnabled(AdmissionEtwProvider,
             (UCHAR)ADMISSION_ETW_LEVEL, ADMISSION_ETW_KEYWORD_JOB_TIMING)
             ? 1 : 0;
}

_IRQL_requires_max_(PASSIVE_LEVEL)
void AdmissionEtwJobDone(const ADMISSION_ETW_JOB *Job) {
  const ADMISSION_JOB_TIMING_SLOT *s;
  if (Job == NULL)
    return;
  s = &Job->Slot;
  TraceLoggingWrite(AdmissionEtwProvider, "JobDone",
      TraceLoggingLevel(ADMISSION_ETW_LEVEL),
      TraceLoggingKeyword(ADMISSION_ETW_KEYWORD_JOB_TIMING),
      TraceLoggingUInt32(s->Fence, "Fence"),
      TraceLoggingUInt32(s->ProcessId, "ProcessId"),
      TraceLoggingUInt32(s->DmaBytes, "DmaBytes"),
      TraceLoggingUInt32(s->DelayCount, "DelayCount"),
      TraceLoggingUInt64(s->ContextToken, "ContextToken"),
      TraceLoggingUInt64(s->TargetBytes, "TargetBytes"),
      TraceLoggingUInt64FixedArray(s->Qpc, ADMISSION_JOB_PHASE_COUNT, "Qpc"),
      TraceLoggingUInt64(s->FirmwareTaStart, "FwTaStart"),
      TraceLoggingUInt64(s->FirmwareTaEnd, "FwTaEnd"),
      TraceLoggingUInt64(s->Firmware3dStart, "FwPstate3dStart"),
      TraceLoggingUInt64(s->Firmware3dEnd, "FwPstate3dEnd"),
      TraceLoggingUInt32(s->FirmwareValid, "FirmwareValid"),
      TraceLoggingUInt32(s->CpuBuild, "CpuBuild"),
      TraceLoggingUInt32(s->CpuComplete, "CpuComplete"),
      TraceLoggingUInt32(s->Flags, "Flags"),
      TraceLoggingUInt32(s->AheadRefusals, "AheadRefusals"),
      TraceLoggingUInt64FixedArray(s->Sub, ADMISSION_JOB_SUB_COUNT, "Sub"),
      TraceLoggingUInt64(s->FirmwareStamp3dStart, "FwStamp3dStart"),
      TraceLoggingUInt64(s->FirmwareStamp3dEnd, "FwStamp3dEnd"),
      TraceLoggingUInt64(s->FirmwareStampBlockStart, "FwBlockStart"),
      TraceLoggingUInt64(s->FirmwareStampBlockEnd, "FwBlockEnd"),
      TraceLoggingUInt32(s->FirmwareStamps, "FirmwareStamps"),
      TraceLoggingUInt64(Job->IsrQpc, "IsrQpc"),
      TraceLoggingUInt64(Job->DpcQpc, "DpcQpc"),
      TraceLoggingUInt32(Job->Completion, "Completion"),
      TraceLoggingUInt32(Job->JobInfo, "JobInfo"),
      TraceLoggingUInt64(Job->QpcFrequency, "QpcFrequency"));
}
