/* SPDX-License-Identifier: MIT */
/*
 * Requests and frames.  Order and limits of the calls follow Asahi Linux
 * (dcp.c, iomfb_template.c, dptxep.c, epic/dpavservep.c) where the external
 * display is concerned, this project's m1n1 for the start.
 */
#include "dcp_core_internal.h"

#include <string.h>

#define CALL_LIMIT (1000 * MS)
#define POWER_LIMIT (10000 * MS)
#define MODE_LIMIT (8500 * MS) /* the firmware gives up after 8 s itself */
#define LINK_LIMIT (2000 * MS)
#define FRAME_LIMIT (500 * MS)
#define MAX_MISSED 3u

#define POWER_QUIET 0x10u
#define EDID_MAX 0x8008u /* 256 blocks and 8 bytes in front */
#define PARAMETER_ADAPTIVE_SYNC 14u

typedef enum STEP {
  StepWait = 0, /* not finished */
  StepNext,
  StepEnd,
} STEP;

/* ---- frames: who owns a buffer ------------------------------------------- */

static void Report(DCP_CORE *core, DCP_HELD *held, DCP_STATUS status) {
  if (held->Reported)
    return;
  held->Reported = true;
  DcpiEmit(core, DcpEventFrameDone, status, 0, held->Cookie);
}

static void Retire(DCP_CORE *core, uint32_t count) {
  uint32_t i;

  for (i = 0; i < count; i++) {
    Report(core, &core->Held[i], DcpInvalid);
    DcpiEmit(core, DcpEventFrameRetired, DcpOk, 0, core->Held[i].Cookie);
  }
  core->HeldCount -= count;
  memmove(core->Held, core->Held + count, core->HeldCount * sizeof(DCP_HELD));
}

/* A frame that never reached the hardware. */
static void Drop(DCP_CORE *core, DCP_HELD *held, DCP_STATUS status) {
  Report(core, held, status);
  DcpiEmit(core, DcpEventFrameRetired, DcpOk, 0, held->Cookie);
}

static void DropNext(DCP_CORE *core, DCP_STATUS status) {
  DCP_HELD held = {0};

  if (!core->HasNext)
    return;
  core->HasNext = false;
  held.Cookie = core->NextCookie;
  Drop(core, &held, status);
}

/* The picture is gone: finish the frames, keep what the hardware may read. */
void DcpiFramesOffline(DCP_CORE *core) {
  core->ModeValid = false;
  core->Epoch++; /* a mode set that runs now does not count */
  DropNext(core, DcpEmpty);
  switch (core->FrameState) {
  case DcpFrameStarting: /* the answer is still to come */
    Report(core, &core->Active, DcpEmpty);
    break;
  case DcpFrameStarted:
    Drop(core, &core->Active, DcpEmpty);
    core->FrameState = DcpFrameIdle;
    break;
  case DcpFrameSubmitting:
    Report(core, &core->Held[core->HeldCount - 1u], DcpEmpty);
    break;
  case DcpFrameShowing:
    Report(core, &core->Held[core->HeldCount - 1u], DcpEmpty);
    core->FrameState = DcpFrameIdle;
    break;
  default:
    break;
  }
}

/* The hardware is off: nothing is read any more. */
void DcpiFramesRelease(DCP_CORE *core) {
  if (core->FrameState == DcpFrameStarting ||
      core->FrameState == DcpFrameStarted)
    Drop(core, &core->Active, DcpEmpty);
  core->FrameState = DcpFrameIdle;
  Retire(core, core->HeldCount);
}

void DcpiFramesLost(DCP_CORE *core) {
  uint32_t i;

  DropNext(core, DcpEmpty);
  /* Without a submit the hardware never saw the address. */
  if (core->FrameState == DcpFrameStarting ||
      core->FrameState == DcpFrameStarted)
    Drop(core, &core->Active, DcpEmpty);
  for (i = 0; i < core->HeldCount; i++)
    Report(core, &core->Held[i], DcpEmpty);
  core->FrameState = DcpFrameIdle;
  core->ModeValid = false;
}

