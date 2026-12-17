# Pool R1 + R3: implementation record and hardware checkpoint (offline, 2026-11-18; no package built)

Design: shared note `gpu-pool-low-memory-design.md` (sections 0, 3, 6, 7). Implementation: branch
`gpu/pool-reserve-r1r3-impl` at 3b51c10a9 = pkg/next 04fe217c2 + 11 commits (5 implementation + 6 review fixes) (local only, not built with MSVC,
not run on hardware). The package is built only after G-COMBO and DRAMFAST-1 have verdicts.

## Commits

| commit | content |
|---|---|
| ac3cc60bb | R3 (UMD): a context fault after a clean out-of-memory creation refusal reports DXGI_ERROR_DRIVER_INTERNAL_ERROR, not DEVICE_HUNG |
| f53e91db0 | R1 (KMD): 64 MiB emergency reserve of the segment-3 pool for must-complete reservations |
| 0d1c60206 | R1 (UMD + KMD): creations inside the ExecuteCommandLists replay carry the must-complete intent; device feature bit |
| 423f0ec19 | Wom1M2PoolDemand v17: reserve counters and the LowMemoryCondition span measurement |
| af0aee76e | Wom1PoolRefuseDrill: forced floor refusals (diagnostic, default off) |

## After the cross-review (review-gpu-pool-r1r3.md): head 3b51c10a9 = af0aee76e + 6 commits

| commit | finding | change |
|---|---|---|
| 1cbe51553 | D1 (defect) | `Wom1PoolRefuseDrill` is ONE-SHOT: a non-zero value is written back as 0 and the key flushed before the drill is armed, in pool start before the pool is published; a failed open/write/flush arms nothing (receipt DrillPending bit 32 = value read but not cleared). Behavioural host test with a fake store: a second start arms nothing |
| 03283abbe | D2 | the review's premise does not hold in source - all of `pool_windows.c` is already inside the G3-qualification build condition, so a build without it has no pool and no reserve. Tied anyway in one place: the feature publication reads only the pool's "reserve enabled" state. Recipe facts: `scripts/g3-verified-build.ps1:19` and `build-driver.ps1:254,269` pass -GpuvaG3Qualification to the KMD project only; no UMD flavour defines or uses the macro. NOT determined: the per-experiment `build-kmd.ps1` comes from a template outside the repository - the bench confirms the flag in the build log |
| 63fe581ea | D3: YES | `AgxD3d12OwnerStageUploads` records GPU copies into the context's compute batch; batch, encoder and pool buffers are created lazily and a refusal faults the context. The scope now sits in ExecuteCommandLists around StageUploads AND ReplayAndSubmit, under the owner lock |
| d08aeb123 | D4: real inconsistency | during a move overlap Take could hand out the reserve's slots (held 1056 below live + reserve 1088) and a draw could be one slab short. Take now keeps held >= live + reserve and grows beyond that as before R1; the draw sizes against max(promise, live + request + reserve). An overlap Take with no slab available fails, as it did before R1 |
| be346ea83 | D5: none | no asynchronous setter of the context-fault flag exists: every setter runs in the thread calling the pipe context, every owner entry that touches the context takes the lock, no thread is started in the UMD sources. Stated at owner_lock_enter; source-contract test |
| 3b51c10a9 | wording | six source-string tests are named and documented as source-contract (wiring) tests |

Which tests are behavioural and which are wiring: the slab, headroom, demand, receipt, drill-one-shot and
owner_failure tests execute the code on the host; the latch clearing, the RAII scope placement, the feature
publication and the no-asynchronous-setter checks are source-contract tests.
Limit of D3/D5: the pinned Mesa tree is not on the Mac; five public files at the pinned commit were read for
the copy path, the rest of the prepared Asahi tree was not inspected for threads.
Checkpoint arms: every drill value is consumed at the driver start that reads it, so each arm sets it anew
(one-shot); after any arm the value reads 0.

## After the first hardware checkpoint (EXP2731 / EXP2733, package 30.0.2726.0 - NOT accepted)

