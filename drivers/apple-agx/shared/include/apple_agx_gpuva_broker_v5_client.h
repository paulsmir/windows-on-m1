#ifndef APPLE_AGX_GPUVA_BROKER_V5_CLIENT_H
#define APPLE_AGX_GPUVA_BROKER_V5_CLIENT_H
#include <stdbool.h>
#include "apple_agx_gpuva_broker_v5.h"

typedef struct _APPLE_AGX_GPUVA_V5_IO {
    void *Context;
    bool (*Write64)(void *, unsigned, unsigned long long);
    bool (*Read64)(void *, unsigned, unsigned long long *);
    bool (*Write32)(void *, unsigned, unsigned int);
    void (*Barrier)(void *);
    /* EXP1052 receipt-only: optional monotonic tick source for call timing. */
    unsigned long long (*Now)(void *);
} APPLE_AGX_GPUVA_V5_IO;

#define APPLE_AGX_GPUVA_V5_TIMED_COMMANDS 32u
/* EXP1321 receipt-only: the last broker calls that did not succeed (Status
 * or Flags non-zero, or no response), newest at (FailureCount - 1) % ring. */
#define APPLE_AGX_GPUVA_V5_FAILURE_RING 8u
typedef struct _APPLE_AGX_GPUVA_V5_FAILURE {
    unsigned int Command, Status, Flags, Slot, Index, Answered;
    unsigned long long Sequence, ProcessId, ProcessGeneration, TableIpa, AuxIpa;
} APPLE_AGX_GPUVA_V5_FAILURE;

typedef struct _APPLE_AGX_GPUVA_V5_CLIENT {
    APPLE_AGX_GPUVA_V5_IO Io;
    unsigned long long Sequence;
    unsigned long long Epoch;
    /* CPU view of the attached 16-KiB mailbox page, or NULL (MMIO window). */
    volatile unsigned char *Mailbox;
    /* EXP1052 receipt-only: per-command call count, ticks and max ticks. */
    unsigned long long Calls[APPLE_AGX_GPUVA_V5_TIMED_COMMANDS];
    unsigned long long Ticks[APPLE_AGX_GPUVA_V5_TIMED_COMMANDS];
    unsigned long long MaxTicks[APPLE_AGX_GPUVA_V5_TIMED_COMMANDS];
    unsigned long long FailureCount;
    APPLE_AGX_GPUVA_V5_FAILURE Failures[APPLE_AGX_GPUVA_V5_FAILURE_RING];
    /* Q22c discovery receipt only; no extra query and no admission input. */
    unsigned int LiveAdditiveQueried, LiveAdditiveAnswered;
    AGX_GPUVA_V5_RESPONSE LiveAdditiveCaps;
} APPLE_AGX_GPUVA_V5_CLIENT;

bool AppleAgxGpuvaV5ClientInit(APPLE_AGX_GPUVA_V5_CLIENT *,
                               const APPLE_AGX_GPUVA_V5_IO *);
bool AppleAgxGpuvaV5ClientCall(APPLE_AGX_GPUVA_V5_CLIENT *,
                               const AGX_GPUVA_V5_REQUEST *,
                               AGX_GPUVA_V5_RESPONSE *);
/* Attach after the epoch is known.  False leaves the window path in use. */
bool AppleAgxGpuvaV5ClientAttachMailbox(APPLE_AGX_GPUVA_V5_CLIENT *,
                                        volatile void *page,
                                        unsigned long long page_ipa);
/* True only when the broker released the page; otherwise keep it allocated. */
bool AppleAgxGpuvaV5ClientDetachMailbox(APPLE_AGX_GPUVA_V5_CLIENT *);
/* Optional extension, after epoch discovery; never treats a failed query as
 * support. Does not allocate/register memory or change placement. */
bool AppleAgxGpuvaV5ClientHasPrivateCached(APPLE_AGX_GPUVA_V5_CLIENT *client);
bool AppleAgxGpuvaV5ClientHasLiveAdditive(APPLE_AGX_GPUVA_V5_CLIENT *);
bool AppleAgxGpuvaV5ClientHasSysmem(APPLE_AGX_GPUVA_V5_CLIENT *);
/* LB: MaxEntries of the leaf-batch extension (QUERY_CAPS bit
 * AGX_GPUVA_V5_CAP_LEAF_BATCH, Token 1..AGX_GPUVA_V5_LEAF_BATCH_CAPACITY), or 0:
 * absent, a failed query, no mailbox, or an out-of-range MaxEntries. */
unsigned int AppleAgxGpuvaV5ClientLeafBatchMax(APPLE_AGX_GPUVA_V5_CLIENT *);
/* LB: one MAP_LEAVES / UNMAP_LEAVES call. Request carries Command and
 * TableIpa; the client writes Count entries at the batch offset of the
 * mailbox page before the request and the doorbell. False without a mailbox,
 * for Count outside 1..AGX_GPUVA_V5_LEAF_BATCH_CAPACITY, or as ClientCall. */
bool AppleAgxGpuvaV5ClientCallLeafBatch(APPLE_AGX_GPUVA_V5_CLIENT *,
                                        const AGX_GPUVA_V5_REQUEST *,
                                        const AGX_GPUVA_V5_LEAF_ENTRY *,
                                        unsigned int Count,
                                        AGX_GPUVA_V5_RESPONSE *);
#endif
