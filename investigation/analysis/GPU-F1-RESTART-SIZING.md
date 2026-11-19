# F1: segment-3 size after an in-boot adapter restart (offline design note, 2026-11-19)

Scope: defect F1 found in EXP2733 (package 30.0.2726.0, candidate line `gpu/pool-reserve-r1r3-impl`),
pre-existing in the accepted package 30.0.2481.0 (`04fe217c2`). Offline only: no code changed, nothing
built, no hardware run. Line numbers refer to `04fe217c2` unless marked `[cand]` (= `gpu/pool-reserve-r1r3-impl`
at `3d5079620`).

Sources read: `investigation/GPU_CURRENT_STATE.md` (entries 2026-11-14T03:52Z, 22:54Z, 23:40Z; 2026-11-15T00:24Z,
01:05Z, 06:04Z, 07:53Z), `investigation/analysis/GPU-POOL-R1R3-CHECKPOINT.md:36-72`, commit `cf376db26`
(EXP2733 ACTUAL), `.local/night-20261110/a5-second-restart/REPORT.md` (dxgmms2 reading, below "A5 report"),
`.local/night-20261110/kmd-design/DESIGN.md` (Design 1, below "KMD design"), EXP2733 evidence
`.local/experiments/EXP2733-r1r3/evidence/r1r3/` (receipts decoded for this note), the KMD sources named
below, pinned WDK `.local/reference/wdk26100/d3dkmddi.h`, and four Microsoft Learn pages (URLs in section 2).

## 0. The defect as measured (EXP2733)

- Every GravityMark start that followed an APPL0002 restart (arms a0t, a1, a3) lost the D3D12 device after
  4.4-4.8 s: two `measure-cpu-pool-rehome hr=0x8007000e`, then `reject-native-allocation 0x8007000e`,
  `reject-batch`, `measure-d3d12-first-fault`, device removed. The start without a preceding restart (a2n)
  ran clean, 47.909 fps_frames (EXP2733 ACTUAL, commit `cf376db26`).
- Segment 3 size before each GM start, decoded from the v17 POOLDEMAND receipt (offset 16) in
  `census-pre-gm2733*.txt`: a0t 0x38000000, a1 0x38000000, a3 0x38000000 (896 MiB, all three failures);
  a2 and a2n 0x100000000 (4096 MiB). So all three device losses are on 896 MiB instances, the clean run on a
  4096 MiB instance.
- `Wom1PoolRestart` receipts (`kmd-receipts-*.txt:111-113`, layout `pool_windows.c:1857-1863`): share
  5015.74 MiB (0x1397bd400) in every instance; Chosen 4096 (boot, instance 1), 896 (A1, instance 4), 4096 (A2,
  instance 5), 896 (A3, instance 6); WriteStatus 0, ConfirmQpc set. The alternation is the rule working as
  designed, not a record fault.
- Failure chain (source): with segment 3 full, VidMm places a CPU-visible pool allocation outside the pool
  (segment-0 system pages, where no native UAT leaf can exist); rc107 `rehome_cpu_pool` trims and pages it in
  (`umd_gpuva_windows.c:2092-2105` [cand]), VidMm places it outside again, the native proof fails with
  NOT_POOL / leaf absent and `GpuvaFailure = E_OUTOFMEMORY` (`umd_gpuva_windows.c:2292-2310` [cand]); the
  context faults. GravityMark's working set is about 3 GiB: EXP1926 peaked at 2547.9 MiB reserved in a
  2688 MiB segment with 7 refusals; rc109 grew the segment because FHD 200k outgrew 3136 MiB (EXP2046, cited
  in KMD design "Rejected").

## 1. What A5-F1 protects

Measured failure (A5, closed by EXP2475):
- EXP2416 and EXP2459 part 2 (policy 1, 4 GiB segment 3): first in-boot restart OK, second and third
  enable fail; EXP2464: already the FIRST re-enable fails; EXP2308 same pattern. KMD StartDevice returned 0,
  firmware reached phase 9 (`GPU_CURRENT_STATE.md` 2026-11-14T22:54Z).
- Cycle-2 DxgKrnl ETW (EXP2459b `dxg.etl`, A5 report summary 1): "Driver dedicated too much system memory for
  video, system policy violated" -> "Couldn't initialize sysmem segment, NtStatus=0xC0000001" -> ADAPTER_RENDER
  create fails -> event 549 0xC0000017 -> CM_PROB_FAILED_POST_START.
- Our QUERYSEGMENT4 answer was byte-identical in every instance; segment 3 = 0x100000000, flags 0x80044
  (CpuVisible | PopulatedFromSystemMemory | LocalBudgetGroup) (A5 report summary 2).
