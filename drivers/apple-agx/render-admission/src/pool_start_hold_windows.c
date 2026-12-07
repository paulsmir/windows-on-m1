#include <ntifs.h>

/* Start-bound hold backstop (pool_start_hold.h, Wom1PoolStartHold): does the
 * hold's owner still exist? Kept in its own file because PsLookupProcessByProcessId
 * is declared by ntifs.h, which must precede ntddk.h (render_admission.h).
 * Microsoft Learn (PsLookupProcessByProcessId): IRQL <= APC_LEVEL; the caller
 * holds the pool fast mutex (APC_LEVEL). A successful lookup takes a reference
 * that must be dropped with ObDereferenceObject. The documentation does not
 * say whether an exited process whose object is still referenced is found, so
 * this is a backstop only: DxgkDdiDestroyProcess is the primary end. */
_IRQL_requires_max_(APC_LEVEL)
int AdmissionPoolHoldOwnerAlive(unsigned int Pid) {
  PEPROCESS process = NULL;
  if (!NT_SUCCESS(PsLookupProcessByProcessId(ULongToHandle(Pid), &process)))
    return 0;
  ObDereferenceObject(process);
  return 1;
}
