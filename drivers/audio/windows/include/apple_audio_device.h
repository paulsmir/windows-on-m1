/*
 * AppleAudio - KMDF + ACX audio driver for Apple-silicon Macs: headphone
 * render and headset-microphone capture over the one headphone link.  The machine (routing, parts, MMIO) is selected at
 * PrepareHardware from the ACPI AMID string and the generated machine table.
 *
 * Ownership (DESIGN.md section 3): the headphone MCA frontend/backend, its
 * NCO channel and ADMAC channel and the codec I2C controller.  It never
 * touches PMGR, DART, GPIO or the machine's speaker ports: m1n1 powers the
 * domains, programs the clock muxes, holds the speaker SDZ line low and owns
 * the DART.
 */
#pragma once

#define AA_KERNEL_MODE 1
#include <ntddk.h>
#include <windef.h>
#define NOBITMAP
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <wdf.h>
#include <acx.h>

#include "apple_audio_hw.h"
#include "apple_audio_codecs.h"
#include "apple_dart.h"
#include "apple_audio_machine.h"
#include "apple_audio_dev_model.h"
#ifdef AA_SPEAKER_PROTECTION
#include "speaker_supervisor.h" /* stage 3, build flag only (SPEAKER_STAGE3.md) */
#include "apple_audio_spk_link.h" /* track B: the speaker render stream (P3 TX part) */
#include "apple_audio_spk_rcpt.h" /* receipts package after EXP2770: SpkLinkRcpt, SpkPcmRcpt */
#include "apple_audio_spk_sense.h" /* sense stage 1: SpkSenseRcpt (diagnostic) */
#include "apple_audio_spk_shadow.h" /* the protection model as a shadow: SpkShadowRcpt (diagnostic) */
#endif

#define AA_POOL_TAG 'oduA'

/* Memory roles from tools/generate_audio_contract.py (aa_mmio_role), Mem[] indexed by role:
 * AA_MEM_COUNT required ranges, plus any of the machine's optional ones (P1 amp bus, P2 SDZ guard
 * page: AmpBus / SpeakerPrereq ACPI variants), which the default build maps but never accesses
 * (the speaker build's speaker.c accesses the guard page only).  Each
 * _CRS range is identified by its exact base and size. */
#define AA_MEM_COUNT AA_MMIO_COUNT
#define AA_MEM_MAX AA_MMIO_MAX
#define AA_IRQ_ADMAC AA_IRQ_ROLE_ADMAC
#define AA_IRQ_COUNT AA_IRQ_ROLE_COUNT

typedef struct _AA_MMIO {
    PHYSICAL_ADDRESS Physical;
    SIZE_T Length;
    volatile UCHAR *Virtual;
} AA_MMIO;

/* One RT packet buffer pair per direction handed to ACX (ping-pong). */
#define AA_RT_PACKETS AA_RT_RING_PACKETS
#define AA_FRAME_BYTES AA_HP_FRAME_BYTES /* one source: apple_audio_hw.h (the speaker frame is the same size) */

typedef struct _AA_RT_BUFFER {
    PVOID Raw;        /* allocation (over-allocated for 16 KiB alignment) */
    PVOID Va;         /* 16 KiB aligned start inside Raw */
    PHYSICAL_ADDRESS Pa;
    PMDL Mdl;
    SIZE_T Bytes;     /* multiple of 16 KiB */
    ULONGLONG Iova;   /* audio DART stream address */
    BOOLEAN Mapped;
} AA_RT_BUFFER;

/* Audio DART stream tables: one L1 + one L2 (the 1 MiB window sits in L1[0]). */
typedef struct _AA_DART_TABLES {
    PVOID Raw;
    volatile ULONGLONG *L1;
    volatile ULONGLONG *L2;
    PHYSICAL_ADDRESS L1Pa;
    PHYSICAL_ADDRESS L2Pa;
    BOOLEAN StreamEnabled;
} AA_DART_TABLES;

/* One direction of the headphone link (render = ADMAC TX, capture = ADMAC RX). */
/* Stream receipt (EXP2739: 55 creates, no allocation, nothing told us why).  One per direction, written to
 * Services\AppleAudio\Parameters as StreamRcptTx / StreamRcptRx at every passive-level callback.  Diagnostic
 * only: no decision reads it. */
