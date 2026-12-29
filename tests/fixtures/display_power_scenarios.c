/* The real display_power_windows.c (inserted at GLUE) and the real scan-out
 * runtime, ISR and client against a fake broker that keeps the blank lease of
 * m1n1 power/display-power-lease. */
typedef int DEVICE_POWER_STATE, POWER_ACTION;
#define PowerDeviceD0 1
#define PowerDeviceD1 2
#define PowerDeviceD3 4
static void KeInitializeMutex(KMUTEX *m, ULONG l) { (void)l; *m = 0; }
static int KeReleaseMutex(KMUTEX *m, int w) { (void)w; assert(*m == 1); *m = 0; return 0; }
static unsigned records;
static void AdmissionRecordDisplayPower(ADMISSION_CONTEXT *c) { (void)c; ++records; }
#define ADMISSION_MPO_RETIRE_STAGE_HIDE 1u
static void AdmissionScanoutMpoRetireSlot1(ADMISSION_CONTEXT *c, ULONG s) { (void)c; (void)s; }
typedef int D3DDDIFORMAT, D3DKMDT_VIDPN_PRESENT_PATH_SCALING;
typedef struct { ULONG VidPnSourceId, PrimarySegment; struct { LONG64 QuadPart; } PrimaryAddress; HANDLE hAllocation; struct { ULONG ModeChange : 1; } Flags; } DXGKARG_SETVIDPNSOURCEADDRESS;
#define D3DDDIFMT_A8R8G8B8 21
#define D3DDDIFMT_A8B8G8R8 32
#define ADMISSION_DISPLAY_SCALED_MODES 1
#define ADMISSION_MPO_RETIRE_STAGE_COMMIT 2u
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE -22
#define ADMISSION_BRIGHTNESS_SUBMIT_FAILED 0u
#define ADMISSION_BRIGHTNESS_SUBMIT_STORED 1u
#define ADMISSION_BRIGHTNESS_SUBMIT_PENDING 2u
#define ADMISSION_BRIGHTNESS_SUBMIT_BUSY 3u
/*SET_VISIBLE*/
/*GLUE*/

typedef struct {
  unsigned caps, state, power, dark, staged, result, commands, accesses, refuse;
  unsigned blanks, ons, renews, auto_lights, presents, refused;
  APPLE_AGX_SCANOUT_U64 request, receipt, lease_ms, offset;
  int never_latch;
  /* Brightness: staged, stored, on the panel; the swap that carries it. */
  unsigned mnits_staged, mnits, mnits_shown, brightness_swap;
  APPLE_AGX_SCANOUT_U64 applied;
} BROKER;
static BROKER b;
static ADMISSION_CONTEXT c;
static ADMISSION_SCANOUT_RUNTIME r;

