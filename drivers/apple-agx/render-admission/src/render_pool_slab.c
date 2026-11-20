#include "render_pool_slab.h"

#define ALL_SLOTS 0xffffffffu

static unsigned int LowestSlot(unsigned int Mask) {
  unsigned int i = 0u;
  while (!(Mask & 1u)) {
    Mask >>= 1;
    ++i;
  }
  return i;
}

static void Unlink(ADMISSION_POOL_SLABS *Slabs, ADMISSION_POOL_SLAB *Slab) {
  ADMISSION_POOL_SLAB **at = &Slabs->List;
  while (*at != 0 && *at != Slab) at = &(*at)->Next;
  if (*at == Slab) *at = Slab->Next;
  Slab->Next = 0;
  --Slabs->Stats.Slabs;
}

/* R1: slots of the emergency reserve (at most 32 x 32). */
static unsigned long long EmergencySlots(const ADMISSION_POOL_SLABS *Slabs) {
  return Slabs->EmergencySlabs * ADMISSION_POOL_SLAB_SLOTS;
}

/* R1: the emergency reserve's slots are promised too, so no trim - pressure
 * reclaim included - returns its slabs. */
static unsigned long long Promised(const ADMISSION_POOL_SLABS *Slabs) {
  return (Slabs->Reserved < Slabs->ReserveCap ?
      Slabs->Reserved : Slabs->ReserveCap) + Slabs->PrivateCount +
      EmergencySlots(Slabs);
}

/* R1: what the held slabs must cover before one may go back to Windows:
 * the promised slots, and the emergency reserve on top of the slots still
 * handed out. Without a reserve this is the promise wherever a slab can be
 * freed: only an empty slab is, and the others hold every live slot. */
static unsigned long long Needed(const ADMISSION_POOL_SLABS *Slabs) {
  unsigned long long promised = Promised(Slabs);
  unsigned long long live = Slabs->LiveSlots + EmergencySlots(Slabs);
  return live > promised ? live : promised;
}

/* R1: empty slabs beyond the emergency reserve's count: the spare cache the
 * SpareLimit rules, the prefill and the surplus test speak of. */
static unsigned long long Spare(const ADMISSION_POOL_SLABS *Slabs) {
  return Slabs->Empty > Slabs->EmergencySlabs ?
      Slabs->Empty - Slabs->EmergencySlabs : 0u;
}

/* An empty slab may go back to Windows beyond SpareLimit empty slabs, and
 * only while the rest still covers the promised slots. */
static int MayFree(const ADMISSION_POOL_SLABS *Slabs) {
  return Spare(Slabs) > Slabs->SpareLimit &&
         (Slabs->Stats.Slabs - 1u) * ADMISSION_POOL_SLAB_SLOTS >= Needed(Slabs);
}

static void FreeEmpty(ADMISSION_POOL_SLABS *Slabs, ADMISSION_POOL_SLAB *Slab) {
  Unlink(Slabs, Slab);
  --Slabs->Empty;
  ++Slabs->Stats.FreedSlabs;
  Slabs->FreeSlab(Slabs->Context, Slab);
}

static void Trim(ADMISSION_POOL_SLABS *Slabs) {
  ADMISSION_POOL_SLAB *s = Slabs->List;
  while (s != 0 && MayFree(Slabs)) {
    ADMISSION_POOL_SLAB *next = s->Next;
    if (s->Live == 0u) FreeEmpty(Slabs, s);
    s = next;
  }
}

static void Insert(ADMISSION_POOL_SLABS *Slabs, ADMISSION_POOL_SLAB *slab) {
  for (unsigned int i = 0u; i < ADMISSION_POOL_SLAB_SLOTS; ++i)
    slab->PrivateOwner[i] = 0;
  slab->FreeMask = ALL_SLOTS;
  /* NewSlab's contract: fresh zeroed pages. */
  slab->CleanMask = ALL_SLOTS;
  slab->Live = 0u;
  slab->Next = Slabs->List;
  Slabs->List = slab;
  ++Slabs->Empty;
  ++Slabs->Stats.NewSlabs;
  if (++Slabs->Stats.Slabs > Slabs->Stats.PeakSlabs)
    Slabs->Stats.PeakSlabs = Slabs->Stats.Slabs;
}

static ADMISSION_POOL_SLAB *AddSlab(ADMISSION_POOL_SLABS *Slabs) {
  ADMISSION_POOL_SLAB *slab = Slabs->NewSlab(Slabs->Context);
  if (slab == 0) {
    ++Slabs->Stats.NewSlabFailures;
    return 0;
  }
  Insert(Slabs, slab);
  return slab;
}

