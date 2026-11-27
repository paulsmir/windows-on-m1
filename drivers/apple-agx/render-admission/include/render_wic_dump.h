#ifndef APPLE_AGX_RENDER_WIC_DUMP_H
#define APPLE_AGX_RENDER_WIC_DUMP_H
/*
 * WICDUMP (architect 2026-11-27, GPU line WIC-OURS-DUMP-PLAN.md): receipt-only capture of our own TA / 3D work items
 * in the WIC1 record format of the macOS 15.7.8 path-B capture (trace_macos15_workitems.py), so one decoder
 * (tools/agx_wic15.py) reads both sides.
 *
 * Portable and host-testable: no WDK types. The includer provides three atomics before including this header:
 *   ADMISSION_WIC_INC(p)        atomically ++*p (unsigned int *), returns the NEW value
 *   ADMISSION_WIC_STORE(p, v)   release store of v to *p (unsigned int *)
 *   ADMISSION_WIC_LOAD(p)       acquire load of *p
 *
 * Contract:
 * - Nothing here runs unless the platform armed the state (device value Wom1WorkItemDump + an ARM escape). The
 *   platform calls AdmissionWicCapture from the pipe doorbell, after the run message is in the channel ring; it never
 *   allocates (the platform allocates Buffer / SlotUsed / Kicks at ARM and frees them at FREE).
 * - Copies are bounded: one MSG (the 0x30 G13 run message), at most ADMISSION_WIC_WI_PER_MSG work items of at most
 *   ADMISSION_WIC_WI_BYTES each, at most ADMISSION_WIC_SUB_MAX pointees of at most ADMISSION_WIC_SUB_BYTES each, of
 *   which at most ADMISSION_WIC_SUB_BIG_MAX (pointees inside objects flagged ADMISSION_WIC_OBJECT_BIG, the render
 *   microsequences) get ADMISSION_WIC_SUB_BIG_BYTES.
 * - Pointers are found at every 4-byte offset (EXP2992: the TA and 3D work commands hold their microsequence pointer at
 *   +0x474 / +0x14, which an 8-step scan never read). Pointees inside ADMISSION_WIC_OBJECT_BIG objects are taken first,
 *   in a pass of their own over every 4-byte offset; then the 8-aligned others, then those at 4 mod 8 (EXP2993: a TA
 *   publish whose first work item is the barrier sidecar filled the 24-pointee budget before +0x474 was reached).
 *   Only memory inside the caller's firmware-object table (the render template's queue objects) is ever read; a
 *   pointer outside it stays a value inside the copied item and is never dereferenced.
 * - A capture that finds no free slot is a counted drop; capture never waits.
 * - Records: <4sHHIQQI kind, ring, flags, item, t_us, va, len> + payload, the WIC1 record header of the macOS capture.
 */

#if !defined(ADMISSION_WIC_INC) || !defined(ADMISSION_WIC_STORE) || !defined(ADMISSION_WIC_LOAD)
#error "define ADMISSION_WIC_INC / ADMISSION_WIC_STORE / ADMISSION_WIC_LOAD before including render_wic_dump.h"
#endif

#define ADMISSION_WIC_VERSION 1u
#define ADMISSION_WIC_REC_BYTES 32u
#define ADMISSION_WIC_MSG_BYTES 0x30u
#define ADMISSION_WIC_WI_BYTES 0x1000u
#define ADMISSION_WIC_WI_PER_MSG 2u
#define ADMISSION_WIC_SUB_BYTES 0x200u
#define ADMISSION_WIC_SUB_MAX 24u
#define ADMISSION_WIC_SUB_BIG_BYTES 0x800u   /* a render microsequence (StartFragment..RetireStamp) exceeds 0x200 */
#define ADMISSION_WIC_SUB_BIG_MAX 2u
#define ADMISSION_WIC_OBJECT_BIG 1u          /* ADMISSION_WIC_OBJECT.Reserved flag */
/* worst case: MSG + 2 WI + 24 SUB (2 of them big), each with its record header (MISS headers replace WI ones):
 * 0x50 + 2 * 0x1020 + 24 * 0x220 + 2 * 0x600 = 0x5f90 */
