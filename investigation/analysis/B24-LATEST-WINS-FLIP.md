# B24: latest-wins flip replacement - design note

Offline, 2026-12-02T15:19Z. No code, build or hardware. Labels: R = read in source/header (file:line), M = measured
(experiment named), H = hypothesis. Tree: claude/gpu-perf-parity-aaa98a at ef4f8d705.

Sources inspected: WDK 26100 d3dkmddi.h / d3dukmdt.h (.local/reference/wdk26100); Microsoft Learn pages DXGK_DRIVERCAPS,
DXGK_FLIPCAPS, DXGK_PLANE_SPECIFIC_INPUT_FLAGS, DXGKARGCB_NOTIFY_INTERRUPT_DATA, DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2,
DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3, "Hardware flip queue", DXGI_PRESENT, IDXGISwapChain::Present;
KMD drivers/apple-agx/render-admission/{src/lifecycle.c, src/mpo_windows.c, src/mpo_hold.c, include/mpo_hold.h,
src/scanout_windows.c, src/display.c}; Asahi .local/reference/asahi-linux-dcp/drivers/gpu/drm/apple/{dcp.c, apple_drv.c,
iomfb_template.c}; m1n1 .local/m1n1-wt-drampol-std/src/hv_agx_scanout_broker.c (newest m1n1 worktree, 1beede27,
read-only); EXP2996-dx DxgKrnl trace; Apple developer documentation JSON for CAMetalLayer.

## Corrections to the brief (read before the sections)

- The caps are at render-admission/src/lifecycle.c:816-852 in this tree, not ~1337-1371 (that range is the d1a tree the
  C2P note read). Values are as stated (R lifecycle.c:816, :831-832, :838, :848-852).
- The KMD does not submit a Set3 to the scanout queue and does not answer a second same-layer flip with BUSY "until the
  latch" in the simple sense. Since HOLD-2/3/3b/3c (accepted, EXP2387) every Set3 only joins a pending set (the "hold"),
  and one commit path issues one DCP swap per frame at a deadline of vblank - 5.0 ms (R mpo_windows.c:1076-1084,
  :1100-1170; mpo_hold.c:62-98; scanout_windows.c:731 Wom1MpoLeadUs default 5000). BUSY is returned when the layer
  already has a flip in the hold (R mpo_hold.c:7-12, :72-74; counters H3SameLayerBusyL0/L1, mpo_windows.c:1139-1145).
  A flip that arrives while a swap is outstanding but the hold is empty is accepted (SUCCESS) and waits for the next
  deadline. So per layer the driver already holds up to two unreported flips: one swap at DCP, one in the hold.
- The latch is reported as DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 with DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2
  (one LayerIndex + PresentId per plane), not ...OVERLAY3 (R scanout_windows.c:2125-2141). OVERLAY3 belongs to the
  hardware flip queue model (R d3dkmddi.h:726, :920-924, :1163-1170).
- FlipImmediate: confirmed copied, never honoured (R mpo_windows.c:988-989, :1073-1074; display.c:1342-1343 set it;
  nothing reads it in src/).
- The 4.1 ms figure is found: EXP2382 traces, "submits up to 4.08 ms before the vblank latched" (EXPERIMENTS.md:78708;
  GPU_CURRENT_STATE.md:6271). It was later refined, see the AGX/DCP section.

## WINDOWS CONTRACT

Candidate caps, what each means (R headers; MS Learn paraphrased):
- MaxQueuedMultiPlaneOverlayFlipVSync (d3dkmddi.h:2460). DXGK_DRIVERCAPS page: the maximum number of updates to one
  plane within one VSync period, "where the most recent update overrides" the previous one. The Hardware flip queue page
  calls this the pre-WDDM 3.0 "flip overwrite" feature, WDDM 2.1+, meant for interval-0 gaming where only the most
  recent frame should be shown. This is the capability that lets dxgkrnl submit a newer flip on a plane while an older
  one is still pending, and it is exactly the latest-wins contract. We advertise 1 (R lifecycle.c:852).
