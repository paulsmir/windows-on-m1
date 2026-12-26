/* SPDX-License-Identifier: MIT */
/*
 * The DCP core against a model of the coprocessor, on virtual time.
 *
 * The model speaks the same messages as the firmware as far as m1n1 and Asahi
 * describe them.  It is written from those descriptions, so it proves that the
 * core keeps the protocol, its order and its memory rules, and that every
 * failure ends in a clean restart.  It is no proof about the real firmware.
 *
 * The model checks the host all the time: every address must be mapped at that
 * moment, a buffer must not be freed or retired while the model may read it,
 * and nothing may be sent out of turn.
 *
 * Built twice: with simple platform functions, and with ON_REGISTERS, where the
 * core runs on the direct backend (hw/) and the model behind fake registers,
 * reading memory through the page tables that the backend wrote.
 */
#include "dcp_fake_hw.h"

#define MS 1000ull

/* ---- faults -------------------------------------------------------------- */

typedef enum FAULT {
  FaultNone = 0,
  FaultDrop,    /* the firmware falls silent at message n */
  FaultLose,    /* only message n is lost */
  FaultCrash,   /* crash report instead of message n */
  FaultGarbage, /* message n is damaged */
  FaultAllocate,
  FaultMap,
  FaultUnmap,
  FaultReset,
  FaultStart,
  FaultLink,    /* the PHY refuses request n */
  FaultUnplug,  /* cable pulled after message n */
  FaultHotplug, /* the firmware reports "unplugged" after message n */
  FaultRing,    /* shared memory is damaged at message n */
  FaultRefuseStart,  /* swap start n is refused */
  FaultRefuseSubmit, /* swap submit n is refused */
  FaultAbort,        /* swap n is given up instead of shown */
  FaultLate,    /* an endpoint asks for its buffer after the start */
  FaultCount,
} FAULT;

static struct {
  FAULT Kind;
  uint32_t At;
  uint32_t Messages, Allocations, Maps, Unmaps, Resets, Starts, Links, Swaps;
  bool Hit;
  uint32_t SendRefusals; /* every n-th Send says "full" */
  bool Isr;              /* also run the core at interrupt level */
  bool LinkLate;
  bool LinkHold; /* the port driver does not answer */
  bool Flood;    /* the mailbox never gets empty */
  bool SendShut; /* the firmware does not read its mailbox */
  bool BadList;  /* a part of the mode list is missing */
  uint64_t WorkerDelay; /* how late the passive run comes */
} F;

static bool Fires(FAULT kind, uint32_t *counter) {
  bool hit = F.Kind == kind && ++*counter == F.At;

  F.Hit |= hit;
  return hit;
}

/*
 * A rule of the protocol.  After damage both sides may disagree about where
 * they are; the firmware then stops, and the core has to notice it.
 */
static bool Damaged(void) {
  return F.Hit && (F.Kind == FaultGarbage || F.Kind == FaultRing ||
                   F.Kind == FaultLose);
}
#define EXPECT(x)                                                              \
  do {                                                                         \
    if (!(x)) {                                                                \
      if (Damaged()) {                                                         \
        M.Dead = true;                                                         \
        return;                                                                \
      }                                                                        \
      CHECK(x);                                                                \
    }                                                                          \
  } while (0)

/* ---- memory and mappings ------------------------------------------------- */

static uint64_t Clock;
static uint32_t CablePort = 1; /* the PHY that the monitor is on */
static bool Running; /* the coprocessor's CPU */
#ifndef REG_BASE
#define REG_BASE 0x270000000ull
#endif

#ifdef ON_REGISTERS

#define FIRMWARE_BUFFER (ADDRESS_BASE | 0x2000000ull)
static DCP_BACKEND Backend;

static bool Translate(DCP_SPACE space, uint64_t address, uint64_t *physical) {
  bool text;

  return space == DcpSpacePiodma
             ? Walk(1, 4, address, physical, &text)
             : Walk(0, 0, address & ~ADDRESS_BASE, physical, &text);
}

static bool IsMapped(DCP_SPACE space, uint64_t address, uint64_t size) {
  uint64_t first, physical, at;

  if (!Translate(space, address, &first))
    return false;
  for (at = 0x4000 - (address & 0x3fff); at < size; at += 0x4000)
    if (!Translate(space, address + at, &physical) || physical != first + at)
      return false;
  return true;
}

static uint8_t *Device(DCP_SPACE space, uint64_t address, uint64_t size) {
  uint64_t physical;
  MEM *memory;

  CHECK(IsMapped(space, address, size));
  CHECK(Translate(space, address, &physical));
  memory = FindMemory(physical, size);
  CHECK(memory != NULL);
  return memory->Cpu + (physical - memory->Physical);
}

/* Entries of one DART that lead into a range of memory. */
static uint32_t Leads(const DCP_DART *dart, uint64_t physical, uint64_t size) {
  uint32_t n = 0;

  for (uint32_t i = 0; i < dart->TableCount; i++)
    for (uint32_t j = 0; j < 2048; j++) {
      uint64_t entry = dart->Tables[i].Table[j];
      uint64_t to = entry & 0xffffffc000ull;

      n += (entry & 1) && to >= physical && to - physical < size;
    }
  return n;
}

static bool Settled(void) {
  const DCP_DART *f = &Backend.Firmware, *p = &Backend.Piodma;

  return Leads(f, 0, UINT64_MAX) == 0 && Leads(p, 0, UINT64_MAX) == 0 &&
         Allocated() == 8u + f->TableCount + p->TableCount;
}

#else

#define FIRMWARE_BUFFER 0x3f0000000ull
static uint8_t FirmwareText[0x8000];

typedef struct MAPPING {
  bool Used;
  DCP_SPACE Space;
  uint64_t Address, Physical, Size;
} MAPPING;
static MAPPING Map[512];
static uint64_t NextAddress = 0xf00100000ull;

static MAPPING *FindMapping(DCP_SPACE space, uint64_t address, uint64_t size) {
  for (size_t i = 0; i < 512; i++)
    if (Map[i].Used && Map[i].Space == space && address >= Map[i].Address &&
        address + size <= Map[i].Address + Map[i].Size)
      return &Map[i];
  return NULL;
}

static bool IsMapped(DCP_SPACE space, uint64_t address, uint64_t size) {
  return FindMapping(space, address, size) != NULL;
}

/* What the device sees; it must be mapped, and the memory must still exist. */
static uint8_t *Device(DCP_SPACE space, uint64_t address, uint64_t size) {
  MAPPING *map = FindMapping(space, address, size);
  MEM *memory;

  CHECK(map != NULL);
  memory = FindMemory(map->Physical + (address - map->Address), size);
  CHECK(memory != NULL);
  return memory->Cpu + (map->Physical + (address - map->Address) -
                        memory->Physical);
}

static bool Settled(void) {
  for (size_t i = 0; i < 512; i++)
    if (Map[i].Used)
      return false;
  return Allocated() == 0;
}

#endif

/* ---- the firmware model -------------------------------------------------- */

#define QUEUE 4096u
typedef struct MAIL {
  uint8_t Endpoint;
  uint64_t Message;
} MAIL;
static MAIL ToHost[QUEUE], ToModel[QUEUE];
static uint32_t HostHead, HostTail, ModelHead, ModelTail;

typedef struct CALLBACK {
  uint16_t Id;
  uint8_t Context; /* 0 in the calling context, 3 async, 4 out-of-band */
  uint32_t InSize, OutSize;
  uint8_t In[0x60];
} CALLBACK;

typedef struct MODEL_RING {
  uint8_t *Header;
  uint32_t Size;
} MODEL_RING;

typedef struct MODEL_EP {
  bool Started, Announced;
  uint64_t Memory;
  MODEL_RING FromHost, ToHost;
  uint16_t Sequence;
} MODEL_EP;

#define MAX_CALLBACKS 512u
static struct {
  bool Dead;
  bool Hello, MapSent, CrashBuffer;
  uint32_t ApPower, IopPower;
  uint32_t SystemStarted;
  uint8_t *Shared;
  uint64_t SharedAddress;
  /* IOMFB: the host's call that is being worked on, and callbacks to make. */
  bool CallOpen;
  uint16_t CallId;
  uint32_t CallOffset;
  CALLBACK Queue[MAX_CALLBACKS];
  uint32_t QueueHead, QueueTail;
  bool CallbackOpen;
  uint32_t Order; /* start sequence of the host */
  uint64_t BufferId, BufferAddress;
  uint32_t NestedSeen;
  bool Powered, ModeSet, Hpd, Connected, Training;
  uint32_t TrainStep;
  uint16_t ApTag;
  bool ApOpen;
  uint32_t SwapId;
  struct {
    uint32_t Id;
    uint64_t Address; /* 0 = blank */
    uint64_t Due;
    bool Refuse;
  } Swap[8];
  uint32_t SwapCount;
  uint64_t Scanout; /* address the hardware reads now */
  uint32_t SwapsDone;
  bool NoSwaps; /* unplugged: none ends before the next mode set */
  /* Two callbacks at once, see TwoCallbacks. */
  uint32_t Deep;
  uint64_t DeepDue, DeepDelay;
  uint32_t EdidCalls, ModeCalls, Presented;
  uint64_t LateDue;
  MODEL_EP Ep[256];
} M;

static uint8_t *Timings, *EdidData, *LinkService, *AvService, *Attributes;
static size_t TimingsSize, EdidSize, LinkSize, AvSize, AttributesSize;

static void Say(uint8_t endpoint, uint64_t message) {
  uint64_t sent = message;

  if (M.Dead)
    return;
  if (Fires(FaultLose, &F.Messages))
    return;
  if (F.Kind == FaultDrop && ++F.Messages == F.At) {
    F.Hit = true;
    M.Dead = true;
    return;
  }
  if (F.Kind == FaultCrash && ++F.Messages == F.At) {
    F.Hit = true;
    M.Dead = true;
    endpoint = DCP_RTK_EP_CRASHLOG;
    sent = 1ull << 52 | 1ull << 44;
  }
  if (F.Kind == FaultGarbage && ++F.Messages == F.At) {
    F.Hit = true;
    sent ^= 0x0013010500410101ull * (F.At * 2654435761u | 1u);
  }
  if (F.Kind == FaultUnplug || F.Kind == FaultHotplug)
    if (++F.Messages == F.At)
      F.Hit = true;
  CHECK(HostHead - HostTail < QUEUE);
  ToHost[HostHead % QUEUE] = (MAIL){endpoint, sent};
  HostHead++;
}

/* ---- model: rings, written separately from the core's ---------------------- */

