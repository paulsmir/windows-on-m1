/* SPDX-License-Identifier: MIT */
/* Start, mailbox, memory, events, reset. */
#include "dcp_core_internal.h"

#include <string.h>

#define EVENT_RESERVE 28u /* for one failure and the clean-up after it */

#define POWER_ON 0x20u
#define POWER_INIT 0x220u

#define SYS_BUFFER 1u
#define SYSLOG_LOG 5u
#define IOREPORT_8 8u
#define IOREPORT_C 0xcu

#define PROPERTY_SIZE 0x80000u
#define EDID_SIZE 0x8000u

#define BOOT_TIMEOUT (1000 * MS)
#define RETRY (1 * MS)

/* Limits of one DcpCoreRun: it may be a DPC, and the firmware may flood us. */
#define PASSES_PER_RUN 16u
#define MAIL_PER_PASS 16u
/* A full inbox always ends at the limit: more mail may wait in the mailbox. */
_Static_assert(PASSES_PER_RUN * MAIL_PER_PASS <= DCP_INBOX, "inbox");
/* A flood must not hide a call that is never answered. */
#define FLOODED_RUNS 8u
/* The firmware does not read its mailbox.  It may have had to wait for us, so
 * time without a look at the mailbox counts only up to SEND_LOOK. */
#define SEND_TIMEOUT (1000 * MS)
#define SEND_LOOK (10 * MS)
#define OUT_RESERVE 32u /* room for what one pass can send */

enum {
  BootNone = 0,
  BootEndpointMap,
  BootIopPower,
  BootApPower,
  BootEndpoints,
  BootIomfb,
  BootBringUp,
};

uint64_t DcpiNow(DCP_CORE *core) { return core->Ops->Now(core->Context); }

bool DcpiAlive(const DCP_CORE *core) {
  return core->State == DcpCoreBooting || core->State == DcpCoreReady;
}

/* ---- events -------------------------------------------------------------- */

static void Push(DCP_CORE *core, const DCP_EVENT *event) {
  if (core->EventCount == DCP_MAX_EVENTS)
    return; /* cannot happen: EVENT_RESERVE covers every later event */
  core->Events[(core->EventHead + core->EventCount++) % DCP_MAX_EVENTS] =
      *event;
}

void DcpiFail(DCP_CORE *core, DCP_FAILURE failure) {
  DCP_EVENT event;

  if (!DcpiAlive(core))
    return;
  core->State = DcpCoreFailed;
  core->Failure = failure;
  memset(&event, 0, sizeof(event));
  event.Kind = DcpEventFailed;
  event.Status = DcpInvalid;
  event.Value = (uint32_t)failure;
  event.Time = DcpiNow(core);
  Push(core, &event);
}

void DcpiEmit(DCP_CORE *core, DCP_EVENT_KIND kind, DCP_STATUS status,
              uint32_t value, uint64_t cookie) {
  DCP_EVENT event;

  memset(&event, 0, sizeof(event));
  event.Kind = (uint8_t)kind;
  if (kind == DcpEventJobDone)
    event.Job = core->Jobs[0].Kind;
  event.Status = status;
  event.Value = value;
  event.Cookie = cookie;
  event.Time = DcpiNow(core);
  Push(core, &event);
  if (core->EventCount > DCP_MAX_EVENTS - EVENT_RESERVE)
    DcpiFail(core, DcpFailEvents); /* the caller does not read them */
}

bool DcpCoreNextEvent(DCP_CORE *core, DCP_EVENT *event) {
  if (core->EventCount == 0)
    return false;
  *event = core->Events[core->EventHead];
  core->EventHead = (core->EventHead + 1u) % DCP_MAX_EVENTS;
  core->EventCount--;
  return true;
}

/* ---- mailbox ------------------------------------------------------------- */

bool DcpCoreInterrupt(DCP_CORE *core) {
  uint32_t head = core->InHead;

  /* The line is level-triggered: "handled" would mean again and again. */
  if (!core->Listening)
    return false;
  for (;;) {
    DCP_MAIL *mail = &core->In[head % DCP_INBOX];

    if (head - core->InTail == DCP_INBOX)
      return false;
    DCP_BARRIER();
    if (!core->Ops->Receive(core->Context, &mail->Endpoint, &mail->Message))
      return true;
    DCP_BARRIER(); /* the mail is visible before the index */
    core->InHead = ++head;
  }
}