- MaxQueuedFlipOnVSync (d3dkmddi.h:2426): flip-pending registers that latch "in order" at successive VSyncs - a FIFO,
  not an overwrite. Legacy single-plane path; GM uses the MPO3 path (EXP2996: 386 events). Not the lever.
- FlipOnVSyncWithNoWait (d3dkmddi.h:1973): DMA-buffer flip without a pipeline stall; we use MMIO flips (FlipOnVSyncMmIo,
  callbacks.c:246). Not relevant.
- FlipImmediateMmIo / FlipImmediateOnHSync (d3dkmddi.h:1976, :1981), SupportMultiPlaneOverlayImmediateFlip
  (d3dkmddi.h:2457, "immediate flips ... as long as the only value changing is the physical address"), plane flags
  FlipImmediate / FlipImmediateNoTearing (d3dkmddi.h:6284-6305; NoTearing is for VRR panels). All of these promise a
  flip that does not wait for VSync, i.e. tearing or a VRR blank cut. DCP offers no such primitive we can prove (C2P
  note, "DCP"), so these stay FALSE.
- Hardware flip queue (DXGK_FEATURE_HWFLIPQUEUE d3dukmdt.h:2130/2209; MaxHwQueuedFlips; SETFLIPQUEUELOGBUFFER,
  CANCELFLIPS, SETINTERRUPTTARGETPRESENTID d3dkmddi.h:790-924; SETVIDPNSOURCEADDRESS_OUTPUT_FLAGS HwFlipQueueDrain*
  d3dkmddi.h:6264-6281). Learn: a strict superset of flip overwrite; needs a QPC TargetFlipTime per flip, a per-plane
  log, cancellation, STATUS_RETRY semantics, and officially hardware scheduling. Among expired flips the newest is shown
  and the rest are logged CANCELLED (d3dkmddi.h:6538). Too large for this step; flip overwrite gives the same
  latest-wins result for interval-0 presents.

What the driver must do with a superseded flip:
- Report completion per plane at the latch with the PresentId of the flip that became visible
  (DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2, d3dkmddi.h:780-786; Learn: "per-plane flip completion after a VSYNC").
  The Hardware flip queue page contrasts OVERLAY3 (a range of PresentIds from the log) with OVERLAY2, which carries "a
  single last completed PresentId for each plane". So under OVERLAY2 the superseded PresentId is never reported on its
  own. H (strong, not stated verbatim): dxgkrnl treats every earlier PresentId on that plane as overwritten when a later
  one is reported; this only holds when the overwrite cap is > 1, otherwise dxgkrnl would wait for the lost id.
- Buffer release: dxgkrnl releases the superseded buffer when it learns the plane moved past it, i.e. at the latch
  report of the newer flip (H). The driver owns nothing extra: a superseded flip was never handed to DCP.
- Order: dxgkrnl issues flips for a plane in present order, and the target times "can't ... go back in time" (Learn,
  HW flip queue, for the queued model; H that the same ordering holds for overwrite). The driver must never report a
  PresentId lower than one already reported for that layer.

Effect on the app's back buffers (3 buffers, GM): today one buffer is scanned, one is in the DCP swap or the hold,
and at most one more can be in the hold or dxgkrnl's queue. A newer present for the plane cannot pass an older one,
so a buffer comes back only at a latch. With overwrite, a newer interval-0 present replaces the held one, and at the
next latch both the previously scanned buffer and the superseded buffer come back (H).

DXGI side (Learn, IDXGISwapChain::Present and DXGI_PRESENT): in flip model SyncInterval 0 means cancel the remaining
time of the previous frame and "discard this frame if a newer frame is queued". DXGI_PRESENT_DO_NOT_WAIT makes Present
fail with DXGI_ERROR_WAS_STILL_DRAWING "if the calling thread is blocked" instead of sleeping. Without DO_NOT_WAIT,
Present (or the next buffer acquire) sleeps until the dependency resolves. ALLOW_TEARING only adds conditions (tearing
swap-chain flag, interval 0, not exclusive full screen) and does not change buffer availability. Whether GM uses
DO_NOT_WAIT or a frame-latency waitable object is still unread (C2P note, a).

