#ifndef APPLE_AGX_RENDER_GPU_FAULT_H
#define APPLE_AGX_RENDER_GPU_FAULT_H

/* G4-r3 (EXP1296): native records of the firmware's Timeout/Fault events and
 * of the KMD's engine/adapter resets, for offline correlation. Decoder:
 * tools/decode_wom1_gpu_fault.py. */

/* Wom1GpuFault: captured in AdmissionTransportRecover, before the firmware is
 * resumed (Asahi gpu.rs handle_timeout/handle_fault: fault info, then
 * recover()). */
#define ADMISSION_GPU_FAULT_RECEIPT_VERSION 1u
/* FaultInfo when the SGX FAULT_INFO register (0x17030) was not read: the read
 * is opt-in (device value Wom1GpuFaultInfoRead = 1) because it aborted under
 * earlier mappings (EXP592, EXP671). Same sentinel as the queue snapshot. */
#define ADMISSION_GPU_FAULT_INFO_NOT_READ 0xacce5515abad1deaULL
#define ADMISSION_GPU_FAULT_RESUMED 1u     /* halted seen, resume written */
#define ADMISSION_GPU_FAULT_INFO_READ 2u   /* FaultInfo holds the register */
#define ADMISSION_GPU_FAULT_INFO_VALID 4u  /* FAULT_INFO bit 0 (Asahi regs.rs) */
#define ADMISSION_GPU_FAULT_JOB_KNOWN 8u   /* the event's fence owned the slot */

/* ADMISSION_GPU_FAULT_EVENT.InfoSkip. The state reasons come before the
 * switch, so a run with the switch off still shows whether the read would
 * have been allowed (SWITCH_OFF = only the switch was missing). */
#define ADMISSION_GPU_FAULT_SKIP_NONE 0u         /* read allowed (or an older package) */
#define ADMISSION_GPU_FAULT_SKIP_HOST_HALT 1u    /* no firmware event is being handled */
#define ADMISSION_GPU_FAULT_SKIP_NOT_HALTED 2u   /* halted stayed 0 for 100 ms */
#define ADMISSION_GPU_FAULT_SKIP_RESUME_GIVEN 3u /* the halt was already resumed */
#define ADMISSION_GPU_FAULT_SKIP_SWITCH_OFF 4u   /* Wom1GpuFaultInfoRead is not 1 */
#define ADMISSION_GPU_FAULT_SKIP_NO_SGX 5u       /* SGX registers not mapped */
#define ADMISSION_GPU_FAULT_SKIP_RESETTING 6u    /* a reset owns or waits for the runtime */

/* The firmware status words of one event, after the bounded wait. Resumed:
 * the driver has resumed a halt of this boot; ResumedHaltCount is the
 * firmware's halt_count at the latest of them. A Fault message carries no
 * counter (Asahi fw/channels.rs EventMsg::Fault), so halt_count identifies
 * its halt like the counter of a Timeout message. */
typedef struct _ADMISSION_GPU_HALT_STATE {
  unsigned int HaltCount, Halted, Resume;
  unsigned int Resumed, ResumedHaltCount;
} ADMISSION_GPU_HALT_STATE;

/* 1 when the firmware runs and its latest halt is one the driver already
 * resumed: an event seen in this state is late or repeated. */
unsigned int AdmissionGpuHaltAlreadyResumed(const ADMISSION_GPU_HALT_STATE *State);
/* ADMISSION_GPU_FAULT_SKIP_NONE when FAULT_INFO may be read, else why not. */
unsigned int AdmissionGpuFaultInfoSkip(const ADMISSION_GPU_HALT_STATE *State,
    unsigned int HostHalt, unsigned int Resetting, unsigned int SwitchOn,
    unsigned int SgxMapped);

typedef struct _ADMISSION_GPU_FAULT_EVENT {
  unsigned int Sequence;        /* 1-based event number of this boot */
  unsigned int EventKind;       /* firmware event: 0 Fault, 4 Timeout */
  unsigned int Fence;           /* WDDM fence of the pending job */
  unsigned int ProcessId;       /* submitting process; 0 unknown */
  unsigned int SubmitToEventMs; /* job kick to event */
  unsigned int HaltCount;       /* firmware status halt_count (+0x10) */
  unsigned int Flags;           /* ADMISSION_GPU_FAULT_* */
  unsigned int InfoSkip;        /* why FAULT_INFO was not read: ADMISSION_GPU_FAULT_SKIP_* */
  unsigned long long ContextToken; /* ADMISSION_RENDER_CONTEXT of the job */
  unsigned long long FaultInfo;    /* raw FAULT_INFO or ..._NOT_READ */
} ADMISSION_GPU_FAULT_EVENT;

typedef struct _ADMISSION_GPU_FAULT_RECEIPT {
  unsigned int Version, Bytes;
  unsigned int Events;      /* Timeout/Fault events seen */
  unsigned int Resumed;     /* events whose job the firmware dropped */
  unsigned int NotHalted;   /* events without a halt within 100 ms */
  unsigned int ValidFaults; /* events with a valid FAULT_INFO */
  ADMISSION_GPU_FAULT_EVENT First;      /* first event of the boot */
  ADMISSION_GPU_FAULT_EVENT FirstValid; /* first with a valid FAULT_INFO */
  ADMISSION_GPU_FAULT_EVENT Last;
} ADMISSION_GPU_FAULT_RECEIPT;

void AdmissionGpuFaultReceiptInitialize(ADMISSION_GPU_FAULT_RECEIPT *Receipt);
/* Numbers Event and counts it; it becomes First (first event), FirstValid
 * (first with a valid FAULT_INFO) and Last. */
void AdmissionGpuFaultReceiptRecord(ADMISSION_GPU_FAULT_RECEIPT *Receipt,
    ADMISSION_GPU_FAULT_EVENT *Event);

/* Wom1GpuFaultMapping v2: first valid fault, before firmware recovery.
 * CPU metadata only; NativePresent is the acknowledged software graph, not
 * a hardware page-table read. Status preserves unknown versus absent. */
