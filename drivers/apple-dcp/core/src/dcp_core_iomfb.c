/* SPDX-License-Identifier: MIT */
/* Remote calls of the main endpoint: ours, and the answers to the firmware's. */
#include "dcp_core_internal.h"

#include <string.h>

typedef struct SCRIPT_CALL {
  uint8_t Method; /* DCP_METHOD */
  bool HasArgument;
  uint32_t Argument;
} SCRIPT_CALL;

typedef struct SCRIPT {
  const SCRIPT_CALL *Calls;
  uint32_t Count;
} SCRIPT;

static const SCRIPT_CALL BootCalls[] = {
    {DcpMethodCreateDfb, false, 0},         {DcpMethodDefaultFb, false, 0},
    {DcpMethodVideoLimits, false, 0},       {DcpMethodFlushSupportsPower, true, 1},
    {DcpMethodLateInit, true, 1},           {DcpMethodRefreshProperties, false, 0},
};
static const SCRIPT_CALL Match100Calls[] = {{DcpMethodTemperatureHint, false, 0}};
static const SCRIPT_CALL Match206Calls[] = {{DcpMethodPmuMatched, false, 0}};
static const SCRIPT_CALL Match207Calls[] = {
    {DcpMethodBacklightMatched, false, 0}};

static SCRIPT ScriptOf(uint16_t action) {
  SCRIPT script = {NULL, 0};

  switch (action) {
  case DcpDoBoot:
    script.Calls = BootCalls;
    script.Count = sizeof(BootCalls) / sizeof(BootCalls[0]);
    break;
  case DcpDoMatch100:
    script.Calls = Match100Calls;
    script.Count = 1;
    break;
  case DcpDoMatch206:
    script.Calls = Match206Calls;
    script.Count = 1;
    break;
  case DcpDoMatch207:
    script.Calls = Match207Calls;
    script.Count = 1;
    break;
  default:
    break;
  }
  return script;
}

static bool NeedsPassive(uint16_t action) {
  switch (action) {
  case DcpDoBandwidth:
  case DcpDoPropertyEnd: /* parses the whole list */
  case DcpDoMapPiodma:
  case DcpDoUnmapPiodma:
  case DcpDoWallClock:
  case DcpDoMapRegister:
  case DcpDoAllocate:
  case DcpDoMapPhysical:
  case DcpDoRelease:
    return true;
  default:
    return false;
  }
}

/* ---- calls of the host --------------------------------------------------- */

/* All calls, nested ones too, go through the main channel, as in Asahi. */
static DCP_STATUS Place(DCP_CORE *core, DCP_METHOD method,
                        const uint8_t *input) {
  const DCP_IOMFB_ABI *abi = core->Row->Abi;
  const DCP_IOMFB_MESSAGE *known =
      DcpIomfbFind(abi->Methods, abi->MethodCount, abi->Method[method]);
  uint64_t message;
  DCP_STATUS status;

  if (known == NULL)
    return DcpUnsupported;
  status = DcpIomfbCall(&core->Iomfb, false, known->Id, input,
                        known->InputSize, known->OutputSize, &message);
  if (status == DcpOk)
    DcpiSend(core, DCP_IOMFB_ENDPOINT, message);
  return status;
}

DCP_STATUS DcpiCall(DCP_CORE *core, DCP_METHOD method, const uint8_t *input,
                    uint8_t owner) {
  DCP_STATUS status;

  /* Inside a callback the call would count as part of it. */
  if (core->CallOwner != OWNER_NONE || core->Stashed ||
      core->Iomfb.Channel[0].CallbackDepth != 0 ||
      core->Iomfb.Channel[1].CallbackDepth != 0)
    return DcpBusy;
  status = Place(core, method, input);
  if (status == DcpOk)
    core->CallOwner = owner;
  return status;
}

/* ---- callbacks ----------------------------------------------------------- */

