# D3D12 C84: incoming queue Wait orders later work (design)

Defect (EXP2991, JFLOOR-GATE-LATE-ROOT): `ID3D12CommandQueue::Wait(F, X)` followed by
`ExecuteCommandLists` on that queue runs the lists before F reaches X. The runtime signalled
F from the CPU only after the Execute loop, yet every burst job had KMD submit and completion
stamps inside the loop (all on the app thread, tid 5388). C83 recorded this as a known baseline
limitation ("an earlier application queue Wait does not gate owner CPU replay").

## WINDOWS CONTRACT

- `d3d12umddi.h:2712-2737`: `pfnSignalFence` / `pfnWaitForFence` exist in the queue table,
  but the 26100 runtime does not call them for core queues. EXP2991's umd.log has zero
  `measure-d3d12-rejected` rows although the probe calls Wait about 30 times, and both DDIs are
  AGX_REJECT. The runtime issues the kernel wait itself, on the context it created for the
  queue (`CreateContextVirtualCb(hRTCommandQueue)`, `agx_d3d12_ddi.cpp:3850-3867`).
- `d3dumddi.h` WAITFORSYNCHRONIZATIONOBJECTFROMGPU: VidSch holds every later packet *on that
  context* until the monitored values are reached. Microsoft's intended UMD model is
  that the queue's work is submitted on the queue's context, so VidSch orders it.
- D3D12 API rules that bound the design:
  1. A queue Wait never blocks the CPU. The legal single-thread sequence B.Wait(F,1),
     B.Execute(consumer), A.Execute(producer), A.Signal(F,1) must enqueue without blocking
     (C83).
  2. A command list may be Reset or released right after ExecuteCommandLists returns.
     It may also be executed again while an earlier execution is pending. Allocators, PSOs,
     root signatures, heaps and resources must stay alive until the queue's later
     signal completes.
  3. Wait on an already-reached value is a no-op. Waits on a never-signalled fence
     block that queue only; queue and device teardown must not hang.

## AGX CONTRACT (current source)

- One owner context and one monotonic owner render fence for all queues
  (`umd_runtime_device.c:463-501`, `agx_win32_gpuva_batch.c:841-848`). Mesa batches,
  retire, residency and the submission window (16 since Q20, `agx_d3d12_windows.cpp:571-585`)
  assume completion in submission order on that timeline.
- Replay is CPU work at Execute: Gallium recording, upload-ring copies, CPU texture copies,
  indirect expansion, and CPU waits for older owner work (retire_held, sync readers/writers).
- Outgoing edge (C83, `GPU_WAIT=1` in the bench guest, queue-sync receipt 1/1): after the
  owner submits, the queue context waits for owner fence V, so the runtime's later Signal on
  that context follows the work.
- Recorded commands live in the list object (`AgxD3d12CommandList::command`, bundle,
  indirect states, job barriers). Reset reuses them.

## OPTIONS

A. Submit Execute work on the queue's own context. Rejected. Held submissions would complete out
   of order on the one owner timeline (fence 11 done while 10 is held), which breaks retire, Mesa
   hazard tracking and residency. CPU replay waits (window, sync writers) on a held submission
   deadlock rule 1. This needs per-queue owners or timelines, i.e. the C83 "move the owner per
   queue" rewrite.
B. GPU wait on the owner context. Rejected: one owner context serialises all queues, so rule 1's
   sequence deadlocks (A's producer sits behind B's wait in the owner FIFO).
C. **Deferred replay with an ingress fence (chosen, UMD only).** VidSch still decides when the
   wait is satisfied, on the queue's own context. The UMD replays the queue's work only after
   that point, in queue order, on the unchanged owner timeline.

## TRANSLATION (option C)

Per queue: two UMD-owned monitored fences, ingress `I_q` and egress `E_q`, created with
`pfnCreateSynchronizationObject2Cb` like the owner render fence. Per-queue sequence `s`.
Also a FIFO of deferred items and one worker thread per device (created on first deferral).