typedef enum _ADMISSION_GPU_FAULT_MAPPING_STATUS {
  AdmissionGpuFaultMappingUnavailable = 0,
  AdmissionGpuFaultMappingBusy,
  AdmissionGpuFaultMappingIdentity,
  AdmissionGpuFaultMappingVm,
  AdmissionGpuFaultMappingUncertain,
  AdmissionGpuFaultMappingNoTable,
  AdmissionGpuFaultMappingNoShadow,
  AdmissionGpuFaultMappingCaptured
} ADMISSION_GPU_FAULT_MAPPING_STATUS;

typedef struct _ADMISSION_GPU_FAULT_MAPPING_PTE {
  unsigned long long GuestIpa, Allocation, AllocationOffset;
  unsigned int Segment, Flags;
} ADMISSION_GPU_FAULT_MAPPING_PTE;

/* EXP1935: freeze the existing paging ring before recovery overwrites it.
 * Historical observations only: a zero Count is unknown, not never-mapped.
 * Match bits: 1 VA overlap, 2 current table/index overlap (whole native group).
 * Flags/Status retain the leaf producer's values, including failed updates.
 * Allocation is an opaque historical token and must never be dereferenced. */
#define ADMISSION_GPU_FAULT_HISTORY_COUNT 8u
typedef struct _ADMISSION_GPU_FAULT_HISTORY {
  unsigned long long Qpc, ProcessId, TableIpa, Allocation, FirstVa, MappingGeneration;
  unsigned int First, Count, ValidCount, Flags, Status, FirstSegment;
  unsigned int Sequence, Match;
} ADMISSION_GPU_FAULT_HISTORY;

typedef struct _ADMISSION_GPU_FAULT_MAPPING {
  unsigned int Version, Bytes, Fence, Status;
  unsigned int OsProcessId, VmSlot, GraphUncertain, CpuOnlyMappings;
  unsigned int JobInFlight, NativePresent, NativeWritable, NativeKind;
  unsigned long long ContextToken, FaultInfo, FaultVa, GraphProcessId;
  unsigned long long RootIpa, ProcessGeneration, MappingGeneration, LeaseToken;
  unsigned long long NativeIpa, TableIpa;
  ADMISSION_GPU_FAULT_MAPPING_PTE Ptes[4];
  /* v2 follows the entire 256-byte v1 prefix. Newest matching records first.
   * HistoryScanned is bounded by the existing ring; HistoryMatches can exceed
   * HistoryCount. Even a complete ring is not a complete mapping lifetime. */
  unsigned int HistoryNext, HistoryScanned, HistoryMatches, HistoryCount;
  ADMISSION_GPU_FAULT_HISTORY History[ADMISSION_GPU_FAULT_HISTORY_COUNT];
} ADMISSION_GPU_FAULT_MAPPING;

/* Wom1GpuReset: the last engine or adapter reset and the state it found;
 * version 2 appends timing and the last ADMISSION_GPU_RESET_HISTORY resets
 * (EXP1303: LONGJOB jobs completed seconds late with four resets, and one
 * receipt could not tell a worker that stopped polling from a job still
 * running on the firmware). Version 5 appends the failure class of the last
 * reset and the firmware restart record. Version 6 appends the TDR-H0 halt
 * observation (ADMISSION_GPU_TDR_HALT_OBSERVE). Version 7 appends the
 * TDR-3H-R1 host-halt recovery (ADMISSION_GPU_TDR_HALT_RECOVER). */
#define ADMISSION_GPU_RESET_RECEIPT_VERSION 7u
#define ADMISSION_GPU_RESET_HISTORY 8u
#define ADMISSION_GPU_RESET_ENGINE 1u   /* DxgkDdiResetEngine */
#define ADMISSION_GPU_RESET_ADAPTER 2u  /* DxgkDdiResetFromTimeout */
typedef enum _ADMISSION_GPU_RESET_QUIESCE {
  AdmissionGpuResetQuiesceNone = 0, /* no render job was active */
  AdmissionGpuResetQuiesceEnded,    /* the firmware ended the job */
  AdmissionGpuResetQuiesceTimeout,  /* still owned by the firmware */
  AdmissionGpuResetQuiesceWorker,   /* the worker did not leave */
  AdmissionGpuResetQuiescePoll,     /* provider or RTKit drain failed */
  AdmissionGpuResetQuiesceBackend,  /* backend left Submitted, job still active */
  AdmissionGpuResetQuiesceState,    /* runtime absent, stopping or resetting */
  /* rc102 (EXP2039): the active job never reached the firmware (its backend
   * submit was refused: backend Ready, queues idle); the reset aborts it. */
  AdmissionGpuResetQuiesceUnsubmitted,
} ADMISSION_GPU_RESET_QUIESCE;

/* T10: the last operation checked by this reset. On failure this identifies
 * the refusing gate; Quiesce further describes the active-job wait. */
typedef enum _ADMISSION_GPU_RESET_STAGE {
  AdmissionGpuResetStageNone = 0,
  AdmissionGpuResetStageValidate,
  AdmissionGpuResetStageQuiesce,
  AdmissionGpuResetStagePrivate,
  AdmissionGpuResetStagePaging,
  AdmissionGpuResetStagePacketActive,
  AdmissionGpuResetStagePacketReset,
  AdmissionGpuResetStageBackendRelease,
  AdmissionGpuResetStageScheduler,
  AdmissionGpuResetStageComplete,
} ADMISSION_GPU_RESET_STAGE;

typedef struct _ADMISSION_GPU_RESET_ENTRY {
  unsigned int EntryMs;          /* interrupt time at entry, ms */
  unsigned int Entry, Status, Quiesce, WaitMs;
  unsigned int PacketState, PacketFence, LastAbortedFence;
  unsigned int SchedulerFaulted;
  unsigned int JobAgeMs;         /* active job's kick to entry; 0 none */
  unsigned int PollAgeMs;        /* worker's last poll to entry */
  unsigned int FirmwareRecoveries;
} ADMISSION_GPU_RESET_ENTRY;