enum aa_stream_step {
    AA_SS_CREATE = 0,      /* EvtAcxCircuitCreateStream (status = what we returned) */
    AA_SS_RTCREATE,        /* AcxRtStreamCreate */
    AA_SS_ALLOC,           /* EvtAcxStreamAllocateRtPackets (refusals included) */
    AA_SS_FREE,
    AA_SS_PREPARE,
    AA_SS_RUN,
    AA_SS_PAUSE,
    AA_SS_RELEASE,
    AA_SS_CLEANUP,
    AA_SS_HWLAT,
    AA_SS_MCA_ARM,         /* HwStart steps */
    AA_SS_ADMAC_START,
    AA_SS_MCA_RUN,
    AA_SS_RAMP,
    AA_SS_COUNT
};
#define AA_CODEC_SNAP_N 12u
typedef struct _AA_STREAM_RECEIPT {
    ULONG Calls[AA_SS_COUNT];
    LONG Last[AA_SS_COUNT];
    ULONG AcxPackets, PacketSize, ChunkBytes;      /* last AllocateRtPackets request and the DMA chunk */
    ULONG Rate, Channels, BitsPerSample, ValidBits, BlockAlign;
    GUID SubFormat;
    ULONGLONG CompletedAtPause;
    ULONG AdmacErrors;
    UCHAR CodecRegs[AA_CODEC_SNAP_N];               /* render output path read back at Run (order: AaCodecSnapRegs) */
    /* 0.1.12.7 (EXP2742: 1-packet ALLOC succeeded, then 0x800705AA before PREPARE): what ALLOC handed to ACX. */
    ULONG MdlBytes[2];      /* RtPacketBuffer byte count per packet (0 = none) */
    ULONG RtOffset[2];      /* RtPacketOffset per packet */
    LONG AllocStatus;       /* first failing status inside PK_ALLOC (contiguous memory, MDL), 0 = all succeeded */
    ULONG BufferFlags;      /* bit 0: non-cached contiguous memory, bit 1: MDL trimmed to the page-rounded packet */
} AA_STREAM_RECEIPT;

/* Jack receipt (EXP2739: an unplug that was likely not seen): JackRcpt under the service Parameters key. */
typedef struct _AA_JACK_RECEIPT {
    ULONG LastRaw;          /* TSRS_PLUG_STATUS of the last successful poll read */
    ULONG RawAtPlug;        /* raw value that produced the last plugged state */
    ULONG RawAtUnplug;      /* raw value that produced the last unplugged state */
    ULONG Changes;
    ULONG TransitionReads;  /* reads that decoded as "transition" (state kept) */
    ULONG PollErrors;       /* failed I2C reads in the poll (state kept) */
    ULONGLONG LastChangeTime; /* interrupt time (100 ns) of the last change */
    ULONG Forced;           /* ForceJackPlugged read as 1 at PrepareHardware (diagnostic) */
} AA_JACK_RECEIPT;

/*
 * Position / DMA timing receipt (0.1.12.10, browser stutter after EXP2743-2745): PosRcptTx / PosRcptRx under the
 * service Parameters key, written with StreamRcpt.  No decision reads it.
 */
