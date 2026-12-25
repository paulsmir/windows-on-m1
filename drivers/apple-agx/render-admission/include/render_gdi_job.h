#ifndef RENDER_GDI_JOB_H
#define RENDER_GDI_JOB_H
#include "apple_agx_gdi_job.h"

/* Every command of DXGK_RENDERKM_COMMAND reaches the GPU through
 * DxgkDdiRenderGdi: the caps of GDI acceleration may be reported. */
#define ADMISSION_GDI_RENDER_IMPLEMENTED 1

/* One DMA buffer of DxgkDdiRenderGdi: the job, by value, in the buffer's
 * private data. A resubmission (preemption) finds it unchanged. */
#define ADMISSION_GDI_SUBMISSION_MAGIC 0x53494447u /* "GDIS" */
typedef struct _ADMISSION_GDI_SUBMISSION {
  unsigned int Magic, Bytes;
  unsigned long long ContextToken;
  APPLE_AGX_GDI_JOB Job; /* OpCount 0: nothing to draw */
} ADMISSION_GDI_SUBMISSION;

/* Receipt Wom1GdiJobs (registry, at most every 2 s): counters by index. */
enum {
  AdmissionGdiJobRenders = 0,   /* DxgkDdiRenderGdi calls */
  AdmissionGdiJobPasses,        /* ... that ended with "buffer full" */
  AdmissionGdiJobQueued,        /* GPU jobs */
  AdmissionGdiJobEmpty,         /* nothing to draw: fence only */
  AdmissionGdiJobLost,          /* could not be queued: fence only */
  AdmissionGdiJobLostWhy,       /* last reason (1..8, as Wom1G2PresentPath) */
  AdmissionGdiJobRejected,      /* failed after its fence was claimed */
  AdmissionGdiJobRefused,       /* commands or rects skipped */
  AdmissionGdiJobRefusedWhy,    /* last APPLE_AGX_GDI_REFUSED_*, | op << 16 */
  AdmissionGdiJobSkipped,       /* operations without a mapped surface */
  AdmissionGdiJobOverlapped,    /* same surface, overlapping rects */
  AdmissionGdiJobOperations,    /* 1 << DXGK_RENDERKM_OPERATION */
  AdmissionGdiJobArena,         /* last arena predicate */
  AdmissionGdiJobArenaStatus,
  AdmissionGdiJobCounters
};

#endif