- EXP2461 (discriminator D1, `Wom1PoolHalfSize=1`, segment 3 = 2 GiB): all three cycles start, no 549, no
  policy text. CONFIRMED that the size of segment 3 is the cause.
- EXP2475 (package P1 = `f55931bd9`): four cycles, sizes 896/4096/896/4096 MiB, every enable OK, no 549;
  plain reboot back at 4096 with the record absent. Accepted as A5-F1b.

The rule (implemented): `AdmissionPoolDemandRestartBytes` (`render_pool_demand.c:393-405`;
[cand] `:516-528`): `PreviousBytes == 0` -> base; else `min(base, floor64(Share - Previous - 8 MiB))`,
0 (no pool) below 256 MiB. Previous comes from a volatile record (`pool_windows.c:1852-1931`;
`AdmissionPoolRestartPrevious`, `render_pool_demand.h` [cand] `:419-436`), applied at `pool_windows.c:2010-2028`.

Why the second instance must be small. Split by evidence class:
- MEASURED: a 4 GiB instance after a 4 GiB instance fails with the policy text (EXP2416/2459/2464); 2 GiB
  passes three times (EXP2461); after a 4096 instance 896 passes and after an 896 instance 4096 passes
  (EXP2475, EXP2733). So the limit is not cumulative over the boot.
- DOCUMENTED (section 2): DedicatedSystemMemory (sum of PopulatedFromSystemMemory segments) must not exceed
  TotalSystemMemoryAvailableForGraphics.
- HYPOTHESIS (dxgmms2 26200 disassembly, A5 report section 2): the check is `Size > G - 8 MiB -> fail` for a
  PopulatedFromSystemMemory segment (0x1400e4438-0x1400e448c); G is one global, written only as
  `G = Share - adapter.DedicatedSys` of the adapter being budgeted (0x1400748c0), at each VidMm adapter init
  after segment setup and at partition creation; no write at adapter destroy was found. So the limit for
  instance N is Share minus the dedicated bytes of the last adapter that reached the budget step. A failed
  instance never reaches it (explains cycle D of EXP2459 failing again).
- UNEXPLAINED by the hypothesis: why the first restart passed at 4096 in EXP2416 and EXP2459 part 2 but not in
  EXP2464. The A5 report's candidate (summary 8): an adapter with zero dedicated system memory (Basic Render,
  or the partition walk) was budgeted between the boot instance and restart 1, resetting G to Share.

## 2. WINDOWS CONTRACT

