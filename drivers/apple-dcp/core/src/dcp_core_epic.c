/* SPDX-License-Identifier: MIT */
/* EPIC endpoints of the core: services, commands, calls of the firmware. */
#include "dcp_core_internal.h"

#include <string.h>

#define ANNOUNCE_NAME 32u
/* The PHY needs time after a change; 100 ms is what ran on hardware (m1n1). */
#define LINK_SETTLE (100 * MS)
#define ENTRIES_PER_PASS 8u

DCP_ENDPOINT *DcpiRole(DCP_CORE *core, DCP_ROLE role) {
  uint32_t i;

  for (i = 0; i < core->Row->EndpointCount; i++)
    if (core->Endpoints[i].Row != NULL && core->Endpoints[i].Row->Role == role)
      return &core->Endpoints[i];
  return NULL;
}

void DcpiEndpointError(DCP_CORE *core, DCP_ENDPOINT *ep) {
  if (ep->Row->Required) {
    DcpiFail(core, DcpFailEndpoint);
    return;
  }
  ep->Afk.State = DcpAfkFailed;
  ep->HasService = false;
  ep->RxPending = false;
  ep->ApPending = false;
  if (ep->CommandBusy) { /* the job that waits for it goes on */
    ep->CommandBusy = false;
    core->StepStatus = DcpInvalid;
    core->StepDone = true;
  }
  core->Progress = true;
}

bool DcpiEndpointBegin(DCP_CORE *core, DCP_ENDPOINT *ep) {
  if (ep->Row->CommandSize != 0) {
    ep->Tx = DcpiPrivate(core, ep->Row->CommandSize, true, DCP_DEVICE_PAGE);
    if (ep->Tx == NULL)
      return false;
    ep->Rx = DcpiPrivate(core, ep->Row->CommandSize, true, DCP_DEVICE_PAGE);
    if (ep->Rx == NULL)
      return false;
  }
  ep->Begun = true;
  DcpiSend(core, DCP_RTK_EP_MGMT, DcpRtkStartEndpoint(ep->Row->Number));
  DcpiSend(core, ep->Row->Number, DcpAfkBegin(&ep->Afk));
  core->Progress = true;
  return true;
}

void DcpiEndpointMail(DCP_CORE *core, DCP_ENDPOINT *ep, uint64_t message) {
  DCP_AFK_ACTION action;
  uint64_t reply;
  DCP_STATUS status;

  if (ep->Afk.State == DcpAfkFailed)
    return;
  status = DcpAfkMessage(&ep->Afk, message, &action, &reply);
  if (status == DcpUnsupported)
    return;
  if (status != DcpOk) {
    DcpiEndpointError(core, ep);
    return;
  }
  if (action == DcpAfkNeedBuffer) {
    /* Passive here: HandleMail keeps this mail back otherwise. */
    size_t size = ep->Afk.WantedSize;
    DCP_BLOCK *ring = DcpiPrivate(core, size, true, DCP_DEVICE_PAGE);

    ep->Scratch = DcpiPrivate(core,
                              size > ep->Row->CommandSize
                                  ? size
                                  : ep->Row->CommandSize,
                              false, 0);
    if (ring == NULL || ep->Scratch == NULL)
      return;
    if (DcpAfkProvideBuffer(&ep->Afk, ring->Memory.Cpu, size, ring->Address,
                            &reply) != DcpOk) {
      DcpiEndpointError(core, ep);
      return;
    }
    action = DcpAfkSendReply;
  }
  if (action == DcpAfkSendReply)
    DcpiSend(core, ep->Row->Number, reply);
  else if (action == DcpAfkDataAvailable)
    ep->RxPending = true;
  core->Progress = true;
}

/* ---- commands of the host ------------------------------------------------ */