## AGX/DCP CONTRACT

- DCP: one swap outstanding. m1n1's broker refuses PRESENT and COMMIT_LAYERS with BUSY while
  latched_sequence != applied_sequence (R hv_agx_scanout_broker.c:257-261, :280-284), and while a request is PENDING
  (:230-233). Asahi does the same one level up: one DRM event slot per CRTC (R apple_drv.c:146-149), completed only from
  the swap_complete callback (R iomfb_template.c:119-126, dcp.c:144-157), with swap_start / swap_submit issued in
  sequence (R iomfb_template.c:1177-1194). Neither queues a second swap before the first completes. A second swap in
  flight at DCP is not available.
- So the replacement must happen above DCP, and it already has a place: the KMD hold. The hold keeps one flip per layer
  (R mpo_hold.h:17-25) and is committed by the deadline timer (R mpo_windows.c:1383-1413), the latch only queues the
  commit DPC (HOLD-3b, R scanout_windows.c:2083-2084). Latest-wins = the hold keeps the newest flip per layer instead
  of refusing the second one, and the deadline commit takes whatever is newest at vblank - lead.
- Latch deadline (M):
  - EXP2382: submits up to 4.08 ms before the vblank latched at it (EXPERIMENTS.md:78708);
  - EXP2386: a swap committed less than ~2.2..2.4 ms before the latch interrupt misses that vblank (made minimum
    2.14..2.25 ms, missed maximum 2.30..2.38 ms; GPU_CURRENT_STATE.md:6361-6362). Asahi's own comment gives about 2.3 ms
    minimum swap-to-complete on HDMI (R dcp.c:94-101);
  - EXP2387 (HOLD-3c, accepted): with lead 5.0 ms, deadline commits reach the latch 4.67 ms median / 3.14 ms minimum
    early; deadline-timer error max about 1 ms; missed 6 of 47475 (GPU_CURRENT_STATE.md:6398-6400).
  - So the hard floor is about 2.4 ms. The timer jitter (about 1 ms max) plus the floor allow a lead of roughly 3.5 ms;
    5.0 ms is the measured safe value. This note keeps 5.0 ms: changing the lead is a separate variable (below).
- Which layer owns the queue: the KMD.
  - It sees the timing: the latch interrupt and a learned tick-to-latch phase (R mpo_hold.c:115-153, HOLD-3c).
  - It is the only layer that reports PresentIds to dxgkrnl (R scanout_windows.c:2125-2145).
  - It already merges both planes into one swap (HOLD-2/3).
  - m1n1 sees only one commit at a time and has no PresentId. A broker-side queue would need a second ABI and a
    second phase model and would gain nothing. m1n1 stays unchanged.

## TRANSLATION

Smallest change (one variable: same-layer replacement in the hold, plus the cap that makes it truthful):
1. mpo_hold.c AdmissionMpoHoldAdmit / AdmissionMpoHoldSet3: a Set3 whose layers are already in the hold is admitted.
   For each listed layer the held PresentId entry is overwritten in place (Layer[] / PresentId[] slot of that layer).
   ListedMask is ORed. A new counter H4Superseded{L0,L1} counts each overwrite. The Set3 table check runs on the merged
   candidate exactly as today (R mpo_windows.c:1117-1128). If the merged set is not acceptable, the answer stays BUSY,
   as today.
2. mpo_windows.c Set3: candidate[layer] = next[layer] for listed layers is already the rule (R :1119-1121). Only the
   receipt changes.
3. lifecycle.c:852 MaxQueuedMultiPlaneOverlayFlipVSync 1 -> 2. That is the truthful value: per plane one swap at DCP plus
   one replaceable flip in the hold. A third update overrides the second (H that dxgkrnl counts unreported flips, not
   flips per period, see UNKNOWN). Everything else unchanged: MaxQueuedFlipOnVSync 1,
   SupportMultiPlaneOverlayImmediateFlip FALSE, FlipImmediate* 0, no MaxHwQueuedFlips.
