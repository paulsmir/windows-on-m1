/* pool_start_hold.h (KIT-PREFILL follow-up D1-D6, behind Wom1PoolStartHold): the start-bound hold as a portable state machine over render_pool_slab.h.
 * Pure C (no WDK types) so the host test compiles it with the real render_pool_slab.c; pool_windows.c would call these under its
 * pool lock. Bounds: 15 s from the first large creation, memory pressure, the owner's exit, the owner gone, pool stop. */
#ifndef APPLE_AGX_POOL_START_HOLD_H
#define APPLE_AGX_POOL_START_HOLD_H

#include "render_pool_slab.h"

#define ADMISSION_POOL_START_HOLD_MIN_BYTES 0x1000000ULL   /* 16 MiB = ADMISSION_POOL_PREFILL_MIN_BYTES */
#define ADMISSION_POOL_START_HOLD_MS 15000ULL
#define ADMISSION_POOL_START_HOLD_CACHE_SLABS 64ULL        /* = ADMISSION_POOL_CACHE_SLABS (the rc86 cache) */
#define ADMISSION_POOL_START_HOLD_SPARE_SLABS 1ULL         /* = ADMISSION_POOL_SPARE_SLABS */
#define ADMISSION_POOL_START_HOLD_CAP_SLABS 256ULL         /* 512 MiB hard cap */
#define ADMISSION_POOL_START_HOLD_SLAB_BYTES 0x200000ULL   /* 2 MiB = 32 x 64 KiB */

enum { HOLD_END_NONE = 0, HOLD_END_TIMEOUT = 1, HOLD_END_MEMORY = 2, HOLD_END_EXIT = 3, HOLD_END_GONE = 4, HOLD_END_STOP = 5 };

/* Wom1PoolStartHold v1 receipt, 96 bytes, little endian (agx_pool_start_hold_decode.py). */
typedef struct _ADMISSION_POOL_START_HOLD_RECEIPT {
  unsigned int Version, Bytes;
  unsigned int Holds, ActiveNow;
  unsigned int EndTimeout, EndMemory, EndExit, EndGone, EndStop;
  unsigned int LastPid, LastEndReason;
  unsigned int MaxTargetSlabs, MaxHeldEmpty;
  unsigned int SlabsDroppedAtEnd, DroppedLast;
  unsigned int Pad;
  unsigned long long MaxHoldMs, LastHoldMs, HoldBytesLast;
  unsigned long long ExitToDropUsMax;
} ADMISSION_POOL_START_HOLD_RECEIPT;

typedef struct _ADMISSION_POOL_START_HOLD {
  int Enabled, Active;
  unsigned int Pid;
  unsigned long long StartMs, Bytes, TargetSlabs;
  ADMISSION_POOL_START_HOLD_RECEIPT R;
} ADMISSION_POOL_START_HOLD;

void AdmissionPoolHoldInit(ADMISSION_POOL_START_HOLD *H, int Enabled);
/* D1 + D2: a successful reservation of Bytes by process Pid at NowMs. Returns 1 when the hold's target changed. */
int AdmissionPoolHoldNoteReserve(ADMISSION_POOL_START_HOLD *H, ADMISSION_POOL_SLABS *S, unsigned int Pid,
                                 unsigned long long Bytes, unsigned long long NowMs);
/* D3: the periodic check. Pressure: LowMemory set or HighMemory clear. OwnerAlive: the owner still exists. Returns the end reason
 * applied (HOLD_END_NONE while the hold stays). */
int AdmissionPoolHoldTick(ADMISSION_POOL_START_HOLD *H, ADMISSION_POOL_SLABS *S, unsigned long long NowMs, int Pressure,
                          int OwnerAlive);
/* D3: the owner's DxgkDdiDestroyProcess. ElapsedUs is the caller's measured exit-to-cut time (0 if unmeasured). */
int AdmissionPoolHoldProcessExit(ADMISSION_POOL_START_HOLD *H, ADMISSION_POOL_SLABS *S, unsigned int Pid, unsigned long long NowMs,
                                 unsigned long long ElapsedUs);
void AdmissionPoolHoldStop(ADMISSION_POOL_START_HOLD *H, ADMISSION_POOL_SLABS *S, unsigned long long NowMs);
/* The rc86 idle drop may run only when no hold is active. */
int AdmissionPoolHoldIdleDropAllowed(const ADMISSION_POOL_START_HOLD *H);

#endif
