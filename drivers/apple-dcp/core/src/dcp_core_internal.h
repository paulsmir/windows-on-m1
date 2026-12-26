/* SPDX-License-Identifier: MIT */
#ifndef DCP_CORE_INTERNAL_H
#define DCP_CORE_INTERNAL_H

#include "dcp_core.h"

#define MS 1000ull
#define OWNER_NONE 0u
#define OWNER_JOB 1u
#define OWNER_FRAME 2u

/* dcp_core.c */
uint64_t DcpiNow(DCP_CORE *core);
void DcpiFail(DCP_CORE *core, DCP_FAILURE failure);
void DcpiEmit(DCP_CORE *core, DCP_EVENT_KIND kind, DCP_STATUS status,
              uint32_t value, uint64_t cookie);
void DcpiSend(DCP_CORE *core, uint8_t endpoint, uint64_t message);
bool DcpiAlive(const DCP_CORE *core);

/* Mail has to wait for a passive run.  Until then no deadline counts, and
 * afterwards all are later by the time that was lost. */
void DcpiHold(DCP_CORE *core);
/* A deadline has passed, and the answer is not in the mail either. */
bool DcpiExpired(DCP_CORE *core, uint64_t deadline);
/* Maps memory or registers.  An unconfirmed failure fails the core. */
DCP_STATUS DcpiMap(DCP_CORE *core, DCP_SPACE space, uint64_t physical,
                   uint64_t size, uint64_t *address);

/* Host memory; with map also mapped for the firmware.  NULL: core failed. */
DCP_BLOCK *DcpiPrivate(DCP_CORE *core, size_t size, bool map,
                       uint64_t alignment);
DCP_BLOCK *DcpiNewBlock(DCP_CORE *core);
uint32_t DcpiBlockId(const DCP_CORE *core, const DCP_BLOCK *block);
DCP_BLOCK *DcpiFirmwareBlock(DCP_CORE *core, uint64_t id);
/* False: an unmap was not confirmed; the memory is kept. */
bool DcpiReleaseBlock(DCP_CORE *core, DCP_BLOCK *block);

/* dcp_core_epic.c */
DCP_ENDPOINT *DcpiRole(DCP_CORE *core, DCP_ROLE role);
bool DcpiEndpointBegin(DCP_CORE *core, DCP_ENDPOINT *ep);
void DcpiEndpointMail(DCP_CORE *core, DCP_ENDPOINT *ep, uint64_t message);
/* Gives up an endpoint; fails the core if the display needs it. */
void DcpiEndpointError(DCP_CORE *core, DCP_ENDPOINT *ep);
void DcpiEndpointRun(DCP_CORE *core, DCP_ENDPOINT *ep);
DCP_STATUS DcpiServiceCall(DCP_CORE *core, DCP_ENDPOINT *ep, uint16_t group,
                           uint32_t command, const void *data, uint32_t size,
                           uint32_t total);

/* dcp_core_iomfb.c */
void DcpiIomfbMail(DCP_CORE *core, uint64_t message);
void DcpiCallback(DCP_CORE *core, const DCP_IOMFB_EVENT *event);
/* DcpBusy: the channel is in use, try again later. */
DCP_STATUS DcpiCall(DCP_CORE *core, DCP_METHOD method, const uint8_t *input,
                    uint8_t owner);

/* dcp_core_display.c */
void DcpiJobRun(DCP_CORE *core);
void DcpiJobPush(DCP_CORE *core, DCP_JOB_KIND kind, uint32_t a, uint32_t b);
void DcpiJobsAbort(DCP_CORE *core);
bool DcpiModeSetRunning(const DCP_CORE *core);
void DcpiFrameRun(DCP_CORE *core);
void DcpiFrameReply(DCP_CORE *core);
void DcpiFrameCompleted(DCP_CORE *core, uint32_t swapId);
void DcpiFrameAborted(DCP_CORE *core, uint32_t swapId);
void DcpiFramesOffline(DCP_CORE *core);
void DcpiFramesRelease(DCP_CORE *core);
/* Reports every frame, but retires only those the hardware never got. */
void DcpiFramesLost(DCP_CORE *core);

#endif
