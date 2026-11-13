#include "display_topology.h"

void AdmissionDisplayBindingIdentity(ADMISSION_DISPLAY_BINDING *Binding,
                                     unsigned int Count) {
  unsigned int index;
  if (Binding == 0)
    return;
  if (Count == 0u)
    Count = 1u;
  if (Count > ADMISSION_MAX_DISPLAYS)
    Count = ADMISSION_MAX_DISPLAYS;
  Binding->Count = Count;
  for (index = 0u; index < ADMISSION_MAX_DISPLAYS; ++index)
    Binding->SourceToTarget[index] =
        index < Count ? index : ADMISSION_DISPLAY_UNBOUND;
}

unsigned int AdmissionDisplayBindingTarget(
    const ADMISSION_DISPLAY_BINDING *Binding, unsigned int Source) {
  unsigned int target;
  if (Binding == 0 || Source >= Binding->Count ||
      Source >= ADMISSION_MAX_DISPLAYS)
    return ADMISSION_DISPLAY_UNBOUND;
  target = Binding->SourceToTarget[Source];
  return target < Binding->Count ? target : ADMISSION_DISPLAY_UNBOUND;
}