ExecuteCommandLists(q, lists):
1. `s = ++q.seq`. `SignalSynchronizationObjectFromGpu2(q.context, I_q, s)`. That packet sits
   behind any runtime Wait already queued on q.context, so `I_q >= s` means every earlier Wait
   on q is satisfied.
2. Fast path: if q's FIFO is empty, poll `I_q`'s CPU-visible value for at most
   `AGX_INGRESS_POLL_US` (designed 50 µs; measured on hardware and receipted). If `I_q >= s`,
   replay inline exactly as today (C83 outgoing edge unchanged).
3. Otherwise defer. Take a reference on each list's recording, append {q, s, recording refs} to
   q's FIFO, then queue on q.context `WaitForSynchronizationObjectFromGpu(E_q, s)`, so the runtime's
   later Signal/Present on q follows the deferred work. Return to the app without blocking.
4. Worker: waits with `WaitForSynchronizationObjectFromCpuCb` (event) on the oldest item's
   `I_q >= s` across all queues, plus a shutdown event. Then, under the owner lock, it replays the
   item exactly as inline replay does, submits on the owner context, and enqueues
   `SignalSynchronizationObjectFromGpu2(owner context, E_q, s)`. That is ordered after the owner
   work in owner-FIFO order. Items of one queue replay in FIFO order. Items of different queues
   replay in ingress-completion order.
5. While q has a non-empty FIFO, later Executes on q skip the fast path and append.
   This keeps queue order.

