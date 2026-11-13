#ifndef APPLE_AGX_DISPLAY_TOPOLOGY_H
#define APPLE_AGX_DISPLAY_TOPOLOGY_H

/* C6 step 1: the display set of one adapter and its source-to-target
 * binding.  Pure (host-tested, no kernel types).
 *
 * One display = one video present target = one child; its target id and
 * child uid are its index in the adapter's Display[] array.  The adapter
 * exposes as many sources as displays (dispmprt.h: the source and child
 * counts are fixed at StartDevice).  SourceToTarget[s] is the target that
 * source s scans out on, or ADMISSION_DISPLAY_UNBOUND.  Count is the run-time
 * number of displays (1 while the adapter has one broker instance); every
 * array is sized by the compile-time ADMISSION_MAX_DISPLAYS. */

#define ADMISSION_MAX_DISPLAYS 4u
#define ADMISSION_DISPLAY_UNBOUND 0xFFFFFFFFu

typedef struct _ADMISSION_DISPLAY_BINDING {
  unsigned int Count;
  unsigned int SourceToTarget[ADMISSION_MAX_DISPLAYS];
} ADMISSION_DISPLAY_BINDING;

/* Count displays (clamped to 1..ADMISSION_MAX_DISPLAYS), source i on
 * target i. */
void AdmissionDisplayBindingIdentity(ADMISSION_DISPLAY_BINDING *Binding,
                                     unsigned int Count);
/* The target source Source is bound to, or ADMISSION_DISPLAY_UNBOUND (also
 * for a source id at or beyond Count). */
unsigned int AdmissionDisplayBindingTarget(
    const ADMISSION_DISPLAY_BINDING *Binding, unsigned int Source);

#endif
