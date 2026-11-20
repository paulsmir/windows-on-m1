#ifndef APPLE_AGX_RENDER_POOL_SLAB_H
#define APPLE_AGX_RENDER_POOL_SLAB_H

/* M2-f3e: the demand pool's pages come from Windows in 2 MiB slabs of 32
 * granule slots (64 KiB each), not one allocation per granule. EXP1259-1261:
 * Windows' cost is per contiguous chunk (~258 us per 64 KiB chunk, worse per
 * 16 KiB chunk) while one contiguous 1 GiB took 374 ms, so a slab amortizes
 * one search over 32 granules. Slots of partly used slabs are handed out
 * first (packing); a slab goes back to Windows when its last slot does,
 * beyond SpareLimit empty slabs kept for the next commit. */
#define ADMISSION_POOL_SLAB_SLOTS 32u

/* R1 (EXP2719; design note "segment-3 pool under memory pressure", R1): the
 * emergency reserve. A creation the D3D12 UMD issues inside an
 * ExecuteCommandLists replay ("must-complete": Mesa has no unwind for it, a
 * refusal costs the application its device) may, when the Windows memory
 * floor refuses it a slab, be covered from this many slabs the pool took
 * earlier. 16 slabs x 2 MiB = 32 MiB. Size (C1, after EXP2733): the
 * largest replay-time (must-complete) request refused on record is 15 MiB
 * (EXP2719); three drilled draws took 6 MiB in total (EXP2733); and the
 * reserve's cost is locked memory for the whole session (below), so it is
 * not larger than that evidence needs. A request larger than what the
 * reserve holds is never partly drawn: it counts MustCompleteExhausted and
 * takes the ordinary refusal, so it stays visible in the receipt.
 * - The reserve is TAKEN and REFILLED only on a sample on which the floor
 *   itself would allow an ordinary slab (LowMemoryCondition clear at that
 *   sample; MayRefill), and is NEVER refilled while LowMemoryCondition is
 *   set. That is the whole point against EXP1911 (DWM starved, c00001ad,
 *   under a floor that let the driver take pages in low memory): under
 *   pressure the reserve only hands out pages it already holds.
 * - Pressure reclaim does not return it: its slots count as promised, so
 *   Trim/MayFree/HasSurplus keep its slabs like any promised backing.
 * - Only a reservation carrying ADMISSION_POOL_RESERVE_MUST_COMPLETE draws,
 *   only after the floor refused, and only when the reserve covers the whole
 *   shortfall; otherwise the path is exactly the ordinary refusal. A process
 *   that marks every creation can exhaust the reserve and nothing else.
 * - Cost, stated plainly: once taken, these 32 MiB stay locked for as long
 *   as the adapter runs - in practice the whole session, DWM always holds a
 *   device - whether or not any replay ever needs them. It is not free when
 *   idle.
 * The reserve is a count of slabs, not particular slabs: the pool holds
 * EmergencySlabs slabs more than its promises need. */
#define ADMISSION_POOL_EMERGENCY_SLABS 16u
#define ADMISSION_POOL_RESERVE_MUST_COMPLETE 1u
/* R1 diagnostic drill (pool_windows.c, Wom1PoolRefuseDrill; default off).
 * DRILL_FLOOR: the floor refuses this reservation regardless of memory and
 * of free held slots, through the same refusal code as a real floor refusal;
 * MayGrow is not asked. A must-complete reservation then runs the reserve
 * path and draws whole slabs for its size, as if no held slab had room.
 * DRILL_EMPTY (with DRILL_FLOOR and MUST_COMPLETE): the reserve counts as
 * empty for this reservation, forcing the exhausted path. */
#define ADMISSION_POOL_RESERVE_DRILL_FLOOR 2u
#define ADMISSION_POOL_RESERVE_DRILL_EMPTY 4u

struct _ADMISSION_POOL_PRIVATE;

typedef struct _ADMISSION_POOL_SLAB {
  void *Handle;                                /* the owner's page list */
  unsigned long long Pa[ADMISSION_POOL_SLAB_SLOTS]; /* 64 KiB-aligned */
  unsigned int FreeMask;                       /* bit i: slot i free */
  unsigned int Live;                           /* slots handed out */
  /* rc86: bit i: slot i still holds the zeroed pages NewSlab returned and
   * has never been handed out since (no window map, no lease use). */
  unsigned int CleanMask;
  struct _ADMISSION_POOL_PRIVATE *PrivateOwner[ADMISSION_POOL_SLAB_SLOTS];
  struct _ADMISSION_POOL_SLAB *Next;
} ADMISSION_POOL_SLAB;

