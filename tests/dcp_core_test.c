/* SPDX-License-Identifier: MIT */
/* Host tests of drivers/apple-dcp/core.  Driven by tests/test_dcp_core.py. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dcp_afk.h"
#include "dcp_edid.h"
#include "dcp_iomfb.h"
#include "dcp_modes.h"
#include "dcp_rtkit.h"

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                  \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static uint32_t Seed = 0x2545f491u;

static uint32_t Random(uint32_t below) {
  Seed ^= Seed << 13;
  Seed ^= Seed >> 17;
  Seed ^= Seed << 5;
  return Seed % below;
}

/* ---- RTKit --------------------------------------------------------------- */

static uint64_t Hello(uint32_t low, uint32_t high) {
  return 1ull << 52 | (uint64_t)high << 16 | low;
}

static void TestRtkit(void) {
  DCP_RTK rtk;
  DCP_RTK_BUFFER buffer;
  bool has;
  uint64_t reply;

  DcpRtkInit(&rtk, 11, 12);
  CHECK(DcpRtkMgmtMessage(&rtk, Hello(11, 13), &has, &reply) == DcpOk);
  CHECK(has && reply == (2ull << 52 | 12u << 16 | 12u) && rtk.Version == 12);
  CHECK(DcpRtkMgmtMessage(&rtk, 8ull << 52 | 0x11fu, &has, &reply) == DcpOk);
  CHECK(has && reply == (8ull << 52 | 1) && rtk.State == DcpRtkWaitEndpoints);
  CHECK(DcpRtkMgmtMessage(&rtk, 8ull << 52 | 1ull << 51 | 1ull << 32 | 1u << 23,
                          &has, &reply) == DcpOk);
  CHECK(has && reply == (8ull << 52 | 1ull << 51 | 1ull << 32));
  CHECK(rtk.State == DcpRtkReady);
  CHECK(DcpRtkHasEndpoint(&rtk, 0x37) && DcpRtkHasEndpoint(&rtk, 8));
  CHECK(!DcpRtkHasEndpoint(&rtk, 0x36) && !DcpRtkHasEndpoint(&rtk, 0xff));
  CHECK(DcpRtkStartEndpoint(0x37) == (5ull << 52 | 0x37ull << 32 | 2));
  CHECK(!rtk.IopPowerSeen);
  CHECK(DcpRtkMgmtMessage(&rtk, 7ull << 52 | 0x20, &has, &reply) == DcpOk);
  CHECK(!has && rtk.IopPowerSeen && rtk.IopPower == 0x20);
  CHECK(DcpRtkMgmtMessage(&rtk, 0xeeull << 52, &has, &reply) == DcpUnsupported);
  CHECK(rtk.State == DcpRtkReady);
  /* A second hello means the firmware restarted under us. */
  CHECK(DcpRtkMgmtMessage(&rtk, Hello(11, 12), &has, &reply) == DcpInvalid);
  CHECK(rtk.State == DcpRtkFailed);

  DcpRtkInit(&rtk, 11, 12);
  CHECK(DcpRtkMgmtMessage(&rtk, Hello(13, 14), &has, &reply) == DcpUnsupported);
  DcpRtkInit(&rtk, 11, 12);
  CHECK(DcpRtkMgmtMessage(&rtk, Hello(9, 10), &has, &reply) == DcpUnsupported);
  DcpRtkInit(&rtk, 11, 12);
  CHECK(DcpRtkMgmtMessage(&rtk, 8ull << 52, &has, &reply) == DcpInvalid);

  CHECK(DcpRtkParseBufferRequest(1ull << 52 | 3ull << 44, &buffer));
  CHECK(buffer.Size == 0x3000 && buffer.Address == 0);
  CHECK(!DcpRtkBufferReply(&buffer, 0, &reply));
  CHECK(!DcpRtkBufferReply(&buffer, 1ull << 42, &reply));
  CHECK(DcpRtkBufferReply(&buffer, 0x1234000, &reply));
  CHECK(reply == (1ull << 52 | 3ull << 44 | 0x1234000));
  CHECK(DcpRtkParseBufferRequest(1ull << 52 | 1ull << 44 | 0x8000, &buffer));
  /* The firmware chose the buffer: no answer is due. */
  CHECK(buffer.Address == 0x8000 && !DcpRtkBufferReply(&buffer, 0x8000, &reply));
  CHECK(!DcpRtkParseBufferRequest(1ull << 52, &buffer));
}

/* ---- AFK ----------------------------------------------------------------- */

#define RING_BYTES 1024u
#define SHARED_BYTES (2u * (RING_BYTES + DCP_AFK_RING_HEADER))

static uint64_t RingMessage(unsigned type, uint32_t base, uint32_t size,
                            unsigned tag) {
  return (uint64_t)type << 48 | (uint64_t)(base / 64) << 32 |
         (uint64_t)(size / 64) << 16 | tag;
}

