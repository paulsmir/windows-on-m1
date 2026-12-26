/* SPDX-License-Identifier: MIT */
/*
 * IOMFB remote calls: the shared-memory call format of the DCP's main
 * endpoint, and the chunked property transfer that carries the mode list.
 *
 * Protocol facts: Asahi Linux drivers/gpu/drm/apple/iomfb.c (GPL-2.0-only OR
 * MIT) and this project's m1n1 src/dcp_iomfb_rpc.c (MIT).
 *
 * Two independent channels exist, normal and out-of-band.  On each, the host
 * has at most one top-level call outstanding.  While the host handles a
 * callback it may make nested calls; those use the callback's context.
 */
#ifndef DCP_IOMFB_H
#define DCP_IOMFB_H

#include "dcp_frame.h"

#define DCP_IOMFB_ENDPOINT 0x37u
#define DCP_IOMFB_SHARED_SIZE 0x100000u
#define DCP_IOMFB_CHANNEL_SIZE 0x8000u
#define DCP_IOMFB_MAX_DEPTH 8u

typedef struct DCP_IOMFB_MESSAGE {
  uint16_t Id;
  uint16_t InputSize;
  uint16_t OutputSize;
  uint16_t Action; /* callbacks: DCP_ACTION */
} DCP_IOMFB_MESSAGE;

/* What the host does when the firmware calls.  Unlisted ids are unknown. */
typedef enum DCP_ACTION {
  DcpDoZero = 0, /* acknowledge; the reply is all zero */
  DcpDoTrue,     /* reply 1 */
  DcpDoBoot,     /* these four make calls of their own before they reply */
  DcpDoMatch100,
  DcpDoMatch206,
  DcpDoMatch207,
  DcpDoBandwidth,
  DcpDoAllocateBandwidth,
  DcpDoTiling,
  DcpDoReadEdt,
  DcpDoPropertyStart,
  DcpDoPropertyChunk,
  DcpDoPropertyEnd,
  DcpDoMapPiodma,
  DcpDoUnmapPiodma,
  DcpDoWallClock,
  DcpDoFrequency,
  DcpDoMapRegister,
  DcpDoAllocate,
  DcpDoMapPhysical,
  DcpDoPrepare,
  DcpDoComplete,
  DcpDoRelease,
  DcpDoHotPlug,
  DcpDoSwapDone,
  DcpDoSwapAborted,
} DCP_ACTION;

typedef enum DCP_METHOD {
  DcpMethodStart = 0,
  DcpMethodColorRemap,
  DcpMethodVideoPowerSaving,
  DcpMethodFirstOpen,
  DcpMethodIsMain,
  DcpMethodSelectDisplay,
  DcpMethodSetParameter,
  DcpMethodSetPower,
  DcpMethodSetMode,
  DcpMethodSwapStart,
  DcpMethodSwapSubmit,
  DcpMethodAbortSwaps,
  DcpMethodLastClose,
  DcpMethodCreateDfb,
  DcpMethodDefaultFb,
  DcpMethodVideoLimits,
  DcpMethodFlushSupportsPower,
  DcpMethodLateInit,
  DcpMethodRefreshProperties,
  DcpMethodTemperatureHint,
  DcpMethodPmuMatched,
  DcpMethodBacklightMatched,
  DcpMethodCount,
} DCP_METHOD;

/* One firmware version.  Lists are sorted by Id. */
typedef struct DCP_IOMFB_ABI {
  const DCP_IOMFB_MESSAGE *Callbacks;
  size_t CallbackCount;
  const DCP_IOMFB_MESSAGE *Methods;
  size_t MethodCount;
  uint16_t Method[DcpMethodCount];
  const DCP_SWAP_LAYOUT *Swap;
} DCP_IOMFB_ABI;

extern const DCP_IOMFB_ABI DcpIomfbAbi13_5;

const DCP_IOMFB_MESSAGE *DcpIomfbFind(const DCP_IOMFB_MESSAGE *list,
                                      size_t count, uint16_t id);