static void ModelRingPut(uint8_t number, uint32_t channel, uint32_t type,
                         const uint8_t *payload, uint32_t size) {
  MODEL_RING *ring = &M.Ep[number].ToHost;
  uint8_t *data = ring->Header + 192;
  uint32_t read = DcpGet32(ring->Header + 64);
  uint32_t write = DcpGet32(ring->Header + 128);
  uint32_t need = (16 + size + 63) / 64 * 64, at = write;
  uint8_t head[16];

  DcpPut32(head, 0x494f5020);
  DcpPut32(head + 4, size);
  DcpPut32(head + 8, channel);
  DcpPut32(head + 12, type);
  if (write >= read && write + need > ring->Size) {
    memcpy(data + write, head, 16);
    at = 0;
  }
  CHECK(!(at < read && at + need >= read)); /* the model never overruns */
  memcpy(data + at, head, 16);
  memcpy(data + at + 16, payload, size);
  if (F.Kind == FaultRing && ++F.Messages == F.At) {
    F.Hit = true;
    data[at + (F.At * 7u) % (16u + size)] ^= 0x81;
  }
  at += need;
  if (at == ring->Size)
    at = 0;
  DcpPut32(ring->Header + 128, at);
  Say(number, 0x85ull << 48 | at);
}

static void ModelEpic(uint8_t number, uint32_t channel, uint32_t type,
                      uint8_t category, uint16_t sub, uint16_t tag,
                      const uint8_t *payload, uint32_t size) {
  uint8_t entry[2048] = {0};

  CHECK(size + 40 <= sizeof(entry));
  entry[0] = 2;
  DcpPut16(entry + 1, M.Ep[number].Sequence++);
  DcpPut32(entry + 16, size);
  entry[20] = 4;
  entry[21] = category;
  DcpPut16(entry + 22, sub);
  DcpPut16(entry + 32, tag);
  memcpy(entry + 40, payload, size);
  ModelRingPut(number, channel, type, entry, size + 40);
}

static void Announce(uint8_t number, uint32_t channel, const uint8_t *blob,
                     size_t size) {
  uint8_t payload[1024] = {0};

  CHECK(size + 32 <= sizeof(payload));
  memcpy(payload, "short", 5);
  memcpy(payload + 32, blob, size);
  ModelEpic(number, channel, 0, 0x00, 0x30, 0, payload, (uint32_t)size + 32);
}

/* ---- model: link training -------------------------------------------------- */

static void ApCall(uint32_t call, uint32_t value, uint32_t size) {
  uint8_t payload[68 + 64] = {0};

  DcpPut32(payload + 8, call);
  DcpPut32(payload + 12, size);
  DcpPut32(payload + 16, 0x69706378);
  DcpPut32(payload + 68 + 16, value);
  M.ApOpen = true;
  ModelEpic(0x2a, 7, 0, 0x10, 0xc0, ++M.ApTag, payload, 68 + size);
}

static void Train(void) {
  static const struct {
    uint32_t Call, Value, Size;
  } script[] = {
      {0, 0, 32},     /* activate */
      {10, 0, 32},    /* how many lanes */
      {7, 0, 32},     /* how fast */
      {5, 0, 32},     /* will change */
      {9, 0x1e, 32},  /* HBR3 */
      {12, 2, 32},    /* two lanes */
      {2, 0, 28},     /* drive limits */
      {3, 0, 44},     /* drive settings */
      {6, 0, 32},     /* did change */
      {99, 0, 16},    /* something new */
  };

  if (!M.Training || M.ApOpen)
    return;
  if (M.TrainStep == sizeof(script) / sizeof(script[0])) {
    M.Training = false;
    return;
  }
  ApCall(script[M.TrainStep].Call, script[M.TrainStep].Value,
         script[M.TrainStep].Size);
  M.TrainStep++;
}

/* ---- model: callbacks ------------------------------------------------------ */

static CALLBACK *Queue(uint16_t id, uint8_t context, uint32_t in, uint32_t out) {
  CALLBACK *c = &M.Queue[M.QueueHead++ % MAX_CALLBACKS];

  CHECK(M.QueueHead - M.QueueTail < MAX_CALLBACKS);
  memset(c, 0, sizeof(*c));
  c->Id = id;
  c->Context = context;
  c->InSize = in;
  c->OutSize = out;
  return c;
}

static void QueueProperty(const char *key, size_t size) {
  CALLBACK *c = Queue(126, 0, 4, 4);

  DcpPut32(c->In, (uint32_t)size);
  for (uint32_t at = 0; at < size; at += 0x1000) {
    if (F.BadList && at == 0x1000)
      continue;
    c = Queue(127, 0, 0x1008, 4);
    DcpPut32(c->In, at);
    /* which blob: remembered by key */
    c->In[4] = key[0] == 'T';
  }
  c = Queue(128, 0, 0x40, 4);
  strcpy((char *)c->In, key);
}

static void QueueHotplug(uint32_t connected) {
  CALLBACK *c = Queue(576, 3, 0x54, 0x4c);

  DcpPut32(c->In, connected);
  memset(c->In + 4, 0x5a, 0x4c);
}

static uint32_t Base(uint8_t context) {
  return context == 0 ? 0x60000 : context == 3 ? 0x40000 : 0x68000;
}

/* Makes the next callback, or answers the open call of the host. */
static void NextCallback(void) {
  CALLBACK *c;
  uint8_t *p;

  if (M.CallbackOpen || M.Shared == NULL)
    return;
  if (M.QueueTail == M.QueueHead) {
    if (M.CallOpen) {
      M.CallOpen = false;
      Say(0x37, 2 | 2ull << 8 | 1u << 6);
    }
    return;
  }
  c = &M.Queue[M.QueueTail % MAX_CALLBACKS];
  /* Calls in the caller's context happen only while the host waits. */
  if (c->Context == 0 && !M.CallOpen)
    c->Context = 3;
  p = M.Shared + Base(c->Context);
  memset(p, 0xee, 12 + c->InSize + c->OutSize);
  p[0] = (uint8_t)('0' + c->Id % 10);
  p[1] = (uint8_t)('0' + c->Id / 10 % 10);
  p[2] = (uint8_t)('0' + c->Id / 100);
  p[3] = 'D';
  DcpPut32(p + 4, c->InSize);
  DcpPut32(p + 8, c->OutSize);
  if (c->Id == 127) {
    const uint8_t *data = c->In[4] ? Timings : Attributes;
    size_t size = c->In[4] ? TimingsSize : AttributesSize;
    uint32_t at = DcpGet32(c->In);
    uint32_t n = (uint32_t)(size - at < 0x1000 ? size - at : 0x1000);

    memset(p + 12, 0, 0x1008);
    memcpy(p + 12, data + at, n);
    DcpPut32(p + 12 + 0x1000, at);
    DcpPut32(p + 12 + 0x1004, n);
  } else {
    memset(p + 12, 0, c->InSize);
    memcpy(p + 12, c->In, c->InSize < sizeof(c->In) ? c->InSize : sizeof(c->In));
    /* Ids that the host gave out earlier. */
    if (c->Id == 201 || c->Id == 202)
      DcpPut64(p + 12, M.BufferId);
    if (c->Id == 454 || c->Id == 455 || c->Id == 456)
      DcpPut32(p + 12, (uint32_t)M.BufferId);
  }
  if (F.Kind == FaultRing && ++F.Messages == F.At) {
    F.Hit = true;
    p[(F.At * 5u) % (12u + (c->InSize < 32 ? c->InSize : 32))] ^= 0x41;
  }
  M.CallbackOpen = true;
  Say(0x37, 2 | (uint64_t)c->Context << 8 |
                (uint64_t)(12 + c->InSize + c->OutSize) << 32);
}

/* On registers an invalidation that never ends also fails a mapping. */
static bool MayRefuse(void) {
  return F.Hit && (F.Kind == FaultMap || F.Kind == FaultUnmap);
}

/* A bare callback without input, 4 bytes of output. */
static void DeepSay(uint32_t context, const char *tag) {
  uint8_t *p = M.Shared + Base((uint8_t)context);

  memset(p, 0, 16);
  memcpy(p, tag, 4);
  DcpPut32(p + 8, 4);
  Say(0x37, 2 | (uint64_t)context << 8 | 16ull << 32);
}

/* Two callbacks of independent parts of the firmware are open, each with a call
 * inside.  The call of the older one ends first. */
static void DeepCall(uint32_t context) {
  if (M.Deep == 1) {
    CHECK(context == 2);
    DeepSay(4, "602D");
    M.Deep = 2;
  } else {
    CHECK(M.Deep == 2 && context == 0);
    Say(0x37, 2 | 2ull << 8 | 1u << 6);
    M.Deep = 3;
    M.DeepDue = Clock + (M.DeepDelay ? M.DeepDelay : 5 * MS);
  }
}

static void DeepAnswered(void) {
  CHECK(M.Deep == 4 || M.Deep == 5); /* not before both calls have ended */
  CHECK(DcpGet32(M.Shared + Base(M.Deep == 4 ? 4 : 3) + 12) == 1);
  M.Deep = M.Deep == 4 ? 5 : 0;
}

