/* SPDX-License-Identifier: MIT */
/*
 * E4: monitors on display pipes of their own (docs/drivers/tb-extdisplay/
 * E4_DISPLAY.md).  A layer in front of the panel's display code: it takes the
 * callbacks it needs from the initialization table and calls the saved ones
 * for the panel.  Windows part; the rules are in display_ext_route.h and
 * display_ext_pipe.h.
 */
#ifndef DISPLAY_EXT_H
#define DISPLAY_EXT_H

#include "render_admission.h"
#include "dcp_table.h"
#include "display_ext_pipe.h"
#include "apple_port_interface.h"

#define DEX_TAG 'xeDA'
#define DEX_TICK_SECOND 10000000ull /* interrupt time */
#define DEX_COMMIT_LIMIT 20000000ll /* 2 s: CommitVidPn holds up the desktop */
#define DEX_LATE_PERIODS 4u

/* What the resource list of the adapter says about the pipes of the table. */
typedef struct DEX_RESOURCES {
  ULONG Hidden; /* rows removed from what the panel code sees */
  struct {
    ULONG Blocks; /* bit per DCP_BLOCK_KIND found with exactly its size */
    ULONG Lines;
    BOOLEAN Wrong; /* a row that does not match the table */
  } Pipe[DCP_TABLE_MAX_PIPES];
} DEX_RESOURCES;

/*
 * Copies the list without the rows of the pipes.  FALSE: nothing to remove, or
 * a list this code does not understand; then the original must be used.
 */
BOOLEAN DexFilterResources(_In_ const DCP_TABLE *Table,
                           _In_ const CM_RESOURCE_LIST *List,
                           _Out_writes_bytes_(Bytes) PCM_RESOURCE_LIST Copy,
                           _In_ ULONG Bytes, _Out_ DEX_RESOURCES *Found);
/* All blocks and lines are there, and nothing else claims to be the pipe's. */
BOOLEAN DexPipeComplete(_In_ const DCP_TABLE *Table,
                        _In_ const DEX_RESOURCES *Found, _In_ ULONG Index);

typedef struct DEX_ADAPTER DEX_ADAPTER;
typedef struct DEX_UNIT DEX_UNIT;

/* What a target shows.  Target 0 is the panel, target n + 1 is unit n. */
typedef struct DEX_PATH {
  ULONG Source; /* DEX_NO_SOURCE: dark */
  DEX_SIZE Size;
  ULONG Format;  /* of the core */
  ULONG Scaling; /* D3DKMDT_VIDPN_PRESENT_PATH_SCALING */
  DCP_RECT Rect; /* where the picture lands */
  ULONG Rate;    /* 16.16 Hz */
  ULONG Lines, TotalLines;
  DEX_MODE Mode;
} DEX_PATH;

/* A copy of what the core knows of the monitor, for callers at PASSIVE. */
typedef struct DEX_MODES {
  ULONG Count;
  DCP_MODE_LIST List;
  uint32_t Index[DCP_MAX_TIMINGS];
  DCP_TIMING Timings[DCP_MAX_TIMINGS];
  ULONG EdidSize;
  PUCHAR Edid; /* own pool block, or NULL */
} DEX_MODES;

/* ---- a port of the USB-C driver (display_ext_port_windows.c) --------------- */

typedef struct DEX_PORT {
  LIST_ENTRY Link;
  DEX_ADAPTER *Adapter;
  APPLE_PORT_INTERFACE Interface;
  PFILE_OBJECT File;
  PDEVICE_OBJECT Device;
  PVOID Notification;
  EX_RUNDOWN_REF Calls; /* requests that are under way */
  /* Under the adapter's PortLock. */
  BOOLEAN Closed;
  BOOLEAN Offered;
  APPLE_PORT_EVENT Offer;
  BOOLEAN Plugged;
  DEX_UNIT *Unit;
  UNICODE_STRING Name; /* of its device interface; the text follows */
  WCHAR Text[ANYSIZE_ARRAY];
} DEX_PORT;

/* What a port told a unit since the unit last looked.  Under PortLock. */
typedef struct DEX_PORT_NEWS {
  BOOLEAN Offer, Low, Going;
  BOOLEAN Plugged;
  ULONG Pulses;
  ULONG Epoch, Lanes, Port;
  ULONGLONG Deadline;
} DEX_PORT_NEWS;