typedef struct _ADMISSION_POOL_SLAB_STATS {
  unsigned long long Slabs, PeakSlabs, NewSlabs, NewSlabFailures, FreedSlabs;
  /* M2-f5: reservations Windows could not back, and the largest total. */
  unsigned long long ReserveFailures, PeakReserved;
  /* M2-f7: reservations refused at the Windows memory floor (MayGrow 0). */
  unsigned long long FloorRefusals;
  /* rc86: successful reservations that took no slab from Windows (held or
   * cached empty slots covered them). */
  unsigned long long ReserveNoGrowth;
  /* rc88: slabs a background prefill allocated outside the pool lock and
   * added as empty spares (AdmissionPoolSlabAdopt), and those refused. */
  unsigned long long AdoptedSlabs, AdoptRefusals;
  /* R1: must-complete reservations the emergency reserve covered and the
   * slabs it gave them; those refused because it held too few (counted per
   * attempt, fail closed); slabs taken into the reserve (first fill and
   * every refill). */
  unsigned long long MustCompleteDraws, MustCompleteDrawSlabs;
  unsigned long long MustCompleteExhausted, EmergencyRefills;
} ADMISSION_POOL_SLAB_STATS;

typedef struct _ADMISSION_POOL_SLABS {
  void *Context;
  /* A slab with Handle and every Pa filled (FreeMask/Live/Next are set
   * here), or 0 when Windows has no pages. */
  ADMISSION_POOL_SLAB *(*NewSlab)(void *Context);
  void (*FreeSlab)(void *Context, ADMISSION_POOL_SLAB *Slab);
  /* M2-f7: 0 while Windows has too little free memory (pool_windows.c:
   * HighMemoryCondition not set): a reservation then takes no slab. Optional; the paging path
   * (Take) is not gated, its failure poisons a process (M2-f5). */
  int (*MayGrow)(void *Context);
  ADMISSION_POOL_SLAB *List;
  unsigned long long SpareLimit, Empty;
  /* M2-f5: slots promised to live allocations. The slabs held never fall
   * below MIN(Reserved, ReserveCap) slots (ReserveCap: the segment, beyond
   * which VidMm cannot place more), so a reserved placement never waits for
   * Windows. */
  unsigned long long Reserved, ReserveCap;
  /* Raw private slots are additional to the advertised-segment promise.
   * PrivateCap is fixed before use; zero disables acquisition. */
  unsigned long long PrivateCap, PrivateCount;
  ADMISSION_POOL_SLAB_STATS Stats;
  /* R1 emergency reserve (ADMISSION_POOL_EMERGENCY_SLABS above).
   * EmergencyTarget: slabs to hold, 0 = no reserve (the pre-R1 pool).
   * EmergencySlabs: slabs held now; their slots count as promised.
   * MayRefill: nonzero only on a sample on which the reserve may take one
   * more slab (never while LowMemoryCondition is set); absent = never.
   * MayDraw: asked after MayGrow refused a must-complete reservation;
   * nonzero when that refusal is one the reserve covers (the low-memory or
   * headroom floor, not a missing signal); absent = every floor refusal. */
  int (*MayRefill)(void *Context);
  int (*MayDraw)(void *Context);
  unsigned long long EmergencyTarget, EmergencySlabs;
  /* Slots handed out over all slabs (the sum of Live). Slots can outlive
   * their promise (a move's overlap), so the reserve is kept on top of the
   * larger of the ordinary promise and this. D4: the reserve is a count,
   * so Take keeps held >= LiveSlots + EmergencySlabs * 32 (beyond that it
   * grows, as before R1), and a draw also counts the overlap, so the slots
   * of a drawn reservation exist when the draw succeeds. */
  unsigned long long LiveSlots;
  /* OOM note A4 (R4 measurement, read-only): with TrialOnRefusal nonzero, an
   * ordinary reservation refused at the memory floor asks Windows for one
   * slab anyway and frees it at once, counting the attempt (TrialAttempts)
   * and whether Windows gave it (TrialSlabs). The reservation stays refused
   * and nothing else changes; drills and must-complete draws never try.
   * Default 0: no trial, the pool as before. */
  unsigned int TrialOnRefusal;
  unsigned long long TrialAttempts, TrialSlabs;
} ADMISSION_POOL_SLABS;

/* Exclusive raw 64-KiB slab slot, not a pool-window offset or GPU grant.
 * Initialize to zero; keep its address stable and never copy a live lease.
 * All slab APIs require the caller's pool lock. Acquire only at a fallible
 * boundary. Release only after copies, aliases and GPU references are retired.
 * The allocator cannot prove those external lifetime conditions. */
