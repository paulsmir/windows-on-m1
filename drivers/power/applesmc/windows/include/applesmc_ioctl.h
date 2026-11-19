/* SPDX-License-Identifier: MIT */
#ifndef APPLESMC_IOCTL_H
#define APPLESMC_IOCTL_H
/* Read-only telemetry. The same block is written to the device hardware key as
 * REG_BINARY "SmcTelemetry" (readable with `reg query` over SSH, PWR-R2). */

#define APPLESMC_TELEMETRY_MAGIC 0x31434D53u /* "SMC1" */
#define APPLESMC_TELEMETRY_VERSION 9u

typedef struct _APPLESMC_TELEMETRY {
    unsigned int Magic, Version;
    int LastStartStatus;           /* NTSTATUS of the last SMC start */
    unsigned int RtkPhase, RtkFault, RtkFlags, RtkVersion;
    unsigned long long Shmem;
    unsigned int KeyCount, BatteryUsable, Bcf0Size, Polls;
    unsigned int Commands, Timeouts, Errors, IdMismatch, MboxFull, Notifications;
    unsigned int KeysChecked, KeysUsable, KeysMismatch;
    unsigned int SyslogAcks, IoreportAcks, UnknownMsgs;
    unsigned int BatteryTag;
    unsigned int AllowRtkitWake, InD0;
    /* last derived view (batclass units) */
    unsigned int PowerState, Capacity, FullCapacity, DesignCapacity, Voltage;
    int Rate;
    unsigned int TemperatureDk, EstimatedTimeS, CycleCount;
    unsigned int Percent, ChargeState, ChargeLimitPct, Healthy;
    /* raw readings, indexed by enum smc_bkey; RawPresent bit i = key i read */
    unsigned int RawPresent;
    long long Raw[27];
    /* v3 (0.1.0.5, PWR-E1): mailbox interrupt and lid / power key */
    unsigned int InterruptPresent, IsrCalls, IsrMessages, IsrSpurious, RingDropped;
    unsigned int EventsSeen, EventsUnknown;
    unsigned int ButtonsEnabled, LidPresent, PwrPresent, LidClosed, LidChanges, PwrPresses;
    unsigned int ButtonPolls, ButtonReadErrors;
    unsigned int LidReported, PwrReported; /* IOCTL_GET_SYS_BUTTON_EVENT completed with a word */
    unsigned int SweepDiscarded, SweepMgmt; /* before a session: stale SMC replies, mgmt (count only) */
    /* v4 (0.1.0.10, EXP2734 follow-up): per battery key, what GET_KEY_INFO answered and the
     * verdict (enum smc_kverdict: 0 unchecked, 1 absent, 2 not readable, 3 size, 4 type,
     * 5 usable, 6 live ok, 7 live fail), indexed like Raw[]. */
    unsigned int KeysNegative, BatteryDeclSigned;
    struct {
        unsigned int Type; /* FourCC as GET_KEY_INFO returns it (big-endian packed) */
        unsigned char Size, Flags, Verdict, Result; /* Result: SMC result of a failing live probe (v7) */
    } KeyInfo[27];
    /* v5 (0.1.0.11, PWR-B0 standing mode) */
    unsigned int StartMode;      /* APPLESMC_MODE_* in effect at the last start */
    unsigned int BringUpPath;    /* enum smc_bringup of the last start (0 = none / legacy) */
    unsigned int StartDurationUs;
    unsigned int QuiesceResult;  /* APPLESMC_QUIESCE_* of the last ReleaseHardware */
    /* v6 (0.1.0.12): every mailbox write since the client was initialised, by endpoint class.
     * The default path must leave SentMgmt at 0 (bench assertion). */
    unsigned int SentMgmt, SentSystem, SentSmc;
    unsigned int WakeFallback;   /* SmcWakeFallback in effect (0 = default: never wake) */
    /* v7 (0.1.0.13, EXP2787 findings) */
    unsigned int ProbeMisses;    /* live key-probe reads that failed (absent keys, BCF0 size search) */
    unsigned int LastResult;     /* SMC result byte of the last failing command */
    unsigned int CapacityPct;    /* Capacity * 100 / FullCapacity: the percentage Windows shows */
    unsigned int TelemetryWrites;/* registry snapshots written (change or every 30 s) */
    unsigned int IdFallback;     /* 1: UniqueID from smc_battery_unique_id (BMSN unreadable) */
    /* v8 (0.1.0.14, EXP2788): identity of the boot and of the device start this snapshot is from */
    unsigned int BootTimeUnix;   /* Windows boot instant, Unix seconds (system time - time since boot) */
    unsigned int StartCount;     /* device starts since install, this start's number */
    /* v9 (0.1.0.15, EXP2794: the wall clock is not corrected yet on a cold boot) */
    unsigned int BootId;         /* KUSER_SHARED_DATA.BootId: the OS loader's boot sequence number */
    unsigned int CapacityPermille; /* Capacity * 1000 / FullCapacity, truncated (0xffffffff unknown) */
    unsigned int SinceBootMs;    /* time since boot at this start (interrupt time), ms */
} APPLESMC_TELEMETRY;

