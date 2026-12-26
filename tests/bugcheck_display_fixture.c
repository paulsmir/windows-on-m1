/* apple_agx_bugcheck_display.c against the m1n1 broker: the panel goes back to
 * the boot framebuffer from every state a stop error can meet. */
#undef NDEBUG
#include "apple_agx_bugcheck_display.h"
#include "hv_agx_scanout_broker.h"
#include <assert.h>
#include <string.h>

static struct hv_agx_scanout_broker broker;
static struct hv_agx_scanout_request request;
static unsigned pauses, in_flight; /* pauses until the running present latches */
static uint64_t in_flight_sequence;
static int dead;

/* The broker takes the width as log2 of the bytes. */
static APPLE_AGX_SCANOUT_BOOL r32(void *c, unsigned o, unsigned *v) {
  uint64_t x = 0; (void)c;
  assert(o >= 0x400u);
  if (!hv_agx_scanout_broker_mmio(&broker, o - 0x400u, &x, false, 2)) return 0;
  *v = (unsigned)x; return 1;
}
static APPLE_AGX_SCANOUT_BOOL r64(void *c, unsigned o, unsigned long long *v) {
  uint64_t x = 0; (void)c;
  if (!hv_agx_scanout_broker_mmio(&broker, o - 0x400u, &x, false, 3)) return 0;
  *v = x; return 1;
}
static APPLE_AGX_SCANOUT_BOOL w32(void *c, unsigned o, unsigned v) {
  uint64_t x = v; (void)c;
  return hv_agx_scanout_broker_mmio(&broker, o - 0x400u, &x, true, 2);
}
static APPLE_AGX_SCANOUT_BOOL w64(void *c, unsigned o, unsigned long long v) {
  uint64_t x = v; (void)c;
  return hv_agx_scanout_broker_mmio(&broker, o - 0x400u, &x, true, 3);
}
static unsigned long long now(void *c) { (void)c; return 77ULL; } /* a stopped clock */

/* One pause = one hypervisor step: display.c refuses to quiesce while a swap is
 * in flight, and the service completes one command. */
static APPLE_AGX_SCANOUT_BOOL step(void *c) {
  (void)c; ++pauses;
  if (dead) return 1;
  if (in_flight && --in_flight == 0u) {
    if (broker.state == HV_AGX_SCANOUT_PENDING)
      assert(hv_agx_scanout_broker_complete_present(&broker, in_flight_sequence,
                                                    HV_AGX_SCANOUT_RESULT_OK, 9u));
    assert(hv_agx_scanout_broker_mark_latched(&broker, in_flight_sequence));
  }
  if (hv_agx_scanout_broker_take_pending(&broker, &request) &&
      request.Command == HV_AGX_SCANOUT_CMD_RELEASE)
    assert(hv_agx_scanout_broker_complete_release(
        &broker, request.Sequence,
        in_flight ? HV_AGX_SCANOUT_RESULT_NOT_QUIESCED : HV_AGX_SCANOUT_RESULT_OK,
        !in_flight));
  return 1;
}

static APPLE_AGX_SCANOUT_CLIENT client(void) {
  APPLE_AGX_SCANOUT_CLIENT c;
  APPLE_AGX_SCANOUT_IO io = {0, now, r32, r64, w32, w64, step};
  memset(&c, 0, sizeof(c));
  c.Io = io; c.NextSequence = 1u; c.MaxPolls = 100u; c.Qualified = 1;
  return c;
}
static void command(uint64_t sequence, unsigned value) {
  assert(w64(0, 0x400u + APPLE_AGX_SCANOUT_REG_REQUEST_SEQUENCE, sequence));
  assert(w32(0, 0x400u + APPLE_AGX_SCANOUT_REG_COMMAND, value));
}
static void ready(void) {
  hv_agx_scanout_broker_init_v2(&broker, true);
  pauses = in_flight = 0u; dead = 0;
  assert(w64(0, 0x400u + APPLE_AGX_SCANOUT_REG_POOL_IPA, 0x900000000ULL));
  assert(w64(0, 0x400u + APPLE_AGX_SCANOUT_REG_POOL_SIZE, broker.pool_size));
  command(40u, HV_AGX_SCANOUT_CMD_REGISTER_POOL);
  assert(broker.state == HV_AGX_SCANOUT_PENDING);
  assert(hv_agx_scanout_broker_take_pending(&broker, &request));
  assert(hv_agx_scanout_broker_complete_register(&broker, 40u, HV_AGX_SCANOUT_RESULT_OK,
                                                 0x900000000ULL, 0x10000000ULL));
  assert(broker.state == HV_AGX_SCANOUT_READY);
}
static void present(uint64_t sequence) { /* as another CPU left it */
  broker.staging_surface_offset = 0u;
  broker.staging_surface_size = HV_AGX_SCANOUT_J313_SURFACE_SIZE;
  broker.staging_width = HV_AGX_SCANOUT_J313_WIDTH;
  broker.staging_height = HV_AGX_SCANOUT_J313_HEIGHT;
  broker.staging_stride = HV_AGX_SCANOUT_J313_STRIDE;
  broker.staging_format = HV_AGX_SCANOUT_FORMAT_BGRA8888;
  command(sequence, HV_AGX_SCANOUT_CMD_PRESENT);
  assert(broker.state == HV_AGX_SCANOUT_PENDING);
  assert(hv_agx_scanout_broker_take_pending(&broker, &request));
  in_flight_sequence = sequence;
}

