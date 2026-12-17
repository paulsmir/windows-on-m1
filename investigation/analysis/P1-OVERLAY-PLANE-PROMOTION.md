# P1 (B24): overlay-plane promotion of a windowed game (GravityMark 1280x720, D3D12, flip model)

Offline design note, 2026-12-02. No code change, no build, no hardware. Labels: **R** = read in source or header
(file:line), **M** = measured in a named experiment's receipts or ETW, **H** = hypothesis.
Paths: `wdk/` = `.local/reference/wdk26100/`, `ra/` = `drivers/apple-agx/render-admission/`,
`ev<N>/` = `.local/experiments/<EXP dir>/evidence/EXP<N>/`, `gdr/` = `.local/night-20261110/guest-dxgkrnl-read/`.
Dwm-Core counts below come from `ev<N>/etw/dwm.xml[.gz]` (the 60 s GM trace arm). Wom1MpoReceipt v2 snapshots come
from `ev<N>/kmd-receipts-*.txt` (words: Check3 7..12, reasons 13..44, Set3Calls 45, TwoPlaneCommits 46,
RemovalCommits 47, V2Presents 48, Busy 55). No Apple binary was read.

Short answer: in EXP2363/2365/2366 our driver never refused windowed GM. The "sometimes" is a start-up phase on
DWM's side. DWM drops the plane 0.34-0.40 s after the window appears, while GM is still loading and presents
rarely. It offers the plane again about 3.2 s after GM's steady present stream starts. From then on, about 95 % of
Set3 commits carry two planes. Reasons 17 and 3 in those boots came from full-screen CS, not from GM.

## WINDOWS CONTRACT

DDI shapes (R):
- `DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3` (wdk/d3dkmddi.h:6795-6803) carries PlaneCount, ppPlanes
  (`..._PLANE_WITH_SOURCE2`: hAllocation, VidPnSourceId, LayerIndex, ATTRIBUTES3, :6781-6787) and the
  post-composition array. It returns Supported plus `ReturnInfo` {FailingPlane:4, TryAgain:1} (:405-417).
- `DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3` (:6326-6344) has Flags (VerticalFlip/HorizontalFlip/StaticCheck,
  :295-312), Src/Dst/ClipRect, Rotation, Blend, ColorSpaceType and StretchQuality.
- Set3 (`DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3`, :6542-6557) takes per-plane
  `DXGK_MULTIPLANE_OVERLAY_PLANE3` (LayerIndex, PresentId, InputFlags.Enabled/FlipImmediate..., :6284-6305,
  :6497-6511).
- DRIVERCAPS: SupportMultiPlaneOverlay / MaxOverlayPlanes / MaxQueuedMultiPlaneOverlayFlipVSync (:2442-2460).
- D3D12 present input `D3D12DDIARG_PRESENT_0001.OptimizeForComposition` (wdk/d3d12umddi.h:1643). The same flag on
  the DXGI callback is `bOptimizeForComposition`, "DWM is involved in composition" (wdk/dxgiddi.h:853).

Who decides what:
- **DWM (dwmcore). Decides; no public contract.**
  - Per application present it evaluates a candidate (Dwm-Core 216/289/291). For GM: IsOverlayCompatible 1,
    IsOverlayRequired 0, fNoOverlappingContent 1, src 0,0,1280,720, dst = clip = 640,457-1920,1177, RGBA8 0x1C,
    Blend 0 (M, EXP2363 dwm.xml, 193 identical 216 rows).
  - It enters a plane-assignment stage that issues the hardware check: 218 (fHardwareCheck 1, NumPlanes 2),
    219 per plane, 220 fSupported.
  - It logs 290 RejectReason for each candidate frame it composes instead.
  - When it re-checks, and why it demotes, is DWM policy. The Dwm-Core manifest has no value map, so
    RejectReason 5 is undecoded (GPU_CURRENT_STATE.md:6133) (R/M).