static void CallbackAnswered(void) {
  CALLBACK *c = &M.Queue[M.QueueTail % MAX_CALLBACKS];
  const uint8_t *out = M.Shared + Base(c->Context) + 12 + c->InSize;

  if (M.Deep != 0) {
    DeepAnswered();
    return;
  }
  EXPECT(M.CallbackOpen);
  M.CallbackOpen = false;
  M.QueueTail++;
  if (Damaged())
    return;
  switch (c->Id) {
  case 120:
    EXPECT(M.NestedSeen == 0x3f && DcpGet32(out) == 1);
    break;
  case 3:
    EXPECT(DcpGet64(out + 8) == REG_BASE + 5 * 0x1000000 + 0x18);
    EXPECT(DcpGet64(out + 16) == REG_BASE + 6 * 0x1000000);
    EXPECT(DcpGet32(out + 28) == 3 && DcpGet32(out + 44) == 4);
    break;
  case 411:
    if (DcpGet32(out + 24) == 0) {
      EXPECT(DcpGet32(c->In + 4) < 7);
      EXPECT(IsMapped(DcpSpaceFirmware, DcpGet64(out), 0x4000));
      EXPECT(DcpGet64(out + 8) == REG_BASE + DcpGet32(c->In + 4) * 0x1000000ull);
    } else {
      EXPECT(DcpGet32(c->In + 4) >= 7 || MayRefuse());
    }
    break;
  case 451:
    if (DcpGet64(out + 8) != 0) {
      uint8_t *p = Device(DcpSpaceFirmware, DcpGet64(out + 8), 0x5000);

      EXPECT(DcpGet64(out + 16) == 0x5000 && DcpGet32(out + 24) != 0);
      EXPECT(p[0] == 0 && p[0x4fff] == 0);
      memset(p, 0x77, 0x5000);
      M.BufferId = DcpGet32(out + 24);
      M.BufferAddress = DcpGet64(out + 8);
    }
    break;
  case 452:
    if (DcpGet64(c->In) == REG_BASE)
      EXPECT(DcpGet64(out) != 0 || MayRefuse());
    else
      EXPECT(DcpGet64(out) == 0); /* outside of the display registers */
    break;
  case 201:
    if (DcpGet32(out + 16) == 0) {
      EXPECT(DcpGet64(out + 8) == M.BufferAddress);
      EXPECT(IsMapped(DcpSpacePiodma, M.BufferAddress, 0x5000));
    }
    break;
  case 202:
    EXPECT(!IsMapped(DcpSpacePiodma, M.BufferAddress, 1));
    break;
  case 456:
    EXPECT(DcpGet32(out) == 1);
    EXPECT(!IsMapped(DcpSpaceFirmware, M.BufferAddress, 1));
    M.BufferId = 0;
    break;
  case 209:
    EXPECT(DcpGet64(out) == 1700000000000ull);
    break;
  case 126:
  case 127:
  case 128:
    EXPECT(DcpGet32(out) == 1 || (c->Id == 128 && F.BadList));
    break;
  case 576:
    for (int i = 0; i < 0x4c; i++)
      EXPECT(out[i] == 0x5a);
    break;
  case 124:
    EXPECT(DcpGet32(out) == 1234 && out[0x20] == 0);
    break;
  default:
    break;
  }
}

/* ---- model: calls of the host ---------------------------------------------- */

static void QueueBuffer(void) {
  DcpPut64(Queue(451, 0, 0x14, 0x1c)->In + 4, 0x4ff0);
}

static void QueueResources(void) {
  CALLBACK *c;

  Queue(101, 0, 0, 4);
  Queue(120, 0, 0, 4);
  Queue(777, 0, 8, 4); /* a call nobody knows */
  Queue(100, 0, 0, 0);
  Queue(206, 0, 0, 4);
  Queue(206, 4, 0, 4);
  Queue(207, 4, 0, 4);
  Queue(3, 0, 4, 0x3c);
  for (uint32_t i = 0; i < 9; i++) { /* two do not exist */
    c = Queue(411, 0, 0x10, 0x1c);
    memcpy(c->In, "PROV", 4);
    DcpPut32(c->In + 4, i % 8);
  }
  QueueBuffer();
  c = Queue(452, 0, 0x18, 0x14);
  DcpPut64(c->In, REG_BASE);
  DcpPut64(c->In + 8, 0x4000);
  c = Queue(452, 0, 0x18, 0x14);
  DcpPut64(c->In, 0x800000000ull);
  DcpPut64(c->In + 8, 0x4000);
  Queue(209, 0, 0, 8);
  c = Queue(124, 0, 0x64, 0x24);
  DcpPut32(c->In + 0x44, 1234);
}

static void HostCall(uint64_t message) {
  uint32_t context = (uint32_t)(message >> 8) & 15;
  uint32_t offset = (uint32_t)(message >> 16) & 0xffff;
  uint32_t length = (uint32_t)(message >> 32);
  uint8_t *p = M.Shared + (context >= 4 ? 0x8000 : 0) + offset;
  uint32_t in = DcpGet32(p + 4), size = DcpGet32(p + 8);
  uint32_t id = (uint32_t)(p[2] - '0') * 100 + (uint32_t)(p[1] - '0') * 10 +
                (uint32_t)(p[0] - '0');
  uint8_t *input = p + 12, *out = p + 12 + in;
  static const uint16_t boot[] = {373, 445, 29, 466, 0, 463};
  static const uint16_t start[] = {401, 426, 449, 456, 411};
  uint32_t queued = M.QueueHead;

  EXPECT(p[3] == 'A' && length == 12 + in + size);
  if (M.Deep != 0) {
    DeepCall(context);
    return;
  }
  EXPECT(id != 132); /* there is no backlight on this pipe */
  if (context == 0) {
    /* Part of a callback.  The command below it may just have ended: then the
     * two crossed on the way. */
    EXPECT(M.CallbackOpen && offset == M.CallOffset);
    for (uint32_t i = 0; i < 6; i++)
      if (boot[i] == id) {
        EXPECT(M.NestedSeen == (1u << i) - 1);
        M.NestedSeen |= 1u << i;
      }
    if (id == 466 || id == 0)
      EXPECT(DcpGet32(input) == 1);
    memset(out, 0x99, size);
    Say(0x37, 2 | (uint64_t)context << 8 | 1u << 6);
    return;
  }
  EXPECT(context == 2 && offset == 0 && !M.CallOpen);
  M.CallOffset = (12 + in + size + 63) / 64 * 64;
  if (M.Order < 5) {
    EXPECT(id == start[M.Order]);
    M.Order++;
  }
  M.CallOpen = true;
  M.CallId = (uint16_t)id;
  memset(out, 0, size);
  switch (id) {
  case 401:
    QueueResources();
    break;
  case 426:
    EXPECT(DcpGet32(input) == 6);
    break;
  case 410:
    EXPECT(DcpGet32(input) == 2);
    break;
  case 441:
    EXPECT(DcpGet32(input) == 14 && DcpGet32(input + 0x24) == 3);
    break;
  case 472:
    M.Powered = DcpGet64(input) == 1;
    if (M.Powered) {
      if (M.BufferId == 0)
        QueueBuffer();
      Queue(454, 0, 8, 4);
      Queue(201, 0, 0xc, 0x14);
    } else {
      M.ModeSet = false;
      M.Scanout = 0;
      M.SwapId = 0; /* it may count from the start: the host must cope */
      EXPECT(M.SwapCount == 0 || F.Kind != FaultNone);
      M.SwapCount = 0;
      if (M.BufferId != 0) {
        Queue(202, 0, 0x1c, 0);
        Queue(455, 0, 8, 4);
        Queue(456, 0, 4, 4);
      }
    }
    break;
  case 412:
    EXPECT(M.Powered);
    M.ModeCalls++;
    M.ModeSet = true;
    M.NoSwaps = false;
    QueueHotplug(0); /* must be ignored */
    QueueHotplug(1);
    DcpPut32(out, 2);
    break;
  case 407:
    for (uint32_t i = 0; i < in; i++)
      EXPECT(input[i] == 0);
    if (Fires(FaultRefuseStart, &F.Swaps))
      DcpPut32(out + DcpIomfbAbi13_5.Swap->StartResult, 1);
    else
      DcpPut32(out, ++M.SwapId);
    break;
  case 408: {
    uint32_t enabled = DcpGet32(input + 0x104);
    uint64_t address = DcpGet64(input + 0xd18);

    EXPECT(DcpGet32(input + 0x50) == M.SwapId);
    EXPECT(enabled == DcpGet32(input + 0x108));
    EXPECT(M.Powered && M.SwapCount < 8);
    EXPECT((address != 0) == (input[0x1877] == 0));
    if (address != 0) {
      EXPECT(M.ModeSet);
      M.Presented++;
    } else {
      EXPECT(enabled == 0x80000007 && DcpGet32(input + 0x10c) == 0xff000000);
    }
    if (Fires(FaultRefuseSubmit, &F.Swaps)) {
      DcpPut32(out + DcpIomfbAbi13_5.Swap->SubmitResult, 1);
      break;
    }
    M.Swap[M.SwapCount].Id = M.SwapId;
    M.Swap[M.SwapCount].Address = address;
    /* Sometimes the completion overtakes the answer. */
    M.Swap[M.SwapCount].Due = Clock + (M.SwapId % 4 == 0 ? 0 : 16 * MS);
    if (M.SwapId % 4 == 0 && !M.NoSwaps && F.Kind != FaultAbort) {
      CALLBACK *c = Queue(589, 0, 0x6f0, 0);

      DcpPut32(c->In, M.SwapId);
      M.Scanout = address;
    } else {
      M.SwapCount++;
    }
    break;
  }
  case 467:
    EXPECT(input[13] == 1);
    for (uint32_t i = 0; i < M.SwapCount; i++) {
      CALLBACK *c = Queue(592, 0, 4, 0);

      DcpPut32(c->In, M.Swap[i].Id);
    }
    M.SwapCount = 0;
    break;
  default:
    break;
  }
  /* Commands do not wait for a callback that is not theirs. */
  if (M.CallbackOpen && M.QueueHead == queued) {
    M.CallOpen = false;
    Say(0x37, 2 | 2ull << 8 | 1u << 6);
  }
}

static void Iomfb(uint64_t message) {
  switch (message & 15) {
  case 0:
    EXPECT((message >> 4 & 15) == 4);
    M.SharedAddress = message >> 16;
    M.Shared = Device(DcpSpaceFirmware, M.SharedAddress, 0x100000);
    Say(0x37, 1);
    break;
  case 2:
    if (message & 1u << 6)
      CallbackAnswered();
    else
      HostCall(message);
    NextCallback();
    break;
  default:
    EXPECT(false && "unknown message");
  }
}

/* ---- model: service calls -------------------------------------------------- */

static void ServiceCall(uint8_t number, uint32_t channel, uint16_t tag,
                        const uint8_t *command) {
  uint64_t rx = DcpGet64(command + 4), tx = DcpGet64(command + 12);
  uint32_t size = DcpGet32(command + 24);
  uint8_t *request = Device(DcpSpaceFirmware, tx, size);
  uint8_t *reply = Device(DcpSpaceFirmware, rx, DcpGet32(command + 20));
  uint32_t group = DcpGet16(request + 2), call = DcpGet32(request + 4);
  uint8_t answer[30] = {0};

  EXPECT(channel == (number == 0x2a ? 7u : 9u));
  EXPECT(DcpGet32(request + 12) == 0x69706378);
  EXPECT(DcpGet32(request + 8) == size - 64);
  memcpy(reply, request, size);
  if (number == 0x28) {
    EXPECT(group == 1 && call == 7 && DcpGet64(request + 64) == 0x8008);
    M.EdidCalls++;
    DcpPut64(reply + 64 + 32, EdidSize + 8);
    memcpy(reply + 64 + 48 + 8, EdidData, EdidSize);
  } else if (group == 0 && call == 11) {
    EXPECT(DcpGet32(request + 68) == (0x8000 | CablePort << 4));
  } else if (group == 0 && call == 6) {
    M.Training = true;
    M.TrainStep = 0;
  } else if (group == 8 && call == 8) {
    bool level = DcpGet32(request + 64 + 16) != 0;

    DcpPut32(reply + 64 + 16, 1);
    if (level && !M.Hpd) {
      QueueProperty("DisplayAttributes", AttributesSize);
      QueueProperty("TimingElements", TimingsSize);
      QueueHotplug(1);
    } else if (!level && M.Hpd) {
      QueueHotplug(0);
    }
    M.NoSwaps |= !level;
    M.Hpd = level;
    M.Connected = level;
  } else {
    EXPECT(group == 0 && call == 7);
    M.Training = false;
  }
  ModelEpic(number, channel, 4, 0x20, 0xc0, tag, answer, sizeof(answer));
}