static void Missed(DCP_CORE *core) {
  core->FrameState = DcpFrameIdle;
  core->Progress = true;
  if (++core->MissedFrames >= MAX_MISSED)
    DcpiFail(core, DcpFailFrames);
}

/* A job that changes the picture must not meet a frame on its way. */
static bool FramesBlocked(const DCP_CORE *core) {
  uint32_t i;

  for (i = 0; i < core->JobCount; i++)
    if (core->Jobs[i].Kind != DcpJobReadEdid)
      return true;
  return false;
}

void DcpiFrameRun(DCP_CORE *core) {
  const DCP_PIPE_ROW *row = core->Row;
  uint64_t now = DcpiNow(core);
  DCP_STATUS status;

  /* The firmware's time begins when it can take the message.  A mailbox that
   * stays full has a limit of its own. */
  if (core->SendTried != 0 && core->FrameState != DcpFrameShowing)
    core->FrameDeadline = now + FRAME_LIMIT;
  if (core->FrameState != DcpFrameIdle &&
      DcpiExpired(core, core->FrameDeadline)) {
    if (core->FrameState == DcpFrameShowing) {
      Report(core, &core->Held[core->HeldCount - 1u], DcpInvalid);
      Missed(core);
    } else {
      DcpiFail(core, DcpFailCallTimeout);
    }
    return;
  }
  if (!core->HasNext || FramesBlocked(core))
    core->WaitDeadline = 0;
  if (core->FrameState == DcpFrameIdle && core->HasNext &&
      !FramesBlocked(core)) {
    static const uint8_t zero[64] = {0};

    if (core->HeldCount == DCP_MAX_HELD || row->Abi->Swap->StartSize > 64u) {
      DcpiFail(core, DcpFailFrames);
      return;
    }
    status = DcpiCall(core, DcpMethodSwapStart, zero, OWNER_FRAME);
    if (status == DcpBusy) {
      /* Nobody else watches a callback that never ends. */
      if (core->WaitDeadline == 0)
        core->WaitDeadline = now + CALL_LIMIT;
      else if (DcpiExpired(core, core->WaitDeadline))
        DcpiFail(core, DcpFailCallTimeout);
      return;
    }
    core->WaitDeadline = 0;
    if (status != DcpOk) {
      DcpiFail(core, DcpFailIomfb);
      return;
    }
    core->Frame = core->Next;
    core->HasNext = false;
    memset(&core->Active, 0, sizeof(core->Active));
    core->Active.Cookie = core->NextCookie;
    core->FrameState = DcpFrameStarting;
    core->FrameDeadline = now + FRAME_LIMIT;
    core->Progress = true;
    return;
  }
  if (core->FrameState == DcpFrameStarted) {
    DcpBuildSwap(row->Abi->Swap, &row->Style, &core->Frame, row->Planes.Layers,
                 core->ScreenWidth, core->ScreenHeight, core->ClearAll,
                 core->Active.SwapId, core->Submit);
    status = DcpiCall(core, DcpMethodSwapSubmit, core->Submit, OWNER_FRAME);
    if (status == DcpBusy)
      return;
    if (status != DcpOk) {
      DcpiFail(core, DcpFailIomfb);
      return;
    }
    core->Held[core->HeldCount++] = core->Active;
    core->EarlyDone = false;
    core->FrameState = DcpFrameSubmitting;
    core->FrameDeadline = now + FRAME_LIMIT;
    core->Progress = true;
  }
}