#define ADMISSION_WIC_SLOT_BYTES 0x6000u
#define ADMISSION_WIC_MAX_SLOTS 448u   /* TA + 3D + CL; <= 10.5 MiB of slots */
#define ADMISSION_WIC_KICK_CAPACITY 8192u
#define ADMISSION_WIC_MIN_GPU_VA 0x10000ull   /* objects below this are never resolvable (no firmware object lives there) */

#define ADMISSION_WIC_PIPE_TA 0u
#define ADMISSION_WIC_PIPE_3D 1u
#define ADMISSION_WIC_PIPE_CL 2u   /* compute (architect 2026-11-27: the compute gap is larger than the render one) */

typedef struct _ADMISSION_WIC_OBJECT {
  unsigned long long GpuVa;
  const void *Data;
  unsigned int Size, Reserved;   /* Reserved: ADMISSION_WIC_OBJECT_* flags */
} ADMISSION_WIC_OBJECT;

/* the flags of a render-template object by its layout name: the GPUMicroSequence objects get the big pointee budget */
static unsigned int AdmissionWicObjectFlags(const char *Name) {
  static const char micro[] = "GPUMicroSequence";
  unsigned int i;
  if (!Name) return 0u;
  for (i = 0u; i + 1u < sizeof(micro); ++i)
    if (Name[i] != micro[i]) return 0u;
  return ADMISSION_WIC_OBJECT_BIG;
}

typedef struct _ADMISSION_WIC_KICK {
  unsigned int TUs;
  unsigned int Kick;
} ADMISSION_WIC_KICK;

typedef struct _ADMISSION_WIC_STATE {
  /* set at ARM, before the platform marks the state armed */
  unsigned int Slots, MaxTa, Max3d, MaxCl, Pid;
  unsigned char *Buffer;          /* Slots * ADMISSION_WIC_SLOT_BYTES */
  unsigned int *SlotUsed;         /* Slots; 0 = not committed, else bytes used (release-stored) */
  ADMISSION_WIC_KICK *Kicks;      /* ADMISSION_WIC_KICK_CAPACITY */
  /* capture-side counters (atomic) */
  unsigned int NextSlot, CapturedTa, Captured3d, CapturedCl, Drops, Skipped, KickCount, KickDrops, Misses;
  /* per pipe: the previous message head, to know how many work items a publish added */
  unsigned int PrevHead[3], PrevValid[3];
} ADMISSION_WIC_STATE;

/*
 * Escape (receipt only): rides the "APTS" GPU-timestamp magic and is told apart by its size (the platform's
 * AdmissionPlatformGpuTimestampEscape dispatches on PrivateDriverDataSize; the size differs from the timestamp and
 * completion queries). Every command needs the device value Wom1WorkItemDump = 1 (else Status = SWITCH_ABSENT).
 *   STATUS      counters only
 *   ARM         Pid (0 = any process), ArmDelayMs, MaxTa, Max3d, MaxCl (TA and 3D >= 1, the sum <= ADMISSION_WIC_MAX_SLOTS):
 *               allocates the slot buffer and the kick ring, then arms; refused while a buffer is held
 *   READ_SLOT   Index -> Count bytes of that committed slot in Data (0 = not committed)
 *   READ_KICKS  Index (first kick) -> Count kicks (ADMISSION_WIC_KICK, 8 bytes each) in Data
 *   FREE        disarms, waits for in-flight captures, frees everything
 * Status: 0 OFF (no buffer), 1 ARMED (waiting for the delay or capturing), 2 DONE (all three limits reached, disarmed,
 * buffer held), 3 SWITCH_ABSENT.
 */
