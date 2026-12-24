/* The real flip, hide, show and ISR code in the order EXP3273 recorded,
 * against a fake broker that keeps what DCP scans.  Black is the driver's own
 * surface at BLACK; every other offset belongs to VidMm. */
#define ADMISSION_MEMORY_LOCAL_SEGMENT 2u
#define ADMISSION_ALLOCATION_OBJECT_MAGIC 0x41474f41u
#define STATUS_INVALID_HANDLE -20
#define STATUS_INVALID_ADDRESS -21
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE -22
typedef int D3DDDIFORMAT;
typedef struct { ULONG Format, Width, Height, Pitch, BytesPerPixel; ULONGLONG Size; } ADMISSION_ALLOCATION_DESCRIPTION;
typedef struct { struct { ULONG Magic; ADMISSION_ALLOCATION_DESCRIPTION Description; } Object; int ScanoutCapable; } ADMISSION_ALLOCATION_HANDLE;
typedef struct { ULONG VidPnSourceId, PrimarySegment; struct { LONG64 QuadPart; } PrimaryAddress; HANDLE hAllocation; } DXGKARG_SETVIDPNSOURCEADDRESS;
typedef struct { ULONGLONG GuestIpaAddress, Bytes; } ADMISSION_SCANOUT_MEMORY_VIEW;
typedef int APPLE_AGX_LOCAL_SEGMENT_ADDRESS_RESULT;
#define AppleAgxLocalSegmentAddressOk 0
#define BASE 0x1500000000ULL
#define POOL 0x18000000ULL
#define BLACK (POOL - 0x10000ULL)
static int AdmissionAllocationDescriptionValid(const ADMISSION_ALLOCATION_DESCRIPTION *d) { return d->Width != 0; }
static int AdmissionScanoutSourceModeSupported(ADMISSION_CONTEXT *c, ULONG w, ULONG h, ULONG s) { (void)c; return w && h && s; }
static ULONG AdmissionScanoutFormatCode(ADMISSION_CONTEXT *c, D3DDDIFORMAT f) { (void)c; return (ULONG)f; }
static int AdmissionMemoryRuntimeScanoutView(ADMISSION_CONTEXT *c, ADMISSION_SCANOUT_MEMORY_VIEW *v) { (void)c; v->GuestIpaAddress = 0x900000000ULL; v->Bytes = POOL; return 0; }
static int AppleAgxLocalSegmentAddressToGpuVa(ULONG a, ULONG b, ULONGLONG base, ULONGLONG n, ULONGLONG z, ULONGLONG address, ULONGLONG size, ULONGLONG y, APPLE_AGX_U64 *o) {
  (void)a; (void)b; (void)z; (void)y; *o = address - base; return address < base || *o + size > n; }
#define ADMISSION_MPO_RETIRE_STAGE_HIDE 1u
static unsigned retired;
static void AdmissionScanoutMpoRetireSlot1(ADMISSION_CONTEXT *c, ULONG s) { (void)c; (void)s; ++retired; }
/*REAL*/

typedef struct { unsigned long long offset[2]; unsigned count, width, origin, size; } PICTURE;
static struct {
  unsigned state, result, count, refuse, presents, foreign_after_hide;
  unsigned width, stride, height, origin, size;
  unsigned long long surface_size;
  APPLE_AGX_SCANOUT_U64 request, receipt, surface, layer[2];
  unsigned layer_width, layer_origin, layer_size;
  PICTURE next, shown;
  int stuck;
} b;
static ADMISSION_CONTEXT c;
static ADMISSION_SCANOUT_RUNTIME r;
static ADMISSION_ALLOCATION_HANDLE allocations[4];