static void StartAfk(DCP_AFK *afk, uint8_t *memory) {
  const uint32_t whole = RING_BYTES + DCP_AFK_RING_HEADER;
  DCP_AFK_ACTION action;
  uint64_t reply;

  memset(memory, 0, SHARED_BYTES);
  CHECK(DcpAfkBegin(afk) == 0x80ull << 48);
  CHECK(DcpAfkMessage(afk, 0xa0ull << 48, &action, &reply) == DcpOk);
  CHECK(action == DcpAfkNone);
  CHECK(DcpAfkMessage(afk, 0x89ull << 48 | (SHARED_BYTES / 64) << 16 | 7,
                      &action, &reply) == DcpOk);
  CHECK(action == DcpAfkNeedBuffer && afk->WantedSize == SHARED_BYTES);
  CHECK(DcpAfkProvideBuffer(afk, memory, SHARED_BYTES - 1, 0x40000, &reply) ==
        DcpTooSmall);
  CHECK(DcpAfkProvideBuffer(afk, memory, SHARED_BYTES, 0x40000, &reply) ==
        DcpOk);
  CHECK(reply == (0xa1ull << 48 | 0x40000));
  DcpPut32(memory, RING_BYTES);
  DcpPut32(memory + whole, RING_BYTES);
  CHECK(DcpAfkMessage(afk, RingMessage(0x8a, 0, whole, 7), &action, &reply) ==
        DcpOk);
  CHECK(action == DcpAfkNone);
  CHECK(DcpAfkMessage(afk, RingMessage(0x8b, whole, whole, 7), &action,
                      &reply) == DcpOk);
  CHECK(action == DcpAfkSendReply && reply == 0xa3ull << 48);
  CHECK(DcpAfkMessage(afk, 0x86ull << 48, &action, &reply) == DcpOk);
  CHECK(action == DcpAfkNowStarted && afk->State == DcpAfkStarted);
}

static void TestAfkNegotiation(void) {
  static uint32_t words[SHARED_BYTES / 4];
  uint8_t *memory = (uint8_t *)words;
  const uint32_t whole = RING_BYTES + DCP_AFK_RING_HEADER;
  const uint64_t bad[] = {
      RingMessage(0x8a, 0, whole, 8),                  /* wrong tag */
      RingMessage(0x8a, SHARED_BYTES, whole, 7),       /* past the end */
      RingMessage(0x8a, whole + 64, whole, 7),         /* over the end */
      RingMessage(0x8a, 0, DCP_AFK_RING_HEADER, 7),    /* no data */
      RingMessage(0x8a, 0, whole - 64, 7),             /* header disagrees */
      RingMessage(0x8a, 0xffffu * 64, 0xffffu * 64, 7),
  };
  DCP_AFK afk;
  DCP_AFK_ACTION action;
  uint64_t reply;
  size_t i;

  StartAfk(&afk, memory);
  CHECK(DcpAfkMessage(&afk, 0x85ull << 48, &action, &reply) == DcpOk);
  CHECK(action == DcpAfkDataAvailable);
  CHECK(DcpAfkMessage(&afk, 0xc1ull << 48, &action, &reply) == DcpOk);
  CHECK(action == DcpAfkNowStopped);

  for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    memset(memory, 0, SHARED_BYTES);
    DcpPut32(memory, RING_BYTES);
    DcpAfkBegin(&afk);
    CHECK(DcpAfkMessage(&afk, 0x89ull << 48 | (SHARED_BYTES / 64) << 16 | 7,
                        &action, &reply) == DcpOk);
    CHECK(DcpAfkProvideBuffer(&afk, memory, SHARED_BYTES, 0x40000, &reply) ==
          DcpOk);
    CHECK(DcpAfkMessage(&afk, bad[i], &action, &reply) == DcpInvalid);
    CHECK(afk.State == DcpAfkFailed && !afk.Tx.Ready);
  }
  /* Data before the rings exist. */
  DcpAfkBegin(&afk);
  CHECK(DcpAfkMessage(&afk, 0x85ull << 48, &action, &reply) == DcpInvalid);
}

