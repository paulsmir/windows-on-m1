#ifndef APPLE_AGX_GDI_JOB_H
#define APPLE_AGX_GDI_JOB_H

/* GDI hardware acceleration: the commands of DxgkDdiRenderGdi
 * (DXGK_RENDERKM_COMMAND) as AGX compute jobs.
 *
 *   command buffer --AppleAgxGdiTranslate--> APPLE_AGX_GDI_JOB (no pointers,
 *   kept in the DMA buffer's private data) --AppleAgxGdiJobBuild--> CDM
 *   stream in the process's GDI arena, written by the worker.
 *
 * Every surface is linear. One launch writes one destination sub-rect (a
 * large monochrome reduction takes several) and ends with the CDM barrier,
 * so commands take effect in order. A job has a fixed bound of commands,
 * rects and launches; what does not fit continues in the next DMA buffer
 * through the DDI's MultipassOffset.
 *
 * DxgkDdiRenderGdi may return nothing but success or "DMA buffer full"
 * (every other status bugchecks). So translation never fails: a command that
 * contradicts the WDK text is skipped and counted (Refused, RefusedReason).
 *
 * Arena (inside the USC window, CPU-visible to the KMD):
 *   [0x00000) kernels, one 4 KiB slot each   [0x10000) CDM stream
 *   [0x18000) per launch arguments and USC words
 *   [0x40000) CDM context-store buffer */

#include "apple_agx_cdm.h"

#define APPLE_AGX_GDI_KERNEL_SLOT_BYTES 0x1000u
#define APPLE_AGX_GDI_STREAM_OFFSET 0x10000u
#define APPLE_AGX_GDI_BLOCKS_OFFSET 0x18000u
#define APPLE_AGX_GDI_BLOCK_BYTES 256u
#define APPLE_AGX_GDI_PREEMPT_OFFSET 0x40000u
#define APPLE_AGX_GDI_PREEMPT_BYTES 0x10000u
#define APPLE_AGX_GDI_ARENA_BYTES 0x50000u

#define APPLE_AGX_GDI_JOB_MAX_OPS 32u
#define APPLE_AGX_GDI_JOB_MAX_RECTS 128u
#define APPLE_AGX_GDI_JOB_MAX_LAUNCHES 512u
#define APPLE_AGX_GDI_MAX_EXTENT 16384u
/* 256 gamma entries, then 256 of the inverse. */
#define APPLE_AGX_GDI_GAMMA_ROW_BYTES 512u
/* Source pixels one invocation of a monochrome reduction reads at most. */
#ifndef APPLE_AGX_GDI_COMBINE_PIXELS
#define APPLE_AGX_GDI_COMBINE_PIXELS 0x80000u
#endif

/* The layout of DXGK_RENDERKM_COMMAND on a 64-bit system
 * (gdi_windows.c asserts every offset against the WDK). */
typedef struct { int Left, Top, Right, Bottom; } APPLE_AGX_GDI_JOB_RECT;

typedef struct {
  APPLE_AGX_GDI_JOB_RECT Src, Dst;
  unsigned int SrcIndex, DstIndex, NumSubRects;
  const APPLE_AGX_GDI_JOB_RECT *SubRects;
  unsigned short Rop, Rop3;
  unsigned int SrcPitch, DstPitch;
} APPLE_AGX_GDI_CMD_BITBLT;

typedef struct {
  APPLE_AGX_GDI_JOB_RECT Dst;
  unsigned int DstIndex, NumSubRects;
  const APPLE_AGX_GDI_JOB_RECT *SubRects;
  unsigned int Color;
  unsigned short Rop, Rop3;
} APPLE_AGX_GDI_CMD_COLORFILL;

typedef struct {
  APPLE_AGX_GDI_JOB_RECT Src, Dst;
  unsigned int SrcIndex, DstIndex, NumSubRects;
  const APPLE_AGX_GDI_JOB_RECT *SubRects;
  unsigned char SourceConstantAlpha, SourceHasAlpha;
  unsigned int SrcPitch;
} APPLE_AGX_GDI_CMD_ALPHABLEND;

typedef struct {
  APPLE_AGX_GDI_JOB_RECT Src, Dst;
  unsigned int DstIndex, SrcIndex, NumSubRects;
  const APPLE_AGX_GDI_JOB_RECT *SubRects;
  unsigned int Flags; /* Mode:16, MirrorX:1, MirrorY:1 */
  unsigned int SrcPitch;
} APPLE_AGX_GDI_CMD_STRETCHBLT;