static void takeover(void) {
  APPLE_AGX_SCANOUT_CLIENT c;
  /* Registered, no picture yet; the copy's number (1) is behind the broker's (40). */
  ready(); c = client();
  assert(AppleAgxBugcheckTakeOver(&c, 1000u) == AppleAgxScanoutOk);
  assert(broker.state == HV_AGX_SCANOUT_UNREGISTERED);
  /* Again: nothing left to release, no command. */
  { uint64_t accepted = broker.accepted_requests; c = client(); pauses = 0u;
    assert(AppleAgxBugcheckTakeOver(&c, 1000u) == AppleAgxScanoutOk);
    assert(broker.accepted_requests == accepted && pauses == 0u); }
  /* A present still pending. */
  ready(); present(41u); in_flight = 20u; c = client();
  assert(AppleAgxBugcheckTakeOver(&c, 1000u) == AppleAgxScanoutOk);
  assert(broker.state == HV_AGX_SCANOUT_UNREGISTERED && pauses >= 20u && pauses < 60u);
  /* A present applied, not latched: the first RELEASE is refused. */
  ready(); present(41u); in_flight = 20u;
  assert(hv_agx_scanout_broker_complete_present(&broker, 41u, HV_AGX_SCANOUT_RESULT_OK, 9u));
  assert(broker.state == HV_AGX_SCANOUT_ACTIVE); c = client();
  assert(AppleAgxBugcheckTakeOver(&c, 1000u) == AppleAgxScanoutOk);
  assert(broker.state == HV_AGX_SCANOUT_UNREGISTERED && pauses < 60u);
  /* A hypervisor that no longer answers: bounded, before and after RELEASE. */
  ready(); present(41u); dead = 1; c = client();
  assert(AppleAgxBugcheckTakeOver(&c, 500u) == AppleAgxScanoutPollLimit && pauses == 500u);
  ready(); dead = 1; c = client();
  assert(AppleAgxBugcheckTakeOver(&c, 500u) != AppleAgxScanoutOk && pauses <= 500u);
  c = client(); c.Qualified = 0;
  assert(AppleAgxBugcheckTakeOver(&c, 500u) == AppleAgxScanoutInvalidArgument);
}

static void write_block(void) {
  enum { W = 8, H = 4, PITCH = 40 };
  _Alignas(4) unsigned char pixels[PITCH * H + 4], expect[sizeof(pixels)];
  unsigned char source[64];
  APPLE_AGX_BUGCHECK_SURFACE s = {pixels, W, H, PITCH};
  unsigned i;
  for (i = 0u; i < sizeof(source); ++i) source[i] = (unsigned char)(i + 1u);
  memset(pixels, 0xee, sizeof(pixels)); memcpy(expect, pixels, sizeof(pixels));
  /* 32 bits, 3x4 at (6,2): clipped to 2x2; the pitch gap and the tail stay. */
  AppleAgxBugcheckWrite(&s, source, 3u, 4u, 16u, 6u, 2u);
  for (i = 0u; i < 2u; ++i) {
    unsigned char row[8] = {source[i * 16], source[i * 16 + 1], source[i * 16 + 2], 0xff,
                            source[i * 16 + 4], source[i * 16 + 5], source[i * 16 + 6], 0xff};
    memcpy(expect + (2u + i) * PITCH + 24u, row, 8u);
  }
  assert(!memcmp(pixels, expect, sizeof(pixels)));
  /* 24 bits, two pixels, rows of eight bytes. */
  memset(pixels, 0, sizeof(pixels));
  AppleAgxBugcheckWrite(&s, source, 2u, 1u, 7u, 0u, 0u);
  assert(pixels[0] == 1 && pixels[2] == 3 && pixels[3] == 0xff && pixels[4] == 4 && pixels[6] == 6);
  /* Outside, and a row too short for its pixels: nothing. */
  memset(pixels, 0xee, sizeof(pixels)); memset(expect, 0xee, sizeof(expect));
  AppleAgxBugcheckWrite(&s, source, 1u, 1u, 4u, W, 0u);
  AppleAgxBugcheckWrite(&s, source, 1u, 1u, 4u, 0u, ~0u);
  AppleAgxBugcheckWrite(&s, source, 4u, 1u, 11u, 0u, 0u);
  assert(!memcmp(pixels, expect, sizeof(pixels)));
}

int main(void) { takeover(); write_block(); return 0; }