void DcpiSend(DCP_CORE *core, uint8_t endpoint, uint64_t message) {
  DCP_MAIL *mail;

  if (core->OutCount == DCP_MAX_OUT) {
    DcpiFail(core, DcpFailSendQueue);
    return;
  }
  mail = &core->Out[(core->OutHead + core->OutCount++) % DCP_MAX_OUT];
  mail->Endpoint = endpoint;
  mail->Message = message;
}

static void Flush(DCP_CORE *core) {
  while (core->OutCount != 0) {
    const DCP_MAIL *mail = &core->Out[core->OutHead];

    if (!core->Ops->Send(core->Context, mail->Endpoint, mail->Message)) {
      uint64_t now = DcpiNow(core), waited = now - core->SendTried;

      if (core->SendTried != 0 && core->HeldSince == 0)
        core->SendWaited += waited < SEND_LOOK ? waited : SEND_LOOK;
      core->SendTried = now ? now : 1u;
      if (core->SendWaited >= SEND_TIMEOUT)
        DcpiFail(core, DcpFailCallTimeout);
      return;
    }
    core->SendTried = 0;
    core->SendWaited = 0;
    core->OutHead = (core->OutHead + 1u) % DCP_MAX_OUT;
    core->OutCount--;
  }
}

/* ---- memory -------------------------------------------------------------- */

DCP_BLOCK *DcpiNewBlock(DCP_CORE *core) {
  uint32_t i;

  for (i = 1; i < DCP_MAX_BLOCKS; i++) {
    DCP_BLOCK *block = &core->Blocks[i];

    if (!block->Used) {
      memset(block, 0, sizeof(*block));
      block->Used = true;
      return block;
    }
  }
  return NULL;
}

uint32_t DcpiBlockId(const DCP_CORE *core, const DCP_BLOCK *block) {
  return (uint32_t)(block - core->Blocks);
}

DCP_BLOCK *DcpiFirmwareBlock(DCP_CORE *core, uint64_t id) {
  if (id == 0 || id >= DCP_MAX_BLOCKS || !core->Blocks[id].Used ||
      core->Blocks[id].Private)
    return NULL;
  return &core->Blocks[id];
}

DCP_BLOCK *DcpiPrivate(DCP_CORE *core, size_t size, bool map,
                       uint64_t alignment) {
  DCP_BLOCK *block = DcpiNewBlock(core);

  size = (size + DCP_DEVICE_PAGE - 1u) & ~(size_t)(DCP_DEVICE_PAGE - 1u);
  if (block != NULL) {
    block->Private = true;
    block->Owned = core->Ops->Allocate(core->Context, size, &block->Memory);
    if (block->Owned && !map)
      return block;
    /* After a failed Map the block stays in the list: only the reset knows
     * when the device has forgotten it. */
    if (block->Owned &&
        core->Ops->Map(core->Context, DcpSpaceFirmware, block->Memory.Physical,
                       size, alignment, &block->Address) == DcpOk) {
      block->Firmware = true;
      block->MapSize = size;
      return block;
    }
  }
  DcpiFail(core, DcpFailMemory);
  return NULL;
}

DCP_STATUS DcpiMap(DCP_CORE *core, DCP_SPACE space, uint64_t physical,
                   uint64_t size, uint64_t *address) {
  DCP_STATUS status = core->Ops->Map(core->Context, space, physical, size,
                                     DCP_DEVICE_PAGE, address);

  if (status == DcpInvalid)
    DcpiFail(core, DcpFailMemory);
  return status;
}

static bool UnmapBlock(DCP_CORE *core, DCP_BLOCK *block) {
  bool ok = true;

  if (block->Piodma) {
    if (core->Ops->Unmap(core->Context, DcpSpacePiodma, block->Address,
                         block->MapSize) == DcpOk)
      block->Piodma = false;
    else
      ok = false;
  }
  if (block->Firmware) {
    if (core->Ops->Unmap(core->Context, DcpSpaceFirmware, block->Address,
                         block->MapSize) == DcpOk)
      block->Firmware = false;
    else
      ok = false;
  }
  return ok;
}

static void FreeBlock(DCP_CORE *core, DCP_BLOCK *block) {
  if (block->Owned)
    core->Ops->Free(core->Context, &block->Memory);
  memset(block, 0, sizeof(*block));
}

bool DcpiReleaseBlock(DCP_CORE *core, DCP_BLOCK *block) {
  if (!UnmapBlock(core, block)) {
    DcpiFail(core, DcpFailMemory);
    return false;
  }
  FreeBlock(core, block);
  return true;
}