4. Gate: a new registry switch (Wom1MpoLatestWins, default 0), read before DxgkDdiQueryAdapterInfo answers the caps, so
   both the cap and the replacement change together, and rollback is the switch off plus a reboot.

Invariants:
- Never tear: one DCP swap per frame, committed at the deadline or late with the gate free, never into an outstanding
  swap (unchanged: AdmissionScanoutMpoGateFree checks, R mpo_windows.c:1269-1282).
- Never older than shown: a replacement only overwrites the hold, which has not reached DCP. dxgkrnl issues a plane's
  flips in present order, so the overwriting flip is newer. Assertion: PresentId(new) > PresentId(held) per layer, else
  BUSY and count it (S4OrderViolation). This is the guard if the H about ordering fails.
- PresentId monotonic in reports: the latch reports the committed set's ids (R scanout_windows.c:2044-2054). Because
  the hold only ever grows newer, reported ids per layer are strictly increasing. Superseded ids are never reported.
  The receipt identity becomes Accepted = Reported + Superseded + InFlight (today Accepted = Reported; HOLD-1 receipt,
  mpo_windows.c:671-677, :2146-2151). mpo_hold_test.c and every gate that asserts accepted == reported must be updated
  with it.
- Superseded buffer: free for DCP at the moment of replacement (DCP never saw it). For the app it is free when dxgkrnl
  releases it at the next latch report of that plane (H).
- Two-plane MPO: the hold already carries both layers into one swap. Replacing layer 1 keeps a held layer-0 flip, and
  replacing layer 0 keeps layer 1. An interlocked two-plane Set3 ("set of planes ... visible on the same VSync", Learn
  HW flip queue) still leaves as one swap. A later one-plane Set3 can replace one of its planes. Both planes still reach
  the screen on one VSync, with the newer content on the replaced plane. H that dxgkrnl accepts this for an
  interlocked pair; the CancelFlips rule for interlocked flips is only defined for the HW queue model.
- DWM's own presents (layer 0, normally interval 1): flip overwrite is dxgkrnl's choice. It sends an overriding update
  only where the present interval allows one (H), so a DWM frame is not dropped by the driver. Check: H4SupersededL0
  should stay near 0 on the desktop and in the pointer scenes of EXP2384-2387.
- Plane disable / ForcePlanesOff: unchanged (R mpo_windows.c:1090-1095 refuses these while the hold is valid).
  A replacement whose candidate changes Enabled for a layer is not latest-wins: it stays BUSY. Only address/attribute
  flips of an enabled plane overwrite.

## WHAT IS STILL UNKNOWN

1. Whether GM ever produces two same-layer flips within one hold window. The hold window is the time from a held flip's
   Set3 to the next deadline commit: at most about 16.7 ms, usually less. GM presents arrive 18.2 / 19.4 / 25.5 ms
   apart (p10 / median / p90, off arm, C2P table, EXP3037). If two flips rarely meet, latest-wins changes almost
   nothing for GM and the 14 % loss has another cause. The existing counters H3SameLayerBusyL1 and HoldBusy in a GM arm
   give the ceiling of what latest-wins can recover: every such BUSY becomes a replacement. No GM value is recorded in
   the ledger; the only one seen is HoldBusy +16 over 158 s in a 1280x720 run (EXPERIMENTS.md:79323).
2. dxgkrnl's per-plane in-flight limit with the cap at 1. EXP2386 shows dxgkrnl handing us a new layer-1 flip while
   that layer's swap is outstanding (NoLatch L1 +316, HeldAtLatch +312; GPU_CURRENT_STATE.md:6348-6350). So the
   limit is not "one unreported flip". What 2 changes in that count is H.
3. The competing cause with the strongest evidence is the lead. A flip arriving after the deadline while the frame's
   swap is outstanding waits a whole frame (EXP2386: 8 % of CS flips). With a uniform arrival phase that is up to
   5.0/16.7 = 30 % of flips that keep their buffer a frame longer, which starves a 3-buffer chain. Latest-wins does not
   touch this. A shorter lead (floor ~2.4 ms + ~1 ms jitter) does, and it is its own variable.