NTSTATUS DexPortsStart(_Inout_ DEX_ADAPTER *Adapter);
VOID DexPortsStop(_Inout_ DEX_ADAPTER *Adapter);
/* Worker of the unit. */
VOID DexPortNews(_Inout_ DEX_UNIT *Unit, _Out_ DEX_PORT_NEWS *News);
BOOLEAN DexPortAcquire(_Inout_ DEX_UNIT *Unit, ULONG Epoch);
BOOLEAN DexPortLink(_Inout_ DEX_UNIT *Unit, ULONG Kind, ULONG Value,
                    ULONG Value2);
VOID DexPortRelease(_Inout_ DEX_UNIT *Unit, ULONG Epoch);

/* ---- a pipe (display_ext_pipe_windows.c) ------------------------------------ */

/* What the boot firmware reserved: the DART tables, then the image. */
#define DEX_MAX_VIEWS (1u + DCP_BACKEND_MAX_SEGMENTS)

/*
 * What became of a pipe, in the registry (Wom1DisplayExtPipe<target>, binary,
 * little-endian 32-bit words in this order).  Written by the worker when a word
 * changes.  Table for the reader: E4_DISPLAY.md section 10.
 */
typedef struct DEX_UNIT_RECEIPT {
  ULONG Version; /* 1 */
  ULONG Pipe;
  ULONG Stage, Highest;     /* DEX_STAGE: now, and the highest since the start */
  ULONG ResetStep;          /* DCP_RESET_STEP of the last reset */
  ULONG ResetAnswer;        /* DRST's integer; no answer: its NTSTATUS */
  ULONG Dead;
  ULONG Failures, LastFailure; /* DCP_FAILURE */
  ULONG Restarts, Losses, Aborted, Floods, Pulses;
  ULONG Modes, EdidBytes;   /* 0 bytes with modes: the EDID was not read */
  ULONG ReadOnly;           /* the pictures are mapped without write access */
  ULONG NoPlanes;           /* flips without any plane */
} DEX_UNIT_RECEIPT;

/* The monitor's own power (rules: DexCommitVidPn). */
enum { DEX_AWAKE = 0, DEX_ASLEEP, DEX_ASLEEP_COMMITTED };

struct DEX_UNIT {
  DEX_ADAPTER *Adapter;
  ULONG Target;
  const DCP_TABLE_PIPE *Row;
  volatile UCHAR *Block[DcpBlockCount];
  struct {
    ULONGLONG Physical, Size;
    PUCHAR Cpu;
  } View[DEX_MAX_VIEWS];
  DCP_IO Io;
  DCP_BACKEND Backend;
  DCP_CORE Core;
  DEX_PIPE Pipe;
  BOOLEAN Made; /* backend is initialized */

  /* Pipe and core belong to whoever has the first bit; the second one asks for
   * another run. */
  volatile LONG Owner;
  volatile LONG InInterrupt;
  volatile LONG Quiet; /* reset pulse: no register access */
  KDPC Dpc, TimerDpc;
  KTIMER Timer;
  KEVENT Wake;
  PKTHREAD Thread;
  volatile LONG Stop;  /* the worker shall end */
  volatile LONG Ended; /* nothing is queued any more */
  LIST_ENTRY Memory;   /* given to the coprocessor */

  KSPIN_LOCK Lock; /* the wishes */
  BOOLEAN CommitNew;
  ULONG CommitId;
  ULONG RestoreId; /* a commit that nobody waits for */
  DEX_MODE Commit;
  BOOLEAN Visible;
  volatile LONG Asleep; /* DEX_AWAKE, ... */
  volatile LONG Late;
  KEVENT Committed;
  ULONG DoneId;
  BOOLEAN Done;

  FAST_MUTEX ModesMutex;
  DEX_MODES Modes;
  volatile LONG Connected;
  volatile LONG Asked; /* Windows has asked and wants to hear of changes */

  ULONG ResetAnswer;
  volatile LONG NoPlanes;
  DEX_UNIT_RECEIPT Receipt; /* as written last; the worker's */

  DEX_PORT *Port;     /* under PortLock */
  DEX_PORT_NEWS News; /* under PortLock */