static int latch_inside;
static void late_latch(void);
/* m1n1's own clock: runs whether or not the guest does. */
static void broker_tick(void) {
  if (b.power == APPLE_AGX_SCANOUT_DISPLAY_BLANK &&
      fakeNow / 10000 - b.lease_ms >= APPLE_AGX_SCANOUT_BLANK_LEASE_MS) {
    b.power = APPLE_AGX_SCANOUT_DISPLAY_ON;
    b.dark = 0;
    ++b.auto_lights;
  }
}
static void broker_command(void) {
  ++b.commands;
  b.result = APPLE_AGX_SCANOUT_BROKER_OK;
  if (b.refuse) {
    b.result = b.refuse;
    if (b.refuse != APPLE_AGX_SCANOUT_BROKER_BUSY)
      b.receipt = b.request;
    return;
  }
  if (b.staged == APPLE_AGX_SCANOUT_DISPLAY_RENEW) {
    ++b.renews;
    b.receipt = b.request;
    if (b.power != APPLE_AGX_SCANOUT_DISPLAY_BLANK)
      b.result = APPLE_AGX_SCANOUT_BROKER_DISPLAY_LEASE_LOST;
    else
      b.lease_ms = fakeNow / 10000;
  } else if (b.staged == APPLE_AGX_SCANOUT_DISPLAY_ON) {
    ++b.ons;
    b.power = b.staged;
    b.receipt = b.request;
  } else if (b.dark) {
    b.power = b.staged;
    b.lease_ms = fakeNow / 10000;
    b.receipt = b.request;
  } else {
    ++b.blanks;
    b.state = APPLE_AGX_SCANOUT_STATE_PENDING;
    /* The latch on another processor: at once when nothing holds it back. */
    if (latch_inside && fakeIrql < 3)
      late_latch();
  }
}
static APPLE_AGX_SCANOUT_BOOL bread32(void *x, unsigned o, unsigned *v) {
  (void)x;
  ++b.accesses;
  broker_tick();
  switch (o - APPLE_AGX_SCANOUT_MMIO_OFFSET) {
  case APPLE_AGX_SCANOUT_REG_IRQ_STATUS: *v = irq; return 1;
  case APPLE_AGX_SCANOUT_REG_STATE: *v = b.state; return 1;
  case APPLE_AGX_SCANOUT_REG_RESULT: *v = b.result; return 1;
  case APPLE_AGX_SCANOUT_REG_DISPLAY_POWER: *v = b.power; return 1;
  case APPLE_AGX_SCANOUT_REG_PANEL_DARK: *v = b.dark; return 1;
  }
  return 0;
}
static APPLE_AGX_SCANOUT_BOOL bread64(void *x, unsigned o, APPLE_AGX_SCANOUT_U64 *v) {
  (void)x;
  ++b.accesses;
  if (o == APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_LATCHED_SEQUENCE) *v = latch;
  else if (o == APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) *v = b.receipt;
  else if (o == APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_APPLIED_SEQUENCE) *v = b.applied;
  else return 0;
  return 1;
}
static APPLE_AGX_SCANOUT_BOOL bwrite32(void *x, unsigned o, unsigned v) {
  (void)x;
  ++b.accesses;
  switch (o - APPLE_AGX_SCANOUT_MMIO_OFFSET) {
  case APPLE_AGX_SCANOUT_REG_IRQ_STATUS: irq &= ~v; return 1;
  case APPLE_AGX_SCANOUT_REG_IRQ_ENABLE: return 1;
  case APPLE_AGX_SCANOUT_REG_DISPLAY_POWER: b.staged = v; return 1;
  case APPLE_AGX_SCANOUT_REG_TARGET_MNITS: b.mnits_staged = v; return 1;
  case APPLE_AGX_SCANOUT_REG_COMMAND:
    if (v == APPLE_AGX_SCANOUT_CMD_PRESENT) {
      b.result = APPLE_AGX_SCANOUT_BROKER_OK;
      if (b.power == APPLE_AGX_SCANOUT_DISPLAY_BLANK) {
        b.result = APPLE_AGX_SCANOUT_BROKER_DISPLAY_BLANK;
        b.receipt = b.request;
        ++b.refused;
        return 1;
      }
      ++b.presents;
      b.mnits_shown = b.mnits;
      b.dark = 0;
      b.applied = b.request;
      return 1;
    }
    /* m1n1 display/bright-power-mark: a dark panel stores, a lit one swaps. */
    if (v == APPLE_AGX_SCANOUT_CMD_SET_BRIGHTNESS) {
      b.result = APPLE_AGX_SCANOUT_BROKER_OK;
      b.mnits = b.mnits_staged;
      if (b.dark || b.power == APPLE_AGX_SCANOUT_DISPLAY_BLANK) b.receipt = b.request;
      else { b.state = APPLE_AGX_SCANOUT_STATE_PENDING; b.brightness_swap = 1; }
      return 1;
    }
    assert(v == APPLE_AGX_SCANOUT_CMD_DISPLAY_POWER);
    broker_command();
    return 1;
  }
  return 1; /* the surface registers of a PRESENT */
}
static APPLE_AGX_SCANOUT_BOOL bwrite64(void *x, unsigned o, APPLE_AGX_SCANOUT_U64 v) {
  (void)x;
  ++b.accesses;
  if (o == APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_REQUEST_SEQUENCE)
    b.request = v;
  if (o == APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_SURFACE_OFFSET)
    b.offset = v;
  return 1;
}
static void isr(void) {
  unsigned o = fakeIrql;
  fakeIrql = 5;
  AdmissionScanoutInterrupt(&c);
  fakeIrql = o;
}
/* The outstanding blank swap ends: latched, or failed at m1n1's deadline. */
static void swap_ends(int latched) {
  assert(b.state == APPLE_AGX_SCANOUT_STATE_PENDING);
  b.state = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  b.receipt = b.request;
  b.dark = 1;
  if (latched) {
    b.power = APPLE_AGX_SCANOUT_DISPLAY_BLANK;
    b.lease_ms = fakeNow / 10000;
    latch = b.request;
    irq = APPLE_AGX_SCANOUT_IRQ_LATCHED;
  } else {
    b.power = APPLE_AGX_SCANOUT_DISPLAY_ON;
    b.result = APPLE_AGX_SCANOUT_BROKER_PRESENT_FAILED;
    irq = APPLE_AGX_SCANOUT_IRQ_ERROR;
  }
  isr();
}
static void brightness_latches(void) {
  assert(b.brightness_swap && b.state == APPLE_AGX_SCANOUT_STATE_PENDING);
  b.brightness_swap = 0;
  b.state = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  b.receipt = b.applied = latch = b.request;
  b.mnits_shown = b.mnits;
  irq = APPLE_AGX_SCANOUT_IRQ_LATCHED;
  isr();
}
static void brightness_then_blank(void) {
  if (b.brightness_swap) brightness_latches();
  else if (b.state == APPLE_AGX_SCANOUT_STATE_PENDING) swap_ends(1);
}
static void late_latch(void) { swap_ends(1); }
static void swap_latches_meanwhile(void) {
  if (b.state == APPLE_AGX_SCANOUT_STATE_PENDING && !b.never_latch)
    swap_ends(1);
}
/* Guest time passes: 0 the guest is dead, 1 it runs, 2 it takes interrupts
 * and DPCs but runs no thread. */