DCP_STATUS DcpiServiceCall(DCP_CORE *core, DCP_ENDPOINT *ep, uint16_t group,
                           uint32_t command, const void *data, uint32_t size,
                           uint32_t total) {
  uint8_t head[DCP_EPIC_HEADER_SIZE], call[DCP_EPIC_COMMAND_SIZE];
  DCP_PART parts[2] = {{head, sizeof(head)}, {call, sizeof(call)}};
  uint32_t all = DCP_EPIC_CALL_SIZE + total;
  uint64_t message;
  DCP_STATUS status;

  if (ep == NULL || !ep->HasService || ep->Tx == NULL || size > total ||
      all > ep->Row->CommandSize)
    return DcpUnsupported;
  if (ep->CommandBusy)
    return DcpBusy;
  memset(ep->Tx->Memory.Cpu, 0, all);
  memset(ep->Rx->Memory.Cpu, 0, all); /* an unwritten reply is no old reply */
  DcpEpicBuildCall(ep->Tx->Memory.Cpu, group, command, total);
  if (size != 0)
    memcpy(ep->Tx->Memory.Cpu + DCP_EPIC_CALL_SIZE, data, size);
  DcpEpicBuildHeader(head, ep->Sequence, DCP_EPIC_CAT_COMMAND,
                     DCP_EPIC_SUB_STD_SERVICE, ep->CommandTag, sizeof(call));
  DcpEpicBuildCommand(call, ep->Rx->Address, all, ep->Tx->Address, all);
  status = DcpRingSend(&ep->Afk.Tx, ep->Channel, DCP_EPIC_TYPE_COMMAND, parts,
                       2, &message);
  if (status == DcpFull)
    return DcpBusy;
  if (status != DcpOk)
    return status;
  ep->Sequence++;
  ep->CommandBusy = true;
  ep->Group = group;
  ep->Command = command;
  ep->CommandSize = all;
  DcpiSend(core, ep->Row->Number, message);
  return DcpOk;
}

static void CommandReply(DCP_CORE *core, DCP_ENDPOINT *ep, const DCP_EPIC *epic) {
  uint32_t code;
  bool parsed = DcpEpicParseCommandReply(epic->Payload, epic->PayloadSize,
                                         &code);

  ep->CommandBusy = false;
  ep->CommandTag++;
  if (!parsed) {
    DcpiFail(core, DcpFailService);
    return;
  }
  core->StepStatus = DcpOk;
  if (code != 0) { /* refused; Rx was not written */
    core->StepStatus = DcpInvalid;
    core->StepDone = true;
    return;
  }
  /* The firmware can still write to Rx: work on a copy. */
  DCP_BARRIER();
  memcpy(ep->Scratch->Memory.Cpu, ep->Rx->Memory.Cpu, ep->CommandSize);
  if (DcpEpicParseCallReply(ep->Scratch->Memory.Cpu, ep->CommandSize,
                            ep->Group, ep->Command, &core->Reply,
                            &core->ReplySize) != DcpOk) {
    DcpiFail(core, DcpFailService);
    return;
  }
  core->StepDone = true;
}

/* ---- calls of the firmware ----------------------------------------------- */

static void ApCall(DCP_CORE *core, DCP_ENDPOINT *ep, uint32_t channel,
                   const DCP_EPIC *epic) {
  uint8_t *reply = ep->ApReply + DCP_EPIC_AP_CALL_SIZE;
  const uint8_t *data;
  uint32_t call, size, room;
  AXD_PHY_OP op;
  DCP_STATUS link = DcpOk;

  if (DcpEpicParseApCall(epic->Payload, epic->PayloadSize, &call, &data,
                         &size) != DcpOk ||
      epic->PayloadSize > sizeof(ep->ApReply)) {
    DcpiEndpointError(core, ep); /* the caller waits for an answer we cannot give */
    return;
  }
  room = epic->PayloadSize - DCP_EPIC_AP_CALL_SIZE;
  memset(ep->ApReply, 0, sizeof(ep->ApReply));
  memcpy(ep->ApReply, epic->Payload, DCP_EPIC_AP_CALL_SIZE);
  op.Kind = AxdPhyOpNone;
  if (AxdDptxHandleApCall(&core->Port, call, data, size, reply, size, &op) ==
      AxdDptxBadRequest) {
    memset(reply, 0, room);
    link = DcpInvalid;
  }
  if (link == DcpOk && op.Kind != AxdPhyOpNone)
    link = core->Ops->Link(core->Context, &op, ++core->LinkId);
  if (link != DcpOk && link != DcpBusy && size >= 4)
    DcpPut32(reply, 1);
  ep->ApPending = true;
  ep->ApWaitsLink = link == DcpBusy;
  ep->ApLinkId = core->LinkId;
  ep->ApChannel = channel;
  ep->ApTag = epic->Tag;
  ep->ApSize = epic->PayloadSize;
  ep->ApDue = DcpiNow(core);
  if (call == AxdDptxDidChangeLinkConfig)
    ep->ApDue += LINK_SETTLE;
}

void DcpCoreLinkDone(DCP_CORE *core, uint32_t id, DCP_STATUS status) {
  DCP_ENDPOINT *ep = DcpiRole(core, DcpRoleLink);

  if (ep == NULL || !ep->ApWaitsLink || ep->ApLinkId != id)
    return; /* late answer, for example from before a reset */
  ep->ApWaitsLink = false;
  if (status != DcpOk && ep->ApSize >= DCP_EPIC_AP_CALL_SIZE + 4u)
    DcpPut32(ep->ApReply + DCP_EPIC_AP_CALL_SIZE, 1);
}