  /* Flips: under the adapter's FlipLock. */
  BOOLEAN Open;  /* pictures reach the screen */
  BOOLEAN Held;  /* its route is being changed: no picture for now */
  ULONG Joined;  /* source whose group it is in, or DEX_NO_SOURCE */
  BOOLEAN HasNext;
  DEX_PICTURE Next;
  DEX_CLOCK Clock;
  BOOLEAN Awaited; /* a picture is on its way */
  PEX_TIMER Tick;
};

/* NULL: this pipe cannot be used; the panel does not depend on it. */
DEX_UNIT *DexUnitCreate(_In_ DEX_ADAPTER *Adapter, _In_ const DCP_TABLE_PIPE *Row,
                        _In_ ULONG Target);
NTSTATUS DexUnitStart(_Inout_ DEX_UNIT *Unit);
/* The pipe stops: its coprocessor is reset, its port given back.  TRUE: before
 * the time (of the interrupt clock, 0 = whenever).  DexUnitStart begins again. */
BOOLEAN DexUnitEnd(_Inout_ DEX_UNIT *Unit, LONGLONG Until);
/* Returns when nothing of it runs any more.  The interrupt may still come.
 * FALSE: the pipe is not confirmed to be stopped; its tables stay for ever. */
BOOLEAN DexUnitStop(_Inout_ DEX_UNIT *Unit);
VOID DexUnitFree(_In_ DEX_UNIT *Unit);
VOID DexUnitWake(_Inout_ DEX_UNIT *Unit); /* up to DISPATCH */
BOOLEAN DexUnitInterrupt(_Inout_ DEX_UNIT *Unit);
ULONG DexUnitCommit(_Inout_ DEX_UNIT *Unit, _In_ const DEX_MODE *Mode);
NTSTATUS DexUnitWait(_Inout_ DEX_UNIT *Unit, ULONG Id, LONGLONG Until);
/* The commit failed as a whole: the old mode comes back by itself. */
VOID DexUnitRestore(_Inout_ DEX_UNIT *Unit, _In_ const DEX_MODE *Mode);
VOID DexUnitVisible(_Inout_ DEX_UNIT *Unit, BOOLEAN Visible);
/* TRUE: it was asleep.  PASSIVE. */
BOOLEAN DexUnitSleep(_Inout_ DEX_UNIT *Unit, BOOLEAN Asleep);
/* The modes stay as they are until DexModesEnd.  Count 0: no monitor. */
const DEX_MODES *DexModesBegin(_Inout_ DEX_UNIT *Unit);
VOID DexModesEnd(_Inout_ DEX_UNIT *Unit);

/* ---- flips and reports (display_ext_flip_windows.c) -------------------------- */

typedef struct DEX_SURFACE {
  ULONGLONG Address; /* in the local segment, 0 = black */
  ULONG Stride;
  ULONG Format; /* of the core */
} DEX_SURFACE;

typedef struct DEX_SOURCE {
  DEX_GROUP Group;
  ULONGLONG Sequence; /* of the newest flip, 0 = none that is still valid */
  DEX_SURFACE Surface;
  BOOLEAN Visible;
} DEX_SOURCE;

struct DEX_ADAPTER {
  ADMISSION_CONTEXT *Panel; /* NULL: the slot is free */
  HANDLE Device;
  DXGKRNL_INTERFACE Windows;
  volatile LONG Gone; /* the driver is unloaded: no device, no Windows */
  ULONG Units;
  DEX_UNIT *Unit[DCP_TABLE_MAX_PIPES];
  volatile LONG InInterrupt; /* processors that may use a unit there */
  ULONGLONG SegmentBase, SegmentPhysical, SegmentBytes;

  KSPIN_LOCK FlipLock; /* only through DexFlipLock: any IRQL */
  ULONGLONG Sequence;
  DEX_SOURCE Source[DEX_MAX_TARGETS];
  DEX_PATH Path[DEX_MAX_TARGETS]; /* written by commits only */
  ULONGLONG Told[DEX_MAX_TARGETS]; /* address in the last report */
  volatile LONG Shared; /* source + 1 that the panel shows with a pipe */
  volatile LONG Vsync;
  volatile LONG Due;     /* targets with a vertical sync to report */
  volatile LONG Reports; /* one reporter at a time */

  KSPIN_LOCK PortLock;
  LIST_ENTRY Ports;
  FAST_MUTEX PortMutex; /* arrival and removal */
  PVOID PortNotification;
  EX_RUNDOWN_REF PortCallbacks;