static void HostRing(uint8_t number) {
  MODEL_RING *ring = &M.Ep[number].FromHost;
  uint8_t *data = ring->Header + 192;

  for (;;) {
    uint32_t read = DcpGet32(ring->Header + 64);
    uint32_t write = DcpGet32(ring->Header + 128);
    uint32_t size;
    uint8_t *entry;

    if (read == write)
      return;
    EXPECT(DcpGet32(data + read) == 0x494f5020);
    size = DcpGet32(data + read + 4);
    if (read + 16 + size > ring->Size) {
      read = 0;
      size = DcpGet32(data + 4);
    }
    entry = data + read + 16;
    EXPECT(entry[0] == 2 && entry[20] == 4);
    EXPECT(DcpGet32(entry + 16) == size - 40);
    if (entry[21] == 0x30) {
      EXPECT(DcpGet32(data + read + 12) == 3 && size == 70);
      ServiceCall(number, DcpGet32(data + read + 8), DcpGet16(entry + 32),
                  entry + 40);
    } else {
      EXPECT(entry[21] == 0x20 && DcpGet32(data + read + 12) == 8);
      EXPECT(M.ApOpen && DcpGet16(entry + 32) == M.ApTag);
      EXPECT(entry[35] == 8 && DcpGet32(entry + 36) == size - 44);
      M.ApOpen = false;
    }
    read += (16 + size + 63) / 64 * 64;
    if (read == ring->Size)
      read = 0;
    DcpPut32(ring->Header + 64, read);
  }
}

static void Afk(uint8_t number, uint64_t message) {
  MODEL_EP *ep = &M.Ep[number];

  switch (message >> 48) {
  case 0x80:
    EXPECT(ep->Started && ep->Memory == 0);
    Say(number, 0xa0ull << 48);
    if (F.Kind == FaultLate && number == 0x28) {
      M.LateDue = Clock + 1500 * MS;
      F.Hit = true;
      break;
    }
    Say(number, 0x89ull << 48 | 0x200ull << 16 | 5); /* 32 KiB */
    break;
  case 0xa1: {
    uint8_t *memory;

    ep->Memory = message & 0xffffffffffff;
    memory = Device(DcpSpaceFirmware, ep->Memory, 0x8000);
    ep->FromHost.Header = memory;
    ep->ToHost.Header = memory + 0x4000;
    ep->FromHost.Size = ep->ToHost.Size = 0x4000 - 192;
    DcpPut32(memory, 0x4000 - 192);
    DcpPut32(memory + 0x4000, 0x4000 - 192);
    Say(number, 0x8aull << 48 | 0ull << 32 | 0x100ull << 16 | 5);
    Say(number, 0x8bull << 48 | 0x100ull << 32 | 0x100ull << 16 | 5);
    break;
  }
  case 0xa3:
    Say(number, 0x86ull << 48);
    if (number == 0x2a) {
      Announce(number, 6, AvService, AvSize); /* not the one it wants */
      Announce(number, 7, LinkService, LinkSize);
    } else if (number == 0x28) {
      Announce(number, 9, AvService, AvSize);
    }
    break;
  case 0xa2:
    HostRing(number);
    break;
  default:
    EXPECT(false && "unknown AFK message");
  }
}

static void Management(uint64_t message) {
  switch (message >> 52) {
  case 6: /* IOP power */
    if ((message & 0xffff) == 0x220) {
      Say(0, 1ull << 52 | 12u << 16 | 11);
    } else {
      M.IopPower = message & 0xffff;
      Say(0, 7ull << 52 | M.IopPower);
    }
    break;
  case 2:
    EXPECT((message & 0xffffffff) == (12u << 16 | 12));
    M.Hello = true;
    Say(0, 8ull << 52 | 0x0000051full);
    break;
  case 8:
    if (!(message & 1ull << 51))
      /* 0x20, 0x23, 0x28, 0x2a, 0x37 */
      Say(0, 8ull << 52 | 1ull << 51 | 1ull << 32 | 0x00800509ull);
    break;
  case 5: {
    uint8_t number = (uint8_t)(message >> 32);

    EXPECT((message & 0xffff) == 2 && !M.Ep[number].Started);
    M.Ep[number].Started = true;
    if (number == 1 || number == 2 || number == 4)
      Say(number, 1ull << 52 | 5ull << 44 |
                      (number == 4 ? FIRMWARE_BUFFER : 0ull));
    if (number < 0x20 && ++M.SystemStarted == 6) {
      M.IopPower = 0x20;
      Say(0, 7ull << 52 | 0x20);
    }
    break;
  }
  case 0xb:
    M.ApPower = message & 0xffff;
    Say(0, 0xbull << 52 | M.ApPower);
    break;
  default:
    EXPECT(false && "unknown management message");
  }
}

static bool SwapReady(void) { return M.SwapCount != 0 && !M.NoSwaps; }

/* One step of the firmware.  False if it has nothing to do. */
static bool ModelStep(void) {
  bool busy = false;

  if (!Running || M.Dead)
    return false;
  while (ModelTail != ModelHead && !M.Dead) {
    MAIL mail = ToModel[ModelTail++ % QUEUE];

    busy = true;
    if (mail.Endpoint == 0)
      Management(mail.Message);
    else if (mail.Endpoint == 0x37)
      Iomfb(mail.Message);
    else if (mail.Endpoint >= 0x20)
      Afk(mail.Endpoint, mail.Message);
    else if ((mail.Message >> 52) == 1) {
      CHECK(mail.Endpoint != 4); /* it chose that buffer itself */
      Device(DcpSpaceFirmware, mail.Message & 0x3ffffffffff, 0x5000);
      if (mail.Endpoint == 1)
        M.CrashBuffer = true;
      else
        Say(2, 5ull << 52 | 77);
    } else {
      CHECK(mail.Endpoint == 2 && mail.Message == (5ull << 52 | 77));
    }
  }
  if (M.LateDue != 0 && Clock >= M.LateDue) {
    M.LateDue = 0;
    Say(0x28, 0x89ull << 48 | 0x200ull << 16 | 5);
    busy = true;
  }
  if (M.Training && !M.ApOpen) {
    Train();
    busy = true;
  }
  if (M.Deep == 3 && Clock >= M.DeepDue) {
    Say(0x37, 2 | 1u << 6);
    M.Deep = 4;
    busy = true;
  }
  if (SwapReady() && Clock >= M.Swap[0].Due) {
    bool aborted = Fires(FaultAbort, &F.Swaps);
    CALLBACK *c = Queue(aborted ? 592 : 589, 3, aborted ? 4 : 0x6f0, 0);

    DcpPut32(c->In, M.Swap[0].Id);
    if (!aborted)
      M.Scanout = M.Swap[0].Address;
    if (M.SwapsDone % 3 == 0)
      Queue(209, 3, 0, 8); /* needs a passive run */
    if (++M.SwapsDone % 5 == 0) { /* without a call of the host */
      Queue(206, 3, 0, 4);
      Queue(100, 3, 0, 0);
    }
    M.SwapCount--;
    memmove(M.Swap, M.Swap + 1, sizeof(M.Swap[0]) * M.SwapCount);
    busy = true;
  }
  if (!M.CallbackOpen && M.QueueTail != M.QueueHead) {
    NextCallback();
    busy = true;
  }
  return busy;
}

/* ---- the platform --------------------------------------------------------- */

static uint32_t Level; /* 1: interrupt level, only Send and Now allowed */
#define PASSIVE() CHECK(Level == 0)

static uint64_t HwNow(void *context) {
  (void)context;
  return Clock;
}
static bool HwSend(void *context, uint8_t endpoint, uint64_t message) {
  static uint32_t n;

  (void)context;
  CHECK(Running);
  if (F.SendShut)
    return false;
  if (F.SendRefusals && ++n % F.SendRefusals == 0)
    return false;
  CHECK(ModelHead - ModelTail < QUEUE);
  ToModel[ModelHead++ % QUEUE] = (MAIL){endpoint, message};
  return true;
}
static bool HwReceive(void *context, uint8_t *endpoint, uint64_t *message) {
  (void)context;
  CHECK(Running); /* the block may be without power */
  if (F.Flood) {
    *endpoint = 2;
    *message = 5ull << 52 | 77;
    return true;
  }
  if (HostHead == HostTail)
    return false;
  *endpoint = ToHost[HostTail % QUEUE].Endpoint;
  *message = ToHost[HostTail++ % QUEUE].Message;
  return true;
}
static uint64_t HwWallClock(void *context) {
  (void)context;
  PASSIVE();
  return 1700000000000ull;
}
/* Everything the firmware knew is gone. */
static void PowerCycle(void) {
  Running = false;
  memset(&M, 0, sizeof(M));
  HostTail = HostHead;
  ModelTail = ModelHead;
}
static bool HwAllocate(void *context, size_t size, DCP_MEMORY *memory) {
  MEM *found;

  (void)context;
  PASSIVE();
  CHECK(size != 0 && size % 0x4000 == 0);
  if (Fires(FaultAllocate, &F.Allocations))
    return false;
  found = AddMemory(NextPhysical, size, false);
  NextPhysical += size + 0x4000;
  memory->Cpu = found->Cpu;
  memory->Physical = found->Physical;
  memory->Size = size;
  return true;
}
static void HwFree(void *context, const DCP_MEMORY *memory) {
  MEM *found = FindMemory(memory->Physical, memory->Size);

  (void)context;
  PASSIVE();
  CHECK(found != NULL && !found->Fixed && found->Cpu == memory->Cpu);
#ifdef ON_REGISTERS
  CHECK(Leads(&Backend.Firmware, memory->Physical, memory->Size) == 0);
  CHECK(Leads(&Backend.Piodma, memory->Physical, memory->Size) == 0);
  CheckForgotten(memory->Physical, memory->Size);
#else
  for (size_t i = 0; i < 512; i++)
    CHECK(!Map[i].Used || Map[i].Physical + Map[i].Size <= memory->Physical ||
          Map[i].Physical >= memory->Physical + memory->Size);
#endif
  free(found->Cpu);
  memset(found, 0, sizeof(*found));
}
static bool LinkPending;
static uint32_t LinkId;
static DCP_STATUS HwLink(void *context, const AXD_PHY_OP *op, uint32_t id) {
  (void)context;
  PASSIVE();
  CHECK(op->Kind != AxdPhyOpNone && id != LinkId);
  LinkId = id;
  if (Fires(FaultLink, &F.Links))
    return DcpInvalid;
  if (F.LinkLate) {
    CHECK(!LinkPending || F.LinkHold);
    LinkPending = true;
    return DcpBusy;
  }
  return DcpOk;
}