/* Random traffic through one ring, compared with a simple queue. */
static void TestRingTraffic(void) {
  static uint32_t words[SHARED_BYTES / 4];
  static struct {
    uint32_t Size, Channel;
    uint8_t First;
  } queue[64];
  uint8_t data[RING_BYTES], out[RING_BYTES];
  unsigned head = 0, tail = 0, wraps = 0, full = 0, i;
  DCP_AFK afk;

  StartAfk(&afk, (uint8_t *)words);
  for (i = 0; i < 200000; i++) {
    DCP_RING_ENTRY entry;
    uint64_t message;

    if (Random(2)) {
      uint32_t size = Random(5) ? Random(120) : Random(RING_BYTES);
      uint32_t split = size ? Random(size) : 0;
      uint32_t before = DcpGet32(afk.Tx.Header + 128);
      DCP_PART parts[2];
      DCP_STATUS status;
      uint32_t j;

      for (j = 0; j < size; j++)
        data[j] = (uint8_t)(i + j);
      parts[0].Data = data;
      parts[0].Size = split;
      parts[1].Data = data + split;
      parts[1].Size = size - split;
      status = DcpRingSend(&afk.Tx, i, 3, parts, 2, &message);
      if (status == DcpFull) {
        full++;
        CHECK(head != tail || size + 16 > RING_BYTES / 2 - 64);
        continue;
      }
      if (status == DcpTooSmall) {
        CHECK(size + 16 > RING_BYTES - 64);
        continue;
      }
      CHECK(status == DcpOk && message >> 48 == 0xa2);
      CHECK((uint32_t)message == DcpGet32(afk.Tx.Header + 128));
      wraps += (uint32_t)message < before;
      queue[head % 64].Size = size;
      queue[head % 64].Channel = i;
      queue[head % 64].First = (uint8_t)i;
      head++;
      CHECK(head - tail < 64);
    } else {
      DCP_STATUS status = DcpRingReceive(&afk.Tx, &entry, out, sizeof(out));

      if (head == tail) {
        CHECK(status == DcpEmpty);
        continue;
      }
      CHECK(status == DcpOk && entry.Type == 3);
      CHECK(entry.Size == queue[tail % 64].Size);
      CHECK(entry.Channel == queue[tail % 64].Channel);
      if (entry.Size) {
        uint32_t j;

        for (j = 0; j < entry.Size; j++)
          CHECK(out[j] == (uint8_t)(queue[tail % 64].First + j));
      }
      tail++;
    }
  }
  CHECK(wraps > 1000 && full > 1000);
}

static void TestRingHostile(void) {
  static uint32_t words[SHARED_BYTES / 4];
  uint8_t out[RING_BYTES], data[100] = {0};
  DCP_PART part = {data, sizeof(data)};
  DCP_RING_ENTRY entry;
  DCP_AFK afk;
  uint64_t message;
  unsigned i;

  StartAfk(&afk, (uint8_t *)words);
  CHECK(DcpRingSend(&afk.Tx, 1, 3, &part, 1, &message) == DcpOk);
  /* Too small a buffer keeps the entry. */
  CHECK(DcpRingReceive(&afk.Tx, &entry, out, 99) == DcpTooSmall);
  CHECK(entry.Size == 100);
  CHECK(DcpRingReceive(&afk.Tx, &entry, out, 100) == DcpOk);
  CHECK(DcpRingReceive(&afk.Tx, &entry, out, 100) == DcpEmpty);

  /* Random garbage in the indexes and entry headers must stay inside. */
  for (i = 0; i < 200000; i++) {
    static const uint32_t odd[] = {0, 64, 960, 1008, 1024, 63, 0xffffffc0u,
                                   0xffffffffu, 0x7fffffffu, 128, 944};
    uint32_t at = Random(RING_BYTES / 64) * 64;

    DcpPut32(afk.Tx.Header + 64, Random(3) ? at : odd[Random(11)]);
    DcpPut32(afk.Tx.Header + 128, Random(3) ? Random(16) * 64 : odd[Random(11)]);
    DcpPut32(afk.Tx.Data + at, Random(9) ? 0x494f5020u : Random(100));
    DcpPut32(afk.Tx.Data + at + 4, Random(2) ? Random(1100) : odd[Random(11)]);
    DcpPut32(afk.Tx.Header, odd[Random(11)]); /* size word is not read again */
    (void)DcpRingReceive(&afk.Tx, &entry, out, sizeof(out));
    (void)DcpRingSend(&afk.Tx, 1, 3, &part, 1, &message);
  }
}