static void seconds(unsigned s, int guest_runs) {
  unsigned k;
  for (k = 1; k <= s; ++k) {
    fakeNow += 10000000ULL;
    broker_tick();
    if (guest_runs && r.DisplayLeaseTimer.Armed && k % (unsigned)(r.DisplayLeaseTimer.Period / 1000) == 0) {
      fakeIrql = 2;
      AdmissionScanoutDisplayLeaseDpc(&r.DisplayLeaseDpc, &r, 0, 0);
      fakeIrql = 0;
      if (guest_runs == 1)
        run_work();
    }
  }
}
static void boot(unsigned value, int capability) {
  setup(&c, &r);
  memset(&b, 0, sizeof(b));
  fake_work = (IO_WORKITEM){0, 0, 0};
  delay_hook = 0;
  clock_tick = 0;
  lease_sets = records = 0;
  b.state = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  c.SourceVisible = 1;
  c.DisplayActive = 1;
  r.BlackReady = 1; r.BlackOffset = 0x200000;
  AdmissionDisplayPowerInitialize(&c);
  r.Panel.Visible = 1;
  r.Panel.PoolBytes = r.Panel.Scanout.PoolBytes = 2 * APPLE_AGX_SCANOUT_J313_SURFACE_SIZE;
  assert(AppleAgxFixedPanelCommit(&r.Panel, 0, 0, 2560, 1600, 10240, APPLE_AGX_SCANOUT_FORMAT_BGRA8888) == AppleAgxFixedPanelOk);
  r.DeferredFormat = APPLE_AGX_SCANOUT_FORMAT_BGRA8888;
  r.Panel.Scanout.NextSequence = 100;
  r.Panel.Scanout.Capabilities |= APPLE_AGX_SCANOUT_CAP_SCALED_SOURCE; /* black */
  if (capability)
    r.Panel.Scanout.Capabilities |= APPLE_AGX_SCANOUT_CAP_DISPLAY_POWER;
  r.Panel.Scanout.Io.Read32 = bread32;
  r.Panel.Scanout.Io.Read64 = bread64;
  r.Panel.Scanout.Io.Write32 = bwrite32;
  r.Panel.Scanout.Io.Write64 = bwrite64;
  switch_value = value;
  assert(finish_start(&c, &r) == 0);
  b.accesses = 0;
}
#define MONITOR(d) AdmissionDisplayPowerSetChild(&c, 0u, d, 0)
#define RECEIPT c.DisplayPower.Receipt
static void lit(void) {
  if (r.BlackSwap && b.power != APPLE_AGX_SCANOUT_DISPLAY_BLANK) { /* lit with black: nothing was held */
    latch = b.request; irq = APPLE_AGX_SCANOUT_IRQ_LATCHED; isr();
  }
  assert(!r.DisplayDark && r.Panel.Visible && !r.PresentGate && !r.Faulted &&
         !r.DisplayLeaseTimer.Armed && c.DisplayPower.Machine.State == AppleAgxDisplayPowerOn);
}
static unsigned waits;
static void checked_latch(void) {
  assert(r.DisplayDark && !r.Panel.Visible && r.PresentGate == 1 && b.blanks == 1);
  ++waits;
  swap_latches_meanwhile();
}
static void dark_state(int armed) {
  waits = 0;
  delay_hook = checked_latch;
  MONITOR(PowerDeviceD3);
  delay_hook = 0;
  assert(waits == 1 && c.DisplayPower.Machine.State == AppleAgxDisplayPowerBlank && RECEIPT.SwapLatches == 1);
  assert(!r.PresentGate && b.power == APPLE_AGX_SCANOUT_DISPLAY_BLANK && r.DisplayLeaseTimer.Armed == armed);
}
static void dark(void) { dark_state(1); }

