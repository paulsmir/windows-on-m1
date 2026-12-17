# C2P (EXP3037): present reconciliation, off vs on

Offline, from the UMD receipts of the two traced PERF arms (gm3037poff, gm3037pon; receipts of gpu/c84-c2 2b8853a91).
- QPC is 24 MHz.
- Window: 20-80 s after each arm's first present (GM steady scene); full-run counts in brackets.

## Counts per second

| | off | on |
|---|---|---|
| GM fps_frames (GM's own count) | 55.693 | 54.827 |
| ExecuteCommandLists / s (measure-d3d12-execute) | **55.7** | **54.9** |
| Present DDIs / s (measure-d3d12-present, every UMD Present call) | **47.7** [4209] | **29.7** [2633] |
| Executes per present | 1.17 | 1.85 |
| umd-submit / s (GPU batches) | 445.7 | 438.8 |
| present interval median / p10 / p90 ms | 19.44 / 18.23 / 25.54 | 35.68 / 21.23 / 43.25 |
| spread p90 − p10 ms | 7.3 | 22.0 |

## a. Where the frames go

- **One Execute per GM frame in both arms.** Executes/s equals GM's fps to 0.1 %. Frames are rendered at the same rate in both arms; GPU batches/s differ by 1.5 %.
- **Every Present DDI the UMD receives is counted and submitted.**
  - measure-d3d12-present is written on every Present call, whatever the path.
  - The present-path receipt pairs with it 1:1: c2_path {0: 1886 immediate, 2: 747 deferred} = 2633 = all presents. kinds {2: 747} in C2P_DEFER are those deferred presents.
  - C2P_FINAL [seq 7338, immediate 3860, deferred 3478, replayed 3478, dropped 0, refused 0, batches 2466, depth_max 5, state 4]. Nothing deferred was coalesced, superseded or dropped inside the UMD.
  - There are no presents outside the two counts.
- **The loss is above the UMD.** Frames for which the runtime never called Present on the UMD:
  - off: 55.7 − 47.7 = 8.0 / s (14 %);
  - on: 54.9 − 29.7 = 25.2 / s (46 %).
- **Most likely mechanism (hypothesis, not yet read):** DXGI returns DXGI_ERROR_WAS_STILL_DRAWING to an app Present with DXGI_PRESENT_DO_NOT_WAIT (or an app that skips Present while its frame-latency object is not signalled) when no back buffer is free. The app counts the frame and renders the next one.
  - The UMD never sees DO_NOT_WAIT (WDK: not in D3D12DDIARG_PRESENT_0001).
  - Whether GM uses DO_NOT_WAIT or a waitable object is not visible here. The DXGI ETW provider reads it (Present_Start flags, Present_Stop result).
  - Effect: frames are rendered and never presented. Not "presents coalesced in our queue" (dropped 0), but "presents refused before they reach us".

## b. Contract or defect

**Configuration:**
- Present Flags 0x31 = Blt | AllowTearing | AllowFlexibleRefresh (dxgiddi.h DXGI_DDI_PRESENT_FLAGS).
- FlipInterval 0 = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE.
- So the app presents with sync interval 0 and tearing allowed, windowed, and the runtime presents it as a Blt into the composed surface.
- The back-buffer slots seen: 3; present-config live_max 3.
- The swap effect is not visible to the UMD. Flip-discard is likely for a D3D12 app; the ETW DXGI SwapChain events give it.

**What C2 changes:**
- C2 holds each Execute whose ingress wait (the runtime's back-buffer release wait) is unsignalled.
- 3478 deferrals over about 208 s, i.e. about 0.7 per Execute. Reasons {1: 2026, 2: 1452}.
- Deferred → replay: p50 16.7 ms, p90 34.1 ms. In refresh periods: {1: 1739, 2: 1337, 3+: 402}.
- While a frame's Execute waits, its back buffer is not done, so the runtime has no free buffer at the next Present and refuses it. Presents fall to the rate at which buffers come back.
- The off arm ignores the wait. It renders into a buffer the runtime has not released (the C84 defect), which is why it can present more often.

**Which of the two it is depends on two facts the receipts cannot give:**
1. *When the ingress fence is signalled.* EXP2996-dx showed the present-release wait VSync-locked. If that signal comes from dxgkrnl / DWM composition of the Blt present, the wait is the contract's own behaviour: a conformant driver's queue would also hold that GPU work. If the cadence comes from how OUR KMD completes the Blt present (released at composition instead of when the GPU copy retires), the VSync lock is ours and is a defect.
2. *How late our replay is after the signal.* C2 wakes on the fence event. The deferred time is (wait duration) + (wake + replay latency). replay_us p50 2.5 ms is only the replay itself. If wake latency is near 0, the 1-2 periods are the wait itself.

**Our side, unchanged by C2:** the off arm already loses 14 % of frames before Present (19.4 ms median interval vs 17.96 ms per GM frame). GM's present rate was below its frame rate before C2 (the "present-row fps about 10 % low" note).

## c. What the user sees

Upper bound on displayed frames per second = presents per second (DWM shows at most one new frame per present, at most 60 / s):

| | off | on |
|---|---|---|
| displayed fps (upper bound) | ~47.7 | ~29.7 |
| present interval spread p90 − p10 | 7.3 ms | 22.0 ms |
| interval median | 19.4 ms (about 1.2 refreshes) | 35.7 ms (about 2 refreshes) |

- The picture on screen changes from about 48 to about 30 new frames per second, with three times the frame-time spread.
- The GM score (frames rendered) hides this. The score cost (0.82 %) is not the user-visible cost.

## d. The off arm's 19.8 ms

Same mechanism at a lower rate: 55.7 frames / s rendered, 47.7 presents / s reach the UMD, so 14 % of frames are refused or skipped before Present. The median interval is 19.4 ms in the window (19.8 ms over the whole run, loading included).

## Proposed acceptance margin (before any promotion)

C2 may become the default only if, in an ETW-instrumented pair:
- displayed fps (DWM-consumed presents / s) on ≥ off × 0.98. The 2 % is the same floor the GM perf gate uses.
- displayed-frame interval spread p90 − p10 on ≤ off + max(2 ms, 2 × |off1 − off2|). 2 ms is an eighth of a refresh period; the run-to-run term needs two off arms.

Otherwise the difference must be shown to be the contract's behaviour: the ingress fence signal comes from dxgkrnl / DWM at composition, and our replay follows it within 1 ms.

## ETW pair to queue (what it must record)

**Arms:** off1, on1, off2, on2. Traced HD PERF, same scene and window, Defender rule.

**Providers** (elevated SSH, by GUID, as in EXP2996-dx):
- *Microsoft-Windows-DXGI* {CA11C036-0102-4A2D-A6AD-F03CFED5D3C9}: Present_Start / Present_Stop (flags incl. DO_NOT_WAIT 0x8, SyncInterval, result incl. 0x887A000A WAS_STILL_DRAWING), SwapChain create (swap effect, buffer count, flags, max frame latency).
- *Microsoft-Windows-DxgKrnl* {802EC45A-1E99-4B83-9920-87C98277BA9D}, keywords Base | Present | the sync-object keyword:
  - Present / Blit / Flip, PresentHistory / PresentHistoryDetailed (token, model, completion);
  - VSyncDPC;
  - Signal / Wait monitored-fence events for the queue's ingress fence;
  - DmaPacket / QueuePacket start and complete.
- *Microsoft-Windows-Dwm-Core* {9E9BBA3C-2E38-40CB-99F4-9E8281425164}: composition frames, and which present token each frame consumed.
- *The UMD receipts* as now (execute, present, present-path, c2-defer, c2-replay with qpc), plus the ingress-exec waits in the off arms.

**Per-frame join:** Execute qpc → DXGI Present_Start/Stop (result) → UMD Present DDI → DxgKrnl present token → PresentHistory completion → the DWM frame that showed it (displayed) or superseded it (dropped).

**For C2 deferrals:** defer qpc → DxgKrnl signal of that wait's fence → c2-replay qpc. That gives the wake latency, and whether the fence signal is driven by composition / VSync and by whom.

**Outputs:**
- per arm: frames rendered / s; DXGI presents called / s; WAS_STILL_DRAWING / s; Present DDIs / s; displayed / s; superseded / s;
- displayed-interval median / p10 / p90;
- C2 wake latency p50 / p90;
- the signalling source of the ingress fence.

## Kit defect found in EXP3037

c84r-steps.sh:200 passes the whole GM_SCORE string ("M:  2:56.573: Score: 8795") to c2p_verdict.py, which takes split()[0] = "M:", so the kit's verdict would print INVALID. Offline with the numeric scores the tool prints DEFAULT_NEXT_STANDING cost 0.0082. Fix: extract the number after "Score:" in the steps, and make c2p_verdict.py accept the real line form. The revised kit's self-test feeds that exact string to every verdict tool. This goes in the ETW-pair kit.

## Presentation path: what our stack can do (source read 2026-11-28, read-only; d1a tree = 3015 + D1a)

**KMD driver caps** (render-admission/src/lifecycle.c:1337-1371):
- Set: MaxQueuedFlipOnVSync 1, FlipCaps.FlipOnVSyncMmIo, FlipCaps.FlipIndependent, SupportDirectFlip.
- Not set: FlipImmediateMmIo, FlipOnVSyncWithNoWait, FlipImmediateOnHSync, DdiPresentForIFlip.
- MPO caps only while the m1n1 scanout broker negotiates two planes (Wom1MpoTwoPlanes, default on): SupportMultiPlaneOverlay, MaxOverlayPlanes 2, SupportMultiPlaneOverlayImmediateFlip FALSE, MaxQueuedMultiPlaneOverlayFlipVSync 1.

**UMD side:**
- The D3D11 UMD is DWM's device. Its CheckDirectFlipSupport always answers FALSE (mesa/d3d11/agx_wddm2_ddi.cpp:679-684), so DWM never DirectFlips an app buffer and independent flip is unreachable.
- agx_dxgi_mpo.h holds the D3D11 UMD's MPO answers: 2 planes, one RGB group, sRGB SDR.

**Flip execution:**
- The scanout queue ignores Flags.FlipImmediate. scanout_windows.c AdmissionScanoutQueuePresent never reads it; mpo_windows.c:1005/1090 copy it, but nothing honours it.
- Every flip is a broker PRESENT that latches at the next DCP swap_complete.

**Why GM is Blt:**
- Flags and OptimizeForComposition are runtime inputs (d3d12umddi.h:1643; dxgiddi.h:853 "DWM is involved in composition").
- A windowed flip-model chain reaches the UMD as Blt into composition unless DWM promotes the buffer. For a 1280x720 window the only promotion is the overlay plane (Check3 acceptance).
- Hypothesis: the ~5 % of presents with OptimizeForComposition = 0 are stretches on or near plane promotion. The ETW model per present and the KMD MPO receipts of the same arm settle it.
- CORRECTION 2026-12-02: the "~5 % ... OptimizeForComposition = 0" figure has no data source: the field is not logged (agx_d3d12_ddi.cpp:4582-4590). Withdrawn. The plane is held on the 2883 line (EXP2996: 413 IndependentFlip events for 413 GM presents) and on 3022 (EXP3042: 91-93 % two-plane Set3 commits); see P1-OVERLAY-PLANE-PROMOTION.md, Review.
- EXP2363/2365/2366 had GM on plane 2: FULL about +4 %, PERF about +6 % (GPU_CURRENT_STATE).

**DCP** (Asahi dcp.c / iomfb.c, m1n1 dcp_iomfb_present.c):
- Swaps complete on swap_complete only. Asahi has no async page flip.
- 4 swap surface slots in the ABI; J313 has 2 usable layers.
- An is_tearing_allowed surface byte exists, but neither Asahi nor m1n1 sets it. Whether DCP latches mid-scan with it is unknown: it needs macOS kext RE and a falsifiable m1n1 checkpoint.
- Measured: a swap submitted ≥ 4.1 ms before vblank latches at that vblank.

**Consequence:**
- Even a promoted window would be a VSync-paced plane flip, not a tear.
- The realistic lever is to keep GM reliably on the overlay plane. Release is then paced by our latch, still VSync, but without DWM's frame or the composition copy.
- Tearing flips would need:
  - the immediate-flip caps;
  - honouring FlipImmediate in the scanout / MPO paths, with more than one outstanding flip;
  - a broker op without the one-outstanding rule;
  - a proven DCP primitive. None of these exists today.