/* v4: read-only samples after the reset owns the idle worker, before/after
 * its bounded poll. QueueMask bits 0/1/2 are TA/3D/compute. ReadMask bits
 * 0/1/2 mean Stamp/Done/Write was read successfully; zero is NOT a value.
 * Flags bits 0/1 retain EventSeen/Complete. These are sequential observations
 * of firmware-shared words, not an atomic GPU snapshot or proof of quiescence. */
typedef struct _ADMISSION_GPU_RECOVERY_QUEUE {
  unsigned int EventNumber, Flags, ReadMask;
  unsigned int Stamp, ExpectedStamp, Done, Write, ExpectedDone, Capacity;
} ADMISSION_GPU_RECOVERY_QUEUE;

typedef struct _ADMISSION_GPU_RECOVERY_SNAPSHOT {
  unsigned int Captured, Fence, Phase, RecoveryPending, QueueMask;
  ADMISSION_GPU_RECOVERY_QUEUE Queues[3];
} ADMISSION_GPU_RECOVERY_SNAPSHOT;

/* rc77 (EXP2005/EXP2007): Wom1GpuFaultPostResume, REG_BINARY, written at the
 * end of every reset quiescence wait: what the firmware did after it was
 * resumed from a Timeout/Fault, and the optional KMD RecoverChannel
 * (Wom1GpuFaultRecoverChannel=1). Sequential CPU reads of shared memory, not
 * an atomic GPU state. rc92 (EXP2027): no SGX register is read here (the
 * GPU may be power-gated after the resume; the FAULT_INFO load wedged the
 * guest), so SgxRead, Sgx17620 and Sgx17630 are 0 and FaultInfo is
 * ADMISSION_GPU_FAULT_INFO_NOT_READ. FAULT_INFO is in Wom1GpuFault (read at
 * the event, before resume), the fault-control registers in
 * Wom1SoftFaultState. */
#define ADMISSION_GPU_POST_RESUME_VERSION 4u
/* v2 (rc92): PollFailure (was Reserved, always 0 in v1) names the poll that
 * ended the wait with the Poll outcome: bits 24-31 source (1 RTKit drain,
 * 2 provider poll), bits 0-7 the RTKit session result or the provider's
 * LastPollGuard, bits 8-15 LastDrainGuard, bits 16-23 LastIngestGuard
 * (each saturated at 0xff); 0 = the wait did not end in a failed poll. */
#define ADMISSION_GPU_POST_RESUME_POLL_RTKIT 1u
#define ADMISSION_GPU_POST_RESUME_POLL_PROVIDER 2u
#define ADMISSION_GPU_POST_RESUME_FORCE_DISABLED 0u
#define ADMISSION_GPU_POST_RESUME_FORCE_NOT_REACHED 1u
#define ADMISSION_GPU_POST_RESUME_FORCE_SENT 2u
#define ADMISSION_GPU_POST_RESUME_FORCE_REFUSED 3u
/* Q13: CPU-owned RTKit/session and queue identity at reset. Captured=0 is
 * unknown (v1/v2). LastRx is the last received message, NOT necessarily the
 * cause of a transport error. No crashlog pointer is dereferenced. Kinds use
 * render_job_window.h: 0 absent, 1 render, 2 render+prelude, 3 compute. */
typedef struct _ADMISSION_GPU_RTKIT_SNAPSHOT {
  unsigned int Captured, Running, CpuReady, CrashlogReplySent;
  unsigned int Crashed, ReceivedCount, LastEndpoint, MailboxValid;
  unsigned int Inbox, Outbox, CrashlogCapacity, CrashlogRequested;
  unsigned int HeadFence, NextFence, HeadKind, NextKind;
  unsigned long long LastPayload, CrashlogGpuAddress;
} ADMISSION_GPU_RTKIT_SNAPSHOT;

typedef struct _ADMISSION_GPU_POST_RESUME_RECEIPT {
  unsigned int Version, Bytes;
  unsigned int Fence, WaitMs;
  unsigned int RegionCFaultControl;     /* RegionC word 0x10fd8 as published */
  unsigned int SgxRead, Sgx17620, Sgx17630;
  unsigned long long FaultInfo;         /* NOT_READ since rc92 (was SGX 0x17030) */
  unsigned int FirmwareStatus[16];      /* first 64 bytes: halt_count +0x10,
                                           halted +0x20, resume +0x30 */
  unsigned int PendingStampsActive;     /* RegionC pending_stamps with bit 0 */
  unsigned int RegionCFaultInfo[6];     /* RegionC fault_info (Asahi FaultInfo) */
  unsigned int ComputeRptrRead, ComputeRptr, ComputeDone, ComputeWrite;
  unsigned int PostEvents, PostEventKindMask, LastPostEventKind;
  unsigned int ForceState, ForceResult, ForceMask, ForceAtMs;
  unsigned int PollFailure;             /* v2, ADMISSION_GPU_POST_RESUME_POLL_* */
  ADMISSION_GPU_RTKIT_SNAPSHOT Rtkit;    /* v3, 80-byte CPU-only suffix */
  /* Q15 v4: head TA/3D/compute, then successor TA/3D/compute. Zero
   * denotes an unused queue; kind/fence in Rtkit supplies validity.
   * Expected values from CPU-owned publications, NOT observed retirement. */
  unsigned int ExpectedStamps[6], EventSlots[6];
} ADMISSION_GPU_POST_RESUME_RECEIPT;

/* rc82: Wom1SoftFaultState, REG_BINARY, written once when the GPU runtime has
 * started: whether the KMD reports soft faults to the UMD
 * (AGX_WIN32_DEVICE_FEATURE_SOFT_FAULTS).  Active = Requested (device value
 * Wom1SoftFaults = 1) and the RegionC fault_control word, read back from the
 * published RegionC, is 0xb (Asahi file.rs:333-335).  The SGX fault-control
 * registers the firmware programs from that word (Asahi fw/initdata.rs:
 * 1154-1155: bit 0 -> 0x17620, bit 1 -> 0x17630) are read only with
 * Wom1GpuFaultControlRead = 1 (SgxRead = 1); otherwise they are 0. */
