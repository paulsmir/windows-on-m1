# Pool R1 + R3: implementation record and hardware checkpoint (offline, 2026-11-18; no package built)

Design: shared note `gpu-pool-low-memory-design.md` (sections 0, 3, 6, 7). Implementation: branch
`gpu/pool-reserve-r1r3-impl` at af0aee76e = pkg/next 04fe217c2 + 5 commits (local only, not built with MSVC,
not run on hardware). The package is built only after G-COMBO and DRAMFAST-1 have verdicts.

## Commits

| commit | content |
|---|---|
| ac3cc60bb | R3 (UMD): a context fault after a clean out-of-memory creation refusal reports DXGI_ERROR_DRIVER_INTERNAL_ERROR, not DEVICE_HUNG |
| f53e91db0 | R1 (KMD): 64 MiB emergency reserve of the segment-3 pool for must-complete reservations |
| 0d1c60206 | R1 (UMD + KMD): creations inside the ExecuteCommandLists replay carry the must-complete intent; device feature bit |
| 423f0ec19 | Wom1M2PoolDemand v17: reserve counters and the LowMemoryCondition span measurement |
| af0aee76e | Wom1PoolRefuseDrill: forced floor refusals (diagnostic, default off) |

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