typedef struct {
  APPLE_AGX_GDI_JOB_RECT Src, Dst;
  unsigned int SrcIndex, DstIndex, Color, NumSubRects;
  const APPLE_AGX_GDI_JOB_RECT *SubRects;
  unsigned int Flags; /* HonorAlpha:1 */
  unsigned int SrcPitch;
} APPLE_AGX_GDI_CMD_TRANSPARENTBLT;

typedef struct {
  APPLE_AGX_GDI_JOB_RECT Dst;
  unsigned int TmpIndex, GammaIndex, AlphaIndex, DstIndex;
  int DstToAlphaOffsetX, DstToAlphaOffsetY;
  unsigned int Color, Gamma, NumSubRects;
  const APPLE_AGX_GDI_JOB_RECT *SubRects;
  unsigned int AlphaPitch, Color2;
} APPLE_AGX_GDI_CMD_CLEARTYPE;

typedef struct {
  unsigned int OpCode, CommandSize;
  union {
    APPLE_AGX_GDI_CMD_BITBLT BitBlt;
    APPLE_AGX_GDI_CMD_COLORFILL ColorFill;
    APPLE_AGX_GDI_CMD_ALPHABLEND AlphaBlend;
    APPLE_AGX_GDI_CMD_STRETCHBLT StretchBlt;
    APPLE_AGX_GDI_CMD_TRANSPARENTBLT TransparentBlt;
    APPLE_AGX_GDI_CMD_CLEARTYPE ClearType;
  } u;
} APPLE_AGX_GDI_CMD;

enum {
  APPLE_AGX_GDI_OP_BITBLT = 1, APPLE_AGX_GDI_OP_COLORFILL = 2,
  APPLE_AGX_GDI_OP_ALPHABLEND = 3, APPLE_AGX_GDI_OP_STRETCHBLT = 4,
  APPLE_AGX_GDI_OP_ESCAPE = 5, APPLE_AGX_GDI_OP_TRANSPARENTBLT = 6,
  APPLE_AGX_GDI_OP_CLEARTYPE = 7
};

typedef struct {
  unsigned long long Va;
  unsigned long long Bytes;            /* mapped at Va */
  unsigned int Pitch, Width, Height;   /* bytes, pixels */
  unsigned int BytesPerPixel;          /* 4, or 1 for A8 */
  /* STAGING_CPUVISIBLE and EXISTINGSYSMEM: the command's pitch counts. */
  unsigned int CommandPitch;
} APPLE_AGX_GDI_SURFACE_VIEW;

/* The surface at an allocation-list index; 0: there is none (or it is not
 * writable and Write is set). */
typedef int (*APPLE_AGX_GDI_SURFACE_LOOKUP)(void *Opaque, unsigned int Index,
                                            int Write,
                                            APPLE_AGX_GDI_SURFACE_VIEW *View);

typedef struct {
  unsigned int Kernel;                 /* APPLE_AGX_GDI_KERNEL_ID */
  unsigned int Mapping;                /* APPLE_AGX_GDI_MAP_* */
  unsigned int Mirror;                 /* bit 0 column, bit 1 row */
  unsigned int Parameters[4];
  unsigned long long Table;            /* ClearType gamma row, or 0 */
  APPLE_AGX_GDI_SURFACE_VIEW Source, Destination;
  APPLE_AGX_GDI_JOB_RECT SourceRect, DestinationRect;
  unsigned int FirstRect, RectCount;
  /* The launches run and touch nothing: the GPU cannot reach a surface now,
   * or the CPU drew the job. Decided last, right before the job starts. */
  unsigned int Skip;
} APPLE_AGX_GDI_JOB_OP;

enum {
  APPLE_AGX_GDI_MAP_NONE = 0,          /* no source */
  APPLE_AGX_GDI_MAP_OFFSET = 1,        /* 1:1, SourceRect gives the offset */
  APPLE_AGX_GDI_MAP_NEAREST = 2,       /* stretched, pixel centres */
  APPLE_AGX_GDI_MAP_COMBINE = 3        /* monochrome reduction */
};

#define APPLE_AGX_GDI_JOB_MAGIC 0x4a494447u /* "GDIJ" */
typedef struct {
  unsigned int Magic, OpCount, RectCount, LaunchCount;
  APPLE_AGX_GDI_JOB_OP Ops[APPLE_AGX_GDI_JOB_MAX_OPS];
  APPLE_AGX_GDI_JOB_RECT Rects[APPLE_AGX_GDI_JOB_MAX_RECTS];
} APPLE_AGX_GDI_JOB;