unsigned long long AdmissionPoolSlabPrefillWants(const ADMISSION_POOL_SLABS *Slabs) {
  if (Slabs == 0 || Spare(Slabs) >= Slabs->SpareLimit) return 0u;
  return Slabs->SpareLimit - Spare(Slabs);
}

int AdmissionPoolSlabAdopt(ADMISSION_POOL_SLABS *Slabs, ADMISSION_POOL_SLAB *Slab) {
  if (Slabs == 0 || Slab == 0) return 0;
  if (AdmissionPoolSlabPrefillWants(Slabs) == 0u) {
    ++Slabs->Stats.AdoptRefusals;
    return 0;
  }
  Insert(Slabs, Slab);
  ++Slabs->Stats.AdoptedSlabs;
  return 1;
}

void AdmissionPoolSlabGive(ADMISSION_POOL_SLABS *Slabs, ADMISSION_POOL_SLAB *Slab,
                           unsigned int Slot) {
  unsigned int bit;
  if (Slabs == 0 || Slab == 0 || Slot >= ADMISSION_POOL_SLAB_SLOTS) return;
  if (Slab->PrivateOwner[Slot] != 0) return;
  bit = 1u << Slot;
  if (Slab->FreeMask & bit) return; /* already free */
  Slab->FreeMask |= bit;
  if (Slabs->LiveSlots != 0u) --Slabs->LiveSlots;
  if (--Slab->Live != 0u) return;
  ++Slabs->Empty;
  if (MayFree(Slabs)) FreeEmpty(Slabs, Slab);
}

int AdmissionPoolSlabHasSurplus(const ADMISSION_POOL_SLABS *Slabs,
                                unsigned long long Keep) {
  return Slabs != 0 && Slabs->Stats.Slabs != 0u && Spare(Slabs) > Keep &&
         (Slabs->Stats.Slabs - 1u) * ADMISSION_POOL_SLAB_SLOTS >= Needed(Slabs);
}

/* R1: the floor refused a must-complete reservation whose promise is
 * already counted. Cover what is still missing from the emergency reserve,
 * all or nothing. Drill (DRILL_FLOOR): Count slots are covered in whole
 * slabs whatever the held slabs could still take; DRILL_EMPTY: the reserve
 * counts as empty. */
static int EmergencyDraw(ADMISSION_POOL_SLABS *Slabs, unsigned long long Count,
                         unsigned int Flags) {
  unsigned long long held = Slabs->Stats.Slabs * ADMISSION_POOL_SLAB_SLOTS;
  unsigned long long promised = Promised(Slabs);
  unsigned long long kept = Slabs->LiveSlots + EmergencySlots(Slabs);
  unsigned long long need;
  if (Slabs->EmergencyTarget == 0u) return 0;
  if (Slabs->MayDraw != 0 && !Slabs->MayDraw(Slabs->Context)) return 0;
  if ((Flags & ADMISSION_POOL_RESERVE_DRILL_FLOOR) != 0u)
    need = Count / ADMISSION_POOL_SLAB_SLOTS +
        (Count % ADMISSION_POOL_SLAB_SLOTS != 0u ? 1u : 0u);
  else {
    /* D4: during a move overlap the live slots exceed the ordinary promise;
     * the reservation's Count slots must exist beside every live slot and
     * what stays in the reserve, or its Take would need a slab from Windows.
     * Without an overlap this is never more than the promise. */
    if (Count <= ~0ULL - kept && kept + Count > promised) promised = kept + Count;
    need = promised > held ?
        (promised - held + ADMISSION_POOL_SLAB_SLOTS - 1u) / ADMISSION_POOL_SLAB_SLOTS : 0u;
  }
  if (need > Slabs->EmergencySlabs ||
      (Flags & (ADMISSION_POOL_RESERVE_DRILL_FLOOR | ADMISSION_POOL_RESERVE_DRILL_EMPTY)) ==
          (ADMISSION_POOL_RESERVE_DRILL_FLOOR | ADMISSION_POOL_RESERVE_DRILL_EMPTY)) {
    ++Slabs->Stats.MustCompleteExhausted;
    return 0;
  }
  /* Each slab leaving the reserve lowers the promised slots by a whole
   * slab, so the slabs held now cover the reservation. */
  Slabs->EmergencySlabs -= need;
  ++Slabs->Stats.MustCompleteDraws;
  Slabs->Stats.MustCompleteDrawSlabs += need;
  return 1;
}

