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
typedef struct { struct { ULONG Magic; ADMISSION_ALLOCATION_DESCRIPTION Description; } Object; int ScanoutCapable, Win32ClassId; } ADMISSION_ALLOCATION_HANDLE;
typedef struct { ULONG VidPnSourceId, PrimarySegment; struct { LONG64 QuadPart; } PrimaryAddress; HANDLE hAllocation; struct { ULONG ModeChange : 1, FlipImmediate : 1, FlipOnNextVSync : 1; } Flags; } DXGKARG_SETVIDPNSOURCEADDRESS;
/* The WDK's Set3 arguments, only the fields the driver reads. */
typedef struct { int left, top, right, bottom; } RECT;
typedef struct { struct { ULONG Value; } Flags, Blend; RECT SrcRect, DstRect, ClipRect; int Rotation, ColorSpaceType; ULONG StretchQuality; } DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3;
typedef struct { HANDLE hAllocation; ULONG SegmentId; struct { LONG64 QuadPart; } SegmentAddress; } DXGK_PRIMARYCONTEXTDATA;
typedef struct { ULONG LayerIndex; ULONGLONG PresentId; struct { ULONG Enabled : 1, FlipImmediate : 1, FlipOnNextVSync : 1; } InputFlags; struct { ULONG Value; } OutputFlags; ULONG ContextCount; DXGK_PRIMARYCONTEXTDATA **ppContextData; DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3 PlaneAttributes; } DXGK_MULTIPLANE_OVERLAY_PLANE3;
typedef struct { ULONG VidPnSourceId, PlaneCount; DXGK_MULTIPLANE_OVERLAY_PLANE3 **ppPlanes; struct { ULONG Value; } OutputFlags; } DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3;
typedef uintptr_t ULONG_PTR;
typedef int D3DKMDT_VIDPN_PRESENT_PATH_SCALING;
#define D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 0
#define D3DDDI_ROTATION_IDENTITY 1
#define D3DDDIFMT_A8R8G8B8 21
#define D3DDDIFMT_A8B8G8R8 32
#define ADMISSION_DISPLAY_SCALED_MODES 1
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *f) { LARGE_INTEGER n = {(long long)fakeNow}; if (f) f->QuadPart = 10000000; return n; }
static int KeInsertQueueDpc(KDPC *d, void *a, void *b) { (void)a; (void)b; d->Queued = 1; return 1; }
typedef struct { ULONGLONG GuestIpaAddress, Bytes; } ADMISSION_SCANOUT_MEMORY_VIEW;
typedef int APPLE_AGX_LOCAL_SEGMENT_ADDRESS_RESULT;
#define AppleAgxLocalSegmentAddressOk 0
#define BASE 0x1500000000ULL
#define POOL 0x18000000ULL
#define BLACK (POOL - 0x10000ULL)
#define OLD 0x1502990000ULL
#define NEW 0x1503930000ULL
#define THIRD 0x1500410000ULL
static int AdmissionAllocationDescriptionValid(const ADMISSION_ALLOCATION_DESCRIPTION *d) { return d->Width != 0; }
static int AdmissionScanoutSourceModeSupported(ADMISSION_CONTEXT *c, ULONG w, ULONG h, ULONG s) { (void)c; return w && h && s; }
static ULONG AdmissionScanoutFormatCode(ADMISSION_CONTEXT *c, D3DDDIFORMAT f) { (void)c; return (ULONG)f; }
static int AdmissionScanoutFormatSupported(ADMISSION_CONTEXT *c, D3DDDIFORMAT f) { (void)c; return f != 0; }
static NTSTATUS AdmissionMpoScratchPrepare(ADMISSION_CONTEXT *c, const ADMISSION_MPO_PLANE_INPUT *p, ADMISSION_MPO_RESULT *r, ULONG *i, ULONG *z) { (void)c; (void)p; (void)r; (void)i; (void)z; assert(!"no clipped plane here"); return -1; }
static NTSTATUS AdmissionScanoutQueuePresent(ADMISSION_CONTEXT *c, const DXGKARG_SETVIDPNSOURCEADDRESS *a);
static NTSTATUS AdmissionDdiSetVidPnSourceAddress(ADMISSION_CONTEXT *c, const DXGKARG_SETVIDPNSOURCEADDRESS *a) { return AdmissionScanoutQueuePresent(c, a); }
static int AdmissionMemoryRuntimeScanoutView(ADMISSION_CONTEXT *c, ADMISSION_SCANOUT_MEMORY_VIEW *v) { (void)c; v->GuestIpaAddress = 0x900000000ULL; v->Bytes = POOL; return 0; }
static int AppleAgxLocalSegmentAddressToGpuVa(ULONG a, ULONG b, ULONGLONG base, ULONGLONG n, ULONGLONG z, ULONGLONG address, ULONGLONG size, ULONGLONG y, APPLE_AGX_U64 *o) {
  (void)a; (void)b; (void)z; (void)y; *o = address - base; return address < base || *o + size > n; }