#define AA_POS_RING_N 64u
#define AA_POS_SECONDS_N 64u
#define AA_STALE_PROBES 16u
typedef struct _AA_POS_SAMPLE {
    ULONG TUs;          /* query time, microseconds since the first Run after Prepare */
    ULONG Frames;       /* reported PositionInBlocks (low 32 bits) */
    ULONG Residue;      /* RESIDUE second read (bytes left in the current descriptor); 0 without a register read */
    USHORT Completed;   /* CompletedPackets (drained DMA chunks), low 16 bits */
    UCHAR Ring;         /* REPORT_RING second read: bits 1:0 write slot, 2 EMPTY, 3 FULL, 5:4 read slot, 6 ERR */
    UCHAR Path;         /* enum aa_rt_pos_path */
} AA_POS_SAMPLE;
typedef struct _AA_POS_RECEIPT {
    ULONG Version;          /* 2 (0.1.12.11) */
    ULONG Queries;          /* GetPresentationPosition calls */
    ULONG ZeroAdvance;      /* queries while running that returned the same frames as the previous one */
    ULONG MaxStepFrames;    /* largest advance between two queries while running */
    ULONG MaxGapUs;         /* largest time between two queries while running */
    ULONG PathCount[5];     /* per enum aa_rt_pos_path */
    ULONG Rejects;          /* aa_rt_pos_state.rejects (range + back) */
    ULONG Back;             /* aa_rt_pos_state.back */
    ULONG Disabled;         /* 1: residue path disabled for this stream (AA_RT_POS_REJECT_LIMIT) */
    ULONG Completions;      /* DMA chunk completions since Prepare */
    ULONG MinIntervalUs;    /* between completions, ISR QPC (0xffffffff = none yet) */
    ULONG MaxIntervalUs;
    ULONG MaxIsrToDpcUs;    /* ISR QPC -> DPC drain */
    ULONG MultiPerDpc;      /* completions drained after the first in one DPC (late DPC) */
    ULONG CurSec;           /* seconds since the first Run of the last completion; PerSec[CurSec % 64] */
    ULONG StaleChunks;      /* render: fetched chunks in which a probe equals the previous lap, non-zero */
    ULONG StaleProbes;      /* probes counted in StaleChunks */
    ULONG ZeroEqualProbes;  /* probes equal to the previous lap and zero (silence: ambiguous) */
    ULONG StaleLastBitmap;  /* probe bitmap of the last stale chunk (bit j = probe j at chunk offset j/16) */
    ULONG StaleLastCompletion; /* Completions value of the last stale chunk */
    ULONG RingNext;         /* samples written into Ring (next index = RingNext % 64) */
    USHORT PerSec[AA_POS_SECONDS_N]; /* completions per second, ring by second */
    AA_POS_SAMPLE Ring[AA_POS_RING_N];
    /* Version 2 (0.1.12.11, after EXP2748).  StaleChunks above counts any probe equal to the previous lap; under the
     * residue position the engine rewrites the start of a chunk for the next lap before the completion probe, and the
     * rewrite boundary moves by up to one engine period from lap to lap, so partial equality is expected (EXP2748:
     * 3578 chunks, ~2 probes each, nothing heard).  A chunk the engine did not write at all shows as a FULL match: */
    ULONG StaleFullChunks;      /* all 16 probes equal to the previous lap, not all zero, and not one constant value */
    ULONG StaleFullLastCompletion;
    ULONG FirstZeroAdvanceUs;   /* TUs of the first / last zero-advance query (0 = none) */
    ULONG LastZeroAdvanceUs;
    ULONG ChunkWhileRunning;    /* chunk-path queries with the registers read (residue path disabled) */
    ULONG ChunkLastUs;          /* TUs of the last chunk-path query (0 = before the first Run) */
    ULONG LivePublishes;        /* periodic receipt writes while running (jack poll timer, 1 s) */
} AA_POS_RECEIPT;
C_ASSERT(sizeof(AA_POS_SAMPLE) == 16);
C_ASSERT(sizeof(AA_POS_RECEIPT) == 1280); /* d0-receipt-decode.ps1 offsets */

typedef struct _AA_STREAM_STATE {
    enum aa_rt_dir Dir;
    ULONG AdmacChannel;       /* machine table */
    BOOLEAN HasChannel;       /* AdmacChannel is this direction's (PrepareHardware); the ISR/DPC skip it otherwise */
    BOOLEAN Prepared;
    BOOLEAN Running;
    ULONG PacketBytes;        /* ACX packet size */
    ULONG AcxPackets;         /* 1 (timer-driven) or 2 (event-driven), from AllocateRtPackets */
    ULONG ChunkBytes;         /* ADMAC descriptor length (AaRtChunkBytes) */
    AA_STREAM_RECEIPT Rcpt;
    AA_RT_BUFFER Packets[AA_RT_PACKETS];
    PVOID RtArray;            /* the ACX_RTPACKET array handed to ACX for these buffers */
    BOOLEAN CleanupPending;   /* owner deleted above PASSIVE_LEVEL: AaCleanupWork submits CLEANUP */
    ULONG CleanupId;          /* model stream id of that owner */
    ULONG NextId;             /* model stream id for the next ACXSTREAM of this direction */
    ULONG RestoreFailures;    /* receipt RestoreFailTx/Rx */
    ULONGLONG CompletedPackets;   /* reset in Prepare only; continues across Pause -> Run */
    ULONG Rate;               /* stream rate (from the ACX format at CreateStream) */
    BOOLEAN Faulted;          /* DPC saw an ADMAC error and stopped the data; consumed by TakeFault */
    volatile LONG ErrPending; /* ISR -> DPC: CHAN_INTSTATUS error bits */
    ULONG AdmacErrors;        /* receipt: AdmacErrTx / AdmacErrRx */
    ULONGLONG LastCompletionQpc;  /* ISR QPC of the last drained completion (0.1.12.10; was the DPC time) */
    ACXSTREAM Stream;
    /* 0.1.12.10: residue position (StreamLock) and its receipt. */
    volatile LONG64 IsrQpc;       /* QPC at the last DESC_DONE seen by the ISR */
    struct aa_rt_pos_state PosState;
    ULONGLONG RunQpc;             /* first Run after Prepare (0 = not yet) */
    ULONGLONG LastPosQpc;         /* QPC at which the last reported position was valid */
    ULONGLONG LastQueryQpc;
    ULONGLONG LastFrames;
    ULONGLONG PrevIsrQpc;         /* ISR QPC of the previous completion (interval) */
    ULONG StaleSaved[AA_RT_RING_PACKETS][AA_STALE_PROBES][2]; /* render probes at the previous lap */
    BOOLEAN StaleValid[AA_RT_RING_PACKETS];
    AA_POS_RECEIPT Pos;
} AA_STREAM_STATE;