4. Whether GM presents with DO_NOT_WAIT (WAS_STILL_DRAWING) or waits on a frame-latency object (C2P note, a).
5. The DxgKrnl field layout of 386 / 273 in the EXP2996 CSV. The dump has no field names (positional only). A trial
   match of 386 field 23 against 273 field 23 changes on every VSyncDPC (515 distinct values in 515 events), so it is not
   a plain reported PresentId. It must be decoded from the provider template before any per-flip latency is quoted.
   Counts that hold (M, EXP2996-dx dxgsync.csv, whole 8.6 s trace): 386 MMIOFlipMultiPlaneOverlay3 414, 266
   IndependentFlip 413, 273 VSyncDPCMultiPlane 515, 17 VSyncDPC 515. Absent: 268 CancelFlip, 500 CancelPresentAtFlips,
   508 FlipManagerIFlipPresentCancel, 516 PendingFlipsForThisEntry, 517 MmIoFlipRetry. dxgkrnl cancelled or discarded no
   flip in that window. About 48 flips/s over 60 VSyncs/s, so GM was not pacing faster than the panel there.

## Checkpoint / prediction (C2PE ETW pair, arms C2 off / on)

Join needed: tools/agx_c2p_etw_join.py follows the composition path (184 Present -> 215 / 173 PresentHistory -> 386 ->
17 VSyncDPC, its docstring lines 5-14). For an independent-flip GM it needs a per-plane pending interval. The most
direct instrument is our own KMD timing ring: SET3_FIRST / SET3_SECOND / SET3_BUSY at the Set3, COMMIT_DEADLINE /
COMMIT_DPC at the swap, LATCH at the latch, each with QPC and PresentId (R mpo_windows.c:1252-1267). "Flip pending at
time t" = a layer-1 entry in the hold or a committed swap not yet latched. In ETW the same is 386 (dxgkrnl handed a
plane flip to Set3) to the 273 VSyncDPCMultiPlane that reports that PresentId, once the template is decoded.
Join both to the DXGI Present_Stop results by QPC.

Prediction (falsifiable):
- P1: at least 80 % of WAS_STILL_DRAWING results (or Present_Start -> Stop durations > 2 ms, if GM blocks instead)
  fall where the app's two previous presents are both unreported: one swap committed or held, one held or still in
  dxgkrnl (266 without its 386).
- P2: the C2-on arm has a longer pending window per flip (median Set3 -> LATCH) than off, by at least one refresh for
  deferred frames. C2 defers the GPU work, so the flip arrives later relative to the deadline and more flips take the
  extra frame (COMMIT source = deadline of the following frame; H3NoLatch L1 up).
- P3 (what latest-wins can win): H3SameLayerBusyL1 per second in the off arm. If it is >= 2/s (a quarter of the 8/s
  loss), a latest-wins arm is justified. If it is < 0.5/s, latest-wins is not the GM lever: P1 refusals then sit on
  the deadline-miss frames (item 3), and the lead is the next variable.

If the hypothesis is wrong: refusals with no pending flip at either stage point elsewhere:
- (a) the back-buffer release fence signalled late by our KMD after the latch: the C84 ingress wait. Look at the 294 /
  552 signal QPC against the LATCH entry;
- (b) DWM composition holding the buffer: frames off the plane, 173 consumption instead of 266;
- (c) GM's own pacing: refusals evenly spread with idle hold and gate.
(a) is ours and a defect; (b) and (c) are not flip-queue questions.

Hardware checkpoint if P3 passes: one arm on the accepted package + Wom1MpoLatestWins=1 (single variable; it changes a
cap, so it cannot ride in a bundle), GM HD PERF, plus the desktop and pointer scenes. Pass: H4SupersededL1 > 0,
H4SupersededL0 ~0, S4OrderViolation 0, Accepted = Reported + Superseded + InFlight, missed deadlines <= the EXP2387
rate, no DWM fault, GM DXGI presents/s up and displayed-interval p90 - p10 not worse. Recovery: the switch off and a
reboot of the same standing profile. The package is otherwise the accepted one.

