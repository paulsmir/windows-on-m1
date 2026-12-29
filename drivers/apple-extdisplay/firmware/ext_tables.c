/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
/*
 * See ext_tables.h.  Every value comes from the device tree or from the rows of
 * a chip below; a missing one refuses the table.
 *
 * The rows of the T8103 PHY are the facts of our m1n1 commit f3f7e67f, files
 * src/atc_tunables.c and src/atcphy_adt.c (MIT): tuning groups, fuse trims and
 * register indices.  It sets the tunings first and then the trims, in the order
 * of its lists, so the two fields that a list names twice keep the last value.
 * Sizes that the tree does not give: Asahi's arch/arm64/boot/dts/apple/
 * t8103.dtsi (GPL-2.0+ OR MIT), node atcphy1.
 */
#include "ext_tables.h"

#define NAME 24u
#define HEADER 64u
#define PORT_ROW 464u
#define PIPE_ROW 528u
#define RANGE_ROW 24u
#define NO_INPUT 0xffffffffu
#define PAGE 0x4000ull
#define NONE ((size_t)-1)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* ---- chips --------------------------------------------------------------- */

enum { Axi, Common, CommonB, Usb3A, Usb3B, DpA, DpB, Usb4A, Usb4B, Slots };

typedef struct TUNING {
  const char *Property;
  uint32_t Slot;
  uint32_t Offset; /* of the group in its block */
  uint32_t Size;
  uint32_t Optional;
} TUNING;

typedef struct FUSE {
  uint32_t Word; /* offset from the first fuse word */
  uint32_t Bit, Length;
  uint32_t Offset;
  uint32_t High, Low; /* field of the register */
} FUSE;

typedef struct REGION {
  uint32_t Index; /* in the node's "reg" */
  uint32_t Size;  /* 0: as in the tree */
} REGION;

typedef struct PHY_ROW {
  const char *Phy;
  REGION Core, Axi, Usb2, Dp; /* of the PHY */
  REGION Usb, Pipe;           /* of the USB controller */
  REGION Dart[2];             /* of its DART */
  uint32_t Stream[2];
  uint32_t PinGroup; /* the group of interrupt pins the port driver uses */
  const TUNING *Tuning;
  size_t TuningCount;
  uint64_t Fuses;
  struct {
    const FUSE *Row;
    size_t Count;
  } Port[2];
} PHY_ROW;

static const TUNING TuningT8103[] = {
    {"tunable_ATC0AXI2AF", Axi, 0x0, 0x4000, 0},
    {"tunable_ATC_FABRIC", Common, 0x45000, 0x4000, 0},
    {"tunable_USB_ACIOPHY_TOP", Common, 0x0, 0x4000, 0},
    {"tunable_AUS_CMN_SHM", Common, 0xa00, 0x4000, 0},
    {"tunable_AUS_CMN_TOP", Common, 0x800, 0x4000, 0},
    {"tunable_AUSPLL_CORE", Common, 0x2200, 0x4000, 0},
    {"tunable_AUSPLL_TOP", Common, 0x2000, 0x4000, 0},
    {"tunable_CIO3PLL_CORE", Common, 0x2a00, 0x4000, 0},
    {"tunable_CIO3PLL_TOP", Common, 0x2800, 0x4000, 0},
    {"tunable_CIO_CIO3PLL_TOP", Common, 0x2800, 0x4000, 1},
    {"tunable_DP_LN0_AUSPMA_TX_TOP", DpA, 0xc000, 0x1000, 0},
    {"tunable_DP_LN1_AUSPMA_TX_TOP", DpB, 0x13000, 0x1000, 0},
    {"tunable_USB_LN0_AUSPMA_TX_TOP", Usb3A, 0xc000, 0x1000, 0},
    {"tunable_USB_LN0_AUSPMA_RX_TOP", Usb3A, 0x9000, 0x1000, 0},
    {"tunable_USB_LN0_AUSPMA_RX_SHM", Usb3A, 0xb000, 0x1000, 0},
    {"tunable_USB_LN0_AUSPMA_RX_EQ", Usb3A, 0xa000, 0x1000, 0},
    {"tunable_USB_LN1_AUSPMA_TX_TOP", Usb3B, 0x13000, 0x1000, 0},
    {"tunable_USB_LN1_AUSPMA_RX_TOP", Usb3B, 0x10000, 0x1000, 0},
    {"tunable_USB_LN1_AUSPMA_RX_SHM", Usb3B, 0x12000, 0x1000, 0},
    {"tunable_USB_LN1_AUSPMA_RX_EQ", Usb3B, 0x11000, 0x1000, 0},
    {"tunable_CIO_LN0_AUSPMA_TX_TOP", Usb4A, 0xc000, 0x1000, 0},
    {"tunable_CIO_LN0_AUSPMA_RX_TOP", Usb4A, 0x9000, 0x1000, 0},
    {"tunable_CIO_LN0_AUSPMA_RX_SHM", Usb4A, 0xb000, 0x1000, 0},
    {"tunable_CIO_LN0_AUSPMA_RX_EQ", Usb4A, 0xa000, 0x1000, 0},
    {"tunable_CIO_LN1_AUSPMA_TX_TOP", Usb4B, 0x13000, 0x1000, 0},
    {"tunable_CIO_LN1_AUSPMA_RX_TOP", Usb4B, 0x10000, 0x1000, 0},
    {"tunable_CIO_LN1_AUSPMA_RX_SHM", Usb4B, 0x12000, 0x1000, 0},
    {"tunable_CIO_LN1_AUSPMA_RX_EQ", Usb4B, 0x11000, 0x1000, 0},
};