unsigned long long AdmissionPoolSlabEmergencyRefill(ADMISSION_POOL_SLABS *Slabs,
                                                    unsigned long long MaxNew) {
  unsigned long long added = 0u;
  if (Slabs == 0) return 0u;
  while (Slabs->EmergencySlabs < Slabs->EmergencyTarget && added < MaxNew) {
    /* One sample per slab; no sampler means never (fail closed). */
    if (Slabs->MayRefill == 0 || !Slabs->MayRefill(Slabs->Context)) break;
    ++Slabs->EmergencySlabs;
    if (Slabs->Stats.Slabs * ADMISSION_POOL_SLAB_SLOTS < Needed(Slabs) &&
        AddSlab(Slabs) == 0) {
      --Slabs->EmergencySlabs;
      break;
    }
    ++added;
  }
  Slabs->Stats.EmergencyRefills += added;
  return added;
}

int AdmissionPoolSlabReserve(ADMISSION_POOL_SLABS *Slabs, unsigned long long Count) {
  return AdmissionPoolSlabReserveEx(Slabs, Count, 0u);
}

int AdmissionPoolSlabReserveEx(ADMISSION_POOL_SLABS *Slabs, unsigned long long Count,
                               unsigned int Flags) {
  ADMISSION_POOL_SLAB *old_head;
  unsigned long long new_slabs;
  /* R1 drill: one forced pass through the floor branch below. */
  const int drill = (Flags & ADMISSION_POOL_RESERVE_DRILL_FLOOR) != 0u;
  if (Slabs == 0) return 0;
  /* A wrapped total would discard existing promises and let Trim return
   * backing still needed by admitted allocations. Refuse before mutation. */
  if (Count > ~0ULL - Slabs->Reserved) {
    ++Slabs->Stats.ReserveFailures;
    return 0;
  }
  {
    unsigned long long reserved = Slabs->Reserved + Count;
    unsigned long long native = reserved < Slabs->ReserveCap ?
        reserved : Slabs->ReserveCap;
    if (native > ~0ULL - Slabs->PrivateCount - EmergencySlots(Slabs)) {
      ++Slabs->Stats.ReserveFailures;
      return 0;
    }
  }
  old_head = Slabs->List;
  new_slabs = Slabs->Stats.NewSlabs;
  Slabs->Reserved += Count;
  while (drill || Slabs->Stats.Slabs * ADMISSION_POOL_SLAB_SLOTS < Promised(Slabs)) {
    int floor = drill || (Slabs->MayGrow != 0 && !Slabs->MayGrow(Slabs->Context));
    /* R1: only a marked reservation, only after the floor refused. */
    if (floor && (Flags & ADMISSION_POOL_RESERVE_MUST_COMPLETE) != 0u &&
        EmergencyDraw(Slabs, Count, Flags))
      break;
    if (floor || AddSlab(Slabs) == 0) {
      /* A4: would Windows have given a slab at this refusal? (read-only) */
      if (floor && !drill && Slabs->TrialOnRefusal) {
        ADMISSION_POOL_SLAB *trial = Slabs->NewSlab(Slabs->Context);
        ++Slabs->TrialAttempts;
        if (trial != 0) {
          ++Slabs->TrialSlabs;
          Slabs->FreeSlab(Slabs->Context, trial);
        }
      }
      Slabs->Reserved -= Count;
      ++Slabs->Stats.ReserveFailures;
      if (floor) ++Slabs->Stats.FloorRefusals;
      /* AddSlab prepends empty slabs under the caller's pool lock. Return
       * exactly this transaction's pages: Trim would keep new slabs as
       * spares even though the creation that acquired them was refused.
       * Existing promises, occupied slots and preexisting spares survive. */
      while (Slabs->List != old_head) FreeEmpty(Slabs, Slabs->List);
      return 0;
    }
  }
  if (Slabs->Reserved > Slabs->Stats.PeakReserved)
    Slabs->Stats.PeakReserved = Slabs->Reserved;
  if (Slabs->Stats.NewSlabs == new_slabs) ++Slabs->Stats.ReserveNoGrowth;
  return 1;
}

void AdmissionPoolSlabUnreserve(ADMISSION_POOL_SLABS *Slabs, unsigned long long Count) {
  if (Slabs == 0) return;
  Slabs->Reserved = Count < Slabs->Reserved ? Slabs->Reserved - Count : 0u;
  Trim(Slabs);
}

/* R1 D4: free slots Take may hand out. The emergency reserve is a count of
 * slabs, so its slots are whichever free slots remain once the live slots
 * and the reserve's count are subtracted from what is held; without a
 * reserve every free slot is available (the pre-R1 Take, unchanged). */
