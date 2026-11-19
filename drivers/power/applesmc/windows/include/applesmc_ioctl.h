/* SPDX-License-Identifier: MIT */
#ifndef APPLESMC_IOCTL_H
#define APPLESMC_IOCTL_H
/* Read-only telemetry. The same block is written to the device hardware key as
 * REG_BINARY "SmcTelemetry" (readable with `reg query` over SSH, PWR-R2). */

#define APPLESMC_TELEMETRY_MAGIC 0x31434D53u /* "SMC1" */
#define APPLESMC_TELEMETRY_VERSION 4u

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
        unsigned char Size, Flags, Verdict, Reserved;
    } KeyInfo[27];
} APPLESMC_TELEMETRY;

#define FILE_DEVICE_APPLESMC 0x8a53u
#define IOCTL_APPLESMC_TELEMETRY \
    CTL_CODE(FILE_DEVICE_APPLESMC, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS)

#endif
