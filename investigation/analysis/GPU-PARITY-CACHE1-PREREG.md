# CACHE-1: preregistration (offline, 2026-11-18)

Class D (measurement). Two boots on ONE pair, single variable = the m1n1 make flag `MCC_SLC_LEAVE_DISABLED`
(system cache enabled by m1n1 / left disabled as iBoot hands it over). No driver change. Ids from the bench.
Background: shared note `gpu-compute-gap-owners.md`.

## CORRECTION 2026-11-18 (found by the bench before any hardware ran): boot 2 as written would NOT be cache-off

My premise "the flag `MCC_SLC_LEAVE_DISABLED` gives a cache-off boot" was wrong. Every ordered restart returns
to the RESIDENT proxy stage (the installed m1n1, ecc084da), and that stage runs `mcc_init()` +
`mcc_enable_cache()` in its own init before the proxy loop. The flag in the chainloaded image only skips a
second enable; nothing turns the cache off, and "MCC: System level cache enabled" appears in the chainload log
either way. EXP2243's on/off pair predates the resident stage enabling the cache, so it was not a
counterexample. The bench reproduced both images bit for bit (6a9c2435, 0fe85e60).

Consequences:
- Today only CACHE-1a runs = boot 1 (cache on): gather rows held >= 25 s with the MCCDSID line per row,
  `mmucfg` mid-probe, the GravityMark context run, then PARK-1 (A1-B-A2). The off/on ratio columns of the
  table below are not read today; what boot 1 alone decides is in "Boot 1 alone" at the end of this section.
- Validity line added for every boot of this experiment: the plane state is READ, not inferred from a log
  line - host request `mccplanes` (read-only, `tools/host_request.py`): enable = 0x10 and data/tag ways = 16
  on all four planes means cache on; enable = 0 and 0 ways (the state iBoot leaves, EXP2242) means off.
- Whether the cache can be switched off actively at chainload is being derived from sources (the macOS
  controller has `mccEnableCacheMode(bool)` and a way-clamp control); until that is answered boot 2 does not
  run and nobody writes the cache controller.

Boot 1 alone: it CAN show, per row, whether the reads group's and the translation group's cache usage follow
the working set (1 MB against 4 MB against 16 MB; the new-page row), i.e. whether a 1 MB set is resident and
whether page-table data is cached at 64 MB - the usage half of the table. It CANNOT show whether cache hits are
slower than they should be (that needs the off/on ratio or a macOS-side number), and it cannot rank
candidates 1 and 2 against "neither" by timing.

## Boot 2 redefined (answer A: the off-switch is derivable) - for cross-review, not yet run

Source of the sequence (behaviour read from the macOS 15.7.8 kernel for this machine; nothing copied):
`AppleT8103MemCacheController::mccEnableCacheMode(bool)`.
- Enable: way count N (16 from `config-data`, or a clamp) written to PLANE_CACHE_ENABLE (+0x1c00) through a
  broadcast (non-plane block +0xC and +0x14 set to 1 around one write at plane 0), then for planes 0..3: wait
  until the data-way count (PLANE_CACHE_STATUS +0x1c04 bits 14:10) reads N, then the tag-way count (bits 9:5).
  m1n1's `mcc_enable_cache` does the same with one write per plane and the same two fields.
- Disable: the same with N = 0 and a wait for 0 / 0 on all four planes. Nothing precedes it: no flush command,
  no stream or policy shutdown, no lock.
