/* pool_start_hold.c (behind Wom1PoolStartHold): see pool_start_hold.h. Every function runs under the caller's pool lock. */
#include "pool_start_hold.h"

void AdmissionPoolHoldInit(ADMISSION_POOL_START_HOLD *H, int Enabled) {
  ADMISSION_POOL_START_HOLD zero = {0};
  if (H == 0) return;
  *H = zero;
  H->Enabled = Enabled ? 1 : 0;
  H->R.Version = 1u;
  H->R.Bytes = (unsigned int)sizeof(H->R);
}

static void End(ADMISSION_POOL_START_HOLD *H, ADMISSION_POOL_SLABS *S, int Why, unsigned long long NowMs) {
  unsigned long long before = S->Empty;
  H->Active = 0;
  H->R.ActiveNow = 0u;
  H->R.LastEndReason = (unsigned int)Why;
  H->R.LastHoldMs = NowMs >= H->StartMs ? NowMs - H->StartMs : 0ULL;
  H->R.HoldBytesLast = H->Bytes;
  if (H->R.LastHoldMs > H->R.MaxHoldMs) H->R.MaxHoldMs = H->R.LastHoldMs;
  switch (Why) {
    case HOLD_END_TIMEOUT: ++H->R.EndTimeout; break;
    case HOLD_END_MEMORY: ++H->R.EndMemory; break;
    case HOLD_END_EXIT: ++H->R.EndExit; break;
    case HOLD_END_GONE: ++H->R.EndGone; break;
    default: ++H->R.EndStop; break;
  }
  /* the target returns to the rc86 cache; on every end but the timeout the held empties go back now (spare 1); Trim keeps the
   * promised backing (render_pool_slab.c) */
  S->SpareLimit = ADMISSION_POOL_START_HOLD_CACHE_SLABS;
  if (Why != HOLD_END_TIMEOUT) {
    S->SpareLimit = ADMISSION_POOL_START_HOLD_SPARE_SLABS;
    AdmissionPoolSlabUnreserve(S, 0ULL);
    S->SpareLimit = ADMISSION_POOL_START_HOLD_CACHE_SLABS;
  }
  H->R.DroppedLast = (unsigned int)(before > S->Empty ? before - S->Empty : 0ULL);
  H->R.SlabsDroppedAtEnd += H->R.DroppedLast;
}

int AdmissionPoolHoldNoteReserve(ADMISSION_POOL_START_HOLD *H, ADMISSION_POOL_SLABS *S, unsigned int Pid,
                                 unsigned long long Bytes, unsigned long long NowMs) {
  unsigned long long want;
  if (H == 0 || S == 0 || !H->Enabled || Bytes < ADMISSION_POOL_START_HOLD_MIN_BYTES) return 0;
  if (!H->Active) {
    H->Active = 1;
    H->Pid = Pid;
    H->StartMs = NowMs;
    H->Bytes = 0ULL;
    ++H->R.Holds;
    H->R.ActiveNow = 1u;
    H->R.LastPid = Pid;
  }
  if (Pid != H->Pid) return 0;   /* one hold at a time: another process's creations do not move the target */
  H->Bytes = Bytes > ~0ULL - H->Bytes ? ~0ULL : H->Bytes + Bytes;
  want = H->Bytes / ADMISSION_POOL_START_HOLD_SLAB_BYTES +
         (H->Bytes % ADMISSION_POOL_START_HOLD_SLAB_BYTES != 0ULL ? 1ULL : 0ULL);
  if (want < ADMISSION_POOL_START_HOLD_CACHE_SLABS) want = ADMISSION_POOL_START_HOLD_CACHE_SLABS;
  if (want > ADMISSION_POOL_START_HOLD_CAP_SLABS) want = ADMISSION_POOL_START_HOLD_CAP_SLABS;
  if (want > H->R.MaxTargetSlabs) H->R.MaxTargetSlabs = (unsigned int)want;
  H->TargetSlabs = want;
  if (S->SpareLimit == want) return 0;   /* 1 only when the cache limit actually changes */
  S->SpareLimit = want;
  return 1;
}

int AdmissionPoolHoldTick(ADMISSION_POOL_START_HOLD *H, ADMISSION_POOL_SLABS *S, unsigned long long NowMs, int Pressure,
                          int OwnerAlive) {
  int why = HOLD_END_NONE;
  if (H == 0 || S == 0 || !H->Active) return HOLD_END_NONE;
  if (NowMs - H->StartMs >= ADMISSION_POOL_START_HOLD_MS) why = HOLD_END_TIMEOUT;
  else if (Pressure) why = HOLD_END_MEMORY;
  else if (!OwnerAlive) why = HOLD_END_GONE;
  if (why != HOLD_END_NONE) End(H, S, why, NowMs);
  else if (S->Empty > H->R.MaxHeldEmpty) H->R.MaxHeldEmpty = (unsigned int)S->Empty;
  return why;
}

int AdmissionPoolHoldProcessExit(ADMISSION_POOL_START_HOLD *H, ADMISSION_POOL_SLABS *S, unsigned int Pid, unsigned long long NowMs,
                                 unsigned long long ElapsedUs) {
  if (H == 0 || S == 0 || !H->Active || Pid != H->Pid) return HOLD_END_NONE;
  End(H, S, HOLD_END_EXIT, NowMs);
  if (ElapsedUs > H->R.ExitToDropUsMax) H->R.ExitToDropUsMax = ElapsedUs;
  return HOLD_END_EXIT;
}

void AdmissionPoolHoldStop(ADMISSION_POOL_START_HOLD *H, ADMISSION_POOL_SLABS *S, unsigned long long NowMs) {
  if (H != 0 && S != 0 && H->Active) End(H, S, HOLD_END_STOP, NowMs);
}

int AdmissionPoolHoldIdleDropAllowed(const ADMISSION_POOL_START_HOLD *H) {
  return H == 0 || !H->Active;
}