## macOS comparison (Apple developer documentation, JSON endpoints; no binaries)

- CAMetalLayer.displaySyncEnabled: when false the layer "presents new content more quickly" with possible tearing.
  The default is true.
- maximumDrawableCount: 2 or 3 only, default 3.
- nextDrawable(): waits until a drawable is free, up to one second, then returns nil. allowsNextDrawableTimeout
  controls that timeout.
- So Metal blocks the producer like DXGI without DO_NOT_WAIT. The documentation does not say whether an unsynced present
  on a fixed-refresh panel tears or replaces the pending frame (latest-wins). On J313 that depends on DCP's tearing
  primitive, which is unproven (C2P note, DCP). It is unknown whether the macOS GravityMark twin ran with
  displaySyncEnabled false. This comparison gives no number for B24.

## Review 2026-12-02 (GPU line, line by line against source and ledger)
Checked and holding (R): caps lifecycle.c:816-852 (MaxQueuedFlipOnVSync 1, SupportMultiPlaneOverlayImmediateFlip FALSE,
MaxQueuedMultiPlaneOverlayFlipVSync 1); the field in the WDDM2_1 block of 26100 d3dkmddi.h; AdmissionMpoHoldAdmit refuses
a layer already held, deadline = start + Period - Lead (mpo_hold.c); Wom1MpoLeadUs default 5000 clamped 1000..12000
(scanout_windows.c:725-733); OVERLAY2 interrupt (scanout_windows.c:2125-2141); Set3 candidate rule mpo_windows.c:1117-1128;
plane-disable refusal while held :1090-1095; timing ring :1252-1267; gate-free commit :1269-1282; FlipImmediate copied at
mpo_windows.c:988 / :1073 and display.c:1342, read nowhere; latch report scanout_windows.c:2044-2054; m1n1 broker BUSY
(hv_agx_scanout_broker.c:225-236); Asahi one event per CRTC (apple_drv.c:144-150), completion from swap_complete
(dcp.c:143-158), the ~2.3 ms HDMI comment (dcp.c:92-102); EXP2386 / EXP2387 numbers (GPU_CURRENT_STATE.md:6348-6350,
:6361-6362, :6398-6400); HoldBusy +16 / 158 s (EXPERIMENTS.md:79323).
Corrections:
- INVARIANTS, receipt identity: the reported-ids counter is scanout_windows.c:2146-2152, not mpo_windows.c:2146-2151
  (mpo_windows.c has 1501 lines). The accepted side mpo_windows.c:671-677 is right.
- The 4.08 ms attribution in this note (EXP2382 traces, EXPERIMENTS.md:78708, item (3) of the EXP2385 WHY line; also
  :78664) is right. The driver comment at scanout_windows.c:729 attributes it to EXP2384; that comment is the wrong one.
  Not edited here (driver source, separate change).
- GPU_CURRENT_STATE.md:6271 says "from existing traces" without naming EXP2382; the EXP2382 name comes from the ledger lines.
No claim changed its conclusion. The proposal, invariants, UNKNOWN items and P1-P3 stand as written.

## Result and registration 2026-12-02T16:24Z (architect ruling; text above not edited)
P3 from existing receipts (EXP3037, package 3018, windowed GM 1280x720, tools/agx_mpo_receipt.py f0a8392e4).
- Arms: poff 193 s, foff1 337 s, foff2 337 s. Receipts fresh: PublishWorkerRuns +86 / +162 / +162.
- Delta H3SameLayerBusyL1 = 0 and delta HoldBusy = 0 in all three. HoldMerges = Set3Calls.
- By the registered rule this is 0 /s, so **LEAD_ARM**.
- Caveat, verbatim from the report: layer 1 accepts about 21 flips/s while GM renders about 48/s, so the zero proves that
  latest-wins in the hold has nothing to recover (no same-layer refusal ever happened); it does not prove that the lead is the
  lever for GM.
- The "windowed GM presents by Blt" half of that caveat is withdrawn: EXP2996's ETW shows windowed GM independent-flipping
  (266 IndependentFlip 413, 386 MMIOFlipMultiPlaneOverlay3 414 in 8.6 s).