/*REAL*/

typedef struct { unsigned long long offset[2]; unsigned count, width, origin, size; } PICTURE;
static struct {
  unsigned state, result, count, refuse, presents, foreign_after_hide;
  unsigned width, stride, height, origin, size;
  unsigned long long surface_size;
  APPLE_AGX_SCANOUT_U64 request, receipt, surface, layer[2];
  unsigned layer_width, layer_origin, layer_size;
  PICTURE next, shown;
  int stuck, refuse_black;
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
  case APPLE_AGX_SCANOUT_REG_ACTIVE_LAYERS: *v = b.shown.count == 2 ? 3u : 1u; return 1;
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
  if (b.refuse_black && p.offset[0] == BLACK) { b.result = APPLE_AGX_SCANOUT_BROKER_LAYER_OUTSIDE_POOL; b.receipt = b.request; return; }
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
/* The commit DPC (its deadline timer left out): the held Set3 goes out. */
static void commit_dpc(void) {
  unsigned o = fakeIrql; BOOLEAN done;
  if (!c.MpoCommitDpc.Queued) return;
  c.MpoCommitDpc.Queued = 0; fakeIrql = 2;
  if (AdmissionScanoutMpoGateFree(&c) && c.MpoHold.Valid) sync_exec(0, AdmissionMpoCommitSync, &c, 0, &done);
  fakeIrql = o;
}
/* One refresh: an outstanding swap latches, then the vertical tick. */
static void refresh(void) {
  ULONGLONG at;
  meanwhile();
  assert(AppleAgxVsyncDeadline(&r.Timeline, &at));
  fakeNow = at; fakeIrql = 2; r.TimerArmed = 0;
  AdmissionScanoutTimerDpc(&r.VsyncDpc, &r, 0, 0);
  commit_dpc();
  fakeIrql = 0;
}
/* A clock tick of a PASSIVE wait with vertical syncs going on. */
static void ticking(void) {
  ULONGLONG at;
  meanwhile();
  if (AppleAgxVsyncDeadline(&r.Timeline, &at) && at <= fakeNow) {
    fakeIrql = 2; r.TimerArmed = 0; AdmissionScanoutTimerDpc(&r.VsyncDpc, &r, 0, 0); fakeIrql = 0; }
}
static void show_tick(void) { unsigned o = fakeIrql; fakeIrql = 2; r.TimerArmed = 0; AdmissionScanoutTimerDpc(&r.VsyncDpc, &r, 0, 0); fakeIrql = o; }
static void refreshes(unsigned n) { while (n--) refresh(); }
static int black(void) {
  return b.shown.count == 1 && b.shown.offset[0] == BLACK && b.shown.width == 64 &&
         b.shown.origin == (1248u | (768u << 16)) && b.shown.size == (64u | (64u << 16));
}
static int shows(unsigned long long address) { return b.shown.count == 1 && b.shown.offset[0] == address - BASE && b.shown.width == 2560; }
static NTSTATUS flip(unsigned long long address, unsigned a, unsigned long long id) {
  DXGKARG_SETVIDPNSOURCEADDRESS args = {0, 2, {(LONG64)address}, &allocations[a], {0, 0, 1}};
  ADMISSION_MPO_COMPLETION one = {1, {0, 0}, {id, 0}};
  NTSTATUS status;
  if (id) AdmissionScanoutTagMpoFlipSet(&c, &one);
  fakeIrql = 5; status = AdmissionScanoutQueuePresent(&c, &args); fakeIrql = 0;
  if (status < 0) AdmissionScanoutClearMpoFlip(&c);
  return status;
}
/* The primary of a mode set: programmed (ContextCount 0), not a flip. */
static NTSTATUS program(unsigned long long address, unsigned a) {
  DXGKARG_SETVIDPNSOURCEADDRESS args = {0, 2, {(LONG64)address}, &allocations[a], {1, 0, 0}};
  NTSTATUS status;
  fakeIrql = 5; status = AdmissionScanoutQueuePresent(&c, &args); fakeIrql = 0;
  return status;
}
/* dxgkrnl's Set3: per LayerIndex an address (0 = plane off, NOT = not listed)
 * and PresentId; the commit DPC runs after it. */
#define NOT 1ULL
static NTSTATUS set3(unsigned long long top, unsigned long long top_id, unsigned long long bottom, unsigned long long bottom_id) {
  const unsigned long long address[2] = {top, bottom}, id[2] = {top_id, bottom_id};
  DXGK_PRIMARYCONTEXTDATA data[2], *list[2] = {&data[0], &data[1]};
  DXGK_MULTIPLANE_OVERLAY_PLANE3 plane[2], *planes[2];
  DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 args;
  RECT panel = {0, 0, 2560, 1600};
  NTSTATUS status;
  unsigned i;
  memset(plane, 0, sizeof(plane)); memset(&args, 0, sizeof(args));
  for (i = 0; i < 2; ++i) {
    if (address[i] == NOT) continue;
    data[i] = (DXGK_PRIMARYCONTEXTDATA){&allocations[address[i] == NEW ? 1 : address[i] == THIRD ? 2 : 0], 2, {(LONG64)address[i]}};
    plane[i].LayerIndex = i; plane[i].PresentId = id[i];
    plane[i].InputFlags.Enabled = address[i] != 0; plane[i].InputFlags.FlipOnNextVSync = 1;
    plane[i].ContextCount = 1; plane[i].ppContextData = &list[i];
    plane[i].PlaneAttributes.SrcRect = plane[i].PlaneAttributes.DstRect = plane[i].PlaneAttributes.ClipRect = panel;
    plane[i].PlaneAttributes.Rotation = D3DDDI_ROTATION_IDENTITY;
    plane[i].PlaneAttributes.Blend.Value = i == 0;
    planes[args.PlaneCount++] = &plane[i];
  }
  args.ppPlanes = planes;
  fakeIrql = 5; status = AdmissionMpoSetVidPnSourceAddress3(&c, &args); fakeIrql = 0;
  commit_dpc();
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
static void mode_commit(void) { assert(!AdmissionScanoutCommit(&c, 2560, 1600, 10240, D3DDDIFMT_A8R8G8B8, AppleAgxFixedPanelScalingIdentity)); }
static void boot(int layers) {
  unsigned i;
  setup(&c, &r);
  memset(&b, 0, sizeof(b));
  latch = 0; publishes_due = 0; delay_hook = meanwhile;
  b.state = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  for (i = 0; i < 4; ++i) {
    allocations[i].Object.Magic = ADMISSION_ALLOCATION_OBJECT_MAGIC;
    allocations[i].ScanoutCapable = 1;
    allocations[i].Object.Description = (ADMISSION_ALLOCATION_DESCRIPTION){APPLE_AGX_SCANOUT_FORMAT_BGRA8888, 2560, 1600, 10240, 4, 10240ULL * 1600};
  }
  c.DisplayActive = c.SourceVisible = 1; c.CommittedFormat = APPLE_AGX_SCANOUT_FORMAT_BGRA8888; c.MpoCommitDpcReady = 1;
  r.ShowDelay100ns = ADMISSION_SCANOUT_SHOW_DELAY_MS * 10000ULL;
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

  if (layers) {
    /* The same order through the real Set3, its hold and the commit DPC, with
     * the recorded 12.0 ms between the wake's program and its flip. */
    int black_on;
    for (black_on = 0; black_on < 2; ++black_on) {
      unsigned long long wake; LONG reported;
      boot(1); r.BlackReady = (BOOLEAN)black_on;
      assert(!set3(OLD, 6133, NOT, 0)); refresh(); assert(shows(OLD) && last_present_id == 6133);
      assert(!set3(0, 6134, NOT, 0)); visibility(0); mode_commit(); visibility(0);
      refresh(); assert(last_present_id == 6134); refreshes(1200);
      assert(!c.HiddenSource.ForcedShows && !r.Panel.Visible && (black_on ? black() : shows(OLD)));
      mode_commit(); assert(!program(OLD, 0)); fakeNow += 120000; wake = fakeNow;
      reported = c.Mpo.ReportedIds0; c.MpoPublishTime100ns = fakeNow; publishes_due = 0;
      assert(!set3(NEW, 6135, NOT, 0)); refresh();
      assert(last_present_id == 6135 && timing_kind == ADMISSION_MPO_TIMING_REPORT_UNSCANNED && c.Mpo.ReportedIds0 == reported + 1);
      refresh(); assert(last_type == DXGK_INTERRUPT_CRTC_VSYNC && last_address == (LONG64)NEW);
      /* No visibility call: black (or the old picture) for 500 ms, not ever. */
      while (fakeNow < wake + 4800000) { refresh(); assert(!r.Panel.Visible); }
      refreshes(3); assert(shows(NEW) && c.SourceVisible && c.HiddenSource.ForcedShows == 1 && publishes_due == 1 && !c.HiddenSource.ShowCalls);
      assert(c.HiddenSource.LastShowWaitMs >= 500 && c.HiddenSource.LastShowWaitMs <= 520); settled();
      assert(!set3(THIRD, 6136, NOT, 0)); refresh(); assert(shows(THIRD) && last_present_id == 6136 && timing_kind == ADMISSION_MPO_TIMING_LATCH);
      /* The call comes after all, then the next display off. */
      { unsigned n = b.presents; visibility(1); refresh(); assert(b.presents == n && c.HiddenSource.LateShowCalls == 1); }
      visibility(0); refreshes(200); assert(!r.Panel.Visible && c.HiddenSource.ForcedShows == 1); settled();
    }
    puts("EXP3273 order through Set3, no visibility call PASS");
  }

  { /* The wait for the call, and what must not end it. */
    unsigned n;
    #define WAKE(first) do { boot(layers); first; assert(!flip(OLD, 0, 10)); refresh(); visibility(0); mode_commit(); } while (0)
    /* The call comes in time: no forced show, before or after. */
    WAKE((void)0); assert(!flip(NEW, 1, 20)); refreshes(6); visibility(1); refreshes(100);
    assert(shows(NEW) && c.HiddenSource.ShowCalls == 1 && !c.HiddenSource.ForcedShows && c.HiddenSource.LastShowWaitMs >= 80 && c.HiddenSource.LastShowWaitMs <= 110); settled();
    /* The usual mode set: programmed, then the call, no flip before it. */
    WAKE((void)0); assert(!program(NEW, 1)); visibility(1); refresh(); assert(shows(NEW) && c.HiddenSource.ShowCalls == 1 && !c.HiddenSource.LastShowWaitMs); visibility(1); assert(c.HiddenSource.ShowCalls == 1);
    /* Vertical syncs go off as soon as the flip is reported. */
    WAKE((void)0); assert(!flip(NEW, 1, 20)); refresh(); assert(last_present_id == 20);
    assert(!AdmissionScanoutControlInterrupt(&c, 0) && r.VsyncTimer.Armed && r.TimerForShow); n = notifications;
    { unsigned notes = vsync_notes; fakeNow = r.TimerDue; fakeIrql = 2; AdmissionScanoutTimerDpc(&r.VsyncDpc, &r, 0, 0); fakeIrql = 0; assert(vsync_notes == notes); } meanwhile();
    assert(shows(NEW) && c.HiddenSource.ForcedShows == 1 && notifications == n && !r.TimerArmed); settled();
    /* ... and on again before the show: the grid is back. */
    WAKE((void)0); assert(!flip(NEW, 1, 20)); refresh(); assert(!AdmissionScanoutControlInterrupt(&c, 0) && r.TimerForShow);
    assert(!AdmissionScanoutControlInterrupt(&c, 1) && !r.TimerForShow && r.TimerArmed); n = notifications; refresh(); assert(notifications == n + 1); refreshes(40); assert(shows(NEW));
    /* Off while the source is hidden and before the flip: its DPC arms it. */
    WAKE((void)0); assert(!AdmissionScanoutControlInterrupt(&c, 0) && !r.TimerArmed); n = dpcs;
    assert(!flip(NEW, 1, 20) && dpcs > n); fakeIrql = 2; AdmissionScanoutDpc(&c); fakeIrql = 0; assert(r.TimerArmed && r.TimerForShow);
    /* Not without a commit after the last hide, a flip after the commit, or with 0. */
    boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); assert(!flip(NEW, 1, 20)); refreshes(300); assert(!r.Panel.Visible);
    WAKE((void)0); assert(!program(NEW, 1)); refreshes(300); assert(!r.Panel.Visible && !r.HiddenFlipTime);
    WAKE((void)0); assert(!flip(NEW, 1, 20)); refreshes(6); visibility(0); refreshes(300); assert(!r.Panel.Visible);
    WAKE((void)0); assert(!flip(NEW, 1, 20)); refreshes(6); mode_commit(); refreshes(300); assert(!r.Panel.Visible);
    WAKE((void)0); assert(!flip(NEW, 1, 20)); refreshes(24); mode_commit(); assert(!flip(THIRD, 2, 21)); refreshes(24); assert(!r.Panel.Visible); refreshes(10); assert(shows(THIRD));
    /* Switched off the source stays hidden, but the wait is still measured. */
    WAKE(r.ShowDelay100ns = 0); assert(!flip(NEW, 1, 20)); refreshes(300); assert(!r.Panel.Visible && black());
    visibility(1); refresh(); assert(shows(NEW) && c.HiddenSource.ShowCalls == 1 && c.HiddenSource.LastShowWaitMs > 4000);
    WAKE((void)0); assert(!flip(NEW, 1, 20)); c.DisplayActive = 0; refreshes(300); assert(!r.Panel.Visible && !r.HiddenFlipTime);
    /* Not when its picture is gone or its planes are off again. */
    WAKE((void)0); assert(!flip(NEW, 1, 20)); refresh(); AdmissionScanoutForget(&c, &allocations[1], 1); refreshes(300);
    assert(!r.Panel.Visible && !r.HiddenFlipTime); assert(!flip(THIRD, 2, 21)); refreshes(300); assert(layers || shows(THIRD));
    WAKE((void)0); assert(!flip(NEW, 1, 20)); refresh(); assert(!AdmissionScanoutMpoPlaneOff(&c, 21)); refreshes(300); assert(!r.Panel.Visible);
    if (layers) { WAKE((void)0); assert(!set3(NEW, 20, NOT, 0)); refresh(); assert(!set3(0, 21, NOT, 0)); refreshes(300); assert(!r.Panel.Visible); settled(); }
    puts("the wait for the visibility call PASS");
  }

  /* A program and a flip in one refresh: the flip's id, then its address; the
   * older address does not come after it. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); mode_commit();
  assert(!program(THIRD, 2) && !flip(NEW, 1, 20)); refresh(); assert(last_present_id == 20);
  { unsigned k; for (k = 0; k < 3; ++k) { refresh(); assert(last_type == DXGK_INTERRUPT_CRTC_VSYNC && last_address == (LONG64)NEW); } }
  /* Hidden behind a flip in flight: its latch, then the hidden address. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); assert(!flip(NEW, 1, 0)); r.BlackReady = 0; b.stuck = 1; visibility(0); b.stuck = 0;
  assert(!flip(THIRD, 2, 0)); meanwhile(); assert(last_address == (LONG64)NEW); refresh(); assert(last_address == (LONG64)THIRD);
  /* A visible flip before the vsync of a hidden one. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); r.BlackReady = 0; visibility(0); assert(!program(NEW, 1)); r.Panel.DeferredValid = 0; visibility(1); assert(!flip(THIRD, 2, 0)); meanwhile(); refresh(); refresh(); assert(last_address == (LONG64)THIRD);
  /* Shown before its vsync: a newer flip is not followed by the old address. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); assert(!flip(NEW, 1, 0)); visibility(1); meanwhile(); assert(last_address == (LONG64)NEW);
  assert(!flip(THIRD, 2, 0)); meanwhile(); refresh(); refresh(); assert(last_address == (LONG64)THIRD);
  puts("addresses of hidden flips PASS");

  /* Hidden since the start, nothing ever latched: the flip is reported. */
  boot(layers); r.BlackReady = 0; r.Panel.Visible = 0; c.SourceVisible = 0; assert(!r.Timeline.ActiveValid);
  { unsigned k = dpcs; assert(!flip(NEW, 1, 5) && dpcs > k); fakeIrql = 2; AdmissionScanoutDpc(&c); fakeIrql = 0; assert(r.TimerArmed); }
  refresh(); assert(last_present_id == 5); visibility(1); refresh(); assert(shows(NEW)); settled();
  puts("hidden flip before the first latch PASS");

  /* The hide waits by the clock, not by counting 1 ms sleeps of up to 15.6 ms. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); b.stuck = 1;
  { ULONGLONG t = fakeNow; visibility(0); assert(c.HiddenSource.BlackTimeouts == 1 && fakeNow - t >= ADMISSION_SCANOUT_BLACK_WAIT_MS * 10000 && fakeNow - t <= ADMISSION_SCANOUT_BLACK_WAIT_MS * 10000 + 156250); }
  puts("hide wait PASS");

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
  { DXGKARG_SETVIDPNSOURCEADDRESS late = {0, 2, {(LONG64)NEW}, &allocations[1], {0, 0, 1}};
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
  /* The tick that shows the held picture falls into its destruction: the
   * destroyed one is never sent, whichever comes first. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); mode_commit(); assert(!flip(NEW, 1, 20)); refresh();
  { unsigned n = b.presents; fakeNow += 6000000; between = show_tick;
    AdmissionScanoutForget(&c, &allocations[1], 1); assert(c.HiddenSource.HeldDropped == 1 && b.presents == n);
    between = 0; refreshes(3); assert(black() && b.presents == n && !c.HiddenSource.ForcedShows); }
  assert(!flip(THIRD, 2, 21)); refreshes(40); assert(shows(THIRD)); settled();
  /* Destroyed on the panel, before any hide: a hide does not keep it. */
  boot(layers); assert(!(layers ? set3(OLD, 10, NOT, 0) : flip(OLD, 0, 10))); refresh();
  AdmissionScanoutForget(&c, &allocations[1], 1); visibility(0); visibility(1); refresh(); assert(shows(OLD));
  AdmissionScanoutForget(&c, &allocations[0], 0); visibility(0); visibility(1); refresh(); assert(shows(OLD));
  AdmissionScanoutForget(&c, &allocations[0], 1); visibility(0); visibility(1); refresh(); assert(black());
  assert(!flip(NEW, 1, 30)); refresh(); assert(shows(NEW)); visibility(0); visibility(1); refresh(); assert(shows(NEW)); settled();
  /* A move that lost the race to the show or to a program drops nothing. */
  { ADMISSION_SCANOUT_FORGET_ARGS lost = {&r, &allocations[1], 0};
    LONG n = c.HiddenSource.HeldDropped; assert(AdmissionScanoutForgetSync(&lost)); visibility(0); visibility(1); refresh(); assert(shows(NEW));
    visibility(0); assert(!flip(NEW, 1, 31) && AdmissionScanoutForgetSync(&lost) && c.HiddenSource.HeldDropped == n);
    refresh(); visibility(1); refresh(); assert(shows(NEW)); settled(); }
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
    visibility(0); assert(black() && !r.Slot1Shown && !c.Mpo.LastSlot1RetireStage);
    assert(!two_layers(NEW, 70) && two_layers(NEW, 72) == STATUS_DEVICE_BUSY); refresh();
    assert(last_mpo_count == 2 && last_mpo_id[0] == 70 && last_mpo_id[1] == 71 && black());
    visibility(1); refresh(); assert(shows(NEW) && !r.Slot1Shown); settled();
    visibility(0); visibility(1); refresh(); assert(shows(NEW)); settled();
    /* The primary is LayerIndex 0, the top plane.  The call shows it alone,
     * and a later flip of it does not bring the other plane back. */
    /* A dark panel takes no two-plane commit even if it counts as visible. */
    boot(1); assert(!set3(OLD, 60, THIRD, 61)); refresh(); r.DisplayDark = 1;
    { unsigned n = b.presents; assert(!set3(NEW, 62, THIRD, 63)); refresh(); assert(b.presents == n && last_mpo_count == 2 && last_mpo_id[0] == 62 && last_mpo_id[1] == 63); }
    boot(1); assert(!set3(OLD, 60, THIRD, 61)); refresh(); assert(b.shown.count == 2 && b.shown.offset[0] == THIRD - BASE && b.shown.offset[1] == OLD - BASE);
    visibility(0); assert(black()); visibility(1); refresh(); assert(shows(OLD)); settled();
    visibility(0); mode_commit(); assert(!set3(NEW, 62, THIRD, 63)); refresh(); assert(last_mpo_count == 2 && last_mpo_id[0] == 62 && last_mpo_id[1] == 63);
    visibility(1); refresh(); assert(shows(NEW) && !r.Slot1Shown); settled();
    assert(!set3(OLD, 64, NOT, 0)); refresh(); assert(shows(OLD) && last_present_id == 64);
    assert(!set3(NOT, 0, THIRD, 65)); refresh(); assert(b.shown.count == 2); settled();
    /* Without the call the flip's own planes are shown. */
    visibility(0); mode_commit(); assert(!set3(NEW, 66, THIRD, 67)); refreshes(40);
    assert(c.HiddenSource.ForcedShows == 1 && b.shown.count == 2 && b.shown.offset[0] == THIRD - BASE && b.shown.offset[1] == NEW - BASE && r.Slot1Shown); settled();
    /* After the hide a Set3 of one plane is one plane. */
    visibility(0); mode_commit(); assert(!set3(NEW, 73, NOT, 0)); refreshes(40); assert(shows(NEW) && !r.Slot1Shown); settled();
    assert(!set3(NEW, 74, THIRD, 75)); refresh(); assert(b.shown.count == 2); settled();
    /* Only the other plane listed after the hide: the primary is not on. */
    visibility(0); assert(black() && !set3(NOT, 0, OLD, 76)); refresh(); visibility(1); refresh(); assert(shows(OLD)); settled();
    /* Destroyed on the panel, sent as planes: a hide does not keep it, nor
     * after it was shown again; one of an older flip changes nothing. */
    assert(!set3(NEW, 81, OLD, 82)); refresh(); AdmissionScanoutForget(&c, &allocations[2], 1); visibility(0); visibility(1); refresh(); assert(shows(NEW));
    AdmissionScanoutForget(&c, &allocations[1], 1); visibility(0); visibility(1); refresh(); assert(black());
    assert(!set3(THIRD, 83, NOT, 0)); refresh(); assert(shows(THIRD)); assert(!set3(NEW, 84, OLD, 85)); refresh(); assert(b.shown.count == 2);
    AdmissionScanoutForget(&c, &allocations[2], 1); visibility(0); visibility(1); refresh(); assert(shows(NEW)); settled();
    assert(!set3(NEW, 86, OLD, 87)); refresh(); AdmissionScanoutForget(&c, &allocations[1], 1); visibility(0); visibility(1); refresh(); assert(black()); settled();
    /* An address flip after planes: they are not on the panel any more. */
    assert(!set3(NEW, 88, 0, 89)); refresh(); assert(shows(NEW) && !flip(THIRD, 2, 0)); refresh(); assert(shows(THIRD));
    AdmissionScanoutForget(&c, &allocations[1], 1); visibility(0); visibility(1); refresh(); assert(shows(THIRD)); settled();
    /* A V3 flip before the vsync of a hidden address. */
    visibility(0); assert(!program(NEW, 1)); r.Panel.DeferredValid = 0; visibility(1); assert(!set3(OLD, 77, THIRD, 78)); meanwhile();
    refresh(); refresh(); assert(b.shown.count == 2 && last_type == DXGK_INTERRUPT_CRTC_VSYNC && last_address == (LONG64)OLD); settled();
    assert(!set3(NEW, 79, THIRD, 80)); refresh(); assert(b.shown.count == 2); settled();
    /* No black to be had: slot 1 still leaves with the hide. */
    b.refuse_black = 1; delay_hook = ticking; visibility(0);
    assert(b.shown.count == 1 && b.shown.offset[0] == NEW - BASE && !r.Slot1Shown && c.HiddenSource.BlackFailures == 3 && !c.HiddenSource.BlackTimeouts); refreshes(5); settled();
    visibility(1); refresh(); assert(shows(NEW)); assert(!set3(OLD, 68, NOT, 0)); refresh(); assert(shows(OLD)); settled();
    /* Planes off while a hidden flip waits to be reported: both, in order. */
    boot(1); assert(!set3(OLD, 70, NOT, 0)); refresh(); visibility(0); assert(!set3(NEW, 71, NOT, 0));
    assert(set3(NOT, 0, NOT, 0) == STATUS_DEVICE_BUSY); assert(!set3(0, 72, NOT, 0) && c.MpoHold.Valid);
    refresh(); assert(last_present_id == 71); refresh(); refresh(); assert(last_present_id == 72 && c.Mpo.ReportedIds0 == c.Mpo.AcceptedIds0 && !c.MpoHold.Valid);
    assert(!set3(NOT, 0, NOT, 0)); refresh(); settled();
    puts("two planes PASS");
  }