Microsoft documentation:
- "Calculating Graphics Memory"
  (https://learn.microsoft.com/en-us/windows-hardware/drivers/display/calculating-graphics-memory):
  `TotalSystemMemoryAvailableForGraphics = MIN(RAM*80%, MAX(RAM-16GB, RAM*50%))`; dedicated video memory =
  sum of segments WITHOUT PopulatedFromSystemMemory; dedicated system memory = sum of segments WITH it, and it
  "can't be greater than" TotalSystemMemoryAvailableForGraphics; `MaxSharedSystemMemory = Total -
  DedicatedSystemMemory`; `SharedSystemMemory = MIN(aperture commit limits, ApertureSegmentCommitLimit,
  MaxShared)`. The page does not say how the limit is applied across adapters or adapter instances, and does
  not mention integrated/UMA adapters.
- DXGK_SEGMENTFLAGS (https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_segmentflags):
  PopulatedFromSystemMemory = "populated from system memory that the driver allocated during initialization";
  not to be set for BIOS-reserved memory the OS does not count; ignored on aperture segments. Aperture = "does
  not have physical pages"; VidMm maps the allocation's backing-store pages into it. PopulatedByReservedDDRByFirmware
  (WDDM 2.9) = reserved DDR populated by firmware. Header: `d3dkmddi.h:2559-2603` (0x40 at :2571, 0x200000 at :2589).
- "Linear Aperture-Space Segments"
  (https://learn.microsoft.com/en-us/windows-hardware/drivers/display/linear-aperture-space-segments): the
  segment is only address space; VidMm allocates system pages and calls DxgkDdiBuildPagingBuffer
  MAP_APERTURE_SEGMENT with the MDL; the KMD redirects by programming its own page table.
- "GpuMmu Model" (https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpummu-model): "System
  memory is managed at 4-KB physical granularity while memory segments are managed at either 4 KB or 64 KB".
- Segment descriptor (`d3dkmddi.h:2720-2749`): Size; CommitLimit "apply to aperture segment only"
  (:2725-2727); SystemMemoryEndAddress concerns hibernate purge only (:2728-2730). DXGK_QUERYSEGMENTOUT4
  (:2751-2762). DXGK_DRIVERCAPS.ApertureSegmentCommitLimit (:2411) only lowers the global aperture limit.
  DXGKQAITYPE_SEGMENTMEMORYSTATE (:1819, struct :2769-2784) reports invalid ranges of a segment.

What follows for an integrated GPU:
- The contract offers two truthful ways to give a GPU RAM: (i) a memory segment the driver populated from
  system memory, counted as DedicatedSystemMemory against the share (what segment 3 is today,
  `memory_windows.c:117-119, 202`; `pool_windows.c:4-23`); (ii) an aperture segment (or the implicit system
  memory segment in GpuMmu), where VidMm owns, allocates and pages the 4 KB system pages and counts them as
  shared system memory. No UMA-specific segment type or cap exists (KMD design: no UMA cap in
  DXGK_VIDMMCAPS `d3dkmddi.h:2255-2290` or DXGK_DRIVERCAPS).
- An aperture costs nothing in DedicatedSystemMemory and survives restarts without a policy charge, and VidMm
  can evict its pages; it gives up driver control of physical layout (4 KB pages chosen by VidMm).
- Clearing PopulatedFromSystemMemory on a RAM-backed segment would report RAM as dedicated video memory.
  Strictly, segment 3 is populated on demand per 64 KiB granule (`pool_windows.c:19-23`), not "during
  initialization", so neither documented reading fits it exactly; the flag is still the only truthful
  statement that the segment is RAM.
- No documented DDI or callback resizes a segment after QUERYSEGMENT4/5 or returns a destroyed instance's
  accounting (KMD design summary 9; the pinned header has no DXGKCB with SEGMENT/BUDGET/MEMORY in its name -
  this note's grep found only DXGKCB_SETPOWERCOMPONENTRESIDENCY, `d3dkmddi.h:8578`). TDR
  (Reset/RestartFromTimeout) does not recreate the VidMm adapter and keeps the size (KMD design, A5-D2).
- The per-instance limit (last budgeted adapter, not recomputed at destroy) is NOT documented; it is the
  dxgmms2 hypothesis of section 1.

## 3. AGX/ASAHI CONTRACT

- The AGX translates through the UAT with 16 KiB pages; every page it can touch must be locked, physically
  contiguous per 16 KiB granule and mapped in the UAT before the GPU references it. VidMm-managed system
  memory cannot back that (EXP1244: system 16 KiB groups unpublished; `pool_windows.c:4-8`).
- Segment 3 therefore is driver-owned memory: 64 KiB-aligned 64 KiB blocks from
  MmAllocatePagesForMdlEx, presented by m1n1 as one contiguous IPA window (`pool_windows.c:8-17`), committed
  per 64 KiB granule before the first PTE that references it and released when unreachable (M2-f3,
  `pool_windows.c:19-23`). Its Size bounds only what VidMm may place there; the pages it holds are locked.
- Consequence for any alternative: whatever Windows calls the memory, the bytes the GPU uses must come from
  a driver-locked, 16 KiB-contiguous source. Anything VidMm places in 4 KB system pages (aperture or segment
  0) has no native leaf - this is literally the F1 failure (`umd_gpuva_windows.c:2092-2096` [cand]).
- Asahi has no teardown/re-init path for the GPU at all (A5 report section 4: `gpu.rs` has no GpuManager
  drop; faults need a reboot), so it gives no reference for restart sizing; it gives the invariant above.
- The firmware, retained root and broker are unaffected by the segment size (A5-D2; EXP2475 every cycle).

## 4. TRANSLATION: options for a 3 GiB application after ANY restart

Arithmetic with the measured share S = 5015.74 MiB (EXP2733 receipt), margin 8 MiB, 64 MiB steps, under the
section-1 hypothesis: instance N may have at most S - D(N-1) - 8 MiB, where D(N-1) is the dedicated size of
the last instance that reached VidMm's budget step. For two consecutive instances both >= 3072 MiB we need
S >= 6152 MiB. With S = 5015.74 that is impossible for ANY size assignment: if the boot instance keeps 4096
the restart gets 896; if it keeps 3072 (BaseSegmentBytes) the restart gets 1920; an equal split gives 2496.
So no sizing rule alone fixes F1; a fix must (1) reset VidMm's figure between instances, (2) take the memory
out of DedicatedSystemMemory, or (3) raise S. This is the central offline result.

Ranked (most promising first):

1. (f) Zero-dedicated intermediate instance ("double restart").
   - Mechanism: a restarted instance whose rule would give less than the base starts WITHOUT segment 3
     (two segments, DedicatedSystemMemory 0; segment 2 is PopulatedByReservedDDRByFirmware, `memory_windows.c:193`),
     reaches VidMm's budget step (hypothesis: G = S - 0 = S), and a second PnP restart then starts at the
     full 4096 MiB with the record cleared.
   - Cost: one extra restart cycle (seconds, display flicker); the intermediate instance runs the desktop on
     segment 2 only.
   - Risk: depends entirely on the hypothesis that a zero-dedicated instance rewrites G (the EXP2416/2459
     restart-1 passes are consistent with it, not proof). A two-segment start has not been exercised on the
     current line (claimed in `pool_windows.c:17-18`; no recent EXP). Who triggers the second restart is
     open: no documented display-miniport call requests its own PnP restart (not verified exhaustively); a
     user-mode servicing step (installer / pnputil restart twice) works for driver updates but not for an
     arbitrary user disable/enable. Latent trap: with `bytes == 0` the start returns before
     `AdmissionPoolRestartOnStart` (`pool_windows.c:2025-2028` vs `:2105`), so the record is not updated and
     every later restart in the boot would again compute 0 - the design must clear or rewrite the record.
   - NEEDS ARCHITECT DECISION (trigger owner; acceptance of a transient two-segment instance) and the
     discriminator below first.
2. (e) Keep A5-F1b; make the cost explicit and handle it in our own tooling.
   - Mechanism: unchanged KMD. Measured behaviour (EXP2475, EXP2733): restart #2k+1 gets 896, #2k gets 4096.
     Our update/recovery scripts restart an even number of times (or reboot) before any heavy workload;
     the driver's own recoveries prefer TDR (KMD design "Recovery policy"), which keeps 4096.
   - Cost: a user's single disable/enable or a Windows-Update driver update lands at 896 MiB: desktop and
     light D3D work, GravityMark-class applications lose the device after ~4.5 s (F1) until another restart
     or a reboot. Deterministic by measurement, no new hypothesis.
   - Orthogonal improvement worth separating: on an 896 instance the failure should be a clean
     E_OUTOFMEMORY at creation, not a device loss after rehome; that is a UMD/placement decision, not sizing.
   - NEEDS ARCHITECT DECISION whether this is acceptable as the production state.
3. (h) Report segment 3 without PopulatedFromSystemMemory.
   - Mechanism: the dxgmms2 check is gated on flag bit 6 (A5 report: `tbz flags,#6`), so the limit would not
     apply; segment 3 would count as DedicatedVideoMemory.
   - Cost/risk: misreports 4 GiB of OS-visible RAM as VRAM (DXGI, Task Manager, application budgets);
     MaxSharedSystemMemory would no longer subtract it, so VidMm could plan pool + 4.9 GiB shared on a
     ~6.5 GiB machine; unknown other dxgmms2 paths keyed on the flag. Previously rejected as misreporting
     (KMD design "Rejected"). Contract interpretation, not a measurement.
   - NEEDS ARCHITECT DECISION; I do not recommend it.
4. (g) Raise S by machine policy (MemoryManager percentages; rc109 `render_pool_demand.c:289-311`).
   - Needs S >= 6152 MiB = 92 % of RAM (S/0.75 = 6687 MiB RAM): above the documented 80 % cap; only possible
     if dxgmms2's MaxPercent clamp (`MIN(Max,100)`, `render_pool_demand.c:296-303`) honours a raised value,
     takes a reboot, is system-wide, and is a guest policy change that needs the user's approval. Not a
     driver fix.
5. (a) Equal split, segment <= floor64((S-8)/2) = 2496 MiB on every instance (also A5 report "Option F1").
   - Deterministic, no record needed, but below GravityMark's ~3 GiB (EXP1926: 2688 MiB already refused) and
     costs 1.6 GiB on every normal boot. Rejected by arithmetic.
6. (b) Re-size only when the previous instance is "gone".
   - Under the hypothesis it is never gone for VidMm: G changes only when another adapter is budgeted
     (no write at destroy was found; EXP2464 refuted "the boot instance does not count"). The current rule is
     already the largest safe size under that reading; this option reduces to (f) (make something else be
     the last budgeted instance).
7. (c) Segment 3 as an aperture / non-dedicated system segment.
   - Removes the dedicated charge (section 2) but VidMm then supplies 4 KB pages it may evict and relocate;
     the AGX cannot map them natively (section 3, EXP1244) - this is exactly where F1 fails today. Rejected
     by the AGX contract.
8. (d) Grow the restarted instance's segment later.
   - QUERYSEGMENT4 is answered once per VidMm adapter init (A5 report: the failing query is the init-time
     QUERYSEGMENT4; `lifecycle.c:1502-1506`); no documented resize DDI/callback (section 2). A large Size with
     invalid ranges (SEGMENTMEMORYSTATE) would still be charged by Size (the check reads the segment size,
     A5 report) and the ranges are also init-time. Not available.

Cheapest hardware discriminator (one boot, package 30.0.2481.0 unchanged, no build), "D-F1":
- Boot instance 4096 (record absent). Before restart 1, the bench writes a valid volatile record
  (`Wom1PoolRestart\Record`, REG_BINARY 48 bytes, Version 1, Bytes 48, ShareBytes = the receipt's
  0x1397bd400, ConfirmedBytes = ShareBytes, rest 0; layout `render_pool_demand.h` [cand] `:420-427`) so that
  the rule returns 0: restart 1 starts with no segment 3. Before restart 2 the bench deletes the Record value
  (first-start path, 4096). DxgKrnl logman across both enables.
- Precondition: restart 1 reaches CM_PROB_NONE with two segments (else INCONCLUSIVE, and (f) is dead in
  this form).
- Prediction if the hypothesis holds (G is rewritten at every budget, including a zero one): restart 2
  starts at 4096, no 549, no "dedicated too much" text. Refutation: restart 2 fails with 549 0xC0000017 and
  the policy text (then G ignores zero-dedicated instances or tracks something else; (f) is dead, (e) stays).
- Recovery: a reboot clears the volatile record and VidMm's figure (EXP2475 reboot check). Assumption to
  verify on the bench: the admin token can write the KMD-created volatile subkey (the device key already
  takes bench switches).
- Secondary, boundary check of the formula (if wanted, same boot style): record ConfirmedBytes = 4032 MiB ->
  rule gives 960 MiB > S - 4096 - 8 = 911.7 -> predicted refusal; 896 passes (EXP2475).

## 5. WHAT IS STILL UNKNOWN

1. Whether a zero-dedicated adapter instance (or Basic Render, or partition creation) rewrites VidMm's limit
   to the full share - decides option (f); D-F1 measures it.
2. Why restart 1 passed at 4096 in EXP2416 and EXP2459 part 2 but failed in EXP2464 (ordering of another
   budgeted adapter is the candidate; no measurement).
3. Whether the charged quantity is exactly the segment Size: the A5 report reads the check at `[seg+0x58]`
   and the charge at `[seg+0x48]`; which descriptor fields these are was not established.
4. Whether a two-segment start works on the current package line and how DWM behaves on it.
5. Whether any documented display-miniport path can request its own PnP restart (needed for an automatic (f)).
6. Whether the dxgmms2 reading holds on the current guest build (disassembly was 26200, sha abeb2c41; the
   KMD design asks to put the dxgmms2 version into the receipt).
7. Whether VidMm's share equals the KMD model in every policy state (`WrittenAfterBoot`, KMD design unknown 4).
8. The cause of the device loss path itself on a full segment (rehome failing twice) is understood from
   source; whether a cleaner E_OUTOFMEMORY at creation is achievable is not analysed here.

## 6. A second reason the fix package matters

Independent of sizing, the candidate line fixes a crash that also exists in the accepted 30.0.2481.0:
commit `a06174bb8` (EXP2733 arm A2; not an ancestor of `04fe217c2`, checked with `git merge-base
--is-ancestor`). When the kernel refuses a shader EXECUTABLE buffer (class 2, 64 KiB) under memory pressure,
`agx_create_shader_state` returns NULL quietly, an internal binder (inference: u_blitter) binds the NULL
fragment shader, and the draw body dereferences it in `agx_assign_uvs` - an access violation that kills the
application process (EXP2733 A2: 0xc0000005 at UMD offset 0x4f604; checkpoint note `:47-50, :70`). The fix
adds context-fault guards at sites 43/44 (missing vertex/fragment stage), 45 (compute without shader), 46
(refused passthrough GS) in `drivers/apple-agx/mesa/scripts/native-asahi-batch-lifecycle.py`
(`project_missing_shader_guards`, absent at `04fe217c2`), with the behavioural test
`tests/test_apple_agx_native_draw_missing_shader.py`. On a 896 MiB instance (F1) such refusals become likely,
so in 2481 an F1 instance can end in a process crash instead of a device-removed error; the candidate line
turns it into a context fault. The 2481 crash under real low memory is inferred from source (same path),
not observed on 2481 hardware.

No option above is fully deterministic from the contract: (e) is deterministic only by measurement and
needs no code; (f), (h) and (g) rest on the dxgmms2 hypothesis or a policy decision; (a), (c), (d) are
excluded. Therefore no "Proposed change" section.
