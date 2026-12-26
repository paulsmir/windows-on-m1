/* SPDX-License-Identifier: MIT */
#include "dcp_rtkit.h"

#define TYPE_SHIFT 52u
#define TYPE_MASK 0xffu

#define MGMT_HELLO 1u
#define MGMT_HELLO_ACK 2u
#define MGMT_START_EP 5u
#define MGMT_IOP_POWER 6u
#define MGMT_IOP_POWER_ACK 7u
#define MGMT_ENDPOINTS 8u
#define MGMT_AP_POWER 0xbu

#define ENDPOINTS_DONE (1ull << 51)
#define ENDPOINTS_MORE 1ull

#define BUFFER_REQUEST 1u
#define BUFFER_PAGES_SHIFT 44u
#define BUFFER_PAGES_MASK 0xffu
#define BUFFER_ADDRESS_MASK 0x3ffffffffffull

static uint64_t Type(unsigned type) { return (uint64_t)type << TYPE_SHIFT; }

static unsigned TypeOf(uint64_t message) {
  return (unsigned)(message >> TYPE_SHIFT) & TYPE_MASK;
}

void DcpRtkInit(DCP_RTK *rtk, uint16_t minVersion, uint16_t maxVersion) {
  static const DCP_RTK zero = {0};

  *rtk = zero;
  rtk->HostMinVersion = minVersion;
  rtk->HostMaxVersion = maxVersion;
}

static DCP_STATUS Fail(DCP_RTK *rtk, DCP_STATUS status) {
  rtk->State = DcpRtkFailed;
  return status;
}

DCP_STATUS DcpRtkMgmtMessage(DCP_RTK *rtk, uint64_t message, bool *hasReply,
                             uint64_t *reply) {
  uint16_t low = (uint16_t)message;

  *hasReply = false;
  *reply = 0;
  if (rtk->State == DcpRtkFailed)
    return DcpInvalid;

  switch (TypeOf(message)) {
  case MGMT_HELLO: {
    uint16_t high = (uint16_t)(message >> 16);

    if (rtk->State != DcpRtkWaitHello || low > high)
      return Fail(rtk, DcpInvalid);
    if (low > rtk->HostMaxVersion || high < rtk->HostMinVersion)
      return Fail(rtk, DcpUnsupported);
    rtk->Version = high < rtk->HostMaxVersion ? high : rtk->HostMaxVersion;
    rtk->State = DcpRtkWaitEndpoints;
    *reply = Type(MGMT_HELLO_ACK) | rtk->Version |
             ((uint64_t)rtk->Version << 16);
    *hasReply = true;
    return DcpOk;
  }
  case MGMT_ENDPOINTS: {
    unsigned base = (unsigned)(message >> 32) & 7u;
    bool done = (message & ENDPOINTS_DONE) != 0;

    if (rtk->State != DcpRtkWaitEndpoints)
      return Fail(rtk, DcpInvalid);
    rtk->EndpointMap[base] |= (uint32_t)message;
    *reply = Type(MGMT_ENDPOINTS) | ((uint64_t)base << 32) |
             (done ? ENDPOINTS_DONE : ENDPOINTS_MORE);
    *hasReply = true;
    if (done)
      rtk->State = DcpRtkReady;
    return DcpOk;
  }
  case MGMT_IOP_POWER_ACK:
    rtk->IopPower = low;
    rtk->IopPowerSeen = true;
    return DcpOk;
  case MGMT_AP_POWER:
    rtk->ApPower = low;
    rtk->ApPowerSeen = true;
    return DcpOk;
  default:
    /* New firmware may add messages.  Report, but keep the state. */
    return DcpUnsupported;
  }
}

bool DcpRtkHasEndpoint(const DCP_RTK *rtk, uint8_t endpoint) {
  return (rtk->EndpointMap[endpoint >> 5] >> (endpoint & 31u)) & 1u;
}

uint64_t DcpRtkStartEndpoint(uint8_t endpoint) {
  return Type(MGMT_START_EP) | ((uint64_t)endpoint << 32) | 2u;
}

uint64_t DcpRtkSetIopPower(uint16_t state) {
  return Type(MGMT_IOP_POWER) | state;
}

uint64_t DcpRtkSetApPower(uint16_t state) {
  return Type(MGMT_AP_POWER) | state;
}

bool DcpRtkParseBufferRequest(uint64_t message, DCP_RTK_BUFFER *request) {
  size_t pages = (size_t)(message >> BUFFER_PAGES_SHIFT) & BUFFER_PAGES_MASK;

  if (TypeOf(message) != BUFFER_REQUEST || pages == 0)
    return false;
  request->Size = pages << 12;
  request->Address = message & BUFFER_ADDRESS_MASK;
  return true;
}

bool DcpRtkBufferReply(const DCP_RTK_BUFFER *request, uint64_t address,
                       uint64_t *reply) {
  uint64_t pages = request->Size >> 12;

  if (request->Address != 0 || pages == 0 || pages > BUFFER_PAGES_MASK ||
      (request->Size & 0xfffu) || address == 0 ||
      (address & ~BUFFER_ADDRESS_MASK))
    return false;
  *reply = Type(BUFFER_REQUEST) | (pages << BUFFER_PAGES_SHIFT) | address;
  return true;
}