static void TestEpic(void) {
  uint8_t raw[256], command[DCP_EPIC_COMMAND_SIZE], edid[48 + 8 + 128];
  const uint8_t *data;
  uint32_t code, size;
  size_t edidSize;
  DCP_EPIC epic;

  DcpEpicBuildHeader(raw, 0x1234, DCP_EPIC_CAT_REPLY, DCP_EPIC_SUB_STD_SERVICE,
                     0x5678, 20);
  CHECK(raw[0] == 2 && raw[20] == 4 && DcpGet32(raw + 36) == 16);
  memset(raw + 40, 0xab, 20);
  CHECK(DcpEpicParse(raw, 60, &epic) == DcpOk);
  CHECK(epic.Sequence == 0x1234 && epic.Tag == 0x5678);
  CHECK(epic.Category == 0x20 && epic.SubType == 0xc0);
  CHECK(epic.Payload == raw + 40 && epic.PayloadSize == 20);
  CHECK(DcpEpicParse(raw, 59, &epic) == DcpInvalid);
  CHECK(DcpEpicParse(raw, 39, &epic) == DcpInvalid);

  DcpEpicBuildCommand(command, 0x1122334455ull, 0x100, 0x99ull, 0x200);
  CHECK(DcpGet64(command + 4) == 0x1122334455ull && command[12] == 0x99);
  CHECK(DcpGet32(command + 20) == 0x100 && DcpGet32(command + 24) == 0x200);
  CHECK(DcpEpicParseCommandReply(command, 30, &code) && code == 0);
  CHECK(!DcpEpicParseCommandReply(command, 29, &code));

  memset(raw, 0, sizeof(raw));
  DcpEpicBuildCall(raw, 8, 11, 100);
  CHECK(DcpEpicParseCallReply(raw, 164, 8, 11, &data, &size) == DcpOk);
  CHECK(data == raw + 64 && size == 100);
  CHECK(DcpEpicParseCallReply(raw, 163, 8, 11, &data, &size) == DcpInvalid);
  CHECK(DcpEpicParseCallReply(raw, 164, 8, 12, &data, &size) == DcpInvalid);
  DcpPut32(raw + 8, 0xffffffffu);
  CHECK(DcpEpicParseCallReply(raw, 164, 8, 11, &data, &size) == DcpInvalid);

  memset(raw, 0, sizeof(raw));
  DcpPut32(raw + 8, 18);
  DcpPut32(raw + 12, 32);
  DcpPut32(raw + 16, 0x69706378u);
  CHECK(DcpEpicParseApCall(raw, 100, &code, &data, &size) == DcpOk);
  CHECK(code == 18 && size == 32 && data == raw + 68);
  CHECK(DcpEpicParseApCall(raw, 99, &code, &data, &size) == DcpInvalid);
  CHECK(DcpEpicParseApCall(raw, 67, &code, &data, &size) == DcpInvalid);

  memset(edid, 0, sizeof(edid));
  DcpAvBuildEdidRequest(edid, 0x8008);
  DcpPut64(edid + 32, 8 + 128);
  CHECK(DcpAvParseEdidReply(edid, sizeof(edid), 0x8008, &data, &edidSize) ==
        DcpOk);
  CHECK(edidSize == 128 && data == edid + 56);
  CHECK(DcpAvParseEdidReply(edid, sizeof(edid) - 1, 0x8008, &data, &edidSize) ==
        DcpInvalid);
  edid[56 + 126] = 1; /* announces a block that was not sent */
  CHECK(DcpAvParseEdidReply(edid, sizeof(edid), 0x8008, &data, &edidSize) ==
        DcpInvalid);
}

/* ---- IOMFB --------------------------------------------------------------- */

static uint64_t PutCallback(uint8_t *shared, uint32_t base, unsigned context,
                            uint32_t offset, const char *tag, uint32_t in,
                            uint32_t out) {
  uint8_t *p = shared + base + offset;

  p[0] = (uint8_t)tag[3];
  p[1] = (uint8_t)tag[2];
  p[2] = (uint8_t)tag[1];
  p[3] = (uint8_t)tag[0];
  DcpPut32(p + 4, in);
  DcpPut32(p + 8, out);
  memset(p + 12, 0x5a, in + out);
  return 2 | (uint64_t)context << 8 | (uint64_t)offset << 16 |
         (uint64_t)(12 + in + out) << 32;
}