- **dxgkrnl. Pre-checks, then the miniport.** Guest binary reading, gdr/REPORT-check3.md §2 and
  REPORT-check3-resource.md §1 (R of a reading; INFERENCE where those reports say so).
  - The miniport is called only while DRIVERCAPS.SupportMultiPlaneOverlay is set (also ra/src/mpo_windows.c:5-11).
  - dxgkrnl answers "unsupported" itself, without the miniport, when:
    - an active source has no mode info;
    - a post-composition entry has rotation, flags or rects outside the mode;
    - a plane handle does not resolve to a resource of the calling device's process;
    - the resource's first allocation is not on the calling device;
    - no allocation carries a kernel kind bit in mask 0x200b, i.e. primary, or CreateShared + SwapChainBackBuffer
      on a DirectFlip adapter;
    - SrcRect lies outside the allocation, or ClipRect outside the mode.
  - BP-1 met the allocation-kind rule with Flags.Primary (EXP2363 ACTUAL, EXPERIMENTS.md:78275-78276) (M).
- **Our miniport. Answers the configuration.** See below. TryAgain is never set: `AdmissionMpoCheckAnswer`
  writes only FailingPlane (ra/src/mpo_windows.c:531-541) (R).
- **Post-composition path.**
  - dxgkrnl validates entries first (above).
  - We accept only identity entries; anything else is reason 1 (ra/src/mpo_windows.c:505-526, :608-613) (R).
  - DWM sent no post-composition entries for these checks (gdr/REPORT-check3.md §2) (M).
- **After promotion.**
  - GM's presents become dxgkrnl-issued Set3 flips of layer 1. The D3D12 UMD only returns the source allocation
    (`Present`, drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp:4555-4592) and takes no MPO decision (R).
  - DWM's own updates are two-plane presents through the D3D11 UMD. DWM ends the plane with a disabled
    LayerIndex 1 entry (DP-1, EXP2366 ACTUAL, EXPERIMENTS.md:78326) (M).

## AGX/ASAHI CONTRACT (what our two-plane path is today)