static void Answer(DCP_CORE *core, const DCP_IOMFB_EVENT *event) {
  DcpiSend(core, DCP_IOMFB_ENDPOINT, DcpIomfbAnswer(&core->Iomfb, event));
}

/* Places the next call of the innermost script, or answers its callback. */
static void NestNext(DCP_CORE *core) {
  DCP_NEST *nest = &core->Nest[core->NestDepth - 1u];
  SCRIPT script = ScriptOf(nest->Event.Action);
  uint8_t argument[4];

  if (nest->Index < script.Count) {
    const SCRIPT_CALL *call = &script.Calls[nest->Index++];

    DcpPut32(argument, call->Argument);
    if (Place(core, (DCP_METHOD)call->Method,
              call->HasArgument ? argument : NULL) != DcpOk)
      DcpiFail(core, DcpFailIomfb);
    return;
  }
  if (nest->Event.OutputSize >= 4)
    DcpPut32(nest->Event.Output, 1);
  core->NestDepth--;
  Answer(core, &nest->Event);
}

static bool RegisterRange(DCP_CORE *core, uint64_t physical, uint64_t size) {
  uint64_t base, length;
  uint32_t i;

  for (i = 0; i < DCP_MAX_REGISTERS; i++)
    if (core->Ops->Register(core->Context, i, &base, &length) &&
        physical >= base && physical - base < length &&
        size <= length - (physical - base))
      return true;
  return false;
}

static bool RoundSizes(uint64_t requested, uint64_t *protocol,
                       uint64_t *mapped) {
  if (requested == 0 || requested > 0x40000000u)
    return false;
  *protocol = (requested + 0xfffu) & ~0xfffull;
  *mapped = (requested + DCP_DEVICE_PAGE - 1u) &
            ~(uint64_t)(DCP_DEVICE_PAGE - 1u);
  return true;
}

static void DoBandwidth(DCP_CORE *core, uint8_t *out) {
  const DCP_PIPE_ROW *row = core->Row;
  uint64_t scratch, scratchSize, bell, bellSize;

  if (!core->Ops->Register(core->Context, row->ScratchRegister, &scratch,
                           &scratchSize) ||
      !core->Ops->Register(core->Context, row->DoorbellRegister, &bell,
                           &bellSize) ||
      row->ScratchOffset + 4ull > scratchSize || bellSize < 4) {
    DcpiFail(core, DcpFailIomfb); /* the firmware crashes without them */
    return;
  }
  DcpPut64(out + 8, scratch + row->ScratchOffset);
  DcpPut64(out + 16, bell);
  DcpPut32(out + 28, row->DoorbellBit);
  DcpPut32(out + 44, 4); /* needed on t8103, see Asahi iomfb_template.c */
}

static void DoMapRegister(DCP_CORE *core, const uint8_t *in, uint8_t *out) {
  uint32_t index = DcpGet32(in + 4), i, slot = DCP_MAX_REGISTERS;
  uint64_t physical, size, address = 0;

  DcpPut32(out + 24, 1); /* refused */
  if (memcmp(in, "PROV", 4) != 0 ||
      !core->Ops->Register(core->Context, index, &physical, &size) ||
      size == 0)
    return;
  size = (size + DCP_DEVICE_PAGE - 1u) & ~(uint64_t)(DCP_DEVICE_PAGE - 1u);
  for (i = 0; i < DCP_MAX_REGISTERS; i++) {
    if (core->Registers[i].Used && core->Registers[i].Index == index) {
      address = core->Registers[i].Address;
      break;
    }
    if (!core->Registers[i].Used && slot == DCP_MAX_REGISTERS)
      slot = i;
  }
  if (address == 0) {
    if (slot == DCP_MAX_REGISTERS ||
        DcpiMap(core, DcpSpaceFirmware, physical, size, &address) != DcpOk)
      return;
    core->Registers[slot].Used = true;
    core->Registers[slot].Index = index;
    core->Registers[slot].Address = address;
    core->Registers[slot].Size = size;
  }
  DcpPut64(out, address);
  DcpPut64(out + 8, physical);
  DcpPut64(out + 16, size);
  DcpPut32(out + 24, 0);
}