typedef struct DCP_IOMFB_FRAME {
  uint32_t Offset;
  uint32_t End;
  uint32_t InputSize;
  uint32_t OutputSize;
  uint32_t Level; /* open callbacks when sent; above 0 it is nested */
  uint8_t Context; /* the answer must carry the same */
} DCP_IOMFB_FRAME;

typedef struct DCP_IOMFB_CHANNEL {
  DCP_IOMFB_FRAME Calls[DCP_IOMFB_MAX_DEPTH];
  uint32_t CallDepth;
  uint32_t CallbackDepth;
} DCP_IOMFB_CHANNEL;

typedef struct DCP_IOMFB {
  uint8_t *Shared;
  const DCP_IOMFB_ABI *Abi;
  bool Ready;
  DCP_IOMFB_CHANNEL Channel[2]; /* 0 normal, 1 out-of-band */
} DCP_IOMFB;

typedef enum DCP_IOMFB_EVENT_KIND {
  DcpIomfbInitialized = 1,
  DcpIomfbCallDone, /* read the output with DcpIomfbFinish */
  DcpIomfbCallback, /* handle, fill Output, then DcpIomfbAnswer */
} DCP_IOMFB_EVENT_KIND;

typedef struct DCP_IOMFB_EVENT {
  DCP_IOMFB_EVENT_KIND Kind;
  bool OutOfBand;
  bool Nested; /* CallDone: the call was made inside a callback */
  uint8_t Frame; /* CallDone: which call */
  /* Callback: how many are open with it.  CallDone: that number of the
   * callback in which the call was made. */
  uint32_t Level;
  uint8_t Context;
  uint16_t Id;
  bool Known; /* Id and sizes match the ABI table */
  uint16_t Action; /* valid if Known */
  const uint8_t *Input;
  uint32_t InputSize;
  uint8_t *Output; /* cleared before the event is returned */
  uint32_t OutputSize;
} DCP_IOMFB_EVENT;

/* shared: DCP_IOMFB_SHARED_SIZE bytes. */
void DcpIomfbInit(DCP_IOMFB *iomfb, uint8_t *shared, const DCP_IOMFB_ABI *abi);
/* First message; address needs 64 KiB alignment.  0 if it is not usable. */
uint64_t DcpIomfbSetShared(uint64_t address);

/* Places a call "Annn" and returns its message. */
DCP_STATUS DcpIomfbCall(DCP_IOMFB *iomfb, bool outOfBand, uint16_t method,
                        const void *input, uint32_t inputSize,
                        uint32_t outputSize, uint64_t *message);
DCP_STATUS DcpIomfbMessage(DCP_IOMFB *iomfb, uint64_t message,
                           DCP_IOMFB_EVENT *event);
/* Copies the output of the finished call and releases its space.  Directly
 * after the CallDone event, before the next message. */
DCP_STATUS DcpIomfbFinish(DCP_IOMFB *iomfb, const DCP_IOMFB_EVENT *event,
                          void *output, uint32_t outputSize);
/* Returns the acknowledge message for a callback event. */
uint64_t DcpIomfbAnswer(DCP_IOMFB *iomfb, const DCP_IOMFB_EVENT *event);

/* ---- property transfer --------------------------------------------------- */

#define DCP_PROPERTY_CHUNK 0x1000u
#define DCP_PROPERTY_KEY 0x40u

typedef struct DCP_PROPERTY {
  uint8_t *Buffer;
  size_t Capacity;
  size_t Length;
  size_t Received;
  bool Active;
} DCP_PROPERTY;

void DcpPropertyInit(DCP_PROPERTY *property, uint8_t *buffer, size_t capacity);
/* The three callback payloads.  Any failure ends the transfer. */
DCP_STATUS DcpPropertyStart(DCP_PROPERTY *property, const uint8_t *input,
                            size_t size);
DCP_STATUS DcpPropertyChunk(DCP_PROPERTY *property, const uint8_t *input,
                            size_t size);
/* On success Buffer holds Length bytes; key is always terminated. */
DCP_STATUS DcpPropertyEnd(DCP_PROPERTY *property, const uint8_t *input,
                          size_t size, char key[DCP_PROPERTY_KEY + 1]);

#endif