#ifdef ON_REGISTERS

static uint8_t *OsReserved(void *context, uint64_t physical, uint64_t size) {
  MEM *memory = FindMemory(physical, size);

  (void)context;
  PASSIVE();
  return memory != NULL && memory->Fixed
             ? memory->Cpu + (physical - memory->Physical)
             : NULL;
}
static void OsWait(void *context) {
  (void)context;
  PASSIVE();
}
static const DCP_OS_OPS Os = {HwNow,      HwWallClock, HwAllocate, HwFree,
                              OsReserved, HwLink,      OsWait,     FakePulse};

static bool ModelFull(void) {
  static uint32_t n;

  return F.SendShut || (F.SendRefusals && ++n % F.SendRefusals == 0);
}
static void ModelPut(uint8_t endpoint, uint64_t message) {
  CHECK(Running && ModelHead - ModelTail < QUEUE);
  ToModel[ModelHead++ % QUEUE] = (MAIL){endpoint, message};
}
/* The reset left these behind; they mean nothing any more. */
static uint32_t OldMail;
static bool ModelPeek(uint8_t *endpoint, uint64_t *message, bool take) {
  /* Halted without a reset, the mailbox keeps what is in it. */
  if (!Running && HostHead == HostTail) {
    CHECK(Level == 0);
    *endpoint = 0x37;
    *message = 2 | 2u << 8 | 1u << 6;
    OldMail -= take && OldMail;
    return OldMail + take != 0;
  }
  if (F.Flood) {
    *endpoint = 2;
    *message = 5ull << 52 | 77;
    return true;
  }
  if (HostHead == HostTail)
    return false;
  *endpoint = ToHost[HostTail % QUEUE].Endpoint;
  *message = ToHost[HostTail % QUEUE].Message;
  HostTail += take;
  return true;
}
static void PowerCycleWithMail(void) {
  PowerCycle();
  OldMail = 3;
}
static void ModelRun(void) {
  CHECK(OldMail == 0);
  Running = true;
}
static bool StuckFault(void) { return Fires(FaultUnmap, &F.Unmaps); }
static bool ResetFault(void) { return Fires(FaultReset, &F.Resets); }

static void NewMachine(DCP_CORE *core) {
  DCP_BACKEND_CONFIG config;

  BootFirmware();
  PowerCycle();
  FakeFull = ModelFull;
  FakePut = ModelPut;
  FakePeek = ModelPeek;
  FakeReset = PowerCycleWithMail;
  FakeRun = ModelRun;
  FakeStuck = StuckFault;
  FakeIgnoreReset = ResetFault;
  config = FakeConfig(&Os);
  F.Kind = FaultNone;
  CHECK(DcpBackendInit(&Backend, &config) == DcpOk);
  DcpCoreInit(core, DcpHwT8103External.Pipe, &DcpBackendOps, &Backend);
}

#else

static DCP_STATUS HwReset(void *context) {
  (void)context;
  PASSIVE();
  if (Fires(FaultReset, &F.Resets))
    return DcpInvalid;
  PowerCycle();
  return DcpOk;
}
static DCP_STATUS HwStart(void *context) {
  (void)context;
  PASSIVE();
  CHECK(!Running);
  if (Fires(FaultStart, &F.Starts))
    return DcpInvalid;
  Running = true;
  return DcpOk;
}
static DCP_STATUS HwMap(void *context, DCP_SPACE space, uint64_t physical,
                        uint64_t size, uint64_t alignment, uint64_t *address) {
  (void)context;
  PASSIVE();
  CHECK(size != 0 && size % 0x4000 == 0);
  if (physical % 0x4000 != 0)
    return DcpUnsupported;
  if (Fires(FaultMap, &F.Maps))
    return DcpInvalid;
  if (*address == 0) {
    NextAddress = (NextAddress + alignment - 1) / alignment * alignment;
    *address = NextAddress;
    NextAddress += size + 0x4000;
  }
  CHECK(FindMapping(space, *address, 1) == NULL);
  for (size_t i = 0; i < 512; i++)
    if (!Map[i].Used) {
      Map[i] = (MAPPING){true, space, *address, physical, size};
      return DcpOk;
    }
  CHECK(false && "too many mappings");
  return DcpInvalid;
}
static DCP_STATUS HwUnmap(void *context, DCP_SPACE space, uint64_t address,
                          uint64_t size) {
  MAPPING *map = FindMapping(space, address, size);

  (void)context;
  PASSIVE();
  CHECK(map != NULL && map->Address == address && map->Size == size);
  if (Fires(FaultUnmap, &F.Unmaps))
    return DcpInvalid;
  map->Used = false;
  return DcpOk;
}
static uint8_t *HwResolve(void *context, uint64_t address, size_t size) {
  (void)context;
  PASSIVE();
  return address == FIRMWARE_BUFFER && size <= sizeof(FirmwareText)
             ? FirmwareText
             : NULL;
}
static bool HwRegister(void *context, uint32_t index, uint64_t *physical,
                       uint64_t *size) {
  (void)context;
  if (index >= 7)
    return false;
  *physical = REG_BASE + index * 0x1000000ull;
  *size = index == 0 ? 0x118000 : 0x4000;
  return true;
}

static const DCP_HW_OPS Ops = {
    .Now = HwNow,           .Send = HwSend,         .Receive = HwReceive,
    .WallClock = HwWallClock, .Reset = HwReset,     .StartCpu = HwStart,
    .Allocate = HwAllocate, .Free = HwFree,         .Map = HwMap,
    .Unmap = HwUnmap,       .Resolve = HwResolve,   .Register = HwRegister,
    .Link = HwLink,
};

static void NewMachine(DCP_CORE *core) {
  for (size_t i = 0; i < MEMS; i++)
    free(Mem[i].Cpu);
  memset(Mem, 0, sizeof(Mem));
  memset(Map, 0, sizeof(Map));
  PowerCycle();
  DcpCoreInit(core, &DcpPipeT8103External, &Ops, NULL);
}

#endif

/* ---- the caller ------------------------------------------------------------ */

#define MAX_COOKIES 4096u
static DCP_CORE Core;
static struct {
  uint32_t Requests, JobsDone;
  uint32_t Accepted, Done, Retired, Shown, Invalid;
  uint8_t Seen[MAX_COOKIES]; /* 1 accepted, 2 done, 3 retired */
  DCP_STATUS JobStatus[16];
  uint32_t JobValue[16];
  uint32_t Failure, HotPlugs, Modes, Edids, Ready;
  bool Unplugged;
} H;

static void Events(void) {
  DCP_EVENT e;

  while (DcpCoreNextEvent(&Core, &e)) {
    switch (e.Kind) {
    case DcpEventReady:
      H.Ready++;
      break;
    case DcpEventFailed:
      CHECK(H.Failure == 0 && e.Value != 0);
      H.Failure = e.Value;
      break;
    case DcpEventJobDone:
      H.JobsDone++;
      H.JobStatus[e.Job] = e.Status;
      H.JobValue[e.Job] = e.Value;
      break;
    case DcpEventHotPlug:
      H.HotPlugs++;
      break;
    case DcpEventModes:
      H.Modes++;
      break;
    case DcpEventEdid:
      H.Edids++;
      break;
    case DcpEventFrameDone:
      CHECK(e.Cookie < MAX_COOKIES && H.Seen[e.Cookie] == 1);
      H.Seen[e.Cookie] = 2;
      H.Done++;
      H.Shown += e.Status == DcpOk;
      H.Invalid += e.Status == DcpInvalid;
      break;
    case DcpEventFrameRetired:
      CHECK(e.Cookie < MAX_COOKIES && H.Seen[e.Cookie] == 2);
      H.Seen[e.Cookie] = 3;
      H.Retired++;
      /* The address of a frame is its cookie times 1 MiB. */
      CHECK(!Running || Damaged() || M.Scanout != e.Cookie << 20);
      for (uint32_t i = 0; Running && !Damaged() && i < M.SwapCount; i++)
        CHECK(M.Swap[i].Address != e.Cookie << 20);
      break;
    default:
      break;
    }
  }
}

/* Runs until nothing happens any more, or until the time is over. */
static void Pump(uint64_t limit) {
  uint64_t end = Clock + limit;
  uint32_t guard = 0;

  for (;;) {
    bool busy = ModelStep();
    uint64_t next;

    CHECK(++guard < 200000);
    if (F.Hit && !H.Unplugged && F.Kind == FaultUnplug &&
        Core.State == DcpCoreReady && Core.Connected) {
      H.Unplugged = true;
      CHECK(DcpCoreDisconnect(&Core) == DcpOk);
      H.Requests++;
    }
    if (F.Hit && !H.Unplugged && F.Kind == FaultHotplug && M.Shared) {
      H.Unplugged = true;
      QueueHotplug(0);
      busy = true;
    }
    busy |= HostHead != HostTail;
    while (!DcpCoreInterrupt(&Core))
      DcpCoreRun(&Core, true);
    if (LinkPending && !F.LinkHold) {
      LinkPending = false;
      DcpCoreLinkDone(&Core, LinkId + 1, DcpOk); /* not ours: no effect */
      DcpCoreLinkDone(&Core, LinkId, DcpOk);
      busy = true;
    }
    if (F.Isr) {
      Level = 1;
      next = DcpCoreRun(&Core, false);
      Level = 0;
      if (Core.NeedPassive && F.WorkerDelay && Core.State == DcpCoreReady) {
        /* Everything else goes on while the worker thread has to wait. */
        for (uint32_t i = 0; i < 4 && Running && !M.Dead; i++) {
          Clock += F.WorkerDelay / 4;
          ModelStep();
          CHECK(DcpCoreInterrupt(&Core));
          Level = 1;
          next = DcpCoreRun(&Core, false);
          Level = 0;
          CHECK(Core.NeedPassive && (next == 0 || next > Clock));
        }
      }
      if (Core.NeedPassive)
        next = DcpCoreRun(&Core, true);
    } else {
      next = DcpCoreRun(&Core, true);
    }
    CHECK(!Core.NeedPassive);
    Events();
    CHECK(Core.Port.UnhandledCalls <= 4);
    if (busy || ModelHead != ModelTail)
      if (Running && !M.Dead)
        continue;
    if (Clock >= end)
      return;
    /* Nothing to do now: go to the next time that matters. */
    if (SwapReady() && Running && !M.Dead &&
        (next == 0 || M.Swap[0].Due < next))
      next = M.Swap[0].Due;
    if (M.LateDue != 0 && Running && !M.Dead && (next == 0 || M.LateDue < next))
      next = M.LateDue;
    if (M.Deep == 3 && (next == 0 || M.DeepDue < next))
      next = M.DeepDue;
    if (next == 0)
      return;
    CHECK(next <= Clock + 10000 * MS);
    if (next > end)
      next = end;
    Clock = next > Clock ? next : Clock + 1;
  }
}