/* A zero reply refuses the request.  Without memory the core fails instead: how
 * the firmware takes that reply is not known, a restart is. */
static void DoAllocate(DCP_CORE *core, const uint8_t *in, uint8_t *out) {
  uint64_t protocol, mapped;
  DCP_BLOCK *block;

  if (!RoundSizes(DcpGet64(in + 4), &protocol, &mapped))
    return;
  block = DcpiPrivate(core, (size_t)mapped, true, DCP_DEVICE_PAGE);
  if (block == NULL)
    return;
  block->Private = false;
  DcpPut64(out, block->Memory.Physical);
  DcpPut64(out + 8, block->Address);
  DcpPut64(out + 16, protocol);
  DcpPut32(out + 24, DcpiBlockId(core, block));
}

static void DoMapPhysical(DCP_CORE *core, const uint8_t *in, uint8_t *out) {
  uint64_t physical = DcpGet64(in), protocol, mapped;
  DCP_BLOCK *block;

  if (!RoundSizes(DcpGet64(in + 8), &protocol, &mapped) ||
      !RegisterRange(core, physical, mapped))
    return;
  block = DcpiNewBlock(core);
  if (block == NULL)
    return;
  if (DcpiMap(core, DcpSpaceFirmware, physical, mapped, &block->Address) !=
      DcpOk) {
    memset(block, 0, sizeof(*block));
    return;
  }
  block->Firmware = true;
  block->MapSize = mapped;
  DcpPut64(out, block->Address);
  DcpPut64(out + 8, protocol);
  DcpPut32(out + 16, DcpiBlockId(core, block));
}

static void DoMapPiodma(DCP_CORE *core, const uint8_t *in, uint8_t *out) {
  DCP_BLOCK *block = DcpiFirmwareBlock(core, DcpGet64(in));
  uint64_t address;

  DcpPut32(out + 16, 22);
  if (block == NULL || !block->Owned || block->Piodma)
    return;
  address = block->Address; /* the same address in both spaces */
  if (DcpiMap(core, DcpSpacePiodma, block->Memory.Physical, block->MapSize,
              &address) != DcpOk)
    return;
  block->Piodma = true;
  DcpPut64(out + 8, address);
  DcpPut32(out + 16, 0);
}

static void DoUnmapPiodma(DCP_CORE *core, const uint8_t *in) {
  DCP_BLOCK *block = DcpiFirmwareBlock(core, DcpGet64(in));

  if (block == NULL || !block->Piodma)
    return;
  if (core->Ops->Unmap(core->Context, DcpSpacePiodma, block->Address,
                       block->MapSize) != DcpOk) {
    DcpiFail(core, DcpFailMemory);
    return;
  }
  block->Piodma = false;
}

static void DoRelease(DCP_CORE *core, const uint8_t *in, uint8_t *out) {
  DCP_BLOCK *block = DcpiFirmwareBlock(core, DcpGet32(in));

  if (block != NULL && block->Prepared == 0 && DcpiReleaseBlock(core, block))
    DcpPut32(out, 1);
}

/* What the firmware says about a monitor before we asked for it is about the one
 * before. */
static bool OldMonitor(const DCP_CORE *core) {
  return !core->MainDisplay && !core->MonitorAsked;
}