#define ADMISSION_WIC_QUERY_VERSION 1u
#define ADMISSION_WIC_QUERY_DATA ADMISSION_WIC_SLOT_BYTES
#define ADMISSION_WIC_CMD_STATUS 0u
#define ADMISSION_WIC_CMD_ARM 1u
#define ADMISSION_WIC_CMD_READ_SLOT 2u
#define ADMISSION_WIC_CMD_READ_KICKS 3u
#define ADMISSION_WIC_CMD_FREE 4u
#define ADMISSION_WIC_STATUS_OFF 0u
#define ADMISSION_WIC_STATUS_ARMED 1u
#define ADMISSION_WIC_STATUS_DONE 2u
#define ADMISSION_WIC_STATUS_SWITCH_ABSENT 3u
typedef struct _ADMISSION_WIC_QUERY {
  unsigned int Magic, Version, Bytes, Command;
  unsigned int Pid, ArmDelayMs, MaxTa, Max3d;
  unsigned int Index, Count, Status, Slots;
  unsigned int NextSlot, CapturedTa, Captured3d, Drops;
  unsigned int Skipped, Misses, KickCount, KickDrops;
  unsigned int TaDoorbell, D3Doorbell, ComputeDoorbell, SlotBytes;
  unsigned int TaRing, D3Ring, ClRing, MaxCl;
  unsigned int CapturedCl, Reserved[3];
  unsigned long long QpcFrequency, VaLow, VaHigh, VaLow2, VaHigh2;
  unsigned char Data[ADMISSION_WIC_QUERY_DATA];
} ADMISSION_WIC_QUERY;

static unsigned int AdmissionWicGetU32(const unsigned char *p) {
  return (unsigned int)p[0] | (unsigned int)p[1] << 8 | (unsigned int)p[2] << 16 | (unsigned int)p[3] << 24;
}
static unsigned long long AdmissionWicGetU64(const unsigned char *p) {
  return (unsigned long long)AdmissionWicGetU32(p) | (unsigned long long)AdmissionWicGetU32(p + 4) << 32;
}
static void AdmissionWicPutU16(unsigned char *p, unsigned int v) {
  p[0] = (unsigned char)(v & 0xffu);
  p[1] = (unsigned char)((v >> 8) & 0xffu);
}
static void AdmissionWicPutU32(unsigned char *p, unsigned int v) {
  AdmissionWicPutU16(p, v & 0xffffu);
  AdmissionWicPutU16(p + 2, v >> 16);
}
static void AdmissionWicPutU64(unsigned char *p, unsigned long long v) {
  AdmissionWicPutU32(p, (unsigned int)(v & 0xffffffffu));
  AdmissionWicPutU32(p + 4, (unsigned int)(v >> 32));
}
static void AdmissionWicCopy(unsigned char *d, const unsigned char *s, unsigned int n) {
  unsigned int i;
  for (i = 0u; i < n; ++i) d[i] = s[i];
}

/* the object containing Va, or 0; *Offset = Va - object start */
static const ADMISSION_WIC_OBJECT *AdmissionWicFind(const ADMISSION_WIC_OBJECT *Objects, unsigned int Count,
    unsigned long long Va, unsigned int *Offset) {
  unsigned int i;
  for (i = 0u; i < Count; ++i) {
    const ADMISSION_WIC_OBJECT *o = &Objects[i];
    /* EXP2987: a queue object at GpuVa 0 made small integers look like pointers and spent the pointee budget on them */
    if (o->Data != 0 && o->Size != 0u && o->GpuVa >= ADMISSION_WIC_MIN_GPU_VA && Va >= o->GpuVa &&
        Va - o->GpuVa < (unsigned long long)o->Size) {
      *Offset = (unsigned int)(Va - o->GpuVa);
      return o;
    }
  }
  return 0;
}

/* append one record; returns the new used count (the slot bound guarantees space) */
static unsigned int AdmissionWicRecord(unsigned char *Slot, unsigned int Used, const char *Kind, unsigned int Ring,
    unsigned int Flags, unsigned int Item, unsigned long long TUs, unsigned long long Va, const unsigned char *Data,
    unsigned int Bytes) {
  unsigned char *h = Slot + Used;
  unsigned int i;
  for (i = 0u; i < 4u; ++i) h[i] = (unsigned char)Kind[i];
  AdmissionWicPutU16(h + 4, Ring);
  AdmissionWicPutU16(h + 6, Flags);
  AdmissionWicPutU32(h + 8, Item);
  AdmissionWicPutU64(h + 12, TUs);
  AdmissionWicPutU64(h + 20, Va);
  AdmissionWicPutU32(h + 28, Bytes);
  if (Bytes) AdmissionWicCopy(h + ADMISSION_WIC_REC_BYTES, Data, Bytes);
  return Used + ADMISSION_WIC_REC_BYTES + Bytes;
}