static DCP_FRAME FrameOf(uint64_t cookie, uint32_t width, uint32_t height) {
  DCP_FRAME frame;

  memset(&frame, 0, sizeof(frame));
  frame.Layers[0].Address = cookie << 20;
  frame.Layers[0].Format = DCP_FORMAT_BGRA8;
  frame.Layers[0].Width = width;
  frame.Layers[0].Height = height;
  frame.Layers[0].Stride = (width * 4 + 63) & ~63u;
  frame.Layers[0].Source = (DCP_RECT){0, 0, width, height};
  frame.Layers[0].Target = frame.Layers[0].Source;
  return frame;
}

static uint64_t Cookie;

static void Present(uint32_t count, uint64_t gap) {
  for (uint32_t i = 0; i < count; i++) {
    DCP_FRAME frame = FrameOf(Cookie + 1, Core.ScreenWidth, Core.ScreenHeight);
    DCP_STATUS status;

    CHECK(Cookie + 2 < MAX_COOKIES);
    status = DcpCorePresent(&Core, &frame, Cookie + 1);
    if (status == DcpOk) {
      Cookie++;
      H.Seen[Cookie] = 1;
      H.Accepted++;
    } else {
      CHECK(status == DcpBusy);
    }
    Pump(gap);
  }
}

static void Ask(DCP_STATUS status) {
  if (status == DcpOk)
    H.Requests++;
  else
    CHECK(Core.State != DcpCoreReady || status == DcpBusy || F.Hit);
}

/* Picks a mode as the driver will do it. */
static void Mode(uint32_t which) {
  static uint32_t index[DCP_MAX_TIMINGS];
  DCP_MODE_LIST list;
  const DCP_TIMING *timing;
  const DCP_COLOR *color;

  if (Core.State != DcpCoreReady || Core.TimingCount == 0)
    return;
  DcpBuildModeList(Core.Timings, Core.TimingCount, &Core.Row->Modes, index,
                   &list);
  if (list.Count == 0)
    return;
  timing = &Core.Timings[index[(list.Preferred + which) % list.Count]];
  color = DcpFindColor(timing, 8, DCP_EOTF_SDR);
  CHECK(color != NULL);
  Ask(DcpCoreSetMode(&Core, timing->Id, color->Id));
}

/* The whole life of a display.  Stops where the core fails. */
static void Life(void) {
  memset(&H, 0, sizeof(H));
  Cookie = 0;
  LinkPending = false;
  if (DcpCoreStart(&Core) != DcpOk)
    return;
  Pump(20000 * MS);
  if (Core.State != DcpCoreReady)
    return;
  CHECK(DcpCorePresent(&Core, &(DCP_FRAME){0}, 1) == DcpBusy);
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCoreReadEdid(&Core));
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  Present(5, 40 * MS); /* one after the other */
  Present(9, 5 * MS);  /* faster than the screen */
  Pump(200 * MS);
  Mode(3);
  Present(2, 0); /* refused: the mode is being set */
  Pump(20000 * MS);
  Present(6, 7 * MS);
  if (!H.Unplugged) {
    Ask(DcpCoreDisconnect(&Core));
    Present(1, 0);
    Pump(3000 * MS);
  }
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCoreReadEdid(&Core));
  Mode(0);
  Pump(20000 * MS);
  Present(4, 10 * MS);
  Ask(DcpCorePowerOff(&Core));
  Ask(DcpCorePowerOn(&Core));
  Mode(1);
  Pump(40000 * MS);
  Present(3, 10 * MS);
  Ask(DcpCoreStop(&Core));
  Ask(DcpCoreReadEdid(&Core)); /* behind the stop: must still be answered */
  Pump(20000 * MS);
}

static void Finish(void) {
  DCP_CORE_STATE before = Core.State;
  DCP_STATUS status;

  /* Nothing may be left waiting for ever. */
  CHECK(before == DcpCoreFailed || before == DcpCoreStopped ||
        (before == DcpCoreOff && F.Hit)); /* the first reset was refused */
  status = DcpCoreReset(&Core);
  Events();
  if (status != DcpOk) {
    CHECK(Core.State == DcpCorePoisoned);
    CHECK(DcpCoreStart(&Core) != DcpOk);
    CHECK(!DcpCoreInterrupt(&Core)); /* the caller has to mask the line */
    /* Nobody waits for ever, but the memory stays. */
    CHECK(H.JobsDone == H.Requests);
    CHECK(H.Done == H.Accepted && H.Retired <= H.Accepted);
    return;
  }
  CHECK(Core.State == DcpCoreOff);
  CHECK(!DcpCoreInterrupt(&Core)); /* and must not touch the mailbox */
  CHECK(Settled());
  CHECK(H.JobsDone == H.Requests);
  CHECK(H.Done == H.Accepted && H.Retired == H.Accepted);
}

static void Clean(void) {
  DCP_EVENT e;

  Life();
  CHECK(Core.State == DcpCoreStopped && H.Failure == 0);
  CHECK(H.Ready == 1 && H.Edids >= 1 && H.Modes >= 2 && H.HotPlugs >= 2);
  CHECK(H.JobStatus[DcpJobConnect] == DcpOk && H.JobValue[DcpJobConnect] == 2);
  CHECK(H.JobStatus[DcpJobSetMode] == DcpOk);
  CHECK(H.JobStatus[DcpJobStop] == DcpOk);
  CHECK(H.Invalid == 0); /* no frame was given up */
  /* With a late worker one is refused: the mode set still runs. */
  CHECK(H.Shown >= 15 && H.Accepted >= (F.WorkerDelay ? 27u : 28u));
  CHECK(Core.EdidSize == EdidSize && !memcmp(Core.Edid, EdidData, EdidSize));
  CHECK(Core.UnknownCallbacks == 1 && Core.LastUnknown == 777);
  CHECK(Core.Attributes.NativeWidth == 3440);
  Finish();
  CHECK(!DcpCoreNextEvent(&Core, &e));
}

#ifdef ON_REGISTERS
#define STEP 7u /* the places between are covered by the other build */
#else
#define STEP 1u
#endif

static uint32_t Sweep(FAULT kind, const char *name, uint32_t step) {
  uint32_t n, failed = 0;
  char where[80];

  for (n = 1;; n += step) {
    memset(&F, 0, sizeof(F));
    F.Kind = kind;
    F.At = n;
    F.Isr = n & 1;
    F.LinkLate = n & 2;
    F.SendRefusals = n % 5 == 0 ? 3 : 0;
    snprintf(where, sizeof(where), "%s %u", name, n);
    Where = where;
    Life();
    if (Core.State == DcpCoreReady) { /* a request was lost with the fault */
      Ask(DcpCoreStop(&Core));
      Pump(20000 * MS);
    }
    failed += H.Failure != 0;
    Finish();
    if (!F.Hit) {
      CHECK(H.Failure == 0);
      break;
    }
    if (Core.State == DcpCorePoisoned) {
      CHECK(kind == FaultReset || kind == FaultUnmap);
      NewMachine(&Core);
    }
    /* The same core works again after the fault. */
    if (n % 5 == 1) {
      memset(&F, 0, sizeof(F));
      Clean();
    }
  }
  printf("%s: %u places, step %u, %u ended in a reset\n", name, n - 1, step,
         failed);
  Where = "";
  return n - 1;
}

/* ---- single stories ------------------------------------------------------- */

static void Ready(void) {
  memset(&H, 0, sizeof(H));
  Cookie = 0;
  LinkPending = false;
  CHECK(DcpCoreStart(&Core) == DcpOk);
  Pump(20000 * MS);
  CHECK(Core.State == DcpCoreReady);
}

/* An optional endpoint wakes up when the core already runs in DPCs. */
static void LateEndpoint(void) {
  Where = "late endpoint";
  memset(&F, 0, sizeof(F));
  F.Kind = FaultLate;
  F.Isr = true;
  Life();
  CHECK(Core.State == DcpCoreStopped && H.Failure == 0 && H.Edids == 2);
  Finish();
}

/* The answer of the port driver to a request from before a reset. */
static void OldLinkAnswer(void) {
  DCP_ENDPOINT *link = NULL;
  uint32_t old;

  Where = "old link answer";
  memset(&F, 0, sizeof(F));
  F.LinkLate = F.LinkHold = true;
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(500 * MS);
  CHECK(LinkPending);
  old = LinkId;
  CHECK(DcpCoreReset(&Core) == DcpOk);
  Events();
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(500 * MS);
  for (uint32_t i = 0; i < DCP_MAX_ENDPOINTS; i++)
    if (Core.Endpoints[i].Row && Core.Endpoints[i].Row->Role == DcpRoleLink)
      link = &Core.Endpoints[i];
  CHECK(LinkPending && LinkId != old && link && link->ApWaitsLink);
  DcpCoreLinkDone(&Core, old, DcpOk);
  CHECK(link->ApWaitsLink);
  F.LinkHold = false;
  Pump(5000 * MS);
  CHECK(H.JobStatus[DcpJobConnect] == DcpOk && H.JobValue[DcpJobConnect] == 2);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
}