#define ADMISSION_GPU_SOFT_FAULTS_VERSION 1u
#define ADMISSION_GPU_SOFT_FAULTS_FAULT_CONTROL 0xbu
typedef struct _ADMISSION_GPU_SOFT_FAULTS_RECEIPT {
  unsigned int Version, Bytes;
  unsigned int Requested;            /* Wom1SoftFaults = 1 */
  unsigned int RegionCRead;          /* RegionC mapped and word in range */
  unsigned int RegionCFaultControl;  /* RegionC word 0x10fd8 as published */
  unsigned int Active;               /* reported to the UMD */
  unsigned int SgxRead, Sgx17620, Sgx17630;
  unsigned int Reserved;
} ADMISSION_GPU_SOFT_FAULTS_RECEIPT;

/* v5 (TDR-FIRMWARE-RESTART-RECOVERY.md section 6, stage 1): why the last
 * reset's quiescence failed. NONE: it did not fail (or the reset never owned
 * the runtime). F2: the RTKit crash latch is set. F1: the firmware halted for
 * the job or a Timeout/Fault recovery is still pending (halted, resumed,
 * never retires). F3: neither; nothing separates it from a long job but
 * time. F2 wins over F1: a crashed firmware answers no resume. */
#define ADMISSION_GPU_RESET_CLASS_NONE 0u
#define ADMISSION_GPU_RESET_CLASS_F1 1u
#define ADMISSION_GPU_RESET_CLASS_F2 2u
#define ADMISSION_GPU_RESET_CLASS_F3 3u
/* Halted is the firmware status word (+0x20), 0xffffffff when unmapped. */
unsigned int AdmissionGpuResetFailureClass(unsigned int Quiesce,
    unsigned int RtkitCrashed, unsigned int Halted,
    unsigned int RecoveryPending);

/* v5: the warm firmware restart (stage 2, AdmissionPlatformRuntimeRestart).
 * Until stage 3 its only caller is the drill escape below. Stage is the
 * step the last attempt was in when it ended (COMPLETE on success); a
 * refusal before the runtime was owned counts in Refused, sets
 * RefusedReason and leaves the last attempt's fields alone. */
typedef enum _ADMISSION_FW_RESTART_STAGE {
  AdmissionFwRestartStageNone = 0,
  AdmissionFwRestartStageOwned,           /* Resetting held, worker idle */
  AdmissionFwRestartStageStopWarm,        /* AppleAgxBackendRuntimeStopWarm */
  AdmissionFwRestartStageStopProof,       /* RUN reads 0, ISR closed, no context-0 lease */
  AdmissionFwRestartStageProviderDestroy,
  AdmissionFwRestartStageQueueLifetime,   /* job sequence back to 0 */
  AdmissionFwRestartStageGraphRebuild,    /* initdata graph destroyed and prepared */
  AdmissionFwRestartStageProviderInitialize,
  AdmissionFwRestartStageIsrReopen,
  AdmissionFwRestartStageStartWarm,       /* AppleAgxBackendRuntimeStartWarm */
  AdmissionFwRestartStageLifetimeFresh,   /* AppleAgxG13QueueRuntimeLifetimeIsFresh */
  AdmissionFwRestartStageComplete,
} ADMISSION_FW_RESTART_STAGE;
#define ADMISSION_FW_RESTART_STOP_NONE 0u
#define ADMISSION_FW_RESTART_STOP_ORDERLY 1u /* AP 0x10, IOP 0x10, RUN off */
#define ADMISSION_FW_RESTART_STOP_FORCED 2u  /* RUN off without the acks */
#define ADMISSION_FW_RESTART_FLAG_CPU_CONTROL_READ 0x001u /* CpuControlAfterStop valid */
#define ADMISSION_FW_RESTART_FLAG_ISR_CLOSED 0x002u       /* after the ASC stop */
#define ADMISSION_FW_RESTART_FLAG_ISR_REOPENED 0x004u     /* before the CPU start */
#define ADMISSION_FW_RESTART_FLAG_WARM_PUBLISH 0x008u     /* roots republished without ACTIVATE */
#define ADMISSION_FW_RESTART_FLAG_LIFETIME_FRESH 0x010u
#define ADMISSION_FW_RESTART_FLAG_FORCED_AFTER_BOOT 0x020u /* failed boot left RUN on */
#define ADMISSION_FW_RESTART_FLAG_STATUS_BEFORE 0x040u    /* FirmwareStatusBefore valid */
#define ADMISSION_FW_RESTART_FLAG_STATUS_AFTER 0x080u     /* FirmwareStatusAfter valid */
#define ADMISSION_FW_RESTART_FLAG_LINE_LISTED 0x100u      /* ACPI lists the mailbox line */
#define ADMISSION_FW_RESTART_FLAG_INBOX_READ 0x200u       /* InboxControlAfterStop valid */
#define ADMISSION_FW_RESTART_FLAG_OUTBOX_READ 0x400u      /* OutboxControlAfterStop valid */
#define ADMISSION_FW_RESTART_REFUSED_NOT_ALLOWED 1u /* Wom1FwRestartDrillAllowed != 1 */
#define ADMISSION_FW_RESTART_REFUSED_PAYLOAD 2u
#define ADMISSION_FW_RESTART_REFUSED_STATE 3u   /* no started runtime, stopping, IRQL */
#define ADMISSION_FW_RESTART_REFUSED_FAULTED 4u /* SchedulerFaulted already set */
#define ADMISSION_FW_RESTART_REFUSED_BUSY 5u    /* a job, packet or reset in flight */
#define ADMISSION_FW_RESTART_REFUSED_WORKER 6u  /* the worker did not go idle */
typedef struct _ADMISSION_GPU_FW_RESTART_RECEIPT {
  unsigned int Restarts, Succeeded, Refused, RefusedReason;
  unsigned int Stage;             /* ADMISSION_FW_RESTART_STAGE */
  unsigned int Status;            /* NTSTATUS of the last attempt */
  unsigned int StopKind;          /* ADMISSION_FW_RESTART_STOP_* */
  unsigned int StopMs, RebuildMs, BootMs, TotalMs;
  unsigned int BackendStopResult, BackendStartResult;
  /* The firmware state machine and the firmware provider after the attempt. */
  unsigned int FirmwarePhase, FirmwareCompletedMask, FirmwareCleanupMask;
  unsigned int FirmwareLastResult, ProviderState;
  unsigned int CpuControlAfterStop; /* raw ASC CPU_CONTROL, RUN = bit 4 */
  unsigned int Flags;               /* ADMISSION_FW_RESTART_FLAG_* */
  /* Bit n: retained-root command n (AGX_RR_*) went through the KMD's own
   * command path during the attempt. PREPARE (1), ACTIVATE (2) and CLOSE
   * (6) have no other sender, so their bits must stay clear. */
  unsigned int RetainedCommandMask;
  unsigned int RetainedFlags;       /* AGX_RR_FLAG_* at the warm publish */
  /* RTKit session at entry: Inbox*Valid | Outbox*Valid << 1 (these survive
   * a restart and can pair with a later failed read) and the crash latch. */
  unsigned int RtkitMailboxValid, RtkitCrashed;
  /* Raw ASC mailbox control words read once after the proven stop, with the
   * ISR closed (FLAG_MAILBOX_READ bit per word). Recorded, not judged:
   * whether a stopped ASC keeps messages in its outbox is not known. */
  unsigned int InboxControlAfterStop, OutboxControlAfterStop;
  unsigned long long EpochBefore; /* retained-root epoch held at entry */
  unsigned long long EpochAfter;  /* epoch the broker returned at the warm publish */
  /* First 64 bytes of the firmware status block (halt_count +0x10, halted
   * +0x20, resume +0x30) before the stop and after the boot. No expected
   * value: H1 records them (design 9.3). */
  unsigned int FirmwareStatusBefore[16], FirmwareStatusAfter[16];
} ADMISSION_GPU_FW_RESTART_RECEIPT;