/* ---- system endpoints ---------------------------------------------------- */

static unsigned TypeOf(uint64_t message) {
  return (unsigned)(message >> 52) & 0xffu;
}

static bool IsBufferRequest(const DCP_MAIL *mail) {
  return (mail->Endpoint == DCP_RTK_EP_CRASHLOG ||
          mail->Endpoint == DCP_RTK_EP_SYSLOG ||
          mail->Endpoint == DCP_RTK_EP_IOREPORT) &&
         TypeOf(mail->Message) == SYS_BUFFER;
}

static void ProvideBuffer(DCP_CORE *core, const DCP_MAIL *mail) {
  bool crash = mail->Endpoint == DCP_RTK_EP_CRASHLOG;
  DCP_RTK_BUFFER request;
  DCP_BLOCK *block;
  uint64_t reply;

  /* The second request on this endpoint is how a crash is announced. */
  if (crash && core->CrashText != NULL) {
    DcpiFail(core, DcpFailCrashed);
    return;
  }
  if (!DcpRtkParseBufferRequest(mail->Message, &request)) {
    DcpiFail(core, DcpFailRtkit);
    return;
  }
  if (request.Address != 0) {
    uint8_t *text =
        core->Ops->Resolve(core->Context, request.Address, request.Size);

    if (text == NULL) {
      DcpiFail(core, DcpFailRtkit);
    } else if (crash) {
      core->CrashText = text;
      core->CrashSize = request.Size;
    }
    return;
  }
  block = DcpiPrivate(core, request.Size, true, DCP_DEVICE_PAGE);
  if (block == NULL)
    return;
  if (!DcpRtkBufferReply(&request, block->Address, &reply)) {
    DcpiFail(core, DcpFailMemory);
    return;
  }
  if (crash) {
    core->CrashText = block->Memory.Cpu;
    core->CrashSize = request.Size;
  }
  DcpiSend(core, mail->Endpoint, reply);
}

static void Dispatch(DCP_CORE *core, const DCP_MAIL *mail) {
  unsigned type = TypeOf(mail->Message);
  uint64_t reply;
  bool hasReply;
  uint32_t i;

  if (mail->Endpoint == DCP_RTK_EP_MGMT) {
    (void)DcpRtkMgmtMessage(&core->Rtk, mail->Message, &hasReply, &reply);
    if (core->Rtk.State == DcpRtkFailed)
      DcpiFail(core, DcpFailRtkit);
    else if (hasReply)
      DcpiSend(core, DCP_RTK_EP_MGMT, reply);
    return;
  }
  if (IsBufferRequest(mail)) {
    ProvideBuffer(core, mail);
    return;
  }
  if ((mail->Endpoint == DCP_RTK_EP_SYSLOG && type == SYSLOG_LOG) ||
      (mail->Endpoint == DCP_RTK_EP_IOREPORT &&
       (type == IOREPORT_8 || type == IOREPORT_C))) {
    DcpiSend(core, mail->Endpoint, mail->Message); /* must be echoed */
    return;
  }
  if (mail->Endpoint == DCP_IOMFB_ENDPOINT) {
    DcpiIomfbMail(core, mail->Message);
    return;
  }
  for (i = 0; i < core->Row->EndpointCount; i++)
    if (core->Row->Endpoints[i].Number == mail->Endpoint) {
      if (core->Endpoints[i].Begun)
        DcpiEndpointMail(core, &core->Endpoints[i], mail->Message);
      return;
    }
}

/* Mail that needs memory.  An optional endpoint may ask for it long after the
 * start, when the core no longer runs passive all the time. */
static bool NeedsMemory(const DCP_CORE *core, const DCP_MAIL *mail) {
  uint32_t i;

  if (IsBufferRequest(mail))
    return true;
  for (i = 0; i < core->Row->EndpointCount; i++)
    if (core->Row->Endpoints[i].Number == mail->Endpoint)
      return core->Endpoints[i].Begun &&
             core->Endpoints[i].Afk.State < DcpAfkStarted;
  return false;
}