static APPLE_AGX_SCANOUT_BOOL bread32(void *x, unsigned o, unsigned *v) {
  (void)x;
  switch (o - APPLE_AGX_SCANOUT_MMIO_OFFSET) {
  case APPLE_AGX_SCANOUT_REG_IRQ_STATUS: *v = irq; return 1;
  case APPLE_AGX_SCANOUT_REG_STATE: *v = b.state; return 1;
  case APPLE_AGX_SCANOUT_REG_RESULT: *v = b.result; return 1;
  }
  return 0;
}
static APPLE_AGX_SCANOUT_BOOL bread64(void *x, unsigned o, APPLE_AGX_SCANOUT_U64 *v) {
  (void)x;
  o -= APPLE_AGX_SCANOUT_MMIO_OFFSET;
  if (o == APPLE_AGX_SCANOUT_REG_LATCHED_SEQUENCE) *v = latch;
  else if (o == APPLE_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) *v = b.receipt;
  else return 0;
  return 1;
}
static void broker_command(unsigned v) {
  PICTURE p = {{0, 0}, 1, 0, 0, 0};
  assert(b.state != APPLE_AGX_SCANOUT_STATE_PENDING);
  if (b.refuse) { b.result = b.refuse; b.receipt = b.request; return; }
  if (v == APPLE_AGX_SCANOUT_CMD_PRESENT) {
    assert(b.shown.count != 2 && b.surface_size == (unsigned long long)b.stride * b.height && !(b.stride & 63) && b.stride >= b.width * 4);
    p.offset[0] = b.surface; p.width = b.width; p.origin = b.origin; p.size = b.size;
  } else {
    assert(v == APPLE_AGX_SCANOUT_CMD_COMMIT_LAYERS && r.Panel.Scanout.TwoLayers);
    p.count = b.count; p.offset[0] = b.layer[0]; p.offset[1] = b.layer[1];
    p.width = b.layer_width; p.origin = b.layer_origin; p.size = b.layer_size;
  }
  assert(!(p.offset[0] & 0xffff) && p.offset[0] < POOL);
  b.result = APPLE_AGX_SCANOUT_BROKER_OK;
  b.next = p;
  ++b.presents;
  b.state = APPLE_AGX_SCANOUT_STATE_PENDING;
}
static APPLE_AGX_SCANOUT_BOOL bwrite32(void *x, unsigned o, unsigned v) {
  (void)x;
  o -= APPLE_AGX_SCANOUT_MMIO_OFFSET;
  if (o == APPLE_AGX_SCANOUT_REG_IRQ_STATUS) irq &= ~v;
  if (o == APPLE_AGX_SCANOUT_REG_WIDTH) b.width = v;
  if (o == APPLE_AGX_SCANOUT_REG_HEIGHT) b.height = v;
  if (o == APPLE_AGX_SCANOUT_REG_STRIDE) b.stride = v;
  if (o == APPLE_AGX_SCANOUT_REG_DEST_ORIGIN) b.origin = v;
  if (o == APPLE_AGX_SCANOUT_REG_DEST_SIZE) b.size = v;
  if (o == APPLE_AGX_SCANOUT_REG_LAYER_COUNT) b.count = v;
  if (o == APPLE_AGX_SCANOUT_REG_LAYER0 + APPLE_AGX_SCANOUT_LAYER_WIDTH) b.layer_width = v;
  if (o == APPLE_AGX_SCANOUT_REG_LAYER0 + APPLE_AGX_SCANOUT_LAYER_DST_ORIGIN) b.layer_origin = v;
  if (o == APPLE_AGX_SCANOUT_REG_LAYER0 + APPLE_AGX_SCANOUT_LAYER_DST_SIZE) b.layer_size = v;
  if (o == APPLE_AGX_SCANOUT_REG_COMMAND) broker_command(v);
  return 1;
}
static APPLE_AGX_SCANOUT_BOOL bwrite64(void *x, unsigned o, APPLE_AGX_SCANOUT_U64 v) {
  (void)x;
  o -= APPLE_AGX_SCANOUT_MMIO_OFFSET;
  if (o == APPLE_AGX_SCANOUT_REG_REQUEST_SEQUENCE) b.request = v;
  if (o == APPLE_AGX_SCANOUT_REG_SURFACE_OFFSET) b.surface = v;
  if (o == APPLE_AGX_SCANOUT_REG_SURFACE_SIZE) b.surface_size = v;
  if (o == APPLE_AGX_SCANOUT_REG_LAYER0 + APPLE_AGX_SCANOUT_LAYER_SURFACE_OFFSET) b.layer[0] = v;
  if (o == APPLE_AGX_SCANOUT_REG_LAYER1 + APPLE_AGX_SCANOUT_LAYER_SURFACE_OFFSET) b.layer[1] = v;
  return 1;
}
static void swap_ends(int latched) {
  unsigned o = fakeIrql;
  assert(b.state == APPLE_AGX_SCANOUT_STATE_PENDING);
  b.state = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  b.receipt = b.request;
  if (latched) { b.shown = b.next; latch = b.request; irq = APPLE_AGX_SCANOUT_IRQ_LATCHED; }
  else { b.result = APPLE_AGX_SCANOUT_BROKER_PRESENT_FAILED; irq = APPLE_AGX_SCANOUT_IRQ_ERROR; }
  fakeIrql = 5; AdmissionScanoutInterrupt(&c); fakeIrql = o;
}
/* A millisecond of a PASSIVE wait: an outstanding swap latches. */
static void meanwhile(void) { if (b.state == APPLE_AGX_SCANOUT_STATE_PENDING && !b.stuck) swap_ends(1); }
/* One refresh: an outstanding swap latches, then the vertical tick. */
static void refresh(void) {
  ULONGLONG at;
  meanwhile();
  assert(AppleAgxVsyncDeadline(&r.Timeline, &at));
  fakeNow = at; fakeIrql = 2; r.TimerArmed = 0;
  AdmissionScanoutTimerDpc(&r.VsyncDpc, &r, 0, 0);
  fakeIrql = 0;
}
static int black(void) {
  return b.shown.count == 1 && b.shown.offset[0] == BLACK && b.shown.width == 64 &&
         b.shown.origin == (1248u | (768u << 16)) && b.shown.size == (64u | (64u << 16));
}
static int shows(unsigned long long address) { return b.shown.count == 1 && b.shown.offset[0] == address - BASE && b.shown.width == 2560; }
static NTSTATUS flip(unsigned long long address, unsigned a, unsigned long long id) {
  DXGKARG_SETVIDPNSOURCEADDRESS args = {0, 2, {(LONG64)address}, &allocations[a]};
  ADMISSION_MPO_COMPLETION one = {1, {0, 0}, {id, 0}};
  NTSTATUS status;
  if (id) AdmissionScanoutTagMpoFlipSet(&c, &one);
  fakeIrql = 5; status = AdmissionScanoutQueuePresent(&c, &args); fakeIrql = 0;
  if (status < 0) AdmissionScanoutClearMpoFlip(&c);
  return status;
}
static NTSTATUS two_layers(unsigned long long address, unsigned long long id) {
  APPLE_AGX_SCANOUT_LAYER l[2] = {{address - BASE, 2560 * 4 * 1600, 2560, 1600, 10240, 0, 0, 0, 0, 2560u | (1600u << 16), 0},
                                  {0x17fd0000ULL, 16384, 64, 64, 256, 0, 0, 0, 0, 64u | (64u << 16), 1}};
  ADMISSION_MPO_COMPLETION two = {2, {0, 1}, {id, id + 1}};
  NTSTATUS status;
  fakeIrql = 5; status = AdmissionScanoutMpoCommit(&c, l, 2, &two, (LONG64)address); fakeIrql = 0;
  return status;
}
/* As display.c does: the show publishes SourceVisible first. */
static void visibility(int visible) {
  if (visible) c.SourceVisible = 1;
  assert(AdmissionScanoutSetVisible(&c, visible) == 0);
  c.SourceVisible = visible;
  if (visible) (void)AdmissionScanoutQueueDeferred(&c);
}
static void mode_commit(void) { AdmissionScanoutDropHeld(&r); }
static void boot(int layers) {
  unsigned i;
  setup(&c, &r);
  memset(&b, 0, sizeof(b));
  latch = 0; retired = 0; delay_hook = meanwhile;
  b.state = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  for (i = 0; i < 4; ++i) {
    allocations[i].Object.Magic = ADMISSION_ALLOCATION_OBJECT_MAGIC;
    allocations[i].ScanoutCapable = 1;
    allocations[i].Object.Description = (ADMISSION_ALLOCATION_DESCRIPTION){APPLE_AGX_SCANOUT_FORMAT_BGRA8888, 2560, 1600, 10240, 4, 10240ULL * 1600};
  }
  c.DisplayActive = c.SourceVisible = 1;
  c.CommittedWidth = 2560; c.CommittedHeight = 1600; c.CommittedStride = 10240;
  c.Memory.Topology.Local.Base = BASE;
  r.Panel.PoolIpa = 0x900000000ULL; r.Panel.PoolBytes = r.Panel.Scanout.PoolBytes = POOL;
  r.Panel.Visible = 1;
  r.Panel.Scanout.NextSequence = 100;
  r.Panel.Scanout.Capabilities |= APPLE_AGX_SCANOUT_CAP_SCALED_SOURCE | (layers ? APPLE_AGX_SCANOUT_CAP_TWO_LAYERS : 0);
  r.Panel.Scanout.TwoLayers = (APPLE_AGX_SCANOUT_BOOL)layers;
  r.Panel.Scanout.Io.Read32 = bread32; r.Panel.Scanout.Io.Read64 = bread64;
  r.Panel.Scanout.Io.Write32 = bwrite32; r.Panel.Scanout.Io.Write64 = bwrite64;
  assert(AppleAgxFixedPanelCommit(&r.Panel, 0, 0, 2560, 1600, 10240, APPLE_AGX_SCANOUT_FORMAT_BGRA8888) == AppleAgxFixedPanelOk);
  r.BlackReady = 1; r.BlackOffset = BLACK;
  AdmissionScanoutControlInterrupt(&c, 1);
}
#define OLD 0x1502990000ULL
#define NEW 0x1503930000ULL
#define THIRD 0x1500410000ULL
static void settled(void) { assert(!r.PresentGate && !r.PendingValid && !r.BlackSwap && !r.PlaneOffPending && !r.Faulted); }