/* v6 (TDR-H0, opt-in device value Wom1TdrHaltObserve = 1): one observation
 * at DxgkDdiResetFromTimeout entry, before the existing reset. The KMD sends
 * the host halt request (RTKit 0x85 << 48 | N, N in bits 43:0) on endpoint
 * 0x21 and polls the firmware status halt_count for N + 1 for at most
 * ADMISSION_TDR_HALT_OBSERVE_POLL_MS. It never resumes the firmware and
 * changes nothing the reset does afterwards. Status words: halt_count low
 * (+0x10) and high (+0x14) dwords, halted (+0x20), resume (+0x30). Rewritten
 * by every ResetFromTimeout while the switch is on; never by a reset. */
#define ADMISSION_TDR_HALT_OBSERVE_OFF 0u     /* switch off: nothing ran */
#define ADMISSION_TDR_HALT_OBSERVE_RAN 1u     /* request sent or send failed */
#define ADMISSION_TDR_HALT_OBSERVE_SKIPPED 2u /* nothing sent: SkipReason */
#define ADMISSION_TDR_HALT_SKIP_NONE 0u
#define ADMISSION_TDR_HALT_SKIP_STATE 1u  /* no started runtime, stopping, IRQL, RTKit down */
#define ADMISSION_TDR_HALT_SKIP_STATUS 2u /* firmware status block not mapped */
#define ADMISSION_TDR_HALT_SKIP_BUSY 3u   /* Resetting already held */
#define ADMISSION_TDR_HALT_SKIP_WORKER 4u /* the worker did not go idle */
/* TDR-3H-R1 only: nothing was sent because the recovery routine could not
 * resume the firmware afterwards (no pending fence, RegionC pending stamps
 * not mapped). Never set with Wom1TdrHaltObserve alone. */
#define ADMISSION_TDR_HALT_SKIP_RECOVER 5u
#define ADMISSION_TDR_HALT_SKIP_HALTED 6u /* halted or resume was not 0 */
#define ADMISSION_TDR_HALT_SKIP_COUNT 7u  /* halt_count was not N */
#define ADMISSION_TDR_HALT_SKIP_ENDED 8u  /* every queue of the job retired */
#define ADMISSION_TDR_HALT_SKIP_PENDING 9u /* an earlier halt is not resumed yet */
#define ADMISSION_TDR_HALT_NOT_SENT 0xffffffffu
#define ADMISSION_TDR_HALT_NO_CHANGE 0xffffffffu
typedef struct _ADMISSION_GPU_TDR_HALT_OBSERVE {
  unsigned int Observe;       /* ADMISSION_TDR_HALT_OBSERVE_* */
  unsigned int SkipReason;    /* ADMISSION_TDR_HALT_SKIP_* */
  unsigned int Endpoint;      /* RTKit endpoint the request went to */
  unsigned int Sent;          /* N (host recovery count), bits 31:0 */
  unsigned int SendStatus;    /* APPLE_AGX_ASC_RESULT, or NOT_SENT */
  unsigned int Acked;         /* halt_count reached N + 1 */
  unsigned int AckMs;         /* send to ack; the whole poll when not acked */
  unsigned int Polls;         /* status reads in the poll */
  unsigned int FirstChangeMs; /* first read differing from Before, NO_CHANGE */
  unsigned int WorkerWaitMs;  /* wait for the idle worker before the send */
  unsigned int Before[4];     /* halt_count lo, hi, halted, resume */
  unsigned int After[4];
  unsigned int Reserved[2];
} ADMISSION_GPU_TDR_HALT_OBSERVE;

/* v7 (TDR-3H-R1, opt-in device value Wom1TdrHaltRecover = 1): the host halt
 * of ADMISSION_GPU_TDR_HALT_OBSERVE (sent once, recorded there), then, only
 * when the firmware acknowledged it (halt_count == N + 1), the existing
 * firmware-halted recovery routine of the Timeout/Fault event path
 * (AdmissionTransportRecover: clear the pending stamps, halted = 0,
 * resume = 1), through AppleAgxG13QueueRuntimeRecoverHostHalt (R1B), which
 * also sets the queue runtime's RecoveryPending. The unchanged reset follows; its quiescence wait is the
 * observation window. Not acknowledged, send failed or ownership refused:
 * no write beyond the halt message itself. Rewritten by every
 * ResetFromTimeout while the switch is on; all zero while it is off.
 * Status words as in HaltObserve: halt_count lo, hi, halted, resume. */