What held on hardware: suite 119/0; the mark arrives (MustCompleteReservations 1786 in A0); A1 (drill
0x00030000): 3 draws, 6 MiB, reserve refilled to 32, no refusal; A3: the ordinary refusal left the reserve
untouched; no real low-memory sample in any arm.
Findings and their reading (analysis sent to the architect 2026-11-18):
- F1: the first D3D12 application after an APPL0002 restart lost its device at about 4.5 s, 3 of 3. Cause by
  receipts and source: the A5-F1 restart sizing alternates segment 3 between 4096 and 896 MiB at every device
  restart (min(base, share - previous - 8 MiB)); GravityMark needs about 3 GiB. PRE-EXISTING in 04fe217c2, not
  R1 (hardware confirmation on 2481 ordered by the bench). Its own design item; nothing for it in this line.
  The checkpoint hit it because the drill was read at device start.
- F2: arm A2 ended in an access violation inside AppleAgxRenderAdmissionUmdArm64.dll (0xc0000005, offset
  0x4f604) after a refused class-2, flags 0x6, 64 KiB creation 1.6 s into the process; no first-fault. An
  unchecked pointer after a refused creation (EXP1925-1928 class). Site not yet named (needs the builder's PDB).
  R3 is therefore UNVERIFIED on hardware.
- F3: the package's own cost at the plateau is about 94 MiB (64 MiB reserve + about 30 MiB more promised);
  the rest of the 459 MB difference seen was guest state (Settings app open, more process commit).
- F4: CS r2 52.675 inside the 2481 range, r3 51.057 with Task Manager and DWM paging activity - unproven
  either way; the OpenGL ICD does not compile the D3D12 owner, so the owner-lock change cannot affect it.

Next-build changes on top of 15491976e (head c7a80743f; local, not built with MSVC, not on hardware):

| commit | change |
|---|---|
| 60ebcfb48 | reserve 32 MiB (16 slabs): largest refused replay-time request on record 15 MiB (EXP2719), three drilled draws 6 MiB (EXP2733); a larger request draws nothing and counts MustCompleteExhausted (tested) |
| 0681b7299 | the drill can be armed at run time by the pool's worker (same one-shot consume); DrillArms in bits 40-63 of the DrillPending field (offset 856), receipt size and version unchanged |
| 3320c94c6 | `Wom1PoolRefuseDrillPid` (0 = any process; compared with the creating process id) and `Wom1PoolRefuseDrillSkip` (matching reservations let through before the first refusal; one shared count), consumed together with the drill value |
| c7a80743f | the run-time poll is OPT-IN: `Wom1PoolRefuseDrillPoll=1` read once at pool start (not consumed). Default: the timer and worker behave as at 15491976e, no registry access after start, the drill arms only at pool start. With 1: a wake every 500 ms polls the drill value while none is pending (maximum arm delay 500 ms + work-queue latency). Bit 33 of DrillPending = poll enabled |

F2 named and fixed, R3 reworked, line information added (reviewed range 3b51c10a9..061aaee01; build head
3d5079620 = that + the G1 commit):

| commit | change |
|---|---|
| a06174bb8 | F2: the crash was Mesa's draw function reading a NULL fragment shader (`agx_assign_uvs` arguments), after the refused creation of a shader EXECUTABLE buffer (class 2, LOW_VA or EXEC, 64 KiB) made shader creation return NULL quietly and an unchecked binder (inference: u_blitter) drew with it. The PDB's "agx_compile.obj" label was a nearest-symbol artefact. Guards: missing vertex / fragment shader in the draw wrapper (fault sites 43 / 44), compute dispatch without a shader (45), refused passthrough geometry shader (46). Shader creation itself stays fault-free (an application shader's NULL is E_OUTOFMEMORY). Same path exists in 30.0.2481.0 under real low memory. Behavioural test: RED = SEGV in the draw body under ASan |
| 705438141 | R3b: the cause is recorded when the context is first seen faulted (`owner_note_fault` at the outermost owner-lock leave, at an outermost entry that finds the context faulted, and in `owner_failure`); the refusal indication is sticky within the outermost owner entry; `owner_failure` returns DRIVER_INTERNAL_ERROR for a faulted context with that cause whatever the fallback (DEVICE_HUNG or E_FAIL), GpuvaFailure mappings and DrawTerminal unchanged. ACCEPTED RESIDUAL (wider than before): a clean refusal that was tolerated or retried successfully, followed by an unrelated context fault in the same outermost owner entry, is labelled DRIVER_INTERNAL_ERROR |
| 061aaee01 | `/Z7` instead of the stripped `/Zi` in build-asahi-runtime-closure.py, so the Mesa objects carry line information in the PDB. Gate at the builder: the .text sections of every built DLL must be byte-identical with and without it, otherwise it is reverted |

Build-gate list for this package (cross-review addendum 2, G2, and earlier rules):
- every UMD flavour built from this source and hash-checked (arm64 D3D12 and D3D11, x64, WOW64 x86 through the
  X86B recipe, the OpenGL ICD) - a stale flavour would refuse the device;
- `/Z7` gate: for EVERY image that links the Mesa objects (the five above), built with and without the flag,
  `.text`, `.rdata`, `.data`, the import table and the export table must be byte-identical; only the debug
  directory and the checksum may differ. If any differs, the flag is reverted for this build;
- `/DEBUG` must already have been on the link line before this change (a newly implied `/DEBUG` flips the
  `/OPT:REF` / `/OPT:ICF` defaults): the bench confirms it from the EXP2726 link log;
- MSVC /W4 /WX clean, STACK_FRAMES PASS (the pool receipt is unchanged in size: v17, 864 bytes; ReserveFailures
  at 288; reserve target reads 16 slabs; DrillPending bit 33 = poll enabled, bits 40-63 = arm count);
- the G3 qualification define present in the KMD build log.

G1 (cross-review addendum 2), commit 3d5079620 = the head to build: `Wom1PoolRefuseDrillPoll` is ONE-SHOT like
the drill value - a stored 1 is written back as 0 and flushed before the poll is enabled; a failed clear enables
nothing and shows as bit 34 of DrillPending; a second pool start without re-arming has the poll off. Values
other than 0 and 1 do nothing and are left in the key. For the bench: the switch is set before the boot and is
consumed by the first pool start of that boot; after a device restart the poll is off again (the checkpoint
uses no device restart).

Build result (2026-11-18/19): package 30.0.2742.0 = 3d5079620 built WITHOUT /Z7
(`.local/experiments/AGX-R1R3V2-3d5079620-signed`, SHA256SUMS 8/8). The /Z7 build failed the section-identity
gate (`AGX-R1R3V2-3d5079620-z7-rejected`: .text 4311184 vs 4316024 bytes, every section and the import/export
tables differ), so the flag changes code generation and stays out: commit 061aaee01 is reverted on the branch
(1128b9030), so the branch source again equals what was built. Line information for the Mesa objects needs
another route (a separate diagnostic build, never the shipped one).
Kit for the checkpoint: `.local/experiments/NEXT-GPU-QUEUE/R1R3V2-CHK/` (SHA256SUMS f6b39fc60314e845).
Constraints the kit found: the traced lever-1 rider needs Wom1JobDiagnostics, which is read only at device start
(no restart allowed in this run) - skipped by default; the 4000 MB memory gate was never reached with package
2726 (plateau about 3.8 GB) - see the open decision; GravityMark prints only "device removed", so A2's reason is
read from `measure-d3d12-execute hr=` in the UMD log.

Checkpoint for this build (approved): `Wom1PoolRefuseDrillPoll=1` set before the boot; arms armed at run time on
the 4096 MiB instance with `Wom1PoolRefuseDrillPid` = GravityMark and a `Wom1PoolRefuseDrillSkip` count so the
refusal lands on a mid-run replay creation; A2 additionally once at process start (the F2 shape), where the
expected result is now a context fault with 0x887a0020 instead of the crash. The checkpoint then runs with
`Wom1PoolRefuseDrillPoll=1` set before the boot, drills armed without device restarts (so on a 4096 MiB
instance), targeted by Pid and Skip at GravityMark's replay-time creations.

## What the code does, where it differs from the approved brief, and why

- R3 cannot use `LastScreenError` (every later screen operation rewrites it). A latch
  `CreateRefusalLatched` is set at the refusal site only for E_OUTOFMEMORY with no handle retained, replaced by
  every later creation outcome, and cleared at the outermost owner-lock entry while the context is not faulted.
  Only the DEVICE_HUNG fallback is relabelled; both GpuvaFailure mappings are unchanged.
  RESIDUAL: inside one replay, a refusal Mesa tolerates followed by an unrelated fault before any other
  creation would be reported as DRIVER_INTERNAL_ERROR.
- R1 mark: set by `ReplayCreationScope` at the top of `ReplayAndSubmit` (`agx_d3d12_ddi.cpp`), cleared by its
  destructor on every return path, after the pfnSetErrorCb call. Only the replay thread's creations are marked;
  native staging requests are never marked; the Create DDIs are unmarked.
- The private-data `Version` field names the storage kind and is matched exactly by the KMD, so it was NOT
  bumped. The mark is bit 0 of `Reserved[0]`, sent only when the KMD publishes device feature
  `AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE` (0x80).
  - New UMD + old KMD: no feature bit, the word stays 0, the request is byte-identical to today's.
  - Old UMD + new KMD: an old UMD REFUSES a device info with an unknown feature bit
    (`AgxWin32DeviceInfoValid`), as with the MPO bits. Today's behaviour is therefore available only through
    the kill switch `Wom1PoolMustCompleteReserve=0` (absent = reserve on). CONSEQUENCE FOR THE PACKAGE: every
    UMD flavour must come from this source, including the WOW64 x86 UMD (X86B recipe, not rebuilt by the
    package script) and the OpenGL ICD; a stale Umd32 would refuse the device.
- Reserve: 32 slabs. Not taken inside StartDevice: filled 4 slabs per reservation and per periodic reclaim
  wake, only on a sample on which the floor would give an ordinary reservation a slab - never while
  LowMemoryCondition is set (EXP1911 guard), never without the signal, not past the headroom rule. Exempt from
  pressure reclaim (its slots count as promised). Draw: all or nothing, only after the floor refused a marked
  reservation for LOW_MEMORY or HEADROOM; otherwise today's wait and refusal. Cost: 64 MiB locked for the
  session (DWM always holds a device).
- Receipt: version 16 is taken by the archived pool-ladder layout, so the new layout is VERSION 17, 864 bytes,
  fields appended at 752; ReserveFailures stays at offset 288. Offsets: 752 ReserveSlabsHeld,
  760 ReserveSlabsTarget, 768 MustCompleteReservations, 776 MustCompleteDraws, 784 MustCompleteDrawBytes,
  792 MustCompleteExhausted, 800 ReserveRefills, 808 LowSetCount, 816 LowLongestSetMs, 824 LowLastSetMs,
  832 LowLastClearMs, 840 LowOpenSinceMs, 848 DrillRefusals, 856 DrillPending.
  HeldGranules and Slabs now include the reserve (held bytes read 64 MiB higher than v15 at the same state).
- Drill `Wom1PoolRefuseDrill` (REG_DWORD, read once at pool start): bits 0-15 N ordinary reservations,
  bits 16-23 M must-complete reservations, bit 31 = reserve counts as empty for those M; any of bits 24-30 set
  = value ignored. One count per creation; no pressure wait, no fast-fail window. A drilled refusal shows
  reason low_memory with the real event samples (LowMemory 0) and is counted in DrillRefusals.

## Verification done offline

- Head 3b51c10a9, my run in a clone: the 19 affected modules pass except `test_broker_capacity_matches_m1n1`
  (needs the m1n1 checkout). Earlier head af0aee76e:
- Affected modules on the implementation head (my run, in a clone): 44 tests in 17 modules, 43 pass; the one
  failure (`test_broker_capacity_matches_m1n1`) needs the m1n1 checkout that the clone lacks.
- Implementer's whole-suite comparison: identical NEW sets at head and at 04fe217c2 (environment failures
  only). RED evidence: the R3 assertion failed before the change; slab/intent/span/drill tests did not compile
  before; three wrapper tests passed at first run and were mutation-checked instead.
- My review of the diff: slab reserve arithmetic, draw, refill rule, reserve/wait path, the UMD mark and the
  latch. No raw use of the owner lock bypasses the new depth counter.
- NOT verified: MSVC /W4 build (the receipt adds 112 bytes of kernel stack in two functions); that
  replay-time creations run on the replay thread; that the refusal reaches the UMD as exactly 0x8007000e
  (taken from the EXP2719 logs); perf (the owner lock now reads the context-fault flag at its outermost entry;
  the first reservations after pool start each pay up to 4 slab allocations for the reserve).

## Hardware checkpoint (BEFORE text; one boot; experiment id from the bench)

Hypothesis: with the reserve, a floor refusal of a replay-time buffer no longer costs the device; without a
usable reserve the device is lost with DXGI_ERROR_DRIVER_INTERNAL_ERROR, not DEVICE_HUNG.

WHY THIS HYPOTHESIS:
1. EXP2719 r2/r3: the device was lost on refusals of 6..15 MiB replay-time buffers at the floor, with the pool
   at 2890 MiB; the code path from refusal to DEVICE_HUNG is traced (design note section 0).
2. The real dip is a race and depends on what else runs (refused at 3543/3778 MB start, clean above 3911);
   the drill switch makes the same code path deterministic.
3. Host tests pin the arithmetic; only hardware shows that replay-time creations are in fact marked and that
   the runtime accepts DRIVER_INTERNAL_ERROR as a device-removed reason.

ATOMIC CONTRACT: none - R1 and R3 are independent; each has its own arm, its own receipt line and its own
host tests. A failed arm does not block the other's verdict.

WINDOWS CONTRACT / AGX CONTRACT / TRANSLATION: design note sections 1-3.

Arms (GravityMark HD PERF 100k -temporal 0, start gate 4000 MB, quiet guest; registry value set before the
driver starts, cleared after each arm's boot or by a device restart):
- A0 control: `Wom1PoolRefuseDrill` absent. Expect v17 receipt with ReserveSlabsHeld = 32 after the first
  reservations, MustCompleteReservations > 0 (proves the mark arrives), MustCompleteDraws 0, DrillRefusals 0,
  run completes, ReserveFailures delta 0. Suite 119/0, perf gate as usual. Counter-Strike (the x86 path:
  WOW64 UMD and OpenGL ICD) starts and presents - proof that every UMD flavour was built from this source.
  Package checklist (hard line, architect 2026-11-18): arm64, x64, WOW64 x86 (X86B recipe) and the OpenGL ICD
  are built from this source and hash-checked, otherwise no launch.
  Lever-1 sizing rider (architect 2026-11-18): one extra traced GravityMark HD PERF run in A0
  (`Wom1JobDiagnostics=1`), with ONE KMD receipt snapshot 55 s after its start, the EXP2339 form:
  `bash "$S/kmd-receipts.sh" "$E" mid-a0` (in probe2339.sh: the 11th 5-s tick of the arm's wait loop). Read
  afterwards with `grep ^Wom1JobTiming971Hot kmd-receipts-mid-a0.txt | awk '{print $2}' | xxd -r -p > hot.bin;
  python3 tools/agx_gpu_frame_breakdown.py --kmd-timing hot.bin` (64 slots = 8 GravityMark frames of
  worker pickup / build / kick / firmware progress / completion / notify). The traced run is not a gate arm.
- A1 reserve path: `Wom1PoolRefuseDrill = 0x00030000` (3 must-complete refusals). Expect MustCompleteDraws 3,
  DrillRefusals 0 for those (they were covered), ReserveSlabsHeld below 32 right after and back to 32 later
  (ReserveRefills > 0), run completes, no first-fault, no device loss.
- A2 exhausted path (R3): `Wom1PoolRefuseDrill = 0x80010000` (1 must-complete refusal, reserve treated as
  empty). Expect MustCompleteExhausted 1, DrillRefusals 1, UMD log: measure-memory-refusal ->
  reject-screen-create -> first-fault -> measure-d3d12-execute hr=0x887a0020; GravityMark reports device
  removed; APPL0002 stays OK; the next application start works.
- A3 ordinary path unchanged: `Wom1PoolRefuseDrill = 0x00000001` (1 ordinary refusal). Expect one
  application-visible E_OUTOFMEMORY or an internal retry exactly as today (EXP2719 y1/y2 shape), device
  intact, MustCompleteDraws 0.
- Read-only: LowSetCount / LowLongestSetMs after every arm (0 unless a real dip occurred).

Failure criteria: A0 ReserveSlabsHeld stays 0 with memory not low; MustCompleteReservations 0 in A0 (mark not
arriving); a draw in A3; A2 ends in 0x887a0006; any bugcheck, TDR or reset receipt; perf gate FAIL in A0;
x86 applications (CS through the OpenGL ICD) fail to open the device (stale Umd32).
Stop conditions and recovery: as every package experiment; candidate installed over the accepted package
30.0.2481.0, rollback returns to it with hashes verified.
Bench notes: the Wom1M2PoolDemand decoder must accept version 17 / 864 bytes (ReserveFailures still at 288);
X86B rebuild is mandatory for this package; `Wom1PoolMustCompleteReserve=0` is the kill switch.
After the perf gate passes in A0 the package replaces 30.0.2481.0 as the accepted package.