int main(int argc, char **argv) {
  int layers = argc > 1 && argv[1][0] == '2';
  (void)&finish_start; (void)&pending;

  /* EXP3273, off: hide, power commit, hide.  Black before the DDI returns. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); assert(shows(OLD) && last_present_id == 10);
  visibility(0); assert(black() && c.HiddenSource.BlackLatches == 1);
  mode_commit(); visibility(0); assert(b.presents == 2 && black());
  { unsigned k, n = notifications; for (k = 0; k < 120; ++k) refresh(); assert(notifications == n + 120 && black() && b.presents == 2); }
  /* Wake: the same old primary, 12 ms later a flip, still no visibility.
   * The flip is reported at the next vsync and nothing is scanned. */
  mode_commit(); assert(!flip(OLD, 0, 0)); refresh(); assert(black());
  assert(last_type == DXGK_INTERRUPT_CRTC_VSYNC && last_address == (LONG64)OLD);
  assert(!flip(NEW, 1, 77)); assert(r.PlaneOffPending); refresh();
  assert(last_type == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 && last_present_id == 77 && black());
  visibility(1); refresh(); assert(shows(NEW)); settled();
  puts("EXP3273 order: black, flip reported, new frame shown PASS");

  /* Windows switches the vsync off while the display is off, for 400 s, and
   * on again around the wake's flip: reported at the first vsync. */
  { int on_first; for (on_first = 0; on_first < 2; ++on_first) {
    boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0);
    assert(!AdmissionScanoutControlInterrupt(&c, 0)); fakeNow += 4000000000ULL;
    if (on_first) assert(!AdmissionScanoutControlInterrupt(&c, 1));
    assert(!flip(NEW, 1, 78) && last_present_id == 10);
    if (!on_first) assert(!AdmissionScanoutControlInterrupt(&c, 1));
    refresh(); assert(last_present_id == 78 && black());
    assert(timing_kind == ADMISSION_MPO_TIMING_REPORT_UNSCANNED && timing_mask == 1 && timing_id == 78);
    visibility(1); refresh(); assert(shows(NEW)); settled(); } }
  puts("vsync off over the sleep PASS");

  /* A plane-off report does not overwrite a waiting one. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); assert(!flip(NEW, 1, 79));
  { ADMISSION_MPO_COMPLETION off = {1, {0, 0}, {80, 0}};
    assert(AdmissionScanoutMpoPlaneOffSet(&c, &off) == STATUS_DEVICE_BUSY); refresh(); assert(last_present_id == 79);
    assert(!AdmissionScanoutMpoPlaneOffSet(&c, &off)); refresh(); assert(last_present_id == 80); settled(); }
  puts("plane off behind a hidden flip PASS");

  /* Many flips while hidden: each PresentId once, in order; the last shows. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0);
  assert(!flip(NEW, 1, 20) && flip(THIRD, 2, 21) == STATUS_DEVICE_BUSY); refresh(); assert(last_present_id == 20);
  assert(!flip(THIRD, 2, 21)); refresh(); assert(last_present_id == 21 && black());
  visibility(1); refresh(); assert(shows(THIRD) && b.presents == 3); settled();
  /* Shown between the driver's look at the source and the deferral: stored,
   * no swap without the gate, on the panel after the next tick. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); r.Panel.Visible = 1;
  { DXGKARG_SETVIDPNSOURCEADDRESS late = {0, 2, {(LONG64)NEW}, &allocations[1]};
    unsigned before = b.presents;
    assert(!AdmissionScanoutDeferPresent(&c, &r, &late, NEW - BASE, APPLE_AGX_SCANOUT_FORMAT_BGRA8888) && b.presents == before && !r.PresentGate);
    late.PrimarySegment = 1; assert(AdmissionScanoutDeferPresent(&c, &r, &late, NEW - BASE, 1) == STATUS_INVALID_PARAMETER); }
  c.SourceVisible = 1; refresh(); refresh(); assert(shows(NEW)); settled();
  puts("address changes while hidden PASS");

  /* No new picture: shown without a program, the picture before the hide. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); visibility(1); refresh(); assert(shows(OLD)); settled();
  /* Moved or destroyed while hidden: black until a flip. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0);
  AdmissionScanoutForget(&c, &allocations[1], 0); assert(!c.HiddenSource.HeldDropped);
  AdmissionScanoutForget(&c, &allocations[0], 0); assert(c.HiddenSource.HeldDropped == 1);
  visibility(1); refresh(); refresh(); assert(black());
  assert(!flip(NEW, 1, 30)); refresh(); assert(shows(NEW) && last_present_id == 30); settled();
  visibility(0); assert(black()); /* that flip replaced the black surface */
  /* Programmed while hidden: a paging copy does not drop it, its end does. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); assert(!flip(NEW, 1, 0));
  refresh(); assert(last_type == DXGK_INTERRUPT_CRTC_VSYNC && last_address == (LONG64)NEW && black());
  AdmissionScanoutForget(&c, &allocations[1], 0); assert(!c.HiddenSource.HeldDropped);
  AdmissionScanoutForget(&c, &allocations[1], 1); visibility(1); refresh(); assert(black()); settled();
  /* A mode commit without a program: nothing old comes back. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); mode_commit(); visibility(1); refresh(); assert(black()); settled();
  puts("eviction, destruction and a show without a new frame PASS");

  /* Hidden behind a flip in flight: its latch is reported, black follows. */
  boot(layers); assert(!flip(OLD, 0, 10)); visibility(0);
  assert(last_present_id == 10 && black() && b.presents == 2); settled();
  /* A mode set faster than one refresh: the new primary follows the black
   * swap by itself although the show found the gate taken. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); b.stuck = 1; visibility(0);
  assert(c.HiddenSource.BlackTimeouts == 1 && r.BlackSwap); b.stuck = 0;
  mode_commit(); assert(!flip(THIRD, 2, 0)); visibility(1); assert(b.presents == 2);
  meanwhile(); assert(b.presents == 3); refresh(); assert(shows(THIRD)); settled();
  puts("hide and show around a swap in flight PASS");

  /* The black swap fails: offered again per tick, then given up; flips and
   * vsyncs go on. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); b.stuck = 1; visibility(0);
  swap_ends(0); assert(!r.BlackSwap && !r.PresentGate); refresh(); assert(r.BlackSwap); b.stuck = 0; refresh(); assert(black()); settled();
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); b.stuck = 1; visibility(0);
  { unsigned k; for (k = 0; k < 3; ++k) { swap_ends(0); b.stuck = 1; refresh(); } }
  assert(c.HiddenSource.BlackFailures == 3 && !r.BlackSwap); settled(); b.stuck = 0;
  assert(!flip(NEW, 1, 40)); refresh(); assert(last_present_id == 40); visibility(1); refresh(); assert(shows(NEW)); settled();
  /* A flip that failed is not sent again under a hidden source. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); assert(!flip(NEW, 1, 50)); b.stuck = 1; visibility(0); b.stuck = 0;
  swap_ends(0); refresh(); refresh(); assert(last_present_id == 50 && black()); settled();
  puts("failed swaps PASS");

  if (layers) {
    /* Two planes hidden: slot 1 leaves with the black swap; a two-plane
     * commit while hidden is reported per plane and shown later. */
    boot(1); assert(!two_layers(OLD, 60)); refresh(); assert(b.shown.count == 2 && last_mpo_count == 2);
    visibility(0); assert(black() && !r.Slot1Shown && !retired);
    assert(!two_layers(NEW, 70) && two_layers(NEW, 72) == STATUS_DEVICE_BUSY); refresh();
    assert(last_mpo_count == 2 && last_mpo_id[0] == 70 && last_mpo_id[1] == 71 && black());
    visibility(1); refresh(); assert(b.shown.count == 2 && b.shown.offset[0] == NEW - BASE && r.Slot1Shown); settled();
    visibility(0); visibility(1); refresh(); assert(shows(NEW)); settled();
    puts("two planes PASS");
  }

  /* A dark panel: flips are reported too, no black swap reaches the broker;
   * a source hidden while dark is black once the panel is lit. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh();
  r.DisplayDark = 1; (void)AppleAgxFixedPanelSetVisible(&r.Panel, 0, 0);
  assert(!flip(NEW, 1, 80)); refresh(); assert(last_present_id == 80 && b.presents == 1);
  visibility(0); refresh(); assert(b.presents == 1);
  AdmissionScanoutDisplayPowerShow(&c); refresh(); assert(black());
  visibility(1); refresh(); assert(shows(NEW)); settled();
  puts("dark panel PASS");

  /* Switched off: hidden shows what it showed before, flips still end. */
  boot(layers); r.BlackReady = 0; assert(!flip(OLD, 0, 10)); refresh(); visibility(0);
  assert(retired == 1 && b.presents == 1 && !flip(NEW, 1, 90)); refresh(); assert(last_present_id == 90 && shows(OLD));
  visibility(1); refresh(); assert(shows(NEW)); settled();
  /* Teardown waits for the black swap. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); b.stuck = 1; visibility(0);
  r.Panel.Ownership = AppleAgxFixedPanelUnregistered; assert(AdmissionScanoutStop(&c) == STATUS_DEVICE_BUSY && !freed);
  swap_ends(1); assert(AdmissionScanoutStop(&c) == 0 && freed);
  puts("switch off and teardown PASS");
  return 0;
}
