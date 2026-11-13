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

/* Bit t of a target mask is target t. */
#define ADMISSION_DISPLAY_ALL_MASK(Count) \
  ((Count) >= 32u ? 0xFFFFFFFFu : ((1u << (Count)) - 1u))

typedef struct _ADMISSION_DISPLAY_BINDING {
  unsigned int Count;
  /* C6 step 3: targets that may carry a path (connected displays). */
  unsigned int ConnectedMask;
  unsigned int SourceToTarget[ADMISSION_MAX_DISPLAYS];
} ADMISSION_DISPLAY_BINDING;

/* Count displays (clamped to 1..ADMISSION_MAX_DISPLAYS), all connected,
 * source i on target i. */
void AdmissionDisplayBindingIdentity(ADMISSION_DISPLAY_BINDING *Binding,
                                     unsigned int Count);
/* The target source Source is bound to, or ADMISSION_DISPLAY_UNBOUND (also
 * for a source id at or beyond Count). */
unsigned int AdmissionDisplayBindingTarget(
    const ADMISSION_DISPLAY_BINDING *Binding, unsigned int Source);

/* C6 step 3: a VidPN topology checked path by path into a candidate
 * binding.  Supported: every source on at most one target (no clone), every
 * target carrying at most one source, ids below Count, targets connected;
 * any subset of the displays (extend, any single display, none). */
#define ADMISSION_TOPOLOGY_OK 0u
#define ADMISSION_TOPOLOGY_SOURCE_RANGE 1u  /* source id at or beyond Count */
#define ADMISSION_TOPOLOGY_TARGET_RANGE 2u  /* target id at or beyond Count */
#define ADMISSION_TOPOLOGY_TARGET_ABSENT 3u /* target not connected */
#define ADMISSION_TOPOLOGY_CLONE 4u         /* source already on a target */
#define ADMISSION_TOPOLOGY_TARGET_SHARED 5u /* target already has a source */

/* An empty candidate: Count displays, ConnectedMask, no path. */
void AdmissionDisplayTopologyBegin(ADMISSION_DISPLAY_BINDING *Candidate,
                                   unsigned int Count,
                                   unsigned int ConnectedMask);
/* Adds the path Source -> Target; ADMISSION_TOPOLOGY_OK or the reason it
 * cannot be part of a supported topology (the candidate is unchanged). */
unsigned int AdmissionDisplayTopologyAdd(ADMISSION_DISPLAY_BINDING *Candidate,
                                         unsigned int Source,
                                         unsigned int Target);
/* Paths in the candidate. */
unsigned int AdmissionDisplayTopologyPaths(
    const ADMISSION_DISPLAY_BINDING *Candidate);
/* Commits Source -> Target into a binding (a source that drove Target
 * before is unbound); 1 on success, 0 for ids beyond the count. */
unsigned int AdmissionDisplayBindingSet(ADMISSION_DISPLAY_BINDING *Binding,
                                        unsigned int Source,
                                        unsigned int Target);

#endif