#define ADMISSION_TDR_HALT_RECOVER_OFF 0u     /* switch off: nothing ran */
#define ADMISSION_TDR_HALT_RECOVER_RAN 1u     /* the recovery routine was called */
#define ADMISSION_TDR_HALT_RECOVER_SKIPPED 2u /* not called: SkipReason */
#define ADMISSION_TDR_RECOVER_SKIP_NONE 0u
#define ADMISSION_TDR_RECOVER_SKIP_HALT 1u      /* halt not sent: HaltObserve.SkipReason */
#define ADMISSION_TDR_RECOVER_SKIP_SEND 2u      /* AppleAgxAscSend failed */
/* No halt_count == N + 1 in time. With Recover = RAN the acknowledgement came
 * later, in the reset's wait, and was resumed there: RecoverMs then counts
 * from the halt message (the same with SKIP_HALT when HaltObserve.SkipReason
 * is SKIP_PENDING: the halt of an earlier reset). One that comes after the reset has returned is
 * resumed by the next job's worker and shows only in Wom1GpuFault. */
#define ADMISSION_TDR_RECOVER_SKIP_NOT_ACKED 3u
/* Outcome. PENDING lasts from the resume until the adapter reset that
 * follows returns; UNOBSERVED: the resume was written but the reset's wait
 * never owned the runtime (no end sample), so nothing classifies it. */
#define ADMISSION_TDR_RECOVER_OUTCOME_NONE 0u
#define ADMISSION_TDR_RECOVER_OUTCOME_PENDING 1u
#define ADMISSION_TDR_RECOVER_OUTCOME_RESET_SUCCEEDED 2u
#define ADMISSION_TDR_RECOVER_OUTCOME_JOB_SILENT 3u   /* resumed, reset failed */
#define ADMISSION_TDR_RECOVER_OUTCOME_STILL_HALTED 4u /* halted != 0 at the end, or never resumed */
#define ADMISSION_TDR_RECOVER_OUTCOME_NOT_ACKED 5u
#define ADMISSION_TDR_RECOVER_OUTCOME_SKIPPED 6u
#define ADMISSION_TDR_RECOVER_OUTCOME_UNOBSERVED 7u
#define ADMISSION_TDR_RECOVER_NEVER 0xffffffffu  /* ms fields: never seen */
#define ADMISSION_TDR_RECOVER_NO_QUEUE 0xffffffffu
#define ADMISSION_TDR_RECOVER_NO_EVENT 0xffffffffu
#define ADMISSION_TDR_RECOVER_EVENT_UNDECODED 0xfffffffeu
/* R1B: AppleAgxG13QueueRuntimeRecoverHostHalt's result. */
#define ADMISSION_TDR_RECOVER_QUEUE_NOT_CALLED 0u
#define ADMISSION_TDR_RECOVER_QUEUE_OK 1u
#define ADMISSION_TDR_RECOVER_QUEUE_INVALID_STATE 2u
#define ADMISSION_TDR_RECOVER_QUEUE_RESET_FAILED 3u
#define ADMISSION_TDR_RECOVER_QUEUE_INVALID_ARGUMENT 4u
/* EventKind the recovery routine records for a host halt (Wom1GpuFault
 * event, Wom1FirmwareRecovery last kind): the RTKit halt message type,
 * outside the firmware's event kinds (APPLE_AGX_G13_EVENT_KIND). */
#define ADMISSION_TDR_HOST_HALT_EVENT_KIND 0x85u
/* A halt of the firmware found by the job poll after its event had been taken
 * as old (AdmissionLateHaltPoll). Not a firmware event kind either. */
#define ADMISSION_LATE_HALT_EVENT_KIND 0x86u
typedef struct _ADMISSION_GPU_TDR_HALT_RECOVER {
  unsigned int Recover;        /* ADMISSION_TDR_HALT_RECOVER_* */
  unsigned int SkipReason;     /* ADMISSION_TDR_RECOVER_SKIP_* */
  unsigned int HostCount;      /* N of the halt message, bits 31:0 */
  unsigned int Fence;          /* pending fence handed to the routine */
  unsigned int ResumeWritten;  /* the routine wrote halted = 0, resume = 1 */
  unsigned int RecoverMs;      /* time inside the routine */
  unsigned int Outcome;        /* ADMISSION_TDR_RECOVER_OUTCOME_* */
  unsigned int QuiesceEnd;     /* the end-of-wait sample was taken */
  /* ms after the resume write; NEVER when no sample showed it. The routine
   * writes halted = 0 itself, so HaltedZeroMs 0 is that write; ReHaltMs is
   * the first sample with halted != 0 again. */
  unsigned int HaltedZeroMs, ResumeClearMs, ReHaltMs, QuiesceEndMs;
  unsigned int Samples;        /* status samples after the resume */
  unsigned int EventsAfter;    /* event ring messages drained after it */
  unsigned int LastEventKind;  /* APPLE_AGX_G13_EVENT_KIND, or NO_EVENT */
  unsigned int HungQueue;      /* 0 TA, 1 3D, 2 compute, or NO_QUEUE */
  unsigned int HungDone, HungWrite, HungStamp, HungExpectedStamp;
  unsigned int AfterResume[4];  /* right after the routine returned */
  unsigned int AtQuiesceEnd[4]; /* end of the reset's quiescence wait */
  unsigned int HungReadMask;    /* Hung* read: bit 0 stamp, 1 done, 2 write */
  unsigned int QueueResult;     /* ADMISSION_TDR_RECOVER_QUEUE_* (R1B) */
} ADMISSION_GPU_TDR_HALT_RECOVER;
/* Bound of the halted wait inside AdmissionTransportRecover (its own 100 ms
 * deadline, unchanged). With Wom1TdrHaltRecover the ack poll is shortened by
 * this much so the DDI-entry work stays within the H0 bound. */
