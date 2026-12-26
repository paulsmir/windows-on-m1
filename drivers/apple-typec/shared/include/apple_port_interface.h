/* SPDX-License-Identifier: MIT */
/*
 * What the USB-C port driver offers the display driver: DisplayPort lanes of a
 * port, hot plug, link rate.  Kernel mode, obtained with IRP_MN_QUERY_INTERFACE
 * from a device of the interface class GUID_APPLE_PORT_INTERFACE.
 *
 * Rules:
 *  - All functions and the callback run at PASSIVE_LEVEL.
 *  - The callback must not block and must not call back into this interface:
 *    such a call returns STATUS_POSSIBLE_DEADLOCK.  It hands the event to a
 *    worker of the display driver.
 *  - Do not hold a lock that the callback takes while calling a function.
 *  - After Listen(NULL) has returned, the callback is not called any more.
 *  - A new connection is a new epoch.  Requests of an earlier epoch are refused.
 *  - ApplePortEventGoing: stop the link, then Release before the deadline; the
 *    port goes on without it.
 *  - Release the interface when the port device is about to be removed
 *    (target device notification).
 */
#ifndef APPLE_PORT_INTERFACE_H
#define APPLE_PORT_INTERFACE_H

/* {09AF4939-2367-49E7-88CC-9BC981C60D01} */
DEFINE_GUID(GUID_APPLE_PORT_INTERFACE, 0x09af4939, 0x2367, 0x49e7, 0x88, 0xcc,
            0x9b, 0xc9, 0x81, 0xc6, 0x0d, 0x01);

#define APPLE_PORT_INTERFACE_VERSION 1

typedef enum _APPLE_PORT_EVENT_KIND {
    ApplePortEventAvailable = 1, /* Value = DisplayPort lanes; a new epoch */
    ApplePortEventHpd,           /* Value = level */
    ApplePortEventHpdPulse,
    ApplePortEventGoing,         /* Deadline = interrupt time in microseconds */
} APPLE_PORT_EVENT_KIND;

typedef struct _APPLE_PORT_EVENT {
    APPLE_PORT_EVENT_KIND Kind;
    ULONG Epoch;
    ULONG Value;
    ULONG Port;  /* number of the port and of its PHY, as the firmware counts */
    ULONG64 Deadline;
} APPLE_PORT_EVENT;

typedef VOID (*APPLE_PORT_CALLBACK)(_In_ PVOID ListenerContext,
                                    _In_ const APPLE_PORT_EVENT *Event);

typedef struct _APPLE_PORT_INTERFACE {
    INTERFACE Header; /* Context: first argument of every function */

    /* NULL ends it, and the port takes back what was acquired.  One listener; a new one is told the present state.
     * STATUS_NOT_SUPPORTED: Windows does not own this port. */
    NTSTATUS (*Listen)(_In_ PVOID Context, _In_opt_ APPLE_PORT_CALLBACK Callback,
                       _In_opt_ PVOID ListenerContext);
    /* Routes a display pipe to the port. */
    NTSTATUS (*Acquire)(_In_ PVOID Context, _In_ ULONG Epoch, _In_ ULONG Pipe);
    /* Kind, Value, Value2: an AXD_PHY_OP of the display core. */
    NTSTATUS (*Link)(_In_ PVOID Context, _In_ ULONG Epoch, _In_ ULONG Kind,
                     _In_ ULONG Value, _In_ ULONG Value2);
    NTSTATUS (*Release)(_In_ PVOID Context, _In_ ULONG Epoch);
} APPLE_PORT_INTERFACE;

#endif