static void DoPropertyEnd(DCP_CORE *core, const DCP_IOMFB_EVENT *event) {
  char key[DCP_PROPERTY_KEY + 1];
  DCP_STATUS status =
      DcpPropertyEnd(&core->Property, event->Input, event->InputSize, key);

  if (core->PropertyOld) {
    if (status == DcpOk) {
      core->OldLists += strcmp(key, "TimingElements") == 0;
      DcpPut32(event->Output, 1);
    }
    return;
  }
  if (status != DcpOk) {
    static const char list[] = "TimingElements";

    /* As below: a list that did not arrive whole is an empty list. */
    if (event->InputSize >= sizeof(list) &&
        memcmp(event->Input, list, sizeof(list)) == 0) {
      core->TimingCount = 0;
      DcpiEmit(core, DcpEventModes, DcpEmpty, 0, 0);
    }
    return;
  }
  if (strcmp(key, "TimingElements") == 0) {
    uint32_t count;

    /* A list that cannot be read is an empty list, not the previous one. */
    if (DcpParseTimings(core->Property.Buffer, core->Property.Length,
                        core->Timings, DCP_MAX_TIMINGS, &count,
                        &core->TimingCounts) != DcpOk)
      count = 0;
    core->TimingCount = count;
    DcpiEmit(core, DcpEventModes, count ? DcpOk : DcpEmpty, count, 0);
  } else if (strcmp(key, "DisplayAttributes") == 0) {
    if (DcpParseAttributes(core->Property.Buffer, core->Property.Length,
                           &core->Attributes) == DcpOk)
      DcpiEmit(core, DcpEventAttributes, DcpOk, 0, 0);
  }
  DcpPut32(event->Output, 1);
}

static void DoHotPlug(DCP_CORE *core, const DCP_IOMFB_EVENT *event) {
  uint32_t connected = DcpGet32(event->Input) != 0;

  /* The object behind the word comes back unchanged unless it is absent. */
  if (event->Input[0x50] == 0)
    memcpy(event->Output, event->Input + 4, event->OutputSize);
  /* During a mode set the firmware reports unplugs that are none. */
  if (core->MainDisplay || DcpiModeSetRunning(core) || OldMonitor(core))
    return;
  if (!connected)
    DcpiFramesOffline(core);
  DcpiEmit(core, DcpEventHotPlug, DcpOk, connected, 0);
}

void DcpiCallback(DCP_CORE *core, const DCP_IOMFB_EVENT *event) {
  const uint8_t *in = event->Input;
  uint8_t *out = event->Output;
  DCP_BLOCK *block;

  if (!event->Known) {
    /* An answer keeps the firmware running; the number goes into the log. */
    core->UnknownCallbacks++;
    core->LastUnknown = event->Id;
    Answer(core, event);
    return;
  }
  if (event->Action == DcpDoMatch207 && !core->Row->Style.Panel) {
    if (event->OutputSize >= 4)
      DcpPut32(out, 1); /* yes, but there is no backlight to announce */
    Answer(core, event);
    return;
  }
  if (ScriptOf(event->Action).Count != 0) {
    /* Bounded: each channel limits its open callbacks. */
    DCP_NEST *nest = &core->Nest[core->NestDepth++];

    nest->Event = *event;
    nest->Index = 0;
    nest->Ready = false;
    NestNext(core);
    return;
  }

  /* Input and output sizes were compared with the table before. */
  switch (event->Action) {
  case DcpDoTrue:
    DcpPut32(out, 1);
    break;
  case DcpDoBandwidth:
    DoBandwidth(core, out);
    break;
  case DcpDoAllocateBandwidth:
    memcpy(out, in, 16);
    DcpPut32(out + 16, 1);
    break;
  case DcpDoTiling:
    DcpPut32(out + 4, 1);
    break;
  case DcpDoReadEdt:
    memcpy(out, in + 0x44, 32); /* defaults unchanged, "not found" */
    break;
  case DcpDoPropertyStart:
    core->PropertyOld = OldMonitor(core);
    DcpPut32(out, DcpPropertyStart(&core->Property, in, event->InputSize) ==
                      DcpOk);
    break;
  case DcpDoPropertyChunk:
    DcpPut32(out, DcpPropertyChunk(&core->Property, in, event->InputSize) ==
                      DcpOk);
    break;
  case DcpDoPropertyEnd:
    DoPropertyEnd(core, event);
    break;
  case DcpDoMapPiodma:
    DoMapPiodma(core, in, out);
    break;
  case DcpDoUnmapPiodma:
    DoUnmapPiodma(core, in);
    break;
  case DcpDoWallClock:
    DcpPut64(out, core->Ops->WallClock(core->Context));
    break;
  case DcpDoFrequency:
    DcpPut64(out, core->Row->ClockHz);
    break;
  case DcpDoMapRegister:
    DoMapRegister(core, in, out);
    break;
  case DcpDoAllocate:
    DoAllocate(core, in, out);
    break;
  case DcpDoMapPhysical:
    DoMapPhysical(core, in, out);
    break;
  case DcpDoPrepare:
    block = DcpiFirmwareBlock(core, DcpGet32(in));
    if (block != NULL && block->Prepared != UINT32_MAX)
      block->Prepared++;
    break;
  case DcpDoComplete:
    block = DcpiFirmwareBlock(core, DcpGet32(in));
    if (block != NULL && block->Prepared != 0)
      block->Prepared--;
    break;
  case DcpDoRelease:
    DoRelease(core, in, out);
    break;
  case DcpDoHotPlug:
    DoHotPlug(core, event);
    break;
  case DcpDoSwapDone:
    DcpiFrameCompleted(core, DcpGet32(in));
    break;
  case DcpDoSwapAborted:
    DcpiFrameAborted(core, DcpGet32(in));
    break;
  default: /* DcpDoZero */
    break;
  }
  if (DcpiAlive(core))
    Answer(core, event);
}

