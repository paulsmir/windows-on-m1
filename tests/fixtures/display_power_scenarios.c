/* The real display_power_windows.c (inserted at GLUE) and the real scan-out
 * runtime, ISR and client against a fake broker that keeps the blank lease of
 * m1n1 power/display-power-lease. */
typedef int DEVICE_POWER_STATE, POWER_ACTION;
#define PowerDeviceD0 1
#define PowerDeviceD1 2
#define PowerDeviceD3 4
#define Executive 0
static void KeInitializeMutex(KMUTEX *m, ULONG l) { (void)l; *m = 0; }
static int KeWaitForSingleObject(KMUTEX *m, int r, int k, int a, void *t) {
  (void)r; (void)k; (void)a; (void)t; assert(*m == 0); *m = 1; return 0;
}
static int KeReleaseMutex(KMUTEX *m, int w) { (void)w; assert(*m == 1); *m = 0; return 0; }
static unsigned records;
static void AdmissionRecordDisplayPower(ADMISSION_CONTEXT *c) { (void)c; ++records; }
#define ADMISSION_MPO_RETIRE_STAGE_HIDE 1u
static void AdmissionScanoutMpoRetireSlot1(ADMISSION_CONTEXT *c, ULONG s) { (void)c; (void)s; }
/*SET_VISIBLE*/
/*GLUE*/

typedef struct {
  unsigned caps, state, power, dark, staged, result, commands, accesses, refuse;
  unsigned blanks, ons, renews, auto_lights, presents;
  APPLE_AGX_SCANOUT_U64 request, receipt, lease_ms;
  int never_latch;
} BROKER;
static BROKER b;
static ADMISSION_CONTEXT c;
static ADMISSION_SCANOUT_RUNTIME r;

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
  case APPLE_AGX_SCANOUT_REG_COMMAND:
    if (v == APPLE_AGX_SCANOUT_CMD_PRESENT) {
      ++b.presents;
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
static void swap_latches_meanwhile(void) {
  if (b.state == APPLE_AGX_SCANOUT_STATE_PENDING && !b.never_latch)
    swap_ends(1);
}
/* Guest time passes; the lease timer fires only while the guest runs. */
static void seconds(unsigned s, int guest_runs) {
  unsigned k;
  for (k = 1; k <= s; ++k) {
    fakeNow += 10000000ULL;
    broker_tick();
    if (guest_runs && r.DisplayLeaseTimer.Armed && k % (unsigned)(r.DisplayLeaseTimer.Period / 1000) == 0) {
      fakeIrql = 2;
      AdmissionScanoutDisplayLeaseDpc(&r.DisplayLeaseDpc, &r, 0, 0);
      fakeIrql = 0;
    }
  }
}
static void boot(unsigned value, int capability) {
  setup(&c, &r);
  memset(&b, 0, sizeof(b));
  delay_hook = 0;
  lease_sets = records = 0;
  b.state = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  c.SourceVisible = 1;
  AdmissionDisplayPowerInitialize(&c);
  r.Panel.Visible = 1;
  r.Panel.PoolBytes = r.Panel.Scanout.PoolBytes = APPLE_AGX_SCANOUT_J313_SURFACE_SIZE;
  assert(AppleAgxFixedPanelCommit(&r.Panel, 0, 0, 2560, 1600, 10240, APPLE_AGX_SCANOUT_FORMAT_BGRA8888) == AppleAgxFixedPanelOk);
  r.DeferredFormat = APPLE_AGX_SCANOUT_FORMAT_BGRA8888;
  r.Panel.Scanout.NextSequence = 100;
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
  assert(!r.DisplayDark && r.Panel.Visible && !r.PresentGate && !r.Faulted &&
         !r.DisplayLeaseTimer.Armed && c.DisplayPower.Machine.State == AppleAgxDisplayPowerOn);
}
static void dark_state(int armed) {
  MONITOR(PowerDeviceD3);
  assert(r.DisplayDark && !r.Panel.Visible && r.PresentGate == 1 && b.blanks == 1);
  swap_ends(1);
  assert(!r.PresentGate && b.power == APPLE_AGX_SCANOUT_DISPLAY_BLANK && r.DisplayLeaseTimer.Armed == armed);
}
static void dark(void) { dark_state(1); }

int main(void) {
  ULONG before[sizeof(RECEIPT) / 4];

  /* Value off: no broker access, no receipt, no state, whatever the broker. */
  boot(0, 1);
  memcpy(before, (void *)&RECEIPT, sizeof(before));
  MONITOR(PowerDeviceD3); AdmissionDisplayPowerVisibility(&c, 0); AdmissionDisplayPowerVisibility(&c, 1); MONITOR(PowerDeviceD0);
  assert(!b.accesses && !records && !memcmp(before, (void *)&RECEIPT, sizeof(before))); lit();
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
  assert(AdmissionScanoutSetVisible(&c, 1) == 0 && !r.Panel.Visible);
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
  seconds(5, 1); assert(RECEIPT.LeasesLost == 1 && !r.DisplayLeaseTimer.Armed && !r.PresentGate);
  MONITOR(PowerDeviceD0); assert(b.ons == 1); lit();
  puts("guest hang: panel lit after the lease PASS");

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
  MONITOR(PowerDeviceD3); swap_ends(0);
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

  /* ON refused: tried three times, then flips are shown anyway. */
  boot(1, 1);
  dark(); b.refuse = APPLE_AGX_SCANOUT_BROKER_BUSY;
  MONITOR(PowerDeviceD0); assert(b.commands == 4 && RECEIPT.ForcedOns == 1); lit();
  seconds(21, 1); assert(b.auto_lights == 1);
  puts("refused on PASS");

  /* A flip that never ends keeps the gate: the panel stays lit; offered
   * again by the next input. */
  boot(1, 1);
  pending(&r, 50, 0x1500110000LL); irq = 0; MONITOR(PowerDeviceD3);
  assert(!b.commands && RECEIPT.Busy == 1 && !r.DisplayDark && r.Panel.Visible && r.PresentGate == 1);
  irq = APPLE_AGX_SCANOUT_IRQ_LATCHED; isr(); assert(!r.PresentGate && last_address == 0x1500110000LL);
  AdmissionDisplayPowerVisibility(&c, 0); assert(b.blanks == 1);
  puts("busy blank leaves the panel lit PASS");

  /* Teardown waits for the swap, then ends the renewals. */
  boot(1, 1);
  MONITOR(PowerDeviceD3); r.Panel.Ownership = AppleAgxFixedPanelUnregistered;
  assert(AdmissionScanoutStop(&c) == STATUS_DEVICE_BUSY && !freed && !r.DisplayLeaseTimer.Armed);
  swap_ends(1); assert(AdmissionScanoutStop(&c) == 0 && freed);
  puts("teardown PASS");

  /* Foreign children and D-states are ignored. */
  boot(1, 1);
  AdmissionDisplayPowerSetChild(&c, 7u, PowerDeviceD3, 0); MONITOR(5); MONITOR(0);
  assert(!b.accesses && RECEIPT.ChildIgnored == 3); lit();
  puts("foreign child PASS");
  return 0;
}