/*
 * Capture one TA (Pipe 0), 3D (Pipe 1) or compute (Pipe 2) publish. Message = the 0x30 run message just written to the channel ring
 * (cmdqueue VA @+4, new head @+12); WorkRing = the queue's GPUWorkQueue.RB (u64 work-item VAs, Capacity entries).
 * Returns 1 captured, 0 skipped (this pipe's limit reached or bad input), -1 dropped (no slot).
 */
static int AdmissionWicCapture(ADMISSION_WIC_STATE *S, unsigned int Ring, unsigned int Pipe,
    const unsigned char *Message, const unsigned long long *WorkRing, unsigned int Capacity,
    const ADMISSION_WIC_OBJECT *Objects, unsigned int ObjectCount, unsigned long long TUs) {
  unsigned int slot, used = 0u, head, count, k, subs = 0u, seen = 0u, bigs = 0u, phase;
  unsigned long long seenVa[ADMISSION_WIC_SUB_MAX];
  unsigned long long wiVa[ADMISSION_WIC_WI_PER_MSG];
  const unsigned char *wiData[ADMISSION_WIC_WI_PER_MSG];
  unsigned int wiBytes[ADMISSION_WIC_WI_PER_MSG];
  unsigned char *d;
  unsigned int *captured;
  unsigned int limit;
  if (!S || !S->Buffer || !S->SlotUsed || !Message || !WorkRing || !Capacity || Pipe > 2u) return 0;
  captured = Pipe == ADMISSION_WIC_PIPE_TA ? &S->CapturedTa : Pipe == ADMISSION_WIC_PIPE_3D ? &S->Captured3d : &S->CapturedCl;
  limit = Pipe == ADMISSION_WIC_PIPE_TA ? S->MaxTa : Pipe == ADMISSION_WIC_PIPE_3D ? S->Max3d : S->MaxCl;
  head = AdmissionWicGetU32(Message + 12) % Capacity;
  /* how many ring entries this publish added (at most WI_PER_MSG); tracked even when not captured */
  count = S->PrevValid[Pipe] ? (head + Capacity - S->PrevHead[Pipe]) % Capacity : 1u;
  if (count == 0u) count = 1u;
  if (count > ADMISSION_WIC_WI_PER_MSG) count = ADMISSION_WIC_WI_PER_MSG;
  S->PrevHead[Pipe] = head;
  S->PrevValid[Pipe] = 1u;
  if (ADMISSION_WIC_LOAD(captured) >= limit) {
    (void)ADMISSION_WIC_INC(&S->Skipped);
    return 0;
  }
  slot = ADMISSION_WIC_INC(&S->NextSlot) - 1u;
  if (slot >= S->Slots) {
    (void)ADMISSION_WIC_INC(&S->Drops);
    return -1;
  }
  d = S->Buffer + (unsigned long long)slot * ADMISSION_WIC_SLOT_BYTES;
  used = AdmissionWicRecord(d, used, "MSG ", Ring, Pipe, slot, TUs, AdmissionWicGetU64(Message + 4), Message,
                            ADMISSION_WIC_MSG_BYTES);
  /* the work items first (WI or MISS records), then their pointees over all of them */
  for (k = 0u; k < count; ++k) {
    const unsigned long long va = WorkRing[(head + Capacity - count + k) % Capacity];
    unsigned int off = 0u, n;
    const ADMISSION_WIC_OBJECT *o = AdmissionWicFind(Objects, ObjectCount, va, &off);
    wiVa[k] = va; wiData[k] = 0; wiBytes[k] = 0u;
    if (!o) {
      used = AdmissionWicRecord(d, used, "MISS", Ring, Pipe, slot, TUs, va, 0, 0u);
      (void)ADMISSION_WIC_INC(&S->Misses);
      continue;
    }
    n = o->Size - off;
    if (n > ADMISSION_WIC_WI_BYTES) n = ADMISSION_WIC_WI_BYTES;
    wiData[k] = (const unsigned char *)o->Data + off; wiBytes[k] = n;
    used = AdmissionWicRecord(d, used, "WI  ", Ring, Pipe, slot, TUs, va, wiData[k], n);
  }
  /* one level of pointees, firmware objects only, de-duplicated per slot: phase 0 = pointees into BIG objects at any
   * 4-byte offset of every work item (EXP2993: a barrier sidecar listed first must not spend the budget before the
   * TA microsequence), phase 1 = the other 8-aligned ones, phase 2 = the other ones at 4 mod 8 */
  for (phase = 0u; phase < 3u; ++phase)
  for (k = 0u; k < count; ++k) {
    const unsigned char *wi = wiData[k];
    const unsigned long long va = wiVa[k];
    unsigned int n = wiBytes[k], w;
    if (!wi) continue;
    for (w = phase == 2u ? 4u : 0u; w + 8u <= n && subs < ADMISSION_WIC_SUB_MAX; w += phase == 0u ? 4u : 8u) {
      const unsigned long long p = AdmissionWicGetU64(wi + w);
      unsigned int poff = 0u, m, j, dup = 0u;
      const ADMISSION_WIC_OBJECT *po;
      if (p == 0u || p == va) continue;
      po = AdmissionWicFind(Objects, ObjectCount, p, &poff);
      if (!po) continue;
      if ((phase == 0u) != ((po->Reserved & ADMISSION_WIC_OBJECT_BIG) != 0u)) continue;
      for (j = 0u; j < seen; ++j) dup |= seenVa[j] == p ? 1u : 0u;
      if (dup) continue;
      seenVa[seen++] = p;
      m = po->Size - poff;
      if ((po->Reserved & ADMISSION_WIC_OBJECT_BIG) && bigs < ADMISSION_WIC_SUB_BIG_MAX) {
        if (m > ADMISSION_WIC_SUB_BIG_BYTES) m = ADMISSION_WIC_SUB_BIG_BYTES;
        ++bigs;
      } else if (m > ADMISSION_WIC_SUB_BYTES) {
        m = ADMISSION_WIC_SUB_BYTES;
      }
      used = AdmissionWicRecord(d, used, "SUB ", Ring, Pipe, slot, TUs, p, (const unsigned char *)po->Data + poff, m);
      ++subs;
    }
  }
  (void)ADMISSION_WIC_INC(captured);
  ADMISSION_WIC_STORE(&S->SlotUsed[slot], used);
  return 1;
}