/* ---- incoming messages --------------------------------------------------- */

static void CallDone(DCP_CORE *core, const DCP_IOMFB_EVENT *event) {
  uint8_t owner = core->CallOwner;
  uint8_t ignored[DCP_CALL_OUTPUT];
  uint8_t *output = event->Nested ? ignored : core->Output;

  memset(output, 0, DCP_CALL_OUTPUT);
  if (event->OutputSize > DCP_CALL_OUTPUT ||
      DcpIomfbFinish(&core->Iomfb, event, output,
                     event->OutputSize) != DcpOk) {
    DcpiFail(core, DcpFailIomfb);
    return;
  }
  if (event->Nested) {
    uint32_t i = core->NestDepth;

    /* The answers of two open callbacks may come in any order. */
    while (i > 0 && core->Nest[i - 1u].Event.Level != event->Level)
      i--;
    if (i == 0) {
      DcpiFail(core, DcpFailIomfb);
      return;
    }
    core->Nest[i - 1u].Ready = true;
    while (core->NestDepth != 0 && core->Nest[core->NestDepth - 1u].Ready) {
      core->Nest[core->NestDepth - 1u].Ready = false;
      NestNext(core);
    }
    return;
  }
  core->CallOwner = OWNER_NONE;
  if (owner == OWNER_JOB)
    core->StepDone = true;
  else if (owner == OWNER_FRAME)
    DcpiFrameReply(core);
  else
    DcpiFail(core, DcpFailIomfb);
}

void DcpiIomfbMail(DCP_CORE *core, uint64_t message) {
  DCP_IOMFB_EVENT event;
  DCP_STATUS status = DcpIomfbMessage(&core->Iomfb, message, &event);

  if (status == DcpUnsupported)
    return;
  if (status != DcpOk) {
    DcpiFail(core, DcpFailIomfb);
    return;
  }
  switch (event.Kind) {
  case DcpIomfbCallDone:
    CallDone(core, &event);
    break;
  case DcpIomfbCallback:
    if (event.Known && NeedsPassive(event.Action) && !core->Passive) {
      core->Stash = event;
      core->Stashed = true;
      DcpiHold(core);
      break;
    }
    DcpiCallback(core, &event);
    break;
  default:
    break;
  }
}
