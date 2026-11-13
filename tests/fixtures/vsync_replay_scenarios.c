
static void period(ADMISSION_SCANOUT_RUNTIME*r){ULONGLONG d;assert(AppleAgxVsyncDeadline(&r->Timeline,&d));fakeNow=d;fakeIrql=2;AdmissionScanoutTimerDpc(&r->VsyncDpc,r,0,0);fakeIrql=0;}
int main(void){ADMISSION_CONTEXT c;ADMISSION_SCANOUT_RUNTIME r;
setup(&c,&r);assert(finish_start(&c,&r)==0);AdmissionScanoutControlInterrupt(&c,1);pending(&r,2,0x1500110000LL);AdmissionScanoutInterrupt(&c);fakeIrql=2;for(unsigned i=0;i<10;i++)AdmissionDdiDpcRoutine(&c);fakeIrql=0;assert(timer_sets==1);for(unsigned i=0;i<3;i++)period(&r);assert(notifications==4&&dpcs==4&&last_address==0x1500110000LL&&!r.PendingValid);puts("idle periods: notifications=4 same active address PASS");
setup(&c,&r);AdmissionScanoutControlInterrupt(&c,0);pending(&r,2,0x1500110000LL);AdmissionScanoutInterrupt(&c);assert(!notifications&&!r.PendingValid);AdmissionScanoutControlInterrupt(&c,1);period(&r);assert(notifications==1&&last_address==0x1500110000LL);puts("enable after latch: retained active address PASS");
AdmissionScanoutControlInterrupt(&c,0);fakeNow+=10000000;fakeIrql=2;AdmissionScanoutTimerDpc(&r.VsyncDpc,&r,0,0);fakeIrql=0;assert(notifications==1&&!r.VsyncTimer.Armed);AdmissionScanoutControlInterrupt(&c,1);period(&r);assert(notifications==2&&last_address==0x1500110000LL);puts("disable/re-enable unchanged buffer PASS");
pending(&r,3,0x1500210000LL);irq=0;period(&r);assert(r.PendingValid&&last_address==0x1500110000LL);irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=2;AdmissionScanoutInterrupt(&c);assert(r.PendingValid&&!r.Faulted&&r.Timeline.ActiveSequence==2);irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=4;AdmissionScanoutInterrupt(&c);assert(r.PendingValid&&!r.Faulted&&r.Timeline.ActiveSequence==2);irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=3;AdmissionScanoutInterrupt(&c);assert(!r.PendingValid&&last_address==0x1500210000LL&&r.LastNotifiedSequence==3);unsigned n=notifications;irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;AdmissionScanoutInterrupt(&c);assert(!r.Faulted&&notifications==n);puts("pending/matching/duplicate/stale/out-of-order PASS");
pending(&r,4,0x1500310000LL);period(&r);assert(!irq&&!r.PendingValid&&last_address==0x1500310000LL);puts("simultaneous tick/latch ACK and active address PASS");
fakeIrql=2;AdmissionDdiDpcRoutine(&c);fakeIrql=0;assert(notified_dpcs&&r.VsyncReceipt.AcknowledgedNotifyCount==r.VsyncReceipt.NotifyCount);puts("actual NotifyDpc acknowledges notification ordinal PASS");
c.SchedulerInitialized=1;reset_status=0;c.Scheduler.CompletedFence=7;c.Scheduler.LastSubmittedFence=9;assert(AdmissionDdiResetFromTimeout(&c)==0&&!r.VsyncTimer.Armed&&!r.Timeline.Running);assert(c.Scheduler.CompletedFence==9);n=notifications;fakeNow+=10000000;fakeIrql=2;AdmissionScanoutTimerDpc(&r.VsyncDpc,&r,0,0);fakeIrql=0;assert(notifications==n);assert(AdmissionDdiRestartFromTimeout(&c)==0&&r.Timeline.Running);period(&r);assert(notifications==n+1&&last_address==0x1500310000LL);puts("adapter reset pause/resume preserves active and phase PASS");
r.Panel.Ownership=AppleAgxFixedPanelUnregistered;r.VsyncDpc.Queued=1;fakeIrql=0;assert(AdmissionScanoutStop(&c)==0&&freed&&flushed&&!c.ScanoutRuntime&&!r.VsyncTimer.Armed&&!r.VsyncDpc.Queued);n=notifications;AdmissionScanoutInterrupt(&c);assert(n==notifications);puts("teardown cancels/drains before free PASS");
setup(&c,&r);pending(&r,2,0x1500110000LL);assert(AdmissionScanoutStop(&c)==STATUS_DEVICE_BUSY&&!freed&&!r.VsyncTimer.Armed&&r.Stopping);AdmissionScanoutInterrupt(&c);assert(!r.PendingValid&&!notifications);r.Panel.Ownership=AppleAgxFixedPanelUnregistered;assert(AdmissionScanoutStop(&c)==0&&freed);puts("pending teardown retains latch ingress and drains source PASS");
setup(&c,&r);r.Panel.Scanout.AbiVersion=1;pending(&r,2,0x1500110000LL);AdmissionScanoutInterrupt(&c);assert(r.PendingValid&&r.Faulted&&!notifications);puts("unsupported ABI fail-closed PASS");
APPLE_AGX_VSYNC_TIMELINE t={0};t.Running=t.Enabled=1;assert(AppleAgxVsyncLatch(&t,1,0x1234,17));for(ULONGLONG k=1;k<1000000;k=k*7+1){t.LastPeriod=k-1;ULONGLONG d;assert(AppleAgxVsyncDeadline(&t,&d));__uint128_t ref=((__uint128_t)k*APPLE_AGX_VSYNC_PERIOD_NUMERATOR+APPLE_AGX_VSYNC_RATE_NUMERATOR-1)/APPLE_AGX_VSYNC_RATE_NUMERATOR+17;assert(d==ref);assert(AppleAgxVsyncAdvance(&t,d));assert(t.LastPeriod==k);assert(!AppleAgxVsyncAdvance(&t,d));}t.LastPeriod=0;assert(AppleAgxVsyncAdvance(&t,6000000017ULL));assert(t.LastPeriod==35999);assert(!AppleAgxVsyncAdvance(&t,0));t.LastPeriod=APPLE_AGX_VSYNC_MAX;ULONGLONG d;assert(!AppleAgxVsyncDeadline(&t,&d));t.LastPeriod=0;t.Phase100ns=APPLE_AGX_VSYNC_MAX-1;assert(!AppleAgxVsyncDeadline(&t,&d));puts("rational time units/missed periods/no drift/overflow PASS");/* EXP955: an MPO3 plane-0 flip completes with CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 and its PresentId; a plane-off completes on the next period. */
setup(&c,&r);assert(finish_start(&c,&r)==0);AdmissionScanoutControlInterrupt(&c,1);pending(&r,5,0x1500410000LL);r.PendingMpoCount=1;r.PendingMpoPresentId[0]=77;irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=5;AdmissionScanoutInterrupt(&c);assert(!r.PendingValid&&last_type==DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2&&last_mpo_count==1&&last_mpo_layer[0]==0&&last_present_id==77&&!r.PendingMpoCount);period(&r);assert(last_type==DXGK_INTERRUPT_CRTC_VSYNC&&last_address==0x1500410000LL);r.PlaneOffPending=1;r.PlaneOffCount=1;r.PlaneOffPresentId[0]=78;period(&r);assert(last_type==DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2&&last_mpo_count==1&&last_mpo_layer[0]==0&&last_present_id==78&&!r.PlaneOffPending);period(&r);assert(last_type==DXGK_INTERRUPT_CRTC_VSYNC);puts("MPO3 flip and plane-off PresentId completion PASS");
/* S2: one two-layer commit latches both planes on one swap: both PresentIds with their LayerIndex in one notification; its removal's latch takes slot 1 off. */
pending(&r,6,0x1500420000LL);r.PendingMpoCount=2;r.PendingMpoLayer[0]=1;r.PendingMpoPresentId[0]=91;r.PendingMpoLayer[1]=0;r.PendingMpoPresentId[1]=92;r.PendingMpoKind=ADMISSION_SCANOUT_MPO_KIND_TWO_LAYERS;r.Slot1Shown=1;irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=6;AdmissionScanoutInterrupt(&c);assert(!r.PendingValid&&last_type==DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2&&last_mpo_count==2&&last_mpo_layer[0]==1&&last_mpo_id[0]==91&&last_mpo_layer[1]==0&&last_mpo_id[1]==92&&!r.PendingMpoCount&&r.Slot1Shown==1&&c.Mpo.TwoPlaneLatches==1&&r.PendingMpoKind==ADMISSION_SCANOUT_MPO_KIND_V2);
pending(&r,7,0x1500420000LL);r.PendingMpoCount=1;r.PendingMpoLayer[0]=0;r.PendingMpoPresentId[0]=93;r.PendingMpoKind=ADMISSION_SCANOUT_MPO_KIND_REMOVAL;irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=7;AdmissionScanoutInterrupt(&c);assert(last_mpo_count==1&&last_mpo_layer[0]==0&&last_present_id==93&&r.Slot1Shown==0&&c.Mpo.RemovalLatches==1);
/* A stale latch (another sequence) neither reports nor clears slot 1. */
pending(&r,9,0x1500420000LL);r.PendingMpoCount=2;r.PendingMpoPresentId[0]=94;r.PendingMpoKind=ADMISSION_SCANOUT_MPO_KIND_REMOVAL;r.Slot1Shown=1;notifications=0;irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=8;AdmissionScanoutInterrupt(&c);assert(r.PendingValid&&r.PendingMpoCount==2&&r.Slot1Shown==1&&notifications==0);puts("S2 two-plane latch reports both PresentIds PASS");
/* EXP1106: the period grid follows every hardware latch. EXP1105: anchored once at the first latch of the boot, the 60.0004 Hz model drifted 25 us/s from the panel; latches came 9.4 -> 7.8 ms after the tick that starts DWM's frame, so DWM had ~8 ms of a 16.7 ms period to present. */
setup(&c,&r);assert(finish_start(&c,&r)==0);AdmissionScanoutControlInterrupt(&c,1);pending(&r,2,0x1500110000LL);AdmissionScanoutInterrupt(&c);assert(r.Timeline.Phase100ns==10000000ULL&&r.Timeline.LastPeriod==0);period(&r);period(&r);assert(r.Timeline.LastPeriod==2);
{ULONGLONG d;assert(AppleAgxVsyncDeadline(&r.Timeline,&d));fakeNow=d-30000;}n=notifications;pending(&r,3,0x1500210000LL);AdmissionScanoutInterrupt(&c);ULONGLONG locked=fakeNow;assert(notifications==n+1&&last_address==0x1500210000LL&&!r.PendingValid);assert(r.Timeline.Phase100ns==locked&&r.Timeline.LastPeriod==0);
/* The timer armed for the old grid does not add a second vsync to this period. */
fakeNow+=30000;fakeIrql=2;AdmissionScanoutTimerDpc(&r.VsyncDpc,&r,0,0);fakeIrql=0;assert(notifications==n+1&&r.Timeline.LastPeriod==0);
{ULONGLONG d;assert(AppleAgxVsyncDeadline(&r.Timeline,&d));assert(d-locked==(APPLE_AGX_VSYNC_PERIOD_NUMERATOR+APPLE_AGX_VSYNC_RATE_NUMERATOR-1ULL)/APPLE_AGX_VSYNC_RATE_NUMERATOR);}
/* The tick is armed a fixed margin after the predicted vblank, so a latch at that vblank wins. */
assert(r.TimerDeadlineValid&&r.TimerDue==r.TimerDeadline+ADMISSION_SCANOUT_TICK_MARGIN_100NS);
period(&r);assert(notifications==n+2&&r.Timeline.LastPeriod==1&&last_address==0x1500210000LL);
/* A latch late by less than the margin re-anchors before the tick fires: one vsync. */
{ULONGLONG d;assert(AppleAgxVsyncDeadline(&r.Timeline,&d));fakeNow=d+ADMISSION_SCANOUT_TICK_MARGIN_100NS/2;}n=notifications;pending(&r,4,0x1500310000LL);AdmissionScanoutInterrupt(&c);locked=fakeNow;assert(notifications==n+1&&r.Timeline.Phase100ns==locked&&r.Timeline.LastPeriod==0);fakeNow+=ADMISSION_SCANOUT_TICK_MARGIN_100NS/2;fakeIrql=2;AdmissionScanoutTimerDpc(&r.VsyncDpc,&r,0,0);fakeIrql=0;assert(notifications==n+1);
puts("period grid phase-locks to every latch PASS");
/* C1: a brightness-only swap holds the gate until its own latch; that latch
 * frees the gate, reports no flip, keeps the active flip, hands a held MPO
 * set to the commit path and queues the brightness DPC.  Teardown waits for
 * it like a pending flip. */
setup(&c,&r);assert(finish_start(&c,&r)==0);AdmissionScanoutControlInterrupt(&c,1);pending(&r,2,0x1500110000LL);AdmissionScanoutInterrupt(&c);assert(!r.PendingValid&&!r.PresentGate);
{unsigned n0=notifications,d0=dpcs,c0=commit_latch_calls,s0=brightness_stops;ULONGLONG active=r.Timeline.ActiveSequence;LONG64 address=last_address;
r.PresentGate=1;r.BrightnessSequence=3;r.BrightnessPending=1;r.Panel.Scanout.PresentPending=1;r.Panel.Scanout.PendingPresentSequence=3;
irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=2;AdmissionScanoutInterrupt(&c);assert(r.BrightnessPending&&r.PresentGate&&!r.BrightnessLatchSeen&&!r.Faulted);
assert(AdmissionScanoutStop(&c)==STATUS_DEVICE_BUSY&&!freed&&brightness_stops==s0+1);
irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=3;AdmissionScanoutInterrupt(&c);
assert(!r.BrightnessPending&&!r.BrightnessSequence&&!r.PresentGate&&r.BrightnessLatchSeen==1&&r.BrightnessLatches==1);
assert(!r.Panel.Scanout.PresentPending&&!r.Faulted&&notifications==n0&&last_address==address&&r.Timeline.ActiveSequence==active);
assert(commit_latch_calls==c0+1&&dpcs>d0);
fakeIrql=2;AdmissionDdiDpcRoutine(&c);fakeIrql=0;assert(brightness_dpcs>0);
r.Panel.Ownership=AppleAgxFixedPanelUnregistered;assert(AdmissionScanoutStop(&c)==0&&freed);}
puts("C1 brightness latch frees the gate without a flip PASS");
/* B1: the blank swap holds the gate until its own latch; that latch frees
 * the gate, reports no flip, keeps the active flip, takes slot 1 off and
 * leaves the latch for the PASSIVE owner.  Teardown waits for it. */
setup(&c,&r);assert(finish_start(&c,&r)==0);AdmissionScanoutControlInterrupt(&c,1);pending(&r,2,0x1500110000LL);AdmissionScanoutInterrupt(&c);assert(!r.PendingValid&&!r.PresentGate);
{unsigned n0=notifications,c0=commit_latch_calls;ULONGLONG active=r.Timeline.ActiveSequence;LONG64 address=last_address;
r.PresentGate=1;r.DisplayDark=1;r.Slot1Shown=1;r.DisplayPowerSequence=3;r.DisplayPowerPending=1;r.Panel.Scanout.PresentPending=1;r.Panel.Scanout.PendingPresentSequence=3;
irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=2;AdmissionScanoutInterrupt(&c);assert(r.DisplayPowerPending&&r.PresentGate&&!r.DisplayPowerLatchSeen&&!r.Faulted);
assert(AdmissionScanoutStop(&c)==STATUS_DEVICE_BUSY&&!freed);
irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=3;AdmissionScanoutInterrupt(&c);
assert(!r.DisplayPowerPending&&!r.DisplayPowerSequence&&!r.PresentGate&&r.DisplayPowerLatchSeen==1&&r.DisplayPowerLatches==1);
assert(!r.Slot1Shown&&r.DisplayDark==1&&!r.BrightnessLatchSeen);
assert(!r.Panel.Scanout.PresentPending&&!r.Faulted&&notifications==n0&&last_address==address&&r.Timeline.ActiveSequence==active);
assert(commit_latch_calls==c0);
r.Panel.Ownership=AppleAgxFixedPanelUnregistered;assert(AdmissionScanoutStop(&c)==0&&freed);}
puts("B1 blank latch frees the gate without a flip PASS");
return 0;}