#define PICTURE ((HANDLE)&c)
#define OLD_OFFSET 0x110000ULL
/* A picture is on the panel, sent by an ordinary flip. */
static void shown_before(void) {
  r.LastAllocation = PICTURE; r.LastPrimaryAddress = 0x1500110000LL; r.BlackShown = 0;
  AdmissionScanoutRetryRecordV2(&r, APPLE_AGX_FIXED_PANEL_SEGMENT_ID, OLD_OFFSET, APPLE_AGX_SCANOUT_FORMAT_BGRA8888, 1);
}

int main(void) {
  ULONG before[sizeof(RECEIPT) / 4];

  /* Value off: no broker access, no receipt, no state, whatever the broker. */
  boot(0, 1);
  memcpy(before, (void *)&RECEIPT, sizeof(before));
  MONITOR(PowerDeviceD3); AdmissionDisplayPowerVisibility(&c, 0); AdmissionDisplayPowerVisibility(&c, 1); MONITOR(PowerDeviceD0);
  AdmissionDisplayPowerCommit(&c, 1, 1); AdmissionDisplayPowerCommit(&c, 0, 1);
  assert(!b.accesses && !records && !fake_work.Allocated && !memcmp(before, (void *)&RECEIPT, sizeof(before))); lit();
  puts("value off changes nothing PASS");

  /* Value on, broker without the capability: recorded, broker untouched. */
  boot(1, 0);
  MONITOR(PowerDeviceD3); AdmissionDisplayPowerVisibility(&c, 0);
  assert(!b.accesses && !lease_sets && records == 2 && RECEIPT.ChildCalls == 1 && RECEIPT.MonitorOff && !RECEIPT.Supported); lit();
  puts("old broker is only observed PASS");

  /* Off for 60 s with a running guest, then on: dark throughout, no flip
   * reported by the blank latch, the deferred flip goes out at once. */
  boot(1, 1);
  AdmissionScanoutControlInterrupt(&c, 1); pending(&r, 50, 0x1500110000LL); isr();
  notifications = 0;
  dark();
  assert(!notifications);
  /* Vertical ticks go on while dark: dxgkrnl keeps its vsync. */
  { ULONGLONG at; assert(AppleAgxVsyncDeadline(&r.Timeline, &at)); fakeNow = at; fakeIrql = 2;
    AdmissionScanoutTimerDpc(&r.VsyncDpc, &r, 0, 0); fakeIrql = 0; assert(notifications == 1 && !r.PresentGate); }
  AdmissionDisplayPowerVisibility(&c, 0);
  assert(RECEIPT.SwapLatches == 1 && c.DisplayPower.Machine.State == AppleAgxDisplayPowerBlank && b.commands == 1);
  seconds(60, 1);
  assert(b.power == APPLE_AGX_SCANOUT_DISPLAY_BLANK && b.dark && !b.auto_lights && RECEIPT.Renewals == 12);
  r.Panel.DeferredValid = 1; r.DeferredPrimaryAddress = 0x1500110000LL;
  MONITOR(PowerDeviceD0);
  assert(b.ons == 1 && b.power == APPLE_AGX_SCANOUT_DISPLAY_ON && b.presents == 1 && r.PendingValid);
  latch = b.request; irq = APPLE_AGX_SCANOUT_IRQ_LATCHED; isr(); lit();
  seconds(30, 1);
  assert(RECEIPT.Renewals == 12 && !RECEIPT.LeasesLost && !RECEIPT.ForcedOns);
  puts("off 60 s and on PASS");

  /* The guest stops running while dark: the broker lights the panel after
   * the lease; the guest then finds the lease lost and works on. */
  boot(1, 1);
  dark();
  seconds(19, 0); assert(b.dark);
  seconds(2, 0); assert(!b.dark && b.auto_lights == 1);
  { int n = RECEIPT.Events, w = (int)records; seconds(5, 1);
    assert(RECEIPT.Events == n + 1 && (int)records == w + 1 && RECEIPT.Ring[n].Kind == ADMISSION_DISPLAY_POWER_EVENT_LEASE_LOST); }
  seconds(30, 1); assert(b.blanks == 1);
  assert(RECEIPT.LeasesLost == 1 && !r.DisplayLeaseTimer.Armed && !r.PresentGate);
  MONITOR(PowerDeviceD0); assert(b.ons == 1); lit();
  puts("guest hang: panel lit after the lease PASS");

  /* Windows takes interrupts and DPCs but runs no thread: no renewal. */
  boot(1, 1);
  dark(); seconds(10, 1); assert(RECEIPT.Renewals == 2);
  seconds(21, 2); assert(RECEIPT.Renewals == 2 && RECEIPT.RenewSkips == 3 && !b.dark && b.auto_lights == 1);
  run_work(); assert(RECEIPT.LeasesLost == 1); AdmissionDisplayPowerVisibility(&c, 1); lit();
  puts("no thread runs: panel lit after the lease PASS");

  /* Value 2: same, with the guest running and no renewals.  3 is off. */
  boot(2, 1);
  dark_state(0);
  seconds(21, 1); assert(!b.dark && b.auto_lights == 1 && !RECEIPT.Renewals && !lease_sets);
  MONITOR(PowerDeviceD0); assert(b.ons == 1); lit();
  boot(3, 1);
  MONITOR(PowerDeviceD3); assert(!b.accesses && !records); lit();
  puts("lease test value PASS");

  /* The blank swap fails: the gate is free, nothing is retried as a flip. */
  boot(1, 1);
  MONITOR(PowerDeviceD3); swap_ends(0); /* the wait ended without it */
  assert(!r.PresentGate && !r.Faulted && !r.RetryArmed && !r.Panel.Scanout.PresentPending);
  MONITOR(PowerDeviceD0); assert(RECEIPT.SwapFailures == 1 && !b.ons); lit();
  puts("failed blank swap PASS");

  /* On before the latch waits for it; a swap that never ends does not keep
   * the picture. */
  boot(1, 1);
  MONITOR(PowerDeviceD3); delay_hook = swap_latches_meanwhile;
  MONITOR(PowerDeviceD0); assert(RECEIPT.SwapLatches == 1 && b.ons == 1); lit();
  boot(1, 1);
  MONITOR(PowerDeviceD3); MONITOR(PowerDeviceD0);
  assert(RECEIPT.SwapTimeouts == 1 && !r.DisplayDark && r.Panel.Visible && !r.DisplayLeaseTimer.Armed);
  puts("on during the blank swap PASS");

  /* One budget by the clock for all waits of one call, on a clock whose 1 ms
   * sleeps last 15.6 ms: a swap that never ends, a gate that never comes
   * free, an ON that is always refused. */
#define BUDGET(call) do { ULONGLONG t = fakeNow; call; \
    assert(fakeNow - t <= ADMISSION_DISPLAY_POWER_BUDGET_MS * 10000ULL + 2 * 156250); } while (0)
  boot(1, 1); clock_tick = 156250;
  BUDGET(MONITOR(PowerDeviceD3)); assert(b.blanks == 1 && r.PresentGate == 1);
  BUDGET(MONITOR(PowerDeviceD0)); assert(RECEIPT.SwapTimeouts == 1 && !r.DisplayDark);
  boot(1, 1); clock_tick = 156250; r.PresentGate = 1; BUDGET(MONITOR(PowerDeviceD3)); assert(!b.commands);
  boot(1, 1); dark(); clock_tick = 156250; r.PresentGate = 1;
  BUDGET(MONITOR(PowerDeviceD0)); assert(RECEIPT.ForcedOns == 1 && !b.ons && !r.DisplayDark);
  boot(1, 1); dark(); clock_tick = 156250; b.refuse = APPLE_AGX_SCANOUT_BROKER_BUSY;
  BUDGET(MONITOR(PowerDeviceD0)); assert(b.commands == 4 && RECEIPT.ForcedOns == 1);
  boot(1, 1); dark(); clock_tick = 156250; r.PresentGate = 1; BUDGET(AdmissionDisplayPowerVisibility(&c, 1));
  puts("ADMISSION_DISPLAY_POWER_BUDGET_MS bounds each call PASS");

  /* ON refused: tried three times, then flips are shown anyway. */
  boot(1, 1);
  dark(); b.refuse = APPLE_AGX_SCANOUT_BROKER_BUSY;
  MONITOR(PowerDeviceD0); assert(b.commands == 4 && RECEIPT.ForcedOns == 1 && b.refused == 1); lit();
  /* The refused picture holds nothing up and is not given up. */
  AdmissionScanoutQueueDeferred(&c); assert(b.refused == 2 && !r.PresentGate && !b.presents);
  seconds(21, 1); assert(b.auto_lights == 1);
  AdmissionScanoutQueueDeferred(&c); assert(b.presents == 1 && b.offset == r.BlackOffset);
  puts("refused on PASS");

  /* A flip that never ends keeps the gate: the panel stays lit; offered
   * again by the next input. */
  boot(1, 1);
  pending(&r, 50, 0x1500110000LL); irq = 0; MONITOR(PowerDeviceD3);
  assert(!b.commands && RECEIPT.Busy == 1 && !r.DisplayDark && r.Panel.Visible && r.PresentGate == 1);
  irq = APPLE_AGX_SCANOUT_IRQ_LATCHED; isr(); assert(!r.PresentGate && last_address == 0x1500110000LL);
  AdmissionDisplayPowerVisibility(&c, 0); assert(b.blanks == 1);
  puts("busy blank leaves the panel lit PASS");

  /* Without D0: a visible source, a plain commit and a commit with a flip
   * bring the light; what Windows sends at the display-off does not. */
  boot(1, 1); dark();
  assert(AdmissionScanoutSetVisible(&c, 1) == 0 && !r.Panel.Visible);
  AdmissionDisplayPowerVisibility(&c, 1); assert(b.ons == 1); lit();
  seconds(60, 1); assert(!RECEIPT.Renewals && !b.auto_lights);
  boot(1, 1); dark();
  AdmissionDisplayPowerCommit(&c, 0, 0); AdmissionDisplayPowerCommit(&c, 1, 0); AdmissionDisplayPowerCommit(&c, 2, 0);
  AdmissionDisplayPowerCommit(&c, 3, 0); AdmissionDisplayPowerVisibility(&c, 0);
  assert(!b.ons && r.DisplayDark);
  AdmissionDisplayPowerCommit(&c, 0, 1); assert(b.ons == 1); lit();
  puts("light without D0 PASS");

  /* Another screen became the only one while dark: off, path removed, visible.
   * The panel stays dark whatever is sent, until it has a path again; then the
   * old picture, whose memory is gone, is not shown. */
  { int visible, back;
    for (visible = 0; visible < 2; ++visible)
      for (back = 0; back < 2; ++back) {
        boot(1, 1); shown_before(); dark(); assert(r.Panel.DeferredValid && r.HeldRestored);
        c.DisplayActive = 0;
        if (visible) assert(AdmissionScanoutSetVisible(&c, 0) == 0);
        AdmissionDisplayPowerCommit(&c, 0, 0);
        AdmissionScanoutForget(&c, PICTURE, TRUE); assert(!r.Panel.DeferredValid);
        assert(AdmissionScanoutSetVisible(&c, 1) == 0); AdmissionDisplayPowerVisibility(&c, 1);
        AdmissionDisplayPowerCommit(&c, 0, 0);
        if (back) MONITOR(PowerDeviceD0);
        seconds(60, 1); assert(!b.ons && !b.presents && !b.auto_lights && r.DisplayDark && !r.Panel.Visible && b.dark);
        c.DisplayActive = 1; AdmissionDisplayPowerCommit(&c, back ? 1 : 0, 1);
        assert(b.ons == 1 && b.presents == 1 && b.offset == r.BlackOffset && r.BlackSwap && !r.DisplayDark);
        latch = b.request; irq = APPLE_AGX_SCANOUT_IRQ_LATCHED; isr(); lit();
        AdmissionScanoutQueueDeferred(&c); assert(b.presents == 1);
      } }
  puts("no path stays dark PASS");

  /* With its memory still there, the picture itself comes back. */
  boot(1, 1); shown_before(); dark(); AdmissionDisplayPowerVisibility(&c, 1);
  assert(b.ons == 1 && b.presents == 1 && b.offset == OLD_OFFSET && !r.BlackSwap);
  puts("the held picture lights PASS");

  /* The transition commit is the same for off and on: a flip decides.  One
   * that was committed before the monitor went off counts for nothing. */
  boot(1, 1); r.Panel.Visible = 0; r.HiddenCommit = 1; r.HiddenFlipTime = 5; dark();
  assert(!r.HiddenCommit && !r.HiddenFlipTime);
  AdmissionScanoutNoteHiddenFlip(&c, &r); fakeIrql = 2; AdmissionScanoutDpc(&c); fakeIrql = 0; assert(!fake_work.Routine);
  r.HiddenCommit = 1; AdmissionDisplayPowerCommit(&c, 1, 1); assert(!b.ons);
  fakeIrql = 2; AdmissionScanoutDpc(&c); fakeIrql = 0; assert(!fake_work.Routine);
  AdmissionScanoutNoteHiddenFlip(&c, &r); fakeIrql = 2; AdmissionScanoutDpc(&c); AdmissionScanoutDpc(&c); fakeIrql = 0;
  run_work(); assert(b.ons == 1 && !r.DisplayDark && !r.Panel.Visible && !r.DisplayLeaseTimer.Armed);
  puts("commit then flip lights PASS");

  /* So does the mode set's primary, by the real deferral; without a commit
   * since the off, without a path or on a lit panel it does nothing, and it
   * never starts the wait for the visibility call. */
  { int commit, path;
    for (commit = 0; commit < 2; ++commit)
      for (path = 0; path < 2; ++path) {
        DXGKARG_SETVIDPNSOURCEADDRESS p;
        memset(&p, 0, sizeof(p));
        p.PrimarySegment = APPLE_AGX_FIXED_PANEL_SEGMENT_ID; p.PrimaryAddress.QuadPart = 0x1500110000LL; p.hAllocation = PICTURE; p.Flags.ModeChange = 1;
        boot(1, 1); dark();
        if (commit) { assert(AdmissionScanoutCommit(&c, 2560, 1600, 10240, D3DDDIFMT_A8R8G8B8, AppleAgxFixedPanelScalingIdentity) == 0); AdmissionDisplayPowerCommit(&c, 1, 1); }
        assert(!b.ons);
        assert(AdmissionScanoutDeferPresent(&c, &r, &p, OLD_OFFSET, APPLE_AGX_SCANOUT_FORMAT_BGRA8888) == 0 && !r.HiddenFlipTime);
        c.DisplayActive = path;
        fakeIrql = 2; AdmissionScanoutDpc(&c); fakeIrql = 0; run_work();
        assert(b.ons == (unsigned)(commit && path) && r.DisplayDark == !(commit && path) && !r.HiddenFlipTime);
        /* The source was visible: its programmed picture, not black. */
        if (commit && path) assert(b.presents == 1 && b.offset == OLD_OFFSET && !r.BlackSwap);
      } }
  puts("commit then primary lights PASS");

  /* The level of a dark panel is stored: the gate stays free, so renewals and
   * the light go on, and the next picture has the new level. */