/* A mode that was chosen for the monitor before must not reach the next. */
static void ModeAcrossReplug(void) {
  DCP_FRAME frame;
  DCP_TIMING timing;
  uint32_t hotPlugs;

  Where = "mode across replug";
  memset(&F, 0, sizeof(F));
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  Present(2, 40 * MS);
  frame = FrameOf(Cookie + 1, Core.ScreenWidth, Core.ScreenHeight);
  CHECK(M.ModeCalls == 1 && H.JobStatus[DcpJobSetMode] == DcpOk);
  Ask(DcpCoreReadEdid(&Core));
  Mode(3);
  Ask(DcpCoreDisconnect(&Core));
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(20000 * MS);
  CHECK(H.JobStatus[DcpJobSetMode] == DcpEmpty && M.ModeCalls == 1);
  CHECK(H.JobStatus[DcpJobReadEdid] == DcpEmpty && Core.EdidSize == 0);
  CHECK(DcpCorePresent(&Core, &frame, Cookie + 1) == DcpBusy);
  Mode(0);
  Pump(20000 * MS);
  CHECK(H.JobStatus[DcpJobSetMode] == DcpOk && M.ModeCalls == 2);
  Present(2, 40 * MS);

  /* The list of the next monitor arrives damaged: no list, not the old one. */
  timing = Core.Timings[0];
  Ask(DcpCoreDisconnect(&Core));
  CHECK(Core.TimingCount == 0 && Core.Attributes.NativeWidth == 0);
  Pump(3000 * MS);
  F.BadList = true;
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  F.BadList = false;
  CHECK(Core.TimingCount == 0);
  Ask(DcpCoreSetMode(&Core, timing.Id, timing.Colors[0].Id));
  Pump(20000 * MS);
  CHECK(H.JobStatus[DcpJobSetMode] == DcpInvalid && M.ModeCalls == 2);

  /* The firmware reports the unplug while the request waits for a frame. */
  Ask(DcpCoreDisconnect(&Core));
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Mode(0);
  Pump(20000 * MS);
  CHECK(M.ModeCalls == 3);
  Present(1, 40 * MS);
  M.NoSwaps = true;
  Present(1, 5 * MS);
  Mode(1);
  hotPlugs = H.HotPlugs;
  QueueHotplug(0);
  Pump(20000 * MS);
  CHECK(H.HotPlugs == hotPlugs + 1 && M.ModeCalls == 3);
  CHECK(H.JobStatus[DcpJobSetMode] == DcpEmpty);

  /* A new list of the same monitor arrives damaged. */
  CHECK(Core.TimingCount != 0);
  F.BadList = true;
  QueueProperty("TimingElements", TimingsSize);
  Pump(1000 * MS);
  CHECK(Core.TimingCount == 0);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
}

static void TwoCallbacks(void) {
  Where = "two callbacks";
  memset(&F, 0, sizeof(F));
  Ready();
  M.Deep = 1;
  DeepSay(3, "602D");
  Pump(100 * MS);
  CHECK(M.Deep == 0 && Core.State == DcpCoreReady && Core.NestDepth == 0);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
}

/* The processor had no time for us, and the answer is behind much other mail. */
static void StalledHost(void) {
  DCP_FRAME frame;

  Where = "stalled host";
  memset(&F, 0, sizeof(F));
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  frame = FrameOf(++Cookie, Core.ScreenWidth, Core.ScreenHeight);
  CHECK(DcpCorePresent(&Core, &frame, Cookie) == DcpOk);
  H.Seen[Cookie] = 1;
  H.Accepted++;
  DcpCoreRun(&Core, true);
  CHECK(Core.FrameState == DcpFrameStarting);
  for (uint32_t i = 0; i < 40; i++)
    Say(2, 5ull << 52 | 77);
  ModelStep();
  CHECK(DcpCoreInterrupt(&Core));
  Clock += 700 * MS;
  Pump(1000 * MS);
  CHECK(Core.State == DcpCoreReady && H.Shown == 1);

  /* The firmware waits for a callback that only the late worker can answer;
   * after that it needs its own time for the frame. */
  frame = FrameOf(++Cookie, Core.ScreenWidth, Core.ScreenHeight);
  CHECK(DcpCorePresent(&Core, &frame, Cookie) == DcpOk);
  H.Seen[Cookie] = 1;
  H.Accepted++;
  DcpCoreRun(&Core, true);
  CHECK(Core.FrameState == DcpFrameStarting);
  Queue(209, 3, 0, 8);
  NextCallback();
  CHECK(DcpCoreInterrupt(&Core));
  Level = 1;
  DcpCoreRun(&Core, false);
  Level = 0;
  CHECK(Core.NeedPassive);
  Clock += 700 * MS;
  DcpCoreRun(&Core, true);
  CHECK(Core.State == DcpCoreReady && Core.FrameState == DcpFrameStarting);
  Pump(1000 * MS);
  CHECK(Core.State == DcpCoreReady && H.Shown == 2);

  /* A request waits 900 ms for the channel.  Its answer may still take the
   * full second after that. */
  M.DeepDelay = 900 * MS;
  M.Deep = 1;
  DeepSay(3, "602D");
  Pump(1);
  CHECK(M.Deep == 3);
  Ask(DcpCorePowerOff(&Core));
  DcpCoreRun(&Core, true);
  CHECK(!Core.StepSent);
  Clock = M.DeepDue;
  ModelStep();
  CHECK(M.Deep == 4 && DcpCoreInterrupt(&Core));
  DcpCoreRun(&Core, true);
  CHECK(Core.StepSent);
  Clock += 700 * MS;
  DcpCoreRun(&Core, true);
  CHECK(Core.State == DcpCoreReady);
  Pump(20000 * MS);
  CHECK(M.Deep == 0 && H.JobStatus[DcpJobPowerOff] == DcpOk && !Core.Powered);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
}

/* The mailbox to the firmware is full for a while: answers that wait behind other
 * mail still count.  Then it is full for ever. */
static void ShutMailbox(void) {
  DCP_FRAME frame;
  uint64_t start;

  Where = "shut mailbox";
  memset(&F, 0, sizeof(F));
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  frame = FrameOf(++Cookie, Core.ScreenWidth, Core.ScreenHeight);
  CHECK(DcpCorePresent(&Core, &frame, Cookie) == DcpOk);
  H.Seen[Cookie] = 1;
  H.Accepted++;
  DcpCoreRun(&Core, true);
  CHECK(Core.FrameState == DcpFrameStarting);
  for (uint32_t i = 0; i < 40; i++)
    Say(2, 5ull << 52 | 77);
  ModelStep();
  CHECK(DcpCoreInterrupt(&Core));
  F.SendShut = true;
  Clock += 700 * MS; /* the deadline of the frame has passed */
  for (uint32_t i = 0; i < 100; i++) {
    DcpCoreRun(&Core, true);
    CHECK(Core.State == DcpCoreReady && Core.InTail != Core.InHead);
    Clock += MS;
  }
  /* We were away for long: that is not the firmware's fault. */
  Clock += 5000 * MS;
  DcpCoreRun(&Core, true);
  CHECK(Core.State == DcpCoreReady);
  F.SendShut = false;
  Pump(1000 * MS);
  CHECK(Core.State == DcpCoreReady && H.Shown == 1);

  /* The same with an empty inbox: the time of the frame has not begun. */
  frame = FrameOf(++Cookie, Core.ScreenWidth, Core.ScreenHeight);
  CHECK(DcpCorePresent(&Core, &frame, Cookie) == DcpOk);
  H.Seen[Cookie] = 1;
  H.Accepted++;
  F.SendShut = true;
  for (uint32_t i = 0; i < 700; i++) {
    DcpCoreRun(&Core, true);
    CHECK(Core.State == DcpCoreReady && Core.InTail == Core.InHead);
    Clock += MS;
  }
  F.SendShut = false;
  Pump(400 * MS);
  CHECK(Core.State == DcpCoreReady && H.Shown == 2);

  /* For ever, and the inbox is full as well. */
  F.SendShut = F.Flood = true;
  Ask(DcpCorePowerOff(&Core));
  start = Clock;
  while (Clock < start + 5000 * MS && Core.State == DcpCoreReady) {
    (void)DcpCoreInterrupt(&Core);
    (void)DcpCoreRun(&Core, true);
    Clock += MS;
  }
  F.SendShut = F.Flood = false;
  F.Hit = true;
  Events();
  CHECK(Core.State == DcpCoreFailed && Clock > start + 900 * MS &&
        Clock < start + 1100 * MS);
  Finish();
}

/* What the firmware still says about the first monitor does not count when it is
 * unplugged, nor when the next one is there already. */
static void FastReplug(void) {
  for (uint32_t story = 0; story < 4; story++) {
    uint32_t hotPlugs, lists, first, end;

    Where = "fast replug";
    memset(&F, 0, sizeof(F));
    Ready();
    Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
    Pump(3000 * MS);
    CHECK(Core.TimingCount != 0 && Core.Attributes.NativeWidth != 0);
    first = M.QueueHead;
    if (story != 3)
      QueueProperty("TimingElements", TimingsSize);
    if (story == 0 || story == 3)
      QueueProperty("DisplayAttributes", AttributesSize);
    if (story == 0)
      QueueHotplug(1);
    if (story == 2)
      QueueHotplug(0);
    end = M.QueueHead;
    /* It has said nothing yet, or the beginning, or all but the end. */
    if (story == 1)
      first++;
    if (story == 2) /* the last part is under way */
      first = end - 3;
    while (M.QueueTail != first) {
      ModelStep();
      CHECK(DcpCoreInterrupt(&Core));
      DcpCoreRun(&Core, true);
    }
    Events();
    hotPlugs = H.HotPlugs;
    lists = Core.OldLists;
    Ask(DcpCoreDisconnect(&Core));
    if (story != 0)
      Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
    while ((int32_t)(M.QueueTail - end) < 0) {
      CHECK(Core.TimingCount == 0 && Core.Attributes.NativeWidth == 0);
      ModelStep();
      CHECK(DcpCoreInterrupt(&Core));
      DcpCoreRun(&Core, true);
    }
    CHECK(Core.TimingCount == 0 && Core.Attributes.NativeWidth == 0);
    CHECK(Core.OldLists == lists + (story != 3));
    Events();
    if (story == 2) /* "unplugged" is about the first one */
      CHECK(H.HotPlugs == hotPlugs);
    if (story == 0) {
      Pump(100 * MS);
      CHECK(H.HotPlugs == hotPlugs); /* we unplugged it ourselves */
      Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
    }
    Pump(5000 * MS);
    CHECK(Core.TimingCount != 0 && Core.Attributes.NativeWidth != 0);
    Ask(DcpCoreStop(&Core));
    Pump(20000 * MS);
    Finish();
  }
}

/* Plugged, unplugged and plugged before the first request has been handled: only
 * the last one counts. */