static const FUSE FusesT8103Port0[] = {
    {0x4, 9, 6, 0x2a38, 6, 0},   {0x4, 15, 6, 0x2a38, 23, 17},
    {0x4, 21, 2, 0x2aa4, 18, 17}, {0x4, 23, 3, 0x2a20, 16, 14},
    {0x4, 4, 5, 0x0a04, 6, 2},   {0x0, 29, 2, 0x222c, 10, 9},
    {0x0, 26, 3, 0x222c, 14, 12}, {0x4, 2, 2, 0x22a4, 18, 17},
    {0x0, 31, 3, 0x2220, 16, 14}, {0x4, 4, 5, 0x0a04, 6, 2},
};

static const FUSE FusesT8103Port1[] = {
    {0x8, 19, 6, 0x2a38, 6, 0},  {0x8, 25, 6, 0x2a38, 23, 17},
    {0x8, 31, 1, 0x2aa4, 18, 17}, {0x8, 14, 5, 0x0a04, 6, 2},
    {0xc, 0, 1, 0x2aa4, 18, 17},  {0xc, 1, 3, 0x2a20, 16, 14},
    {0x8, 7, 2, 0x222c, 10, 9},  {0x8, 4, 3, 0x222c, 14, 12},
    {0x8, 12, 2, 0x22a4, 18, 17}, {0x8, 9, 3, 0x2220, 16, 14},
    {0x8, 14, 4, 0x0a04, 6, 2},
};

static const PHY_ROW Phys[] = {
    {
        .Phy = "atc-phy,t8103",
        .Core = {3, 0x4c000}, /* "core"; the crossbar's own page follows */
        .Axi = {24, 0x4000},
        .Usb2 = {0, 0},
        .Dp = {20, 0x8000}, /* "lpdptx" */
        .Usb = {0, 0},
        .Pipe = {3, 0},
        .Dart = {{0, 0}, {1, 0}},
        .Stream = {0, 1},
        /* Ours to choose: seven groups, a line for each.  If a pin of
         * somebody else uses this one, the driver polls instead
         * (AtcPinGroupFree). */
        .PinGroup = 0,
        .Tuning = TuningT8103,
        .TuningCount = COUNT(TuningT8103),
        .Fuses = 0x23d2bc430ull,
        .Port = {{FusesT8103Port0, COUNT(FusesT8103Port0)},
                 {FusesT8103Port1, COUNT(FusesT8103Port1)}},
    },
};

typedef struct PIPE_KIND {
  const char *Display; /* "compatible" of its display node */
  const char *Name;    /* for the driver */
  const char *Cpu, *CpuDart, *DisplayDart;
  const char *CpuDomain; /* the power domain with the reset of the CPU */
  uint32_t Mailbox;      /* which interrupt of the CPU: message received */
  uint32_t FirmwareFirst, FirmwareEnd;
} PIPE_KIND;

static const PIPE_KIND Kinds[] = {
    {"dispext0,t8103", "dcpext,t8103", "dcpext", "dart-dcpext",
     "dart-dispext0", "DISPEXT_CPU0", 2, 0x10000000, 0x20000000},
};

/* ---- device tree --------------------------------------------------------- */

/* A node is the offset of its first byte; the size of the tree is checked
 * before every read. */
typedef struct TREE {
  const uint8_t *Data;
  size_t Size;
  size_t Io; /* /arm-io */
} TREE;

typedef struct VALUE {
  const uint8_t *Data; /* NULL: not there */
  size_t Size;
} VALUE;