static void HandleMail(DCP_CORE *core) {
  uint32_t n;

  for (n = 0; n < MAIL_PER_PASS && DcpiAlive(core) &&
              core->InTail != core->InHead &&
              core->OutCount <= DCP_MAX_OUT - OUT_RESERVE;
       n++) {
    DCP_MAIL mail;

    DCP_BARRIER();
    mail = core->In[core->InTail % DCP_INBOX];
    /* A callback that waits for passive level keeps its place in the order. */
    if (core->Stashed)
      return;
    if (!core->Passive && NeedsMemory(core, &mail)) {
      DcpiHold(core);
      return;
    }
    DCP_BARRIER(); /* copied before the slot is given back */
    core->InTail = core->InTail + 1u;
    core->Progress = true;
    Dispatch(core, &mail);
  }
}

/* ---- start --------------------------------------------------------------- */

void DcpCoreInit(DCP_CORE *core, const DCP_PIPE_ROW *row, const DCP_HW_OPS *ops,
                 void *context) {
  memset(core, 0, sizeof(*core));
  core->Row = row;
  core->Ops = ops;
  core->Context = context;
}

DCP_STATUS DcpCoreStart(DCP_CORE *core) {
  DCP_BLOCK *shared, *property, *timings, *edid, *submit;
  uint32_t i;

  if (core->State != DcpCoreOff)
    return DcpInvalid;
  /* A previous owner may have left it running with its own addresses. */
  core->Listening = false;
  if (core->Ops->Reset(core->Context) != DcpOk)
    return DcpInvalid; /* nothing of ours is mapped: still Off */
  core->State = DcpCoreBooting;
  core->InTail = core->InHead;
  DcpRtkInit(&core->Rtk, core->Row->RtkitMin, core->Row->RtkitMax);
  for (i = 0; i < core->Row->EndpointCount; i++)
    core->Endpoints[i].Row = &core->Row->Endpoints[i];

  shared = DcpiPrivate(core, DCP_IOMFB_SHARED_SIZE, true, 0x10000u);
  property = DcpiPrivate(core, PROPERTY_SIZE, false, 0);
  timings =
      DcpiPrivate(core, DCP_MAX_TIMINGS * sizeof(DCP_TIMING), false, 0);
  edid = DcpiPrivate(core, EDID_SIZE, false, 0);
  submit = DcpiPrivate(core, core->Row->Abi->Swap->SubmitSize, false, 0);
  if (shared == NULL || property == NULL || timings == NULL || edid == NULL ||
      submit == NULL)
    return DcpInvalid;
  DcpIomfbInit(&core->Iomfb, shared->Memory.Cpu, core->Row->Abi);
  if (DcpIomfbSetShared(shared->Address) == 0) {
    DcpiFail(core, DcpFailMemory);
    return DcpInvalid;
  }
  core->SharedAddress = shared->Address;
  DcpPropertyInit(&core->Property, property->Memory.Cpu, PROPERTY_SIZE);
  core->Timings = (DCP_TIMING *)(void *)timings->Memory.Cpu;
  core->Edid = edid->Memory.Cpu;
  core->Submit = submit->Memory.Cpu;

  DCP_BARRIER();
  core->Listening = true; /* before the first message can arrive */
  if (core->Ops->StartCpu(core->Context) != DcpOk) {
    DcpiFail(core, DcpFailStartCpu);
    return DcpInvalid;
  }
  DcpiSend(core, DCP_RTK_EP_MGMT, DcpRtkSetIopPower(POWER_INIT));
  core->Boot = BootEndpointMap;
  core->BootDeadline = DcpiNow(core) + BOOT_TIMEOUT;
  Flush(core);
  return DcpOk;
}

static void BootStep(DCP_CORE *core, uint32_t step) {
  core->Boot = step;
  core->BootDeadline = DcpiNow(core) + BOOT_TIMEOUT;
  core->Progress = true;
}

static void NextEndpoint(DCP_CORE *core) {
  core->BootEndpoint++;
  BootStep(core, BootEndpoints);
}