#define LEVEL(m) AdmissionScanoutBrightnessSubmit(&c, m)
#define BRIGHT_BOOT() do { boot(1, 1); r.Panel.Scanout.Capabilities |= APPLE_AGX_SCANOUT_CAP_BRIGHTNESS; \
    b.mnits = b.mnits_shown = 100000; shown_before(); } while (0)
  BRIGHT_BOOT(); dark();
  assert(LEVEL(20000) == ADMISSION_BRIGHTNESS_SUBMIT_STORED && !r.PresentGate && !r.BrightnessPending && b.mnits_shown == 100000);
  assert(LEVEL(30000) == ADMISSION_BRIGHTNESS_SUBMIT_STORED && !r.PresentGate);
  seconds(60, 1); assert(RECEIPT.Renewals == 12 && !RECEIPT.RenewSkips && !b.auto_lights);
  MONITOR(PowerDeviceD0); assert(b.ons == 1 && !RECEIPT.ForcedOns && b.presents == 1 && b.mnits_shown == 30000);
  latch = b.request; irq = APPLE_AGX_SCANOUT_IRQ_LATCHED; isr(); lit();
  /* Lit: one swap, the gate held until its latch. */
  assert(LEVEL(40000) == ADMISSION_BRIGHTNESS_SUBMIT_PENDING && r.PresentGate == 1 && r.BrightnessPending);
  brightness_latches(); assert(!r.PresentGate && !r.BrightnessPending && b.mnits_shown == 40000);
  puts("level stored while dark PASS");

  /* The slider moves while the panel goes off: its swap ends first; one that
   * meets the blank swap waits and is stored after it. */
  BRIGHT_BOOT();
  assert(LEVEL(50000) == ADMISSION_BRIGHTNESS_SUBMIT_PENDING);
  delay_hook = brightness_then_blank; MONITOR(PowerDeviceD3); delay_hook = 0;
  assert(b.blanks == 1 && b.dark && !r.PresentGate && c.DisplayPower.Machine.State == AppleAgxDisplayPowerBlank);
  BRIGHT_BOOT();
  MONITOR(PowerDeviceD3); assert(b.blanks == 1 && r.PresentGate == 1);
  assert(LEVEL(60000) == ADMISSION_BRIGHTNESS_SUBMIT_BUSY && b.mnits == 100000);
  c.Brightness.Owed = 1; { unsigned d = dpcs; swap_ends(1); assert(dpcs > d && !r.PresentGate); } c.Brightness.Owed = 0;
  assert(LEVEL(60000) == ADMISSION_BRIGHTNESS_SUBMIT_STORED && !r.PresentGate);
  /* And while it comes back: the light's own picture holds the gate, then a
   * swap carries the level. */
  MONITOR(PowerDeviceD0); assert(b.presents == 1 && b.mnits_shown == 60000 && r.PresentGate == 1);
  assert(LEVEL(70000) == ADMISSION_BRIGHTNESS_SUBMIT_BUSY);
  latch = b.request; irq = APPLE_AGX_SCANOUT_IRQ_LATCHED; isr();
  assert(LEVEL(70000) == ADMISSION_BRIGHTNESS_SUBMIT_PENDING); brightness_latches(); assert(b.mnits_shown == 70000); lit();
  puts("level during off and on PASS");

  /* The latch comes while the command is still being issued: it is not lost
   * (the interrupt waits for the synchronized routine). */
  boot(1, 1); latch_inside = 1; delay_hook = swap_latches_meanwhile; MONITOR(PowerDeviceD3); latch_inside = 0; delay_hook = 0;
  assert(RECEIPT.SwapLatches == 1 && !r.PresentGate && c.DisplayPower.Machine.State == AppleAgxDisplayPowerBlank);
  puts("latch during the command PASS");

  /* A new scan-out is lit: the off told to the old one is over. */
  boot(1, 1); dark(); InterlockedIncrement(&c.DisplayPower.ScanoutGeneration); r.DisplayDark = 0; r.Panel.Visible = 1; b.power = b.dark = 0;
  AdmissionDisplayPowerVisibility(&c, 0); assert(b.blanks == 1 && !RECEIPT.MonitorOff && !r.DisplayDark);
  puts("new scan-out PASS");

  /* Teardown waits for the swap, then ends the renewals. */
  boot(1, 1);
  dark(); r.Panel.Ownership = AppleAgxFixedPanelUnregistered;
  fakeIrql = 2; AdmissionScanoutDisplayLeaseDpc(&r.DisplayLeaseDpc, &r, 0, 0); fakeIrql = 0; assert(fake_work.Routine);
  assert(AdmissionScanoutStop(&c) == 0 && freed && !r.DisplayLeaseTimer.Armed && !fake_work.Allocated);
  /* Only a swap the broker never ends still refuses the stop. */
  boot(1, 1);
  MONITOR(PowerDeviceD3); r.Panel.Ownership = AppleAgxFixedPanelUnregistered;
  assert(AdmissionScanoutStop(&c) == STATUS_DEVICE_BUSY && !freed);
  swap_ends(1); assert(AdmissionScanoutStop(&c) == 0 && freed);
  puts("teardown PASS");

  /* Foreign children and D-states are ignored. */
  boot(1, 1);
  AdmissionDisplayPowerSetChild(&c, 7u, PowerDeviceD3, 0); MONITOR(5); MONITOR(0);
  assert(!b.accesses && RECEIPT.ChildIgnored == 3); lit();
  puts("foreign child PASS");
  return 0;
}