static void TestIomfb(void) {
  uint8_t *shared = calloc(1, DCP_IOMFB_SHARED_SIZE);
  uint32_t in = 5, out = 0;
  DCP_IOMFB_EVENT event, inner;
  DCP_IOMFB iomfb;
  uint64_t message;
  unsigned i;

  CHECK(shared != NULL);
  CHECK(DcpIomfbSetShared(0x1230000) == (0x1230000ull << 16 | 0x40));
  CHECK(DcpIomfbSetShared(0x1238000) == 0 && DcpIomfbSetShared(0) == 0);

  DcpIomfbInit(&iomfb, shared, &DcpIomfbAbi13_5);
  CHECK(DcpIomfbCall(&iomfb, false, 0, &in, 4, 4, &message) == DcpBusy);
  CHECK(DcpIomfbMessage(&iomfb, 2, &event) == DcpInvalid);
  CHECK(DcpIomfbMessage(&iomfb, 1, &event) == DcpOk);
  CHECK(event.Kind == DcpIomfbInitialized);
  CHECK(DcpIomfbMessage(&iomfb, 1, &event) == DcpInvalid);

  CHECK(DcpIomfbCall(&iomfb, false, 9, &in, 4, 4, &message) == DcpUnsupported);
  CHECK(DcpIomfbCall(&iomfb, false, 0, &in, 4, 8, &message) == DcpInvalid);
  CHECK(DcpIomfbCall(&iomfb, false, 410, &in, 4, 4, &message) == DcpOk);
  CHECK(message == (2 | 2u << 8 | 20ull << 32));
  CHECK(memcmp(shared, "014A", 4) == 0 && DcpGet32(shared + 12) == 5);
  /* One top-level call at a time; out-of-band is separate. */
  CHECK(DcpIomfbCall(&iomfb, false, 410, &in, 4, 4, &message) == DcpBusy);
  CHECK(DcpIomfbCall(&iomfb, true, 410, &in, 4, 4, &message) == DcpOk);
  CHECK(message == (2 | 6u << 8 | 20ull << 32));
  CHECK(memcmp(shared + 0x8000, "014A", 4) == 0);

  /* A callback arrives while the call runs, and needs a nested call. */
  message = PutCallback(shared, 0x60000, 0, 0x40, "D576", 0x54, 0x4c);
  CHECK(DcpIomfbMessage(&iomfb, message, &event) == DcpOk);
  CHECK(event.Kind == DcpIomfbCallback && event.Id == 576 && event.Known);
  CHECK(event.InputSize == 0x54 && event.Input[0] == 0x5a);
  CHECK(event.Output[0] == 0 && event.Output[0x4b] == 0);
  CHECK(DcpIomfbCall(&iomfb, false, 410, &in, 4, 4, &message) == DcpOk);
  CHECK(message == (2 | 0x40u << 16 | 20ull << 32)); /* callback context */
  CHECK(DcpIomfbCall(&iomfb, false, 410, &in, 4, 4, &message) == DcpBusy);
  DcpPut32(shared + 0x40 + 16, 77);
  CHECK(DcpIomfbMessage(&iomfb, 2 | 1u << 6, &inner) == DcpOk);
  CHECK(inner.Kind == DcpIomfbCallDone && !inner.OutOfBand);
  CHECK(DcpIomfbFinish(&iomfb, &inner, &out, 8) == DcpTooSmall);
  CHECK(DcpIomfbFinish(&iomfb, &inner, &out, 4) == DcpOk && out == 77);
  CHECK(DcpIomfbMessage(&iomfb, 2 | 1u << 6, &inner) == DcpInvalid);
  CHECK(DcpIomfbAnswer(&iomfb, &event) == (2 | 1u << 6));
  CHECK(DcpIomfbAnswer(&iomfb, &event) == 0);
  DcpPut32(shared + 16, 78);
  CHECK(DcpIomfbMessage(&iomfb, 2 | 2u << 8 | 1u << 6, &event) == DcpOk);
  CHECK(DcpIomfbFinish(&iomfb, &event, &out, 4) == DcpOk && out == 78);
  CHECK(DcpIomfbFinish(&iomfb, &event, &out, 4) == DcpInvalid);
  CHECK(DcpIomfbMessage(&iomfb, 2 | 6u << 8 | 1u << 6, &event) == DcpOk);
  CHECK(event.OutOfBand);
  CHECK(DcpIomfbFinish(&iomfb, &event, &out, 4) == DcpOk);

  /* A command and a callback cross on the way: the command may end while the
   * call from the callback is still open. */
  CHECK(DcpIomfbCall(&iomfb, false, 410, &in, 4, 4, &message) == DcpOk);
  message = PutCallback(shared, 0x40000, 3, 0, "D206", 0, 4);
  CHECK(DcpIomfbMessage(&iomfb, message, &event) == DcpOk);
  CHECK(DcpIomfbCall(&iomfb, false, 410, &in, 4, 4, &message) == DcpOk);
  CHECK(message == (2 | 0x40u << 16 | 20ull << 32));
  DcpPut32(shared + 16, 81);
  DcpPut32(shared + 0x40 + 16, 82);
  CHECK(DcpIomfbMessage(&iomfb, 2 | 2u << 8 | 1u << 6, &inner) == DcpOk);
  CHECK(!inner.Nested);
  CHECK(DcpIomfbFinish(&iomfb, &inner, &out, 4) == DcpOk && out == 81);
  CHECK(DcpIomfbCall(&iomfb, false, 410, &in, 4, 4, &message) == DcpBusy);
  CHECK(DcpIomfbMessage(&iomfb, 2 | 1u << 6, &inner) == DcpOk && inner.Nested);
  CHECK(DcpIomfbFinish(&iomfb, &inner, &out, 4) == DcpOk && out == 82);
  CHECK(DcpIomfbAnswer(&iomfb, &event) == (2 | 3u << 8 | 1u << 6));

  /* A callback that comes by itself: a call from inside it is a command, but
   * still belongs to the callback. */
  message = PutCallback(shared, 0x48000, 7, 0, "D206", 0, 4);
  CHECK(DcpIomfbMessage(&iomfb, message, &event) == DcpOk && event.OutOfBand);
  CHECK(DcpIomfbCall(&iomfb, false, 410, &in, 4, 4, &message) == DcpOk);
  CHECK(message == (2 | 2u << 8 | 20ull << 32));
  CHECK(DcpIomfbMessage(&iomfb, 2 | 1u << 6, &inner) == DcpInvalid);
  CHECK(DcpIomfbMessage(&iomfb, 2 | 2u << 8 | 1u << 6, &inner) == DcpOk);
  CHECK(inner.Nested);
  CHECK(DcpIomfbFinish(&iomfb, &inner, &out, 4) == DcpOk);
  CHECK(DcpIomfbAnswer(&iomfb, &event) == (2 | 7u << 8 | 1u << 6));

  /* Unknown number and wrong size: delivered, but marked. */
  message = PutCallback(shared, 0x40000, 3, 0, "D999", 4, 4);
  CHECK(DcpIomfbMessage(&iomfb, message, &event) == DcpOk && !event.Known);
  CHECK(DcpIomfbAnswer(&iomfb, &event) == (2 | 3u << 8 | 1u << 6));
  message = PutCallback(shared, 0x40000, 3, 0, "D576", 4, 4);
  CHECK(DcpIomfbMessage(&iomfb, message, &event) == DcpOk && !event.Known);
  (void)DcpIomfbAnswer(&iomfb, &event);
  /* Sizes that do not add up. */
  CHECK(DcpIomfbMessage(&iomfb, message + (1ull << 32), &event) == DcpInvalid);
  message = PutCallback(shared, 0x40000, 3, 0, "X576", 4, 4);
  CHECK(DcpIomfbMessage(&iomfb, message, &event) == DcpInvalid);

  for (i = 0; i < 300000; i++) {
    uint32_t offset = Random(0x900) * 16;
    uint64_t word = 2 | (uint64_t)Random(16) << 8 | (uint64_t)offset << 16 |
                    (uint64_t)(Random(3) ? Random(0x9000) : Random(~0u)) << 32;

    if (offset + 12 < DCP_IOMFB_CHANNEL_SIZE)
      PutCallback(shared, (Random(2) ? 0x40000u : 0x60000u), 0, offset, "D100",
                  0, 0);
    DcpPut32(shared + 0x60000 + (offset & 0x7ff0), Random(~0u));
    if (DcpIomfbMessage(&iomfb, word, &event) == DcpOk &&
        event.Kind == DcpIomfbCallback)
      (void)DcpIomfbAnswer(&iomfb, &event);
  }
  free(shared);
}