static uint32_t Get32(const uint8_t *p) {
  return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

static uint64_t Get64(const uint8_t *p) {
  return Get32(p) | (uint64_t)Get32(p + 4) << 32;
}

static size_t Length(const char *text) {
  size_t n = 0;

  while (text[n] != 0)
    n++;
  return n;
}

/* The property that starts at *at; moves *at behind it. */
static int NextProperty(const TREE *t, size_t *at, const uint8_t **name,
                        VALUE *value) {
  size_t left, size;

  if (*at > t->Size || t->Size - *at < 36)
    return 0;
  *name = t->Data + *at;
  size = Get32(*name + 32) & 0x7fffffffu;
  *at += 36;
  left = t->Size - *at;
  if (size > left)
    return 0;
  value->Data = t->Data + *at;
  value->Size = size;
  size = (size + 3u) & ~(size_t)3u;
  *at += size < left ? size : left;
  return 1;
}

/* Behind the properties of a node: its first child.  NONE: damaged. */
static size_t Inside(const TREE *t, size_t node) {
  const uint8_t *name;
  uint32_t i, count;
  VALUE value;

  if (node > t->Size || t->Size - node < 8)
    return NONE;
  count = Get32(t->Data + node);
  node += 8;
  for (i = 0; i < count; i++)
    if (!NextProperty(t, &node, &name, &value))
      return NONE;
  return node;
}

/* Behind a node with all its children: the next one on its level.  Every node
 * has at least 8 bytes, so this ends also with a damaged count. */
static size_t Behind(const TREE *t, size_t node, uint32_t depth) {
  size_t at = Inside(t, node);
  uint32_t i, count;

  if (at == NONE || depth == 0)
    return NONE;
  count = Get32(t->Data + node + 4);
  for (i = 0; i < count && at != NONE; i++)
    at = Behind(t, at, depth - 1);
  return at;
}

typedef struct CHILDREN {
  size_t At;
  uint32_t Left;
} CHILDREN;

static CHILDREN Children(const TREE *t, size_t node) {
  CHILDREN c = {Inside(t, node), 0};

  if (c.At != NONE)
    c.Left = Get32(t->Data + node + 4);
  return c;
}

/* The next child, or NONE after the last one. */
static size_t NextChild(const TREE *t, CHILDREN *c) {
  size_t child = c->At;

  if (c->Left == 0 || child == NONE)
    return NONE;
  c->Left--;
  c->At = Behind(t, child, 16);
  return child;
}

static VALUE Property(const TREE *t, size_t node, const char *wanted) {
  const VALUE none = {NULL, 0};
  size_t length = Length(wanted), j;
  uint32_t i, count;

  if (node > t->Size || t->Size - node < 8 || length > 31)
    return none;
  count = Get32(t->Data + node);
  node += 8;
  for (i = 0; i < count; i++) {
    const uint8_t *name;
    VALUE value;

    if (!NextProperty(t, &node, &name, &value))
      return none;
    for (j = 0; j < length && name[j] == (uint8_t)wanted[j]; j++)
      ;
    if (j == length && name[j] == 0)
      return value;
  }
  return none;
}

/* The first text of a value is this one. */
static int TextIs(VALUE value, const char *text) {
  size_t length = Length(text), i;

  if (value.Data == NULL || value.Size <= length || value.Data[length] != 0)
    return 0;
  for (i = 0; i < length; i++)
    if (value.Data[i] != (uint8_t)text[i])
      return 0;
  return 1;
}

static size_t Child(const TREE *t, size_t node, const char *name) {
  CHILDREN c = Children(t, node);
  size_t child;

  while ((child = NextChild(t, &c)) != NONE)
    if (TextIs(Property(t, child, "name"), name))
      return child;
  return NONE;
}

/* A node of /arm-io; '%' in the name stands for one digit. */
static size_t Device(const TREE *t, const char *name, uint32_t number) {
  char text[32];
  size_t i;

  for (i = 0; name[i] != 0 && i < sizeof(text) - 1; i++)
    text[i] = name[i] == '%' ? (char)('0' + number) : name[i];
  text[i] = 0;
  return Child(t, t->Io, text);
}

static int Word(const TREE *t, size_t node, const char *name, uint32_t index,
                uint32_t *value) {
  VALUE v = Property(t, node, name);

  if (v.Data == NULL || v.Size / 4u <= index)
    return 0;
  *value = Get32(v.Data + (size_t)index * 4u);
  return 1;
}

static int WordIs(const TREE *t, size_t node, const char *name,
                  uint32_t wanted) {
  uint32_t value;

  return Word(t, node, name, 0, &value) && value == wanted;
}

static EXT_STATUS OpenTree(const EXT_INPUT *in, TREE *t) {
  t->Data = in->Tree;
  t->Size = in->TreeSize;
  if (in->Tree == NULL || !WordIs(t, 0, "#address-cells", 2) ||
      !WordIs(t, 0, "#size-cells", 2))
    return ExtTree;
  t->Io = Child(t, 0, "arm-io");
  if (t->Io == NONE || !WordIs(t, t->Io, "#address-cells", 2) ||
      !WordIs(t, t->Io, "#size-cells", 2))
    return ExtTree;
  return ExtOk;
}

/* One register block of a device below /arm-io, as the CPU sees it. */
static int Register(const TREE *t, size_t node, REGION region, uint64_t *base,
                    uint64_t *size) {
  VALUE reg = Property(t, node, "reg"), ranges;
  size_t i;

  if (reg.Data == NULL || reg.Size / 16u <= region.Index)
    return 0;
  *base = Get64(reg.Data + (size_t)region.Index * 16u);
  *size = Get64(reg.Data + (size_t)region.Index * 16u + 8);
  if (*size == 0 || *base + *size < *base)
    return 0;
  ranges = Property(t, t->Io, "ranges");
  for (i = 0; i + 24u <= ranges.Size; i += 24u) {
    uint64_t child = Get64(ranges.Data + i);
    uint64_t length = Get64(ranges.Data + i + 16);

    if (*base < child || *base - child >= length ||
        *size > length - (*base - child))
      continue;
    *base = *base - child + Get64(ranges.Data + i + 8);
    if (region.Size != 0)
      *size = region.Size;
    return 1;
  }
  return 0;
}

/* ---- output -------------------------------------------------------------- */

typedef struct WRITER {
  uint8_t *Data;
  size_t Room;
  size_t At; /* counts on when the room is used up */
} WRITER;

static void Set(WRITER *o, size_t at, uint64_t value, uint32_t bytes) {
  uint32_t i;

  for (i = 0; i < bytes; i++)
    if (at + i < o->Room)
      o->Data[at + i] = (uint8_t)(value >> 8u * i);
}

static void Put(WRITER *o, uint64_t value, uint32_t bytes) {
  Set(o, o->At, value, bytes);
  o->At += bytes;
}

static void PutText(WRITER *o, const char *text) {
  for (; *text != 0; text++)
    Put(o, (uint8_t)*text, 1);
}

/* The first text of a value, zero filled to the size of a name. */
static int PutName(WRITER *o, VALUE value) {
  size_t length = 0, i;

  while (length < value.Size && value.Data[length] != 0)
    length++;
  if (length == 0 || length >= value.Size || length >= NAME)
    return 0;
  for (i = 0; i < NAME; i++)
    Put(o, i < length ? value.Data[i] : 0u, 1);
  return 1;
}

static int PutBlock(WRITER *o, const TREE *t, size_t node, REGION region) {
  uint64_t base = 0, size = 0;

  if (!Register(t, node, region, &base, &size))
    return 0;
  Put(o, base, 8);
  Put(o, size, 8);
  return 1;
}

static void PutHeader(WRITER *o, const char *signature, uint32_t revision,
                      const char *id) {
  PutText(o, signature);
  Put(o, 0, 4); /* length: Finish */
  Put(o, revision, 1);
  Put(o, 0, 1); /* checksum: Finish */
  PutText(o, "Apple ");
  PutText(o, id);
  Put(o, 1, 4);
  PutText(o, "APPL");
  Put(o, 1, 4);
}

static EXT_STATUS Finish(WRITER *o, size_t *length) {
  uint8_t sum = 0;
  size_t i;

  if (o->At > o->Room)
    return ExtNoRoom;
  Set(o, 4, o->At, 4);
  for (i = 0; i < o->At; i++)
    sum = (uint8_t)(sum + o->Data[i]);
  o->Data[9] = (uint8_t)(0u - sum);
  *length = o->At;
  return ExtOk;
}

static uint32_t Bits(uint32_t mask) {
  uint32_t n = 0;

  for (; mask != 0; mask &= mask - 1u)
    n++;
  return n;
}

/* A table header behind the 36 bytes of ACPI. */
static void PutSizes(WRITER *o, uint32_t rows, uint32_t rowSize,
                     uint32_t tunables, uint32_t tunableSize) {
  Put(o, 1, 2); /* version */
  Put(o, HEADER, 2);
  Put(o, rows, 4);
  Put(o, rowSize, 4);
  Put(o, 1, 4); /* the low window */
  Put(o, RANGE_ROW, 4);
  Put(o, tunables, 4);
  Put(o, tunableSize, 4);
}

static void PutWindow(WRITER *o, const EXT_INPUT *in) {
  Put(o, in->LowGuest, 8);
  Put(o, in->LowPhysical, 8);
  Put(o, in->LowSize, 8);
}

/* ---- pipes --------------------------------------------------------------- */

typedef struct PIPE {
  const PIPE_KIND *Kind;
  size_t Display, Cpu, CpuDart, DisplayDart;
} PIPE;

static EXT_STATUS FindPipe(const TREE *t, uint32_t index, PIPE *p) {
  VALUE compatible;
  size_t i;

  p->Display = Device(t, "dispext%", index);
  if (p->Display == NONE)
    return ExtTree;
  compatible = Property(t, p->Display, "compatible");
  p->Kind = NULL;
  for (i = 0; i < COUNT(Kinds); i++)
    if (TextIs(compatible, Kinds[i].Display))
      p->Kind = &Kinds[i];
  if (p->Kind == NULL)
    return ExtUnknown;
  p->Cpu = Device(t, p->Kind->Cpu, index);
  p->CpuDart = Device(t, p->Kind->CpuDart, index);
  p->DisplayDart = Device(t, p->Kind->DisplayDart, index);
  return p->Cpu != NONE && p->CpuDart != NONE && p->DisplayDart != NONE
             ? ExtOk
             : ExtTree;
}

/* The CPU's mailbox, then the DARTs; these may share one line. */
static uint32_t PipeLines(const TREE *t, const PIPE *p, uint32_t line[3]) {
  uint32_t count = 2;

  if (!Word(t, p->Cpu, "interrupts", p->Kind->Mailbox, &line[0]) ||
      !Word(t, p->DisplayDart, "interrupts", 0, &line[1]) ||
      !Word(t, p->CpuDart, "interrupts", 0, &line[2]))
    return 0;
  if (line[2] != line[1])
    count = 3;
  return count;
}

/* Entry n of a list with ';' between the names is code. */
static int IsCode(VALUE names, size_t n) {
  static const char Code[] = "__TEXT";
  size_t at = 0, i;

  for (; n != 0; at++) {
    if (at >= names.Size)
      return 0;
    if (names.Data[at] == ';')
      n--;
  }
  for (i = 0; i < sizeof(Code) - 1; i++)
    if (at + i >= names.Size || names.Data[at + i] != (uint8_t)Code[i])
      return 0;
  at += i;
  return at >= names.Size || names.Data[at] == ';' || names.Data[at] == 0;
}

/*
 * The firmware iBoot has loaded.  A piece whose address for the CPU has the
 * window's bits is reached through the DART, at the address without them.  Any
 * other piece must be at its own physical address: the CPU reaches it directly.
 */
static uint32_t PutSegments(WRITER *o, const TREE *t, const PIPE *p,
                            uint64_t *window) {
  CHILDREN c = Children(t, p->Cpu);
  size_t node = NextChild(t, &c), i;
  VALUE ranges, names, mask;
  uint32_t count = 0;

  if (node == NONE)
    return 0;
  ranges = Property(t, node, "segment-ranges");
  names = Property(t, node, "segment-names");
  mask = Property(t, node, "asc-dram-mask");
  if (mask.Size != 8 || ranges.Size % 32u != 0)
    return 0;
  *window = Get64(mask.Data);
  for (i = 0; i < ranges.Size / 32u; i++) {
    const uint8_t *r = ranges.Data + i * 32u;
    uint64_t physical = Get64(r), address = Get64(r + 16);

    if (*window == 0 || (address & *window) != *window) {
      if (address != physical)
        return 0;
      continue;
    }
    if (count++ < 8) {
      Put(o, address & ~*window, 8);
      Put(o, physical, 8);
      Put(o, Get32(r + 24), 8);
      Put(o, (uint64_t)IsCode(names, i), 8);
    }
  }
  return count <= 8 ? count : 0;
}

static EXT_STATUS PutPipe(WRITER *o, const TREE *t, uint32_t index) {
  const size_t row = o->At;
  /* 4 numbers, the name, 7 addresses, 3 blocks; 8 segments of 32 bytes */
  const size_t segments = row + 16 + NAME + 7 * 8 + 3 * 16;
  const size_t registers = segments + 8 * 32;
  uint32_t line[3], lines, count, first = 0, size = 0;
  uint64_t window = 0;
  VALUE tables, reg;
  EXT_STATUS status;
  PIPE p;

  status = FindPipe(t, index, &p);
  if (status != ExtOk)
    return status;
  lines = PipeLines(t, &p, line);
  tables = Property(t, p.CpuDart, "pt-region-0");
  if (lines == 0 || tables.Size != 16 ||
      !Word(t, p.DisplayDart, "vm-base", 0, &first) ||
      !Word(t, p.DisplayDart, "vm-size", 0, &size))
    return ExtTree;

  /* Zeros first: the lists are shorter than their room. */
  while (o->At < row + PIPE_ROW)
    Put(o, 0, 8);
  o->At = segments;
  count = PutSegments(o, t, &p, &window);
  if (count == 0)
    return ExtTree;
  Set(o, row, index + 1u, 4); /* 0 is the internal panel */
  Set(o, row + 4, lines, 4);
  Set(o, row + 8, count, 4);
  o->At = registers;
  reg = Property(t, p.Display, "reg");
  count = (uint32_t)(reg.Size / 16u);
  if (count == 0 || count > 8)
    return ExtTree;
  Set(o, row + 12, count, 4);
  for (uint32_t i = 0; i < count; i++)
    if (!PutBlock(o, t, p.Display, (REGION){i, 0}))
      return ExtTree;
  o->At = row + 16;
  PutText(o, p.Kind->Name);
  o->At = row + 16 + NAME;
  Put(o, window, 8);
  Put(o, Get64(tables.Data), 8);
  Put(o, Get64(tables.Data + 8), 8);
  Put(o, p.Kind->FirmwareFirst, 8);
  Put(o, p.Kind->FirmwareEnd, 8);
  Put(o, first != 0 ? first : PAGE, 8); /* address 0 stays free */
  Put(o, (uint64_t)first + size, 8);
  if (!PutBlock(o, t, p.Cpu, (REGION){0, 0}) ||
      !PutBlock(o, t, p.CpuDart, (REGION){0, 0}) ||
      !PutBlock(o, t, p.DisplayDart, (REGION){0, 0}))
    return ExtTree;
  o->At = row + PIPE_ROW;
  return ExtOk;
}

EXT_STATUS ExtPipeTable(const EXT_INPUT *in, uint8_t *out, size_t room,
                        size_t *length) {
  WRITER o = {out, room, 0};
  EXT_STATUS status;
  uint32_t i;
  TREE t;

  if (!EXT_MARK_VALID(in->Mark) || EXT_MARK_PIPES(in->Mark) == 0)
    return ExtNotOurs;
  status = OpenTree(in, &t);
  if (status != ExtOk)
    return status;
  PutHeader(&o, "APDP", 1, "EXTPIPES");
  PutSizes(&o, Bits(EXT_MARK_PIPES(in->Mark)), PIPE_ROW, 0, 0);
  for (i = 0; i < 8; i++)
    if ((EXT_MARK_PIPES(in->Mark) >> i & 1u) != 0) {
      status = PutPipe(&o, &t, i);
      if (status != ExtOk)
        return status;
    }
  PutWindow(&o, in);
  return Finish(&o, length);
}

/* ---- ports --------------------------------------------------------------- */

enum {
  I2c, Usb, Crossbar, Pins, Pipe, PhyCore, PhyAxi, PhyUsb2, PhyDp, Dart0,
  Dart1, Blocks
};

typedef struct PORT {
  const PHY_ROW *Row;
  uint32_t Index;
  size_t Phy, Usb, Dart, Crossbar, Bus, Manager, Controller, Gpio;
} PORT;

static size_t FindHandle(const TREE *t, uint32_t handle) {
  CHILDREN c = Children(t, t->Io);
  size_t node;

  while ((node = NextChild(t, &c)) != NONE)
    if (WordIs(t, node, "AAPL,phandle", handle))
      return node;
  return NONE;
}

static EXT_STATUS FindPort(const TREE *t, uint32_t index, PORT *p) {
  uint32_t number, usbNumber, handle;
  CHILDREN buses, managers, controllers;
  size_t bus, manager, controller, i;
  VALUE compatible;

  p->Index = index;
  p->Phy = Device(t, "atc-phy%", index);
  p->Usb = Device(t, "usb-drd%", index);
  p->Dart = Device(t, "dart-usb%", index);
  p->Crossbar = Device(t, "atc%-dpxbar", index);
  if (p->Phy == NONE || p->Usb == NONE || p->Dart == NONE ||
      p->Crossbar == NONE || !WordIs(t, p->Phy, "instance", index) ||
      !Word(t, p->Phy, "port-number", 0, &number) ||
      !Word(t, p->Usb, "port-number", 0, &usbNumber) || number != usbNumber)
    return ExtTree;
  compatible = Property(t, p->Phy, "compatible");
  p->Row = NULL;
  for (i = 0; i < COUNT(Phys); i++)
    if (TextIs(compatible, Phys[i].Phy))
      p->Row = &Phys[i];
  if (p->Row == NULL || index >= COUNT(p->Row->Port))
    return ExtUnknown;

  /* The port controller with the same number, on whatever bus. */
  p->Controller = NONE;
  buses = Children(t, t->Io);
  while (p->Controller == NONE && (bus = NextChild(t, &buses)) != NONE) {
    managers = Children(t, bus);
    while (p->Controller == NONE &&
           (manager = NextChild(t, &managers)) != NONE) {
      if (!TextIs(Property(t, manager, "compatible"), "usbc,manager"))
        continue;
      controllers = Children(t, manager);
      while ((controller = NextChild(t, &controllers)) != NONE)
        if (WordIs(t, controller, "port-number", number)) {
          p->Bus = bus;
          p->Manager = manager;
          p->Controller = controller;
          break;
        }
    }
  }
  if (p->Controller == NONE ||
      !Word(t, p->Manager, "interrupt-parent", 0, &handle))
    return ExtTree;
  p->Gpio = FindHandle(t, handle);
  return p->Gpio != NONE ? ExtOk : ExtTree;
}

static int PortBlock(const TREE *t, const PORT *p, uint32_t block,
                     uint64_t *base, uint64_t *size) {
  const PHY_ROW *r = p->Row;
  const REGION first = {0, 0};
  const struct {
    size_t Node;
    REGION Region;
  } where[Blocks] = {
      [I2c] = {p->Bus, first},         [Usb] = {p->Usb, r->Usb},
      [Crossbar] = {p->Crossbar, first}, [Pins] = {p->Gpio, first},
      [Pipe] = {p->Usb, r->Pipe},      [PhyCore] = {p->Phy, r->Core},
      [PhyAxi] = {p->Phy, r->Axi},     [PhyUsb2] = {p->Phy, r->Usb2},
      [PhyDp] = {p->Phy, r->Dp},       [Dart0] = {p->Dart, r->Dart[0]},
      [Dart1] = {p->Dart, r->Dart[1]},
  };

  return Register(t, where[block].Node, where[block].Region, base, size);
}

/* The input of the port's crossbar where a pipe arrives.  Both nodes name the
 * switch that joins them; it numbers its inputs with two values (as our m1n1
 * f3f7e67f, src/tbx_dpxbar.c). */
static int PipeInput(const TREE *t, uint32_t port, const PIPE *pipe,
                     uint32_t *input) {
  const size_t output = Device(t, "atc%-dpphy", port);
  uint32_t parent, endpoint, number;

  if (output == NONE || !Word(t, output, "dp-switch-parent", 0, &parent) ||
      !WordIs(t, pipe->Cpu, "dp-switch-parent", parent) ||
      !Word(t, pipe->Cpu, "dp-switch-ufp-endpoint", 0, &endpoint) ||
      !Word(t, pipe->Cpu, "dp-switch-ufp-port", 0, &number) || number > 1 ||
      endpoint > 7)
    return 0;
  *input = endpoint << 1 | number;
  return 1;
}

#define PORT_SLICES (PORT_ROW - Slots * 8u)

static EXT_STATUS PutPort(WRITER *o, const TREE *t, const EXT_INPUT *in,
                          uint32_t index) {
  uint32_t address, pin, pins, i;
  const size_t row = o->At;
  uint64_t base, size;
  EXT_STATUS status;
  PORT p;

  status = FindPort(t, index, &p);
  if (status != ExtOk)
    return status;
  if (!Word(t, p.Controller, "hpm-iic-addr", 0, &address) ||
      !Word(t, p.Manager, "interrupts", 0, &pin) ||
      !Word(t, p.Gpio, "#gpio-pins", 0, &pins))
    return ExtTree;
  Put(o, index, 4);
  Put(o, 2, 4); /* Windows */
  Put(o, address, 4);
  Put(o, pin, 4);
  Put(o, pins, 4);
  Put(o, p.Row->PinGroup, 4);
  Put(o, p.Row->Stream[0], 4);
  Put(o, p.Row->Stream[1], 4);
  Put(o, NO_INPUT, 4); /* the panel */
  for (i = 0; i < 3; i++) {
    uint32_t input = NO_INPUT;
    PIPE pipe;

    if ((EXT_MARK_PIPES(in->Mark) >> i & 1u) != 0) {
      status = FindPipe(t, i, &pipe);
      if (status != ExtOk)
        return status;
      if (!PipeInput(t, index, &pipe, &input))
        return ExtTree;
    }
    Put(o, input, 4);
  }
  if (!PutName(o, Property(t, p.Controller, "compatible")) ||
      !PutName(o, Property(t, p.Bus, "compatible")) ||
      !PutName(o, Property(t, p.Gpio, "compatible")) ||
      !PutName(o, Property(t, p.Phy, "compatible")) ||
      !PutName(o, Property(t, p.Usb, "compatible")) ||
      !PutName(o, Property(t, p.Crossbar, "compatible")) ||
      !PutName(o, Property(t, p.Dart, "compatible")))
    return ExtUnknown;
  for (i = 0; i < Blocks; i++) {
    if (!PortBlock(t, &p, i, &base, &size))
      return ExtTree;
    Put(o, base, 8);
    Put(o, size, 8);
  }
  o->At = row + PORT_ROW; /* the slices: PutTuning */
  return ExtOk;
}

static uint32_t FuseValue(const EXT_INPUT *in, uint64_t fuses,
                          const FUSE *f) {
  uint64_t value = in->Read32(in->Context, fuses + f->Word);

  if (f->Bit + f->Length > 32u)
    value |= (uint64_t)in->Read32(in->Context, fuses + f->Word + 4u) << 32;
  return (uint32_t)(value >> f->Bit & ((1ull << f->Length) - 1u));
}

static void PutTunable(WRITER *o, uint32_t *count, uint32_t offset, uint32_t mask,
                       uint32_t value) {
  Put(o, offset, 4);
  Put(o, mask, 4);
  Put(o, value, 4);
  ++*count;
}

/* The tuning values of a port, and where they are.  The fuse trims refine
 * registers of the common group, so they come after it. */
static EXT_STATUS PutTuning(WRITER *o, const TREE *t, const EXT_INPUT *in,
                            uint32_t index, size_t row, uint32_t *count) {
  EXT_STATUS status;
  uint32_t slot;
  size_t i, j;
  PORT p;

  status = FindPort(t, index, &p);
  if (status != ExtOk)
    return status;
  for (slot = 0; slot < Slots; slot++) {
    const uint32_t first = *count;

    for (i = 0; i < p.Row->TuningCount; i++) {
      const TUNING *group = &p.Row->Tuning[i];
      VALUE v;

      if (group->Slot != slot)
        continue;
      v = Property(t, p.Phy, group->Property);
      if (v.Data == NULL && group->Optional != 0)
        continue;
      if (v.Data == NULL || v.Size % 12u != 0)
        return ExtTree;
      for (j = 0; j < v.Size; j += 12u) {
        /* offset: 24 bits, width of the access: 8 bits */
        uint32_t where = Get32(v.Data + j);
        uint32_t offset = where & 0xffffffu;

        if (where >> 24 != 32u || offset % 4u != 0 ||
            offset + 4u > group->Size)
          return ExtTree;
        PutTunable(o, count, group->Offset + offset, Get32(v.Data + j + 4),
                   Get32(v.Data + j + 8));
      }
    }
    for (i = 0; slot == Common && i < p.Row->Port[index].Count; i++) {
      const FUSE *f = &p.Row->Port[index].Row[i];
      uint32_t mask = (0xffffffffu >> (31u - f->High)) & ~((1u << f->Low) - 1u);

      PutTunable(o, count, f->Offset, mask,
                 FuseValue(in, p.Row->Fuses, f) << f->Low);
    }
    Set(o, row + PORT_SLICES + slot * 8u, first, 4);
    Set(o, row + PORT_SLICES + slot * 8u + 4u, *count - first, 4);
  }
  return ExtOk;
}

EXT_STATUS ExtPortTable(const EXT_INPUT *in, uint8_t *out, size_t room,
                        size_t *length) {
  WRITER o = {out, room, 0};
  uint32_t i, n = 0, tunables = 0;
  EXT_STATUS status;
  TREE t;

  if (!EXT_MARK_VALID(in->Mark) || EXT_MARK_PORTS(in->Mark) == 0)
    return ExtNotOurs;
  status = OpenTree(in, &t);
  if (status != ExtOk)
    return status;
  PutHeader(&o, "APPT", 1, "EXTPORTS");
  PutSizes(&o, Bits(EXT_MARK_PORTS(in->Mark)), PORT_ROW, 0, 12);
  for (i = 0; i < 8; i++)
    if ((EXT_MARK_PORTS(in->Mark) >> i & 1u) != 0) {
      status = PutPort(&o, &t, in, i);
      if (status != ExtOk)
        return status;
    }
  PutWindow(&o, in);
  for (i = 0; i < 8; i++)
    if ((EXT_MARK_PORTS(in->Mark) >> i & 1u) != 0) {
      status = PutTuning(&o, &t, in, i, HEADER + n++ * PORT_ROW, &tunables);
      if (status != ExtOk)
        return status;
    }
  Set(&o, 56, tunables, 4);
  return Finish(&o, length);
}

/* ---- names for the ASL --------------------------------------------------- */

static void PutMemory(WRITER *o, uint64_t base, uint64_t size) {
  Put(o, 0x8a, 1); /* QWordMemory */
  Put(o, 43, 2);
  Put(o, 0, 1);    /* memory */
  Put(o, 0x0d, 1); /* consumer, minimum and maximum fixed */
  Put(o, 0x01, 1); /* read and write, not cached */
  Put(o, 0, 8);
  Put(o, base, 8);
  Put(o, base + size - 1u, 8);
  Put(o, 0, 8);
  Put(o, size, 8);
}

static void PutLine(WRITER *o, uint32_t line, int shared) {
  Put(o, 0x89, 1); /* Interrupt: consumer, level, active high */
  Put(o, 6, 2);
  Put(o, shared ? 0x09u : 0x01u, 1);
  Put(o, 1, 1);
  Put(o, line, 4);
}

/* Name(<name>, Buffer(){ ... end tag }).  Three-byte package length. */
static size_t BeginBuffer(WRITER *o, const char *name) {
  Put(o, 0x08, 1);
  PutText(o, name);
  Put(o, 0x11, 1);
  Put(o, 0, 3);
  Put(o, 0x0b, 1);
  Put(o, 0, 2);
  return o->At;
}

static void SetPackage(WRITER *o, size_t at, size_t length) {
  Set(o, at, 0x80u | (length & 0xfu), 1);
  Set(o, at + 1, length >> 4, 1);
  Set(o, at + 2, length >> 12, 1);
}

static void EndBuffer(WRITER *o, size_t start) {
  Put(o, 0x79, 2); /* end tag, checksum 0 = none */
  Set(o, start - 2, o->At - start, 2);
  SetPackage(o, start - 6, o->At - (start - 6));
}

/* The order is a contract with AppleTypeCPort (tools/usb/gen_port_acpi.py):
 * xHCI registers, xHCI line, shared line of the pins, all other blocks of the
 * port in whole pages.  Windows gives an address to one device only, so the
 * shared bus and pins are only in the table. */
static EXT_STATUS PutPortNames(WRITER *o, const TREE *t, uint32_t index) {
  static const uint8_t Own[] = {Crossbar, Pipe,  PhyCore, PhyAxi,
                                PhyUsb2,  PhyDp, Dart0,   Dart1};
  /* xHCI registers end at 0x7fff and the core's own begin at 0xc100 (Linux
   * drivers/usb/dwc3/core.h, also m1n1 src/usb_dwc3_regs.h).  Two devices cannot
   * share a page, so this is the page border between them. */
  const uint64_t window = 0xc000;
  uint64_t base, size, start[COUNT(Own) + 1], end[COUNT(Own) + 1];
  char name[5] = {'X', 'U', 'R', (char)('0' + index), 0};
  uint32_t usbLine, pinLine;
  EXT_STATUS status;
  size_t buffer, n = 0, i, j;
  PORT p;

  status = FindPort(t, index, &p);
  if (status != ExtOk)
    return status;
  if (!Word(t, p.Usb, "interrupts", 0, &usbLine) ||
      !Word(t, p.Gpio, "interrupts", p.Row->PinGroup, &pinLine) ||
      !PortBlock(t, &p, Usb, &base, &size) || base % PAGE != 0 ||
      size <= window)
    return ExtTree;
  start[n] = base + window;
  end[n++] = (base + size + PAGE - 1u) & ~(PAGE - 1u);
  for (i = 0; i < COUNT(Own); i++) {
    uint64_t first, last;

    if (!PortBlock(t, &p, Own[i], &first, &last))
      return ExtTree;
    last = (first + last + PAGE - 1u) & ~(PAGE - 1u);
    first &= ~(PAGE - 1u);
    if (first < base + window && last > base)
      return ExtTree;
    for (j = n; j != 0 && start[j - 1] > first; j--) {
      start[j] = start[j - 1];
      end[j] = end[j - 1];
    }
    start[j] = first;
    end[j] = last;
    n++;
  }
  buffer = BeginBuffer(o, name);
  PutMemory(o, base, window);
  PutLine(o, usbLine, 0);
  PutLine(o, pinLine, 1);
  for (i = 0; i < n; i = j) {
    uint64_t last = end[i];

    for (j = i + 1; j < n && start[j] <= last; j++)
      if (end[j] > last)
        last = end[j];
    PutMemory(o, start[i], last - start[i]);
  }
  EndBuffer(o, buffer);
  return ExtOk;
}

/* A pipe's lines directly behind the block of its CPU: dcp_table.h. */
static EXT_STATUS PutPipeRows(WRITER *o, const TREE *t, uint32_t index) {
  uint64_t base = 0, size = 0;
  uint32_t line[3], lines, i;
  EXT_STATUS status;
  size_t node[3];
  PIPE p;

  status = FindPipe(t, index, &p);
  if (status != ExtOk)
    return status;
  lines = PipeLines(t, &p, line);
  if (lines == 0)
    return ExtTree;
  node[0] = p.Cpu;
  node[1] = p.CpuDart;
  node[2] = p.DisplayDart;
  for (i = 0; i < 3; i++) {
    if (!Register(t, node[i], (REGION){0, 0}, &base, &size))
      return ExtTree;
    PutMemory(o, base, size);
    if (i == 0)
      for (uint32_t n = 0; n < lines; n++)
        PutLine(o, line[n], 0);
  }
  return ExtOk;
}

/* The power word of a domain: m1n1 src/pmgr.c, pmgr_device_get_addr. */
static int PowerWord(const TREE *t, const char *domain, uint64_t *address) {
  size_t pmgr = Device(t, "pmgr", 0), i, j, length = Length(domain);
  uint32_t region, offset;
  uint64_t size;
  VALUE devices;

  if (pmgr == NONE)
    return 0;
  devices = Property(t, pmgr, "devices");
  for (i = 0; i + 0x30u <= devices.Size; i += 0x30u) {
    const uint8_t *d = devices.Data + i;

    for (j = 0; j < length && d[32 + j] == (uint8_t)domain[j]; j++)
      ;
    if (j != length || d[32 + j] != 0 || (d[0] & 0x10u) != 0)
      continue;
    if (!Word(t, pmgr, "ps-regs", d[11] * 3u, &region) ||
        !Word(t, pmgr, "ps-regs", d[11] * 3u + 1u, &offset) ||
        !Register(t, pmgr, (REGION){region, 0}, address, &size))
      return 0;
    *address += offset + d[10] * 8u;
    return offset + d[10] * 8u + 4u <= size;
  }
  return 0;
}

static EXT_STATUS PutPower(WRITER *o, const TREE *t, uint32_t pipes) {
  uint32_t count = 0, i;
  EXT_STATUS status;
  size_t package;
  PIPE p;

  while (pipes >> count != 0)
    count++;
  Put(o, 0x08, 1);
  PutText(o, "XPWR");
  Put(o, 0x12, 1);
  package = o->At;
  Put(o, 0, 3);
  Put(o, count, 1);
  for (i = 0; i < count; i++) {
    uint64_t address = 0;

    if ((pipes >> i & 1u) != 0) {
      status = FindPipe(t, i, &p);
      if (status != ExtOk)
        return status;
      if (!PowerWord(t, p.Kind->CpuDomain, &address))
        return ExtTree;
    }
    Put(o, 0x0e, 1);
    Put(o, address, 8);
  }
  SetPackage(o, package, o->At - package);
  return ExtOk;
}

EXT_STATUS ExtNames(const EXT_INPUT *in, uint8_t *out, size_t room,
                    size_t *length) {
  const uint32_t ports = EXT_MARK_PORTS(in->Mark);
  const uint32_t pipes = EXT_MARK_PIPES(in->Mark);
  WRITER o = {out, room, 0};
  EXT_STATUS status;
  size_t scope, buffer;
  uint32_t i;
  TREE t;

  if (!EXT_MARK_VALID(in->Mark) || (ports | pipes) == 0)
    return ExtNotOurs;
  status = OpenTree(in, &t);
  if (status != ExtOk)
    return status;
  PutHeader(&o, "SSDT", 2, "EXTNAMES");
  Put(&o, 0x10, 1); /* Scope (\_SB) */
  scope = o.At;
  Put(&o, 0, 3);
  PutText(&o, "\\_SB_");
  for (i = 0; i < 8; i++)
    if ((ports >> i & 1u) != 0) {
      status = PutPortNames(&o, &t, i);
      if (status != ExtOk)
        return status;
    }
  if (pipes != 0) {
    buffer = BeginBuffer(&o, "XPRS");
    for (i = 0; i < 8; i++)
      if ((pipes >> i & 1u) != 0) {
        status = PutPipeRows(&o, &t, i);
        if (status != ExtOk)
          return status;
      }
    EndBuffer(&o, buffer);
    status = PutPower(&o, &t, pipes);
    if (status != ExtOk)
      return status;
  }
  SetPackage(&o, scope, o.At - scope);
  return Finish(&o, length);
}