/* Why a command, or one of its rects, was skipped. */
enum {
  APPLE_AGX_GDI_REFUSED_STREAM = 1,    /* command size: the rest is lost */
  APPLE_AGX_GDI_REFUSED_OPCODE = 2,
  APPLE_AGX_GDI_REFUSED_ROP = 3,
  APPLE_AGX_GDI_REFUSED_SURFACE = 4,
  APPLE_AGX_GDI_REFUSED_FORMAT = 5,
  APPLE_AGX_GDI_REFUSED_RECT = 6,
  APPLE_AGX_GDI_REFUSED_SOURCE = 7     /* a rect maps outside the source */
};

typedef struct {
  unsigned int Refused, RefusedReason, RefusedOpCode;
  unsigned int Commands;               /* finished in this pass */
  unsigned int OpcodeMask;             /* 1 << OpCode of what was queued */
  unsigned int Overlapped;             /* same surface, overlapping rects */
} APPLE_AGX_GDI_TRANSLATION;

/* Translate as much of the command buffer as one job holds, from *Cursor (0
 * at first; a count of sub-rects, kept in MultipassOffset). Returns 1 when
 * the buffer is finished, 0 when another pass is needed; a pass that returns
 * 0 always advanced the cursor. Job may come out empty. */
int AppleAgxGdiTranslate(const void *Commands, unsigned int CommandBytes,
                         APPLE_AGX_GDI_SURFACE_LOOKUP Lookup, void *Opaque,
                         unsigned int *Cursor, APPLE_AGX_GDI_JOB *Job,
                         APPLE_AGX_GDI_TRANSLATION *Result);

typedef struct {
  unsigned char *Cpu;
  unsigned long long Va;
  unsigned int Bytes;
  unsigned long long UscBase;
} APPLE_AGX_GDI_ARENA;

typedef struct {
  unsigned long long CdmStreamBase, CdmStreamEnd;
  unsigned long long PreemptionVa;
  unsigned int PreemptionBytes, Launches;
} APPLE_AGX_GDI_BUILT_JOB;

/* Copy the kernels into an arena (once per arena). */
int AppleAgxGdiArenaInstall(const APPLE_AGX_GDI_ARENA *Arena);
/* Everything AppleAgxGdiJobBuild refuses, without writing. */
int AppleAgxGdiJobValidate(const APPLE_AGX_GDI_ARENA *Arena,
                           const APPLE_AGX_GDI_JOB *Job);
int AppleAgxGdiJobBuild(const APPLE_AGX_GDI_ARENA *Arena,
                        const APPLE_AGX_GDI_JOB *Job,
                        APPLE_AGX_GDI_BUILT_JOB *Built);

/* The same job drawn by the CPU, for when the GPU cannot take it. Map
 * returns the CPU address of Va, good to the end of its 4 KiB page until the
 * next call with the same Role, or 0: that page cannot be reached.
 * Destinations are read and written.
 * Stop is asked every few thousand pixels; when it returns nonzero the call
 * ends, returns 0, and the next one goes on at the same place with nothing
 * kept but the cursor (all zero at first). Returns 1 at the end of the job.
 * Lost counts the pixels that could not be drawn, ~0 for a job the GPU path
 * would refuse. */
#define APPLE_AGX_GDI_CPU_PAGE_BYTES 0x1000u
enum { APPLE_AGX_GDI_CPU_SOURCE = 0, APPLE_AGX_GDI_CPU_DESTINATION = 1,
       APPLE_AGX_GDI_CPU_TABLE = 2, APPLE_AGX_GDI_CPU_ROLES = 3 };
typedef unsigned char *(*APPLE_AGX_GDI_CPU_MAP)(void *Opaque,
                                                unsigned long long Va,
                                                unsigned int Role);
typedef int (*APPLE_AGX_GDI_CPU_STOP)(void *Opaque);
typedef struct {
  unsigned int Op, Rect, X, Y;         /* the next pixel */
  unsigned int Combining, Row, Column, Value; /* ... half combined */
  unsigned long long Done, Lost;       /* pixels passed; ... and not drawn */
} APPLE_AGX_GDI_CPU_CURSOR;
int AppleAgxGdiJobDrawCpu(const APPLE_AGX_GDI_JOB *Job,
                          APPLE_AGX_GDI_CPU_MAP Map,
                          APPLE_AGX_GDI_CPU_STOP Stop, void *Opaque,
                          APPLE_AGX_GDI_CPU_CURSOR *At);