static void TestProperty(void) {
  uint8_t store[10000], start[4], end[64], chunk[0x1008];
  char key[DCP_PROPERTY_KEY + 1];
  DCP_PROPERTY property;
  uint32_t at;

  DcpPropertyInit(&property, store, sizeof(store));
  memset(end, 'K', sizeof(end)); /* unterminated key */
  CHECK(DcpPropertyEnd(&property, end, 64, key) == DcpInvalid);
  DcpPut32(start, 9000);
  CHECK(DcpPropertyStart(&property, start, 4) == DcpOk);
  for (at = 0; at < 9000; at += 0x1000) {
    uint32_t part = 9000 - at < 0x1000 ? 9000 - at : 0x1000;

    memset(chunk, (int)(at >> 12) + 1, 0x1000);
    DcpPut32(chunk + 0x1000, at);
    DcpPut32(chunk + 0x1004, part);
    CHECK(DcpPropertyChunk(&property, chunk, sizeof(chunk)) == DcpOk);
  }
  CHECK(DcpPropertyEnd(&property, end, 64, key) == DcpOk);
  CHECK(strlen(key) == 64 && property.Length == 9000);
  CHECK(store[0] == 1 && store[0x1000] == 2 && store[8999] == 3);

  /* Missing part, late chunk, overflow, too long. */
  CHECK(DcpPropertyStart(&property, start, 4) == DcpOk);
  CHECK(DcpPropertyEnd(&property, end, 64, key) == DcpInvalid);
  CHECK(DcpPropertyChunk(&property, chunk, sizeof(chunk)) == DcpInvalid);
  CHECK(DcpPropertyStart(&property, start, 4) == DcpOk);
  DcpPut32(chunk + 0x1000, 0xfffffff0u);
  DcpPut32(chunk + 0x1004, 0x20);
  CHECK(DcpPropertyChunk(&property, chunk, sizeof(chunk)) == DcpInvalid);
  CHECK(DcpPropertyStart(&property, start, 4) == DcpOk);
  DcpPut32(chunk + 0x1000, 0);
  DcpPut32(chunk + 0x1004, 0x1001);
  CHECK(DcpPropertyChunk(&property, chunk, sizeof(chunk)) == DcpInvalid);
  DcpPut32(start, 10001);
  CHECK(DcpPropertyStart(&property, start, 4) == DcpTooSmall);
  /* A start after an unfinished transfer works. */
  DcpPut32(start, 1);
  CHECK(DcpPropertyStart(&property, start, 4) == DcpOk);
  CHECK(DcpPropertyStart(&property, start, 4) == DcpOk);
}

/* ---- files --------------------------------------------------------------- */