  ULONG PanelVisible;  /* what it was told last, 2 = nothing */
  BOOLEAN PanelDark;   /* a commit has hidden it since */
  ULONG LongestCommit; /* ms */
};

static __forceinline BOOLEAN DexGone(_In_ const DEX_ADAPTER *Adapter) {
  return ReadAcquire(&Adapter->Gone) != 0;
}

KIRQL DexFlipLock(_Inout_ DEX_ADAPTER *Adapter);
VOID DexFlipUnlock(_Inout_ DEX_ADAPTER *Adapter, KIRQL Irql);
DEX_UNIT *DexUnitOf(_In_ const DEX_ADAPTER *Adapter, ULONG Target);
/* Targets of a source; bit 0 = the panel. */
ULONG DexTargets(_In_ const DEX_ADAPTER *Adapter, ULONG Source);

VOID DexFlipsInit(_Inout_ DEX_ADAPTER *Adapter);
/* From here on until DexFlipsRoute or DexFlipsResume nothing is shown. */
VOID DexFlipsHold(_Inout_ DEX_UNIT *Unit);
VOID DexFlipsResume(_Inout_ DEX_UNIT *Unit);
/* The new routes in one step.  The pipes that change were held before. */
/* Done: the targets whose commit has ended. */
VOID DexFlipsRoute(_Inout_ DEX_ADAPTER *Adapter, _In_ const DEX_PATH *Paths,
                   ULONG Done);
VOID DexFlipsLeave(_Inout_ DEX_UNIT *Unit);
/* Surface NULL: the picture does not change, only planes are told. */
NTSTATUS DexFlip(_Inout_ DEX_ADAPTER *Adapter, ULONG Source,
                 _In_opt_ const DEX_SURFACE *Surface,
                 _In_ const DEX_PLANES *Planes,
                 _In_opt_ NTSTATUS (*Panel)(PVOID Context), PVOID Context);
VOID DexFlipsVsync(_Inout_ DEX_ADAPTER *Adapter, BOOLEAN Enable);
/* Computed: the pipe does not say where it is. */
VOID DexFlipsScanLine(_Inout_ DEX_ADAPTER *Adapter,
                      _Inout_ DXGKARG_GETSCANLINE *Line);
/* From the pipe. */
VOID DexFlipsReleased(_Inout_ DEX_UNIT *Unit, DEX_RELEASE Reason);
VOID DexFlipsOpened(_Inout_ DEX_UNIT *Unit);
BOOLEAN DexFlipsTake(_Inout_ DEX_UNIT *Unit, _Out_ DEX_PICTURE *Picture);
VOID DexFlipsShown(_Inout_ DEX_UNIT *Unit, ULONGLONG Sequence);
EXT_CALLBACK DexFlipsTick;
/* In front of the panel's DxgkCbNotifyInterrupt. */
VOID DexPanelNotify(_Inout_ DEX_ADAPTER *Adapter,
                    _In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA *Data);

/* ---- registration (display_ext_windows.c) ------------------------------------- */

extern const DCP_TABLE *const DexTable;
/* The callbacks behind ours. */
extern const DRIVER_INITIALIZATION_DATA *const DexPanel;
PDRIVER_OBJECT DexDriverObject(VOID);
VOID DexRecord(_In_ PCWSTR Name, ULONG Value); /* PASSIVE */
VOID DexRecordUnit(_In_ const DEX_UNIT *Unit); /* PASSIVE */
/* NULL: this adapter has no pipes; the panel's callback serves it alone. */
DEX_ADAPTER *DexFind(_In_ const VOID *MiniportDeviceContext);

/* ---- paths and modes (display_ext_vidpn_windows.c) ----------------------------- */

VOID DexVidPnRegister(_Inout_ DRIVER_INITIALIZATION_DATA *Initialization);
/* The panel's view of a VidPN; anything else goes to Windows. */
VOID DexVidPnInterface(_In_ DXGKCB_QUERYVIDPNINTERFACE Windows);
NTSTATUS APIENTRY DexQueryVidPnInterface(
    IN_CONST_D3DKMDT_HVIDPN VidPn, IN_CONST_DXGK_VIDPN_INTERFACE_VERSION Version,
    DEREF_OUT_CONST_PPDXGK_VIDPN_INTERFACE Interface);
VOID DexVidPnStart(_Inout_ DEX_ADAPTER *Adapter);

#endif