  /* A dark panel: flips are reported too, no black swap reaches the broker;
   * a source hidden while dark is black once the panel is lit. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh();
  r.DisplayDark = 1; (void)AppleAgxFixedPanelSetVisible(&r.Panel, 0, 0);
  assert(!flip(NEW, 1, 80)); refresh(); assert(last_present_id == 80 && b.presents == 1);
  /* Dark counts by itself, whatever the panel's visibility says. */
  r.Panel.Visible = 1; assert(!flip(NEW, 1, 79)); refresh(); assert(last_present_id == 79 && b.presents == 1); r.Panel.Visible = 0;
  visibility(1); assert(!r.Panel.Visible);
  { ULONGLONG t = fakeNow; visibility(0); assert(fakeNow == t && !c.HiddenSource.BlackTimeouts); }
  refresh(); assert(b.presents == 1);
  AdmissionScanoutDisplayPowerShow(&c); refresh(); assert(black());
  visibility(1); refresh(); assert(shows(NEW)); settled();
  /* A wake without the visibility call while dark: the show waits for the
   * light, with vertical syncs on or off, and arms no timer until then. */
  { int off;
    for (off = 0; off < 2; ++off) {
      boot(layers); assert(!flip(OLD, 0, 10)); refresh(); visibility(0); mode_commit();
      r.DisplayDark = 1; (void)AppleAgxFixedPanelSetVisible(&r.Panel, 0, 0);
      assert(!flip(NEW, 1, 81)); refreshes(300); assert(last_present_id == 81 && !r.Panel.Visible && !c.HiddenSource.ForcedShows);
      if (off) assert(!AdmissionScanoutControlInterrupt(&c, 0) && !r.TimerArmed);
      { unsigned n = dpcs; AdmissionScanoutDisplayPowerShow(&c); assert(dpcs > n && !r.Panel.Visible); }
      fakeIrql = 2; AdmissionScanoutDpc(&c); assert(r.TimerArmed && r.TimerForShow == off);
      fakeNow = r.TimerDue; AdmissionScanoutTimerDpc(&r.VsyncDpc, &r, 0, 0); fakeIrql = 0; meanwhile(); if (!off) refresh();
      assert(shows(NEW) && c.HiddenSource.ForcedShows == 1); settled();
    } }
  puts("dark panel PASS");

  /* Switched off: hidden shows what it showed before, flips still end. */
  boot(layers); r.BlackReady = 0; assert(!flip(OLD, 0, 10)); refresh(); visibility(0);
  assert(b.presents == 1 && !flip(NEW, 1, 90)); refresh(); assert(last_present_id == 90 && shows(OLD));
  visibility(1); refresh(); assert(shows(NEW)); settled();
  /* Teardown waits for the black swap. */
  boot(layers); assert(!flip(OLD, 0, 10)); refresh(); b.stuck = 1; visibility(0);
  r.Panel.Ownership = AppleAgxFixedPanelUnregistered; assert(AdmissionScanoutStop(&c) == STATUS_DEVICE_BUSY && !freed);
  swap_ends(1); assert(AdmissionScanoutStop(&c) == 0 && freed);
  puts("switch off and teardown PASS");
  return 0;
}