static unsigned long long TakeRoom(const ADMISSION_POOL_SLABS *Slabs) {
  unsigned long long held, kept;
  if (Slabs->EmergencySlabs == 0u) return ~0ULL;
  held = Slabs->Stats.Slabs * ADMISSION_POOL_SLAB_SLOTS;
  kept = Slabs->LiveSlots + EmergencySlots(Slabs);
  return held > kept ? held - kept : 0u;
}

unsigned long long AdmissionPoolSlabRoom(const ADMISSION_POOL_SLABS *Slabs) {
  const ADMISSION_POOL_SLAB *s;
  unsigned long long freeSlots = 0u, room;
  if (Slabs == 0) return 0u;
  for (s = Slabs->List; s != 0; s = s->Next) {
    unsigned int mask = s->FreeMask;
    while (mask != 0u) {
      mask &= mask - 1u;
      ++freeSlots;
    }
  }
  room = TakeRoom(Slabs);
  return freeSlots < room ? freeSlots : room;
}

int AdmissionPoolSlabTake(ADMISSION_POOL_SLABS *Slabs, unsigned long long Count,
                          ADMISSION_POOL_SLAB **Slab, unsigned int *Slot) {
  unsigned long long taken = 0u;
  if (Slabs == 0 || Slab == 0 || Slot == 0 || Count == 0u) return 0;
  while (taken < Count) {
    ADMISSION_POOL_SLAB *best = 0, *s;
    /* R1 D4: a Take beyond the promise (a move overlap) never uses the
     * emergency reserve's slots; when only those are free it grows, as it
     * did before R1 when no slot was free. A reserved Take never gets here
     * with no room: Reserve and the draw made held cover it (Promised). */
    unsigned long long room = TakeRoom(Slabs);
    /* The most used slab with a free slot; an empty one only when no partly
     * used slab has room (an empty slab has Live 0). */
    if (room != 0u)
      for (s = Slabs->List; s != 0; s = s->Next)
        if (s->FreeMask != 0u && (best == 0 || s->Live > best->Live)) best = s;
    if (best == 0) {
      best = AddSlab(Slabs);
      if (best == 0) {
        while (taken != 0u) {
          --taken;
          AdmissionPoolSlabGive(Slabs, Slab[taken], Slot[taken]);
        }
        return 0;
      }
      room = TakeRoom(Slabs);
      /* Still short of the reserve (it cannot be: one slab was added for
       * one missing slot): take nothing from it, grow again. */
      if (room == 0u) continue;
    }
    if (best->Live == 0u) --Slabs->Empty;
    while (taken < Count && best->FreeMask != 0u && room != 0u) {
      unsigned int i = LowestSlot(best->FreeMask);
      --room;
      best->FreeMask &= ~(1u << i);
      /* Handed out: its content is no longer the zero NewSlab supplied. */
      best->CleanMask &= ~(1u << i);
      ++best->Live;
      ++Slabs->LiveSlots;
      Slab[taken] = best;
      Slot[taken] = i;
      ++taken;
    }
  }
  return 1;
}

/* Raw leases use the same verified contiguous chunks as normal placements,
 * but never borrow the native promise. A temporary additional floor protects
 * both that promise and normal slots still live after unreservation. */