typedef struct _ADMISSION_POOL_PRIVATE {
  ADMISSION_POOL_SLAB *Slab;
  unsigned int Slot;
  /* rc86: the slot's bytes are known zero. TakePrivate sets it from the
   * slab's CleanMask; the owner clears it once it exposes the slot and sets
   * it again only after zeroing, so GivePrivate can keep the slot clean. */
  unsigned int Zero;
} ADMISSION_POOL_PRIVATE;
int AdmissionPoolSlabTakePrivate(ADMISSION_POOL_SLABS *Slabs,
                                 ADMISSION_POOL_PRIVATE *Lease);
/* Whole-allocation acquisition. Leases has Count zero-initialized,
 * address-stable entries. Reject zero Count or any active entry; on failure
 * release the acquired prefix, preserving existing leases and reservations.
 * The cap bounds Count before inspecting the array. Same lock/lifetime rules
 * as TakePrivate; each 64-KiB chunk is contiguous, not the whole range. */
int AdmissionPoolSlabTakePrivateRange(ADMISSION_POOL_SLABS *Slabs,
    unsigned long long Count, ADMISSION_POOL_PRIVATE *Leases);
int AdmissionPoolSlabGivePrivate(ADMISSION_POOL_SLABS *Slabs,
                                 ADMISSION_POOL_PRIVATE *Lease);

/* OOM B1 (a): the slots Take can hand out now without a new slab (free
 * slots of held slabs, beyond the emergency reserve's). */
unsigned long long AdmissionPoolSlabRoom(const ADMISSION_POOL_SLABS *Slabs);
/* Hands out Count slots (all or nothing): Slab[i]/Slot[i] for i < Count. */
int AdmissionPoolSlabTake(ADMISSION_POOL_SLABS *Slabs, unsigned long long Count,
                          ADMISSION_POOL_SLAB **Slab, unsigned int *Slot);
void AdmissionPoolSlabGive(ADMISSION_POOL_SLABS *Slabs, ADMISSION_POOL_SLAB *Slab,
                           unsigned int Slot);
/* M2-f5: promise Count more slots, taking slabs from Windows until the held
 * slots cover MIN(Reserved, ReserveCap). All or nothing: on a refusal the
 * promise and the slabs taken for it are undone and 0 is returned. M2-f7:
 * a slab is taken only while MayGrow allows it. */
int AdmissionPoolSlabReserve(ADMISSION_POOL_SLABS *Slabs, unsigned long long Count);
/* R1: as Reserve; with ADMISSION_POOL_RESERVE_MUST_COMPLETE in Flags a floor
 * refusal (MayGrow 0) is covered from the emergency reserve when MayDraw
 * allows it and the reserve holds at least the slabs still missing: those
 * slabs stop being reserve and back this promise like any held slab (no
 * Windows page is taken). Otherwise, and for Flags 0, exactly Reserve. */
int AdmissionPoolSlabReserveEx(ADMISSION_POOL_SLABS *Slabs, unsigned long long Count,
                               unsigned int Flags);
/* R1: takes up to MaxNew slabs into the emergency reserve, one MayRefill
 * sample per slab, until EmergencyTarget; returns how many it took. Stops at
 * the first refused sample or failed NewSlab. */
unsigned long long AdmissionPoolSlabEmergencyRefill(ADMISSION_POOL_SLABS *Slabs,
                                                    unsigned long long MaxNew);
/* Ends a promise (clamped at zero) and returns empty slabs it no longer needs. */
void AdmissionPoolSlabUnreserve(ADMISSION_POOL_SLABS *Slabs, unsigned long long Count);
/* rc86: nonzero when more than Keep empty slabs could go back to Windows
 * now (beyond Keep and still covering every promise). */
int AdmissionPoolSlabHasSurplus(const ADMISSION_POOL_SLABS *Slabs,
                                unsigned long long Keep);
/* rc88: a background prefill keeps SpareLimit empty slabs ready so that a
 * creation's reservation needs no Windows page allocation under the pool
 * lock. Wants: how many empty slabs are missing below SpareLimit. Adopt: a
 * slab the caller got from NewSlab without the pool lock (Handle and Pa
 * filled) joins the list as an empty spare while fewer than SpareLimit
 * empty slabs exist; otherwise nothing changes, 0 is returned and the
 * caller gives the slab back with FreeSlab. An adopted slab never exceeds
 * the SpareLimit the ordinary Trim keeps, so Trim does not undo it. */
unsigned long long AdmissionPoolSlabPrefillWants(const ADMISSION_POOL_SLABS *Slabs);
int AdmissionPoolSlabAdopt(ADMISSION_POOL_SLABS *Slabs, ADMISSION_POOL_SLAB *Slab);
/* Frees every slab (stop); normal slots still handed out are the caller's
 * leak. With private leases outstanding retain the entire pool: a caller must
 * retire/release them first, or retain the pool and MDLs on uncertain revoke. */
void AdmissionPoolSlabDrain(ADMISSION_POOL_SLABS *Slabs);

#endif