/* The firmware answered the call of the current frame. */
void DcpiFrameReply(DCP_CORE *core) {
  const DCP_SWAP_LAYOUT *layout = core->Row->Abi->Swap;
  DCP_HELD *last;

  core->Progress = true;
  if (core->FrameState == DcpFrameStarting) {
    if (core->Active.Reported) { /* went offline meanwhile */
      Drop(core, &core->Active, DcpEmpty);
      core->FrameState = DcpFrameIdle;
    } else if (!DcpParseSwapStart(layout, core->Output,
                                  &core->Active.SwapId)) {
      Drop(core, &core->Active, DcpInvalid);
      Missed(core);
    } else {
      core->FrameState = DcpFrameStarted;
    }
    return;
  }
  if (core->FrameState != DcpFrameSubmitting) {
    DcpiFail(core, DcpFailIomfb);
    return;
  }
  last = &core->Held[core->HeldCount - 1u];
  if (core->EarlyDone) {
    core->FrameState = DcpFrameIdle;
  } else if (!DcpParseSwapResult(layout, core->Output)) {
    /* Refused, but not proof that the buffer was not touched: it stays. */
    bool offline = last->Reported;

    Report(core, last, DcpInvalid);
    if (offline)
      core->FrameState = DcpFrameIdle;
    else
      Missed(core);
  } else if (last->Reported) {
    core->FrameState = DcpFrameIdle;
  } else {
    core->ClearAll = false;
    core->FrameState = DcpFrameShowing;
    core->FrameDeadline = DcpiNow(core) + FRAME_LIMIT;
  }
}

static bool IsCurrent(const DCP_CORE *core, uint32_t index) {
  return index == core->HeldCount - 1u &&
         (core->FrameState == DcpFrameSubmitting ||
          core->FrameState == DcpFrameShowing);
}

void DcpiFrameCompleted(DCP_CORE *core, uint32_t swapId) {
  uint32_t i;

  if (core->BlankId != 0 && swapId == core->BlankId) {
    core->BlankDone = true;
    core->Progress = true;
    return;
  }
  /* Newest first: the firmware may count from the start after a power cycle. */
  for (i = core->HeldCount; i-- > 0;)
    if (core->Held[i].SwapId == swapId) {
      core->MissedFrames = 0;
      Report(core, &core->Held[i], DcpOk);
      if (IsCurrent(core, i)) {
        if (core->FrameState == DcpFrameSubmitting) {
          core->EarlyDone = true;
          core->ClearAll = false;
        } else {
          core->FrameState = DcpFrameIdle;
        }
      }
      Retire(core, i); /* this one is on the screen, the older ones are not */
      core->Progress = true;
      return;
    }
}

void DcpiFrameAborted(DCP_CORE *core, uint32_t swapId) {
  uint32_t i;

  for (i = core->HeldCount; i-- > 0;)
    if (core->Held[i].SwapId == swapId) {
      Report(core, &core->Held[i], DcpInvalid);
      if (IsCurrent(core, i)) {
        if (core->FrameState == DcpFrameSubmitting)
          core->EarlyDone = true;
        else
          core->FrameState = DcpFrameIdle;
      }
      core->Progress = true;
      return;
    }
}

DCP_STATUS DcpCorePresent(DCP_CORE *core, const DCP_FRAME *frame,
                          uint64_t cookie) {
  DCP_STATUS status;

  if (core->State != DcpCoreReady || !core->ModeValid || FramesBlocked(core))
    return DcpBusy;
  if (frame != NULL) {
    status = DcpCheckFrame(frame, &core->Row->Planes, core->ScreenWidth,
                           core->ScreenHeight);
    if (status != DcpOk)
      return status;
  }
  DropNext(core, DcpBusy);
  if (frame != NULL)
    core->Next = *frame;
  else
    memset(&core->Next, 0, sizeof(core->Next)); /* every layer off */
  core->NextCookie = cookie;
  core->HasNext = true;
  return DcpOk;
}

/* ---- jobs ---------------------------------------------------------------- */

static bool Queued(const DCP_CORE *core, uint8_t kind) {
  uint32_t i;

  for (i = 0; i < core->JobCount; i++)
    if (core->Jobs[i].Kind == kind)
      return true;
  return false;
}

static void Begin(DCP_CORE *core) {
  core->Step = 0;
  core->StepSent = false;
  core->StepDone = false;
  core->StepStatus = DcpOk;
  core->StepDeadline = 0;
  core->JobValue = 0;
}

void DcpiJobPush(DCP_CORE *core, DCP_JOB_KIND kind, uint32_t a, uint32_t b) {
  DCP_JOB *job = &core->Jobs[core->JobCount];

  if (core->JobCount++ == 0)
    Begin(core);
  job->Kind = (uint8_t)kind;
  job->A = a;
  job->B = b;
  job->Epoch = core->Epoch;
}