- macOS removes ways with the system live: at quiesce and panic, through the way-clamp sysctl
  (`setWayClampCount` re-runs the enable with a smaller N), and its own flush routine (`_mccFlush`, "Flushing
  Mem Cache") IS "write 0 ways, wait for 0, write the configured count back". Sleep and wake do not touch it.
  INFERENCE from that routine: the controller writes dirty lines back when ways are removed, so a plain disable
  loses no data.

Twin image: m1n1 branch gpu/cache-off-twin 6e7a5bab = bench-int 54c329a4 + one commit; make flag
`MCC_SLC_FORCE_DISABLED=1` calls `mcc_disable_cache()` after `mcc_init()` in place of the enable: per plane,
write 0 to PLANE_CACHE_ENABLE and poll PLANE_CACHE_STATUS (data and tag way fields) for 0 with m1n1's existing
timeout; T8103 only; on a timeout it prints the failure and ENABLES the cache again, so the boot continues in
the known state and is simply invalid for the experiment. It prints enable/status of every plane and
"MCC: System level cache DISABLED (CACHE-1 diagnostic build)". Flag off = 6a9c2435 bit for bit (built);
flag on = 6fd1af252e4f3928055d500bf821455da752dec519b54bbef0b36614543d7289 (my build; the bench's own
reproduction is the hash that counts). Recipe: `.local/experiments/m1n1-cache1/build-twin.sh`.

Why it is safe after the resident stage ran with the cache on: the write and the wait are the vendor's own
live sequence; the next ordered restart returns to the resident stage, which enables the cache again, so the
state cannot persist beyond the boot; a failed disable falls back to enabled.
What is NOT proven and is the review's to weigh: (1) one write per plane instead of Apple's broadcast write -
m1n1's enable has always been per plane on this machine, the disable has never been issued per plane;
(2) the write-back of dirty lines is an inference from Apple's flush routine, not a documented property;
(3) the non-plane broadcast registers are not touched at all.
First hardware step of boot 2, before the guest starts: chainload the twin and stop at the proxy; `mccplanes`
must read enable 0 and 0 ways on all four planes; then the guest boots and the suite (119/0) is the data-
integrity check before any probe row; `mccplanes` again after the probe. Any plane not at 0 = INVALID, stop.
Boot 2 then runs exactly the rows of boot 1, and the off/on columns of the table are read between the two
boots at equal boot age.

## Hypothesis

The excess of our GPU memory loads over macOS on identical code has two owners that this experiment separates:
(1) at working sets that fit the 8 MiB system cache, the cache serves GPU traffic worse than under macOS;
(2) at large working sets, page-table walks are not served from the cache.

## WHY THIS HYPOTHESIS

1. Shape (EXP2388..2393 against MACOS-20261113, identical code, both at 1278 MHz): gathers 1.19 (1 MB),
   1.43 (4 MB), 0.99..1.03 (16 MB), 1.32 (64 MB); arithmetic 0.99..1.00. Two regimes with parity between them
   exclude a clock owner (also closed by EXP2217/2345/2347).
2. Small regime: the gap is in latency (round trip 228 against 157 ns at 1 MB) and our latency is not ordered
   by size (single group 386 ns at 1 MB, 299 ns at 4 MB; Apple 294 -> 326): more cache hits do not make us
   faster.
3. Large regime: a load that touches a new 16K page each time costs 387 against 183 ns - about one extra
   memory latency per load, the price of one uncached page-table read. The tables for 64 MB are only 32 KiB
   (4096 entries), far below the translation group's cache quota (1 MiB, EXP2258), so they should be cache
   hits.
4. macOS programs a per-client cache-dataset table and attaches dataset data to every GPU command; m1n1, Asahi
   and our driver do neither (register-prep note). Quotas alone are equal (EXP2258).

## WINDOWS CONTRACT

None exercised. The package, the four device switches and every guest setting are those of the accepted
configuration (Wom1CrossProcessPairs, Wom1SubmitRequeue, Wom1MpoTwoPlanes, Wom1StartPolicy=1, set and read
back by the bench before the driver starts).

## AGX / ASAHI CONTRACT

- m1n1 (bench line, `src/main.c`): `mcc_init()` then `mcc_enable_cache()` (all 16 ways on every plane; iBoot
  leaves the cache disabled for non-macOS payloads; EXP2243: +8.5 % GravityMark). `MCC_SLC_LEAVE_DISABLED=1`
  removes that one call. Quota registers are not written: they hold iBoot's defaults, equal to macOS's table
  (EXP2258: reads group 0xd 8 MiB, parameter-buffer group 7 2 MiB, render-target group 1, translation group 8
  1 MiB).
- Receipt already in the image: `HV: MCCDSID grp:quota/usage/cnt` every 10 s (`src/mcc.c` mcc_dsid_report,
  plane 0, groups with a non-zero value).
- Asahi: the kernel does not program the memory-cache controller; upstream m1n1 enables the cache in
  kboot_boot only.
- macOS (static reading, behaviour only): `AGXHWDSIDManager` registers through the device-tree property
  `function-mcc_dataset`; `updateDSIDConfiguration` fills a firmware-visible table (client mask, one dataset
  byte per client, two per-client policy masks, dirty flag); `populateCommandHWDSIDData` attaches dataset data
  to each command.
- Page tables: 16K leaves at L3 only on both sides (kext-uat-attrs note). On our stack the table pages are
  allocated by m1n1's broker from m1n1's heap (`hv_agx_power_mmio.c`, `hv_agx_retained_platform.c`: memalign);
  the GPU MMU configuration block SGX+0xd08000 was last read in EXP2235 (word 3/4 = 0x003680d8; the kext's
  constant is 0x80d8).

## TRANSLATION (what runs)

Pair: GPU pair - m1n1 54c329a4 + Mu MUCPC001 d9fe3a34, package 30.0.2481.0.
- Boot 1 (cache on) = the bench image 6a9c2435... (my rebuild with the recipe below reproduces it bit for bit).
- Boot 2 (cache off) = image 0fe85e600b4f6f8353f002af2facc6612ac07e7ed8b3d4eac789d55bad63ac02.
  Recipe: `.local/experiments/m1n1-cache1/build.sh` = `WT=.local/m1n1-wt-benchnext M1N1_VERSION_TAG=unknown
  bash .local/experiments/m1n1-integration/build-m1n1.sh <dir> AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1
  AGX_BROKER_LOCK_SPLIT=1 AGX_SCANOUT_TWO_LAYERS=1 CPPC_CAPACITY_SCALE=1 MCC_SLC_LEAVE_DISABLED=1`
  (clean worktree at 54c329a4, llvm 22.1.8). Record: `.local/experiments/m1n1-cache1/artifact/BUILD-INFO.txt`.
  If the bench runs on the standing pair instead, both images must be rebuilt on a62d2ae4 with the standing
  flags (cache-on must equal fab4356f); the hashes above are then not the ones to launch.

Before boot 1, at the proxy, read-only: the device-tree nodes `/arm-io/mcc` and `/arm-io/sgx` with all
properties, saved as text next to the evidence (kept local, not committed). The tool must not import
`m1n1.setup` (it writes the PMU panic counter).

Base fixed by the architect (2026-11-18): GPU pair, Mu MUCPC001, normal GPU flow. No cache-off twin of
6a9c2435 existed before; the bench builds it itself:
- it first rebuilds gpu/bench-int 54c329a4 with the BENCH-M1N1.json flags and requires byte identity with
  6a9c2435 (cache on = the bench image itself);
- then the same tree + `MCC_SLC_LEAVE_DISABLED=1`, lists the differing objects and records the hash. My own
  build gave 0fe85e60... for that image; the bench's hash is the one that counts. If the rebuild is not
  bit-identical it stops and reports; no near twin is used.

Per boot:
1. Validity lines: boot 1 full.log has "MCC: System level cache enabled" (the EXP2243 line), boot 2 does not;
   CPPC capacity scale line present; suite 119/0.
2. Gather probe (the EXP2393 binary by its recorded hash, pool segment): rows G1u and G1du at 1, 4, 16, 64 MB,
   G1cu (coalesced; the new-page-per-load shape) at 1 and 64 MB, S1 arithmetic as the control, both the
   single-group and the full-width shape. Each ROW is held for at least 25 s (the probe step repeated for that
   row) so that at least two `HV: MCCDSID` lines fall inside it; the probe's own per-dispatch times are the
   measurement, the MCCDSID lines are the per-row cache state. If the probe cannot be restricted to one row,
   run it whole three times and take the MCCDSID lines per run - the per-row read of candidate 2 is then lost
   and the sheet's row (2) is answered only by the on/off ratio.
3. GPU power state per row: Wom1GpuPerf before/after each row or block; a row counts only with state 6 for at
   least 90 % of its window (EXP2265). Same rule in both boots, so rows compare at the same GPU frequency.
4. Boot 1 only, mid-probe (GPU powered), read-only: host request `mmucfg`
   (`tools/host_request.py`, this branch: twelve words at SGX+0xd08000, nothing written; the EXP2235 line is
   the expected shape) and the m1n1 broker's page-table receipt if the image has one; otherwise the location of
   the table pages is taken from source (m1n1 heap) and recorded as such.
5. One GravityMark HD PERF run per boot (start gate 4000 MB, INVALID on a ReserveFailures increase) as context,
   not as the measurement. Boot-age rule: it is taken at the same point of both boots - directly after the
   suite and before the probe rows, at a boot age of about 12..20 minutes - and the boot age is printed in its
   result line; the two context runs are compared only if their boot ages differ by less than 10 minutes. Record Available MBytes at every step; the memory gate does not apply to the probe.

## Expected numbers per candidate (ours, ns per load or ms per dispatch as the probe prints; ratios off/on)

Reference, cache on, from EXP2388..2393: G1u 5.32 / 17.40 / 29.41 / 82.92 ms per dispatch at 1 / 4 / 16 / 64 MB;
G1cu 2.44 (1 MB) / 5.56 (64 MB); single-group round trip 228 ns (1 MB), 299 ns (64 MB).

| reading | 1 MB and 4 MB rows, off / on | 16 MB row, off / on | 64 MB and new-page rows, off / on | MCCDSID with cache on |
|---|---|---|---|---|
| (1) small-size excess lives in the cache (hits slow or ineffective for GPU traffic) | <= 1.10 (losing the cache costs almost nothing) or below 1 | 0.97..1.03 | not decisive | reads group (0xd) usage during the 1 MB row far below the working set, or at its quota with a high use count |
| cache works normally for small sets (candidate 1 rejected in this form) | >= 1.3 (a working cache must show at sizes it holds) | <= 1.10 | <= 1.10 | reads group usage about the working set at 1 and 4 MB |
| (2) page-table walks not served from the cache | not decisive | - | new-page row 0.95..1.10 (walks already go to memory) while the 1 MB row is >= 1.3 | translation group (8) usage flat and small in every row, far below quota |
| walks are cached (candidate 2 rejected in this form) | - | - | new-page row >= 1.3 off / on | translation group usage rises with the working set |
| (3) neither | rows scale as a healthy cache predicts (small rows >= 1.3, large rows <= 1.1, new-page row >= 1.3) and group usages follow the working sets | | | |

A result that fits no row (for example every row 0.97..1.03 off / on: the flag had no effect on GPU traffic
although the validity line changed) is recorded as UNEXPLAINED with the raw MCCDSID lines; no verdict is
forced. The unit of the usage field is not known (EXP2258 suggests 512 B); the sheet uses ratios to the quota
and between rows only.

GravityMark context: cache off is expected to be clearly slower. The only earlier on/off pair (EXP2243,
m1n1 a0790a21: 40.8 against 44.4 fps, about 8 %) predates CPPC, ANS-direct, the PF1 fold and two planes, so its
size is NOT an expected value for today's stack - only the direction is. If GravityMark does not move at all,
the flag did not take effect or the cache no longer matters: INVALID until explained.

## WHAT IS STILL UNKNOWN

- Whether the EXP2393 probe can hold one row for 25 s (bench knows its command line).
- The unit and exact meaning of the usage and count fields; whether GPU page-table reads are attributed to
  group 8 on this firmware.
- Whether the page-table read in (2) is one read per miss (walk cache holding the upper levels) or more.
- What macOS's per-client dataset assignment is; this experiment says whether the cache is where to look, not
  what to program.
- How much of GravityMark's 1.29 ms follows from a confirmed row: still the kernel-cost estimate
  (0.2..0.6 ms for the three priced kernels).

## Verdict rules, stop rules, recovery

- Rows are compared only when valid in BOTH boots (P6 >= 90 %, oracle clean, no missing records).
- (1) CONFIRMED / REJECTED and (2) CONFIRMED / REJECTED independently by the table; (3) when both are rejected.
- Stop: any bugcheck, TDR or reset receipt; suite below 119/0; probe oracle failures; validity line missing or
  wrong for the boot; quiet-guest gate not reached in 15 minutes.
- Recovery: the standard recover.sh of the experiment on the GPU pair; boot 2's image is used for that boot
  only and is never recorded as a bench image. Package handling as today (accepted package stays or is
  restored with hashes verified).

Bench time: two boots of about 35 minutes each (suite 10, probe rows 12, GravityMark 3, snapshots, recovery).