#define MAX_TIMINGS 128u
static DCP_TIMING Timings[MAX_TIMINGS];

static uint8_t *Load(const char *path, size_t *size) {
  FILE *file = fopen(path, "rb");
  uint8_t *data;
  long length;

  CHECK(file != NULL && fseek(file, 0, SEEK_END) == 0);
  length = ftell(file);
  CHECK(length > 0 && fseek(file, 0, SEEK_SET) == 0);
  *size = (size_t)length;
  data = malloc(*size);
  CHECK(data != NULL && fread(data, 1, *size, file) == *size);
  fclose(file);
  return data;
}

static void PrintTimings(const char *path, char **limitArgs) {
  uint32_t count, index[MAX_TIMINGS], i, j;
  DCP_TIMING_COUNTS counts;
  DCP_MODE_LIST list;
  DCP_LIMITS limits;
  size_t size;
  uint8_t *blob = Load(path, &size);

  limits.MaxWidth = (uint32_t)strtoul(limitArgs[0], NULL, 0);
  limits.MaxHeight = (uint32_t)strtoul(limitArgs[1], NULL, 0);
  limits.MaxPixelClock = strtoull(limitArgs[2], NULL, 0);
  limits.MaxLinkBits = strtoull(limitArgs[3], NULL, 0);
  CHECK(DcpParseTimings(blob, size, Timings, MAX_TIMINGS, &count, &counts) ==
        DcpOk);
  printf("{\"total\":%u,\"virtual\":%u,\"incomplete\":%u,\"dropped\":%u,"
         "\"timings\":[",
         counts.Total, counts.Virtual, counts.Incomplete, counts.Dropped);
  for (i = 0; i < count; i++) {
    const DCP_TIMING *t = &Timings[i];

    printf("%s{\"id\":%u,\"w\":%u,\"h\":%u,\"rate\":%u,\"score\":%" PRIu64
           ",\"clock\":%" PRIu64 ",\"preferred\":%d,\"h_total\":%u,"
           "\"v_total\":%u,\"h_front\":%u,\"v_front\":%u,\"h_sync\":%u,"
           "\"v_sync\":%u,\"h_pos\":%d,\"v_pos\":%d,\"colors\":[",
           i ? "," : "", t->Id, t->H.Active, t->V.Active, t->Rate, t->Score,
           DcpPixelClock(t), t->Preferred, t->H.Total, t->V.Total,
           t->H.FrontPorch, t->V.FrontPorch, t->H.SyncWidth, t->V.SyncWidth,
           t->H.SyncPositive, t->V.SyncPositive);
    for (j = 0; j < t->ColorCount; j++)
      printf("%s%u", j ? "," : "", t->Colors[j].Id);
    printf("],\"sdr8\":%d,\"sdr10\":%d,\"pq10\":%d}",
           DcpFindColor(t, 8, 0) ? (int)DcpFindColor(t, 8, 0)->Id : -1,
           DcpFindColor(t, 10, 0) ? (int)DcpFindColor(t, 10, 0)->Id : -1,
           DcpFindColor(t, 10, 2) ? (int)DcpFindColor(t, 10, 2)->Id : -1);
  }
  DcpBuildModeList(Timings, count, &limits, index, &list);
  printf("],\"over_limit\":%u,\"no_color\":%u,\"interlaced\":%u,"
         "\"duplicate\":%u,\"best\":%u,\"modes\":[",
         list.OverLimit, list.NoColor, list.Interlaced, list.Duplicate,
         list.Count ? Timings[index[list.Preferred]].Id : 0);
  for (i = 0; i < list.Count; i++)
    printf("%s%u", i ? "," : "", Timings[index[i]].Id);
  printf("]}\n");
  free(blob);
}

static void PrintAttributes(const char *path) {
  DCP_ATTRIBUTES a;
  size_t size;
  uint8_t *blob = Load(path, &size);

  CHECK(DcpParseAttributes(blob, size, &a) == DcpOk);
  printf("[%u,%u,%u,%u]\n", a.WidthCm, a.HeightCm, a.NativeWidth,
         a.NativeHeight);
  free(blob);
}