static void JobPop(DCP_CORE *core, DCP_STATUS status) {
  if (core->Jobs[0].Kind != DcpJobBringUp)
    DcpiEmit(core, DcpEventJobDone, status, core->JobValue, 0);
  core->StepDone = false;
  core->JobCount--;
  memmove(core->Jobs, core->Jobs + 1, core->JobCount * sizeof(DCP_JOB));
  core->Progress = true;
  if (core->JobCount != 0)
    Begin(core);
}

void DcpiJobsAbort(DCP_CORE *core) {
  core->JobValue = 0;
  while (core->JobCount != 0)
    JobPop(core, DcpEmpty);
}

bool DcpiModeSetRunning(const DCP_CORE *core) {
  return core->JobCount != 0 && core->Jobs[0].Kind == DcpJobSetMode &&
         core->StepSent;
}

/* One step is one call: sent in one pass, its answer read in a later one. */
static DCP_STATUS Sent(DCP_CORE *core, DCP_STATUS status) {
  if (status == DcpBusy)
    return DcpOk; /* tried again until the deadline */
  if (status == DcpOk) {
    core->StepSent = true;
    core->StepDeadline = 0; /* the answer has the full time from now */
    core->Progress = true;
  }
  return status;
}

static void Limit(DCP_CORE *core, uint64_t limit) {
  if (core->StepDeadline == 0)
    core->StepDeadline = DcpiNow(core) + limit;
}

/* An IOMFB call.  A method that is missing in the table is a wrong table. */
static bool Method(DCP_CORE *core, DCP_METHOD method, const uint8_t *input,
                   uint64_t limit) {
  Limit(core, limit);
  if (core->StepSent)
    return core->StepDone;
  if (Sent(core, DcpiCall(core, method, input, OWNER_JOB)) != DcpOk)
    DcpiFail(core, DcpFailIomfb);
  return false;
}

static STEP Service(DCP_CORE *core, DCP_ROLE role, uint16_t group,
                    uint32_t command, const void *data, uint32_t size,
                    uint32_t total, DCP_STATUS *status) {
  Limit(core, CALL_LIMIT);
  if (core->StepSent) {
    if (!core->StepDone)
      return StepWait;
    *status = core->StepStatus;
    return *status == DcpOk ? StepNext : StepEnd;
  }
  *status = Sent(core, DcpiServiceCall(core, DcpiRole(core, role), group,
                                       command, data, size, total));
  return *status == DcpOk ? StepWait : StepEnd;
}

static STEP After(bool done) { return done ? StepNext : StepWait; }

static STEP BringUp(DCP_CORE *core) {
  uint8_t input[8] = {0};

  switch (core->Step) {
  case 0:
    return After(Method(core, DcpMethodStart, NULL, CALL_LIMIT));
  case 1:
    DcpPut32(input, 6);
    return After(Method(core, DcpMethodColorRemap, input, CALL_LIMIT));
  case 2:
    return After(Method(core, DcpMethodVideoPowerSaving, input, CALL_LIMIT));
  case 3:
    return After(Method(core, DcpMethodFirstOpen, NULL, CALL_LIMIT));
  default:
    if (!Method(core, DcpMethodIsMain, NULL, CALL_LIMIT))
      return StepWait;
    core->MainDisplay = DcpGet32(core->Output) != 0;
    if (core->MainDisplay)
      core->Connected = true; /* a panel has no cable */
    core->State = DcpCoreReady;
    core->Boot = 0;
    DcpiEmit(core, DcpEventReady, DcpOk, 0, 0);
    return StepEnd;
  }
}

