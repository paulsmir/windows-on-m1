#ifndef RENDER_SGX_READS_H
#define RENDER_SGX_READS_H
/* SGX-READS receipt (GPU-PATH-B-QUESTIONS.md section 5b, receipt only, default absent). The bench writes REG_BINARY
 * Wom1SgxReadOffsets = up to ADMISSION_SGX_READS_MAX little-endian u32 offsets into the J313 SGX window (0x204000000,
 * 64 MiB) - in practice the offsets path B shows macOS writing - and the KMD reads them back as plain 32-bit MMIO reads
 * ONCE, right after its GPU power-on and pre-ASC poke (entry kind 0, before the ASC and the firmware start), and publishes
 * the receipt as REG_BINARY Wom1SgxReads with every Wom1GpuPerf export. That is our register state against which macOS's
 * written values (path B SGXW) are compared. Nothing is ever written.
 * NO run-time reads: the firmware powers the SGX block down 20 ms after its last work, and a CPU read of the powered-down
 * block is an external abort that wedges the guest (EXP2027, EXP592; test_g4_post_resume_no_sgx_mmio). A loaded-state read
 * would need the in-flight-job window rule of EXP593 (AdmissionCaptureQueueFaultSnapshot) - a separate, later decision.
 * Refused offsets (the whole list is then ignored and the receipt says why): not 4-byte aligned, outside the window, or
 * inside the gfx-asc mailbox page (window offset 0x2408000..0x2408fff: an OUTBOX read pops the firmware's message FIFO).
 */
#define ADMISSION_SGX_READS_MAX 64u
#define ADMISSION_SGX_READS_RING 16u
#define ADMISSION_SGX_READS_VERSION 1u
#define ADMISSION_SGX_WINDOW_BYTES 0x4000000u
#define ADMISSION_SGX_ASC_MAILBOX_LO 0x2408000u
#define ADMISSION_SGX_ASC_MAILBOX_HI 0x2409000u
/* Status */
#define ADMISSION_SGX_READS_OFF 0u
#define ADMISSION_SGX_READS_ON 1u
#define ADMISSION_SGX_READS_REFUSED_LENGTH 2u
#define ADMISSION_SGX_READS_REFUSED_ALIGN 3u
#define ADMISSION_SGX_READS_REFUSED_RANGE 4u
#define ADMISSION_SGX_READS_REFUSED_MAILBOX 5u

typedef struct _ADMISSION_SGX_READS_ENTRY {
  unsigned long long Qpc;
  unsigned int Kind; /* 0 = power-on (before the ASC starts); the only kind recorded today */
  unsigned int Reserved;
  unsigned int Values[ADMISSION_SGX_READS_MAX];
} ADMISSION_SGX_READS_ENTRY;

typedef struct _ADMISSION_SGX_READS {
  unsigned int Version, Bytes, Status, Count; /* Count = number of offsets */
  unsigned int Entries, Next, BadIndex, Reserved; /* Entries recorded so far (saturating at the ring), next slot */
  unsigned int Offsets[ADMISSION_SGX_READS_MAX];
  ADMISSION_SGX_READS_ENTRY Ring[ADMISSION_SGX_READS_RING];
} ADMISSION_SGX_READS;

/* Validate a REG_BINARY list; on success the reads are armed (Status ON). On any bad offset nothing is armed and Status
 * names the first refusal (BadIndex = its index). */
static inline unsigned int AdmissionSgxReadsConfigure(ADMISSION_SGX_READS *R, const unsigned char *Data,
                                                      unsigned int Length) {
  unsigned int i, n;
  unsigned char *p = (unsigned char *)R;
  if (!R) return ADMISSION_SGX_READS_OFF;
  for (i = 0; i < sizeof(*R); ++i) p[i] = 0;
  R->Version = ADMISSION_SGX_READS_VERSION;
  R->Bytes = (unsigned int)sizeof(*R);
  if (!Data || Length == 0u || (Length & 3u) || Length / 4u > ADMISSION_SGX_READS_MAX)
    return R->Status = Data && Length ? ADMISSION_SGX_READS_REFUSED_LENGTH : ADMISSION_SGX_READS_OFF;
  n = Length / 4u;
  for (i = 0; i < n; ++i) {
    const unsigned int o = (unsigned int)Data[4 * i] | (unsigned int)Data[4 * i + 1] << 8 |
                           (unsigned int)Data[4 * i + 2] << 16 | (unsigned int)Data[4 * i + 3] << 24;
    unsigned int why = 0u;
    if (o & 3u) why = ADMISSION_SGX_READS_REFUSED_ALIGN;
    else if (o > ADMISSION_SGX_WINDOW_BYTES - 4u) why = ADMISSION_SGX_READS_REFUSED_RANGE;
    else if (o >= ADMISSION_SGX_ASC_MAILBOX_LO && o < ADMISSION_SGX_ASC_MAILBOX_HI) why = ADMISSION_SGX_READS_REFUSED_MAILBOX;
    if (why) { R->BadIndex = i; R->Count = 0u; return R->Status = why; }
    R->Offsets[i] = o;
  }
  R->Count = n;
  return R->Status = ADMISSION_SGX_READS_ON;
}

/* One snapshot: Read(Context, offset) for every armed offset into the next ring slot. */
typedef unsigned int (*ADMISSION_SGX_READ32)(void *Context, unsigned int Offset);
static inline int AdmissionSgxReadsRecord(ADMISSION_SGX_READS *R, ADMISSION_SGX_READ32 Read, void *Context,
                                          unsigned long long Qpc, unsigned int Kind) {
  ADMISSION_SGX_READS_ENTRY *e;
  unsigned int i;
  if (!R || !Read || R->Status != ADMISSION_SGX_READS_ON || R->Count == 0u) return 0;
  e = &R->Ring[R->Next];
  e->Qpc = Qpc; e->Kind = Kind; e->Reserved = 0u;
  for (i = 0; i < ADMISSION_SGX_READS_MAX; ++i) e->Values[i] = i < R->Count ? Read(Context, R->Offsets[i]) : 0u;
  R->Next = (R->Next + 1u) % ADMISSION_SGX_READS_RING;
  if (R->Entries < ADMISSION_SGX_READS_RING) ++R->Entries;
  return 1;
}
#endif
