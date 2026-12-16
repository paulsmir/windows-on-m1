/* T8 E4 Submit event, off: the definitions for link targets that compile
 * umd_gpuva_windows.c without umd.c (the x86 OpenGL ICD, UmdContractTest).
 * They register no AppleAgx.Umd provider, so they write no Submit event:
 * Begin returns 0 and AdmissionUmdEtwSubmit then does nothing (umd.c's
 * contract). tests/test_etw_submit.py keeps every such target linkable. */
#include <windows.h>

unsigned long long AdmissionUmdEtwSubmitBegin(void) { return 0; }

void AdmissionUmdEtwSubmit(unsigned long long Begin, const void *Device,
                           unsigned int Sequence, unsigned int Touch,
                           long Status, unsigned int CommandBytes,
                           const void *PrivateData, unsigned int PrivateBytes) {
  UNREFERENCED_PARAMETER(Begin);
  UNREFERENCED_PARAMETER(Device);
  UNREFERENCED_PARAMETER(Sequence);
  UNREFERENCED_PARAMETER(Touch);
  UNREFERENCED_PARAMETER(Status);
  UNREFERENCED_PARAMETER(CommandBytes);
  UNREFERENCED_PARAMETER(PrivateData);
  UNREFERENCED_PARAMETER(PrivateBytes);
}