/* A: port, B: lanes and rate.  A cable that is pulled ends the job early. */
static STEP Connect(DCP_CORE *core, const DCP_JOB *job, DCP_STATUS *status) {
  uint8_t request[AXD_DPTX_SET_HPD_SIZE];
  STEP step;

  switch (core->Step) {
  case 0:
    if (!core->StepSent) {
      AxdDptxPortInit(&core->Port, job->B >> 8, job->B & 0xffu, false);
      core->LinkTarget = AxdDptxEncodeTarget(core->Row->LinkCore, job->A,
                                             core->Row->LinkDie);
    }
    AxdDptxBuildConnect(request, 0, core->LinkTarget);
    step = Service(core, DcpRoleLink, 0, AXD_DPTX_CMD_CONNECT, request,
                   AXD_DPTX_CONNECT_SIZE, AXD_DPTX_CONNECT_SIZE + 24u, status);
    if (step == StepNext &&
        (core->ReplySize < AXD_DPTX_CONNECT_SIZE ||
         DcpGet32(core->Reply + 4) != core->LinkTarget)) {
      *status = DcpInvalid;
      return StepEnd;
    }
    return step;
  case 1:
    /* If it is unplugged again already, a later request will ask. */
    if (!Queued(core, DcpJobDisconnect))
      core->MonitorAsked = true;
    return Service(core, DcpRoleLink, 0, AXD_DPTX_CMD_REQUEST_DISPLAY, NULL, 0,
                   16, status);
  case 2:
    /* The firmware trains the link now and calls ApCall meanwhile. */
    core->StepSent = true;
    if (core->StepDeadline == 0)
      core->StepDeadline = DcpiNow(core) + LINK_LIMIT;
    if (!core->Connected) {
      *status = DcpEmpty;
      return StepEnd;
    }
    return After(core->Port.LinkConfigured ||
                 DcpiExpired(core, core->StepDeadline));
  default:
    AxdDptxBuildSetHpd(request, true);
    step = Service(core, DcpRoleLink, AXD_DPTX_CMD_SET_HPD_GROUP,
                   AXD_DPTX_CMD_SET_HPD, request, sizeof(request),
                   sizeof(request) + 12u, status);
    if (step != StepNext)
      return step;
    if (core->ReplySize < sizeof(request) || DcpGet32(core->Reply + 16) != 1)
      *status = DcpInvalid;
    core->JobValue = core->Port.LinkConfigured ? core->Port.ActiveLanes : 0;
    return StepEnd;
  }
}

/* Both calls are made even if the first is refused. */
static STEP Disconnect(DCP_CORE *core, DCP_STATUS *status) {
  uint8_t request[AXD_DPTX_SET_HPD_SIZE];
  STEP step;

  if (core->Step == 0) {
    AxdDptxBuildSetHpd(request, false);
    step = Service(core, DcpRoleLink, AXD_DPTX_CMD_SET_HPD_GROUP,
                   AXD_DPTX_CMD_SET_HPD, request, sizeof(request),
                   sizeof(request) + 12u, status);
    if (step == StepEnd && *status == DcpInvalid)
      return StepNext;
    return step;
  }
  step = Service(core, DcpRoleLink, 0, AXD_DPTX_CMD_RELEASE_DISPLAY, NULL, 0,
                 16, status);
  return step == StepNext ? StepEnd : step;
}

static STEP ReadEdid(DCP_CORE *core, const DCP_JOB *job, DCP_STATUS *status) {
  uint8_t request[DCP_AV_EDID_REQUEST_SIZE];
  const uint8_t *edid;
  size_t size;
  STEP step;

  if (!core->StepSent)
    core->EdidSize = 0; /* never show an old monitor's data */
  if (!core->StepSent && core->Epoch != job->Epoch) {
    *status = DcpEmpty;
    return StepEnd;
  }
  DcpAvBuildEdidRequest(request, EDID_MAX);
  step = Service(core, DcpRoleMonitor, DCP_AV_GROUP, DCP_AV_COPY_EDID, request,
                 sizeof(request), sizeof(request) + EDID_MAX, status);
  if (step != StepNext)
    return step;
  if (core->Epoch != job->Epoch) {
    *status = DcpEmpty; /* unplugged meanwhile */
    return StepEnd;
  }
  *status = DcpAvParseEdidReply(core->Reply, core->ReplySize, EDID_MAX, &edid,
                                &size);
  if (*status == DcpOk) {
    memcpy(core->Edid, edid, size);
    core->EdidSize = size;
    core->JobValue = (uint32_t)size;
    DcpiEmit(core, DcpEventEdid, DcpOk, (uint32_t)size, 0);
  }
  return StepEnd;
}

