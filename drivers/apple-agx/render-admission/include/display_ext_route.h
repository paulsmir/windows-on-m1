/* SPDX-License-Identifier: MIT */
/*
 * Rules of the external display that need no operating system: which paths may
 * exist, which sizes a monitor can show, when a picture is free again, and the
 * clock between two pictures.  Plain C, tested on the host.
 *
 * Design: docs/drivers/tb-extdisplay/E4_DISPLAY.md.
 */
#ifndef DISPLAY_EXT_ROUTE_H
#define DISPLAY_EXT_ROUTE_H

#include "dcp_frame.h"
#include "dcp_modes.h"

/* Targets of one adapter: the internal panel, if any, and the pipes. */
#define DEX_MAX_TARGETS 8u
#define DEX_NO_SOURCE 0xffffffffu

/* ---- paths ---------------------------------------------------------------- */

typedef enum DEX_SCALING {
  DexScalingIdentity = 0,
  DexScalingCentered,
  DexScalingStretched,
  DexScalingAspect,
  DexScalingCount,
} DEX_SCALING;

/* Source that each target shows, DEX_NO_SOURCE = dark. */
typedef struct DEX_ROUTES {
  uint32_t Targets;
  uint32_t Source[DEX_MAX_TARGETS];
} DEX_ROUTES;

void DexRoutesInit(DEX_ROUTES *routes, uint32_t targets);
/*
 * False: the path cannot exist.  sharing: bit per target that may show the
 * picture of another target too (a pipe that can only read memory).
 */
bool DexRoutesAdd(DEX_ROUTES *routes, uint32_t source, uint32_t target,
                  uint32_t sources, uint32_t sharing);
/* Targets of a source, one bit each. */
uint32_t DexTargetsOf(const DEX_ROUTES *routes, uint32_t source);

/* ---- sizes ---------------------------------------------------------------- */

typedef struct DEX_SIZE {
  uint32_t Width, Height;
} DEX_SIZE;

/* Where the picture lands on the screen.  False: the pipe cannot do it. */
bool DexFit(DEX_SIZE source, DEX_SIZE screen, DEX_SCALING scaling,
            const DCP_PIPE_LIMITS *limits, DCP_RECT *target);
/* One bit per DEX_SCALING that DexFit accepts and Windows should be told:
 * equal sizes have identity only, others everything but identity. */
uint32_t DexScalings(DEX_SIZE source, DEX_SIZE screen,
                     const DCP_PIPE_LIMITS *limits);

/* Bytes of one line of a source with four bytes per pixel. */
uint32_t DexStride(uint32_t width);

/*
 * Desktop sizes for a monitor: every size its timings have, once, in the order
 * of the list.  screen: only what fits on this timing, NULL = on any of them.
 */
uint32_t DexSourceSizes(const DCP_TIMING *timings, const uint32_t *index,
                        const DCP_MODE_LIST *list, const DEX_SIZE *screen,
                        const DCP_PIPE_LIMITS *limits, DEX_SIZE *sizes,
                        uint32_t capacity);

/* A timing of the list with this size and rate (as a fraction in Hz). */
const DCP_TIMING *DexFindTiming(const DCP_TIMING *timings,
                                const uint32_t *index,
                                const DCP_MODE_LIST *list, DEX_SIZE size,
                                uint64_t numerator, uint64_t denominator);

/* ---- when a picture is on the screen, and when it is free ----------------- */

/*
 * One source and all targets that show it.  Windows may write to a picture as
 * soon as a newer one is reported, so a picture is reported only when every
 * member shows it.  All functions: one caller at a time.
 */
#define DEX_FLIPS 16u /* power of two */
#define DEX_FLIP_PLANES 2u

/* Windows wants to hear of each plane that a flip listed, also of one that it
 * only switched off. */
typedef struct DEX_PLANES {
  uint32_t Count; /* 0: the flip came without identifiers */
  struct {
    uint64_t PresentId;
    uint32_t Layer;
  } Plane[DEX_FLIP_PLANES];
} DEX_PLANES;

typedef struct DEX_FLIP {
  uint64_t Sequence; /* grows over all sources and routes; 0 = none */
  uint64_t Address;  /* as Windows knows it, 0 = black */
  DEX_PLANES Planes;
} DEX_FLIP;