/* One polled I2C transfer as seen by the controller (D0 diagnostics). */
#define AA_I2C_TRACE_N 12u
typedef struct _AA_I2C_TRACE {
    ULONG Op;          /* bit 0 read, bits 7:1 address, bits 15:8 register (read) or first byte (write), bits 23:16 length */
    ULONG SmstaBefore; /* SMSTA after the clear write, before the TX words (stuck XIP/JAM survive the clear) */
    ULONG SmstaAfter;  /* SMSTA at the end of the wait (before it is written back) */
    ULONG WaitUs;      /* elapsed wait, interrupt-time based */
    LONG Status;       /* NTSTATUS of the transfer */
    ULONG Rx;          /* first MRXFIFO word read (reads), else 0 */
} AA_I2C_TRACE;

typedef struct _AA_DEVICE_CONTEXT {
    WDFDEVICE Device;
    const struct aa_machine *Machine;      /* NULL until PrepareHardware */
    const struct aa_hp_codec_ops *Codec;   /* headphone codec backend */
    AA_MMIO Mem[AA_MEM_MAX];
    WDFINTERRUPT Interrupt[AA_IRQ_COUNT];
    BOOLEAN ResourcesValid;
    BOOLEAN CircuitsAdded;   /* AcxDeviceAddCircuit done in PrepareHardware */

    /* Codec state. */
    WDFWAITLOCK I2cLock;
    UCHAR CodecPage;          /* last page written, 0xff = unknown */
    BOOLEAN CodecPresent;
    BOOLEAN JackInserted;
    WDFTIMER JackTimer;
    ULONG LiveTick;           /* jack poll ticks; every 2nd publishes the running streams' receipts */
    ACXJACK Jack;
    ACXCIRCUIT RenderCircuit;
    ACXCIRCUIT CaptureCircuit;
    ACXJACK MicJack;
    BOOLEAN HeadsetMic;       /* last detection found CTIA/OMTP (mic present) */
    UCHAR HsDetStatus;        /* raw HS_DET_STATUS of the last detection */
    ACXVOLUME Volume;
    ACXMUTE Mute;
    LONG VolumeDbX100;        /* level request (centi-dB); capped by the machine hp_max_db */

    /* Link (FE/BE/NCO + codec clocks) shared by both directions. */
    WDFWAITLOCK LinkLock;     /* link users, headset detection */
    ULONG LinkUsers;          /* bit per enum aa_rt_dir (logical; kept across Dx) */
    struct aa_dev_model Model; /* the only stream/power/DMA state (LinkLock) */
    ULONG ModelEventCount[AA_ME_COUNT]; /* receipt ModelEvents (accepted events, LinkLock) */
    /* D0 diagnostics (H1s EXP2686: Code 10 / 0xC000009E from D0Entry, cause not named).  Written by
     * AaD0Receipt only; no decision reads them. */
    ULONG I2cCtl;                         /* CTL value for resets (AaI2cCtlValue with the read REV) */
    ULONG I2cRegs[5];                     /* after AaI2cInit: CTL, SMSTA, IMASK, REV (0x28), XFSTA (0x0c) */
    AA_I2C_TRACE I2cTrace[AA_I2C_TRACE_N]; /* the first AA_I2C_TRACE_N transfers since AaI2cTraceReset */
    ULONG I2cTraceCount;
    AA_JACK_RECEIPT JackRcpt;
    /* DIAGNOSTIC (unattended regression, default 0, INF writes 0 at every install): 1 = the Headphones jack
     * reports connected regardless of tip sense, so the bench can start render streams with nothing plugged (the
     * output goes to an empty jack).  The mic jack, plug detection and headset detection are unchanged. */
    BOOLEAN ForceJackPlugged;
    ULONG DevId;                          /* DEVID bytes AB<<16 | CD<<8 | E as read (0 until read) */
    volatile LONG CleanupDeferred;      /* receipt CleanupDeferred: cleanups that ran above PASSIVE */
    WDFWAITLOCK JackLock;     /* JackPollEnabled vs timer re-arm */
    BOOLEAN JackPollEnabled;
    WDFWORKITEM FaultWork;    /* passive follow-up of an ADMAC error (mute + receipt) */
    WDFWORKITEM CleanupWork;  /* passive stream teardown when cleanup ran above PASSIVE_LEVEL */
    ULONG SampleRate;         /* link rate while LinkUsers != 0 */
    ULONGLONG QpcHz;          /* KeQueryPerformanceCounter frequency (DeviceAdd) */

    /* Stream state, one stream per direction. */
    WDFSPINLOCK StreamLock;
    AA_STREAM_STATE Strm[AA_RT_DIRS];
    AA_DART_TABLES Dart;

#ifdef AA_SPEAKER_PROTECTION
    /* Track B: the speaker render stream (speaker_stream.c).  The circuit exists only in this build and
     * joins the device only when the speaker model is enabled.  The speaker link (MCA FE cluster ->
     * ports, NCO) and the TX data are the speaker model's FSM actions (SpkLock); packet memory, DART
     * slots and the DMA grant are the device model's speaker direction (LinkLock).  SpkDmaGranted
     * (StreamLock) is the only state both touch. */
    ACXCIRCUIT SpeakerCircuit;
    BOOLEAN SpeakerCircuitAdded;
    BOOLEAN SpkDmaGranted;    /* StreamLock: the device model granted the mapped packets (its FSM_START) */
    BOOLEAN SpkLinkValid;     /* StreamLock: SpkLink describes the link the speaker model brought up */
    struct aa_link_config SpkLink; /* for the DPC's data stop (MCA TX of the speaker FE only) */
    volatile LONG SpkDmaFault; /* DPC/revoke -> fault work: AA_SE_DMA_FAULT for the speaker model */
    ACXVOLUME SpkVolume;
    ACXMUTE SpkMute;
    LONG SpkLevel[AA_SPK_CHANNELS]; /* ACX volume level per channel (1/65536 dB), as the element reports it */
    ULONG SpkMuteState;
    struct _AA_SPK_VOL_RECEIPT {
        ULONG Version;        /* 1 */
        ULONG Calls;          /* level or mute assignments */
        LONG RequestedCdb;    /* the louder channel, centi-dB, before the clamp */
        LONG AppliedCdb;      /* handed to SsSetUserVolume (the stage ceiling clamp; mute = the lock floor) */
        LONG CeilingCdb;      /* AA_SPK_STAGE_CEILING_CDB of this build */
        ULONG Clamps;         /* requests above the ceiling */
        ULONG MuteState;      /* 1 = muted (the lock level applied) */
        ULONG StageId;        /* AA_SPK_STAGE_ID */
    } SpkVolRcpt;
    NTSTATUS SpkLinkLastStatus; /* receipt: last failed speaker link action */
    /* Receipts package after EXP2770 (FIRST_SOUND_EXP2770_ANALYSIS.md 5.1 / 5.3; diagnostic, no decision reads
     * them).  SpkLinkRcpt + its sources: SpkRcptLock (a leaf spin lock, taken last, never held across another
     * acquisition); SpkPcm + SpkPcmState: StreamLock (the DPC fills them). */
    WDFSPINLOCK SpkRcptLock;
    BOOLEAN SpkRcptReady;      /* AaSlrLayout succeeded for this machine and channel */
    struct aa_spk_link_rcpt SpkLinkRcpt;
    struct aa_slr_src SpkLinkSrc[AA_SLR_N];
    ULONG SpkDmaDesc[2][4];    /* SpkDmaRcpt: the last descriptor words pushed (SpkRcptLock) */
    ULONG SpkDmaSeq;           /* SpkDmaRcpt: stream starts captured (SpkLock) */
    struct aa_spk_dart_rcpt SpkDart; /* SpkDartRcpt: the stream since its start; points = 0: none (SpkLock) */
#ifdef AA_SPK_DART_TEST
    struct aa_spk_dart_test_rcpt SpkDartTest; /* S-RING test build: switches and result of the last mapping (LinkLock) */
#endif
    struct aa_spk_pcm_rcpt SpkPcm;
    struct aa_spr_state SpkPcmState;
    /* Speaker stage 3 (build flag AA_SPEAKER_PROTECTION, INF switch SpeakerProtection, both
     * default off).  The model decides, the supervisor executes; LinkLock serialises both. */
    struct ss_ctx Spk;
    WDFWAITLOCK SpkLock;      /* the speaker model's own lock: no headphone path holds it */
    WDFTIMER SpkTimer;        /* protection timer (SS_TICK_MS), passive, one-shot re-armed */
    ULONG SpkSenseSeq;        /* sense block sequence (DMA completions) */
    NTSTATUS SpkLastStatus;   /* receipt: last failed speaker action */
    struct sdzp_io SpkPageIo; /* the guard page's accessors (speaker.c), set at PrepareHardware */
    struct sdzp_probe SpkProbe; /* L7: the PrepareHardware probe's answer (SdzGuardRcpt) */
    struct sdzp_clock SpkClock; /* interrupt time vs CNTVCT sample at PrepareHardware (SdzGuardRcpt) */
    ULONG AmpI2cCtl;          /* CTL of the amp_i2c controller (I2C1) once brought up, 0 = not */
    struct ss_amp_bus SpkAmpBus; /* the amp I2C adapter (speaker.c), handed only to the gated executor */
    BOOLEAN SpkB3Armed;       /* SpeakerB3Prepare = 1 at PrepareHardware (model off): run once at D0 entry */
    struct ss_b3_rcpt SpkB3;  /* its receipt (SpkB3Rcpt) */
#ifdef AA_SPK_GUARD_TEST
    BOOLEAN SpkGtLease;       /* SpeakerGuardTest = 2 taken at PrepareHardware (model off): once at D0 entry */
    BOOLEAN SpkGtClock;       /* SpeakerGuardTest = 3 taken at PrepareHardware (model on): once in the timer */
    ULONG SpkGtTicks;         /* consecutive timer ticks with a muted, running stream */
    struct ss_gt_rcpt SpkGt;  /* SpkGuardTestRcpt */
#endif
    ULONG SpkRcptPublishes;   /* SdzGuardRcpt writes */
    /* Sense stage 1 (speaker_sense.c; diagnostic, the protection model never reads it).  SenseBuf: the device model
     * (LinkLock) with the speaker direction's packets; SenseMapped, SenseRunning, SenseLink*, the counters and
     * SenseRcpt: StreamLock (the DPC drains and analyses); the speaker model (SpkLock) starts and stops. */
    BOOLEAN SenseHasChannel;  /* the machine names a sense RX channel (AaMachineSenseAdmacChannel) */
    ULONG SenseChannel;
    AA_RT_BUFFER SenseBuf[AA_RT_RING_PACKETS];
    BOOLEAN SenseMapped;
    BOOLEAN SenseRunning;
    BOOLEAN SenseLinkValid;
    struct aa_link_config SenseLink; /* for the stop (RXB of the sense FE only) */
    ULONGLONG SenseCompleted;
    volatile LONG SenseErrPending;
    ULONGLONG SenseFirstQpc;
    ULONGLONG SenseLastQpc;
    struct aa_snr SenseRcpt;
    struct aa_ring SenseRing;  /* SpkRingRcpt: StreamLock (the DPC sums) */
    /* v2 (after EXP2780): the amp state for the chunk tags.  SenseAmpActive / SenseAmpEpoch: written by the speaker
     * drain (SpkLock), read by the DPC; SensePrev*: the DPC (StreamLock). */
    volatile LONG SenseAmpActive;
    volatile LONG SenseAmpEpoch;
    BOOLEAN SensePrevActive;
    LONG SensePrevEpoch;
    struct aa_shd SenseShadow;        /* StreamLock: the protection model on the captured chunks, receipt only */
    struct aa_shd_rcpt ShadowRcpt;
#ifdef AA_SPK_SENSE_EVIDENCE
    /* Sense connected to the protection model.  The DPC fills SenseFeed (StreamLock); AaSenseWork empties it (SpkLock);
     * a new generation (SENSE_START / SENSE_STOP) is made with both locks held. */
    struct aa_feed SenseFeed;
    WDFMEMORY SenseFeedMemory;
    WDFWORKITEM SenseWork;
#endif
#endif
} AA_DEVICE_CONTEXT, *PAA_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AA_DEVICE_CONTEXT, AaGetDeviceContext)