static STEP SetPower(DCP_CORE *core, bool on) {
  uint8_t input[12] = {0};

  DcpPut64(input, on ? 1 : 0);
  if (!Method(core, DcpMethodSetPower, input, on ? POWER_LIMIT : CALL_LIMIT))
    return StepWait;
  core->JobValue = DcpGet32(core->Output + 4);
  core->Powered = on;
  core->ModeValid = false;
  core->ScreenWidth = 0;
  core->ScreenHeight = 0;
  core->ClearAll = true;
  return StepNext;
}

static STEP PowerOn(DCP_CORE *core) {
  uint8_t input[0x28] = {0};
  STEP step;

  if (core->Step == 0 && core->Powered)
    return StepEnd;
  switch (core->Step) {
  case 0:
    DcpPut32(input, core->MainDisplay ? 0 : 2);
    return After(Method(core, DcpMethodSelectDisplay, input, CALL_LIMIT));
  case 1:
    if (core->MainDisplay)
      return StepNext;
    DcpPut32(input, PARAMETER_ADAPTIVE_SYNC);
    DcpPut32(input + 0x24, 3);
    return After(Method(core, DcpMethodSetParameter, input, CALL_LIMIT));
  default:
    step = SetPower(core, true);
    return step == StepNext ? StepEnd : step;
  }
}

static const DCP_TIMING *Lookup(const DCP_CORE *core, uint32_t timingId,
                                uint32_t colorId) {
  const DCP_LIMITS *limits = &core->Row->Modes;
  uint32_t i, j;

  for (i = 0; i < core->TimingCount; i++) {
    const DCP_TIMING *t = &core->Timings[i];

    if (t->Id != timingId)
      continue;
    if (t->Interlaced || t->H.Active > limits->MaxWidth ||
        t->V.Active > limits->MaxHeight ||
        DcpPixelClock(t) > limits->MaxPixelClock)
      return NULL;
    for (j = 0; j < t->ColorCount; j++)
      if (t->Colors[j].Id == colorId)
        return t;
    return NULL;
  }
  return NULL;
}

/* A: timing, B: colour. */
static STEP SetMode(DCP_CORE *core, const DCP_JOB *job, DCP_STATUS *status) {
  uint8_t input[8];

  if (!core->StepSent) {
    const DCP_TIMING *timing = Lookup(core, job->A, job->B);

    if (core->Epoch != job->Epoch) {
      *status = DcpEmpty; /* chosen for a display that is gone */
      return StepEnd;
    }
    if (!core->Powered || !core->Connected) {
      *status = DcpBusy;
      return StepEnd;
    }
    if (timing == NULL) {
      *status = DcpInvalid;
      return StepEnd;
    }
    /* The list may be replaced while the call runs. */
    core->ScreenWidth = timing->H.Active;
    core->ScreenHeight = timing->V.Active;
  }
  DcpPut32(input, job->B);
  DcpPut32(input + 4, job->A);
  if (!Method(core, DcpMethodSetMode, input, MODE_LIMIT)) {
    if (core->StepSent)
      core->ModeValid = false;
    return StepWait;
  }
  core->JobValue = DcpGet32(core->Output);
  core->ClearAll = true;
  if (core->Epoch != job->Epoch)
    *status = DcpEmpty; /* unplugged meanwhile */
  else
    core->ModeValid = true;
  return StepEnd;
}

