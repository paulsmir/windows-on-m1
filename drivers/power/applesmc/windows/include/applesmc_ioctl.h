/* SPDX-License-Identifier: MIT */
#ifndef APPLESMC_IOCTL_H
#define APPLESMC_IOCTL_H
/* Read-only telemetry. The same block is written to the device hardware key as
 * REG_BINARY "SmcTelemetry" (readable with `reg query` over SSH, PWR-R2). */

#define APPLESMC_TELEMETRY_MAGIC 0x31434D53u /* "SMC1" */
#define APPLESMC_TELEMETRY_VERSION 13u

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
    /* v10 (0.1.0.16, PWR10): read-only key path for the sensor tool, counted since this start */
    unsigned int KeyAccess;      /* device value SmcKeyAccess at the last key request (1 = on) */
    unsigned int KeyRequests;    /* IOCTL_APPLESMC_KEY requests that reached the key path */
    unsigned int KeyCommands;    /* SMC commands they sent (also counted in SentSmc) */
    unsigned int KeyRefused;     /* refused without an SMC command (rate cap, policy, size) */
    unsigned int KeyTimeouts;    /* key-path command timeouts (the first one disables the path) */
    unsigned int KeyDisabled;    /* 1: key path disabled for this start after a timeout */
    unsigned int KeyErrors;      /* SMC error answers on the key path (not in Errors) */
    /* v11 (0.1.0.21, EXP2981): absent replies, one READ retry, and one record per timeout.
     * KeyTimeouts (v10) now counts every absent reply on the key path, recovered ones included;
     * a request fails (KeyErrors, hold-off) only when its retry failed too. */
    unsigned int RxMessages;     /* every message read from the I2A side */
    unsigned int TimeoutsAbsent; /* our message taken by the SMC (A2I empty), no reply */
    unsigned int TimeoutsTx;     /* our message not taken: A2I full to the deadline / not empty */
    unsigned int RetriesOk, RetriesFailed; /* READ retried once with a new id */
    unsigned int KeyRetriesOk;   /* key path share of RetriesOk */
    unsigned int ThermalTimeouts, ThermalRetriesOk; /* zone sensor path (PWR11) */
    unsigned int TimeoutRecordCount; /* = Timeouts; the last 8 are below, oldest first */
    struct {
        unsigned int Seq;        /* 1-based timeout number (0: empty slot) */
        unsigned int ElapsedUs;  /* send -> timeout decision */
        unsigned int MsgType;    /* SMC command byte (0x10 READ_KEY ...) */
        unsigned int KeyClass;   /* READ_KEY: first key character; else 0 */
        unsigned int TxWritten;  /* 1: written to A2I; 0: A2I full to the deadline */
        unsigned int Outcome;    /* 0 not retried, 1 retry ok, 2 retry failed, 3 is the retry */
        unsigned int A2iBefore, A2iAfter, A2iAtTimeout, I2aAtTimeout; /* CONTROL words */
        unsigned int TxTotal, RxTotal; /* mailbox writes / reads before this send */
        unsigned int RxSinceSend, IrqSinceSend;
        unsigned int LateDrained; /* drain attempts after the deadline; messages = LateDrained - 1 */
    } TimeoutRecords[8];
    /* v12 (0.1.0.22, EXP2995): the retry discriminator, one entry per TimeoutRecords slot (same
     * Seq). CONTROL words decode as FIFOCNT 23:20, OVERFLOW 18, EMPTY 17, FULL 16, RPTR 15:12,
     * WPTR 11:8, ENABLE 0 (m1n1 proxyclient hw/asc.py). Times in microseconds. */
    struct {
        unsigned int Seq;
        unsigned int WriteUs, FullWaitUs;      /* send start -> written; of that, A2I FULL wait */
        unsigned int A2iPrevOk, I2aPrevOk;     /* last answered command: A2I after write, I2A after reply */
        unsigned int PrevOkAgeUs;              /* its reply -> this send (0xffffffff: none) */
        unsigned int ProbeA2i, ProbeI2a, ProbeDelayUs; /* ~10 ms after the timeout, before the retry */
        unsigned int RetryA2iBefore, RetryA2iAfter, RetryI2aAfter; /* around the retry's write */
        unsigned int RetryWriteUs, RetryFullWaitUs;
        unsigned int RetryA2iReply, RetryI2aReply, RetryReplyUs; /* at its reply (0: none) */
        /* v13 (0.1.0.23): interrupt time (us since boot, same base as SinceBootMs) at the
         * original send start; write = +WriteUs, timeout = +ElapsedUs, retry send =
         * +RetryOffsetUs, retry reply = +RetryOffsetUs+RetryReplyUs */
        unsigned int SendUsLo, SendUsHi;
        unsigned int RetryOffsetUs;            /* 0: no retry */
        unsigned int Key;                      /* READ_KEY key (big-endian 4CC); else 0 */
        unsigned int Caller;                   /* 0 unknown, 1 key path (logger), 2 thermal zone,
                                                * 3 battery, 4 lid/buttons, 5 start/probe */
    } TimeoutDetail[8];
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