- What stays: in EXP3037, layer 1 accepted 21.2 flips/s and layer 0 2.2/s, while 47.7 presents/s reached the UMD. About 26/s
  of the presents that reach the UMD neither flip nor get composed.
**Decision: the KMD hold-overwrite half of this note (TRANSLATION items 1-2 and the S4/H4 counters) is DROP.** The hold never
answered BUSY. The caps half (MaxQueuedMultiPlaneOverlayFlipVSync) stays open as a candidate below.

Open: where the refused presents are refused. The KMD refuses none, so the refusal is above us: dxgkrnl / the DXGI flip queue.
Two candidates. Deciders, registered before the C2PE run.
- Data: the C2PE ETW pair. Per GM present (184 Present of the GM pid), take the next 266 IndependentFlip, then the 386
  MMIOFlipMultiPlaneOverlay3 that hands the flip to us. A present without a 386 before the GM pid's next present is "not
  flipped". Arrival phase = 184's QPC relative to the next 17 VSyncDPC.
- **Cap (MaxQueuedMultiPlaneOverlayFlipVSync 1):**
  - Reading: at least 80 % of not-flipped presents arrive while the previous layer-1 flip is still unreported (its 386 issued,
    its 273 VSyncDPCMultiPlane report not yet seen).
  - And their arrival phase is uniform: the share in the last 5.0 ms of the frame is 30 % +- 10 %.
- **Lead (5.0 ms deadline):**
  - Reading: at least 60 % of not-flipped or late presents arrive in the last 5.0 ms before the vblank. Uniform would be 30 %.
  - The KMD timing ring agrees: SET3 after COMMIT_DEADLINE, committed at the next frame.
- MIXED if both hold, NEITHER if neither does.
- Events that would add evidence for the cap if present: 268 CancelFlip, 508 FlipManagerIFlipPresentCancel, 517 MmIoFlipRetry
  (all absent in EXP2996).
- P1 / P2 stay as written above.

## Correction 2026-12-02T16:35Z (to "Result and registration" above; that text is not edited)
- Withdrawn: "about 26/s of the presents that reach the UMD neither flip nor get composed".
  - It set 47.7 presents/s (an ETW rate over a GM window) against 21.2 flips/s (a receipt delta over the 193 s arm span).
  - Over the same GM span, 97 % of the UMD presents become accepted layer-1 flips in every package from 2883 to 3022
    (GM-DISPLAYED-FLIPS-BY-PACKAGE.md).
- The cap-versus-lead deciders stay registered as written. Their population is the not-flipped presents. Expected from these
  receipts: about 3 % of UMD presents, so both readings may rest on few events. Below 100 such presents per arm the reading is
  INCONCLUSIVE (small sample), registered now.
- The refusal the B24 row describes (frames rendered that never reach a Present call) lies above the UMD. The C2PE ETW pair
  measures it: DXGI Present_Start / WAS_STILL_DRAWING. P1 / P2 stay the instruments.

## 2026-12-02 window legend for the figures above (no number changed; the 14 % stands)
- 55.7 rendered fps: GravityMark fps_frames, agx_gm_perf.py PERF window (anchor = present after the last >= 1 s gap in the
  first 60 s, + 10 s, 60 s long).
- 47.7 presents/s: ETW Present calls over an 8.6 s steady-state GM window (EXP2996). The UMD present rows over the PERF window
  give the same: 47.60 / 47.57 /s on 3022 (EXP3042 p1 / p2), 47.67 on EXP3037 poff. So 55.7 vs 47.7 = 14 % is a
  same-window comparison.
- 21.2 flips/s (EXP3037): receipt delta AcceptedIds1 over the 193 s arm span (pre/post kmd snapshots), which includes
  non-GM time. Over GM's present span the same delta is 40.8 /s (GM-DISPLAYED-FLIPS-BY-PACKAGE.md).
- ~42 presents/s: UMD present rows over GM's whole present span (first to last present, ~98 s, includes ~12 s of loading).
  Not comparable with fps_frames.