static STEP PowerOff(DCP_CORE *core, DCP_STATUS *status) {
  const DCP_PIPE_ROW *row = core->Row;
  DCP_SWAP_STYLE style = row->Style;
  uint8_t input[64] = {0};

  if (core->Step == 0 && !core->Powered)
    return StepEnd;
  switch (core->Step) {
  case 0:
    if (!core->StepSent) {
      core->BlankId = 0;
      core->BlankDone = false;
      /* Without a picture there is nothing to blank. */
      if (!core->Connected || core->ScreenWidth == 0) {
        core->Step = 3;
        return PowerOff(core, status);
      }
    }
    if (!Method(core, DcpMethodSwapStart, input, CALL_LIMIT))
      return StepWait;
    if (!DcpParseSwapStart(row->Abi->Swap, core->Output, &core->BlankId)) {
      DcpiFail(core, DcpFailFrames);
      return StepWait;
    }
    style.Backlight = 0;
    style.Flags1 = 0;
    style.Flags2 = 0;
    DcpBuildSwap(row->Abi->Swap, &style, NULL, 0, core->ScreenWidth,
                 core->ScreenHeight, true, core->BlankId, core->Submit);
    return StepNext;
  case 1:
    return After(Method(core, DcpMethodSwapSubmit, core->Submit, CALL_LIMIT));
  case 2:
    /* The frames go only when the blank picture has replaced them. */
    core->StepSent = true;
    Limit(core, FRAME_LIMIT);
    return After(core->BlankDone || DcpiExpired(core, core->StepDeadline));
  case 3:
    input[13] = 1; /* client flag 2 */
    return After(Method(core, DcpMethodAbortSwaps, input, CALL_LIMIT));
  case 4:
    return After(Method(core, DcpMethodLastClose, input, CALL_LIMIT));
  default: {
    STEP step = SetPower(core, false);

    if (step == StepNext) {
      if (core->BlankDone)
        DcpiFramesRelease(core);
      core->BlankId = 0; /* the number may be used again */
    }
    return step;
  }
  }
}

#define POWER_OFF_STEPS 6u

static STEP Stop(DCP_CORE *core, DCP_STATUS *status) {
  if (core->Step < POWER_OFF_STEPS) {
    STEP step = PowerOff(core, status);

    if (step != StepEnd)
      return step;
    core->Step = POWER_OFF_STEPS; /* was off already */
  }
  Limit(core, CALL_LIMIT);
  if (core->Step == POWER_OFF_STEPS) {
    if (!core->StepSent) {
      core->Rtk.ApPowerSeen = false;
      DcpiSend(core, DCP_RTK_EP_MGMT, DcpRtkSetApPower(POWER_QUIET));
      core->StepSent = true;
    }
    return After(core->Rtk.ApPowerSeen && core->Rtk.ApPower == POWER_QUIET);
  }
  if (!core->StepSent) {
    core->Rtk.IopPowerSeen = false;
    DcpiSend(core, DCP_RTK_EP_MGMT, DcpRtkSetIopPower(POWER_QUIET));
    core->StepSent = true;
  }
  return core->Rtk.IopPowerSeen && core->Rtk.IopPower == POWER_QUIET
             ? StepEnd
             : StepWait;
}

void DcpiJobRun(DCP_CORE *core) {
  DCP_STATUS status = DcpOk;
  DCP_JOB job;
  STEP step = StepEnd;

  if (core->JobCount == 0)
    return;
  /* A frame on its way ends first; it has its own deadline. */
  if (core->FrameState != DcpFrameIdle && core->Step == 0 && !core->StepSent &&
      core->Jobs[0].Kind != DcpJobReadEdid)
    return;
  job = core->Jobs[0];
  switch (job.Kind) {
  case DcpJobBringUp:
    step = BringUp(core);
    break;
  case DcpJobConnect:
    step = Connect(core, &job, &status);
    break;
  case DcpJobDisconnect:
    step = Disconnect(core, &status);
    break;
  case DcpJobReadEdid:
    step = ReadEdid(core, &job, &status);
    break;
  case DcpJobPowerOn:
    step = PowerOn(core);
    break;
  case DcpJobSetMode:
    step = SetMode(core, &job, &status);
    break;
  case DcpJobPowerOff:
    step = PowerOff(core, &status);
    if (step == StepNext && core->Step == POWER_OFF_STEPS - 1u)
      step = StepEnd;
    break;
  case DcpJobStop:
    step = Stop(core, &status);
    break;
  default:
    break;
  }
  if (!DcpiAlive(core))
    return;
  if (step == StepWait) {
    if (core->StepDeadline == 0 || !DcpiExpired(core, core->StepDeadline))
      return;
    if (job.Kind != DcpJobReadEdid) {
      DcpiFail(core, DcpFailCallTimeout);
      return;
    }
    /* The picture does not depend on this endpoint. */
    DcpiEndpointError(core, DcpiRole(core, DcpRoleMonitor));
    JobPop(core, DcpInvalid);
    return;
  }
  core->Progress = true;
  if (step == StepNext) {
    core->Step++;
    core->StepSent = false;
    core->StepDone = false;
    core->StepDeadline = 0;
    return;
  }
  JobPop(core, status);
  if (job.Kind == DcpJobConnect && status != DcpOk && !Queued(core, job.Kind))
    core->Connected = false;
  if (job.Kind == DcpJobStop) {
    DcpiJobsAbort(core);
    core->State = DcpCoreStopped;
  }
}