/*
 * PWR10: read-only SMC key access for a diagnostic tool (GPU thermal step 0).
 *
 * WINDOWS CONTRACT: METHOD_BUFFERED on the battery device interface; the caller must be an
 * elevated administrator (user-mode requests from any other token: STATUS_ACCESS_DENIED), and
 * the device value SmcKeyAccess (DWORD, Device Parameters, admin-writable only) must be 1,
 * read at every request (absent/0: STATUS_NOT_SUPPORTED, no SMC message). A well-formed request
 * completes STATUS_SUCCESS; Refusal says whether the SMC was asked (APPLESMC_KR_*).
 * SMC CONTRACT: only READ_KEY, GET_KEY_INFO and GET_KEY_BY_INDEX can be sent (the client's
 * command allow-list); reads only of T/P/V/I/B keys and "#KEY"; at most 25 SMC commands per
 * second for the whole key path; one timeout disables the path until the next device start.
 * Op/Refusal/TypeSource values equal enum smc_kop / smc_krefusal / smc_type_source (smc_keys.h).
 */
#define APPLESMC_KEY_VERSION 1u
#define APPLESMC_KOP_COUNT 1u
#define APPLESMC_KOP_BY_INDEX 2u
#define APPLESMC_KOP_INFO 3u
#define APPLESMC_KOP_READ 4u

typedef struct _APPLESMC_KEY_REQUEST {
    unsigned int Version;   /* APPLESMC_KEY_VERSION */
    unsigned int Op;        /* APPLESMC_KOP_* */
    unsigned int Index;     /* BY_INDEX */
    unsigned int Key;       /* INFO / READ: FourCC, first character in the top byte ("Tg05") */
    unsigned int Size;      /* READ: bytes (1..4 without a shared buffer, 1..32 with one) */
    unsigned int TypeHint;  /* READ: FourCC to decode with when no key info exists (0: none) */
} APPLESMC_KEY_REQUEST;

typedef struct _APPLESMC_KEY_RESPONSE {
    unsigned int Version, Op;
    unsigned int Refusal;    /* 0 ok, 7 SMC error (Status/Result), others: nothing was sent */
    unsigned int Status;     /* enum smc_status of the SMC command */
    unsigned int Result;     /* SMC result byte (0x84: no such key) */
    unsigned int Count;      /* COUNT */
    unsigned int Key;        /* key read / described / found at Index */
    unsigned int Index;
    unsigned int Size;       /* INFO: declared size; READ: bytes in Data */
    unsigned int Type;       /* FourCC used: key info, or the hint */
    unsigned int TypeSource; /* 0 none, 1 key info, 2 hint */
    unsigned int Flags;      /* key-info flags: 0x80 read, 0x40 write, 0x10 function */
    unsigned int Decoded;    /* 1: Milli is valid */
    unsigned int SharedBuffer; /* 1: the session has a shared buffer (key info, reads > 4 bytes) */
    long long Milli;         /* value * 1000 in the key's unit (degC, W, V, A) */
    unsigned char Data[32];  /* raw bytes as the SMC returned them (little-endian) */
    unsigned int Requests, Commands, Refused, Timeouts, Disabled, Errors; /* key-path counters */
} APPLESMC_KEY_RESPONSE;

#define IOCTL_APPLESMC_KEY \
    CTL_CODE(FILE_DEVICE_APPLESMC, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS)

/*
 * PWR11 thermal-zone sensor (ACPI\APPL0009, one devnode per zone). It answers the Windows
 * IOCTL_THERMAL_READ_TEMPERATURE (poclass.h) in tenths of a kelvin and writes this receipt to
 * its device key as REG_BINARY "SensorReceipt" at start, on every fail-safe transition and
 * every 30 readings. No new IOCTL: the sensor reads the SMC inside the driver (same binary as
 * the SMC role), through a separate read-only key path.
 */
#define APPLESMC_SENSOR_RECEIPT_MAGIC 0x52534D53u /* 'SMSR' */
#define APPLESMC_SENSOR_RECEIPT_VERSION 1u
/* ConfigStatus */
#define APPLESMC_SENSOR_CFG_OK 0u
#define APPLESMC_SENSOR_CFG_DSD_EVAL 1u   /* _DSD evaluation failed */
#define APPLESMC_SENSOR_CFG_MISSING 2u    /* a required property is absent */
#define APPLESMC_SENSOR_CFG_INVALID 3u    /* values out of range (smc_thermal_cfg_check) */

typedef struct _APPLESMC_SENSOR_RECEIPT {
    unsigned int Magic, Version;
    unsigned int Uid;            /* ACPI _UID of the sensor device (0 if unknown) */
    unsigned int Key, Size, Type;
    unsigned int PollMs;
    unsigned int ConfigStatus;   /* APPLESMC_SENSOR_CFG_* */
    unsigned int ReportedDk;     /* what Windows gets now */
    unsigned int LastValidDk;
    unsigned int FailsafeDk;
    unsigned int Failsafe;       /* 1: reporting the fail-safe value now */
    unsigned int Ticks, Valid, Invalid;
    unsigned int FailsafeEntries;/* normal -> fail-safe transitions (startup excluded) */
    unsigned int FailsafeTicks;
    unsigned int CrtSuppressed;
    unsigned int ReadOk, ReadRefused, ReadSmcError, ReadNoSmc, ReadUndecoded;
    unsigned int LastRefusal;    /* enum smc_krefusal of the last failed read */
    unsigned int WaitRequests, WaitImmediate, WaitQueued, WaitSatisfied, WaitExpired, WaitBad;
    unsigned int BootId, SinceBootMs;
    unsigned int Writes;
} APPLESMC_SENSOR_RECEIPT;

#endif