static void ApFlush(DCP_CORE *core, DCP_ENDPOINT *ep) {
  uint8_t head[DCP_EPIC_HEADER_SIZE];
  DCP_PART parts[2] = {{head, sizeof(head)}, {ep->ApReply, ep->ApSize}};
  uint64_t message;
  DCP_STATUS status;

  if (!ep->ApPending || ep->ApWaitsLink || DcpiNow(core) < ep->ApDue)
    return;
  DcpEpicBuildHeader(head, ep->Sequence, DCP_EPIC_CAT_REPLY,
                     DCP_EPIC_SUB_STD_SERVICE, ep->ApTag, ep->ApSize);
  status = DcpRingSend(&ep->Afk.Tx, ep->ApChannel, DCP_EPIC_TYPE_NOTIFY_ACK,
                       parts, 2, &message);
  if (status == DcpFull)
    return; /* NextDeadline brings us back */
  if (status != DcpOk) {
    DcpiEndpointError(core, ep);
    return;
  }
  ep->Sequence++;
  ep->ApPending = false;
  DcpiSend(core, ep->Row->Number, message);
  core->Progress = true;
}

/* ---- incoming entries ---------------------------------------------------- */

static void Announce(DCP_ENDPOINT *ep, uint32_t channel, const DCP_EPIC *epic) {
  DCP_SERVICE_INFO info;

  if (ep->Row->Name == NULL || ep->HasService ||
      epic->PayloadSize < ANNOUNCE_NAME)
    return;
  if (DcpParseService(epic->Payload + ANNOUNCE_NAME,
                      epic->PayloadSize - ANNOUNCE_NAME, &info) != DcpOk) {
    memset(&info, 0, sizeof(info));
    memcpy(info.Name, epic->Payload, ANNOUNCE_NAME);
  }
  if (strcmp(info.Name, ep->Row->Name) != 0 || info.Unit != ep->Row->Unit)
    return;
  ep->HasService = true;
  ep->Channel = channel;
}

static void Entry(DCP_CORE *core, DCP_ENDPOINT *ep, const DCP_RING_ENTRY *entry,
                  const uint8_t *data) {
  DCP_EPIC epic;

  if (DcpEpicParse(data, entry->Size, &epic) != DcpOk) {
    DcpiEndpointError(core, ep);
    return;
  }
  if (epic.Category == DCP_EPIC_CAT_REPORT &&
      epic.SubType == DCP_EPIC_SUB_ANNOUNCE) {
    Announce(ep, entry->Channel, &epic);
  } else if (epic.Category == DCP_EPIC_CAT_REPORT &&
             epic.SubType == DCP_EPIC_SUB_TEARDOWN) {
    /* A reply that is still due arrives after this; only new commands stop. */
    if (ep->HasService && entry->Channel == ep->Channel)
      ep->HasService = false;
  } else if (entry->Type == DCP_EPIC_TYPE_REPLY &&
             epic.Category == DCP_EPIC_CAT_REPLY) {
    if (ep->CommandBusy && entry->Channel == ep->Channel &&
        epic.Tag == ep->CommandTag)
      CommandReply(core, ep, &epic);
  } else if (entry->Type == DCP_EPIC_TYPE_NOTIFY &&
             epic.Category == DCP_EPIC_CAT_NOTIFY &&
             epic.SubType == DCP_EPIC_SUB_STD_SERVICE &&
             ep->Row->Role == DcpRoleLink) {
    ApCall(core, ep, entry->Channel, &epic);
  }
}

void DcpiEndpointRun(DCP_CORE *core, DCP_ENDPOINT *ep) {
  uint32_t i;

  ApFlush(core, ep);
  if (!ep->RxPending || ep->ApPending || !DcpiAlive(core))
    return;
  if (ep->Row->Role == DcpRoleLink && !core->Passive) {
    core->NeedPassive = true;
    return;
  }
  /* One answer at a time: an entry behind an open call waits for it. */
  for (i = 0; i < ENTRIES_PER_PASS && !ep->ApPending; i++) {
    DCP_RING_ENTRY entry;
    DCP_STATUS status =
        DcpRingReceive(&ep->Afk.Rx, &entry, ep->Scratch->Memory.Cpu,
                       ep->Scratch->Memory.Size);

    if (status == DcpEmpty) {
      ep->RxPending = false;
      return;
    }
    if (status != DcpOk) {
      DcpiEndpointError(core, ep);
      return;
    }
    core->Progress = true;
    Entry(core, ep, &entry, ep->Scratch->Memory.Cpu);
    /* The job reads its answer from Scratch before the next entry. */
    if (!DcpiAlive(core) || !ep->RxPending || core->StepDone)
      return;
  }
  core->Progress = true;
}