/* ---- requests ------------------------------------------------------------ */

static DCP_STATUS Request(DCP_CORE *core, DCP_JOB_KIND kind, uint32_t a,
                          uint32_t b) {
  if (core->State != DcpCoreReady)
    return DcpBusy;
  /* One place stays free for Stop and one for Disconnect. */
  if (core->JobCount >= DCP_MAX_JOBS - (kind == DcpJobStop         ? 0u
                                        : kind == DcpJobDisconnect ? 1u
                                                                   : 2u))
    return DcpFull;
  DcpiJobPush(core, kind, a, b);
  return DcpOk;
}

/* What was read from one monitor says nothing about the next. */
static void ForgetMonitor(DCP_CORE *core) {
  core->TimingCount = 0;
  core->EdidSize = 0;
  core->MonitorAsked = false;
  core->PropertyOld = true; /* also a transfer that has already begun */
  memset(&core->TimingCounts, 0, sizeof(core->TimingCounts));
  memset(&core->Attributes, 0, sizeof(core->Attributes));
}

DCP_STATUS DcpCoreConnect(DCP_CORE *core, uint32_t port, uint32_t lanes,
                          uint32_t maxRateCode) {
  uint32_t rate;
  DCP_STATUS status;

  if (port > AXD_DPTX_FIELD_MASK || lanes == 0 || lanes > 4 ||
      maxRateCode == 0 || !AxdDpLinkRateMbps(maxRateCode, &rate))
    return DcpInvalid;
  if (core->Connected)
    return DcpBusy;
  status = Request(core, DcpJobConnect, port, lanes << 8 | maxRateCode);
  if (status == DcpOk) {
    core->Connected = true;
    ForgetMonitor(core);
  }
  return status;
}

DCP_STATUS DcpCoreDisconnect(DCP_CORE *core) {
  DCP_STATUS status;

  if (!core->Connected || core->MainDisplay)
    return DcpInvalid;
  status = Request(core, DcpJobDisconnect, 0, 0);
  if (status == DcpOk) {
    core->Connected = false;
    ForgetMonitor(core);
    DcpiFramesOffline(core);
  }
  return status;
}

DCP_STATUS DcpCoreReadEdid(DCP_CORE *core) {
  return Request(core, DcpJobReadEdid, 0, 0);
}

DCP_STATUS DcpCorePowerOn(DCP_CORE *core) {
  return Request(core, DcpJobPowerOn, 0, 0);
}

DCP_STATUS DcpCoreSetMode(DCP_CORE *core, uint32_t timingId,
                          uint32_t colorId) {
  DCP_STATUS status = Request(core, DcpJobSetMode, timingId, colorId);

  if (status == DcpOk)
    DropNext(core, DcpEmpty); /* the one on its way still ends */
  return status;
}

DCP_STATUS DcpCorePowerOff(DCP_CORE *core) {
  DCP_STATUS status = Request(core, DcpJobPowerOff, 0, 0);

  if (status == DcpOk)
    DropNext(core, DcpEmpty); /* the one on its way still ends */
  return status;
}

DCP_STATUS DcpCoreStop(DCP_CORE *core) {
  DCP_STATUS status = Request(core, DcpJobStop, 0, 0);

  if (status == DcpOk)
    DropNext(core, DcpEmpty); /* the one on its way still ends */
  return status;
}