static void BootRun(DCP_CORE *core) {
  static const uint8_t system[] = {DCP_RTK_EP_CRASHLOG, DCP_RTK_EP_SYSLOG,
                                   DCP_RTK_EP_DEBUG,    DCP_RTK_EP_IOREPORT,
                                   DCP_RTK_EP_OSLOG,    DCP_RTK_EP_TRACEKIT};
  bool late = DcpiExpired(core, core->BootDeadline);
  uint32_t i;

  switch (core->Boot) {
  case BootEndpointMap:
    if (core->Rtk.State != DcpRtkReady)
      break;
    for (i = 0; i < sizeof(system); i++)
      if (DcpRtkHasEndpoint(&core->Rtk, system[i]))
        DcpiSend(core, DCP_RTK_EP_MGMT, DcpRtkStartEndpoint(system[i]));
    BootStep(core, BootIopPower);
    return;
  case BootIopPower:
    if (!core->Rtk.IopPowerSeen || core->Rtk.IopPower != POWER_ON)
      break;
    DcpiSend(core, DCP_RTK_EP_MGMT, DcpRtkSetApPower(POWER_ON));
    BootStep(core, BootApPower);
    return;
  case BootApPower:
    if (!core->Rtk.ApPowerSeen || core->Rtk.ApPower != POWER_ON)
      break;
    BootStep(core, BootEndpoints);
    return;
  case BootEndpoints: {
    DCP_ENDPOINT *ep;

    if (core->BootEndpoint == core->Row->EndpointCount) {
      if (!DcpRtkHasEndpoint(&core->Rtk, DCP_IOMFB_ENDPOINT)) {
        DcpiFail(core, DcpFailEndpoint);
        return;
      }
      DcpiSend(core, DCP_RTK_EP_MGMT, DcpRtkStartEndpoint(DCP_IOMFB_ENDPOINT));
      DcpiSend(core, DCP_IOMFB_ENDPOINT, DcpIomfbSetShared(core->SharedAddress));
      BootStep(core, BootIomfb);
      return;
    }
    ep = &core->Endpoints[core->BootEndpoint];
    if (!ep->Begun) {
      if (!DcpRtkHasEndpoint(&core->Rtk, ep->Row->Number)) {
        if (ep->Row->Required)
          DcpiFail(core, DcpFailEndpoint);
        else
          NextEndpoint(core);
        return;
      }
      (void)DcpiEndpointBegin(core, ep);
      core->BootDeadline = DcpiNow(core) + BOOT_TIMEOUT;
      return;
    }
    if (ep->Afk.State == DcpAfkStarted &&
        (ep->Row->Name == NULL || ep->HasService)) {
      NextEndpoint(core);
      return;
    }
    if ((late || ep->Afk.State == DcpAfkFailed) && !ep->Row->Required) {
      NextEndpoint(core); /* the display works without it */
      return;
    }
    break;
  }
  case BootIomfb:
    if (!core->Iomfb.Ready)
      break;
    core->Boot = BootBringUp; /* the job has its own deadlines */
    DcpiJobPush(core, DcpJobBringUp, 0, 0);
    core->Progress = true;
    return;
  default:
    return;
  }
  if (late)
    DcpiFail(core, DcpFailBootTimeout);
}

/* ---- run ----------------------------------------------------------------- */

static void Earlier(uint64_t *next, uint64_t time) {
  if (time != 0 && (*next == 0 || time < *next))
    *next = time;
}

static uint64_t NextDeadline(DCP_CORE *core) {
  uint64_t next = 0, now = DcpiNow(core);
  uint32_t i;

  if (core->State == DcpCoreBooting && core->Boot != BootBringUp)
    Earlier(&next, core->BootDeadline);
  if (core->JobCount != 0) {
    Earlier(&next, core->StepDeadline);
    if (core->StepDeadline != 0 && !core->StepSent)
      Earlier(&next, now + RETRY);
  }
  if (core->FrameState != DcpFrameIdle)
    Earlier(&next, core->FrameDeadline);
  if (core->HasNext && core->FrameState == DcpFrameIdle)
    Earlier(&next, now + RETRY);
  for (i = 0; i < core->Row->EndpointCount; i++) {
    const DCP_ENDPOINT *ep = &core->Endpoints[i];

    if (ep->ApPending && !ep->ApWaitsLink)
      Earlier(&next, ep->ApDue > now ? ep->ApDue : now + RETRY);
  }
  if (core->OutCount != 0 || core->InTail != core->InHead)
    Earlier(&next, now + RETRY);
  /* Passed, but not judged in this run. */
  if (next != 0 && next <= now)
    next = now + RETRY;
  return next;
}

void DcpiHold(DCP_CORE *core) {
  uint64_t now = DcpiNow(core);

  core->NeedPassive = true;
  if (core->HeldSince == 0)
    core->HeldSince = now ? now : 1u;
}

/* The firmware had to wait for us: that time does not count. */
static void EndHold(DCP_CORE *core) {
  uint64_t late = DcpiNow(core) - core->HeldSince;

  core->BootDeadline += late;
  if (core->StepDeadline != 0)
    core->StepDeadline += late;
  core->FrameDeadline += late;
  if (core->WaitDeadline != 0)
    core->WaitDeadline += late;
  core->HeldSince = 0;
}

