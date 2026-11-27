#ifndef RENDER_B23_RECEIPT_H
#define RENDER_B23_RECEIPT_H

/* B23 production receipt Wom1B23Counters (REG_BINARY, device key), written
 * at PASSIVE_LEVEL by the firmware-recovery publisher and at a job-slot
 * refusal. Counters are cumulative since the adapter started. */
#define ADMISSION_B23_COUNTERS_VERSION 1u
typedef struct _ADMISSION_B23_COUNTERS {
  unsigned int Version, Bytes;
  unsigned int JobSlotRefusals;       /* U1: G3 builds refused, no lease */
  unsigned int JobSlotRefusalFence;   /* last refused fence */
  unsigned long long ListRestoreChecks;  /* U4: idle list checks */
  unsigned long long ListRestoredWords;  /* U4: list words rewritten */
  unsigned int ListRestoreLastFence;  /* last fence with a rewrite */
  unsigned int Reserved;
} ADMISSION_B23_COUNTERS;

static __inline void AdmissionB23CountersFill(ADMISSION_B23_COUNTERS *Counters,
    unsigned int JobSlotRefusals, unsigned int JobSlotRefusalFence,
    unsigned long long ListRestoreChecks, unsigned long long ListRestoredWords,
    unsigned int ListRestoreLastFence) {
  Counters->Version = ADMISSION_B23_COUNTERS_VERSION;
  Counters->Bytes = (unsigned int)sizeof(*Counters);
  Counters->JobSlotRefusals = JobSlotRefusals;
  Counters->JobSlotRefusalFence = JobSlotRefusalFence;
  Counters->ListRestoreChecks = ListRestoreChecks;
  Counters->ListRestoredWords = ListRestoredWords;
  Counters->ListRestoreLastFence = ListRestoreLastFence;
  Counters->Reserved = 0u;
}

#endif
