/* SPDX-License-Identifier: MIT */
/*
 * A port whose hardware belongs to this driver: worker, interrupt, memory of
 * the USB DARTs, interface to the display driver.  The decisions are in
 * ../../core, the registers in ../../hw and ../../phy.
 */
#ifndef OWN_PORT_H
#define OWN_PORT_H

#include <ntddk.h>
#include <wdf.h>

#include "apple_typec_logic.h"
#include "atc_backend.h"
#include "atc_line.h"
#include "../../shared/include/apple_port_interface.h"

#define OWN_CHUNK_PAGES 16u
#define OWN_MAX_AREAS 32u

typedef struct OWN_CHUNK {
    struct OWN_CHUNK *Next;
    PVOID Memory;
    PUCHAR Aligned;
    ULONG64 Guest; /* address of Aligned */
    ULONG Used, Live;
} OWN_CHUNK;

typedef enum {
    OwnOff = 0,
    OwnWorking,
    OwnLeaving, /* to sleep or away: requests of the display driver still work */
} OWN_STATE;

typedef struct OWN_PORT {
    WDFDEVICE Device;
    const ATC_TABLE_PORT *Row; /* NULL: not ours */
    ULONG Index;     /* of the row, and the bit in ATC_LINE */
    ULONG LineIndex; /* ports with the same pin have the same one */
    ULONG BusIndex;
    atc_area Host;   /* the register window of the USB child */

    volatile UCHAR *Mapped[AtcTableBlockCount];
    ATC_BACKEND Backend;
    OWN_CHUNK *Chunks;
    ATC_PORT Port;
    BOOLEAN PortReady; /* Port and Backend are initialized */

    WDFWAITLOCK Lock; /* everything below and the port core */
    PKTHREAD volatile Holder;
    OWN_STATE State;
    BOOLEAN Stop;
    PKTHREAD Thread;
    KEVENT Wake;
    KDPC WakeDpc;

    BOOLEAN PinUsable;
    BOOLEAN ControllerStarted;
    ULONG ReadSerial; /* of the line, before the last read */
    BOOLEAN ReadDone;
    BOOLEAN ReadEvent;

    APPLE_PORT_CALLBACK Callback;
    PVOID ListenerContext;
    BOOLEAN Answer;

    ULONG Traced[3];
} OWN_PORT;

/* Everything at PASSIVE_LEVEL, except OwnInterruptEnable and OwnIsr. */

/* Table and switches, once per driver. */
NTSTATUS OwnDriverLoad(WDFDRIVER Driver);
VOID OwnDriverUnload(VOID);

/* What to do with the port whose xHCI registers are here. */
atc_mode OwnChooseMode(ULONG64 XhciBase, const ATC_TABLE_PORT **Row);

NTSTATUS OwnPortCreate(WDFDEVICE Device, OWN_PORT *Own); /* any mode */

/* The callbacks of the same names. */
NTSTATUS OwnPrepare(OWN_PORT *Own, WDFCMRESLIST Translated);
VOID OwnRelease(OWN_PORT *Own);
NTSTATUS OwnD0Entry(OWN_PORT *Own);
VOID OwnD0Exit(OWN_PORT *Own);
VOID OwnInterruptEnable(OWN_PORT *Own, BOOLEAN Enable);
BOOLEAN OwnIsr(OWN_PORT *Own);
VOID OwnSetRole(OWN_PORT *Own, BOOLEAN Host);

#endif