/* driver.c */
DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AaEvtDeviceAdd;
/*
 * Add-path receipts (H1 EXP2674: Code 31 / 0xC000000D from EvtDeviceAdd with no receipt):
 * HKLM\SYSTEM\CurrentControlSet\Services\AppleAudio\Parameters  AddStep = the step being
 * attempted (999 = EvtDeviceAdd returned success), AddStatus = 0 while in progress, else the
 * NTSTATUS of the failed step.  The INF writes both 0 at install.  Diagnostic only: no decision
 * reads them.  Step numbers: driver.c 10-21, render circuit 100-113, capture circuit 200-213, PrepareHardware AcxDeviceAddCircuit 300/301.
 */
VOID AaAddReceipt(_In_ ULONG Step, _In_ NTSTATUS Status);
/*
 * Receipt instance trailer (after EXP2772: the bench read a SpkAmpRcpt left by the previous experiment as
 * current).  Every REG_BINARY receipt under the service Parameters key (StreamRcpt*, PosRcpt*, JackRcpt,
 * SdzGuardRcpt, SpkB3Rcpt, SpkAmpRcpt, SpkCircuitRcpt, SpkVolRcpt, SpkLinkRcpt, SpkPcmRcpt) carries these 24 bytes
 * appended after its own layout; AaInstance holds the current one.  Instance: a 64-bit id made at AddDevice
 * (performance counter, interrupt time, context address); BootTime: system time minus interrupt time at AddDevice
 * (100 ns since 1601: the boot).  d0-receipt-decode.ps1 prints both and marks a receipt STALE when they differ.
 */