int AdmissionPoolSlabTakePrivate(ADMISSION_POOL_SLABS *Slabs,
                                 ADMISSION_POOL_PRIVATE *Lease) {
  ADMISSION_POOL_SLAB *s, *slot_slab;
  unsigned int slot;
  unsigned long long live = 0u, need;
  if (Slabs == 0 || Lease == 0 || Lease->Slab != 0 ||
      Slabs->PrivateCount >= Slabs->PrivateCap ||
      Promised(Slabs) == ~0ULL)
    return 0;
  for (s = Slabs->List; s != 0; s = s->Next) live += s->Live;
  /* R1: the emergency reserve stays on top of the larger of the ordinary
   * promise and the live slots, so a lease is never satisfied from it. */
  need = Promised(Slabs) - EmergencySlots(Slabs);
  if (live > need) need = live;
  if (need >= ~0ULL - EmergencySlots(Slabs)) return 0;
  need += EmergencySlots(Slabs) + 1u;
  while (Slabs->Stats.Slabs * ADMISSION_POOL_SLAB_SLOTS < need) {
    if ((Slabs->MayGrow != 0 && !Slabs->MayGrow(Slabs->Context)) ||
        AddSlab(Slabs) == 0) {
      Trim(Slabs);
      return 0;
    }
  }
  /* Enough free slots now exist; Take cannot grow while the pool is locked.
   * Same choice as Take (the most used slab with a free slot, packing), but
   * among equally used slabs and within the chosen slab prefer a clean slot:
   * its bytes are still the zero NewSlab supplied, so the owner need not
   * clear them again (rc86). */
  slot_slab = 0;
  for (s = Slabs->List; s != 0; s = s->Next)
    if (s->FreeMask != 0u &&
        (slot_slab == 0 || s->Live > slot_slab->Live ||
         (s->Live == slot_slab->Live &&
          (s->FreeMask & s->CleanMask) != 0u &&
          (slot_slab->FreeMask & slot_slab->CleanMask) == 0u)))
      slot_slab = s;
  if (slot_slab == 0) return 0;
  {
    unsigned int clean = slot_slab->FreeMask & slot_slab->CleanMask;
    slot = LowestSlot(clean != 0u ? clean : slot_slab->FreeMask);
    Lease->Zero = clean != 0u ? 1u : 0u;
  }
  if (slot_slab->Live == 0u) --Slabs->Empty;
  slot_slab->FreeMask &= ~(1u << slot);
  slot_slab->CleanMask &= ~(1u << slot);
  ++slot_slab->Live;
  ++Slabs->LiveSlots;
  ++Slabs->PrivateCount;
  slot_slab->PrivateOwner[slot] = Lease;
  Lease->Slab = slot_slab;
  Lease->Slot = slot;
  return 1;
}

int AdmissionPoolSlabTakePrivateRange(ADMISSION_POOL_SLABS *Slabs,
    unsigned long long Count, ADMISSION_POOL_PRIVATE *Leases) {
  unsigned long long i;
  if (Slabs == 0 || Leases == 0 || Count == 0u ||
      Slabs->PrivateCount > Slabs->PrivateCap ||
      Count > Slabs->PrivateCap - Slabs->PrivateCount ||
      Count > ~0ULL - Promised(Slabs))
    return 0;
  /* Validate the entire destination before acquiring anything. Never unwind
   * a lease that belonged to the caller before this transaction. */
  for (i = 0u; i < Count; ++i)
    if (Leases[i].Slab != 0 || Leases[i].Slot != 0u) return 0;
  for (i = 0u; i < Count; ++i) {
    if (!AdmissionPoolSlabTakePrivate(Slabs, &Leases[i])) {
      while (i != 0u) {
        --i;
        (void)AdmissionPoolSlabGivePrivate(Slabs, &Leases[i]);
      }
      return 0;
    }
  }
  return 1;
}

int AdmissionPoolSlabGivePrivate(ADMISSION_POOL_SLABS *Slabs,
                                 ADMISSION_POOL_PRIVATE *Lease) {
  ADMISSION_POOL_SLAB *s;
  unsigned int slot;
  if (Slabs == 0 || Lease == 0 || Lease->Slab == 0 ||
      Lease->Slot >= ADMISSION_POOL_SLAB_SLOTS || Slabs->PrivateCount == 0u)
    return 0;
  /* Find before dereferencing: a copied/stale lease may name a freed slab. */
  for (s = Slabs->List; s != 0 && s != Lease->Slab; s = s->Next) {}
  slot = Lease->Slot;
  if (s == 0 || s->PrivateOwner[slot] != Lease) return 0;
  s->PrivateOwner[slot] = 0;
  --Slabs->PrivateCount;
  /* The owner zeroed the slot after its last use: it is clean again. */
  if (Lease->Zero) s->CleanMask |= 1u << slot;
  Lease->Slab = 0;
  Lease->Slot = 0u;
  Lease->Zero = 0u;
  AdmissionPoolSlabGive(Slabs, s, slot);
  Trim(Slabs);
  return 1;
}

void AdmissionPoolSlabDrain(ADMISSION_POOL_SLABS *Slabs) {
  if (Slabs == 0 || Slabs->PrivateCount != 0u) return;
  while (Slabs->List != 0) {
    ADMISSION_POOL_SLAB *s = Slabs->List;
    Slabs->List = s->Next;
    s->Next = 0;
    s->Live = 0u;
    s->FreeMask = ALL_SLOTS;
    --Slabs->Stats.Slabs;
    ++Slabs->Stats.FreedSlabs;
    Slabs->FreeSlab(Slabs->Context, s);
  }
  Slabs->Empty = 0u;
  Slabs->EmergencySlabs = 0u; /* R1: its slabs went with the rest */
  Slabs->LiveSlots = 0u;
}
