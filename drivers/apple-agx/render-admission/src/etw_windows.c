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