static void PluggedTwice(void) {
  uint32_t first;

  Where = "plugged twice";
  memset(&F, 0, sizeof(F));
  Ready();
  first = M.QueueHead;
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Ask(DcpCoreDisconnect(&Core));
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  /* The answer to the first request arrives while the second one is handled. */
  while (Core.JobCount > 1 || M.QueueTail == first) {
    CHECK(Core.TimingCount == 0 && Core.Attributes.NativeWidth == 0);
    if (M.QueueHead == first)
      CHECK(Core.JobCount > 1);
    ModelStep();
    CHECK(DcpCoreInterrupt(&Core));
    if (DcpCoreRun(&Core, true) > Clock)
      Clock += MS;
  }
  while (M.QueueTail - first < 3) { /* start, part and end of the attributes */
    ModelStep();
    CHECK(DcpCoreInterrupt(&Core));
    DcpCoreRun(&Core, true);
  }
  CHECK(Core.Attributes.NativeWidth == 0);
  Pump(5000 * MS);
  CHECK(Core.TimingCount != 0 && Core.Attributes.NativeWidth != 0);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
}

/* A request that cannot be met is refused, and nothing else happens. */
static void RefusedMap(void) {
  CALLBACK *c;

  Where = "refused map";
  memset(&F, 0, sizeof(F));
  Ready();
  c = Queue(452, 0, 0x18, 0x14);
  DcpPut64(c->In, REG_BASE + 0x1000);
  DcpPut64(c->In + 8, 0x1000);
  Pump(100 * MS);
  CHECK(M.QueueTail == M.QueueHead && Core.State == DcpCoreReady);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
}

/* A frame waits for the channel, but the callback on it never ends, and no
 * request is there whose time could run out. */
static void EndlessCallback(void) {
  uint64_t start;
  DCP_FRAME frame;

  Where = "endless callback";
  memset(&F, 0, sizeof(F));
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  M.DeepDelay = 9000 * MS;
  M.Deep = 1;
  DeepSay(3, "602D");
  Pump(1);
  CHECK(M.Deep == 3);
  start = Clock;
  frame = FrameOf(++Cookie, Core.ScreenWidth, Core.ScreenHeight);
  CHECK(DcpCorePresent(&Core, &frame, Cookie) == DcpOk);
  H.Seen[Cookie] = 1;
  H.Accepted++;
  while (Clock < start + 5000 * MS && Core.State == DcpCoreReady) {
    (void)DcpCoreRun(&Core, true);
    Clock += MS;
  }
  F.Hit = true;
  Events();
  CHECK(Core.State == DcpCoreFailed && Clock > start + 900 * MS &&
        Clock < start + 1100 * MS);
  Finish();
}

/* A call that is never answered must be noticed in a flood, too. */
static void SilentFlood(void) {
  Where = "silent flood";
  memset(&F, 0, sizeof(F));
  Ready();
  F.Flood = true;
  Ask(DcpCorePowerOn(&Core));
  for (uint32_t i = 0; i < 2000 && Core.State == DcpCoreReady; i++) {
    (void)DcpCoreInterrupt(&Core);
    (void)DcpCoreRun(&Core, true);
    ModelTail = ModelHead;
    Clock += MS;
  }
  F.Flood = false;
  F.Hit = true;
  Events();
  CHECK(Core.State == DcpCoreFailed);
  Finish();
}

/* A reset that is refused while pictures are shown and on their way: all of them
 * end, but the memory of those that the hardware may read is never retired. */
static void PoisonWithFrames(void) {
  size_t kept;

  Where = "poison with frames";
  memset(&F, 0, sizeof(F));
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  Present(3, 40 * MS);
  Present(2, 2 * MS);
  CHECK(H.Accepted == 5 && H.Done < 5);
  kept = Allocated();
  F.Kind = FaultReset;
  F.At = 1;
  CHECK(DcpCoreReset(&Core) == DcpInvalid && Core.State == DcpCorePoisoned);
  Events();
  CHECK(H.Done == 5 && H.JobsDone == H.Requests);
  CHECK(H.Retired >= 2 && H.Retired <= 3); /* before; and one never sent */
  CHECK(Allocated() == kept);
  CHECK(DcpCoreReset(&Core) == DcpInvalid && DcpCoreStart(&Core) != DcpOk);
  Events();
  CHECK(H.Done == 5 && Allocated() == kept);
  NewMachine(&Core);
}

/* Power off without a cable: no blank picture, so no proof for the last frame.
 * It retires with the reset. */
static void PowerOffWithoutProof(void) {
  Where = "power off without proof";
  memset(&F, 0, sizeof(F));
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  Present(3, 40 * MS);
  CHECK(H.Retired == 2);
  Ask(DcpCoreDisconnect(&Core));
  Ask(DcpCorePowerOff(&Core));
  Pump(20000 * MS);
  CHECK(H.JobStatus[DcpJobPowerOff] == DcpOk && H.Done == 3 && H.Retired == 2);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
  CHECK(H.Retired == 3);

  /* With a cable the blank picture is the proof. */
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  Present(3, 40 * MS);
  Ask(DcpCorePowerOff(&Core));
  Pump(20000 * MS);
  CHECK(H.Retired == 3);
  /* The numbers start again and pass that of the blank picture. */
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  Present(6, 40 * MS);
  CHECK(H.Shown == 9 && H.Invalid == 0 && H.Retired == 8);
  Ask(DcpCorePowerOff(&Core));
  /* The same with a frame that is still held from before. */
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  Present(1, 40 * MS);
  Ask(DcpCoreDisconnect(&Core));
  Ask(DcpCorePowerOff(&Core));
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Ask(DcpCorePowerOn(&Core));
  Pump(20000 * MS);
  Mode(0);
  Pump(20000 * MS);
  CHECK(H.Retired == 9);
  Present(2, 40 * MS);
  CHECK(H.Shown == 12 && H.Invalid == 0 && H.Retired == 11);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
}

/* A black picture ends like a frame and frees what was on the screen. */
static void BlackPicture(void) {
  Where = "black picture";
  memset(&F, 0, sizeof(F));
  Ready();
  Ask(DcpCoreConnect(&Core, 1, 2, 0x1e));
  Pump(3000 * MS);
  Ask(DcpCorePowerOn(&Core));
  Mode(0);
  Pump(20000 * MS);
  Present(3, 40 * MS);
  CHECK(H.Shown == 3 && H.Retired == 2);
  CHECK(DcpCorePresent(&Core, NULL, ++Cookie) == DcpOk);
  H.Seen[Cookie] = 1;
  H.Accepted++;
  Pump(40 * MS);
  CHECK(H.Shown == 4 && H.Retired == 3 && M.Scanout == 0);
  CHECK(Core.ModeValid && Core.Powered); /* the monitor stays on */
  Present(2, 40 * MS);
  CHECK(H.Shown == 6 && H.Retired == 5 && M.Scanout == Cookie << 20);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
}

/* The firmware sends without end: each run is short and the core lives. */
static void Flood(void) {
  Where = "flood";
  memset(&F, 0, sizeof(F));
  Ready();
  F.Flood = true;
  for (uint32_t i = 0; i < 1000; i++) {
    uint32_t before = Core.InTail;
    uint64_t next;

    CHECK(!DcpCoreInterrupt(&Core)); /* full: the caller masks the line */
    Level = 1;
    next = DcpCoreRun(&Core, false);
    Level = 0;
    CHECK(next != 0 && next <= Clock + MS && !Core.NeedPassive);
    CHECK(Core.InTail != before && Core.InTail - before <= 256);
    CHECK(Core.State == DcpCoreReady);
    ModelTail = ModelHead; /* the echoes */
  }
  F.Flood = false;
  Pump(1000 * MS);
  Ask(DcpCoreStop(&Core));
  Pump(20000 * MS);
  Finish();
}

static uint8_t *Load(const char *path, size_t *size) {
  FILE *f = fopen(path, "rb");
  uint8_t *data;

  CHECK(f != NULL);
  fseek(f, 0, SEEK_END);
  *size = (size_t)ftell(f);
  rewind(f);
  data = malloc(*size);
  CHECK(data != NULL && fread(data, 1, *size, f) == *size);
  fclose(f);
  return data;
}

int main(int argc, char **argv) {
  if (argc != 6)
    return 2;
  Timings = Load(argv[1], &TimingsSize);
  Attributes = Load(argv[2], &AttributesSize);
  EdidData = Load(argv[3], &EdidSize);
  LinkService = Load(argv[4], &LinkSize);
  AvService = Load(argv[5], &AvSize);
  NewMachine(&Core);
  Where = "clean";
  Clean();
  F.Isr = true;
  Where = "clean, interrupt level";
  Clean();
  F.SendRefusals = 2;
  F.LinkLate = true;
  Where = "clean, slow mailbox and link";
  Clean();
  memset(&F, 0, sizeof(F));
  F.Isr = true;
  F.WorkerDelay = 1600 * MS;
  Where = "late worker";
  Clean();
  LateEndpoint();
  OldLinkAnswer();
  ModeAcrossReplug();
  TwoCallbacks();
  SilentFlood();
  StalledHost();
  ShutMailbox();
  FastReplug();
  PluggedTwice();
  RefusedMap();
  EndlessCallback();
  PoisonWithFrames();
  PowerOffWithoutProof();
  BlackPicture();
  Flood();
  Where = "";
  memset(&F, 0, sizeof(F));
  Sweep(FaultAllocate, "allocate", 1);
  Sweep(FaultUnmap, "unmap", 1);
  Sweep(FaultReset, "reset", 1);
  Sweep(FaultLink, "link", 1);
  Sweep(FaultRefuseStart, "refused start", 1);
  Sweep(FaultRefuseSubmit, "refused swap", 1);
  Sweep(FaultAbort, "swap given up", 1);
#ifndef ON_REGISTERS
  Sweep(FaultMap, "map", 1);
  Sweep(FaultStart, "start", 1);
#endif
  Sweep(FaultDrop, "silence", STEP);
  Sweep(FaultLose, "lost message", STEP);
  Sweep(FaultCrash, "crash", STEP);
  Sweep(FaultGarbage, "damaged message", STEP);
  Sweep(FaultRing, "damaged memory", STEP);
  Sweep(FaultUnplug, "unplug", STEP);
  Sweep(FaultHotplug, "false unplug", STEP);
#ifdef ON_REGISTERS
  CHECK(DcpBackendOps.Reset(&Backend) == DcpOk);
  CHECK(DcpBackendFree(&Backend) == DcpOk && Allocated() == 0);
#endif
  printf("OK\n");
  return 0;
}