#define AA_RCPT_TRAILER_MAGIC 0x4e494141u /* "AAIN" */
typedef struct _AA_RCPT_TRAILER {
    ULONG Magic;
    ULONG Version;          /* 1 */
    ULONGLONG Instance;
    ULONGLONG BootTime;
} AA_RCPT_TRAILER;
C_ASSERT(sizeof(AA_RCPT_TRAILER) == 24);
VOID AaRcptInstanceInit(_In_ PVOID ContextAddress);
NTSTATUS AaRcptAssign(_In_ WDFKEY Key, _In_ PCUNICODE_STRING Name, _In_reads_bytes_(Len) const VOID *Data, _In_ ULONG Len);
#ifdef AA_SPEAKER_PROTECTION
#ifdef AA_SPK_GUARD_TEST
NTSTATUS AaSpeakerClockGate(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ BOOLEAN On);
#endif
VOID AaSpeakerCircuitReceipt(_In_ NTSTATUS Status);
#endif
#define AA_ADD_STEP(n, call)                                                                     \
    do {                                                                                         \
        AaAddReceipt((n), STATUS_SUCCESS);                                                       \
        status = (call);                                                                         \
        if (!NT_SUCCESS(status)) {                                                               \
            AaAddReceipt((n), status);                                                           \
            return status;                                                                       \
        }                                                                                        \
    } while (0)