/* Does an operation read pixels it also writes? GDI wants the result of a
 * copy of the source made first. The GPU draws a rect in no order at all and
 * cannot give it; AppleAgxGdiJobDrawCpu does, save for a mirrored stretch. */
int AppleAgxGdiJobOverlaps(const APPLE_AGX_GDI_JOB *Job);
/* The pixels the cursor has not passed: lost too when the job ends there. An
 * operation that overlaps itself counts as a whole. */
unsigned long long AppleAgxGdiJobCpuRest(const APPLE_AGX_GDI_JOB *Job,
                                         const APPLE_AGX_GDI_CPU_CURSOR *At);

/* The bounce arena: memory the GPU can map, for surfaces whose 4 KiB pages it
 * cannot (its pages have 16 KiB). The CPU copies the touched bytes in before
 * the job and what the job wrote out after it; the operations then name the
 * arena. A segment is one piece of memory that operations touch, whatever
 * surface views name it: Rows of RowBytes, Pitch apart, the first byte at Va.
 * It keeps its layout and its offset in a 4 KiB page, so one distance moves
 * every address in it. */
#define APPLE_AGX_GDI_BOUNCE_BYTES 0x1000000u /* one 2560x1600 surface */
#define APPLE_AGX_GDI_BOUNCE_MAX_SEGMENTS 8u
enum { APPLE_AGX_GDI_BOUNCE_WHOLE = 1, APPLE_AGX_GDI_BOUNCE_PIECES = 2 };
typedef struct {
  unsigned long long Va;
  unsigned int Pitch, RowBytes, Rows;
  unsigned int Offset;                 /* of Va, in the arena */
  unsigned int In, Out;                /* copy before (0, or one of
                                        * APPLE_AGX_GDI_BOUNCE_WHOLE and
                                        * _PIECES), after the job */
} APPLE_AGX_GDI_BOUNCE_SEGMENT;
typedef struct {
  unsigned int Count, Bytes, Out;      /* Out: any segment has it */
  APPLE_AGX_GDI_BOUNCE_SEGMENT Segments[APPLE_AGX_GDI_BOUNCE_MAX_SEGMENTS];
} APPLE_AGX_GDI_BOUNCE;
/* The GPU can use all Bytes at Va. */
typedef int (*APPLE_AGX_GDI_REACH)(void *Opaque, unsigned long long Va,
                                   unsigned long long Bytes, int Write);
/* Plan the segments of what Reach refuses, and of all that overlaps it.
 * 0: does not fit, or nothing to do (Count 0). The job is not changed. */
int AppleAgxGdiBouncePlan(const APPLE_AGX_GDI_JOB *Job,
                          APPLE_AGX_GDI_REACH Reach, void *Opaque,
                          APPLE_AGX_GDI_BOUNCE *Plan);
/* The next rows to copy, before the job (Out 0) or after it; 0: that was all.
 * A segment that the job only reads spans the pieces it reads, and often far
 * more: it is copied piece by piece (_PIECES) where that costs less than the
 * whole. What lies between the pieces stays old in the arena; no operation
 * reads it. Before the job, Job is the planned one, not moved; after it, Job
 * is not used. The cursor starts at zero. */
typedef struct {
  unsigned int Step, Rect, Rects;
} APPLE_AGX_GDI_BOUNCE_CURSOR;
int AppleAgxGdiBounceNext(const APPLE_AGX_GDI_JOB *Job,
                          const APPLE_AGX_GDI_BOUNCE *Plan, int Out,
                          APPLE_AGX_GDI_BOUNCE_CURSOR *At,
                          APPLE_AGX_GDI_BOUNCE_SEGMENT *Piece);
/* Move the operations into the arena at ArenaVa (4 KiB aligned), or back. */
void AppleAgxGdiBounceMove(APPLE_AGX_GDI_JOB *Job,
                           const APPLE_AGX_GDI_BOUNCE *Plan,
                           unsigned long long ArenaVa, int Back);
/* All that is outside [Va, Va + Bytes) passes Reach. */
int AppleAgxGdiJobReached(const APPLE_AGX_GDI_JOB *Job,
                          APPLE_AGX_GDI_REACH Reach, void *Opaque,
                          unsigned long long Va, unsigned long long Bytes);

#endif