Recordings become refcounted (`AgxD3d12Recording`: commands + bundle + indirect states +
job barriers + replay-relevant list state). List Reset drops the list's reference and
allocates a fresh recording when the old one is shared. Destroy drops its reference. A list
executed twice while pending shares one recording. Inline replay takes no reference
(today's cost).

Other queue-ordered entry points get the same treatment: UpdateTileMappings, CopyTileMappings
and Present (the command-list Present DDIs that take the queue). With a non-empty FIFO they
are appended as items. Otherwise they use the fast-path check. Present stays a no-op item for
the worker if the UMD Present has no owner work.

## DEADLOCK AND TDR ANALYSIS

- Rule-1 sequence: B.Execute defers (I_B is behind F's wait) and returns. A.Execute's I_A
  passes, so A replays inline. A.Signal(F,1) releases B's queue context, I_B reaches s, and the
  worker replays B. No CPU or GPU cycle forms: the owner context never waits on an app fence, and
  the app thread never waits on an ingress fence beyond the bounded poll.
- Two queues waiting on each other's earlier values (A waits B's value 1, B waits A's value 1,
  each signalled before the other's Wait in API order): each Signal is on its own queue
  context after its own deferred or inline work. VidSch resolves the edges and the worker
  replays both FIFOs as their ingress fences pass. A genuine cycle (each waits on a value
  only the other's later work signals) is an application deadlock, as on any driver. It
  blocks those two queue contexts and their FIFOs only.
- Never-signalled fence: q.context is held in VidSch. The worker waits on an event, so it does
  not spin and no GPU packet is running, which means no TDR. The 2 s TDR path covers running
  owner packets only, and the owner context never carries an app-fence wait. Other queues and the
  owner keep running.
- Teardown: DestroyCommandQueue or device destroy sets the shutdown event, joins the worker
  (bounded), drops q's undelivered items and releases their recordings with a receipt
  `measure-d3d12-ingress-drop {queue, items}`. It never waits for I_q. E_q values never
  delivered leave q.context blocked; the runtime destroys that context, and VidSch
  discards its pending packets. Device removal: the owner reports DEVICE_HUNG as today, and the
  worker sees the fault flag and drops items.
- Lock order: worker takes the owner lock only around replay+submit, never while waiting.
  Execute holds the owner lock only on the inline path, as today. The FIFO has its own lock,
  never held across a wait.

## WHAT IS STILL UNKNOWN

- VidSch latency from SignalFromGpu2 on an idle queue context to the CPU-visible value. This
  sets the fast-path hit rate. A miss is only slower (the worker replays), never wrong.
  Receipt: `measure-d3d12-ingress {hit, poll_us, deferred}` per Execute.
- Whether the runtime places a Present on q.context after our E_q wait in all present models
  (flip and blt). Checked by the RED/GREEN Present variant.
- GM cost: two extra GPU-side sync packets per Execute (signal I_q, plus the existing C83
  wait). GM does about 2.4 Executes per frame (4654 / 4118 frames, EXP2985). Gate: GM within the usual
  bounds.

## Checkpoint (RED before the fix, GREEN after)

Probe step `QWAIT` (fresh device, own PASS/FAIL lines):
1. `cpu-late`: Wait(F,1) on Q; Execute 8 timestamped lists; sleep 50 ms; CPU Signal(F,1);
   await. PASS iff the earliest list's KMD submit QPC (measure-gpu-completion word 7) and the
   firmware start come after the Signal's QPC. RED today: lists finish before the Signal.
2. `other-queue`: Q waits F; Q2 Executes a 20 ms filler, then Q2.Signal(F,1). PASS iff
   Q's lists start after the filler ends.
3. `already`: F=1 already; Wait(F,1); Execute. PASS iff Execute returns in < 2 ms and lists
   complete without any Signal.
4. `cross`: A: Signal(FA,1), Wait(FB,1), Execute. B: Signal(FB,1), Wait(FA,1), Execute.
   Both finish within 1 s.
5. `teardown`: Wait(F, never), Execute, release the queue and device. PASS iff release
   returns within 2 s, no TDR, and the next fresh device works.
The output of 1-2 is also checked (UAV contents written by lists in order).

## REVISION 1 (same day): the ingress must not share the queue context FIFO with the egress

Measured on EXP2985 GM p1 (measure-d3d12-execute): CPU replay is 9.9 ms per Execute (median
9994 us, p90 12081 us), 11.2 ms per frame of a 19.78 ms frame. It only fits because replay of
Execute k+1 overlaps GPU work k. In the bench guest C83 is on (queue-sync 1/1), so every Execute k
leaves `wait(owner fence V_k)` on q.context. An ingress signal for Execute k+1 queued on the same
context passes only when V_k completes. The fast path would then miss on every GM Execute, and the
worker would replay k+1 only after GPU work k finished. That serialises roughly 11 ms of CPU replay
per frame against the GPU, which is unacceptable.

Revised placement (F): each queue gets a second context from `pfnCreateContextVirtualCb(hRTCommandQueue)`.
Ingress signals go there; the C83/C84 egress waits stay on the first context. This is correct only if
the runtime applies `ID3D12CommandQueue::Wait` to every kernel context the queue owns. The
headers and learn.microsoft.com do not state that (searched 2026-11-27), so it is a hypothesis.

Premise checkpoint (diagnostic, default off, one bench run): `APPLE_AGX_D3D12_INGRESS_PROBE=1`
creates the second context per queue. At each Execute it signals a UMD monitored fence on each of the
two contexts and receipts `measure-d3d12-ingress-probe {ctx, value, passed_after_us}` (poll up to 5 ms). Run
with QWAIT CPULATE/OTHERQ (RED). The premise holds iff, on the runtime-waited queue, the ctx2 signal does
not pass before the CPU Signal and passes within 1 ms after it, while unwaited queues pass within the poll.
If the premise fails, there is no UMD-only fix that keeps replay overlapped. The remaining option is a
queue-owned submission redesign (per-queue owner timeline, option A), which is a multi-week change.

## EXP2996-dx (2026-11-27): which waits hold GM's queue (DxgKrnl ETW, `tools/agx_dxg_wait_census.py`)

GM PERF on standing 2883, 55.8 fps, 8.59 s DxgKrnl trace. 827 kernel GPU wait packets (event 244):
- 413 on GM's queue context, fence signalled only by the owner context, all QUEUED_GPU at issue:
  our own C83 egress wait (`QueueWaitForOwner`). Unwait p50 38.7 ms is two frames of GPU queue.
- 413 on GM's queue context, fence signalled from the CPU by pid 0x540, all FUTURE at issue. One per
  Present, value +1 per frame. The same pid owns the VSyncWaiterChange events, so it is probably dwm
  (the name was not captured). This is the swapchain back-buffer release wait that DXGI/the runtime
  inserts, not an application `ID3D12CommandQueue::Wait`. Unwait p50 29 ms (17-43 ms).
- 1 wait in another process (DWM's own contexts).
GM issues no application queue Wait that reaches the kernel. The 91 % "pending wait" from EXP2994
is this present-release wait.

The idea of gating only waits that already-submitted owner work cannot satisfy does not exempt it: the
fence is CPU-signalled by another process, FUTURE on 413/413.

Early starts (owner work submitted after the wait issue that the GPU started before the release):
130/411 frames (32 %), 24-6046 us, p50 2.7 ms. Today the frame's first owner work can run while the
previous back buffer is still not released. Upper bound on the GPU time honoring the wait would cost:
sum of early time / trace = 4.2 % (869 us/frame mean). There is no overlap credit, so the real cost
is lower if the GPU had backlog.

Consequences for C84 design:
1. In GM the only external wait to honor is the present-release wait. Its protected resource is known
   (the back buffer the next frame writes). That allows a narrower design than holding all replay:
   hold only owner work that references the swapchain buffer, or at least measure correctness on it.
2. Holding the whole replay until release (design C) costs at most about 4 % GPU time in GM at today's
   queue depth. That is not 91 % stalls.
3. Unknown: whether any early start in the 130 frames actually wrote the unreleased buffer. ETW does
   not show resources; a UMD receipt (Execute touches back buffer N, present-release value) would.

## Review answers (architect's five questions on EXP2994, answered with EXP2996-dx)

1. "held 4267 of 4706" on GM's queue. The queue is not unwaited: every frame the runtime puts the swapchain
   back-buffer release wait on it (fence CPU-signalled by pid 0x540, FUTURE at issue 413/413, unwait p50 29 ms,
   17-43 ms), next to our own C83 egress wait (owner fence, QUEUED_GPU 413/413, unwait p50 38.7 ms). A held release wait
   holds the second context too (EXP2994 premise). So an Execute issued in that window has its ingress fence not pass
   within the 5 ms poll ("held"). The 2.5 % that pass at up to 4.6-5 ms are the Executes whose release arrived inside
   the poll window: the tail is the 5 ms poll bound, not a second mechanism. Limit: EXP2994 and EXP2996-dx are
   different runs, so this is per-frame structure, not an Execute-by-Execute join.
2. Design C. 91 % of Executes would defer (lag 1), not 2.5 %, so C fails the acceptance bar (new hot-path thread for
   most Executes). Rejected, as you ruled. The ETW now gives the honest cost of the semantics themselves. In 130/411
   frames (32 %) owner work submitted after the release wait started on the GPU before the release, early by
   p50 2.7 ms (max 6.0 ms). The upper bound on the GPU time that honoring the wait costs is 4.2 % (869 us/frame,
   no overlap credit). Which Executes: the frame's first owner submissions after the Present (the next frame's start).
3. Single non-blocking check instead of a poll. Yes: one read of the ingress fence's completed value, deferral only
   on "not passed", no poll. A false deferral costs one worker hand-off (replay later, GPU start delayed by the worker
   latency). Moot for C at 91 %; it is the form for a narrow gate (below).
4. Lifetime under deferred replay. What a recorded list references: the command stream in allocator memory, PSOs,
   root signatures, descriptor heaps (GPU handles resolved at replay), resources and heaps, query heaps, indirect
   argument/count buffers; root constants and the IA/OM state are copied at record. Which survive by API contract:
   the app may not Reset an allocator, release a resource or overwrite descriptors until its fence after the Execute
   completes, and C83 signals that fence only after owner completion. So a deferred replay is still before anything
   the app may legally reclaim, provided the egress wait stays behind the deferred work. A PSO or heap released
   early by a buggy app would need refcounting; the test would be a probe that releases or resets right after its own
   fence wait. Not built: no C84 code before your answer.
5. Present ordering and the depth-two window. A deferred list in the owner FIFO keeps later Executes behind it
   (in order), so the window holds nothing new until it replays. The Present's flip waits on the frame's owner fence
   (our present path), so ordering holds but the frame serialises behind the deferral, which is the cost in 2.
   Narrow design to evaluate instead of C: gate only the owner work of Executes that reference the swapchain buffer
   the release wait protects. The release fence value is runtime-internal, but the second-context ingress check tells
   the UMD when every runtime wait queued ahead has been satisfied. Missing measurement before designing it: a UMD
   receipt per Execute (touches back buffer N?, ingress passed at replay?) to see whether back-buffer Executes are
   at frame end (release usually already arrived) or at frame start (they would stall).

## REVISION 2 (architect review 2026-11-27): event-driven C2, narrow variant N, receipt run first
Architect ruling: 91 % of GM Executes are issued while a runtime wait is pending, and in 32 % of frames our owner work
starts on the GPU before the release (p50 2.7 ms early). That is the Windows contract being skipped. C reopens in an
event-driven form, C2. N stays as a fallback variant, not a replacement. No C2 code runs on the bench before the receipt
run (KIT-C84R) has priced C2 and N.

### WINDOWS CONTRACT
- `ID3D12CommandQueue::Wait(F, X)` orders every later `ExecuteCommandLists` on the queue behind `F >= X` (GPU-side
  wait). DXGI/the runtime insert the swapchain back-buffer release wait the same way: CPU-signalled by the compositor
  (pid 0x540 in EXP2996-dx), FUTURE at issue, one per Present.
- The runtime does not tell the UMD about the wait (no pfnWaitForFence call for core queues, EXP2991). It submits the wait
  to the kernel contexts it knows for the queue. EXP2994 PREMISE_HOLDS: a pending runtime Wait holds the queue's second
  context, created with `pfnCreateContextVirtualCb(hRTCommandQueue)`. Unwaited ingress signals passed in 0-1 us, so a
  single read right after the signal tells "no wait pending".
- `pfnWaitForSynchronizationObjectFromCpuCb` with `hAsyncEvent` returns at once and signals the event when the fence
  reaches the value (d3dumddi.h). This is the documented non-polling CPU wait.
- App-visible lifetime: the app may not reset an allocator, release a resource or rewrite descriptors before its own
  fence after the Execute completes. C83 signals that fence only after owner completion.

### AGX / ASAHI CONTRACT
- Our replay builds owner jobs on the owner context. The firmware only sees those jobs, never the runtime queue, so the
  ordering has to be enforced in the UMD before the owner submission. Asahi has no Windows counterpart: its syncobj waits
  are in the submit ioctl, in the same position. No KMD or firmware change.
- C83 egress: every Execute leaves `wait(owner fence V_k)` on the queue context, so the app's fence orders behind owner
  completion. It must stay behind deferred work (C2 keeps it in FIFO order).

### TRANSLATION (C2)
1. Execute k: `v = ++seq`, one `SignalSynchronizationObjectFromGpu` on the second context with `v`, then **one
   non-blocking read** of the CPU-visible completed value. No poll.
2. Passed and the owner FIFO empty: today's path, byte-identical (record → replay → submit → C83 egress signal).
3. Not passed, or the FIFO not empty: the Execute's lists go into the owner FIFO {lists, v, the egress value} behind a
   gate. Later Executes queue behind it in order, including their egress signals. The Execute call returns.
4. One persistent worker per device (not per Execute) waits on the head's event. The event is armed by the Execute thread
   with `pfnWaitForSynchronizationObjectFromCpuCb(hAsyncEvent)`. When it fires, the worker replays and submits the head
   under the owner lock with the same code as step 2. It then drains every following FIFO entry whose own ingress has
   passed, re-arming on the first that has not.
5. Egress: an entry's C83 egress wait is issued only after its own replay, so the app's fence never passes before
   deferred work. Answer 4's lifetime argument holds. Regression probe: an app thread that, right after its own fence
   wait, resets the allocator and releases the resources of a list that was deferred. GREEN = no use-after-free receipt
   and correct output; RED today is impossible because nothing is deferred.
6. State machine (offline RED/GREEN, a host-compiled header like the receipt ring), queue state
   IDLE → DEFERRING (FIFO non-empty) → DRAINING → IDLE, plus terminal REMOVED:
   - device removal: pending entries are dropped and receipted, their egress fences are signalled with the error path
     the runtime expects (device-removed HRESULT on the next Execute);
   - worker shutdown with entries pending (queue or device destroy): entries are dropped with a receipt, fail-closed,
     never replayed after destroy;
   - a wait-arm failure: the entry replays at once with a receipt (deliberate, recorded contract violation) rather than
     hanging.
   GREEN requires every transition tested, including an event that never fires (TDR path: the worker exits on stop).
7. No added latency when no wait is pending: the hot path adds one signal and one read (EXP2994 unwaited pass 0-1 us).
   Measured on the CS path and the QWAIT probe in the C2 run.

### NARROW VARIANT N (fallback, the owner chooses)
Same machinery, but the gate holds only Executes whose lists write a swapchain buffer (RTV / clear / copy / resolve
destination is a presentation resource), plus everything queued behind them. It does not make QWAIT CPULATE / OTHERQ pass
(they gate ordinary resources), so it is not conformance. It protects the back buffer the release wait guards and costs
only what the swapchain Executes wait.

### ACCEPTANCE (architect)
QWAIT CPULATE and OTHERQ PASS; suite unchanged; no added latency without a pending wait (CS path and probe); GM FULL cost
reported against the 4.2 % bound. If FULL costs > 1 %, the full-vs-narrow choice goes to the owner with the numbers.

### WHAT IS STILL UNKNOWN
- Whether dxgkrnl queues the swapchain release wait on our second context in every presentation mode. The receipt run
  covers GM windowed 1280x720 (DXGI flip model through DWM, the bench's GM configuration), the GM FULL run (the same
  window mode at the benchmark's FULL length) and the QWAIT probe (an application Wait, not a swapchain).
  Not covered: true exclusive fullscreen / independent flip, DWM-off paths, and multi-adapter.
- Whether swapchain-writing Executes sit at frame end (release already arrived: N cheap) or at frame start (they wait).
  The receipt's position field answers this.
- The GPU backlog credit. The receipt's C2/N price is an upper bound: today's GPU start of each Execute's first job is
  compared with submit + wait. The FULL run of C2 itself gives the real number.

### Receipt run (diagnostic package, point 5), mode APPLE_AGX_D3D12_INGRESS_PROBE=2
Per Execute measure-d3d12-ingress-exec {Execute number, ingress value, pending at issue (single read), writes a
swapchain buffer, position since the queue's Present, issue qpc, us from issue to pass}. The pass time comes from the
same OS wait C2 uses (hAsyncEvent + one persistent worker per queue), so the run also tests the C2 mechanism.
tools/agx_ingress_exec.py → INGRESS_EXEC / _WAIT / _SWAPCHAIN / _POSITION, C2_PRICE / N_PRICE, ETW_CHECK.

## RULING after EXP3027 (architect, 2026-11-27): N dropped, C2 prototype
- **Variant N is dropped.** In EXP3027 every pending Execute writes a swapchain buffer (swap1_pending1 = 4320 = all pending, swap0_pending1 = 0), so N would gate exactly the same Executes as C2.
- **Corrected price** (tool fix 6a8ead46e, 4d8f786e8; the earlier tool mixed three clocks):
  - C2_PRICE: 4.33 ms per frame, share 0.22 of a 19.7 ms traced frame. This is an upper bound.
  - C2_IDLE: 3.8 ms per frame, a static estimate. GPU backlog at issue p50 30.3 ms vs wait p50 33.4 ms; the GPU would run dry in 58 % of the waits.
  - Only a run decides. The C2 prototype is built OFF by default on the standing lineage, with the verdict on the FULL change in frames per second.

## Present-release timeline (offline, EXP2996-dx DxgKrnl ETW; event ids from the 26100 manifest)
| what | event | finding |
|---|---|---|
| release signal | 551 by pid 0x540 | always at a VSync: 411/411 within 0.065 ms after VSyncDPC (id 17), p50 0.016 ms |
| release cadence | 551 | one value per composed frame; 75 % of consecutive releases exactly one refresh apart (16.72 ms) |
| GM wait target | 244 FUTURE on GM's queue | the value two releases ahead of the last released (401/411; 10 one ahead) |
| wait length | 244 → 551 | crosses 2 VSyncs (292) or 3 (119); p50 29.1 ms |
| wait issue | 244 | 5.3 ms (p50) after the preceding present token submission (PresentHistory 172, pid 4) |
| compositor pick-up | 172 pid 4 → 172 pid 0 | each present token is consumed at the first VSync after its submission (p50 11.1 ms = alignment to the next refresh); the release of the previous buffer follows 16 us later |
| our GPU today | owner context DMA packets | idle 0.9 % of the trace: saturated, kept busy by the early starts |

**Reading (labels: R from the trace, I inference).**
- (R) The release is VSync-locked and our present token is picked up at the next VSync. The compositor's pick-up of our present is therefore not the long interval: it is bounded by refresh alignment.
- (R) What makes the wait about two refresh periods long: GM issues the next frame's first Execute two presents ahead of the compositor. The buffer it needs is released only after the compositor has consumed two more frames.
- (I) Under the contract, that frame's GPU work cannot start before the release VSync, so the GPU idles from finishing the preceding frame to the next VSync. That is the refresh-phase quantization, 0 to 16.7 ms, mitigated only by the GPU depth left at that moment.
- (I) A conformant driver pays the same in this configuration: windowed flip model, GPU-bound below the refresh rate, two releases ahead. The release is "normally already satisfied" only when the frame rate exceeds the refresh rate or the swapchain gives one more buffer of slack.
- (U) The 29 % of waits that cross three VSyncs are missed refreshes. Whether GM's own 55.8 fps explains them or our present-to-flip latency adds to them needs the per-frame join below.
- **Measurement that would settle U.** Join the UMD present and GPU-completion receipts with this ETW through the sync anchor (dxg-sync-anchor.txt). Per frame, take GPU completion of frame K, then the token submission, then the VSync consumption. If completion is followed by consumption at the next VSync in nearly all frames, the cost is the contract plus the refresh, not our present timing.

## For the owner, and the C2 kit's recording list (architect, 2026-11-27)
**Comparison with macOS.** macOS GravityMark is itself display-paced by its drawable pool. The like-for-like comparison is therefore a conformant Windows run against macOS. If C2 costs frames, today's 8770 FULL is not that number, because it is measured while skipping the present-release wait.

**Per GM arm, the C2 kit records:**
- output refresh rate;
- swapchain buffer count, swap effect, sync interval and present flags as GM passes them (tearing allowed or not);
- presentation mode per frame (composed flip or independent flip), from receipts or DxgKrnl ETW;
- median present interval and its spread;
- frames whose wait crosses 2 VSyncs vs 3.

**Extra arm pair, only if constructible without new code paths.** Run the same GM in a mode whose release is not VSync-paced: borderless fullscreen / independent flip, or tearing allowed if GM offers it. If C2 costs nothing there, the configuration model is confirmed. If our driver does not support that mode today, that is stated in the kit and becomes its own plan row.

**Per-frame join for the 29 % of waits that cross three VSyncs.** Done after the C2 run, unless the C2 result is ambiguous without it.
