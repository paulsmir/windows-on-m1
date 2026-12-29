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

/* Windows created the device of a GDI context itself and does not allow a
 * submission on it to fail (bugcheck 0x119, parameter 1 = 2). A job the GPU
 * cannot take is drawn by the CPU, in fence order; nothing here waits, and a
 * CPU job ends after this time whatever it still had to draw. */
#define ADMISSION_GDI_CPU_LIMIT_MS 1000
/* It holds the graph lock for one slice at a time, then leaves this gap. */
#define ADMISSION_GDI_CPU_SLICE_US 2000
#define ADMISSION_GDI_CPU_GAP_US 50u
#define ADMISSION_GDI_LOST_PIXELS 1u  /* AdmissionGdiJobCpuPixelsLost */
#define ADMISSION_GDI_LOST_CONTEXT 2u /* no process, or stale tables */
#define ADMISSION_GDI_LOST_QUEUE 3u   /* queue full, or the adapter stops */
#define ADMISSION_GDI_LOST_OTHER 4u   /* a submission that is no GDI job */
#define ADMISSION_GDI_LOST_DROPPED 5u /* the firmware dropped it (GPU fault) */

/* Receipt Wom1GdiJobs (registry, at most every 2 s): counters by index. */
enum {
  AdmissionGdiJobRenders = 0,   /* DxgkDdiRenderGdi calls */
  AdmissionGdiJobPasses,        /* ... that ended with "buffer full" */
  AdmissionGdiJobQueued,        /* GPU jobs */
  AdmissionGdiJobEmpty,         /* nothing to draw: fence only */
  AdmissionGdiJobLost,          /* not drawn, or not all of it */
  AdmissionGdiJobLostWhy,       /* last ADMISSION_GDI_LOST_* */
  AdmissionGdiJobRejected,      /* not accepted (Windows would stop): 0 */
  AdmissionGdiJobRefused,       /* commands or rects skipped */
  AdmissionGdiJobRefusedWhy,    /* last APPLE_AGX_GDI_REFUSED_*, | op << 16 */
  AdmissionGdiJobSkipped,       /* operations the GPU could not reach */
  AdmissionGdiJobOverlapped,    /* same surface, overlapping rects */
  AdmissionGdiJobOperations,    /* 1 << DXGK_RENDERKM_OPERATION */
  AdmissionGdiJobArena,         /* last arena predicate */
  AdmissionGdiJobArenaStatus,
  AdmissionGdiJobCpu,           /* drawn by the CPU instead */
  AdmissionGdiJobCpuWhy,        /* last reason (1..9, as Wom1G2PresentPath) */
  AdmissionGdiJobCpuPixelsLost, /* out of its reach too, or out of time */
  AdmissionGdiJobDeferred,      /* came during a preemption: Windows repeats it */
  AdmissionGdiJobCounters
};

/* The bounce arena (apple_agx_gdi_job.h, APPLE_AGX_GDI_BOUNCE). One for each
 * process with a GDI context, made with the context, at most this many: a
 * fixed 64 MiB. A process without one draws such jobs with the CPU. */
#define ADMISSION_GDI_BOUNCE_ARENAS 4u
/* Surface pages mapped by the CPU at a time. */
#define ADMISSION_GDI_BOUNCE_WINDOW_BYTES 0x40000u

/* Receipt Wom1GdiBounce (written with Wom1GdiJobs): counters by index. */
enum {
  AdmissionGdiBounceArenas = 0,  /* existing now */
  AdmissionGdiBounceArenaWhy,    /* last refusal: 1 all taken, 2 no pages,
                                  * 3 leaf table, 4 not mapped */
  AdmissionGdiBounceJobs,        /* GPU jobs that ran through an arena */
  AdmissionGdiBounceJobsOut,     /* ... that wrote back */
  AdmissionGdiBounceRowsIn, AdmissionGdiBounceKiBIn, AdmissionGdiBounceUsIn,
  AdmissionGdiBounceUsInMax,
  AdmissionGdiBounceRowsOut, AdmissionGdiBounceKiBOut, AdmissionGdiBounceUsOut,
  AdmissionGdiBounceUsOutMax,
  AdmissionGdiBounceNoArena,     /* fell back to the CPU: no arena, */
  AdmissionGdiBounceNoRoom,      /* the job is larger than the arena, */
  AdmissionGdiBounceNoCopy,      /* or a page could not be read */
  AdmissionGdiBounceLost,        /* results not written back */
  AdmissionGdiBounceKiBSpan,     /* KiBIn, had every segment been copied whole */
  AdmissionGdiBounceUsMapIn,     /* of UsIn: finding and mapping the pages */
  AdmissionGdiBounceCounters
};

#endif