/* device.c */
EVT_WDF_DEVICE_PREPARE_HARDWARE AaEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE AaEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY AaEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT AaEvtD0Exit;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED AaEvtD0EntryPostInterruptsEnabled;
EVT_WDF_DEVICE_D0_EXIT_PRE_INTERRUPTS_DISABLED AaEvtD0ExitPreInterruptsDisabled;

/* hw_exec.c */
NTSTATUS AaRunPlan(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ const struct aa_plan *Plan);
NTSTATUS AaCodecRead(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ USHORT Reg, _Out_ PUCHAR Value);
NTSTATUS AaCodecWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ USHORT Reg, _In_ UCHAR Value);

/* i2c.c */
NTSTATUS AaI2cInit(_In_ PAA_DEVICE_CONTEXT Ctx);
/* One controller of role `Role` (enum aa_mmio_role): bring-up, a write, a register read.  The
 * codec functions below are these with AA_MMIO_CODEC_I2C.  Callers hold I2cLock. */
NTSTATUS AaI2cInitBus(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Role, _Out_ PULONG Ctl);
NTSTATUS AaI2cWriteOn(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Role, _In_ UCHAR Addr,
                      _In_reads_(Len) const UCHAR *Data, _In_ ULONG Len);
NTSTATUS AaI2cReadRegOn(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Role, _In_ UCHAR Addr, _In_ UCHAR Reg,
                        _Out_writes_(Len) PUCHAR Data, _In_ ULONG Len);
VOID AaI2cTraceReset(_In_ PAA_DEVICE_CONTEXT Ctx);
/* D0 receipt under Services\AppleAudio\Parameters: D0Step, D0Status, I2cRegs, I2cTrace, DevId.  Steps:
 * 400 D0Entry entered, 401 AaI2cInit done (+ register read-back), 402 model D0_ENTRY submitted, 410/411/412
 * DEVID AB/CD/E read, 413 DEVID compared, 420 init plan, 421 mixer mute, 422 jack init, 423 jack read,
 * 499 D0Entry returned success.  Diagnostic only. */
VOID AaD0Receipt(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Step, _In_ NTSTATUS Status);
/* Stream receipt: count + last status of `Step` for direction `Dir`; written when at PASSIVE_LEVEL. */
VOID AaStreamNote(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir, _In_ ULONG Step, _In_ NTSTATUS Status);
VOID AaStreamReceiptWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir);
VOID AaJackReceiptWrite(_In_ PAA_DEVICE_CONTEXT Ctx);
NTSTATUS AaI2cWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_reads_(Len) const UCHAR *Data,
                    _In_ ULONG Len);
NTSTATUS AaI2cReadReg(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_ UCHAR Reg,
                      _Out_writes_(Len) PUCHAR Data, _In_ ULONG Len);

/* admac.c */
NTSTATUS AaAdmacStart(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_STREAM_STATE *S);
VOID AaAdmacStop(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_STREAM_STATE *S);
/* 0.1.12.10 residue position (StreamLock held). */
VOID AaPosReset(_Inout_ AA_STREAM_STATE *S);
VOID AaPosOnRun(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_STREAM_STATE *S);
VOID AaAdmacPosition(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_STREAM_STATE *S, _Out_ PULONGLONG Frames,
                     _Out_ PULONGLONG Qpc);
EVT_WDF_INTERRUPT_ISR AaAdmacIsr;
EVT_WDF_INTERRUPT_DPC AaAdmacDpc;

