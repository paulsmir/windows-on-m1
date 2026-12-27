/* The GDI bounce arena in the replay shims: its types as in
 * gpuva_g3_private.h, and stand-ins for the functions that need Windows'
 * memory manager (the real ones run in test_gdi_bounce_copy.py). */
#ifndef GDI_BOUNCE_REPLAY_H
#define GDI_BOUNCE_REPLAY_H
#include "apple_agx_gdi_job.h"
#include "apple_agx_g3_tvb.h"
#define ADMISSION_G3_PRIVATE_LEAVES (2u + APPLE_AGX_G3_TVB_LEAVES)
struct _ADMISSION_G3_PROCESS;
struct _ADMISSION_RENDER_CONTEXT;
typedef struct _ADMISSION_G3_GDI_BOUNCE {
  unsigned Fence;
  struct _ADMISSION_G3_PROCESS *Process;
  struct _ADMISSION_RENDER_CONTEXT *Context;
  APPLE_AGX_GDI_BOUNCE Plan;
} ADMISSION_G3_GDI_BOUNCE;
#define GDI_BOUNCE_PROCESS_FIELDS \
  unsigned long long BounceVa, BounceLeafIpa; \
  APPLE_AGX_G3_PRIVATE_EXTENT BounceLeafTable; \
  void *BounceMemory; \
  unsigned char BounceMapped, BounceRefused;
#endif
#if defined(GDI_BOUNCE_STUBS) && !defined(GDI_BOUNCE_STUBS_MADE)
#define GDI_BOUNCE_STUBS_MADE
/* An arena only where a test asks for one. */
static int gdi_bounce_arena, gdi_bounce_copy_fails, gdi_bounce_poisons;
static unsigned gdi_bounce_in, gdi_bounce_out;
static BOOLEAN AdmissionG3GdiBounceMapLocked(ADMISSION_G3_PROCESS *p) {
  if (gdi_bounce_arena) p->BounceVa = 0x1210000000ULL;
  return gdi_bounce_arena ? TRUE : FALSE;
}
static BOOLEAN AdmissionG3GdiBounceCopyLocked(ADMISSION_G3_STATE *state,
    ADMISSION_RENDER_CONTEXT *context, const APPLE_AGX_GDI_JOB *job,
    const APPLE_AGX_GDI_BOUNCE *plan, BOOLEAN out) {
  assert(!job == !!out);
  assert(plan->Count && (!out || (plan->Out && state->GdiBounce.Fence)));
  if (gdi_bounce_copy_fails) return FALSE;
  if (out) ++gdi_bounce_out; else ++gdi_bounce_in;
  /* The lock was given up on the way: an update may have been refused. */
  if (gdi_bounce_poisons)
    ((ADMISSION_G3_PROCESS *)context->GpuvaG3Process)->Poisoned = TRUE;
  return TRUE;
}
#endif