/* PWR-B0: device key SmcStartMode (DWORD). Absent or 1 = standing: live attach ONLY by
 * default; the W0 wake when the probe gets no answer only with SmcWakeFallback=1 (opt-in, not
 * yet run on such a boot path); never the RTKit quiesce unless QuiesceOnRelease=1.
 * 0 = kill switch: 0.1.0.10 behaviour exactly (live attach, one-shot AllowRtkitWake arm). */
#define APPLESMC_MODE_LEGACY 0u
#define APPLESMC_MODE_STANDING 1u
#define APPLESMC_QUIESCE_NONE 0u        /* no ReleaseHardware yet */
#define APPLESMC_QUIESCE_NOT_OWNED 1u   /* session not woken by this driver (live / none) */
#define APPLESMC_QUIESCE_SKIPPED 2u     /* owned, left running by policy (EXP2410/EXP2414) */
#define APPLESMC_QUIESCE_OK 3u
#define APPLESMC_QUIESCE_FAILED 4u

/* Device value StartReceipt (REG_BINARY), written after every start attempt. Counts and codes
 * only. */
#define APPLESMC_START_RECEIPT_MAGIC 0x30424D53u /* "SMB0" */
typedef struct _APPLESMC_START_RECEIPT {
    unsigned int Magic, Version;  /* Version 1 */
    unsigned int StartCount;      /* starts since install (device key StartCount + 1) */
    unsigned int Mode, Path;      /* APPLESMC_MODE_*, enum smc_bringup */
    int ClientStatus;             /* enum smc_status of the bring-up */
    int NtStatus;                 /* LastStartStatus */
    unsigned int DurationUs;
    unsigned int RtkPhase, RtkFault, RtkFlags;
    unsigned int Commands, Timeouts, KeysUsable, BatteryUsable;
    unsigned int PrevQuiesce;     /* APPLESMC_QUIESCE_* recorded by the previous stop */
    /* Version 2 (0.1.0.12) */
    unsigned int WakeFallback;    /* SmcWakeFallback in effect */
    unsigned int SentMgmt, SentSystem, SentSmc; /* mailbox writes during this start */
    unsigned int PowerState, Capacity, FullCapacity, DesignCapacity, ChargeState, Percent;
    /* Version 3 (0.1.0.14, EXP2788): a receipt is bound to one boot and one device start, and is
     * rewritten as STARTED at the very beginning of PrepareHardware, so a start that dies early
     * never leaves the previous start's result behind. */
    unsigned int BootTimeUnix;    /* Windows boot instant, Unix seconds */
    unsigned int State;           /* APPLESMC_RECEIPT_STARTED or APPLESMC_RECEIPT_RESULT */
    /* Version 4 (0.1.0.15, EXP2794): identity without the wall clock. BootTimeUnix stays as an
     * informative stamp only (on a cold boot it shows the previous shutdown's clock). */
    unsigned int BootId;          /* KUSER_SHARED_DATA.BootId of this boot */
    unsigned int SinceBootMs;     /* time since boot when PrepareHardware began, ms */
} APPLESMC_START_RECEIPT;
#define APPLESMC_RECEIPT_STARTED 1u /* PrepareHardware began; no result yet */
#define APPLESMC_RECEIPT_RESULT 2u  /* D0Entry finished the bring-up (success or failure) */

#define FILE_DEVICE_APPLESMC 0x8a53u
#define IOCTL_APPLESMC_TELEMETRY \
    CTL_CODE(FILE_DEVICE_APPLESMC, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS)

#endif