static void PrintEdid(const char *path) {
  size_t size;
  uint8_t *data = Load(path, &size);
  static DCP_EDID e;
  uint32_t i;

  if (DcpParseEdid(data, size, &e) != DcpOk) {
    printf("null\n");
    free(data);
    return;
  }
  printf("{\"vendor\":\"%s\",\"product\":%u,\"serial\":%u,\"name\":\"%s\","
         "\"version\":[%u,%u],\"digital\":%d,\"depth\":%u,\"cm\":[%u,%u],"
         "\"gamma\":%u,\"range\":[%u,%u,%u],\"basic_audio\":%d,\"speakers\":%u,"
         "\"hdr\":%d,\"curves\":%u,\"colorimetry\":%u,\"bad\":%u,"
         "\"unknown\":%u,\"truncated\":%d,\"chroma\":[",
         e.Manufacturer, e.Product, e.Serial, e.Name, e.Version, e.Revision,
         e.Digital, e.Depth, e.WidthCm, e.HeightCm, e.Gamma100, e.MinVertical,
         e.MaxVertical, e.MaxPixelClock, e.BasicAudio, e.Speakers, e.HasHdr,
         e.HdrCurves, e.Colorimetry, e.BadExtensions, e.UnknownExtensions,
         e.Truncated);
  for (i = 0; i < 8; i++)
    printf("%s%u", i ? "," : "", e.Chroma[i]);
  printf("],\"detailed\":[");
  for (i = 0; i < e.DetailedCount; i++) {
    const DCP_EDID_DETAILED *t = &e.Detailed[i];

    printf("%s[%u,%u,%u,%u,%u,%u,%u,%u,%u,%d,%d,%d]", i ? "," : "", t->HActive,
           t->VActive, DcpEdidRate(t), t->HActive + t->HBlank,
           t->VActive + t->VBlank, t->HFront, t->HSync, t->VFront, t->VSync,
           t->HPositive, t->VPositive, t->Interlaced);
  }
  printf("],\"simple\":[");
  for (i = 0; i < e.SimpleCount; i++)
    printf("%s[%u,%u,%u]", i ? "," : "", e.Simple[i].Width, e.Simple[i].Height,
           e.Simple[i].Rate);
  printf("],\"vics\":[");
  for (i = 0; i < e.VicCount; i++)
    printf("%s%u", i ? "," : "", e.Vics[i]);
  printf("],\"audio\":[");
  for (i = 0; i < e.AudioCount; i++)
    printf("%s[%u,%u,%u,%u]", i ? "," : "", e.Audio[i].Format,
           e.Audio[i].Channels, e.Audio[i].Rates, e.Audio[i].Detail);
  printf("]}\n");
  free(data);
}

/* Every shortened form, then random damage.  Copies have the exact size, so
 * the address sanitizer sees a read of one byte too many. */
static void Fuzz(const char *path, bool edid) {
  size_t size, length;
  uint8_t *data = Load(path, &size);
  static DCP_EDID parsed;
  DCP_TIMING_COUNTS counts;
  DCP_ATTRIBUTES attributes;
  uint32_t index[MAX_TIMINGS], count, round, accepted = 0;
  DCP_LIMITS limits = {8192, 8192, ~0ull, 0};
  DCP_MODE_LIST list;

  for (round = 0; round < (edid ? 200000u : 4000u); round++) {
    uint32_t hits;
    uint8_t *copy;

    if (edid) { /* small: every length once, then damage */
      length = round < size ? round : size;
      hits = round < size ? 0 : 1 + Random(8);
    } else { /* large: sample the lengths, damage every other one */
      length = round % 2 ? size : Random((uint32_t)size);
      hits = round % 2 ? 1 + Random(4) : 0;
    }
    copy = malloc(length ? length : 1);
    CHECK(copy != NULL);
    memcpy(copy, data, length);
    while (hits-- && length)
      copy[Random((uint32_t)length)] = (uint8_t)Random(256);
    if (edid) {
      unsigned block;

      for (block = 0; block + 128 <= length; block += 128) {
        unsigned sum = 0, i;

        for (i = 0; i < 127; i++)
          sum += copy[block + i];
        copy[block + 127] = (uint8_t)(0u - sum);
      }
      accepted += DcpParseEdid(copy, length, &parsed) == DcpOk;
    } else {
      if (DcpParseTimings(copy, length, Timings, MAX_TIMINGS, &count,
                          &counts) == DcpOk) {
        accepted++;
        DcpBuildModeList(Timings, count, &limits, index, &list);
        CHECK(list.Count <= count);
      }
      (void)DcpParseAttributes(copy, length, &attributes);
    }
    free(copy);
  }
  free(data);
  printf("%u\n", accepted);
}

int main(int argc, char **argv) {
  if (argc == 2 && strcmp(argv[1], "unit") == 0) {
    TestRtkit();
    TestAfkNegotiation();
    TestRingTraffic();
    TestRingHostile();
    TestEpic();
    TestIomfb();
    TestProperty();
    printf("OK\n");
    return 0;
  }
  if (argc == 7 && strcmp(argv[1], "timings") == 0)
    PrintTimings(argv[2], argv + 3);
  else if (argc == 3 && strcmp(argv[1], "attributes") == 0)
    PrintAttributes(argv[2]);
  else if (argc == 3 && strcmp(argv[1], "edid") == 0)
    PrintEdid(argv[2]);
  else if (argc == 3 && strcmp(argv[1], "fuzz-timings") == 0)
    Fuzz(argv[2], false);
  else if (argc == 3 && strcmp(argv[1], "fuzz-edid") == 0)
    Fuzz(argv[2], true);
  else
    return 2;
  return 0;
}
