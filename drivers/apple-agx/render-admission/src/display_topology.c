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
  Binding->ConnectedMask = ADMISSION_DISPLAY_ALL_MASK(Count);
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

void AdmissionDisplayTopologyBegin(ADMISSION_DISPLAY_BINDING *Candidate,
                                   unsigned int Count,
                                   unsigned int ConnectedMask) {
  unsigned int index;
  if (Candidate == 0)
    return;
  if (Count > ADMISSION_MAX_DISPLAYS)
    Count = ADMISSION_MAX_DISPLAYS;
  Candidate->Count = Count;
  Candidate->ConnectedMask = ConnectedMask & ADMISSION_DISPLAY_ALL_MASK(Count);
  for (index = 0u; index < ADMISSION_MAX_DISPLAYS; ++index)
    Candidate->SourceToTarget[index] = ADMISSION_DISPLAY_UNBOUND;
}

unsigned int AdmissionDisplayTopologyAdd(ADMISSION_DISPLAY_BINDING *Candidate,
                                         unsigned int Source,
                                         unsigned int Target) {
  unsigned int index;
  if (Candidate == 0 || Source >= Candidate->Count ||
      Source >= ADMISSION_MAX_DISPLAYS)
    return ADMISSION_TOPOLOGY_SOURCE_RANGE;
  if (Target >= Candidate->Count || Target >= ADMISSION_MAX_DISPLAYS)
    return ADMISSION_TOPOLOGY_TARGET_RANGE;
  if ((Candidate->ConnectedMask & (1u << Target)) == 0u)
    return ADMISSION_TOPOLOGY_TARGET_ABSENT;
  if (Candidate->SourceToTarget[Source] != ADMISSION_DISPLAY_UNBOUND)
    return ADMISSION_TOPOLOGY_CLONE;
  for (index = 0u; index < Candidate->Count; ++index)
    if (Candidate->SourceToTarget[index] == Target)
      return ADMISSION_TOPOLOGY_TARGET_SHARED;
  Candidate->SourceToTarget[Source] = Target;
  return ADMISSION_TOPOLOGY_OK;
}

unsigned int AdmissionDisplayTopologyPaths(
    const ADMISSION_DISPLAY_BINDING *Candidate) {
  unsigned int index, paths = 0u;
  if (Candidate == 0)
    return 0u;
  for (index = 0u; index < Candidate->Count && index < ADMISSION_MAX_DISPLAYS;
       ++index)
    if (Candidate->SourceToTarget[index] != ADMISSION_DISPLAY_UNBOUND)
      ++paths;
  return paths;
}

unsigned int AdmissionDisplayBindingSet(ADMISSION_DISPLAY_BINDING *Binding,
                                        unsigned int Source,
                                        unsigned int Target) {
  unsigned int index;
  if (Binding == 0 || Source >= Binding->Count ||
      Source >= ADMISSION_MAX_DISPLAYS || Target >= Binding->Count)
    return 0u;
  for (index = 0u; index < Binding->Count && index < ADMISSION_MAX_DISPLAYS;
       ++index)
    if (index != Source && Binding->SourceToTarget[index] == Target)
      Binding->SourceToTarget[index] = ADMISSION_DISPLAY_UNBOUND;
  Binding->SourceToTarget[Source] = Target;
  return 1u;
}