typedef enum DEX_RELEASE {
  DexReleaseNone = 0,
  DexReleaseHidden,  /* its page tables lead to a black page only */
  DexReleaseExpired, /* not confirmed, but it can only read */
} DEX_RELEASE;

typedef struct DEX_GROUP {
  uint32_t Members;                 /* one bit per target */
  uint32_t Lost;                    /* left, but may still read */
  DEX_FLIP Shown[DEX_MAX_TARGETS];  /* on the screen */
  uint64_t Since[DEX_MAX_TARGETS];  /* the member is behind since then, or 0 */
  uint64_t Newest;                  /* sequence of the last flip */
  uint64_t Reported[DEX_MAX_TARGETS]; /* per target */
  DEX_FLIP Flips[DEX_FLIPS];
  DEX_FLIP Done; /* the newest one that all show */
} DEX_GROUP;

/* address: what Windows was told last about this source, 0 = nothing. */
void DexGroupInit(DEX_GROUP *group, uint32_t members, uint64_t address);
/* sequence: higher than any before, also of other groups. */
void DexGroupFlip(DEX_GROUP *group, uint64_t sequence, uint64_t address,
                  const DEX_PLANES *planes);
/* The panel refused it, so no member gets it. */
void DexGroupCancel(DEX_GROUP *group, uint64_t sequence);
/* The newest flip with this identifier; 0 = it is older than the group. */
uint64_t DexGroupFindId(const DEX_GROUP *group, uint32_t layer,
                        uint64_t presentId);
/* Only flips without an identifier: addresses come back while others wait. */
uint64_t DexGroupFindAddress(const DEX_GROUP *group, uint64_t address);
/* A member shows this flip now.  True: more is done than before. */
bool DexGroupShown(DEX_GROUP *group, uint32_t target, uint64_t sequence,
                   uint64_t now);
/*
 * Members of candidates that have been behind for longer than limit: the
 * caller lets them leave.
 */
uint32_t DexGroupLate(const DEX_GROUP *group, uint32_t candidates, uint64_t now,
                      uint64_t limit);
/* It shows pictures (again).  It never reads one older than the last done. */
void DexGroupJoin(DEX_GROUP *group, uint32_t target);
/* No more flips go to this target.  What it shows stays held until a newer
 * one appears there or DexGroupRelease says why it cannot be read. */
void DexGroupLeave(DEX_GROUP *group, uint32_t target);
/*
 * reason must be proved; DexReleaseExpired needs readOnly.  True: the target
 * holds nothing any more.
 */
bool DexGroupRelease(DEX_GROUP *group, uint32_t target, DEX_RELEASE reason,
                     bool readOnly);
/* Without members (the monitor is gone) every flip is done at once. */
void DexGroupIdle(DEX_GROUP *group);
/* What to tell Windows for this target, NULL = nothing new. */
const DEX_FLIP *DexGroupReport(DEX_GROUP *group, uint32_t target);
/* This address, told again, would be taken for a picture that is not shown
 * everywhere yet: Windows has flipped to it once more. */
bool DexGroupReused(const DEX_GROUP *group, uint64_t address);

/* ---- vertical sync between pictures ---------------------------------------- */

typedef struct DEX_CLOCK {
  uint64_t Period; /* same unit as the time, 0 = stopped */
  uint64_t Last;   /* the last vertical sync, real or computed */
} DEX_CLOCK;

/* rate: 16.16 Hz; second: units per second. */
void DexClockStart(DEX_CLOCK *clock, uint32_t rate, uint64_t second,
                   uint64_t now);
/* A picture appeared: that was a vertical sync. */
void DexClockShown(DEX_CLOCK *clock, uint64_t now);
/*
 * True: a vertical sync has passed since the last one.  expecting: a picture is
 * on its way and will report this sync itself, so it gets a quarter of a period
 * more; otherwise Windows would count two.
 */
bool DexClockTick(DEX_CLOCK *clock, uint64_t now, bool expecting);
/* When to call DexClockTick, 0 = stopped. */
uint64_t DexClockNext(const DEX_CLOCK *clock, bool expecting);

#endif