#define ADMISSION_TDR_HALT_RECOVER_ROUTINE_MS 100u

/* TDR-3H-R1 step rule (pure): after the halt, call the recovery routine only
 * when the halt was sent (SendOk) and acknowledged (Acked). Returns
 * ADMISSION_TDR_RECOVER_SKIP_NONE to call it, otherwise the skip reason;
 * with a skip reason nothing more is written to the firmware. HaltSent = 0
 * means the halt observation itself was skipped (no message). */
unsigned int AdmissionTdrHaltRecoverStep(unsigned int HaltSent,
    unsigned int SendOk, unsigned int Acked);
/* TDR-3H-R1 outcome (pure): the class of Recover once the adapter reset
 * with Entry returned (ResetSucceeded = NT_SUCCESS). Only a PENDING outcome
 * of an ADAPTER reset changes; every other value is returned unchanged, so
 * the switch-off block (all zero) stays zero. */
unsigned int AdmissionTdrHaltRecoverOutcome(
    const ADMISSION_GPU_TDR_HALT_RECOVER *Recover, unsigned int Entry,
    unsigned int ResetSucceeded);
/* TDR-3H-R1 (pure): the queue the hung job was waiting on at the start of
 * the reset's wait: the first queue of the job's mask whose done pointer was
 * read and differs from its expected end, else the first queue of the mask;
 * ADMISSION_TDR_RECOVER_NO_QUEUE without a captured job. */
unsigned int AdmissionTdrHaltRecoverHungQueue(
    const ADMISSION_GPU_RECOVERY_SNAPSHOT *Before);

/* Recovery (pure): 1 when every queue of the captured job was read and stands
 * at its expected end, so the job has ended and no halt is needed: the reset's
 * own wait takes the completion. Anything unread counts as not ended. */
unsigned int AdmissionTdrHaltRecoverJobEnded(
    const ADMISSION_GPU_RECOVERY_SNAPSHOT *Before);

/* Wom1GpuHangStreamData (opt-in device value Wom1GpuHangStream = 1): where the hung
 * job's command streams are and their first and last bytes, copied once per
 * fence before the firmware is resumed, or at the reset when no event came.
 * Head and Tail are a program's command words: local evidence, never a
 * tracked file. Other users of the PC may be able to read the device key, so
 * the switch is never on by default and the value is deleted once saved. Nothing is waited for: a busy lock, a job that no longer owns
 * its page tables or a page without proof is recorded as such and not read. */
#define ADMISSION_GPU_HANG_STREAM_VERSION 1u
#define ADMISSION_GPU_HANG_STREAM_BYTES 256u
#define ADMISSION_GPU_HANG_JOB_SLOTS 8u
#define ADMISSION_GPU_HANG_SOURCE_EVENT 1u /* firmware event, or host halt */
#define ADMISSION_GPU_HANG_SOURCE_RESET 2u /* a reset's wait, no event before */
typedef enum _ADMISSION_GPU_HANG_STATUS {
  AdmissionGpuHangNone = 0,      /* no such stream in this job */
  AdmissionGpuHangCopied,        /* all bytes copied */
  AdmissionGpuHangUnknownJob,    /* no stream was noted for the fence */
  AdmissionGpuHangBusy,          /* page-table lock held elsewhere */
  AdmissionGpuHangIdentity,      /* the fence is not a running job */
  AdmissionGpuHangUncertain,     /* the job does not own its page tables */
  AdmissionGpuHangNoNative,      /* the GPU has no page at FailVa */
  AdmissionGpuHangNoLogical,     /* no valid Windows page behind FailVa */
  AdmissionGpuHangMismatch,      /* the two name different memory */
  AdmissionGpuHangCopyFailed     /* the physical copy was refused */
} ADMISSION_GPU_HANG_STATUS;
/* Noted when the job is built; one of ADMISSION_GPU_HANG_JOB_SLOTS. */
typedef struct _ADMISSION_GPU_HANG_JOB {
  unsigned long long CdmVa, CdmBytes, VdmVa;
  unsigned int Fence, Reserved;
} ADMISSION_GPU_HANG_JOB;
typedef struct _ADMISSION_GPU_HANG_STREAM {
  unsigned long long Va, Length;  /* Length 0: ends in the stream (VDM) */
  unsigned long long HeadIpa, TailVa, FailVa;
  unsigned int HeadStatus, HeadBytes, TailStatus, TailBytes;
  unsigned char Head[ADMISSION_GPU_HANG_STREAM_BYTES];
  unsigned char Tail[ADMISSION_GPU_HANG_STREAM_BYTES];
} ADMISSION_GPU_HANG_STREAM;
typedef struct _ADMISSION_GPU_HANG_CAPTURE {
  unsigned int Sequence, Source, EventKind, Fence;
  unsigned int ProcessId, VmSlot, Status, Reserved;
  ADMISSION_GPU_HANG_STREAM Cdm, Vdm;
} ADMISSION_GPU_HANG_CAPTURE;
typedef struct _ADMISSION_GPU_HANG_RECEIPT {
  unsigned int Version, Bytes, Captures, Reserved;
  ADMISSION_GPU_HANG_CAPTURE First, Last;
} ADMISSION_GPU_HANG_RECEIPT;
/* The slot of Fence, emptied when Restart; a new fence takes the oldest. */
ADMISSION_GPU_HANG_JOB *AdmissionGpuHangJobSlot(ADMISSION_GPU_HANG_JOB *Slots,
    unsigned int *Next, unsigned int Fence, unsigned int Restart);
const ADMISSION_GPU_HANG_JOB *AdmissionGpuHangJobFind(
    const ADMISSION_GPU_HANG_JOB *Slots, unsigned int Fence);