bool DcpiExpired(DCP_CORE *core, uint64_t deadline) {
  return core->HeldSince == 0 &&
         ((core->Judge && !core->Progress) ||
          core->LimitedRuns >= FLOODED_RUNS) &&
         core->PassTime >= deadline;
}

uint64_t DcpCoreRun(DCP_CORE *core, bool passive) {
  uint32_t i, passes;

  core->Passive = passive;
  if (passive && core->HeldSince != 0)
    EndHold(core);
  core->NeedPassive = core->HeldSince != 0;
  if (core->State == DcpCoreBooting && !passive) {
    DcpiHold(core);
    return 0;
  }
  core->Judge = false;
  for (passes = 0; passes < PASSES_PER_RUN; passes++) {
    core->Progress = false;
    core->PassTime = DcpiNow(core);
    if (!DcpiAlive(core))
      break;
    if (core->Stashed && passive) {
      DCP_IOMFB_EVENT event = core->Stash;

      core->Stashed = false;
      core->Progress = true;
      DcpiCallback(core, &event);
    }
    HandleMail(core);
    for (i = 0; i < core->Row->EndpointCount && DcpiAlive(core); i++)
      DcpiEndpointRun(core, &core->Endpoints[i]);
    if (core->State == DcpCoreBooting)
      BootRun(core);
    if (DcpiAlive(core))
      DcpiFrameRun(core);
    if (DcpiAlive(core))
      DcpiJobRun(core);
    /* Also in the pass that stops or fails the core. */
    Flush(core);
    /* Deadlines count in a last pass, when all mail has been handled.  Mail
     * that cannot be handled now may hold the answer. */
    if (core->Progress)
      core->Judge = false;
    else if (core->Judge || core->HeldSince != 0 ||
             core->InTail != core->InHead)
      break;
    else
      core->Judge = true;
  }

  if (!DcpiAlive(core)) {
    core->InTail = core->InHead;
    return 0;
  }
  if (core->Progress) { /* over the limit: again at once */
    uint64_t now = DcpiNow(core);

    core->LimitedRuns++;
    return now ? now : 1u;
  }
  if (core->InTail == core->InHead)
    core->LimitedRuns = 0;
  return NextDeadline(core);
}

/* ---- reset --------------------------------------------------------------- */

/* Nothing is known about the hardware.  Requests and frames still end, but no
 * memory is given back. */
static DCP_STATUS Poison(DCP_CORE *core) {
  core->State = DcpCorePoisoned;
  DcpiFramesLost(core);
  DcpiJobsAbort(core);
  core->NeedPassive = false;
  core->OutCount = 0;
  return DcpInvalid;
}

DCP_STATUS DcpCoreReset(DCP_CORE *core) {
  bool ok;
  uint32_t i;

  if (core->State == DcpCorePoisoned)
    return DcpInvalid;
  core->Listening = false;
  /* A finished reset leaves nothing behind, so a second one is harmless. */
  if (core->Ops->Reset(core->Context) != DcpOk)
    return Poison(core);
  ok = true;
  for (i = 0; i < DCP_MAX_REGISTERS; i++)
    if (core->Registers[i].Used &&
        core->Ops->Unmap(core->Context, DcpSpaceFirmware,
                         core->Registers[i].Address,
                         core->Registers[i].Size) != DcpOk)
      ok = false;
  for (i = 1; i < DCP_MAX_BLOCKS; i++)
    if (core->Blocks[i].Used && !UnmapBlock(core, &core->Blocks[i]))
      ok = false;
  if (!ok)
    return Poison(core);
  core->State = DcpCoreOff; /* from here on nothing can fail */
  DcpiFramesOffline(core);
  DcpiFramesRelease(core);
  DcpiJobsAbort(core);
  for (i = 1; i < DCP_MAX_BLOCKS; i++)
    if (core->Blocks[i].Used)
      FreeBlock(core, &core->Blocks[i]);
  core->Failure = DcpFailNone;
  core->NeedPassive = false;
  core->InTail = core->InHead;
  core->OutHead = 0;
  core->OutCount = 0;
  /* Everything behind the event queue belongs to one life of the firmware. */
  memset((uint8_t *)core + offsetof(DCP_CORE, HeldSince), 0,
         sizeof(*core) - offsetof(DCP_CORE, HeldSince));
  return DcpOk;
}