/* dart.c */
NTSTATUS AaDmaAllocate(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ SIZE_T Bytes, _Out_ AA_RT_BUFFER *Buffer);
VOID AaDmaFree(_Inout_ AA_RT_BUFFER *Buffer);
NTSTATUS AaDmaMap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer, _In_ enum aa_rt_dir Dir,
                  _In_ ULONG Index);
VOID AaDmaUnmap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer, _In_ BOOLEAN Invalidate);
NTSTATUS AaDartEnable(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaDartFreeTables(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaDartSuspend(_In_ PAA_DEVICE_CONTEXT Ctx);

/* headphone.c */
NTSTATUS AaHeadphoneProbe(_In_ PAA_DEVICE_CONTEXT Ctx);
NTSTATUS AaModelSubmit(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_model_event Kind, _In_ enum aa_rt_dir Dir,
                       _In_ ULONG Id);
VOID AaJackPollStop(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaJackPollStart(_In_ PAA_DEVICE_CONTEXT Ctx);
EVT_WDF_WORKITEM AaFaultWork;
NTSTATUS AaHeadphoneMixerMute(_In_ PAA_DEVICE_CONTEXT Ctx);
EVT_WDF_TIMER AaJackPollTimer;

/* circuit.c */
NTSTATUS AaCreateRenderCircuit(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx);
NTSTATUS AaCreateCaptureCircuit(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx);
EVT_WDF_WORKITEM AaCleanupWork;
NTSTATUS AaPacketsAllocate(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir);
VOID AaPacketsFree(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir);

/* device.c */
VOID AaUnmapResources(_In_ PAA_DEVICE_CONTEXT Ctx);

#ifdef AA_SPEAKER_PROTECTION
/* speaker.c (stage 3) */
NTSTATUS AaSpeakerCreate(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSpeakerPrepare(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSpeakerEvent(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Kind);
VOID AaSpeakerGuardReceipt(_In_ PAA_DEVICE_CONTEXT Ctx);
EVT_WDF_TIMER AaSpeakerTimer;
#ifdef AA_SPK_SENSE_EVIDENCE
EVT_WDF_WORKITEM AaSenseWork;
VOID AaSenseWorkFlush(_In_ PAA_DEVICE_CONTEXT Ctx);
#endif
/* speaker_stream.c (track B) */
NTSTATUS AaCreateSpeakerCircuit(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSpeakerStreamPrepare(_In_ PAA_DEVICE_CONTEXT Ctx);
NTSTATUS AaSpeakerLinkAction(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Kind);
NTSTATUS AaSpeakerDmaAction(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Kind);
NTSTATUS AaSpeakerStreamEvent(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Kind);
VOID AaSpeakerDpcStop(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSpeakerFaultWork(_In_ PAA_DEVICE_CONTEXT Ctx);
NTSTATUS AaSpeakerAddElements(_In_ ACXCIRCUIT Circuit, _In_ PAA_DEVICE_CONTEXT Ctx);
/* receipts package after EXP2770 (speaker_stream.c): plan echo (AaRunPlan, any IRQL), page entries and
 * descriptors written, the 1 s capture (jack poll, PASSIVE), the DPC's PCM analysis (StreamLock held) */
VOID AaSpeakerRcptEcho(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ const struct aa_plan *Plan);
VOID AaSpeakerRcptWord(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Id, _In_ ULONG Value);
VOID AaSpeakerRcptDesc(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Index, _In_reads_(4) const uint32_t *Words);
VOID AaSpeakerRcptPte(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Iova, _In_ ULONGLONG Pte);
VOID AaSpeakerRcptTick(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSpeakerPcmChunk(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ AA_STREAM_STATE *S, _In_ ULONG Packet);
/* speaker.c: the guard page's FACTS when its ID answers, else SDZP_DROPPED (sense stage 1 power proof) */
ULONG AaSpeakerGuardFacts(_In_ PAA_DEVICE_CONTEXT Ctx);
/* speaker_sense.c (sense stage 1, diagnostic) */
VOID AaSensePrepare(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSenseAllocate(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSenseFree(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSenseMap(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSenseUnmap(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ BOOLEAN Invalidate);
VOID AaSenseDartFreed(_In_ PAA_DEVICE_CONTEXT Ctx);
NTSTATUS AaSenseStart(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ const struct aa_link_config *L);
VOID AaSenseStop(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSenseRcptPublish(_In_ PAA_DEVICE_CONTEXT Ctx);
BOOLEAN AaSenseIsrAck(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSenseDpc(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaSenseAmpBefore(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ struct aa_spk_act A);
VOID AaSenseAmpAfter(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ struct aa_spk_act A);
#endif