/* Fills the stream ranges of Capture from Job (NULL: UnknownJob). */
void AdmissionGpuHangCapturePrepare(ADMISSION_GPU_HANG_CAPTURE *Capture,
    const ADMISSION_GPU_HANG_JOB *Job, unsigned int Source,
    unsigned int EventKind, unsigned int Fence);
/* 1 when Fence still needs a capture: none yet, or the lock was busy. */
unsigned int AdmissionGpuHangNeeded(const ADMISSION_GPU_HANG_RECEIPT *Receipt,
    unsigned int Fence);
void AdmissionGpuHangRecord(ADMISSION_GPU_HANG_RECEIPT *Receipt);

typedef struct _ADMISSION_GPU_RESET_RECEIPT {
  unsigned int Version, Bytes;
  unsigned int Resets, Succeeded;
  /* The last attempt. */
  unsigned int Entry;            /* ADMISSION_GPU_RESET_ENGINE/ADAPTER */
  unsigned int Status;           /* NTSTATUS returned */
  unsigned int SchedulerFaulted; /* at entry: file tag << 16 | line */
  unsigned int PacketState;      /* render packet state at entry */
  unsigned int PacketFence;
  unsigned int ActiveFence, CompletedFence, LastSubmittedFence;
  unsigned int PreemptionPhase;
  unsigned int LastAbortedFence;
  unsigned int Quiesce;          /* ADMISSION_GPU_RESET_QUIESCE */
  unsigned int WaitMs;
  unsigned int BackendPhase, ProviderPhase, LastPollGuard; /* at entry */
  unsigned int WorkerBusy;       /* WorkScheduled | WorkersActive << 1 */
  unsigned int Halted;           /* firmware status halted (+0x20) */
  unsigned int FirmwareRecoveries;
  unsigned long long ContextToken;
  /* Version 2. */
  unsigned int EntryMs, JobAgeMs, PollAgeMs;
  unsigned int HistoryCount;     /* valid entries; the last is at
                                    (Resets - 1) % ADMISSION_GPU_RESET_HISTORY */
  ADMISSION_GPU_RESET_ENTRY History[ADMISSION_GPU_RESET_HISTORY];
  /* Version 3, appended after the complete v2 prefix (496 bytes). The stage
   * ring uses the same index as History; old entries are never relabeled. */
  unsigned int Stage;
  unsigned int HistoryStage[ADMISSION_GPU_RESET_HISTORY];
  unsigned int ReservedV3;
  /* v4 follows the complete 536-byte v3 prefix. Latest reset only; samples
   * are cleared even when this attempt never acquires the runtime. */
  ADMISSION_GPU_RECOVERY_SNAPSHOT RetirementBefore, RetirementAfter;
  /* v5 follows the complete 792-byte v4 prefix. The first six words belong
   * to the last reset (cleared at its entry); MailboxValid bit 0/1 says
   * whether Inbox/OutboxControl hold the RTKit session's failure snapshot.
   * Restart is the firmware restart's own record and is never cleared by a
   * reset. */
  unsigned int FailureClass;     /* ADMISSION_GPU_RESET_CLASS_* */
  unsigned int HaltCount;        /* firmware status halt_count (+0x10) */
  unsigned int RtkitCrashed;
  unsigned int MailboxValid, InboxControl, OutboxControl;
  ADMISSION_GPU_FW_RESTART_RECEIPT Restart;
  /* v6 follows the complete 1064-byte v5 prefix. */
  ADMISSION_GPU_TDR_HALT_OBSERVE HaltObserve;
  /* v7 follows the complete 1144-byte v6 prefix. */
  ADMISSION_GPU_TDR_HALT_RECOVER HaltRecover;
} ADMISSION_GPU_RESET_RECEIPT;

/* Firmware restart drill (DxgkDdiEscape payload, in and out): one orderly
 * warm restart of a healthy, idle firmware (hardware stage H1 of
 * TDR-FIRMWARE-RESTART-RECOVERY.md). Refused unless the device value
 * Wom1FwRestartDrillAllowed = 1 (absent = refused) and no job, packet or
 * reset is in flight. On return Status/Stage/Restarts/Succeeded repeat the
 * Wom1GpuReset v5 restart record. */
#define ADMISSION_FW_RESTART_DRILL_MAGIC 0x52525746u /* "FWRR" */
#define ADMISSION_FW_RESTART_DRILL_VERSION 1u
#define ADMISSION_FW_RESTART_DRILL_WARM_ORDERLY 1u
typedef struct _ADMISSION_FW_RESTART_DRILL {
  unsigned int Magic, Version, Bytes, Operation;
  unsigned int Status, Stage, Restarts, Succeeded;
} ADMISSION_FW_RESTART_DRILL;

/* TDR drill (DxgkDdiEscape payload): the KMD strands the next Jobs render
 * jobs of the calling process in the worker, as a worker that left its poll
 * loop would (the EXP1296 state): the job stays with the firmware, dispatch
 * freezes, VidSch's TDR runs the reset's quiescence wait. Refused unless the
 * device value Wom1TdrDrillAllowed = 1. Tool: windows/icd/agx_tdr_drill.c. */
#define ADMISSION_TDR_DRILL_MAGIC 0x44524454u /* "TDRD" */
#define ADMISSION_TDR_DRILL_VERSION 1u
#define ADMISSION_TDR_DRILL_MAX_JOBS 4u
typedef struct _ADMISSION_TDR_DRILL {
  unsigned int Magic, Version, Bytes, Jobs;
} ADMISSION_TDR_DRILL;

/* Explicit one-shot diagnostic: a CDM command-fetch fault in the caller's
 * process, not an unbounded shader. Operation 1 arms, 0 queries. GpuVa is
 * chosen/proven by the KMD, never supplied by the caller. */
#define ADMISSION_GPU_FAULT_DRILL_MAGIC 0x52444647u
typedef struct _ADMISSION_GPU_FAULT_DRILL {
  unsigned int Magic, Version, Bytes, Operation, Armed, Fence;
  unsigned long long GpuVa, FaultInfo;
} ADMISSION_GPU_FAULT_DRILL;

#endif /* APPLE_AGX_RENDER_GPU_FAULT_H */