/* every pipe doorbell while armed: (t_us, doorbell); bounded, counted when full */
static void AdmissionWicKick(ADMISSION_WIC_STATE *S, unsigned int Kick, unsigned long long TUs) {
  unsigned int i;
  if (!S || !S->Kicks) return;
  i = ADMISSION_WIC_INC(&S->KickCount) - 1u;
  if (i >= ADMISSION_WIC_KICK_CAPACITY) {
    (void)ADMISSION_WIC_INC(&S->KickDrops);
    return;
  }
  S->Kicks[i].TUs = (unsigned int)(TUs & 0xffffffffu);
  S->Kicks[i].Kick = Kick;
}

/* bytes of a committed slot (0 if not committed or too large for Out) */
static unsigned int AdmissionWicReadSlot(ADMISSION_WIC_STATE *S, unsigned int Index, unsigned char *Out,
    unsigned int OutBytes) {
  unsigned int used;
  if (!S || !S->Buffer || !S->SlotUsed || Index >= S->Slots) return 0u;
  used = ADMISSION_WIC_LOAD(&S->SlotUsed[Index]);
  if (!used || used > OutBytes || used > ADMISSION_WIC_SLOT_BYTES) return 0u;
  AdmissionWicCopy(Out, S->Buffer + (unsigned long long)Index * ADMISSION_WIC_SLOT_BYTES, used);
  return used;
}

#endif