**UMD (DWM's D3D11 device):**
- Two planes and one RGB group with sRGB only, from the kernel feature bit
  (drivers/apple-agx/mesa/d3d11/agx_dxgi_mpo.h:74-123) (R).
- PresentMultiplaneOverlay(1) plane-list rule (agx_dxgi_mpo.h:133-166), with these reasons:
  - 1 no plane array (:136-137);
  - 2 count is 0 or more than 2 (:138-139);
  - 6 LayerIndex >= 2 or listed twice (:152-156);
  - 4 an enabled plane without a resource of this device (:160-161);
  - 5 SubResourceIndex != 0 (:162-163);
  - 3 no plane enabled (:165). Before DP-1, reason 3 meant any disabled plane; that caused the EXP2363 blink.
- CheckDirectFlipSupport always answers FALSE (mesa/d3d11/agx_wddm2_ddi.cpp:679-685), so a window smaller than the
  panel can only be promoted through MPO (R).

**KMD caps:** MaxPlanes 2 only while two-layer scan-out is effective; StretchRGB 2.0/0.5 with broker bit 8
(ra/src/mpo_windows.c:446-498; mpo_contract.c:441-462) (R).

**KMD Check3** (`AdmissionDdiCheckMultiPlaneOverlaySupport3`, ra/src/mpo_windows.c:561-640) (R):
- Refusals before the rule table:
  - reason 2: PlaneCount 0 or more than 2 (:582-588);
  - reason 1: NULL ppPlanes (:589-594); a NULL plane or VidPnSourceId != 0 (:595-603); non-identity
    post-composition (:608-613).
- Every Check3 plane is evaluated as Enabled (:604-606), so reason 4 cannot occur at Check3.
- One plane goes to `AdmissionMpoEvaluateOne` (:622-623); two planes go to `AdmissionMpoEvaluate`.

**Two-plane rules**, first violated wins (ra/src/mpo_contract.c, reasons in ra/include/mpo_contract.h:80-175) (R):
- Whole configuration:
  - 2 plane count, 1 argument (:267-272);
  - 24 committed mode is not 2560x1600 (:284-288).
- Each plane (`MpoCheckPairPlane`, :167-192):
  - 3 LayerIndex > 1 or both planes share one LayerIndex;
  - 4 disabled;
  - 5 format not BGRA8/RGBA8;
  - 6 colour space not SDR sRGB;
  - 7 top (L0) blend != 1;
  - 8 top not exactly the panel in both Src and Dst;
  - 9 bottom (L1) blend != 0.
- Each layer (`MpoCheckLayer`, :53-127):
  - 10 scaled without the broker cap (:62-63);
  - 11 Dst outside the panel (:64-66);
  - 12 Dst < 32 px on an axis (:67-69);
  - 13 Src outside the surface (:70-72);
  - 32 scale beyond 2x (:73-77);
  - 33/34 StretchQuality or filter, Check3 path only (:82-93);
  - 14 stride 0 or not a multiple of 64 (:96-98);
  - 15 rotation (:99-100);
  - 16 Flags bit 0/1 (:101-102);
  - **17 ClipRect does not contain DstRect, application (L1) plane only** since CUR-1 v2 (:103-106);
  - 18 not in the scanout pool (:108-112);
  - 19 pool offset not 64 KiB aligned (:113-115);
  - 20 bytes != stride x height (:116-118);
  - 21 surface larger than 2560x1600 (:119-122);
  - 25 stride < width x 4 (:123-125).
- Clipped top plane (`MpoTopClip`, :135-164): 38 when the visible part is empty, or <= 64x64 without the scratch
  surface, or smaller than 40x39.
- Pair rules (:197-207): 22 same surface, 23 pool byte ranges overlap.

**One plane** (R):
- Not effective: LayerIndex != 0 is **reason 3** (:274-279).
- Effective, LayerIndex 1 alone (FS-1, :384-412): 5, 6, 37 blended, 36 Dst not the panel, then the layer rules
  including 17.
- Full-panel L0 primary: 26-31 (:322-341).
- Any other L0 plane: 5, 6, 35 blend > 1, then the layer rules (:413-438).

**Realisation** (R):
- Slots: L1 goes to DCP slot 0 (bottom), L0 to slot 1 (top), premultiplied (mpo_contract.c:301-312).
- The m1n1 V3 broker layer record has only src origin/size and dst origin/size, and no clip
  (.local/m1n1-wt-s2-broker-v3 src/hv_agx_scanout_broker.h:132-135).
- Broker limits: dst >= 32x32 (h:60, c:149-150); scale within 2x (c:107); a V2 present is refused while slot 1 is
  latched (h:197, c:254).
- Set3 holds one pending flip per layer until the DCP swap_complete latch. A second flip on the same layer gets
  STATUS_DEVICE_BUSY, which dxgkrnl re-offers after the latch (ra/src/mpo_windows.c:1090-1146; CORRECTION in
  GPU_CURRENT_STATE.md, EXP2375).
- Flips are VSync-paced; tearing has no primitive (C2P-PRESENT-RECONCILIATION.md, "Presentation path").

**GM's window form against this table** (M):
- DWM's 219 rows: plane A has hResource 0, full panel, Blend 1, clip = panel. Plane B is GM, 1280x720, dst = clip,
  Blend 0, RGBA8, sRGB.
- The form passes every rule: 220 fSupported = 1 at all 4 checks in each of EXP2363/2365/2366.
- KMD Check3 for GM: 12/12 supported (EXP2363, EXP2365) and 1/1 (EXP2366). No reason was counted until CS ran.
- EXP2369/EXP2373: the 1682x840 window was also supported (EXPERIMENTS.md:78448).

**Where 17 and 3 came from** (M): not GM.
- Reason 17 (EXP2365 x24, EXP2366 x9) is full-screen CS. DWM's top plane carried a pointer-sized or 1x1 clip
  (ev2366/check3-fullscreen-note.md §0). The current code sends that case to the CUR-1 v2 TopClip path, reason 38,
  instead (mpo_contract.c:103-106, :135-164) (R).
- Reason 3 (EXP2365 x1, at CS warm-up, one plane) is the LayerIndex 1 lone plane. FS-1 now evaluates it
  (mpo_contract.c:384) (R).

## TRANSLATION

### What the receipts show (all M, T0 = DWM's first 218 for the GM window)

**1. Start-up demotion and re-promotion.**
- At T0 DWM checks (supported) and makes exactly 3 two-plane presents (223 cPlanes 2 x3).
- At T0+0.40 / 0.38 / 0.34 s (EXP2363 / 2365 / 2366) it falls back: from then on every GM frame gets
  290 RejectReason 5 plus a one-plane present (223 cPlanes 1).
- There is no re-check until T0+21.27 / 19.23 / 18.19 s. That check is supported and promotes again
  (223 cPlanes 2 x5).
- Count totals in the window:

  | | EXP2363 | EXP2365 | EXP2366 |
  |---|---|---|---|
  | 290 RejectReason 5 (every one after a supported check) | 144 | 145 | 148 |
  | 223 presents with cPlanes 2, of all 223 | 9 of 313 | 9 of 366 | 9 of 399 |

**2. The trigger is GM's present cadence, not a driver answer.**
- GM candidate frames per second (291) between T0 and the re-check are sparse: 1-8 per second with gaps of several
  seconds while GM loads. GM is "Ready in 16.0 s" (ev2363/gm2363t-out.txt).
- The steady stream then starts: EXP2363 14 / 41 / 58 per second from T0+18; EXP2366 16 / 43 / 60 from T0+15.
- DWM's re-check comes 3.2-3.3 s after that start. After promotion the 291 rows stop (independent flip).

**3. The KMD agrees.**
- From gm-early to post-etw (about T0+1 to T0+30 s) TwoPlaneCommits stay flat (18 -> 18, 19 -> 19, 14 -> 14).
  V2 one-plane presents grow by 265 / 318 / 339 over the same span: GM is composed.
- By gm60: TwoPlaneCommits 633 (EXP2363) and 1421 (EXP2366).
- EXP2365's gm60 reading of 19 is a stale snapshot: V2 is flat too, and the ledger records the publish cadence
  defect (EXPERIMENTS.md:78308).

**4. Busy does not separate the two cases.**
- At the failed promotion (gm-early) Busy is 5 / 3 / 3 against 18 / 19 / 14 two-plane commits.
- At the successful re-promotion in EXP2363 Busy rose by 4 (5 -> 9) while two-plane commits rose by 615.
- Busy is present in both cases, so it is not the cause of the demotion.

**5. Steady state.** The FULL arms ran GM for about 249 s each:

| | f0a | f0b |
|---|---|---|
| EXP2363 | 95.1 % | 94.4 % |
| EXP2365 | 94.8 % | 95.2 % |
| EXP2366 | 95.0 % | 95.3 % |

(TwoPlaneCommits / Set3Calls per arm.)
- V2 one-plane presents per arm: 332-403. That matches one start-up phase per arm: loading frames plus about 3 s of
  benchmark, roughly 170 composed benchmark frames, about 2 % of them.
- V2 runs at about 1.4 per second during the arms. That is below the idle-desktop rate before GM, 83 in 31 s,
  because DWM's own updates are two-plane while GM holds the plane.

**6. EXP2369's "+17 two-plane against +384 single-plane in ~30 s"** (GPU_CURRENT_STATE.md:6042-6044) has the shape
of this same start-up phase. No Dwm-Core trace exists for that arm, so this is H.

### Decision

Every refusal reason is read above, and none fired for the windowed GM form. A Check3 or Set3 rule change would
therefore change nothing GM meets: no rule is justified (R+M). The demotion that makes promotion "sometimes" is
DWM's policy reacting to the app's present cadence (H, supported by item 2 in two boots). A driver should not
work around it, and dxgkrnl offers no DDI for it: TryAgain belongs to an unsupported answer, and ours is
supported.

The one open question that could still make the plane unreliable is in the current line, not in
EXP2363-2366. C2P-PRESENT-RECONCILIATION.md (EXP3037) reports "~5 % of presents with OptimizeForComposition = 0",
which reads as GM composed about 95 % of the time. The source of that count is not in this tree: the
`measure-d3d12-present` receipt (agx_d3d12_ddi.cpp:4582-4590) has no such field (R). The 5 % equals the one-plane
share of EXP2363-2366 above, so the count may have been read with the flag's meaning inverted (H).

**Smallest change: receipt-only, UMD, no behaviour.**
- Append `arg->OptimizeForComposition` as a 10th word of `measure-d3d12-present` (agx_d3d12_ddi.cpp:4582-4589).
  Append it; do not reorder, because existing parsers index words 0-8.
- No KMD or broker change. The v9 Wom1MpoReceipt already publishes from Set3 (NP-1/NP-2, ra/src/receipts.c:3071-3126),
  which removes the EXP2365/EXP2373 stale-snapshot artefact.
- Receipts that show the result, on one PERF arm:
  - per present: the OptimizeForComposition share over GM's 10+60 s window;
  - KMD: TwoPlaneCommits, V2Presents, Check3Supported/Unsupported, Check3Reasons[], Set3TableRefusals,
    Set3RefusedAfterSupport, BrokerRefusals, ConsecutiveBusy max, taken before and after the window;
  - Dwm-Core: 218/220, 290 and 223 counts with their times.

**Conditional follow-up (not part of this change).**
- If the checkpoint shows fSupported = 0 in the steady window, the counted reason names one rule. The fix is that
  rule (driver-owned).
- If fSupported = 1 but 290 persists through the window, the owner is the present cadence: the C2/C84 arm's
  35.7 ms median and 22 ms spread. The next variable is then C2 off against on, not the plane contract.

## WHAT IS STILL UNKNOWN

- The meaning of RejectReason 5. There is no value map. Its timing fits "not re-evaluated since the last demotion"
  (H).
- The exact DWM rule for demotion and re-check, for example a minimum present rate or a steady-presentation interval
  of about 3 s. Two boots fit it; there is no public documentation and no DxgKrnl trace covers T0 (H). The dxg.etl
  windows begin after the re-promotion: EXP2366 starts at T0+21 s.
- Whether the current standing line still holds GM on the plane. EXP2363-2366 used packages before
  HOLD-1/2/3, CUR-1 v2 and C2. The only later reading is C2P's 5 %, whose source and sign are not checked.
- Whether the D3D12 runtime fills OptimizeForComposition per present during an independent flip, or only once per
  configuration. The WDK gives no cadence (wdk/d3d12umddi.h:1643). The checkpoint shows it.
- What DWM does in a long GM stall in the middle of a run, which could repeat the demotion. Not observed: the FULL
  arms contain no stall.

## Checkpoint (one hardware experiment)

**WHY THIS HYPOTHESIS:**
1. EXP2363/2365/2366 Dwm-Core: every check was supported, and the plane was lost only while GM presented sparsely
   during loading. It returned 3.2-3.3 s after steady presents began.
2. The FULL arms of the same boots: 94.4-95.3 % two-plane commits.
3. C2P (EXP3037) reads about 95 % composed on the current line. One windowed run with the new field and the
   existing receipts separates "plane held" from "plane lost" there.

**Run.**
- Standing package plus the receipt word: one variable, receipt-only.
- Windowed GM HD PERF, 10+60 s, with Dwm-Core and DxgKrnl ETW by GUID as in the C2PE kit.
- KMD receipts before the arm, at +30 s, and after it.
- The DP-1 open/close cycle once, and the CS warm-up/r2 as EXP2366.

**Expected if the plane holds** (numbers from EXP2363-2366):
- 220 fSupported = 1 at every check.
- Re-promotion within 4 s of GM's steady stream starting.
- Inside the 60 s window: OptimizeForComposition = 0 for >= 95 % of GM presents; TwoPlaneCommits >= 0.95 x Set3
  delta; V2 delta <= 3 per second; 290 events <= 1 % of GM frames.
- Set3TableRefusals = Set3RefusedAfterSupport = BrokerRefusals = 0.
- GM PERF gate PASS.

**Failure criteria and their meaning:**
- F1, any 220 = 0 in the window: our rule; read Check3Reasons.
- F2, fSupported = 1 with 290 continuing or OptimizeForComposition = 1 for more than 50 % of presents: DWM policy
  driven by cadence. The next experiment is the C2 off/on pair with the same receipts.
- F3, any Set3 or broker refusal, or ConsecutiveBusy above 2: our Set3 path.

**Must not regress** (stop and roll back on any of these):
- DP-1: 0 reject-dxgi-mpo-present rows; one disabled-plane row per transition; RemovalCommits = RemovalLatches; no
  ModeChange/hidden at open or close.
- WP-1: CS hl reject-primary 0, measure-wgl-kmtpresent Shown 120 / Failed 0.
- CS full-screen: cs16 gate PASS. The lone-plane and CUR-1 v2 paths show no new reason 3, 17 or 38 beyond the
  pointer cases.
- Picture HEALTHY, no WER/TDR.

**Recovery:** the standing profile's visible recovery. The receipt word changes no decision, so rollback is the
accepted package with its hashes verified.

## Review 2026-12-02 (GPU line, line by line against the sources; the note was drafted by a subagent)
- Checked and holding (R): AdmissionMpoCheckAnswer sets only FailingPlane, never TryAgain (mpo_windows.c:531-541);
  the UMD plane-list reasons (agx_dxgi_mpo.h:133-166); CheckDirectFlipSupport always FALSE (agx_wddm2_ddi.cpp:679-685);
  reason 24 panel geometry (mpo_contract.c:284-288); Set3RefusedAfterSupport and ConsecutiveBusy exist in the v9 receipt
  (render_admission.h:241, :259); RejectReason undecoded (GPU_CURRENT_STATE.md:6133); EXP2369/2373 1682x840 supported
  (EXPERIMENTS.md:78448).
- Checked and holding (M): EXP2363 dwm.xml event counts 223 = 313, 290 = 144, 218 = 220 = 4.
- Word offsets in the header line (Set3Calls 45 ...) are the v2 receipt of EXP2363-2366; the v9 receipt of the standing line
  has 40 reason slots (Set3Calls at word 53).
- Added evidence (M): the plane holds on a later line too. EXP2996-dx (2883 line, windowed GM, DxgKrnl all keywords, 8.6 s
  steady window): DxgKrnl IndependentFlip (266) 413 events for 413 GM presents, MMIOFlipMultiPlaneOverlay3 (386) 414. Every
  GM present in that window was an independent flip on the overlay plane. And on today's standing pair (EXP3042, 3022,
  Wom1MpoReceipt v9): Effective 1, Check3 2/2 supported, two-plane commits 4054 of 4440 Set3 in PERF p1 (91 %), 92.7 % over the
  boot, Set3Refusals = BrokerRefusals = 0.
- Corrected premise (my C2P note, not this note): "~5 % of presents with OptimizeForComposition = 0" had no data source - the
  field is not logged anywhere (agx_d3d12_ddi.cpp:4582-4590). It is withdrawn; this note's open question about it is answered
  by the independent-flip counts above rather than by that number.
- Consequence for B24: the overlay plane is not the missing lever. The open questions move to what C2PE records: why the
  back-buffer release is still VSync-paced two presents ahead with GM on the plane, and why rendered frames do not reach a
  Present. The receipt word (OptimizeForComposition) stays useful as a per-present cross-check and rides in B23F.
